# AG32 On-Chip FPGA Accelerator & Multi-Package Prebuilt Bitstreams (`ag32_fpga`)

> **Target Silicon**: AGM `AGRV2K` die (`AG32VF303` 256 KiB Flash / `AG32VF407` & `AG32VH407` 1 MiB Flash — RV32IMAFC + 128 KiB SRAM + 16 KiB I-Cache/ITIM + ChipIdea USB 2.0 FS + 2,112-LUT / 4-M9K FPGA)  
> **Packages Supported**: **`AGRV2KL100` (LQFP100)**, **`AGRV2KL48` (LQFP48)**, **`AGRV2KQ32` (QFN32)**  
> **License**: BSD-3-Clause (Full open-source Verilog RTL, `iverilog` / `xsim` testbench, AGM Supra build script, and 6 prebuilt bitstreams)

---

## 1. Prebuilt Bitstreams (No AGM Supra Required!)

Most users can flash one of the **6 bundled bitstreams** in [`prebuilt/`](prebuilt/) directly — **zero FPGA toolchain installation needed**:

| Bitstream (`prebuilt/`) | Package | Mode | LUTs | M9K | `SYSCLK` 160 MHz Setup / Fmax | `FAB_CLK` 80 MHz Setup / Fmax | Hold Slack | Size |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `ag32_fpga_probex_l48.bin` | **LQFP48** (`AGRV2KL48`, Primary) | FPGA Streamer + Paced Loop + **16-Pad `PIN_MUX_EXT`** | `1756/2112` (83%) | `3/4` (75%) | `+0.971 ns` (`189.4 MHz`) | `+0.027 ns` (`80.2 MHz`) | `+0.348 ns` | 38.3 KB |
| `ag32_fpga_probex_q32.bin` | **QFN32** (`AGRV2KQ32`, Primary) | FPGA Streamer + Paced Loop + **16-Pad `PIN_MUX_EXT`** | `1756/2112` (83%) | `3/4` (75%) | `+1.488 ns` (`210.0 MHz`) | `+0.383 ns` (`82.5 MHz`) | `+0.615 ns` | 36.3 KB |
| `ag32_fpga_probex_l100.bin` | **LQFP100** (`AGRV2KL100`, Legacy) | FPGA Streamer + Paced Loop + 8-Pad `PIN_MUX` | `1576/2112` (74%) | `3/4` (75%) | `+1.168 ns` (`196.8 MHz`) | `+0.269 ns` (`81.8 MHz`) | `+0.359 ns` | 32.5 KB |
| `ag32_gpio_allpins_l48.bin` | **LQFP48** (`AGRV2KL48`) | 0-LUT All-GPIO + Hard-AF (`200/100 MHz`) | `0/2112` (0%) | `0/4` (0%) | — | — | — | 4.8 KB |
| `ag32_gpio_allpins_q32.bin` | **QFN32** (`AGRV2KQ32`) | 0-LUT All-GPIO + Hard-AF (`200/100 MHz`) | `0/2112` (0%) | `0/4` (0%) | — | — | — | 4.3 KB |
| `ag32_gpio_allpins_l100.bin` | **LQFP100** (`AGRV2KL100`) | 0-LUT All-GPIO + Hard-AF (`200/100 MHz`) | `0/2112` (0%) | `0/4` (0%) | — | — | — | 6.3 KB |

*Each `.bin` also ships with a matching `.inc` C byte-array file.*

- **Why `SYSCLK 160 MHz / BUSCLK 80 MHz` (`PLLPFD 8.0 / PLLVCO 480.0`) for FPGA mode & `200/100 MHz` (`PLLVCO 600.0`) for 0-LUT mode?**
  1. Silicon-verified instant PLL lock on `AGRV2K` with exact `60.000 MHz` USB 2.0 FS clock (`480 / 8` or `600 / 10`), strictly within spec on **both** `AG32VF303` (200 MHz max, 256 KiB Flash) and `AG32VF407/VH407` (240 MHz max, 1 MiB Flash).
  2. Uses `74–83%` LUTs (`1,576` on 8-pad `L100`; `1,759` on 16-pad `L48/Q32`) and `3/4` M9K BRAMs (`256×32` TX + `512×32` RX = `1.28 ms` hardware FIFO headroom @ `200 kS/s`), closing timing with positive setup & hold slack across all 3 packages.
  3. Delivers **20 MHz (50% duty) & 26.67 MHz (3-cycle fast mode) hardware SWD + hardware `OP_ARM_JTAG_DRW` burst**, **20 MHz WCH 2-wire RVSWD**, and **`ENABLE_PACED=1` hardware-paced `ARM_OP_SAMPLE_STREAM (0x10)`** (**exact `200.000 kS/s` `0.00 ns` hardware grid jitter**, up to `300 kS/s` Enc4 on SWD and `250 kS/s` on ARM-JTAG), plus USB FS saturation (**`1.017–1.022 MB/s` Read / `0.922–0.927 MB/s` Write** verified on `STM32F103ZET6` @ 20 MHz SWD & ARM-JTAG with firmware `v0.5.6`).
