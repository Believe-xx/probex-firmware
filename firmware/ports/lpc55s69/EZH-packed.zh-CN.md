# PA6 上的 EZH 压缩位流与 DMA 双缓冲实验

**采用结论**　按 J6 上 SWD 完整事务和 JTAG 全双工都要稳定、连续 50 MHz 的要求，目前不应选用 EZH。理想指令模型可以连续移出并读回一个最大 Raw JTAG 请求，也能在 SWD 读的 OK 应答后无停顿地读数据。换向、总线争用、时钟写回相位和实物回传时间尚未闭合。

这是离线研究，代码只放在 `firmware/tests`。没有连接、复位或刷写板子，没有修改默认 GPIO、r13 镜像、时钟能力或引脚复用。以下数字不代表可刷写固件的实测速率。

后续的 [P0_28、SWD 换向与 TDO 采样实验](EZH-phase.zh-CN.md) 增加了从请求到空闲的 SWD 内核以及 JTAG 延后采样。本文的 SWD 接收段只验证指令顺序，旧模型按低电平指令估计回传延迟。物理时序请用新模型，按目标端 SWCLK 上升沿计算 SWD 回传。

## 测了什么

约定 LPC55S69 1B 和 EZH 同频 150 MHz，每拍约 6.67 ns。每个时钟有 3 个指令位置。100 MHz 下执行同一程序只有约 33.33 MHz。参见 [NXP AN12868 §7.4](https://www.nxp.com/docs/en/application-note/AN12868.pdf#page=5)、[LPC55S6x 数据手册](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=75) 和 [AN14650 的指令表](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=31)。

| 原型 | 数据来源 | 理想模型的结果 |
|---|---|---|
| JTAG 纯输出 | 每字 16 对 TDI/TMS，直接读取 Raw 两位格式 | 32,708 个时钟，255 次交接 |
| JTAG 全双工 | 每字节 3 对，每组放在 8 字节槽内 | 32,708 个时钟，681 次交接，逐位核对 TDI/TMS/TDO |
| JTAG 全双工整包预装 | 同样的槽格式，线性地址 | 32,708 个时钟，零交接，CPU1 打包和解包经 Thumb 指令模型验证 |
| SWD 单向发送 | 每字 32 位 | 32,708 个时钟，127 次交接 |
| SWD 单向接收 | 每拍组读取一个 GPI 字节 | 32,708 个时钟，255 次交接 |
| SWD 读的目标驱动阶段 | 进入前 CPU1 已切换 U4，SWDIO 为输入 | OK 连续 38 个时钟，其余 7 种 ACK 均止于第 4 个上升沿 |

长 SWD 流是对移位能力的合成测试。原始序列 USB 接口仍限制单条 64 位。所有长流都预先备齐数据，统计从首个上升沿到末个上升沿的 32,707 个周期。模型验证相邻上升沿均为 3 拍，不包含启动准备、末尾收尾、USB 续包、条件 DR 或主机停顿。32,708 个完整周期相当于 654.16 µs。

## 如何用三拍同时发、收和补数

[EZH 内部寄存器表](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=9) 把 GPO 列为可读写 32 位寄存器。原型假设 GPO 可以作字节读取的基址，预增在发射该指令的同一拍写回。公开资料对这个组合的精确引脚时刻没有保证。这是全双工方案最重要的待证条件。

P0_0 为 TCK，P0_1 为 TDI，P0_2 为 TMS，P0_3 为 TDO。仅允许低三位输出，其他位须与输出引脚隔离。CPU1 把连续三个二位符号 a、b、c 写成 `a<<6 | b<<1 | c<<3`，bit 5 和 bit 0 恒为零。每个槽的基址按 8 字节对齐。

| 段内时刻 | 每组三位中的第一位 | 同组后两位 |
|---|---|---|
| 第 0 拍 | LSR_ADD 把 GPO 设为基址加 2a，TCK 低，发出 a | ROR_AND 旋转并选出 b 或 c，TCK 低 |
| 第 1 拍 | LDRB_PRE 将 GPO 加 1，TCK 上升，同时取下一组字节 | OR_IMM 把 TCK 拉高 |
| 第 2 拍 | STRB_POST 存入 GPI，推进槽内指针 | 同左 |

- 首组预装在 R0，R0/R1 交替预取。下组放在当前槽的偏移 1、3、5、7 之一，由 a 决定。末组也安排一个安全的空预取。主机只提供二位符号，不能设置高地址。
- 三个样本分别写到偏移 0、2、3。偏移 3 有时之前存有预取字节，两次访问相隔 7 拍。模型要求旧读已经完成，注入 8 拍读延迟会触发冲突检查。第一个 32 位字的 bit 3、19、27 即三个 TDO。DMA 回收时源地址每次递增两个字，目的地址递增一个字。只需搬 16 个字。
- 因此，纯输出可以直接消费主机位流。全双工需要重排，消除了 [r13](EZH-stream.zh-CN.md) 每时钟生成 12 字节指令的开销，仍需为每三个时钟准备一个 8 字节槽。没有假设 DMA 能做符号查表。
- 双缓冲版用 E_TIGHT_LOOP 重复 A、B 两页，页末用带符号的后增量恢复各自指针。最后一对不完整时，在循环后放入同一段指令的短前缀。线性版仅重复两组共六个时钟。两者都避免在时钟之间跳转或改写正在执行的指令。

## DMA 交接的时限

每页 48 个时钟，共 144 拍。A、B 各 128 字节，模型将两者放在 SRAM1 和 SRAM2。预装前两页后，定时器在每个理论页边界之后 2 拍启动回收。DMA0 读出刚结束的页并写回旧页的后备存储，DMA1 可稍后开始填充同一页。每次复用都核对尚未回收的字、端口冲突、完成时刻和所有权。最后一页允许在末次采样后排空。

| 假设 | 每页最晚完成时间，单位为系统拍 | 距下一次使用 |
|---|---:|---:|
| 单 DMA，每字 2 拍 | 2 + 2×4 + (16+32)×2 = 106 | 38 拍 |
| 单 DMA，每字 3 拍 | 154 | 超时 10 拍 |
| 双 DMA，每字 2 拍，错开 12 拍 | 2 + 12 + 4 + 32×2 = 82 | 62 拍 |
| 双 DMA，每字 3 拍，错开 12 拍 | 114 | 30 拍 |
| 双 DMA，每字 4 拍，错开 8 拍 | 142 | 2 拍 |

以上是调度模型。每次搬运假定 4 拍描述符开销，每个字用第一拍读、最后一拍写。未执行真实 SCT、INPUTMUX、DMA 寄存器或链表初始化。两个 DMA 共用的后备存储端口与当前 EZH 访问假设分离，未计描述符取指与其他主设备的仲裁。后备数据预先生成，整条链表和后备区没有在板级链接脚本中分配。参考 [AN12351 表 1](https://www.nxp.com/docs/en/application-note/AN12351.pdf#page=3)、[DMA 地址步进定义](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/LPC55S69_cm33_core0.h#L7390-L7411)、[触发源表](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/drivers/fsl_inputmux_connections.h#L229-L252)。

- 双 DMA 每字 3 拍、错开 12 拍时，DMA0 再迟 1 拍就会产生端口冲突，迟 15 拍会覆盖尚未读出的 RX。冲突是否导致丢位还取决于仲裁。检查器拒绝有争用的排程。
- 触发源包含 SCT 和 CTIMER，未见由 EZH 半页消费完成直接提供的握手。EZH 停顿时独立定时器仍会走。脚本中的 Deadline 是检测器，芯片不会自动依此停机。
- [AN14650 §5.24 和 §5.25](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=47) 说明了后台访存与排队限制。模型假设一笔进行、一笔可排队。DFETCH 每 2 拍服务一次可以维持理想节奏，每 3 拍一次时，48 个时钟的指令发射耗时从 144 增至 188 拍。GPO 的地址写回仅晚 1 拍，周期就混成 2、3、4 拍，最短周期会超频。

## 整包预装和持续吞吐

对现有最大 Raw 请求，优先考虑无 DMA 的线性预装版本。它可避开定时器相位和缓冲区复用问题，仍依赖同样的 GPO 写回和 GPI 时序。

- 32,708 个时钟需 10,903 个槽，合计 87,224 字节。从 0x20016000 至 0x2002B4B8（不含末地址），离 r13 映射中的栈下限 0x2002D800 还剩 9,032 字节。该范围与 r13 的旧模板重叠，接入时必须替换旧模板并在链接时断言边界。
- 用 GCC 13.2.1、Cortex-M33、`-O3`、Unicorn 2.1.4 测得 CPU1 预处理 84,533 条指令，回收 80,688 条。总计 165,221 条，超过同一段 98,124 个线时钟预算拍。两项即使能各自重叠，当前由同一 CPU1 负责时仍跟不上无限流。计数未计访存等待和 USB 开销。
- 线性测试执行独立编译的两个 Thumb 函数，核对随机原始字节、保护字节、非对齐末尾和逐位回读。双缓冲测试使用独立的 Python 参考打包器。输出和接收的原始序列各有单独的指令测试。未把这些原型接到 USB 或发布固件。

## SWD 应答与实际引脚

SWD 读的接收段先发一个换向时钟和三个 ACK 时钟。最后一位的下降沿用 AND_IMMS 检查最高 ACK 位，再用条件减法检查前两位。只有 OK 才执行下一次上升沿及后续条件指令。成功路径为 1 + 3 + 32 + 1 + 1 = 38 个时钟。其余应答在第 4 个上升沿后保持时钟低。80 例覆盖 8 个 ACK、5 个数据字和两种奇偶校验。校验由模型从样本复核，重试、ORUN 和错误处理仍需外层完成。

[PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) 上 U4 方向脚是 P0_28。目前 [wire.c](../../boards/mcu_link_pa6/wire.c) 由 CPU1 操作，方向切换保留至少 100 ns，等于五个 50 MHz 周期。该值是现有软件保护时间。没有为实验删除它。即使 ACK 到数据已无停顿，发请求到收 ACK、写数据和下一次交易之间仍无法连续。

全双工 JTAG 的低相为 6.67 ns，高相为 13.33 ns，从下降沿到采样只有 13.33 ns。以两侧 3.3 V 档、厂商测试负载和下降沿触发的 TDO 为例，扣除 [U3 的 5.0 ns](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=11) 和 [U5 的 5.6 ns](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=11) 后，仅剩约 2.73 ns 给 MCU、目标响应、线缆和输入同步。注入 3 拍回传延迟时，特定随机序列错误 16,398 / 32,708 位。SWD 读专用内核保留 3 拍采样间隔。若回传需要 4 拍，换向位为高且目标返回 FAULT 时，移位后的 ACK 可被误判为 OK。这两个例子用于证明模型能暴露延迟问题，不能当作实际错误率。

## 复现

在仓库根目录使用 Arm GNU 工具链和装有 Unicorn 的 Python。脚本不需要 USB 设备。

```sh
python3 firmware/tests/pa6_ezh_packed.py
python3 firmware/tests/pa6_ezh_phase.py
```

[GNU 指令模板](../../tests/pa6_ezh_packed.S)、[CPU1 打包与回收](../../tests/pa6_ezh_packed_m33.c)、[时间与数据检查](../../tests/pa6_ezh_packed.py) 以及 [第二套汇编器入口](../../tests/pa6_ezh_packed_reference.c) 均为测试文件。独立汇编使用 [bunny_build 指定版本](https://github.com/wavenumber-eng/bunny_build/tree/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6)，将其根目录设为 `lib`。原六段 3,502 个字，增加延后采样和 SWD 事务后共 5,974 个字，逐字一致。

```sh
set -e
d=$(mktemp -d)
arm-none-eabi-gcc -c firmware/tests/pa6_ezh_packed.S -o "$d/packed.o"
arm-none-eabi-objcopy -O binary -j .rodata.packed "$d/packed.o" "$d/packed.bin"
cc -std=c11 -I"$lib/include" firmware/tests/pa6_ezh_packed_reference.c \
    "$lib/src/bunny_build.c" "$lib/src/bunny_build__instr.c" \
    "$lib/src/bunny_build__psuedo_instr.c" -o "$d/check-packed"
"$d/check-packed" "$d/packed.bin" > "$d/reference.log"
tail -1 "$d/reference.log"
```
