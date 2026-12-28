#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Exercise PA6 GPIO SWD/JTAG timing in the ELF-matched BIN.

One tick per executed instruction plus independent GPIO and CTIMER delays.
This tests ordering and unsigned timer arithmetic, not LPC55S69 bus latency.
"""
from itertools import product
from pathlib import Path
import sys

from unicorn import UC_HOOK_CODE
from mcu_link_pa6_test import BUF, GPIO, TIMER, Probe, bits


class TimedGPIO(Probe):
    def __init__(self, build):
        self.timed = False
        super().__init__(build)
        assert self.gpio_fast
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
                if self.low_at is not None and not self.latch & 1:
                    # Earliest sample at read issue. Targets can take up to
                    # the requested half-period to supply the modeled bit.
                    elapsed = self.ticks - self.low_at
                    self.sense.append(elapsed)
                    assert elapsed >= self.half, (elapsed, self.half)
                self.ticks += self.gpio_delay
        super().read(cpu, access, addr, size, value, user)

    def write(self, cpu, access, addr, size, value, user):
        before = self.latch & 1
        if self.timed:
            self.ticks += self.gpio_delay
        super().write(cpu, access, addr, size, value, user)
        if not self.timed:
            return
        after = self.latch & 1
        if addr == GPIO + 0x2180 and not after:
            self.low_at = self.ticks
        if before != after:
            if after:
                self.lows.append(self.ticks - self.low_at)
                self.high_at = self.ticks
            else:
                self.highs.append(self.ticks - self.high_at)

    def run_frame(self, hz, swd, gpio_delay, timer_delay):
        self.half = 50000000 // hz
        self.gpio_delay, self.timer_delay = gpio_delay, timer_delay
        self.trace, self.samples = [], []
        self.lows, self.highs, self.sense = [], [], []
        self.low_at = None
        assert self.call("probex_swd_start" if swd else "probex_board_debug_pins_acquire", hz)
        # Cross the 32-bit TC boundary early in every frame.
        self.ticks = (self.ticks | 0xffffffff) + (1 << 32) - 2 * self.half
        epoch = self.ticks >> 32
        self.timed = True
        if swd:
            data = 0x93aa55c3
            self.samples = [0]*9 + [4, 0, 0] + [v << 2 for v in bits(data, 32)] + [data.bit_count() % 2 << 2, 0]
            assert self.call("probex_swd_exchange", 2, BUF, BUF + 4, 0)
            assert self.word(BUF) == data and self.word(BUF + 4) & 255 == 1
            clocks, samples = 54, 36
        else:
            clocks = samples = 41
            tdo = 0x1a55aa51346
            self.cpu.mem_write(BUF, bytes([0xe4]) * 11)
            self.samples = [v << 3 for v in bits(tdo, clocks)]
            assert self.call("probex_board_jtag_execute", BUF, BUF+16, clocks, self.half, hz)
            assert self.cpu.mem_read(BUF+16, 6) == tdo.to_bytes(6, 'little')
            assert [x for x, _ in self.trace] == [i % 4 for i in range(clocks)]
        self.timed = False
        assert self.ticks >> 32 == epoch + 1 and not self.latch & 1
        assert len(self.sense) == samples
        assert len(self.lows) == len(self.highs) == len(self.trace) == clocks
        assert min(self.lows + self.highs) >= self.half
        return min(self.lows), min(self.highs), min(self.sense)


if __name__ == "__main__":
    p = TimedGPIO(Path(sys.argv[1]))
    delays = (0, 2, 4, 8)
    for hz, swd in product((100000, 500000, 1000000), (True, False)):
        rows = [p.run_frame(hz, swd, g, t) for g, t in product(delays, repeat=2)]
        print("SWD" if swd else "JTAG", hz, "Hz modeled minimum low/high/sample ticks",
              *map(min, zip(*rows)))
    print("PASS  GPIO SWD/JTAG, 96 frames, 16 MMIO delay pairs, CTIMER wrap in every frame")
