# SPDX-License-Identifier: BSD-3-Clause
"""Offline PA6 JTAG. Overlap byte-index windows and share long paths."""
from argparse import ArgumentParser
from collections import Counter
from dataclasses import dataclass, replace
from itertools import product
from pathlib import Path
from random import Random
import tempfile

from pa6_ezh_dict import (BASE, CODE, CODE_SPACE, LIMIT, RX, Block, Deadline, Image,
                          Schedule, Unsupported, alphabet, assemble, correction, reject,
                          run, split)
from pa6_ezh_ends import RX_LIMIT, schedule as previous
from pa6_ezh_lookahead import validate


def pack(sequence):
    # At most two occurrences of each symbol in a row. Limit a row to
    # four stores so that successive prefetches use different rows.
    row, start = 0, 0
    positions = []
    for j, symbol in enumerate(sequence):
        slot = sequence.count(symbol, start, j)
        if slot == 2 or j-start == 4:
            row += 8
            start, slot = j, 0
        positions.append(row+symbol+slot)
    return positions


@dataclass(frozen=True, kw_only=True)
class Repeat(Block):
    # One-based symbol numbers. The count is per occurrence, never in
    # the dictionary key. Only the first iteration belongs to sequence.
    setup: int
    enter: int
    width: int

    def expand(self, count):
        seq = self.sequence
        return seq[:self.enter]+seq[self.enter:self.enter+self.width]*count+seq[self.enter:]


