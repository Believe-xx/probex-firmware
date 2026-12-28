#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Compare PA6 EZH images without hardware. Use --same-rate for two Fast builds
or --long-jtag for two 50 MHz builds. The default baseline is r10.

Use the same wire samples and both actual binaries. Ticks cover EZH work
only, excluding CPU1 job preparation, inter-command waits and USB. Optional
load/store penalties are a sensitivity check, not a bus latency estimate.
"""
from pathlib import Path
from struct import pack
import sys

from mcu_link_pa6_test import BUF, Probe


def measure(build, hz, wait, latency=2, interval=1):
    p = Probe(build, reference=True)
    e = p.ezh
    assert e
    e.memory_wait = wait
    e.load_latency, e.bus_interval = latency, interval
    results = {}
    data = pack("<16I", *[(i*0x841f3157 + 7) & 0xffffffff for i in range(16)])
    words = [int.from_bytes(data[i:i+4], "little") for i in range(0, 64, 4)]
    src, dst = BUF + 1, BUF + 2049

    def stats():
        return (e.scans, e.lines, e.loads, e.stores, e.issued, e.cycles)

    def case(label, fn):
        start = stats()
        starts = e.starts
        fn()
        assert e.starts == starts and e.active and not p.latch & 1
        counts = tuple(v-u for u, v in zip(start, stats()))
        trace = (p.trace.copy(), p.falling.copy(), bytes(p.cpu.mem_read(dst, 512)))
        results[label] = trace, counts

    for write in (True, False):
        p.cpu.mem_write(src, data)
        p.cpu.mem_write(dst, b"!"*512)
        assert p.call("probex_swd_start", hz)
        expected = p.swd_script([(13 if write else 15, v) for v in words])

        def swd():
            assert p.call("probex_swd_mem_ap_burst", 16, src if write else 0, 0 if write else dst)
            p.check_swd(expected)
            if not write:
                assert p.cpu.mem_read(dst, 64) == data

        case("SWD-W" if write else "SWD-R", swd)
        assert p.call("probex_wire_arm_jtag_start", hz)
        p.dr_script(35, 0, [(v << 3) | 2 for v in words])

        def dp():
            assert p.call("probex_wire_arm_jtag_mem_batch", 0, 16, src if write else 0,
                          0 if write else dst, 0, BUF+128) == 16
            p.check_dr(35, 0, [(v << 3) | 6 for v in words] if write else [7]*16)

        case("DP-W" if write else "DP-R", dp)

    assert p.call("debug_transport_configure", 1, hz) == 0
    assert p.call("debug_transport_dmi_stream_bind", BUF+128) == 0
    p.dr_script(41, 2, [0]*16)

    def sba():
        assert p.call("probex_wire_jtag_sba_burst", src, 0, 16, 0xf0, 2, BUF+128, 0, 0) == 16
        assert len(p.trace) == 768

    case("SBA-W", sba)
    for raw in (True, False):
        assert p.call("probex_board_debug_pins_acquire", hz)
        p.cpu.mem_write(src, data*16)
        p.trace, p.samples = [], [8*((i*23 % 41) & 1) for i in range(4096)]

        def scan():
            if raw:
                assert p.call("probex_board_jtag_execute", src, dst, 4096, (50000000+hz-1)//hz, hz)
            else:
                assert p.call("probex_board_jtag_sequence", src, dst, 4096, 1, hz)
            assert len(p.trace) == 4096

        case("RAW" if raw else "SEQ", scan)
    if e.packed:
        assert {-5, -9} <= e.read_offsets and e.scheduled > 0
    return results


def compare(old, new):
    fast = Probe(new).fast
    for wait in (0, 8):
        ref = measure(old, 1000000, wait)
        for hz in (1000000, 2000000, 4000000):
            if hz > 1000000 and not fast:
                continue
            updated = measure(new, hz, wait)
            print(f"EZH r10@1MHz -> current@{hz//1000000}MHz, {wait} added ticks per load/store")
            print("path    clocks    scan     lines    loads     stores    issued      active ticks")
            for name, (trace, counts) in updated.items():
                expected, previous = ref[name]
                assert trace == expected, (name, "different symbols, drive direction, falling edges or bytes")
                assert counts[-1] < previous[-1] and counts[-2] < previous[-2], (name, counts, previous)
                assert all(a <= b for a, b in zip(counts[:4], previous[:4]))
                print(f"{name:7} {len(trace[0]):5}", " ".join(
                      f"{a:>{w}}/{b:<{w}}" for a, b, w in zip(previous, counts, (3, 3, 4, 4, 6, 6))).rstrip())
    print("PASS  r10 wire and data equivalence, shorter modeled EZH work, 0/8 memory wait ticks")


def same_rate(old, new):
    """Hold clock, data and endpoint buffers fixed and vary DFETCH independently."""
    for hz in (1000000, 4000000):
        for latency, interval in ((2, 1), (4, 2), (8, 3)):
            ref = measure(old, hz, 0, latency, interval)
            updated = measure(new, hz, 0, latency, interval)
            print(f"{hz//1000000} MHz, latency {latency}, issue interval {interval}")
            for name, (trace, counts) in updated.items():
                expected, previous = ref[name]
                assert trace == expected, name
                assert counts[:2] == previous[:2] and counts[2] < previous[2]
                assert counts[-1] < previous[-1], (name, counts, previous)
                pct = 100*(1-counts[-1]/previous[-1])
                print(f"{name:6} loads {previous[2]}->{counts[2]} ticks {previous[-1]}->{counts[-1]} (-{pct:.2f}%)")
    print("PASS  identical wire symbols, directions, clocks and response buffers at both settings")


def long_jtag(old, new):
    """Count CPU1 work for a compressible stream and a last-symbol mismatch."""
    from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE

    n, dst, hz = 32708, BUF + 8300, 50000000
    reply = sum(1 << i for i in range(0, n, 3))

    def run(build, mismatch):
        p = Probe(build, revision=1)
        assert p.call("probex_board_debug_pins_acquire", hz)
        p.trace, p.samples = [], [8 * (i % 3 == 0) for i in range(n)]
        p.cpu.mem_write(BUF, b"\xe4"*8176 + (b"\xa4" if mismatch else b"\xe4"))
        count, submissions = 0, []

        def issued(*_):
            nonlocal count
            count += 1

        p.worker.hook_add(UC_HOOK_CODE, issued)
        address = p.ezh.base + 8
        p.worker.hook_add(UC_HOOK_MEM_WRITE, lambda *_: submissions.append(count),
                          begin=address, end=address)
        p.worker.ctl_flush_tb()  # include instructions cached before installing the hook
        assert p.call("probex_board_jtag_execute", BUF, dst, n, 2, hz)
        expected = [(i % 4, True) for i in range(n)]
        if mismatch:
            expected[-1] = (2, True)
        assert p.trace == expected and len(p.ezh.bursts) == len(submissions)
        assert int.from_bytes(p.cpu.mem_read(dst, (n+7)//8), "little") == reply
        return count, submissions[0], p.ezh.bursts

    for mismatch in (False, True):
        before, after = run(old, mismatch), run(new, mismatch)
        assert before[2] == [4096]*7 + [4036]
        assert after[2] == (before[2] if mismatch else [n])
        # A failed check must not rescan the nearly identical prefix per chunk.
        assert after[0] < before[0] * (1.01 if mismatch else 0.5)
        print("PASS", "last mismatch" if mismatch else "periodic",
              f"CPU1 instructions {before[0]}->{after[0]}, before first submit "
              f"{before[1]}->{after[1]}, EZH runs {before[2]}->{after[2]}")


if __name__ == "__main__":
    methods = {"": compare, "--same-rate": same_rate, "--long-jtag": long_jtag}
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] not in methods):
        raise SystemExit("expected OLD NEW [--same-rate|--long-jtag]")
    methods[sys.argv[3] if len(sys.argv) == 4 else ""](Path(sys.argv[1]), Path(sys.argv[2]))
