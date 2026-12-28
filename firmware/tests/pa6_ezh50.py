# SPDX-License-Identifier: BSD-3-Clause
"""Execute the optional three-cycle burst image. No PLL or pin timing claim."""
from random import Random
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from mcu_link_pa6_test import BUF, IOCON, bits

HZ = 50000000


def check_revision(build, probe):
    for rev in (0, 2, 0xff):
        p = probe(build, revision=rev)
        assert not p.call("probex_swd_start", HZ)
        assert not p.call("probex_board_debug_pins_acquire", HZ)
        assert p.call("probex_swd_start", 4000000) and p.ezh.half == 13
        assert p.hz == 100000000
    p = probe(build, revision=0xa1)
    e = p.ezh
    assert p.hz == 150000000
    for offset in (20, 24, 28, 32, 36, 37, 40):
        e.corrupt = e.base + offset
        assert not p.call("probex_swd_start", HZ)
        assert not e.connections and not e.active and not p.dir & 7
    e.corrupt = None
    assert p.call("probex_board_debug_pins_acquire", HZ)
    assert p.call("probex_swd_start", 1000000)
    assert all(not p.word(IOCON + 4*i) & 64 for i in range(4))
    p = probe(build, revision=1, debug=False, vcom=False)
    assert not p.call("probex_swd_start", HZ)
    assert not p.call("probex_board_debug_pins_acquire", HZ)
    p.usb_test(2, disabled=True)
    print("PASS  DIEID gating, J5, disconnected ALU/latch fault injection and slew restoration")


