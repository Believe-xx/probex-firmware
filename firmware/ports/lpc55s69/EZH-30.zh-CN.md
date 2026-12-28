# MCU-Link Base PA6 · 30 MHz 上板测试

仅适用于 Embedded Artists MCU-Link Base PA6。该版本在 LPC55S69 1B 上启用 150 MHz 主时钟，SWD 和 JTAG 增加 30 MHz 档。其他硅版本保留 100 MHz 主时钟，最高开放 4 MHz。默认 GPIO 构建不变。板号 PA6 无法确定芯片修订版。

## PA6 实机空载测量

正式版应用 CRC32 为 `54e26bf6`。通过 UF2 更新，重启后核对应用清单、USB High Speed 枚举和 HELLO。J6 断开。每个 Raw JTAG 满帧发送 32,708 个随机 TDI/TMS 对，返回全部 TDO。USB 请求与回复分别为 8,188 和 4,099 字节。每个时钟计一位有效数据，不叠加收发方向。

### 单请求逐包等待

30 MHz 下，主机同步写入一帧，读完回复并检查状态、标记、长度、位数和尾部填充，再写下一帧。种子为 32708，输入预生成，接收缓冲区复用。整批吞吐用总位数除以首次写入开始至末次读取完成的时间，含中间校验和主机调度。单包延迟从写入开始算到读取完成。各轮结束后检查会话和引脚释放状态。

| 轮次 | 请求数 | 整批 Mbit/s | 中位数 ms | P95 ms | 最大 ms |
|---|---:|---:|---:|---:|---:|
| 短测 | 1,000 | 20.7168 | 1.5743 | 1.6097 | 1.7794 |
| 长测一 | 10,000 | 20.6881 | 1.5763 | 1.6142 | 2.4133 |
| 长测二 | 10,000 | 20.6755 | 1.5755 | 1.6203 | 4.4952 |

两轮长测共 20,000 次，未出现协议校验错误。按每 1,000 次连续分组，20 组最低 20.3704 Mbit/s。达到 20 Mbit/s 的单包时间预算为 1.6354 ms，两轮分别有 107 和 237 包超过该时间。双请求另测 1,000 帧，整批 22.001 Mbit/s。

同一常规脚本逐帧测试结果如下。每行吞吐由位数和往返中位数换算，满帧各 100 次，短帧各 10 次。此前的正式版为 `423ff746`。

| 固件 | 时钟 MHz | 位数 | 往返中位数 ms | Mbit/s |
|---|---:|---:|---:|---:|
| 上版 | 30 | 32,708 | 2.3749 | 13.772 |
| 本版 | 30 | 32,708 | 1.5924 | 20.541 |
| 本版 | 30 | 16,384 | 0.8476 | 19.331 |
| 本版 | 30 | 4,097 | 0.2979 | 13.753 |
| 本版 | 4 | 32,708 | 13.5585 | 2.412 |

混合长度实测通过 800 个请求，覆盖跨包、同一写入含两帧、短包和整包后 ZLP。SWD 与 ARM JTAG 在 1、4、30 MHz 各完成 100 组，每组 12 个空载原语。额外 1,000 个满帧往返中位数 1.5830 ms。测试后已释放调试引脚。离线模型逐位比对了随机 TDI、TMS 与回传的 TDO。实机未测 J6 波形、目标 TDO 正确性、误码率或 MEM-AP 读写吞吐。

### USB 和协议分段

下表取两份计时固件各 100 个 30 MHz 满帧的逐列中位数，单位为 µs。主机逐包等待，EP0 读取在每轮计时之外。one5 是本次优化过程中的计时版，之后正式版还优化了分组复制和 SRAM 布局。各列中位数之和可能与总计不同。

| 阶段 | 上版 opt23 | 中间版 one5 |
|---|---:|---:|
| USB OUT 首次至末次完成中断 | 581.14 | 265.02 |
| 末次 OUT 中断至进入扫描，含队列、交接和解析收尾 | 65.12 | 61.44 |
| 进入扫描后剩余的 TDI/TMS 展开和准备 | 282.83 | 5.05 |
| EZH 提交至观察到完成，含并发 TDO 打包 | 1096.60 | 1093.02 |
| 完成后处理尾部与返回 | 82.57 | 9.57 |
| 扫描返回至提交首个 IN，含封装与双核交接 | 31.25 | 24.25 |
| 首次 IN 准备至末次完成中断 | 196.82 | 101.53 |
| 区间外余量，含首个 OUT、主机和调度 | 105.44 | 55.96 |
| 主机总往返 | 2438.54 | 1617.12 |

