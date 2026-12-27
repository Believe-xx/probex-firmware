# SPDX-License-Identifier: BSD-3-Clause
"""Offline PA6 1.8 V TX edge scheduling. Never opens a probe or loads a target."""
from argparse import ArgumentParser
from dataclasses import dataclass
from itertools import product
from math import isfinite
from pathlib import Path
from random import Random
from struct import unpack
import tempfile

from pa6_ezh_packed import BANK, GPO, GPI, Timing, assemble
from pa6_ezh_phase import Jtag, NS, PATH, choose_phase, packet


@dataclass(frozen=True)
class Target:
    mhz: float
    setup: float
    hold: float


# Input limits only, in ns. No minimum clock width inferred from fmax.
H5_SWD = Target(71, 1.5, 1.5)    # ST STM32H5Exxx, 1.71 < VDD < 3.6 V
H5_TMS = Target(45, 2, 1.5)
H5_TDI = Target(45, 1.5, 1.5)
ARTIX = Target(66, 3, 2)          # AMD Artix UltraScale+, DS931, TAP


@dataclass(frozen=True)
class Skew:
    # Data arrival minus sampling clock arrival at the receiver, ns.
    # Include pads, both PCB paths, threshold error, cable and jitter.
    rise: tuple
    fall: tuple


def independent():
    p = PATH["1.8"]

    def diff(edge):
        return edge[0] - p.clk_rise[1], edge[1] - p.clk_rise[0]

    return Skew(diff(p.clk_rise), diff(p.clk_fall))


# Deliberate stress case within the 15 pF table. These are invented
# paired delays for a test, NOT measurements or guaranteed tracking.
# CLK rise 9 ns, fall 6..8 ns. Data rise 10..15 ns, fall 3..8 ns.
PAIRED = Skew((1, 6), (-6, -1))
PULSE = (-3, -1)  # CLK fall minus CLK rise


def slack(period, lead, limits, skew):
    """Worst setup to next rise and hold from previous rise, ns."""
    return (lead*NS - skew[1] - limits.setup,
            (period-lead)*NS + skew[0] - limits.hold)


def choose(period, limits, skew, margin):
    if (period < 2 or not all(isfinite(v) and v >= 0 for v in
                             (margin, limits.mhz, limits.setup, limits.hold))
            or 150 / period > limits.mhz):
        return None
    best = []
    for bounds in (skew.rise, skew.fall):
        if not all(map(isfinite, bounds)) or bounds[0] > bounds[1]:
            return None
        room, lead = max((min(slack(period, n, limits, bounds)), n)
                         for n in range(1, period))
        if room <= margin:
            return None
        best.append(lead)
    return tuple(best)


def pulse(period, bounds, minimum, margin):
    """Test high and low durations independently. Includes skew of BOTH neighbors."""
    if (period < 2 or not all(map(isfinite, (*bounds, minimum, margin)))
            or bounds[0] > bounds[1] or min(minimum, margin) < 0):
        return None
    room, high = max((min(n*NS + bounds[0], (period-n)*NS - bounds[1]), n)
                     for n in range(1, period))
    return high if room > minimum + margin else None


def analysis():
    full = independent()
    assert choose(3, H5_TMS, Skew((0, 0), (0, 0)), 0) is None
    assert choose(3, H5_TDI, Skew((0, 0), (0, 0)), 0) is None
    assert choose(3, ARTIX, Skew((2, 1), (0, 0)), 0) is None
    assert choose(3, ARTIX, Skew((0, float("nan")), (0, 0)), 0) is None
    assert choose(3, ARTIX, Skew((0, 0), (0, 0)), -1) is None
    assert pulse(3, PULSE, 5, 1) == 2
    assert pulse(3, PULSE, 7, 1) is None
    assert pulse(3, full.fall, 0, 0) is None
    assert pulse(0, PULSE, 5, 1) is None
    assert choose(1, H5_SWD, PAIRED, 0) is None
    for name, spec in (("SWD H5E", H5_SWD), ("JTAG Artix", ARTIX)):
        assert choose(3, spec, full, 0) is None
        # Continuous (even fractional) phases fail this necessary condition.
        need = max(hi-lo for lo, hi in (full.rise, full.fall)) + spec.setup + spec.hold
        assert need > 3*NS
        n = next(i for i in range(3, 20) if choose(i, spec, full, 1)
                 and pulse(i, full.fall, 5, 1))
        assert n == 6
        print(f"BOUND {name}: independent corners need >= {need:.2f} ns before "
              f"tick rounding, first passing TX budget {n} ticks ({150/n:g} MHz, "
              "1 ns reserve, 5 ns width assumption)")
        plan = choose(3, spec, PAIRED, 1)
        assert plan == (2, 1)
        for leads in ((1, 1), (2, 2), plan):
            up = slack(3, leads[0], spec, PAIRED.rise)
            down = slack(3, leads[1], spec, PAIRED.fall)
            su, hold = min(up[0], down[0]), min(up[1], down[1])
            assert (min(su, hold) > 1) == (leads == plan)
            print(f"MODEL {name} lead {leads}: setup slack {su:.2f}, hold slack {hold:.2f} ns")
        # Threshold equality has no extra margin and must be rejected.
        assert choose(3, spec, Skew((0, 2*NS-spec.setup), (0, 0)), 0) is None
    print("PASS  H5E JTAG refused at 50 MHz even with perfect skew")
    # The H5E example additionally requires HSLV and the specified load.
    # TX success alone cannot qualify a read. 8.5 ns tOH, 14 ns tOV.
    p = PATH["1.8"]
    earliest = 9 + 8.5 + p.rx[0]
    latest = 9 + 14 + p.rx[1]
    assert choose_phase((3, 4, 5), earliest, latest+2, 1) == 5
    assert choose_phase((3, 4, 5), earliest, latest+3, 1) is None
    assert choose_phase((3, 4, 5), p.clk_rise[0]+8.5+p.rx[0],
                        p.clk_rise[1]+14+p.rx[1], 1) is None
    print(f"BOUND paired H5E RX {earliest:.2f}..{latest:.2f} ns, "
          f"additional delay < {5*NS-1-latest:.2f} ns with phase 5 and 1 ns reserve")


