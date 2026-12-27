# PA6 独立发送相位、压缩位流和双缓冲

**判断**　采用数据上升提前两拍、下降提前一拍的相位安排，固定 EZH 循环可以跨多页持续发出 50 MHz 时钟。离线模型跑通了整包 JTAG 和多笔 SWD 同向事务。1.8 V 实物的收发延迟、DMA 触发和通道交接仍缺保证。原型只在 `firmware/tests`，保留 r13 默认 GPIO，未连接或刷写板子。

| 模式 | 连续时钟数 | 模型检查范围 |
|---|---:|---|
| JTAG | 32,708 | TDI、TMS、两路各自的翻转位置、TDO、5,451 次发送换页、31 次接收通道切换 |
| SWD 纯输出 | 32,708 | 同向移位和 2,725 次发送换页。用于压力测试，未修改原始序列接口的长度限制 |
| SWD 连续读 | 32,760 | 546 笔预先安排的成功事务，包括请求、换向、ACK、读数据、校验和空闲 |
| SWD 连续写 | 32,760 | 546 笔成功事务，逐位核对数据和校验，非 OK 不继续驱动 |

假定 LPC55S69 1B 和 EZH 同频 150 MHz。成功长流的每对相邻上升沿都相隔三拍，时钟高两拍、低一拍。计数从首个上升沿到末个上升沿，共 N−1 个完整间隔。首尾准备、CPU 打包、USB 续包以及异常恢复均在这段时间之外。测试数据预先备齐。

## 三拍内完成两种发送相位

前一位为 x，本位为 y。对每根线同时做按位或，便能在一拍里处理方向相反的翻转。

| 距上次上升沿 | 时钟 | 数据 | EZH 操作 |
|---|---:|---|---|
| +1 | 1 | `x OR y` | ROR_OR。上升提前发出，下降保持旧值 |
| +2 | 0 | `y` | ROR_AND 或 LSR_ADD。发出下降沿 |
| +3 | 1 | `y` | OR_IMM 或 LDRB_PRE。目标采样 |

例如 TDI 从 0 到 1、TMS 从 1 到 0 时，两线在 +1 和 +2 分别改变。压缩内核针对两线都采用上升提前两拍、下降提前一拍的情况。若某根线需要反向补偿，或目标禁止高电平期间改变数据，不能直接采用该内核。[展开指令实验](EZH-tx-1v8.zh-CN.md) 另有针对各线选择相位的 4,096 位版本。

[原始流汇编](../../tests/pa6_ezh_split.S) 用 R0 和 R1 交替预取。R2 至 R5 保存两页中四个槽的起始地址，R6 和 R7 用于 TIGHT_LOOP。RA 临时存放掩码，调用方要保存并恢复返回地址。参见 [NXP AN14650 寄存器说明](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=10) 和 [硬件循环](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=42)。

- JTAG 每个有效字节按位 7:6、2:1、4:3 存三组 TMS/TDI。SWD 在位 7 和 0 至 4 存六位。位 5 必须为零。入口预装首字节，起始时钟低。
- 每组的第一位在 +2 把 GPO 置为槽首地址加上输出位，在 +3 用 GPO 作基址预增 1，取下一组的字节。低位翻转形成上升沿。每槽占 8 字节，下一组只存在对应的一个奇数偏移。末尾安排合法的空预取。只允许所需低位接到输出脚。
- 依赖 GPO 作地址时当拍写回、指令无停顿、RAM 读如期完成。延迟一拍写回会破坏时钟。预取方式见 [AN14650 §5.24](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=47)。精确的引脚时刻尚未验证。

## JTAG 的 DMA 和 SRAM 预算

