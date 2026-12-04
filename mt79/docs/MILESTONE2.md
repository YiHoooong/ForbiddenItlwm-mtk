# 里程碑 2：接入 IO80211

目标：把现在这张「能吃能发原始 802.11 帧」的网卡，注册成 macOS 认识的 Wi-Fi 接口。

## 已完成：第 1 步（头文件可用性已证明）

用参考工程 `include/Airport/` 里的私有头，在本机（CLT SDK、无 Xcode）**内核态编译通过**。
可复现脚本：`scripts/check_io80211_headers.sh`。

必需的编译宏：

```
-D__IO80211_TARGET=__MAC_26_0     # 头文件按版本裁剪，不定义会直接 #error
-DKERNEL=1 -D__KERNEL__=1 -DKERNEL_PRIVATE=1
-DAIRPORT -DAIRPORT_WCL -DAIRPORT_VTD
-DIO80211FAMILY_V2 -DIEEE80211_STA_ONLY
-std=c++14                       # 参考工程用 14，不是 17
```

### 坑：不要定义 `__PRIVATE_SPI__`

`IO80211Controller.h` 里有：

```cpp
#ifdef __PRIVATE_SPI__
    virtual IOReturn outputStart(IONetworkInterface *, UInt) APPLE_KEXT_OVERRIDE;
#endif
```

`outputStart` 是 `IONetworkController` 的私有 SPI。CLT SDK 的
`Kernel.framework/Headers/IOKit/network/IONetworkController.h` 里**没有这个声明**（被裁剪），
KDK 的 `PrivateHeaders` 里也没有（本机 KDK 只带内核和 dSYM）。所以一旦定义 `__PRIVATE_SPI__`，
编译器会报 `'outputStart' marked 'override' but does not override any member functions`。

不能靠「在子类里补声明」绕过：那会**多加一个虚表槽**，系统按真实 vtable 调用时直接跑飞。
正确做法是这条路先不定义该宏（`outputStart` 属于收包主干，接数据面时再解决——那时需要真正的
Xcode SDK 或私有头）。

## 第 2 步尝试：vtable 对不上（已回退到编译开关后）

把控制器改成 `IO80211Controller` 子类、`createInterface()` 返回 `IO80211Interface`、
`attachInterface()` + `registerService()`，编译链接都通过。但内核在加载集合时拒绝了：

```
Malformed vtable.  Super class '__ZTV17IO80211Controller' has 463 entries
                   vs subclass '__ZTV15com_mt79_driver' with 457 entries
```

**根因不是代码写错，是本机 SDK 比系统旧**：

| | 版本 |
|---|---|
| 本机 SDK | `MacOSX26.5.sdk`（CommandLineTools） |
| 运行系统 | macOS **26.7.3**（Darwin 25.6.0） |

26.5 → 26.7.3 之间 IO80211Family 多了 **6 个虚函数**。这也解释了前面 `outputStart` 找不到声明——
同一类「私有基类方法没进 SDK 头」。用旧头编译，虚表天生短 6 格；在子类里硬塞 6 个哑虚函数
虽然能让计数对上，但系统调用那 6 个真方法时会跳到我们的哑函数上，属于定时炸弹。

好消息：内核拒绝得很干净（**没有 panic**），只是不加载。

**处理方式**：加了编译开关，默认关闭 IO80211 路径，保证 kext 能加载：

```bash
make kext              # 默认：里程碑 1 的行为（可加载）
make kext IO80211=1    # 启用 IO80211 子类，需要匹配的 SDK
```

**解锁条件**：装 Xcode 26.7.x（或任何提供 26.7.x 版 `Kernel.framework` 私有头的 SDK），
让 `IONetworkController` / `IO80211Controller` 的虚表与运行系统一致，再打开 `IO80211=1`。

## 第 3 步：改走 IOEthernetController（当前路线）

IO80211 被 SDK 版本卡住之后，换了一条**公开 API** 的路：`IOEthernetController`。

