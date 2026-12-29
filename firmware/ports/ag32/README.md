# ProbeX on AGM AG32 (`ports/ag32` + `boards/ag32_fpga`)

> For existing L100, L48 and Q32 boards use the original filenames without `-tcx-`. Default builds retain the eight-pad FPGA map and GPIO wiring. Only official L48/Q32 TCX boards use `-tcx-` images or `-DAG32_TCX=ON`. The pin tool requires TCX images. GPIO routing is limited to GPIO8.

[English](README.md) | [简体中文](README.zh-CN.md) | [**Zero-SDK Quickstart (48/32-Pin Boards, Pin Remap & DAP Flash)**](QUICKSTART.md)

Open-source standalone **AG32 (focused on `AG32VF303` / `AG32VF407` 48-pin & 32-pin official dev boards, `AGRV2K` die) + On-Chip 2K-LUT FPGA Hardware-Accelerated ProbeX V2.0 Debugger**, with a **16-pin full-header hardware crossbar** for LQFP48/QFN32, **zero-compiler / zero-Supra binary pin remapping & flashing (`ag32_pinmap.py`)**, CMake `-DAG32_PIN_*` overrides, and automatic **0-LUT 200 MHz ITIM GPIO fallback**.

A single USB 2.0 Full-Speed cable provides **Arm SWD / JTAG**, **RISC-V 4-wire JTAG**, **2-wire cJTAG (OScan1, 0-LUT bit-bang up to 4 MHz on `SWCLK`/`SWDIO`)**, **WCH single-wire SDI & 2-wire RVSWD**, **Cortex-M native debug primitives**, **`ARM_OP_SAMPLE_STREAM (0x10)` zero-jitter 200–300 kS/s hardware-paced sampling**, and a **CDC-ACM UART** bridge.

---

## 1. Supported Chips & Packages

All three mainstream AG32 packages share the same `AGRV2K` die (RV32IMAFC + 128 KiB SRAM + 16 KiB shared I-Cache/ITIM + ChipIdea USB 2.0 FS + 2,112-LUT / 4-M9K FPGA) and run the **exact same MCU firmware**, embedding the matching prebuilt FPGA bitstream from [`fpga/ag32_fpga/prebuilt/`](../../../fpga/ag32_fpga/prebuilt/):

| Package (`-DAG32_PACKAGE=`) | Target Dev Boards / Part Numbers | Flash / SRAM | Hardware Crossbar | Prebuilt FPGA Streamer | Prebuilt 0-LUT All-GPIO |
| :--- | :--- | :---: | :---: | :--- | :--- |
| **`l48`** (`AGRV2KL48`, Primary) | **Official 48-pin dev board** (`AG32VF303CCT6` / `AG32VF407CCT6`) | 256 KiB / 1 MiB | **16-pad (100% of `U4` non-LED header IOs)** | `ag32_fpga_probex_l48.bin` | `ag32_gpio_allpins_l48.bin` |
| **`q32`** (`AGRV2KQ32`, Primary) | **Official 32-pin dev board** (`AG32VF303KCU6`) | 256 KiB / 1 MiB | **16-pad (100% of `H6/H5` & all usable chip IOs)** | `ag32_fpga_probex_q32.bin` | `ag32_gpio_allpins_q32.bin` |
| **`l100`** (`AGRV2KL100`, Legacy) | `AG32VF407VET6`, `AG32VH407` | 1 MiB / 128 KiB | 8-pad (legacy) | `ag32_fpga_probex_l100.bin` | `ag32_gpio_allpins_l100.bin` |

> **256 KiB Flash Floor**: `ag32_flash.ld` enforces `FLASH_SIZE = 256K` so every build (including the embedded `~35 KB` 16-pad FPGA bitstream) is guaranteed to fit inside the smallest `AG32VF303` with >40 KiB to spare.

---

## 2. Flashing & First-Time Bring-Up

The build produces a single self-contained image (`probex` ELF and `probex.bin` @ `0x8000_0000`). On cold boot, `board_profile.c` calls `FCB_AutoDecompress()` directly from Flash to configure the on-chip FPGA (zero SRAM buffer cost) and enumerates as **ProbeX AG32 FPGA** (`VID:PID = 34b7:8003`, serial `PXAG-<8-hex-chip-id>`).

