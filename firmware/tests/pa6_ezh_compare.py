#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Compare a PA6 r10 EZH image to a new EZH build without hardware.

Use the same wire samples and both actual binaries. Ticks cover EZH work
only, excluding CPU1 job preparation, inter-command waits and USB. Optional
load/store penalties are a sensitivity check, not a bus latency estimate.
"""
from pathlib import Path
from struct import pack
import sys

from mcu_link_pa6_test import BUF, Probe


def measure(build, hz, wait):
    p = Probe(build, reference=True)
    e = p.ezh
    assert e
    e.memory_wait = wait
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


if __name__ == "__main__":
    compare(Path(sys.argv[1]), Path(sys.argv[2]))
