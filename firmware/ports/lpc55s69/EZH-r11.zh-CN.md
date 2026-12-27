# MCU-Link Base PA6 · EZH-B r11 优化记录

两个 EZH 包使用相同的 620 字节微程序。普通 `ezh` 保持 100 kHz、500 kHz、1 MHz 三档，`ezh-fast` 额外开放 2、4 MHz 请求档。首次验证 EZH 建议从普通版 100 kHz 开始。默认构建仍为 GPIO。没有连接、复位或刷写实物。

## 位循环

r10 在时钟高相等待结束后才跳转、判断格式并准备下一位。r11 在字段入口选择一次格式。进入循环后，每个下降沿同时写入数据，低相准备下一位，低相末尾按需采样，高相完成接收移位。每个半相重新装载计数器。循环内部没有 SRAM 读写和软件跳转。硬件重复体长度分别为 SWD 16 条、普通 JTAG 17 条、Raw JTAG 14 条。无需接收时不读 GPI，也不向 SRAM 回写该字段的 RX。

[NXP AN14650 §4.2.10](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=25) 和 [§5.15](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=42) 给出了 E_TIGHT_LOOP 的边界。初始化使用位数减一，指令后的第一条只执行一次，用于清空接收寄存器。终点为循环体后第一条指令的地址。PC 读值超前两个指令字，GNU 汇编器按标签计算偏移。[PC 语义](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=29) 与 [heartbeat 工作方式](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=19) 分别用于校验地址与时序。按 [DFETCH 示例](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=26) 先读 flags，再读长度及两个数据字，让结果有时间返回。

