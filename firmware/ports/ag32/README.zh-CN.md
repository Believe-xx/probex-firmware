# 用 AGM AG32 做片上 FPGA 加速的 ProbeX 调试器（`ports/ag32` + `boards/ag32_fpga`）

> 旧板请沿用不带 `-tcx-` 的镜像。默认构建保留 L100、L48、Q32 原有的 8 路 FPGA 映射和 GPIO 接线。仅官方 L48/Q32 TCX 板选带 `-tcx-` 的镜像或使用 `-DAG32_TCX=ON`。改脚工具仅适用于 TCX 镜像，GPIO 模式仅限 GPIO8。

[English](README.md) | [简体中文](README.zh-CN.md) | [**零基础黑箱上手手册（48/32-pin 官方板免 SDK 烧录与改脚）**](QUICKSTART.zh-CN.md)

基于 **AGM AG32（主打 `AG32VF303` / `AG32VF407` 48-pin 与 32-pin 官方开发板，同为 `AGRV2K` die）** 的独立开源 **片上 2K-LUT FPGA 硬件加速 ProbeX V2.0 调试器**。仓库内置 **LQFP48 / QFN32（16 路全排针交叉开关）** 与 LQFP100 预编译比特流，支持 **免 AGM Supra、免编译器的 `.bin` 原地改脚一键下载（[`ag32_pinmap.py`](ag32_pinmap.py)）**、**CMake `-DAG32_PIN_*` 源码换脚**，以及 **0-LUT 200 MHz ITIM GPIO 自动降级**。

一根 USB 2.0 全速线即可同时提供：**Arm SWD / JTAG**、**RISC-V 四线 JTAG**、**两线 cJTAG（OScan1，0-LUT 软件 bit-bang 最高 4 MHz，复用 `SWCLK`/`SWDIO`）**、**WCH 单线 SDI / 两线 RVSWD**、**Cortex-M 原生调试原语**、**`ARM_OP_SAMPLE_STREAM (0x10)` 200–300 kS/s 零抖动硬件定频连续采样**，以及 **CDC-ACM 虚拟串口**。

---

## 1. 支持的芯片与封装

三款主流 AG32 封装共用同一颗 `AGRV2K` die（单核 RV32IMAFC + 128 KiB SRAM + 16 KiB 共享 I-Cache/ITIM + ChipIdea USB 2.0 FS + 2,112-LUT / 4-M9K FPGA），运行**同一份 MCU 固件源码**，构建时按 `-DAG32_PACKAGE` 自动内嵌 [`fpga/ag32_fpga/prebuilt/`](../../../fpga/ag32_fpga/prebuilt/) 中对应的预编译比特流：

| 封装（`-DAG32_PACKAGE=`） | 重点适配开发板 / 代表型号 | Flash / SRAM | 硬件交叉开关 | 预编译 FPGA 加速流 | 预编译 0-LUT 全 GPIO |
| :--- | :--- | :---: | :---: | :--- | :--- |
| **`l48`**（`AGRV2KL48`，主推） | **官方 48-pin 开发板**（`AG32VF303CCT6` / `AG32VF407CCT6`） | 256 KiB / 1 MiB | **16 脚（覆盖 `U4` 排针全部 16 路非 LED IO）** | `ag32_fpga_probex_l48.bin` | `ag32_gpio_allpins_l48.bin` |
| **`q32`**（`AGRV2KQ32`，主推） | **官方 32-pin 开发板**（`AG32VF303KCU6`） | 256 KiB / 1 MiB | **16 脚（覆盖 `H6/H5` 排针及芯片全部 16 路可用 IO）** | `ag32_fpga_probex_q32.bin` | `ag32_gpio_allpins_q32.bin` |
| **`l100`**（`AGRV2KL100`，兼容） | `AG32VF407VET6`、`AG32VH407` | 1 MiB / 128 KiB | 8 脚（兼容旧版） | `ag32_fpga_probex_l100.bin` | `ag32_gpio_allpins_l100.bin` |

> **256 KiB Flash 底部约束**：[ag32_flash.ld](ag32_flash.ld) 强制 `FLASH_SIZE = 256K`，保证全功能固件连同内嵌的 `~35 KB` 16-pad FPGA 比特流能直接装进最小容量的 `AG32VF303`，仍余超过 40 KiB 空间。

---

## 2. 烧录固件与首次连接

