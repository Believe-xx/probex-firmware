# ProbeX · MCU-Link Base Rev PA6

仅适用于 Embedded Artists 设计的 **MCU-Link Base PA6**（LPC55S69JBD64）。默认构建使用普通 GPIO。快速 GPIO 版启用 `PROBEX_PA6_FAST_GPIO`，与 EZH 互斥。EZH、EZH Fast、EZH 30 和 EZH 50 为独立实验构建。独立 GPIO 版已在 PA6 上完成 USB 枚举和三档 SWD 读写。UF2 自动更新和 EZH 30 空载收发已在 PA6 上验证。刷写将替换探针原来的 NXP 固件。ProbeX 使用自己的协议，原来的 CMSIS-DAP、J-Link 和 SWO 服务不会保留。新版提供 [ProbeX SWO 采集](SWO.zh-CN.md)。

[SWD 与 JTAG 区域采样和原语优化前后对照](Regions-PA6.zh-CN.md) 对应 GPIO 版 `72cdcacd`。20 MHz 档，64 B 相邻分段的帧内速率分别提高到原来的 5.29 倍和 11.98 倍。64 B sparse 实测分别为 3,702 和 7,111 组/s。

此前的 [JTAG 40 拍内核、4–64 B 连续和稀疏采样及原语读写](JTAG-PA6.zh-CN.md) 对应 GPIO 版 `981f584a`。20 MHz 档双请求固定 4 B 自由采样 JTAG 31.64 万点/s，SWD 27.51 万点/s。该版连续多字和稀疏区域均由 SWD 领先。

[PA6 自由采样和定周期实测](Periodic-PA6.zh-CN.md) 记录快速 GPIO 版 `fed01407` 在 MCXN947 上的 SWD 和 JTAG 结果。单地址 4 B、双请求含 USB，SWD 25 MHz 自由采样 32.59 万点/s，JTAG 20 MHz 档 19.66 万点/s。分别指定 3 µs 和 5 µs 时，帧内 P99 为 3.080 µs 和 5.033 µs。跨帧存在空隙。

[CPU1 快速 GPIO 18 档实测和内存布局](GPIO-30.zh-CN.md) 使用 `-DPROBEX_PA6_FAST_GPIO=ON -DPROBEX_PA6_UF2=ON` 单独构建。1B 版 PA6 与 MCXN947 已通过 100、200、500 kHz 以及 1 至 30 MHz 常用档位 SWD 验证。30 MHz 档 4 KiB 双请求 MEM-AP 读写分别为 2.027 和 2.045 MB/s，固定 4 B 批采样含 USB 为 30.9 万点/s。该版数据保留作对照，JTAG 上板结果见上方采样报告。

[EZH 30 MHz 测试版](EZH-30.zh-CN.md) 已接入 SWD 与 JTAG。仅在 LPC55S69 1B 的 150 MHz 档开放。32,708 位随机双线 Raw JTAG 扫描，单请求逐包等待的两轮万包吞吐为 20.6881 和 20.6755 Mbit/s，J6 波形和目标板通信待测。

[纯 EZH 双线分相 JTAG 的相邻时隙预取](EZH-prefetch.zh-CN.md) 将 140,096 B 样本降至 105,152 B。57 个满包在原分区通过，仍有强制回零输入无法排程。仅限离线模型。

[纯 EZH 查表与硬件循环切换](EZH-intervals.zh-CN.md) 使 200,432 B 双长度混排反例降到 92,956 B。默认布局仍有超预算输入，未接入固件。

[纯 EZH 双线分相 JTAG 的局部寻址](EZH-local.zh-CN.md) 将原 170,096 B 的反例降至 60,672 B。仍有满包无法连续排程，仅为离线验证。


[纯 EZH 非周期 JTAG 与 SWD 混合读写](EZH-chain.zh-CN.md) 给出 50 MHz 的条件证明和双线分相反例。仅为离线模型，未加入下方固件。

[按 AN14650 更新的 EZH 固件和离线对照](EZH-AN14650.zh-CN.md) 已覆盖常规 SWD、JTAG 和 1B 实验档。满足 1,024 时钟重复条件的 Raw JTAG 可一次执行 32,708 位，其他长流仍会分段。下方按版本列出的早期结果保留作对照。

[纯 EZH 批量事务与模拟性能](EZH-jobs.zh-CN.md) 覆盖 SWD / JTAG MEM-AP、APv2、DMI、SBA 和 RV32 Program Buffer。CPU1 仅提交和回收独占缓冲区。1357 个任务样例通过，另有回传延迟导致状态成功但数据错误的反例。离线原型尚未接入固件。

[纯 EZH 跨窗口跳转和共享指令后缀](EZH-cross.zh-CN.md) 已在 150 MHz 模型中逐拍通过原 270 入口反例。立即数移位的七窗口版用 296 个代码段承载 356 个入口。可变移位的混合表在一次扫描中到达 765 个入口。最长 125 时钟的乱序混排仍有反例。只做 JTAG 离线验证。

[纯 EZH 共享入口和循环计数](EZH-windows.zh-CN.md) 已在 150 MHz 离线模型中连续回放原 300 组混排，32,708 个 JTAG 时钟均为三拍。指令占 63,268 B，接收和控制占 94,184 B。切段后每段最多 10 个时钟有容量保证，任意双线数据仍有反例。未接入固件。

[纯 EZH 循环地址预取和混合排程](EZH-ends.zh-CN.md) 已在原内存预算中逐拍通过 38 段反例，宽跨度的 64 个乱序样本全部通过。仍有双线任意变化的请求无法排程。仅为 JTAG 离线研究，未接入固件。

[纯 EZH 索引预取和不规则交替流](EZH-lookahead.zh-CN.md) 在 150 MHz 离线模型中把[原字典](EZH-dictionary.zh-CN.md)的最短读取余量从 0 拍增至 6 拍。32,708 时钟的普通移位支持任意 TDI，原来失败的 26 段交替流已通过。TDI、TMS 同时任意变化仍有反例。未编入固件。

[EZH 同步采样 TDO](EZH-sync.zh-CN.md) 在扫描中无需 CPU1 补页。纯 EZH 离线模型通过 10,000 个任意分极性时钟和 32,708 个固定相位或特定重复帧时钟。另有 DMA 只搬 SRAM 的对照。未验证任意长流分极性 50 MHz 或硬件锁存时刻。

[独立发送相位与 DMA 双缓冲](EZH-split-dma.zh-CN.md) 在压缩循环里实现了数据上升提前两拍、下降提前一拍。模型验证 32,708 个 JTAG 时钟和连续 546 笔 SWD 读或写。JTAG 依赖另一组定时 DMA 准确取样，SWD 要求四周期换向。尚未验证实物 50 MHz。

[1.8 V 发送时序实验](EZH-tx-1v8.zh-CN.md) 分别调整上升和下降数据的发送时刻，按 STM32H5E 和 Artix UltraScale+ 的时序检查 50 MHz。已知相对偏差的部分模型可以满足建立与保持时间。尚无 PA6 实物偏差界限。

