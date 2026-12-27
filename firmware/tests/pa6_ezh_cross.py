# SPDX-License-Identifier: BSD-3-Clause
"""Offline pure EZH JTAG. Branch across windows into identical suffixes."""
from argparse import ArgumentParser
from collections import Counter
from dataclasses import replace
from functools import lru_cache
from itertools import product
from pathlib import Path
from random import Random
import tempfile

from pa6_ezh_dict import (BASE, CODE, CODE_SPACE, LIMIT, RX, Deadline, Image,
                          Schedule, Unsupported, alphabet, assemble, correction, reject,
                          run, split)
from pa6_ezh_lookahead import pattern
from pa6_ezh_windows import RX_LIMIT, mixed, saturation, schedule as previous, validate

# Word offsets in the CROSS_WINDOWS section of pa6_ezh_dict.S.
# The first 515 words retain the earlier dictionary encodings.
PENULT = 515
NEXT_ROW = 516
MASK = 517


def pieces(data):
    # Short pieces pass the other register to their successor. Longer
    # pieces refresh both indices and can be entered from either phase.
    phase = 0
    for b in split(bytes(data)):
        n = len(b.sequence)
        short = not b.end and n < 5
        yield replace(b, state=b.state & 6 if short and n == 2 else 0,
                      phase=phase if short else -1)
        phase = 1-phase if short else 0