### Option 1 — Any CMSIS-DAP + Stock OpenOCD (Recommended, **Zero AGM SDK**)
[`ag32_dap_flash.cfg`](ag32_dap_flash.cfg) programs AG32's on-chip Flash controller (`0x40001000`) directly in pure OpenOCD Tcl — **no AGM SDK or patched OpenOCD required**. It automatically uses fast `load_image` on `riscv -dap` builds (ProbeX / riscv / AgRV OpenOCD) and seamlessly falls back to standard ARM `mem_ap` + RISC-V DM SBA on **stock upstream OpenOCD 0.12.0** (`apt` / `brew` / xPack):
```bash
# Direct flash with any CMSIS-DAP attached to AG32 self-SWD (2000 kHz)
openocd -f firmware/ports/ag32/ag32_dap_flash.cfg \
  -c "ag32_flash_write ProbeX-AG32-l48-tcx-fpga.bin" -c "shutdown"

# Or remap pins + flash in one command (zero compiler, zero AGM SDK!)
python3 firmware/ports/ag32/ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
  --swclk U4-15 --swdio U4-16 --nrst PIN_35 --ntrst none --dir none \
  --flash dap
```
> Other adapters work out of the box too (e.g., `--adapter jlink` or `-c "set ADAPTER jlink"`).

### Option 2 — USB-TTL via AG32 ROM UART0 ISP (No Debugger Required, **Zero AGM SDK**)
Set the board jumper to **`BOOT0 = 1, BOOT1 = 0`**, reset, connect a 3.3 V USB-TTL to `J1`/`J2` `UART0_TX / UART0_RX`, and run (`pip install pyserial`):
```bash
python3 firmware/ports/ag32/ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin --flash uart --port COM5
```
Restore `BOOT0 = 0` and reset after verification passes.

### Option 3 — `probe-rs` (with AG32 target definition)
```bash
probe-rs download --chip AG32VF407 --protocol swd --speed 2000 --verify build/ag32-gcc/probex
probe-rs reset    --chip AG32VF407 --protocol swd --speed 2000
```

### Verify USB Enumeration (Windows & Linux)
- **Windows**: Driverless WinUSB (MS OS 2.0) for Vendor Tunnel IF0 + native USB Serial (COMx) for CDC-UART IF1/IF2.
- **Linux**: Vendor Bulk IF0 requires no kernel driver (`libusb-1.0`); `cdc_acm` binds IF1/IF2 as `/dev/ttyACM0`. For non-root access, add a udev rule:
  ```udev
  SUBSYSTEM=="usb", ATTR{idVendor}=="34b7", ATTR{idProduct}=="8003", MODE="0666"
  ```
