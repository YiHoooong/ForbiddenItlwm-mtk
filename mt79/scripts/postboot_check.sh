#!/bin/bash
# Post-boot check for MT79: is the kext loaded, did the card come up, is it
# receiving frames? Run after rebooting with the kext injected via OpenCore.
set -u

echo "==== 1. 系统 ===="
sw_vers -productVersion
uname -m

echo
echo "==== 2. kext 是否被内核加载 ===="
if kmutil showloaded 2>/dev/null | grep -q mt79; then
  kmutil showloaded | grep mt79
else
  echo "未加载。检查 OpenCore config.plist 的 Kernel > Add 里 MT79.kext 是否 Enabled"
fi

echo
echo "==== 3. IOKit 服务实例 ===="
if ioreg -l -w0 -c com_mt79_driver 2>/dev/null | head -1 | grep -q com_mt79_driver; then
  ioreg -w0 -rc com_mt79_driver | grep -E "MT79[A-Za-z]+" | head -20
else
  echo "没有 com_mt79_driver 实例（probe 未命中或 start 失败，看第 4 步日志）"
fi

echo
echo "==== 4. 内核日志（最近 10 分钟）===="
log show --last 10m --predicate 'eventMessage CONTAINS "MT79"' --style compact 2>/dev/null | tail -40

echo
echo "==== 5. 设备是否还在 ===="
ioreg -rc IOPCIDevice -l 2>/dev/null | grep -c "pci14c3,616"

echo
echo "==== 6. 判决 ===="
if log show --last 10m --predicate 'eventMessage CONTAINS "MT79: bring-up complete"' 2>/dev/null | grep -q "bring-up complete"; then
  echo "PASS: 硬件通路打通（固件启动 + 调谐完成）"
elif log show --last 10m --predicate 'eventMessage CONTAINS "MT79"' 2>/dev/null | grep -q "disabled by boot-arg"; then
  echo "SKIPPED: 被 mt79=0 禁用"
else
  echo "FAIL: 没看到 bring-up complete，按第 4 步日志定位到具体哪一步"
fi
