# srgnboot

`srgnboot` 是 ePass R0.5 的 D1s 首级启动程序。ESP32-C3 的 BMC 应用内嵌
`srgnboot.bin`，上电时通过 SPI0 模拟 NAND 供 D1s BootROM 读取。首级在
SRAM 中运行，初始化 DDR2，探测 BMC 维护请求，在正常启动时通过 SPI1 访问物理 NAND。

## 构建

在 eprv 工作区根目录直接构建，默认复用相邻 Buildroot 已构建的 RISC-V
工具链、dtc、zlib 和 libfdt 源码。产物位于 `srgnboot/build/`。

```sh
make -C srgnboot
```

源码入口为 [main.c](main.c)。若单独取出此目录，使用 GNU RISC-V GCC
和 binutils、dtc、Python 3，以及已配置的 zlib 源码树和 libfdt 源码。

```sh
make -C srgnboot CROSS_COMPILE=riscv64-linux-gnu- DTC=dtc \
    ZLIB_DIR=/path/to/zlib LIBFDT_DIR=/path/to/dtc/libfdt
```

DDR、显示和 CH32 编程的共用源码位于 [boot-common](boot-common/)。
在已有完整发布镜像的工作树中，`make -C srgnboot test` 可运行 eGON /
C8 Logo 边界、FIT 装载、触控固件、GPIO I²C 及维护协议测试。

Buildroot 仍提供 `srgnboot` 构建入口。更新发布镜像并重新嵌入 BMC 应用时，
从 eprv 工作区根目录执行以下命令。

```sh
make -C buildroot-next srgnboot-rebuild
make -C buildroot-next epass-bmc-firmware-rebuild
```

发布入口使用 `buildroot-next/output/images/srgnboot.bin`。

## 正常启动

首级读取 `bootenv` 的板型和屏型。BOE 面板默认显示黑底仿 BIOS 画面，
包括 ePass next、板号、DDR2 容量、SPI1 NAND 型号和 D1s eFuse 的 128 位
SID 芯片 ID，右上角显示 RHODES megatrends、srgnboot 版本和部门署名。
完成正常启动镜像加载后，左侧显示三个 FIT 的大小和 OpenSBI 跳转地址。有效的 eGON 自定义图照常显示在
屏幕中央，上方留给文字。触控板在 I²C 和 SWIO 均未回应时，首级在板子信息下方
显示 `NO TouchPad!` 和 `Please press key or
touch to continue........`，随后直接继续启动。
随后它从
`boot` 分区的 `dtbs.itb` 组装板级、屏幕、接口和扩展设备树，校验 CH32
触控固件并按需修复。它从 `opensbi` 分区校验并装入 `opensbi.itb`，再从
`boot` 分区偏移 1 MiB 处加载内核 FIT，将 Linux 解压至 `0x40200000`。
BOE 面板执行 Sleep Out 后规定的 120 ms 等待期间，首级会预读内核 FIT 的
前 768 KiB。预读失败会在正式加载时重新读取，完整 FIT、CRC32 和解压后
镜像检查仍在跳转前执行。OpenSBI 在 M-mode 接管后直接进入 Linux。
正常 Linux 分支在内核装载成功后将 D1s MBUS 端口 4（VE）的 QoS 设置为
最高档 3。首级对 `0x03102250` 做读改写，仅置位 `[3:2]`，各端口的
访问优先级和带宽限制沿用 DRAM 初始化值。进入维护 U-Boot 的路径独立。
正常启动使用 OpenSBI 的 FW_DYNAMIC 选项省去
串口上的平台和 HART 横幅。RAM 维护 U-Boot 启动时仍可看到该横幅。

已启动的显示通过 `/chosen` 下的 `rhodesisland,epass-c8-framebuffer`
节点和 mixer0 的 IOMMU 映射交给 Linux。首个可见原生图层为 YUV 视频时，
Linux 在 VI 上方保留原 C8 开机图，随面板刷新淡出；原生 UI 先就绪时直接接管。
Linux 确认换帧和 DMA 停止访问启动缓冲后，撤销该恒等映射并回收 904 KiB。
点屏失败时 Linux 重新初始化面板。若显示已经启动但设备树交接失败，首级关闭
背光与扫描，从原始基树重建设备树，再启动内核。

### 随首级读入的 Logo

BootROM 通过 SPI0 把组合 eGON 一次读到 SRAM `0x20000`。Logo 是一个最多
65,536 字节的 gzip 成员。解压数据依次为 256 个小端 ARGB8888 色表项
（alpha 均为 255）及 720 × 1280 个 C8 索引，直接落在 DDR。
色表从 `0x43a00c00` 开始，像素从 `0x43a01000` 开始，行距 720 字节。
首级将 UI1 overlay 0 配为格式 `0x1b`，视频启动后打开 ATTR.bit3，
把色表写入 `0x05103400`，关掉写窗口并等待一帧后开背光。

硬件使用的 eGON 长度、校验分别位于 `+0x10`、`+0x0c`。srgnboot 自有字段
自 `+0x30` 起依次为四字节标识 `SC8L`、Logo 偏移、组合长度上界和压缩数据
的精确字节数。各整数字段均为小端 32 位。独立发行镜像的 Logo 长度为 0；
发布时按实际 ELF 的 BSS 末端向上对齐到 1 KiB 得到 Logo 偏移。
链接和打包阶段均检查最大资产不会进入 `0x3e000..0x40000` 的 8 KiB 栈。
组合 eGON 的长度向上对齐到 1 KiB，末尾补零。

UART 的 `logo-custom-c8`、`logo-bios-c8`、`logo-bad-bios-c8` 分别表示
在文字画面中显示自定义图、仅显示文字，以及自定义图无效时仅显示文字。
`stack high-water bytes` 给出本次正常启动或维护跳转前观察到的栈占用。

UART3 上电速率为 115200。正常 NAND 启动时，首级在 Linux 镜像就绪后
通过 SPI0 查询本轮 BMC epoch，确认双方支持并确认切速后以 500000 输出
`FALCON uart-500000`。传给 OpenSBI 和 Linux 的设备树同步设置 UART3
速率，getty 沿用内核配置。bootenv 显式改用其他控制台、直接 FEL 调试和
维护 U-Boot 均保留原有串口配置。

## FEL 和维护

调试已部署匹配 NAND 镜像的设备时，先进入原生 FEL，确认 `xfel version`
识别出 D1/F133，然后从 Buildroot 根目录把首级写入 SRAM 并执行。

```sh
xfel write 0x20000 output/images/srgnboot.bin
xfel exec 0x20000
```

UART3 继续输出 `FALCON backlight` 和 `FALCON opensbi`，时间单位是自首级
入口起的微秒。通过 BMC 的 `fel` 指令进入原生 FEL 时，ESP 暂停 SPI0 从机，
此时启动的 Linux 查询 BMC 状态会超时。测试结束后可在 Linux 执行
`sync; reboot`，确认 FEL 重新枚举后向 BMC 发送 `boot` 恢复正常模式。

USB 与无线 OTA 共用临时 `u-boot.itb`。USB 工具将发送到 SRAM 的首级副本
标记为 `eGON.FEL`，DDR 初始化就绪后返回 ROM，随后将维护 FIT 送至
`0x41000000`，并调用 SRAM 入口 `0x20064`。无线 OTA 由首级从 BMC 的 SPI0
通道接收并校验该 FIT，然后进入维护用 U-Boot。具体命令见[刷写说明](../buildroot-next/FLASHING.md)。