def mixed(old, new, plans):
    """Pins one tick after the last sampling edge. Bit 0 handled separately."""
    out = old & 6
    for pin, (up, down) in plans.items():
        mask = 1 << pin
        if (up if new & mask else down) == 2:
            out = (out & ~mask) | (new & mask)
    return out


def verify_tx(trace, rises, symbols, plans, spec, skews):
    # Independent observer of the decoded words. Test both extreme
    # arrivals of every actual change relative to both adjacent samples.
    assert len(rises) == len(symbols)
    assert [trace[t] & 6 for t in rises] == symbols
    for i, (start, end) in enumerate(zip(rises, rises[1:])):
        assert end-start == 3
        for pin in plans:
            bit = 1 << pin
            changes = [t for t in range(start+1, end+1) if (trace[t-1] ^ trace[t]) & bit]
            if not (symbols[i] ^ symbols[i+1]) & bit:
                assert not changes
                continue
            t, = changes
            up = bool(trace[t] & bit)
            assert end-t == plans[pin][0 if up else 1]
            bounds = skews[pin].rise if up else skews[pin].fall
            for delta in bounds:
                assert (t-start)*NS + delta > spec.hold + 1
                assert (end-t)*NS - delta > spec.setup + 1


# Three instruction slots, including the TDO store. Only GPIO[2:0] can be
# outputs. GPO holds an aligned SRAM slot plus the logic levels, so the
# post-index write also changes pins. No host-controlled address bits.
XOR = 0x4000e | GPO << 10 | GPO << 14
STORE = 0x80402 | GPO << 14 | GPI << 20
LOAD = 0x40000 | GPO << 10


def scan(symbols, plans, high, phase):
    if not 1 <= len(symbols) <= 4096 or phase not in (2, 3, 4, 5) or high not in (1, 2):
        raise ValueError("scan dimension")
    if any(not 0 <= x <= 6 or x & 1 for x in symbols):
        raise ValueError("only TDI/TMS")
    # First TCK already low, first TDO prepared. Preload the first symbol
    # for two full ticks. Subsequent falling edges land at high+2+3*i.
    rises = [2+3*i for i in range(len(symbols))]
    falls = [0] + [t+high for t in rises[:-1]]
    takes = {t+phase for t in falls}
    old = 0
    code, offsets = [], []
    for t in range(max(rises[-1], falls[-1]+phase)+1):
        if t >= rises[-1]:
            pins = symbols[-1] | 1
        elif t < 2:
            pins = symbols[0]
        else:
            i, slot = divmod(t-2, 3)
            pins = symbols[i] | 1
            if slot and i+1 < len(symbols):
                pins = (mixed(symbols[i], symbols[i+1], plans) if slot == 1
                        else symbols[i+1]) | int(slot < high)
        if t in takes:
            offsets.append(8*len(offsets) + old)
            code.append(STORE | (8 + pins-old) << 24)
        else:
            code.append(XOR | (old ^ pins) << 20)
        old = pins
    return code, offsets, rises, falls