- OUT 交替使用两个 512 字节缓冲区。CPU0 提前重新接收，按 32 字节成组复制，保留 32 × 512 字节队列。接收队列、EZH 数据区和展开查表分别放在 SRAM1、SRAM2 和 SRAM3。
- 收包过程中，CPU1 提前展开已到达的连续数据，CPU0 可分担后续整包的前 128 字节。遇到非连续分片或进度超时可回到常规路径。完整请求通过协议检查后才启动 EZH。提前展开的时间已计入收包阶段。
- CPU1 根据后方采样字的变化确认进度，提前分组打包已完成的 TDO，暂存在尚未提交的回复槽及其专属 USB 缓冲区。未能确认的部分在结束后处理。完成校验成功后 CPU0 才提交回复，失败时丢弃。满帧 IN 用一个描述符发送 9 个 USB 包，完成中断从 9 次减至 1 次。USB 时间包含控制器、固件和主机调度。
- EZH 程序仍为 233 个字，启动器与上版逐字节一致。没有更改主机协议。

### 空载复测

**必须断开 J6。** 随机 TMS/TDI 可能改变目标状态。脚本用 Python 3.9+、PyUSB 和 libusb，先核对已安装镜像。把 SERIAL 替换为探针序列号。输出文件需使用新文件名。第一条测单请求整批吞吐，第二条测各长度中位数，第三条仅作双请求对照。

```sh
python3 pa6_jtag_bench.py --serial SERIAL --j6-disconnected --serial-count 10000 --csv long.csv ezh30.uf2
python3 pa6_jtag_bench.py --serial SERIAL --j6-disconnected --csv serial.csv ezh30.uf2
python3 pa6_jtag_bench.py --serial SERIAL --j6-disconnected --window --count 1000 --csv window.csv ezh30.uf2
```

构建计时版时加 `-DPROBEX_PA6_EZH_PROFILE=ON`，或使用包内按最终源码构建、仅离线验证的 `diagnostic/ezh30-profile.uf2`。安装计时版后用 `--path` 收集数据。EP0 只读请求 0x54 返回序号、档位、位数、任务数和三段耗时。0x55 返回 USB 和协议时间戳、计数与耗时，字段顺序见脚本 PATH。计时器按 32 位回绕，累计量由脚本取差值。整帧借用时 parse_ticks 可能包含执行时间，合并归还与提交时 consume_ticks 可为零。两个接口仅在计时版开放。

```sh
python3 pa6_jtag_bench.py --serial SERIAL --j6-disconnected --path --csv profile.csv diagnostic/ezh30-profile.uf2
```

包内 tests 目录中 s3-1000、s3-long 和 s3-repeat 是三轮单请求时间戳，s3-pipe 是双请求对照，rel20 和 serial3 为前后两版常规测试，stress3 为额外千包，opt23 和 one5 为分段计时。

## 测试包与顺序

