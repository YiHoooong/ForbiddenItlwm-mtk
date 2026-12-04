# MT79 — MediaTek MT7922 / MT7921 驱动（macOS kext）

给黑苹果上的联发科 Wi-Fi 6 网卡做一条 macOS 原生通路。参考了两个工程：

- **mtkradio**（用户态、Windows/Linux）：提供已经硬件验证过的 MT7922 寄存器序列 —— MCU 固件启动、WFDMA 环形队列、信道调谐、raw 802.11 收发。
- **ForbiddenItlwm**（macOS kext、Intel 网卡）：提供苹果侧的架构参照 —— IO80211 接入、AWDL 调度、AirDrop 通道协商的实现思路。

本仓库是**里程碑 1：打通硬件通路**。不注册 IO80211 接口，不跑 AWDL，只把「固件起来、环跑起来、能收能发 802.11 帧」做实。

## 当前状态

| 项 | 结果 |
|---|---|
| 目标设备 | `pci14c3,616`（MT7922 / RZ616），本机 `12:0:0`，BAR0 1 MiB |
| 主机 | macOS 26.7.3 (25G342)，`MacPro7,1`，AMD Ryzen 5 7500F |
| 硬件核心 | 完成：探测、WFSYS 复位、WFDMA 六环、patch+RAM 固件下载、MAC 初始化、sniffer 模式、BSS/OMAC/STA 记录、调谐、TXD/RXD |
| 本机测试 | **215 项检查全通过**（含用真实固件做的解析验证） |
| kext | 编译 + 链接通过，353 个导入符号全部可解析 |
| 真机运行 | **已跑通**：固件启动、射频调谐、收发 802.11 原始帧 |
| 实测收帧 | 1 分钟内 beacon 2576 条、mgmt 5209、data 1223、ctrl 15573（信道 40/80，-44 dBm） |
| 关联（开放网络） | 完成：auth + assoc 状态机、BSS/对端 STA 记录、802.3↔802.11 转换 |
| macOS 接口 | `IOEthernetController` 路径（IO80211 被 SDK 版本卡住，见 docs/MILESTONE2.md） |
| WPA2 / AWDL | 未开始（四次握手、固件装密钥、软件 CCMP） |

### 一个关键坑（已解决）

第一版能收到数据帧和控制帧，但**管理帧一条都收不到**（beacon 恒为 0）。原因不是解析错位、不是 RFCR
过滤，而是缺了固件的 **sniffer 模式**：mt7921 只有在 `MCU_UNI_CMD_SNIFFER`（0x24）打开后，才会把
管理帧交给主机。上游 `mt7921_mcu_set_sniffer()` + `mt7921_mcu_config_sniffer()` 两步，加上清掉
`MT_WF_RFCR_DROP_OTHER_BEACON`，缺一不可。mtkradio 没做过这一步——它能跑 AWDL 是因为 AirDrop 的
Action 帧是组播寻址的管理帧，能绕过该限制，但被动收 beacon 不行。

## 构建

不需要 Xcode，也不需要 KDK —— CommandLineTools 的 SDK 里内核头是完整的，只要编译时定义
`KERNEL`（`IOPCIDevice.h` 的 DriverKit 分支在 `#if !KERNEL` 里）。

```bash
make test     # 编译并运行 194 项主机测试，不需要任何硬件
make kext     # 产出 MT79.kext（固件会内嵌进二进制）
```

`make kext` 的输出：

```
MT79.kext/Contents/MacOS/MT79                     Mach-O 64-bit kext bundle x86_64
MT79.kext/Contents/Resources/firmware/*.bin       随包固件（仅供核对）
```

固件通过 `scripts/embed_firmware.py` 编进二进制（`build/gen/Mt79FirmwareBlob.cpp`）。
这样做是因为内核态读文件需要 VFS 私有头，CLT SDK 不带；内嵌后 kext 自包含、无外部依赖。

## 加载

