# MCU-Link Base PA6 · r10 离线核查

建议首次上板使用 GPIO 版，先选 100 kHz。EZH 版仍属实验。两版共用双核架构，均未连接、读取、复位或刷写实物。每个包内的 BIN 和 HEX 是同一份双核镜像的两种格式。只在允许普通未签名镜像的 LPC55S69JBD64 上使用。

本次用两份发布 BIN 执行 Cortex-M33 指令，用 ELF 获取地址，外设由测试程序模拟。结论分为能通过软件复现的错误、从原理图推断的风险和仍需实测的项目。包内 `TESTS.txt` 记录构建版本和测试输出。

## 1. USB1 HS、IP3511 与 CherryUSB

**可复现的错误**　USB 控制器收到 EPSKIP 后，描述符的 ACTIVE 写回可能尚未可见。测试让 EPSKIP 已清而 ACTIVE 长时间保持，随后主机向 EP2 OUT 发 SET_FEATURE(HALT)。

| 同一个模拟故障 | r9 | r10 |
|---|---|---|
| EP2 OUT 的原始描述符 | `0x90020022` | `0x90020022` |
| 请求处理后 | `0x20000000`，覆盖了仍归硬件的描述符 | `0x90020022`，内容保持 |
| EP0 结果 | 未报告失败 | STALL，下一次 SETUP 可恢复 |

