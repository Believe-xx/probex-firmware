# SPDX-License-Identifier: BSD-3-Clause
"""PA6 WCH wire vectors driven through the actual USB endpoints and CPU1."""
from struct import pack, unpack
from mcu_link_pa6_test import BUF, IOCON

CPBR, OUTEN, DMSTATUS = 0x11538403, 0x5aa50400, 0x00000382
IO, TX = 4, 1 << 28


def msb(value, count):
    return [(value >> i) & 1 for i in reversed(range(count))]


def configure(p, kind, hz, error=0):
    reply = p.control(0x21, pack("<II", kind, hz), status=error)
    actual, generation, rate = unpack("<III", reply)
    if error:
        assert not actual and not rate and not p.dir & 7 and not p.latch & TX
    else:
        assert actual == kind and generation and rate == hz


def release(p):
    p.control(0x23)
    assert not p.dir & 7 and not p.latch & TX
    assert p.word(IOCON + 8) & 0x30 == 0x20
    p.wch = None


class Sdi:
    """Emulate the target pull-up, SWIO stretching and release at 7T."""

    def __init__(self, p, hz):
        self.t = p.hz / hz
        self.step = min(40, int(self.t / 8))
        self.pulses = []
        self.index = 0
        self.start = self.low_until = 0
        self.reset_rise = 0
        self.stuck_reply = False
        self.idle = True
        self.drop_after = None
        self.abort = False
        self.rise = None
        p.wch = self
        p.trace = []

    def inputs(self, p):
        if self.index == self.drop_after and self.rise is not None and p.ticks - self.rise >= 2*self.t:
            return 0
        if not self.idle or p.ticks < self.low_until:
            return 0
        return IO

    def edge(self, p, old, old_dir):
        assert not p.dir & 3
        if p.latch & TX and not old & TX:
            assert p.word(IOCON + 8) & 0x30 == 0x30, "SDI handoff needs the P0_2 keeper"
            assert self.inputs(p), "U4 enabled on a busy line"
        if p.dir & IO:
            assert not p.latch & IO, "SDI must never drive SWIO high"
        if self.abort:
            return
        if (p.dir ^ old_dir) & IO:
            if p.dir & IO:
                assert p.ticks >= self.low_until and self.idle
                assert self.index < len(self.pulses), self.index
                self.start = p.ticks
                pulse, stretch, first = self.pulses[self.index]
                if self.rise is not None:
                    gap = self.start - self.rise
                    assert gap >= (18 if first else 1)*self.t, (self.index, gap, self.t)
                    if not first:
                        assert gap < 16*self.t, (self.index, gap, self.t)
                if stretch:
                    self.low_until = self.start + (70 if self.stuck_reply else 7)*self.t
                self.index += 1
            else:
                pulse = self.pulses[self.index-1][0]
                width = p.ticks - self.start
                if pulse == 512:
                    assert 512*self.t <= width < 513*self.t
                    self.low_until = p.ticks + self.reset_rise*self.t
                elif pulse:
                    assert self.t < width < 2*self.t, (self.index, width, self.t)
                else:
                    assert 7*self.t <= width < 8*self.t, (self.index, width, self.t)
                self.rise = max(self.low_until, p.ticks)

    def frame(self, addr, value, write=False, bypass=False):
        header = [0] if bypass else [1] + msb(addr, 7) + [int(write)]
        self.pulses += [(v, False, i == 0) for i, v in enumerate(header)]
        self.pulses += [(v if write else 1, not write and not v, False) for v in msb(value, 32)]

    def attach(self, p, hz, bypass=True, cpbr=CPBR):
        self.pulses.append((512, False, True))
        self.frame(0x7e, OUTEN, True)
        self.frame(0x7d, OUTEN, True)
        self.frame(0x7c, cpbr)
        self.frame(0x7c, cpbr if bypass else 0, bypass=True)
        if bypass:
            self.frame(0x7e, 0x400)
            self.frame(0x7e, OUTEN, True)
            self.frame(0x7e, 0x5aa50000, True, True)
            self.frame(0x7e, 0)
            self.frame(0x7e, OUTEN, True)
            self.frame(0x7e, 0x400)
        configure(p, 5, hz)
        assert p.control(0x22)[:3] == bytes([1, 5, 7 if bypass else 4])
        self.verify(p)

    def verify(self, p):
        assert self.index == len(self.pulses), (self.index, len(self.pulses))
        assert not p.trace and not p.dir & 7 and not p.latch & TX


