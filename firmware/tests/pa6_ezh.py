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
        self.return_ticks = 0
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
        assert bool(val & 64) == (bool(val & 15) and self.half == 2 and pin != 3)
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
        assert not r[GPD] & ~7 and not r[GPO] & ~(15 if self.half == 2 else 7)
        burst = p.word(self.base + 8) in (4, 5)
        clk = p.latch & 1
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
                assert self.half == 2 and p.hz == 150000000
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
        assert self.connected() and p.latch & 1 and self.half == 2
        assert self.edges[-1] == (self.cycles - 1, 1)
        age = self.cycles - self.launch
        self.sample_ages.add(age)
        assert age == 3 or (self.store_interval > 3 and age > 3)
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
        for _ in range(50000):
            if self.pause and len(p.trace) == self.pause and p.latch & 1:
                return
            if self.loop_end and self.pc == self.loop_end:
                if self.repeats:
                    self.repeats -= 1
                    self.pc = self.loop_start
                else:
                    self.loop_end = 0
            address = SRAMX + 4*self.pc
            if self.stream and address >= self.stream:
                assert address < self.stream + 4096*12 + 16 and p.word(self.base + 8) == 5
                if address == self.stream:
                    self.edges = []
                    self.ready = self.cycles
                    self.store_count = 0
                ins = p.word(address)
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
            if self.loop_end:
                assert op not in (1, 2, 4, 21, 26), "unexpected memory or control flow in bit loop"
            if op == 18:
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
                    assert r[a] == self.half and self.half in (13, 19, 25, 38, 50, 75, 100, 150, 500, 750)
                    self.next_beat = self.cycles + r[a]
                    self.pulses += 1
                else:
                    assert ins == 0x12
                continue
            assert cond in (0, 1, 2)
            if cond and self.z != (cond == 1):
                continue
            if op == 26:
                # E_TIGHT_LOOP snapshots both operands. The next instruction
                # executes once. The end pointer is an exclusive byte address.
                self.loop_start = self.pc + 1
                self.loop_end = (r[a] - SRAMX) // 4
                self.repeats = r[b]
                assert not r[a] & 3 and self.loop_start < self.loop_end < len(self.code)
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
                    target = self.stream if a == 6 else SRAMX + p.sym["stream_return"] - p.sym["pa6_ezh_image"]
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
            elif op == 2 and not ins & (1 << 18):
                # E_STRB_POST. Separate code/data slaves. Model the service
                # interval, not an extra blocking read latency per store.
                assert ins & (1 << 19) and ins & (1 << 10) and ins >> 24 == 1
                if self.mux:
                    assert p.word(self.base + 8) == 5 and a == 5 and b in (4, GPO)
                    assert r[a] == SRAMX + 0x2000 + self.store_count and self.store_count < 4096
                    stall = max(0, self.ready - self.cycles)
                    self.stream_stalls += stall
                    self.cycles += stall
                    self.ready = self.cycles + self.store_interval
                    self.store_count += 1
                else:
                    assert not r[GPD] and a == 6 and self.base+36 <= r[a] < self.base+38
                p.cpu.mem_write(r[a], bytes([(r[b] & 255) ^ int(r[a] == self.corrupt)]))
                r[a] += 1
                self.stores += 1
                continue
            elif op in (1, 2):
                self.cycles += self.memory_wait
                assert ins & (3 << 18) == 1 << 18
                addr = r[a] + (ins >> 24) * 4
                assert self.base <= addr < self.base + 820 and not addr & 3
                if op == 2:
                    self.stores += 1
                    if addr == self.base + 8 and p.word(addr) in (4, 5):
                        stream = p.word(addr) == 5
                        rises = [cycle for cycle, level in self.edges if level]
                        assert 1 <= len(rises) <= (4096 if stream else 64)
                        if stream:
                            assert self.store_count in (0, len(rises))
                        if not stream or self.store_interval <= 3:
                            assert all(b-a == 3 for a, b in zip(rises, rises[1:]))
                            for (start, level), (stop, _) in zip(self.edges, self.edges[1:]):
                                assert stop-start == (2 if not level else 1) or (stop == rises[-1]+3 and level)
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
                assert combine in (0, 2, 3)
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
                if d == GPO and self.mux and self.half == 2 and not r[GPO] & 1:
                    self.launch = self.cycles
                self.pads()
        raise AssertionError("EZH did not complete")
