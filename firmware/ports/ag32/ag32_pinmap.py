#!/usr/bin/env python3
"""Zero-Compiler, Zero-Supra Pin Remapper & Flasher for AG32 ProbeX Firmware.

Focuses on the official AGM AG32VF303 / AG32VF407 48-pin (LQFP48, AGRV2KL48)
and 32-pin (QFN32, AGRV2KQ32) dev boards (and lists L100 wiring for reference).

Because the prebuilt `l48` and `q32` FPGA bitstreams expose a 16-pin hardware
crossbar (`PIN_MUX_EXT0/1`) wired to 100% of the usable official header pins,
users can remap SWCLK / SWDIO / TDI / TDO / nRST / nTRST / DIR to any header
pin directly inside `probex.bin` — NO AGM Supra and NO C compiler required —
and flash immediately with `probe-rs` or `openocd`.

Examples:
  # 1. Print official dev-board header pinout tables
  python firmware/ports/ag32/ag32_pinmap.py --show l48
  python firmware/ports/ag32/ag32_pinmap.py --show q32

  # 2. Inspect current pin configuration embedded in a firmware .bin
  python firmware/ports/ag32/ag32_pinmap.py --inspect ProbeX-AG32-l48-tcx-fpga.bin

  # 3. Remap pins using chip PIN_N or official header labels (U4-15 / H6-4) and flash via CMSIS-DAP!
  python firmware/ports/ag32/ag32_pinmap.py \\
      --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \\
      --swclk U4-15 --swdio U4-16 --nrst PIN_14 --ntrst none --dir none \\
      --flash dap

  # 4. Or flash via UART0 ROM ISP (BOOT0=1, BOOT1=0, USB-TTL on J1/J2, zero debugger needed)
  python firmware/ports/ag32/ag32_pinmap.py \\
      --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \\
      --swclk U4-15 --swdio U4-16 --flash uart --port COM5

  # 5. Interactive guided mode (prompts for each signal, then patches & optionally flashes)
  python firmware/ports/ag32/ag32_pinmap.py --in ProbeX-AG32-q32-tcx-fpga.bin --interactive --flash dap
"""
from __future__ import annotations

import argparse
import re
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

MAGIC = b"AG32PINS"
STRUCT_FMT = "<II17B3sI"  # 32 bytes exact matching ag32_pin_config_t
STRUCT_SIZE = struct.calcsize(STRUCT_FMT)
assert STRUCT_SIZE == 32

SIGNALS = ("swclk", "swdio", "tdi", "tdo", "nrst", "ntrst", "dir")

