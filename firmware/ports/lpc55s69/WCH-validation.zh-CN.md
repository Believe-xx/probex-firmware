# MCU-Link Base PA6 的 WCH 接口验证记录

## r9 的结论

**可供上板验证，尚未在 PA6 上测量。** GPIO 和 EZH 两个镜像都由 CPU1 在 SRAM 中用 GPIO 操作 WCH 接口。新增的 8 MHz 是 SDI 脉宽参考，表示 T = 125 ns。每位包含低脉冲、释放、等待回高和换向，不能由这个数直接推算吞吐量。

| 核对项 | 证据和处理 | 还缺什么 |
|---|---|---|
| CH32V003 单线初始化 | 厂商示例和独立抓线均得到 `0x00010403`。r9 接纳该确切签名 | PA6 复位时长、读回稳定性和实际波形 |
| SDI 读零 | 8 MHz 参考档在模拟目标固定拉低 800 ns 时读对 CPBR 和 DMSTATUS | 实际芯片、供电、线长引起的变化 |
| RVSWD 短帧 | 抓线支持 53 个时钟、MSB 优先、头和数据各有偶校验 | 各型号的换向、尾位含义和采样窗口 |
| SDI 切到 RVSWD | 抓线支持两次连续配置写。离线覆盖 X315、V407VET6 两种采样路径 | 具体目标从上电到切换、重连的完整实测 |

## 一手资料与适用范围

