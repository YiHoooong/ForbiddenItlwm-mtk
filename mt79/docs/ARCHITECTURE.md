# 架构

## 为什么分成两层

把硬件核心写成不依赖 IOKit 的纯 C++（`src/core`），是这套代码能验证的前提：

- **可测**。`tests/` 里有一个寄存器级的 MT7922 模型，通过同一套 `Hal` 接口驱动。整条启动链
  （复位 → 环 → 固件 → MAC → 调谐 → 收发）在笔记本上就能跑完，不用真网卡、不用编 kext。
- **可移植**。同一个 `mt79_dev.cpp` 既能编进 kext，也能编成主机测试；将来要接 Linux/Windows 后端，
  只换 `Hal` 实现。
- **约束清晰**。内核里没有 STL、没有异常、没有浮点，也没有动态分配的自由；把这些约束放在核心层，
  写的时候就不会误用。

`Hal` 只有八个操作：

```cpp
struct Hal {
  void *ctx;
  uint32_t (*read32)(void *, uint32_t bar_off);   // BAR0 偏移，已由核心翻译
  void     (*write32)(void *, uint32_t bar_off, uint32_t val);
  uint64_t (*monotonic_us)(void *);
  void     (*delay_us)(void *, uint32_t us);
  void     (*barrier)(void *);                    // 描述符写完到门铃之间
  bool     (*dma_alloc)(void *, uint32_t bytes, uint32_t align, DmaBlock *);
  void *   (*alloc)(void *, uint32_t bytes);
  void     (*dealloc)(void *, void *, uint32_t);
  void     (*log)(void *, const char *);
};
```

## 启动顺序（与 mtkradio 一一对应）

```
probe()
  driver_own()            LPCTL 读 OWN_SYNC==0 且 WFSYS_RST 有效则视为已持有；
                          否则写 CLR_OWN，500 ms 内等待 OWN_SYNC 清零
  l1_rr(MT_HW_CHIPID)     L1 重映射窗口读芯片 ID（0x7922 / 0x7961 / 0x7920）
wfsys_reset()
  clear WFSYS_SW_RST_B → 等 50 ms → set → 等 WFSYS_SW_INIT_DONE(bit4) → 等 50 ms
driver_own()              再取一次所有权
dma_init()
  dma_disable(force)      清 TX/RX DMA EN，等 busy 位归零，强制复位 DMASHDL/逻辑
  ring_init × 6           TX: data(256) fwdl(64) mcu(64)
                          RX: event(16) mcu_wa(128) data(512)
                          RX 只武装 count-1 个描述符，head = count-1
  dma_enable()            预取 (base,depth) × 14、RST_DTX_PTR=~0、GLO_CFG 置位、
                          TX/RX DMA EN、NEED_REINIT、三个 RX 环回踢
                          中断全掩（轮询方案）
load_firmware()
  LPCTL=CLR_OWN, SWDEF=normal, PM.L0S_DIS
  MISC 含 N9_ON → NIC_POWER_CTRL(1) 并等 FW_STATE==PWR_ON（否则视为 ROM 就绪）
  load_patch()            patch sem 申请 → 每个 section: INIT_DOWNLOAD + scatter(4 KiB)
                          → PATCH_FINISH → 释放 sem
  load_ram()              每个 region: INIT_DOWNLOAD + scatter → FW_START
  等 MISC N9_RDY；LPCTL 若仍锁 OWN_SYNC 则再清一次
mac_init()
  EFUSE_BUFFER_MODE → MAC_INIT_CTRL(enable, band0) → SET_CHAN_DOMAIN(2.4/5 GHz 表)
  MDP_DCR1.MAX_RX_LEN=1536(×8B=12 KiB)、关 DAMSDU/头转换
  DMA_DCR0_BAND0.MAX_RX_LEN=1536、关 RXD_G5
  MIB 空口计时开、ARB 解除 TX/RX disable、RFCR/RFCR1 设定过滤
mcu_set_sniffer(true)     MCU_UNI_CMD_SNIFFER(0x24) TLV tag 0：让固件把管理帧也交给主机。
                          不开这一步，beacon / probe / action 全部被固件吞掉
mcu_rxfilter_bitop(CLR,    mode=2（位图更新），清 MT_WF_RFCR_DROP_OTHER_BEACON
                   DROP_OTHER_BEACON)
set_address()
  DEV_INFO_ACTIVE(OMAC=本机 MAC) → BSS_INFO BASIC+QBSS(AWDL BSSID 00:25:00:ff:94:73)
  → BSS_INFO RLM(信道/中心频点/带宽/2x2) → STA_REC BASIC(广播, wcid 0) → EDCA
set_channel()
  换频段才发 SET_RX_PATH；总是发 CHANNEL_SWITCH；首次下发 SET_RX_FILTER
  开了 sniffer 就同步 mcu_config_sniffer(ch, bw)（TLV tag 1，ch_band 1=2.4G / 2=5G）
```

