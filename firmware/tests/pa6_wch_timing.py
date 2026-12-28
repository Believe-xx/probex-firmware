#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""SDI timing sensitivity of a PA6 BIN, not a cycle-accurate emulator.

Use one tick per CPU1 instruction plus configurable GPIO and CTIMER stalls.
The V003 case uses a fixed external zero width, independent of the host.
See ports/lpc55s69/WCH-validation.zh-CN.md for sources and limitations.
"""
from itertools import product
from pathlib import Path
import sys

from unicorn import UC_HOOK_CODE

from mcu_link_pa6_test import BUF, GPIO, TIMER, Probe
from pa6_wch import IO, TX, msb


class TimedProbe(Probe):
    def __init__(self, build, revision=0):
        self.timed = False
        super().__init__(build, revision=revision)
        self.worker.hook_add(UC_HOOK_CODE, self.instruction)

    def instruction(self, *_):
        self.ticks += 1

    def read(self, cpu, access, addr, size, value, user):
        if self.timed:
            if addr == TIMER:
                self.ticks += self.timer_delay
                self.put(TIMER, self.ticks)
                return
            if addr == GPIO + 0x2100:
                self.ticks += self.gpio_delay
                self.samples = [IO if self.ticks >= self.high_at else 0]
                if not self.latch & TX and self.read_pending:
                    self.sense.append(self.ticks - self.starts[-1])
                    self.read_pending = False
        super().read(cpu, access, addr, size, value, user)

    def write(self, cpu, access, addr, size, value, user):
        if self.timed:
            self.ticks += self.gpio_delay
            if addr == GPIO + 0x2200 and value & TX:
                self.enable = self.ticks
            if addr == GPIO + 0x2380 and value & IO:
                assert self.ticks >= self.high_at
                self.turnaround.append(self.ticks - self.enable)
                self.starts.append(self.ticks)
            if addr == GPIO + 0x2280 and value & TX:
                self.ends.append(self.ticks)
                index = len(self.ends) - 10
                self.read_pending = self.reply is not None and index >= 0
                self.high_at = self.ticks + self.rise
                if self.read_pending and not self.reply[index]:
                    self.high_at = max(self.high_at, self.starts[-1] + self.zero + self.rise)
                self.rises.append(self.high_at)
        super().write(cpu, access, addr, size, value, user)

    def frame(self, addr, word, read, t, rise):
        self.starts, self.ends, self.rises, self.sense, self.turnaround = [], [], [], [], []
        self.reply = msb(word, 32) if read else None
        self.read_pending = False
        self.high_at = 0
        self.rise = rise
        self.zero = self.hz * 8 // 10000000 if t == self.hz / 8000000 else 7*t
        self.timed = True
        assert not self.call("probex_wch_sdi_frame", addr, word if not read else 0, BUF if read else 0, 0)
        self.timed = False
        assert len(self.starts) == len(self.ends) == 41
        if read:
            assert len(self.sense) == 32
            assert self.word(BUF) == word, (hex(self.word(BUF)), self.sense)
        assert self.ticks - self.rises[-1] >= 18*t
        assert not self.dir & IO and not self.latch & TX
        bits = [1] + msb(addr, 7) + [int(not read)] + ([1]*32 if read else msb(word, 32))
        low = [b-a for a, b in zip(self.starts, self.ends)]
        gaps = [a-b for a, b in zip(self.starts[1:], self.rises)]
        return ([v for v, bit in zip(low, bits) if bit],
                [v for v, bit in zip(low, bits) if not bit], gaps, self.sense, self.turnaround)


def sweep(p, hz, rise):
    t = p.hz / hz
    assert not p.call("probex_wch_sdi_start", hz)
    rows = [[], [], [], [], []]
    delays = product(range(9), repeat=2) if hz >= 5000000 else (
        (0, 0), (2, 2), (4, 4), (6, 6), (8, 8), (1, 4), (2, 8), (4, 8))
    for gpio, timer in delays:
        p.gpio_delay, p.timer_delay = gpio, timer
        for addr, word, read in [(0x55, 0xaaaaaaaa, False), (0x7c, 0x00010403, True),
                                 (0x11, 0x004c0c82, True)]:
            for row, values in zip(rows, p.frame(addr, word, read, t, rise)):
                row.extend(values)
    short, long, gaps, sense, turnaround = rows
    ns = 1000000000 / p.hz
    print(f"{hz:7} Hz rise={ns*rise} ns, low1={ns*min(short)}..{ns*max(short)} ns, "
          f"low0={ns*min(long)}..{ns*max(long)} ns, "
          f"gap={min(gaps)/t:.2f}..{max(gaps)/t:.2f}T, sample={ns*min(sense)}..{ns*max(sense)} ns, "
          f"TX to DIRSET={ns*min(turnaround)}..{ns*max(turnaround)} ns")
    assert min(turnaround) >= p.hz // 10000000
    assert t < min(short) and max(short) + rise < 4*t
    assert 6*t < min(long) and max(long) + rise < 64*t
    assert t < min(gaps) and max(gaps) < 16*t
    assert max(short) + rise < min(sense) and max(sense) < p.zero
    p.call("probex_wch_sdi_stop")


if __name__ == "__main__":
    for revision in (0, 1):
        probe = TimedProbe(Path(sys.argv[1]), revision)
        if revision and not probe.experimental:
            break
        print(f"SDI timer clock {probe.hz} Hz")
        for reference in (5000000, 8000000, 4000000, 2000000, 1000000, 500000, 100000):
            sweep(probe, reference, 0)
        sweep(probe, 8000000, probe.hz // 25000000)
    print("PASS  SDI instruction/MMIO sensitivity, 41 slots and fixed 800 ns target zero at 8 MHz")
