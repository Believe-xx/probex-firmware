#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Read PA6 fast GPIO boot timing and unused stack prefixes. No target accesses."""
import argparse
import struct

from pa6_uf2 import NORMAL, find

RATES_KHZ = (100, 200, 500, 1000, 2000, 3000, 4000, 5000, 6000, 8000, 9000,
             10000, 12000, 15000, 18000, 20000, 25000, 30000)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--rv", action="store_true", help="Include delayed RISC-V JTAG kernel measurements")
    args = parser.parse_args()
    dev = find(args.serial, pid=NORMAL)
    raw = bytes(dev.ctrl_transfer(0xc0, 0x59, 0x5041, 6, 8 * len(RATES_KHZ), timeout=2000))
    if len(raw) != 8 * len(RATES_KHZ) or not any(raw):
        raise SystemExit("No active 150 MHz GPIO timing table")
    print("request_kHz,cycles,nominal_MHz,tx_cycles_per_bit,rx_cycles_per_bit,jtag_cycles_per_bit")
    for khz, (period, tx, rx, jt) in zip(RATES_KHZ, struct.iter_unpack("<4H", raw)):
        if period != (150000 + khz - 1) // khz:
            raise SystemExit(f"Unexpected clock table at {khz} kHz")
        print(f"{khz},{period},{150 / period:.6f},{tx / 30:.3f},{rx / 30:.3f},{jt / 6:.3f}")
    if args.rv:
        rv = struct.unpack("<4H", dev.ctrl_transfer(0xc0, 0x5a, 0x5041, 6, 8, timeout=2000))
        for khz, ticks in zip(RATES_KHZ[-4:], rv):
            print(f"# RV JTAG {khz} kHz: {ticks / 6:.3f} cycles per bit")
    cpu0, cpu1 = struct.unpack("<II", dev.ctrl_transfer(0xc0, 0x58, 0x5041, 6, 8, timeout=2000))
    print(f"# Untouched stack bytes CPU0={cpu0} CPU1={cpu1}")


if __name__ == "__main__":
    main()
