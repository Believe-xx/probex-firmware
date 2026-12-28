# SPDX-License-Identifier: BSD-3-Clause
"""Offline 150 MHz pure EZH. Immutable JTAG paths and mixed SWD reads/writes."""
from argparse import ArgumentParser
from itertools import product
from pathlib import Path
from random import Random
from struct import pack_into, unpack, unpack_from
from tempfile import TemporaryDirectory

from pa6_ezh_cross import interleaved, schedule, unified
from pa6_ezh_dict import (Block, Image, LIMIT, RX, Schedule, Unsupported, dictionary,
                          reject, run, split, assemble as alphabet)
from pa6_ezh_lookahead import phased, validate
from pa6_ezh_packed import BANK, Deadline, Engine, GPO, Timing, assemble
from pa6_ezh_phase import CLR, GPD, NS, SET, aperture
from pa6_ezh_split import Train, packet_words, swd_program
from pa6_ezh_tx import ARTIX, H5_SWD, PAIRED, Skew, slack, verify_tx

BASE = 0x04001800
ROW = 52                     # up to 36 B samples, 16 B next command
WORDS = 180
DONE = BASE + 8*WORDS
ERROR = DONE + 4


def swd_code(programs):
    code = []
    for read in (False, True):
        part = list(swd_program(programs, read, 0))
        assert len(part) == WORDS and part[48] == 0x12
        # ACK is complete at +46. The +47 clock is conditional on OK.
        # On failure take an ordinary branch with clock low and DIO released.
        part[48] = 0x15 | (2 << 5) | (15 << 14)  # GOTO_REG(NZ, RA)
        skip = 9 if read else 0
        # The final three loads can also feed a write after a read.
        for j, reg in enumerate((0, 1, 3, 5)):
            step = 1 if j < 3 else ROW//4 - skip - 3
            part[159+3*j] = 0x1c8021 | reg << 10 | step << 24
        part[171] = 0x448022 | (skip-ROW//4 & 255) << 24  # completion marker
        part[177] = 0x15 | (10 << 5) | (5 << 14)  # GOTO_REG(UNS, R5)
        code.extend(part)
    return tuple(code)


class LinearTrain(Train):
    """All TX bytes are in SRAM before the first rising edge."""
    def gpi(self):
        self.sample_ticks.append(self.tick)
        return super().gpi()

    def access(self, addr, width):
        # Keep Train's target input model. Bypass the old DMA page owner.
        self.accesses.append((self.tick, addr, width))
        return Engine.access(self, addr, width)

    def execute(self, code, pc, slots):
        pending = None
        while pc not in (DONE, ERROR):
            if self.tick >= WORDS*self.count or pc % 4 or not BASE <= pc < DONE:
                raise Deadline("invalid PC or missing stop")
            if pc in (BASE, BASE+4*WORDS):
                if pending or self.tick != WORDS*len(self.entries):
                    raise Deadline("misaligned packet entry")
                self.entries.append(pc)
            op = code[(pc-BASE)//4]
            pc += 4
            start = self.tick
            if op & 31 == 21:
                reg, cond = (op >> 14) & 15, (op >> 5) & 15
                assert not pending and cond in (2, 10)
                if self.valid[reg] > start:
                    raise Deadline("late branch address")
                if cond == 2 and not self.z:
                    assert self.r[reg] == ERROR
                    return ERROR
                if cond == 10:
                    pending = self.r[reg], start+1+slots
                self.step(0x12)
            else:
                self.step(op)
            if self.tick != start+1:
                raise Deadline("stalled SWD instruction")
            if pending and self.tick == pending[1]:
                pc, pending = pending[0], None
        if pending or self.tick % WORDS:
            raise Deadline("wrong scheduled branch slots")
        return pc


def mixed_swd(code, requests, fail=None, ack=2, corrupt=None, delay=28., ahb=3,
              timing=Timing(), slots=2):
    if (not requests or ROW*len(requests) > BANK[1]-BANK[0] or
            (fail is not None and (not 0 <= fail < len(requests) or not 0 <= ack < 8 or ack == 1))):
        raise ValueError("invalid batch")
    if not aperture(5, 1)[0] < delay < aperture(5, 1)[1]:
        raise Deadline("SWD sample aperture")
    ram = bytearray([0xa5]) * (ROW*len(requests))
    samples, arrivals, commands = [], [], []
    for i, (low, value) in enumerate(requests):
        assert 0 <= low < 16 and 0 <= value < 2**32
        header, wd, parity = packet_words(low, value)
        read = bool(low & 2)
        # Keep target data out of the transmit records. PC is generated
        # locally from direction, never copied from a wire request.
        commands.append((header, 0 if read else wd, 0 if read else parity,
                         BASE + (4*WORDS if read else 0)))
        answer = ack if i == fail else 1
        bits = [answer >> j & 1 for j in range(3)]
        if read and answer == 1:
            bits += [value >> j & 1 for j in range(32)]+[parity ^ (i == corrupt)]
        samples.extend(bits)
        arrivals.extend((WORDS*i + 35 + 3*j)*NS+delay for j in range(len(bits)))
    commands.append((0, 0, 0, DONE))
    for i, (low, _) in enumerate(requests):
        pack_into("<4I", ram, ROW*i+(36 if low & 2 else 0), *commands[i+1])

    h, w, parity, pc = commands[0]
    e = LinearTrain(4, h, w, samples, delay, ahb)
    e.entries, e.accesses, e.arrivals, e.sample_ticks = [], [], arrivals, []
    e.ram, e.z, e.count, e.t = ram, True, len(requests), timing
    e.r[3], e.r[15] = parity, ERROR
    stop = e.execute(code, pc, slots)
    ok = e.count if fail is None else fail
    assert stop == (DONE if fail is None else ERROR)
    assert e.entries == [cmd[-1] for cmd in commands[:ok+int(fail is not None)]]
    clocks = ok*60 + 15*int(fail is not None)
    assert e.rises == list(range(2, clocks*3, 3))
    assert e.lows == [t+2 for t in e.rises[:clocks-int(fail is None)]]
    captured, errors, expected_dir, expected_gpd = 0, [], [], []
    for i, (low, value) in enumerate(requests):
        t, read = i*WORDS, bool(low & 2)
        start = ROW*i
        pos = start+(36 if read else 0)
        mark, = unpack_from("<I", ram, pos)
        assert mark == (4 if i < ok else commands[i+1][0])
        if i > ok:
            continue
        expected_dir.append((t+27+ahb, CLR))
        expected_gpd.append((t+24, 1))
        header = [4*((commands[i][0] >> j) & 1) for j in range(8)]
        first = 60*i
        verify_tx(e.levels, e.rises[first-int(i>0):first+8], [0]*int(i>0)+header,
                  {2: (2, 1)}, H5_SWD, {2: PAIRED})
        captured += 3
        if i == fail:
            assert e.r[GPD] == 1 and not e.r[GPO] & 1 and not e.z
            assert (((e.r[GPO] >> 4) ^ 1) | ((e.r[GPO] & 8) >> 2) | (e.r[GPO] & 4)) == ack
            assert all(when < t for when, _, _ in e.accesses)
            continue
        last = t+(143 if read else 44)
        expected_dir.append((last+7+ahb, SET))
        expected_gpd.append((last+13, 5))
        tx = [0]*8
        if read:
            captured += 33
            bits = [v >> 2 & 1 for v in ram[start:start+33]]
            assert sum(b << j for j, b in enumerate(bits[:32])) == value
            if sum(bits) & 1:
                errors.append(i)
        else:
            tx = [4*(value >> j & 1) for j in range(32)]+[4*(value.bit_count() & 1)]+tx
        verify_tx(e.levels, e.rises[first+60-len(tx):first+60], tx,
                  {2: (2, 1)}, H5_SWD, {2: PAIRED})
    assert e.dir_writes == expected_dir and e.events == expected_gpd
    assert e.captured == list(range(captured))
    assert all(abs(t*NS-a+delay-5*NS) < 1.e-6 for t, a in zip(e.sample_ticks, arrivals))
    assert errors == ([] if corrupt is None else [corrupt])
    assert e.r[2] == BANK[0]+ROW*ok
    return clocks


def check_swd(code):
    rng = Random(14650)
    requests = [(rng.randrange(16), rng.getrandbits(32)) for _ in range(546)]
    assert {low for low, _ in requests} == set(range(16))
    for flag in (0, 2, None):
        items = [(low if flag is None else (low & ~2) | flag, v) for low, v in requests]
        n = mixed_swd(code, items)
        print(f"PASS  {sum(bool(v & 2) for v, _ in items)} reads, "
              f"{len(items)} packets, {n} clocks, {len(items)*ROW} B, {4*len(code)} B code")
    subset = requests[:16]
    for ack in set(range(8))-{1}:
        for k in range(len(subset)):
            assert mixed_swd(code, subset, k, ack) == 60*k+15
    for ahb in (2, 3, 4):
        for delay in (19.2, 30.2, 32.2):
            mixed_swd(code, subset, delay=delay, ahb=ahb)
    mixed_swd(code, subset, corrupt=next(i for i,(low,_) in enumerate(subset) if low & 2))
    for kw in (dict(slots=1), dict(slots=3), dict(timing=Timing(latency=10)),
               dict(timing=Timing(service=5)), dict(delay=34.)):
        try:
            mixed_swd(code, subset, **kw)
        except Deadline:
            continue
        raise AssertionError(kw)
    print("PASS  112 non-OK stops, deferred parity, bad slots, late reply/load and slow bus")


def table(words, early):
    """Fixed catalog if only one lane needs an early rising transition."""
    assert early in (2, 4)
    blocks = set()
    for state in range(8):
        for n in range(4):
            for seq in product((0, 2, 4, 6), repeat=n):
                # Nonterminal length 2, or length 3 if the second transition
                # raises the split lane. No lane can rise twice in a row.
                if n == 3 and not seq[1] & ~seq[0] & early:
                    continue
                end = n < 2 or bool(seq[-1] & ~seq[-2] & early)
                assert n < 3 or not end
                b = Block(state, bytes(seq), end)
                for phase in (0, 1):
                    blocks.add(phased(b, phase))
    return dictionary(words, blocks, early=early)


def single_early(data, early, catalog):
    validate(data)
    bases, code, entries, size = catalog
    pieces = [phased(b, i%2) for i, b in enumerate(split(bytes(data), early))]
    ram = bytearray([0xa5])*(8*((len(data)+1)//2+1))
    targets, indices = [], []
    start = 0
    for k, b in enumerate(pieces[:-1]):
        # Address is the actual high-clock state, before late data changes.
        pos = (start//2+2)*8+1+(data[start] | (data[start+1] & early))
        assert not indices or pos//8 > indices[-1][0]//8
        ram[pos], addr = entries[pieces[k+2]] if k+2 < len(pieces) else (0, None)
        indices.append((pos, addr))
        targets.append(entries[pieces[k+1]][1])
        start += len(b.sequence)
    return Image(bases, code, entries[pieces[0]][1], RX+data[0], ram,
                 indices, len(pieces), len(entries), size,
                 seed=entries[pieces[1]][0] if targets else 0, destinations=targets)


def lane_plan(early, bounds):
    plans = {p: (2 if early & (1 << p) else 1, 1) for p in (1, 2)}
    for p, (up, down) in plans.items():
        if min(*slack(3, up, ARTIX, bounds[p].rise),
               *slack(3, down, ARTIX, bounds[p].fall)) <= 1.:
            raise Unsupported("insufficient TX margin")
    return plans, bounds


# Start with GPD=1, TCK low. No target is driven on SWDIO.
# One stale byte on entry, then one stale sample at the first fall.
# The last two bytes drain without a further rising edge.
HIGH, STORE, SAMPLE = 0x16200c, 0x01888402, 0x47a00d
RAW_RX = (0x71801a, 0x12, HIGH, STORE, SAMPLE, 0x12, STORE, SAMPLE, STORE)


def raw_rx(bits, delay):
    if not bits or not aperture(5, 1)[0] < delay < aperture(5, 1)[1]:
        raise Deadline("raw SWD receive window")
    e = LinearTrain(4, 0, 0, bits, delay, 3)
    e.r[GPD], e.accesses, e.sample_ticks = 1, [], []
    e.ram = bytearray([0xa5])*(len(bits)+3)
    e.arrivals = [(2+3*j)*NS+delay for j in range(len(bits))]
    e.r[6], e.r[7] = BASE+20, len(bits)-1
    head = RAW_RX[0]
    assert head & 31 == 26
    end = (e.r[head >> 14 & 15]-BASE)//4
    count = e.r[head >> 20 & 15]+1
    e.step(0x12)  # one issue slot for the supervisor
    e.step(RAW_RX[1])
    for ins in RAW_RX[2:end]*count + RAW_RX[end:]:
        e.step(ins)
    assert e.rises == list(range(2, 3*len(bits), 3))
    assert e.lows == [t+2 for t in e.rises]
    assert e.sample_ticks[1:] == [t+5 for t in e.rises]
    assert e.captured == [-1]+list(range(len(bits)))
    assert e.r[2] == BANK[0]+len(bits)+2 and e.ram[-1] == 0xa5
    assert [v >> 2 & 1 for v in e.ram[2:-1]] == bits


def raw_swd(words):
    # TX is the subset with the TDI lane held low. The JTAG model
    # additionally stores an unused dummy input on every rising edge.
    catalog = table(words, 4)
    tx = lane_plan(4, {1: Skew((0., 0.), (0., 0.)), 2: PAIRED})
    rng = Random(0x55a)
    for n in (1, 2, 3, 31, 32, 33, 64, 65, 4097, LIMIT):
        bits = [rng.randrange(2) for _ in range(n)]
        data = [v << 2 for v in bits]
        _, e = run(words, data, img=single_early(data, 4, catalog), tx=tx)
        verify_tx(e.levels, e.rises, data, {2: (2, 1)}, H5_SWD, {2: PAIRED})
        for delay in (19.2, 32.2):
            raw_rx(bits, delay)
    print(f"PASS  raw SWD synthesis, separate TX and RX {n} bits, no turnaround")


def check_jtag(words):
    hard = interleaved(words, extra=7)
    for early in (2, 4):
        catalog = table(words, early)
        bounds = {p: PAIRED if early & (1 << p) else Skew((-1., 1.), (-1., 1.))
                  for p in (1, 2)}
        tx = lane_plan(early, bounds)
        reject(Unsupported, lambda: lane_plan(early, {1: PAIRED, 2: PAIRED}))
        for n in range(1, 7):
            for seq in product((0, 2, 4, 6), repeat=n):
                run(words, seq, img=single_early(seq, early, catalog), tx=tx)
        # Reach each concrete label. A 3-clock prefix changes parity,
        # a 2-clock one only changes phase. Both can exit to any level.
        for block in catalog[2]:
            phase = max(0, block.phase)
            odd = block.state & 1
            prefix = [0]
            if odd:
                prefix.extend((0, 6, 0))
            if odd ^ phase:
                prefix.extend((6, 0))
            prefix[-1] = block.state & 6
            data = prefix+list(block.sequence)
            parts = list(split(bytes(data), early))
            idx = len(parts)-1-int(not block.end)
            assert phased(parts[idx], idx & 1) == block
            run(words, data, img=single_early(data, early, catalog), tx=tx)
        rng = Random(14650)
        for data in ([0]*LIMIT, [2, 4]*(LIMIT//2), [2*rng.randrange(4) for _ in range(LIMIT)],
                     interleaved(words, 1), hard):
            img = single_early(data, early, catalog)
            _, e = run(words, data, img=img, tx=tx)
            assert e.min_ready >= 6 and (e.min_reuse is None or e.min_reuse >= 8)
        print(f"PASS  early={early}, {img.unique} entries, {img.size} B code, {len(img.memory)} B RAM, "
              "5460 short inputs, zero, alternating, random and interleaved 32708")
    reject(Unsupported, lambda: schedule(words[:578], hard))
    reject(Unsupported, lambda: unified(words, hard, 0, three=True))
    failure = reject(Unsupported, lambda: unified(words, hard, 1, three=True))
    print(f"BASELINE  old layout, two early lanes, seven inserted symbols, {failure}")
    sizes = []
    for seed in range(32):
        data = interleaved(words, seed)
        img = unified(words, data, 1, three=True)
        _, e = run(words, data, img=img)
        sizes.append(img.size)
        if seed == 1:
            print(f"PASS  depth 125, {img.size} B code, {len(img.memory)} B RAM, "
                  f"{img.unique} bodies, slack {e.min_ready}/{e.min_reuse}")
            _, slow = run(words, data, Schedule(latency=4), img=img)
            assert slow.min_ready == 4
            for cfg in (Schedule(service=3), Schedule(latency=10), Schedule(writeback=1),
                        Schedule(sample_error=1), Schedule(late_gpi=True)):
                reject(Deadline, lambda: run(words, data, cfg, img=img))
    data = interleaved(words, extra=5)
    img = unified(words, data, 1, three=True)
    run(words, data, img=img)
    print(f"PASS  two early lanes, five inserted symbols, {img.size} B code")
    print(f"PASS  32 permutations of depth 125, code {min(sizes)}..{max(sizes)} B")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--swd", type=Path)
    parser.add_argument("--jtag", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        code = swd_code(assemble(Path(tmp)))
        if args.swd:
            assert code + RAW_RX == unpack("<369I", args.swd.read_bytes())
            print("PASS  360 mixed SWD and 9 raw RX words match bunny_build")
        check_swd(code)
        words = alphabet(Path(tmp), args.jtag, cross=True, three=True)
        raw_swd(words)
        check_jtag(words)
