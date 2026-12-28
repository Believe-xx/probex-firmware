# SPDX-License-Identifier: BSD-3-Clause
"""Offline checks for the resident 5-tick stream. No USB hardware access."""
from random import Random
from mcu_link_pa6_test import BUF, bits

HZ = 30000000


def check_stream(p):
    rng = Random(0x30_5569)
    e = p.ezh
    assert p.call("probex_board_debug_pins_acquire", HZ)
    src, dst = BUF+1, BUF+8301
    e.bus_interval, e.load_latency = 2, 4
    e.return_ticks = 4
    for n in (*range(1, 67), 127, 128, 129, 4095, 4096, 4097, 32707, 32708, 32768, 32769):
        raw = rng.randbytes((n+3)//4)
        rx = rng.getrandbits(n)
        p.cpu.mem_write(src, raw)
        p.trace, p.samples = [], [v << 3 for v in bits(rx, n)]
        e.bursts.clear()
        size = (n+7)//8
        p.cpu.mem_write(dst-1, b"!"*(size+2))
        assert p.call("probex_board_jtag_execute", src, dst, n, 3, HZ)
        assert [v for v, _ in p.trace] == [raw[i//4] >> (2*(i%4)) & 3 for i in range(n)]
        assert p.cpu.mem_read(dst-1, size+2) == b"!" + rx.to_bytes(size, "little") + b"!"
        assert e.bursts == ([n] if n <= 32768 else [32768, 1])
        assert not p.latch & 1
    assert e.sample_ages == {4}
    assert e.phases == {(mask, up) for mask in (2, 4) for up in (True, False)}
    # Exhaust the byte expander and all TDO octets, including unrelated
    # GPI input bits. Both input and output deliberately start unaligned.
    for raw in (True, False):
        tx = bytes(range(256))*2
        p.cpu.mem_write(src, tx)
        for n in ((2048,) if raw else (2048, 2047, 2049)):
            p.trace = []
            p.samples = [((i//8 >> (i%8)) & 1) << 3 for i in range(n)]
            if raw:
                assert p.call("probex_board_jtag_execute", src, dst, n, 3, HZ)
                want = [tx[i//4] >> (2*(i%4)) & 3 for i in range(n)]
            else:
                assert p.call("probex_board_jtag_sequence", src, dst, n, n & 1, HZ)
                want = [(n & 1)*2 + ((tx[i//8] >> (i%8)) & 1) for i in range(n)]
            assert [v for v, _ in p.trace] == want
            expected = bytearray(tx[:(n+7)//8])
            if n % 8: expected[-1] &= (1 << (n%8)) - 1
            assert p.cpu.mem_read(dst, len(expected)) == expected
    print("PASS  all 256 raw/sequence input bytes and TDO bytes, dirty GPI and partial tails")
    for fill in range(4):
        p.trace = []
        assert p.call("probex_board_jtag_repeat", fill >> 1, fill & 1, 4097, 3, HZ)
        assert p.trace == [(fill, True)]*4097
    print("PASS  30 MHz model, random raw TDI/TMS/TDO, guards, 1..66, 4096 and 32768 boundaries, repeat")
    assert p.call("probex_swd_start", HZ)
    for n in range(1, 65):
        x = rng.getrandbits(n)
        p.trace, p.samples = [], [v << 2 for v in bits(x, n)]
        assert p.call("probex_swd_sequence", n, 0, 0, 0, BUF)
        assert int.from_bytes(p.cpu.mem_read(BUF, 8), "little") == x
        p.trace = []
        assert p.call("probex_swd_sequence", n, 1, x & 0xffffffff, x >> 32, 0)
        assert [v >> 1 for v, drive in p.trace if drive] == bits(x, n)
    for delay in (0, 3, 4, 5):
        e.return_ticks = delay
        p.swd_script([(2, 0xbeefcafe)])
        p.put(BUF, 0)
        p.call("probex_swd_exchange", 2, BUF, BUF+4)
        assert (p.word(BUF) == 0xbeefcafe) == (delay <= 4)
    print("PASS  SWD TX/RX 1..64, delayed target negative control at five ticks")


def check_overlap(p):
    # Stop EZH every 128 clocks so CPU1 runs before DONE. On some runs
    # make all progress words match the old symbols, despite valid TDO
    # on the surrounding bytes. Guessing from time alone must not work.
    src, dst = BUF+1, BUF+8301
    n = 32708
    rng = Random(0x3030)
    e = p.ezh
    run, sample = e.run, e.burst_sample
    assert p.call("probex_board_debug_pins_acquire", HZ)

    def step():
        if p.word(e.base + 8) == 5:
            e.pause = len(p.trace) + 128
            p.ticks += 640
        run()

    def capture():
        x = sample()
        i = len(p.trace)-1
        if i >= 256 and i % 256 < 4 and (match or i < 4096):
            return p.trace[i-16][0] << 1
        return x

    e.run, e.burst_sample = step, capture
    for match, corrupt in ((False, False), (True, False), (False, True)):
        raw = rng.randbytes(n//4)
        p.trace = []
        p.samples = [rng.randrange(2) << 3 for _ in range(n)]
        p.cpu.mem_write(src, raw)
        p.cpu.mem_write(dst, b"!"*4089)
        e.corrupt = e.base + 20 if corrupt else None
        p.ticks = 0xfffff800
        assert bool(p.call("probex_board_jtag_execute", src, dst, n, 3, HZ)) != corrupt
        assert len(p.trace) == n
        count = p.word(p.sym["drained"])
        assert (count == 0 if match else 4096 <= count < n), count
        if corrupt:
            assert p.cpu.mem_read(dst, 4089) == b"!"*4089
        else:
            expected = bytearray(4089)
            for i, value in enumerate(p.samples):
                if i >= 256 and i % 256 < 4 and (match or i < 4096):
                    continue
                expected[i//8] |= (value >> 3) << (i%8)
            assert expected == p.cpu.mem_read(dst, 4089)
    print("PASS  concurrent CPU1 pack, unchanged progress words, timer wrap and late cursor fault")


def check_usb_overlap(p):
    from mcu_link_pa6_test import TIMER, UC_HOOK_MEM_READ
    from struct import pack
    p.speed = 2
    p.interrupt(1 << 31, 1 << 26)
    p.poll()
    p.descriptor(0x100)
    p.descriptor(0x200)
    p.setup(0, 9, 1)
    p.transfer(1)
    p.poll()
    assert p.control(1, pack("<BBBH", 2, 2, 0, 8180))[:2] == bytes([2, 0])
    assert p.control(0x21, pack("<II", 1, HZ))[0] == 1
    rng = Random(32708)
    e = p.ezh
    run = e.run

    def step():
        if p.word(e.base + 8) == 5:
            e.pause = len(p.trace) + 128
            p.ticks += 640
        run()

    e.run = step
    for tag, n in enumerate((32708, 32703, 4097, 32708), 2):
        raw = rng.randbytes((n+3)//4)
        rx = rng.getrandbits(n)
        p.trace, p.samples = [], [v << 3 for v in bits(rx, n)]
        request = pack("<BBHHBBBH", 2, 0, tag, 3+len(raw), 2, 0, 0, n) + raw
        chunks = [request[i:i+512] for i in range(0, len(request), 512)]
        p.call("cpu0_poll")
        p.transfer(4, chunks.pop(0))

        def arrive(*_):
            if chunks and p.word(p.sym["assist_limit"]):
                assert not p.trace
                p.transfer(4, chunks.pop(0))

        hook = p.worker.hook_add(UC_HOOK_MEM_READ, arrive, begin=TIMER, end=TIMER)
        p.call("cpu1_poll")
        p.worker.hook_del(hook)
        assert not chunks and not p.word(p.sym["assist_limit"]) and p.word(p.sym["assisted"])
        assert p.word(p.sym["drained"]) > 0
        assert [v for v, _ in p.trace] == [raw[i//4] >> (2*(i%4)) & 3 for i in range(n)]
        size = (n+7)//8
        reply = pack("<BBHHBBH", 2, 1, tag, size+2, 2, 0, n) + rx.to_bytes(size, "little")
        assert p.transfer(3) == reply
        p.poll()
    print("PASS  concurrent OUT, shared expansion, TDI/TMS, staged IN and every TDO bit")


def check_abort(p):
    src, dst = BUF+1, BUF+8301
    p.cpu.mem_write(src, Random(30).randbytes(8177))
    p.cpu.mem_write(dst, b"!"*4089)
    p.speed = 2
    for stop in (None, 16355):
        p.ezh.corrupt = None
        assert p.call("probex_board_debug_pins_acquire", HZ)
        p.ezh.corrupt = None if stop else p.ezh.base + 20
        p.trace = []
        assert not p.call("probex_board_jtag_execute", src, dst, 32708, 3, HZ, interrupt_at=stop)
        assert not p.ezh.mux and not p.dir & 7 and len(p.trace) == (stop or 32708)
        assert p.cpu.mem_read(dst, 4089) == b"!"*4089
    print("PASS  rejected damaged RX end pointer and discarded partial long scan on reset")


def check_30mhz(build, probe):
    for rev in (0, 2, 0xff):
        p = probe(build, revision=rev)
        assert not p.call("probex_swd_start", HZ)
        assert not p.call("probex_board_debug_pins_acquire", HZ)
        assert p.call("probex_swd_start", 4000000) and p.hz == 100000000
    p = probe(build, revision=0xa1)
    for offset in (20, 24, 28, 32, 36, 37, 40, 44):
        p.ezh.corrupt = p.ezh.base + offset
        assert not p.call("probex_swd_start", HZ)
        assert not p.ezh.connections and not p.ezh.active and not p.dir & 7
    print("PASS  30 MHz silicon revision gating and disconnected startup fault injection")
    check_stream(probe(build, revision=1))
    check_abort(probe(build, revision=1))
    check_overlap(probe(build, revision=1))
    check_usb_overlap(probe(build, revision=1))
    p = probe(build, revision=1)
    assert p.call("probex_board_debug_pins_acquire", HZ)
    e = p.ezh
    e.measure_stalls = True
    for e.bus_interval, e.load_latency in ((2, 4), (3, 4), (2, 8)):
        p.trace = []
        assert p.call("probex_board_jtag_repeat", 1, 0, 257, 3, HZ)
        rises = [t for t, level in e.edges if level]
        gaps = {b-a for a, b in zip(rises, rises[1:])}
        assert (gaps == {5}) == (e.bus_interval == 2 and e.load_latency == 4)
        print(f"PASS  bus service {e.bus_interval}, load latency {e.load_latency}, rise intervals {sorted(gaps)}")
    probe(build, revision=1).field_boundaries(HZ)
    for name in ("wire", "chained_drw", "swd_batch", "jtag_batch", "checked_burst", "progbuf",
                 "register", "dmi_busy", "dmi_job", "stream", "fixed_sample", "periodic"):
        p = probe(build, revision=1)
        getattr(p, name + "_test")()
        assert p.ezh.bursts and p.ezh.sample_ages == {4}
    for speed in (2, 1):
        for options in ({}, {"apv2": True}, {"cjtag": True}):
            probe(build, revision=1).usb_test(speed, **options)
    print("PASS  1B 150 MHz profile and 30 MHz model, HS/FS and protocol regressions")
