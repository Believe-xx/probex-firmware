# SPDX-License-Identifier: BSD-3-Clause
"""Offline EZH dictionary JTAG. No DMA, CPU refill, live code patch or probe."""
from argparse import ArgumentParser
from dataclasses import dataclass
from functools import lru_cache
from itertools import product
from pathlib import Path
from random import Random
import struct
import subprocess
import tempfile

from pa6_ezh_packed import GPO, Deadline
from pa6_ezh_phase import NS, aperture
from pa6_ezh_sync import Linear, LIMIT, CODE, Schedule, Unsupported
from pa6_ezh_tx import ARTIX, PAIRED, verify_tx

CFM, PC, INDEX = 11, 13, 15
CODE_SPACE = 126*1024  # hypothetical replacement layout, wrapper in SRAMX
BASE = CODE+64
RESULT = BASE-4
RX = 0x20020000


def assemble(tmp, ref, lookahead=False, stream=False, windows=False, cross=False, three=False):
    obj, data = tmp / "dict.o", tmp / "dict.bin"
    flags = ["-DLOOKAHEAD"] if lookahead else []
    count = 159 if lookahead else 78
    if stream or windows or cross:
        flags, count = ["-DLOOKAHEAD", "-DSTREAM_ENDS"], 344
    if windows or cross:
        flags.append("-DSHARED_WINDOWS")
        count = 515
    if cross:
        flags.append("-DCROSS_WINDOWS")
        count = 578
    if three:
        assert cross
        flags.append("-DTHREE_DROPS")
        count = 583
    subprocess.run(["arm-none-eabi-gcc", *flags, "-c", Path(__file__).with_suffix(".S"),
                    "-o", obj], check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".rodata.dict",
                    obj, data], check=True)
    raw = data.read_bytes()
    if ref:
        assert raw == ref.read_bytes(), "independent assembler mismatch"
        print(f"PASS  {count} EZH alphabet words match bunny_build")
    return struct.unpack(f"<{count}I", raw)


@dataclass(frozen=True)
class Block:
    state: int             # previous TDI/TMS plus PRE/POST parity
    sequence: bytes        # following symbols in physical pin positions
    end: bool
    phase: int = -1        # -1 original, 0 branch via CFM, 1 via RA

    @property
    def size(self):
        return 12*len(self.sequence) + (16 if self.end else 0)


def split(data, early=6):
    # Cut only where there are no early rises. Keep a full clock
    # between the prefetch at entry and the scheduled branch at exit.
    start = 0
    for i in range(1, len(data)):
        if i-start >= 2 and not data[i] & ~data[i-1] & early:
            yield Block(data[start] | (start & 1), data[start+1:i+1], False)
            start = i
    yield Block(data[start] | (start & 1), data[start+1:], True)


@lru_cache(None)
def alphabet(depth):
    """All possible pieces up to a fixed length, including the drain."""
    def walk(state, old, seq):
        yield Block(state, seq, True)
        if len(seq) == depth:
            return
        for new in (0, 2, 4, 6):
            suffix = seq+bytes([new])
            if seq and not new & ~old:
                yield Block(state, suffix, False)
            else:
                yield from walk(state, new, suffix)
    return frozenset(b for state in range(8) for b in walk(state, state & 6, b""))


def layout(blocks, code_space=CODE_SPACE, max_shift=9):
    # For a particular exit the following state is known, but the
    # identity of the following block is not. Each state has one base
    # register. A token denotes a target in units of 32..512 bytes.
    bases, shifts, slots = [], [], {}
    cursor = BASE
    for state in range(8):
        group = sorted({b for b in blocks if b.state == state},
                       key=lambda b: (b.size, b.sequence, b.end, b.phase))
        bases.append(cursor)
        for shift in range(5, max_shift+1):
            offset = 0
            starts = []
            for b in group:
                starts.append(offset)
                offset += (b.size+(1 << shift)-1) >> shift
            # Place the longest piece last. Its end need not be reachable
            # as a separate entry. Only the last start must fit one byte.
            if not starts or starts[-1] <= 255:
                break
        else:
            raise Unsupported(f"state {state} exceeds byte-index range")
        shifts.append(shift)
        slots.update(zip(group, starts))
        if starts:
            cursor += (starts[-1] << shift)+group[-1].size
    if cursor+12 > CODE+code_space:
        raise Unsupported(f"dictionary needs {cursor+12-CODE} bytes")
    return bases, shifts, slots, cursor


