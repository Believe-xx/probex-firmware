# AGM AG32（48-pin / 32-pin 官方开发板）零基础黑箱上手手册

> 旧板请沿用不带 `-tcx-` 的镜像。默认构建保留 L100、L48、Q32 原有的 8 路 FPGA 映射和 GPIO 接线。仅官方 L48/Q32 TCX 板选带 `-tcx-` 的镜像或使用 `-DAG32_TCX=ON`。改脚工具仅适用于 TCX 镜像，GPIO 模式仅限 GPIO8。

[English](QUICKSTART.md) | [简体中文](QUICKSTART.zh-CN.md) | [完整技术与编译文档](README.zh-CN.md)

> **给第一次接触 AG32 用户的承诺**：照着本手册从上往下做，**不需要安装 AGM Supra、不需要安装 AgRV_pio / PlatformIO、不需要安装 C 编译器，也不需要 AGM 定制版 OpenOCD**。只要你手头有一块官方 48-pin 或 32-pin 开发板、一个任意 **CMSIS-DAP**（或一根 USB-TTL 串口线），5 分钟即可完成「选/改 FPGA 排针引脚 → 烧录校验 → USB 免驱枚举 → 连接 STM32 / CH32 / RISC-V 目标板调试」。

---

## 0. 准备清单（软硬件）

### 硬件准备
1. **AGM AG32 官方 TCX 开发板**（二选一，均带板载 `USB1` Type-C 即插即用，3.3 V 逻辑）：
   - **48-pin 官方板**：`AG32VF303CCT6` 或 `AG32VF407CCT6`（`AGRV2KL48`）
   - **32-pin 官方板**：`AG32VF303KCU6`（`AGRV2KQ32`）
2. **烧录工具（二选一）**：
   - **任意 CMSIS-DAP 调试器**（推荐，如 DAPLink、HSLink、akaLink 等；J-Link 同样支持）
   - 若手头没有调试器：任意 **3.3 V USB-TTL 串口模块**（如 CH340 / CP2102 / FT232）
3. **杜邦线若干 + Type-C 数据线**（注意须是**带数据传输线**的 USB 线，不要用纯充电线）。

