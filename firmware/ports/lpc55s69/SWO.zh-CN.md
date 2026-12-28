# MCU-Link Base PA6 的 SWO 接收与并发验证

本版通过 ProbeX Arm 隧道采集异步 NRZ、8N1 原始字节。目标端须另行配置 SWO 引脚、TPIU 和跟踪源。主机负责解析 ITM 数据。固件没有实现 Manchester、CMSIS-DAP SWO 接口或自动波特率探测。

## 接线和时钟

[PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) 中，J6-6 经 U5 到 P0_3。采集期间该脚选择 FUNC1 的 FC3_RXD。SWD 使用 P0_0 和 P0_2，EZH 启停不会重写 P0_3。JTAG TDO 也在 J6-6，采集会话与 JTAG、WCH 互斥。J5 禁用调试时不可启动 SWO。J4 禁用 J7 时仍可采集。

[NXP LPC55S6x 数据手册第 61–62 页](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=61) 给出的异步上限为 10 Mbit/s，过采样为 5 至 16 倍。25 Mbit/s 对应同步模式，J6-6 没有配套的同步位时钟。CPU0 设置 FRO HF 96 MHz 除以 2，FC0 和 FC3 各自分频。FC3 只接收。

| 目标线速 | OSR 寄存器 | BRG 寄存器 | 理想有效载荷 | 空环到满 |
|---|---|---|---|---|
| 8 Mbps | 5 | 0 | 800 kB/s | 40.96 ms |
| 9.6 Mbps | 4 | 0 | 960 kB/s | 34.13 ms |
| 20 Mbps | 无合规组合 | — | 2 MB/s | 仅下游注入测试 |

前两档的标称分频误差为零。9.6 Mbps 只有五倍过采样，接收余量需实测。固件拒绝低于 10 kbaud、高于 9.6 Mbaud 或 SDK 选出的标称误差超过 1% 的请求。1% 是本版预留给两端时钟误差的工程限制。20 Mbps 至少需要 100 MHz 过采样时钟，且超出异步规格。DMA 不能改变 USART 采样条件。

## 主机接口

隧道 3，操作码 `0x11`。请求为小端 `op:u8, arg:u32`。

| op | arg | 操作 |
|---|---|---|
| 0 CAPS | 0 | 查询最高标称波特率和缓冲大小 |
| 1 START | 请求的波特率 | 保存返回的非零会话 ID，核对实际波特率 |
| 2 READ | ID | 最多读取 4096 B，同时受协商的响应长度限制 |
| 3 STATUS | ID | 查询状态和待取字节数 |
| 4 STOP | ID | 停止接收，保留缓冲，继续 READ 取尾部 |
| 5 RELEASE | ID | 丢弃未读数据并归还 P0_3，允许切换 JTAG |

成功响应为 24 B 小端头和 READ 的可选数据。前 4 B 依次为版本 1、op、标志和状态（0 空闲、1 采集、2 停止）。其后 5 个 u32 依次为 ID、标称实际波特率（CAPS 给出上限）、本次读取起点、剩余字节数、环容量。偏移按 32 位回绕。标志位 0 表示缺口，位 1 表示帧错误或噪声，位 2 表示 DMA 异常。错误在本次会话内保持。遇到 DMA 异常应 RELEASE 后重启。USB 会话重置自动释放资源。