def merge(data, parts, start, end, part, stride):
    # The free slot at the start of the alternating run becomes
    # TIGHT_LOOP. Take at most two earlier pieces for setup and count.
    enter = start+int(not data[start+1] & ~data[start])
    stop = enter
    while (stop < end-4 and data[stop+1] in (2, 4)
           and not data[stop] & data[stop+1]):
        stop += 1
    length = stop-enter
    if length < 2*stride:
        return False
    width = stride*((length+256*stride-1)//(256*stride))
    count = length//width-1
    for pos in range(len(parts)-1, max(-1, len(parts)-3), -1):
        begin, _, used = parts[pos]
        if used or enter-begin > 16:
            break
        setup = next((i for i in range(enter-1, begin, -1)
                      if not data[i] & ~data[i-1]), None)
        if setup is None or enter-setup+width > 170:
            continue
        seq = data[begin+1:enter+width+1]+data[enter+width*(count+1)+1:end+1]
        key = Repeat(data[begin], seq, part.end, setup=setup-begin,
                     enter=enter-begin, width=width)
        parts[pos:] = [(begin, key, count)]
        return True
    return False


def successor_phase(b):
    # A reset can use either register order. Distribute the incoming
    # tokens of later pieces between both windows by encoded length.
    return len(b.sequence) % 2 if len(b.sequence) >= 4 else 1-b.phase


def classify(data, stride, factor=0):
    data = bytes(data)
    start, parts = 0, []
    chunks = list(split(data))
    # A commonly recurring long piece may be cheaper stored intact
    # than combined with many different loop setup prefixes.
    usage = Counter((part.state & 6, part.sequence) for part in chunks)
    for part in chunks:
        end = start+len(part.sequence)
        limit = max(12, factor*usage[part.state & 6, part.sequence])
        if not (stride and end-start >= limit and merge(data, parts, start, end, part, stride)):
            parts.append((start, part, 0))
        start = end
    # Phase denotes the register holding the next branch token upon
    # entry (0=CFM, 1=RA). A long piece initializes both registers.
    phase = 0
    for _, part, count in parts:
        state = part.state & 6
        reset = part.end or len(part.sequence) >= 4
        # A very early TIGHT_LOOP cannot wait for an entry load.
        # It takes the count from the incoming register instead.
        early_count = count and (part.enter < 4 or part.setup == 1)
        key = replace(part, state=state, phase=phase if early_count or not reset else -1)
        yield state+phase, key, count
        phase = successor_phase(key) if not key.end else 0


def positions_for(b, count):
    if not isinstance(b, Repeat):
        # Separate the rows preceding the reads at 0, 2 and next
        # entry. For five symbols the first three cannot all match.
        if not b.end and len(b.sequence) == 5:
            return pack(b.sequence[:3])+[8+b.sequence[3], 9+b.sequence[4]]
        if not b.end and len(b.sequence) == 4:
            return [8*(i//2)+y+i%2 for i, y in enumerate(b.sequence)]
        return pack(b.sequence)
    seq = b.expand(count)
    start = b.enter-1
    row = pack(seq[:start])
    base = (row[-1] & ~7)+8
    # The loop begins at the store of the separator and ends just
    # before the store of the final alternating symbol. The separator
    # may be zero only on entry. POST/PRE must not depend on its value.
    stride = 4 if b.width % 4 == 0 else 2
    stop = start+b.width*(count+1)
    for i in range(stop-start):
        row.append(base+8*(i//stride)+seq[start+i]+(i%stride)//2)
    base = (row[-1] & ~7)+8
    # Paired rows keep the two tail reads and the next entry apart.
    row.extend(base+8*(i//2)+y+i%2 for i, y in enumerate(seq[stop:]))
    return row


def layout(parts):
    users = {}
    for group, b, _ in parts:
        users[b] = users.get(b, 0) | (1 << (group & 1))
    bases, shifts, addresses = [], [], {}
    cursor = BASE
    for x in range(0, 8, 2):
        # [CFM only][both][RA only]. Allow different byte tokens to
        # denote the same physical address from either side.
        # users is in scan order. Stable sorting breaks ties by first use.
        left, common, right = (
            sorted((b for b, mask in users.items() if b.state == x and mask == kind),
                   key=lambda b: b.size)
            for kind in (1, 3, 2))
        group = left+common+right
        for shift in range(5, 10):
            step = 1 << shift
            starts, offset = {}, 0
            for b in group:
                starts[b] = offset
                offset += (b.size+step-1)//step
            second = starts[group[len(left)]] if common or right else 0
            if (all(starts[b] < 256 for b in left+common)
                    and all(starts[b]-second < 256 for b in common+right)):
                break
        else:
            raise Unsupported(f"window {x} exceeds byte-index range")
        bases.extend((cursor, cursor+second*step))
        shifts.extend((shift, shift))
        for b, index in starts.items():
            addresses[b] = cursor+index*step
        if group:
            cursor = addresses[group[-1]]+group[-1].size
    size = cursor-CODE+12
    if size > CODE_SPACE:
        raise Unsupported(f"overlapping windows need {size} B")
    return bases, shifts, addresses, size


def loads(b):
    # (clock offset, token distance, first LDRB_PRE template).
    near, far = (78, 126) if successor_phase(b) else (126, 78)
    if isinstance(b, Repeat):
        n = len(b.sequence)
        tail = () if b.end else ((n-4, 1, near), (n-2, 2, far))
        return ((0, 0, 126),)+tail if b.phase < 0 else tail
    if b.end:
        return ()
    if b.phase < 0:
        return ((0, 1, near), (2, 2, far))
    return ((0, 2, far),)


def compile_piece(words, b, row, shifts):
    reads = {i: op for i, _, op in loads(b)}
    old = b.state
    for j, new in enumerate(b.sequence):
        rise = new & ~old
        advance = 8 if not j else (row[j] & ~7)-(row[j-1] & ~7)
        if isinstance(b, Repeat) and b.enter <= j < b.enter+b.width:
            # ADD sets a lane even on the first transition from 00.
            # AND clears its opposite on all subsequent iterations.
            op = 72+3*(new//2-1)
            yield words[op+advance//8]
            yield words[op+2]
            yield words[1+(row[j] & 1)]
            old = new
            continue
        if isinstance(b, Repeat) and j+1 == b.setup:
            assert not rise
            distance = b.enter-b.setup+b.width
            yield words[(173 if b.phase != 0 else 344)+distance]
        elif isinstance(b, Repeat) and j+1 == b.enter:
            assert not rise
            yield words[172 if b.phase != 0 else 344]
        elif j in reads:
            yield words[reads[j]+rise//2]
            advance -= 16
        elif not b.end and j == len(row)-1:
            assert not rise
            phase = successor_phase(b)
            group = new | phase
            branch = 82 if phase else 25
            yield words[branch+5*group+shifts[group]-5]
        else:
            yield words[6+rise]
        yield correction(words, advance-1-(old & ~new))
        yield words[1+(row[j] & 1)]
        old = new
    if b.end:
        yield from (words[0], words[0], words[3], words[4])


def windows(words, data, stride=2, factor=0):
    validate(data)
    if stride not in (0, 2, 4):
        raise ValueError("invalid loop stride")
    parts = list(classify(data, stride, factor))
    bases, shifts, addresses, size = layout(parts)
    rows = {b: positions_for(b, 0) for b in addresses}
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[1]}
    for b, address in addresses.items():
        body = list(compile_piece(words, b, rows[b], shifts))
        assert 4*len(body) == b.size
        for j, word in enumerate(body):
            pc = address+4*j
            assert pc not in code and BASE <= pc < CODE+size
            code[pc] = word
    tokens, targets = [], []
    for group, b, _ in parts:
        token = (addresses[b]-bases[group]) >> shifts[group]
        assert 0 <= token < 256 and bases[group]+(token << shifts[group]) == addresses[b]
        tokens.append(token)
        targets.append(addresses[b])
    tokens.extend((0, 0))

    # The previous piece loads the second successor token into the
    # incoming register. For a short setup prefix replace it by count.
    def control(k, ahead):
        if not ahead:
            return parts[k][2], None
        if ahead == 2 and k+1 < len(parts):
            _, pending, count = parts[k+1]
            if count and pending.phase >= 0:
                return count, None
        target = k+ahead
        return tokens[target], targets[target] if target < len(parts) else None

    positions, indices = [data[0]], []
    memory = bytearray([0xa5])*(RX_LIMIT-RX)
    counts, ends = [], []
    for k, (_, b, count) in enumerate(parts):
        start = len(positions)
        base = (positions[-1] & ~7)+8
        row = rows[b]
        if count:
            row = positions_for(b, count)
            counts.append(count)
            ends.append(addresses[b]+12*(b.enter+b.width)-4)
        positions.extend(base+p for p in row)
        for j, ahead, _ in loads(b):
            i = start+j+(count*b.width if count and ahead else 0)
            offset = (positions[i-1] & ~7)+17+(data[i-1] | data[i])
            assert not indices or offset//8 > indices[-1][0]//8
            if offset >= len(memory):
                raise Unsupported("window control overflow")
            memory[offset], dest = control(k, ahead)
            indices.append((offset, dest))
    used = (positions[-1] & ~7)+16
    if used > len(memory):
        raise Unsupported(f"window RX requires {used} B")
    return Image(bases, code, targets[0], RX+data[0], memory[:used],
                 indices, len(parts), len(addresses), size, seed=control(-1, 2)[0],
                 destinations=targets[1:], counts=counts, ends=ends, loops=len(counts),
                 rx=RX, positions=positions)


def schedule(words, data):
    """Select a complete immutable image. No mid-scan fallback."""
    failures = []
    for stride, factor in ((4, 12), (2, 12), (2, 10), (2, 9), (2, 0), (4, 0), (0, 0)):
        try:
            return f"windows-{stride}-{factor}", windows(words, data, stride, factor)
        except Unsupported as error:
            failures.append(str(error))
    try:
        return previous(words, data)
    except Unsupported as error:
        failures.append(str(error))
    raise Unsupported(" / ".join(dict.fromkeys(failures)))


def mixed(n=300, seed=1, vary=False):
    rng = Random(seed)
    data = []
    for _ in range(n):
        data.extend(2*rng.randrange(4) for _ in range(18000//n))
        pairs = rng.randint(3600//n, 10800//n) if vary else 7354//n
        data.extend([2, 4]*pairs)
    data.extend(2*rng.randrange(4) for _ in range(LIMIT-len(data)))
    return data[:LIMIT]


def saturation(depth):
    # Four transitions force phase 0. The extra pair forces phase 1.
    # Every legal nonterminal piece is reached from both registers.
    data = [0]
    for b in sorted(alphabet(depth), key=lambda item: (item.state, item.sequence)):
        if b.end or b.state & 1:
            continue
        for flip in (True, False):
            data.extend((0, 2, 6, b.state))
            if flip:
                data.extend((6, b.state))
            data.extend(b.sequence)
    assert len(data) <= LIMIT
    return data+[0]*(LIMIT-len(data))


def capacity(words):
    # Each nonterminal key costs at most one 128-byte slot. The sole
    # drain costs at most two. Subsets cannot increase these bounds.
    counts = Counter()
    for b in alphabet(10):
        if b.state & 1:
            continue
        row = positions_for(b, 0)
        used = 8*(row[-1]//8+1) if row else 0
        if b.end:
            assert b.size <= 256 and used <= 4*len(row)+8
        else:
            assert b.size <= 128 and used <= 4*len(row)
            counts[b.state, len(row)] += 1
    for x in range(0, 8, 2):
        assert [counts[x, n] for n in range(2, 11)] == [9, 20]+[24]*7
    assert 29+24*7+2 <= 256
    code_bound = 76+128*(4*(29*2+24*7)+2)
    rx_bound = 16+4*(LIMIT-1)+8
    assert code_bound <= CODE_SPACE and rx_bound <= RX_LIMIT-RX
    data = saturation(10)
    image = windows(words, data, 0)
    assert image.unique == 905 and image.size <= code_bound and len(image.memory) <= rx_bound
    run(words, data, img=image)
    print(f"PASS  depth 10, {image.unique} bodies, bounds {code_bound} B / {rx_bound} B")
    # Worst RX density. Constant two-clock pieces fill one row each.
    data = [0]*LIMIT
    image = windows(words, data, 0)
    run(words, data, img=image)
    assert len(image.memory) <= rx_bound
    print(f"PASS  repeated 00, RX {len(image.memory)} B")
    data = saturation(13)
    groups = {b for g, b, _ in classify(data, 0) if g == 0}
    assert len(groups) >= 29+24*10 > 256
    print("REJECT depth 13", reject(Unsupported, lambda: schedule(words, data)))


def regression(words):
    data = mixed()
    print("OLD  ", reject(Unsupported, lambda: previous(words, data)))
    name, image = schedule(words, data)
    assert (name, image.size, len(image.memory)) == ("windows-4-12", 63268, 94184)
    assert {b.phase for _, b, c in classify(data, 4, 12) if c} == {-1, 0, 1}
    for variant, img in ((name, image), ("intact", windows(words, data, 0)),
                         ("pairs", windows(words, data, 2, 12)),
                         ("all loops", windows(words, data, 4, 0))):
        _, e = run(words, data, img=img)
        assert (e.min_ready, e.min_reuse) == (6, 8)
        print(f"PASS  {variant}, {img.uses} pieces, {img.unique} entries, {img.loops} loops, "
              f"code {img.size}, RX {len(img.memory)}, queued {e.queued}, "
              f"slack {e.min_ready}/{e.min_reuse}")
    _, slow = run(words, data, img=image, cfg=Schedule(latency=4))
    assert slow.min_ready == 4
    for cfg in (Schedule(service=3), Schedule(latency=9), Schedule(writeback=1),
                Schedule(late_gpi=True), Schedule(sample_error=1)):
        print("REJECT", reject(Deadline, lambda: run(words, data, img=image, cfg=cfg)))
    damaged = replace(image, seed=255)
    print("REJECT altered initial token", reject(Deadline, lambda: run(words, data, img=damaged)))
    for invalid in ([], [1], [8], [0]*(LIMIT+1)):
        reject(ValueError, lambda: schedule(words, invalid))


def checks(words):
    regression(words)
    capacity(words)
    for n in range(1, 7):
        for data in product((0, 2, 4, 6), repeat=n):
            run(words, data, img=windows(words, data, 0))
    print("PASS  all 5460 nonempty scans up to six clocks")
    rng = Random(55069)
    for n in (5, 6, 7, 8, 9, 10, 12, 13, 22, 255, 256, 257, 258, 259, 512, 513, 514, 4096):
        for lane in (2, 4):
            for tail in range(5):
                data = [2*rng.randrange(4) for _ in range(19)]+[lane, lane ^ 6]*n
                data.extend(2*rng.randrange(4) for _ in range(tail))
                for stride in (2, 4):
                    run(words, data, img=windows(words, data, stride))
    print("PASS  loop width changes, both lanes, terminal drains")
    for vary in (False, True):
        sizes, rx = [], []
        for seed in range(32):
            data = mixed(300, seed, vary)
            name, img = schedule(words, data)
            _, e = run(words, data, img=img)
            assert name == "windows-4-12" and e.min_ready >= 6 and e.min_reuse >= 8
            sizes.append(img.size)
            rx.append(len(img.memory))
        print(f"PASS  32/32 varying={vary}, code {min(sizes)}..{max(sizes)}, "
              f"RX {min(rx)}..{max(rx)}")
    for n in (350, 400, 450, 500, 600, 700, 800, 900, 1000):
        data = mixed(n, vary=True)
        name, img = schedule(words, data)
        _, e = run(words, data, img=img)
        assert e.min_ready >= 6 and e.min_reuse >= 8
        print(f"PASS  {n} variable groups before clipping, {name}, code {img.size}, "
              f"RX {len(img.memory)}, slack {e.min_ready}/{e.min_reuse}")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="reference with SHARED_WINDOWS enabled")
    with tempfile.TemporaryDirectory() as directory:
        checks(assemble(Path(directory), parser.parse_args().reference, windows=True))