1. 解压后执行 `sha256sum -c SHA256SUMS` 和 `python3 pa6_uf2.py check ezh30.uf2`。这两步只读本地文件。
2. 如果当前是独立 GPIO 版，首次安装需要探针进入 ROM ISP。先确认备份可用，断开目标 J6 和电源 J1，短接 J3 后接回 J1。核对设备身份。本包的 `pa6-factory.bin` 已包含启动器和 EZH 30 应用。仅写探针，从 0 地址开始，长度 0x50000。回读逐字节核对。不要整片擦除或修改 PFR。断电拔掉 J3，重新接 J1。已有同布局 UF2 引导的探针只需通过应用更新，跳过 ISP 初装。
3. J6 保持断开，核对 USB 枚举、HELLO、镜像 CRC 和协议时钟表。使用实际序列号替换 SERIAL。日常更新用 `python3 pa6_uf2.py update --serial SERIAL ezh30.uf2`，仅核对用 `python3 pa6_uf2.py verify --serial SERIAL ezh30.uf2`。正常枚举时可用同一更新命令换成 `gpio.uf2` 回退。若无法枚举，可用 J3 进入 ISP 恢复。已验证从应用回跳 UF2、安装不同应用以及重启后的 CRC 核对。
4. 接回 MCXN947 前确认 VTref、共地、线序和调试口所有权。先按 100 kHz、500 kHz、1 MHz、2 MHz、4 MHz 读 DPIDR 和 CPUID 建立基线。仅当能力表有 30 MHz 且低档稳定时再试 30 MHz。记录每档读数、失败次数和耗时，遇错即退回低档。先只读，后续写入仅限已确认空闲且已备份的 1 KiB SRAMX，写后恢复并比对。不要写目标 Flash。
5. 用支持 JTAG 的已知目标测 IDCODE，或用独立回环夹具测随机 TDI/TDO。随机 TMS 只用于隔离夹具或模型，避免在实际目标上误入写操作。对 1.8 V 和 3.3 V 分别测 J6 上的高低脉宽、两路数据相对时钟的建立保持、回读与 SWD 换向。记录长扫描的最大相邻上升沿间隔。JTAG 与 SWO 共用引脚，不能同时开。

## 已验证的范围

- 30 MHz 指无等待时的段内线速。每位 5 拍，低 2 拍、高 3 拍，理想周期 33.33 ns。每次上升后第 1 拍提前拉高下一位需要置位的数据线，第 2 拍读 GPI，第 3 拍拉低时钟并清零需要下降的数据线，第 4 拍预取，第 5 拍上升。末位读完后按命令保持或停钟。JTAG 的 TDI 和 TMS 独立变化。SWD 换向、ACK、条件 DR、USB 包之间存在停顿。
- CPU1 在 CPU0 协助下于提交前将数据展开至 SRAM2，并行打包已确认的样本，结束后校验并处理状态。EZH 在 SRAMX 运行固定程序，交替向 R0、R1 预取。数据区从 0x20020000 起共 32,788 字节，含 16 字节偏移和两字节尾部预取空间。接收覆盖已经消费的字节。32,708 位 Raw JTAG 满包不依赖数据重复，也不需要 DMA 或 CPU1 中途续填。单次引擎上限 32,768 位。SWD 单向原始序列上限 64 位。
- [NXP AN14650 §5.15、§5.24–25](https://www.nxp.com/docs/en/application-note/AN14650.pdf) 给出循环入口、计数与内存访问规则。30 MHz 档在连接引脚前额外检查字节后增和 8,193 次循环。物理时序仍取决于芯片、总线仲裁、电平转换、目标和线缆。
- 镜像模拟中，总线每 2 拍接受一次访问、读延迟 4 拍时，随机满包相邻上升沿恒为 5 拍。将访问间隔放宽至 3 拍，或把读延迟增加至 8 拍，会出现 6 拍周期。采样指令距本位下降沿 4 拍，约 26.7 ns，包含目标应答、走线和 GPI 同步的总预算。模拟返回延迟 5 拍时读失败。以上均为离线结果。

## 离线复现

沿用本目录 README 中的 SDK、CMSIS、CherryUSB、Arm GCC 和 Unicorn。用独立构建目录，禁止同时启用两个高速档。

```sh
b=firmware/build/pa6-30-check
cmake -S firmware -B "$b" -G Ninja -DPROBEX_PORT=lpc55s69 \
    -DPROBEX_PA6_EZH=ON -DPROBEX_PA6_EZH_30=ON -DPROBEX_PA6_UF2=ON \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
    -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
    -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
cmake --build "$b"
for test in mcu_link_pa6_test pa6_swo_test pa6_wch_timing pa6_uf2_test; do
    python3 "firmware/tests/$test.py" "$b" || exit 1
done
```

独立汇编器的编译方法见同目录 EZH-50.zh-CN.md，把参考程序的宏换成 `-DPROBEX_PA6_EZH_30=1`。校验只传应用 BIN、pa6_ezh_image 与 pa6_ezh_end 两个符号地址。30 MHz 不生成动态指令。
