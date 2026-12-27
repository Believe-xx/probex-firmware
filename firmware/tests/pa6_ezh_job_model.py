# SPDX-License-Identifier: BSD-3-Clause
"""Pin-level simulated targets and EZH-B word decoder. No CPU callbacks during a job."""
from collections import Counter
from dataclasses import dataclass, field
import pa6_ezh_jobs as j

MASK = 0xffffffff


@dataclass
class Fault:
    replies: dict = field(default_factory=dict)
    bad_parity: int = -1
    sticky: bool = False
    busy: int = 0
    command_error: int = 0
    sb_error: bool = False
    reject_config: bool = False
    cancel_at: int = -1
    return_ticks: int = 2


class Target:
    """Small independent DP/AP and Debug Module. All requests come from pins."""
    def __init__(self, link, data, address, fault, pb=0):
        self.rv = link == 'rv'
        self.swd = link.startswith('swd')
        self.v2 = link.endswith('2')
        self.fault = fault
        self.mem = {address+4*i: v for i, v in enumerate(data)}
        self.reads, self.writes, self.requests = [], [], []
        self.ir = 17 if self.rv else 10
        self.select = self.upper = self.tar = self.hi = self.posted = 0
        self.csw = 0xc2000042
        self.reg = {i: (0x13824*i ^ 0xa537af09) for i in range(128)}
        self.reg.update({0x18: 0, 0x16: 0, 0x38: 0, 0x39: 0})
        self.reg.update({0x11:0x382, 0x12:0x14380})
        self.gpr = {0x1008:0x123, 0x1009:0x456, 0x7b1:0xabc}
        self.saved = (self.gpr.copy(), self.reg.copy())
        self.busy = self.triggers = self.attempts = self.pending = 0
        self.pb = pb
        self.state = 'idle'
        self.index = self.value = 0
        self.reply = 0
        self.stopped = False

    def read(self, a):
        self.reads.append(a)
        return self.mem[a]

    def write(self, a, v):
        assert a in self.mem, hex(a)
        self.mem[a] = v
        self.writes.append((a, v))

    def arm(self, op, data):
        ap, rd = op & 1, op & 2
        self.requests.append((op, data))
        if not ap:
            if op == 8:
                self.select = data
            elif op == 4:
                assert self.v2 and self.select & 15 == 5
                self.upper = data
            elif op == 14:
                return self.posted
            elif op == 6:
                return 0x20 if self.fault.sticky and (self.reads or self.writes) else 0
            else:
                raise AssertionError(op)
            return 0
        if self.v2:
            assert (self.upper, self.select) == (0x1234, 0x98765d00)
        else:
            assert self.select == 0
        result = 0
        if op == 3:
            result = self.csw
        elif op == 1:
            if not self.fault.reject_config:
                self.csw = data
        elif op == 5:
            self.tar = data
        elif op == 9:
            self.hi = data
        elif op == 11:
            result = self.hi
        elif op in (13, 15):
            assert self.csw == 0xc2000052
            a = self.hi << 32 | self.tar
            if rd:
                result = self.read(a)
            else:
                self.write(a, data)
            self.tar = self.tar & ~1023 | ((self.tar+4) & 1023)
        else:
            raise AssertionError(op)
        if rd and self.swd:
            result, self.posted = self.posted, result
        return result

    def sb(self, write):
        assert not self.busy
        a = self.reg[0x39]
        if write:
            self.write(a, self.reg[0x3c])
        else:
            self.reg[0x3c] = self.read(a)
        if self.reg[0x38] & 0x10000:
            self.reg[0x39] += 4
        self.triggers += 1
        self.busy = self.fault.busy

    def execute(self):
        # Independent subset of RV32I. Only the fixture's DM window and
        # the test vector are mapped. No execution outside the ten slots.
        assert self.pb in (1, 4) and not self.busy
        cmd = self.reg[0x17]
        if cmd & 0x20000:
            assert cmd >> 20 == 2 and cmd & 0xffff in self.gpr
            if cmd & 0x10000:
                self.gpr[cmd & 0xffff] = self.reg[4]
            else:
                self.reg[4] = self.gpr[cmd & 0xffff]
            return
        assert cmd == 0x240000
        for slot in range(10):
            ins = self.reg[0x20+slot]
            if ins == 0x00100073:
                break
            dst, base, src = ins >> 7 & 31, ins >> 15 & 31, ins >> 20 & 31
            reg = 0x1000+dst
            x = self.gpr[0x1000+base] if base else 0
            addr = x+(ins >> 20)
            if ins & 0x707f == 0x2003:
                self.gpr[reg] = self.reg[4+(addr-0x380)//4] if 0x380 <= addr < 0x390 else self.read(addr)
            elif ins & 0x707f == 0x2023:
                addr = x+((ins >> 25 << 5) | dst)
                v = self.gpr[0x1000+src]
                if 0x380 <= addr < 0x390:
                    self.reg[4+(addr-0x380)//4] = v
                else:
                    self.write(addr, v)
            else:
                assert ins & 0x707f == 0x13
                self.gpr[reg] = addr
        else:
            raise AssertionError('no ebreak')
        self.gpr[0x7b1] = 0xdead0000
        self.triggers += 1
        self.busy = self.fault.busy

    def dmi(self, reg, op, data):
        self.requests.append((reg, op, data))
        if not op:
            return 0
        assert op in (1, 2)
        wr = op == 2
        value = self.reg[reg]
        if reg == 0x38:
            if wr:
                assert not self.busy
                self.reg[reg] = data if not self.fault.reject_config else 0
            else:
                value |= 32 << 5 | 4 | (1 << 29)
                if self.busy:
                    self.busy -= 1
                    value |= 1 << 21
                if self.fault.sb_error and self.triggers:
                    self.reg[reg] |= 2 << 12
                    value |= 2 << 12
        elif reg == 0x16:
            assert not wr
            value = 0x0a000004
            if self.busy:
                value |= 4096
                self.busy -= 1
            elif self.fault.command_error and self.triggers >= self.fault.command_error:
                value |= 0x300
        else:
            if reg in (0x39, 0x3c) and self.busy:
                self.reg[0x38] |= 1 << 22
                return 0
            if reg in (0x39, 0x3c) and self.reg[0x38] & 0x407000:
                return 0
            if wr:
                self.reg[reg] = data
            if reg == 0x39 and wr and self.reg[0x38] & 1 << 20:
                self.sb(False)
            if reg == 0x3c and (wr or self.reg[0x38] & 1 << 15):
                self.sb(wr)
            if reg == 0x17 and wr or 4 <= reg < 8 and self.reg[0x18] & (1 << (reg-4)):
                self.execute()
        return 0x13579bdf if wr else value

    def respond(self):
        self.attempts += 1
        ok = 0 if self.rv else 1 if self.swd else 4 if self.v2 else 2
        self.reply = self.fault.replies.get(self.attempts, ok)
        return ok

    def tap(self, tms, tdi):
        states = {'idle': ('idle', 'select'), 'select': ('capture', 'ir_select'),
                  'ir_select': ('ir_capture', None), 'capture': ('dr', None),
                  'ir_capture': ('ir', None), 'exit': (None, 'update'),
                  'update': ('idle', None)}
        old = self.state
        if old not in ('dr', 'ir'):
            self.state = states[old][tms]
            assert self.state
            if self.state in ('dr', 'ir'):
                self.value = self.index = 0
                if self.state == 'dr':
                    self.good = self.respond()
                    self.out = (self.pending << (2 if self.rv else 3)) | self.reply
                else:
                    self.out = 1
            if self.state == 'update':
                if self.instruction:
                    assert self.value in (10, 11)
                    self.ir = self.value
                elif self.reply == self.good:
                    if self.rv:
                        self.pending = self.dmi(self.value >> 34, self.value & 3, self.value >> 2 & MASK)
                    else:
                        self.pending = self.arm((self.value & 7) << 1 | (self.ir & 1), self.value >> 3)
                elif self.rv or self.reply != 1:
                    self.stopped = True
            return 0
        self.instruction = old == 'ir'
        length = 4 if self.instruction else 41 if self.rv else 35
        bit = self.out >> self.index & 1
        self.value |= tdi << self.index
        self.index += 1
        assert tms == (self.index == length)
        if tms:
            self.state = 'exit'
        return bit

    def swdio(self, drive, bit):
        if self.state == 'idle':
            assert drive
            if bit:
                self.state, self.index, self.value = 'header', 1, 1
        elif self.state == 'header':
            assert drive
            self.value |= bit << self.index
            self.index += 1
            if self.index == 8:
                assert self.value & 0xc1 == 0x81 and self.value.bit_count() % 2 == 0
                self.op = self.value >> 1 & 15
                self.respond()
                self.state, self.index = 'ack', -1
        elif self.state == 'ack':
            assert not drive
            out = 0 if self.index < 0 else self.reply >> self.index & 1
            self.index += 1
            if self.index == 3:
                if self.reply == 1 and self.op & 2:
                    data = self.arm(self.op, 0)
                    parity = data.bit_count() & 1 ^ (self.attempts == self.fault.bad_parity)
                    self.value = data | parity << 32
                    self.state, self.index = 'rx', 0
                else:
                    self.state = 'turn'
            return out
        elif self.state == 'rx':
            assert not drive
            out = self.value >> self.index & 1
            self.index += 1
            if self.index == 33:
                self.state = 'turn'
            return out
        elif self.state == 'turn':
            assert not drive
            self.state = 'tx' if self.reply == 1 and not self.op & 2 else 'idle'
            self.value = self.index = 0
        else:
            assert drive and self.state == 'tx'
            self.value |= bit << self.index
            self.index += 1
            if self.index == 33:
                assert self.value.bit_count() % 2 == 0
                self.arm(self.op, self.value & MASK)
                self.state = 'idle'
        return 0


class Machine:
    def __init__(self, image, target, ram, latency=2, lag=2):
        self.im, self.t, self.mem = image, target, ram
        self.r = [0] * 16
        self.r[9] = 5 if target.swd else 7  # link is acquired before the first job
        self.dir = True
        self.tick, self.pc, self.z = 0, 0, False
        self.launch = self.changed = -100
        self.rises, self.ages = [], Counter()
        self.events = {}
        self.labels = {pc:label for label,pc in image.labels.items()
                       if label.endswith(('begin','end'))}
        self.latency, self.lag = latency, lag
        self.sample = self.previous = self.stalls = 0

    def pins(self, prev, d):
        out, drive = self.r[8:10]
        assert drive in ((1, 5) if self.t.swd else (7,))
        if d == 9:
            if drive & 4:
                assert self.dir and self.tick-self.changed >= 15
            return
        if not out & 1 and prev & 1:
            self.launch = self.tick
        if not prev & 1 and out & 1:
            if self.t.stopped:
                assert self.t.state in ('update', 'idle') and not out & 4
            if self.rises:
                assert self.tick-self.rises[-1] >= 3
            self.rises.append(self.tick)
            assert self.dir == bool(drive & 4) and self.tick >= self.changed
            self.previous = self.sample
            self.sample = (self.t.swdio(self.dir, out >> 2 & 1) if self.t.swd else
                           self.t.tap(out >> 2 & 1, out >> 1 & 1))
            if self.t.attempts == self.t.fault.cancel_at:
                self.mem[j.BOX+4*j.CANCEL] = 1

    def run(self, budget=3000000):
        r, ram, words = self.r, self.mem, self.im.words
        while self.tick < budget:
            assert 0 <= self.pc < len(words)
            if self.pc in self.labels:
                self.events[self.labels[self.pc]] = self.tick
            w = words[self.pc]
            self.pc += 1
            r[13] = j.CODE + 4*(self.pc+1)
            self.tick += 1
            op, cond = w & 31, w >> 5 & 15
            d, a, b = w >> 10 & 15, w >> 14 & 15, w >> 20 & 15
            if op == 18:
                assert w == 18
                continue
            assert cond in (0, 1, 2)
            if cond and self.z != (cond == 1):
                continue
            if op == 21:
                addr = (w >> 9 & 0x1ffffc) if w & 512 else r[a]-j.CODE
                assert addr & 3 == 0
                self.pc = addr//4
                self.tick += 2
                continue
            if op in (1, 2):
                ptr = r[a] + 4*(w >> 24)
                assert ptr in ram and ptr % 4 == 0, hex(ptr)
                self.stalls += self.latency-1
                self.tick += self.latency-1
                if op == 1:
                    r[d] = ram[ptr]
                else:
                    assert not j.BOX+4*32 <= ptr < j.BOX+4*80
                    ram[ptr] = r[b]
                    if ptr == j.BOX:
                        assert r[b] == ram[j.BOX+4*j.RESULT]+2 and not r[8] & 1
                        return r[b]-2
                continue
            if op == 4:
                assert w >> 12 & 0xffffc == 0x1d040
                r[d] = j.BOX
                self.tick += self.latency-1
                continue
            if op == 5:
                addr = (w >> 12 & 0xff000) | (w >> 8 & 0xffc)
                assert addr in (j.SET, j.CLR) and r[b] == 1 << 28 and r[9] == 1
                self.dir = addr == j.SET
                self.changed = self.tick+self.lag
                continue
            x = r[a]
            if a == 14:
                age = self.tick-self.launch
                assert r[8] & 1 and age >= self.im.phase
                self.ages[age] += 1
                sample = self.previous if age < self.t.fault.return_ticks else self.sample
                x = ((sample << (2 if self.t.swd else 3)) | 0xb9a32000 | (r[8] & r[9]))
            y = w >> 20 if w & 0x40000 else r[b]
            if op == 0:
                result = w >> 20 if w & 0x40000 else x
            elif op == 16:
                s, n, f = w >> 18 & 3, w >> 24 & 31, w >> 29
                assert s in (0, 2, 3) and f <= 3
                v = r[b] << n if s == 0 else r[b] >> n
                if s == 3:
                    v |= r[b] << (32-n)
                result = (v, v & x, v | x, v ^ x)[f]
            else:
                result = {6:x+y, 8:x-y, 12:x|y, 13:x&y, 14:x^y}[op]
            prev = r[8]
            r[d] = result & MASK
            if w & 512:
                self.z = r[d] == 0
            if d in (8, 9):
                self.pins(prev, d)
        raise AssertionError('EZH instruction deadline')
