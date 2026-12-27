# SPDX-License-Identifier: BSD-3-Clause
"""Offline dual-index and variable repeat-count EZH scans. No probe access."""
from argparse import ArgumentParser
from dataclasses import dataclass, replace
from functools import lru_cache
from itertools import product
from pathlib import Path
from random import Random
import tempfile

from pa6_ezh_dict import (BASE, CFM, CODE, CODE_SPACE, LIMIT, PC, RX, Deadline, Image,
                          Schedule, Unsupported, alternating, assemble, correction,
                          dictionary, fixed_table, reject, run, select, split)


# Word offsets in the LOOKAHEAD section of pa6_ezh_dict.S.
LOOP = (122, 153, 154, 155)
SET_STOP, MASK, ADD_SEP, SUB_SEP = 123, 124, 125, 134
LOAD = {1: 135, 3: 137, 15: 127}  # first of the two alternating lanes
FIXED_BRANCH = {0: 139, PC: 146}
VARIABLE_BRANCH = {0: 156, PC: 157, CFM: 158}



def validate(data):
    if not 1 <= len(data) <= LIMIT or any(value & ~6 for value in data):
        raise ValueError("invalid JTAG stream")


def phased(block, phase):
    # Both phases share one terminal instruction sequence.
    return block if block.end else replace(block, phase=phase)


@lru_cache(None)
def shift_table(words):
    entries = fixed_table(words, True)[2]
    return dictionary(words, {phased(b, p) for b in entries for p in (0, 1)})


