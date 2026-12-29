# AGM AG32 (Official 48-Pin / 32-Pin Dev Boards) Zero-SDK Quickstart

> For existing L100, L48 and Q32 boards use the original filenames without `-tcx-`. Default builds retain the eight-pad FPGA map and GPIO wiring. Only official L48/Q32 TCX boards use `-tcx-` images or `-DAG32_TCX=ON`. The pin tool requires TCX images. GPIO routing is limited to GPIO8.

[English](QUICKSTART.md) | [简体中文](QUICKSTART.zh-CN.md) | [Full Technical & Build Guide](README.md)

> **Black-box guarantee**: Following this guide step-by-step requires **NO AGM Supra, NO AgRV_pio / PlatformIO, NO C compiler, and NO AGM-patched OpenOCD**. With an official 48-pin or 32-pin AG32 dev board and any **CMSIS-DAP** probe (or a cheap USB-TTL adapter), you can optionally remap FPGA debug pins, flash & verify firmware, enumerate driverless ProbeX USB, and debug STM32 / CH32 / RISC-V targets in under 5 minutes.

---

## 0. What You Need

### Hardware
1. **Official AGM TCX AG32 dev board** (either one — both have onboard `USB1` Type-C plug & play, 3.3 V logic):
   - **48-pin official board**: `AG32VF303CCT6` or `AG32VF407CCT6` (`AGRV2KL48`)
   - **32-pin official board**: `AG32VF303KCU6` (`AGRV2KQ32`)
2. **Programmer (either one)**:
   - **Any CMSIS-DAP probe** (recommended — DAPLink, HSLink, akaLink, etc.; J-Link also works)
   - Or, with no debugger at all: any **3.3 V USB-TTL UART adapter** (CH340 / CP2102 / FT232)
3. **DuPont jumper wires + USB-C data cable** (must carry data lines, not a charge-only cable).

