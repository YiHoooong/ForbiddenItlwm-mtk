# 测试

## 主机测试（不需要硬件）

```bash
make test
# 259 checks, 0 failures
```

测试跑在 `tests/fake_device.cpp` 的**寄存器级 MT7922 模型**上。模型只通过寄存器接口与核心交互：
测试从不直接读写核心内部状态。它实现的行为：

- BAR0 寄存器堆 + L1 重映射窗口（`HIF_REMAP_L1` 低 16 位选块，与 mt76 一致）；
- 芯片 ID / 版本；WFSYS 复位后自动置 `INIT_DONE`；LPCTL 自动清 `OWN_SYNC`；
- 门铃驱动：写 TX 环 CPU index 时遍历描述符，处理 MCU 命令并把响应投回 MCU RX 环
  （固件运行前用 ring 0，运行后用 ring 4），同时给描述符回写 `DMA_DONE`；
- 固件下载全流程：patch 信号量（GET/RELEASE 各自的返回码）、`INIT_DOWNLOAD`、scatter、
  `PATCH_FINISH`、`FW_START`（置 MISC=0x3）；
- TX 数据环：通过 TXP 里的物理地址把发出的帧读回来，供断言；
- RX 注入：往 RX 数据环写一条带 RXD 的记录；
- `stall_tx`：拒绝回收描述符，用来测环满背压。

### 覆盖了什么

| 组 | 内容 |
|---|---|
| 布局 | 描述符 16 B、MCU TXD 64/48 B、RXD 36 B、TXP 32 B、patch 头 96 B、区域表 64/40/36 B、各 MCU 载荷结构大小 |
| 位域 | `field_prep/get` 往返、`GENMASK(31,25)`、`bswap32` |
| 信道 | 中心频点（149/80→155、36/40→38）、SCO、带宽码、OFDM/HT/VHT 速率编码、802.11 头长 |
| MCU | legacy 与 UNI 两种 TXD 编码（总长、Q_IDX、pq_id、cid、seq、option）、下载命令选择、UNI 状态解析、信道域表 |
| 固件 | 合成 patch/RAM 镜像的解析、越界拒绝；**真实 MT7922 固件**（1 个 patch 段 137 472 B，6 个 RAM 区域 1 233 840 B） |
| TX | TXD 各字段（字节数、头长、队列、多播、NO_ACK、序列号、速率）、TXP 指针/长度/标记位 |
| RX | 正常帧、RSSI 换算、FCS 错误丢弃、非数据包类型丢弃、长度越界丢弃 |
| 启动 | 完整 bring-up：chip_id、固件标志、MAC 派生、信道、固件块数/字节数、MCU 命令数、信号量次数、日志关键字 |
| 数据面 | 发送→模型回收→内容比对；注入 beacon→poll 收到→内容与计数比对；切信道→`CHANNEL_SWITCH` 下发；2.4 GHz 强制 20 MHz |
| 背压 | 环满时拒绝、`tx_full` 计数、硬件追平后恢复发送 |

### 关于真实固件

`tests/test_core.cpp` 会尝试读 `firmware/WIFI_MT7922_*.bin`。文件在就解析并打印区域表，
不在就跳过（不判失败）。区域表来自真实镜像，比合成数据更能证明 patch/RAM 解析没写错：

```
patch: 1 regions, 137632 bytes
  region 0: addr=0x0091b000 len=341904 download=1   ← RAM
  ...
region 5: addr=0x00000000 len=478368 download=0
```

## 在线调试（mt79ctl）

驱动带一个用户态控制通道，用来回答「寄存器真实值是什么」「计数到底怎么变」这类问题——
不必为了一个假设重启机器：

```bash
make ctl                      # 产出 build/mt79ctl
./build/mt79ctl stats         # 全部计数 + 首条 RXD/帧头十六进制
./build/mt79ctl rd 820e5000   # 读 RFCR（地址用 mt79_regs.h 里的物理地址）
./build/mt79ctl wr 820e5000 0 # 写并回读
./build/mt79ctl ch 157 20     # 在线换信道
./build/mt79ctl scan 400      # 在线扫描
./build/mt79ctl filters 0     # 在线清 / 恢复 RX 过滤
```