这台机器（macOS 26 + 密封根卷）**不能运行时加载**：`kmutil load` 会报 `requires a reboot`，而
`kmutil install --update-all` 重建辅助内核集合时被 `Read-only file system` 拒绝。黑苹果的正路是
**OpenCore 注入**，已经做好：

- kext 在 `EFI/OC/Kexts/MT79.kext`
- `config.plist` 的 `Kernel > Add` 末尾新增了 `MT79.kext`（`Enabled=true`，`Arch=Any`）
- 改之前的配置备份在 `EFI/OC/config.plist.before-mt79-*`，项目目录里也有一份

重启后校验：

```bash
./scripts/postboot_check.sh
```

它会依次报告 kext 是否加载、IOKit 实例、`MT79*` 计数器、内核日志，并给出 PASS/FAIL 判决。

### 出不来怎么办

`start()` 里有一道安全阀：boot-args 加 `mt79=0` 后驱动一行硬件都不碰。但更直接的做法是：

1. 从 Windows（本机 disk0 上有一套）或另一台 Mac 挂载 EFI 分区；
2. 把 `EFI/OC/config.plist` 换回 `config.plist.before-mt79-*`，或把 `Kernel > Add` 里
   `MT79.kext` 的 `Enabled` 改成 `false`；
3. 也可以直接删掉 `EFI/OC/Kexts/MT79.kext`。

不注入时，这张网卡对系统而言就是一块没人管的 PCI 设备，跟现在一样。

## 目录

```
src/core/      平台无关的硬件核心（无 STL、无 IOKit、无浮点）
  mt79_regs.h    寄存器 / 描述符 / MCU 头 / 固件格式（来自 mtkradio）
  mt79_hal.h     唯一的平台接口：MMIO、DMA、时间、日志
  mt79_ring.*    WFDMA 环：描述符编码、门铃、多描述符重组
  mt79_fw.*      固件镜像解析（patch 大端头 + RAM 小端区域表）
  mt79_mcu.*     MCU 消息编码（legacy / UNI）与响应解析
  mt79_txrx.*    TXD/TXP 构造、RXD 解析（分组链、RCPI、带宽/MCS）
  mt79_dev.*     状态机：探测 → 复位 → 环 → 固件 → MAC → 调谐 → 收发
src/kext/      macOS 胶水：IOPCIDevice、BAR0、DMA 竞技场、定时器、IOLog
tests/         主机测试 + 寄存器级 MT7922 假设备模型
scripts/       固件内嵌、符号解析校验
docs/          架构与测试说明
```

## 与参考实现的差异（有意为之）

1. **没有 STL**。mtkradio 用 `std::vector`/`std::string`，内核里没有；全部改为定长缓冲与调用方提供内存。
2. **轮询而非中断**。里程碑 1 不注册 MSI，从工作环里读描述符 DDONE 位（10 ms 一次）。
   省掉中断生命周期与竞态，代价是延迟。里程碑 2 接 IO80211 前换成 MSI + 中断合并。
3. **单块 DMA 竞技场**。一块 6 MiB、物理连续、4 GiB 以下的 `IOBufferMemoryDescriptor`，内部 bump 分配；
   WFDMA 描述符只有 32 位缓冲指针，这条限制必须满足。
4. **固件内嵌**而不是运行时读文件（原因见上）。
5. **暂不做 split A-MSDU 重组与 Block Ack**。这两块是 AWDL 阶段（里程碑 3）的活；现在遇到就计数丢弃。

细节见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)，测试与真机检查清单见
[docs/TESTING.md](docs/TESTING.md)，里程碑 2（IO80211 接入）的准备与已知坑见
[docs/MILESTONE2.md](docs/MILESTONE2.md)。

> 本目录是 `ForbiddenItlwm-mtk` 仓库的子项目。固件 blob 不入库，构建前跑
> `scripts/fetch_firmware.sh`。

## 许可证

GPL-2.0-only。寄存器序列与描述符定义源自 Linux `mt76` 与 mtkradio（同为 GPL-2.0）。