# Authoritative official dev-board header & crossbar pad definitions
# Verified against AG32_pinout_100_64_48_32_2K.xlsx, SCH_AGRV2KL48_2025-05-10.pdf,
# and AGRV2KQ32(AG32VF303KCU6)_OLD.pdf.
BOARD_DB = {
    48: {
        "key": "l48",
        "name": "AG32VF303CCT6 / AG32VF407CCT6 (LQFP48, AGRV2KL48 official 48-pin board)",
        "usb": "Onboard Type-C USB1 -> PIN_32 (USBDM), PIN_33 (USBDP)",
        "uart0": "Main U4 header -> U4-11 (PIN_16 UART0_TX), U4-12 (PIN_17 UART0_RX) [ROM ISP on J1 PIN_30/31]",
        "swd_self": "Download header J1 -> PIN_34 (JTMS/SWDIO), PIN_37 (JTCK/SWCLK)",
        "reserved": {
            2: "50 MHz CPLD CLK osc on official 48-pin board",
            16: "CDC-UART0 TX (main header U4-11)",
            17: "CDC-UART0 RX (main header U4-12)",
            20: "BOOT1",
            30: "ROM ISP UART0_TX (J1-7, boot only)",
            31: "ROM ISP UART0_RX (J1-6, boot only)",
            32: "USB0 D- (onboard Type-C USB1)",
            33: "USB0 D+ (onboard Type-C USB1)",
            34: "AG32 self-SWDIO (J1)",
            37: "AG32 self-SWCLK (J1)",
            40: "Onboard W25Q16 SI (U6)",
            41: "Onboard W25Q16 SCLK (U6)",
            42: "Onboard W25Q16 HOLDB (U6)",
            43: "Onboard W25Q16 CSB (U6)",
            44: "BOOT0",
            45: "Onboard W25Q16 SO (U6)",
            46: "Onboard W25Q16 WPB (U6)",
        },
        # pad_index -> (chip_pin, header_label, notes)
        "pads": [
            (10, "U4-5",  "IO10 / PA0 (clean, default SWCLK)"),
            (11, "U4-6",  "IO11 / PA1 (clean, default SWDIO)"),
            (12, "U4-7",  "IO12 / PA2 (clean, default TDI)"),
            (13, "U4-8",  "IO13 / PA3 (clean, default TDO)"),
            (14, "U4-9",  "IO14 / PA4 (clean, default nRST)"),
            (15, "U4-10", "IO15 / PA5 (clean, default nTRST)"),
            (18, "U4-13", "IO18 / PB0 (clean, spare)"),
            (19, "U4-14", "IO19 / PB1 (clean, spare)"),
            (21, "U4-15", "IO21 (clean, spare)"),
            (22, "U4-16", "IO22 (clean, spare)"),
            (35, "U4-22", "IO35 (clean, spare)"),
            (38, "U4-23", "IO38 (JTDI released at boot, clean)"),
            (39, "U4-24", "IO39 (JTDO released at boot, clean)"),
            (29, "U4-21", "IO29 (shared with SW2 key on official board)"),
            (25, "U4-17", "IO25 (shared with onboard LED5; clean on custom PCB)"),
            (26, "U4-18", "IO26 (shared with onboard LED4; clean on custom PCB)"),
        ],
        # 0-LUT gpio-allpins bank 8 mapping (bit -> chip_pin)
        "gpio8_pins": [11, 10, 14, 12, 13, 15, 18, 19],
        "defaults": {"swclk": 10, "swdio": 11, "tdi": 12, "tdo": 13, "nrst": 14, "ntrst": 15, "dir": 0},
    },
    32: {
        "key": "q32",
        "name": "AG32VF303KCU6 (QFN32, AGRV2KQ32 official TCX 32-pin board)",
        "usb": "Onboard USB1 (16P Type-C) -> PIN_22 (USBDM), PIN_23 (USBDP) [legacy H5-9/8]",
        "uart0": "Main U4 header -> U4-19 (PIN_29 UART0_TX), U4-20 (PIN_31 UART0_RX) [ROM ISP on J1 PIN_20/21]",
        "swd_self": "Download header J1 -> PIN_24 (JTMS/SWDIO), PIN_25 (JTCK/SWCLK) [legacy J2]",
        "reserved": {
            1: "50 MHz CPLD CLK osc (X3) on official 32-pin board",
            2: "8 MHz HSE crystal OSC_IN (X1)",
            3: "8 MHz HSE crystal OSC_OUT (X1)",
            4: "NRST (SW1)",
            15: "BOOT1",
            22: "USB0 D- (onboard USB1)",
            23: "USB0 D+ (onboard USB1)",
            24: "AG32 self-SWDIO (J1)",
            25: "AG32 self-SWCLK (J1)",
            29: "CDC-UART0 TX (main header U4-19)",
            30: "BOOT0 (H1)",
            31: "CDC-UART0 RX (main header U4-20)",
        },
        "pads": [
            (8,  "U4-7",  "IO08 / PA1 (clean, default SWCLK) [legacy H6-4]"),
            (9,  "U4-8",  "IO09 / PA2 (clean, default SWDIO) [legacy H6-5]"),
            (10, "U4-9",  "IO10 / PA3 (clean, default TDI) [legacy H6-6]"),
            (11, "U4-10", "IO11 / PA4 (clean, default TDO) [legacy H6-7]"),
            (12, "U4-11", "IO12 / PA5 (clean, default nRST) [legacy H6-8]"),
            (5,  "U4-5",  "IO05 (clean, default nTRST) [legacy H5-4]"),
            (28, "U4-18", "IO28 (JNTRST released at boot, clean) [legacy H5-7]"),
            (13, "U4-12", "IO13 / PA6 (shared with onboard LED; clean on custom PCB)"),
            (14, "U4-13", "IO14 / PA7 (shared with onboard LED; clean on custom PCB)"),
            (18, "U4-14", "IO18 (shared with onboard LED; clean on custom PCB)"),
            (19, "U4-15", "IO19 (shared with onboard LED; clean on custom PCB)"),
            (7,  "U4-6",  "IO07 / PA0 (shared with onboard key SW2; clean on custom PCB)"),
            (26, "U4-16", "IO26 (JTDI released at boot)"),
            (27, "U4-17", "IO27 (JTDO released at boot)"),
            (20, "J1-7",  "IO20 (ROM ISP UART0_TX on J1, spare at runtime)"),
            (21, "J1-6",  "IO21 (ROM ISP UART0_RX on J1, spare at runtime)"),
        ],
        "legacy_aliases": {
            "H6-4": 8, "H6-5": 9, "H6-6": 10, "H6-7": 11, "H6-8": 12,
            "H5-4": 5, "H5-7": 28,
            "D3": 13, "D2": 14, "D5": 18, "D4": 19, "SW2": 7, "J2-9": 26, "J2-3": 27,
        },
        "gpio8_pins": [9, 8, 12, 10, 11, 5, 28, 13],
        "defaults": {"swclk": 8, "swdio": 9, "tdi": 10, "tdo": 11, "nrst": 12, "ntrst": 5, "dir": 0},
    },
    100: {
        "key": "l100",
        "name": "AG32VF407VET6 / AG32VH407 (LQFP100, AGRV2KL100 legacy 8-pad pool)",
        "usb": "PIN_70 (USBDM), PIN_71 (USBDP)",
        "uart0": "PIN_45 (UART0_TX), PIN_46 (UART0_RX)",
        "swd_self": "PIN_72 (JTMS/SWDIO), PIN_76 (JTCK/SWCLK)",
        "reserved": {70: "USB0 D-", 71: "USB0 D+", 72: "SWDIO", 76: "SWCLK"},
        "pads": [
            (4,  "PIN_4",  "default SWCLK"),
            (3,  "PIN_3",  "default SWDIO"),
            (2,  "PIN_2",  "default TDI"),
            (7,  "PIN_7",  "default TDO"),
            (15, "PIN_15", "default nRST"),
            (1,  "PIN_1",  "default nTRST"),
            (5,  "PIN_5",  "default DIR"),
            (16, "PIN_16", "spare"),
        ],
        "gpio8_pins": [44, 41, 38, 98],
        "defaults": {"swclk": 4, "swdio": 3, "tdi": 2, "tdo": 7, "nrst": 15, "ntrst": 1, "dir": 5},
    },
}