def token_offset(data, i):
    return ((i-1)//2+2)*8+1+(data[i-1] | data[i])


def ahead(words, data, fixed=False):
    """Preload destination 1 in CFM. Block k loads k+2, jumps to k+1."""
    validate(data)
    blocks = [phased(b, k % 2) for k, b in enumerate(split(bytes(data)))]
    bases, code, entries, size = shift_table(words) if fixed else dictionary(words, blocks)
    if any(b not in entries for b in blocks):
        raise Unsupported("outside fixed shift table")
    memory = bytearray([0xa5]*(8*((len(data)+1)//2+1)))
    indices, targets = [], []
    start = 0
    for k, block in enumerate(blocks[:-1]):
        offset = token_offset(data, start+1)
        assert not indices or offset//8 > indices[-1][0]//8
        # Last nonterminal prefetch is a bounded, unused read. It can
        # never determine the final branch, which uses the other register.
        memory[offset], addr = entries[blocks[k+2]] if k+2 < len(blocks) else (0, None)
        indices.append((offset, addr))
        targets.append(entries[blocks[k+1]][1])
        start += len(block.sequence)
    return Image(bases, code, entries[blocks[0]][1], RX+data[0], memory,
                 indices, len(blocks), len(entries), size,
                 seed=entries[blocks[1]][0] if targets else 0, destinations=targets)


def pairs(data):
    """Parse even alternating runs separated by a hold or a clear."""
    phase = data[0]
    if phase not in (2, 4):
        raise Unsupported("not an alternating prefix")
    other = phase ^ 6
    lengths, start = [], 0
    while True:
        i = start
        while i+1 < len(data) and data[i] == phase and data[i+1] == other:
            i += 2
        lengths.append(i-start)
        if i == len(data):
            break
        if data[i] not in (0, other):
            raise Unsupported("wrong alternating separator")
        start = i+1
    if len(lengths) < 3 or len(lengths) % 2 == 0:
        raise Unsupported("incomplete pair")
    return list(zip(lengths[::2], lengths[1::2])), lengths[-1]


@dataclass(frozen=True)
class Group:
    longest: int
    width: int
    tail: int
    base: int
    bias: int
    shift: int  # zero selects a per-entry R3 shift

    @property
    def pad(self):
        return self.bias-(4 if self.base == PC else 0)

    def token(self, a):
        distance = 12*(self.longest-a)+self.bias
        shift = self.shift or max(0, distance.bit_length()-8)
        index = distance >> shift
        assert index <= 255 and index << shift == distance
        return index, shift


# All nonnegative offsets into the code budget reachable by an unsigned
# byte and any left shift. A larger shift cannot add a new small result.
OFFSETS = {i << k for k in range(CODE_SPACE.bit_length()) for i in range(256)
           if i << k < CODE_SPACE}


def addressing(subset, group, first, variable):
    longest = max(a for a, _ in subset)
    if min(a for a, _ in subset) < 8:
        raise Unsupported("short entry suffix")
    # The prologue enters through a full pointer. Only later entries
    # need be representable by the jump instruction.
    offsets = {12*(longest-a) for a, _ in subset[int(first):]}
    base = PC if group else 0
    if not variable:
        for shift in range(3, 10):
            step = 1 << shift
            if all(d % step == 0 and d//step <= 255-bool(group) for d in offsets):
                return longest, base, step if group else 0, shift
    elif offsets:
        # The smallest offset must itself be reachable after adding
        # padding. Test all such biases, with no heuristic search cap.
        start = min(offsets)
        for bias in sorted(x-start for x in OFFSETS if x >= start+4*bool(group)
                           and (x-start) % 4 == 0):
            if all(x+bias in OFFSETS for x in offsets):
                return longest, base, bias, 0
        # A PC base always needs at least four bytes. CFM can instead
        # point directly at one suffix table with zero displacement.
        if group and offsets <= OFFSETS:
            return longest, CFM, 0, 0
    else:
        return longest, base, 4*bool(group), 0
    raise Unsupported("A entry outside indexed range")


def geometry(subset, group, first, variable):
    longest, base, bias, shift = addressing(subset, group, first, variable)
    # Search even periods. Offsets from the end remain constant even
    # with unequal lengths. The tail needs room for three spaced loads.
    low, high = min(b for _, b in subset), max(b for _, b in subset)
    options = []
    for width in range(2, low-9, 2):
        tail = max(10+(low-10) % width, high-256*width)
        if tail+width <= low and all((b-tail) % width == 0 for _, b in subset):
            options.append((width+tail, width, tail))
    if not options:
        raise Unsupported("B repeat count or remainder")
    _, width, tail = min(options)
    return Group(longest, width, tail, base, bias, shift)


def templates(runs, final, allow_variable=True):
    # Rotate the ring so only the last physical group can fall through
    # to the drain. Other branches normally use PC+8 as their base.
    errors = []
    modes = (False, True) if allow_variable else (False,)
    for variable, groups in product(modes, range(1, min(4, len(runs))+1)):
        plans = []
        try:
            for g in range(groups):
                first = (g+len(runs)) % groups
                plans.append(geometry(runs[first::groups], g, first == 0, variable))
        except Unsupported as error:
            errors.append(str(error))
            continue
        if sum(p.base == CFM for p in plans) > 1:
            errors.append("multiple CFM bases")
            continue
        size = BASE-CODE+16+12*final
        size += sum(12*(p.longest+p.width+p.tail+2)+p.pad for p in plans)
        if size <= CODE_SPACE:
            return plans, size
        errors.append("paired code exceeds SRAM budget")
    raise Unsupported(", ".join(dict.fromkeys(errors)))


def paired(words, data):
    """Share A suffixes and count B repeats. Fall through to the last run."""
    validate(data)
    runs, final = pairs(data)
    plans, size = templates(runs, final)
    groups = len(plans)
    direction, other = data[0], data[0] ^ 6
    regs = [BASE, 0, 0x7ffffff8 | direction, 0, 0, 0, 0, 0]
    program, bases = [], []

    def bit(j, parity, load=None):
        y = other if j % 2 else direction
        odd = (j+parity) % 2
        if load is not None:
            prefetch = words[LOAD[load]+y//2-1]
            program.extend((prefetch, correction(words, 8*(1-odd)-17-(6 ^ y))))
        else:
            # AND clears the other lane even on entry from 00.
            op = 72+3*(y//2-1)
            program.extend((words[op+1-odd], words[op+2]))
        program.append(words[1+odd])

    cfm = 0
    for g, p in enumerate(plans):
        longest, width, tail = p.longest, p.width, p.tail
        following = plans[(g+1) % groups]
        program.extend([words[0]]*(p.pad//4))
        bases.append(BASE+4*len(program))
        if p.base == CFM:
            cfm = bases[-1]
        for j in range(longest):
            bit(j, 0, {6: 1, 4: 15}.get(longest-j))  # R1, RA
        # The repeat begins on the separator's rising edge. Its last
        # store belongs to the following tail and is not repeated.
        program.extend((words[LOOP[g]], words[ADD_SEP], words[1]))
        for j in range(width):
            bit(j, 1)
        regs[4+g] = BASE+4*len(program)-4
        for j in range(tail):
            if tail-j == 4:
                # GPO[31] holds the stop flag for one tick. Only GPO[2:0]
                # drive outputs. AND clears bit 31 before any SRAM access.
                program.extend((words[SET_STOP], words[MASK], words[2]))
            elif tail-j == 3 and not following.shift:
                bit(j, 1, 3)  # R3 becomes a shift after setting PO
            else:
                bit(j, 1, {10: 3, 8: 1, 6: 15}.get(tail-j))  # R3, R1, RA
        # Branch within the next suffix table, or wrap back via R0.
        if following.shift:
            branch = FIXED_BRANCH[following.base]+following.shift-3
        else:
            branch = VARIABLE_BRANCH[following.base]
        program.extend((words[branch], words[SUB_SEP], words[2]))
    for j in range(final):
        bit(j, 0)
    program.extend((words[0], words[0], words[3], words[4]))
    assert size == BASE-CODE+4*len(program)
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[1]}
    code.update((BASE+4*i, op) for i, op in enumerate(program))
    targets, tokens, counts = [], [], []
    for i, (a, b) in enumerate(runs):
        g = (i-len(runs)) % groups
        p = plans[g]
        targets.append(bases[g]+12*(p.longest-a))
        tokens.append(p.token(a) if i else None)
        counts.append((b-p.tail)//p.width-1)
    memory = bytearray([0xa5]*(8*((len(data)+1)//2+1)))
    indices = []
    start = 0
    for i, (a, b) in enumerate(runs):
        stop = i+1 == len(runs)
        count = counts[i]
        token, amount = (0, 0) if stop else tokens[i+1]
        sep1, sep2 = start+a, start+a+b+1
        control = [(sep1-6, 7-other+data[sep1]), (sep1-4, count),
                   (sep2-10, 2*direction+stop), (sep2-8, 1+other-data[sep2]),
                   (sep2-6, token)]
        if not plans[0].shift:
            control.append((sep2-3, amount))
        for pos, value in control:
            offset = token_offset(data, pos)
            assert not indices or offset//8 > indices[-1][0]//8
            memory[offset] = value
            indices.append((offset, value))
        start = sep2+1
    # The first symbol is preloaded and already emitted in the prologue.
    return Image(regs, code, targets[0]+12, RX+data[0], memory, indices,
                 len(runs), groups, size, loops=groups, seed=cfm,
                 destinations=targets[1:], counts=counts)


def pattern(widths, phase=2, rng=None):
    data = []
    for i, n in enumerate(widths):
        assert n % 2 == 0
        data.extend([phase, phase ^ 6]*(n//2))
        clear = rng.randrange(2) if rng else i % 2
        data.append(0 if clear else phase ^ 6)
    assert len(data) <= LIMIT and len(data) % 2 == 0
    return data+[phase, phase ^ 6]*((LIMIT-len(data))//2)


def plan(words, data):
    """Only allow positive read margins or scans without reads."""
    validate(data)
    errors = []
    for name, build in (("shift", lambda: ahead(words, data, True)),
                        ("ahead", lambda: ahead(words, data)),
                        ("pairs", lambda: paired(words, data)),
                        ("loops", lambda: alternating(words, data))):
        try:
            return name, build()
        except Unsupported as error:
            errors.append(str(error))
    raise Unsupported(" / ".join(errors))


def fixed_checks(words):
    _, code, entries, size = shift_table(words)
    visited = set()
    # Force every branch register phase and store parity, including
    # entry-only terminals. Feed real prefix symbols to reach each state.
    for block, (_, address) in entries.items():
        x = block.state & 6
        if block.phase == 1:
            prefix = [0, 0, 6, x] if block.state & 1 else [0, 6, x]
        else:
            prefix = [0, 6, 0, 0, 6, x] if block.state & 1 else [x]
        data = prefix+list(block.sequence)+([] if block.end else [0])
        img = ahead(words, data, True)
        _, check = run(words, data, img=img)
        assert img.code is code and address in [img.entry]+check.targets
        visited.add(address)
    assert len(visited) == len(entries) == 1120
    print(f"PASS  all {len(visited)} fixed shift entries, {size} B")
    for seq in product((0, 2, 4, 6), repeat=6):
        run(words, seq, img=ahead(words, seq))
    print("PASS  all 4096 six-clock inputs")
    rng = Random(0x5521)
    for n in (*range(1, 40), 1023, 1024, LIMIT-1, LIMIT):
        data = [2*rng.randrange(2) for _ in range(n)]
        if n >= 3:
            data[-3:] = [4, 4, 0]
        strategy, image = plan(words, data)
        assert strategy == "shift" and image.code is code
        _, e = run(words, data, img=image)
    assert e.min_ready == 6
    print(f"PASS  {n} Shift-DR, {len(image.indices)} reads, {e.min_ready} ticks slack")


def bus_checks(words):
    dense = [0]*LIMIT
    image = ahead(words, dense)
    _, eng = run(words, dense, img=image)
    assert len(image.memory) <= 0x20040000-RX
    assert len(image.indices) == eng.queued == LIMIT//2-1
    assert eng.min_ready == 6
    print(f"PASS  dense {LIMIT} clocks, RX {len(image.memory)} B, "
          f"{eng.queued} queued stores, operand slack {eng.min_ready}, "
          f"reuse slack {eng.min_reuse}")
    # Exercise a prefetch on each parity, aliasing at the earliest
    # possible odd store, and vary response latency alone.
    data = [0, 0, 2]+[0]*61
    image = ahead(words, data)
    for latency in range(2, 9):
        _, eng = run(words, data, img=image, cfg=Schedule(latency=latency))
        assert eng.min_ready == 8-latency and eng.min_reuse == 10-latency
    print("PASS  service 2, response 2..8 ticks, slack 6..0, earliest reuse 8..2")
    for cfg in (Schedule(latency=9), Schedule(service=3), Schedule(late_gpi=True),
                Schedule(writeback=1), Schedule(sample_error=1)):
        print("REJECT", reject(Deadline, lambda: run(words, data, img=image, cfg=cfg)))
    for k in (0, 1):
        damaged = replace(image, memory=bytearray(image.memory))
        damaged.memory[damaged.indices[k][0]] = 255
        reject(Deadline, lambda: run(words, data, img=damaged))
    print("PASS  corrupt RA and CFM indices detected")


def random_checks(words):
    sizes = []
    for seed in range(64):
        rng = Random(0x55a000+seed)
        data = [2*rng.randrange(4) for _ in range(LIMIT)]
        image = ahead(words, data)
        sizes.append(image.size)
        _, eng = run(words, data, img=image)
        assert eng.min_ready == 6 and eng.min_reuse >= 8
    print(f"PASS  64 random full requests fit {min(sizes)}..{max(sizes)} B, "
          "all replayed, min slack 6")


def prove_address_limit(widths):
    # Independent relaxation: one arbitrary 32-bit base per group,
    # signed OR unsigned byte with either sign and any LSL, even wrap.
    # Exempt the initial full-pointer entry. No SRAM packing, count
    # or alignment constraints. Necessary, not sufficient, for the ring.
    mask = 0xffffffff
    possible = {(n << k) & mask for n in range(-255, 256) for k in range(32)}
    assert len(possible) == 6400
    for groups in range(1, 5):
        for g in range(groups):
            lengths = widths[2+2*g::2*groups]
            deltas = [12*(max(lengths)-a) for a in lengths]
            # The largest length enters first in memory. Enumerate
            # every representable displacement for that anchor.
            if not any(all(((anchor+d) & mask) in possible for d in deltas)
                       for anchor in possible):
                break
        else:
            raise AssertionError("counterexample no longer rules out this ring")
    print("PASS  excluded periods 1..4, 6400 signed/unsigned displacements per anchor")


def alternating_checks(words):
    # Exact previous counterexample, then widen lengths without changing
    # the total, and exercise all four physical template counts.
    normal = list(range(1200, 1252, 2))
    wide = list(range(800, 1651, 34))
    three = [2*Random(200+i).randrange(540, 660) for i in range(26)]
    for groups, widths in enumerate((normal, list(range(900, 1551, 26)), three, wide), 1):
        data = pattern(widths)
        if groups == 1:
            reject(Unsupported, lambda: select(words, data))
        strategy, image = plan(words, data)
        assert strategy == "pairs" and image.loops == groups
        _, eng = run(words, data, img=image)
        assert len(eng.rises) == LIMIT and eng.min_ready == 9
        assert len(eng.counts) == 13 and len(eng.targets) == 12
        print(f"PASS  {groups} templates, {LIMIT} clocks, {image.size} B, "
              f"{eng.queued} queued stores, slack {eng.min_ready}")
    for seed in range(64):
        rng = Random(seed)
        widths = normal.copy()
        rng.shuffle(widths)
        data = pattern(widths, (2, 4)[seed % 2], rng)
        image = paired(words, data)
        assert image.loops == 1
        _, eng = run(words, data, img=image, cfg=Schedule(latency=4))
        assert eng.min_ready == 7
    print("PASS  64 shuffled 1200..1250 sets, random separators, all replayed")

    # Zero extra iterations, largest byte count, no final alternating
    # symbols, both lane orientations, both separator values.
    for phase, bits in product((2, 4), product((0, 1), repeat=4)):
        data = []
        for n, keep in zip((8, 12, 10, 522), bits):
            data.extend([phase, phase ^ 6]*(n//2))
            data.append((phase ^ 6)*keep)
        img = paired(words, data)
        assert img.counts == [0, 255]
        run(words, data, img=img)
    print("PASS  counts 0 and 255, 32 lane and separator combinations, empty tail")

    # Per-entry shifts recover some wider inputs. Check both
    # acceptance and rejections without filtering by the outcome.
    accepted = fixed = 0
    for seed in range(64):
        widths = wide.copy()
        Random(seed).shuffle(widths)
        data = pattern(widths)
        try:
            templates(*pairs(data), allow_variable=False)
            fixed += 1
        except Unsupported:
            pass
        try:
            image = paired(words, data)
        except Unsupported:
            assert seed != 0
            continue
        accepted += 1
        _, eng = run(words, data, img=image)
        if seed == 0:
            assert image.seed and eng.min_ready == 6 and eng.queued == 78
            print(f"PASS  variable shifts, {image.size} B, {eng.queued} queued, "
                  f"slack {eng.min_ready}")
    print(f"FIT   {fixed}/64 fixed, {accepted}/64 incl variable, shuffled 800..1650, "
          "all accepted scans replayed")
    rng = Random(1)
    widths = [rng.randrange(170, 650)*2 for _ in range(38)]
    data = pattern(widths)
    reject(Unsupported, lambda: select(words, data))
    print("REJECT 38 irregular runs", reject(Unsupported, lambda: plan(words, data)))
    prove_address_limit(widths)
    for bad in ([], [-2], [1], [8], [0]*(LIMIT+1)):
        reject(ValueError, lambda: plan(words, bad))
    data = [2, 4]*(LIMIT//2)
    strategy, image = plan(words, data)
    assert strategy == "loops"
    run(words, data, img=image, cfg=Schedule(service=3))


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="build dictionary reference with -DLOOKAHEAD")
    with tempfile.TemporaryDirectory() as directory:
        alphabet = assemble(Path(directory), parser.parse_args().reference, lookahead=True)
        fixed_checks(alphabet)
        bus_checks(alphabet)
        random_checks(alphabet)
        alternating_checks(alphabet)
