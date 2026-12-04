// SPDX-License-Identifier: GPL-2.0-only
/*
 * mt79_crypto.h - the cryptography WPA2-PSK actually needs.
 *
 * Nothing general purpose: SHA-1 and HMAC-SHA1 (PBKDF2 and the PTK derivation),
 * PBKDF2 itself (passphrase -> PSK), and AES-128 key unwrap (the GTK in EAPOL
 * message 3 is wrapped). CCMP payload encryption is left to the hardware; only
 * the key schedule has to happen in software.
 */
#ifndef MT79_CRYPTO_H
#define MT79_CRYPTO_H

#include <stdint.h>

namespace mt79 {
namespace crypto {

/* ---- SHA-1 ---------------------------------------------------------------
 * Used by WPA2 only. It is broken for signatures and that is irrelevant here:
 * the protocol specifies it. */
struct Sha1 {
  uint32_t h[5];
  uint64_t total;
  uint8_t block[64];
  uint32_t used;

  void init();
  void update(const void *data, uint32_t len);
  void final(uint8_t out[20]);
};

void sha1(const void *data, uint32_t len, uint8_t out[20]);
void hmac_sha1(const uint8_t *key, uint32_t key_len, const uint8_t *data, uint32_t data_len,
               uint8_t out[20]);

/* PBKDF2-HMAC-SHA1 (RFC 2898). `out_len` may exceed 20. */
void pbkdf2_sha1(const uint8_t *pass, uint32_t pass_len, const uint8_t *salt, uint32_t salt_len,
                 uint32_t iterations, uint8_t *out, uint32_t out_len);

/* WPA2 passphrase -> 256-bit PSK. Passphrases are 8..63 bytes; anything else is
 * rejected, matching what every supplicant does. */
bool wpa_psk(const char *passphrase, const uint8_t *ssid, uint32_t ssid_len, uint8_t psk[32]);

/* ---- AES-128 / RFC 3394 key unwrap --------------------------------------- */

void aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);

/* Unwraps `in_len` bytes (multiple of 8, at least 16) into `out`, which receives
 * `in_len - 8` bytes. Returns false if the integrity check fails, which is what
 * catches a wrong key or a corrupted message. */
bool aes128_unwrap(const uint8_t kek[16], const uint8_t *in, uint32_t in_len, uint8_t *out,
                   uint32_t *out_len);

/* ---- WPA2 key derivation ------------------------------------------------- */

/* PTK = PRF-512(PMK, "Pairwise key expansion", min(ap,sta) || max(ap,sta) ||
 *               min(anonce,snonce) || max(anonce,snonce)) */
void derive_ptk(const uint8_t pmk[32], const uint8_t ap[6], const uint8_t sta[6],
                const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[64]);

/* Same PRF, used for the GTK key hierarchy and for tests. */
void prf_512(const uint8_t key[32], const char *label, const uint8_t *data, uint32_t data_len,
             uint8_t out[64]);

} // namespace crypto
} // namespace mt79

#endif /* MT79_CRYPTO_H */