### 电脑软件（只需 2 个通用开源工具）
1. **Python 3**（3.9+，改引脚与一键调用烧录用；仅走 `--flash uart` 串口烧录时需额外 `pip install pyserial`）。
2. **原版 OpenOCD 0.12+**（走 CMSIS-DAP 烧录用，直接装系统官方包即可，**不需要打 AGM 补丁**）：
   - **Windows**：下载 [xPack OpenOCD](https://github.com/xpack-dev-tools/openocd-xpack/releases) 解压后把 `bin/` 加入 `PATH`（或执行 `winget install xpack-dev-tools.openocd`）。
   - **Ubuntu / Debian / WSL**：`sudo apt update && sudo apt install -y openocd python3`
   - **macOS**：`brew install openocd python3`

### 下载 3 个文件并放在同一个文件夹
从 [GitHub Releases](https://github.com/probex-embedded/probex-firmware/releases) 下载 **`ProbeX-AG32.zip`**（或从 GitHub Actions 下载 `ProbeX-AG32-*` 产物），核对 `ProbeX-AG32.zip.sha256` 后解压到同一目录（例如 `ag32_flash/`），确认包含以下 3 个文件：
1. 对应封装的固件二进制：
   - 48-pin 官方板选 **`ProbeX-AG32-l48-tcx-fpga.bin`**
   - 32-pin 官方板选 **`ProbeX-AG32-q32-tcx-fpga.bin`**
2. 改脚与一键下载脚本：**`ag32_pinmap.py`**
3. 原版 OpenOCD 烧录脚本：**`ag32_dap_flash.cfg`**

---

## 1. 核对开发板跳线与排针（看图接线）

### 情况 A：官方 48-pin 开发板（`AG32VF303CCT6` / `AG32VF407CCT6`）

1. **确认启动跳线**：`H1 (BOOT0)` **断开**（`BOOT0 = 0, BOOT1 = 0`，正常 Flash 启动）。
2. **区分板上的两个 Type-C 口（极易插错！）**：
   - `U1`（6-pin Type-C，左上角靠近电源灯）：**仅供电**，没有 D+/D− 数据线！
   - **`USB1`（16-pin Type-C，右下角）**：直连 `PIN_32 (D−)` / `PIN_33 (D+)`，**烧录完成后 USB 线必须插这里！**
3. **用 CMSIS-DAP 连接板上 `J1`（2×5 下载口）**：
   ```text
   官方 48-pin 开发板 J1（2x5 下载口，板子左下方）
         奇数排         偶数排
      +-----------+-----------+
      | 1  JTCK   | 2  GND    |  <-- 接 CMSIS-DAP 的 SWCLK、GND
      | 3  (NC)   | 4  +3.3V  |  <-- 板子若不插 Type-C，可由 DAP 供 3.3V
      | 5  JTMS   | 6  UART0RX|  <-- 接 CMSIS-DAP 的 SWDIO（PIN_34）
      | 7  UART0TX| 8  (NC)   |      （J1-7/6 仅作 ROM 串口 ISP；运行时 CDC 串口已引出到大排针 U4-11/12！）
      | 9  (NC)   | 10 (NC)   |
      +-----------+-----------+
   ```
   只需接 **3 根线**（若板子已插 Type-C 供电）：`J1-1 (JTCK)` ↔ DAP `SWCLK`、`J1-5 (JTMS)` ↔ DAP `SWDIO`、`J1-2 (GND)` ↔ DAP `GND`。

4. **认识扩展排针 `U4`（2×20，板上右侧——烧完后从这里接目标板！）**：
   ```text
   官方 48-pin 开发板 U4（2x20 扩展排针，1..24 脚有效）
              奇数排                       偶数排
      +------------------------+------------------------+
      |  1  GND                |  2  +5V                |
      |  3  GND   [目标共地]    |  4  +3.3V              |
      +========================+========================+
      |  5  IO10  ★默认 SWCLK  |  6  IO11  ★默认 SWDIO  | <-- 默认 3 线 SWD 就插这里！
      |  7  IO12  ★默认 TDI    |  8  IO13  ★默认 TDO    | <-- 加这 2 根即 5 线 JTAG
      |  9  IO14  ★默认 nRESET | 10  IO15  ★默认 nTRST  |
      | 11  IO16  ★CDC 串口 TX | 12  IO17  ★CDC 串口 RX | <-- 虚拟串口直出大排针（普通串口助手免勾 DTR！）
      +========================+========================+
      | 13  IO18  (可重映射)    | 14  IO19  (可重映射)    |
      | 15  IO21  (可重映射)    | 16  IO22  (可重映射)    |
      | 17  IO25  (可重映射#)   | 18  IO26  (可重映射#)   |  #IO25/26 兼接 LED5/LED4
      | 19  IO27  (LED3, 保留) | 20  IO28  (LED2, 保留) |
      | 21  IO29  (可重映射*)   | 22  IO35  (可重映射)    |  *IO29 挂有按键 SW2
      | 23  IO38  (可重映射)    | 24  IO39  (可重映射)    |
      +------------------------+------------------------+
      （25..40 脚为空脚 NC；板载 W25Q16 占用的 PIN_40..46 已自动避让）
   ```

---

### 情况 B：官方 32-pin TCX 开发板（`AG32VF303KCU6`）

1. **确认启动跳线**：顶部 `H1 (BOOT0)` **断开**（`BOOT0 = 0, BOOT1 = 0`，正常 Flash 启动）。
2. **区分板上的两个 Type-C 口（与 48-pin 版布局完全一致）**：
   - 左侧 `U1 POWER`：**仅供电**，没有 USB 数据线！
   - **右侧 `USB1`（16-pin Type-C）**：直连 `PIN_22 (D−)` / `PIN_23 (D+)`，**烧录完成后 USB 线插这里即可免驱即插即用！**
   *(注：如果你手头是更早期的老版双系统 32-pin 板，没有右侧 `USB1`，可改从老版 `H5-8 (IO23=D+)` / `H5-9 (IO22=D−)` 引出 USB，下载口为 `J2`，`ag32_pinmap.py` 同样兼容老版 `H6-4..8` / `H5-4..7` 别名。)*
3. **用 CMSIS-DAP 连接板上黄色 2×5 下载口 `J1`**：
   ```text
   官方 32-pin TCX 开发板 J1（右侧黄色 2x5 下载口）
         奇数排         偶数排
      +-----------+-----------+
      | 1  JTCK   | 2  GND    |  <-- 接 CMSIS-DAP 的 SWCLK、GND
      | 3  JTDO   | 4  +3.3V  |  <-- 板子若不插 Type-C，可由 DAP 供 3.3V
      | 5  JTMS   | 6  UART0RX|  <-- 接 CMSIS-DAP 的 SWDIO（PIN_24）
      | 7  UART0TX| 8  (NC)   |      （J1-7/6 仅作 ROM 串口 ISP；运行时 CDC 串口已引出到大排针 U4-19/20！）
      | 9  JTDI   | 10 (NC)   |
      +-----------+-----------+
   ```
4. **认识底部 2×20 黄色扩展排针 `U4`（1..20 脚有效——烧完后从这里接目标板！）**：
   ```text
   官方 32-pin TCX 开发板 U4（底部 2x20 黄色排针，1..20 脚有效）
              奇数排                       偶数排
      +------------------------+------------------------+
      |  1  GND                |  2  +5V                |
      |  3  GND   [目标共地]    |  4  +3.3V              |
      +========================+========================+
      |  5  IO05  ★默认 nTRST  |  6  IO07  (可重映射*)   |  *IO07 挂有按键 SW2
      |  7  IO08  ★默认 SWCLK  |  8  IO09  ★默认 SWDIO  | <-- 默认 3 线 SWD 就插这里！
      |  9  IO10  ★默认 TDI    | 10  IO11  ★默认 TDO    | <-- 加这 2 根即 5 线 JTAG
      | 11  IO12  ★默认 nRESET | 12  IO13  (可重映射#)   |
      +========================+========================+
      | 13  IO14  (可重映射#)   | 14  IO18  (可重映射#)   |  #IO13/14/18/19 兼接 LED2..5
      | 15  IO19  (可重映射#)   | 16  IO26  (可重映射)    |
      | 17  IO27  (可重映射)    | 18  IO28  (可重映射)    |
      | 19  IO29  ★CDC 串口 TX | 20  IO31  ★CDC 串口 RX | <-- 虚拟串口直出大排针（普通串口助手免勾 DTR！）
      +------------------------+------------------------+
      （21..40 脚为空脚 NC；其余 U4-5..18 及 J1-7/6 共 16 路 IO 已接入硬件交叉开关！）
   ```

---

## 2. 烧录固件（按需选择 A / B / C 任意一种）

进入存放那 3 个文件的目录，打开终端（Windows PowerShell / Linux / macOS 终端）。

### 路径 A：直接用默认排针（最快，1 条命令）
以 48-pin 为例（32-pin 把文件名换成 `ProbeX-AG32-q32-tcx-fpga.bin`）：
```bash
openocd -f ag32_dap_flash.cfg -c "ag32_flash_write ProbeX-AG32-l48-tcx-fpga.bin" -c "shutdown"
```
> 若使用 J-Link，在 `-f` 前加上 `-c "set ADAPTER jlink"` 即可。

**对照下面预期输出，看到 `Verification PASSED!` 即表示烧录校验完全成功**：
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
*(若使用系统原版 OpenOCD 0.12.0，会多打印一行 `Stock OpenOCD without riscv -dap detected; using standard ARM mem_ap (AP#0) + RISC-V DM SBA.`，属于正常自动兼容，耐心等待约 15–30 秒即可完成。)*

---

### 路径 B：自定义修改 FPGA 调试引脚并一键烧录（免 Supra、免编译器！）

不想用默认排针？直接改 `.bin` 并一步下载，**不需要重编 FPGA 比特流**。

#### 1) 先查看本板可用排针表（可选）
```bash
python3 ag32_pinmap.py --show l48    # 查看 48-pin 全部 16 路可重映射排针
python3 ag32_pinmap.py --show q32    # 查看 32-pin 全部 16 路可重映射排针
```

#### 2) 方式 B-1：交互式向导（最适合新手，防输错）
```bash
python3 ag32_pinmap.py --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin --interactive --flash dap
```
终端会先打印完整排针表，然后逐个询问每个信号要改到哪一脚（支持直接输 **`U4-15`** / **`H6-4`** / **`PIN_21`** / **`21`**，输 **`none`** 可禁用该信号让引脚保持高阻，**直接按回车保留当前值**）：
```text
Enter new pin (PIN_N, header label like U4-15 / H6-4, 'none' to disable, or Enter to keep):
  SWCLK  [PIN_10 (U4-5, pad[0])]: U4-15
  SWDIO  [PIN_11 (U4-6, pad[1])]: U4-16
  TDI    [PIN_12 (U4-7, pad[2])]:
  TDO    [PIN_13 (U4-8, pad[3])]:
  NRST   [PIN_14 (U4-9, pad[4])]: PIN_35
  NTRST  [PIN_15 (U4-10, pad[5])]: none
  DIR    [disabled (Hi-Z)]:
```
确认无冲突后，脚本自动重算 CRC32、生成 `my_l48.bin`，并立即调用 OpenOCD 通过 CMSIS-DAP 烧录校验并复位！

#### 3) 方式 B-2：命令行一行搞定（适合批处理/复用）
```bash
# 48-pin 示例：把 SWCLK/SWDIO 移到 U4-15/16，nRST 移到 PIN_35，关闭 nTRST 和 DIR，并用 DAP 烧录
python3 ag32_pinmap.py \
  --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
  --swclk U4-15 --swdio U4-16 --nrst PIN_35 --ntrst none --dir none \
  --flash dap

# 32-pin 示例：把 SWCLK/SWDIO/nRST 移到 U4-15/16/18，并用 DAP 烧录
python3 ag32_pinmap.py \
  --in ProbeX-AG32-q32-tcx-fpga.bin --out my_q32.bin \
  --swclk U4-15 --swdio U4-16 --nrst U4-18 --ntrst none --dir none \
  --flash dap
```

#### 4) 随时回查某个 `.bin` 当前配置了哪些引脚
```bash
python3 ag32_pinmap.py --inspect my_l48.bin
```

---

### 路径 C：手头没有 CMSIS-DAP？用 5 元 USB-TTL 串口烧录（免任何调试器）
1. 先安装串口库：`pip install pyserial`
2. 将开发板跳线拨为 **`BOOT0 = 1, BOOT1 = 0`**，按一下板载 `NRST` 复位键进入芯片出厂 ROM 串口引导模式。
3. 将 3.3 V USB-TTL 模块接到下载口 `J1`（48-pin）或 `J2`（32-pin）：
   - USB-TTL **`TX`** ↔ 板子 **`UART0_RX`（Pin 6）**
   - USB-TTL **`RX`** ↔ 板子 **`UART0_TX`（Pin 7）**
   - USB-TTL **`GND`** ↔ 板子 **`GND`（Pin 2）**
4. 执行改脚 + 串口烧录（把 `COM5` 换成你的实际串口号，Linux 为 `/dev/ttyUSB0`）：
   ```bash
   python3 ag32_pinmap.py \
     --in ProbeX-AG32-l48-tcx-fpga.bin --out my_l48.bin \
     --flash uart --port COM5
   ```
5. 看到 `Verify PASSED!` 后，**务必将 `BOOT0` 跳线拨回 `0`**，再按一下复位键即可正常启动！

---

## 3. 拔掉 DAP，插上 USB 验证与连接目标板

### 第一步：检查电脑 USB 枚举
拔掉烧录用 CMSIS-DAP，把 Type-C 数据线插到 **48-pin / 32-pin 开发板右侧的 `USB1` 口**（老版无 `USB1` 的 32-pin 板则接 `H5-8/H5-9`）：
- **Windows**：无需装任何驱动！打开“设备管理器”应自动出现：
  - 通用串行总线设备 → **`ProbeX AG32 FPGA`**（WinUSB 自动挂载）
  - 端口 (COM 和 LPT) → 新增一个 **`USB 串行设备 (COMx)`**（即板上的 CDC 串口 `UART0`）
- **Linux**：运行 `lsusb` 应看到 `34b7:8003`，同时系统挂载 `/dev/ttyACM0`。普通用户免 `sudo` 访问执行一次：
  ```bash
  echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="34b7", ATTR{idProduct}=="8003", MODE="0666"' | \
    sudo tee /etc/udev/rules.d/99-probex.rules && sudo udevadm control --reload-rules
  ```

### 第二步：用 `probex-cli` 一键验机
下载最新版 [`probex-host-tools`](https://github.com/probex-embedded/probex-host-tools/releases/latest)（含 `probex-cli`、`probex-desktop`、`probex-gdbserver`），运行：
```bash
# 1. 列出探针（应看到 PXAG-XXXXXXXX）
probex-cli probes

# 2. 查询探针固件版本与支持速率（最高 20 MHz）
probex-cli --probe PXAG-XXXXXXXX probe-info
```

### 第三步：连接目标板（以 3.3 V STM32 为例）

> **安全红线**：AG32 为固定 **3.3 V 逻辑电平**，无电平转换和过压保护。目标板须**独立供电**且**不可超过 3.3 V**，两板 **GND 必须可靠相连**。

| ProbeX 信号 | 48-pin 默认排针 | 32-pin 默认排针 | 接 STM32 20-Pin 调试口 | 接常见 4-Pin SWD 口 |
| :--- | :---: | :---: | :---: | :---: |
| **`GND`** | `U4-1` 或 `U4-3` | `U4-1` 或 `U4-3` | Pin 4 / 6 / 8 / 10 | `GND` |
| **`SWCLK`**（必需） | **`U4-5`**（`IO10`） | **`U4-7`**（`IO08`） | Pin 9 | `SWCLK` |
| **`SWDIO`**（必需） | **`U4-6`**（`IO11`） | **`U4-8`**（`IO09`） | Pin 7 | `SWDIO` |
| **`TDI`**（仅 JTAG） | `U4-7`（`IO12`） | `U4-9`（`IO10`） | Pin 5 | — |
| **`TDO`**（仅 JTAG） | `U4-8`（`IO13`） | `U4-10`（`IO11`） | Pin 13 | — |
| **`nRESET`**（可选） | `U4-9`（`IO14`） | `U4-11`（`IO12`） | Pin 15 | `RST` |
| **CDC 串口 TX / RX** | **`U4-11`**（`IO16`）/ **`U4-12`**（`IO17`） | **`U4-19`**（`IO29`）/ **`U4-20`**（`IO31`） | 交叉接目标板 `RX` / `TX` | `300 bps–3 Mbps`（SSCOM/XCOM/VOFA+ 直接打开即用，免勾 DTR） |

连好后先用 `1 MHz` 测通，再拉满 `20 MHz`：
```bash
probex-cli --probe PXAG-XXXXXXXX --device stm32f103ze --transport swd --clock-hz 1000000 core-info
probex-cli --probe PXAG-XXXXXXXX --device stm32f103ze --transport swd --clock-hz 20000000 core-info
```
同样支持 **ProbeX Desktop**、**GDB Server**（VS Code / CLion / Cortex-Debug）以及 **RISC-V JTAG / WCH CH32（SDI & RVSWD）**。

---

## 4. 常见故障排错速查表（FAQ）

| 现象 | 常见原因 | 1 步解决办法 |
| :--- | :--- | :--- |
| **48-pin 板烧完插 Type-C，电脑完全无反应** | 插到了左上角仅供电的 6P Type-C 口 **`U1`** | 换插右下角的 16P Type-C 数据口 **`USB1`**，并确认使用带数据线的 USB 线。 |
| **32-pin 板烧完插 Type-C，电脑无 USB 设备** | 插到了左侧仅供电口 **`U1 POWER`**（或为老版无 `USB1` 的板子） | 换插右侧 16P 数据口 **`USB1`**（老版无 `USB1` 的板子接 `H5-8/H5-9`）。 |
| **OpenOCD 报 `unable to find a matching CMSIS-DAP device`** | DAP 未插好，或 Linux 缺权限 | 重插 DAP；Linux 临时加 `sudo openocd ...` 或配 CMSIS-DAP udev 规则。 |
| **OpenOCD 报 `Failed to halt` / `SWD error`（板子像变砖）** | 旧固件把 SWD 脚复用了，或把时钟配挂了 | 方法 1：按住板上 `NRST` 复位键的同时运行命令，看到初始化时松手；<br>方法 2：加 `-c "set CONNECT_UNDER_RESET 1"`（需接 nRST 线）；<br>方法 3：**万能救砖**：拨 **`BOOT0 = 1`** 复位，用路径 C（USB-TTL `--flash uart`）直接刷回！ |
| **`ag32_pinmap.py` 报错拒绝我选的引脚** | 该脚属于 USB、8 MHz 晶振、自调试 SWD、UART0 或 48-pin 板载 Flash 保留脚 | 运行 `python3 ag32_pinmap.py --show l48`（或 `q32`）只从列出的 16 路排针里选。 |
| **改过引脚后忘了自己改成了哪几个脚** | 未记录自定义 `.bin` 配置 | 运行 `python3 ag32_pinmap.py --inspect 你的固件.bin`，立即打印当前生效排针与 CRC 校验状态。 |
| **`probex-cli` 能识别探针，但连不上目标 STM32** | 忘接 GND、SWCLK/SWDIO 接反、目标没上电或杜邦线过长 | 确认共地和目标 3.3 V 供电；核对 `SWCLK` / `SWDIO`；先用 `--clock-hz 1000000`（1 MHz）验证，杜邦线尽量 `<= 15 cm`。 |
| **CDC 串口收不到目标日志** | 误接到了 `J1` 而不是大排针 `U4`、TX/RX 未交叉或波特率不匹配 | 运行时 CDC 串口在下方大排针 **`U4-11/12`**（48-pin）或 **`U4-19/20`**（32-pin），不是 `J1`；交叉接 TX → 目标 RX、RX → 目标 TX（SSCOM/XCOM/VOFA+ 不勾 DTR 也可直接收发）。 |