class Rv:
    """Compare MSB-first slots, handoff, parity and START/STOP."""

    def __init__(self, p, hz, narrow=False):
        self.half = p.hz // (2 * hz)
        self.narrow = narrow
        self.step = self.half // 10
        self.lines, self.samples, self.markers = [], [], []
        self.edge_time = None
        p.wch = self
        p.trace = []

    def inputs(self, p):
        i = len(p.trace) - 1
        if i < 0 or p.latch & TX:
            return IO
        if p.latch & 1:
            assert self.edge_time is not None
            delay = p.ticks - self.edge_time
            assert delay < self.half
            if self.narrow:
                assert delay < self.half // 2
            else:
                assert delay >= 3*self.half // 4 and delay > 30
        return IO if self.samples[i] else 0

    def edge(self, p, old, old_dir):
        assert not p.dir & 2
        if p.latch & 1 and not old & 1 and old_dir & 1:
            self.edge_time = p.ticks
        if old & TX and not p.latch & TX and old_dir & 1 and p.dir & 1:
            assert p.word(IOCON + 8) & 0x30 == 0x30, "RVSWD handoff needs the P0_2 keeper"
            assert not p.latch & 1, "U4 release must coincide with falling SWCLK"
        if old & p.latch & 1 and (old ^ p.latch) & IO and p.dir & IO:
            self.markers.append((len(p.trace), int(bool(p.latch & IO))))

    def frame(self, addr, value, write=False, ack=1, corrupt=False, early=False):
        header = msb(addr, 7) + [int(write)]
        slots = header + [sum(header) & 1] + [None]*3 + [0, 1]
        if early and not write:
            slots[-1] = None
        data = msb(value, 32) + [(value.bit_count() & 1) ^ corrupt]
        slots += (data if write else [None]*33) + [None]*3 + [1, 1, 0]
        self.lines += slots
        self.samples += [1]*14 + data + [1] + msb(ack, 2) + [1]*3

    def attach(self, p, hz, cpbr=0, ack=1):
        self.frame(0x7e, OUTEN, True, ack)
        self.frame(0x7d, OUTEN, True, ack)
        self.frame(0x7c, cpbr, ack=ack)
        self.frame(0x11, DMSTATUS, ack=ack)
        configure(p, 6, hz)
        self.verify(p)

    def verify(self, p, released=False):
        actual = [bits >> 1 if drive else None for bits, drive in p.trace]
        assert len(actual) == len(self.lines), (len(actual), len(self.lines))
        for i, (v, ref) in enumerate(zip(actual, self.lines)):
            assert v == ref, (i, v, ref)
        assert self.markers == [(i + bit*53, bit) for i in range(0, len(actual), 53) for bit in (0, 1)]
        if not released:
            assert p.dir & 7 == 5 and p.latch & 5 == 5


def check_wch(p):
    for hz in (100000, 500000, 1000000, 2000000, 4000000, 5000000, 8000000):
        s = Sdi(p, hz)
        s.attach(p, hz)
        s.frame(0x7c, CPBR)
        assert p.control(1, bytes([0x7c]), 4) == pack("<I", CPBR)
        s.frame(0x11, DMSTATUS)
        assert p.control(3, pack("<I", 0x11), 1) == pack("<I", DMSTATUS)
        s.frame(4, 0x89abcdef, True)
        assert not p.control(4, pack("<II", 4, 0x89abcdef), 1)
        s.verify(p)
        release(p)
    print("PASS  SDI seven reference rates, reset, 41/33 slots, U4 low-only drive and SWIO stretching")
    for hz in (100000, 500000, 1000000):
        rv = Rv(p, hz)
        rv.attach(p, hz)
        rv.frame(0x11, DMSTATUS)
        assert p.control(3, pack("<I", 0x11), 1) == pack("<I", DMSTATUS)
        rv.frame(4, 0x81234567, True)
        assert not p.control(4, pack("<II", 4, 0x81234567), 1)
        rv.verify(p)
        release(p)
    print("PASS  RVSWD three clock rates, 52+1 clocks, START/STOP, direction, MSB and even parity")
    check_batches(p)
    check_streams(p)
    check_switch(p)
    check_signatures(p)
    check_faults(p)
    check_cancel(p)


