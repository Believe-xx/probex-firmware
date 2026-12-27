# SPDX-License-Identifier: BSD-3-Clause
"""Offline packed PA6 transmit and DMA pacing experiments. No board access."""
from argparse import ArgumentParser
from bisect import bisect_right
from dataclasses import dataclass
from pathlib import Path
from random import Random
import struct
import subprocess
import tempfile

from pa6_ezh_packed import BANK, Deadline, Engine, GPO, Timing, assemble
from pa6_ezh_phase import CLR, GPD, NS, SET, Swd, choose_phase
from pa6_ezh_tx import ARTIX, H5_SWD, PAIRED, PULSE, ZE, choose, independent, pulse, uniform_rx, verify_tx


def assemble_split(tmp):
    obj, data = tmp / "split.o", tmp / "split.bin"
    subprocess.run(["arm-none-eabi-gcc", "-c", Path(__file__).with_suffix(".S"),
                    "-o", obj], check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".rodata.split",
                    obj, data], check=True)
    words = struct.unpack("<112I", data.read_bytes())
    return {3: words[:38], 6: words[38:]}


def pack(symbols, group):
    # symbols use physical positions 2:1. First pair determines which
    # odd address gets the next byte, never the upper address bits.
    if group not in (3, 6) or not symbols:
        raise ValueError("empty or invalid stream")
    if any(v & ~(6 if group == 3 else 4) for v in symbols):
        raise ValueError("invalid lane")
    padded = symbols + [0] * (-len(symbols) % (group*2))
    pages = [bytearray([0xa5]*16) for _ in range(len(padded)//(group*2))]
    blocks = []
    for k in range(0, len(padded), group):
        unit = padded[k:k+group]
        value = unit[0] << 5
        if group == 3:
            value |= unit[1] | (unit[2] << 2)
        else:
            value |= sum((b >> 2) << i for i, b in enumerate(unit[1:]))
        blocks.append(value)
    for j, nxt in enumerate(blocks[1:]+[0]):
        pages[j//2][8*(j%2) + padded[j*group] + 1] = nxt
    return blocks[0], pages


@dataclass(frozen=True)
class Bus:
    word: int = 3        # cycles per word
    phase: int = 1       # timer position relative to the page boundary
    reload: int = 4      # extra cycles at descriptor boundaries
    slip: int = 0        # one deliberately late trigger


class PingPong:
    """Two channels, four-word triggered bursts with destination wrap.
    Consecutive bursts alternate channels. Each channel has a separate
    source lane and 256 bursts per full 1024-word descriptor.
    """
    def __init__(self, group, pages, bus):
        self.span = group * 2
        self.ram = [bytearray(b) for b in pages[:2]]
        self.lanes = [b"".join(pages[2::2]), b"".join(pages[3::2])]
        self.owner = [0, 1]
        self.read_done = [0, 0]
        self.bus, self.count = bus, len(pages)
        self.turns = self.bursts = self.reloads = self.done = 0
        self.reserve = 3*self.span

    def enter(self, page, tick):
        bank = page % 2
        assert self.owner[bank] == page
        if not page:
            return
        self.turns += 1
        if page+1 >= self.count:
            return
        idle = 1-bank
        base = page*3*self.span
        start = base + self.bus.phase + (self.bus.slip if page == 1 else 0)
        # Early refill can overlap only the final ALU-only ticks of
        # the previous half. The final read must have retired already.
        if tick > base or start < max(self.read_done[idle], self.done):
            raise Deadline("overlapping read or previous burst")
        idx = (page-1)//2
        # Both channels begin armed. Charge reload to the first burst of
        # each subsequent descriptor; no free DMA catch-up is assumed.
        reload = int(idx > 0 and idx % 256 == 0)
        self.reloads += reload
        self.done = start + reload*self.bus.reload + 4*self.bus.word
        room = base + 3*self.span - self.done
        if room < 0:
            raise Deadline("late refill")
        self.reserve = min(self.reserve, room)
        offset = 16*idx
        assert self.owner[idle] == page-1 and offset+16 <= len(self.lanes[idle])
        self.ram[idle][:] = self.lanes[idle][offset:offset+16]
        self.owner[idle] = page+1
        self.bursts += 1

    def finish(self, tick):
        assert self.turns == self.count-1 and self.bursts == max(0, self.count-2)
        return []


class Tx(Engine):
    # Each half and its backing store share an idle bank, disjoint from
    # the active half. The 2nd region requires a new linker reservation.
    banks = (0x20020000, 0x20033000)

    def __init__(self, seed, group, timing, dma):
        super().__init__("split", [], timing, seed)
        self.dma = dma
        self.r[4:6] = [p+8 for p in self.banks]
        self.r[15] = 6 if group == 3 else 4
        self.levels = []
        self.loads = []

    def access(self, addr, width):
        self.loads.append((self.tick, addr))
        offset, ready = super().access(addr, width)
        self.dma.read_done[self.bank] = max(ready, self.next_service)
        return offset, ready

    def step(self, ins):
        super().step(ins)
        self.levels.append(self.r[GPO] & 7)


def transmit(code, symbols, group, bus=Bus(), timing=None):
    seed, pages = pack(symbols, group)
    dma = PingPong(group, pages, bus)
    e = Tx(seed, group, timing or Timing(), dma)
    n = len(symbols)
    e.run(code[group], dma, n)
    if e.rises != list(range(2, 3*n, 3)) or e.lows != list(range(4, 3*n, 3)):
        raise Deadline("clock distortion")
    assert BANK[0]+n <= e.banks[0]
    for addr, lane, end in zip(e.banks, dma.lanes, (0x2002d800, 0x20040000)):
        assert addr + 16 + len(lane) <= end
    expected = [(i*3+2, e.banks[(i//group//2)%2]+8*((i//group)%2)+symbols[i]+1)
                for i in range(0, n, group)]
    assert e.loads == expected
    lanes = (1, 2) if group == 3 else (2,)
    verify_tx(e.levels, e.rises, symbols, {p: (2, 1) for p in lanes},
              ARTIX if group == 3 else H5_SWD, {p: PAIRED for p in lanes})
    return e, dma


def expect_deadline(action):
    try:
        action()
    except Deadline as err:
        return str(err)
    raise AssertionError("undetected stall")


@dataclass(frozen=True)
class Receiver:
    # Hypotheses only. SCT low counter requests a byte every 3 ticks.
    # High counter toggles an internal output every 3072 ticks, between
    # requests. The two SCT outputs to DMA0 select alternate channels.
    two_channels: bool = True
    latency: int = 2
    service: int = 2
    switch: int = 0
    reload: int = 4
    arm: int = 256
    shift: int = 0
    skew: int = 0       # uncompensated extra trigger-to-pin phase, ticks


def capture(engine, data, delays, phase, rx=Receiver()):
    # Use the actual falling edges for data launch, but independent SCT
    # time for sampling. TCK starts low with the first TDO prepared.
    edges = [1] + engine.lows
    assert len(data) == len(edges) == len(delays)
    arrivals = [t*NS+d for t, d in zip(edges, delays)]
    if any(x >= y for x, y in zip(arrivals, arrivals[1:])):
        raise Deadline("reordered TDO bits")
    ready = [0, 0]
    idle = 0
    switches = 0
    out = bytearray([0xa5] * len(data))
    cursors = [0, 1024]
    start = 1 + phase - rx.latency
    for i in range(len(data)):
        request = start + 3*i
        channel = (((3*i+1+rx.shift)//3072) & 1) if rx.two_channels else 0
        if rx.two_channels and channel != (i//1024) % 2:
            raise Deadline("SCT channel boundary")
        if i and i % 1024 == 0:
            switches += 1
            idle += rx.switch if rx.two_channels else rx.reload
        if request < max(idle, ready[channel]):
            raise Deadline(f"missed TDO request {i}")
        idle = request + rx.service
        if rx.two_channels and i % 1024 == 1023:
            ready[channel] = idle + rx.arm
        sample = (request+rx.latency+rx.skew)*NS
        actual = bisect_right(arrivals, sample)-1
        if actual != i or sample == arrivals[actual]:
            raise Deadline("TDO outside eye")
        # Sample physical GPIO0 B[0][3], a byte with TDO at bit 0.
        dst = cursors[channel]
        assert dst < len(out) and out[dst] == 0xa5
        out[dst] = data[actual] & 1
        cursors[channel] += 1
        if rx.two_channels and cursors[channel] % 1024 == 0:
            cursors[channel] += 1024
    assert bytes(out) == data and switches == (len(data)-1)//1024
    return switches


def check_capture(code):
    rng = Random(0x5d0)
    phase = choose_phase((2, 3, 4, 5), 10, 24, 1)
    assert phase == 4
    for n in (1, 2, 1023, 1024, 1025, 2048, 2049, 32708):
        tx, _ = transmit(code, [2*rng.randrange(4) for _ in range(n)], 3)
        data = bytes(rng.randrange(2) for _ in range(n))
        delays = [10. if i & 1 else 24. for i in range(n)]
        count = capture(tx, data, delays, phase)
    print(f"PASS  conditional GPIO DMA capture {n} bits, {count} prearmed channel switches")
    assert capture(tx, data, delays, phase, Receiver(switch=1)) == count
    for shift in (-1, 1):
        assert expect_deadline(lambda: capture(tx, data, delays, phase, Receiver(skew=shift))) == (
            "TDO outside eye")
    print("PASS  one switch tick absorbed, either sign of one sampling tick error rejected")
    for rx in (Receiver(two_channels=False), Receiver(switch=2), Receiver(arm=3100),
               Receiver(service=4), Receiver(shift=2)):
        print("REJECT", expect_deadline(lambda: capture(tx, data, delays, phase, rx)))
    for d in (6, 27):
        assert expect_deadline(lambda: capture(tx, data, [d]*n, phase)) == "TDO outside eye"


def checks(code):
    rng = Random(0x5369)
    for target in (ARTIX, H5_SWD):
        assert choose(3, target, PAIRED, 1) == (2, 1)
        assert choose(3, target, independent(), 0) is None
    assert pulse(3, PULSE, 5, 1) == 2
    for group in (3, 6):
        unit = 2 if group == 3 else 4
        # All two adjacent packed bytes, including carry into the next page.
        exhaustive = []
        for a in range(64):
            for b in range(64):
                for value in (a, b):
                    exhaustive.extend(unit*((value >> (6//group*i)) & (8//unit-1))
                                      for i in range(group))
                exhaustive.extend([0]*(2*group))
        for start in range(0, len(exhaustive), 30720):
            transmit(code, exhaustive[start:start+30720], group)
        for n in (*range(1, 50), 1023, 1024, 1025, 3072, 3073, 3085, 6145, 32708):
            symbols = [unit*rng.randrange(8//unit) for _ in range(n)]
            e, dma = transmit(code, symbols, group)
        print(f"PASS  {group} clocks/byte, {n} clocks, {dma.turns} handoffs, "
              f"{dma.bursts} refills, {dma.reloads} descriptor reloads, "
              f"min reserve {dma.reserve} ticks, {len(dma.lanes[0]+dma.lanes[1])+32} B")
        for t in (Timing(latency=group*3-1), Timing(writeback=1)):
            print("REJECT", expect_deadline(lambda: transmit(code, symbols[:48], group, timing=t)))
        print("REJECT", expect_deadline(lambda: transmit(code, symbols, group, Bus(slip=6*group))))
    assert expect_deadline(lambda: transmit(code, [0]*4096, 3, Bus(word=4))) == "late refill"
    # With a two-tick read, last page access is done at tick 13/18.
    # DMA can start at tick 15; never pull this forward blindly.
    long = [2*rng.randrange(4) for _ in range(32708)]
    early = Bus(phase=-3)
    _, dma = transmit(code, long, 3, early)
    assert dma.reserve == 5
    assert expect_deadline(lambda: transmit(code, long, 3, early, Timing(latency=5))) == (
        "overlapping read or previous burst")
    assert expect_deadline(lambda: transmit(code, long, 3, Bus(phase=-3, word=4))) == (
        "overlapping read or previous burst")
    print("PASS  early JTAG trigger: reserve 5 ticks, 5-tick RAM latency and slower DMA rejected")



def swd_program(code, read, bank):
    """Constant 180-word body. No per-packet program edits at run time."""
    words = list(code["read" if read else "write", 4, 5])
    uniform_rx(words, read, 4)
    # Replace each TX pair with ROR_OR then the original ROR_AND.
    # The previous clock is high and only bit 2 drives data.
    slots = list(range(0, 24, 3))
    if not read:
        slots += list(range(60, 156, 3))
    for i in slots:
        late = words[i]
        assert late >> 29 == 1 and (late >> 14) & 15 == 4 and words[i+1] == 0x12
        words[i+1] = late
        words[i] = (late & ~(0xe0000000 | 15 << 14)) | 2 << 29 | GPO << 14
    # 64-byte SRAM pages. Reads store 33 samples, then advance to +36.
    # Writes start with R2 at +0. Fetch the next packet during idle.
    stride = 16 if bank == 0 else -16
    if read:
        assert words[147] >> 24 == 1 and (words[147] & 31) == 2
        words[147] += 3 << 24
    loads = [(0, stride-9)] if read else [(0, 1), (1, 1), (3, stride-2)]
    for i, (dest, delta) in enumerate(loads):
        words[159+3*i] = 0x1c0001 | dest << 10 | 2 << 14 | (delta & 255) << 24
    # Preserve the clock high on idle until the second tick.
    for i in range(159, 180, 3):
        if i >= 159+3*len(loads):
            words[i] = 0x12
        words[i+1] = 0x42000
    if not read:
        words[156:158] = [0x12, 0x42000]
    # After consuming the lookahead header, replace it with R4 (=4).
    # No valid request or end sentinel is 4. A rejected ACK and all
    # skipped packets retain their original header, even on page reuse.
    marker = (9 if read else 0) - stride
    words[171] = 0x40002 | 2 << 14 | 4 << 20 | (marker & 255) << 24
    # A non-OK ACK suppresses *every* following side effect, including
    # later requests, later flag updates and peripheral writes.
    return tuple(w if w == 0x12 else w | ZE for w in words)


class Train(Swd):
    def gpi(self):
        assert self.r[GPD] == 1
        i = bisect_right(self.arrivals, self.tick*NS)-1
        self.captured.append(i)
        return 0xfb | ((self.samples[i] if 0 <= i < len(self.samples) else 1) << 2)

    def access(self, addr, width):
        # The two pages occupy adjacent regions of a single SRAM port.
        assert self.page == (addr-BANK[0])//64
        assert self.tick >= self.dma_done
        self.accesses.append((self.tick, addr, width))
        return super().access(addr, width)


def packet_words(low, value):
    header = 0x81 | low << 1 | (low.bit_count() & 1) << 5
    return header, value, value.bit_count() & 1


def swd_loop(code, read):
    return ((0x1a | 5 << 14 | 6 << 20, 0x12)
            + swd_program(code, read, 0) + swd_program(code, read, 1))


def train(code, read, count, stop=None, ack=2, delay=28., bus=Bus(), bad_parity=None,
          ahb=3, timing=None):
    """One read-only or write-only chain. No speculative change of direction."""
    assert count >= 1 and (stop is None or (0 <= stop < count and ack != 1))
    rng = Random(0x55 + read)
    requests = [packet_words((i & 1) | ((i & 6) << 1) | (int(read) << 1),
                             rng.getrandbits(32)) for i in range(count)]
    pages = bytearray([0xa5]*128)
    done = [None]*count
    offset = 36 if read else 0

    def fill(k):
        src = requests[k+1] if k+1 < count else (0, 0, 0)
        # Read data is target supplied. Keep it out of the DMA source.
        if read:
            struct.pack_into("<I", pages, (k % 2)*64 + offset, src[0])
        else:
            struct.pack_into("<4I", pages, (k % 2)*64, *src, 0)

    def drain(k):
        start = (k % 2)*64
        done[k] = pages[start:start+offset+4]
        if read:
            assert done[k][33:36] == b"\xa5"*3

    fill(0)
    fill(1)
    req, wd, _ = requests[0]
    e = Train(4, req, 0 if read else wd, [], delay, ahb)
    if timing:
        e.t = timing
    e.ram, e.z, e.accesses = pages, True, []
    # Exactly one tight loop over A then B, with an A prefix for an
    # odd count. R5/R6 become ACK scratch after loop bounds are latched.
    loop = swd_loop(code, read)
    pairs, tail = divmod(count, 2)
    if pairs:
        e.r[5], e.r[6] = 0x04000000+4*len(loop), pairs-1
        end = (e.r[(loop[0] >> 14) & 15]-0x04000000)//4
        iterations = 1+e.r[(loop[0] >> 20) & 15]
        body = loop[2:end]
    else:
        iterations, body = 0, ()
    for i in range(iterations*2+tail):
        index = i % 2
        program = body[180*index:180*(index+1)] if i < 2*iterations else loop[2:182]
        start = 180*i
        e.page = index
        e.dma_done = start
        if i:
            # DMA first drains the previous page, then refills its TX
            # subrange. The current page is in the same physical bank.
            e.dma_done += bus.phase + bus.slip
            drain(i-1)
            e.dma_done += bus.reload + (10 if read else 1)*bus.word
            if i+1 < count:
                fill(i+1)
                e.dma_done += bus.reload + (1 if read else 4)*bus.word
            if e.dma_done > start+(51 if read else 159):
                raise Deadline("SWD DMA overlaps EZH memory")
        req, value, parity = requests[i]
        answer = ack if stop == i else 1
        e.samples = [(answer >> j) & 1 for j in range(3)]
        if read and answer == 1:
            e.samples += [(value >> j) & 1 for j in range(32)] + [parity ^ (bad_parity == i)]
        e.arrivals = [(start+35+3*j)*NS+delay for j in range(len(e.samples)+1)]
        e.captured = []
        before = (len(e.rises), len(e.lows), len(e.dir_writes), len(e.accesses))
        for word in program:
            e.step(word)
        if e.tick != start+180:
            raise Deadline("SWD engine stalled")
        if stop is not None and i > stop:
            assert not e.z and before == (len(e.rises), len(e.lows), len(e.dir_writes), len(e.accesses))
            continue
        assert e.captured == list(range(len(e.samples)))
        assert e.z == (answer == 1)
        assert e.dir_writes[before[2]] == (start+27+ahb, CLR)
        header = [4*((req >> j) & 1) for j in range(8)]
        lanes, skews = {2: (2, 1)}, {2: PAIRED}
        begins = e.rises[before[0]:before[0]+8]
        if i:
            begins = [start-1] + begins
            header = [0] + header
        verify_tx(e.levels, begins, header, lanes, H5_SWD, skews)
        if answer != 1:
            assert len(e.dir_writes) == before[2]+1 and e.r[GPD] == 1
            assert len(e.accesses) == before[3] and not (e.r[GPO] & 1)
            fail = e.r[GPO]
            assert (((fail >> 4) ^ 1) | ((fail & 8) >> 2) | (fail & 4)) == answer
            continue
        last = start+(143 if read else 44)
        assert e.dir_writes[-1] == (last+7+ahb, SET)
        assert e.events[-2:] == [(start+24, 1), (last+13, 5)]
        assert e.r[2] == BANK[0]+64*(1-index)
        data = [] if read else [4*((value >> j) & 1) for j in range(32)]+[4*parity]
        data += [0]*8
        verify_tx(e.levels, e.rises[-len(data):], data, lanes, H5_SWD, skews)
    drain(count-1)
    marked = [struct.unpack_from("<I", page, offset)[0] == 4 for page in done]
    accepted = sum(marked)
    assert marked == [True]*accepted + [False]*(count-accepted)
    assert accepted == (count if stop is None else stop)
    length = accepted*60 + (0 if stop is None else 15)
    assert e.rises == list(range(2, 3*length, 3))
    assert e.lows == [t+2 for t in e.rises[:length-int(stop is None)]]
    if read:
        for i in range(accepted):
            bits = [(v >> 2) & 1 for v in done[i][:33]]
            assert sum(bits[j] << j for j in range(32)) == requests[i][1]
            assert (sum(bits) % 2 != 0) == (i == bad_parity)
    return length


def check_train(code):
    for read in (False, True):
        for n in (1, 2, 3, 16, 257, 546):
            length = train(code, read, n)
        print(f"PASS  SWD {'reads' if read else 'writes'} {n} packets, {length} clocks, "
              "high 2 low 1, contiguous across all packets")
        for ack in set(range(8))-{1}:
            for i in range(7):
                assert train(code, read, 7, i, ack) == 60*i+15
        for ahb in (2, 3, 4):
            for delay in (19.2, 30.2, 32.2):
                train(code, read, 9, ahb=ahb, delay=delay)
        assert expect_deadline(lambda: train(code, read, 5, timing=Timing(latency=24))) == (
            "SWD engine stalled")
    train(code, True, 7, bad_parity=2)
    assert expect_deadline(lambda: train(code, True, 5, bus=Bus(word=4))) == "SWD DMA overlaps EZH memory"
    print("PASS  98 non-OK stops, parity error observed after collection, slow RX drain rejected")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="output of pa6_ezh_split_reference.c")
    ref = parser.parse_args().reference
    with tempfile.TemporaryDirectory() as tmp:
        programs = assemble_split(Path(tmp))
        base = assemble(Path(tmp))
        if ref:
            actual = programs[3] + programs[6] + swd_loop(base, False) + swd_loop(base, True)
            expected = struct.unpack("<836I", ref.read_bytes())
            assert len(expected) == len(actual)
            for i, (a, b) in enumerate(zip(actual, expected)):
                assert a == b, f"split word {i}: {a:08x} != {b:08x}"
            print("PASS  836 split words match bunny_build")
        checks(programs)
        check_capture(programs)
        check_train(base)