- Confirm with [`probex-cli`](https://github.com/probex-embedded/probex-host-tools/releases/latest) (`v0.2.6+`):
  ```bash
  probex-cli probes
  probex-cli --probe PXAG-XXXXXXXX probe-info
  probex-cli --probe PXAG-XXXXXXXX --device stm32f103ze --transport swd --clock-hz 20000000 core-info
  ```

---

## 3. Official 48-Pin & 32-Pin Dev-Board Header Pinouts

> **3.3 V Logic Only**: Connect only to **3.3 V** targets with a shared GND and independent target power. There is no onboard VTref sensing, level translator, or over-voltage protection unless added externally.

### Official 48-Pin Dev Board (`AG32VF303CCT6` / `AG32VF407CCT6`, `AGRV2KL48`)
- **USB (Plug & Play)**: Onboard `USB1` (16P Type-C) connects directly to `PIN_32 (USBDM)` / `PIN_33 (USBDP)`.
- **Self-Debug & ROM ISP**: Download header `J1` exposes `PIN_34 (JTMS)`, `PIN_37 (JTCK)`, and ROM ISP `UART0` (`PIN_30/31` when `BOOT0=1`).
- **Runtime CDC-ACM UART (`300 bps–3 Mbps`, DTR not required)**: Routed directly onto main header **`U4-11` (`PIN_16 TX`) / `U4-12` (`PIN_17 RX`)**, immediately beside the 6 default debug pins (`U4-5..10`), backed by `1 KiB` TX + `1 KiB` IRQ RX rings (works out of the box with SSCOM / XCOM / VOFA+ / PuTTY, live-verified at `1 Mbps` full-duplex concurrently with 20 MHz SWD & ARM-JTAG).
- **2×20 Expansion Header `U4`** (`U4-1/3 = GND`, `U4-4 = +3.3V`): the remaining **16 IOs on `U4-5..10, 13..18, 21..24`** are wired into the 16-pad hardware crossbar, keeping onboard `W25Q16` (`PIN_40..46`) and 50 MHz osc (`PIN_2`) untouched:

| Signal | Default Chip Pin | `U4` Header | Target Signal | Full 16-Pad Remappable Pool |
| :--- | :---: | :---: | :--- | :--- |
| **`SWCLK / TCK`** | `PIN_10` | **`U4-5`** (`IO10`) | `SWCLK` / `JTAG TCK` / `cJTAG TCKC` / `RVSWD SWCLK` | `U4-5..10, 13..16`: `PIN_10, 11, 12, 13, 14, 15, 18, 19, 21, 22` |
| **`SWDIO / TMS`** | `PIN_11` | **`U4-6`** (`IO11`) | `SWDIO` / `JTAG TMS` / `cJTAG TMSC` / `WCH SWIO` | `U4-22..24`: `PIN_35, 38(JTDI), 39(JTDO)` |
| **`TDI`** | `PIN_12` | **`U4-7`** (`IO12`) | `JTAG TDI` | `U4-21`: `PIN_29` (`SW2`), `U4-17..18`: `PIN_25, 26` (`LED5/4`) |
| **`TDO`** | `PIN_13` | **`U4-8`** (`IO13`) | `JTAG TDO` | *CDC-ACM UART0 fixed on **`U4-11` (`PIN_16 TX`) / `U4-12` (`PIN_17 RX`)*** |
| **`nRESET`** | `PIN_14` | **`U4-9`** (`IO14`) | `nRESET` (open-drain) | *`0-LUT gpio-allpins` uses the exact same default header & UART0 pins* |
| **`nTRST`** | `PIN_15` | **`U4-10`** (`IO15`) | `nTRST` (or `none` to disable) | |
| **`DIR`** | Disabled | — | Optional external buffer direction | |

### Official 32-Pin TCX Dev Board (`AG32VF303KCU6`, `AGRV2KQ32`)
- **USB (Plug & Play)**: The current TCX 32-pin board shares the 48-pin form factor with onboard **`USB1` (16P Type-C)** wired straight to `PIN_22 (USBDM)` / `PIN_23 (USBDP)` (legacy dual-system boards without `USB1` break out USB on `H5-9/H5-8`).
- **Self-Debug & ROM ISP**: Yellow 2×5 header `J1` exposes `PIN_24 (JTMS)`, `PIN_25 (JTCK)`, and ROM ISP `UART0` (`PIN_20/21` when `BOOT0=1`).
- **Runtime CDC-ACM UART (`300 bps–3 Mbps`, DTR not required)**: Routed directly onto main header **`U4-19` (`PIN_29 TX`) / `U4-20` (`PIN_31 RX`)** (two clean non-LED/non-key IOs at the end of `U4`).
- **Bottom 2×20 Expansion Header `U4`** (`U4-1/3 = GND`, `U4-4 = +3.3V`): the remaining **14 `U4` IOs (`U4-5..18`) + `J1-7/6` (`PIN_20/21`)** are wired into the 16-pad hardware crossbar:

| Signal | Default Chip Pin | `U4` Header (Legacy) | Target Signal | Full 16-Pad Remappable Pool |
| :--- | :---: | :---: | :--- | :--- |
| **`SWCLK / TCK`** | `PIN_8` | **`U4-7`** (`IO08` / `H6-4`) | `SWCLK` / `JTAG TCK` / `cJTAG TCKC` / `RVSWD SWCLK` | Clean pins `U4-5, 7..11, 16..18`: `PIN_5, 8, 9, 10, 11, 12, 26, 27, 28` |
| **`SWDIO / TMS`** | `PIN_9` | **`U4-8`** (`IO09` / `H6-5`) | `SWDIO` / `JTAG TMS` / `cJTAG TMSC` / `WCH SWIO` | Shared with onboard key/LEDs (clean on custom PCB): |
| **`TDI`** | `PIN_10` | **`U4-9`** (`IO10` / `H6-6`) | `JTAG TDI` | `U4-6(PIN_7 SW2), U4-12..15(PIN_13/14/18/19 LED2..5), J1(PIN_20/21)` |
| **`TDO`** | `PIN_11` | **`U4-10`** (`IO11` / `H6-7`) | `JTAG TDO` | *CDC-ACM UART0 fixed on **`U4-19` (`PIN_29 TX`) / `U4-20` (`PIN_31 RX`)*** |
| **`nRESET`** | `PIN_12` | **`U4-11`** (`IO12` / `H6-8`) | `nRESET` (open-drain) | *`0-LUT gpio-allpins` uses the exact same default header & UART0 pins* |
| **`nTRST`** | `PIN_5` | **`U4-5`** (`IO05` / `H5-4`) | `nTRST` (or `none` to disable) | |
| **`DIR`** | Disabled | — | Optional external buffer direction | |

### Connecting to a 20-Pin Cortex-M Header (STM32)
- **SWD (3 wires)**: `GND` → pin 4, `SWDIO` (48-pin `U4-6` / 32-pin `U4-8`) → pin 7, `SWCLK` (48-pin `U4-5` / 32-pin `U4-7`) → pin 9.
- **Arm JTAG (add 2 wires)**: `TDI` (`U4-7` / `U4-9`) → pin 5, `TDO` (`U4-8` / `U4-10`) → pin 13.
- **Optional Reset**: `nRESET` (`U4-9` / `U4-11`) → pin 15.
- Start at `1 MHz` to verify `DPIDR = 0x1BA01477` (SWD) or `IDCODE = 0x3BA00477` (STM32F1 JTAG), then raise up to `20 MHz`.

---

## 4. Remap Pins & Flash Directly (Zero Supra, Zero Compiler!)

Every built `probex.bin` embeds a 32-byte `AG32PINS` configuration block protected by IEEE CRC32. On boot, firmware resolves the physical chip pin numbers to the 16-pad hardware crossbar (`PIN_MUX_EXT0/1` @ `0x34/0x38`) or 0-LUT `GPIOx` bank.

### Option A — Zero-Compiler Binary Patch & Flash (Recommended)
Using only Python 3 standard library, [`ag32_pinmap.py`](ag32_pinmap.py) patches any downloaded `probex.bin` by **chip pin (`PIN_21`)** or **official header label (`U4-15` / `H6-4` / `H5-5`)**, validates against reserved USB/crystal/Flash/duplicate pins, and optionally flashes immediately via `probe-rs` or `openocd`:

```bash
# 1. Print official 48-pin / 32-pin header tables
python3 firmware/ports/ag32/ag32_pinmap.py --show l48
python3 firmware/ports/ag32/ag32_pinmap.py --show q32

# 2. Inspect active pin mapping inside any .bin
python3 firmware/ports/ag32/ag32_pinmap.py --inspect ProbeX-AG32-l48-tcx-fpga.bin

# 3. Remap pins & flash via CMSIS-DAP + stock OpenOCD in one command (zero compiler, zero AGM SDK!)
python3 firmware/ports/ag32/ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
  --swclk U4-15 --swdio U4-16 --nrst PIN_35 --ntrst none --dir none \
  --flash dap

# 4. Interactive wizard
python3 firmware/ports/ag32/ag32_pinmap.py --in ProbeX-AG32-q32-tcx-fpga.bin --interactive --flash dap
```

### Option B — Source / CMake Override (Zero Supra)
1. **FPGA-Accelerated Mode (`-DAG32_BITSTREAM_MODE=fpga`, default)**:
   Pass chip pin numbers directly to CMake (`0` = disabled / Hi-Z):
   ```bash
   cmake -S firmware -B firmware/build/ag32-l48 -G Ninja ... \
     -DAG32_TCX=ON -DAG32_PACKAGE=l48 -DAG32_BITSTREAM_MODE=fpga \
     -DAG32_PIN_SWCLK=21 -DAG32_PIN_SWDIO=22 -DAG32_PIN_NRST=35 -DAG32_PIN_NTRST=0
   ```
2. **0-LUT All-GPIO + Hard-AF Mode (`-DAG32_BITSTREAM_MODE=gpio-allpins`)**:
   Embeds `ag32_gpio_allpins_{l48,q32,l100}.inc` (`0 LUT / 0 M9K`, **`200 MHz SYSCLK / 100 MHz BUSCLK`**) with default pins aligned identically to FPGA mode.

Full per-package pin maps and peripheral PinMux status are documented in [`fpga/ag32_fpga/README.md`](../../../fpga/ag32_fpga/README.md).

---

## 5. Live-Silicon Verified Performance

Measured on real **`AG32VF407`** silicon over USB 2.0 Full-Speed (`PROBER_MAX_WIRE_PAYLOAD=4080`, `0` USB retries/watchdogs, verified on both Windows 11 xHCI and Linux WSL `libusb-1.0` + `cdc_acm`):
- **FPGA mode**: `160 MHz SYSCLK / 80 MHz FAB_CLK / 60 MHz USB` (`PLLVCO = 480 MHz`, `1,759/2,112 LUT (83%)` for 16-pad `L48/Q32`, `1,576/2,112 LUT (74%)` for 8-pad `L100`, `3/4 M9K`, positive setup & hold slack on all 3 packages).
- **0-LUT `gpio-allpins` mode**: `200 MHz SYSCLK / 100 MHz BUSCLK / 60 MHz USB` (`PLLVCO = 600 MHz`, `0 LUT / 0 M9K`).
- **Latest upstream `v0.5.6` (`022a6da`) live verification (`AG32VF407` → `STM32F103ZET6`)**: verified SWD APv2 block-read capability (`DFP_CAPS swd=0xFBDB`), PR #19 ARM-JTAG MEM-AP bus-fault same-session recovery, 2-in-flight pipelined SRAM throughput (**SWD 20 MHz: `1.017 MB/s` Read / `0.927 MB/s` Write**; **ARM-JTAG 20 MHz 2-TAP: `1.022 MB/s` Read / `0.922 MB/s` Write**, 508 KiB bit-exact verified), **`1,000,000 bps` full-duplex CDC-ACM UART0 (`dtr=False` ordinary serial terminal compatible, `123/123` physical-wire frames `0` err) running concurrently with 20 MHz SWD & ARM-JTAG (`256 KiB` SRAM reads, `0` USB retries/watchdogs)**, and `ag32_dap_flash.cfg` zero-SDK flash/verify/auto-reboot.

### Bulk Memory Throughput (`probex-cli ram-speed`, Verified & Restored)

| Mode & Target | Wire Clock (ILA-verified) | Read (`B/s`) | Write (`B/s`) | Notes |
| :--- | :---: | :---: | :---: | :--- |
| **FPGA ARM-JTAG HW-Burst** (`STM32F103ZET6` @ 64 MHz) | **20.0 MHz** (50.0% duty) | **`1,020,103 B/s`** | **`905,257 B/s`** | 64 KiB × 16 runs (1 MiB); beats Pico 2 Write (`880 KB/s`) |
| **FPGA ARM SWD HW-Burst** (`STM32F103ZET6` @ 64 MHz) | **20.0 MHz** (50.0% duty) | **`1,016,860 B/s`** | **`904,632 B/s`** | 64 KiB × 16 runs (1 MiB); beats Pico 2 Write (`881 KB/s`) |
| **FPGA ARM SWD HW-Burst** (`STM32F103ZET6` @ 8 MHz HSI) | **20.0 MHz** (50.0% duty) | **`1,001,832 B/s`** | **`900,981 B/s`** | Hardware Auto-WAIT retry handles slow target seamlessly |
| **FPGA WCH 2-Wire RVSWD** (`CH32V467VET6`, ITIM + 4-pair) | **20.0 MHz** (50.0% duty) | **`621,899 B/s`** | **`624,692 B/s`** | 32 KiB × 8 runs via QingKe progbuf, 80 MHz ILA verified |
| **0-LUT ITIM GPIO WCH RVSWD** (`CH32V467VET6`, `200/100 MHz`) | **6.5–7.3 MHz TX / 5.0 MHz RX** | **`263,161 B/s`** | **`296,034 B/s`** | 32 KiB × 6 runs, 76.2% bus util., zero LUT |
| **0-LUT ITIM GPIO SWD** (`STM32F103ZET6`, pure-C `GPIO0`) | **8–10 MHz** | `231,510 B/s` | `240,404 B/s` | Zero-Supra pure-C pin remap fallback |

### Continuous Hardware-Paced Sampling (`ARM_OP_SAMPLE_STREAM 0x10`, `STM32F103ZET6` `DWT->CYCCNT @ 64 MHz`)

| Protocol & Encoding @ 20 MHz | Target Rate | Samples Captured | USB FS Rate | 80 MHz HW Grid (`min/med/max`) | Target `64 MHz DWT` Stdev | Integrity |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **SWD Enc 5** (Uncompressed `256×u32`) | **`200.000 kS/s`** | **524,288** (`2.626 s`) | **`818.2 KB/s`** | **`400 / 400 / 400`** (`5.0000 µs`, **`0.00 ns`**) | **`12.5 ns`** (<1 target clk) | `dropped=0`, `missed=0`, `2048/2048` CRC32 PASS |
| **SWD Enc 4** (Adaptive) | **`200.000 kS/s`** | **65,536** (`0.328 s`) | `126.1 KB/s` | **`400 / 400 / 400`** (`5.0000 µs`, **`0.00 ns`**) | **`12.9 ns`** | `dropped=0`, `missed=0`, `256/256` CRC32 PASS |
| **SWD Enc 4** (Adaptive) | **`250.000 kS/s`** | **65,536** (`0.262 s`) | `157.4 KB/s` | **`320 / 320 / 320`** (`4.0000 µs`, **`0.00 ns`**) | **`11.2 ns`** | `dropped=0`, `missed=0`, `256/256` CRC32 PASS |
| **SWD Enc 4** (Adaptive, `code=1`) | **`300.000 kS/s`** | **65,536** (`0.221 s`) | `187.8 KB/s` | **`267 / 267 / 267`** (`3.3375 µs`, **`0.00 ns`**) | **`18.5 ns`** | `dropped=0`, `missed=0`, `256/256` CRC32 PASS |
| **ARM-JTAG Enc 5** (Uncompressed) | **`200.000 kS/s`** | **65,536** (`0.332 s`) | **`808.9 KB/s`** | **`400 / 400 / 400`** (`5.0000 µs`, **`0.00 ns`**) | verified | `dropped=0`, `missed=0`, `256/256` CRC32 PASS |
| **ARM-JTAG Enc 4** (Adaptive) | **`250.000 kS/s`** | **65,536** (`0.264 s`) | `28.3 KB/s` | **`320 / 320 / 320`** (`4.0000 µs`, **`0.00 ns`**) | verified | `dropped=0`, `missed=0`, `256/256` CRC32 PASS |

### Single-Frame Periodic Sampling (`ARM_OP_PERIODIC_DUMP 0x07`, `STM32F103ZET6` @ 64 MHz)

| Protocol @ 20 MHz | Free-Run Max (`period=0 µs`) | `5 µs` (200 kHz) | `10 µs` (100 kHz) | `20 µs` (50 kHz) |
| :--- | :---: | :---: | :---: | :---: |
| **FPGA ARM SWD** (`zero-stat` ITIM fast path) | **`217.4 kHz`** (`4.600 µs` med, `4.162 µs` min, `214.2 kHz` avg) | **`193.2 kHz`** (`48.3 ns` stdev) | `99.0 kHz` (`43.8 ns`) | `49.6 kHz` (`44.2 ns`, 0 spikes) |
| **FPGA ARM-JTAG** (pipelined ITIM `scan35`) | **`212.2 kHz`** (`4.713 µs` med, `36 ns` target stdev) | **`193.7 kHz`** (`5.162 µs` med) | `98.6 kHz` (`118 ns`) | `49.7 kHz` (`17 ns` probe / `29 ns` target) |

---

## 6. Architecture & Silicon Engineering Notes

### Single-Core RV32 + 80 MHz FPGA Autonomous Sampling Engine
Unlike dual-core MCUs (e.g., RP2350 Core 0 + Core 1), AG32 has a **single RV32 core** paired with an **80 MHz on-chip FPGA**. For continuous `ARM_OP_SAMPLE_STREAM (0x10)`:
- The **FPGA (`ENABLE_PACED=1`) acts as the hard real-time sampling core**: a TX hardware replay loop (`sync_fifo_sdp.v`, 4-bit `loop_len` `1..15`, 8-bit `loop_rem` `0=infinite`) repeatedly executes `OP_PACE_MARK` + `OP_SWD_XFER` / `OP_ARM_JTAG_DRW(stream_emit_all=1)` on an exact **12.5 ns crystal-locked 80 MHz grid** (zero CPU/USB-ISR jitter, zero cumulative drift).
- A **512×32 dual-M9K RX FIFO** buffers up to **`1.28 ms` at `200 kS/s`** (256 `(timestamp, value)` pairs), decoupling USB FS 1 ms frame bursts. If an unrecoverable bus error or `RX_OVF` ever occurs, `ag32_ahb_probex_top.v` latches `STAT[16]` and **auto-halts the hardware loop** so `(timestamp, value)` words never desynchronize.
- The **RV32 CPU** drains M9K batches into a **16-block (`32 KiB`) SRAM ring queue** (`20.5 ms` @ `200 kS/s`), runs IEEE CRC32 + adaptive ZigZag/XOR/step encoding (Encodings `0..5`), and chains multi-block USB Bulk IN transfers (`s_vendor_next_slot`) via ChipIdea USB FS (`EP 0x81/0x02` Vendor, `EP 0x83/0x04/0x85` CDC).

### `ARM_OP_SAMPLE_STREAM (0x10)` Protocol Notes on AG32
- Implements upstream ProbeX `ARM_OP_SAMPLE_STREAM (0x10)` Encodings **`0` (raw), `1` (timing residuals), `2` (timing + ZigZag/XOR), `3` (banked 1–4 lanes + step predictor), `4` (grid + adaptive + multi-block USB coalescing), and `5` (grid + uncompressed `256×u32` + IEEE CRC32)** through the standard `PROBEX_ARM_WORKER=1` hook (`boards/ag32_fpga/ag32_arm_stream.c`, zero edits to `firmware/src/`).
- **Timestamp clock**: 24-bit hardware cycle counter ticking at **`FAB_CLK = 80 MHz` (`12.5 ns/tick`)** — `200 kS/s = 400 ticks`, `250 kS/s = 320 ticks`, `300 kS/s = 267 ticks`. The exact nominal tick interval is reported in the block header / terminal receipt.
- **1-lane posted-read alignment**: On both SWD (`DRW`) and ARM-JTAG (`AP DRW`), the FPGA issues one pre-loop priming read and captures the final trailing read via `RDBUFF` after stopping the loop, guaranteeing exact 1-to-1 alignment between sample `i` and timestamp `i`.
- **Clean stop sequence**: `ag32_dbg_fpga_paced_stop()` writes `CTRL = 0U` (stopping TX loop fetch cleanly after the in-flight frame), holds `SWCLK/TCK=0` via `RAW_EN`, pulses `SOFT_RST`, restores `OP_CFG`, and releases `RAW_EN` with zero pin glitches.

### Silicon Pitfalls Guarded Permanently
1. **16 KiB 4-Way Shared I-Cache/ITIM**: Under Flash-XIP boot (`_init` executes from `0x8000_0000`), `.text.itim` must stay **`<= 12,288 B`** (`3/4` ways) so at least 1 way (`4 KiB`) remains I-Cache for Flash execution. Enforced permanently via `ASSERT(__itim_text_size <= 12288)` in [`ag32_flash.ld`](ag32_flash.ld).
2. **Cross-OS `.text.sram` Placement (`*.c.o*`)**: `ag32_flash.ld` matches `*.c.o*` so all 11 hot-path SRAM rules (USB DCD, ChipIdea driver, SWD/JTAG/RVSWD/stream hot loops) match identically on both Linux (`.c.o`) and Windows (`.c.obj`).
3. **PLL & Signal Integrity**: `PLLVCO` stays well below 1200 MHz (`480 MHz` in FPGA mode, `600 MHz` in 0-LUT mode) for instant silicon lock and exact `60.000 MHz` USB clock; `dbg_pad` keeps default 8 mA drive (`CFG_PDRCTRL=4'b0100`) to avoid ringing on 100 Ω traces.

---

## 7. Building Firmware (Linux & Windows, GCC or Clang)

Users do **not** need AGM Supra or Clang — standard RISC-V GCC works out of the box on both **Linux** and **Windows**.

### Step 1 — Fetch Open-Source Dependencies
```bash
mkdir -p firmware/build/deps
git clone https://github.com/OS-Q/framework-agrv_sdk.git firmware/build/deps/agrv_sdk
git -C firmware/build/deps/agrv_sdk checkout 3c729cb4745330e8cd1c9aac48c73bdf997fc9b0
git clone https://github.com/cherry-embedded/CherryUSB.git firmware/build/deps/CherryUSB
git -C firmware/build/deps/CherryUSB checkout b6076abe8b1ebd38416ceed27b30d9533f870970
```

### Step 2 — Install RISC-V GCC
- **Ubuntu / Debian / WSL (Linux)**:
  ```bash
  sudo apt-get update && sudo apt-get install -y cmake ninja-build gcc-riscv64-unknown-elf picolibc-riscv64-unknown-elf
  ```
  `gcc-ag32.cmake` automatically detects `/usr/lib/picolibc/riscv64-unknown-elf/picolibc.specs` when no sibling newlib is present — zero extra flags needed.
- **Windows**: Install [xPack RISC-V GCC (`riscv-none-elf-gcc`)](https://github.com/xpack-dev-tools/riscv-none-elf-gcc-xpack/releases) or use the GCC bundled with `AgRV_pio` (`set AGRV_SDK_DIR=C:\AgRV_pio` or add `bin/` to `PATH`).

### Step 3 — Configure & Build (`-DAG32_PACKAGE=l100|l48|q32`, `-DAG32_BITSTREAM_MODE=fpga|gpio-allpins|none`)

**Option A — RISC-V GCC (Recommended)**
```bash
cmake -S firmware -B firmware/build/ag32-gcc -G Ninja \
  -DPROBEX_PORT=ag32 \
  -DCMAKE_TOOLCHAIN_FILE=ports/ag32/gcc-ag32.cmake \
  -DAG32_SDK_DIR="$PWD/firmware/build/deps/agrv_sdk" \
  -DPROBEX_CHERRYUSB_DIR="$PWD/firmware/build/deps/CherryUSB" \
  -DAG32_TCX=ON -DAG32_PACKAGE=l48 \
  -DAG32_BITSTREAM_MODE=fpga
cmake --build firmware/build/ag32-gcc
```

**Option B — RISC-V Clang / LLD**
```bash
cmake -S firmware -B firmware/build/ag32-clang -G Ninja \
  -DPROBEX_PORT=ag32 \
  -DCMAKE_TOOLCHAIN_FILE=ports/ag32/clang-ag32.cmake \
  -DRISCV_CLANG_ROOT=/path/to/riscv-clang \
  -DAG32_SDK_DIR="$PWD/firmware/build/deps/agrv_sdk" \
  -DPROBEX_CHERRYUSB_DIR="$PWD/firmware/build/deps/CherryUSB" \
  -DAG32_TCX=ON -DAG32_PACKAGE=l48 \
  -DAG32_BITSTREAM_MODE=fpga
cmake --build firmware/build/ag32-clang
```

### Verified Footprint (`v0.5.6`, full protocols + `0x10` 32 KiB ring + `AG32PINS` + embedded bitstream)

| Toolchain & Config | `probex.bin` / Flash (`<= 256 KiB`) | `.text.itim` (`<= 12 KiB`) | `.text.sram` | Total SRAM (`<= 128 KiB`) |
| :--- | :---: | :---: | :---: | :---: |
| **Linux GCC 14.2.0 (`l48/fpga` 16-pad)** | `210.6 KiB` (`215,644 B`) | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0 (`q32/fpga` 16-pad)** | `211.1 KiB` (`216,204 B`) | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0 (`l100/fpga` 8-pad)** | `208.3 KiB` (`213,288 B`) | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0 (`l48/gpio-allpins` 0-LUT)** | `180.4 KiB` (`184,684 B`) | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0 (`q32/gpio-allpins` 0-LUT)** | `179.9 KiB` (`184,260 B`) | `9,944 B` | `11,572 B` | `101.2 KiB` |

---

## 8. Testing & Verification Runbook

1. **Host C11 Unit Test (Linux & Windows, `-Wall -Wextra -Werror`, including cJTAG paths)**:
   ```bash
   cc -std=c11 -Wall -Wextra -Werror -DPROBEX_AG32_HOST_TEST=1 -DPROBEX_ENABLE_CJTAG=1 \
     -Ifirmware/boards/ag32_fpga -Ifirmware/boards -Ifirmware/ports/ag32 \
     -Ifirmware/src -Ifirmware/src/core -Ifirmware/src/jtag -Ifirmware/src/pal \
     -Ifirmware/src/protocol -Ifirmware/src/target -Ifirmware/src/usb \
     firmware/tests/ag32_fpga_stream_test.c firmware/boards/ag32_fpga/ag32_dbg_fpga.c \
     firmware/boards/ag32_fpga/ag32_cjtag.c \
     -o /tmp/ag32_fpga_stream_test && /tmp/ag32_fpga_stream_test
   ```
2. **Upstream Portability Suite (Linux / WSL)**:
   ```bash
   PROBEX_CHERRYUSB_DIR="$PWD/firmware/build/deps/CherryUSB" firmware/scripts/check_portability.sh
   ```
3. **Live-Silicon `0x10` Continuous Sampling Test (Linux & Windows, PyUSB + libusb)**:
   ```bash
   python3 firmware/tests/ag32_0x10_stream_test.py --serial PXAG-XXXXXXXX --target-mhz 64
   ```
4. **FPGA RTL Simulation & Custom Supra Rebuild**: See [`fpga/ag32_fpga/README.md`](../../../fpga/ag32_fpga/README.md) (open-source `iverilog` + `build_ag32_fpga.py`).
