# SPDX-License-Identifier: BSD-3-Clause
"""Offline LPC55S69 EZH-B job compiler. No target response or payload is a compiler input."""
from pathlib import Path
from struct import pack
from subprocess import run
from tempfile import TemporaryDirectory

MASK = 0xffffffff
CODE = 0x04000000
BOX = 0x20018000
BUF = BOX + 0x400
GPO, GPD, PC, GPI, RA = 8, 9, 13, 14, 15
# Shared zero-copy descriptor. R5 cursor, R6 remaining count, R7 immutable base.
DOOR, KIND, PTR, COUNT, ADDRESS, SEL, SEL1, HI, CANCEL = range(9)
RESULT, REMAIN, DIAG, RETRY, POLLS, SAVED, NEXT, DIRTY, STACK = range(9, 18)
REST, LOW, UPPER = range(18, 21)
OK, ABORT, ACK, WAIT, PARITY, STICKY, DMI, TIMEOUT, SBA, CMDERR, CONFIG = range(11)
ERRORS = 'OK abort ACK WAIT parity sticky DMI timeout SBA cmderr config'.split()
OPS = ('read', 'write', 'dmi', 'sba_r', 'sba_w', 'pb1_r', 'pb1_w', 'pb4_r', 'pb4_w')
CLR, SET = 0x8e280, 0x8e200
SBCS, ADDR, DATA, ACS, COMMAND, AUTO = 0x38, 0x39, 0x3c, 0x16, 0x17, 0x18
BASIC, INC, ROA, ROD = 2 << 17, 1 << 16, 1 << 20, 1 << 15
SBERR, SBBUSY = 0x407000, 1 << 21
SBMASK = 0x1f8000
# Registers R0=TX, R1=RX, R2=request, R3/R4 scratch. No nested calls.
ALU = dict(ADD=6, SUB=8, OR=12, AND=13, XOR=14)
SHIFTS = dict(LSL=0, LSR=2, ROR=3)


