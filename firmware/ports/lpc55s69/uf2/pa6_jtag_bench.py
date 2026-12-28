#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Measure PA6 raw JTAG with J6 DISCONNECTED. No firmware writes."""
import argparse
from array import array
import csv
from pathlib import Path
from random import Random
from statistics import median
from struct import pack, unpack, unpack_from
from time import perf_counter_ns

import usb.util
import pa6_uf2 as uf


PATH = ("out_first", "out_last", "out_count", "out_service", "in_start", "in_last", "in_count",
        "in_service", "published", "peek", "parse_ticks", "consume_ticks", "begin", "end", "submit", "accepted")


def path_snapshot(dev):
    return unpack("<16I", dev.ctrl_transfer(0xc0, 0x55, 0x5041, 6, 64, timeout=2000))


def benchmark(dev, args, output):
    tag = write_ns = 0

    def command(tunnel, op, data=b""):
        nonlocal tag, write_ns
        tag += 1
        request = pack("<BBHHBB", tunnel, 0, tag, len(data), op, 0) + data
        start = perf_counter_ns()
        if dev.write(2, request, timeout=2000) != len(request):
            raise RuntimeError("Short USB write")
        write_ns = perf_counter_ns() - start
        reply = bytes(dev.read(0x81, 8192, timeout=3000))
        elapsed = perf_counter_ns() - start
        if len(reply) < 8 or reply[:8] != pack("<BBHHBB", tunnel, 1, tag, len(reply)-8, op, 0):
            raise RuntimeError(f"Unexpected response to {tunnel}/{op:#x} tag {tag}: {reply[:16].hex()}")
        return reply[8:], elapsed

    hello = unpack("<BBBHII", command(0, 1, pack("<BBBH", 2, 2, 0, 8180))[0])
    if hello[:4] != (2, 0, 0, 8180) or hello[-1] not in (100000000, 150000000):
        raise RuntimeError(f"Unexpected HELLO {hello}")
    print(dev.serial_number, "CPU Hz", hello[-1])
    writer = csv.writer(output)
    if args.serial_count:
        # One synchronous request at a time. No outstanding OUT while
        # reading the reply. Include tag and padding validation in wall time.
        n = 32708
        rng = Random(n)
        writer.writerow(("rep", "bits", "start_ns", "sent_ns", "received_ns"))
        try:
            cfg = unpack("<III", command(0, 0x21, pack("<II", 1, 30000000))[0])
            if cfg[0] != 1 or cfg[2] != 30000000:
                raise RuntimeError(f"Unexpected JTAG configuration {cfg}")
            packets = [array("B", pack("<BBHHBBBH", 2, 0, tag+i+1, 8180, 2, 0, 0, n) + rng.randbytes(n//4))
                       for i in range(args.serial_count)]
            reply = array("B", [0]) * 8192
            rows = []
            for j, packet in enumerate(packets):
                tag += 1
                start = perf_counter_ns()
                if dev.write(2, packet, timeout=2000) != len(packet):
                    raise RuntimeError("Short USB write")
                sent = perf_counter_ns()
                length = dev.read(0x81, reply, timeout=3000)
                received = perf_counter_ns()
                if (length != 4099 or unpack_from("<BBHHBBH", reply) != (2, 1, tag, 4091, 2, 0, n)
                        or reply[length-1] & 0xf0):
                    raise RuntimeError(f"Invalid reply to serial request {tag}")
                rows.append((j, n, start, sent, received))
            writer.writerows(rows)
            times = sorted(row[4] - row[2] for row in rows)
            elapsed = rows[-1][4] - rows[0][2]
            print("Serial requests", len(rows), "wall Mbit/s", round(n*len(rows)*1000/elapsed, 4),
                  "median/P95/max ms", median(times)/1e6, times[(95*len(times)-1)//100]/1e6, times[-1]/1e6)
        finally:
            command(0, 0x23)
        if unpack("<I", command(0, 7)[0])[0] != hello[4] or command(0, 0x22)[0][0]:
            raise RuntimeError("Probe restarted or pins still acquired")
        return
    if args.window:
        # Each URB is one full frame, so two writes fit once CPU1 starts
        # the first scan. Keep a single reader and preserve tag order.
        n = 32708
        hz = 30000000
        rng = Random(n)
        writer.writerow(("build", "clock", "bits", "rep", "tag", "start_ns", "sent_ns", "received_ns"))
        try:
            cfg = unpack("<III", command(0, 0x21, pack("<II", 1, hz))[0])
            if cfg[0] != 1 or cfg[2] != hz:
                raise RuntimeError(f"Unexpected JTAG configuration {cfg}")
            packets = [pack("<BBHHBBBH", 2, 0, tag+i+1, 8180, 2, 0, 0, n) + rng.randbytes(n//4)
                       for i in range(args.count)]
            start, sent, received = [], [], []
            for j in range(args.count + 1):
                if j < args.count:
                    start.append(perf_counter_ns())
                    if dev.write(2, packets[j], timeout=2000) != len(packets[j]):
                        raise RuntimeError("Short USB write")
                    sent.append(perf_counter_ns())
                if j:
                    reply = bytes(dev.read(0x81, 8192, timeout=3000))
                    received.append(perf_counter_ns())
                    tag += 1
                    if (len(reply) != 4099 or reply[:10] != pack("<BBHHBBH", 2, 1, tag, 4091, 2, 0, n)
                            or reply[-1] & 0xf0):
                        raise RuntimeError(f"Bad pipelined response for tag {tag}")
            for j in range(args.count):
                writer.writerow((args.csv.stem, hz, n, j, tag-args.count+j+1, start[j], sent[j], received[j]))
            print("Two outstanding, Mbit/s including fill and drain",
                  round(1000*n*args.count/(received[-1]-start[0]), 3))
        finally:
            command(0, 0x23)
        if unpack("<I", command(0, 7)[0])[0] != hello[4]:
            raise RuntimeError("Probe restarted during scan")
        return
    writer.writerow(("build", "clock", "bits", "rep", "host_ns", "id", "jobs", "tx_ticks", "exec_ticks", "rx_ticks",
                     "write_ns") + (PATH if args.path else ()))
    last = None
    for hz in args.hz:
        try:
            cfg = unpack("<III", command(0, 0x21, pack("<II", 1, hz))[0])
            if cfg[0] != 1 or cfg[2] != hz:
                raise RuntimeError(f"Unexpected JTAG configuration {cfg}")
            for n, reps in ((65, 5), (4097, 10), (16384, 10), (32708, 100)):
                rng = Random(n)
                values = []
                if args.path:
                    previous = path_snapshot(dev)
                for j in range(reps):
                    data = pack("<BH", 0, n) + rng.randbytes((n+3)//4)
                    reply, elapsed = command(2, 2, data)
                    if (len(reply) != (n+7)//8 + 2 or unpack_from("<H", reply)[0] != n
                            or (n % 8 and reply[-1] >> (n % 8))):
                        raise RuntimeError(f"Incorrect response length or padding at {n} clocks")
                    row = [args.csv.stem, hz, n, j, elapsed]
                    times = [elapsed/1e6]
                    if args.profile:
                        data = dev.ctrl_transfer(0xc0, 0x54, 0x5041, 6, 28, timeout=2000)
                        seq, clock, bits, jobs, tx, execute, rx = unpack("<7I", data)
                        if (not seq or seq % 2 or seq == last or bits != n or clock != hz or
                                jobs != (1 if hz == 30000000 else (n+639)//640)):
                            raise RuntimeError("Stale or inconsistent timing snapshot")
                        last = seq
                        row.extend((seq, jobs, tx, execute, rx))
                        times.extend(c*1000/hello[-1] for c in (tx, execute, rx))
                        times.append(times[0] - sum(times[1:]))
                    else:
                        row.extend([""]*5)
                    row.append(write_ns)
                    if args.path:
                        current = path_snapshot(dev)
                        row.extend((value - previous[i]) & 0xffffffff if i in (2, 3, 6, 7, 10, 11) else value
                                   for i, value in enumerate(current))
                        previous = current
                        if n == 32708 and (row[13], row[17]) not in ((16, 9), (16, 1)):
                            raise RuntimeError("Incomplete HS timing snapshot")
                        # Modulo subtraction also works across CTIMER0 wrap.
                        def us(a, b):
                            return ((current[b] - current[a]) & 0xffffffff) * 1e6 / hello[-1]
                        times.extend((us(0, 1), us(1, 12), us(13, 4), us(4, 5),
                                      elapsed / 1000 - us(0, 5)))
                    writer.writerow(row)
                    values.append(times)
                med = [median(column) for column in zip(*values)]
                if args.path:
                    print("median us OUT/pre-scan/post-scan/IN/host remainder",
                          *[round(value, 2) for value in med[-5:]])
                    med = med[:-5]
                print(hz, n, reps, "median ms host" + ("/tx/execute/rx/rest" if args.profile else ""),
                      *[round(value, 6) for value in med], "Mbit/s", round(n/1000/med[0], 3))
                output.flush()
        finally:
            command(0, 0x23)
    if unpack("<I", command(0, 7)[0])[0] != hello[4]:
        raise RuntimeError("Probe restarted during scan")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--j6-disconnected", required=True, action="store_true",
                        help="Confirm no target is attached. Random TMS/TDI can change target state.")
    parser.add_argument("--profile", action="store_true", help="Requires PROBEX_PA6_EZH_PROFILE")
    parser.add_argument("--serial-count", type=int, help="Time 1..10000 strictly serial full 30 MHz scans")
    parser.add_argument("--window", action="store_true", help="Queue two independent 30 MHz scans")
    parser.add_argument("--count", type=int, default=1000, help="Number of scans for --window")
    parser.add_argument("--path", action="store_true", help="Also collect USB and protocol timing via EP0")
    parser.add_argument("--hz", nargs="+", choices=(1000000, 4000000, 30000000), type=int)
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("uf2", type=Path, help="Verify the installed application against this image first")
    args = parser.parse_args()
    if args.serial_count is not None and (not 1 <= args.serial_count <= 10000 or args.window
                                         or args.path or args.profile or args.hz not in (None, [30000000])):
        parser.error("--serial-count requires 1..10000 serial 30 MHz requests without EP0 timing")
    if args.window and (args.profile or args.path or not 2 <= args.count <= 10000):
        parser.error("--window requires 2..10000 requests without EP0 timing")
    if args.window and args.hz not in (None, [30000000]):
        parser.error("--window only measures 30 MHz")
    if args.hz is None:
        args.hz = (4000000, 30000000)
    if args.path:
        args.profile = True
    manifest = uf.validate(args.uf2.read_bytes())
    probe = uf.find(args.serial, pid=uf.NORMAL)
    if args.path and probe.speed != 3:
        raise RuntimeError("USB timing requires a High Speed connection")
    ports = probe.bus, probe.port_numbers
    uf.application(probe, expected=manifest)
    probe = uf.find(args.serial, ports, uf.NORMAL)
    try:
        usb.util.claim_interface(probe, 0)
        with args.csv.open("x", newline="") as output:
            benchmark(probe, args, output)
    finally:
        usb.util.dispose_resources(probe)