def check_patterns(p):
    rng = Random(0x55_69)
    lengths = list(range(1, 65))*4
    rng.shuffle(lengths)
    assert p.call("probex_board_debug_pins_acquire", HZ)
    e = p.ezh
    for n in lengths:
        # Every size follows a different previous tail. TX and RX are independent.
        tx, rx = rng.getrandbits(2*n), rng.getrandbits(n)
        p.trace, p.samples = [], [b << 3 for b in bits(rx, n)]
        p.cpu.mem_write(BUF, tx.to_bytes(16, "little"))
        assert p.call("probex_board_jtag_execute", BUF, BUF+32, n, 2, HZ)
        assert [v for v, _ in p.trace] == [tx >> (2*i) & 3 for i in range(n)]
        assert int.from_bytes(p.cpu.mem_read(BUF+32, (n+7)//8), "little") == rx
        assert e.bursts[-1] == n
    assert p.call("probex_swd_start", HZ)
    for n in lengths:
        rx = rng.getrandbits(n)
        p.trace, p.samples = [], [b << 2 for b in bits(rx, n)]
        assert p.call("probex_swd_sequence", n, 0, 0, 0, BUF)
        assert int.from_bytes(p.cpu.mem_read(BUF, 8), "little") == rx
        assert len(p.trace) == n and e.bursts[-1] == n
        p.trace = []
        assert p.call("probex_swd_sequence", n, 1, rx & 0xffffffff, rx >> 32, 0)
        assert [v >> 1 for v, d in p.trace if d] == bits(rx, n) and e.bursts[-1] == n
    assert e.sample_ages == {3}
    print(f"PASS  768 random SWD/JTAG vectors, {sum(e.bursts)} clocks, three issue slots per bit")
    # Complete exchange must reject a target that returns ACK a bit late.
    for delay in (0, 2, 4):
        e.return_ticks = delay
        p.swd_script([(2, 0xbeefcafe)])
        p.put(BUF, 0)
        p.call("probex_swd_exchange", 2, BUF, BUF+4)
        assert (p.word(BUF) == 0xbeefcafe) == (delay < 3)
    print("PASS  negative control, four-tick delayed SWD response fails the 3-tick window")


def check_stream(build, probe):
    rng = Random(0x50_4096)
    p = probe(build, revision=1)
    e = p.ezh
    src, dst = BUF+1, BUF+3073
    assert p.call("probex_board_debug_pins_acquire", HZ)
    for raw in (True, False):
        for n in (65, 66, 127, 128, 129, 641, 1281, 2047, 2048, 2049, 4095, 4096, 4097, 4101, 8193):
            tx = rng.randbytes((n*(1+raw)+7)//8)
            p.cpu.mem_write(src, tx)
            size = (n+7)//8
            reply = rng.randbytes(size)
            expected = [((tx[i//4] >> (2*(i%4))) & 3) if raw else
                        ((tx[i//8] >> (i%8)) & 1) | ((n & 1) << 1) for i in range(n)]
            for capture in (True, False):
                p.trace, p.samples = [], [((reply[i//8] >> (i%8)) & 1) << 3 for i in range(n)]
                e.bursts.clear()
                before = e.reads
                p.cpu.mem_write(dst-1, b"!" * (size+2))
                out = dst if capture else 0
                if raw:
                    assert p.call("probex_board_jtag_execute", src, out, n, 2, HZ)
                else:
                    assert p.call("probex_board_jtag_sequence", src, out, n, n & 1, HZ)
                assert [v for v, _ in p.trace] == expected
                assert e.reads-before == n*capture and not p.latch & 1
                assert e.bursts == [4096]*(n//4096) + ([n%4096] if n%4096 else [])
                result = (int.from_bytes(reply, "little") & ((1 << n)-1)).to_bytes(size, "little")
                assert p.cpu.mem_read(dst-1, size+2) == b"!" + (result if capture else b"!"*size) + b"!"
    for fill in range(4):
        p.trace = []
        assert p.call("probex_board_jtag_repeat", fill >> 1, fill & 1, 4096, 2, HZ)
        assert p.trace == [(fill, True)]*4096
    print("PASS  raw, constant TMS, repeat, capture/no capture, 65..8193 clocks, 4096-bit boundaries")
    # Model bus service capacity, independent of the fixed edge opcode slots.
    for interval in (2, 3, 4, 6):
        p.trace = []
        e.store_interval, e.stream_stalls = interval, 0
        assert p.call("probex_board_jtag_execute", src, dst, 4096, 2, HZ)
        rises = [cycle for cycle, level in e.edges if level]
        periods = [b-a for a, b in zip(rises, rises[1:])]
        assert len(periods) == 4095 and max(periods) == max(3, interval)
        assert e.stream_stalls == 4095*max(0, interval-3)
        assert (periods == [3]*4095) == (interval <= 3)
        print(f"COUNT 4096 capture, minimum store interval {interval}, largest period {max(periods)} ticks, "
              f"extra ticks including drain {e.stream_stalls}")
    # No TDO requested means no stores and no dependence on data-bus service.
    e.stream_stalls = 0
    p.trace = []
    assert p.call("probex_board_jtag_execute", src, 0, 4096, 2, HZ)
    assert not e.stream_stalls and not e.store_count
    e.store_interval = 2
    e.corrupt = e.base + 20
    p.cpu.mem_write(dst, b"!"*512)
    assert not p.call("probex_board_jtag_execute", src, dst, 4096, 2, HZ)
    assert not e.mux and not p.dir & 7 and p.cpu.mem_read(dst, 512) == b"!"*512
    e.corrupt = None
    assert p.call("probex_board_debug_pins_acquire", HZ)
    p.trace = []
    p.speed = 2
    assert not p.call("probex_board_jtag_execute", src, dst, 4101, 2, HZ, interrupt_at=2049)
    assert len(p.trace) == 2049 and not e.mux and not p.dir & 7
    assert p.cpu.mem_read(dst, 512) == b"!"*512
    print("PASS  rejected incorrect RX end pointer and discarded partial 4096-bit stream on USB reset")


def check_periodic(build, probe):
    """Different random TDO in every iteration. Exercise partial-byte padding,
    first/last data mismatches, bank reuse, direction and reset at a loop seam."""
    rng = Random(0x14650)
    p = probe(build, revision=1)
    e = p.ezh
    src, dst = BUF + 1, BUF + 8201
    assert p.call("probex_board_debug_pins_acquire", HZ)

    def run(n, raw, capture, fault=None):
        per_byte = 4 if raw else 8
        stride = 1024 // per_byte
        count = (n + per_byte - 1) // per_byte
        period = rng.randbytes(stride)
        tx = bytearray((period * 32)[:count])
        if n % per_byte:  # ignored padding differs from the matching period
            tx[-1] ^= 0x80
        if fault is not None:
            tx[fault // per_byte] ^= 1 << ((fault % per_byte) * (1 + raw))
        p.cpu.mem_write(src, bytes(tx))
        reply = rng.getrandbits(n)
        p.trace, p.samples = [], [b << 3 for b in bits(reply, n)]
        e.bursts.clear()
        size = (n + 7) // 8
        p.cpu.mem_write(dst - 1, b"!" * (size + 2))
        before = e.reads
        out = dst if capture else 0
        if raw:
            assert p.call("probex_board_jtag_execute", src, out, n, 2, HZ)
        else:
            assert p.call("probex_board_jtag_sequence", src, out, n, n & 1, HZ)
        expected = [tx[i//4] >> (2*(i%4)) & 3 if raw else
                    (tx[i//8] >> (i%8) & 1) | ((n & 1) << 1) for i in range(n)]
        assert p.trace == [(v, True) for v in expected] and not p.latch & 1
        assert e.reads - before == n * capture and sum(e.bursts) == n
        assert (e.bursts == [n]) == (fault is None)
        if fault is None:
            assert e.store_count == n * capture
        data = reply.to_bytes(size, "little") if capture else b"!" * size
        assert p.cpu.mem_read(dst - 1, size + 2) == b"!" + data + b"!"

    for raw in (False, True):
        for n in (4097, 5120, 5121, 16319, 32707, 32708):
            run(n, raw, True)
        run(8195, raw, False)
        for fault in (0, 1024, 7168, 8194):
            run(8195, raw, True, fault)
    run(32768, True, True)
    p.trace = []
    assert p.call("probex_board_jtag_repeat", 1, 0, 16320, 2, HZ)
    assert p.trace == [(2, True)]*16320 and e.bursts[-1] == 16320
    print("PASS  1024-clock periodic JTAG, random TDO, 4097..32768, tail, fallback and bank reuse")
    # Store bandwidth remains a constraint even when all output symbols fit.
    e.store_interval = 4
    e.stream_stalls = 0
    run(5121, True, True)
    assert e.stream_stalls == 5120
    e.store_interval = 2
    p.speed = 2
    p.trace = []
    p.cpu.mem_write(src, bytes(8177))
    p.cpu.mem_write(dst, b"!"*4089)
    assert not p.call("probex_board_jtag_execute", src, dst, 32708, 2, HZ, interrupt_at=1025)
    assert len(p.trace) == 1025 and not e.mux and not p.dir & 7
    assert p.cpu.mem_read(dst, 4089) == b"!"*4089
    print("PASS  periodic three-tick bandwidth negative control and USB reset at loop seam")


def count_work(build, probe):
    for mode in ("Sequence", "Raw", "SWD-read", "SWD-write"):
        p = probe(build, revision=1)
        swd = mode.startswith("SWD")
        assert p.call("probex_swd_start" if swd else "probex_board_debug_pins_acquire", HZ)
        count = 0

        def issued(*_):
            nonlocal count
            count += 1

        p.worker.hook_add(UC_HOOK_CODE, issued)
        # Include blocks Unicorn translated during startup before the hook.
        p.worker.ctl_flush_tb()
        submissions = []
        address = p.ezh.base + 8
        p.worker.hook_add(UC_HOOK_MEM_WRITE, lambda *_: submissions.append(count),
                          begin=address, end=address)
        start = p.ezh.cycles
        if swd:
            read = mode == "SWD-read"
            expected = p.swd_script([(15 if read else 13, 0)]*16)
            p.cpu.mem_write(BUF, bytes(64))
            assert p.call("probex_swd_mem_ap_burst", 16, 0 if read else BUF, BUF if read else 0)
            p.check_swd(expected)
        elif mode == "Raw":
            assert p.call("probex_board_jtag_execute", BUF, BUF+1024, 4096, 2, HZ)
        else:
            assert p.call("probex_board_jtag_sequence", BUF, BUF+1024, 4096, 1, HZ)
        assert sum(p.ezh.bursts) == len(p.trace) == (752 if swd else 4096)
        assert max(p.ezh.bursts) == (34 if mode == "SWD-read" else 42 if swd else 4096)
        if not swd:
            assert len(submissions) == 1
            print(f"COUNT {mode} CPU1 instructions before publication {submissions[0]}, wire budget 12288 cycles")
        print(f"COUNT 50 MHz {mode}, clocks {len(p.trace)}, bursts {len(p.ezh.bursts)}, "
              f"CPU1 instructions {count}, EZH model ticks {p.ezh.cycles-start}")


def check_50mhz(build, probe):
    check_revision(build, probe)
    check_patterns(probe(build, revision=1))
    count_work(build, probe)
    check_stream(build, probe)
    check_periodic(build, probe)
    probe(build, revision=1).field_boundaries(HZ)
    for name in ("wire", "chained_drw", "swd_batch", "jtag_batch", "checked_burst", "progbuf",
                 "register", "dmi_busy", "dmi_job", "stream", "fixed_sample", "periodic"):
        p = probe(build, revision=1)
        getattr(p, name + "_test")()
        assert p.ezh.bursts and p.ezh.sample_ages == {3}
    for speed in (2, 1):
        for options in ({}, {"apv2": True}, {"cjtag": True}):
            probe(build, revision=1).usb_test(speed, **options)
    print("PASS  1B 150 MHz profile and 50 MHz burst model, HS/FS and protocol regressions")


if __name__ == "__main__":
    # Optional independent assembler comparison. Snapshot EZH code when
    # CPU1 publishes BURST, before it restores the two template words.
    from pathlib import Path
    from sys import argv
    from mcu_link_pa6_test import Probe
    from pa6_ezh import SRAMX
    p = Probe(Path(argv[1]), revision=1)
    snapshots = []

    def snapshot(cpu, access, addr, size, value, data):
        if value == 4:
            length = 196 if not snapshots else 100
            snapshots.append(cpu.mem_read(SRAMX + 4096, 4*length))
        elif value == 5:
            if p.word(p.ezh.base + 24) == p.ezh.stream:
                snapshots.append(cpu.mem_read(p.ezh.stream, (3*4096+4)*4))
            else:
                snapshots.append(cpu.mem_read(SRAMX + 0x1800, 5973*4))

    address = p.ezh.base + 8
    p.worker.hook_add(UC_HOOK_MEM_WRITE, snapshot, begin=address, end=address)
    assert p.call("probex_board_debug_pins_acquire", HZ)
    p.cpu.mem_write(BUF, b"\xe4"*16)
    assert p.call("probex_board_jtag_execute", BUF, BUF+32, 64, 2, HZ)
    assert p.call("probex_swd_start", HZ)
    assert p.call("probex_swd_sequence", 32, 0, 0, 0, BUF)
    assert p.call("probex_swd_sequence", 32, 1, 0x69969669, 0, 0)
    assert p.call("probex_board_debug_pins_acquire", HZ)
    p.cpu.mem_write(BUF, b"\xe4"*1024)
    assert p.call("probex_board_jtag_execute", BUF, BUF+1024, 4096, 2, HZ)
    p.cpu.mem_write(BUF, b"\xe4"*8177)
    assert p.call("probex_board_jtag_execute", BUF, BUF+8200, 32708, 2, HZ)
    assert len(snapshots) == 5
    Path(argv[2]).write_bytes(b"".join(snapshots))