def stores(n, drops):
    # POST +9 advances by one row and raises only the clock. Columns
    # are counted from the end to preserve the PRE/POST pattern even
    # on entry via an interior label. PRE=2 and POST=1 here.
    if n < 4:
        return (2, 2, NEXT_ROW)[3-n:]
    if n == 4:
        return (2, NEXT_ROW)*2
    tail = (2, 2, NEXT_ROW)+(2, NEXT_ROW)*(drops+1)
    rest = n-len(tail)
    prefix = (1, 2, 2, NEXT_ROW)*((rest+3)//4)
    return prefix[len(prefix)-rest:]+tail


VARIABLE = -1  # Shift in R3, long code base in R5.


def controls(b, dynamic, scaled=False):
    if not dynamic or b.end:
        return 0
    start = 9 if scaled else 7
    return int(len(b.sequence) >= start)+int(len(b.sequence) >= start+2)


def loads(b, drops, scaled=False):
    if b.end:
        return ()
    n = len(b.sequence)
    if n >= 5:
        # Negative distances select a control byte rather than a PC token.
        if scaled:
            # -3 selects the next long target's shift, even through
            # intervening short pieces. R4 replaces R3 as the drop.
            params = ((n-10, -2, 570), (n-8, -1, 134), (n-6, -3, 136))
        else:
            params = ((n-8, -2, 136), (n-6, -1, 134))
        return params[2-drops:]+((n-4, 1, 126), (n-2, 2, 78))
    return ((int(n > 2), 2, 78 if b.phase else 126),)


def jump(group, cfm, shift):
    if group == VARIABLE:
        return 569+cfm
    if shift < 5:
        return 521+24*cfm+3*group+shift-2
    return (82 if cfm else 25)+5*group+shift-5


def body(words, b, group, shift, dynamic, scaled=False):
    drops = controls(b, dynamic, scaled)
    reads = {j: op for j, _, op in loads(b, drops, scaled)}
    old = b.state
    for j, (y, store) in enumerate(zip(b.sequence, stores(len(b.sequence), drops+scaled))):
        rise = y & ~old
        if j in reads:
            if reads[j] in (134, 136, 570):
                assert rise in (2, 4)
            yield words[reads[j]+rise//2]
            yield (words[573 if scaled else PENULT] if drops == 2 and j == len(b.sequence)-2
                   else correction(words, -17-(old & ~y)))
        else:
            if j == len(b.sequence)-1 and not b.end:
                assert not rise
                yield words[jump(group, b.phase == 0, shift)]
            else:
                # Set all desired lines, including any already high.
                # The next tick clears the clock and unwanted lines.
                yield words[6+y]
            yield words[134 if drops and j == len(b.sequence)-1 else MASK+y//2]
        yield words[store]
        old = y
    if b.end:
        yield from (words[0], words[0], words[3], words[4])


def pack(programs, shift, share):
    # All starts, including internal labels, must lie on the same grid.
    # Match actual machine words. The branch and both delay slots count.
    step = 1 << shift
    lengths = {len(p) for p in programs}
    labels, roots = {}, {}
    size = 0
    for program in sorted(programs, key=len, reverse=True):
        if program in labels:
            continue
        at = (size+step-1)//step
        if at >= 256:
            return None
        labels[program] = at
        roots[at] = program
        size = at*step+4*len(program)
        if share:
            for length in lengths:
                i = len(program)-length
                if i <= 0 or (4*i) % step or at+4*i//step >= 256:
                    continue
                tail = program[i:]
                if tail in programs:
                    labels.setdefault(tail, at+4*i//step)
    return labels, roots, size


def partitions(blocks, bins):
    # Keep common short entries together. Adjacent reverse strings
    # offer the most potential for merging suffixes in the other banks.
    distinct = dict.fromkeys(blocks)
    by_key = sorted((b for b in distinct if len(b.sequence) >= 5),
                    key=lambda b: (b.end, b.sequence[::-1]))
    lookup = dict.fromkeys(distinct, 0)
    if bins > 1:
        for i, b in enumerate(by_key):
            lookup[b] = 1+i*(bins-1)//len(by_key)
    return [lookup[b] for b in blocks]


def paired(buckets):
    # Short pieces depend on the incoming token register. Share the
    # remaining machine code between the two shifted address windows.
    a, b = buckets[0], buckets[2]
    order = [p for p in a if p not in b]+[p for p in a if p in b]+[p for p in b if p not in a]
    for shift in range(2, 10):
        step = 1 << shift
        offsets = {}
        size = 0
        for program in order:
            index = (size+step-1)//step
            offsets[program] = index
            size = index*step+4*len(program)
        second = min((offsets[p] for p in b), default=0)
        if (all(offsets[p] < 256 for p in a)
                and all(offsets[p]-second < 256 for p in b)):
            break
    else:
        raise Unsupported("paired window overflow")
    bases, shifts = [BASE]*8, [shift]*8
    bases[2] += second*step
    labels = [{} for _ in range(8)]
    labels[0] = {p: offsets[p] for p in a}
    labels[2] = {p: offsets[p]-second for p in b}
    roots = {BASE+step*idx: (a if p in a else b)[p] for p, idx in offsets.items()}
    return bases, shifts, labels, roots, BASE+size


def separate(buckets, share):
    bases, shifts, labels, roots = [], [], [], {}
    cursor = BASE
    for group, bucket in enumerate(buckets):
        bases.append(cursor)
        for shift in range(2, 10):
            result = pack(bucket, shift, share)
            if result is not None:
                break
        else:
            raise Unsupported(f"window {group} cannot address {len(bucket)} programs")
        offsets, paths, used = result
        shifts.append(shift)
        labels.append(offsets)
        for at, program in paths.items():
            roots[cursor+(at << shift)] = bucket[program]
        cursor += used
    return bases, shifts, labels, roots, cursor


def layout(words, blocks, bins, share, dynamic):
    if bins == 0:
        groups = [0]+[2 if b.phase == 0 else 0 for b in blocks[:-1]]
    else:
        registers = (0, 2, 4, 5, 6, 7) if dynamic else tuple(range(8))
        if not 1 <= bins <= len(registers):
            raise ValueError("invalid window count")
        groups = [registers[g] for g in partitions(blocks, bins)]
    keys = list(zip(blocks, groups[1:]+[0]))
    # Before placement all branches use shift 5 as a placeholder. A
    # given destination window will use the same shift in every caller.
    encoded = {k: tuple(body(words, *k, 5, dynamic)) for k in dict.fromkeys(keys)}
    buckets = [{} for _ in range(8)]
    for group, key in zip(groups, keys):
        buckets[group][encoded[key]] = key
    bases, shifts, labels, roots, cursor = separate(buckets, share) if bins else paired(buckets)
    size = cursor-CODE+12
    if size > CODE_SPACE:
        raise Unsupported(f"cross-window code needs {size} B")
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[NEXT_ROW]}
    for start, (b, dest) in roots.items():
        for j, value in enumerate(body(words, b, dest, shifts[dest], dynamic)):
            pc = start+4*j
            assert pc not in code and BASE <= pc < cursor
            code[pc] = value
    entries = {}
    for i, key in zip(groups, keys):
        if (i, key) not in entries:
            token = labels[i][encoded[key]]
            addr = bases[i]+(token << shifts[i])
            b, dest = key
            assert all(code[addr+4*j] == ins for j, ins in
                       enumerate(body(words, b, dest, shifts[dest], dynamic)))
            entries[i, key] = token, addr
    return bases, code, [entries[i, k] for i, k in zip(groups, keys)], size, len(roots)


def cross(words, data, bins=7, share=True, dynamic=False):
    validate(data)
    blocks = list(pieces(data))
    bases, code, entries, size, roots = layout(words, blocks, bins, share, dynamic)
    return image(data, blocks, bases, code, entries, size, roots, dynamic)


def image(data, blocks, bases, code, entries, size, roots, dynamic, shifts=None, direct=False):
    # In a unified layout a long piece loads its immediate successor's
    # shift. In the paired layout walk backwards to find the next long
    # target. Intervening short pieces use immediate shifts.
    pending = {}
    if direct:
        pending = {k: s for k, s in enumerate(shifts) if s is not None}
    elif shifts is not None:
        future = shifts[-1]
        for k in range(len(blocks)-2, -1, -1):
            if shifts[k] is not None:
                pending[k], future = future, shifts[k]
        bases[3] = future
    positions, indices = [data[0]], []
    memory = bytearray([0xa5])*(RX_LIMIT-RX)
    row = 8
    for k, b in enumerate(blocks):
        scaled = k in pending
        drops = controls(b, dynamic, scaled)
        reads = {j: ahead for j, ahead, _ in loads(b, drops, scaled)}
        for j, store in enumerate(stores(len(b.sequence), drops+scaled)):
            i = len(positions)
            if j in reads:
                offset = row+17+(data[i-1] | data[i])
                assert not indices or offset//8 > indices[-1][0]//8
                if offset >= len(memory):
                    raise Unsupported("control read overflow")
                ahead = reads[j]
                if ahead == -3:
                    memory[offset], addr = pending[k], None
                elif ahead < 0:
                    x, y = b.sequence[ahead-1], b.sequence[ahead]
                    memory[offset] = (17 if ahead == -2 else 1)+(x & ~y)
                    addr = None
                else:
                    target = k+ahead
                    memory[offset], addr = entries[target] if target < len(entries) else (0, None)
                indices.append((offset, addr))
            positions.append(row+data[i]+int(store == 2))
            if store == NEXT_ROW:
                row += 8
    used = row+16
    if used > len(memory):
        raise Unsupported("receive area overflow")
    return Image(bases, code, entries[0][1], RX+data[0], memory[:used], indices,
                 len(blocks), roots, size, seed=entries[1][0] if len(entries) > 1 else 0,
                 destinations=[entry[1] for entry in entries[1:]], positions=positions)


def align(cursor):
    shift = 2
    while cursor > 255 << shift:
        shift += 1
    token = (cursor+(1 << shift)-1) >> shift
    return token, shift, token << shift


def variable_layout(paths):
    # Near the window base the address increment is smallest. Prefer
    # stems with many valid internal labels there. Compact the rest in
    # ascending size order to limit padding at larger increments.
    remaining = dict.fromkeys(paths)
    entries, roots = {}, {}
    cursor = 0
    lengths = {len(p) for p in remaining}
    while remaining and cursor < CODE_SPACE:
        _, _, start = align(cursor)
        best = 0
        for path in remaining:
            labels = {}
            score = 0
            for length in lengths:
                i = len(path)-length
                if i <= 0:
                    continue
                token, shift, offset = align(start+4*i)
                if offset != start+4*i:
                    continue
                suffix = path[i:]
                if suffix in remaining:
                    labels[suffix] = (token, shift, offset)
                    score += len(suffix)
            if score > best:
                best, winner, shared = score, path, labels
        if not best:
            break
        token, shift, start = align(cursor)
        roots[start] = winner
        shared[winner] = token, shift, start
        entries.update(shared)
        for path in shared:
            del remaining[path]
        cursor = start+4*len(winner)
    for path in sorted(remaining, key=len):
        token, shift, start = align(cursor)
        roots[start] = path
        entries[path] = token, shift, start
        cursor = start+4*len(path)
    return entries, roots, cursor


def emit_paths(code, base, roots, entries):
    for offset, path in roots.items():
        for i, word in enumerate(path):
            pc = base+offset+4*i
            assert pc not in code and BASE <= pc < CODE+CODE_SPACE
            code[pc] = word
    for path, (token, shift, addr) in entries.items():
        assert token <= 255 and (token << shift) == addr
        assert all(code[base+addr+4*i] == word for i, word in enumerate(path))


def short_catalog(words, buckets):
    # Both types of exit are possible. Phase-dependent exits select
    # the alternate short bank, or use the shift held across the run.
    for b in sorted(alphabet(6), key=lambda x: (x.state, x.sequence)):
        if b.end or b.state & 1:
            continue
        n = len(b.sequence)
        for phase in (0, 1):
            k = replace(b, state=b.state if n == 2 else 0, phase=phase if n < 5 else -1)
            for dest in (VARIABLE, 2 if k.phase == 0 else 0):
                buckets[2*phase][tuple(body(words, k, dest, 5, False))] = (k, dest)


@lru_cache(maxsize=2)
def catalog(words, mixed_lengths):
    # The end of a long piece always selects short window zero or
    # the variable window. Include all such exits for the mixed table.
    bound = 43 if mixed_lengths else 89
    destinations = (VARIABLE, 0) if mixed_lengths else (VARIABLE,)
    paths = sorted({tuple(body(words, b, dest, 7, True, True))
                    for b in alphabet(bound)
                    if not b.end and not b.state and len(b.sequence) >= 7
                    for dest in destinations})
    return variable_layout(paths)


def variable_stride(words, data, fixed=False):
    validate(data)
    blocks = list(pieces(data))
    # Target type is determined by the actual successor. Short
    # destinations are reached via R0 or R2, long ones via R5 and R3.
    groups = []
    for k, b in enumerate(blocks):
        if b.end or len(b.sequence) >= 7:
            groups.append(VARIABLE)
        else:
            groups.append(2 if k and blocks[k-1].phase == 0 else 0)
    mixed_lengths = any(g != VARIABLE for g in groups)
    if fixed and any(len(b.sequence) > (43 if mixed_lengths else 89) for b in blocks):
        raise Unsupported("outside long catalog")
    keys = list(zip(blocks, groups[1:]+[0]))
    buckets = [{} for _ in range(8)]
    if fixed and mixed_lengths:
        short_catalog(words, buckets)
    short = {}
    for g, key in zip(groups, keys):
        if g != VARIABLE and key not in short:
            short[key] = tuple(body(words, *key, 5, False))
        if g != VARIABLE:
            buckets[g][short[key]] = key
    bases, widths, labels, programs, cursor = paired(buckets)
    if fixed and mixed_lengths:
        assert widths[0] == 7
    bases[5] = cursor
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[NEXT_ROW]}
    for addr, (b, dest) in programs.items():
        for j, word in enumerate(body(words, b, dest, widths[dest], False)):
            code[addr+4*j] = word
    paths = {}
    for g, key in zip(groups, keys):
        if g == VARIABLE and key not in paths:
            b, dest = key
            paths[key] = tuple(body(words, b, dest, widths[dest], True, not b.end))
    if fixed:
        table, stems, used = catalog(words, mixed_lengths)
        placed, roots = dict(table), dict(stems)
    else:
        placed, roots, used = variable_layout(p for (b, _), p in paths.items() if not b.end)
    terminal = paths[keys[-1]]
    token, shift, start = align(used)
    placed[terminal] = token, shift, start
    roots[start] = terminal
    size = cursor-CODE+start+4*len(terminal)+12
    if size > CODE_SPACE:
        raise Unsupported(f"variable-stride code needs {size} B")
    emit_paths(code, cursor, roots, placed)
    entries, shifts = [], []
    for g, key in zip(groups, keys):
        if g == VARIABLE:
            token, shift, addr = placed[paths[key]]
            entries.append((token, cursor+addr))
            shifts.append(shift)
        else:
            token = labels[g][short[key]]
            entries.append((token, bases[g]+(token << widths[g])))
            shifts.append(None)
    return image(data, blocks, bases, code, entries, size,
                 len(programs)+len(roots), True, shifts)


# R1/R4 hold falling corrections, R3 the shift. The remaining
# registers are independent bases for the register-shift branch.
LONG_JUMP = {0: 574, 2: 575, 5: 569, 6: 576, 7: 577}


def regroup(words, blocks, count):
    # A leading zero after a branch has no early rise. Moving the
    # boundary by one keeps the next piece long. Its two index
    # loads ignore the previous phase. For a new length of three,
    # the PRE stores at positions 0 and 1 need distinct symbols.
    for i in range(1, len(blocks)):
        prev, b = blocks[i-1:i+1]
        if (len(b.sequence) >= 8 and b.sequence[0] == 0 and
                (len(prev.sequence) != 2 or prev.sequence[0] != prev.sequence[1])):
            blocks[i-1] = replace(prev, sequence=prev.sequence+bytes([0]),
                                  phase=-1 if len(prev.sequence) >= 4 else prev.phase)
            blocks[i] = replace(b, sequence=b.sequence[1:])
    if count not in (1, 2, 3, 4):
        raise ValueError("invalid suffix group count")
    if count == 1:
        return [5]*len(blocks)
    # Reserve the densest part of each local grid for the most common
    # eleven-clock endings. The rest share a fallback window.
    tails = {b: tuple(body(words, b, VARIABLE, 0, True, True))[-33:]
             for b in dict.fromkeys(blocks) if not b.end and len(b.sequence) >= 12}
    freq = Counter(tails[b] for b in blocks if b in tails)
    registers = (2, 5, 6, 7)[:count]
    owners = {p: registers[i % count] for i, (p, _) in enumerate(freq.most_common(4))}
    fallback = 0 if count == 4 else registers[0]
    return [owners.get(tails.get(b), fallback) for b in blocks]


def unified(words, data, multi=0):
    """Long pieces use R3. Specialize short exits backwards after
    the next label is known. The last sample can still reuse R5.
    """
    validate(data)
    blocks = list(pieces(data))
    groups = regroup(words, blocks, multi) if multi else [5]*len(blocks)
    keys = list(zip(blocks, groups[1:]+[0]))
    paths = {}
    banks = {reg: [] for reg in LONG_JUMP}
    for reg, key in zip(groups, keys):
        b, dest = key
        if not b.end and len(b.sequence) >= 7:
            if key not in paths:
                path = list(body(words, b, VARIABLE, 0, True, True))
                assert path[-3] == words[569]
                path[-3] = words[LONG_JUMP[dest]]
                paths[key] = tuple(path)
            banks[reg].append(paths[key])
    layouts = {reg: variable_layout(paths) for reg, paths in banks.items()}
    required = BASE-CODE+12+sum(item[2] for item in layouts.values())
    if required > CODE_SPACE:
        raise Unsupported(f"long paths need {required} B")
    entries, shifts = [], []
    next_shift = 5
    for reg, key in zip(reversed(groups), reversed(keys)):
        placed, roots, cursor = layouts[reg]
        b, dest = key
        path = paths[key] if key in paths else tuple(body(words, b, dest, next_shift, False))
        if path not in placed:
            token, shift, addr = align(cursor)
            cursor = addr+4*len(path)
            if BASE+cursor+12 > CODE+CODE_SPACE:
                raise Unsupported("short paths exceed instruction budget")
            placed[path] = token, shift, addr
            roots[addr] = path
            layouts[reg] = placed, roots, cursor
        entries.append(placed[path])
        shifts.append(next_shift if key in paths else None)
        next_shift = placed[path][1]
    size = BASE-CODE+12+sum(x[2] for x in layouts.values())
    if size > CODE_SPACE:
        raise Unsupported(f"combined paths need {size} B")
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[NEXT_ROW]}
    bases, cursor, count = [BASE]*8, BASE, 0
    for reg, (placed, roots, used) in layouts.items():
        bases[reg] = cursor
        emit_paths(code, cursor, roots, placed)
        cursor += used
        count += len(roots)
    targets = [(token, bases[reg]+addr)
               for reg, (token, _, addr) in zip(groups, reversed(entries))]
    return image(data, blocks, bases, code, targets, size, count, True, shifts[::-1], direct=True)


def schedule(words, data):
    """Try immediate shifts first. Never change layouts after the first edge."""
    errors = []
    for name, build in (("paired", lambda w, d: cross(w, d, 0, dynamic=True)),
                        ("suffix", cross),
                        ("two windows", lambda w, d: cross(w, d, 2, dynamic=True)),
                        ("unified", unified),
                        ("regroup", lambda w, d: unified(w, d, 4)),
                        ("moved", lambda w, d: unified(w, d, 1)),
                        ("scaled", variable_stride),
                        ("catalog", lambda w, d: variable_stride(w, d, fixed=True))):
        try:
            return name, build(words, data)
        except Unsupported as err:
            errors.append(str(err))
    try:
        return previous(words, data)
    except Unsupported as err:
        errors.append(str(err))
    for count in (2, 3):
        try:
            return f"regroup-{count}", unified(words, data, count)
        except Unsupported as err:
            errors.append(str(err))
    for dynamic in (True, False):
        for bins in range(1, 7 if dynamic else 9):
            if (bins, dynamic) in ((7, False), (2, True)):
                continue
            try:
                return f"{bins} windows", cross(words, data, bins, dynamic=dynamic)
            except Unsupported:
                continue
    raise Unsupported(" / ".join(dict.fromkeys(errors)))


def representative_scan(words, depth, both=False, short=False):
    # Each long body is reached once. Optionally also use the version
    # that exits into a short piece. Keep the ordering deterministic.
    reps = {}
    for b in sorted(alphabet(depth), key=lambda t: t.sequence):
        if not b.state and not b.end and len(b.sequence) >= 7:
            reps[tuple(body(words, b, VARIABLE, 0, True, True))] = b.sequence
    data = [0]
    if short:
        for b in sorted(alphabet(6), key=lambda t: (t.state, t.sequence)):
            if b.end or b.state & 1:
                continue
            for flip, to_short in product((False, True), repeat=2):
                data.extend((0, 2, 4, 2, 4, 6, b.state))
                if flip:
                    data.extend((6, b.state))
                data.extend(b.sequence)
                if to_short:
                    data.extend((6, 0))
    for seq in reps.values():
        data.extend(seq)
        if both:
            data.extend(seq)
            data.extend((6, 0))
    assert len(data) <= LIMIT
    while LIMIT-len(data) > depth:
        data.extend((0, 2, 4, 2, 4, 2, 0))
    data.extend(([2, 4]*depth)[:LIMIT-len(data)])
    return data


def replay(words, data, img, name):
    _, e = run(words, data, img=img)
    assert img.size <= CODE_SPACE and len(img.memory) <= RX_LIMIT-RX
    assert e.min_ready is None or e.min_ready >= 6
    if e.min_reuse is None:
        assert set(e.reads).isdisjoint(p-img.rx for p in e.addresses)
    else:
        assert e.min_reuse >= 8
    labels = len(set([img.entry]+e.targets))
    print(f"PASS  {name}, {labels} labels, {img.unique} bodies, "
          f"code {img.size}, RX {len(img.memory)}, queued {e.queued}, "
          f"slack {e.min_ready}/{e.min_reuse if e.min_reuse is not None else 'unused'}")
    return labels


def regression(words):
    data = saturation(13)
    print("OLD  ", reject(Unsupported, lambda: previous(words, data)))
    plain = cross(words, data, share=False)
    folded = cross(words, data)
    assert replay(words, data, plain, "seven windows") == 356
    assert replay(words, data, folded, "seven windows with suffixes") == 356
    assert (plain.size, folded.size, folded.unique) == (31500, 26124, 296)
    assert len(folded.memory) == len(plain.memory) == 114088
    name, selected = schedule(words, data)
    assert name == "paired" and selected.size == 15396
    replay(words, data, selected, name)
    replay(words, data, cross(words, data, 2, dynamic=True), "two windows")
    assert run(words, data, img=folded, cfg=Schedule(latency=4))[1].min_ready == 4
    for cfg in (Schedule(service=3), Schedule(latency=9), Schedule(writeback=1),
                Schedule(late_gpi=True), Schedule(sample_error=1)):
        print("REJECT", reject(Deadline, lambda: run(words, data, img=folded, cfg=cfg)))
    bad = replace(selected, seed=255)
    print("REJECT altered first token", reject(Deadline, lambda: run(words, data, img=bad)))
    for invalid in ([], [1], [0, 8], [0]*(LIMIT+1)):
        reject(ValueError, lambda: schedule(words, invalid))


def bounds(words):
    # For immediate shifts one short bank per phase. Every longer
    # program has the same exit bank irrespective of its incoming phase.
    keys = {n: set() for n in range(2, 30)}
    for b in alphabet(29):
        if b.end:
            continue
        n = len(b.sequence)
        b = replace(b, state=b.state & 6 if n == 2 else 0, phase=0 if n < 5 else -1)
        keys[n].add(tuple(body(words, b, 0, 8, True)))
    assert list(map(len, keys.values())) == [25, 20, 24, 24, 24, 8, 8]+[4]*21
    slots = sum(len(paths)*((12*n+255)//256) for n, paths in keys.items())+2
    assert slots == 251
    assert 76+256*(slots+69) == 81996 <= CODE_SPACE
    # Row count bounds include a possibly incomplete terminal piece.
    for n in range(1, 90):
        assert 8*stores(n, 0).count(NEXT_ROW) <= 4*n+4
        if n >= 2:
            for extra in range(1+min(3, max(0, (n-5)//2))):
                assert 8*stores(n, extra).count(NEXT_ROW) <= 4*n
    assert 24+4*(LIMIT-1)+4 == 130856 <= RX_LIMIT-RX
    dense = [0]*LIMIT
    img = cross(words, dense, 0, dynamic=True)
    assert len(img.memory) == 130856
    replay(words, dense, img, "full RX")
    buckets = [{} for _ in range(8)]
    short_catalog(words, buckets)
    assert len(buckets[0]) == len(buckets[2]) == 234
    _, _, _, roots, cursor = paired(buckets)
    assert len(roots) == 372 and cursor-BASE == 47512
    for depth, mixed_lengths, labels, maximum in ((43, True, 765, 124920),
                                                  (89, False, 381, 125576)):
        _, _, used = catalog(words, mixed_lengths)
        start = cursor if mixed_lengths else BASE
        assert start-CODE+align(used)[2]+12*depth+16+12 == maximum <= CODE_SPACE
        data = representative_scan(words, depth, mixed_lengths, mixed_lengths)
        img = variable_stride(words, data, fixed=True)
        assert replay(words, data, img, f"depth {depth} catalog") == labels
        assert img.size <= maximum
    data = representative_scan(words, 68, both=True)
    reject(Unsupported, lambda: variable_stride(words, data))
    replay(words, data, unified(words, data), "depth 68 reverse placement")


def boundaries(words):
    data = representative_scan(words, 120)
    # With the original cuts OR 0 only occurs on the first instruction
    # of these long paths. The bound disappears after moving the cuts.
    programs = {tuple(body(words, b, VARIABLE, 0, True, True)) for b in pieces(data)
                if not b.end and len(b.sequence) >= 11}
    assert all(words[6] not in path[1:] for path in programs)
    leading = [p for p in programs if p[0] == words[6]]
    assert len(leading) == 220 and 4*sum(map(len, leading)) == 172920 > CODE_SPACE
    reject(Unsupported, lambda: unified(words, data))
    replay(words, data, unified(words, data, multi=4), "depth 120 regrouped")
    # Keep the entire input alphabet and padding identical. Only
    # permute the first 504 long pieces, excluding the drain.
    first = list(split(bytes(data)))[:504]
    end = 1+sum(len(b.sequence) for b in first)
    assert end == 29333
    Random(1).shuffle(first)
    shuffled = data[:1]+list(b"".join(b.sequence for b in first))+data[end:]
    assert len(shuffled) == LIMIT
    replay(words, shuffled, unified(words, shuffled, 1), "shuffled depth 120")
    # Add two-clock pieces at regular intervals to an independently
    # shuffled depth-125 set. The final padding always stays in bounds.
    runs = list(split(bytes(representative_scan(words, 125))))[:524]
    assert sum(len(b.sequence) for b in runs) == 31792
    Random(1).shuffle(runs)
    levels = Random(1)
    data = [0]
    for i, b in enumerate(runs):
        if i % 4 == 0:
            data.extend((6, 2*levels.randrange(4)))
        data.extend(b.sequence)
    assert len(data) == 32055
    data.extend([0]*(LIMIT-len(data)))
    print("REJECT interleaved depth 125", reject(Unsupported, lambda: schedule(words, data)))


def checks(words):
    regression(words)
    rng = Random(1)
    old = pattern([2*rng.randrange(170, 650) for _ in range(38)])
    name, img = schedule(words, old)
    replay(words, old, img, f"38 separators, {name}")
    bounds(words)
    for n in range(1, 7):
        for data in product((0, 2, 4, 6), repeat=n):
            run(words, data, img=cross(words, data, 0, dynamic=True))
            run(words, data, img=unified(words, data))
    print("PASS  all 5460 nonempty scans up to six clocks, two layouts")
    rng = Random(236)
    for _ in range(128):
        data = [2*rng.randrange(4) for _ in range(rng.randrange(1, 45))]
        for _ in range(rng.randrange(1, 4)):
            lane = rng.choice((2, 4))
            data.extend(([lane, lane ^ 6]*70)[:rng.randrange(1, 129)])
            data.extend(2*rng.randrange(4) for _ in range(rng.randrange(18)))
        for img in (cross(words, data), cross(words, data, 0, dynamic=True),
                    variable_stride(words, data), unified(words, data), unified(words, data, 4)):
            run(words, data, img=img)
    print("PASS  random boundaries and tails, five layouts")
    for n, vary in ((300, False), (300, True), (1000, True)):
        data = mixed(n, vary=vary)
        name, img = schedule(words, data)
        replay(words, data, img, f"{n} groups, vary={vary}, {name}")
    boundaries(words)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="CROSS_WINDOWS reference binary")
    with tempfile.TemporaryDirectory() as directory:
        checks(assemble(Path(directory), parser.parse_args().reference, cross=True))