@dataclass
class Image:
    bases: list
    code: dict
    entry: int
    initial: int
    memory: bytearray
    indices: list
    uses: int
    unique: int
    size: int
    loops: int = 0
    seed: int = 0
    destinations: list = None
    counts: list = None
    initial_ra: int = 0
    ends: list = None
    rx: int = RX
    positions: list = None


def correction(words, delta):
    assert -23 <= delta <= 7 and delta & 1
    return words[130+(delta+23)//2 if delta < -15 else 13+(delta+15)//2]


def dictionary(words, blocks, rows=None, code_space=CODE_SPACE, rewrite=None, *, early=6):
    bases, shifts, slots, limit = layout(blocks, code_space)
    # Entry jump at t=0, followed by a low setup tick and first rise.
    code = {CODE: words[65], CODE+4: words[0], CODE+8: words[1]}

    def place(at, body):
        for j, value in enumerate(body):
            pos = at+4*j
            assert pos not in code and BASE <= pos < CODE+code_space
            code[pos] = value

    def address(block):
        return bases[block.state]+(slots[block] << shifts[block.state])

    for block in slots:
        body = []
        old = block.state & 6
        for j, new in enumerate(block.sequence):
            if rows is None:
                odd = (block.state+j+1) & 1
                advance = 8*(1-odd)
                state = new | odd
            else:
                # Packed blocks start on a fresh row. State bit 0
                # selects the next index register instead of parity.
                row = rows[block]
                odd = row[j] & 1
                advance = 8 if not j else (row[j] & ~7)-(row[j-1] & ~7)
                state = new | (1-block.phase)
            rise = new & ~old & early
            if j == 0 and not block.end:
                # With two-block lookahead fetch into the opposite register.
                if block.phase < 0:
                    body.append(words[5+rise])
                    advance -= 8
                else:
                    body.append(words[(78 if block.phase else 126)+rise//2])
                    advance -= 16
            elif j == len(block.sequence)-1 and not block.end:
                assert not rise
                branch = 82 if block.phase == 0 else 25
                body.append(words[branch+5*state+shifts[state]-5])
            else:
                body.append(words[6+rise])
            # +2 may also have to raise a lane with fixed one-tick setup.
            delta = advance-1+new-(old | rise)
            assert delta <= 7 or (early != 6 and delta in (9, 11))
            fall = correction(words, delta) if delta <= 7 else words[581+(delta-9)//2]
            body.extend((fall, words[1+odd]))
            old = new
        if block.end:
            body.extend((words[0], words[0], words[3], words[4]))
        if rewrite:
            body = rewrite(words, block, body)
        assert 4*len(body) == block.size
        place(address(block), body)
    entries = {block: (index, address(block)) for block, index in slots.items()}
    return bases, code, entries, limit-CODE+12


@lru_cache(None)
def fixed_table(words, shift_only):
    if not shift_only:
        return dictionary(words, alphabet(7))
    # With at most one TMS rising edge, the longest uninterrupted
    # sequence of early changes is TDI, TMS, TDI. Add an initial
    # prefetch interval and the closing branch: five intervals at most.
    def eligible(block):
        prev = bytes([block.state])+block.sequence
        return sum(bool(4 & ~x & y) for x, y in zip(prev, block.sequence)) <= 1

    return dictionary(words, [b for b in alphabet(5) if eligible(b)])


def compile_stream(words, data, fixed=False):
    """All data-dependent work finishes before the first edge."""
    if not 1 <= len(data) <= LIMIT or any(s & ~6 for s in data):
        raise ValueError("invalid JTAG stream")
    blocks = list(split(bytes(data)))
    if fixed:
        bases, code, entries, size = fixed_table(words, fixed == "shift")
        if not all(block in entries for block in blocks):
            raise Unsupported("fixed dictionary needs a longer piece")
    else:
        bases, code, entries, size = dictionary(words, blocks)

    # Skip the first stale sample only once. TCK is already low on entry.
    entry = entries[blocks[0]][1]
    memory = bytearray([0xa5]*(((len(data)+1)//2)*8))
    assert RX+len(memory) <= 0x20040000
    indices = []
    start = 0
    for block, successor in zip(blocks, blocks[1:]):
        pos = (start//2+1)*8+1+(data[start] | data[start+1])
        assert not indices or pos//8 > indices[-1][0]//8
        memory[pos], dest = entries[successor]
        indices.append((pos, dest))
        start += len(block.sequence)
    return Image(bases, code, entry, RX+data[0], memory, indices, len(blocks),
                 len(entries), size)


def alternating(words, data):
    """Optional direct fallback for sparse breaks in a long 01/10 pattern.

    A supervisor replaces a no-rise slot, or starts with the clock low.
    One constant repeat count and six distinct loop-end registers.
    This path consumes instruction immediates, not a byte dictionary.
    """
    if not 1 <= len(data) <= LIMIT or any(s & ~6 for s in data):
        raise ValueError("invalid JTAG stream")
    runs = []
    for i in range(len(data)):
        if i and data[i] & ~data[i-1]:
            continue
        end = i
        while end+1 < len(data) and data[end+1] in (2, 4) and not data[end+1] & data[end]:
            end += 1
        if end-i >= 64:
            runs.append((end-i, i))
    runs = sorted(runs, reverse=True)[:6]
    selected = {i: (j+1, 2*(length//64)) for j, (length, i) in enumerate(runs)}
    registers = [BASE]+[0]*6+[31]
    projected = len(data)-sum(31*width for reg, width in selected.values())
    if not runs or 12*projected+16+64 > CODE_SPACE:
        raise Unsupported("alternating loops cannot fit remaining intervals")
    program = []
    i = 0
    while i < len(data):
        odd = i%2
        if i:
            x, y = data[i-1:i+1]
            delta = 8*(1-odd)-1-(x & ~y)
            first, second = words[6+(y & ~x)], words[13+(delta+15)//2]
        else:
            first = second = words[0]
        if i not in selected:
            program.extend((first, second, words[1+odd]))
            i += 1
            continue
        reg, width = selected[i]
        program.extend((words[65+reg], second))
        for j in range(i, i+width):
            # Add the rising lane and move to the next cell when
            # needed. AND clears the other lane even on entry from 00.
            op = 72+3*(data[j+1]//2-1)
            program.extend((words[1+j%2], words[op+j%2], words[op+2]))
        registers[reg] = BASE+4*len(program)
        i += 32*width
        program.append(words[1+i%2])
        i += 1
    program.extend((words[0], words[0], words[3], words[4]))
    assert len(program) == projected*3+4
    memory = bytearray([0xa5]*(8*((len(data)+1)//2)))
    return Image(registers, {BASE+4*j: op for j, op in enumerate(program)},
                 BASE, RX+data[0], memory, [], 0, 0, 64+4*len(program), len(runs))


class BranchEngine(Linear):
    """Execute an instruction-addressed image. Never step through expected blocks."""
    def __init__(self, img, cfg, samples, delays):
        super().__init__(cfg, None, samples, delays)
        self.r[:8] = img.bases
        self.banks = (img.rx, img.rx+0x10000)
        self.r[CFM] = img.seed
        self.r[INDEX] = img.initial_ra
        self.ends = []
        self.word_slack = []
        self.r[GPO] = img.initial
        self.ram, self.rx_size = bytearray(img.memory), len(img.memory)
        self.reads, self.targets = [], []
        self.counts = []
        self.min_ready = None
        self.unretired = {}
        self.min_reuse = None

    def access(self, addr, width):
        # A later prefetch can precede the store that finally reuses
        # the first byte. Checking only last_load misses this collision.
        if addr in self.unretired:
            slack = self.tick-self.unretired.pop(addr)
            if slack < 0:
                raise Deadline("pending index overwritten")
            self.min_reuse = slack if self.min_reuse is None else min(self.min_reuse, slack)
        return super().access(addr, width)

    def operand(self, src):
        slack = self.tick-self.valid[src]
        if slack < 0:
            raise Deadline("index arrived late")
        if self.valid[src]:
            self.min_ready = slack if self.min_ready is None else min(self.min_ready, slack)
        return self.r[src]

    def take(self, instruction):
        # Explicitly model the PC destination and scheduled (S=1) form.
        assert instruction & 0x000c3fff in (0x3610, 0x3670, 0x3619, 0x3679)
        assert instruction >> 29 == 4
        base, src = instruction >> 14 & 15, instruction >> 20 & 15
        assert src in (INDEX, CFM) and (base < 8 or base in (PC, CFM))
        shift = instruction >> 24 & 31
        if instruction & 31 == 25:
            assert shift == 3
            shift = self.operand(shift) & 255
        address = (self.r[base]+(self.operand(src) << shift)) & 0xffffffff
        self.targets.append(address)
        self.tick += 1
        self.levels.append(self.r[GPO] & 7)
        return address

    def run(self, img, words, delay_slots):
        if CODE not in img.code:
            pc, pending, due = img.entry, None, -1
        else:
            self.r[INDEX] = img.entry
            assert img.code[CODE] == 0x3f600
            self.step(words[0])  # MOVS leaves GPO low
            pc, pending, due = CODE+4, self.r[INDEX], 1+delay_slots
        loop = None
        while self.tick < 3*len(self.samples)+4:
            if self.tick == due:
                if not self.r[GPO] & 1:
                    raise Deadline("branch skipped a rising edge")
                pc, pending = pending, None
            if loop and pc == loop[1]:
                if loop[2]:
                    pc = loop[0]
                    loop[2] -= 1
                else:
                    loop = None
            self.r[PC] = pc+8
            if pc not in img.code:
                raise Deadline("instruction outside dictionary")
            ins = img.code[pc]
            pc += 4
            if ins & 31 in (16, 25) and ins >> 10 & 15 == PC:
                if pending is not None:
                    raise Deadline("nested branch")
                cond = ins >> 5 & 15
                assert cond in (0, 3)
                if cond == 3 and self.negative:
                    self.step(words[0])
                else:
                    due = self.tick+1+delay_slots
                    pending = self.take(ins)
            elif ins & 31 == 26:
                assert not loop and not pending
                count = self.operand(ins >> 20 & 15)
                reg = ins >> 14 & 15
                end = self.operand(reg)
                if self.valid[reg]:
                    self.word_slack.append(self.tick-self.valid[reg])
                if end <= pc+4 or end % 4 or end not in img.code:
                    raise Deadline("invalid loop end")
                self.ends.append(end)
                loop = [pc+4, end, count]
                self.counts.append(count)
                self.step(words[0])
            elif ins == words[4]:
                assert not loop and not pending and self.tick == 3*len(self.samples)+3
                assert self.r[(ins >> 14) & 15]+(ins >> 24)-256 == RESULT
                self.result = self.r[ins >> 20 & 15] & 255
                return
            else:
                if ins & 31 == 1 and self.valid[ins >> 10 & 15] > self.tick:
                    raise Deadline("overlapping register load")
                if ins & 31 == 16 and ins & 512:
                    self.operand(ins >> 20 & 15)
                if ins & 31 in (6, 8, 13) and not ins & (1 << 18):
                    self.operand(ins >> 20 & 15)
                dst = ins >> 10 & 15
                if ins & 31 == 6 and dst in (CFM, INDEX):
                    if self.valid[dst] > self.tick:
                        raise Deadline("ALU overwrote pending load")
                    self.valid[dst] = 0  # PC-relative loop end replaces the token
                self.step(ins)
                if ins & 31 == 1:
                    self.unretired[self.last_load[0]] = self.last_load[1]
                    self.reads.append(self.last_load[0]-img.rx)
        raise Deadline("no tail capture")


def run(words, data, cfg=Schedule(), delay=(10., 24.), delay_slots=2, img=None, *, tx=None):
    img = img or compile_stream(words, data)
    if not delay or any(not aperture(4, 1)[0] < d < aperture(4, 1)[1] for d in delay):
        raise Deadline("TDO aperture")
    rng = Random(len(data)*47)
    samples = [rng.randrange(2) for _ in data]
    e = BranchEngine(img, cfg, samples, [delay[i%len(delay)] for i in range(len(data))])
    e.run(img, words, delay_slots)
    n = len(data)
    assert e.reads == [offset for offset, _ in img.indices]
    assert e.targets == (img.destinations if img.destinations is not None else
                         [addr for _, addr in img.indices])
    if img.counts is not None:
        assert e.counts == img.counts
    if img.ends is not None:
        assert e.ends == img.ends
    assert e.rises == list(range(2, 3*n, 3)) and e.lows == list(range(4, 3*n, 3))
    assert e.edges == list(range(1, 3*n, 3))
    assert e.levels[-4:] == [data[-1] | 1]*4
    if e.taken[1:] != [(5+3*i, i) for i in range(n)]:
        raise Deadline("TDO sample phase")
    assert e.taken[0][1] == -1
    positions = img.positions
    if positions is None:
        positions = [8*(i//2)+v+i%2 for i, v in enumerate(data)]
    assert [p-img.rx for p in e.addresses] == positions and len(set(positions)) == n
    assert all((p & 6) == v for p, v in zip(positions, data))
    assert [e.ram[k] >> 3 & 1 for k in positions[1:]]+[e.result >> 3] == samples
    plans, skews = tx or ({1: (2, 1), 2: (2, 1)}, {1: PAIRED, 2: PAIRED})
    verify_tx(e.levels, e.rises, list(data), plans, ARTIX, skews)
    return img, e


def select(words, data):
    """Plan before arming. Never silently relax either TX phase."""
    for strategy in ("shift", "fixed", "specialized", "loops"):
        try:
            img = (alternating(words, data) if strategy == "loops" else
                   compile_stream(words, data, fixed=False if strategy == "specialized" else strategy))
            return strategy, img
        except Unsupported:
            pass
    raise Unsupported("no autonomous schedule fits")


def reject(error, action):
    try:
        action()
    except error as exc:
        return str(exc)
    raise AssertionError("bad schedule accepted")


def checks(words):
    rng = Random(0x55069)
    for n in (*range(1, 65), 127, 1023, 1024, 1025, 4096, 32707, LIMIT):
        data = [2*rng.randrange(4) for _ in range(n)]
        img, e = run(words, data)
    assert e.min_ready == 0
    print(f"PASS  random {n}, {img.uses} blocks, {img.unique} distinct, "
          f"{len(img.indices)} bytes, code {img.size}, shared {len(img.memory)}, "
          f"slack {e.min_ready}, queued stores {e.queued}")
    # Simulate several fresh full-size requests, and fit many more
    # without assuming that a random sample constitutes universal proof.
    sizes = []
    for seed in range(64):
        source = Random(0x55a000+seed)
        test = [2*source.randrange(4) for _ in range(LIMIT)]
        if seed < 4:
            image, _ = run(words, test)
            sizes.append(image.size)
        else:
            sizes.append(layout(list(split(bytes(test))))[-1]-CODE+12)
    print(f"PASS  fit 64 full random scans, code {min(sizes)}..{max(sizes)} B, "
          "first four fully replayed")
    # All input words of six clocks. One table, no regeneration.
    bases, code, entries, size = fixed_table(words, False)
    assert len(entries) == 1416
    for seq in product((0, 2, 4, 6), repeat=6):
        test = list(seq)
        run(words, test, img=compile_stream(words, test, fixed=True))
    # Force every installed entry as a reachable fragment. For odd
    # parity use a prefix of three transitions; its first two must stay
    # together. Append one extra interval for a nonterminal branch.
    visited = set()
    for block, (_, addr) in entries.items():
        x = block.state & 6
        test = ([0, 0, 6, x] if block.state & 1 else [x])+list(block.sequence)
        if not block.end:
            test.append(0)
        image = compile_stream(words, test, fixed=True)
        _, check = run(words, test, img=image)
        assert image.code is code and addr in [image.entry]+check.targets
        visited.add(addr)
    assert len(visited) == len(entries)
    print(f"PASS  4096 six-clock inputs, all {len(visited)} immutable entries, {size} B")

    # Random TDI through Shift-DR with a normal TMS exit.
    shift = [2*rng.randrange(2) for _ in range(LIMIT-3)]+[4, 4, 0]
    strategy, fixed = select(words, shift)
    assert strategy == "shift" and fixed.unique == 648
    run(words, shift, img=fixed)
    print(f"PASS  {LIMIT} clocks, randomized Shift-DR plus TMS exit, "
          f"{len(fixed.indices)} index bytes, {fixed.size} B static table")
    for seq in product((0, 2), repeat=7):
        for edge in range(7):
            test = list(seq)
            test[edge] |= 4
            image = compile_stream(words, test, fixed="shift")
            assert image.code is fixed.code
            run(words, test, img=image)
    print("PASS  896 short Shift patterns, arbitrary TDI and one TMS pulse")
    # Repeated and nonrepeating long runs with no opportunity for a
    # branch. Count the hardware loop as a separate implementation.
    for test in ([2, 4]*(LIMIT//2), [0]+[2, 4]*(LIMIT//2-1)+[0],
                 [2, 4]*4000+[0]+[2, 4]*6000+[0]+[2, 4]*6353,
                 ([2, 4]*2700+[0])*6):
        strategy, image = select(words, test)
        assert strategy == "loops"
        _, eng = run(words, test, img=image, cfg=Schedule(service=3))
        assert eng.queued == 0
        print(f"PASS  {len(test)} clocks, {image.loops} alternating loops, "
              f"code {image.size} B, no index reads")

    # Not a repeated waveform. Many different long runs separated by
    # isolated free slots exhaust the code budget and loop registers.
    lengths = [1200+2*i for i in range(26)]
    hard = []
    for i, width in enumerate(lengths):
        hard.extend([2, 4]*(width//2))
        hard.append(0 if i & 1 else 4)
    hard.extend([2, 4]*((LIMIT-len(hard))//2))
    assert len(hard) == LIMIT
    print("REJECT before start", reject(Unsupported, lambda: select(words, hard)),
          reject(Unsupported, lambda: compile_stream(words, hard)))

    for bad in ([], [1], [8], [-2], [0]*(LIMIT+1)):
        reject(ValueError, lambda: select(words, bad))
    for s in (Schedule(service=3), Schedule(latency=3), Schedule(writeback=1),
              Schedule(late_gpi=True), Schedule(sample_error=1)):
        print("REJECT", reject(Deadline, lambda: run(words, [0]*64, cfg=s)))
    for slots in (1, 3):
        print("REJECT", reject(Deadline, lambda: run(words, [0]*64, delay_slots=slots)))
    # Corrupt an index so that the branch exits the installed code.
    damaged = compile_stream(words, [0]*64)
    damaged.memory[damaged.indices[0][0]] = 255
    assert reject(Deadline, lambda: run(words, [0]*64, img=damaged)) == (
        "instruction outside dictionary")
    for d in aperture(4, 1):
        reject(Deadline, lambda: run(words, [0]*64, delay=(d,)))
    print("PASS  corrupt successor, edge of aperture and malformed streams rejected")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, help="binary from pa6_ezh_dict_reference.c")
    with tempfile.TemporaryDirectory() as directory:
        checks(assemble(Path(directory), parser.parse_args().reference))
