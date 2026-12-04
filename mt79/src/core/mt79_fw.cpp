// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_fw.h"

namespace mt79 {

namespace {

bool fail(Str *err, const char *msg) {
  if (err) {
    err->reset();
    err->add(msg);
  }
  return false;
}

} // namespace

uint32_t fw_patch_region_count(const FwImage &fw, Str *err) {
  if (fw.data == nullptr || fw.len < sizeof(Mt79PatchHdr)) {
    fail(err, "patch image too small for its header");
    return 0;
  }
  const auto *hdr = reinterpret_cast<const Mt79PatchHdr *>(fw.data);
  const uint32_t n = bswap32(hdr->desc.n_region);
  const uint64_t need = sizeof(Mt79PatchHdr) + static_cast<uint64_t>(n) * sizeof(Mt79PatchSec);
  if (n == 0 || need > fw.len) {
    fail(err, "patch region table does not fit in the image");
    return 0;
  }
  return n;
}

bool fw_patch_region(const FwImage &fw, uint32_t index, FwRegion *out, Str *err) {
  const uint32_t n = fw_patch_region_count(fw, err);
  if (n == 0 || index >= n || out == nullptr) return false;

  const auto *sec = reinterpret_cast<const Mt79PatchSec *>(fw.data + sizeof(Mt79PatchHdr) +
                                                           index * sizeof(Mt79PatchSec));
  const uint32_t type = bswap32(sec->type);
  if ((type & PATCH_SEC_TYPE_MASK) != PATCH_SEC_TYPE_INFO) {
    fail(err, "unsupported patch section type (not a plain info section)");
    return false;
  }

  const uint32_t addr = bswap32(sec->addr);
  const uint32_t len = bswap32(sec->len);
  const uint32_t offs = bswap32(sec->offs);
  const uint32_t sec_info = bswap32(sec->sec_key_idx);

  if (len == 0 || static_cast<uint64_t>(offs) + len > fw.len) {
    fail(err, "patch section payload out of bounds");
    return false;
  }

  uint32_t mode = DL_MODE_NEED_RSP;
  if (sec_info != PATCH_SEC_NOT_SUPPORT) {
    const uint32_t enc = field_get(PATCH_SEC_ENC_TYPE_MASK, sec_info);
    if (enc == PATCH_SEC_ENC_TYPE_AES) {
      mode |= DL_MODE_ENCRYPT |
              (field_prep(DL_MODE_KEY_IDX, sec_info & PATCH_SEC_ENC_AES_KEY_MASK) &
               DL_MODE_KEY_IDX) |
              DL_MODE_RESET_SEC_IV;
    } else if (enc == PATCH_SEC_ENC_TYPE_SCRAMBLE) {
      mode |= DL_MODE_ENCRYPT | DL_CONFIG_ENCRY_MODE_SEL | DL_MODE_RESET_SEC_IV;
    }
  }

  out->addr = addr;
  out->len = len;
  out->offset = offs;
  out->mode = mode;
  out->download = true;
  out->override_addr = false;
  return true;
}

namespace {

const Mt79FwTrailer *ram_trailer(const FwImage &fw) {
  if (fw.data == nullptr || fw.len < sizeof(Mt79FwTrailer)) return nullptr;
  return reinterpret_cast<const Mt79FwTrailer *>(fw.data + fw.len - sizeof(Mt79FwTrailer));
}

} // namespace

uint32_t fw_ram_region_count(const FwImage &fw, Str *err) {
  const Mt79FwTrailer *hdr = ram_trailer(fw);
  if (hdr == nullptr) {
    fail(err, "RAM firmware too small for its trailer");
    return 0;
  }
  const uint32_t n = hdr->n_region;
  const uint64_t need = sizeof(Mt79FwTrailer) + static_cast<uint64_t>(n) * sizeof(Mt79FwRegion);
  if (n == 0 || need > fw.len) {
    fail(err, "RAM region table does not fit in the image");
    return 0;
  }
  return n;
}

bool fw_ram_region(const FwImage &fw, uint32_t index, FwRegion *out, Str *err) {
  const uint32_t n = fw_ram_region_count(fw, err);
  if (n == 0 || index >= n || out == nullptr) return false;

  const Mt79FwTrailer *hdr = ram_trailer(fw);
  /* Regions sit immediately before the trailer, in image order. */
  const auto *reg = reinterpret_cast<const Mt79FwRegion *>(
      reinterpret_cast<const uint8_t *>(hdr) -
      static_cast<long>((n - index) * sizeof(Mt79FwRegion)));

  const uint32_t addr = reg->addr;
  const uint32_t len = reg->len;

  uint32_t offset = 0;
  for (uint32_t i = 0; i < index; i++) {
    const auto *prev = reinterpret_cast<const Mt79FwRegion *>(
        reinterpret_cast<const uint8_t *>(hdr) -
        static_cast<long>((n - i) * sizeof(Mt79FwRegion)));
    offset += prev->len;
  }
  if (static_cast<uint64_t>(offset) + len > fw.len) {
    fail(err, "RAM region payload out of bounds");
    return false;
  }

  const uint8_t feature = reg->feature_set;
  uint32_t mode = DL_MODE_NEED_RSP;
  if (feature & FW_FEATURE_SET_ENCRYPT) {
    mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV |
            field_prep(DL_MODE_KEY_IDX, field_get(FW_FEATURE_SET_KEY_IDX, feature));
  }
  if (feature & FW_FEATURE_ENCRY_MODE) mode |= DL_CONFIG_ENCRY_MODE_SEL;

  out->addr = addr;
  out->len = len;
  out->offset = offset;
  out->mode = mode;
  out->download = (feature & FW_FEATURE_NON_DL) == 0;
  out->override_addr = (feature & FW_FEATURE_OVERRIDE_ADDR) != 0;
  return true;
}

void fw_describe(const FwImage &fw, const char *what, Str *out) {
  out->reset();
  out->add(what);
  out->add(": ");
  out->dec(fw.len);
  out->add(" bytes");
  if (fw.data == nullptr) return;

  if (what != nullptr && what[0] == 'R') {
    const Mt79FwTrailer *hdr = ram_trailer(fw);
    if (hdr == nullptr) return;
    out->add(", ");
    out->dec(hdr->n_region);
    out->add(" regions, ver ");
    for (int i = 0; i < 10; i++) {
      const char c = hdr->fw_ver[i];
      if (c == '\0') break;
      out->ch((c >= 0x20 && c < 0x7f) ? c : '.');
    }
  } else if (fw.len >= sizeof(Mt79PatchHdr)) {
    const auto *hdr = reinterpret_cast<const Mt79PatchHdr *>(fw.data);
    out->add(", ");
    out->dec(bswap32(hdr->desc.n_region));
    out->add(" regions, built ");
    for (int i = 0; i < 16; i++) {
      const char c = hdr->build_date[i];
      if (c == '\0') break;
      out->ch((c >= 0x20 && c < 0x7f) ? c : '.');
    }
  }
}

} // namespace mt79