PKG_NAME_TO_ID = {"q32": 32, "32": 32, "l48": 48, "48": 48, "l100": 100, "100": 100}
MODE_NAMES = {0: "none", 1: "fpga", 2: "gpio-allpins"}


def print_board_table(pkg_id: int) -> None:
    b = BOARD_DB[pkg_id]
    print(f"=== {b['name']} ===")
    print(f"  USB0      : {b['usb']}")
    print(f"  CDC UART0 : {b['uart0']}")
    print(f"  Self SWD  : {b['swd_self']}")
    print("  Remappable FPGA Crossbar Pads (zero Supra / zero compiler):")
    print(f"    {'Pad':>3}  {'Chip Pin':<8}  {'Header':<7}  Notes")
    print(f"    {'---':>3}  {'--------':<8}  {'------':<7}  -----")
    for idx, (pin, hdr, note) in enumerate(b["pads"]):
        print(f"    {idx:>3}  PIN_{pin:<4}  {hdr:<7}  {note}")
    print("  Default mapping:",
          ", ".join(f"{s.upper()}={'PIN_' + str(v) if v else 'off'}" for s, v in b["defaults"].items()))


def parse_pin_spec(token: str, pkg_id: int) -> int:
    """Parse 'PIN_21', 'IO21', '21', 'U4-15', 'H6-4', or 'none'/'off'/'0' -> chip pin number (0=off)."""
    t = token.strip().upper()
    if t in ("0", "NONE", "OFF", "NC", "DISABLE", "DISABLED", "-"):
        return 0
    b = BOARD_DB[pkg_id]
    # Header label alias (e.g. U4-15, U4-7, legacy H6-4, H5-6)
    for pin, hdr, _ in b["pads"]:
        if t == hdr.upper():
            return pin
    if t in b.get("legacy_aliases", {}):
        return b["legacy_aliases"][t]
    # Chip pin syntax: PIN_21 / IO21 / P21 / 21
    m = re.fullmatch(r"(?:PIN_?|IO_?|P)?(\d{1,3})", t)
    if not m:
        raise ValueError(f"Unrecognized pin '{token}'. Use PIN_N (e.g. PIN_10), header label (e.g. U4-5 / H6-4), or 'none'.")
    pin = int(m.group(1))
    if pin in b["reserved"]:
        raise ValueError(f"PIN_{pin} is reserved on {b['key']}: {b['reserved'][pin]}")
    valid_pins = {p for p, _, _ in b["pads"]}
    if pin not in valid_pins:
        raise ValueError(
            f"PIN_{pin} is not in the {b['key']} crossbar pad pool. "
            f"Allowed pins: {sorted(valid_pins)} (run --show {b['key']})"
        )
    return pin