class SplitJtag(Jtag):
    def step(self, ins):
        if ins & 31 != 2:
            super().step(ins)
            return
        assert ins & 0xffffff == STORE
        old = self.r[GPO]
        pos, _ = self.access(old, 1)
        self.ram[pos] = self.gpi() & 255
        new = old + (ins >> 24)
        if self.t.writeback:
            self.deferred = new
        else:
            self.pins(new)
        self.tick += 1


def jtag(symbols, plans, high, phase, skews, timing=None):
    code, offsets, rises, falls = scan(symbols, plans, high, phase)
    n = len(symbols)
    assert len(code) <= 3*n+4 and BANK[0]+8*n <= 0x20020000
    rng = Random(731+n)
    bits = [rng.randrange(2) for _ in symbols]
    e = SplitJtag(bits, 0, [(phase-1)*NS]*n, timing or Timing(service=3))
    e.r[GPO] = BANK[0]
    e.ram = bytearray([0xa5]*8*n)
    trace = []
    for ins in code:
        e.step(ins)
        trace.append(e.r[GPO] & 7)
    assert e.tick == len(code) and e.rises == rises and e.lows == falls[1:]
    assert e.taken == [(f+phase, i) for i, f in enumerate(falls)]
    assert e.r[GPO] == BANK[0]+8*n+(symbols[-1] | 1)
    assert [e.ram[p] >> 3 & 1 for p in offsets] == bits
    assert e.ram.count(0xa5) == 7*n
    verify_tx(trace, rises, symbols, plans, ARTIX, skews)


def check_jtag():
    skew = {1: PAIRED, 2: PAIRED}
    plans = {pin: choose(3, ARTIX, v, 1) for pin, v in skew.items()}
    rng = Random(35569)
    for high, phase in product((1, 2), (2, 3, 4, 5)):
        for a, b in product(range(4), repeat=2):
            jtag([a*2, b*2, a*2], plans, high, phase, skew)
        for n in (1, 2, 7, 48, 49, 4095, 4096):
            jtag([2*rng.randrange(4) for _ in range(n)], plans, high, phase, skew)
    # TDI can also need the opposite pair of phases to TMS.
    skew[1] = Skew(PAIRED.fall, PAIRED.rise)
    plans[1] = choose(3, ARTIX, skew[1], 1)
    jtag([0, 6, 0, 2, 4]*50, plans, 2, 4, skew)
    for t in (Timing(writeback=1), Timing(service=4)):
        try:
            jtag([0, 2, 6, 4]*20, plans, 2, 4, skew, t)
        except AssertionError:
            continue
        raise AssertionError("missed store hazard")
    print("PASS  split TDI/TMS, all adjacent symbols, 1..4096 clocks, 4 TDO phases, "
          "late post-update and slow DFETCH rejected")


NOP, RISE, DIO = 0x12, 0x16200c, 0x44000d | GPO << 10 | GPI << 14
ZE = 32
SAVE = 0x01080402 | 2 << 14 | GPO << 20 | ZE

# Uniform high time of two ticks. Falling edges latch GPI five ticks
# after launch. On the last fall, test ACK and update CLK in one ANDORS.
ACK5 = (
    0x40000 | 6 << 10 | 21 << 20,                         # R6 = 21
    LOAD, RISE, NOP, DIO, RISE,                            # GPO = 1 | ACK0<<2
    0x62000010 | 5 << 10 | 6 << 14 | GPO << 20,           # R5 = 21 XOR GPO<<2
    DIO,                                                   # GPO = ACK1<<2
    0x41000010 | GPO << 10 | 5 << 14 | GPO << 20,         # CLK | !ACK0<<4 | ACK1<<3
    0x4000d | 6 << 10 | GPO << 14 | 24 << 20,             # R6 = GPO & 24
    0x216 | GPO << 10 | GPI << 14 | 4 << 20 | 6 << 24,   # ZE iff OK
)


def uniform_rx(words, read, trn):
    assert words[33:36] == [LOAD, 0x41400, RISE]
    words[33], words[34] = words[34], LOAD
    words[36:47] = ACK5
    tail = 47
    if read:
        for bit in range(33):
            words[tail:tail+3] = [RISE | ZE, SAVE if bit else NOP, DIO | ZE]
            tail += 3
    # After the final target bit, the store of read parity fits into
    # the high time of Trn. SET at +7 and GPD enable at +13 are unchanged.
    if trn == 4:
        words[tail+1:tail+3] = [SAVE if read else NOP, LOAD | ZE]
        words[tail+7], words[tail+8] = words[tail+8], words[tail+7]
    elif read:
        words[tail+1] = SAVE


def check_reference(path):
    words = []
    for bits in range(8):
        words.extend((XOR | bits << 20, LOAD | bits << 20, LOAD | bits << 20 | ZE))
    words.extend(STORE | offset << 24 for offset in range(1, 16))
    words.extend((*ACK5, RISE | ZE, SAVE, DIO | ZE))
    reference = unpack("<53I", path.read_bytes())
    for i, word in enumerate(words):
        assert word == reference[i], f"TX encoding mismatch at word {i}"
    print("PASS  53 TX words match bunny_build")


