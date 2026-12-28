# MCU-Link Base PA6 自动更新

仅用于 Embedded Artists MCU-Link Base PA6（LPC55S69JBD64）运行的 ProbeX。更新对象是探针。启动器仅使用 CPU0、USB1 和片内 Flash，不访问 J6 目标板或 J7 串口。PA6 实机已验证应用回跳、通过 USB 控制传输更新和重启后的 CRC 核对，见[实测记录](../Regions-PA6.zh-CN.md)。掉电恢复使用离线模型验证。

## 首次安装

独立 GPIO 镜像没有驻留启动器。首次需通过 ROM ISP 安装一次。启用 UF2 构建产生的 `pa6-factory.bin` 包含启动器和应用，`pa6-app.uf2` 用于后续更新。仅含 UF2 的更新包无法用于首次安装。仅使用可信来源的镜像。CRC32 用于检测损坏，没有签名验证或防降级。

1. 确认已备份原固件并核验分发包 `sha256sum -c SHA256SUMS`。断开目标和 J1，短接 J3，再接 J1。参见 [NXP UM11931 §3.2](https://www.nxp.com/docs/en/user-manual/UM11931.pdf#page=4)。
2. 确认选中正确的 MCU-Link ROM ISP 设备。仅适用于允许普通未签名镜像的板卡。通过 NXP ROM ISP 工具将 `pa6-factory.bin` 写到探针地址 `0x00000000`，擦写范围为 `[0, 0x50000)`，写后回读逐字节比较。若从已有的 PA6 UF2 版本重新初装，还应擦除旧的待安装记录页 `[0x8fe00, 0x90000)`，避免旧任务重放。不要整片擦除或触碰 PFR、CMPA、CFPA。不要把重定位后的应用 BIN 单独写到零地址。
3. 拔掉 J1，移除 J3，再接 J1。用下面的 `verify` 核对应用。以后 J3 保持断开。初装中断或应用无法枚举时，可通过 J3 重装。

## 日常操作

下面以快速 GPIO 更新包为例，在解压目录运行。若使用本地构建，请将文件名换为对应的 `pa6-app.uf2`，脚本位于 `firmware/ports/lpc55s69/uf2/`。Linux 需要 Python 3、PyUSB、libusb、两个 USB ID 的设备访问权限。先退出持有 ProbeX 接口的调试程序。示例中的序列号要与实物一致。脚本不会刷写 ROM ISP，也不会解绑系统磁盘驱动。

```sh
serial=PXML-XXXXXXXX
image=gpio-regions.uf2
python3 pa6_uf2.py check "$image"
python3 pa6_uf2.py update --serial "$serial" "$image"
python3 pa6_uf2.py verify --serial "$serial" "$image"
```

- `check` 只校验本地文件。非本布局、错板、截断、乱序或校验错误会在访问 USB 之前被脚本拒绝。
- `verify` 对应用执行 HELLO、板型检查和启动器已校验的长度与 CRC32 比对。不会重启。
- `update` 用一条命令完成回跳、发送、重启和核对。成功返回 0。脚本锁定序列号、设备名和原 USB 路径，失败时返回非零。已在 UF2 模式可直接重试。若看到 `Standalone firmware`，按上面的初装流程操作。
- 只进入 U 盘模式时用 `python3 pa6_uf2.py enter --serial "$serial"`。将一个对应 PA6 的 UF2 拖入 `PROBEX-UF2`。这是虚拟 FAT16 盘，写入的普通文件不保存。写完并校验通过后自动重启。若未传完，重新执行 `update` 即可。未提交的镜像在断电后失效，重新上电仍可进原应用。
- EZH 各档位为独立实验构建。50 MHz 仅是 1B 芯片上的实验档。根据 [AN14650 §5.24](https://www.nxp.com/docs/en/application-note/AN14650.pdf#page=47)，内存读延迟至少两拍，连续读同一目的寄存器会等待。固件更新测试不验证 J6 波形。[EZH 与 AN14650 对照](../EZH-AN14650.zh-CN.md) 说明了长扫描的周期条件、回退行为和离线对照数据。

## 实现与恢复边界

| 探针地址，含端点 | 内容 |
| --- | --- |
| 0x00000–0x0ffff | 驻留启动器，更新接口禁止擦写 |
| 0x10000–0x4fdff | 双核共用应用，最多 261632 B |
| 0x4fe00–0x4ffff | 当前镜像记录 |
| 0x50000–0x8fdff | 暂存镜像 |
| 0x8fe00–0x8ffff | 待安装记录 |
| 0x90000 及以上 | 更新接口禁止擦写 |

应用的控制命令 `0x0a` 携带 `02`。CPU1 释放调试传输，CPU0 只在 USB IN 完成后断开 USB、写入 NOLOAD 双字标记并复位。启动器消费并清除一次性标记。未收到完整应答时取消回跳。应用使用原型 USB ID `34b7:8003`，启动器暂用 `34b7:80a6`，序列号都来自同一 UID。量产前应分配获授权的 USB ID。

脚本用设备级 EP0 请求，wValue 为 0x5041，wIndex 为 6。启动器 OUT 0x51 重置接收进度，OUT 0x52 每次提交 512 B。应用 IN 0x53 返回 16 B 小端记录，含标识、板型、对齐后长度和 CRC32。脚本无需挂载或直接写入块设备。拖放路径使用 CherryUSB MSC，两个入口共用同一解析器。

只接受带 [LPC55 家族号](https://github.com/microsoft/uf2/blob/master/utils/uf2families.json) 和 [UF2 扩展标签](https://github.com/microsoft/uf2#extension-tags) 的 PA6 文件。每块 256 B 数据，设备类型 0x36415058，自定义标签 0x6192df 存放长度和 CRC32。每页缓存一个未配对半页，提交时检查地址、总块数、板型、向量表和整包 CRC。设备能处理乱序与重复块。每次只传一个文件。

暂存区校验通过才提交待安装记录。复位后再次校验，逐页复制并回读，再校验活动区并提交当前记录，最后清除待安装记录。安装中断后重新上电会从暂存区重新复制。两个区都无有效镜像则留在 UF2。此流程不保留可回滚的旧版本，无法自动识别通过 CRC 但不能运行的新应用。

## 从源码构建和测试

沿用上级 README 的 SDK、CMSIS、CherryUSB 和工具链版本。为普通 GPIO、快速 GPIO 和 EZH Fast 分别建目录。在仓库根目录运行，`deps` 指向上级 README 中准备的依赖目录。

```sh
for mode in gpio gpio-fast ezh-fast; do
    dir="firmware/build/pa6-uf2-$mode"
    ezh=OFF
    gpio_fast=OFF
    if [ "$mode" = gpio-fast ]; then gpio_fast=ON; fi
    if [ "$mode" = ezh-fast ]; then ezh=ON; fi
    cmake -S firmware -B "$dir" -G Ninja \
        -DPROBEX_PORT=lpc55s69 -DPROBEX_PA6_UF2=ON -DPROBEX_PA6_FAST_GPIO="$gpio_fast" \
        -DPROBEX_PA6_EZH="$ezh" -DPROBEX_PA6_EZH_FAST="$ezh" \
        -DCMAKE_TOOLCHAIN_FILE="$PWD/firmware/ports/lpc55s69/arm-gcc.cmake" \
        -DMCUX_SDK_DIR="$deps/mcux-sdk" -DCMSIS_DIR="$deps/CMSIS_6" \
        -DPROBEX_CHERRYUSB_DIR="$deps/CherryUSB"
    cmake --build "$dir"
    python3 firmware/tests/pa6_uf2_test.py "$dir"
    python3 firmware/tests/mcu_link_pa6_test.py "$dir"
    python3 firmware/tests/pa6_swo_test.py "$dir"
done
u=firmware/ports/lpc55s69/uf2
d=$(mktemp -d)
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$u" "$u/update.c" "$u/fat.c" \
    firmware/tests/pa6_uf2_flash.c -o "$d/flash"
"$d/flash" firmware/build/pa6-uf2-gpio/pa6-factory.bin firmware/build/pa6-uf2-gpio-fast/pa6-app.uf2 "$d/disk.img"
fsck.fat -n "$d/disk.img"
```

构建目录中的 `pa6-app.uf2` 对应该目录选择的调试引擎，`pa6-factory.bin` 也会内置该引擎。默认不开启 UF2，独立固件仍从地址零启动。Python 离线测试依赖 Unicorn，ROM IAP、掉电、复位保留、USB PHY 和总线均由模型替代。
