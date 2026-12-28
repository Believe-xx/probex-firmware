#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Run the PA6 BIN with simulated FC3, DMA linked descriptors, IRQs and USB.
The fixture injects decoded bytes. It cannot qualify a physical UART or USB host.
"""
from pathlib import Path
from struct import pack, unpack, unpack_from
import sys

from mcu_link_pa6_test import (Probe, UART, IOCON, TIMER, UC_HOOK_MEM_READ,
                               UC_HOOK_MEM_WRITE, UC_HOOK_CODE)
import pa6_apv2 as ap

FC, DMA, PAD = 0x40089000, 0x40082000, IOCON + 12
XFER, MASK = DMA + 0x488, 1 << 8
ERR, A, B = DMA + 0x40, DMA + 0x58, DMA + 0x60
SIZE, BLOCK = 32768, 512


class Capture(Probe):
    def __init__(self, build, **kw):
        super().__init__(build, revision=1, **kw)
        assert self.word(self.sym["__Vectors"] + 17*4) == self.sym["DMA0_IRQHandler"] | 1
        self.flags = dict.fromkeys((ERR, A, B, FC+8, FC+0xe04), 0)
        for addr in self.flags:
            self.cpu.hook_add(UC_HOOK_MEM_READ, self.read_flag, begin=addr, end=addr)
            self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.clear_flag, begin=addr, end=addr)
        self.cpu.hook_add(UC_HOOK_MEM_READ, lambda *_: self.put(FC+0xff8, self.word(FC+0xff8) | 16),
                          begin=FC+0xff8, end=FC+0xff8)
        self.speed = 2
        self.interrupt(1 << 31, 1 << 26)
        self.poll()
        self.descriptor(0x100)
        self.descriptor(0x200)
        self.setup(0, 9, 1)
        self.transfer(1)
        self.poll()
        assert self.control(1, pack("<BBBH", 2, 2, 0, 8180))[:2] == bytes([2, 0])
        self.sid = 0

    def read_flag(self, c, a, addr, *_):
        self.put(addr, self.flags[addr])

    def clear_flag(self, c, a, addr, n, value, _):
        self.flags[addr] &= ~value

    def cmd(self, op, arg=None, status=0):
        reply = self.control(0x11, pack("<BI", op, self.sid if arg is None else arg), 3, status)
        if status:
            assert not reply
            return
        version, code, flags, state, sid, baud, offset, more, size = unpack_from("<4B5I", reply)
        assert (version, code, size) == (1, op, SIZE)
        assert len(reply) == 24 or op == 2 and len(reply) <= 4120
        if op == 0:
            assert baud == 9600000
        elif op == 1:
            assert sid and sid != self.sid and baud == arg and not offset and not flags
            self.sid = sid
        else:
            assert self.sid == sid
        return flags, state, offset, more, reply[24:]

    def start(self, baud):
        assert self.cmd(1, baud) == (0, 1, 0, 0, b"")
        assert self.word(PAD) & 15 == 1
        assert self.word(0x40000388) & 255 == 1 and self.word(0x400002bc) & 7 == 3
        assert self.word(FC+0xff8) & 7 == 1 and self.word(FC) & 0x8fd == 5
        assert self.word(FC+0xe00) & 0x3003 == 0x2002 and self.word(FC+0xe08) & 0xf0002 == 2
        assert 48000000 == (self.word(FC+0x28)+1)*(self.word(FC+0x20)+1)*baud
        assert self.word(0x40006748) == MASK
        assert self.word(DMA) == 1 and self.word(DMA+0x480) == 1
        assert self.word(DMA+0x20) == self.word(DMA+0x48) == MASK
        assert self.word(0xe000e100) & 2
        table = self.word(DMA+8)
        assert not table % 512
        self.pos = 0
        self.load(table + 16*8)
        assert self.word(XFER) == self.cfg | 4

    def load(self, addr):
        assert addr % 16 == 0
        self.cfg, src, end, self.link = unpack("<4I", self.cpu.mem_read(addr, 16))
        assert src == FC+0xe30
        assert self.cfg == ((BLOCK-1) << 16) | 0x4003 | (32 if self.pos & BLOCK else 16)
        self.dst = end + 1 - BLOCK
        assert self.dst == self.sym["ring"] + self.pos % SIZE

    def feed(self, data, irq=True):
        assert self.word(PAD) & 15 == 1 and self.word(FC) & 1
        while data:
            offset = self.pos % BLOCK
            n = min(len(data), BLOCK-offset)
            self.cpu.mem_write(self.dst + offset, data[:n])
            self.pos += n
            data = data[n:]
            if not self.pos % BLOCK:
                self.flags[A if self.cfg & 16 else B] |= MASK
                self.load(self.link)
                if irq:
                    self.call("DMA0_IRQHandler")
            self.put(XFER, (self.cfg & 0xffff) | (BLOCK-1-self.pos % BLOCK) << 16)

    def released(self):
        assert not self.word(FC) & 1 and not self.word(FC+0xe00) & 0x2000
        assert self.word(DMA+0x28) == self.word(DMA+0x50) == self.word(0x40006750) == MASK
        assert not self.word(PAD) & 15


def functional(build):
    p = Capture(build)
    p.cmd(0)
    for rate in (0, 9999, 7000000, 10000000, 20000000):
        p.cmd(1, rate, 2)
        assert not p.word(PAD) & 15
    assert p.call("probex_swd_start", 1000000)
    p.start(8000000)
    p.cmd(1, 8000000, 4)
    p.cmd(2, p.sid + 1, 3)
    assert not p.call("probex_wire_arm_jtag_start", 1000000)
    assert not p.call("probex_board_debug_pins_acquire", 1000000)
    for transport in (1, 5, 6):
        p.control(0x21, pack("<II", transport, 1000000), 0, 7)
        assert p.word(PAD) & 15 == 1
    p.feed(b"X")
    assert p.cmd(2) == (0, 1, 0, 0, b"X")
    position = 1
    for n in (510, 1, 512, 8195, 8191, SIZE, 1789):
        data = bytes((i * 37 + i//251) & 255 for i in range(n))
        p.feed(data)
        assert p.cmd(3) == (0, 1, position, n, b"")
        while data:
            chunk, data = data[:4096], data[4096:]
            assert p.cmd(2) == (0, 1, position, len(data), chunk)
            position += len(chunk)
    p.feed(b"tail")
    assert p.cmd(4) == (0, 2, position, 4, b"")
    assert p.cmd(2) == (0, 2, position, 0, b"tail")
    assert p.cmd(5)[1] == 0
    assert p.word(PAD) & 15 == (15 if p.ezh else 0)
    p.call("probex_swd_stop")
    p.released()
    p.cmd(2, status=3)
    assert p.call("probex_wire_arm_jtag_start", 1000000)
    p.cmd(1, 8000000, 7)
    p.call("probex_board_debug_pins_release")
    p.start(9600000)
    p.feed(bytes(BLOCK))
    current = p.word(XFER)
    p.put(XFER, 0x3ff4013)
    assert p.cmd(2) == (0, 1, 0, 0, bytes(BLOCK))
    p.put(XFER, current)
    p.cmd(5)
    p.start(9600000)
    p.feed(bytes(SIZE + 1))
    assert p.cmd(2) == (1, 1, SIZE+1, 0, b"")
    p.feed(b"ok")
    p.flags[FC+8] = 1 << 13
    assert p.cmd(2) == (3, 1, SIZE+1, 0, b"ok")
    p.flags[ERR] |= MASK
    p.call("DMA0_IRQHandler")
    assert p.cmd(3)[0] == 7
    p.cmd(5)
    p.start(8000000)
    p.feed(bytes(1024), irq=False)
    p.call("DMA0_IRQHandler")
    assert p.cmd(2)[0] == 5
    p.cmd(5)
    p.start(8000000)
    # Simulate a long-running capture just before the 4 GiB wire offset wrap.
    p.put(p.sym["completed"], -SIZE)
    p.put(p.sym["consumed"], -SIZE)
    p.feed(bytes(SIZE))
    for i in range(0, SIZE, 4096):
        assert p.cmd(2) == (0, 1, (i-SIZE) & 0xffffffff, SIZE-i-4096, bytes(4096))
    p.feed(b"z")
    assert p.cmd(2) == (0, 1, 0, 0, b"z")
    p.flags[FC+0xe04] |= 2
    assert p.cmd(3)[0] == 1
    p.interrupt(1 << 31, 1 << 26)
    p.poll()
    p.released()
    p = Capture(build)
    p.start(8000000)
    assert p.control(1, pack("<BBBH", 2, 2, 0, 8180))[:2] == bytes([2, 0])
    p.released()
    p.cmd(2, status=3)
    p = Capture(build, vcom=False)
    p.start(9600000)
    p.cmd(5)
    Capture(build, debug=False).cmd(1, 8000000, 13)
    print("PASS  SWO CAPS, rates, DMA chain, wrap, overrun, errors, JTAG exclusion, STOP/drain, reset, J4/J5")

class Concurrent(Capture):
    """Count M33 instructions at 1.5 cycles each and overlap EZH execution.
    Charge command handoffs separately. Inject FC0 and FC3 traffic during
    the scan. Ignore host scheduling, exception entry and AHB contention.
    """
    timed = False

    def __init__(self, build, baud, synthetic=False):
        super().__init__(build)
        self.setup(0x21, 0x20, 0, 1, 7)
        self.transfer(0, pack("<IBBB", 3000000, 0, 0, 8))
        self.transfer(1)
        self.setup(0x21, 0x22, 1, 1)
        self.transfer(1)
        assert (self.word(UART+0x20)+1)*(self.word(UART+0x28)+1) == 16
        self.peak_usb = 0
        self.synthetic = synthetic
        self.baud = 20000000 if synthetic else baud
        if baud:
            self.start(baud)
        self.rx, self.tx = bytearray(), bytearray()
        self.uart_bytes = self.returned = self.busy = self.instructions = 0
        self.pub = None
        self.cpu.hook_add(UC_HOOK_CODE, self.count)
        self.worker.hook_add(UC_HOOK_CODE, self.step)
        if self.ezh:
            a = self.ezh.base + 8
            self.worker.hook_add(UC_HOOK_MEM_WRITE, self.job, begin=a, end=a)
        self.cpu.hook_add(UC_HOOK_MEM_READ, self.receive, begin=UART+0xe30, end=UART+0xe30)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.transmit, begin=UART+0xe20, end=UART+0xe20)
        self.cpu.ctl_flush_tb()
        self.worker.ctl_flush_tb()
        self.epoch = self.ticks
        self.next_byte = self.epoch + self.hz // 300000
        self.timed = True

    def interrupt(self, *args):
        if not self.timed:
            return super().interrupt(*args)
        before = self.busy
        super().interrupt(*args)
        self.peak_usb = max(self.peak_usb, self.busy-before)

    def count(self, *_):
        self.busy += 1

    def step(self, *_):
        if not self.timed: return
        self.instructions += 1
        self.ticks += 1 + (self.instructions & 1)
        if self.baud and self.ticks >= self.next_byte:
            self.pump()

    def job(self, c, a, p, s, value, u):
        if value:
            self.pub = self.ticks

    def read(self, c, a, addr, s, v, u):
        if self.timed and addr == TIMER:
            if c is self.worker:
                if self.ezh and self.ezh.active:
                    old = self.ezh.cycles
                    self.ezh.run()
                    elapsed = self.ezh.cycles-old
                    if elapsed:
                        assert self.pub is not None
                        self.ticks = max(self.ticks, self.pub+elapsed)
                        self.pub = None
                self.ticks += 2
            self.put(TIMER, self.ticks)
            return
        super().read(c, a, addr, s, v, u)

    def service(self, *args):
        if not self.timed: return super().service(*args)
        before = self.busy
        super().service(*args)
        self.ticks += (self.busy-before)*3//2

    def transmit(self, c, a, addr, n, v, u):
        self.tx.append(v & 255)
        self.put(UART+0xe04, 0)

    def receive(self, *_):
        self.put(UART+0xe04, 0x20)

    def drain_cdc(self):
        self.call("cdc_uart_bridge_poll", 0)
        if self.word(self.sym["list"]+7*8) & (1 << 31):
            self.rx.extend(self.transfer(7))

    @staticmethod
    def trace_data(start, end):
        return bytes((i * 23 ^ i >> 7) & 255 for i in range(start, end))

    def pump(self):
        elapsed = self.ticks-self.epoch
        self.feed(self.trace_data(self.pos, elapsed*self.baud//(10*self.hz)))
        while self.uart_bytes < elapsed*300000//self.hz:
            i = self.uart_bytes
            if i % 128 == 0:
                self.drain_cdc()
                self.transfer(8, bytes((j ^ 85) & 255 for j in range(i, i+128)))
            self.put(UART+0xe30, i & 255)
            self.put(UART+0xe04, 0x60)
            self.call("FLEXCOMM0_IRQHandler")
            self.uart_bytes += 1
        self.next_byte = self.epoch + ((self.uart_bytes+1)*self.hz+299999)//300000

    def drain(self):
        flags, _, pos, more, data = self.cmd(2)
        assert flags == 0 and pos == self.returned
        self.returned += len(data)
        assert data == self.trace_data(pos, self.returned)
        return more

    def bench(self, count, runs):
        hz = self.rates[-1]
        scan = 0
        for _ in range(runs):
            before = self.ticks
            ap.block(self, False, False, 0x20000000, count, hz=hz)
            elapsed = self.ticks-before
            scan += elapsed
            assert self.pub is None and elapsed >= len(self.trace)*self.hz//hz
            if self.baud:
                self.pump()
                while self.drain():
                    pass
        duration = self.ticks-self.epoch
        cost = (self.busy*1.5)/duration
        self.timed = False
        if self.baud:
            self.pump()
            self.cmd(4)
            while self.drain():
                pass
            assert self.pos == self.returned == duration*self.baud//(10*self.hz)
            for _ in range(3):
                self.drain_cdc()
            assert self.rx == bytes(i & 255 for i in range(self.uart_bytes))
            assert self.tx == bytes((i ^ 85) & 255 for i in range(self.uart_bytes))
            assert self.uart_bytes == duration*300000//self.hz
            self.cmd(5)
        label = "synthetic DMA only 2 MB/s" if self.synthetic else f"SWO {self.baud/1e6:g} Mbps"
        print(f"PASS  SWD {hz/1e6:g} MHz APv2 {runs}x{4*count} B avg scan {scan*1e3/self.hz/runs:.3f} ms, "
              f"with reads {duration*1e3/self.hz/runs:.3f} ms, {runs*4*count*self.hz/duration/1000:.1f} kB/s, "
              f"{label} {self.returned} B, VCOM {self.uart_bytes} B/dir, "
              f"CPU0 counted work {cost:.1%}, peak USB IRQ {self.peak_usb} insns")


if __name__ == "__main__":
    build = Path(sys.argv[1])
    functional(build)
    for baud in (0, 8000000, 9600000):
        p = Concurrent(build, baud)
        if p.ezh:
            p.bench(256, 6 if p.burst else 2)
    if p.burst:
        # Bypass the receiver only for downstream stress. START still
        # uses 9.6 Mbaud. A 20 Mbaud START must fail in functional().
        Concurrent(build, 9600000, synthetic=True).bench(256, 3)
