# SPDX-License-Identifier: BSD-3-Clause
"""Offline EZH-B instruction and DMA deadline experiment. Never opens a device."""
from collections import deque
from dataclasses import dataclass
from pathlib import Path
from random import Random
import struct
import subprocess
import tempfile

GPO, GPI = 8, 14
BANK = (0x20016000, 0x20020000)
# Clocks and staging bytes per half.
SHAPES = {"duplex": (48, 128), "jtag_tx": (128, 32),
          "swd_tx": (256, 32), "swd_rx": (128, 128)}
MASK = 0xffffffff


def assemble(directory):
    obj = directory / "packed.o"
    image = directory / "packed.bin"
    subprocess.run(["arm-none-eabi-gcc", "-c", Path(__file__).with_suffix(".S"), "-o", obj], check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".rodata.packed", obj, image], check=True)
    words = struct.unpack("<5974I", image.read_bytes())
    programs = {}
    for name, (clocks, _) in SHAPES.items():
        size = 2 + 6 * clocks
        programs[name], words = words[:size], words[size:]
    programs["linear"], words = words[:20], words[20:]
    programs["read"], words = words[:114], words[114:]
    programs["late"], words = words[:290], words[290:]
    programs["late_linear"], words = words[:20], words[20:]
    programs["drain"], words = words[:2], words[2:]
    for phase in (3, 4, 5):
        for trn in (1, 4):
            for direction in ("read", "write"):
                programs[direction, trn, phase], words = words[:180], words[180:]
    assert not words
    return programs


