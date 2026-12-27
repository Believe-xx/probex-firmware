# SPDX-License-Identifier: BSD-3-Clause
"""No CPU service or DMA pin reads during a scan. Offline PA6 experiment."""
from argparse import ArgumentParser
from bisect import bisect_right
from dataclasses import dataclass
from pathlib import Path
from random import Random
import struct
import subprocess
import tempfile

from pa6_ezh_packed import Deadline, Engine, GPI, GPO, Timing, assemble
from pa6_ezh_phase import NS, aperture, jtag
from pa6_ezh_split import expect_deadline
from pa6_ezh_tx import ARTIX, PAIRED, Skew, verify_tx

# Two disjoint SRAM ports. Each half has 32 bytes RX and 32 bytes TX.
# Backing store reuses each retired TX image for RX. The two controllers
# access different backing pages (old and old+2) in the same burst.
BANKS = (0x20010000, 0x20020000)
LIMIT = 32708
RESULT = 0x20040000


def assemble_sync(tmp, ref):
    obj = tmp / "sync.o"
    data = tmp / "sync.bin"
    subprocess.run(["arm-none-eabi-gcc", "-c", Path(__file__).with_suffix(".S"),
                    "-o", obj], check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".rodata.sync",
                    obj, data], check=True)
    raw = data.read_bytes()
    if ref:
        assert ref.read_bytes() == raw, "independent assembler mismatch"
        print("PASS  103 synchronous EZH words match bunny_build")
    return struct.unpack("<103I", raw)


class Unsupported(ValueError):
    pass