def find_pincfg(blob: bytes) -> tuple[int, dict]:
    off = blob.find(MAGIC)
    if off < 0:
        raise ValueError("No AG32PINS block. Legacy wiring is fixed. Only TCX images support remapping.")
    if blob.find(MAGIC, off + 1) >= 0:
        raise ValueError("Multiple AG32PINS markers found in binary; refusing to patch ambiguously.")
    if off + STRUCT_SIZE > len(blob):
        raise ValueError("Truncated AG32PINS block at end of binary.")
    vals = struct.unpack_from(STRUCT_FMT, blob, off)
    raw_head = blob[off:off + 28]
    calc_crc = zlib.crc32(raw_head) & 0xFFFFFFFF
    stored_crc = vals[20]
    crc_ok = (stored_crc == 0) or (stored_crc == calc_crc)
    cfg = {
        "offset": off,
        "magic0": vals[0],
        "magic1": vals[1],
        "version": vals[2],
        "package_id": vals[3],
        "bitstream_id": vals[4],
        "num_pads": vals[5],
        "swclk": vals[6],
        "swdio": vals[7],
        "tdi": vals[8],
        "tdo": vals[9],
        "nrst": vals[10],
        "ntrst": vals[11],
        "dir": vals[12],
        "gpio_bank": vals[13],
        "gpio_bits": list(vals[14:19]),
        "reserved": vals[19],
        "crc32": stored_crc,
        "crc_ok": crc_ok,
    }
    return off, cfg


def format_pin_label(pkg_id: int, pin: int) -> str:
    if pin == 0:
        return "disabled (Hi-Z)"
    b = BOARD_DB.get(pkg_id)
    if b:
        for idx, (p, hdr, _) in enumerate(b["pads"]):
            if p == pin:
                return f"PIN_{pin:<2} ({hdr}, pad[{idx}])"
    return f"PIN_{pin}"


def print_cfg(cfg: dict, path: Path) -> None:
    pkg_id = cfg["package_id"]
    pkg_key = BOARD_DB.get(pkg_id, {}).get("key", f"pkg{pkg_id}")
    mode = MODE_NAMES.get(cfg["bitstream_id"], str(cfg["bitstream_id"]))
    crc_str = "default(0)" if cfg["crc32"] == 0 else f"0x{cfg['crc32']:08X} ({'OK' if cfg['crc_ok'] else 'BAD'})"
    print(f"File       : {path} ({path.stat().st_size} bytes)")
    print(f"AG32PINS @ : 0x{cfg['offset']:06X} | pkg={pkg_key} ({pkg_id}-pin) | mode={mode} | pads={cfg['num_pads']} | crc={crc_str}")
    for sig in SIGNALS:
        print(f"  {sig.upper():<6} -> {format_pin_label(pkg_id, cfg[sig])}")
    if cfg["bitstream_id"] == 2:
        print(f"  0-LUT GPIO{cfg['gpio_bank']} bits [SWDIO,SWCLK,nRST,TDI,TDO] = {cfg['gpio_bits']}")