- **Automatic 0-LUT Fallback**: If you flash `ag32_gpio_allpins_*.bin` (or bare MCU firmware without `AGPX`), `board_profile.c` detects `MAGIC != 0x50584147` at `0x6000_0000` and seamlessly switches to the **200 MHz ITIM PL061 GPIO bit-bang engine** (SWD + JTAG + WCH RVSWD + WCH SDI).

---

## 2. Changing Pins in Pure C (No AGM Supra) & Peripheral PinMux Status

On AG32 (`AGRV2K`), physical chip pins are wired to the RV32 MCU's hard peripherals (`GPIO0..9`, `UART0..4`, `SPI0/1`, `I2C0/1`, `GPTIMER0..4`, `CAN0`) through the FPGA I/O fabric at bitstream compile time (`.ve` -> `gen_vlog` -> Supra). To let open-source users customize pins in **pure C without installing AGM Supra**, this port provides two runtime/C mechanisms and documents the remaining peripherals clearly:

| Subsystem | Zero-Supra C PinMux Status | How It Works |
| :--- | :--- | :--- |
| **Debug Port (`SWCLK`, `SWDIO`, `TDI`, `TDO`, `nRST`, `nTRST`, `DIR`)** | **Implemented** (`PIN_MUX_EXT0/1` @ `0x34/0x38`, legacy `PIN_MUX` @ `0x30`) | Hardware **16-pad** Crossbar on `l48`/`q32` (8-pad on `l100`) inside `ag32_fpga_probex_*.bin`. Patch any `.bin` with zero compiler via [`ag32_pinmap.py`](../../firmware/ports/ag32/ag32_pinmap.py) (`AG32PINS`), or pass `-DAG32_PIN_SWCLK=21` in CMake. |
| **Arbitrary Board GPIO (`GPIO0..9`)** | **Implemented** (`ag32_gpio_allpins_*.bin`) | Flash the 0-LUT all-GPIO bitstream for your package; pick any free `GPIOx_y` in `board_pins.h` for bit-bang SWD/JTAG/RVSWD/LED/Reset. |
| **CDC-UART (`UART0`) & `I2C0` & `GPIO8`** | **Pre-wired (0 LUTs)** | Fixed onto standard package pins inside `ag32_fpga_probex_*.bin` (and accessible via `GPIO_AF_ENABLE` in `ag32_gpio_allpins_*.bin`). |
| **AG32 Hard-IP AFs (`SPI0/1`, `UART0..4`, `I2C0/1`, `GPTIMER0..4`, `CAN0`)** | **Fixed-GPIO AF in `allpins` / Custom `.ve`** | AG32 hard-IP peripherals are internally hard-muxed onto specific `GPIOx_y` bits inside the RV32 silicon macro (see cheat sheet below). With `ag32_gpio_allpins_*.bin`, call `PERIPHERAL_ENABLE(...)` / `GPIO_AF_ENABLE(...)` in pure C with no Supra! |
| **Full-Duplex Soft-SPI / Multi-UART / Arbitrary Cross-Chip Hard-AF Matrix** | **TBD (Use custom `.ve`)** | AG32's hard `SPI0/1` is QSPI/half-duplex flash-oriented; full-duplex soft-SPI or extra soft-UART IP requires ~400–600 extra LUTs, which does not fit alongside the 1,626-LUT ProbeX streamer in a 2,112-LUT die. For custom peripheral pinouts or standalone soft-SPI, edit `.ve` and rebuild in ~50 s (Section 5). |

### AG32 Silicon Hard-IP ↔ `GPIOx_y` Alternate-Function Cheat Sheet

When using `ag32_gpio_allpins_*.bin`, enabling any hard peripheral in C (`GPIO_AF_ENABLE(...)`) routes it to these silicon-fixed `GPIOx_y` pins:

| Hard Peripheral | Silicon `GPIOx_y` Mapping |
| :--- | :--- |
| **`SPI0`** (QSPI / Half-Duplex) | `SI_IO0=GPIO0_0`, `SO_IO1=GPIO0_1`, `WPN_IO2=GPIO0_2`, `HOLDN_IO3=GPIO0_3`, `SCK=GPIO4_5`, `CSN=GPIO4_6` |
| **`SPI1`** | `SI_IO0=GPIO0_4`, `SO_IO1=GPIO0_5`, `WPN_IO2=GPIO0_6`, `HOLDN_IO3=GPIO0_7`, `SCK=GPIO4_7`, `CSN=GPIO5_0` |
| **`I2C0` / `I2C1`** | `I2C0: SCL=GPIO3_4, SDA=GPIO3_5` · `I2C1: SCL=GPIO3_6, SDA=GPIO3_7` |
| **`UART0`** (CDC-UART) | `RXD=GPIO6_1`, `TXD=GPIO7_6`, `CTS=GPIO6_0`, `RTS=GPIO7_5` |
| **`UART1..4`** | `UART1: RX=GPIO6_3, TX=GPIO8_0` · `UART2: RX=GPIO6_5, TX=GPIO8_2` · `UART3: RX=GPIO6_7, TX=GPIO8_4` · `UART4: RX=GPIO7_1, TX=GPIO8_6` |
| **`CAN0`** | `RX0=GPIO7_3`, `TX0=GPIO8_7`, `INT_IN=GPIO7_2` |
| **`GPTIMER0..4` CH0..3** | `TIM0=GPIO1_0..3`, `TIM1=GPIO1_4..7`, `TIM2=GPIO2_0..3`, `TIM3=GPIO2_4..7`, `TIM4=GPIO3_0..3` |

---

## 3. Prebuilt Pinout Tables (`ag32_fpga_probex_*.bin`)

Reserved pins:
- **`AGRV2KL48` (Official 48-pin `AG32VF303CCT6 / AG32VF407CCT6`)**: USB0 `PIN_32/33` (onboard Type-C `USB1`), self-SWD `PIN_34/37` (`J1`), runtime CDC-UART0 `PIN_16/17` (main header **`U4-11/12`**; ROM ISP stays on `J1` `PIN_30/31`), 50 MHz CLK `PIN_2`, BOOT `PIN_20/44`, onboard `W25Q16` `PIN_40..46`.
- **`AGRV2KQ32` (Official 32-pin TCX `AG32VF303KCU6`)**: USB0 `PIN_22/23` (onboard Type-C `USB1`; legacy `H5-9/8`), self-SWD `PIN_24/25` (`J1`), runtime CDC-UART0 `PIN_29/31` (main header **`U4-19/20`**; ROM ISP stays on `J1` `PIN_20/21`), 8 MHz HSE `PIN_2/3`, 50 MHz CLK `PIN_1`, BOOT `PIN_15/30`.
- **`AGRV2KL100` (Legacy 100-pin)**: USB0 `PIN_70/71`, self-JTAG `PIN_72/76/77/89/90`, UART0 `PIN_45/46`.

| Crossbar Pad | Default Function (`l48` / `q32`) | `AGRV2KL48` (Official 48-Pin `U4`) | `AGRV2KQ32` (Official 32-Pin TCX `U4`) | `AGRV2KL100` (Legacy 8-Pad) |
| :---: | :--- | :--- | :--- | :--- |
| `dbg_pad[0]` | `SWCLK / TCK` | `PIN_10` (`U4-5`) | `PIN_8` (`U4-7`) | `PIN_4` |
| `dbg_pad[1]` | `SWDIO / TMS` | `PIN_11` (`U4-6`) | `PIN_9` (`U4-8`) | `PIN_3` |
| `dbg_pad[2]` | `TDI` | `PIN_12` (`U4-7`) | `PIN_10` (`U4-9`) | `PIN_2` |
| `dbg_pad[3]` | `TDO` | `PIN_13` (`U4-8`) | `PIN_11` (`U4-10`) | `PIN_7` |
| `dbg_pad[4]` | `nRESET` | `PIN_14` (`U4-9`) | `PIN_12` (`U4-11`) | `PIN_15` |
| `dbg_pad[5]` | `nTRST` | `PIN_15` (`U4-10`) | `PIN_5` (`U4-5`) | `PIN_1` |
| `dbg_pad[6]` | Spare (`DIR` off by default) | `PIN_18` (`U4-13`) | `PIN_28` (`U4-18`) | `PIN_5` (`DIR`) |
| `dbg_pad[7]` | Spare | `PIN_19` (`U4-14`) | `PIN_13` (`U4-12`) | `PIN_16` |
| `dbg_pad[8..11]` | Spare (16-pad `PIN_MUX_EXT`) | `PIN_21/22/35/38` (`U4-15..16, 22..23`) | `PIN_14(U4-13), 18(U4-14), 19(U4-15), 7(U4-6)` | — |
| `dbg_pad[12..15]` | Spare (16-pad `PIN_MUX_EXT`) | `PIN_39/29/25/26` (`U4-24, 21, 17..18`) | `PIN_26(U4-16), 27(U4-17), 20(J1-7), 21(J1-6)` | — |
| `UART0 TX / RX` | Fixed (CDC-UART on main `U4`) | **`PIN_16` / `PIN_17` (`U4-11/12`)** | **`PIN_29` / `PIN_31` (`U4-19/20`)** | `PIN_45` / `PIN_46` |
| `GPIO8_0..1` | Fixed (LED / Aux) | `PIN_27..28` (`LED3..2`, `U4-19..20`) | *(all spare IOs in `dbg_pad[0..15]`)* | `PIN_44/41/38/98` |