**启动保护**　每次启动 EZH 时，在引脚尚未切入 FUNC15 且 GPD 为零的状态下，用独立硬件循环测试重复计数、单次初始化以及计数寄存器复用。CPU1 要求结果等于 32，并检查 GPO、GPD 回读。失败时不接通引脚，释放会话。该检查只能发现一部分执行错误。[AN12868](https://www.nxp.com/docs/en/application-note/AN12868.pdf#page=6) 的 P0_0 至 P0_7 是相机输入示例，实际输出和换向仍需验证。

## CPU1 与 EZH 的分工

- **连续 SWD DRW**　同一窗口、同一方向且已知有下一笔时，将下一请求头接在本笔主机输出段末尾。写操作仍先检查 ACK 再发数据。读操作在 ACK、数据及奇偶校验都通过后才合并 idle 和下一请求头。WAIT 仅重试当前请求，FAULT 或校验失败时终止。最后一个字不追加请求头，TAR 窗口和 RDBUFF 排空边界不变。
- **JTAG**　Raw 和 Sequence 每次最多用 40 个字段，分别承载 640 与 1280 个时钟。原来每次 8 个字段。35/36 位 JTAG-DP 与 41 位 DMI 仍以 8 帧为上限，每帧完成 Update-DR 和 idle 后检查是否可继续。
- **异常**　U4 方向和紧急停机仍由 CPU1 控制。未把 P0_28 当成 EZH 直连脚，也未缩短方向切换等待。SDI 和 RVSWD 保持 CPU1 GPIO 路径。

## r10 与 r11 对照

对相同的线上输入执行两份发布 BIN。下表使用相同的 1 MHz 设置，表内左右分别为 r10 与 r11。扫描次数只计 SCAN 和 PARK。执行指令数统计发射的指令字，包含条件不成立的指令。模型计数包括执行扫描和 LINES 时的 heartbeat 等待，不含 CPU1 构建命令、两次命令之间的空闲和 USB。普通已跳转的 GOTO 按 3 拍计算，其他指令按每次发射至少 1 拍计算。见 [AN14650 §5.22](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=45)。

| 任务 | 线上时钟 | 扫描提交 | EZH 指令数 | EZH 模型计数 |
|---|---:|---:|---:|---:|
| SWD DRW 写 16 字 | 752 | 48 → 33 | 22047 → 14476 | 91971 → 82904 |
| SWD DRW 读 16 字 | 752 | 48 → 33 | 22559 → 14897 | 92643 → 83461 |
| JTAG-DP 读或写 16 字 | 640 | 2 → 2 | 17784 → 12280 | 77080 → 69528 |
| SBA 写 16 字，idle=2 | 768 | 2 → 2 | 21338 → 14746 | 92478 → 83422 |
| Raw JTAG 4096 位 | 4096 | 32 → 7 | 94401 → 62051 | 472895 → 440957 |
| JTAG Sequence 4096 位 | 4096 | 16 → 4 | 108641 → 72121 | 486303 → 437191 |

SWD 读写的 LINES 命令也从 49 次减到 34 次，扫描和 LINES 合计从 97 次降到 67 次。相同设置下，七组任务的模拟执行计数约减少 6.8% 至 10.1%。额外给每次 EZH 读取和写入附加 8 拍后重测，七组仍全部减少。两次模拟均核对了上升沿符号、驱动方向、下降沿方向及结果缓冲区。每个 EZH 包的 `TESTS.txt` 含原始数值。

## 高速实验档的限制

以 100 MHz 计数基准推算。每半周期向上取整，4 MHz 档按 13 拍装载。低相和高相均包含计数器以外的指令，每个请求档只代表速度上限。以下为连续位的最短相位，字段衔接、U4 换向及主机命令都会进一步拉长周期。

| 请求档 | 装载拍数 | 模型最短低相 / 高相 | 由最短相位推算的连续时钟上限 |
|---|---:|---:|---:|
| 100 kHz | 500 | 503 / 503 | 99.4 kHz |
| 500 kHz | 100 | 103 / 103 | 485.4 kHz |
| 1 MHz | 50 | 53 / 53 | 943.4 kHz |
| 2 MHz | 25 | 28 / 28 | 1.786 MHz |
| 4 MHz | 13 | 16 / 16 | 3.125 MHz |

4 MHz 设置下，SWD DRW 读 16 字的模型计数为 27813，写 16 字为 27256。实际 EZH 时钟、取指、总线等待、上下沿传播和目标响应均未实测。不能从这些数字直接推算下载速度。PA6 没有 VTref 测量，线缆和目标电平也会改变可用频率。后续实测应同时观察 J6 时钟、数据、U4 DIR，先测低档再逐档比较读回、WAIT、校验和复位恢复。

## 验证与复现

- 用独立的 [bunny_build](https://github.com/wavenumber-eng/bunny_build/tree/98db37eaec55f662f1ff022dcf85c93e4a0e0aa6) 两遍汇编操作数和标签，与两个 EZH 包中的 155 个指令字逐字比对。分别破坏启动自检和三个扫描循环的计数操作数，检查器均定位到对应指令。复现命令沿用 [r10 独立汇编步骤](PA6-audit-r10.zh-CN.md#复现独立汇编)，使用 r11 代码及相应的构建目录。
- 执行 1 至 32 位所有硬件循环长度。检查 639/640/641、1279/1280/1281 位分批边界和返回缓冲区两侧的保护字节。对 SWD 连续传输的 8 个位置注入 56 组错误和重试，在合并的下一请求头发出 4 位后模拟 USB 复位，确认无后续数据。
- 两个 EZH 包及 GPIO 回归均覆盖 FS/HS、双核启动与停机、SWD、JTAG、APv2、SBA、Program Buffer、周期采样、SDI 和 RVSWD。高速版另测 2、4 MHz 下 APv2 的 WAIT 和跨 1 KiB 窗口。GPIO 版和普通 EZH 版均拒绝这两个档位。

沿用 [README](README.md) 中的依赖目录、工具链和 Python 环境。下面生成单独的高速实验版。最后一条命令用已解压的 r10 EZH 版做对照，需要其 BIN 和 ELF。普通版对照可将 `build` 改为普通 EZH 构建目录。

```sh
build=firmware/build/mcu-link-pa6-ezh-fast
cmake -S firmware -B "$build" -G Ninja \
    -DPROBEX_PORT=lpc55s69 -DPROBEX_PA6_EZH=ON -DPROBEX_PA6_EZH_FAST=ON \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
    -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
    -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
cmake --build "$build"
"$deps/venv/bin/python" firmware/tests/mcu_link_pa6_test.py "$build"
"$deps/venv/bin/python" firmware/tests/pa6_wch_timing.py "$build"
"$deps/venv/bin/python" firmware/tests/pa6_ezh_compare.py firmware/dist/mcu-link-pa6-r10-ezh "$build"
```