def patch_blob(blob: bytearray, off: int, cfg: dict) -> bytearray:
    pkg_id = cfg["package_id"]
    if not cfg["crc_ok"]:
        raise ValueError("AG32PINS CRC mismatch")
    if (cfg["version"] != 1 or pkg_id not in (32, 48) or cfg["num_pads"] != 16
            or cfg["bitstream_id"] not in (1, 2)):
        raise ValueError("Expected a TCX v1 FPGA or GPIO image")
    b = BOARD_DB[pkg_id]
    # Check for duplicate non-zero pins
    used: dict[int, str] = {}
    for sig in SIGNALS:
        pin = cfg[sig]
        if pin == 0:
            continue
        if pin in used:
            raise ValueError(f"Pin conflict: both {used[pin].upper()} and {sig.upper()} are assigned to PIN_{pin}!")
        used[pin] = sig
    if cfg["swclk"] == 0 or cfg["swdio"] == 0:
        raise ValueError("SWCLK and SWDIO cannot be disabled (must be valid pins).")

    if cfg["bitstream_id"] == 2:
        # GPIO mode can route only the five signals wired to GPIO8.
        g8 = b["gpio8_pins"]
        pins = [cfg[s] for s in ("swdio", "swclk", "nrst", "tdi", "tdo")]
        if any(pin and pin not in g8 for pin in pins):
            raise ValueError("GPIO mode requires GPIO8 pins")
        cfg["gpio_bank"] = 8
        cfg["gpio_bits"] = [g8.index(pin) if pin else 0xFF for pin in pins]

    head = struct.pack(
        "<II17B3s",
        cfg["magic0"], cfg["magic1"], cfg["version"],
        cfg["package_id"], cfg["bitstream_id"], cfg["num_pads"],
        cfg["swclk"], cfg["swdio"], cfg["tdi"], cfg["tdo"],
        cfg["nrst"], cfg["ntrst"], cfg["dir"],
        cfg["gpio_bank"],
        cfg["gpio_bits"][0], cfg["gpio_bits"][1], cfg["gpio_bits"][2],
        cfg["gpio_bits"][3], cfg["gpio_bits"][4],
        cfg["reserved"],
    )
    crc = zlib.crc32(head) & 0xFFFFFFFF
    packed = head + struct.pack("<I", crc)
    assert len(packed) == STRUCT_SIZE
    out = bytearray(blob)
    out[off:off + STRUCT_SIZE] = packed
    cfg["crc32"] = crc
    cfg["crc_ok"] = True
    return out