`usb_dc.c` 现在等 ACTIVE 清除，再处理残留的 EPSKIP。等待有轮询上限，发布和回收描述符有内存屏障。CherryUSB 此版本忽略端点 HALT 操作的返回码，故在把该类 SETUP 交给协议栈之前检查端点、参数及取消结果。对照 [NXP IP3511 取消路径](https://github.com/nxp-mcuxpresso/mcux-sdk-middleware-usb/blob/ed235e3e785993459080a36fb07049da21449ae3/device/usb_device_lpcip3511.c#L2176-L2220) 和 [CherryUSB 标准端点请求](https://github.com/cherry-embedded/CherryUSB/blob/b6076abe8b1ebd38416ceed27b30d9533f870970/core/usbd_core.c#L841-L873)。

**时钟与内存**　SDK 接受 16 MHz 晶振配置后，固件另等 USBPHY.PLL_SIC 的 bit 31。延迟到第 5 次轮询锁定可以继续，保持未锁定则在 50 ms 预算耗尽后记录 `0x55534232` 并请求复位，未置 DCON。此位与系统 PLL0 的 PLLxSTAT bit 0 分开核查。系统 PLL0 沿用 SDK 的 PLL.1 处理。见 [SDK 系统 PLL](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/drivers/fsl_clock.c#L1638-L1665)、[USB PHY 配置](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/drivers/fsl_clock.c#L2020-L2118) 和 [NXP 勘误 PLL.1](https://www.nxp.com/docs/en/errata/ES_LPC55S6X.pdf#page=18)。

两版的 USB SRAM 从 `0x40100000` 起，列表、12 个独立的 512 B 数据槽、SETUP 的地址分别为 `0x40100000`、`0x40100080`、`0x40101880`。共 6280 B，列表满足 256 B 对齐，数据槽满足 64 B 对齐。检查了首次 SETUP 恢复接收阈值、全速锁定与断开清除、OUT 尾部越写至 8 B 边界、延迟取消、DATA0 恢复、传输超时、重新枚举、WinUSB、CDC 及 ZLP。依据 [USB.4](https://www.nxp.com/docs/en/errata/ES_LPC55S6X.pdf#page=11)、[USB.5](https://www.nxp.com/docs/en/errata/ES_LPC55S6X.pdf#page=15) 和 [TinyUSB IP3511](https://github.com/hathach/tinyusb/blob/331c263400dd5ccf77264cab1fa6bbd9f374b44e/src/portable/nxp/lpc_ip3511/dcd_lpc_ip3511.c)。

**待实测**　冷启动、HS 握手、FS 集线器、拔插和高负载下的真实端点时序。模型直接给出速度和 PHY 状态。

## 2. CPU1 启动、权限与停机

**修复**　r9 的共享就绪位只能证明 CPU1 运行到指定位置。r10 要求 CPU1 首先观察到 CTIMER0 变化，CPU0 随后投递测试中断，CPU1 的 MAILBOX IRQ 必须清除事件并回写确认。两步共用 100 ms 预算。未启动、仅 CPU1 读不到计数变化时记录 `0x43505531`，中断不投递时记录 `0x4D424F58`。这三项注入都在 USB 连接前结束。若两核计时基准同时停止，该软件超时也会失效，此时依赖独立的 WWDT。

**运行中验证**　厂商 IN 忙时收到 CLEAR_FEATURE、OUT 启动失败或接收队列溢出等路径也会通知 CPU1。测试保持 nRESET 有效并让 IN 在途，清除端点暂停后，在 CPU1 前台再次轮询之前检查调试线与复位已释放，再发 HELLO 成功。其他用例包括 UART 与扫描并发、复位时保留在借的 RX、丢弃旧回复、CPU1 故障后停止喂狗。

| 链接结果 | GPIO | EZH |
|---|---|---|
| CPU1 向量表，512 B 对齐 | `0x0002CE00` | `0x0002D200` |
| CPU1 栈起点，大小 16 KiB | `0x200100D0` | `0x2000FFC0` |
| CPU0 栈区，上界不含 | `0x2002D800–0x20031800` | 同左 |
| BIN 字节数 | 193760 | 194944 |

两核共用无 DSP、无浮点指令要求的镜像。CPU0 使用 SYSCON 安全别名，经 CPUCFG、CPBOOT、CPUCTRL 释放 CPU1。CPU1 的 IRQ31 对应邮箱索引 0。对照 [AN12358](https://www.nxp.com/docs/en/application-note/AN12358.pdf#page=2)、[NXP 辅助核启动示例](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/mcuxpresso/boot_multicore_slave.c) 和 [邮箱驱动](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/drivers/mailbox/fsl_mailbox.h#L39-L46)。

**待实测**　没有读取板上 PFR，也没有降低安全属性。假设 ROM 允许普通启动且安全总线配置放行 CPU1 的 Flash、SRAM、GPIO、IOCON、CTIMER0、邮箱及所选后端。模拟器给两个核分别映射内存，CPU1 不映射 USB 和 UART。它不能复现真实权限矩阵、总线竞争、异常入口或全部跨核交错。

## 3. EZH-B 指令、栈和引脚

**修复**　EZH 的 PUSH 向高地址增长，r9 将 SP 放在预留区末端。现从 128 B 栈区起点开始。现有微程序不使用 PUSH，未观察到实际越界。每次 LINES 将 GPO 和 GPD 回写到独立于请求值的两个槽。CPU1 检查回读值后才将引脚切到 F15。分别注入输出值、方向值错误，都未连接任何引脚。SRAMX 副本损坏、引擎无响应、写入途中的停机和重新启动也通过测试。参见 [AN14650 寄存器表](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=9) 和 [栈与返回地址](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=26)。

**独立汇编**　固件使用 GNU 汇编器。另用第三方 [bunny_build 固定版本](https://github.com/wavenumber-eng/bunny_build/tree/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6) 在主机上对独立的操作数和标签列表做两遍汇编，基址为 `0x04000000`。108 个字共 432 B 与 BIN 完全相同。临时副本中翻转索引 9 的分支目的位后，校验器准确报出索引 9。使用的是第三方工具，未用 NXP 官方汇编器交叉验证。

**执行模型**　从 BIN 解码指令，检查无链接 GOTO 保留 RA、空闲轮询、每半相重新装载 heartbeat、低相末采样、ACK/奇偶校验与异常截断。普通跳转按 3 拍计，其他指令取最短发射时间，未模拟实际取指和数据等待。SWD 在半周期设为 50、100、500 拍时，模型观察到的最短低相/高相分别为 53/65、103/115、503/515 拍。见 [AN14650 heartbeat](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=19) 和 [GOTO](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=45)。

**待实测**　[AN12868 表中的 F15](https://www.nxp.com/docs/en/application-note/AN12868.pdf#page=6) 给出了 P0_0 至 P0_7 的相机输入实例，[AN14650](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=25) 给出 GPD/GPO 控制输出示例。两项资料加上寄存器回读仍无法证明 PA6 这组脚在输出、双向换向时都正常。真实 SRAMX 访问、引擎时钟、时序和提速也需要实物确认。

### 复现独立汇编

在仓库根目录，按 README 完成 EZH 构建后执行。下例要求主机 C 编译器。仅取第三方库用于测试，固件无此依赖。

```sh
set -e
build=firmware/build/mcu-link-pa6-ezh
lib=firmware/build/pa6-deps/bunny_build
git clone https://github.com/wavenumber-eng/bunny_build.git "$lib"
git -C "$lib" checkout --detach 98db37eaec55f662f1ff022dcf85c93e4a0e0aa6
cc -std=c11 -I"$lib/include" firmware/tests/pa6_ezh_reference.c \
    "$lib/src/bunny_build.c" "$lib/src/bunny_build__instr.c" \
    "$lib/src/bunny_build__psuedo_instr.c" -o "$build/pa6-check-ezh"
start=$(arm-none-eabi-nm "$build/probex.elf" | awk '$3 == "pa6_ezh_image"{print $1}')
end=$(arm-none-eabi-nm "$build/probex.elf" | awk '$3 == "pa6_ezh_end"{print $1}')
"$build/pa6-check-ezh" "$build/probex-mcu-link-pa6.bin" "$start" "$end"
```

## 4. AHB GPIO、SWD/JTAG 时序与 U4 换向

**可验证范围**　[数据手册第 58 页 GPIO 说明](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=58) 说明整组引脚可用一条指令更新，未给出 CPU1 从发出读写到引脚生效的固定拍数。固件从写 MPIN 后读取的 CTIMER0 时间戳计时。测试让每条已执行指令耗费 1 个计数，GPIO 与 CTIMER 分别附加 0、2、4、8 个计数，组合为 16 组。每档分别执行 54 个 SWD 时钟和 41 个 JTAG 时钟，每帧跨越一次 32 位计数器回绕。共 96 帧，全部验证输入数据、边沿数和半周期下限。

| 时钟上限 | 要求半周期 | SWD 最短低相 / 高相 / 采样偏移 | JTAG 最短低相 / 高相 / 采样偏移 |
|---|---:|---:|---:|
| 100 kHz | 500 | 506 / 507 / 506 | 513 / 510 / 508 |
| 500 kHz | 100 | 106 / 107 / 106 | 113 / 110 / 108 |
| 1 MHz | 50 | 57 / 59 / 58 | 65 / 62 / 60 |

表中各列独立取最小值，单位为模型计数。采样偏移从写入低相到发出 PIN 读请求，只统计需要采样的时钟。这组数据不能用来推算实际最大线速。

**板级预算**　在两侧电源均为 3.3 V ±0.3 V、−40 至 85 °C 和手册测试负载下，[U3](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=11) 的 A→B 下降沿与 [U4/U5](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=11) 的 B→A 最慢返回共需预留 5.0 + 5.6 = 10.6 ns。按 1 MHz 档要求的 500 ns 半周期扣除这两项，尚余 489.4 ns 供目标输出、布线、输入同步和采样裕量共同使用。这个推算依赖所列条件，实际器件、负载和 VTref 变化时需要重算。

**RVSWD 修复**　[PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) 的 R12 在 U4 的目标侧。P0_2 从驱动低切到输入、U4 仍向外驱动的间隙，原来的内部上拉可能在 CLK 仍高时使 SWIO 提前上升，形成假 STOP。r10 在 RVSWD 和 SDI 会话中用 MODE=3 保持电平，结束时恢复 MODE=2 上拉。测试核对换向时的配置、时钟下降与 U4 释放的同一次写入、START/STOP 和尾部校验。模型无法复现真实电压或两颗转换器的传播偏差。

**回归**　两版都通过 FS/HS 下的协议测试，包括 MEM-AP、APv2、SBA、Program Buffer、周期性采样、SDI 和 RVSWD。跨平台检查也通过。SDI 8 MHz 仍属实验档，目标端上拉和波形限制见 [WCH 验证记录](WCH-validation.zh-CN.md)。真实 USB 枚举、信号完整性、吞吐量和具体目标兼容性均未验证。