## 数据面

**发送**：帧拷进环上 4 KiB 页 → 在 `txwi` 里构造 32 B TXD + 32 B HW TXP（TXP 指向负载物理地址）
→ 描述符指向 `txwi`，长度 64 → 写 CPU index 门铃。TXD 里定死速率（OFDM/HT/VHT）、
管理帧走 ALTX 队列、置 `BA_DISABLE`（本阶段不做 A-MPDU）。

**接收**：`ring_rx_pop` 从 tail 取描述符，DDONE 置位则读出 `SD_LEN0`；单描述符直接拷贝，
跨描述符的（>4 KiB A-MSDU）在 12 KiB 重组缓冲里拼接；随后立刻重新武装该描述符并回踢。
`rx_parse` 处理 RXD 分组链（G1/G2/G3/G4/G5 的跳过与 PHY 信息偏移）、丢掉 FCS/长度错误、
按 `HDR_OFFSET` 去掉硬件补齐，输出帧指针 + 长度 + RCPI 换算的 dBm + 信道 + MCS/带宽。

## 偏差与理由

| 决定 | 参考实现 | 这里 | 理由 |
|---|---|---|---|
| 中断 | mtkradio 轮询（用户态没中断） | kext 也轮询，10 ms | 里程碑 1 先去掉中断生命周期与竞态；延迟换简单 |
| 中断使能寄存器 | 写 `0x2847fff5` / PCIe INT_EN=0xff | 全 0 | 没有 MSI handler 时开中断 = 中断风暴 |
| DMA | 每页 `AllocateUserPhysicalPages` | 单块 6 MiB 连续、<4 GiB | 内核里拿不到零散页的物理地址；WFDMA 要 32 位 |
| 固件来源 | 运行时读文件 | 编译期内嵌 | 内核读文件需要 VFS 私有头，SDK 不带 |
| 日志 | `std::string` 拼接 | 固定 224 字节 `Str` | 内核无 STL |
| BA / split A-MSDU | 完整实现 | 暂缺（计数丢弃） | 属于 AWDL 阶段；现在写上无法验证 |
| 监听模式 | mtkradio 未启用 | 启用 `MCU_UNI_CMD_SNIFFER` | 不启用则固件不上送任何管理帧（实测 beacon=0） |

## 里程碑 2 需要动的地方

1. `Mt79Driver` 从 `IOService` 改为 `IO80211Controller` 子类，注册 `IO80211Interface`，
   把 `poll()` 收到的帧送进 `inputPacket`，把上层 `outputPacket` 接到 `transmit()`。
2. 扫描：`set_channel()` 逐信道 + 收集 beacon/probe response → 组装 scan result。
3. 关联与四次握手：`STA_REC` 用真实 AP 的 BSSID/WCID，`WTBL` 写 HT/VHT 能力，密钥走
   `SET_KEY` MCU 命令（mtkradio 里尚未覆盖，需照 mt76 补）。
4. 中断：注册 MSI，`MT_WFDMA0_HOST_INT_ENA` 按环置位，workloop 里处理。
5. split A-MSDU 重组与 RX Block Ack（`STA_REC_BA`），这两个 AWDL 也要用。