1. 沁恒的 CH32V003 示例先向 `0x7E`、`0x7D` 各写 `0x5AA50400`，再读 `0x7C`，要求 `0x00010403`。示例给出 2X 下约 232 / 739 ns 的短、长低脉冲，支持普通 41 槽及连续 33 槽。示例使用另一颗 MCU，并在复位期间拉低 20 ms。r9 沿用 ProbeX 的 512T，8 MHz 档约 64 µs，尚未确认 PA6 上的最短有效复位时间。[厂商初始化](https://github.com/openwch/ch32v003/blob/4e1b7437ada5d3ae8831a6f4b811a6320e4e23c7/CH32V003_1Line_Base_on_CH32F103/CH32V003_1Line_SDIO_Program_Base_on_CH32F103/CH32V003_1Line/CH32V003_1Line/CH32V003_1Line/components/singleline.c#L403-L451) · [2X 时序](https://github.com/openwch/ch32v003/blob/4e1b7437ada5d3ae8831a6f4b811a6320e4e23c7/CH32V003_1Line_Base_on_CH32F103/CH32V003_1Line_SDIO_Program_Base_on_CH32F103/CH32V003_1Line/CH32V003_1Line/CH32V003_1Line/components/singleline.c#L18-L27) · [普通帧和连续帧](https://github.com/openwch/ch32v003/blob/4e1b7437ada5d3ae8831a6f4b811a6320e4e23c7/CH32V003_1Line_Base_on_CH32F103/CH32V003_1Line_SDIO_Program_Base_on_CH32F103/CH32V003_1Line/CH32V003_1Line/CH32V003_1Line/components/singleline.c#L204-L323)
2. 独立的 WCH-LinkE 对 V003 的记录也给出 `0x00010403`，测得短、长低脉冲约 240–260 / 860 ns，位间高约 380 ns。另一实现 PicoRVD 记录了目标读零约持续 800 ns。r9 用这些数据检查采样位置。公开实现的可用工作点不能代表器件的全部容许范围。[抓线初始化](https://github.com/ch32-riscv-ug/wch-protocols/blob/35e04ecce6472d45ad6094c2d03c9a28f25ced80/protocols/link-to-target.ja.md?plain=1#L261-L268) · [脉宽记录](https://github.com/ch32-riscv-ug/wch-protocols/blob/35e04ecce6472d45ad6094c2d03c9a28f25ced80/protocols/link-to-target.ja.md?plain=1#L320) · [PicoRVD 读槽](https://github.com/aappleby/picorvd/blob/4310ade17a3930dc43ce5cc59b38acc85db11e19/src/singlewire_read.pio#L21-L25)
3. 在 X035 的 8,846 帧及 L103 的 23,447 帧记录中，短帧为 52 位加 1 拍。目标可能在上升沿之后 0.3 µs 内改变数据。r9 常规采样延后至高相约 3/4，1 MHz 档的等待量为 380 ns，另有 GPIO 和指令开销。保留原 V407VET6 窄响应路径。尾部两位在这些抓线中有变化，不能一概用作 ACK。ProbeX 继续默认按 `01` 成功、`11` 忙处理，仅在双模式 CPBR 版本、保留位和偶校验均通过时准许全高尾位。这样可能拒绝部分目标。写返回成功也不能代替读回验证。[短帧实测](https://github.com/ch32-riscv-ug/wch-protocols/blob/35e04ecce6472d45ad6094c2d03c9a28f25ced80/protocols/link-to-target.ja.md?plain=1#L64-L81)
4. X315MCU6 的抓线支持 `0x7E ← 0x5AA50401` 后紧接 `0x7D ← 0x5AA58403`。固件在第一笔之前读取芯片 ID。公开 V407WEU6 的 `0x46710011` 与本项目 V407VET6 的 `0x4670001x` 不能混用。未据此扩展 WEU6 的窄响应、SRAM 映射或主机型号表。M030 的 CPBR 也不同。未验证这些型号和 V103 长帧。[切换实测](https://github.com/ch32-riscv-ug/wch-protocols/blob/35e04ecce6472d45ad6094c2d03c9a28f25ced80/protocols/link-to-target.ja.md?plain=1#L275-L287)

## 同一组条件下的二进制对照

在 5 MHz 参考档，向 r8 和 r9 的 `wch_sdi_acquire` 注入同一 CPBR，旁路探测返回全高。GPIO 和 EZH 两版的 r8 均在复位加三帧后返回错误 8。r9 均返回 0，完成额外 33 槽旁路探测后回退普通帧。公共 WCH 层仅新增确切的 `0x00010403` 单线签名，保留原有识别。双模式签名加严了保留位检查，防止截断后上拉产生的 `0x1153FFFF` 触发宽松的尾位判断。

用 `firmware/tests/pa6_wch_timing.py` 运行实际 CPU1 代码。每条执行的指令按一拍计，GPIO 和 CTIMER 每次访问分别加 0–8 拍，5 和 8 MHz 各覆盖 81 种固定组合。其余档位各抽查 8 种。每拍 10 ns。短、长低脉冲从 P0_2 的 DIRSET 计到 U4 的方向释放。高间隔计至下一次 DIRSET。采样延迟计自 DIRSET。表中采用瞬时回高。

| 镜像和参考档 | 短低脉冲 | 长低脉冲 | 位间高电平 | 读采样延迟 |
|---|---:|---:|---:|---:|
| r8，5 MHz | 340–660 ns | 1540–1820 ns | 8.20–16.95T | 1090–1330 ns |
| r9，5 MHz | 270–450 ns | 1450–1630 ns | 5.10–12.95T | 1030–1130 ns |
| r9，8 MHz | 190–330 ns | 930–1090 ns | 6.72–15.28T | 530–640 ns |

8 MHz 档也测试了回高延迟 40 ns，固定零响应 800 ns，读回值为 `0x00010403` 和 `0x004C0C82`。其余档位用 7T 模拟零响应，只验证时序随配置改变。5 MHz 的读点晚于 800 ns，不能把该档的模拟通过外推到 V003。

时序断言使用仓库 `firmware/docs/ProbeX-Protocol.zh-CN.md` 附录 B.4 的窗口。未能独立取得其中引用的 T/BDT 004—2024 原文。测试按目标周期 Ts 等于参考 T 检查位间高电平小于 16T，8 MHz 最差组合只余 90 ns。真实 Ts 独立于探针。Unicorn 不模拟 M33 流水线、总线竞争、逐次变化的等待、模拟门限、同步器或线缆。结果不能当作上板频率保证。

## PA6 换向与电气风险

- J6-2 经 R11（10 Ω）接 U4 的 B 侧，R12（100 kΩ）上拉到 VCCB。P0_2 接 A 侧，P0_28 控制 DIR。P0_2 在换向时使用 Repeater 保持上一次引脚电平，降低固定下拉让低脉冲提前开始的风险。退出时恢复上拉。软件每次接管前检查空闲高，读回 DIR 后才让 P0_2 输出低。在该模型中，DIR 使能至 DIRSET 相隔 220–580 ns。U4 会在接管时驱动原有的空闲高电平。必须实测 J6-2 的下降沿究竟落在哪里。接收时没有主动高脉冲辅助。[PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) · [NXP 对 LPC55S69 Repeater 的说明](https://community.nxp.com/t5/LPC-Microcontrollers/LPC55S69-Power-down-mode-GPIO-lines/m-p/997476) · [SDK IOCON 定义](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/drivers/lpc_iocon/fsl_iocon.h)
- 两侧电源均为 3.3 V 时，74LVC1T45 的高输入门限下限为 2.0 V，低输入门限上限为 0.8 V。表 13 的 DIR 到 B 低转高阻最大 7.9 ns，DIR 到 A 使能低电平最大计算值 15 ns。软件的 100 ns 方向等待涵盖器件标称测试条件下的这些延迟。表 6 对输入转换速率另有 10 ns/V 上限，必须检查边沿斜率。[Nexperia 数据表第 5–6 页](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=5) · [表 13](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=13)
- 仅作量级估算，若从 0 V 释放、VCCB 为 3.3 V、总电容 20 pF，忽略漏电，达到 2.0 V 的时间为 `−RC ln(1−2/3.3)`。只有 R12 时约 1.86 µs。即使并联 4.7 kΩ 后约为 84 ns，仍需核对输入斜率、目标允许的拉低电流和实际负载。该算例不能直接用于选择电阻。8 MHz 的复位后回高检查约在 1T 加软件开销处，能筛掉部分慢边沿，无法替代示波器。

## 下一步实测判据

本轮没有连接、复位或刷写板卡。后续获准实测时，先核对目标供电、VTref 和共地。先观察 P0_28、P0_2、J6-2，双线再加 J6-4。记录真实短低、长低、回高斜率、最大位间空闲和换向重叠。对 V003 重复读取 CPBR、DMSTATUS，对 X315 和 V407VET6 分别核对芯片 ID、切换次序、数据校验和尾位。先确认目标在读零时能一直拉低到采样点，再验证 RAM 读写及回读。在线路、型号和恢复流程都确认前，不把本报告作为目标 Flash 写入的验证依据。