Use [`firmware/ports/ag32/ag32_pinmap.py`](../../firmware/ports/ag32/ag32_pinmap.py) (`--show l48` / `--show q32`) to inspect or binary-patch any `probex.bin` without a compiler or Supra!

---

## 4. RTL Architecture Overview

| File | Description |
| :--- | :--- |
| [`rtl/sync_fifo_sdp.v`](rtl/sync_fifo_sdp.v) | Ultra-lean single-clock Simple Dual-Port M9K FIFO with 1-FF hazard guard (zero 32-bit bypass mux overhead) and TX hardware replay loop (`ENABLE_LOOP=1`, 4-bit `loop_len` `1..15`, 8-bit `loop_rem` `0=infinite`) |
| [`rtl/dbg_cmd_streamer.v`](rtl/dbg_cmd_streamer.v) | Bus-agnostic Glasgow-style async micro-instruction engine: SWD (1..4096w burst + Auto-WAIT retry), JTAG (Shift / 23-bit inline TMS / packed 2b-pair + hardware WAIT-safe `OP_ARM_JTAG_DRW` burst & `stream_emit_all` mode), WCH 2-wire RVSWD, `clk_div=0` 3-cycle fast mode (`26.67 MHz` @ 80 MHz), and `ENABLE_PACED=1` hardware-paced 16-bit period + 24-bit cycle-counter sampler |
| [`rtl/ag32_ahb_probex_top.v`](rtl/ag32_ahb_probex_top.v) | 15-LUT `SYSCLK -> FAB_CLK` 2-phase AHB-Lite bridge + single-clock M9K FIFOs (`256×32` TX + `512×32` RX = `3/4` M9K) + latched `RX_OVF` loop auto-halt + parameterized 8/16-pad software-routable `PIN_MUX` (`0x30`) / `PIN_MUX_EXT0..1` (`0x34/0x38`) Crossbar (`MAGIC = 0x50584147` @ `0x6000_0000`) |
| [`sim/tb_dbg_cmd_streamer.v`](sim/tb_dbg_cmd_streamer.v) | Self-checking Verilog-2005 testbench (`iverilog` / Vivado `xsim`) verifying AHB, 16-pad `PIN_MUX_EXT` remapping, SWD burst + 3×WAIT auto-retry, JTAG IDCODE & pair scan, WCH RVSWD, and exact `400/400/400`-cycle (`200.000 kHz`) zero-jitter paced SWD & ARM-JTAG stream loops with `ACK=WAIT` injection |

---

## 5. Rebuilding Bitstreams Yourself (Custom `.ve` / RTL Edits)

### Prerequisites
- **Icarus Verilog (`iverilog` + `vvp`)** for open-source RTL simulation (`sudo apt install iverilog` / `brew install icarus-verilog`; Vivado `xsim` also works)
- **AGM Supra + Yosys SDK** (`AgRV_pio`; set `AGRV_SDK_DIR` if not in `~/.platformio` or `C:\AgRV_pio`) — only needed if rebuilding custom bitstreams
- **Python 3.9+**

### Step A — Run Open-Source `iverilog` Simulation (2 seconds)
```bash
# Run from repo root (Linux / macOS / WSL; Windows MSYS2/Icarus also works)
iverilog -g2005 -Wall -o /tmp/ag32_probex_sim.vvp \
  fpga/ag32_fpga/rtl/sync_fifo_sdp.v \
  fpga/ag32_fpga/rtl/dbg_cmd_streamer.v \
  fpga/ag32_fpga/rtl/ag32_ahb_probex_top.v \
  fpga/ag32_fpga/sim/tb_dbg_cmd_streamer.v
vvp /tmp/ag32_probex_sim.vvp
rm -f /tmp/ag32_probex_sim.vvp
```
Expected final line: `=== TB_DBG_CMD_STREAMER ALL TESTS PASS ===`.

### Step B — Build Single or All Packages with AGM Supra
```bash
# Build all 6 bitstreams (L100 + L48 + Q32, both FPGA Streamer and 0-LUT All-GPIO)
python fpga/ag32_fpga/build_ag32_fpga.py --package all --mode both --out-dir fpga/ag32_fpga/prebuilt

# Or build just one package (e.g. QFN32 FPGA streamer after editing PACKAGE_SPECS["q32"]["fpga_ve"])
python fpga/ag32_fpga/build_ag32_fpga.py --package q32 --mode fpga --out-dir fpga/ag32_fpga/prebuilt
```
