# SPDX-License-Identifier: BSD-3-Clause
"""Pure EZH, streaming full-width loop ends. No probe access or DMA."""
from argparse import ArgumentParser
from collections import deque
from dataclasses import dataclass, replace
from pathlib import Path
from random import Random
from struct import pack_into
import tempfile

from pa6_ezh_dict import (BASE, CFM, CODE, CODE_SPACE, LIMIT, RX, Deadline,
                          Image, Schedule, Unsupported, assemble, correction,
                          Block, dictionary, layout, reject, run, split)
from pa6_ezh_lookahead import pattern, phased, plan, token_offset, validate

END_REGS = (1, 3, 4, 5, 6, 7, CFM)
RX_LIMIT = 0x20040000
DENSE_RX = 0x20030000
DENSE_LIMIT = 0x20041000  # default to the first 4 KiB of SRAM4
SRAM4_END = 0x20044000
DENSE_CODE = 190*1024
LOOKBACK = 4


@dataclass(frozen=True)
class Loop:
    width: int
    count: int

    @property
    def saved(self):
        return self.width*self.count


def compact(length, stride):
    # One execution plus 1..255 repeats. Reserve the last four
    # transitions for an optional count read before the next separator.
    n = length-LOOKBACK
    return max((Loop(width, min(255, n//width-1))
                for width in range(stride, n//2+1, stride)),
               key=lambda item: item.saved, default=None)


def candidates(data, stride):
    # Slot 0 has a low preloaded clock. Else the first tick of an
    # interval is available when neither data output needs to rise.
    # Schedule at most one control operation per six clocks. Counts
    # arrive four clocks before a loop, hence reads are >=2 clocks apart.
    for i, old in enumerate(data):
        if i and old & ~data[i-1]:
            continue
        last = i
        while (last+1 < len(data) and data[last+1] in (2, 4)
               and not data[last+1] & data[last]):
            last += 1
        yield i, compact(last-i, stride)


def slots(data, stride):
    # Prefer a long alternating stretch over an immediately preceding
    # optional address load. Slot 0 is reserved for initial setup.
    previous = -6
    options = list(candidates(data, stride))
    for k, (i, loop) in enumerate(options):
        if i-previous < 6:
            continue
        if i and not loop and any(j-i < 6 and other for j, other in options[k+1:k+6]):
            continue
        yield i, loop
        previous = i


def refill_slots(data, opportunities):
    """Extra word reads immediately before isolated loop candidates."""
    for k, (i, loop) in enumerate(opportunities):
        if (loop and k and i-opportunities[k-1][0] >= 8
                and (k+1 == len(opportunities) or opportunities[k+1][0]-i >= 8)
                and not data[i-1] & ~data[i-2]):
            yield i-1, None
        yield i, loop


def choose(opportunities, capacity, budget, *, cold=False):
    # At a slot either consume a ready end, or make a register
    # available to a later loop by prefetching an aligned word. There
    # is never a benefit to withholding a free refill in this model.
    preload = 0 if cold else capacity
    states = {preload: (0, ())}
    for k, (i, loop) in enumerate(opportunities):
        # A refill three ticks before TIGHT_LOOP may still be in flight.
        # Consume only an older FIFO entry, including after a cold start.
        reserve = int(k > 0 and opportunities[k-1][0] == i-1)
        updated = {}

        def offer(stock, value):
            if stock not in updated or value[0] > updated[stock][0]:
                updated[stock] = value

        for stock, (score, path) in states.items():
            offer(min(capacity, stock+1), (score, path))
            if loop and stock > reserve:
                offer(stock-1, (score+loop.saved, path+((i, loop),)))
        states = updated
    chosen = max(states.values(), key=lambda item: item[0])[1]
    # The data region is bounded. Dropping loops cannot break stock
    # feasibility. This conservative cap is not a global packing optimum.
    return dict(sorted(chosen, key=lambda t: -t[1].saved)[:preload+budget])


def allocate(opportunities, chosen, capacity, *, cold=False):
    # FIFO of already initialized registers. Only materialize a refill
    # when a subsequent loop will actually use it.
    queue = deque() if cold else deque(range(min(capacity, len(chosen))))
    remaining = len(chosen)-len(queue)
    assigned, refills = {}, {}
    empty = deque(range(capacity)) if cold else deque()
    for i, _ in opportunities:
        if i in chosen:
            reg = queue.popleft()
            assigned[i] = reg
            empty.append(reg)
        elif remaining and empty:
            reg = empty.popleft()
            refills[i] = reg
            queue.append(reg)
            remaining -= 1
    assert not queue and not remaining
    return assigned, refills


def pack_rx(data, starts):
    # Rows cannot straddle the entry to a compressed loop. The first
    # two stores use POST and the next two PRE, provided neither pair
    # has a duplicate symbol. Otherwise place one POST/PRE pair.
    positions = []
    row = 0
    for end in starts[1:]+[len(data)]:
        while len(positions) < end:
            i = len(positions)
            if i+4 <= end and data[i] != data[i+1] and data[i+2] != data[i+3]:
                selectors = (0, 0, 1, 1)
            elif i+3 == end and data[i] != data[i+1]:
                selectors = (0, 0, 1)
            else:
                selectors = (0, 1) if i+1 < end else (0,)
            positions.extend(row+data[i+j]+sel for j, sel in enumerate(selectors))
            row += 8
    return positions, row+16


def stream(words, data, capacity=len(END_REGS), dense=False, *, dense_limit=DENSE_LIMIT):
    validate(data)
    if not 1 <= capacity <= len(END_REGS):
        raise ValueError("invalid loop register count")
    opportunities = list(slots(data, 4 if dense else 2))
    if dense:
        if not DENSE_LIMIT <= dense_limit <= SRAM4_END:
            raise ValueError("dense RX limit outside SRAM4")
        rx, limit, code_limit = DENSE_RX, dense_limit, DENSE_CODE
        positions, rx_bytes = pack_rx(data, [i for i, _ in opportunities])
    else:
        rx, limit, code_limit = RX, RX_LIMIT, CODE_SPACE
        positions = [8*(i//2)+v+i%2 for i, v in enumerate(data)]
        rx_bytes = 8*((len(data)+1)//2+1)
    budget = (limit-rx-rx_bytes)//4
    if budget < 0:
        raise Unsupported(f"RX requires {rx_bytes} B")
    selected = choose(opportunities, capacity, budget)
    clocks = len(data)-sum(loop.saved for loop in selected.values())
    size = BASE-CODE+12*clocks+16
    if size > code_limit:
        raise Unsupported(f"linear schedule requires {size} B")
    assigned, refills = allocate(opportunities, selected, capacity)
    memory = bytearray([0xa5]*(rx_bytes+4*len(refills)))
    assert CODE+size <= rx and rx+len(memory) <= limit
    registers = [BASE, 0, rx+rx_bytes, 0, 0, 0, 0, 0]
    initial = selected[0].count if 0 in selected else 0
    program, indices, counts, ends, cfm = emit_linear(
        words, data, positions, selected, assigned, refills, memory, rx_bytes, registers, BASE, 0)
    assert size == 64+4*len(program)
    return Image(registers, {BASE+4*j: op for j, op in enumerate(program)},
                 BASE, rx+data[0], memory, indices, len(counts), len(refills),
                 size, loops=len(counts), seed=cfm, destinations=[], counts=counts,
                 initial_ra=initial, ends=ends, rx=rx, positions=positions)


def emit_linear(words, data, positions, selected, assigned, refills, memory, rx_bytes,
                registers, pc, first_clock):
    """Emit at pc. A dictionary predecessor already supplied clock zero."""
    cfm = 0
    program, indices, counts, ends = [], [], [], []
    pending, table = {}, rx_bytes
    i = first_clock
    while i < len(data):
        if not i:
            first = second = words[0]
        else:
            old, new = data[i-1:i+1]
            rise = new & ~old
            advance = (positions[i] & ~7)-(positions[i-1] & ~7)
            delta = advance-1-(old & ~new)
            first = words[6+rise]
            if i+LOOKBACK in selected:
                offset = (positions[i-1] & ~7)+17+(old | new)
                assert offset < rx_bytes
                count = selected[i+LOOKBACK].count
                memory[offset] = count
                indices.append((offset, count))
                first = words[126+rise//2]  # LDRB_PRE RA,GPO,16+rise
                delta -= 16
            second = correction(words, delta)
        if i in refills:
            slot = refills[i]
            assert slot not in pending and not data[i] & ~data[i-1]
            first = words[159+2*slot]  # LDR_POST end,R2,1
            pending[slot] = (table, len(indices))
            indices.append(None)
            table += 4
        if i not in selected:
            program.extend((first, second, words[1+(positions[i] & 1)]))
            i += 1
            continue
        slot, loop = assigned[i], selected[i]
        assert not i or not data[i] & ~data[i-1]
        program.extend((words[160+2*slot], second))
        # Store of the separator and the last low edge form the two
        # boundaries. The subsequent rise is outside the loop.
        for j in range(i, i+loop.width):
            op = 72+3*(data[j+1]//2-1)
            move = (positions[j+1] >> 3)-(positions[j] >> 3)
            program.extend((words[1+(positions[j] & 1)], words[op+move], words[op+2]))
        end = pc+4*len(program)
        ends.append(end)
        counts.append(loop.count)
        if slot in pending:
            offset, index = pending.pop(slot)
            pack_into("<I", memory, offset, end)
            indices[index] = (offset, end)
        elif END_REGS[slot] == CFM:
            cfm = end
        else:
            registers[END_REGS[slot]] = end
        i += loop.width*(loop.count+1)
        program.append(words[1+(positions[i] & 1)])
        i += 1
    assert not pending and table == len(memory)
    program.extend((words[0], words[0], words[3], words[4]))
    return program, indices, counts, ends, cfm


def dense_dictionary(words, data):
    """Reset the receive row at each branch, eliminating input parity."""
    validate(data)
    blocks = [replace(b, state=(b.state & 6) | (k % 2),
                      phase=-1 if b.end else k % 2)
              for k, b in enumerate(split(bytes(data)))]
    rows = {b: pack_rx(b.sequence, [0])[0] for b in set(blocks)}
    bases, code, entries, size = dictionary(words, blocks, rows, DENSE_CODE)
    positions = [data[0]]
    rx, top = (RX, RX_LIMIT) if size <= CODE_SPACE else (DENSE_RX, DENSE_LIMIT)
    memory = bytearray(top-rx)
    indices, targets = [], []
    for k, b in enumerate(blocks):
        start = (positions[-1] & ~7)+8
        if not b.end:
            offset = start+9+((b.state & 6) | b.sequence[0])
            if offset >= len(memory):
                raise Unsupported("packed dictionary RX overflow")
            memory[offset], dest = entries[blocks[k+2]] if k+2 < len(blocks) else (0, None)
            indices.append((offset, dest))
            targets.append(entries[blocks[k+1]][1])
        positions.extend(start+p for p in rows[b])
    used = (positions[-1] & ~7)+16
    if used > len(memory):
        raise Unsupported("packed dictionary RX overflow")
    return Image(bases, code, entries[blocks[0]][1], rx+data[0], memory[:used],
                 indices, len(blocks), len(entries), size,
                 seed=entries[blocks[1]][0] if targets else 0, destinations=targets,
                 rx=rx, positions=positions)


def folded(words, data):
    """Share a single piece across incoming levels and both separators."""
    validate(data)
    parts = list(split(bytes(data)))
    blocks, rows = [], {}
    for b in parts:
        seq = b.sequence
        if b.end:
            key = Block(0, seq, True)
            rows[key] = pack_rx(seq, [0])[0]
        else:
            # First transition can enter from 00 or the opposite lane.
            # The final symbol is encoded as a decrement, not in the key.
            if (len(seq) < 10 or b.state & seq[0] or
                    any(y not in (2, 4) or x & y for x, y in zip(seq, seq[1:-1])) or
                    seq[0] not in (2, 4) or seq[-1] not in (0, seq[-2])):
                raise Unsupported("not a long alternating piece")
            key = Block(0, seq[:-1]+bytes([0]), False)
            if key not in rows:
                # Reserve POST/PRE for the last two symbols, even when
                # they are identical. Reading the separator at -5 uses
                # a different row from the index prefetch at +1.
                rows[key] = pack_rx(key.sequence, [0, len(seq)-2])[0]
        blocks.append(key)
    bases, shifts, slots_by_key, limit = layout(rows, DENSE_CODE, max_shift=10)
    size = limit-CODE
    shift = shifts[0]
    branch = words[25+shift-5 if shift < 10 else 173]
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[1]}

    def address(b):
        return BASE+(slots_by_key[b] << shift)

    for b, row in rows.items():
        body = []
        old = parts[-1].state & 6 if b.end else 0
        for j, y in enumerate(b.sequence):
            advance = 8 if not j else (row[j] & ~7)-(row[j-1] & ~7)
            delta = advance-1-(old & ~y)
            rise = y & ~old
            if not b.end and j == 0:
                op = 72+3*(y//2-1)
                early, late = words[op+1], words[op+2]
            elif not b.end and j == len(row)-1:
                assert advance == 0
                early, late = branch, words[134]  # SUB GPO,GPO,R1
            elif not b.end and j in (1, len(row)-5):
                early = words[(126 if j == 1 else 134)+rise//2]
                late = correction(words, delta-16)
            else:
                early, late = words[6+rise], correction(words, delta)
            body.extend((early, late, words[1+(row[j] & 1)]))
            old = y
        if b.end:
            body.extend((words[0], words[0], words[3], words[4]))
        assert len(body)*4 == b.size
        for j, value in enumerate(body):
            pc = address(b)+4*j
            assert pc not in code and BASE <= pc < limit
            code[pc] = value
    positions = [data[0]]
    indices, targets = [], []
    rx, top = (RX, RX_LIMIT) if size <= CODE_SPACE else (DENSE_RX, DENSE_LIMIT)
    memory = bytearray(top-rx)
    for k, b in enumerate(blocks):
        start = (positions[-1] & ~7)+8
        positions.extend(start+p for p in rows[b])
        if b.end:
            continue
        last = len(positions)-1
        dest = blocks[k+1]
        targets.append(address(dest))
        for j, value in ((last-len(b.sequence)+2, slots_by_key[dest]),
                         (last-4, 1+data[last-1]-data[last])):
            offset = (positions[j-1] & ~7)+17+(data[j-1] | data[j])
            if offset >= len(memory):
                raise Unsupported("folded control overflow")
            assert not indices or offset > indices[-1][0]
            memory[offset] = value
            indices.append((offset, value))
        positions[last] += data[last]
    used = max((positions[-1] & ~7)+8, indices[-1][0]+1 if indices else 0)
    if used > len(memory):
        raise Unsupported("folded receive overflow")
    return Image(bases, code, address(blocks[0]), rx+data[0], memory[:used],
                 indices, len(blocks), len(rows), limit-CODE, destinations=targets,
                 rx=rx, positions=positions)


@dataclass(frozen=True, kw_only=True)
class Chunk(Block):
    """Expanded data span; its emitted program contains a shorter loop."""
    enter: int
    address_at: int
    count_at: int
    loop: Loop

    @property
    def size(self):
        return super().size-12*self.loop.saved


def chunks(data):
    pieces = []
    start = 0
    for b in split(bytes(data)):
        # The previous fragment's free branch tick becomes TIGHT_LOOP.
        # Find an earlier free tick for an end calculation. Keep room
        # after the loop to restore both indices before the next jump.
        length, enter = 0, start
        if len(b.sequence) >= 24:
            # split() cannot branch on the first interval. It can
            # nevertheless be the true beginning of an alternating run.
            if not b.sequence[0] & ~data[start]:
                enter += 1
            x = data[enter]
            for y in b.sequence[enter-start:]:
                if y not in (2, 4) or x & y:
                    break
                length += 1
                x = y
        loop = compact(length-6, 2)
        if not loop:
            pieces.append((start, b))
        else:
            j = len(pieces)
            while j and not isinstance(pieces[j-1][1], Chunk) and start-pieces[j-1][0] <= 40:
                j -= 1
                if start-pieces[j][0] >= 10:
                    break
            begin = pieces[j][0] if j < len(pieces) else start
            addr = next((i for i in range(enter-1, begin, -1)
                         if not data[i] & ~data[i-1]), None)
            if addr is None or start-begin < 8 or enter-addr+loop.width > 170:
                pieces.append((start, b))
            else:
                count = enter-4 if addr != enter-4 else enter-5
                seq = bytes(data[begin+1:start+1])+b.sequence
                pieces[j:] = [(begin, Chunk(data[begin] | (begin & 1), seq,
                                            b.end, enter=enter-begin, address_at=addr-begin,
                                            count_at=count-begin, loop=loop))]
        start += len(b.sequence)
    return [(i, phased(b, k % 2)) for k, (i, b) in enumerate(pieces)]


def rewrite_chunk(words, block, body):
    if not isinstance(block, Chunk):
        return body
    seq = bytes([block.state & 6])+block.sequence
    end, i = len(block.sequence), block.enter

    def put(j, load=None):
        x, y = seq[j-1:j+1]
        rise = y & ~x
        advance = 8*(1-(block.state+j) % 2)
        delta = advance-1-(x & ~y)
        if load is None:
            first = words[6+rise]
        else:
            first = words[load+rise//2]
            delta -= 16
        body[3*(j-1):3*(j-1)+2] = [first, correction(words, delta)]

    # RA and CFM are both needed by the loop. Discard the normal
    # entry prefetch, then reconstruct both live tokens after the loop.
    put(1)
    put(block.count_at, 126)
    distance = i-block.address_at+block.loop.width
    body[3*(block.address_at-1)] = words[173+distance]
    body[3*(i-1)] = words[172]  # TIGHT_LOOP CFM,RA
    for j in range(i+1, i+block.loop.width+1):
        op = 72+3*(seq[j]//2-1)
        body[3*(j-1):3*(j-1)+2] = [words[op+1-(block.state+j) % 2], words[op+2]]
    if not block.end:
        put(end-6, 78 if block.phase == 0 else 126)
        put(end-4, 126 if block.phase == 0 else 78)
    cut = 3*(i+block.loop.width)-1
    del body[cut:cut+3*block.loop.saved]
    return body


def hybrid(words, data):
    """Use PC-relative loops within a double-prefetched dictionary."""
    validate(data)
    pieces = chunks(data)
    blocks = [b for _, b in pieces]
    if not any(isinstance(b, Chunk) for b in blocks):
        raise Unsupported("no loop with preceding setup slots")
    bases, code, entries, size = dictionary(words, blocks, rewrite=rewrite_chunk)
    memory = bytearray([0xa5]*(8*((len(data)+1)//2+1)))
    indices, targets, counts, ends = [], [], [], []
    for k, (start, b) in enumerate(pieces):
        controls = []
        if isinstance(b, Chunk):
            controls.append((start+b.count_at, b.loop.count, None))
            counts.append(b.loop.count)
            ends.append(entries[b][1]+12*(b.enter+b.loop.width)-4)
        if not b.end:
            token, dest = entries[blocks[k+1]]
            targets.append(dest)
            end = start+len(b.sequence)
            if isinstance(b, Chunk):
                controls.append((end-6, token, dest))
            future = entries[blocks[k+2]] if k+2 < len(blocks) else (0, None)
            controls.append((end-4 if isinstance(b, Chunk) else start+1, *future))
        for j, value, dest in controls:
            offset = token_offset(data, j)
            if indices and offset//8 <= indices[-1][0]//8:
                raise Unsupported("overlapping hybrid prefetch")
            memory[offset] = value
            indices.append((offset, dest))
    return Image(bases, code, entries[blocks[0]][1], RX+data[0], memory,
                 indices, len(blocks), len(entries), size, loops=len(counts),
                 seed=entries[blocks[1]][0] if targets else 0,
                 destinations=targets, counts=counts, ends=ends)


def schedule(words, data):
    """Plan completely before arming. Never splice a second clock train."""
    try:
        return plan(words, data)
    except Unsupported as error:
        errors = [str(error)]
    for name, build in (("ends", stream), ("fold", folded), ("hybrid", hybrid),
                        ("dense-dict", dense_dictionary),
                        ("dense-ends", lambda w, d: stream(w, d, dense=True))):
        try:
            return name, build(words, data)
        except Unsupported as error:
            errors.append(str(error))
    raise Unsupported(" / ".join(errors))


def previous_failure(words):
    rng = Random(1)
    data = pattern([2*rng.randrange(170, 650) for _ in range(38)])
    reject(Unsupported, lambda: plan(words, data))
    for capacity in (4, 6, 7):
        image = stream(words, data, capacity)
        _, e = run(words, data, img=image)
        assert e.min_ready == 9 and len(e.word_slack) == image.unique
        assert e.r[2] == image.rx+len(image.memory)
        print(f"PASS  38 separators, {capacity} ends, {image.loops} loops, "
              f"{image.unique} reloads, code {image.size}, data {len(image.memory)}, "
              f"operand slack {e.min_ready}, end slack {min(e.word_slack)}, queued {e.queued}")
    assert schedule(words, data)[0] == "ends"
    assert (image.size, image.unique, image.loops) == (111680, 16, 23)
    _, slow = run(words, data, img=image, cfg=Schedule(latency=4))
    assert slow.min_ready == 7
    for cfg in (Schedule(service=3), Schedule(late_gpi=True), Schedule(writeback=1),
                Schedule(sample_error=1)):
        print("REJECT", reject(Deadline, lambda: run(words, data, img=image, cfg=cfg)))
    damaged = replace(image, memory=bytearray(image.memory))
    pack_into("<I", damaged.memory, damaged.bases[2]-image.rx, BASE+1)
    assert reject(Deadline, lambda: run(words, data, img=damaged)) == "invalid loop end"
    print("PASS  damaged loop end detected")


def spread(n, jitter, seed, hold):
    rng = Random(seed)
    data = []
    while len(data) < LIMIT:
        length = rng.randint(100-jitter, 100+jitter)*LIMIT//(100*n)
        phase = 6 ^ data[-1] if data and data[-1] else rng.choice((2, 4))
        data.extend(([phase, 6 ^ phase]*length)[:length])
        data.append(rng.choice((0, data[-1])) if hold else 0)
    return data[:LIMIT]


def bound_checks(words):
    # A constructive stock schedule: loop on the first and last
    # three slots, and the heavier parity in the middle. Either
    # parity can be used without exhausting the seven registers.
    for m in range(6, 51):
        for parity in (0, 1):
            available = 7
            for i in range(m):
                take = i < 3 or i >= m-3 or i % 2 == parity
                available = min(7, available+(-1 if take else 1))
                assert available >= 0
        n = LIMIT-m
        k = (m+7)//2
        # w=4*ceil((length-4)/1024) covers the whole interval with
        # <=256 executions and at most 11+length/128 emitted clocks.
        bound = m+(n-6*255)//2+11*k+n//128
        assert 12*bound+80 <= DENSE_CODE
        assert 2*LIMIT+6*m+16+4*max(0, k-7) <= DENSE_LIMIT-DENSE_RX
        if m == 39:
            print(f"BOUND {m} intervals, code <= {12*bound+80}, "
                  f"data <= {2*LIMIT+6*m+16+4*max(0, k-7)}")
    for length in range(255, LIMIT):
        width = 4*((length-4+1023)//1024)
        repetitions = (length-4)//width
        assert 2 <= repetitions <= 256
        assert length-width*(repetitions-1) <= 11+length//128
    # Include odd runs, a very long final run, zero/hold separators,
    # reversed orientation and the smallest allowed interval.
    for m in (7, 38, 39, 50):
        for seed in range(3):
            rng = Random(seed)
            sizes = [256]*m
            if seed:
                for _ in range(LIMIT-256*m):
                    sizes[rng.randrange(m)] += 1
            else:
                sizes[-1] += LIMIT-sum(sizes)
            data = []
            for i, size in enumerate(sizes):
                sep = rng.choice((0, data[-1])) if i else rng.choice((2, 4))
                lane = (sep ^ 6) if sep else rng.choice((2, 4))
                data.append(sep)
                data.extend(([lane, lane ^ 6]*((size+1)//2))[:size-1])
            image = stream(words, data, dense=True)
            assert len(list(slots(data, 4))) == m
            assert image.size <= 12*bound+80
            run(words, data, img=image)
    print("PASS  dense boundary scans and all legal single-interval lengths")


def checks(words):
    previous_failure(words)
    bound_checks(words)
    sizes = []
    for seed in range(64):
        widths = list(range(800, 1651, 34))
        Random(seed).shuffle(widths)
        data = pattern(widths)
        image = stream(words, data)
        sizes.append(image.size)
        run(words, data, img=image)
    print(f"PASS  64/64 shuffled 800..1650, code {min(sizes)}..{max(sizes)}")
    for n in (200, 300, 400, 600):
        data = spread(n, 6, 1, True)
        image = folded(words, data)
        _, e = run(words, data, img=image)
        print(f"PASS  folded {image.uses} pieces, {image.unique} entries, "
              f"code {image.size}, data {len(image.memory)}, slack {e.min_ready}")
    mixed = spread(300, 12, 1, False)
    run(words, mixed, img=dense_dictionary(words, mixed))
    rng = Random(38150)
    for n in (*range(1, 50), 101, 202, 301, 512, 1023):
        data = [2*rng.randrange(4) for _ in range(n)]
        for build in (stream, dense_dictionary, lambda w, d: stream(w, d, dense=True)):
            run(words, data, img=build(words, data))
    for n in range(10, 23):
        for old in (0, 4):
            for keep in (False, True):
                part = ([2, 4]*n)[:n-1]
                data = [old]+part+[part[-1] if keep else 0]
                run(words, data, img=folded(words, data))
    print("PASS  short streams, partial rows, both separator levels and empty drains")
    for n in (1, 2, 12, 40, 100, 135, 300):
        rng = Random(1)
        data = []
        for _ in range(n):
            data.extend(2*rng.randrange(4) for _ in range(18000//n))
            data.extend([2, 4]*(7354//n))
        data.extend(2*rng.randrange(4) for _ in range(LIMIT-len(data)))
        assert len(data) == LIMIT
        if n == 300:
            print("REJECT mixed full scan", reject(Unsupported, lambda: schedule(words, data)))
            continue
        name, image = schedule(words, data)
        assert name == "hybrid" and image.loops == n
        _, e = run(words, data, img=image)
        print(f"PASS  mixed {n} loops, {image.size} B, slack {e.min_ready}")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="build reference with -DLOOKAHEAD -DSTREAM_ENDS")
    with tempfile.TemporaryDirectory() as directory:
        checks(assemble(Path(directory), parser.parse_args().reference, stream=True))
