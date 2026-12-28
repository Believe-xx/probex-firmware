# SPDX-License-Identifier: BSD-3-Clause
"""Small EZH-B instruction model for the PA6 test. No physical bus timing."""
import ctypes
import struct

from unicorn import UC_HOOK_MEM_WRITE, UC_PROT_ALL

SRAMX, CTRL, IOCON = 0x04000000, 0x4001d024, 0x40001000
GPO, GPD, SP, PC, GPI = 8, 9, 12, 13, 14


class Ezh:
    def __init__(self, probe):
        self.p = probe
        self.base = probe.sym["job"]
        self.size = probe.sym["pa6_ezh_end"] - probe.sym["pa6_ezh_image"]
        self.scans = self.mux = self.reads = self.starts = self.stops = 0
        self.active = self.stall = False
        self.corrupt = None
        self.connections = 0
        self.minimum = {}
        self.bursts = []
        self.edges = []
        self.sample_ages = set()
        self.measure_stalls = False
        self.phases = set()
        self.return_ticks = 0
        self.packed = "pa6_ezh_packed_fields" in probe.sym
        self.periodic = False
        self.serial = probe.sym.get("serial_io")
        if self.serial:
            assert probe.sym["__HeapLimit"] <= self.serial == 0x20020000
            assert self.serial + 32788 <= probe.sym["__StackLimit"]
        self.stream = probe.sym.get("stream_code")
        if self.stream:
            assert self.stream == 0x20020000
            assert probe.sym["__HeapLimit"] <= self.stream
            assert self.stream + 4096*12 + 16 <= probe.sym["__StackLimit"]
        self.store_interval = 2  # minimum cycles between accepted byte writes
        self.stream_stalls = 0
        self.store_count = 0
        self.loop_lengths = set()
        self.memory_wait = 0
        self.load_latency = 2
        self.bus_interval = 1
        self.branch_slots = 2
        self.read_offsets = set()
        self.scheduled = 0
        self.interlocks = 0
        self.pause = None
        self.reg = [0] * 16
        self.sramx = ctypes.create_string_buffer(0x8000)
        for core in (probe.cpu, probe.worker):
            core.mem_map_ptr(SRAMX, 0x8000, UC_PROT_ALL, ctypes.addressof(self.sramx))
        page = CTRL & ~4095
        probe.worker.mem_map_ptr(page, 4096, UC_PROT_ALL, ctypes.addressof(probe.io) + page - 0x40000000)
        probe.worker.hook_add(UC_HOOK_MEM_WRITE, self.control, begin=CTRL, end=CTRL)
        probe.worker.hook_add(UC_HOOK_MEM_WRITE, self.pinmux, begin=IOCON, end=IOCON+0x7f)

    def control(self, cpu, access, addr, size, val, data):
        assert val in (0xc0de0000, 0xc0de0010, 0xc0de0011)
        assert not self.mux
        if val & 1:
            p = self.p
            assert not self.active
            assert p.word(CTRL-4) == SRAMX and p.word(CTRL+28) == self.base
            image = p.cpu.mem_read(SRAMX, self.size)
            assert image == p.cpu.mem_read(p.sym["pa6_ezh_image"], self.size)
            self.code = struct.unpack(f"<{self.size//4}I", image)
            self.reg = [0xabababab] * 16
            self.reg[GPD] = self.reg[GPO] = self.pc = self.wait = self.pulses = 0
            self.z = self.idle_beat = False
            self.cycles = self.next_beat = self.last_edge = 0
            self.loop_end = self.issued = self.loads = self.stores = self.lines = 0
            self.half = p.word(self.base + 4)
            self.periodic = False
            self.branch_target = None
            self.available = [0] * 16
            self.bus_ready = 0
            self.active = True
            self.starts += 1
        elif self.active:
            self.active = False
            self.stops += 1

    def pinmux(self, cpu, access, addr, size, val, data):
        pin = (addr - IOCON) // 4
        if pin == 3 and (val & 15 == 1 or self.p.word(addr) & 15 == 1):
            # TDO is input-only. FC3 may borrow it during SWD, even if
            # CLK is already connected. Do not relax any JTAG checks.
            assert size == 4 and val & ~15 == self.p.word(addr) & ~15
            assert val & 15 in (0, 1, 15) and not self.p.dir & 2
            if val & 15 == 15:
                assert self.active and self.mux == 7
                self.mux |= 8
            else:
                self.mux &= ~8
            return
        assert pin < 4 and size == 4 and val & 15 in (0, 15)
        if pin == 2 and not self.mux and not self.active and val & 15 == 0:
            # WCH switches only between pull-up and repeater with
            # both P0_2 and the outward U4 driver disabled.
            assert not self.p.dir & 4 and not self.p.latch & (1 << 28)
            assert val & 0x20 and val ^ self.p.word(addr) == 0x10
            return
        assert val & ~0x4f == self.p.word(addr) & ~0x4f
        assert bool(val & 64) == (bool(val & 15) and self.half in (2, 3) and pin != 3)
        if val & 15:
            self.connections += 1
            assert self.active and not self.p.word(self.base + 8)
            assert self.reg[GPD] == 1 and self.reg[GPO] == 6
            self.mux |= 1 << pin
        else:
            assert pin == 0 or not self.mux & 1
            self.mux &= ~(1 << pin)
        self.pads()

    def connected(self):
        return self.mux == 15 or (self.mux == 7 and self.p.word(IOCON + 12) & 15 == 1
                                  and not self.p.dir & 2)

    def pads(self):
        p, r = self.p, self.reg
        assert not r[GPD] & ~7 and not r[GPO] & ~(15 if self.half in (2, 3) else 7)
        burst = p.word(self.base + 8) in (4, 5)
        clk = p.latch & 1
        if self.serial and burst and self.edges and self.edges[-1][1]:
            # A changed output must rise one tick after CLK rises or
            # fall with CLK. Check TDI and TMS independently.
            for mask in (2, 4):
                if p.dir & mask and (p.latch ^ r[GPO]) & mask:
                    up = bool(r[GPO] & mask)
                    self.phases.add((mask, up))
                    if not self.measure_stalls:
                        assert self.cycles - self.edges[-1][0] == (1 if up else 3)
        old_dir = p.dir
        p.dir = (p.dir & ~15) | (self.mux & r[GPD])
        p.latch = (p.latch & ~15) | (self.mux & r[GPO])
        if clk != p.latch & 1 and p.dir & 1:
            if p.word(self.base + 8) in (2, 3):
                width = self.cycles - self.last_edge
                assert width >= self.half, (clk, width, self.half)
                key = self.half, clk
                self.minimum[key] = min(width, self.minimum.get(key, width))
            if burst:
                assert self.half in (2, 3) and p.hz == 150000000
                self.edges.append((self.cycles, clk ^ 1))
            self.last_edge = self.cycles
        if p.dir & 4 and not old_dir & 4:
            assert p.latch & (1 << 28) and p.ticks - p.u4_change >= p.hz // 10000000
        if not clk and p.latch & 1:
            assert self.connected() and p.dir & 1
            assert bool(p.dir & 4) == bool(p.latch & (1 << 28))
            if not burst and p.word(self.base + 8) != 1:
                assert self.wait == 1 and self.pulses == 1
            p.trace.append(((p.latch >> 1) & 3, bool(p.dir & 4)))
        if clk and not p.latch & 1 and p.dir & 1:
            if not burst and (p.word(self.base + 8) != 1 or self.pulses):
                assert self.wait == 2 and self.pulses == 2
            p.falling.append(bool(p.dir & 4))
        if self.mux and not p.latch & 1:
            self.wait = self.pulses = 0

    def sample(self):
        p = self.p
        self.reads += 1
        assert self.connected() and not p.latch & 1 and self.wait == 1
        assert self.cycles - self.last_edge >= self.half
        tx = p.samples[len(p.trace)] if len(p.trace) < len(p.samples) else 0
        return ((tx & ~p.dir) | (p.dir & p.latch)) & ~p.stuck_low

    def burst_sample(self):
        p = self.p
        self.reads += 1
        assert self.connected() and p.latch & 1 and self.half in (2, 3)
        if not self.measure_stalls:
            assert self.edges[-1] == (self.cycles - (self.half - 1), 1)
        age = self.cycles - self.launch
        self.sample_ages.add(age)
        if not self.measure_stalls:
            assert age == self.half + 1 or (self.store_interval > 3 and age > 3)
        index = len(p.trace) - 1
        assert index >= 0
        # Negative control for a return path longer than the entire
        # launch-to-read interval. No analog setup margin is modeled.
        if self.return_ticks > self.cycles - self.launch:
            index -= 1
        tx = p.samples[index] if 0 <= index < len(p.samples) else 0
        # Unrelated inputs need not be stable or zero.
        tx |= (0xa5a5f0f0 ^ (index << 4)) & 0xfffffff0
        return ((tx & ~p.dir) | (p.dir & p.latch)) & ~p.stuck_low

    def dfetch(self, op, ins, d, a, b):
        # AN14650 §5.24: separate result dependency and issue bandwidth.
        # One request can queue behind a busy port. A repeated destination
        # cannot issue until the first load completes. No instruction fetch
        # contention or APB timing is implied by these chosen test parameters.
        if op == 1:
            sources = (a, d)
        elif op in (2, 14, 22, 26):
            sources = (a, b, ins >> 24) if op == 22 else (a, b)
        elif op == 16:
            sources = (a, b) if ins >> 29 else (b,)
        elif op == 12 and not ins & (1 << 18):
            sources = (a, b)
        elif op in (6, 8, 12, 13) or (op == 0 and not ins & (1 << 18)):
            sources = (a,)
        elif op == 21 and not ins & 512:
            sources = (a,)
        elif op == 18 and ins & 0x3fff == 0x232:
            sources = (a,)
        else:
            sources = ()
        before = self.cycles
        for reg in sources:
            self.cycles = max(self.cycles, self.available[reg])
        if op in (1, 2) and (ins & (1 << 18) or self.serial):
            self.cycles = max(self.cycles, self.bus_ready - self.bus_interval)
            start = max(self.cycles, self.bus_ready)
            self.bus_ready = start + self.bus_interval
            if op == 1:
                self.available[d] = start + self.load_latency
        self.interlocks += self.cycles - before

    def run(self, idle=False):
        # Advance at CPU1's timer reads. Decode SRAMX and SRAM2 instructions,
        # not the command descriptors. Stop at a completion or IRQ boundary.
        p = self.p
        if not self.active or self.stall or not (idle or p.word(self.base + 8)):
            return
        r = self.reg
        # Lower bound only. Each issued word costs at least one tick.
        # AN14650 §4.2.6 reloads the counter for the following cycle.
        idle_done = False
        for _ in range(170000):
            if self.pause and len(p.trace) == self.pause and p.latch & 1:
                return
            if self.branch_target is not None:
                if not self.slots:
                    self.pc, self.branch_target = self.branch_target, None
                else:
                    self.slots -= 1
            if self.loop_end and self.pc == self.loop_end:
                if self.repeats:
                    self.repeats -= 1
                    self.pc = self.loop_start
                else:
                    self.loop_end = 0
            address = SRAMX + 4*self.pc
            if self.stream and (address >= self.stream or SRAMX+0x1800 <= address < SRAMX+0x8000):
                program = SRAMX + 0x1800 if self.periodic else self.stream
                size = 0x6800 if self.periodic else 4096*12 + 16
                assert program <= address < program + size and p.word(self.base + 8) == 5
                if address == program:
                    self.edges = []
                    self.ready = self.cycles
                    self.store_count = 0
                ins = p.word(address)
                if self.periodic:
                    assert ins & 31 in (0, 2, 4, 6, 12, 13, 16, 18, 21, 22, 26)
                else:
                    assert ins & 31 in (0, 2, 12, 13, 18, 21, 22)
            elif self.pc >= 1024:
                assert self.pc < 1024 + 196 and p.word(self.base + 8) == 4
                slot = self.pc - 1024
                ins = p.word(SRAMX + self.pc * 4)
                if slot == 0:
                    self.edges = []
                assert ins & 31 in (0, 12, 13, 16, 18, 21, 22)
            else:
                ins = self.code[self.pc]
            r[PC] = SRAMX + 4 * (self.pc + 2)
            self.pc += 1
            self.cycles += 1
            self.issued += 1
            op, cond = ins & 31, (ins >> 5) & 15
            d, a, b = (ins >> 10) & 15, (ins >> 14) & 15, (ins >> 20) & 15
            if self.serial and address == SRAMX + p.sym["stream30_entry"] - p.sym["pa6_ezh_image"]:
                self.edges = []
                self.store_count = 0
                self.ready = self.cycles
                self.tx_cursor = p.word(self.base + 24)
                self.nbits = 1 + p.word(self.base + 32) + 2*p.word(self.base + 28)
                assert self.tx_cursor == self.serial + 16 - (self.nbits & 1)
            if self.loop_end and self.serial and self.half == 3 and self.mux:
                assert op in (0, 1, 2, 12)
            elif self.loop_end:
                assert op not in (1, 4, 21, 26), "unexpected load or control flow in bit loop"
                if op == 2:
                    assert self.periodic and ins == 0x01894402  # STRB_POST R5,GPO,1
            if op == 18:
                self.dfetch(op, ins, d, a, b)
                if ins == 0x00100032:
                    self.idle_beat = True
                    self.next_beat = self.cycles + (ins >> 16)
                elif ins == 0x72:
                    assert self.cycles <= self.next_beat
                    self.cycles = self.next_beat
                    if self.idle_beat:
                        self.idle_beat = False
                        idle_done = True
                    else:
                        self.wait += 1
                elif ins & 0x3fff == 0x232:
                    assert r[a] == self.half - (2 if self.packed else 0)
                    assert self.half in (13, 19, 25, 38, 50, 75, 100, 150, 500, 750)
                    self.next_beat = self.cycles + r[a]
                    self.pulses += 1
                else:
                    assert ins == 0x12
                continue
            if op == 21 and cond in (10, 11):
                assert self.branch_target is None and ins & 512
                if cond == 10 or not self.z:
                    self.branch_target, self.slots = ins >> 11, self.branch_slots
                    self.scheduled += 1
                continue
            assert cond in (0, 1, 2)
            if cond and self.z != (cond == 1):
                continue
            self.dfetch(op, ins, d, a, b)
            if op == 26:
                # E_TIGHT_LOOP snapshots both operands. The next instruction
                # executes once. The end pointer is an exclusive byte address.
                self.loop_start = self.pc + 1
                self.loop_end = (r[a] - SRAMX) // 4
                self.repeats = r[b]
                if self.periodic:
                    assert (a, b) == (6, 7)
                    assert self.loop_start == 0x1800//4 + 7 and self.loop_end == self.loop_start + 3072
                else:
                    assert not r[a] & 3 and self.loop_start < self.loop_end < len(self.code)
                if self.serial and self.mux and self.half == 3:
                    assert (a, b) == (3, 4) and self.loop_end == self.loop_start + 10
                    assert self.repeats < 16384
                elif self.serial and not self.mux and self.half == 3:
                    assert self.repeats in (31, 8192, 12288)
                else:
                    assert self.repeats < 32
                if self.mux:
                    self.loop_lengths.add(self.repeats + 1)
                else:
                    assert not r[GPD] and not r[GPO]
                continue
            if op == 21:
                self.cycles += 2  # AN14650 §5.22 ordinary taken GOTO flushes two words
                if ins & 512:
                    self.pc = ins >> 11
                else:
                    assert p.word(self.base + 8) == 5
                    if a == 6:
                        self.periodic = r[a] == SRAMX + 0x1800
                        target = SRAMX + 0x1800 if self.periodic else self.stream
                    else:
                        target = SRAMX + p.sym["stream_return"] - p.sym["pa6_ezh_image"]
                    assert a in (6, 15) and r[a] == target
                    self.pc = (r[a] - SRAMX) // 4
                if idle and idle_done:
                    assert self.pc == (p.sym["poll"] - p.sym["pa6_ezh_image"]) // 4
                    return
                continue
            if op == 4:
                self.loads += 1
                self.cycles += self.memory_wait
                addr = 0x40000000 | (ins >> 12 & 0xffffc)
                assert addr == 0x4001d040
                value = p.word(addr)
            elif op == 1 and not ins & (1 << 18) and not self.mux:
                assert self.serial and ins == 0x01198001 | (d << 10)
                assert self.base+36 <= r[a] < self.base+38
                value = p.cpu.mem_read(r[a], 1)[0]
                r[a] += 1
                self.loads += 1
            elif op == 1 and not ins & (1 << 18):
                assert self.serial and ins == 0x01188001 | (d << 10)
                assert r[a] == self.tx_cursor < self.serial + 16 + self.nbits + 2
                assert r[a] >= r[5] + 15
                value = p.cpu.mem_read(r[a], 1)[0]
                assert value in (0, 2, 4, 6)
                self.tx_cursor += 1
                r[a] += 1
                self.loads += 1
            elif op == 2 and not ins & (1 << 18):
                # E_STRB_POST. Separate code/data slaves. Model the service
                # interval, not an extra blocking read latency per store.
                assert ins & (1 << 19) and ins & (1 << 10) and ins >> 24 == 1
                if self.mux:
                    assert p.word(self.base + 8) == 5 and a == 5 and b in ((GPI,) if self.serial else (4, GPO))
                    rx = self.serial or (self.stream if self.periodic else SRAMX + 0x2000)
                    assert r[a] == rx + self.store_count and self.store_count < (32768 if self.periodic or self.serial else 4096)
                    stall = max(0, self.ready - self.cycles)
                    self.stream_stalls += stall
                    self.cycles += stall
                    self.ready = self.cycles + self.store_interval
                    self.store_count += 1
                else:
                    assert not r[GPD] and a == 6 and self.base+36 <= r[a] < self.base+38
                data = self.burst_sample() if b == GPI else r[b]
                p.cpu.mem_write(r[a], bytes([(data & 255) ^ int(r[a] == self.corrupt)]))
                r[a] += 1
                self.stores += 1
                continue
            elif op in (1, 2):
                self.cycles += self.memory_wait
                assert ins & (3 << 18) == 1 << 18
                offset = (ins >> 24 ^ 128) - 128
                addr = r[a] + offset * 4
                if op == 1:
                    self.read_offsets.add(offset)
                limit = 660 if self.packed else 820
                assert self.base <= addr < self.base + limit and not addr & 3
                if op == 2:
                    self.stores += 1
                    if addr == self.base + 8 and p.word(addr) in (4, 5):
                        stream = p.word(addr) == 5
                        rises = [cycle for cycle, level in self.edges if level]
                        limit = 32768 if self.periodic or self.serial else 4096
                        assert 1 <= len(rises) <= (limit if stream else 64)
                        if stream:
                            assert self.store_count in (0, len(rises))
                        if self.serial:
                            assert stream and self.store_count == len(rises) == self.nbits
                            assert self.tx_cursor == self.serial + 16 + self.nbits + 2
                            if not self.measure_stalls:
                                assert all(b-a == 5 for a, b in zip(rises, rises[1:])), "30 MHz gap"
                                for (start, level), (stop, _) in zip(self.edges, self.edges[1:]):
                                    assert stop-start == 2+level or (level and start == rises[-1] and stop-start >= 3)
                        elif not stream or self.store_interval <= 3:
                            assert all(b-a == 3 for a, b in zip(rises, rises[1:]))
                            for (start, level), (stop, _) in zip(self.edges, self.edges[1:]):
                                assert stop-start == (2 if not level else 1) or (stop == rises[-1]+3 and level)
                        self.periodic = False
                        self.bursts.append(len(rises))
                        self.scans += 1
                    elif addr == self.base + 8 and p.word(addr) in (2, 3):
                        self.scans += 1
                    elif addr == self.base + 8 and p.word(addr) == 1:
                        self.lines += 1
                    assert not idle
                    p.put(addr, r[b] ^ int(addr == self.corrupt))
                    if addr == self.base + 8:
                        assert not r[b] and self.wait == self.pulses
                        # r5 is used solely for historical scan counts.
                        assert r[SP] == p.sym["ezh_stack"] + (128 if p.reference and "irq_ready" not in p.sym else 0)
                        return
                    continue
                self.loads += 1
                value = p.word(addr)
            elif op == 0:
                value = ins >> 20 if ins & (1 << 18) else self.sample() if a == GPI else r[a]
            elif op == 22:
                value = ((self.burst_sample() if a == GPI else r[a]) & r[b]) | r[ins >> 24]
            elif op == 12 and not ins & (1 << 18):
                value = r[a] | r[b]
            elif op in (6, 8, 12, 13):
                assert ins & (1 << 18)
                imm = ins >> 20
                src = self.burst_sample() if a == GPI else r[a]
                value = {6: src+imm, 8: src-imm, 12: src | imm, 13: src & imm}[op]
            elif op == 14:
                value = r[a] ^ r[b]
            elif op == 16:
                n, combine = (ins >> 24) & 31, ins >> 29
                value = r[b] >> n if ins & (1 << 19) else r[b] << n
                if ins & (1 << 18):
                    assert ins & (1 << 19) and n == 1
                    value |= r[b] << (32 - n)
                assert combine in (0, 2, 3, 4)
                if combine == 4:
                    if self.periodic:
                        assert (d, a, b, n) == (6, 6, 7, 12)
                    else:
                        assert not self.mux and (d, a, b, n) == (5, 6, 1, 12)
                    value += r[a]
                if combine == 2:
                    value |= r[a]
                if combine == 3:
                    value ^= r[a]
            else:
                raise AssertionError(hex(ins))
            r[d] = value & 0xffffffff
            if ins & 512:
                self.z = r[d] == 0
            if d in (GPO, GPD):
                if d == GPO and self.mux and self.half in (2, 3) and not r[GPO] & 1:
                    self.launch = self.cycles
                self.pads()
        raise AssertionError("EZH did not complete")