def flash_via_uart_isp(bin_path: Path, port: str, baud: int) -> int:
    """Flash AG32 ROM UART0 bootloader (BOOT0=1, BOOT1=0; STM32 AN3155 compatible)."""
    try:
        import serial  # type: ignore
    except ImportError:
        print("ERROR: pyserial is required for --flash uart (install with: pip install pyserial).", file=sys.stderr)
        return 2

    ACK = 0x79
    data = bin_path.read_bytes()
    if len(data) % 4:
        data += b"\xFF" * (4 - (len(data) % 4))
    base = 0x80000000

    def expect_ack(ser, ctx: str, timeout_s: float = 2.0) -> None:
        ser.timeout = timeout_s
        b = ser.read(1)
        if not b or b[0] != ACK:
            got = f"0x{b[0]:02X}" if b else "timeout"
            raise RuntimeError(f"UART ISP {ctx} failed (expected ACK 0x79, got {got})")

    def send_cmd(ser, cmd: int, timeout_s: float = 2.0) -> None:
        ser.write(bytes([cmd, cmd ^ 0xFF]))
        expect_ack(ser, f"cmd 0x{cmd:02X}", timeout_s)

    def send_addr(ser, addr: int) -> None:
        ab = struct.pack(">I", addr)
        csum = ab[0] ^ ab[1] ^ ab[2] ^ ab[3]
        ser.write(ab + bytes([csum]))
        expect_ack(ser, f"addr 0x{addr:08X}")

    print(f"AG32 UART ISP: opening {port} @ {baud} baud (ensure BOOT0=1, BOOT1=0 and reset board)...")
    with serial.Serial(port, baud, bytesize=8, parity=serial.PARITY_EVEN, stopbits=1, timeout=0.3) as ser:
        synced = False
        for _ in range(15):
            ser.reset_input_buffer()
            ser.write(b"\x7F")
            r = ser.read(1)
            if r and r[0] == ACK:
                synced = True
                break
        if not synced:
            print("ERROR: AG32 UART0 bootloader did not respond to 0x7F sync. Check BOOT0=1, TX/RX wiring, and reset.", file=sys.stderr)
            return 1
        print("  Sync OK (0x79)")

        # Erase 4 KiB sectors via Extended Erase (0x44) in batches of 32 pages
        n_sectors = (len(data) + 0xFFF) // 0x1000
        print(f"  Erasing {n_sectors} sectors ({n_sectors * 4} KiB)...")
        for s0 in range(0, n_sectors, 32):
            batch = list(range(s0, min(s0 + 32, n_sectors)))
            send_cmd(ser, 0x44)
            pkt = bytearray(struct.pack(">H", len(batch) - 1))
            for p in batch:
                pkt.extend(struct.pack(">H", p))
            csum = 0
            for byte in pkt:
                csum ^= byte
            pkt.append(csum)
            ser.write(pkt)
            expect_ack(ser, f"erase sectors {batch[0]}..{batch[-1]}", timeout_s=15.0)

        # Write Memory (0x31) in 256-byte frames
        print(f"  Programming {len(data)} bytes to 0x{base:08X}...")
        for off in range(0, len(data), 256):
            chunk = data[off:off + 256]
            send_cmd(ser, 0x31)
            send_addr(ser, base + off)
            n_m1 = len(chunk) - 1
            csum = n_m1
            for byte in chunk:
                csum ^= byte
            ser.write(bytes([n_m1]) + chunk + bytes([csum]))
            expect_ack(ser, f"write @ 0x{base + off:08X}", timeout_s=5.0)
            if (off + len(chunk)) % 16384 == 0 or (off + len(chunk)) == len(data):
                done = off + len(chunk)
                print(f"    {done} / {len(data)} bytes ({done * 100 // len(data)}%)")

        # Verify first & last 256 bytes + AG32PINS page via Read Memory (0x11)
        print("  Verifying written image...")
        for off in range(0, len(data), 256):
            chunk = data[off:off + 256]
            send_cmd(ser, 0x11)
            send_addr(ser, base + off)
            n_m1 = len(chunk) - 1
            ser.write(bytes([n_m1, n_m1 ^ 0xFF]))
            expect_ack(ser, f"read @ 0x{base + off:08X}")
            ser.timeout = 2.0
            got = ser.read(len(chunk))
            if got != chunk:
                print(f"ERROR: Verify mismatch at offset 0x{off:06X}!", file=sys.stderr)
                return 1
        print("  Verify PASSED! Set BOOT0=0 and reset board to run ProbeX.")
    return 0


def flash_binary(bin_path: Path, method: str, speed_khz: int, chip: str,
                 adapter: str, transport: str, serial_port: str | None, baud: int) -> int:
    if method in ("dap", "openocd"):
        exe = shutil.which("openocd")
        if not exe:
            print("ERROR: 'openocd' not found on PATH. Install stock OpenOCD (apt/brew/xPack OpenOCD) and retry.", file=sys.stderr)
            return 2
        cfg_path = Path(__file__).resolve().with_name("ag32_dap_flash.cfg")
        if not cfg_path.is_file():
            print(f"ERROR: OpenOCD flash script not found: {cfg_path}", file=sys.stderr)
            return 2
        cmd = [
            exe,
            "-c", f"set ADAPTER {adapter}",
            "-c", f"set TRANSPORT {transport}",
            "-c", f"set SPEED {speed_khz}",
            "-f", cfg_path.as_posix(),
            "-c", f"ag32_flash_write {{{bin_path.resolve().as_posix()}}}",
            "-c", "shutdown",
        ]
        print(">>>", " ".join(cmd))
        return subprocess.run(cmd).returncode
    if method == "uart":
        if not serial_port:
            print("ERROR: --port COMx (or /dev/ttyUSB0) is required with --flash uart.", file=sys.stderr)
            return 2
        return flash_via_uart_isp(bin_path, serial_port, baud)
    if method == "probe-rs":
        exe = shutil.which("probe-rs")
        if not exe:
            print("ERROR: 'probe-rs' not found on PATH.", file=sys.stderr)
            return 2
        cmd_dl = [
            exe, "download", "--binary-format", "bin", "--base-address", "0x80000000",
            "--chip", chip, "--protocol", "swd", "--speed", str(speed_khz), "--verify", str(bin_path),
        ]
        cmd_rst = [exe, "reset", "--chip", chip, "--protocol", "swd", "--speed", str(speed_khz)]
        print(">>>", " ".join(cmd_dl))
        r = subprocess.run(cmd_dl)
        if r.returncode != 0:
            return r.returncode
        print(">>>", " ".join(cmd_rst))
        return subprocess.run(cmd_rst).returncode
    raise ValueError(f"Unsupported flash method: {method}")