它把 `MT79ChipId`、`MT79Beacons`、`MT79Scan`、`MT79FcHist` 等也同时发布在 IORegistry 里，
`ioreg -w0 -rc com_mt79_driver` 就能看。

## kext 静态校验

```bash
make kext
./scripts/check_symbols.sh
# imports: 305 (3 from IOPCIFamily, 302 checked against the kernel)
# OK: every kernel symbol resolves
```

这一步把 kext 的未定义符号与 `/System/Library/Kernels/kernel` 的导出表做差集。
它抓出过两个真实问题：`IOPCIDevice` 的符号不在内核里（在 `com.apple.iokit.IOPCIFamily`，
必须在 `OSBundleLibraries` 声明）；KPI 库版本号是 `25.6.0` 而不是 `26.0.0`。

## 真机检查清单

第一次加载前：**准备好能启动的 EFI 备份**。加载会让驱动真正接管网卡。

```bash
sudo chown -R root:wheel MT79.kext
sudo kmutil load -p MT79.kext
log show --last 2m --predicate 'eventMessage CONTAINS "MT79"' --style compact
```

按顺序看这几条：

| 日志 | 含义 | 失败时看什么 |
|---|---|---|
| `BAR0 mapped, 1048576 bytes` | BAR0 映射成功 | provider 不是 IOPCIDevice / PCI 匹配没命中 |
| `DMA arena 6291456 bytes, physical 0x...` | 拿到 4 GiB 以下连续内存 | `not contiguous`：系统内存碎片，重启再试 |
| `embedded firmware patch=... ram=...` | 固件在二进制里 | 空值说明编 kext 时 `firmware/` 没放 blob |
| `chip_id=0x7922` | L1 重映射通、拿到了驱动所有权 | 0x0000/0xffffffff：driver own 或 BAR 映射有问题 |
| `downloading ROM patch, N regions` | patch 段数解析正确 | 段数为 0：镜像不是 MT7922 的 |
| `firmware running, MISC=0x...3` | MCU 固件跑起来了 | 停在 `timeout waiting for FW N9 ready`：scatter 或 FW_START 失败 |
| `bring-up complete: chip=0x7922 channel=149/80MHz` | MAC 初始化 + 调谐完成 | 前面哪一步失败会直接被点名 |
| `poll=... beacons=N` | 在 149/80 上收到 beacon | beacons 一直 0：RFCR 过滤、信道不对、或设备没收到信道 |

`ioreg -l -w0 -c com_mt79_driver | grep MT79` 能看到 `MT79Beacons`、`MT79RxOk`、`MT79TxOk`、
`MT79McuFailed` 等计数，每 256 次轮询刷新一次。

## 常见故障

| 现象 | 原因 | 处理 |
|---|---|---|
| `kmutil load` 报 `code signature invalid` | 签名/SIP | 本机已关闭 kext 签名；若在别的机器，需 `csrutil` 放开或 OpenCore 注入 |
| 报 `library kext ... not found` | KPI 版本号不对 | 用 `PlistBuddy -c "Print :CFBundleVersion" /System/Library/Extensions/System.kext/PlugIns/*/Info.plist` 核对 |
| 报 `can't find symbol __ZN11IOPCIDevice...` | 漏了 `com.apple.iokit.IOPCIFamily` | 加进 `OSBundleLibraries`，跑 `check_symbols.sh` |
| 加载后无日志 | probe 没命中 | `ioreg -rc IOPCIDevice -l \| grep 14c3` 确认设备在；检查 `IOPCIPrimaryMatch` |
| `WFDMA failed to go idle` | 之前有别的驱动留了状态 | 冷启动一次；或先跑固件级复位（`hard_reset` 路径，尚未接进 kext） |