class Image:
    def __init__(self):
        self.words, self.labels, self.refs, self.source, self.constants = [], {}, {}, [], {}

    def label(self, name):
        assert name not in self.labels
        self.labels[name] = len(self.words)
        self.source.append(f'E_LABEL("{name}");')

    def emit(self, name, *a):
        i = len(self.words)
        self.source.append('E_' + name + (';' if name == 'NOP' else '(' + ','.join(map(str, a)) + ');'))
        flags = name.endswith('S')
        op = name[:-1] if flags else name
        if op == 'NOP':
            w = 0x12
        elif op == 'PER_READ':
            w = 4 | a[0] << 10 | a[1] << 12
        elif op == 'PER_WRITE':
            w = 5 | a[0] << 20 | (a[1] & 0xff000) << 12 | (a[1] & 0xffc) << 8
        elif op == 'GOTO_REG':
            w = 21 | a[0] << 14
        elif op == 'MOV':
            w = a[0] << 10 | a[1] << 14
        elif op == 'LOAD_IMM':
            assert 0 <= a[1] < 1024
            w = 1 << 18 | a[0] << 10 | a[1] << 20
        elif op in ('LDR', 'STR'):
            d, s, offset = a
            assert 0 <= offset < 128
            w = 0x40000 | offset << 24
            w |= (1 | d << 10 | s << 14) if op == 'LDR' else (2 | d << 14 | s << 20)
        elif op[:3] in SHIFTS:
            shift, _, combine = op.partition('_')
            assert 0 <= a[-1] <= 31
            w = (16 | a[0] << 10 | a[-2] << 20 | a[-1] << 24 |
                 SHIFTS[shift] << 18 | ('', 'AND', 'OR', 'XOR').index(combine) << 29)
            if combine:
                w |= a[1] << 14
        else:
            kind, _, imm = op.partition('_')
            assert a[2] < (2048 if imm else 16)
            w = ALU[kind] | a[0] << 10 | a[1] << 14 | a[2] << 20 | bool(imm) << 18
        self.words.append(w | flags << 9)
        return i

    def go(self, label, cond=0):
        self.refs[len(self.words)] = label
        self.words.append(0x215 | cond << 5)
        self.source.append(f'E_COND_GOTO({cond},"{label}");')

    def call(self, name):
        self.emit('ADD_IMM', RA, PC, 0)
        self.go(name)

    def resolve(self):
        for i, name in self.refs.items():
            self.words[i] |= self.labels[name] << 11
        assert len(self.words)*4 <= 32768 and len(self.constants) <= 48
        return self

    def load(self, d, slot):
        self.emit('LDR', d, 7, slot)

    def store(self, slot, src):
        self.emit('STR', 7, src, slot)

    def imm(self, d, val):
        if val < 1024:
            self.emit('LOAD_IMM', d, val)
        else:
            self.load(d, self.constants.setdefault(val, 32 + len(self.constants)))

    def delay(self, n):
        for _ in range(n):
            self.emit('NOP')

    def check(self, reg, mask, expected, error):
        self.store(DIAG, reg)
        self.imm(4, mask)
        self.emit('AND', 3, reg, 4)
        self.imm(4, expected)
        self.emit('SUBS', 3, 3, 4)
        self.go(error, 2)

    def cpu_cancel(self):
        self.load(3, CANCEL)
        self.emit('SUB_IMMS', 3, 3, 0)
        self.go('abort', 2)

    def advance(self, step=4):
        self.emit('ADD_IMM', 5, 5, step)

    def repeat(self, label):
        self.emit('SUB_IMMS', 6, 6, 1)
        self.go(label, 2)

    def rise(self):
        self.emit('OR_IMM', GPO, GPO, 1)

    def bit(self, symbol):
        self.imm(GPO, symbol)
        self.delay(1)
        self.rise()

    def receive(self, pin, count):
        # GPO's undriven bit is a one-tick sample latch. Each ROR_OR
        # deposits one fresh bit in a position untouched by prior bits.
        self.imm(1, 0)
        self.bit(0)
        for _ in range(count-1):
            self.delay(self.phase-3)
            self.emit('AND_IMM', GPO, GPI, 1 << pin)
            self.emit('ROR_OR', 1, GPO, 1, 1)
            self.rise()
        self.delay(self.phase-3)
        self.emit('AND_IMM', 3, GPI, 1 << pin)
        self.emit('ROR_OR', 1, 3, 1, 1)
        self.emit('ROR', 1, 1, (pin+1-count) % 32)

    def tx(self, pin, reg, count):
        self.imm(4, 1 << pin)
        for i in range(count):
            self.emit('ROR_AND', GPO, 4, reg, (i-pin) % 32)
            self.delay(1)
            self.rise()

    def retry(self, label):
        self.load(3, RETRY)
        self.emit('SUB_IMMS', 3, 3, 1)
        self.store(RETRY, 3)
        self.go(label, 2)
        self.go('WAIT')

    def parity(self, src):
        for shift in (16, 8, 4, 2, 1):
            self.emit('LSR_XOR', 3, src, src, shift)
            src = 3
        self.emit('AND_IMM', 3, 3, 1)

    def turn(self):
        # One stretched turnaround. Do not connect P0_2 until the
        # external buffer has been requested back and the guard elapsed.
        self.bit(0)
        self.delay(5)
        self.imm(4, 1)
        self.emit('LSL', 4, 4, 28)
        self.emit('PER_WRITE', 4, SET)
        self.delay(20)
        self.imm(GPD, 5)

    def swd_wire(self):
        e = self.emit
        self.label('swd')
        self.tx(2, 2, 8)
        self.imm(GPD, 1)
        self.imm(GPO, 0)
        self.imm(4, 1)
        e('LSL', 4, 4, 28)
        e('PER_WRITE', 4, CLR)
        self.delay(20)
        self.rise()
        self.receive(2, 3)
        e('SUB_IMMS', 3, 1, 1)
        self.go('bad_ack', 2)
        e('AND_IMMS', 3, 2, 4)
        self.go('swd_write', 1)
        self.receive(2, 32)
        self.bit(0)
        self.delay(self.phase-3)
        e('AND_IMM', 0, GPI, 4)
        self.parity(1)
        e('LSL_XOR', 3, 0, 3, 2)
        self.turn()
        self.bit(0)
        e('SUB_IMMS', 3, 3, 0)
        self.go('parity', 2)
        e('GOTO_REG', RA)
        self.label('swd_write')
        self.turn()
        self.parity(0)
        self.tx(2, 0, 32)
        e('LSL', GPO, 3, 2)
        self.delay(1)
        self.rise()
        self.bit(0)
        e('GOTO_REG', RA)
        self.label('bad_ack')
        self.store(DIAG, 1)
        e('SUB_IMMS', 3, 1, 2)
        self.go('swd_wait', 1)
        # Defined FAULT has a turnaround. For malformed ACK never drive.
        e('SUB_IMMS', 3, 1, 4)
        self.go('ACK', 2)
        self.turn()
        self.bit(0)
        self.go('ACK')
        self.label('swd_wait')
        self.turn()
        for _ in range(8):
            self.bit(0)
        self.retry('swd')

    def jtag_wire(self, dmi):
        # R2 has the DP request or the op and seven DMI address bits.
        # Shared TDI/TDO cells cost two more slots than single-direction data.
        e = self.emit
        for mode in ('rx', 'tx', 'both'):
            if not dmi and mode == 'both':
                continue
            self.label(mode)
            for symbol in (4, 0, 0):
                self.bit(symbol)
            width = 2 if dmi else 3
            self.imm(1, 0)
            self.imm(4, 2)
            for i in range(width):
                e('ROR_AND', GPO, 4, 2, (i-1) % 32)
                self.delay(1)
                self.rise()
                self.delay(self.phase-3)
                e('AND_IMM', 3, GPI, 8)
                e('LSR_OR', 1, 3, 1, 1)
            e('LSR', 1, 1, 4-width)
            self.store(DIAG, 1)
            if mode == 'rx':
                # DP bit 31 must enter Exit1-DR. Receive it separately.
                self.receive(3, 32 if dmi else 31)
                if not dmi:
                    self.bit(4)
                    self.delay(self.phase-3)
                    e('AND_IMM', 3, GPI, 8)
                    e('LSL_OR', 1, 1, 3, 28)
            elif mode == 'tx':
                self.tx(1, 0, 32 if dmi else 31)
                if not dmi:
                    e('ROR_AND', GPO, 4, 0, 30)
                    e('OR_IMM', GPO, GPO, 4)
                    self.delay(1)
                    self.rise()
            else:
                self.imm(1, 0)
                for i in range(32):
                    e('ROR_AND', GPO, 4, 0, (i-1) % 32)
                    self.delay(1)
                    self.rise()
                    self.delay(self.phase-3)
                    e('AND_IMM', 3, GPI, 8)
                    e('ROR_OR', 1, 3, 1, 1)
                e('ROR', 1, 1, 4)
            if dmi:
                self.imm(4, 2)
                for i in range(7):
                    e('ROR_AND', GPO, 4, 2, i+1)
                    if i == 6:
                        e('OR_IMM', GPO, GPO, 4)
                        self.delay(1)
                    else:
                        self.delay(1)
                    self.rise()
            self.bit(4)
            self.bit(0)
            for _ in range(self.idle):
                self.bit(0)
            self.load(3, DIAG)
            e('SUB_IMMS', 4, 3, 0 if dmi else (4 if self.v2 else 2))
            if dmi:
                self.go('DMI', 2)
                e('GOTO_REG', RA)
            else:
                self.go(mode+'_ok', 1)
                e('SUB_IMMS', 4, 3, 1)
                self.go('ACK', 2)
                self.retry(mode)
                self.label(mode+'_ok')
                e('GOTO_REG', RA)

    def ir(self, ap):
        if self.swd or self.ap == ap:
            return
        self.ap = ap
        for symbol in (4, 4, 0, 0, 2*int(ap), 2, 0, 6, 4, 0):
            self.bit(symbol)

    def arm(self, op):
        self.imm(3, 4)
        self.store(RETRY, 3)
        if self.swd:
            self.imm(2, 0x81 | op << 1 | (op.bit_count() & 1) << 5)
            self.call('swd')
        else:
            self.ir(bool(op & 1))
            self.imm(2, op >> 1)
            self.call('rx' if op & 2 else 'tx')

    def read_ap(self, op):
        self.arm(op)
        self.arm(14)

    def status(self):
        self.arm(6)
        if not self.swd:
            self.arm(14)
        self.check(1, 0xb3, 0, 'sticky')

    def memory(self):
        # An already identified AP. APv2 SELECT1 and TAR high are explicit.
        self.ap = False
        if self.v2:
            self.imm(0, 5)
            self.arm(8)
            self.load(0, SEL1)
            self.arm(4)
        self.load(0, SEL)
        self.arm(8)
        self.status()
        self.read_ap(3)
        self.check(1, 64, 64, 'config')
        self.store(SAVED, 1)
        self.imm(4, MASK ^ (0xf37 if self.v2 else 0x37))
        self.emit('AND', 0, 1, 4)
        self.emit('OR_IMM', 0, 0, 0x12)
        self.imm(3, 1)
        self.store(DIRTY, 3)
        self.arm(1)
        self.read_ap(3)
        self.check(1, 0xf37 if self.v2 else 0x37, 0x12, 'config')
        # A 1..256-word job spans at most two 1 KiB TAR windows.
        # Keep the original descriptor intact even on a partial failure.
        self.load(0, ADDRESS)
        self.store(LOW, 0)
        self.load(3, HI)
        self.store(UPPER, 3)
        self.imm(3, 0)
        self.store(REST, 3)
        self.emit('AND_IMM', 3, 0, 1023)
        self.emit('LSR', 3, 3, 2)
        self.emit('ADD', 4, 6, 3)
        self.emit('SUB_IMMS', 4, 4, 256)
        self.emit('LSR', 0, 4, 31)
        self.emit('SUB_IMMS', 0, 0, 0)
        self.go('window', 2)
        self.store(REST, 4)
        self.emit('SUB', 6, 6, 4)
        self.label('window')
        if self.v2:
            self.load(0, UPPER)
            self.arm(9)
            self.read_ap(11)
            self.load(3, UPPER)
            self.emit('XORS', 3, 1, 3)
            self.go('config', 2)
        self.status()
        self.load(0, LOW)
        self.arm(5)
        self.load(3, KIND)
        self.emit('SUB_IMMS', 3, 3, OPS.index('write'))
        self.go('mem_write', 1)
        self.cpu_cancel()
        self.arm(15)  # posted prime
        self.emit('SUB_IMMS', 6, 6, 1)
        self.go('tail', 1)
        self.label('mem_read')
        self.cpu_cancel()
        self.arm(15)
        self.emit('STR', 5, 1, 0)
        self.advance()
        self.repeat('mem_read')
        self.label('tail')
        self.arm(14)
        self.emit('STR', 5, 1, 0)
        self.advance()
        self.go('checked')
        self.label('mem_write')
        self.ap = True  # control arrives directly from TAR, not from tail
        self.cpu_cancel()
        self.emit('LDR', 0, 5, 0)
        self.arm(13)
        self.advance()
        self.repeat('mem_write')
        self.arm(14)
        self.label('checked')
        self.status()
        self.load(6, REST)
        self.emit('SUB_IMMS', 3, 6, 0)
        self.go('close', 1)
        self.cpu_cancel()
        self.imm(3, 0)
        self.store(REST, 3)
        self.load(0, LOW)
        self.emit('LSR', 0, 0, 10)
        self.emit('ADD_IMM', 0, 0, 1)
        self.emit('LSL', 0, 0, 10)
        self.store(LOW, 0)
        if self.v2:
            self.emit('SUB_IMMS', 3, 0, 0)
            self.go('window', 2)
            self.load(3, UPPER)
            self.emit('ADD_IMM', 3, 3, 1)
            self.store(UPPER, 3)
        self.go('window')
        self.label('close')
        if self.v2:
            self.imm(0, 0)
            self.arm(9)
        self.load(0, SAVED)
        self.arm(1)
        self.arm(14)
        self.status()
        self.go('ok')

    def scan(self, addr, op=1, rx=False):
        self.imm(2, addr << 2 | op)
        self.call('both' if op == 2 and rx else 'tx' if op == 2 else 'rx')

    def dmi_read(self, addr):
        self.scan(addr)
        self.scan(0, 0)

    def dmi_write(self, addr, val):
        self.imm(0, val)
        self.scan(addr, 2)

    def direct_dmi(self):
        # Natural {addr, value, op} records, replace value only after
        # receiving its response. Last record is drained by a real NOP.
        self.label('dmi')
        self.imm(3, 0)
        self.store(NEXT, 3)
        self.label('request')
        self.cpu_cancel()
        self.emit('LDR', 2, 5, 0)
        self.emit('LDR', 0, 5, 1)
        self.emit('LDR', 3, 5, 2)
        self.emit('LSR', 4, 2, 7)
        self.emit('SUB_IMMS', 4, 4, 0)
        self.go('config', 2)
        self.emit('SUB_IMMS', 4, 3, 1)
        self.go('valid_op', 1)
        self.emit('SUB_IMMS', 4, 3, 2)
        self.go('config', 2)
        self.label('valid_op')
        self.emit('LSL_OR', 2, 3, 2, 2)
        self.emit('SUB_IMMS', 4, 3, 1)
        self.go('rd', 1)
        self.load(3, NEXT)
        self.emit('SUB_IMMS', 4, 3, 0)
        self.go('wr_only', 1)
        self.emit('LDR', 4, 3, 2)
        self.emit('SUB_IMMS', 4, 4, 2)
        self.go('wr_only', 1)
        self.call('both')
        self.go('reply')
        self.label('wr_only')
        self.call('tx')
        self.go('reply')
        self.label('rd')
        self.call('rx')
        self.label('reply')
        self.load(3, NEXT)
        self.emit('SUB_IMMS', 4, 3, 0)
        self.go('first', 1)
        self.emit('LDR', 4, 3, 2)
        self.emit('SUB_IMMS', 4, 4, 2)
        self.go('save_read', 2)
        self.imm(1, 0)  # a successful DMI write returns unspecified data
        self.label('save_read')
        self.emit('STR', 3, 1, 1)
        self.label('first')
        self.store(NEXT, 5)
        self.advance(12)
        self.repeat('request')
        self.scan(0, 0)
        self.load(3, NEXT)
        self.emit('LDR', 4, 3, 2)
        self.emit('SUB_IMMS', 4, 4, 2)
        self.go('save_last', 2)
        self.imm(1, 0)
        self.label('save_last')
        self.emit('STR', 3, 1, 1)
        self.go('ok')

    def poll(self, label, abstract=False, pending=False):
        # Do not poll a side-effect register. A first ABSTRACTCS request
        # may already be in flight after draining the final DATA word.
        self.imm(3, 16)
        self.store(POLLS, 3)
        if pending:
            self.go(label+'_drain')
        self.label(label)
        self.scan(ACS if abstract else SBCS)
        if pending:
            self.label(label+'_drain')
        self.scan(0, 0)
        self.store(DIAG, 1)
        self.imm(4, 4096 if abstract else SBBUSY)
        self.emit('ANDS', 3, 1, 4)
        self.go(label+'_end', 1)
        self.cpu_cancel()
        self.load(3, POLLS)
        self.emit('SUB_IMMS', 3, 3, 1)
        self.store(POLLS, 3)
        self.go(label, 2)
        self.go('timeout')
        self.label(label+'_end')
        self.imm(4, 0x700 if abstract else SBERR)
        self.emit('ANDS', 3, 1, 4)
        self.go('cmderr' if abstract else 'SBA', 2)

    def set_sb(self, config):
        self.dmi_write(SBCS, config)
        self.dmi_read(SBCS)
        self.check(1, SBMASK | SBBUSY | SBERR, config, 'SBA')

    def sba(self, write):
        prefix = 'sba_w' if write else 'sba_r'
        self.label(prefix)
        self.poll(prefix+'_initial')
        self.check(1, 0x004 | 0xfe0, 0x004 | 32 << 5, 'config')
        self.imm(3, 1)
        self.store(DIRTY, 3)
        self.set_sb(BASIC | INC | (0 if write else ROA | ROD))
        self.cpu_cancel()
        self.load(0, ADDRESS)
        self.scan(ADDR, 2)
        if write:
            self.label('sb_write')
            self.cpu_cancel()
            self.emit('LDR', 0, 5, 0)
            self.scan(DATA, 2)
            if self.strict:
                self.poll('sb_written')
            self.advance()
            self.repeat('sb_write')
            self.poll('sb_complete')
            self.set_sb(BASIC)
        else:
            self.poll('sb_prime')
            self.emit('SUB_IMMS', 6, 6, 1)
            self.go('sb_tail', 1)
            if self.strict:
                self.label('sb_read')
                self.cpu_cancel()
                self.dmi_read(DATA)
                self.emit('STR', 5, 1, 0)
                self.advance()
                self.poll('sb_ready')
                self.repeat('sb_read')
            else:
                self.cpu_cancel()
                self.scan(DATA)
                self.emit('SUB_IMMS', 6, 6, 1)
                self.go('sb_last', 1)
                self.label('sb_read')
                self.cpu_cancel()
                self.scan(DATA)
                self.emit('STR', 5, 1, 0)
                self.advance()
                self.repeat('sb_read')
                self.label('sb_last')
                self.scan(0, 0)
                self.emit('STR', 5, 1, 0)
                self.advance()
                self.poll('sb_ready')
            self.label('sb_tail')
            self.set_sb(BASIC)
            self.dmi_read(DATA)
            self.emit('STR', 5, 1, 0)
            self.poll('sb_final')
        self.go('ok')

    def auto(self, mask):
        self.dmi_write(AUTO, mask)
        self.dmi_read(AUTO)
        self.check(1, MASK, mask, 'config')

    def abstract(self, reg, write, label):
        self.dmi_write(COMMAND, (0x230000 if write else 0x220000) | reg)
        self.poll(label, True)
        if not write:
            self.dmi_read(4)

    def install(self, p, group, write):
        # Concrete halted RV32 profile: DATA0..3 mapped at 0x380,
        # ten readable Program Buffer words, s0 cursor and s1 scratch.
        self.dmi_read(0x11)
        self.check(1, 0xc0280, 0x280, 'config')
        self.dmi_read(0x12)
        self.check(1, 0x1ffff, 0x14380, 'config')
        self.dmi_read(ACS)
        self.check(1, 0x1f00170f, 0x0a000004, 'config')
        code = []
        for i in range(group):
            # lw s1, offset(base) then sw s1, offset(base)
            ram, window = (8, 4*i), (0, 0x380+4*i)
            (src, a), (dst, b) = (window, ram) if write else (ram, window)
            code.append((a << 20) | (src << 15) | 0x2483)
            code.append((b >> 5 << 25) | (9 << 20) | (dst << 15) | ((b & 31) << 7) | 0x2023)
        code += [(4*group << 20) | 0x40413, 0x00100073]  # addi s0,s0,n; ebreak
        # These registers have no read side effects with AUTOEXEC disabled.
        # Pipeline one request ahead and drain exactly once per sequence.
        saved = [*range(4, 8), *range(0x20, 0x20+len(code))]
        self.scan(saved[0])
        for i, reg in enumerate(saved[1:]):
            self.scan(reg)
            self.store(80+i, 1)
        self.scan(0, 0)
        self.store(79+len(saved), 1)
        for i, reg in enumerate((0x1008, 0x1009, 0x7b1)):
            self.abstract(reg, False, p+'save'+str(i))
            self.store(94+i, 1)
        for i, word in enumerate(code):
            self.dmi_write(0x20+i, word)
        self.scan(0x20)
        for i, word in enumerate(code):
            if i+1 < len(code):
                self.scan(0x21+i)
            else:
                self.scan(0, 0)
            self.check(1, MASK, word, 'config')
        self.load(0, ADDRESS)
        self.scan(4, 2)
        self.abstract(0x1008, True, p+'addr')

    def restore(self, p, group):
        self.abstract(0x1008, False, p+'cursor')
        self.load(3, COUNT)
        self.emit('LSL', 3, 3, 2 if group == 1 else 4)
        self.load(4, ADDRESS)
        self.emit('ADD', 3, 3, 4)
        self.emit('XORS', 3, 3, 1)
        self.go('config', 2)
        for i, reg in enumerate((0x1008, 0x1009, 0x7b1)):
            self.load(0, 94+i)
            self.scan(4, 2)
            self.abstract(reg, True, p+'restore'+str(i))
        for i in range(2*group+2):
            self.load(0, 84+i)
            self.scan(0x20+i, 2)
        for i in range(4):
            self.load(0, 80+i)
            self.scan(4+i, 2)
        self.scan(0, 0)

    def progbuf(self, group, write):
        # No trigger on the final read.
        p = f'pb{group}_' + ('w' if write else 'r')
        self.label(p)
        self.poll(p+'init', True)
        self.dmi_read(AUTO)
        self.check(1, MASK, 0, 'config')
        self.imm(3, 1)
        self.store(DIRTY, 3)

        self.cpu_cancel()
        self.install(p, group, write)
        self.label(p+'begin')

        def transfer(last=False):
            for i in range(group):
                if write:
                    self.emit('LDR', 0, 5, i)
                self.scan(4+i, 2 if write else 1)
                if not write and i:
                    self.emit('STR', 5, 1, i-1)
            if not write:
                self.scan(0 if last else ACS, 0 if last else 1)
                self.emit('STR', 5, 1, group-1)
            self.advance(group*4)

        if write:
            transfer()
        self.cpu_cancel()
        self.dmi_write(COMMAND, 0x240000)  # RV32 postexec, no GPR transfer
        self.poll(p+'prime', True)
        self.emit('SUB_IMMS', 6, 6, 1)
        self.go(p+'tail', 1)
        self.auto(1 << (group-1))
        self.label(p+'loop')
        self.cpu_cancel()
        transfer()
        if write:
            self.scan(ACS)
        self.poll(p+'check', True, True)
        self.repeat(p+'loop')
        self.auto(0)
        self.label(p+'tail')
        if not write:
            transfer(True)
        self.label(p+'end')
        self.restore(p, group)
        self.go('ok')

    def build(self, link, phase=3, strict=False, idle=15):
        assert link in ('swd', 'jtag', 'swd2', 'jtag2', 'rv')
        assert phase in (3, 5) and 0 <= idle <= 30
        self.link, self.phase, self.strict = link, phase, strict
        self.swd, self.v2 = link.startswith('swd'), link.endswith('2')
        self.idle = idle if link == 'rv' else 0
        self.delay(2)
        self.emit('PER_READ', 7, 0x1d040)
        self.load(12, STACK)
        self.label('wait_job')
        self.load(3, DOOR)
        self.emit('SUB_IMMS', 3, 3, 1)
        self.go('wait_job', 2)
        self.load(5, PTR)
        self.load(6, COUNT)
        self.load(2, KIND)
        self.cpu_cancel()
        self.emit('SUB_IMMS', 3, 6, 0)
        self.go('config', 1)
        if link != 'rv':
            self.memory()
            if self.swd:
                self.swd_wire()
            else:
                self.jtag_wire(False)
        else:
            for i, name in enumerate(OPS[2:], 2):
                self.emit('SUB_IMMS', 3, 2, i)
                self.go(name, 1)
            self.go('config')
            self.direct_dmi()
            for write in (False, True):
                self.sba(write)
                for width in (1, 4):
                    self.progbuf(width, write)
            self.jtag_wire(True)
        self.label('ok')
        self.cpu_cancel()
        self.imm(0, OK)
        self.store(DIRTY, 0)
        self.go('publish')
        for code, name in enumerate(ERRORS[1:], 1):
            self.label(name)
            if name == 'cmderr' and link == 'rv':
                # Only reached after observing ABSTRACTCS.busy == 0.
                self.load(3, DIAG)
                self.store(97, 3)
                self.auto(0)
                self.load(3, 97)
                self.store(DIAG, 3)
            self.imm(0, code)
            self.go('publish')
        self.label('publish')
        self.emit('AND_IMM', GPO, GPO, 6)
        self.store(RESULT, 0)
        self.store(REMAIN, 6)
        # Serialize status with a dependent read before notifying the host.
        self.load(3, RESULT)
        self.emit('ADD_IMM', 3, 3, 2)
        self.store(DOOR, 3)
        self.go('wait_job')
        return self.resolve()

    def verify(self, bunny):
        # Generate a second assembly using bunny_build macros and label resolution.
        with TemporaryDirectory() as tmp:
            src = Path(tmp)/'verify.c'
            binary = Path(tmp)/'verify'
            body = '\n'.join(self.source)
            src.write_text('#include "bunny_build.h"\nvoid program(void){\n' + body +
                           '\n}\nint main(int argc,char**argv){static uint32_t buf[8192];'
                           'uint32_t n=bunny_build__relocate(buf,8192,0x04000000,program);'
                           'FILE *f=fopen(argv[1],"wb");fwrite(buf,4,n,f);return fclose(f);}\n')
            # The reference tool sets a 64-label limit. Increase only the host
            # assembler table in a private copy.
            import shutil
            inc = Path(tmp)/'include'
            shutil.copytree(bunny/'include', inc)
            cfg = inc/'bunny_build__config.h'
            import re
            cfg.write_text(re.sub(r'(BUNNY_BUILD_MAX_LABELS\s+)64', r'\g<1>256', cfg.read_text()))
            run(['cc', '-I', inc, src, *sorted((bunny/'src').glob('bunny_build*.c')), '-o', binary], check=True)
            ref = Path(tmp)/'ref.bin'
            run([binary, ref], check=True, capture_output=True)
            assert ref.read_bytes() == pack(f'<{len(self.words)}I', *self.words), self.link