[P0_28、SWD 换向与 TDO 采样实验](EZH-phase.zh-CN.md) 增加了 EZH 写 GPIO 方向控制、SWD 完整读写和 JTAG 跨位采样。模型中已配置四周期换向的目标可在单笔成功事务内保持 50 MHz。1.8 V 和 3.3 V 都还没有实物时序保证。

[压缩位流与 DMA 双缓冲实验](EZH-packed.zh-CN.md) 在独立模型中检查了 32,708 位连续 JTAG、SWD 同向流、ACK 条件执行和延迟故障。以上离线原型均未编入固件。

[r13 长扫描与 DMA 双缓冲评估](EZH-stream.zh-CN.md) 记录 1B 版的三拍实验。当时的离线模型中，JTAG 一次最多连续 4096 位，原始 SWD 同向序列最多 64 位。**尚未实测 50 MHz，长流仍有段间停顿**。默认关闭高速实验。短扫描和电气限制见 [r12 实验记录](EZH-50.zh-CN.md)。

[r11 EZH 优化与验证](EZH-r11.zh-CN.md) 记录三种移位循环、扫描合并、速度设置和同一输入下的 r10 对比。

[r10 四项离线核查记录](PA6-audit-r10.zh-CN.md) 包含 USB 端点取消、CPU1 启动握手、EZH 独立汇编比对、GPIO 时序和 RVSWD 换向结果。

## 自动更新

见 [PA6 UF2 初装、回跳和自动更新](uf2/README.md)。启用 `PROBEX_PA6_UF2` 后，首次通过 J3 写入 `pa6-factory.bin`。后续脚本按序列号进入 UF2、提交镜像、等待应用重连并核对 CRC。未启用 UF2 时保留独立镜像布局。

快速 GPIO 版在 SRAMX 中连续放置常驻代码和换档缓冲区。ELF 将两者分为 RX 和 RW 两个装载段。换档缓冲区（NOLOAD）不占用 Flash 镜像空间，CPU1 在换档时写入并执行代码。ELF 段权限不会配置运行时 MPU。

## 功能与限制

- 两颗 Cortex-M33 默认共用 100 MHz 系统时钟。快速 GPIO、EZH 30 和 EZH 50 在 1B 版芯片上切换至 150 MHz，其他芯片版本保持 100 MHz。外部晶振 16 MHz。CPU0 负责 USB 和串口，CPU1 运行调试引擎。支持 Arm SWD、Arm JTAG-DP、RISC-V 四线 JTAG、Raw JTAG、WCH 单线 SDI、双线 RVSWD 短帧和目标 nRESET。
- 默认构建的 SWD 和 JTAG 可选 100 kHz、500 kHz、1 MHz 三档。快速 GPIO 在 1B 上开放 100 kHz 至 30 MHz 共 18 档。EZH Fast、EZH 30 和 EZH 50 另开放 2、4 MHz 请求档，后两者在 1B 上分别增加 30 和 50 MHz 实验档。默认 GPIO 版以 CTIMER0 逐边沿计时，快速 GPIO 版在 150 MHz 下使用 SRAMX 汇编内核，EZH 常规档用引擎的 heartbeat 计数器。档位是时钟上限，指令、总线和字段交接开销会拉长周期。首次验证建议选 100 kHz。时钟请求值仍需仪器确认。
- J1 使用 USB1 HS 控制器和 CherryUSB。固件自带 IP3511 设备驱动，支持高速和全速、WinUSB 描述符、ProbeX Bulk 和 CDC ACM。设备名为 `ProbeX MCU-Link PA6`，序列号前缀为 `PXML-`，板型 ID 为 `18`。沿用仓库的原型 VID/PID `34B7:8003`，仅供开发验证。对外发布前应配置获授权的 USB 标识。
- J7 使用 FLEXCOMM0 USART，默认 115200 8N1。主机需置 DTR。支持 7/8 位、无/奇/偶校验、1/2 个停止位。请求范围为 300 至 3000000 baud，具体取决于 SDK 能否配置对应分频。无硬件流控。
- J6-6 支持 [SWO NRZ 8N1](SWO.zh-CN.md)，FLEXCOMM3 RX 配合 DMA0 通道 8，标称上限 9.6 Mbps。可与 SWD、J7 VCOM 并用。JTAG、WCH 需先释放 SWO。
- 本版未实现 cJTAG、RVSWD 长帧、外设隧道、软件跳转 ISP 或 SCT 触发的通用 DMA 扫描。板上电平转换跟随 VTref，固件没有电压测量、欠压联锁或目标供电功能。

## 双核执行和故障恢复

两个核共用一份 BIN / HEX，无须单独烧写第二个镜像。CPU0 在复位时复制 SRAM 代码、清零 BSS、配置引脚安全状态并采样 J4/J5。随后通过 SYSCON 的 CPUCFG、CPBOOT 和 CPUCTRL 启动 CPU1。CPU1 从镜像内 512 字节对齐的独立向量表进入，设置自己的 VTOR 和栈限制，跳过 C 运行库的全局初始化。两核各用 16 KiB 栈。SDK 链接脚本的独立 `m_core1_image` 区域留空，第二核的代码和向量表都在主镜像内。

| 资源 | 运行时归属 |
|---|---|
| J1、J7、LED1 | CPU0 运行 CherryUSB、USB1 和 FLEXCOMM0 中断、端点和串口队列，处理主机收发和统计快照 |
| ProbeX 协议与调试 | CPU1 解析请求，管理会话、目标状态和应答，执行 Arm SWD / JTAG-DP、RISC-V DMI、Raw JTAG、nRESET、采样与 RTT |
| J6-6 SWO | CPU1 管理 P0_3 复用，CPU0 运行 FC3、DMA0 完成中断与 32 KiB 接收环 |
| J6 调试 GPIO | GPIO 版由 CPU1 在 SRAM 中执行位循环。EZH 版的 SWD 和 JTAG 由 CPU1 提交扫描，EZH-B 直连 P0_0 至 P0_3，采集 SWO 时 P0_3 归 FC3。所有版本的 WCH 时序均由 CPU1 使用 GPIO 执行。USB 和串口中断只进 CPU0。CPU1 只启用用于启动握手和紧急停机的 MAILBOX 外设中断 |
| CTIMER0 | 以 MAIN_CLK 计数，预分频为 0。两核只读同一 32 位计数值，分别扩展为 64 位。P0_0 仍为 GPIO，不输出 MAT0。SCT0 留给后续 DMA 验证 |

