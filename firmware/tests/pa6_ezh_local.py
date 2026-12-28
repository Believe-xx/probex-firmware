# SPDX-License-Identifier: BSD-3-Clause
"""Offline 150 MHz EZH. Two independent polarity-sensitive JTAG outputs."""
from argparse import ArgumentParser
from itertools import product
from pathlib import Path
from random import Random
from tempfile import TemporaryDirectory

from pa6_ezh_cross import autonomous, interleaved, unified
from pa6_ezh_ends import SRAM4_END, stream
from pa6_ezh_dict import (CODE_SPACE, LIMIT, Deadline, Schedule, Unsupported,
                          assemble, reject, run)


def scattered(words):
    rng = Random(1)
    chain = iter(interleaved(words, 1, extra=15))
    data = []
    while len(data) < LIMIT:
        data.extend(next(chain) for _ in range(rng.randint(200, 400)))
        a = rng.choice((2, 4))
        data.extend(([a, 6-a]*160)[:rng.randint(80, 160)])
    return data[:LIMIT]


def many_loops():
    rng = Random(22)
    data = [0]
    while len(data) < LIMIT:
        data.extend(2*rng.randrange(4) for _ in range(rng.randrange(3, 23)))
        data.extend([0]*5)
        a = rng.choice((2, 4))
        data.extend(([a, 6-a]*350)[:rng.randrange(32, 700)])
    return data[:LIMIT]


def ranges(words, extra, spans):
    """Append whole alternating runs. Truncate only at the packet boundary."""
    rng = Random(1)
    data = interleaved(words, 1, extra=extra)[:LIMIT-sum(size for size, _ in spans)]
    data.append(0)
    for size, low in spans:
        end = len(data)+size
        while len(data) < end:
            a = rng.choice((2, 4))
            data.extend(([a, 6-a]*low)[:rng.randint(low, 2*low)])
            data.append(0 if rng.randrange(2) else data[-1])
    return data[:LIMIT]


def check_image(words, data, expected, *, bank=None, threshold=None):
    assert len(data) == LIMIT
    if bank:
        img = unified(words, data, 1, three=True, local=bank, threshold=threshold)
        name = f"{bank}/{threshold}"
    else:
        name, img = autonomous(words, data)
    assert (img.size, len(img.memory), img.loops) == expected
    assert img.size <= CODE_SPACE and len(img.memory) <= 128*1024
    _, e = run(words, data, img=img)
    _, slow = run(words, data, Schedule(latency=4), img=img)
    assert e.min_ready >= 3 and e.min_reuse >= 8
    assert slow.min_ready >= 1 and slow.min_reuse >= 6
    print(f"PASS  {name}, code {img.size} B, RX {len(img.memory)} B, "
          f"{img.loops} loops, slack {e.min_ready}/{e.min_reuse}, "
          f"latency 4 slack {slow.min_ready}/{slow.min_reuse}")
    return img


def boundaries(words):
    rng = Random(43)
    lengths = (31, 32, 33, 127, 128, 129, 169, 170, 171, 1023, 1024, 1041)
    banks = ("loops", "large", "near", "direct")
    for i in range(480):
        data = [2*rng.randrange(4) for _ in range(rng.randrange(1, 15))]
        for _ in range(rng.randrange(1, 6)):
            a = rng.choice((2, 4))
            data.extend(([a, 6-a]*600)[:rng.choice(lengths)])
            data.extend(2*rng.randrange(4) for _ in range(rng.randrange(26)))
        img = unified(words, data, 1, three=True, local=banks[i % 4], threshold=32)
        run(words, data, img=img)
    print("PASS  480 loop boundaries across four window layouts")


def check(words, full):
    data = interleaved(words, 1, extra=7)
    baseline = reject(Unsupported, lambda: unified(words, data, 1, three=True))
    assert baseline == "combined paths need 170096 B"
    print("BASELINE ", baseline)
    img = check_image(words, data, (60672, 81504, 0))
    assert (img.uses, img.unique, len(img.code)) == (1094, 452, 8851)
    for cfg in (Schedule(service=3), Schedule(latency=10), Schedule(writeback=1),
                Schedule(sample_error=1), Schedule(late_gpi=True)):
        reject(Deadline, lambda: run(words, data, cfg, img=img))
    reject(Deadline, lambda: run(words, data, delay_slots=1, img=img))
    print("PASS  incorrect latency, bus service, writeback, GPI, TDO and branch timing rejected")

    data = interleaved(words, 1, extra=50)[:-12000]+[2, 4]*6000
    img = check_image(words, data, (58808, 79672, 1))
    assert img.counts == [248]
    check_image(words, ranges(words, 15, [(8000, 180)]), (97108, 79352, 0))
    check_image(words, scattered(words), (117260, 84248, 54), bank="loops", threshold=140)
    check_image(words, many_loops(), (18328, 70544, 87), bank="near", threshold=64)

    for length in range(1, 7):
        for data in product((0, 2, 4, 6), repeat=length):
            run(words, data, img=unified(words, data, 1, three=True, local="near"))
    print("PASS  all 5460 streams up to six clocks")
    for data in ([0]*LIMIT, [2, 4]*(LIMIT//2)):
        name, img = autonomous(words, data)
        run(words, data, img=img)
        print(f"PASS  {name}, {img.size} B, {len(img.memory)} B")
    for invalid in ([], [0, 1], [6]*(LIMIT+1)):
        reject(ValueError, lambda: autonomous(words, invalid))

    data = ranges(words, 50, [(6000, 180), (6000, 360)])
    failure = reject(Unsupported, lambda: unified(words, data, 1, three=True,
                                                local="large", threshold=140))
    failure += reject(Unsupported, lambda: stream(words, data, dense=True))
    assert "combined paths need 138920 B" in failure and "RX requires 71504 B" in failure
    print("BASELINE  default budgets, one layout needs 138920 B, dense RX needs 71504 B")
    img = stream(words, data, dense=True, dense_limit=0x20042000)
    assert (img.size, len(img.memory), img.loops) == (140048, 72456, 245)
    assert img.rx+len(img.memory) <= 0x20042000
    _, e = run(words, data, img=img)
    assert min(e.word_slack) == 30 and e.min_ready == 9 and e.min_reuse == 8
    print("PASS  extended dense layout, 140048 B, 72456 B, 245 loops")
    reject(ValueError, lambda: autonomous(words, data, dense_limit=SRAM4_END+1))

    data = ranges(words, 200, [(6000, 180), (6000, 360)])
    failure = reject(Unsupported, lambda: stream(words, data, dense=True, dense_limit=SRAM4_END))
    failure += reject(Unsupported, lambda: unified(words, data, 1, three=True,
                                                 local="large", threshold=140))
    assert "linear schedule requires 200432 B" in failure
    assert "combined paths need 155804 B" in failure
    print("BASELINE  extra=200, even with all SRAM4, dense loop program needs 200432 B")

    if full:
        boundaries(words)
        sizes = []
        for extra in (7, 10, 15, 20, 30, 50, 100):
            for seed in range(16):
                data = interleaved(words, seed, extra=extra)
                name, img = autonomous(words, data)
                run(words, data, img=img)
                sizes.append(img.size)
        print(f"PASS  {len(sizes)} full packets, code {min(sizes)}..{max(sizes)} B")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="CROSS_WINDOWS + THREE_DROPS binary")
    parser.add_argument("--full", action="store_true", help="also replay 112 full packets")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        check(assemble(Path(tmp), args.reference, cross=True, three=True), args.full)