def check_batches(p):
    hz = 2000000
    words = [0x85900000 ^ (i * 0x10023) for i in range(17)]
    payload = pack("<17I", *words)
    for kind, opcode in [(5, 0x40), (6, 0x3f)]:
        for bypass in ([True, False] if kind == 5 else [False]):
            if kind == 5:
                bus = Sdi(p, hz)
                bus.attach(p, hz, bypass, CPBR if bypass else 0x00010401)
            else:
                bus = Rv(p, 1000000)
                bus.attach(p, 1000000)
            assert p.control(1, tunnel=1)[2] == kind
            for body, error in [(pack("<BBH", 4, 0, 0), 2), (pack("<BBH", 4, 1, 1), 9)]:
                assert not p.control(opcode, body, 1, error)
            for write in (False, True):
                for i, value in enumerate(words):
                    if kind == 5:
                        bus.frame(4, value, write, bypass and i > 0)
                    else:
                        bus.frame(4, value, write)
                body = pack("<BBH", 4, write, len(words)) + (payload if write else b"")
                assert p.control(opcode, body, 1) == pack("<H", len(words)) + (b"" if write else payload)
            bus.verify(p)
            release(p)
    print("PASS  SDI/RVSWD batch reads and writes, malformed requests, single/dual CPBR and bypass fallback")


def check_switch(p):
    for chip_id, narrow in ((0x46700010, True), (0x31500010, False)):
        hz = 1000000
        bus = Sdi(p, 8000000)
        bus.attach(p, 8000000)
        assert not p.control(2, pack("<BH", 0x7c, 0), 4, 2)
        # Commit to RVSWD through WCH Direct. Check the chip ID read before
        # SHDWCFGR and CFGR, then exercise the selected sampling point.
        bus.frame(0x7f, chip_id)
        for reg, val in ((0x7e, 0x401), (0x7d, 0x8403)):
            bus.frame(reg, 0x5aa50000 | val, True)
            assert not p.control(2, pack("<BH", reg, val), 4)
        bus.verify(p)
        rv = Rv(p, hz, narrow=narrow)
        rv.attach(p, hz, CPBR, 3)
        assert not p.control(1, bytes([0x7c]), 4, 1)
        rv.frame(4, 0x12345678, ack=3)
        assert p.control(3, pack("<I", 4), 1) == pack("<I", 0x12345678)
        rv.verify(p)
        release(p)
    print("PASS  8 MHz SDI to RVSWD, V407VET6/X315 sampling and CPBR-qualified pull-up ACK")


def check_signatures(p):
    # OpenWCH singleline.c SingleLineDebugIint, after both OUTEN writes.
    s = Sdi(p, 8000000)
    s.attach(p, 8000000, cpbr=0x00010403)
    s.frame(0x11, 0x004c0c82)
    assert p.control(3, pack("<I", 0x11), 1) == pack("<I", 0x004c0c82)
    s.verify(p)
    release(p)
    for bad in (0x00010407, 0x1153ffff):
        s = Sdi(p, 8000000)
        s.pulses.append((512, False, True))
        s.frame(0x7e, OUTEN, True)
        s.frame(0x7d, OUTEN, True)
        s.frame(0x7c, bad)
        configure(p, 5, 8000000, 8)
        s.verify(p)
    rv = Rv(p, 1000000)
    for early in (False, True):
        rv.frame(0x7e, OUTEN, True, ack=3)
        rv.frame(0x7d, OUTEN, True, ack=3)
        rv.frame(0x7c, 0x1153ffff, ack=3, early=early)
        rv.frame(0x11, DMSTATUS, ack=3, early=early)
    configure(p, 6, 1000000, 8)
    rv.verify(p, released=True)
    print("PASS  CH32V003 CPBR 0x00010403 and invalid SDI/RVSWD CPBR with correct parity")


def check_faults(p):
    hz = 1000000
    for kind in (5, 6):
        configure(p, kind, 700000, 2)
    assert not p.control(0x21, pack("<II", 6 | 1 << 8, hz), status=2)
    s = Sdi(p, hz)
    s.idle = False
    configure(p, 5, hz, 8)
    assert not s.index
    for rate, rise in ((hz, 5), (8000000, 2)):
        s = Sdi(p, rate)
        s.reset_rise = rise
        s.pulses.append((512, False, True))
        configure(p, 5, rate, 5)
        s.verify(p)
    s = Sdi(p, hz)
    s.attach(p, hz)
    s.stuck_reply = True
    s.frame(0x11, 0)
    before = s.index
    assert not p.control(3, pack("<I", 0x11), 1, 5)
    assert s.index == before + 10 and not p.dir & IO and not p.latch & TX
    release(p)
    s = Sdi(p, hz)
    s.attach(p, hz)
    s.frame(0x11, 0)
    s.drop_after = s.index + 1
    assert not p.control(3, pack("<I", 0x11), 1, 8)
    assert s.index == s.drop_after and not p.dir & IO and not p.latch & TX
    release(p)
    print("PASS  SDI slow reset rise, stuck reply and late low before U4 takeover stop further pulses")
    s = Sdi(p, hz)
    s.pulses.append((512, False, True))
    s.frame(0x7e, OUTEN, True)
    s.frame(0x7d, OUTEN, True)
    s.frame(0x7c, 0xffffffff)
    configure(p, 5, hz, 8)
    s.verify(p)
    rv = Rv(p, hz)
    for early in (False, True):
        rv.frame(0x7e, OUTEN, True, ack=3)
        rv.frame(0x7d, OUTEN, True, ack=3)
        rv.frame(0x7c, 0xffffffff, ack=3, corrupt=True, early=early)
        rv.frame(0x11, 0xffffffff, ack=3, corrupt=True, early=early)
    configure(p, 6, hz, 8)
    rv.verify(p, released=True)
    rv = Rv(p, hz)
    rv.attach(p, hz)
    rv.frame(4, 0x00000081, corrupt=True)
    assert not p.control(3, pack("<I", 4), 1, 8)
    rv.frame(4, 0x00000081, True, ack=3)
    assert p.control(4, pack("<II", 4, 0x81), 1, 4) == bytes([3])
    for write in (False, True):
        rv.frame(4, 42, write)
        rv.frame(4, 12, write, ack=2)
        body = pack("<BBH", 4, write, 3) + (pack("<III", 42, 12, 3) if write else b"")
        assert p.control(0x3f, body, 1, 8) == pack("<H", 1) + (b"" if write else pack("<I", 42))
    rv.verify(p)
    release(p)
    print("PASS  idle-low and absent SDI, RVSWD parity, BUSY and failed batch prefix with no replay")


