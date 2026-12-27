# SPDX-License-Identifier: BSD-3-Clause
"""Autonomous EZH job simulation. No device APIs or board connections."""
from functools import lru_cache
from random import Random
from itertools import product
from pathlib import Path
import pa6_ezh_jobs as j
from pa6_ezh_job_model import Machine, Target, Fault


@lru_cache(None)
def program(link, phase, strict, idle):
    return j.Image().build(link, phase, strict, idle)


def case(link, name, n, fault=None, phase=3, strict=False, latency=2, lag=2,
         seed=314, idle=15, expected=0, addr=None, client=None):
    fault = fault or Fault()
    image = program(link, phase, strict, idle)
    sequence = name
    if name in ('dmi_r', 'dmi_w'):
        name = 'dmi'
    group = int(name[2]) if name.startswith('pb') else 0
    write = name.endswith('_w') or name == 'write'
    rng = Random(seed)
    data = [rng.getrandbits(32) for _ in range(n)]
    address = addr if addr is not None else (0x120000000 if link.endswith('2') else 0x20000000)
    t = Target(link, [0]*n if write else data, address, fault, group)
    req = [j.OPS.index(name), j.BUF, n//(group or 1), address & j.MASK,
           0x98765d00 if image.v2 else 0, 0x1234 if image.v2 else 0, address >> 32]
    ram = {j.BOX+4*i:v for i, v in enumerate([1]+req+[0]*10)}
    ram.update({j.BOX+4*i:0 for i in (*range(18,21), *range(80,98))})
    ram[j.BOX+4*j.STACK] = 0x20017ff0
    for val, index in image.constants.items():
        ram[j.BOX+index*4] = val
    contents = data if write else [0xdeadbeef]*n
    if name == 'dmi':
        shadow = t.reg.copy()
        contents, results = [], []
        for k, v in enumerate(data):
            reg = 0x60+(k//2 % 16)
            op = 2 if (k % 2 == 0 and n > 1) else 1
            if sequence != 'dmi':
                op = 1 if sequence == 'dmi_r' else 2
            contents += [reg, v if op == 2 else 0, op]
            results.append(shadow[reg] if op == 1 else 0)
            if op == 2:
                shadow[reg] = v
    ram.update({j.BUF+4*i:v for i, v in enumerate(contents)})
    if client:
        client.submit(req, ram, contents, link)
    m = Machine(image, t, ram, latency, lag)
    code = m.run()
    if client:
        m.host = client.collect(ram, code)
    assert code == expected, (name, code, ram[j.BOX+4*j.DIAG], t.requests[-6:])
    if code == 0:
        assert t.state == 'idle' and m.r[9] == (5 if image.swd else 7)
        assert ram[j.BOX+4*j.DIRTY] == ram[j.BOX+4*j.REMAIN] == 0
        if name == 'dmi':
            assert [ram[j.BUF+i*12+4] for i in range(n)] == results
            assert t.reg == shadow and len(t.requests) == n+1 and t.requests[-1][1] == 0
        else:
            addrs = [address+4*i for i in range(n)]
            if write:
                assert t.writes == list(zip(addrs,data)) and not t.reads
            else:
                got = [ram[j.BUF+i*4] for i in range(n)]
                assert got == data and t.reads == addrs and not t.writes, (got[:3],data[:3])
            assert t.reg[0x18] == 0 and t.csw == 0xc2000042 and not t.hi
            if group:
                assert t.triggers == n//group
                assert t.gpr == t.saved[0]
                for reg in [*range(4,8),*range(0x20,0x2a)]:
                    assert t.reg[reg] == t.saved[1][reg]
            if name.startswith('sba'):
                assert t.triggers == n and t.reg[0x38] == j.BASIC
    else:
        assert len(set(a for a,_ in t.writes)) == len(t.writes)
    return m


def checks(c):
    c.boundaries()
    tests = 0

    def check(*args, **kwargs):
        nonlocal tests
        tests += 1
        return case(*args, client=c, **kwargs)

    for link in ('swd', 'jtag', 'swd2', 'jtag2', 'rv'):
        for op in (j.OPS[2:] if link == 'rv' else j.OPS[:2]):
            sizes = [4, 8, 12, 16] if op.startswith('pb4') else [1, 2, 3, 16]
            for phase, n in product((3, 5), sizes):
                m = check(link, op, n, phase=phase, seed=n)
                assert set(m.ages) == {phase}
                slow = check(link, op, n, phase=phase, seed=n+1, latency=6, lag=4)
                assert m.im is slow.im and m.rises != slow.rises
                assert len(m.rises) == len(slow.rises) and slow.tick > m.tick
            # Cut off new requests at every possible frame of a small job.
            good = check(link, op, 8)
            if link == 'rv':
                for i in range(1,good.t.attempts+1):
                    fail = check(link, op, 8, Fault(replies={i:3 if i%2 else 2}), expected=j.DMI)
                    assert fail.t.attempts == i and fail.t.requests == good.t.requests[:i-1]
                assert check(link, op, 8, Fault(replies={1:1}), expected=j.DMI).t.attempts == 1
                if op != 'dmi':
                    strict = op.startswith('sba')
                    delayed = check(link, op, 8, Fault(busy=2), strict=strict)
                    assert delayed.tick > good.tick
                    check(link, op, 8, Fault(busy=18), strict=strict, expected=j.TIMEOUT)
                    if strict:
                        check(link, op, 8, Fault(sb_error=True), expected=j.SBA)
                        check(link, op, 8, Fault(reject_config=True), expected=j.SBA)
                        fail = check(link, op, 8, Fault(busy=2), expected=j.SBA)
                        assert fail.t.triggers < 8
                    else:
                        fail = check(link, op, 8, Fault(command_error=1), expected=j.CMDERR)
                        assert fail.t.triggers == 1
                        fail = check(link, op, 8, Fault(command_error=2), expected=j.CMDERR)
                        assert fail.t.triggers == 2 and fail.t.reg[0x18] == 0
                stop = check(link, op, 8, Fault(cancel_at=1), expected=j.ABORT)
                assert stop.t.triggers <= 1
                continue
            for offset in (4, 0x3f8, 0x3fc):
                check(link, op, 256, addr=0x20000000+offset)
            if link.endswith('2'):
                check(link, op, 16, addr=0xfffffffc)
                check(link, op, 16, addr=0x2fffffff8)
            wait = 2 if good.im.swd else 1
            for i in range(1,good.t.attempts+1):
                # Never inject WAIT on a SWD CTRL/STAT read.
                if not good.im.swd or good.t.requests[i-1][0] != 6:
                    retry = check(link, op, 8, Fault(replies={i:wait}))
                    assert retry.t.requests == good.t.requests
                err = 4 if good.im.swd else 2 if good.im.v2 else 7
                fail = check(link, op, 8, Fault(replies={i:err}), expected=j.ACK)
                assert fail.t.attempts == i and fail.t.requests == good.t.requests[:i-1]
                if good.im.swd and good.t.requests[i-1][0] & 2:
                    fail = check(link, op, 8, Fault(bad_parity=i), expected=j.PARITY)
                    assert fail.t.attempts == i
            check(link, op, 8, Fault(replies=dict.fromkeys(range(1,5), wait)), expected=j.WAIT)
            check(link, op, 8, Fault(sticky=True), expected=j.STICKY)
            check(link, op, 8, Fault(reject_config=True), expected=j.CONFIG)
            check(link, op, 8, Fault(cancel_at=1), expected=j.ABORT)
            if good.im.swd:
                for v in (0,3,5,6,7):
                    fail = check(link, op, 8, Fault(replies={1:v}), expected=j.ACK)
                    assert not fail.dir and fail.r[9] == 1 and not fail.t.writes
    # A late link can silently corrupt DMI data with op still equal to zero.
    # This fixture deliberately exceeds the window. Phase 5 recovers the
    # same payload with the same target delay, at a lower effective rate.
    m = check('rv', 'dmi', 1, Fault(return_ticks=4), phase=5)
    bad = check('rv', 'dmi', 1)
    bad.mem[j.BOX] = 1
    bad.mem[j.BUF+4] = 0
    bad.t.fault.return_ticks = 4
    assert bad.run() == j.OK and bad.mem[j.BUF+4] != m.mem[j.BUF+4]
    # Reuse the same running image, GPRs, peripheral, and target. Only
    # the descriptor and data slots change. No new instruction image.
    for link in ('swd','jtag','swd2','jtag2','rv'):
        w, r = ('sba_w','sba_r') if link == 'rv' else ('write','read')
        m = check(link, w, 16)
        expected = [m.mem[j.BUF+i*4] for i in range(16)]
        for i in range(16):
            m.mem[j.BUF+i*4] = 0
        m.mem[j.BOX+4*j.KIND] = j.OPS.index(r)
        m.mem[j.BOX] = 1
        assert m.run() == j.OK and [m.mem[j.BUF+i*4] for i in range(16)] == expected
    print('PASS  resident write/read, late TDO silent corruption and slower-phase recovery')
    print('PASS', tests, 'jobs, two input phases, memory stalls, injected failures, no write replay')


def performance(c, output, bunny):
    import csv
    import struct
    output.mkdir(exist_ok=True, parents=True)
    rows, programs = [], {}
    for link in ('swd', 'jtag', 'swd2', 'jtag2', 'rv'):
        operations = (*j.OPS[2:], 'dmi_r', 'dmi_w') if link == 'rv' else j.OPS[:2]
        for name in operations:
            for phase, strict, latency in ((3,False,2), (5,False,2), (3,False,6), (3,True,2)):
                if strict and not name.startswith('sba'):
                    continue
                key = f'{link}-p{phase}' + ('-checked' if strict else '')
                for n in (1,4,8,12,16,20,24,28,32,64,128,256):
                    if n < 4 and name.startswith('pb4'):
                        continue
                    m = case(link, name, n, seed=0x550000+n, phase=phase, strict=strict,
                             latency=latency, client=c)
                    a = m.im
                    assert len(a.constants) <= 48
                    if key not in programs:
                        if bunny:
                            a.verify(bunny)
                        programs[key] = a
                        (output/(key+'.bin')).write_bytes(struct.pack(f'<{len(a.words)}I', *a.words))
                        table = [0]*48
                        for value, offset in a.constants.items():
                            table[offset-32] = value
                        (output/(key+'.table')).write_bytes(struct.pack('<48I', *table))
                    assert programs[key] is a
                    # Same 150 MHz timebase. Extra fixed ticks for handoff
                    # and barriers are a scenario, not an IRQ latency measurement.
                    clocks = len(m.rises)
                    total = m.tick + 1.5*m.host + 12
                    cycles = m.events[name+'end']-m.events[name+'begin'] if name.startswith('pb') else 0
                    rows.append(dict(image=key, op=name, words=n, sram_ticks=latency, tck=clocks,
                                     frames=m.t.attempts, cpu1_instr=m.host, ezh_ticks=m.tick,
                                     total_us=round(total/150, 4), effective_mhz=round(clocks*150/total,4),
                                     MB_s=round(600*n/total,5), pb_inner_ticks=cycles,
                                     pb_inner_MB_s=round(600*n/cycles,5) if cycles else ''))
    with (output/'jobs.csv').open('w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    for k, a in programs.items():
        print(f'IMAGE {k:16} {len(a.words)*4:5} B {len(a.constants)} constants')
    for r in rows:
        if r['words'] == 256 and r['sram_ticks'] == 2:
            print(f"{r['image']:16} {r['op']:7} {r['cpu1_instr']} CPU1 {r['tck']:6} clocks "
                  f"{r['total_us']:9.3f} us {r['MB_s']:5.3f} MB/s")
    print('PASS',len(rows),'measurements,',len(programs),'resident programs',
          '(bunny_build checked)' if bunny else '(reference not requested)')


if __name__ == '__main__':
    import argparse
    from pa6_ezh_job_client import Client
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, help='emit offline test images, constant tables and CSV')
    parser.add_argument('--bunny', type=Path, help='bunny_build source folder with include and src')
    options = parser.parse_args()
    if options.bunny and not options.output:
        parser.error('--bunny requires --output')
    if not __debug__:
        parser.error('run without -O to enable checks')
    client = Client()
    checks(client)
    if options.output:
        performance(client, options.output, options.bunny)