验证方式很关键：**vtable 不匹配在 `kmutil load` 阶段就会报错，不需要重启**。同样一个子类，
IO80211 版本报 `Malformed vtable`，而 `IOEthernetController` 版本只报 `requires a reboot`
（即通过了 vtable 与依赖检查）。所以这条路不需要匹配的 SDK。

代价：macOS 把这块卡当成**有线口**（不会出现在 Wi-Fi 菜单里，没有 Airport 的扫描 UI）。
收益：数据通路今天就能通，DHCP/IP 都正常。

已实现：

| 部分 | 内容 |
|---|---|
| 扫描 | `scanfull`：遍历 11 个信道收集 BSS，结束回到服务信道；`aps` 列出 SSID/BSSID/RSSI/加密 |
| 认证 | 开放系统 auth（algo 0, seq 1）→ 解析 auth response |
| 关联 | assoc request（SSID + 速率 + DS）→ 解析 assoc response 取 AID |
| 固件 | 关联成功后重下发 BSS basic + RLM + 对端 STA_REC（wcid 1） |
| 数据面 | 802.3 → 802.11（ToDS + LLC/SNAP）；FromDS → 802.3；QoS 头兼容 |
| 接口 | `IOEthernetInterface` + `outputPacket` / `inputPacket`，链路状态跟关联状态走 |

**未实现：WPA2**。当前只能连开放网络；加密网络需要四次握手 + 固件装密钥 + 软件 CCMP。

## 需要实现的纯虚函数

`IO80211Controller` 有 69 个 virtual，其中 5 个是纯虚：

| 方法 | 打算怎么实现 |
|---|---|
| `apple80211Request(unsigned int, int, IO80211Interface*, void*)` | 先返回 `kIOReturnUnsupported`，再按 `SIOCSA80211/SIOCGA80211` 子命令逐个填（scan、channel、ssid…） |
| `stopDMA()` | 调 `Device::shutdown()` |
| `hardwareOutputQueueDepth(IO80211Interface*)` | 返回 TX 环空闲槽位数 |
| `performCountryCodeOperation(...)` | 先返回 0（国家码目前由 MCU chan domain 固定成 US） |
| `enableFeature(...)` | 先返回 unsupported |

## 后续步骤

1. **控制器骨架**：`com_mt79_driver` 从 `IOService` 改为 `IO80211Controller` 子类，
   在 `start()` 里 `createInterface()` + `registerService()`，目标是在
   `ioreg -c IO80211Interface` 里看到实例、系统设置里出现 Wi-Fi 项（此时连不上是正常的）。
2. **链接依赖**：`Info.plist` 加 `com.apple.iokit.IO80211Family`；符号校验脚本里把它加入
   与 `IOPCIFamily` 同样的白名单（这两个 kext 的二进制只在启动内核集合里，`nm` 看不到）。
3. **扫描**：改用固件 scan（`MCU_UNI_CMD_SCAN_REQ` = 0x16）拿结构化结果，
   替代现在自己扫信道 + 数 beacon 的做法。
4. **关联 + 四次握手**：`STA_REC` 换成真实 AP 的 BSSID/WCID，WTBL 写 HT/VHT 能力，
   密钥走 MCU `SET_KEY`（mtkradio 未覆盖，需照 mt76 补）。
5. **数据面**：`outputPacket` → `transmit_ex()`；RX → `inputPacket`。
   这一步需要 `outputStart`，也就是上面那个私有头问题必须先解决。

## 风险

- IO80211 是私有 API，**每个 macOS 大版本都要重新对表**（这正是 ForbiddenItlwm 要维护多套 kext 的原因）。
  头文件取自参考工程，对应 macOS 26.x，与本机 26.7.3 匹配。
- 一旦接入 IO80211，`start()` 失败可能导致系统设置里出现「Wi-Fi 硬件未安装」的状态，
  调试时要有回退路径（OpenCore 里把该注入项 `Enabled=false` 即可）。