def prepare(words, symbols, split, period):
    """Build once before arming. No patching between any two clock edges."""
    n = len(symbols)
    if not 1 <= n <= LIMIT or any(x & ~6 for x in symbols):
        raise ValueError("invalid JTAG request")
    if period < 16 or period % 16 or period > 1280:
        raise ValueError("invalid loop length")
    padded = symbols + [0] * (-n % 8)
    pairs = [(padded[i] << 5) | (i % 8 << 2) | padded[i+1]
             for i in range(0, len(padded), 2)]
    pages = [bytearray([0xa5]*32) for _ in range(len(padded)//8)]
    loops, tail = divmod(n, period)
    body = list(words[2:50])*(period//16)
    suffix = body[:tail*3]
    plan = {}
    for i in range(0, n, 2):
        slot = i % period
        target = body if i < loops*period else suffix
        lead = (symbols[i] & ~symbols[i-1]) if split and i else 0
        if i and target is body:
            if plan.setdefault(slot, lead) != lead:
                raise Unsupported(f"conflicting early transitions at clock {i}")
        if i:
            pos = 3*slot
            target[pos] = (target[pos] & 0xffffff) | ((32+lead) << 24)
            # After previous B, the postincrement left the clock high.
            address = ((i-2) % 8//2)*8 + 1 + (symbols[i-1] | lead)
            pages[(i-2)//8][address] = pairs[i//2+1] if i//2+1 < len(pairs) else 0
        if not split and i+1 < n:
            target[3*slot+3] = words[71]  # hold B until its falling edge
    # A special entry slot outside the two live halves seeds R1. It
    # cannot alias a real prefetch or sample. The current R0 is preloaded.
    program = (list(words[:2]) + body if loops else []) + suffix
    if len(program)*4 + 16 > 0x8000:
        raise Unsupported("SRAMX instruction footprint")
    delta = (program[2 if loops else 0] >> 24)
    first = BANKS[0]+72+symbols[0]
    return program, loops, first-delta, pairs[0], pairs[1], pages


@dataclass(frozen=True)
class Schedule:
    phase: int = 3
    word: int = 2
    reload: int = 4
    tx_skew: int = 0
    service: int = 2
    latency: int = 2
    writeback: int = 0
    sample_error: int = 0
    late_gpi: bool = False


class Buffers:
    """Model read and write beats, descriptor boundaries and ownership."""
    def __init__(self, pages, config):
        self.cfg = config
        self.images = pages
        self.live = [bytearray([0xa5]*80) for _ in BANKS]
        self.owner = [None, None]
        for i, page in enumerate(pages[:2]):
            self.live[i][32:64] = page
            self.owner[i] = i
        self.free = [0, 0]
        self.done = [0, 0]
        self.swaps = self.reloads = 0
        self.min_room = 24
        self.released = [0, 0]
        # Backing split over SRAM0 and SRAM3. No live bank or IFETCH alias.
        assert ((len(pages)+1)//2)*32 <= 0x10000

    def retire(self, old, boundary):
        """Called after the one trailing prefetch. Trigger is absolute."""
        s = self.cfg
        bank = old % 2
        assert self.owner[bank] == old
        refill = old+2 < len(self.images)
        # 8 words per burst, 128 bursts per full descriptor on each lane.
        reload = old >= 256 and (old//2) % 128 == 0
        beats = set()
        for dma in range(1+int(refill)):
            start = boundary+s.phase+(s.tx_skew if dma else 0)
            if start < self.done[dma] or start < self.free[bank]:
                raise Deadline("burst overlaps EZH or previous DMA")
            if reload:
                self.reloads += 1
                start += s.reload
            for j in range(8):
                read = start+j*s.word
                write = read+s.word-1
                for access in ((dma, read), (1-dma, write)):
                    if access in beats:
                        raise Deadline("DMA bank collision")
                    beats.add(access)
                k = j*4
                if dma:
                    self.live[bank][32+k:36+k] = self.images[old+2][k:k+4]
                else:
                    self.images[old][k:k+4] = self.live[bank][k:k+4]
            self.done[dma] = write+1
        self.swaps += 1
        self.released[bank] = max(self.done)
        if refill:
            room = boundary+24-self.released[bank]
            if room < 0:
                raise Deadline("late SRAM handoff")
            self.min_room = min(self.min_room, room)
            self.owner[bank] = old+2
        else:
            self.owner[bank] = None

    def finish(self, n, tick):
        last = (n-1)//8
        assert self.swaps == last and self.owner[last%2] == last
        assert tick >= max(self.free)
        self.images[last][:] = self.live[last%2][:32]


class Sync(Engine):
    rx_size = 32

    def __init__(self, config, mem, data, delays):
        super().__init__("sync", data, Timing(service=config.service, latency=config.latency), 0)
        self.cfg, self.mem, self.delays = config, mem, delays
        self.t.writeback = config.writeback
        self.r[2:5] = [*BANKS, 30]
        self.r[9], self.r[15] = 7, RESULT
        self.levels, self.taken, self.addresses = [], [], []
        self.edges = [1]   # TCK initially low, virtual first launch
        self.arrivals = [NS+delays[0]]
        self.queued = 0

    def step(self, ins):
        start = self.tick
        if ins & 31 != 2:
            if ins & 31 == 22 and self.valid[(ins >> 14) & 15] > start:
                raise Deadline("data not ready")
            super().step(ins)
        else:
            # Byte store. Sample on operand read, NOT when the queued
            # write reaches SRAM. PRE/POST differ in the byte addressed.
            ptr = (ins >> 14) & 15
            assert (ins >> 20) & 15 == GPI and not ins & (1 << 18)
            change, post = bool(ins & 1024), bool(ins & (1 << 19))
            addr = self.r[ptr]
            new = addr+(ins >> 24)
            dest = addr if post else new
            pos, _ = self.access(dest, 1)
            assert change and ptr == GPO and pos < self.rx_size
            service_start = self.next_service-self.t.service
            self.queued += service_start > start
            self.ram[pos] = self.gpi(service_start)
            self.addresses.append(dest)
            if self.t.writeback:
                raise Deadline("GPO writeback delayed")
            self.pins(new)
            self.tick += 1
        if self.tick != start+1:
            raise Deadline("DFETCH stall")
        if self.lows and self.lows[-1] == start:
            if len(self.edges) >= len(self.delays):
                raise Deadline("extra falling edge")
            self.edges.append(start)
            self.arrivals.append(start*NS+self.delays[len(self.edges)-1])
        self.levels.append(self.r[GPO] & 7)

    def finish(self, words):
        # Capture while high, then let outstanding DFETCH requests retire.
        # Model one byte write to a separate area, with no new TCK edges.
        for ins in words[50:53]:
            self.step(ins)
        self.tick = max(self.tick, self.next_service)
        save = words[102]
        assert save == 0x53c002 and self.r[(save >> 14) & 15] == RESULT
        self.result = self.r[(save >> 20) & 15] & 255
        self.tick += max(self.t.service, self.t.latency)

    def gpi(self, service_start=None):
        when = self.tick
        if self.cfg.late_gpi and service_start is not None:
            when = service_start
        when += self.cfg.sample_error
        i = bisect_right(self.arrivals, when*NS)-1
        self.taken.append((when, i))
        v = self.samples[i] if i >= 0 else 1
        return ((self.tick*113+17) & 0xf7) | v << 3

    def access(self, addr, width):
        bank = int(addr >= BANKS[1])
        if self.tick < self.mem.released[bank]:
            raise Deadline(f"bank still owned by DMA {self.tick} {hex(addr)}")
        self.bank = bank
        self.ram = self.mem.live[bank]
        pos, ready = super().access(addr, width)
        page = (self.tick//24)
        if 32 <= pos < 64:
            page = (self.tick-1)//24
        if pos < 64:
            assert self.mem.owner[bank] == page
        self.mem.free[bank] = max(ready, self.next_service)
        return pos, ready

    banks = BANKS


def scan(words, symbols, split=True, period=16, cfg=Schedule(), delay=(10., 24.)):
    program, loops, initial, seed, second, pages = prepare(words, symbols, split, period)
    n = len(symbols)
    if not delay or any(not aperture(4, 1)[0] < d < aperture(4, 1)[1] for d in delay):
        raise Deadline("TDO aperture")
    rng = Random(n*777)
    data = [rng.randrange(2) for _ in range(n)]
    mem = Buffers(pages, cfg)
    e = Sync(cfg, mem, data, [delay[j%len(delay)] for j in range(n)])
    e.r[0], e.r[GPO] = seed, initial
    mem.live[0][72+symbols[0]] = second
    if loops:
        e.r[6], e.r[7] = 0x04000008+12*period, loops-1
        head, once = program[:2]
        assert head & 31 == 26 and once == 0x12
        end = (e.r[(head >> 14) & 15]-0x04000000)//4
        count = e.r[(head >> 20) & 15]+1
        program = program[2:end]*count+program[end:]
    assert len(program) == 3*n
    for i, ins in enumerate(program):
        e.step(ins)
        if i and i % 24 == 0:
            mem.retire(i//24-1, i)
    e.finish(words)
    mem.finish(n, max(e.tick, e.next_service, *mem.free, *mem.done))
    assert e.rises == list(range(2, 3*n, 3)) and e.lows == list(range(4, 3*n, 3))
    assert e.levels[-4:] == [symbols[-1] | 1]*4
    assert e.edges == list(range(1, 3*n, 3))
    slips = sum(i != sample for i, (_, sample) in enumerate(e.taken[1:]))
    if slips:
        raise Deadline(f"TDO bit slips: {slips}")
    if e.taken[1:] != [(f+4, i) for i, f in enumerate(e.edges)]:
        raise Deadline("TDO sample phase")
    assert e.taken[0][1] == -1
    # Decode by independent physical positions, never by logged writes.
    result = []
    for i, val in enumerate(symbols):
        k = (i % 8//2)*8+val+1-i%2
        assert e.addresses[i] == BANKS[i//8%2]+k
        result.append(mem.images[i//8][k] >> 3 & 1)
    assert result[1:]+[e.result >> 3] == data
    plan, bounds = ((2, 1), PAIRED) if split else ((1, 1), Skew((0, 0), (0, 0)))
    verify_tx(e.levels, e.rises, symbols, {p: plan for p in (1, 2)}, ARTIX,
              {p: bounds for p in (1, 2)})
    return mem, e


class Linear(Sync):
    """No DMA or bank swaps. The next TX pair can alias a later RX store."""
    banks = (0x20020000, 0x20030000)

    def access(self, addr, width):
        pos, ready = Engine.access(self, addr, width)
        if self.last_load and self.last_load[0] == addr and self.tick < self.last_load[1]:
            raise Deadline("pending linear prefetch")
        return pos, ready


# Hypothetical replacement linker layout. Code in SRAM0/1, all data in
# SRAM2/3. Leave 8 KiB for wrappers and recovery in the instruction area.
CODE = 0x20000000
CODE_SPACE = 0x1e000
MAX_PERIOD = 10000


def fit(symbols, direct=False):
    """Find an immutable early-edge plan. A partial final period may differ."""
    n = len(symbols)
    if not 1 <= n <= LIMIT or any(x & ~6 for x in symbols):
        raise ValueError("invalid JTAG request")
    keys = bytes(((x << 3) | y if direct else y & ~x)
                 for x, y in zip(symbols, symbols[1:]))
    for period in range(4, min(MAX_PERIOD, (n+2)//4*4)+1, 4):
        count, tail = divmod(n-1, period)
        if 12*(tail + (period if count else 0))+28 > CODE_SPACE:
            continue
        if count < 2 or keys[period:period*count] == keys[:period*(count-1)]:
            return period
    if n == 1:
        return 4
    raise Unsupported("no matching split-phase loop in code space")


def linear(words, symbols, split, period=None, cfg=Schedule(), direct=False):
    """Build one immutable loop before scanning. No supporting controller.

    Odd-numbered clocks (A) fetch a byte containing two falling-edge XOR
    masks. Even clocks (B) use the opposite end of the byte. The first
    clock starts on B with data already valid. Optional direct mode uses
    immediate masks instead of lookahead, eliminating DFETCH contention.
    """
    n = len(symbols)
    if not 1 <= n <= LIMIT or any(x & ~6 for x in symbols):
        raise ValueError("invalid JTAG request")
    if period is None:
        period = fit(symbols, direct) if split else 4
    if not 4 <= period <= MAX_PERIOD or period % 4:
        raise ValueError("linear period")
    # A loop covers complete intervals. An extra rise, then two high
    # ticks and a final AND on GPI, terminate it without another fall.
    count, tail = divmod(n-1, period)
    template = list(words[72:84])*(period//4)
    suffix = template[:3*tail+1]
    early_masks = {}
    packed = [0]*(n//2+1)
    for i in range(n-1):
        x, y = symbols[i:i+2]
        rise = (y & ~x) if split else 0
        fall = 1 | ((x | rise) ^ y)
        slot = i % period
        target = template if i < count*period else suffix
        key = (rise, fall) if direct else rise
        if target is template and early_masks.setdefault(slot, key) != key:
            raise Unsupported(f"linear loop mismatch at interval {i}")
        off = 3*slot+1
        if direct:
            # XOR cannot advance a pointer across a carry. ADD is safe
            # here because the new lane bits were all previously zero.
            target[off] = words[90+3*(rise//2)+1-i%2]
            target[off+1] = words[90+3*(fall//2)+2]
        elif i%2:
            target[off] = words[76] | rise << 20
            packed[i//2] |= int(f"{fall:03b}"[::-1], 2)
        else:
            target[off] = (target[off] & 0xffffff) | (8+rise) << 24
            packed[i//2] |= fall << 5

    size = (1+n//2)*8
    assert Linear.banks[0]+size <= 0x20040000
    memory = bytearray([0xa5]*size)
    if not direct:
        for i in range(0, n-1, 2):
            lead = (symbols[i+1] & ~symbols[i]) if split else 0
            memory[(i//2+1)*8+1+(symbols[i] | lead)] = packed[i//2+1]
    rng = Random(10*n)
    samples = [rng.randrange(2) for _ in symbols]
    e = Linear(cfg, None, samples, [10. if i%2 else 24. for i in range(n)])
    e.ram, e.rx_size = memory, size
    e.r[0], e.r[GPO] = packed[0], e.banks[0]+symbols[0]
    footprint = 4*(2+len(suffix)+4+(len(template) if count else 0))
    if footprint > CODE_SPACE:
        raise Unsupported("linear code footprint")
    # Count the initial low setup as two ticks. With a full loop these
    # are the supervisor and its one-shot delay instruction.
    e.tick = 2
    e.levels = [symbols[0]]*2
    if count:
        e.r[6], e.r[7] = CODE+8+period*12, count-1
        assert words[:2] == (0x71801a, 0x12)
        assert (e.r[6]-CODE-8)//4 == len(template)
        for _ in range(e.r[7]+1):
            for op in template:
                e.step(op)
    for op in suffix:
        e.step(op)
    e.finish(words)
    assert e.rises == list(range(2, 3*n, 3)) and e.lows == list(range(4, 3*n, 3))
    assert e.levels[-4:] == [symbols[-1] | 1]*4
    if e.taken[1:] != [(1+3*i+4, i) for i in range(n)]:
        raise Deadline("linear TDO phase")
    result = []
    for i, symbol in enumerate(symbols):
        pos = 8*((i+1)//2)+symbol+1-i%2
        assert e.addresses[i] == e.banks[0]+pos
        result.append(memory[pos] >> 3 & 1)
    assert result[1:]+[e.result >> 3] == samples
    assert not direct or (e.queued == 0 and e.last_load is None)
    assert e.edges == list(range(1, 3*n, 3)) and e.taken[0][1] == -1
    plan, bounds = ((2, 1), PAIRED) if split else ((1, 1), Skew((0, 0), (0, 0)))
    verify_tx(e.levels, e.rises, symbols, {p: plan for p in (1, 2)}, ARTIX,
              {p: bounds for p in (1, 2)})
    return size, footprint, e.queued


def checks(words, packed):
    rng = Random(0x55)

    def random_stream(n):
        return [2*rng.randrange(4) for _ in range(n)]

    # Exhaust all adjacent pairs, first and last, and literal masks
    # for each possible B -> A. Compare DMA and completely linear mode.
    for n in (*range(1, 50), 63, 64, 65, 1023, 1024, 1025, 2049, 32708):
        mem, e = scan(words, random_stream(n), split=False)
    print(f"PASS  fixed lead, arbitrary {n} clocks, {mem.swaps} handoffs, "
          f"{mem.reloads} reloads, min spare {mem.min_room} tick, {e.queued} queued stores")
    for a in range(4):
        for b in range(4):
            for c in range(4):
                for d in range(4):
                    scan(words, [2*a, 2*b, 2*c, 2*d]*9)
    # Each B column is arbitrary. At A the preceding B can fall but
    # this test has no early rises across the pair boundaries.
    seq = [0 if i%2 == 0 else 2*rng.randrange(4) for i in range(LIMIT)]
    mem, e = scan(words, seq)
    print(f"PASS  split phase {len(seq)} clocks, {mem.swaps} handoffs, {len(e.taken)-1} samples")
    for n in (17, 64, 97, 1025, LIMIT):
        repeated = (random_stream(48)*(n//48+1))[:n]
        scan(words, repeated, period=48)
    print("PASS  split phase, 256 repeating patterns, 48-clock frames, no CPU page service")
    # Existing pure-EZH linear kernel, fixed timing only: no DMA at all.
    assert jtag(packed, LIMIT, [10., 24.]*(LIMIT//2), 4, dma=False) == (0, 0)
    print("PASS  pure EZH, no DMA, fixed two-tick lead, 32708 arbitrary clocks")
    for n in (*range(1, 51), 64, 127, 1280, 32708):
        arbitrary = random_stream(n)
        size, code, queued = linear(words, arbitrary, False)
        pattern = (random_stream(48)*(n//48+1))[:n]
        linear(words, pattern, True, period=48)
        linear(words, pattern, True, period=48, direct=True, cfg=Schedule(service=3))
    print(f"PASS  pure EZH packed, high 2 low 1, {n} clocks, {size} B linear, "
          f"{code} B code, {queued} queued stores")
    print("PASS  pure EZH split repeating frames, immediate variant has zero queued stores")
    short = random_stream(MAX_PERIOD)
    for direct in (False, True):
        size, code, queued = linear(words, short, True, direct=direct)
        print(f"PASS  pure EZH arbitrary split {len(short)}, direct={direct}, "
              f"{size} B linear, {code} B code, {queued} queued stores")
    # Simulate a long constant shift followed by TMS to exit and return
    # to idle. A nonrepeating suffix does not enter the tight loop.
    scan_data = [0]*(LIMIT-3)+[4, 4, 0]
    for direct in (False, True):
        print(f"PASS  pure EZH Shift-DR exit, direct={direct}, layout",
              linear(words, scan_data, True, direct=direct))
    # Starting in Shift-DR: 35 bits with TMS on the final bit, Update,
    # Idle, Select-DR, Capture-DR, Shift-DR. Test waveform only.
    frame = [2*((0x5 >> i) & 1) for i in range(34)]+[4, 4, 0, 4, 0, 0]
    frames = frame*(LIMIT//len(frame))
    assert fit(frames, direct=True) == 40
    _, footprint, pending = linear(words, frames, True, direct=True,
                                   cfg=Schedule(service=3, late_gpi=True))
    assert not pending
    print(f"PASS  pure EZH {len(frames)//40} repeated 35-bit DR shifts, "
          f"{len(frames)} clocks, {footprint} B code, zero queued stores")
    # Hold an arbitrary number of clocks after a fixed rising edge.
    # Packed falling masks can vary even when the instruction loop cannot.
    varied = []
    for _ in range(LIMIT//4):
        varied.extend([0, 2, 2*rng.randrange(2), 0])
    assert fit(varied) == 4
    linear(words, varied, True)
    print("PASS  pure EZH split with fixed rises and nonrepeating falling edges")
    arbitrary = random_stream(LIMIT)
    for direct in (False, True):
        try:
            linear(words, arbitrary, True, direct=direct)
        except Unsupported as exc:
            print("REJECT before launch", exc)
        else:
            raise AssertionError("incompatible long sequence accepted")
    assert expect_deadline(lambda: linear(words, short, True, direct=True,
                                         cfg=Schedule(service=4))) == "DFETCH stall"
    assert expect_deadline(lambda: linear(words, short, True,
                                         cfg=Schedule(late_gpi=True))) == "linear TDO phase"
    try:
        scan(words, [0, 0, 2]+[0]*29)
    except Unsupported as exc:
        print("REJECT before launch", exc)
    else:
        raise AssertionError("inconsistent pair boundary accepted")
    for s in (Schedule(writeback=1), Schedule(service=3), Schedule(latency=6),
              Schedule(phase=2), Schedule(word=3), Schedule(tx_skew=1),
              Schedule(late_gpi=True), Schedule(sample_error=-1), Schedule(sample_error=1)):
        print("REJECT", expect_deadline(lambda: scan(words, seq[:128], cfg=s)))
    for lim in aperture(4, 1):
        assert expect_deadline(lambda: scan(words, [0]*9, delay=(lim,))) == "TDO aperture"
    # DMA latency changes must not shift the observed pin aperture.
    for phase in (3, 4):
        _, t = scan(words, seq[:4097], cfg=Schedule(phase=phase))
        assert t.taken == e.taken[:4098]
    print("PASS  DMA starts one tick later without moving any GPI samples")
    # A late operand read can actually sample the next bit at 10 ns.
    # At 18 ns both times are inside the eye, but only one is synchronous.
    late = Schedule(late_gpi=True)
    err = expect_deadline(lambda: scan(words, seq, cfg=late, delay=(10.,)))
    assert err == f"TDO bit slips: {e.queued}"
    print("REJECT delayed GPI, 10 ns return,", err)
    assert expect_deadline(lambda: scan(words, seq[:48], cfg=late, delay=(18.,))) == (
        "TDO sample phase")
    _, fast = scan(words, seq[:128], cfg=Schedule(service=1, late_gpi=True))
    assert fast.queued == 0


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="binary from pa6_ezh_sync_reference.c")
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        checks(assemble_sync(tmp, parser.parse_args().reference), assemble(tmp))