def main() -> int:
    ap = argparse.ArgumentParser(description="AG32 ProbeX zero-compiler pin remapper & flasher")
    ap.add_argument("--show", choices=["q32", "l48", "l100", "all"], help="Show official board pinout table")
    ap.add_argument("--inspect", type=Path, help="Inspect embedded AG32PINS config inside a firmware .bin")
    ap.add_argument("--in", dest="in_bin", type=Path, help="Input firmware .bin (e.g. ProbeX-AG32-l48-tcx-fpga.bin)")
    ap.add_argument("--out", dest="out_bin", type=Path, help="Output patched .bin (defaults to <in>_custom.bin)")
    for sig in SIGNALS:
        ap.add_argument(f"--{sig}", help=f"Assign {sig.upper()} to PIN_N, header label (U4-5/H6-4), or 'none'")
    ap.add_argument("--interactive", action="store_true", help="Interactively prompt for each signal pin")
    ap.add_argument("--flash", choices=["dap", "openocd", "uart", "probe-rs"],
                    help="Flash output .bin to 0x80000000 (dap/openocd=stock OpenOCD + ag32_dap_flash.cfg, uart=ROM ISP)")
    ap.add_argument("--adapter", default="cmsis-dap", help="OpenOCD adapter for --flash dap (default: cmsis-dap)")
    ap.add_argument("--transport", choices=["swd", "jtag"], default="swd", help="SWD/JTAG transport for --flash dap")
    ap.add_argument("--speed", type=int, default=4000, help="SWD/JTAG flash speed in kHz (default: 4000; auto-boosts to 8000 on PLL)")
    ap.add_argument("--port", help="Serial port for --flash uart (e.g. COM5 or /dev/ttyUSB0)")
    ap.add_argument("--baud", type=int, default=115200, help="UART ISP baud rate (default: 115200)")
    ap.add_argument("--chip", default="AG32VF407", help="probe-rs chip name (default: AG32VF407)")
    args = ap.parse_args()

    if args.show:
        pkgs = [48, 32, 100] if args.show == "all" else [PKG_NAME_TO_ID[args.show]]
        for idx, p in enumerate(pkgs):
            if idx:
                print()
            print_board_table(p)
        return 0

    if args.inspect:
        blob = args.inspect.read_bytes()
        _, cfg = find_pincfg(blob)
        print_cfg(cfg, args.inspect)
        return 0 if cfg["crc_ok"] else 1

    if not args.in_bin:
        ap.print_help()
        return 0

    raw = args.in_bin.read_bytes()
    off, cfg = find_pincfg(raw)
    pkg_id = cfg["package_id"]
    if pkg_id not in BOARD_DB:
        raise ValueError(f"Unsupported package_id={pkg_id} in {args.in_bin}")

    explicit_overrides = any(getattr(args, s) is not None for s in SIGNALS)
    if args.interactive or (not explicit_overrides and not args.flash):
        print_board_table(pkg_id)
        print("\nEnter new pin (PIN_N, header label like U4-15 / H6-4, 'none' to disable, or Enter to keep):")
        for sig in SIGNALS:
            cur = format_pin_label(pkg_id, cfg[sig])
            while True:
                ans = input(f"  {sig.upper():<6} [{cur}]: ").strip()
                if not ans:
                    break
                try:
                    cfg[sig] = parse_pin_spec(ans, pkg_id)
                    break
                except ValueError as exc:
                    print(f"    ! {exc}")
    else:
        for sig in SIGNALS:
            val = getattr(args, sig)
            if val is not None:
                cfg[sig] = parse_pin_spec(val, pkg_id)

    patched = patch_blob(bytearray(raw), off, cfg)
    out_path = args.out_bin or args.in_bin.with_name(f"{args.in_bin.stem}_custom{args.in_bin.suffix}")
    out_path.write_bytes(patched)
    print("\nPatched successfully:")
    print_cfg(cfg, out_path)

    if args.flash:
        return flash_binary(out_path, args.flash, args.speed, args.chip,
                            args.adapter, args.transport, args.port, args.baud)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