def stage(kind, symbols):
    """Build one-page lookahead, with a benign final prefetch."""
    span, size = SHAPES[kind]
    pages = [bytearray([0xa5] * size) for _ in range((len(symbols) + span - 1) // span)]
    data = symbols + [0] * (len(pages) * span - len(symbols) + 32)
    if kind == "duplex":
        packed = [(a << 6) | (b << 1) | (c << 3)
                  for a, b, c in zip(data[::3], data[1::3], data[2::3])]
        for i, page in enumerate(pages):
            for j in range(16):
                k = 16 * i + j
                page[8*j + 1 + 2*data[3*k]] = packed[k+1]
        return packed[0], pages
    if kind == "swd_rx":
        return 0, pages
    step = 2 if kind == "jtag_tx" else 1
    width = 32 // step
    packed = [sum(v << (step * j) for j, v in enumerate(data[k:k+width]))
              for k in range(0, len(data), width)]
    for i, page in enumerate(pages):
        struct.pack_into("<8I", page, 0, *packed[8*i+1:8*i+9])
    return packed[0], pages


@dataclass
class Timing:
    # Assumptions, not measured numbers. At most one queued DFETCH request.
    service: int = 2
    latency: int = 2
    writeback: int = 0
    wire: int = 0
    dma_word: int = 2
    descriptor: int = 4
    phase: int = 2
    jitter: int = 0
    overlap: int = 0  # DMA1 launch offset from DMA0, zero selects one controller


class Deadline(Exception):
    """Oracle detects ownership violation. Hardware has no such guard."""


class Pages:
    """Two SRAM banks. A periodic trigger releases the page just used.
    Each linked transfer uses words. Duplex RX has a 2-word source stride.
    Descriptor fetches and transfers are serialized on the memory port.
    Host-side backing storage is precomputed, never filled by the model CPU.
    """
    def __init__(self, kind, pages, timing):
        self.kind, self.t = kind, timing
        self.span, self.size = SHAPES[kind]
        self.backing = pages
        self.ram = [bytearray(p) for p in pages[:2]]
        self.copies = self.turns = 0
        self.busy = 0
        self.drain_stride = 2 if kind == "duplex" else 1
        # RX may overwrite the old TX page in the backing store. Never
        # overwrite a lookahead byte in either of the two live pages.
        self.rx = [memoryview(p)[:self.size // self.drain_stride] for p in pages]
        self.owner = [0, 1]

    def enter(self, page, tick):
        if page:
            # Absolute timer, deliberately not slaved to simulated EZH progress.
            trigger = 3 * page * self.span + self.t.phase
            if trigger < tick:
                raise Deadline("timer early")
            if trigger < self.busy:
                raise Deadline("DMA busy")
            self.turns += 1
            old = page - 1
            bank = old % 2
            assert self.owner[bank] == old
            self.busy = trigger + self.t.jitter
            refill = old+2 < len(self.backing)
            dual = self.t.overlap and self.kind == "duplex" and refill
            if dual:
                self.exchange(bank, old, trigger)
            elif self.kind in ("duplex", "swd_rx"):
                self.copy(self.ram[bank], self.rx[old], self.drain_stride)
            if refill:
                if self.kind != "swd_rx" and not dual:
                    self.copy(self.backing[old+2], self.ram[bank])
                self.owner[bank] = old+2
                if self.busy > 3 * (page+1) * self.span:
                    raise Deadline("late handoff")
        assert self.owner[page % 2] == page

    def exchange(self, bank, old, trigger):
        # One read at the first tick and one write at the last tick
        # of a word transfer. Model a shared idle page port and a shared
        # backing port. Descriptor latency is separate. Fail on any
        # collision instead of assuming favorable arbitration.
        ports = (set(), set())
        events = []
        for controller, start in enumerate((self.busy, trigger + self.t.overlap)):
            for pos in range(0, self.size if controller else self.size//2, 4):
                read = start + self.t.descriptor + (pos // 4)*self.t.dma_word
                write = read + self.t.dma_word - 1
                if read in ports[controller] or write in ports[1-controller]:
                    raise Deadline("port collision")
                ports[controller].add(read)
                ports[1-controller].add(write)
                events.append((read, controller, pos, False))
                events.append((write, controller, pos, True))
        held, drained = {}, set()
        for tick, controller, pos, writing in sorted(events):
            source, dest = ((self.backing[old+2], self.ram[bank]) if controller
                            else (self.ram[bank], self.rx[old]))
            buf = dest if writing else source
            if writing:
                if controller and pos % 8 == 0 and pos not in drained:
                    raise Deadline("overwrote unread RX")
                buf[pos:pos+4] = held.pop(controller)
            else:
                if not controller:
                    pos *= 2
                    drained.add(pos)
                held[controller] = buf[pos:pos+4]
        assert not held and len(drained) == self.size//8
        self.busy = tick + 1
        self.copies += 2

    def copy(self, src, dst, stride=1):
        assert len(src) == len(dst)*stride == self.size
        count = len(dst) // 4
        assert 1 <= count <= 1024
        self.busy += self.t.descriptor
        for i in range(0, len(dst), 4):
            dst[i:i+4] = src[i*stride:i*stride+4]
            self.busy += self.t.dma_word
        self.copies += 1

    def finish(self, drained_at):
        if self.kind not in ("duplex", "swd_rx"):
            return []
        # Final transfer can wait outside the measured edge train.
        self.busy = max(self.busy, drained_at)
        self.copy(self.ram[(len(self.backing)-1) % 2], self.rx[-1], self.drain_stride)
        if self.kind == "duplex":
            return [(p[i+j] >> 3) & 1 for p in self.rx for i in range(0, 64, 4)
                    for j in (0, 2, 3)]
        return [(v >> 2) & 1 for p in self.rx for v in p]


class Engine:
    """Decode the assembled words. Model only the documented ops used here."""
    banks = BANK

    def __init__(self, kind, samples, timing, seed):
        self.kind, self.t, self.samples = kind, timing, samples
        self.r = [0] * 16
        self.r[:5] = [seed, 0, *self.banks, 4 if kind.startswith("swd") else 6]
        self.tick = 0
        self.rises, self.lows, self.output, self.ages = [], [], [], set()
        self.z = False
        self.next_service = 0
        self.pending = deque()
        self.last_load = None
        self.valid = [0] * 16
        self.deferred = None
        self.bank = 0
        self.ram = bytearray([0xa5] * 34)

    def pins(self, value):
        old = self.r[GPO]
        self.r[GPO] = value
        if not (old ^ value) & 1:
            return
        if value & 1:
            assert not (value ^ old) & (self.r[9] & 6 if self.kind == "transaction" else 6)
            self.rises.append(self.tick)
            self.output.append((value >> 1) & 3)
        else:
            self.lows.append(self.tick)

    def gpi(self):
        i = len(self.rises) - 1
        assert 0 <= i < len(self.samples)
        age = self.tick - self.launch
        self.ages.add(age)
        if age < self.t.wire:
            i -= 1
        pin = 3 if self.kind == "duplex" else 2
        noise = (0xabcd45ef + i * 1597) & ~(1 << pin)
        return noise | ((self.samples[i] if i >= 0 else 0) << pin)

    def access(self, addr, width):
        offset = addr - self.banks[self.bank]
        assert 0 <= offset <= len(self.ram)-width and offset % width == 0
        while self.pending and self.pending[0] <= self.tick:
            self.pending.popleft()
        if len(self.pending) == 2:
            self.tick = self.pending.popleft()
        issue = max(self.tick, self.next_service)
        self.next_service = issue + self.t.service
        self.pending.append(self.next_service)
        return offset, issue + self.t.latency

    def step(self, ins):
        if self.deferred is not None:
            self.pins(self.deferred)
            self.deferred = None
        op, cond = ins & 31, (ins >> 5) & 15
        d, a, b = (ins >> 10) & 15, (ins >> 14) & 15, (ins >> 20) & 15
        r = self.r
        assert cond in (0, 1)
        if ins == 0x12 or (cond == 1 and not self.z):
            self.tick += 1
            return
        if op in (1, 2):
            inc = (ins >> 24) - (256 if ins >> 31 else 0)
            width = 4 if ins & (1 << 18) else 1
            post = ins & (1 << 19)
            new = r[a] + width * inc
            addr = r[a] if post else new
            pos, ready = self.access(addr, width)
            if op == 1:
                assert ins & (1 << 20) and (d in (0, 1) or
                    (self.kind == "transaction" and d in (3, 5)) or
                    (self.kind == "sync" and d in (3, 4, 6, 11, 15)) or
                    (self.kind == "sync" and width == 4 and post and a == 2 and 4 <= d <= 7))
                # Sync loop starts low with a single even-address seed.
                seed = self.kind == "sync" and self.tick == 0 and pos in (72, 74, 76, 78)
                assert (width == 1 and a == GPO and not post and (pos % 2 or seed)) or (
                    width == 4 and a in (2, 3) and post)
                self.last_load = (addr, ready)
                r[d] = int.from_bytes(self.ram[pos:pos+width], "little")
                self.valid[d] = ready
            elif width == 4 and self.kind == "transaction":
                assert not post and d == 0 and a == 2 and b == 4
                struct.pack_into("<I", self.ram, pos, r[b])
                self.tick += 1
                return
            else:
                assert width == 1 and post and d == 1 and a in (2, 3)
                assert b in (GPO, GPI)
                if self.kind == "duplex":
                    assert pos % 8 in (0, 2, 3)
                    if self.last_load and addr == self.last_load[0] and self.tick < self.last_load[1]:
                        raise Deadline("pending TX alias")
                self.ram[pos] = (self.gpi() if b == GPI else r[b]) & 255
            if a == GPO:
                if self.t.writeback:
                    self.deferred = new
                else:
                    self.pins(new)
            else:
                r[a] = new
            self.tick += 1
            return
        if op == 16:
            n, alu = (ins >> 24) & 31, ins >> 29
            self.tick = max(self.tick, self.valid[b])
            shift = (ins >> 18) & 3
            assert shift in (0, 2, 3)
            v = r[b] << n if not shift else r[b] >> n
            if shift == 3:
                v |= r[b] << (32-n)
            value = {1: r[a] & v, 2: r[a] | v, 3: r[a] ^ v, 4: r[a] + v}[alu]
        elif op == 17:  # FBIT_LSR_XOR
            assert ins >> 29 == 3 and (ins >> 18) & 3 == 1
            self.tick = max(self.tick, self.valid[b])
            flipped = int(f"{r[b]:032b}"[::-1], 2)
            value = r[a] ^ (flipped >> ((ins >> 24) & 31))
        elif op == 22:  # ANDOR
            src = self.gpi() if a == GPI else r[a]
            value = (src & r[b]) | r[ins >> 24]
        elif op in (6, 8, 13) and not ins & (1 << 18):
            self.tick = max(self.tick, self.valid[b])
            value = {6: r[a] + r[b], 8: r[a] - r[b], 13: r[a] & r[b]}[op]
        elif op == 12 and not ins & (1 << 18):
            assert ins >> 29 == 2  # OR_LSR
            value = (r[a] | r[b]) >> ((ins >> 24) & 31)
        else:
            assert ins & (1 << 18)
            src = self.gpi() if a == GPI else r[a]
            imm = ins >> 20
            signed = imm - 4096 if imm & 2048 else imm
            value = {0: imm, 6: src + signed, 8: src - imm, 12: src | imm,
                     13: src & signed, 14: src ^ imm}[op]
        value &= MASK
        if ins & 512:
            self.z = value == 0
            self.negative = bool(value & (1 << 31))
        if d == GPO:
            if not value & 1:
                self.launch = self.tick
            self.pins(value)
        else:
            r[d] = value
        self.tick += 1

    def run(self, code, pages, count):
        # TIGHT_LOOP has an exclusive end and a one-shot delay slot.
        # Install a copy of the partial prefix after the full pair(s).
        head, once, *body = code
        assert head == 0x71801a and once == 0x12
        pairs, tail = divmod(count, len(body) // 3)
        self.r[6], self.r[7] = 0x04000008 + 4 * len(body), max(0, pairs - 1)
        program = [head, once] + body + body[:tail*3] if pairs else body[:tail*3]
        pc, index = 0, 0
        while pc < len(program):
            if pairs and pc == 0:
                end = (self.r[(head >> 14) & 15] - 0x04000000) // 4
                repeats = self.r[(head >> 20) & 15]
                pc += 2
                continue
            if pages and index % (3 * pages.span) == 0:
                page = index // (3 * pages.span)
                self.bank = page % 2
                pages.enter(page, max(self.tick, self.next_service))
                self.ram = pages.ram[self.bank]
                assert self.r[2+self.bank] == self.banks[self.bank]
            self.step(program[pc])
            index += 1
            pc += 1
            if pairs and pc == end and repeats:
                repeats -= 1
                pc = 2
        assert index == 3 * count and len(self.rises) == count
        return pages.finish(max(self.tick, self.next_service))[:count] if pages else None


def trial(programs, kind, n, timing=None, stimulus=None):
    timing = timing or Timing()
    rng = Random(n + 0x55b)
    lane = 2 if kind.startswith("swd") else 1
    bits = 3 - lane
    source = stimulus if stimulus is not None else [rng.getrandbits(bits) for _ in range(n)]
    samples = [rng.getrandbits(1) for _ in range(n)]
    seed, slots = stage(kind, source)
    pages = Pages(kind, slots, timing)
    e = Engine(kind, samples, timing, seed)
    got = e.run(programs[kind], pages, n)
    assert e.output == ([0]*n if kind == "swd_rx" else [v << (lane-1) for v in source])
    assert len(e.lows) == n-1 and pages.turns == (n-1)//pages.span
    if got:
        assert len(got) == n
    errors = sum(a != b for a, b in zip(got, samples))
    return e, pages, errors


def verify(programs):
    for kind, (span, size) in SHAPES.items():
        for n in (1, 2, 3, 4, span-1, span, span+1, 2*span-1, 2*span, 2*span+1,
                  4*span, 4095, 4096, 4097, 32708):
            e, pages, errors = trial(programs, kind, n)
            offset = 1 if kind in ("duplex", "swd_rx") else 2
            assert e.rises == list(range(offset, n*3, 3))
            assert e.lows == list(range(3, n*3, 3))
            assert not errors and e.ages == ({2} if kind in ("duplex", "swd_rx") else set())
        print(f"PASS  {kind:8} {n} clocks, {pages.turns} handoffs, {pages.copies} DMA copies, "
              f"{size} bytes per {span} clocks, all rising periods 3")
    # Every possible combination of two successive groups, crossing a page.
    seq = [(num >> shift) & 3 for num in range(4096) for shift in range(0, 12, 2)]
    n = len(seq)
    for rotation in (0, 3):
        _, _, errors = trial(programs, "duplex", n, stimulus=seq[rotation:] + seq[:rotation])
        assert not errors
    print("PASS  4096 adjacent JTAG group pairs, both register orders")

    for t, expected in ((Timing(dma_word=3), "late handoff"),
                        (Timing(jitter=39), "late handoff"),
                        (Timing(service=3), "timer early"),
                        (Timing(latency=10), "pending TX alias")):
        try:
            trial(programs, "duplex", 193, t)
            raise AssertionError("missed overlap")
        except Deadline as error:
            assert str(error) == expected, (t, error)
            changed = {k: v for k, v in vars(t).items() if getattr(Timing(), k) != v}
            print(f"PASS  detected {error} with {changed}")
    e, _, errors = trial(programs, "duplex", 32708, Timing(jitter=38))
    assert not errors
    print("PASS  serialized DMA, +38 ticks within deadline, +39 rejected")
    for cost, skew in ((2, 12), (3, 12), (4, 8)):
        t = Timing(dma_word=cost, overlap=skew)
        e, pages, errors = trial(programs, "duplex", 32708, t)
        assert not errors and e.rises == list(range(1, 3*32708, 3))
        print(f"PASS  dual DMA {cost} ticks/word, offset {skew}, "
              f"handoff slack {144-t.phase-skew-t.descriptor-32*cost} ticks")
    for delay, expected in ((1, "port collision"), (15, "overwrote unread RX")):
        try:
            trial(programs, "duplex", 193, Timing(dma_word=3, overlap=12, jitter=delay))
            raise AssertionError("missed DMA race")
        except Deadline as error:
            assert str(error) == expected
            print(f"PASS  dual DMA detected {error} with DMA0 {delay} ticks late")
    e, _, errors = trial(programs, "duplex", 48, Timing(writeback=1))
    assert set(b-a for a, b in zip(e.rises, e.rises[1:])) == {2, 3, 4}
    print("PASS  one-tick GPO writeback delay creates 2/3/4-tick periods")
    e, _, errors = trial(programs, "duplex", 32708, Timing(wire=3))
    assert errors
    print(f"PASS  three-tick return delay corrupted {errors} / 32708 bits in the test pattern")
    e, _, errors = trial(programs, "duplex", 48, Timing(service=3))
    assert max(b-a for a, b in zip(e.rises, e.rises[1:])) > 3
    print(f"PASS  three-tick DFETCH service stretches one 48-clock page to {e.tick} issue ticks")
    for latency in (2, 7, 8):
        try:
            _, _, errors = trial(programs, "duplex", 193, Timing(latency=latency), [1]*193)
            assert latency <= 7 and not errors
        except Deadline as error:
            assert latency == 8 and str(error) == "pending TX alias"
    print("PASS  offset 3 reused after 7 ticks, pending alias at 8 rejected")


def check_read(programs):
    for ack in range(8):
        for value in (0, 1, 0x87654321, 0xaaaaaaaa, 0xffffffff):
            for invert in (0, 1):
                data = [(value >> i) & 1 for i in range(32)]
                parity = (sum(data) & 1) ^ invert
                samples = [1] + [(ack >> i) & 1 for i in range(3)] + data + [parity, 0]
                e = Engine("read", samples, Timing(), 0)
                for ins in programs["read"]:
                    e.step(ins)
                ok = ack == 1
                assert e.rises == list(range(2, 114 if ok else 12, 3))
                assert e.ages == {3} and e.z == ok and e.ram[-1] == 0xa5
                if ok:
                    raw = [(v >> 2) & 1 for v in e.ram[:33]]
                    assert raw == data + [parity] and sum(raw) % 2 == invert
                    assert e.r[2] == BANK[0] + 33
                else:
                    assert not e.r[GPO] & 1 and e.ram == b"\xa5" * 34
                    assert ((e.r[5] >> 3) | ((e.r[5] & 4) >> 1) | (e.r[GPO] & 4)) == ack
    print("PASS  SWD read 80 cases, OK 38 clocks, all other ACKs 4, parity and guard byte")
    # A late FAULT (100) can be misclassified. Verify the
    # testbench can see false OK when a stale turnaround bit slips in.
    e = Engine("read", [1, 0, 0, 1] + [0]*34, Timing(wire=4), 0)
    for ins in programs["read"]:
        e.step(ins)
    assert e.z and len(e.rises) == 38
    print("PASS  four-tick SWD return delay exposes false OK for FAULT with high turnaround")


def check_linear(programs, tmp):
    from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
    from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                                   UC_ARM_REG_LR, UC_ARM_REG_SP)

    elf, binary = tmp / "stage.elf", tmp / "stage.bin"
    subprocess.run(["arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb", "-O3", "-nostdlib",
                    "-Wl,-Ttext=0x10000,-e,prepare", "-Wall", "-Werror",
                    Path(__file__).with_name("pa6_ezh_packed_m33.c"), "-o", elf], check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".text", "-j", ".rodata", elf, binary], check=True)
    names = subprocess.check_output(["arm-none-eabi-nm", elf], text=True)
    fn = {line.split()[-1]: int(line.split()[0], 16) for line in names.splitlines()
          if " T " in line}
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    cpu.mem_map(0x10000, 0x2000)
    cpu.mem_write(0x10000, binary.read_bytes())
    cpu.mem_map(0x20000000, 0x32000)
    cpu.mem_map(0x20040000, 0x2000)  # isolated input fixture, with unmapped guard
    staging, out = BANK[0], 0x20008000
    instructions = 0

    def count(*_):
        nonlocal instructions
        instructions += 1

    cpu.hook_add(UC_HOOK_CODE, count)

    def execute(which, src, dst, n):
        nonlocal instructions
        instructions = 0
        for reg, val in ((UC_ARM_REG_SP, 0x20031800), (UC_ARM_REG_LR, 0x11fff),
                         (UC_ARM_REG_R0, src), (UC_ARM_REG_R1, dst), (UC_ARM_REG_R2, n)):
            cpu.reg_write(reg, val)
        cpu.emu_start(fn[which] | 1, 0x11ffe, count=1_000_000)
        assert instructions < 1_000_000
        return cpu.reg_read(UC_ARM_REG_R0), instructions

    assert execute("prepare", 0, 0, 0)[0] == 256
    assert execute("prepare", 0, 0, 32709)[0] == 256
    rng = Random(0x55569)
    for n in [*range(1, 65), 4095, 4096, 4097, 32707, 32708]:
        # Put the last requested byte against the end of the SRAM mapping.
        raw = rng.randbytes((n+3)//4)
        src = 0x20042000 - len(raw)
        symbols = [(raw[i//4] >> (2*(i%4))) & 3 for i in range(n)]
        samples = [rng.getrandbits(1) for _ in range(n)]
        length = 8*((n+2)//3)
        assert staging + length <= 0x2002d800
        cpu.mem_write(src, raw)
        cpu.mem_write(staging-1, b"\xa5" * (length+2))
        seed, build = execute("prepare", src, staging, n)
        expected, pages = stage("duplex", symbols)
        assert seed == expected
        assert cpu.mem_read(staging-1, length+2) == b"\xa5"+b"".join(pages)[:length]+b"\xa5"
        e = Engine("duplex", samples, Timing(), seed)
        e.ram = cpu.mem_read(staging, length)
        e.run(programs["linear"], None, n)
        assert e.output == symbols and e.rises == list(range(1, 3*n, 3))
        assert e.lows == list(range(3, 3*n, 3))
        cpu.mem_write(staging, bytes(e.ram))
        size = (n+7)//8
        cpu.mem_write(out-1, b"!" * (size+2))
        _, collect = execute("collect", staging, out, n)
        reply = bytes(sum(bit << j for j, bit in enumerate(samples[i:i+8])) for i in range(0, n, 8))
        assert cpu.mem_read(out-1, size+2) == b"!"+reply+b"!"
    print(f"PASS  linear JTAG M33->EZH->M33, {n} clocks, {length} bytes, no DMA")
    print(f"COUNT M33 {build} prepare + {collect} collect instructions, nominal scan {3*n} ticks")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        kernels = assemble(Path(tmp))
        check_read(kernels)
        verify(kernels)
        check_linear(kernels, Path(tmp))
