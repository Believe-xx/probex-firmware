# MCU-Link Base PA6 的 50 MHz 实验固件（r12）

**结论**　仅在 LPC55S69 1B 的 150 MHz 模型中，SWD 和 JTAG 都能在一段内连续三拍一位，最长 64 位。长流有停顿，实物速度和读回可靠性均未验证。如果要求实板稳定 50 MHz 或连续无间隙，当前未达到采用条件。默认构建继续使用 GPIO，GPIO 也不提供 50 MHz。全程未连接、复位或烧写 PA6。

## 时钟与准入

- [NXP AN12868 §7.4.1](https://www.nxp.com/docs/en/application-note/AN12868.pdf#page=5) 说明相机引擎与 Arm 共享系统时钟。[LPC55S6x 数据手册](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=75) 规定 0A 上限为 100 MHz，1B 为 150 MHz。PA6 是 PCB 版本。[NXP 版本识别说明](https://community.nxp.com/t5/LPC-Microcontrollers-Knowledge/Understanding-LPC55S6x-Revisions-and-Tools/ta-p/1117604) 给出了 DIEID.REV_ID 的含义。
- 专用构建先以 100 MHz 完成 ROM/FFR 访问，SDK 的 `Chip_GetVersion()` 返回 1 才调用 `BOARD_BootClockPLL150M()`。0A 和未知版本保持 100 MHz，最高请求档为 4 MHz。J5 禁用调试时不报告可用速率。协议中 50 MHz 对应第二个 32 位频率字的 bit 18。只有显式请求该频率才走新路径。
- r11 的 4 MHz 请求在 100 MHz 下向上取整为每半周期 13 拍。heartbeat 以外还有 3 拍，所以模型上限为 100 / (16 + 16) = 3.125 MHz。100 MHz 下的 50 MHz 每位只有两拍，当前需要第三拍折叠输入。r12 的 150 MHz 档绕开 heartbeat。较低档继续使用原程序。
- [PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) 上的 J6 仍走 P0_0 至 P0_3。P0_3 始终为输入。U4 的 P0_28 由 CPU1 管理，SWD 换向时先解除驱动，至少等待 100 ns。50 MHz 使用快速输出斜率，退出时恢复。SDI、RVSWD 仍使用 CPU1 GPIO，SDI 的 512T 复位脉宽单独计算，避免 150 MHz 下 8 MHz 的半整数误差。

## 三拍数据通路

参考 [AN14650 单周期指令表](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=31)、[GPIO 寄存器](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=9) 和 [§5.9、§5.10](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=39)。假定每拍取一条指令、寄存器结果下一拍可读，GPI 在对应读指令可见。表中时间是发射位置，不含芯片及外部传播延迟。

| 拍 | 段内理想位置 | EZH 操作 |
|---|---:|---|
| A | 0 ns | 拉低 CLK 并发下一位。JTAG 的 ANDOR 将 GPI 的 bit 3 保存在不驱动的 GPO bit 3，同时更新 TMS/TDI。SWD 收时只取 bit 2，发时直接载入电平。 |
| B | 6.67 ns | 用 ROR_XOR 将上一位折入 R5 或 R6。首位无前一采样，执行 NOP。 |
| C | 13.33 ns | OR_IMM 拉高 CLK，数据保持。 |
| 下一次 A | 20 ns | 采上一个周期的数据并发新数据。末位单独采样和折叠，不增加时钟。 |

两个累加寄存器各保存 32 位。JTAG 的折叠结果也包含下一拍的 TDI/TMS。CPU1 将每个累加器按输入脚位置和实际长度旋转，再用已知的两条输出位流分别旋转 2 位及 1 位做异或消除。测试覆盖跨第 32 位的任意数据与尾段。SWD 的奇偶校验在 CPU1 以移位异或完成。读 ACK 和数据段分开提交，失败时不发数据。JTAG 每个受保护 DR 完成后才决定能否继续，SBA 首三个受保护响应保留额外两个时钟。

SRAMX 的 0x04000000 放置 704 字节驻留程序。0x04001000 开始的 784 字节容纳 64 个三拍槽与四条尾指令。每次高速会话在引脚切换前建立并读回模板，执行循环、ANDOR、ROR_XOR、GPO、GPD 自检。CPU1 仅在上次完成后更新下降沿槽和尾部，DSB 后提交。主机只能提供数据和长度，选择预定的寄存器或两位立即数。跳转目的地由固件固定。邮箱复位时先断开 CLK，禁止继续提交。

## 离线证据与限制

两颗 Cortex-M33 由 Unicorn 执行 BIN，EZH 解释器逐条执行从 SRAMX 取出的指令。PLL、物理引脚和电平转换器没有被仿真。CPU1 指令数以 Unicorn 指令回调计，不含硬件访存等待。EZH 计数包含命令和收尾，不计 CPU1 构造期间的空档。两列不能直接相加换算实测速率。

| 操作 | 时钟数 | 段数 | CPU1 指令数 | EZH 模型拍数 |
|---|---:|---:|---:|---:|
| Sequence JTAG | 4096 | 64 | 90,267 | 14,592 |
| Raw JTAG | 4096 | 64 | 121,260 | 14,592 |
| SWD DRW 读 16 字 | 752 | 49 | 31,471 | 4,666 |
| SWD DRW 写 16 字 | 752 | 33 | 29,492 | 4,090 |

4096 位在完全连续的 50 MHz 时钟下只需 81.92 µs。即使按 CPU1 每拍执行一条指令的理想估算，Sequence 的 CPU1 工作量也约为 602 µs。仅凭段内频率无法判断整体速度是否优于 GPIO。

- 512 组随机长短段共 16,640 个时钟，检查每个数据位和相邻上升沿。另测 1 至 1281 位 JTAG 尾段、SWD WAIT/FAULT/ORUN/校验、JTAG-DP 35/36 位、DMI 41 位、APv2、SBA、Program Buffer、周期采样、HS/FS USB 和中途复位。延迟模型只检查样值是否来得及，注入四拍回传延迟后测试字无法正确读回。
- 用 [bunny_build 指定版本](https://github.com/wavenumber-eng/bunny_build/tree/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6) 独立汇编并核对 176 个驻留指令字及 396 个运行时快照指令字。三个快照各破坏两处，检查器均拒绝。该汇编器对 ANDOR 有编码警告。交叉比对确认两种生成方式一致，仍需实物确认编码和相邻指令的数据依赖。
- 理想低相 13.33 ns，高相只有 6.67 ns。需核对目标最短高电平、TCK/SWCLK 占空比和建立保持时间。按两侧 3.3 V 档和厂商测试负载，以时钟下降沿发起的返回为例，[U3 的下降传播最大值](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=11) 为 5.0 ns，[U4/U5 回传最大值](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=11) 取 5.6 ns。理想 20 ns 减去两项只剩 9.4 ns，还要容纳 MCU 输出、目标响应、走线、线缆、GPI 同步和采样裕量。该估算不能证明收发闭合。不同 VTref 和目标需重算。尚未确认 PA6 实物芯片版本、FUNC15 输出、实际 EZH 取指节拍或 GPI 采样相位。
- 后续获准实测时，先核对芯片版本、低档握手及自检，再在 J6 测 TCK/SWCLK 高低时间、数据和 U4 方向，分别用已知目标验证 IDCODE/DPIDR、连续随机写回读、错误率和整段吞吐。没有执行这些步骤。

## 复现

依赖目录和工具链沿用 [PA6 构建说明](README.md)。在仓库根目录运行，独立汇编器源码目录用 `lib` 指定。

```sh
b=firmware/build/mcu-link-pa6-r12-ezh50
cmake -S firmware -B "$b" -G Ninja -DPROBEX_PORT=lpc55s69 \
    -DPROBEX_PA6_EZH=ON -DPROBEX_PA6_EZH_50=ON \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
    -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
    -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
cmake --build "$b"
py="$deps/venv/bin/python"
"$py" firmware/tests/mcu_link_pa6_test.py "$b"
"$py" firmware/tests/pa6_wch_timing.py "$b"
"$py" firmware/tests/pa6_ezh50.py "$b" "$b/bursts.bin"
cc -DPROBEX_PA6_EZH_50=1 -std=c11 -I"$lib/include" firmware/tests/pa6_ezh_reference.c \
    "$lib/src/bunny_build.c" "$lib/src/bunny_build__instr.c" \
    "$lib/src/bunny_build__psuedo_instr.c" -o "$b/pa6-check-ezh"
symbol_address() { arm-none-eabi-nm "$b/probex.elf" | awk -v name="$1" '$3 == name {print $1}'; }
"$b/pa6-check-ezh" "$b/probex-mcu-link-pa6.bin" "$(symbol_address pa6_ezh_image)" \
    "$(symbol_address pa6_ezh_end)" "$b/bursts.bin" "$(symbol_address pa6_ezh_resume)"
```