构建产物为单文件镜像（`probex` ELF 与 `probex.bin`，烧录基址 `0x8000_0000`）。冷启动时 `board_profile.c` 直接从 Flash 调用 `FCB_AutoDecompress()` 配置片上 FPGA（不占 SRAM 缓冲），随后枚举为 **ProbeX AG32 FPGA**（`VID:PID = 34b7:8003`，序列号 `PXAG-<8位芯片ID>`）。

### 方式 1：使用任意 CMSIS-DAP + 原版 OpenOCD 烧录（推荐，**零 AGM SDK**）
仓库内置纯 Tcl 烧录脚本 [`ag32_dap_flash.cfg`](ag32_dap_flash.cfg)，直接操作 AG32 片上 Flash 控制器（`0x40001000`），**不需要安装 AGM Supra 或 AGM 定制 OpenOCD**，同时兼容原版 OpenOCD 0.12.0（`apt`/`brew`/xPack，自动走 ARM `mem_ap` + RISC-V DM SBA）以及带 `riscv -dap` 的 OpenOCD（自动走高速 `load_image`）：
```bash
# 仅烧录（CMSIS-DAP 接 AG32 自调试 SWD 口，默认 2000 kHz）
openocd -f firmware/ports/ag32/ag32_dap_flash.cfg \
  -c "ag32_flash_write ProbeX-AG32-l48-tcx-fpga.bin" -c "shutdown"

# 或者一边改排针引脚、一边直接通过 CMSIS-DAP 烧录（一步到位）
python3 firmware/ports/ag32/ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
  --swclk U4-15 --swdio U4-16 --nrst PIN_35 --ntrst none --dir none \
  --flash dap
```
> 也支持换其他 OpenOCD 调试器（例如 `--adapter jlink` / `-c "set ADAPTER jlink"`）。

### 方式 2：使用 USB-TTL 走 AG32 出厂 UART0 ROM ISP（无调试器兜底，**零 AGM SDK**）
把官方开发板跳线设为 **`BOOT0 = 1, BOOT1 = 0`** 后复位，用任意 USB-TTL 接 `J1`/`J2` 的 `UART0_TX / UART0_RX`，运行（需 `pip install pyserial`）：
```bash
python3 firmware/ports/ag32/ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin --flash uart --port COM5
```
烧录校验完成后将 `BOOT0` 拨回 `0` 并复位即可。

### 方式 3：使用支持 AG32 目标的 `probe-rs`
```bash
probe-rs download --chip AG32VF407 --protocol swd --speed 2000 --verify build/ag32-gcc/probex
probe-rs reset    --chip AG32VF407 --protocol swd --speed 2000
```

### 检查 USB 枚举（Windows 与 Linux）
- **Windows**：Vendor 调试隧道（IF0）基于 MS OS 2.0 自动免驱挂载 WinUSB，CDC 串口（IF1/IF2）自动挂载系统原生 COM 口。
- **Linux**：Vendor Bulk IF0 免驱走 `libusb-1.0`，内核 `cdc_acm` 自动挂载 `/dev/ttyACM0`。如需普通用户免 `sudo` 访问，添加 udev 规则：
  ```udev
  SUBSYSTEM=="usb", ATTR{idVendor}=="34b7", ATTR{idProduct}=="8003", MODE="0666"
  ```
