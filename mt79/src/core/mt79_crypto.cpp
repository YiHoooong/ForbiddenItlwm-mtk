// SPDX-License-Identifier: GPL-2.0-only
#include "mt79_crypto.h"

#include <string.h>

namespace mt79 {
namespace crypto {

namespace {

inline uint32_t rotl32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

void sha1_block(uint32_t h[5], const uint8_t *p) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    w[i] = (static_cast<uint32_t>(p[i * 4]) << 24) | (static_cast<uint32_t>(p[i * 4 + 1]) << 16) |
           (static_cast<uint32_t>(p[i * 4 + 2]) << 8) | static_cast<uint32_t>(p[i * 4 + 3]);
  }
  for (int i = 16; i < 80; i++) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | ((~b) & d);
      k = 0x5a827999u;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ed9eba1u;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8f1bbcdcu;
    } else {
      f = b ^ c ^ d;
      k = 0xca62c1d6u;
    }
    const uint32_t t = rotl32(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rotl32(b, 30);
    b = a;
    a = t;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
  h[4] += e;
}

/* ---- AES-128 ------------------------------------------------------------- */

const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

const uint8_t kInvSbox[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d};

inline uint8_t xtime(uint8_t v) { return static_cast<uint8_t>((v << 1) ^ ((v >> 7) * 0x1b)); }

inline uint8_t gmul(uint8_t a, uint8_t b) {
  uint8_t p = 0;
  for (int i = 0; i < 8; i++) {
    if (b & 1) p ^= a;
    const uint8_t hi = static_cast<uint8_t>(a & 0x80);
    a = static_cast<uint8_t>(a << 1);
    if (hi) a ^= 0x1b;
    b = static_cast<uint8_t>(b >> 1);
  }
  return p;
}

void aes128_expand(const uint8_t key[16], uint8_t rk[176]) {
  memcpy(rk, key, 16);
  uint8_t rcon = 1;
  for (int i = 16; i < 176; i += 4) {
    uint8_t t[4];
    memcpy(t, rk + i - 4, 4);
    if ((i % 16) == 0) {
      const uint8_t tmp = t[0];
      t[0] = static_cast<uint8_t>(kSbox[t[1]] ^ rcon);
      t[1] = kSbox[t[2]];
      t[2] = kSbox[t[3]];
      t[3] = kSbox[tmp];
      rcon = xtime(rcon);
    }
    for (int j = 0; j < 4; j++) rk[i + j] = static_cast<uint8_t>(rk[i - 16 + j] ^ t[j]);
  }
}

void add_round_key(uint8_t s[16], const uint8_t *rk) {
  for (int i = 0; i < 16; i++) s[i] ^= rk[i];
}

void aes128_encrypt_raw(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
  uint8_t s[16];
  memcpy(s, in, 16);
  add_round_key(s, rk);
  for (int round = 1; round <= 10; round++) {
    for (int i = 0; i < 16; i++) s[i] = kSbox[s[i]];
    /* ShiftRows: the state is column-major (s[col*4 + row]). */
    uint8_t t;
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
    if (round != 10) {
      for (int c = 0; c < 4; c++) {
        uint8_t *col = s + c * 4;
        const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        col[0] = static_cast<uint8_t>(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
        col[1] = static_cast<uint8_t>(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
        col[2] = static_cast<uint8_t>(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
        col[3] = static_cast<uint8_t>((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
      }
    }
    add_round_key(s, rk + round * 16);
  }
  memcpy(out, s, 16);
}

void aes128_decrypt_raw(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
  uint8_t s[16];
  memcpy(s, in, 16);
  add_round_key(s, rk + 160);
  for (int round = 9; round >= 0; round--) {
    uint8_t t;
    t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
    for (int i = 0; i < 16; i++) s[i] = kInvSbox[s[i]];
    add_round_key(s, rk + round * 16);
    if (round != 0) {
      for (int c = 0; c < 4; c++) {
        uint8_t *col = s + c * 4;
        const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        col[0] = static_cast<uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
        col[1] = static_cast<uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
        col[2] = static_cast<uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
        col[3] = static_cast<uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
      }
    }
  }
  memcpy(out, s, 16);
}

} // namespace

/* ---- SHA-1 --------------------------------------------------------------- */

void Sha1::init() {
  h[0] = 0x67452301u;
  h[1] = 0xefcdab89u;
  h[2] = 0x98badcfeu;
  h[3] = 0x10325476u;
  h[4] = 0xc3d2e1f0u;
  total = 0;
  used = 0;
}

void Sha1::update(const void *data, uint32_t len) {
  const uint8_t *p = static_cast<const uint8_t *>(data);
  total += len;
  while (len > 0) {
    const uint32_t take = (64 - used < len) ? (64 - used) : len;
    memcpy(block + used, p, take);
    used += take;
    p += take;
    len -= take;
    if (used == 64) {
      sha1_block(h, block);
      used = 0;
    }
  }
}

void Sha1::final(uint8_t out[20]) {
  const uint64_t bits = total * 8;
  uint8_t pad[72];
  const uint32_t pad_len = (used < 56) ? (56 - used) : (120 - used);
  memset(pad, 0, sizeof(pad));
  pad[0] = 0x80;
  update(pad, pad_len);

  uint8_t len_be[8];
  for (int i = 0; i < 8; i++) len_be[i] = static_cast<uint8_t>(bits >> (56 - i * 8));
  update(len_be, 8);

  for (int i = 0; i < 5; i++) {
    out[i * 4] = static_cast<uint8_t>(h[i] >> 24);
    out[i * 4 + 1] = static_cast<uint8_t>(h[i] >> 16);
    out[i * 4 + 2] = static_cast<uint8_t>(h[i] >> 8);
    out[i * 4 + 3] = static_cast<uint8_t>(h[i]);
  }
}

void sha1(const void *data, uint32_t len, uint8_t out[20]) {
  Sha1 s;
  s.init();
  s.update(data, len);
  s.final(out);
}

void hmac_sha1(const uint8_t *key, uint32_t key_len, const uint8_t *data, uint32_t data_len,
               uint8_t out[20]) {
  uint8_t k[64];
  memset(k, 0, sizeof(k));
  if (key_len > 64) {
    sha1(key, key_len, k);
  } else if (key_len > 0) {
    memcpy(k, key, key_len);
  }

  uint8_t pad[64];
  for (int i = 0; i < 64; i++) pad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
  Sha1 inner;
  inner.init();
  inner.update(pad, 64);
  inner.update(data, data_len);
  uint8_t digest[20];
  inner.final(digest);

  for (int i = 0; i < 64; i++) pad[i] = static_cast<uint8_t>(k[i] ^ 0x5c);
  Sha1 outer;
  outer.init();
  outer.update(pad, 64);
  outer.update(digest, 20);
  outer.final(out);
}

void pbkdf2_sha1(const uint8_t *pass, uint32_t pass_len, const uint8_t *salt, uint32_t salt_len,
                 uint32_t iterations, uint8_t *out, uint32_t out_len) {
  uint32_t block_index = 1;
  for (uint32_t done = 0; done < out_len; block_index++) {
    uint8_t be[4];
    be[0] = static_cast<uint8_t>(block_index >> 24);
    be[1] = static_cast<uint8_t>(block_index >> 16);
    be[2] = static_cast<uint8_t>(block_index >> 8);
    be[3] = static_cast<uint8_t>(block_index);

    /* U1 = HMAC(pass, salt || INT(i)) -- not a plain hash of the salt. */
    uint8_t seed[128];
    if (salt_len + 4 > sizeof(seed)) return;
    memcpy(seed, salt, salt_len);
    memcpy(seed + salt_len, be, 4);
    uint8_t u[20];
    hmac_sha1(pass, pass_len, seed, salt_len + 4, u);

    uint8_t acc[20];
    memcpy(acc, u, 20);

    for (uint32_t i = 1; i < iterations; i++) {
      hmac_sha1(pass, pass_len, u, 20, u);
      for (int j = 0; j < 20; j++) acc[j] ^= u[j];
    }

    const uint32_t take = (out_len - done < 20) ? (out_len - done) : 20;
    memcpy(out + done, acc, take);
    done += take;
  }
}

bool wpa_psk(const char *passphrase, const uint8_t *ssid, uint32_t ssid_len, uint8_t psk[32]) {
  if (passphrase == nullptr) return false;
  uint32_t len = 0;
  while (passphrase[len] != '\0') len++;
  if (len < 8 || len > 63) return false;
  pbkdf2_sha1(reinterpret_cast<const uint8_t *>(passphrase), len, ssid, ssid_len, 4096, psk, 32);
  return true;
}

/* ---- AES ----------------------------------------------------------------- */

void aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  uint8_t rk[176];
  aes128_expand(key, rk);
  aes128_encrypt_raw(rk, in, out);
}

void aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  uint8_t rk[176];
  aes128_expand(key, rk);
  aes128_decrypt_raw(rk, in, out);
}

bool aes128_unwrap(const uint8_t kek[16], const uint8_t *in, uint32_t in_len, uint8_t *out,
                   uint32_t *out_len) {
  if (in == nullptr || out == nullptr || in_len < 16 || (in_len % 8) != 0) return false;
  const uint32_t n = in_len / 8 - 1;

  uint8_t rk[176];
  aes128_expand(kek, rk);

  uint8_t a[8];
  memcpy(a, in, 8);
  uint8_t block[16];
  for (uint32_t i = 0; i < n; i++) memcpy(out + i * 8, in + 8 + i * 8, 8);

  for (int j = 5; j >= 0; j--) {
    for (uint32_t i = n; i >= 1; i--) {
      const uint64_t t = static_cast<uint64_t>(n * j + i);
      uint8_t b[8];
      for (int k = 0; k < 8; k++) b[k] = static_cast<uint8_t>(a[k] ^ (t >> (56 - k * 8)));
      memcpy(block, b, 8);
      memcpy(block + 8, out + (i - 1) * 8, 8);
      uint8_t plain[16];
      aes128_decrypt_raw(rk, block, plain);
      memcpy(a, plain, 8);
      memcpy(out + (i - 1) * 8, plain + 8, 8);
    }
  }

  static const uint8_t kIv[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
  if (memcmp(a, kIv, 8) != 0) return false;
  if (out_len != nullptr) *out_len = n * 8;
  return true;
}

/* ---- PRF ---------------------------------------------------------------- */

void prf_512(const uint8_t key[32], const char *label, const uint8_t *data, uint32_t data_len,
             uint8_t out[64]) {
  uint8_t label_len = 0;
  while (label[label_len] != '\0') label_len++;

  uint8_t buf[256];
  uint32_t n = 0;
  buf[n++] = label_len;
  memcpy(buf + n, label, label_len);
  n += label_len;
  if (n + data_len + 1 > sizeof(buf)) return;
  memcpy(buf + n, data, data_len);
  n += data_len;
  buf[n++] = 0; /* the counter byte is appended per iteration below */

  for (int i = 0; i < 4; i++) {
    buf[n - 1] = static_cast<uint8_t>(i);
    uint8_t mac[20];
    hmac_sha1(key, 32, buf, n, mac);
    memcpy(out + i * 20, mac, 20);
  }
  /* The last two bytes of the fourth HMAC are dropped: 64 bytes total. */
  uint8_t mac4[20];
  buf[n - 1] = 4;
  hmac_sha1(key, 32, buf, n, mac4);
  memcpy(out + 60, mac4, 4);
}

void derive_ptk(const uint8_t pmk[32], const uint8_t ap[6], const uint8_t sta[6],
                const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[64]) {
  uint8_t data[76];
  const int ap_first = memcmp(ap, sta, 6) < 0;
  memcpy(data, ap_first ? ap : sta, 6);
  memcpy(data + 6, ap_first ? sta : ap, 6);
  const int anonce_first = memcmp(anonce, snonce, 32) < 0;
  memcpy(data + 12, anonce_first ? anonce : snonce, 32);
  memcpy(data + 44, anonce_first ? snonce : anonce, 32);
  prf_512(pmk, "Pairwise key expansion", data, sizeof(data), ptk);
}

} // namespace crypto
} // namespace mt79
