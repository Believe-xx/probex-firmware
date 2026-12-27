# SPDX-License-Identifier: BSD-3-Clause
"""PA6 timing experiments. No USB access, flash or board interaction."""
from dataclasses import dataclass
from pathlib import Path
from random import Random
import tempfile

from pa6_ezh_packed import Deadline, Engine, GPO, Pages, Timing, assemble, stage

NS = 1000 / 150
GPD = 9
SET, CLR = 0x4008e200, 0x4008e280


@dataclass(frozen=True)
class Translator:
    # Nexperia 74LVC[1,2]T45, -40..85 C, A=3.3 V, B=VTref.
    # U3 CLK and U4/U5 data. Units ns. No target, board, MCU or cable.
    clk_fall: tuple
    clk_rise: tuple
    rx: tuple
    off_b: float
    on_a: float
    on_b: float
    off_a: float = 7.3


PATH = {
    "1.8": Translator((2.0, 12.6), (2.1, 15.5), (1.7, 7.2), 16.5, 23.6, 21.1),
    "3.3": Translator((0.8, 5.0), (0.8, 5.6), (0.7, 5.6), 8.6, 13.6, 12.3),
}


def aperture(phase, margin):
    # Use both neighbors. A sample past the next launch needs a *minimum*
    # path delay, even on the fastest polarity, to avoid reading the next bit.
    return (phase-3)*NS + margin, phase*NS - margin


def choose_phase(phases, fastest, slowest, margin):
    """Given measured bounds, return the best worst-case sample or reject."""
    if not (0 <= fastest <= slowest and margin >= 0):
        return None
    valid = []
    for phase in phases:
        start, end = aperture(phase, margin)
        room = min(fastest-start, end-slowest)
        if room > 0:
            valid.append((room, phase))
    return max(valid)[1] if valid else None


def budget():
    # A phase only covers the eye, not output setup or the U4 turnaround.
    assert choose_phase((2, 4, 5), 6.5, 15.6, 1) is None
    assert choose_phase((2, 4, 5), 8.7, 24.8, 1) == 4
    assert choose_phase((2, 4, 5), 15, 31, 1) == 5
    assert choose_phase((3, 4, 5), 2, 18, 1) == 3
    assert choose_phase((3, 4, 5), 9, 28, 1) is None
    assert choose_phase((3, 4, 5), 0, 0, 1) is None
    assert choose_phase((3, 4, 5), 24, 10, 1) is None
    for voltage, path in PATH.items():
        for name, clk in (("TDO", path.clk_fall), ("SWD", path.clk_rise)):
            lo, hi = (clk[i]+path.rx[i] for i in (0, 1))
            start, end = aperture(4, 1)
            extra = (f"{start-lo:.2f}..{end-hi:.2f} ns" if start-lo < end-hi else "no common window")
            print(f"BUDGET {voltage} V {name} translators {lo:.2f}..{hi:.2f} ns, "
                  f"allowable extra at 4 ticks with 1 ns margins: {extra}")
        # U3 and U4 share A->B propagation limits for both polarities.
        # Sweep both duty cycles. Independent extrema are conservative,
        # especially for two channels on the same U3.
        data_min = min(path.clk_fall[0], path.clk_rise[0])
        data_max = max(path.clk_fall[1], path.clk_rise[1])
        for lead in (1, 2):
            setup = lead*NS + path.clk_rise[0] - data_max
            hold = (3-lead)*NS + data_min - path.clk_rise[1]
            high = (3-lead)*NS + path.clk_fall[0] - path.clk_rise[1]
            low = lead*NS + path.clk_rise[0] - path.clk_fall[1]
            assert (min(setup, hold, high, low) > 0) == (voltage == "3.3")
            print(f"BUDGET {voltage} V data lead {lead} ticks, before target/board skew "
                  f"setup {setup:.2f} hold {hold:.2f} high {high:.2f} low {low:.2f} ns")


class Jtag(Engine):
    def __init__(self, samples, seed, delays, timing):
        super().__init__("duplex", samples, timing, seed)
        self.delays = delays
        self.taken = []

    def gpi(self):
        # Slot zero represents an already low TCK and preloaded first
        # TDO. Later launches are actual falling edges of this kernel.
        i = len(self.lows)
        while i >= 0:
            edge = self.lows[i-1] if i else 0
            if (self.tick-edge)*NS >= self.delays[i]:
                break
            i -= 1
        self.taken.append((self.tick, i))
        bit = self.samples[i] if i >= 0 else 1
        return (0xb7 & ~8) | (bit << 3)