- 用最新版 [`probex-cli`](https://github.com/probex-embedded/probex-host-tools/releases/latest)（`v0.2.6+`）验证连接：
  ```bash
  probex-cli probes
  probex-cli --probe PXAG-XXXXXXXX probe-info
  probex-cli --probe PXAG-XXXXXXXX --device stm32f103ze --transport swd --clock-hz 20000000 core-info
  ```

---

## 3. 官方 48-pin / 32-pin 开发板排针接线表

> **仅接 3.3 V 逻辑**：目标板须独立供电并与探针共地。芯片本身不带 VTref 检测、电平转换或过压保护（如需宽压请在外围板加电平转换）。

### 官方 48-pin 开发板（`AG32VF303CCT6` / `AG32VF407CCT6`，`AGRV2KL48`）
- **板载 USB（即插即用）**：板载 `USB1`（16P Type-C）已直连 `PIN_32 (USBDM)` / `PIN_33 (USBDP)`，直接插 USB 线即可枚举为 ProbeX。
- **自烧录与 ROM ISP**：下载口 `J1` 引出 `PIN_34 (JTMS)`、`PIN_37 (JTCK)` 及 `BOOT0=1` 时的出厂 ROM 串口 ISP（`PIN_30/31`）。
- **运行时 CDC-ACM 虚拟串口（`300 bps–3 Mbps`，普通串口助手免勾 DTR）**：直接重映射到大排针 **`U4-11`（`PIN_16 TX`）/ `U4-12`（`PIN_17 RX`）**，紧邻默认 6 线调试口（`U4-5..10`），内置 `1 KiB` TX + `1 KiB` 中断驱动 RX 环形缓冲（实测 SSCOM/XCOM/VOFA+ 不勾 DTR 直接打开即用，1 Mbps 物理线全双工与 20 MHz SWD/ARM-JTAG 并发零丢字）。
- **2×20 扩展排针 `U4`**（`U4-1/3` 为 `GND`，`U4-4` 为 `+3.3V`，其余 `U4-5..10, 13..18, 21..24` 共 **16 路 IO 已接入硬件 16 路交叉开关**，同时避开板载 `W25Q16` Flash `PIN_40..46` 与 50 MHz 晶振 `PIN_2`）：

| 调试信号 | 默认芯片脚 | `U4` 排针位置 | 目标板信号 | 同封装全部 16 路可自由重映射脚位 |
| :--- | :---: | :---: | :--- | :--- |
| **`SWCLK / TCK`** | `PIN_10` | **`U4-5`**（`IO10`） | `SWCLK` / `JTAG TCK` / `cJTAG TCKC` / `RVSWD SWCLK` | `U4-5..10, 13..16`: `PIN_10, 11, 12, 13, 14, 15, 18, 19, 21, 22` |
| **`SWDIO / TMS`** | `PIN_11` | **`U4-6`**（`IO11`） | `SWDIO` / `JTAG TMS` / `cJTAG TMSC` / `WCH SWIO` | `U4-22..24`: `PIN_35, 38(JTDI), 39(JTDO)` |
| **`TDI`** | `PIN_12` | **`U4-7`**（`IO12`） | `JTAG TDI` | `U4-21`: `PIN_29`（`SW2`）、`U4-17..18`: `PIN_25, 26`（`LED5/4`） |
| **`TDO`** | `PIN_13` | **`U4-8`**（`IO13`） | `JTAG TDO` | *CDC-ACM `UART0` 固定在 **`U4-11`（`PIN_16 TX`）/ `U4-12`（`PIN_17 RX`）*** |
| **`nRESET`** | `PIN_14` | **`U4-9`**（`IO14`） | `nRESET`（开漏） | *`0-LUT gpio-allpins` 模式默认调试与串口脚位完全一致* |
| **`nTRST`** | `PIN_15` | **`U4-10`**（`IO15`） | `nTRST`（可设为 `none` 禁用） | |
| **`DIR`** | 默认禁用 | — | 外置方向脚（按需指定） | |

### 官方 32-pin TCX 开发板（`AG32VF303KCU6`，`AGRV2KQ32`）
- **板载 USB（即插即用）**：新版 TCX 32-pin 开发板与 48-pin 版同布局，右侧 **`USB1`（16P Type-C）** 已直连 `PIN_22 (USBDM)` / `PIN_23 (USBDP)`，直接插线即用（老版双系统板无 `USB1`，由 `H5-9/H5-8` 引出）。
- **自烧录与 ROM ISP**：黄色 2×5 下载口 `J1` 引出 `PIN_24 (JTMS)`、`PIN_25 (JTCK)` 及 `BOOT0=1` 时的出厂 ROM 串口 ISP（`PIN_20/21`）。
- **运行时 CDC-ACM 虚拟串口（`300 bps–3 Mbps`，免勾 DTR）**：直接重映射到底部大排针 **`U4-19`（`PIN_29 TX`）/ `U4-20`（`PIN_31 RX`）**（无 LED/按键复用的纯净相邻脚）。
- **底部 2×20 扩展排针 `U4`**（`U4-1/3 = GND`，`U4-4 = +3.3V`，其余 `U4-5..18` 共 14 路 + `J1-7/6` 共 **16 路 IO 已接入硬件交叉开关**）：

| 调试信号 | 默认芯片脚 | `U4` 排针位置（老版别名） | 目标板信号 | 同封装全部 16 路可自由重映射脚位 |
| :--- | :---: | :---: | :--- | :--- |
| **`SWCLK / TCK`** | `PIN_8` | **`U4-7`**（`IO08` / `H6-4`） | `SWCLK` / `JTAG TCK` / `cJTAG TCKC` / `RVSWD SWCLK` | 纯净排针 `U4-5, 7..11, 16..18`: `PIN_5, 8, 9, 10, 11, 12, 26, 27, 28` |
| **`SWDIO / TMS`** | `PIN_9` | **`U4-8`**（`IO09` / `H6-5`） | `SWDIO` / `JTAG TMS` / `cJTAG TMSC` / `WCH SWIO` | 兼接板载按键/LED（自制板纯净 IO）: |
| **`TDI`** | `PIN_10` | **`U4-9`**（`IO10` / `H6-6`） | `JTAG TDI` | `U4-6(PIN_7 SW2), U4-12..15(PIN_13/14/18/19 LED2..5), J1(PIN_20/21)` |
| **`TDO`** | `PIN_11` | **`U4-10`**（`IO11` / `H6-7`） | `JTAG TDO` | *CDC-ACM `UART0` 固定在 **`U4-19`（`PIN_29 TX`）/ `U4-20`（`PIN_31 RX`）*** |
| **`nRESET`** | `PIN_12` | **`U4-11`**（`IO12` / `H6-8`） | `nRESET`（开漏） | *`0-LUT gpio-allpins` 模式默认调试与串口脚位完全一致* |
| **`nTRST`** | `PIN_5` | **`U4-5`**（`IO05` / `H5-4`） | `nTRST`（可设为 `none` 禁用） | |
| **`DIR`** | 默认禁用 | — | 外置方向脚（按需指定） | |

### 接 STM32 的 20 针调试口
- **SWD（3 根线）**：`GND` 接 4 脚，`SWDIO`（48-pin `U4-6` / 32-pin `U4-8`）接 7 脚，`SWCLK`（48-pin `U4-5` / 32-pin `U4-7`）接 9 脚。
- **Arm JTAG（再加 2 根）**：`TDI`（`U4-7` / `U4-9`）接 5 脚，`TDO`（`U4-8` / `U4-10`）接 13 脚。
- **可选硬件复位**：`nRESET`（`U4-9` / `U4-11`）接 15 脚。
- 首次调试建议先用 `1 MHz` 读出 `DPIDR = 0x1BA01477`（SWD）或 `IDCODE = 0x3BA00477`（STM32F1 JTAG），再切到 `20 MHz`。

---

## 4. 自己改 AG32 引脚并直接下载（免 Supra，甚至免编译器！）

每个 AG32 固件 `.bin` 内都嵌入了一个 32 字节、带 `AG32PINS` 魔数和 IEEE CRC32 校验的配置块，开机时自动查表写入 FPGA 16 路交叉开关（`PIN_MUX_EXT0/1` @ `0x34/0x38`）或 0-LUT `GPIOx` 寄存器。

### 方式 A：零编译直接改 `.bin` 并一键烧录（最推荐）
只需 Python 3（零第三方依赖），使用 [`ag32_pinmap.py`](ag32_pinmap.py) 即可直接按 **芯片脚号（`PIN_21`）** 或 **官方开发板排针号（`U4-15` / `H6-4` / `H5-5`）** 修改引脚，自动拦截 USB / 晶振 / Flash / 冲突脚位，并可直接调用 `probe-rs` 或 `openocd` 下载：

```bash
# 1. 查看官方 48-pin / 32-pin 开发板完整排针表与可用脚位
python3 firmware/ports/ag32/ag32_pinmap.py --show l48
python3 firmware/ports/ag32/ag32_pinmap.py --show q32

# 2. 查看任意固件当前生效的引脚映射
python3 firmware/ports/ag32/ag32_pinmap.py --inspect ProbeX-AG32-l48-tcx-fpga.bin

# 3. 命令行一行改脚并直接通过 CMSIS-DAP + 原版 OpenOCD 烧录（无需编译器 / 无需 AGM SDK！）
python3 firmware/ports/ag32/ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
  --swclk U4-15 --swdio U4-16 --nrst PIN_35 --ntrst none --dir none \
  --flash dap

# 4. 交互式向导改脚（逐项提示输入排针号或 PIN_N，回车保留默认）
python3 firmware/ports/ag32/ag32_pinmap.py --in ProbeX-AG32-q32-tcx-fpga.bin --interactive --flash dap
```

### 方式 B：从源码 CMake 传参改脚（免 AGM Supra）
1. **FPGA 加速模式（`-DAG32_BITSTREAM_MODE=fpga`，默认）**：
   直接在 CMake 命令行传入芯片物理引脚号（`0` 表示禁用该信号，引脚保持高阻 Hi-Z）：
   ```bash
   cmake -S firmware -B firmware/build/ag32-l48 -G Ninja ... \
     -DAG32_TCX=ON -DAG32_PACKAGE=l48 -DAG32_BITSTREAM_MODE=fpga \
     -DAG32_PIN_SWCLK=21 -DAG32_PIN_SWDIO=22 -DAG32_PIN_NRST=35 -DAG32_PIN_NTRST=0
   ```
2. **0-LUT 全 GPIO + 硬外设 AF 模式（`-DAG32_BITSTREAM_MODE=gpio-allpins`）**：
   内嵌 `ag32_gpio_allpins_{l48,q32,l100}.inc`（`0 LUT / 0 M9K`，主频升至 **`200 MHz SYSCLK / 100 MHz BUSCLK`**），开机自动切入 **200 MHz ITIM PL061 GPIO 引擎**，默认脚位与 FPGA 模式完全一致，无需改动杜邦线。

各封装完整引脚对照表与硬外设 AF 速查表见 [`fpga/ag32_fpga/README.md`](../../../fpga/ag32_fpga/README.md)。

---

## 5. 实硅验证性能数据

以下数据全部在 **`AG32VF407`** 实片上通过 USB 2.0 全速测得（`PROBER_MAX_WIRE_PAYLOAD=4080`，`0` 次 USB 重试/看门狗，已在 Windows 11 与 Linux WSL `libusb-1.0 + cdc_acm` 双平台实机验证）：
- **FPGA 模式**：`160 MHz SYSCLK / 80 MHz FAB_CLK / 60 MHz USB`（`PLLVCO = 480 MHz`，16 脚 `L48/Q32` 占 `1,759/2,112 LUT (83%)`，8 脚 `L100` 占 `1,576/2,112 LUT (74%)`，均为 `3/4 M9K`，三封装 Setup & Hold 全部正裕量收敛）。
- **0-LUT `gpio-allpins` 模式**：`200 MHz SYSCLK / 100 MHz BUSCLK / 60 MHz USB`（`PLLVCO = 600 MHz`，`0 LUT / 0 M9K`）。
- **最新上游 `v0.5.6` (`022a6da`) 实机复验（`AG32VF407` → `STM32F103ZET6`）**：SWD APv2 Block Read 能力位（`DFP_CAPS swd=0xFBDB`）与 PR #19 ARM-JTAG MEM-AP 总线错误同会话自恢复均已通过；2-in-flight 流水线实测 **SWD 20 MHz 读 `1.017 MB/s` / 写 `0.927 MB/s`**、**ARM-JTAG 20 MHz（2-TAP）读 `1.022 MB/s` / 写 `0.922 MB/s`**（508 KiB 逐字节校验零误码）；**`1,000,000 bps` 物理线全双工 CDC-ACM 串口（`dtr=False` 普通串口助手兼容，`123/123` 帧零错）与 20 MHz SWD / ARM-JTAG（`256 KiB` SRAM 读取）并发零重试/零丢字**；`ag32_dap_flash.cfg` 零 SDK 烧录校验与自动复位重枚举实机通过。

### 批量内存读写吞吐（`probex-cli ram-speed`，带全量校验与恢复）

| 模式与目标芯片 | 线速时钟（ILA 实拍） | 读取（`B/s`） | 写入（`B/s`） | 说明 |
| :--- | :---: | :---: | :---: | :--- |
| **FPGA ARM-JTAG 硬件突发**（`STM32F103ZET6` @ 64 MHz） | **20.0 MHz**（50.0% 占空比） | **`1,020,103 B/s`** | **`905,257 B/s`** | 64 KiB × 16 轮（1 MiB）；写入超越 Pico 2（`880 KB/s`） |
| **FPGA ARM SWD 硬件突发**（`STM32F103ZET6` @ 64 MHz） | **20.0 MHz**（50.0% 占空比） | **`1,016,860 B/s`** | **`904,632 B/s`** | 64 KiB × 16 轮（1 MiB）；写入超越 Pico 2（`881 KB/s`） |
| **FPGA ARM SWD 硬件突发**（`STM32F103ZET6` @ 8 MHz HSI） | **20.0 MHz**（50.0% 占空比） | **`1,001,832 B/s`** | **`900,981 B/s`** | 硬件 Auto-WAIT 自动重试无感适配低速目标 |
| **FPGA WCH 两线 RVSWD**（`CH32V467VET6`，ITIM + 4-pair） | **20.0 MHz**（50.0% 占空比） | **`621,899 B/s`** | **`624,692 B/s`** | 32 KiB × 8 轮，QingKe progbuf，80 MHz ILA 验波 |
| **0-LUT ITIM GPIO WCH RVSWD**（`CH32V467VET6`，`200/100 MHz`） | **6.5–7.3 MHz 发 / 5.0 MHz 收** | **`263,161 B/s`** | **`296,034 B/s`** | 32 KiB × 6 轮，76.2% 总线利用率，零 LUT |
| **0-LUT ITIM GPIO SWD**（`STM32F103ZET6`，纯 C `GPIO0`） | **8–10 MHz** | `231,510 B/s` | `240,404 B/s` | 免 Supra 纯 C 降级后端 |

### 连续硬件定频采样（`ARM_OP_SAMPLE_STREAM 0x10`，`STM32F103ZET6` `DWT->CYCCNT @ 64 MHz`）

| 协议与编码 @ 20 MHz | 目标采样率 | 采样点数 | USB FS 速率 | 80 MHz 硬件网格（`min/med/max`） | 目标 `64 MHz DWT` 标准差 | 完整性 |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **SWD Enc 5**（无压缩 `256×u32`） | **`200.000 kS/s`** | **524,288**（`2.626 s`） | **`818.2 KB/s`** | **`400 / 400 / 400`**（`5.0000 µs`，**`0.00 ns`**） | **`12.5 ns`**（<1 个目标周期） | `dropped=0`、`missed=0`、`2048/2048` CRC32 PASS |
| **SWD Enc 4**（自适应压缩） | **`200.000 kS/s`** | **65,536**（`0.328 s`） | `126.1 KB/s` | **`400 / 400 / 400`**（`5.0000 µs`，**`0.00 ns`**） | **`12.9 ns`** | `dropped=0`、`missed=0`、`256/256` CRC32 PASS |
| **SWD Enc 4**（自适应压缩） | **`250.000 kS/s`** | **65,536**（`0.262 s`） | `157.4 KB/s` | **`320 / 320 / 320`**（`4.0000 µs`，**`0.00 ns`**） | **`11.2 ns`** | `dropped=0`、`missed=0`、`256/256` CRC32 PASS |
| **SWD Enc 4**（自适应，`code=1`） | **`300.000 kS/s`** | **65,536**（`0.221 s`） | `187.8 KB/s` | **`267 / 267 / 267`**（`3.3375 µs`，**`0.00 ns`**） | **`18.5 ns`** | `dropped=0`、`missed=0`、`256/256` CRC32 PASS |
| **ARM-JTAG Enc 5**（无压缩） | **`200.000 kS/s`** | **65,536**（`0.332 s`） | **`808.9 KB/s`** | **`400 / 400 / 400`**（`5.0000 µs`，**`0.00 ns`**） | 实测通过 | `dropped=0`、`missed=0`、`256/256` CRC32 PASS |
| **ARM-JTAG Enc 4**（自适应） | **`250.000 kS/s`** | **65,536**（`0.264 s`） | `28.3 KB/s` | **`320 / 320 / 320`**（`4.0000 µs`，**`0.00 ns`**） | 实测通过 | `dropped=0`、`missed=0`、`256/256` CRC32 PASS |

### 单帧周期采样（`ARM_OP_PERIODIC_DUMP 0x07`，`STM32F103ZET6` @ 64 MHz）

| 协议 @ 20 MHz | 自由跑极限（`period=0 µs`） | `5 µs`（200 kHz） | `10 µs`（100 kHz） | `20 µs`（50 kHz） |
| :--- | :---: | :---: | :---: | :---: |
| **FPGA ARM SWD**（`zero-stat` ITIM 快路径） | **`217.4 kHz`**（中位 `4.600 µs`，最快 `4.162 µs`，均值 `214.2 kHz`） | **`193.2 kHz`**（`48.3 ns` 标准差） | `99.0 kHz`（`43.8 ns`） | `49.6 kHz`（`44.2 ns`，0 毛刺） |
| **FPGA ARM-JTAG**（流水 ITIM `scan35`） | **`212.2 kHz`**（中位 `4.713 µs`，目标标准差 `36 ns`） | **`193.7 kHz`**（中位 `5.162 µs`） | `98.6 kHz`（`118 ns`） | `49.7 kHz`（探针 `17 ns` / 目标 `29 ns`） |

---

## 6. 架构设计与硅片级工程约束

### 单核 RV32 + 80 MHz FPGA 自主采样架构
相比 RP2350 靠双核（Core 0 USB + Core 1 采样），AG32 只有**单颗 RV32 内核**，因此我们把 **80 MHz 片上 FPGA 硬件流处理器做成真正的硬实时采样协核**：
- **零抖动晶振级采样网格**：TX 侧 M9K 硬件回放循环（`sync_fifo_sdp.v`，4-bit `loop_len` `1..15`，8-bit `loop_rem` `0=无限`）自主循环执行 `OP_PACE_MARK` + `OP_SWD_XFER` / `OP_ARM_JTAG_DRW(stream_emit_all=1)`，硬件定时分辨率 **`12.5 ns`**，彻底隔离 CPU 中断与 USB 帧调度抖动，零累计漂移。
- **双级硬件+软件深缓冲**：FPGA 片内 **`512×32` 双 M9K RX FIFO** 可缓冲 **`1.28 ms @ 200 kS/s`**（256 对 `(ts, val)`）；发生总线不可恢复错误或 `RX_OVF` 时，硬件自动锁存 `STAT[16]` 并**立刻停住循环**，杜绝 `(ts, val)` 错位。RV32 侧批量抽干到 **16 块（`32 KiB`）SRAM 环形队列**（`20.5 ms @ 200 kS/s`），实时计算 IEEE CRC32 与自适应压缩，并通过 ChipIdea USB FS（`0x81/0x02` Vendor、`0x83/0x04/0x85` CDC）多块合并链式发送。

### `ARM_OP_SAMPLE_STREAM (0x10)` 在 AG32 上的协议实现
- 通过上游标准 `PROBEX_ARM_WORKER=1` 钩子在 [`boards/ag32_fpga/ag32_arm_stream.c`](../../boards/ag32_fpga/ag32_arm_stream.c) 中完整实现 Encodings **`0`（原始）、`1`（时间残差）、`2`（时间+ZigZag/XOR）、`3`（1–4 通道 banked + 步进预测）、`4`（网格+自适应+多块 USB 合并）、`5`（网格+无压缩 `256×u32`+IEEE CRC32）**，对 `firmware/src/` 零侵入。
- **时间戳基准**：24-bit 硬件周期计数器按 **`FAB_CLK = 80 MHz`（`12.5 ns/tick`）** 递增（`200 kS/s = 400 ticks`，`250 kS/s = 320 ticks`，`300 kS/s = 267 ticks`），名义间隔写入块头/终端回执。
- **单通道流水对齐与无毛刺停流**：SWD 与 ARM-JTAG 单通道均执行 1 次循环前 priming read 与停流后 `RDBUFF` 尾读，保证样本 `i` 与时间戳 `i` 严格 1:1 对应；停止时 `ag32_dbg_fpga_paced_stop()` 先写 `CTRL = 0U` 等待在途帧结束，再经 `RAW_EN` 锁低时钟 → `SOFT_RST` → 恢复 `OP_CFG` → 释放 `RAW_EN`，杜绝总线毛刺。

### 已永久固化的硅片避坑约束
1. **16 KiB 四路共享 I-Cache/ITIM**：Flash-XIP 启动阶段代码在 `0x8000_0000` 运行，`.text.itim` 必须 **`<= 12,288 B`**（最多占 3 路），至少留 1 路（4 KiB）作 Flash I-Cache，已通过 `ASSERT(__itim_text_size <= 12288)` 固化在 [ag32_flash.ld](ag32_flash.ld)。
2. **Linux / Windows 跨平台 `.text.sram` 匹配**：[ag32_flash.ld](ag32_flash.ld) 使用 `*.c.o*` 通配符，保证 USB DCD、ChipIdea 驱动与调试热路径在 Linux（`.c.o`）和 Windows（`.c.obj`）下同样全部落入零等待 SRAM。
3. **PLL 锁定与信号完整性**：`PLLVCO` 严格低于 1200 MHz（FPGA 模式 `480 MHz`、0-LUT 模式 `600 MHz`），确保秒锁与精确 `60.000 MHz` USB 时钟；`dbg_pad` 维持默认 8 mA 驱动强度（`CFG_PDRCTRL=4'b0100`），适配 100 Ω 阻抗走线避免振铃。

---

## 7. Linux 与 Windows 双平台构建（GCC / Clang 均支持）

无需安装 AGM Supra，标准 RISC-V GCC 在 **Linux** 和 **Windows** 下均开箱即编。

### 第一步：拉取开源依赖
```bash
mkdir -p firmware/build/deps
git clone https://github.com/OS-Q/framework-agrv_sdk.git firmware/build/deps/agrv_sdk
git -C firmware/build/deps/agrv_sdk checkout 3c729cb4745330e8cd1c9aac48c73bdf997fc9b0
git clone https://github.com/cherry-embedded/CherryUSB.git firmware/build/deps/CherryUSB
git -C firmware/build/deps/CherryUSB checkout b6076abe8b1ebd38416ceed27b30d9533f870970
```

### 第二步：准备 RISC-V GCC 工具链
- **Ubuntu / Debian / WSL（Linux）**：
  ```bash
  sudo apt-get update && sudo apt-get install -y cmake ninja-build gcc-riscv64-unknown-elf picolibc-riscv64-unknown-elf
  ```
  [gcc-ag32.cmake](gcc-ag32.cmake) 会自动识别 Ubuntu 的 `/usr/lib/picolibc/riscv64-unknown-elf/picolibc.specs`，无需手工附加参数。
- **Windows**：安装 [xPack RISC-V GCC（`riscv-none-elf-gcc`）](https://github.com/xpack-dev-tools/riscv-none-elf-gcc-xpack/releases) 或使用 `AgRV_pio` 自带 GCC（设置 `AGRV_SDK_DIR` 或将 `bin/` 加入 `PATH`）。

### 第三步：配置并编译（可选 `-DAG32_PACKAGE=l100|l48|q32`、`-DAG32_BITSTREAM_MODE=fpga|gpio-allpins|none`）

**方式 A — RISC-V GCC（推荐）**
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

**方式 B — RISC-V Clang / LLD**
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

### 双平台实测体积表（`v0.5.6`，全协议 + `0x10` 32 KiB 环缓 + `AG32PINS` + 内嵌比特流）

| 工具链与配置 | `probex.bin` / Flash（`<= 256 KiB`） | `.text.itim`（`<= 12 KiB`） | `.text.sram` | 总 SRAM（`<= 128 KiB`） |
| :--- | :---: | :---: | :---: | :---: |
| **Linux GCC 14.2.0（`l48/fpga` 16-pad）** | `210.6 KiB`（`215,644 B`） | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0（`q32/fpga` 16-pad）** | `211.1 KiB`（`216,204 B`） | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0（`l100/fpga` 8-pad）** | `208.3 KiB`（`213,288 B`） | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0（`l48/gpio-allpins` 0-LUT）** | `180.4 KiB`（`184,684 B`） | `9,944 B` | `11,572 B` | `101.2 KiB` |
| **Linux GCC 14.2.0（`q32/gpio-allpins` 0-LUT）** | `179.9 KiB`（`184,260 B`） | `9,944 B` | `11,572 B` | `101.2 KiB` |

---

## 8. 测试与验证手册

1. **宿主机 C11 单元测试（Linux & Windows，`-Wall -Wextra -Werror`，含 cJTAG 路径）**：
   ```bash
   cc -std=c11 -Wall -Wextra -Werror -DPROBEX_AG32_HOST_TEST=1 -DPROBEX_ENABLE_CJTAG=1 \
     -Ifirmware/boards/ag32_fpga -Ifirmware/boards -Ifirmware/ports/ag32 \
     -Ifirmware/src -Ifirmware/src/core -Ifirmware/src/jtag -Ifirmware/src/pal \
     -Ifirmware/src/protocol -Ifirmware/src/target -Ifirmware/src/usb \
     firmware/tests/ag32_fpga_stream_test.c firmware/boards/ag32_fpga/ag32_dbg_fpga.c \
     firmware/boards/ag32_fpga/ag32_cjtag.c \
     -o /tmp/ag32_fpga_stream_test && /tmp/ag32_fpga_stream_test
   ```
2. **上游可移植性门禁（Linux / WSL）**：
   ```bash
   PROBEX_CHERRYUSB_DIR="$PWD/firmware/build/deps/CherryUSB" firmware/scripts/check_portability.sh
   ```
3. **实板 `0x10` 连续采样回归（Linux & Windows，PyUSB + libusb）**：
   ```bash
   python3 firmware/tests/ag32_0x10_stream_test.py --serial PXAG-XXXXXXXX --target-mhz 64
   ```
4. **自定义 FPGA 仿真与 Supra 重编比特流**：详见 [`fpga/ag32_fpga/README.md`](../../../fpga/ag32_fpga/README.md)（开源 `iverilog` 仿真与 `build_ag32_fpga.py`）。