DMA1 两路轮流补充 A、B 页。每页 16 字节，四个 32 位字一次突发，目的地址回绕。每路源数据按页交错拆成各自的连续区间，单描述符最多 256 次突发。计时触发候选为 CTIMER2_M0 和 CTIMER4_M0。每页 JTAG 用 18 拍，SWD 纯发送用 36 拍。参考 [NXP AN12351](https://www.nxp.com/docs/en/application-note/AN12351.pdf#page=3)、[DMA 突发和回绕](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/LPC55S69_cm33_core0.h#L7238-L7283) 和 [INPUTMUX](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/drivers/fsl_inputmux_connections.h)。

| JTAG 假设 | 最紧一页的时限 |
|---|---|
| 页边界后 1 拍触发，每字 3 拍，重装另计 4 拍 | 18 − 1 − 12 − 4 = 1 拍 |
| 页边界前 3 拍触发，同样传输时间 | 18 + 3 − 12 − 4 = 5 拍 |
| 提前触发，但 SRAM 读延迟增至 5 拍 | 旧页读取未完成，拒绝 |
| 每字增至 4 拍 | 常规触发超时，提前触发也会和下一次突发重叠 |

提前触发利用了最后几拍只做寄存器运算的特点。每页最后一次读取在第 11 拍发出（从 0 计），假设到第 13 拍完成，第 15 拍启动 DMA。五拍只衡量距下次使用的时间。连续两次触发仍隔 18 拍，最慢的突发和重装共 16 拍，控制器还剩两拍。不能把所有余量都分配给总线争用。

长 JTAG 用 87,232 字节发送存储，含两页，另用 32,708 字节接收。地址检查采用下表，假定空闲页与对应后备区共享一个空闲 SRAM 端口。

| 用途 | 起始地址 | 大小 |
|---|---|---:|
| TDO 接收 | 0x20016000 | 32,708 B |
| A 和后备区 | 0x20020000 | 43,616 B |
| B 和后备区 | 0x20033000 | 43,616 B |

这是候选布局。A 与 r13 旧模板重叠，B 需要重新划分 SDK 的辅助核内存区。未改动链接脚本，仍需分配描述符和检查堆栈、DMA 与双核仲裁。[LPC55S6x 内存结构](https://www.nxp.com/docs/en/data-sheet/LPC55S6x.pdf#page=7) 和 [SDK 链接脚本](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/gcc/LPC55S69_cm33_core0_flash.ld) 给出相关边界。

### TDO 回传

后续的 [EZH 同步采样](EZH-sync.zh-CN.md) 已在离线模型中去掉逐位 DMA 读 GPIO，另有完全不用 DMA 的纯 EZH 路径。下文保留原始实验作对照。

新循环的三拍都要更新输出，TDO 取样交给 DMA0。P0_3 保持数字输入。以固定源地址 `GPIO0 B[0][3]`（0x4008C003）做字节读，目的地址每次加一，收集 bit 0。参见 [GPIO 字节寄存器](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/LPC55S69_cm33_core0.h#L9932-L9944) 和 [DMA 宽度与次数](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/LPC55S69_cm33_core0.h#L7380-L7424)。

- 单通道每 3 拍取一字节，假设服务需要 2 拍，重装另需 4 拍。第 1,025 个样本会错过。双通道候选用 SCT 低计数器每 3 拍产生一次事件，高计数器每 3,072 拍切一次内部输出，用输出电平限定两个事件，交替触发 DMA0 两路。预先装好下一个通道，CPU1 在另一通道运行时重新准备已用完的通道。模型假设此操作耗时 256 拍。参见 [SCT 事件组合](https://github.com/nxp-mcuxpresso/mcux-sdk/blob/MCUX_2.16.000/devices/LPC55S69/LPC55S69_cm33_core0.h#L19207-L19258)。
- 按假设的 10 至 24 ns 回传范围，采样选在本地下降沿后第 4 拍。模型按照实际下降沿生成到达时间，再用独立定时器采样。初始 TCK 已低且首个 TDO 已准备。最后一次采样允许晚于末个上升沿，不追加 TCK。
- 额外 1 拍的控制器切换占用仍能排下，2 拍就漏采。采样本身提前或推迟 1 拍也会越界。控制器能接收请求与样本相位正确要分别验证。SDK 只确认路由和寄存器。SCT 请求清除、精确启动同步、GPIO 输入同步、换通道时是否重新取地址、AHB 延迟都没有实物证据。

## SWD 跨事务

[事务模板与仿真](../../tests/pa6_ezh_split.py) 从已有的 [SWD 模板](../../tests/pa6_ezh_packed.S) 构造两个固定的 180 字指令块。两块交替，主机请求和数据只进缓冲区。用统一的两拍高、一拍低内核，在第 5 拍取回传。每笔 8 位请求、4 周期换向、3 位 ACK、33 位数据和校验、4 周期换向、8 个空闲周期。要求两端已配置 Trn=4、ORUNDETECT=0。不能对未知目标默认设为 4。[Arm ADIv5 DLCR](https://documentation-service.arm.com/static/622222b2e6f58973271ebc21#page=61)

1. 读链和写链分别运行。R2 指向相邻的两块 64 字节页之一。读页保存 33 个样本，在偏移 36 预放下一请求。写页在偏移 0、4、8 预放下一请求、写数据和奇偶位。空闲段加载下一笔，同时推进到另一页。P0_28 的 CLR、SET 仍通过条件外设写完成。
2. 入口假设 ZE 已置位。第 3 位 ACK 采样时更新 ZE，其他有效指令受 ZE 约束。非 OK 使时钟保持低、P0_2 输入、U4 接收，不发之后的请求。硬件循环剩余槽仍会执行条件检查。所有 7 种失败码在读写各 7 个不同位置注入，共 98 组。
3. 成功后以 4 覆盖已消费的预取请求字，合法请求和尾部哨兵都不等于 4。DMA 先回收旧页，再重装下次内容。读链回收 10 个字、补 1 个字，写链回收 1 个字、补 4 个字。按触发延迟 1 拍、两次设置各 4 拍、每字 3 拍，读链耗时 42 拍，早于第 51 拍的第一次样本写入。每字 4 拍会超时。回收端检查完成标记是否为连续前缀。
4. 读奇偶校验在回收后检查。故意破坏第 3 笔的校验，后续 4 笔仍执行。不能用于要求立即停在校验错误的读、带副作用的投机读或需要根据上一笔结果决定下一笔的流程。混合读写、默认单周期换向、WAIT 重试、异常恢复、断开取消和实际在途写排空尚未接入。该测试统计线上的事务，未验证上层 MEM-AP 的提交语义。

## 1.8 V 条件

沿用 [双极性发送预算](EZH-tx-1v8.zh-CN.md) 的合成样例，数据上升相对时钟为 +1 至 +6 ns，下降为 −6 至 −1 ns，时钟下降相对上升为 −3 至 −1 ns。代入 STM32H5E SWD 和 Artix UltraScale+ JTAG 的输入要求后，普通发送位的建立 / 保持余量分别为 5.83 / 5.83 ns 和 4.33 / 5.33 ns。独立手册极值仍无法通过。H5E 在该电压下 JTAG 上限 45 MHz。

TDO 的 10 至 24 ns 和 SWD 的 19.2 至 32.2 ns 是注入的回传条件。没有据此确定实际目标、排线或负载可用。还须满足 [换向与回传限制](EZH-phase.zh-CN.md)，特别是 U4 没有独立输出使能，回传越界时 FAULT 可能被误判成 OK。稳定连续 50 MHz 仍需在实际负载下验证。

## 复现

从仓库根目录执行。前三项需要 Arm GNU 工具链，最后一项还需 Python 的 Unicorn。

```sh
python3 firmware/tests/pa6_ezh_split.py
python3 firmware/tests/pa6_ezh_tx.py
python3 firmware/tests/pa6_ezh_phase.py
python3 firmware/tests/pa6_ezh_packed.py
```

独立比对将 lib 指向 [bunny_build 指定版本](https://github.com/wavenumber-eng/bunny_build/tree/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6)。[参考汇编](../../tests/pa6_ezh_split_reference.c) 与 GNU 汇编和模板生成的 836 个字一致，翻转末字一位能被检出。独立工具仍会提示复核条件 ANDORS 编码。测试不执行 SCT 或 DMA 寄存器初始化。

```sh
set -e
d=$(mktemp -d)
cc -std=c11 -I"$lib/include" firmware/tests/pa6_ezh_split_reference.c \
    "$lib"/src/bunny_build*.c -o "$d/check-split"
"$d/check-split" "$d/reference.bin"
python3 firmware/tests/pa6_ezh_split.py --reference "$d/reference.bin"
```