CPU0 使用 [SDK 映射](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/drivers/fsl_inputmux_connections.h#L424) 中的 DMA0 通道 8。CPU0 仅在初始化时复位 DMA0，FC0 和 FC3 共用描述符表和中断，各自只清理本通道。64 个 512 B 描述符循环接收，A/B 交替标记完成。两个标记同时积压时停止通道并报告错误，避免猜测丢失的块数。读取前后各检查一次生产位置，处理短包、跨环和复制期间的覆盖。CPU1 只转交 SWO 控制和读取请求，CPU0 直接写入协议回复缓冲。J7 的 FC0 与 SWO 使用独立队列。

连续采集需要主机穿插 READ。每次完整读 4096 B 时，8 Mbps 平均至少要每 5.12 ms 读一次，9.6 Mbps 每 4.27 ms 一次。较长的 SWD 请求可分成 1 KiB 段，再连续读取多次直至追上。避免单次阻塞超过剩余缓冲能覆盖的时间。32 KiB 只能吸收短暂停顿。9.6 Mbps 满载且主机连续 35 ms 不读取时，空环也会溢出。

## 离线结果

运行 `python3 firmware/tests/pa6_swo_test.py <构建目录>`，依赖 Unicorn 2.1.4 和 Arm GNU 工具链，构建方式见 [PA6 README](README.md)。测试从实际 BIN 启动两个 M33，执行 USB、双核交接、FC3 初始化、DMA 完成中断和 EZH 指令模型。用模型提供 DMA 请求和已解码字节，沿固件描述符地址写入。检查每个 SWD 时钟、APv2 数据、SWO 字节和双向 CDC 数据。另测错误波特率、通道冲突、环覆盖、32 位偏移回绕、帧错误、DMA 异常、USB 复位、J4/J5。

下表是 APv2 每次读 1024 B 的模型吞吐，单位为十进制 kB/s。基线关闭两路串口流量。并发列使用 J7 的 3 Mbps 8N1 全双工，加上相应的 SWO 数据和穿插 READ 的开销。每组 1、4 MHz 档各跑 2 次，50 MHz 档跑 6 次。50 MHz 是 1B 芯片上的实验性突发档，未验证连续 50 MHz。

| EZH SWD 请求档 | 单独读内存 | SWO 8 Mbps + VCOM | SWO 9.6 Mbps + VCOM |
|---|---:|---:|---:|
| 1 MHz | 52.7 | 49.5 | 48.9 |
| 4 MHz | 110.8 | 104.1 | 102.4 |
| 50 MHz 实验 | 151.0 | 144.3 | 143.4 |

50 MHz 档在 9.6 Mbps 下核对了 41134 B SWO 和每方向 12854 B VCOM，样本内未发现丢字节。另以 2 MB/s 绕过 USART 向 DMA 模型注入 45292 B，3 次 APv2 读的平均吞吐为 135.7 kB/s。这只检查 20 Mbps 8N1 对应的后端负载，固件仍拒绝 20 Mbps START。

时间模型按 M33 每条指令平均 1.5 周期、EZH 与 CPU1 重叠执行、CPU1 等待的 CPU0 服务另计。CDC 按 128 B 批次送入，理想主机及时收取 HS 数据。模型在事件边界注入字节，无法模拟实际中断延迟、FIFO 电气采样、AHB 争用、USB 主机调度、目标等待或长时间持续负载。以上是离线估算。1.8 V 和 3.3 V 下的 U5、线缆、时钟漂移和实物丢码率均未验证。

## MCXN947 三路并发实测

本节记录 PA6 GPIO 固件（应用 CRC32 `a078e1d7`）在 MCX-N9xx-BRK 上的结果。
前面的模型数据使用不同的负载。详见[逐轮记录](swo-dma.csv)。

CPU0 管理 DMA0。FC0 TX 用通道 5 的两块 512 B 缓冲交替发送，满时对 USB OUT 施加反压。
FC0 RX 用通道 4 的四块 512 B 循环接收，空闲短包通过轮询提交。FC3 RX 使用通道 8 的 32 KiB 环。
CPU1 的 C/S 总线优先级均设为 3，以减少 DMA 争用对 GPIO 采样的影响。

J6-6 接 P0_2，J7 TX/RX 短接，VCOM 为 3 Mbps 8N1。MCXN947 核 0 使用 48 MHz FIRC，
在 RAM 中运行 32 B 发送程序，ITM 端口 0 连续发送递增的 32 位数。核对每个 5 B 包的头、
序号、偏移和错误标志。主机通过原生 Session 交替排空 SWO 和读取 SRAMX，按实际返回长度
比对图样并累计字节。每组采集 15 秒，VCOM 窗口覆盖采集前后。吞吐单位为十进制 MB/s。

| SWD 请求 | SWO 8 Mbps | SWO 9.6 Mbps |
|---|---:|---:|
| 20 MHz（实际档 18.75 MHz） | 1.201 | 1.183 |
| 25 MHz | 1.522 | 1.494 |
| 30 MHz（超规格测试） | 1.753 | 1.722 |

另以 25 MHz 和 9.6 Mbps 加测 45 秒，SWD 1.494 MB/s，SWO 收到 43,200,000 B，
VCOM 每方向 13,650,432 B。七轮合计 SWD 200,448,380 B、SWO 122,400,000 B、
VCOM 每方向 41,552,896 B，三路校验均通过，无新增 UART 帧错误或 DMA 错误。
J7 在 115200 和 3 Mbps 下各通过 80 次变长回环（1 至 1025 B）。

早期调试时 25 MHz 配 9.6 Mbps 出现过 ACK 0x07 和 VCOM 帧错误，原因未定位。
上述复测未再出现。早期按固定长度统计的结果已排除。20 MHz 配 9.6 Mbps 时
单次读取最多 7108 B，其他组合最多 8168 B。JTAG 与 SWO 共用 J6-6，本次未测 JTAG 吞吐。