def check_cancel(p):
    hz = 1000000
    for kind in (5, 6):
        bus = Sdi(p, hz) if kind == 5 else Rv(p, hz)
        bus.attach(p, hz)
        before = bus.index if kind == 5 else len(p.trace)
        bus.frame(4, 0x81234567, True)
        body = pack("<II", 4, 0x81234567)
        p.transfer(4, pack("<BBHHBB", 1, 0, 1, len(body), 4, 0) + body)
        p.call("cpu0_poll")

        def interrupt():
            if kind == 5:
                if bus.index == before + 17 and p.dir & IO:
                    bus.abort = True
                    return True
                return False
            return len(p.trace) == before + 17 and p.latch & 1

        p.call("cpu1_poll", interrupt_at=interrupt)
        p.poll()
        assert (bus.index if kind == 5 else len(p.trace)) == before + 17
        assert not p.dir & 7 and not p.latch & TX
        p.wch = None
        p.descriptor(0x100)
        p.descriptor(0x200)
        p.setup(0, 9, 1)
        p.transfer(1)
        p.poll()
        assert p.control(1, pack("<BBBH", 2, 2, 0, 8180))[:2] == bytes([2, 0])
    print("PASS  USB reset during SDI and RVSWD writes, pads released and stale reply discarded")


def check_streams(p):
    buf, cs = BUF+1, BUF+256
    busy, cmderr = 0x1000, 0x700
    words = [0x12345678, 0x81023456]
    for sdi in (True, False):
        bus = Sdi(p, 1000000) if sdi else Rv(p, 1000000)
        bus.attach(p, 1000000)
        p.control(1, tunnel=1)
        for write in (False, True):
            for i, word in enumerate(words):
                if sdi:
                    bus.frame(4, word, write, bypass=i > 0)
                else:
                    bus.frame(4, word, write)
                if not sdi or i == 1:
                    bus.frame(0x16, busy)
                    bus.frame(0x16, 0)
            payload = pack("<II", *words)
            p.cpu.mem_write(buf, payload if write else bytes(8))
            assert not p.call("riscv_dtm_direct_data0_stream", 0 if write else buf, buf if write else 0,
                              2, 1, busy, cmderr, 2, cs)
            assert p.word(cs) == 0 and p.cpu.mem_read(buf, 8) == payload
        if not sdi:
            bus.frame(4, words[0])
            bus.frame(5, words[1])
            bus.frame(0x16, 0)
            p.cpu.mem_write(buf, bytes(8))
            assert not p.call("riscv_dtm_rvswd_data1_stream", buf, 0, 1, 0, busy, cmderr, 2, cs)
            assert p.cpu.mem_read(buf, 8) == payload
        for code, result in [(0x200, 0), (busy, 5)]:
            p.cpu.mem_write(buf, b"guard")
            bus.frame(4, words[0])
            bus.frame(0x16, code)
            assert p.call("riscv_dtm_direct_data0_stream", buf, 0, 1, 1, busy, cmderr, 1, cs) == result
            assert p.word(cs) == code and p.cpu.mem_read(buf, 5) == b"guard"
        bus.verify(p)
        release(p)
    print("PASS  SDI/RVSWD DATA0 and RVSWD DATA1, unaligned buffers, ABSTRACTCS poll, CMDERR and timeout")
