# PA6 在 1.8 V、50 MHz 下的发送时序

**结论**　数据上升、下降可以各选一个发送时刻，TDI 和 TMS 也可以独立选择。这样能解决一部分固定相位无法同时满足建立和保持时间的情况。现有手册不足以证明所有 PA6、排线和目标的相对延迟都落在可用范围内。保留默认 GPIO。以下均为离线结果，未接板、未刷写、未更改固件能力。

## 先核对外部电路

[PA6 原理图第 4 页](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/other/14308/1/MCU-LINK-SCH.pdf#page=4) 显示，TCK/SWCLK、TDI 通过同一颗 U3 的两个通道，TMS/SWDIO 经过另一颗 U4。三路分别串 R9、R10、R11，各 10 Ω，J6 侧还有 D2 保护阵列。时钟和数据的共同延迟会抵消，通道差异、极性差异和负载差异仍会改变建立与保持时间。

- [U3 表 12](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=11) 和 [U4 表 12](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=11) 的相应测试范围为 A 端 3.0 至 3.6 V，B 端 1.65 至 1.95 V，−40 至 85 °C。A→B 上升延迟 2.1 至 15.5 ns，下降延迟 2.0 至 12.6 ns。没找到能覆盖 U3 两通道、U3 对 U4 或同一通道两种极性的最大相对偏差保证。
- 两款芯片按半电源电压测延迟，测试负载 15 pF、2 kΩ，输入边沿要求至少 1 V/ns。见 [U3 表 14、15](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=16) 和 [U4 表 14、15](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=15)。[U3 图 10](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH2T45.pdf#page=21) 和 [U4 图 10](https://assets.nexperia.com/documents/data-sheet/74LVC_LVCH1T45.pdf#page=20) 是 25 °C 典型负载曲线，不能代替跨温度、跨器件的偏差上限。
- [D2 的 PESD5V0L5UV 规格](https://assets.nexperia.com/documents/data-sheet/PESDXL5UF_V_Y.pdf#page=6) 给出 0 V 反偏、1 MHz 时单路典型 16 pF、最大 19 pF。这是电压相关电容。仅从零偏值无法推算整个摆幅内的有效负载，再加上连接器、排线和目标，不能直接把 15 pF 下的延迟当作实板极限。还需核对实际装料和 MCU 输出边沿。

## 公开目标样例

| 目标和接口 | 最高频率 | 建立 / 保持时间 | 50 MHz 的判断 |
|---|---:|---:|---|
| STM32H5Exxx SWD | 71 MHz | 1.5 / 1.5 ns | 可以继续核算 |
| STM32H5Exxx JTAG | 45 MHz | TMS 2 / 1.5 ns，TDI 1.5 / 1.5 ns | 目标规格已经排除 |
| AMD Artix UltraScale+ JTAG | 66 MHz | TMS、TDI 均 3 / 2 ns | 可以继续核算 |

[ST 表 137、138](https://www.st.com/resource/en/datasheet/stm32h5e5lj.pdf#page=289) 的低压条件包括 VDD 大于 1.71 V、低于或等于 2.7 V 时启用 HSLV、规定的 OSPEEDR 设置、30 pF 和半电源测量点。不能假设复位状态符合这些条件。AMD 样例依据 [DS931 配置时序](https://docs.amd.com/r/en-US/ds931-artix-ultrascale-plus/Configuration-Switching-Characteristics) 和 [Bank 0 的 1.8 V 供电条件](https://docs.amd.com/r/en-US/ds931-artix-ultrascale-plus/Recommended-Operating-Conditions)。这里仅用其 TAP 时序，不涉及配置器件。两者都不能代表任意目标。

## 如何选择发送拍

LPC55S69 1B 和 EZH 假定为 150 MHz。每拍 T 约 6.67 ns，每个时钟 3 拍。用 Δ 表示数据从发出到到达目标的延迟减去采样时钟上升沿的路径延迟。对数据的两种极性分别取界，计入引脚、转换器、连线、阈值和抖动。对前一个和后一个采样沿都必须成立。

```text
建立余量 = nT − Δmax − tSU
保持余量 = (3−n)T + Δmin − tH
```

n 为数据在下次上升沿前提前的拍数。下表另留 1 ns 作为示例余量，要求每一种极性的整个 Δ 区间严格落在所选行里。单位为 ns。

| 目标 | 提前 1 拍允许 Δ | 提前 2 拍允许 Δ |
|---|---:|---:|
| H5E SWD | (−10.83, 4.17) | (−4.17, 10.83) |
| Artix JTAG | (−10.33, 2.67) | (−3.67, 9.33) |

**通用边界**　把两路延迟独立取极值时，上升 Δ 范围为 −13.4 至 13.4 ns，下降为 −13.5 至 10.5 ns。即使能任意细分发送时刻，每个极性仍须满足 `周期 ≥ Δmax − Δmin + tSU + tH`。上升沿就要求 H5E 至少 29.8 ns，Artix 至少 31.8 ns，均超过 20 ns。这个计算说明无法从独立极值推出保证，实际两路可能相关。

在 150 MHz 的整数拍中搜索，假设每项再留 1 ns，且高低脉宽各需至少 5 ns，独立极值模型的首个可行发送周期为 6 拍（25 MHz）。5 ns 和 1 ns 都是测试输入。25 MHz 只表示这组假设下的发送预算，未实现该降频档，也没有实测依据。

## 同一组延迟下对比三种策略

为验证算法，特意设置一组让固定相位失败的**合成条件**。假设时钟上升延迟 9 ns、下降 6 至 8 ns，数据上升 10 至 15 ns、下降 3 至 8 ns。对应数据上升 Δ 为 +1 至 +6 ns，下降 Δ 为 −6 至 −1 ns。这些数值仅供故障注入，没有从典型曲线推断实板数据。

| 发送策略 | H5E SWD 建立 / 保持余量 | Artix JTAG 建立 / 保持余量 |
|---|---:|---:|
| 全部提前 1 拍 | −0.83 / 5.83 ns | −2.33 / 5.33 ns |
| 全部提前 2 拍 | 5.83 / −0.83 ns | 4.33 / −1.33 ns |
| 上升提前 2 拍，下降提前 1 拍 | **5.83 / 5.83 ns** | **4.33 / 5.33 ns** |

表中已扣目标要求，尚未扣示例的 1 ns。最末行按两种极性的最小余量汇总。对于每一根线，若固定拍已经满足要求，仍可优先选择更简单的现有程序。另一组反向偏差注入用来检查算法是否能改变方向。

以 TDI 从 0 变 1、TMS 从 1 变 0 为例，时钟高 2 拍、低 1 拍。目标须允许数据在前一上升沿保持期之后、下降沿之前改变。

| 从上次上升沿起 | TCK | TDI | TMS | 动作 |
|---|---:|---:|---:|---|
| 0 ns | 1 | 0 | 1 | 采样旧位 |
| 6.67 ns | 1 | 1 | 1 | 先发更慢的上升沿 |
| 13.33 ns | 0 | 1 | 0 | 再发下降沿 |
| 20 ns | 1 | 1 | 0 | 采样新位 |

时钟下降相对上升快 1 至 3 ns，所以本例目标端高脉宽为 10.33 至 12.33 ns，低脉宽为 7.67 至 9.67 ns。若改用本地高 1 拍，最短高脉宽只有 3.67 ns。实际还须核对目标占空比、最小脉宽、边沿单调性和连续上升沿抖动。不能只用最高频率推导脉宽。

## 指令验证

后续的 [压缩循环与 DMA 双缓冲实验](EZH-split-dma.zh-CN.md) 将上升提前两拍、下降提前一拍的组合用于长流。它改用独立的 GPIO DMA 通道采集 TDO。以下结果仍对应可为各线分别选相位的展开版本。

[时序选择和指令生成](../../tests/pa6_ezh_tx.py) 在主机上生成 EZH 指令字，交给 [指令模型](../../tests/pa6_ezh_packed.py) 和 [事务模型](../../tests/pa6_ezh_phase.py) 执行。另从输出轨迹找出每次实际翻转，逐次检查前后两个采样沿。未将模板生成器移入 CPU1。

- **SWD**　利用发送段原有的空拍，在相邻采样沿之间先写中间值，再写最终值。请求头、写数据、校验位和转入空闲均逐位验证。换向后首位保留原有两拍准备，Park 释放和 U4 开关沿须另按 [方向切换预算](EZH-phase.zh-CN.md) 验证。普通位余量不代表换向或首次使能余量。
- **统一脉宽的 SWD 接收**　对第 5 拍采样版重新安排 ACK 和读数据。最后一位 ACK 的下降沿用 ANDORS 同时测试三位和拉低时钟。保留三位失败码。只有 OK 才能恢复发送。Trn=4 要求目标明确支持并已设置。默认 Trn=1 仍拉长两处换向。18,432 组测试中，选用第 5 拍、高 2 拍、Trn=4 且成功的 192 组，每组 60 个上升沿间的 59 段均为高 2 拍、低 1 拍。其余模板没有统一脉宽的承诺。
- **JTAG**　用 GPO 高位保存 8 字节对齐的 SRAM 槽地址，低三位输出时钟和数据。采样时用 STRB_POST 写入 GPI，后增量为 `8 + 新电平 − 旧电平`，范围 1 至 15。其余拍用 XOR_IMM 更新低三位。仅 GPO[2:0] 能接输出。扫描最多测试 4,096 位，覆盖相邻 16 种组合、四种 TDO 相位、首尾排空和两线相反的相位计划。4,096 位占 32 KiB 回读区，指令主体最多 49,168 字节，入口、返回、地址回收逻辑还需另行安排。不能将它与 [32,708 位压缩双缓冲程序](EZH-packed.zh-CN.md) 的容量和连续性合并计算。
- [NXP AN14650 §5.25](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=47) 提供后增量存储，未承诺 GPO 作为地址时与引脚写回同拍。故意让写回迟一拍或存储服务间隔增到四拍，检查器均会拒绝。53 个新增指令字样本与独立汇编器一致。后者仍提示复核 ANDORS 编码，匹配结果不验证硅片行为。

## 仍可能失效的位置

H5E 的 SWDIO 输出保持最小 8.5 ns，输出有效最大 14 ns。[ST 表 138](https://www.st.com/resource/en/datasheet/stm32h5e5lj.pdf#page=289) 在上述假设的时钟上升延迟 9 ns 下，再计 U4 回传 1.7 至 7.2 ns，得到 19.2 至 30.2 ns。第 5 拍取样且预留 1 ns 时，**尚未计入的回传延迟必须小于约 2.13 ns**。额外 2 ns 通过，3 ns 被拒绝。若改用 U3 全范围，现有采样位置均不能覆盖。故障注入还证实，一旦回传晚于 33.33 ns，换向高电平可能使 FAULT 被误当成 OK，存在错误发写数据的风险。

后续只有在已知具体目标、供电、线缆和负载，并得到三路分极性相对延迟、脉宽、回传窗口、换向争用及 GPO 写回的可靠界限后，才有依据选择 50 MHz。不能依据一次 ACK 成功自动提速。当前没有启用这一档。

## 复现

从仓库根目录运行。前两项需要 Arm GNU 工具链，第三项还需要 Python 的 Unicorn。

```sh
python3 firmware/tests/pa6_ezh_tx.py
python3 firmware/tests/pa6_ezh_phase.py
python3 firmware/tests/pa6_ezh_packed.py
```

可选独立比对使用 [bunny_build](https://github.com/wavenumber-eng/bunny_build/tree/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6) 和 [参考程序](../../tests/pa6_ezh_tx_reference.c)。将 lib 设为该库的根目录。

```sh
set -e
d=$(mktemp -d)
cc -std=c11 -I"$lib/include" firmware/tests/pa6_ezh_tx_reference.c \
    "$lib"/src/bunny_build*.c -o "$d/check-tx"
"$d/check-tx" "$d/reference.bin"
python3 firmware/tests/pa6_ezh_tx.py --reference "$d/reference.bin"
```
