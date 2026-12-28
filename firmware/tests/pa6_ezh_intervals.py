# SPDX-License-Identifier: BSD-3-Clause
"""Offline bidirectional transitions between dictionary and counted JTAG intervals."""
from argparse import ArgumentParser
from dataclasses import replace
from pathlib import Path
from random import Random
from struct import pack_into
from tempfile import TemporaryDirectory

from pa6_ezh_cross import autonomous, compact_scan, interleaved, linear_spans, unified
from pa6_ezh_dict import (CODE, CODE_SPACE, LIMIT, RX, Deadline, Schedule, Unsupported,
                          assemble, reject, run)
from pa6_ezh_ends import (DENSE_CODE, DENSE_LIMIT, DENSE_RX, RX_LIMIT, SRAM4_END,
                          allocate, choose, refill_slots, slots, stream)
from pa6_ezh_local import ranges


def bands(words, extra, n):
    return ranges(words, extra, [(n, 180), (n, 360)])


def moved(words, extra, n):
    data = bands(words, extra, n)
    start = LIMIT-2*n
    for i in (start, 0, start//2):
        yield data[:i]+data[start:]+data[i:start]


def separated(words, extra, n):
    data = bands(words, extra, n)
    return data[-2*n:-n]+data[:-2*n]+data[-n:]


def verify(words, data, img):
    assert img.rx in (RX, DENSE_RX)
    assert img.size <= (CODE_SPACE if img.rx == RX else DENSE_CODE)
    assert img.rx+len(img.memory) <= (RX_LIMIT if img.rx == RX else SRAM4_END)
    assert max(img.code)+4 <= CODE+img.size <= img.rx
    _, e = run(words, data, img=img)
    if e.word_slack:
        # Preloaded addresses have no DFETCH completion tick.
        assert 0 <= img.loops-len(e.word_slack) <= 7
        assert e.r[2] == img.rx+len(img.memory) == img.bases[2]+4*len(e.word_slack)
        assert min(e.word_slack) >= 0
    return e


def baseline(words, data, dense_limit=DENSE_LIMIT):
    return unified(words, data, 1, three=True, local="near", fixed=True,
                   spans=next(linear_spans(words, data)), dense_limit=dense_limit)


def faults(words, data, img):
    for cfg in (Schedule(service=3), Schedule(latency=10), Schedule(writeback=1),
                Schedule(late_gpi=True), Schedule(sample_error=1)):
        reject(Deadline, lambda: run(words, data, cfg, img=img))
    reject(Deadline, lambda: run(words, data, delay_slots=1, img=img))
    for i in (0, img.loops//2, img.loops-1):
        damaged = replace(img, memory=bytearray(img.memory))
        pack_into("<I", damaged.memory, img.bases[2]-img.rx+4*i, CODE+1)
        assert reject(Deadline, lambda: run(words, data, img=damaged)) == "invalid loop end"


def checks(words):
    data = bands(words, 200, 6000)
    failure = reject(Unsupported, lambda: stream(words, data, dense=True, dense_limit=SRAM4_END))
    assert failure == "linear schedule requires 200432 B"
    print("BASELINE ", failure)
    fixed = unified(words, data, 1, three=True, local="large", fixed=True, threshold=140)
    verify(words, data, fixed)
    assert (fixed.size, len(fixed.memory)) == (116008, 86984)
    print("PASS  fixed stride 116008 B, RX 86984 B")

    img = baseline(words, data)
    e = verify(words, data, img)
    assert img.rx == RX
    assert (img.size, len(img.memory), img.loops) == (92956, 86188, 17)
    assert (len(e.targets), len(e.rises), len(e.taken)) == (4391, LIMIT, LIMIT+1)
    assert (e.min_ready, e.min_reuse, min(e.word_slack)) == (6, 8, 303)
    _, slow = run(words, data, Schedule(latency=4), img=img)
    assert (slow.min_ready, slow.min_reuse, min(slow.word_slack)) == (4, 6, 301)
    print("PASS  32708 clocks, 4391 branches, 17 loops, 92956 B, RX 86188 B, slack 6/8/303")
    faults(words, data, img)
    print("PASS  six timing faults and first, middle, last corrupt loop pointers detected")

    data = separated(words, 500, 8000)
    img = baseline(words, data)
    verify(words, data, img)
    assert (img.size, len(img.memory), img.loops) == (106676, 86052, 23)
    print("PASS  two separated intervals, 106676 B, RX 86052 B, 23 loops")
    data = bands(words, 1000, 12000)
    failure = reject(Unsupported, lambda: baseline(words, data))
    assert "linear intervals need 140096 B code, 76884 B data" in failure
    img = baseline(words, data, SRAM4_END)
    assert img.rx == DENSE_RX and (img.size, len(img.memory)) == (140096, 76884)
    verify(words, data, img)
    print("BASELINE  140096 B, RX 76884 B required extended allocation")

    name, img = autonomous(words, data)
    assert name == "linear-1" and img.rx == RX
    assert (img.size, len(img.memory), img.loops) == (105152, 76956, 41)
    e = verify(words, data, img)
    assert (len(e.targets), len(e.rises), len(e.taken)) == (2739, LIMIT, LIMIT+1)
    assert (e.min_ready, e.min_reuse, min(e.word_slack)) == (6, 8, 216)
    _, slow = run(words, data, Schedule(latency=4), img=img)
    assert (slow.min_ready, slow.min_reuse, min(slow.word_slack)) == (4, 6, 214)
    faults(words, data, img)
    print("PASS  original banks, 105152 B, RX 76956 B, 41 loops, latency 2/4, nine faults")

    data = separated(words, 500, 8000)
    name, img = compact_scan(words, data)
    e = verify(words, data, img)
    assert (img.size, len(img.memory), img.loops, len(e.word_slack)) == (69972, 86100, 32, 27)
    assert img.bases[1] == img.ends[0] and img.seed == img.ends[4]
    bad = replace(img, seed=CODE+1)
    assert reject(Deadline, lambda: run(words, data, img=bad)) == "invalid loop end"
    print("PASS  two regions, five preloaded ends, 27 reads, corrupt initial CFM detected")
    reject(ValueError, lambda: compact_scan(words, data, dense_limit=SRAM4_END+1))
    reject(ValueError, lambda: unified(words, data, 1, three=True, local="near", fixed=True,
                                      spans=((1, 0),)))


def paired_boundaries():
    # One free tick immediately before a loop must not make a missing
    # end available. With an older end ready, the read is for a later loop.
    data = [0]+[2, 4]*4+[0, 0]+[2, 4]*30+[0]+[2, 4]*21
    options = list(refill_slots(data, list(slots(data, 4))))
    assert [i for i, _ in options] == [0, 9, 10, 71]
    chosen = choose(options[1:], 2, 2, cold=True)
    assert list(chosen) == [71]
    chosen = choose(options, 2, 2, cold=True)
    assigned, reads = allocate(options, chosen, 2, cold=True)
    assert assigned == {10: 0, 71: 1} and reads == {0: 0, 9: 1}
    print("PASS  adjacent refill cannot feed the immediate loop")


def isolated(words):
    # No two adjacent idle early slots. Take the same pseudorandom
    # prefix family as bands(), then force a zero before each run.
    rng = Random(1)
    cut = LIMIT-26000
    data = interleaved(words, 1, extra=1000)[:cut]
    for low, high in ((230, 310), (465, 590)):
        end = len(data)+13000
        while len(data) < end:
            a = rng.choice((2, 4))
            data.append(0)
            data.extend(([a, 6-a]*high)[:rng.randint(low, high)])
    data = data[:LIMIT]
    start = [i for i in range(cut, LIMIT) if not data[i] & ~data[i-1]]
    assert len(start) == 72 and start[0] == cut and all(data[i] == 0 for i in start)
    # Optimistic bound for a *single* linear region with seven end
    # registers. Charge zero instructions for every repeated bit, even
    # the first iteration. Only the separator and unrolled runs cost.
    states = {7: 0}
    for i, end in zip(start, start[1:]+[LIMIT]):
        costs = {}
        for ready, clocks in states.items():
            refill = min(7, ready+1)
            costs[refill] = min(costs.get(refill, LIMIT), clocks+end-i)
            if ready:
                costs[ready-1] = min(costs.get(ready-1, LIMIT), clocks+1)
        states = costs
    assert 12*min(states.values()) == 129180 > CODE_SPACE
    failure = reject(Unsupported, lambda: autonomous(words, data))
    assert "RX requires 71168 B" in failure
    print("LIMIT  72 isolated zero separators, linear suffix alone >=129180 B, dense RX 71168 B")


def matrix(words):
    sizes = []
    for extra in (200, 500, 1000):
        for n in (6000, 8000, 10000, 12000, 14000):
            for data in moved(words, extra, n):
                _, img = compact_scan(words, data)
                verify(words, data, img)
                sizes.append(img.size)
                assert img.rx == RX
    print(f"PASS  {len(sizes)} moved packets, original banks, code {min(sizes)}..{max(sizes)} B")
    for extra in (200, 500, 1000):
        for n in (8000, 9000, 10000, 11000):
            data = separated(words, extra, n)
            name, img = compact_scan(words, data)
            assert name == "linear-2" and img.rx == RX
            verify(words, data, img)
    print("PASS  12 separated full packets")
    rng = Random(481)
    for _ in range(350):
        data = [rng.randrange(4)*2 for _ in range(rng.randrange(28))]
        for _ in range(rng.randint(1, 5)):
            a = rng.choice((2, 4))
            data.extend(([a, 6-a]*600)[:rng.randrange(140, 1180)])
            data.extend(rng.randrange(4)*2 for _ in range(rng.randrange(530)))
        _, img = compact_scan(words, data)
        verify(words, data, img)
    print("PASS  350 randomized joins")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--full", action="store_true")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        words = assemble(Path(tmp), args.reference, cross=True, three=True)
        paired_boundaries()
        checks(words)
        isolated(words)
        if args.full:
            matrix(words)