def swd_template(original, request_bits, value, plans, high):
    """Fill only unused TX slots, preserving the sampled ACK gate and DIR writes."""
    words = list(original)
    request = [1] + [(request_bits >> i) & 1 for i in range(4)]
    request.extend([sum(request[1:]) % 2, 0, 1])
    data = [(value >> i) & 1 for i in range(32)]
    data.append(sum(data) % 2)
    header = [4*v for v in request]
    tail = ([] if request_bits & 2 else [4*v for v in data]) + [0]*8
    for first, stream, gate in ((2, header, 0), (len(words)-3*len(tail)+2, tail, 32)):
        # First request bit and first bit after GPD enable retain their
        # two-tick setup. From the second bit onward: mixed, final, rise.
        for i in range(1, len(stream)):
            p = first+3*i-2
            assert words[p+1] == NOP and words[p+2] == RISE | gate
            assert words[p] & 0x3e0 == gate and (words[p] >> 10) & 15 == GPO
            mid = mixed(stream[i-1], stream[i], plans) | int(high == 2)
            words[p+1] = words[p]
            words[p] = LOAD | (mid << 20) | gate
    return words, header, tail


def check_swd(code):
    count = continuous = 0
    for skew in (PAIRED, Skew(PAIRED.fall, PAIRED.rise)):
        plans = {2: choose(3, H5_SWD, skew, 1)}
        for req, trn, phase, high in product(range(16), (1, 4), (3, 4, 5), (1, 2)):
            read = bool(req & 2)
            key = ("read" if read else "write", trn, phase)
            for value in (0, 1, 0xaaaaaaaa, 0x55555555, 0x12345678, 0xffffffff):
                words, header, tail = swd_template(code[key], req, value, plans, high)
                uniform = phase == 5 and high == 2
                if uniform:
                    uniform_rx(words, read, trn)
                for ack in range(8):
                    e = packet({key: words}, trn, read, ack, value, (phase-1)*NS,
                               phase=phase, request_bits=req, ack_in_gpo=uniform)
                    if uniform and trn == 4:
                        assert e.lows == [t+2 for t in e.rises[:len(e.lows)]]
                        if ack == 1:
                            assert e.rises == list(range(2, 180, 3))
                            assert len(e.lows) == 59
                            continuous += 1
                    assert e.tick == len(e.levels) == len(words)
                    verify_tx(e.levels, e.rises[:8], header, plans, H5_SWD, {2: skew})
                    if ack == 1:
                        rises = e.rises[-len(tail):]
                        assert e.events[-1][0] == rises[0]-2
                        verify_tx(e.levels, rises, tail, plans, H5_SWD, {2: skew})
                        for first, last in ((2, 23), (rises[0], rises[-1])):
                            assert [x for x in e.lows if first < x < last] == list(
                                range(first+high, last, 3))
                    count += 1
    print(f"PASS  {count} SWD packets, 16 request codes, 8 ACKs, two edge plans, "
          "two duties, Trn 1/4, parity to idle, DIR and ACK gates")
    assert continuous == 192
    print(f"PASS  {continuous} Trn=4 OK transfers with 59 uniform intervals, high 2 low 1")

    # Check both edges of the phase-5 window and inject bad read parity.
    for req, trn, lag in product((0, 3), (1, 4), (2, 3, 4)):
        read = bool(req & 2)
        key = ("read" if read else "write", trn, 5)
        words, _, _ = swd_template(code[key], req, 1, {2: (2, 1)}, 2)
        uniform_rx(words, read, trn)
        for delay in (2*NS+0.1, 28., 5*NS-0.1):
            for ack in range(8):
                packet({key: words}, trn, read, ack, 1, delay, ahb=lag, phase=5,
                       invert=read and ack == 1, ack_in_gpo=True)
        # Outside the sampling window a high turnaround can alias FAULT
        # as OK, which would drive a write. This must preclude admission.
        slipped = packet({key: words}, trn, read, 4, 1, 5*NS+0.1, ahb=lag,
                         phase=5, negative=True)
        assert slipped.z and len(slipped.dir_writes) == 2
    print("PASS  uniform clock ACK boundaries, delayed FAULT, bad parity and DIR lag sweep")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="binary from pa6_ezh_tx_reference.c")
    reference = parser.parse_args().reference
    if reference:
        check_reference(reference)
    analysis()
    check_jtag()
    with tempfile.TemporaryDirectory() as tmp:
        check_swd(assemble(Path(tmp)))