def jtag(code, clocks, delays, phase, dma=True, timing=None):
    rng = Random(0xeca1 + clocks)
    symbols = [rng.randrange(4) for _ in range(clocks)]
    samples = [rng.randrange(2) for _ in range(clocks)]
    seed, backing = stage("duplex", symbols)
    timing = timing or Timing(dma_word=3, overlap=12)
    engine = Jtag(samples, seed, delays, timing)
    if dma:
        pages = Pages("duplex", backing, timing)
        result = engine.run(code["late" if phase == 4 else "duplex"], pages, clocks)
        assert pages.turns == (clocks-1)//48
    else:
        engine.ram = bytearray().join(backing)[:8*((clocks+2)//3)]
        engine.run(code["late_linear" if phase == 4 else "linear"], None, clocks)
        result = [(engine.ram[8*(i//3)+(0, 2, 3)[i%3]] >> 3) & 1 for i in range(clocks)]
    if phase > 3:
        # Dropping the initial stale sample occurs only once, never per page.
        # The 5-tick variant reuses the original 2-tick kernel one bit late.
        if phase == 5:
            engine.step(0x12)
        for ins in code["drain"]:
            engine.step(ins)
        result = result[1:] + [(engine.r[5] >> 3) & 1]
    rise = 2 if phase == 4 else 1
    assert engine.rises == list(range(rise, 3*clocks, 3))
    assert engine.lows == list(range(3, 3*clocks, 3)) and engine.r[GPO] & 1
    assert engine.output == symbols
    taken = engine.taken[-clocks:]
    assert all(when == i*3+phase for i, (when, _) in enumerate(taken))
    wrong = sum(i != actual for i, (_, actual) in enumerate(taken))
    errors = sum(a != b for a, b in zip(samples, result))
    assert len(result) == clocks and errors <= wrong
    return wrong, errors


def check_jtag(code):
    for phase in (2, 4, 5):
        lo, hi = aperture(phase, 0)
        for dma in (False, True):
            for n in (1, 2, 3, 5, 6, 7, 47, 48, 49, 95, 96, 97, 4097, 32708):
                delays = [max(1, lo+0.1) if i & 1 else hi-0.1 for i in range(n)]
                assert jtag(code, n, delays, phase, dma) == (0, 0)
        assert jtag(code, 257, [hi+0.1]*257, phase)[1]
        if lo > 0:
            assert jtag(code, 257, [lo-0.1]*257, phase)[1]
        print(f"PASS  JTAG phase {phase}, dual DMA and linear, 1..32708 clocks, "
              "first/last, guards on both sides of aperture")
    for voltage, path in PATH.items():
        # Sweep both extra delays at both voltages. A short link can
        # return the next bit too early. These are not board measurements.
        for extra in (5, 8):
            delays = [path.clk_fall[i%2]+path.rx[i%2]+extra for i in range(32708)]
            slips, errors = jtag(code, 32708, delays, 4)
            assert bool(slips) == bool(errors) == (extra == (8 if voltage == "1.8" else 5))
            print(f"CHECK {voltage} V TDO {min(delays):.1f}..{max(delays):.1f} ns with assumed "
                  f"+{extra} ns, phase 4, {slips} misplaced samples, {errors} data errors")
    before = jtag(code, 32708, [20.]*32708, 2)[1]
    assert before and jtag(code, 32708, [20.]*32708, 4) == (0, 0)
    print(f"PASS  20 ns return, phase 2 errors {before}, phase 4 errors 0")
    for t, expected in ((Timing(writeback=1), AssertionError), (Timing(latency=8), Deadline)):
        try:
            jtag(code, 97, [20.]*97, 4, timing=t)
        except expected:
            continue
        raise AssertionError("undetected writeback or prefetch hazard")


class Swd(Engine):
    """Launch ACK and RDATA on target-side rising edges (ADIv5 B4.3.1)."""
    def __init__(self, trn, request, payload, source, delay, ahb):
        super().__init__("transaction", source, Timing(), request)
        self.r[1], self.r[3], self.r[7] = payload, payload.bit_count() & 1, 1 << 28
        self.r[GPD], self.r[4] = 5, 4
        self.trn, self.delay, self.ahb = trn, delay, ahb
        self.events, self.dir_writes, self.captured = [], [], []
        self.levels = []

    def gpi(self):
        assert self.r[GPD] == 1
        edges = self.rises[7+self.trn:]
        i = len(edges)-1
        while i >= 0 and (self.tick-edges[i])*NS < self.delay:
            i -= 1
        self.captured.append(i)
        # A stale high at turnaround and the pull-up after release.
        return 0xfb | ((self.samples[i] if 0 <= i < len(self.samples) else 1) << 2)

    def step(self, ins):
        old = self.r[GPD]
        if ins & 31 == 5:
            # E_PER_WRITE splits the peripheral offset around the source.
            assert (ins >> 5) & 15 in (0, 1)
            if not (ins & 32) or self.z:
                addr = 0x40000000 | ((ins >> 12) & 0xff000) | ((ins >> 8) & 0xffc)
                assert self.r[(ins >> 20) & 15] == 1 << 28
                assert addr in (CLR, SET) and old == 1
                self.dir_writes.append((self.tick+self.ahb, addr))
            self.tick += 1
        else:
            super().step(ins)
        if old != self.r[GPD]:
            self.events.append((self.tick-1, self.r[GPD]))
        self.levels.append(self.r[GPO] & 7)


def packet(code, trn, read, ack, value, delay, ahb=2, invert=False, phase=4, negative=False,
           request_bits=None, ack_in_gpo=False):
    low = (3 if read else 0) if request_bits is None else request_bits
    assert 0 <= low < 16 and bool(low & 2) == read
    req = 0x81 | (low << 1) | ((low.bit_count() & 1) << 5)
    header = [(req >> i) & 1 for i in range(8)]
    data = [(value >> i) & 1 for i in range(32)] + [(value.bit_count() & 1) ^ invert]
    source = [(ack >> i) & 1 for i in range(3)] + (data if read and ack == 1 else [])
    e = Swd(trn, req, value, source, delay, ahb)
    for ins in code["read" if read else "write", trn, phase]:
        e.step(ins)
    if negative:
        return e
    assert e.z == (ack == 1)
    assert e.captured == list(range(len(source)))
    # Ensure a rejected transfer still preserves all the ACK bits, not
    # just a Boolean OK flag. The phases use different scratch layouts.
    if ack_in_gpo and not e.z:
        levels = e.r[GPO]
        assert ((levels >> 4) ^ 1 | (levels & 8) >> 2 | (levels & 4)) == ack
    elif phase == 5:
        if not e.z:
            decoded = ((e.r[0] >> 3) ^ 1) | (e.r[0] & 6)
            assert decoded == ack
    elif not e.z:
        assert ((e.r[5] >> 3) | ((e.r[5] & 4) >> 1) | (e.r[GPO] & 4)) == ack
    assert e.output[:8] == [v*2 for v in header]
    assert e.events[0] == (e.rises[7]+1, 1)
    assert e.dir_writes[0] == (e.rises[7]+4+ahb, CLR)
    assert e.ram[-1] == 0xa5
    if ack != 1:
        assert len(e.rises) == 8+trn+3
        assert len(e.dir_writes) == len(e.events) == 1
        assert not e.r[GPO] & 1 and e.r[GPD] == 1
        assert e.ram == b"\xa5"*34
        return e
    last = e.rises[7+trn+len(source)]
    assert e.events[1:] == [(last+13, 5)] and e.dir_writes[1:] == [(last+7+ahb, SET)]
    if read:
        rx = [(x >> 2) & 1 for x in e.ram[:33]]
        assert rx == data and sum(rx) % 2 == invert
    else:
        assert e.output[-41:-8] == [bit*2 for bit in data] and e.ram == b"\xa5"*34
    assert e.output[-8:] == [0]*8 and len(e.rises) == 52+2*trn
    steps = [b-a for a, b in zip(e.rises, e.rises[1:])]
    assert [v for v in steps if v != 3] == ([12, 12] if trn == 1 else [])
    # A missing or duplicate falling edge would invalidate the width budget.
    assert len(e.lows) == len(steps)
    for rise, fall, nxt in zip(e.rises, e.lows, e.rises[1:]):
        assert fall-rise in (1, 2) and nxt-fall in (1, 2, 10, 11)
    return e


def check_swd(code):
    cases = 0
    for phase in (3, 4, 5):
        start, end = aperture(phase, 0)
        for trn in (1, 4):
            for read in (False, True):
                for ack in range(8):
                    for payload in (0, 1, 0x12345678, 0xaaaaaaaa, 0xffffffff):
                        for delay in (start+0.5, end-10., end-0.5):
                            for ahb in (2, 3, 4):
                                for invert in (False, True) if read and ack == 1 else (False,):
                                    packet(code, trn, read, ack, payload, delay, ahb, invert, phase)
                                    cases += 1
    print(f"PASS  {cases} SWD cases, Trn=1 two stretched intervals, Trn=4 continuous, "
          "8 ACKs, parity, 8 idle clocks, AHB SET/CLR")
    e = packet(code, 4, True, 4, 0, 28., negative=True)
    assert e.z and len(e.rises) == 60  # turnaround high wrongly becomes ACK0
    fixed = packet(code, 4, True, 4, 0, 28., phase=5)
    assert not fixed.z and len(fixed.rises) == 15
    print("PASS  28 ns delayed FAULT aliases OK at 4 ticks, correctly stops at 5 ticks")
    for voltage, path in PATH.items():
        for lag in (2, 3, 4, 5):
            # Deadlines relative to Park rising / final target rising.
            # Early contention check needs target release delay, not assumed known.
            rx_dir = (4+lag)*NS
            tx_dir = (7+lag)*NS
            off_b = 12*NS + path.clk_rise[0] - rx_dir - path.off_b
            on_a = 12*NS - rx_dir - path.on_a
            off_a = 13*NS - tx_dir - path.off_a
            on_b = 15*NS + path.clk_rise[0] - tx_dir - path.on_b
            assert (min(off_b, on_a, off_a, on_b) > 0) == (lag <= 4)
            print(f"BUDGET {voltage} V AHB {lag} ticks, DIR margins ns "
                  f"offB {off_b:.2f} onA {on_a:.2f} offA {off_a:.2f} onB {on_b:.2f}")
        assert path.off_b + 2*NS > 20
        print(f"BUDGET {voltage} V target must release within {9*NS-path.clk_rise[1]:.2f} ns "
              "minus board and pad skew (earliest modeled TX enable)")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        kernels = assemble(Path(tmp))
        budget()
        check_swd(kernels)
        check_jtag(kernels)