CPU1 缺少 DSP 和 FPU，因此整个镜像按 `-mcpu=cortex-m33+nodsp -mfloat-abi=soft` 构建。启动顺序参考 [NXP AN12358 第 2 页](https://www.nxp.com/docs/en/application-note/AN12358.pdf#page=2) 和 [SDK 的辅助核启动代码](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/mcuxpresso/boot_multicore_slave.c)。[SDK 邮箱定义](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/drivers/mailbox/fsl_mailbox.h#L39-L46) 中 LPC55S69 的 `kMAILBOX_CM33_Core1` 对应索引 0。

- **收发缓冲**　CPU0 在共享 SRAM 发布一个连续的 RX 区间。CPU1 直接解析，分片仍由原解析器拼接。CPU1 交还已读字节、提交 TX 槽或请求诊断时，通过单个命令等待 CPU0 前台确认。每个时钟边沿都由 CPU1 本地处理。发送完成或控制器确认中止后，CPU0 最后一步才原子发布槽已空闲。
- **USB 断连和复位**　CPU0 先发布复位标志，再触发邮箱。CPU1 中断撤销当前调试操作。EZH 版先断开时钟复用、恢复 F0 并停止引擎。所有版本均屏蔽 MPIN 写入并释放调试线及 nRESET。CPU1 前台退出当前请求并清理会话后才确认复位。此后 CPU0 才可回收旧 RX 并重新接收请求。临界区及总线仲裁造成的响应延迟需上板测量。
- **启动或运行故障**　CPU1 先验证 CTIMER0 在前进，再启用 MAILBOX 中断并报告就绪。CPU0 等待就绪并发送测试中断，两步共用 100 ms 预算，分别以 `0x43505531` 和 `0x4D424F58` 标记超时。随后等待 USB PHY PLL 锁定最多 50 ms，超时记录 `0x55534232`。上述故障都会在 USB 接通前请求系统复位。CPU1 异常处理程序尝试释放调试线并停止心跳。CPU0 仅观察到新的心跳时才刷新约 8 s 的硬件看门狗。任一核卡死都不能持续喂狗。硬件故障时如无法进入异常处理程序，需等看门狗复位才能恢复。
- **吞吐量边界**　两核仍共享 Flash、SRAM 和外设总线，跨核交接也占用时间。双核版保留原来的时钟档位。仅凭离线模拟不能推断 SWD / JTAG 实际频率、吞吐量增益或串口无丢包。

## 接线与复用

引脚依据 [PA6 原理图第 3 至 5 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=3) 和 [NXP UM11931](https://www.nxp.com/docs/en/user-manual/UM11931.pdf#page=2)。J6 是目标接口，J2 是探针 MCU 自身的调试焊位。先给探针上电，再给目标板上电。目标板需自供电、共地并连接 J6-1，单独使用 J7 时也需要 VTref。

| J6 | 信号 | LPC55S69 / 封装脚 | 方向与板上连接 |
|---|---|---|---|
| 1 | VTref | P0_31 / 15 经分压采样 | 目标 I/O 电源参考，板卡规格 1.2 至 5 V。本版不读 ADC |
| 2 | SWDIO / TMS / SWIO | P0_2 / 52 | U4 双向，P0_28 高时探针发送 |
| 3、5 | GND | 地 | 接目标地 |
| 4 | SWCLK / TCK | P0_0 / 36 | U3 输出 |
| 6 | TDO / SWO | P0_3 / 53 | U5 输入，TDO 与 FC3_RXD 互斥 |
| 7 | 目标 ISP | P0_14 / 47 | U8 开漏，保持释放，常规调试悬空 |
| 8 | TDI | P0_1 / 2 | U3 输出 |
| 9 | 检测 | P0_22 / 50 | 上拉输入，不作为互锁 |
| 10 | nRESET | P0_19 / 58 | U7，P0_13 控制方向。只主动拉低，释放时切回输入 |

J7-1 接目标 TX（探针 P0_24，FC0_RXD），J7-2 接目标 RX（探针 P0_25，FC0_TXD），J7-3 接地。这里按 U9/U10 的硬件方向和 [UM11931 第 6 页](https://www.nxp.com/docs/en/user-manual/UM11931.pdf#page=6) 接线。

J3 闭合上电进入探针 ROM ISP，正常运行时断开。LED1 与 J3 共用 P0_5，USB 配置完成后点亮。J4、J5 在启动时采样。短接 J4（P0_18）关闭 UART 转发，USB 复合描述符保持不变。短接 J5（P0_27）关闭所有调试操作和目标复位。U3 没有输出使能，释放时 MCU 用弱下拉保持时钟为低，用弱上拉保持 TDI 为高。**J5 无法让 J6 上的 U3 输出变为高阻**，与其他探针共用总线前应断开 J6。

下表列出与加速有关的常规复用。F0 用于默认 GPIO 版，其他编号见 [LPC55S6x 数据手册表 3](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=8)。P0_0 至 P0_3 另有 F15 直连 EZH 的用法，见下文的 GPIO 时序分析。

| 引脚 | FLEXCOMM | 定时器、SCT 和其他候选 |
|---|---|---|
| P0_0 | F2 FC3_SCK | F3 CTIMER0_MAT0，F4 SCT0_GPI0 |
| P0_1 | F2 FC3_CTS/SDA/SSEL0 | F3 CTIMER_INP0，F4 SCT0_GPI1，F6 SD1_CLK，F7 CMP0_OUT |
| P0_2 | F1 FC3_TXD/SCL/MISO/WS | F2 CTIMER_INP1，F3 SCT0_OUT0，F4 SCT0_GPI2 |
| P0_3 | F1 FC3_RXD/SDA/MOSI/DATA | F2 CTIMER0_MAT1，F3 SCT0_OUT1，F4 SCT0_GPI3 |
| P0_28 | F1 FC0_SCK | F3 CTIMER_INP11，F4 SCT0_OUT7，F9 PLU_OUT1 |

LPC55S69 提供 AHB GPIO，没有独立的 FlexIO 或 FGPIO。FC3 SPI 主机的 MOSI 落在只能接收的 TDO，TDI 的复用是 SSEL0，无法直接组成 JTAG 主机。若单独研究 SWD 读阶段，可尝试只接通 FC3 的 SCK 和 MISO，P0_3 保持输入。P0_0 至 P0_3 也没有可直接用于四线扫描的 PLU 输出组合。

## 原理复核和实物验证边界

双核版 `r13` 保留 `r2` 的引脚和电气修订，USB 主协议版本和板型 ID 不变。

| 检查项 | 判断依据和改动 | 仍要上板确认 |
|---|---|---|
| 启动 | PA6 上的 Y1 为 16 MHz，默认使用 SDK PLL0 的 100 MHz 配置。复位向量从 Flash 0 读取，启动程序将扫描循环搬入 SRAM | ROM 启动、PLL 锁定、CPU1 启动、CTIMER0 计数、邮箱中断和看门狗 |
| U7 复位方向和 U8 目标 ISP | P0_13 和 P0_14 是特殊 I²C 引脚。原版漏设 IOCON.EGP。修订版置 EGP 并清 OD，置高 U8 输入以释放开漏输出。U7 的 DIR 有 R21（2 kΩ）下拉，置高后等 1 µs，读不到高电平就撤销请求，禁止 P0_19 输出 | 实测 P0_13 能否拉高，J6-10 低脉冲和释放电平，J6-7 未被拉低 |
| SWDIO 换向 | 原版连续写方向与使能，未规定最短间隔。修订版在 Park 后、下一下降沿前释放 SWDIO。切换 U4 时 P0_2 保持输入，等至少 10 个内核周期并回读 P0_28，异常时停止扫描 | 同时测 P0_28、P0_2、J6-2 与 J6-4，确认无争用和异常边沿 |
| JTAG | TDI/TMS 在低相建立，低相末尾采 TDO。以 Run-Test/Idle 为起点，DR 扫描要 3 个进入时钟、N 个数据时钟和 2 个退出时钟，最后一个数据位同时置 TMS。35/36 位需要 40/41 个时钟，41 位 DMI 另加 idle | 实际 IDCODE、长链读回、线缆负载和最高频率 |
| UART | 按 U9、U10 方向核对。J4 闭合时 P0_25 增加上拉，避免 U10 的输入悬空 | J7 回环、实际波特率和并发丢字节 |
| USB1 | 增加 USB.4 的 PHY 接收阈值切换与全速锁定。USB.5 可能使 OUT 短包多写至 8 字节边界，驱动用独立 512 字节中转区，只复制报告长度 | 直连高速主机、经全速集线器、带负载重插 |

P0_13/14 的开漏限制见 [LPC55S6x 数据手册第 45 页注 5](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=45)。[SDK 的 IOCON 定义](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/LPC55S69_cm33_core0.h#L13149-L13196) 区分 EGP 和 OD。两处描述存在差异，不能仅凭寄存器确认驱动能力。方向脚回读只能检查探针一侧，无法确认目标实际进入复位。首次测试时建议让 J6-7 悬空。

SWD 换向和 JTAG 采样参考 Arm [SW_DP](https://github.com/ARM-software/CMSIS-DAP/blob/main/Firmware/Source/SW_DP.c) 和 [JTAG_DP](https://github.com/ARM-software/CMSIS-DAP/blob/main/Firmware/Source/JTAG_DP.c)。10 周期约为 100 ns，作为 [74LVC1T45 的方向切换](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf) 余量。USB 处理依据 [NXP 勘误 USB.4](https://www.nxp.com/docs/en/errata/ES_LPC55S6X.pdf#page=11) 和 [USB.5](https://www.nxp.com/docs/en/errata/ES_LPC55S6X.pdf#page=15)。

SJ1 默认位置下，R16 从 3.3 V 对 VTARGET 提供弱上拉，U6 缓冲后供给电平转换器。P0_31 采到的是 IF_VREF 经 R22、R23 分压后的电压。即使以后启用 ADC，也不能仅凭非零读数判定目标已上电。见 [UM11931 第 5.1 节](https://www.nxp.com/docs/en/user-manual/UM11931.pdf#page=7)。

## CPU1 的 SWD / JTAG 读写原语

`r4` 参考 HPM5300 EVK 和 HPM5301EVKLite 共用的 `boards/common/fgpio/` 中的 SWD DRW、Arm JTAG DRW、Raw JTAG 和 SBA 实现。LPC55S69 使用 Cortex-M33、AHB GPIO 和 CTIMER0，按本板时序重写扫描循环。未移植 HPM 的 RISC-V 汇编、FGPIO 寄存器或高频时钟参数。

- **SWD**　请求头用四位查表生成偶校验，在 DRW 批次内复用。CPU1 在同一 SRAM 收发函数内发请求、换向、判 ACK、移入或移出 32 位数据并处理奇偶位。五次移位异或放在写入换向或读取奇偶位的高电平期间，出错走公共恢复逻辑。普通单笔保留 8 个空闲时钟，连续程序每个成功包使用 1 个，WAIT 仅重试当前包，含首次共最多 8 次。FAULT、坏校验、会话取消或非法 ACK 不重放已接受的写入。打开 ORUN 时保留协议规定的数据阶段。
- **Arm MEM-AP**　所有支持的速率都启用批量读写。合并 SELECT / CSW、TAR / DRW、BD1 / BD0 和 RDBUFF / CTRL/STAT 操作。窗口内 1 至 16 字的短事务先暂存读值，检查粘滞错误后再交给主机。长读和 RTT 在每个 1 KiB 窗口内先发一笔 AP 读，从第二笔开始取前一个字，最后用 RDBUFF 收尾。长写连续发 DRW，最后排空并检查状态。兼容的同类请求可以复用 AP 配置，前一笔 USB IN 在途时可以再准备一笔应答。
- **JTAG**　Raw JTAG 直接拆 TDI/TMS 并把 TDO 打进应答字节。固定 TMS 的 Sequence 直接读原始 TDI，先校验整帧，再按记录选择采样，省去展开和重新拆包。Arm JTAG-DP 有 9 位 IR 的 DPACC / APACC 快速路径及 35 / 36 位 DRW 批处理。写入只采 ACK，读取跳过首个无关数据，最后一个字由上层排空。其他链形使用通用 TAP 逻辑。JTAG-DP 和 DMI 按各自的 ACK 或状态位判断结果，不附加 SWD 奇偶位。
- **RISC-V JTAG**　41 位 DMI 直接按 2 位操作、32 位数据、7 位地址移位。区分完整响应、数据加状态、仅状态。SBA 连读连写和 RTT 复用批量路径，支持非对齐缓冲区、失败位置和取消代次。固定地址和多区域采样可连续提交地址和读请求，保留最后一笔交给上层排空。

### 同一批 16 个字的离线对比

以 1 MHz 档、无 WAIT、无额外 JTAG idle 为条件，用两版实际 BIN 统计上升沿和对 GPIO0 PIN 寄存器的读访问。SWD 项仅统计连续 DRW，不含 TAR 和最终排空，GPIO 读包含 U4 换向回读。JTAG-DP 采用 35 位 DR。DMI 项是 16 次仅返回状态的扫描。

| 操作 | r3 时钟 | r4 时钟 | r3 GPIO 读 | r4 GPIO 读 |
|---|---:|---:|---:|---:|
| SWD 写 | 864 | 752 | 897 | 81 |
| SWD 读 | 864 | 752 | 897 | 609 |
| JTAG-DP 写 | 640 | 640 | 640 | 48 |
| JTAG-DP 读 | 640 | 640 | 640 | 528 |
| DMI 仅状态 | 736 | 736 | 736 | 32 |

这些数字仅说明线上时钟数和输入寄存器访问次数。实际吞吐量、空闲时钟缩短后的目标兼容性、总线竞争和换向裕量仍需实测。USB 专用 SRAM 与普通 SRAM 之间仍需复制，跨包请求仍需重组。

## GPIO 时序分析

### CPU1 的 AHB GPIO

r4 的 CPU1 和 AHB 都在 100 MHz 下运行，一拍为 10 ns。GPIO0 的 `MPIN[0]` 写地址为 `0x4008E180`，`PIN[0]` 读地址为 `0x4008E100`。它们都在 AHB 端口 8。CTIMER0 的 `TC` 在 `0x40008008`，每次读取经过 AHB 到 APB 的 0 号桥。[NXP 存储器映射表 6 至 8](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=51) 和 [GPIO 功能说明](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=58) 支持整端口单指令写入，未给出 CPU1 读写 GPIO 的固定周期数。

零等待时，一笔独立 AHB 读或写有一拍地址和一拍数据，共 20 ns。流水连续传输时，相邻数据阶段理想间隔为 10 ns。这是总线协议的下限。CPU 发出指令到引脚变化、外部变化到 `PIN` 可见、`LDR` 到结果可用，均须另外测量。[Arm AHB 时序](https://documentation-service.arm.com/static/6141bf0d674a052ae36ca811#page=29) 和 [Arm 对 AHB、APB 的说明](https://community.arm.com/forums/f/architectures-and-processors-forum/47542/how-is-ahb-faster-than-apb-the-transfer-will-be-a-normal-single-transfer)。

用离线模型跑 r4 BIN，仅在模拟 RAM 中把 `half_period` 设为 1，让每次等待在第一次轮询时退出。在 32 位数据字段内部，从一次拉低时钟的 `STR` 数到下一次同类 `STR` 之前。下表不含字段切换、换向和 ACK，JTAG-DP 读只统计实际采集返回数据的扫描。指令数不能直接当作周期数。

| 数据位 | r4 首条指令地址 | 指令数 | MPIN 写 | PIN 读 | CTIMER0 读 |
|---|---|---:|---:|---:|---:|
| SWD 写 | `0x20000984` | 21 | 2 | 0 | 4 |
| SWD 读 | `0x2000083C` | 22 | 2 | 1 | 4 |
| JTAG-DP 写 | `0x2000027E` | 27 | 2 | 0 | 4 |
| JTAG-DP 读 | `0x2000027E` | 31 | 2 | 1 | 4 |

实际 1 MHz 档每半周期至少等待 50 个计数。每次额外轮询增加一组 `LDR / SUBS / CMP / BHI`。若要提高频率，优先比较逐边沿计时与定长移位循环，保留取消和换向保护。另可评估把热循环从 `0x20000000` 区域移到 SRAMX。前者取指与 GPIO 访问共用 S-AHB，后者位于 C-AHB。须先验证 CPU1 的访问配置和启动复制。[Arm Cortex-M33 TRM §A1.5](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/MCX/4253/1/arm_cortex_m33_trm_100230_0100_03_en.pdf) 和 [NXP 存储器映射](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=50)。

### 从 MCU 引脚到 J6

r4 的 P0_0 至 P0_3 均为 `SLEW=0`。标准输出脚上升时间为 1.2 至 11 ns，下降时间为 3.9 至 9 ns。若设为 `SLEW=1`，两者均为 2 至 4 ns。这里量的是 10% 至 90% 之间的边沿时间，改变 SLEW 不会减少总线访问次数。[NXP 数据手册表 27](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=86)。

按 [PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4)，假设两侧均为 3.3 V ± 0.3 V、温度为 −40 至 85 °C，采用 Nexperia 表 12 的测试负载。时钟下降沿通过 [U3](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=11) 最多 5.0 ns，数据经 [U4 或 U5](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=11) 返回最多 5.6 ns。仅这两段转换就应预留 10.6 ns。还需计入目标输出延迟、走线和线缆、输入同步及采样裕量。其他 VTref 必须重新查表。

后续上板时应分开测三项。首先在 CPU1 上展开多组等长的连续写、连续读和依赖前一次读值的读，计时器只放在组外，比较不同组长的增量并扣除控制指令开销。其次在断开目标、有合适 VTref 的条件下用示波器同时测 P0_0 和 J6-4，区分连续输出间隔与 U3 传播延迟。最后可把 J6-4 回接 J6-6，保持 P0_3 为输入，逐拍改变采样点，找出稳定读回的最早时刻。回环包含两个转换器，只代表整条链路。分别记录 CPU0 空闲和 USB 满载时的结果。

## 实验版 · EZH-B 直连 GPIO

[NXP AN12868 §7.4.3](https://www.nxp.com/docs/en/application-note/AN12868.pdf#page=6) 在 LPC55S69 上把 P0_0 至 P0_7 设为 FUNC15，EZH 一拍读入这 8 位。[AN14650 §4.1.7](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=13) 和 [§4.2.6](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=19) 说明该引擎直接访问 GPI、GPO 和 GPD，`E_MODIFY_GPO_BYTE` 可在一拍内按立即数掩码修改低 8 位输出。若引擎运行在 100 MHz，一拍为 10 ns。读和写是独立操作，数据处理和完整时钟还需额外指令。

默认构建保持 GPIO。开启 `PROBEX_PA6_EZH` 后，CPU0 在 J5 未禁用调试时开启 EZH-B 并复制程序到 SRAMX 的 `0x04000000`。本版所用的 SDK Flash 链接脚本不分配 SRAMX。CPU1 启动每个会话前逐字节检查副本，配置引擎后先检查硬件循环执行 32 次及 GPO 和 GPD 回读，确认时钟输出为低且其他三脚为输入，再将 P0_0 到 P0_3 切到 FUNC15 并回读。每一版都是完整镜像，不需要单独烧录 EZH 程序。

- **任务边界**　CPU1 保留协议、重试、AP 流水和 U4 方向控制。每次最多提交 8 个 DR 帧，共 40 个字段。Raw JTAG 和 JTAG Sequence 每批最多 40 个字段，分别容纳 640 和 1280 个时钟。单字段最多 32 个时钟，原始 TDI/TMS 双位编码最多 16 个。EZH 直接接收位流，无需预展开每个边沿。每个半周期重新装入计数值，低相末尾按需读取 GPI，上升沿后打包返回位。CPU1 等待完成期间仍可响应邮箱中断。
- **SWD**　CPU1 准备请求并负责 U4 换向。在同一 DRW 窗口内，读成功的 idle 段或写成功的数据与校验段可接下一请求头。读操作由 EZH 检查 ACK，只有 OK 才在本次提交中继续移入数据。写操作由 CPU1 检查 ACK、切换 U4 后再提交数据。EZH 对写入字执行五次移位异或并发送校验位。成功读的 32 位数据、校验和换向在一次提交中完成，EZH 用输入状态下的 GPO 锁存值与采样异或，向 CPU1 返回校验是否不符。异常 ACK 使用公共恢复逻辑。字段结束保持时钟高，CPU1 确认 P0_2 处于输入方向后才切换 P0_28，保留 100 ns 和方向回读。
- **JTAG**　IR 和常用的 35/36/41 位 DR 含 TAP 进入和退出，最多 30 个额外 idle 可一起提交，更长的 idle 另行分块。仅状态扫描跳过无用的 GPI 采样。P0_3 始终为输入。P0_5 LED 和其他引脚维持原复用。
- **停机**　GPIO MASK 对直连输出无效。CPU1 收到紧急停机请求后先把时钟切回带下拉的 GPIO 输入，再断开数据引脚复用、停止引擎、释放 U4 和 nRESET。命令超时预算为 100 µs 加两倍请求线时长。遇到超时、取消或启动失败时返回错误，不自动重试已发出的扫描，也不在同一事务切回 GPIO。
- **验证边界**　独立离线解释器执行 BIN 中复制到 SRAMX 的指令。核对了引脚方向、上升沿、TAP、数据、奇偶校验、超时和复位。模拟器按事件推进，不能验证硅片的 EZH 指令语义、访问权限、计数器节拍、停机延时或实际提速。首轮上板应先验证 GPIO 版，再在同样的目标与线缆条件下测 EZH 版。

### 同一批 16 个字的访问统计

沿用上面的 r4 测试条件。两版线上时钟数相同。EZH 版的 SWD CPU 读来自 U4 方向回读，EZH 采样包含 ACK 所在的换向时钟。下表仅统计 PIN 与 GPI，不含共享 SRAM 和计时器访问。

| 操作 | 时钟数 | GPIO 版 CPU 读 PIN | EZH 版 CPU 读 PIN | EZH 读 GPI |
|---|---:|---:|---:|---:|
| SWD 写 | 752 | 81 | 33 | 80 |
| SWD 读 | 752 | 609 | 33 | 592 |
| JTAG-DP 写 | 640 | 48 | 0 | 48 |
| JTAG-DP 读 | 640 | 528 | 0 | 528 |
| DMI 仅状态 | 736 | 32 | 0 | 32 |

微程序源为 `boards/mcu_link_pa6/ezh_program.S`，由 Arm GNU 工具链生成指令字。r11 的 155 个指令字共 620 字节，按 [bunny_build 指令编码](https://github.com/wavenumber-eng/bunny_build/blob/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6/include/bunny_build__instr.h) 和 [分支编码](https://github.com/wavenumber-eng/bunny_build/blob/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6/src/bunny_build__instr.c) 另行比对过。`tests/pa6_ezh_reference.c` 还通过独立的两遍汇编验证了分支地址，复现步骤见 [r10 核查记录](PA6-audit-r10.zh-CN.md)。构建固件无需外部 EZH 汇编器。

## 调试原语与采样

各版均由 CPU1 执行调试逻辑。GPIO 版逐帧检查 ACK。EZH 版把多个帧放在同一条命令内，只有在本帧 Update-DR 和 idle 完成且状态正确时才进入下一帧。不会为了降低提交数而跨过换向、状态轮询或采样时间戳。

| 路径 | 批处理范围与停止条件 |
|---|---|
| Arm MEM-AP | SWD 读将换向、ACK、数据和奇偶校验合并。35 / 36 位 JTAG-DP 每批至多 8 帧。仅整个 DRW 流的第一帧丢弃 TAR 返回值。保留 1 KiB 边界与末尾排空。开放 Arm 核心寄存器批量读和 JTAG 核心等待能力 |
| RISC-V SBA | 41 位 DMI 每批至多 8 帧。仅写时跳过数据段采样。返回首个失败位置和状态。独立取消代次需要逐帧检查，额外 idle 超过 30 也按单帧执行。中断或超时时仅能确认此前完整提交的进度，禁止据此重放本批写入 |
| Program Buffer | 对 7 位地址、无额外 BYPASS 的 DTM，DATA0 每字触发，DATA3 每 4 字触发。每组追加一次 ABSTRACTCS 读和 NOP。BUSY 只追加状态查询，对应的组通过检查后再发布。保留 idle 下限、退避、轮询上限和 CMDERR。其他链形或非标准寄存器配置沿用公共路径 |
| DMI 和寄存器 | 支持 1 至 4 个请求加一次排空。寄存器读先核实 ABSTRACTCS，再访问 DATA0。标量请求已发出后，若排空遇到 DMI BUSY，则复位 DMI 状态并用 NOP 收尾。多请求中途失败时不会自动重试整组 |
| 固定地址采样 | 8 / 16 / 32 位按读取完成时间打戳。第一笔写 SBADDRESS0 触发，随后把读取和下一次触发合并。末尾由 SBCS 查询收回剩余数据，无额外目标读取 |
| 区域采样 | 同宽 8 / 16 / 32 位以每组开始时间打戳，每次至多 4 对地址与读取。连续 32 位区间在 `(每组字数 − 1) × 组数 > 10` 且地址不回绕时尝试自增。先确认配置生效，关闭自动读取后才取尾字。混合宽度及 64 位访问保留原路径 |

周期由 CPU1 使用 CTIMER0 扩展为 64 位计数，下一截止时间从本组实际开始时间算起。落后时设置 LATE，保持跨 USB 帧调度，等待中检查断连和看门狗。主机未指定每帧组数且周期不超过 250 µs 时，先返回一组，后续依据标称时钟和每组访问次数估算约 1 ms 的批量，上限 8 组。USB 请求可在两组之间提前结束当前帧。该估算不保证采样频率，目标等待、线速及配置开销均会影响实际间隔。

### r5 与 r6 的离线扫描计数

用同一事件模型执行两版 EZH 镜像，1 MHz 档，连续 16 个 32 位字，无 WAIT / BUSY。扫描提交数只计 SCAN 和 PARK，方向切换命令另计。DRW 和 SBA 行只含板级循环，Program Buffer 行含 DTM 轮询和排空。提交数反映 CPU1 与 EZH 的交接次数，线时钟数反映协议开销。两者都不能直接换算为端到端速度。

| 操作 | 额外 idle | r5 提交 | r6 提交 | r5 线时钟 | r6 线时钟 |
|---|---:|---:|---:|---:|---:|
| SWD DRW 读 | 1 | 64 | 48 | 752 | 752 |
| JTAG-DP 35 位 DRW 读 | 0 | 16 | 2 | 640 | 640 |
| SBA SBDATA0 写 | 2 | 16 | 2 | 768 | 768 |
| Program Buffer DATA0 写 | 15 | 49 | 16 | 2989 | 2928 |
| Program Buffer DATA3 写 | 15 | 25 | 4 | 1525 | 1464 |

区域采样另测 32 位地址空间下连续 8 字、2 组、零额外 idle 的定时请求。包含初始配置和最后检查，共 36 个 DMI 帧。逐字发地址时为 43 帧。固定地址采样、提前让出、计时器回绕、忙等待、状态错误、批次中断和不对齐缓冲区由 `tests/mcu_link_pa6_test.py` 覆盖。

## r7 的 ADIv6 / APv2 连续读写

三版都由 CPU1 处理 APv2。旧主机向 Arm 隧道 `0x0A` 发送空请求时仍收到 v1 响应，原有 20 字节 SWD 读请求继续可用。新主机可发送单字节 `0x02`，读取 12 字节响应中偏移 2 的小端 `block_flags:u16`。J5 未禁用调试时返回 `0x001f`，位 0 至 4 依次表示 SWD 读、SWD 写、JTAG 读、JTAG 写和目标地址高字。J5 禁用调试时返回零。

`MEM_READ (0x03)` 和 `MEM_WRITE (0x04)` 的 12 字节头为小端 `clock_hz:u32, address:u32, words:u16, ap:u8, flags:u8`。APv2 设 `ap=0`。使用 `flags=1` 时追加 `base:u64`，指向 4 KiB 对齐的 AP 组件。使用 `flags=3` 时再追加 `address_hi:u32`，与 `address` 组成目标字节地址。跨 4 GiB 时即使起始高位为零也要用这个格式。按 32 位字读写，地址须四字节对齐。写数据紧跟在完整请求头后，写成功无响应数据，读成功返回指定数量的字。

- **地址管理**　检查 DPv3、DPIDR1.ASIZE、MEM-AP 类型、CFG 和 CSW。目标范围超出 32 位时，先确认 CFG.LA。支持长地址的 AP 在第一次传输及高字变化时写入并回读 TAR 高字。每个 1 KiB 窗口分别设置 TAR 低字，收回最后一笔并检查 CTRL/STAT。退出时按需清零并核对高字，恢复改动过的 CSW。总线故障、取消或断连时不能保证目标寄存器已恢复。
- **寄存器访问**　同一个 `0x0B` 请求内相邻的 `kind 8` 操作复用 AP 选择。换低位寄存器组只改 SELECT，换高位时更新 SELECT1。写后、出错、其他操作或下一请求都会使缓存失效。测试中连续读取同一 AP 的 IDR、CFG、CSW，SWD 共 20 帧，单 TAP JTAG 共 28 次 DR 扫描。若逐项独立选择相同的 48 位 AP，按相同流程计算分别需要 33 帧和 54 次 DR 扫描。这些计数不代表实测吞吐率。
- **传输和异常**　SWD 使用连续 DRW，开启 ORUNDETECT 时改用逐字检查。JTAG 要求附接到协议 v1 的 JTAG-DP 并保持相同时钟。35 / 36 位 DR 每批最多 8 帧，复杂链逐帧执行。EZH 在每个帧间检查所选协议的成功码，v0 为 2，v1 为 4。WAIT 仅重发未接收的请求，FAULT 或复位停止后续传输。错误响应不返回部分读数据。失败前的写入可能已生效，不能自动重放整块。

`tests/pa6_apv2.py` 通过全速和高速 USB 模型核对请求、回复、方向、每个线上位及 JTAG 提交次数。测试包含 1 至 3 个 TAP、三档时钟设置（EZH Fast 增加 2、4 MHz）、跨 1 KiB 和 4 GiB、TAR 高字回读不符、WAIT、FAULT、粘滞错误及写入中途的 USB 复位。8,180 字节载荷下，已覆盖读 2,042 字、20 字节头写 2,040 字、24 字节头写 2,039 字。仍需在真实 ADIv6 目标上确认。

## r10 的 WCH SDI 和 RVSWD

各镜像共用 `boards/mcu_link_pa6/wch.c`。CPU1 在 SRAM 中用 GPIO 和 CTIMER0 实现收发。U4 的方向脚 P0_28 保持 GPIO 复用，其 FUNC15 到 EZH 的具体映射尚未证实。WCH 会话开始前会停止 EZH 并恢复 GPIO 复用。CPU0 继续处理 USB 与串口。J5 禁用调试时两种链路都不公布，也不能启用。

| 接口 | J6 接线 | 固件档位 |
|---|---|---|
| SDI 单线 | 2 接 SWIO，1 接目标 VTref，3 或 5 共地。只用 SDI 时不接 4 | 参考时钟 100、500 kHz 和 1、2、4、5、8 MHz，8 MHz 为实验档 |
| RVSWD 双线 | 同上，另将 4 接目标 SWCLK | 100、500 kHz 和 1 MHz，仅短帧 |

**SWIO 上拉**　[PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) 上的 R12 为 100 kΩ，接 U4 的 VCCB。它只提供弱上拉。目标须自供电，线缆尽量短。若目标侧没有合适的 SWIO 上拉，须按目标 I/O 电压、允许的拉低电流和实际电容选值。不能把探针的 3.3 V 直接当作其他电压目标的上拉电源。U3 始终向外驱动 J6-4，仅在目标对应引脚可接收时连接。

**SDI**　P0_2 的输出锁存器只写低电平，换向期间切为输入，使用 LPC55S69 的 Repeater 保持上一次电平。每次接管前确认总线已高。使能 [U4](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf) 后至少等 10 个计时器周期，检查 P0_28 才使能 P0_2。U4 是推挽转换器，接管时可能短暂驱动已有的空闲高电平。发送低脉冲结束后释放，由目标侧上拉回高。禁止在目标回复期间主动补高。

令 T 为 SDI 参考周期。接口复位低脉冲约 512T，释放后约 3T 检查回高，等到 36T 再继续。普通帧 41 槽，旁路帧 33 槽。计时器目标为短低 1.125T、长低 7T、读位 5T 采样，另有指令和 GPIO 开销。8 MHz 档使用 2T = 25 个计时器周期计算，复位后的回高检查和读采样分别提前至约 1T 和 4T。若目标持续拉低，约 64T 超时。目标有独立时基，降低参考频率可能错过读零窗口。

**RVSWD**　短帧共 52 位加 1 个收尾时钟，7 位地址和读写标志带偶校验，数据最高位在前并单独校验。会话期间 P0_2 使用保持模式，避免切为输入后被内部上拉提前拉高。一次 GPIO 清零同时释放 U4 并拉低时钟。常规回复在高相约 3/4 处采样，已识别的 V407VET6 窄响应路径保持约 1/8。默认检查尾部状态，只有识别到有效双模式 CPBR 签名后才接受全高状态位。只在初始附接时尝试另一种读换向时刻。部分目标尾部电平与 ACK 无固定对应关系，兼容范围见验证记录。

**主机接口**　沿用 `Control 0x20` 枚举，`0x21` 选择类型 5 或 6，`0x22` 查询，`0x23` 释放。WCH Direct 隧道仅在 SDI 会话中开放。两种接口均接入 RISC-V DMI 和 RV32 调试公共层。固定寄存器批量访问用 `0x40`（SDI）或 `0x3F`（RVSWD）。SDI 旁路读写分别在附接时验证，未通过时用完整帧。RVSWD 逐帧检查，DATA0 / DATA1 有效性由 ABSTRACTCS 确认。BUSY 期间只轮询 ABSTRACTCS，不能重放已发出的数据写入。

**离线验证范围**　[WCH 资料与时序验证记录](WCH-validation.zh-CN.md) 列出了外部实测来源、CH32V003 的 CPBR、目标型号限制和 R12 上拉风险。`tests/pa6_wch.py` 在实际 BIN 上检查 USB、帧、切换、批处理、错误和复位。`tests/pa6_wch_timing.py` 改变 CPU1 外设访问开销，另用固定 800 ns 的目标回复核对采样。在 GPIO、EZH 两版中，所有档位均待实测。

## 默认 GPIO 实现与后续 DMA 方案

CPU1 运行的 `boards/mcu_link_pa6/wire.c` 将 SWD 位循环、JTAG 移位和定长 DR 扫描放进 SRAM。GPIO0 的 MASK 仅放行 P0_0 至 P0_2。一次 MPIN 写同时设置时钟和数据，在时钟低电平末尾从 PIN 采样。SWD 换向时先让 MCU 的数据脚处于输入状态，再切换 U4。USB 复位时屏蔽 MPIN 写入并释放调试线和复位线。

以下是后续设计，当前镜像不启用。可查阅 [NXP GPIO、SCT 和 DMA 说明](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=58) 及 [SDK INPUTMUX 路由](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/drivers/fsl_inputmux_connections.h)。

1. 先做长 JTAG 扫描。把每位预展开为低、高两个 32 位 GPIO0 MPIN 值。SCT0 按半周期用 DMAREQ0 请求 DMA0 写一个字，末尾追加回低电平的写入。时钟仍走 P0_0 的 GPIO 功能。
2. 以另一个 SCT0 事件在每个低电平的稳定区间触发 DMAREQ1，DMA0 的第二个通道读取 GPIO0 PIN 到独立缓冲区。每周期只采样一次。用 `kINPUTMUX_Sct0DmaReq0ToDma0` 和 `kINPUTMUX_Sct0DmaReq1ToDma0` 路由，需验证触发相位、总线仲裁延迟和末位边界。
3. 每 256 位约需 3076 字节暂存（513 个输出字和 256 个采样字）。分块压缩 TDO。短扫描和 SWD 的换向、ACK、WAIT 重试、奇偶校验仍由 CPU1 处理，测出 DMA 启动成本后再定切换阈值。
4. 完成、超时、取消或 USB 复位时先禁止 SCT 请求，停止两个 DMA 通道，确认没有待写事务，再恢复时钟低电平和安全方向。中途失败不能直接重放可能已经执行的写操作。
5. 用逻辑分析仪对比 GPIO 和 DMA 的引脚波形、脉冲数与读回数据。覆盖非整字边界、35/36/41 位 DR、连续分块、SWD 换向和 USB/串口并发压力后再决定是否启用。

## 构建与离线测试

在仓库根目录执行。使用 CMake、Ninja、Git、Arm GNU Toolchain（已测 13.2.Rel1，含 newlib-nano）和 Python 3.10 或以上。以下命令向空目录下载固定版本依赖，已有检出时可直接在 CMake 中指定路径。

```sh
deps="$PWD/firmware/build/pa6-deps"
mkdir -p "$deps"
git clone --depth 1 --branch MCUX_2.16.000 --filter=blob:none --sparse \
    https://github.com/nxp-mcuxpresso/mcux-sdk.git "$deps/mcux-sdk"
git -C "$deps/mcux-sdk" sparse-checkout set devices/LPC55S69 drivers boards/lpcxpresso55s69
git clone https://github.com/ARM-software/CMSIS_6.git "$deps/CMSIS_6"
git -C "$deps/CMSIS_6" checkout --detach 840f74e17d601d0e3836faf2f054accddcd9c855
git clone https://github.com/cherry-embedded/CherryUSB.git "$deps/CherryUSB"
git -C "$deps/CherryUSB" checkout --detach b6076abe8b1ebd38416ceed27b30d9533f870970

cmake -S firmware -B firmware/build/mcu-link-pa6 -G Ninja \
    -DPROBEX_PORT=lpc55s69 \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
    -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
    -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
cmake --build firmware/build/mcu-link-pa6

python3 -m venv "$deps/venv"
"$deps/venv/bin/python" -m pip install unicorn==2.1.4
"$deps/venv/bin/python" firmware/tests/mcu_link_pa6_test.py firmware/build/mcu-link-pa6
"$deps/venv/bin/python" firmware/tests/pa6_swo_test.py firmware/build/mcu-link-pa6
"$deps/venv/bin/python" firmware/tests/pa6_wch_timing.py firmware/build/mcu-link-pa6
"$deps/venv/bin/python" firmware/tests/pa6_gpio_timing.py firmware/build/mcu-link-pa6
PROBEX_CHERRYUSB_DIR="$deps/CherryUSB" bash firmware/scripts/check_portability.sh
```

在同一终端使用单独的构建目录生成实验镜像。保持默认构建目录不变。

```sh
cmake -S firmware -B firmware/build/mcu-link-pa6-ezh -G Ninja \
    -DPROBEX_PORT=lpc55s69 -DPROBEX_PA6_EZH=ON \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
    -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
    -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
cmake --build firmware/build/mcu-link-pa6-ezh
"$deps/venv/bin/python" firmware/tests/mcu_link_pa6_test.py firmware/build/mcu-link-pa6-ezh
"$deps/venv/bin/python" firmware/tests/pa6_wch_timing.py firmware/build/mcu-link-pa6-ezh
```

测试脚本根据 ELF 符号自动启用 `tests/pa6_ezh.py`。各构建目录内文件同名。分发包按构建设置分开。`ezh-fast` 同时开启 `PROBEX_PA6_EZH` 与 `PROBEX_PA6_EZH_FAST`。`ezh50` 需在单独目录开启 `PROBEX_PA6_EZH` 与 `PROBEX_PA6_EZH_50`，见 [r12 复现步骤](EZH-50.zh-CN.md#复现)。详见 [r11 复现步骤](EZH-r11.zh-CN.md)。

要复现各版本的对比，可在 EZH 版 Python 测试命令末尾追加 `firmware/dist/mcu-link-pa6-r5-ezh`。GPIO 版可追加 `firmware/dist/mcu-link-pa6-r3`。旧包解压目录须包含对应的 `probex.elf` 和 BIN。

输出目录为 `firmware/build/mcu-link-pa6/`，包含 `probex-mcu-link-pa6.bin`、`probex-mcu-link-pa6.hex`、`probex.elf` 和 `probex.map`。测试核对 ELF 指令集属性和调试模块对 USB / CDC 的依赖。两个 Unicorn Cortex-M33 实例从 BIN 的实际向量入口执行，共享 SRAM，各有独立的寄存器、栈和 NVIC 地址空间。CPU1 不映射 USB 或 UART。模拟器按事件交替运行两个核，检查启动交接、CPU1 启动超时、故障释放、看门狗喂狗条件、HS / FS 数据收发、发送超时、串口并发、SWD、JTAG、DMI 和扫描途中的断连、重新配置与旧包回收。

常规协议测试跳过主时钟、ROM、外设复位应答、看门狗初始化和 PHY 上电过程。专门的启动测试执行 SDK 的 USB 时钟配置及看门狗初始化代码，模拟 USB PLL 锁定与超时。两类测试均模拟 CTIMER0、邮箱投递和 USB / UART 寄存器行为。测试不访问实物，不能验证芯片实际启动、跨核总线时序、真实看门狗复位、PHY、信号电平、频率或目标兼容性。

## 独立版的刷写与恢复（PROBEX_PA6_UF2=OFF）

**构建和测试不会刷写。** 下面的操作会覆盖探针内置 Flash 中的原固件，开始前准备好原厂恢复包。仅适用于允许普通未签名镜像和 ROM ISP 的板卡。镜像采用 [NXP AN12283 说明的普通启动格式](https://www.nxp.com/docs/en/application-note/AN12283.pdf#page=4)。

1. 断开目标板和探针电源，短接 J3，再把 J1 接到电脑。按 [UM11931 第 3.2 节](https://www.nxp.com/docs/en/user-manual/UM11931.pdf#page=4) 确认进入 ROM ISP。若使用分发包，先在解压目录运行 `sha256sum -c SHA256SUMS`。
2. 用支持 LPC55S69 USB ISP 的编程工具选中这块探针。选择 **BIN，写入地址 0x00000000**。仅擦除镜像覆盖的 Flash 页，写入后回读比对。若工具支持 Intel HEX，可直接使用带地址的 HEX。两个文件任选其一。不要改写 PFR、CMPA 或 CFPA。
3. 断电、拔掉 J3，再接 J1。先确认 USB 枚举和 ProbeX 握手，再连接带电压参考的目标板。首轮建议核对 SWD DPIDR、JTAG IDCODE、目标复位释放和 J7 回环。
4. 需要恢复原厂固件时，断电后重新短接 J3，以 ROM ISP 启动，按上述 NXP 手册运行 LinkServer 安装目录中对应 MCU-Link Base 的手动更新脚本。完成后拔掉 J3 并重新上电。