### Host Software (Only 2 Standard Open-Source Tools)
1. **Python 3** (3.9+, stdlib only for pin remapping & DAP flashing; add `pip install pyserial` only if using `--flash uart`).
2. **Stock OpenOCD 0.12+** (for CMSIS-DAP flashing — standard upstream builds work directly, **no AGM patch needed**):
   - **Windows**: Download [xPack OpenOCD](https://github.com/xpack-dev-tools/openocd-xpack/releases) and add `bin/` to `PATH` (or `winget install xpack-dev-tools.openocd`).
   - **Ubuntu / Debian / WSL**: `sudo apt update && sudo apt install -y openocd python3`
   - **macOS**: `brew install openocd python3`

### Put These 3 Files in One Folder
Download **`ProbeX-AG32.zip`** from [GitHub Releases](https://github.com/probex-embedded/probex-firmware/releases) (or the `ProbeX-AG32-*` GitHub Actions artifact), verify `ProbeX-AG32.zip.sha256`, and extract into one folder (e.g., `ag32_flash/`):
1. Prebuilt firmware image for your board:
   - 48-pin board → **`ProbeX-AG32-l48-tcx-fpga.bin`**
   - 32-pin board → **`ProbeX-AG32-q32-tcx-fpga.bin`**
2. Pin remapper & one-command flasher: **`ag32_pinmap.py`**
3. Zero-SDK OpenOCD flash script: **`ag32_dap_flash.cfg`**

---

## 1. Check Jumpers & Pin Headers

### Board A: Official 48-Pin Dev Board (`AG32VF303CCT6` / `AG32VF407CCT6`)

1. **Boot jumper**: Leave `H1 (BOOT0)` **open** (`BOOT0 = 0, BOOT1 = 0`, normal Flash boot).
2. **Do not mix up the two USB-C ports**:
   - `U1` (6-pin Type-C, top-left near power LED): **power only** (no USB data lines!).
   - **`USB1` (16-pin Type-C, bottom-right)**: wired directly to `PIN_32 (D−)` / `PIN_33 (D+)`. **Plug your USB data cable into `USB1` after flashing!**
3. **Connect CMSIS-DAP to `J1` (2×5 download header)**:
   ```text
   Official 48-Pin Board — J1 (2x5 Download Header, bottom-left)
         Odd Row       Even Row
      +-----------+-----------+
      | 1  JTCK   | 2  GND    |  <-- Connect CMSIS-DAP SWCLK & GND
      | 3  (NC)   | 4  +3.3V  |  <-- Optional 3.3V power if USB-C not plugged
      | 5  JTMS   | 6  UART0RX|  <-- Connect CMSIS-DAP SWDIO (PIN_34)
      | 7  UART0TX| 8  (NC)   |      (J1-7/6 is ROM ISP only; runtime CDC-UART is on U4-11/12!)
      | 9  (NC)   | 10 (NC)   |
      +-----------+-----------+
   ```
   Only **3 wires** are needed when powered via USB: `J1-1 (JTCK)` ↔ DAP `SWCLK`, `J1-5 (JTMS)` ↔ DAP `SWDIO`, `J1-2 (GND)` ↔ DAP `GND`.

4. **Expansion Header `U4` (2×20, right side — connect your target MCU here after flashing!)**:
   ```text
   Official 48-Pin Board — U4 (2x20 Expansion Header, pins 1..24 active)
               Odd Row                      Even Row
      +------------------------+------------------------+
      |  1  GND                |  2  +5V                |
      |  3  GND   [Target GND] |  4  +3.3V              |
      +========================+========================+
      |  5  IO10  *Def SWCLK   |  6  IO11  *Def SWDIO   | <-- Default 3-wire SWD!
      |  7  IO12  *Def TDI     |  8  IO13  *Def TDO     | <-- Add 2 wires for JTAG
      |  9  IO14  *Def nRESET  | 10  IO15  *Def nTRST   |
      | 11  IO16  *CDC UART TX | 12  IO17  *CDC UART RX | <-- Target UART (works w/o DTR!)
      +========================+========================+
      | 13  IO18  (Remappable) | 14  IO19  (Remappable) |
      | 15  IO21  (Remappable) | 16  IO22  (Remappable) |
      | 17  IO25  (Remappable#)| 18  IO26  (Remappable#)|  #IO25/26 share LED5/LED4
      | 19  IO27  (LED3, rsvd) | 20  IO28  (LED2, rsvd) |
      | 21  IO29  (Remappable*)| 22  IO35  (Remappable) |  *IO29 shares key SW2
      | 23  IO38  (Remappable) | 24  IO39  (Remappable) |
      +------------------------+------------------------+
      (Pins 25..40 are NC; onboard W25Q16 pins PIN_40..46 are automatically protected)
   ```

---

### Board B: Official 32-Pin TCX Dev Board (`AG32VF303KCU6`)

1. **Boot jumper**: Leave top `H1 (BOOT0)` **open** (`BOOT0 = 0, BOOT1 = 0`, normal Flash boot).
2. **Do not mix up the two USB-C ports (same layout as the 48-pin board)**:
   - Left `U1 POWER`: **power only** (no USB data lines!).
   - **Right `USB1` (16-pin Type-C)**: wired directly to `PIN_22 (D−)` / `PIN_23 (D+)`. **Plug your USB data cable into `USB1` after flashing!**
   *(Note: Older dual-system 32-pin boards without onboard `USB1` expose USB on `H5-8/H5-9` and SWD on `J2`; `ag32_pinmap.py` keeps legacy `H6-4..8` / `H5-4..7` aliases working too.)*
3. **Connect CMSIS-DAP to yellow 2×5 download header `J1`**:
   ```text
   Official 32-Pin TCX Board — J1 (2x5 Download Header)
         Odd Row       Even Row
      +-----------+-----------+
      | 1  JTCK   | 2  GND    |  <-- Connect CMSIS-DAP SWCLK & GND
      | 3  JTDO   | 4  +3.3V  |  <-- Optional 3.3V power if USB-C not plugged
      | 5  JTMS   | 6  UART0RX|  <-- Connect CMSIS-DAP SWDIO (PIN_24)
      | 7  UART0TX| 8  (NC)   |      (J1-7/6 is ROM ISP only; runtime CDC-UART is on U4-19/20!)
      | 9  JTDI   | 10 (NC)   |
      +-----------+-----------+
   ```
4. **Expansion Header `U4` (bottom 2×20 yellow header, pins 1..20 active — connect your target MCU here!)**:
   ```text
   Official 32-Pin TCX Board — U4 (2x20 Expansion Header, pins 1..20 active)
               Odd Row                      Even Row
      +------------------------+------------------------+
      |  1  GND                |  2  +5V                |
      |  3  GND   [Target GND] |  4  +3.3V              |
      +========================+========================+
      |  5  IO05  *Def nTRST   |  6  IO07  (Remappable*)|  *IO07 shares key SW2
      |  7  IO08  *Def SWCLK   |  8  IO09  *Def SWDIO   | <-- Default 3-wire SWD!
      |  9  IO10  *Def TDI     | 10  IO11  *Def TDO     | <-- Add 2 wires for JTAG
      | 11  IO12  *Def nRESET  | 12  IO13  (Remappable#)|
      +========================+========================+
      | 13  IO14  (Remappable#)| 14  IO18  (Remappable#)|  #IO13/14/18/19 share LED2..5
      | 15  IO19  (Remappable#)| 16  IO26  (Remappable) |
      | 17  IO27  (Remappable) | 18  IO28  (Remappable) |
      | 19  IO29  *CDC UART TX | 20  IO31  *CDC UART RX | <-- Target UART (works w/o DTR!)
      +------------------------+------------------------+
      (Pins 21..40 are NC; U4-5..18 + J1-7/6 = 16 IOs wired into the hardware crossbar!)
   ```

---

## 2. Flash Firmware (Pick Path A, B, or C)

Open a terminal inside the folder holding the 3 files.

### Path A — Keep Default Header Pins (Fastest, 1 Command)
For 48-pin (substitute `ProbeX-AG32-q32-tcx-fpga.bin` for 32-pin):
```bash
openocd -f ag32_dap_flash.cfg -c "ag32_flash_write ProbeX-AG32-l48-tcx-fpga.bin" -c "shutdown"
```
> Using J-Link instead of CMSIS-DAP? Add `-c "set ADAPTER jlink"` before `-f`.

**Expected success output (confirm `Verification PASSED!`)**:
```text
AG32: Halted target | DEVICE_ID=0x... | FLASH_OBR=0x... | Image=ProbeX-AG32-l48-tcx-fpga.bin (215644 B)
AG32: Erasing 0x80000000 .. 0x80035000 (212 KiB)...
AG32: Programming 215644 bytes to 0x80000000 via PG|FASTPG...
  programmed 215644 / 215644 bytes (100%)
AG32: Verifying Flash contents...
AG32: Verification PASSED!
AG32: Triggering software reset (SYS->RST_CNTL = 1) and releasing hart...
shutdown command invoked
```
*(With stock OpenOCD 0.12.0, an info line reports automatic ARM `mem_ap (AP#0) + RISC-V DM SBA` fallback — this is expected and completes in ~15–30 s.)*

---

### Path B — Remap FPGA Debug Pins & Flash in One Step (Zero Supra, Zero Compiler!)

1. **List all 16 remappable pins on your board (optional)**:
   ```bash
   python3 ag32_pinmap.py --show l48
   python3 ag32_pinmap.py --show q32
   ```
2. **Interactive wizard (guided prompts, typo-safe)**:
   ```bash
   python3 ag32_pinmap.py --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin --interactive --flash dap
   ```
   Enter header labels (`U4-15`, `H6-4`), chip pins (`PIN_21` / `21`), `none` (to disable & keep Hi-Z), or press Enter to keep the current value.
3. **One-line CLI remap + flash**:
   ```bash
   # 48-pin example: move SWCLK/SWDIO to U4-15/16, nRST to PIN_35, disable nTRST & DIR, then flash
   python3 ag32_pinmap.py \
     --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
     --swclk U4-15 --swdio U4-16 --nrst PIN_35 --ntrst none --dir none \
     --flash dap

   # 32-pin example: move SWCLK/SWDIO/nRST to U4-15/16/18, then flash
   python3 ag32_pinmap.py \
     --in ProbeX-AG32-q32-tcx-fpga.bin --out my_q32.bin \
     --swclk U4-15 --swdio U4-16 --nrst U4-18 --ntrst none --dir none \
     --flash dap
   ```
4. **Inspect any `.bin` later to see its active pins**:
   ```bash
   python3 ag32_pinmap.py --inspect my_l48.bin
   ```

---

### Path C — No CMSIS-DAP? Flash Over USB-TTL UART0 ROM ISP
1. Install `pyserial`: `pip install pyserial`
2. Set board jumpers to **`BOOT0 = 1, BOOT1 = 0`** and press `NRST`.
3. Wire a 3.3 V USB-TTL adapter to `J1` (48-pin) or `J2` (32-pin):
   - USB-TTL **`TX`** ↔ board **`UART0_RX` (Pin 6)**
   - USB-TTL **`RX`** ↔ board **`UART0_TX` (Pin 7)**
   - USB-TTL **`GND`** ↔ board **`GND` (Pin 2)**
4. Run (replace `COM5` with your port, e.g., `/dev/ttyUSB0` on Linux):
   ```bash
   python3 ag32_pinmap.py --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin --flash uart --port COM5
   ```
5. After `Verify PASSED!`, **restore `BOOT0 = 0`** and press `NRST`.

---

## 3. Plug Into USB & Connect Your Target MCU

### Step 1 — Confirm USB Enumeration
Disconnect the programming DAP and plug USB into **`USB1`** on either the 48-pin or 32-pin TCX board (or wire USB D+/D− to `H5-8/H5-9` on legacy 32-pin boards):
- **Windows**: Driverless! Device Manager shows **`ProbeX AG32 FPGA`** (WinUSB) + a new **`USB Serial Device (COMx)`** (CDC-UART0).
- **Linux**: `lsusb` shows `34b7:8003`, and `/dev/ttyACM0` appears. For non-root access:
  ```bash
  echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="34b7", ATTR{idProduct}=="8003", MODE="0666"' | \
    sudo tee /etc/udev/rules.d/99-probex.rules && sudo udevadm control --reload-rules
  ```

### Step 2 — Verify with `probex-cli`
Download [`probex-host-tools`](https://github.com/probex-embedded/probex-host-tools/releases/latest) and run:
```bash
probex-cli probes
probex-cli --probe PXAG-XXXXXXXX probe-info
```

### Step 3 — Wire to a 3.3 V Target (e.g., STM32)

> **Safety**: Fixed **3.3 V logic only** (no level translator or over-voltage protection). Power the target independently at 3.3 V and share `GND`.

| ProbeX Signal | 48-Pin Default | 32-Pin Default | 20-Pin ARM Header | 4-Pin SWD Header |
| :--- | :---: | :---: | :---: | :---: |
| **`GND`** | `U4-1` / `U4-3` | `U4-1` / `U4-3` | Pin 4 / 6 / 8 / 10 | `GND` |
| **`SWCLK`** (req.) | **`U4-5`** (`IO10`) | **`U4-7`** (`IO08`) | Pin 9 | `SWCLK` |
| **`SWDIO`** (req.) | **`U4-6`** (`IO11`) | **`U4-8`** (`IO09`) | Pin 7 | `SWDIO` |
| **`TDI`** (JTAG) | `U4-7` (`IO12`) | `U4-9` (`IO10`) | Pin 5 | — |
| **`TDO`** (JTAG) | `U4-8` (`IO13`) | `U4-10` (`IO11`) | Pin 13 | — |
| **`nRESET`** (opt.) | `U4-9` (`IO14`) | `U4-11` (`IO12`) | Pin 15 | `RST` |
| **CDC TX / RX** | **`U4-11`** (`IO16`) / **`U4-12`** (`IO17`) | **`U4-19`** (`IO29`) / **`U4-20`** (`IO31`) | Cross to target `RX` / `TX` | `300 bps–3 Mbps` (works with any serial terminal, DTR not required) |

Test at `1 MHz` first, then raise up to `20 MHz`:
```bash
probex-cli --probe PXAG-XXXXXXXX --device stm32f103ze --transport swd --clock-hz 1000000 core-info
probex-cli --probe PXAG-XXXXXXXX --device stm32f103ze --transport swd --clock-hz 20000000 core-info
```

---

## 4. Troubleshooting Cheat Sheet

| Symptom | Likely Cause | Fix |
| :--- | :--- | :--- |
| **48-pin board not detected over USB** | Plugged into power-only 6P port **`U1`** | Switch the cable to bottom-right 16P port **`USB1`** and ensure it is a data cable. |
| **32-pin board not detected over USB** | Plugged into power-only left port **`U1 POWER`** (or legacy board without `USB1`) | Switch the cable to right 16P port **`USB1`** (or wire D+/D− to `H5-8/H5-9` on legacy dual-system boards). |
| **OpenOCD cannot find CMSIS-DAP** | Cable loose or Linux USB permissions | Replug DAP; on Linux retry with `sudo` or add a CMSIS-DAP udev rule. |
| **OpenOCD `Failed to halt` / SWD locked** | Prior firmware disabled SWD or misconfigured clocks | Hold `NRST` while starting OpenOCD and release at init, or pass `-c "set CONNECT_UNDER_RESET 1"`. **Universal unbrick**: set **`BOOT0 = 1`**, reset, and flash via Path C (`--flash uart`). |
| **`ag32_pinmap.py` rejects a chosen pin** | Pin is reserved (USB, 8 MHz crystal, self-SWD, UART0, or 48-pin W25Q16) | Run `python3 ag32_pinmap.py --show l48` (or `q32`) and pick from the 16 listed pads. |
| **Forgot which pins a custom `.bin` uses** | Custom patch was saved earlier | Run `python3 ag32_pinmap.py --inspect my_board.bin` to print the embedded mapping and CRC status. |
| **Probe enumerates, but target STM32 won't attach** | Missing GND, swapped SWCLK/SWDIO, unpowered target, or long wires | Verify shared GND and 3.3 V target power; check wiring; start at `--clock-hz 1000000` with wires `<= 15 cm`. |
| **No output on CDC-UART** | Wired to `J1` instead of main header `U4`, TX/RX not crossed, or wrong baud rate | Runtime CDC-UART is on main header **`U4-11/12`** (48-pin) or **`U4-19/20`** (32-pin), NOT `J1`; cross TX → target RX, RX → target TX (works with DTR unchecked in SSCOM/XCOM/VOFA+). |
