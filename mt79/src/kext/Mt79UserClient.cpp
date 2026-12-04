// SPDX-License-Identifier: GPL-2.0-only
#include "Mt79UserClient.hpp"

#define super IOUserClient
OSDefineMetaClassAndStructors(com_mt79_userclient, IOUserClient)

bool com_mt79_userclient::initWithTask(task_t owningTask, void *securityID, UInt32 type,
                                       OSDictionary *properties) {
  (void)securityID;
  (void)type;
  (void)properties;
  if (!super::initWithTask(owningTask, securityID, type)) return false;
  fTask = owningTask;
  return true;
}

bool com_mt79_userclient::start(IOService *provider) {
  fDriver = OSDynamicCast(com_mt79_driver, provider);
  if (fDriver == nullptr) return false;
  if (!super::start(provider)) return false;
  fOpened = true;
  return true;
}

void com_mt79_userclient::stop(IOService *provider) {
  super::stop(provider);
  fDriver = nullptr;
  fOpened = false;
}

IOReturn com_mt79_userclient::clientClose() {
  fOpened = false;
  terminate();
  return kIOReturnSuccess;
}

IOReturn com_mt79_userclient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                             IOExternalMethodDispatch *dispatch, OSObject *target,
                                             void *reference) {
  (void)dispatch;
  (void)target;
  (void)reference;

  if (fDriver == nullptr || !fOpened) return kIOReturnNotOpen;
  mt79::Device *dev = fDriver->device();
  if (dev == nullptr) return kIOReturnNotReady;

  IOLock *lock = fDriver->deviceLock();
  if (lock != nullptr) IOLockLock(lock);

  IOReturn ret = kIOReturnSuccess;

  switch (selector) {
    case MT79_UC_READ: {
      if (args->structureInputSize < sizeof(mt79_read_in) ||
          args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_read_in *>(args->structureInput);
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      out->value = dev->read_reg(in->addr);
      break;
    }
    case MT79_UC_WRITE: {
      if (args->structureInputSize < sizeof(mt79_write_in) ||
          args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_write_in *>(args->structureInput);
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      dev->write_reg(in->addr, in->value);
      out->value = dev->read_reg(in->addr); /* read-back so a no-op is visible */
      break;
    }
    case MT79_UC_CHANNEL: {
      if (args->structureInputSize < sizeof(mt79_channel_in) ||
          args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_channel_in *>(args->structureInput);
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      mt79::Str err;
      out->value = dev->set_channel(static_cast<uint8_t>(in->channel),
                                    static_cast<uint16_t>(in->width), &err)
                       ? 1
                       : 0;
      break;
    }
    case MT79_UC_SCAN: {
      if (args->structureInputSize < sizeof(mt79_scan_in)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_scan_in *>(args->structureInput);
      dev->begin_scan(in->dwell_ms, in->full != 0);
      break;
    }
    case MT79_UC_FILTERS: {
      if (args->structureInputSize < sizeof(mt79_filter_in)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_filter_in *>(args->structureInput);
      if (in->mode == 0) {
        dev->clear_rx_filters();
      } else {
        dev->apply_rx_filters();
      }
      break;
    }
    case MT79_UC_STATS: {
      if (args->structureOutputSize < sizeof(mt79_stats)) {
        ret = kIOReturnBadArgument;
        break;
      }
      auto *s = static_cast<mt79_stats *>(args->structureOutput);
      memset(s, 0, sizeof(*s));
      s->chip_id = dev->chip_id;
      s->hw_rev = dev->hw_rev;
      s->channel = dev->channel;
      s->width = dev->width_mhz;
      s->dma_running = dev->dma_running ? 1 : 0;
      s->fw_loaded = dev->fw_loaded ? 1 : 0;
      s->rx_path_set = dev->rx_path_set ? 1 : 0;
      s->filter_cleared = dev->diag_unfiltered ? 1 : 0;
      s->tx_ok = dev->stats.tx_ok;
      s->tx_full = dev->stats.tx_full;
      s->tx_drop = dev->stats.tx_drop;
      s->rx_ok = dev->stats.rx_ok;
      s->rx_bad = dev->stats.rx_bad;
      s->rx_beacons = dev->stats.rx_beacons;
      s->rx_mgmt = dev->stats.rx_mgmt;
      s->rx_data = dev->stats.rx_data_frames;
      s->rx_ctrl = dev->stats.rx_ctrl;
      s->rx_mcu_events = dev->stats.rx_mcu_events;
      s->mcu_sent = dev->stats.mcu_sent;
      s->mcu_failed = dev->stats.mcu_failed;
      s->last_fc = static_cast<uint32_t>(dev->last_fc0) |
                   (static_cast<uint32_t>(dev->last_fc1) << 8);
      s->last_len = dev->last_len;
      s->last_dbm = static_cast<uint32_t>(static_cast<uint8_t>(dev->last_dbm));
      s->last_ch = dev->last_ch;
      s->scan_active = dev->scan.active ? 1 : 0;
      s->scan_done = dev->scan.done ? 1 : 0;
      s->scan_count = dev->scan.count;
      memcpy(s->rxd_hex, dev->rxd_hex, sizeof(s->rxd_hex));
      memcpy(s->frm_hex, dev->frm_hex, sizeof(s->frm_hex));
      s->rxd_hex[sizeof(s->rxd_hex) - 1] = '\0';
      s->frm_hex[sizeof(s->frm_hex) - 1] = '\0';
      break;
    }
    case MT79_UC_FWDUMP: {
      if (args->structureOutputSize < sizeof(mt79_stats)) {
        ret = kIOReturnBadArgument;
        break;
      }
      auto *s = static_cast<mt79_stats *>(args->structureOutput);
      memset(s, 0, sizeof(*s));
      memcpy(s->rxd_hex, dev->rxd_hex, sizeof(s->rxd_hex));
      memcpy(s->frm_hex, dev->frm_hex, sizeof(s->frm_hex));
      break;
    }
    case MT79_UC_PROBE: {
      if (args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      out->value = dev->send_probe_request() ? 1 : 0;
      break;
    }
    case MT79_UC_SEND: {
      if (args->structureInputSize < sizeof(mt79_send_in) ||
          args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_send_in *>(args->structureInput);
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      if (in->len == 0 || in->len > sizeof(in->data)) {
        out->value = 0;
        break;
      }
      mt79::TxParams tp{};
      tp.rate_mbps = static_cast<uint8_t>(in->rate_mbps);
      tp.no_ack = (in->flags & 1u) != 0;
      out->value = dev->transmit_ex(in->data, in->len, tp, in->wcid) ? 1 : 0;
      break;
    }
    case MT79_UC_SNIFFER: {
      if (args->structureInputSize < sizeof(mt79_sniffer_in) ||
          args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_sniffer_in *>(args->structureInput);
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      out->value = dev->set_sniffer(in->enable != 0) ? 1 : 0;
      break;
    }
    case MT79_UC_BSS: {
      if (args->structureOutputSize < sizeof(mt79_bss_list)) {
        ret = kIOReturnBadArgument;
        break;
      }
      auto *list = static_cast<mt79_bss_list *>(args->structureOutput);
      memset(list, 0, sizeof(*list));
      list->capacity = MT79_IOCTL_MAX_BSS;
      const uint32_t n = (dev->bss.count < MT79_IOCTL_MAX_BSS) ? dev->bss.count
                                                               : MT79_IOCTL_MAX_BSS;
      list->count = n;
      for (uint32_t i = 0; i < n; i++) {
        const mt79::BssEntry &src = dev->bss.entries[i];
        mt79_bss_entry &dst = list->entries[i];
        memcpy(dst.bssid, src.bssid, 6);
        dst.ssid_len = src.ssid_len;
        memcpy(dst.ssid, src.ssid, sizeof(dst.ssid));
        dst.ssid[sizeof(dst.ssid) - 1] = '\0';
        dst.channel = src.channel;
        dst.rssi = src.rssi;
        dst.capability = src.capability;
        dst.privacy = src.privacy ? 1 : 0;
        dst.beacons = src.beacons;
      }
      break;
    }
    case MT79_UC_CONNECT: {
      if (args->structureInputSize < sizeof(mt79_connect_in) ||
          args->structureOutputSize < sizeof(mt79_u32_out)) {
        ret = kIOReturnBadArgument;
        break;
      }
      const auto *in = static_cast<const mt79_connect_in *>(args->structureInput);
      auto *out = static_cast<mt79_u32_out *>(args->structureOutput);
      const uint8_t n = (in->ssid_len > 32) ? 32 : in->ssid_len;
      mt79::Str err;
      out->value = dev->sta_connect(reinterpret_cast<const uint8_t *>(in->ssid), n, &err,
                                    (in->flags & 1u) != 0)
                       ? 1
                       : 0;
      if (out->value == 0) IOLog("MT79: connect failed: %s\n", err.c_str());
      break;
    }
    case MT79_UC_DISCONNECT: {
      dev->sta_disconnect();
      break;
    }
    case MT79_UC_STA: {
      if (args->structureOutputSize < sizeof(mt79_sta_info)) {
        ret = kIOReturnBadArgument;
        break;
      }
      auto *info = static_cast<mt79_sta_info *>(args->structureOutput);
      memset(info, 0, sizeof(*info));
      info->state = static_cast<uint32_t>(dev->sta.state);
      info->aid = dev->sta.aid;
      info->last_status = dev->sta.last_status;
      info->auth_sent = dev->sta.auth_sent;
      info->auth_rsp = dev->sta.auth_rsp;
      info->assoc_sent = dev->sta.assoc_sent;
      info->assoc_rsp = dev->sta.assoc_rsp;
      info->tx_data = dev->sta.tx_data;
      info->rx_data = dev->sta.rx_data;
      info->rssi = dev->sta.rssi;
      memcpy(info->bssid, dev->sta_cfg.bssid, 6);
      info->channel = dev->sta_cfg.channel;
      info->ssid_len = dev->sta_cfg.ssid_len;
      memcpy(info->ssid, dev->sta_cfg.ssid, sizeof(info->ssid));
      memcpy(info->last_err, dev->last_err, sizeof(info->last_err));
      info->last_err[sizeof(info->last_err) - 1] = '\0';
      break;
    }
    default:
      ret = kIOReturnUnsupported;
      break;
  }

  if (lock != nullptr) IOLockUnlock(lock);
  return ret;
}
