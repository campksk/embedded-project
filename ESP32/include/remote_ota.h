#pragma once
// E6 remote control only. Existing sensor and image packet formats are unchanged.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <esp_idf_version.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#include <psa/crypto.h>
#else
#include <mbedtls/md.h>
#endif
#include <esp_system.h>
#if __has_include(<esp_random.h>)
#include <esp_random.h>
#endif
#ifndef OTA_LINK_KEY
#define OTA_LINK_KEY ""
#endif
namespace remoteota {
constexpr uint8_t HEADER = 0xA6;
constexpr uint32_t CHALLENGE_MS = 15000;
constexpr uint32_t READY_STALE_MS = 12000;
enum Kind : uint8_t { REQUEST = 1, CHALLENGE = 2, START = 3, READY = 4 };
#pragma pack(push, 1)
struct Packet {
  uint8_t header, kind;
  uint8_t request[16], challenge[16], ip[4];
  uint32_t sequence;
  char firmware[24];
  uint8_t tag[32];
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 98, "OTA wire format changed");
inline bool configured() {
  const char* k = OTA_LINK_KEY;
  if (strlen(k) != 64) return false;
  for (size_t i = 0; i < 64; ++i)
    if (!((k[i] >= '0' && k[i] <= '9') || (k[i] >= 'a' && k[i] <= 'f'))) return false;
  return true;
}
inline bool same(const uint8_t* a, const uint8_t* b, size_t n = 16) {
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < n; ++i) diff |= a[i] ^ b[i];
  return diff == 0;
}
inline bool mac(const Packet& p, uint8_t out[32]) {
  if (!configured()) return false;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
  // ESP-IDF 6 / Mbed TLS 4: use the public PSA Crypto MAC API.
  // Keep the same 64 ASCII key bytes and packet bytes as the legacy API.
  if (psa_crypto_init() != PSA_SUCCESS) return false;
  psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
  const psa_algorithm_t alg = PSA_ALG_HMAC(PSA_ALG_SHA_256);
  psa_set_key_type(&attrs, PSA_KEY_TYPE_HMAC);
  psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_SIGN_MESSAGE);
  psa_set_key_algorithm(&attrs, alg);
  mbedtls_svc_key_id_t key = {};
  const psa_status_t imported = psa_import_key(&attrs,
      reinterpret_cast<const uint8_t*>(OTA_LINK_KEY), 64, &key);
  psa_reset_key_attributes(&attrs);
  if (imported != PSA_SUCCESS) return false;
  size_t written = 0;
  const psa_status_t result = psa_mac_compute(key, alg,
      reinterpret_cast<const uint8_t*>(&p), offsetof(Packet, tag),
      out, 32, &written);
  const psa_status_t destroyed = psa_destroy_key(key);
  return result == PSA_SUCCESS && written == 32 && destroyed == PSA_SUCCESS;
#else
  const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  return md && mbedtls_md_hmac(md, reinterpret_cast<const unsigned char*>(OTA_LINK_KEY),
      64, reinterpret_cast<const unsigned char*>(&p), offsetof(Packet, tag), out) == 0;
#endif
}
inline bool sign(Packet& p) { return mac(p, p.tag); }
inline bool verify(const Packet& p) {
  uint8_t expected[32];
  return p.header == HEADER && p.kind >= REQUEST && p.kind <= READY &&
      mac(p, expected) && same(expected, p.tag, sizeof(expected));
}
inline void nonce(uint8_t out[16]) { esp_fill_random(out, 16); }
inline void hex(const uint8_t in[16], char out[33]) {
  const char* chars = "0123456789abcdef";
  for (size_t i = 0; i < 16; ++i) { out[2*i] = chars[in[i] >> 4]; out[2*i+1] = chars[in[i] & 15]; }
  out[32] = 0;
}
inline Packet make(Kind kind, const uint8_t* request, const uint8_t* challenge = nullptr) {
  Packet p = {}; p.header = HEADER; p.kind = kind;
  memcpy(p.request, request, 16);
  if (challenge) memcpy(p.challenge, challenge, 16);
  return p;
}
// A START is valid only for the currently pending challenge, and only once.
struct Pending {
  bool active = false;
  uint32_t issued = 0;
  uint8_t request[16] = {}, challenge[16] = {};
  void issue(const Packet& p, uint32_t now) {
    if (active && now - issued < CHALLENGE_MS && same(request, p.request)) return;
    active = true; issued = now; memcpy(request, p.request, 16); nonce(challenge);
  }
  bool consume(const Packet& p, uint32_t now) {
    if (!active || now - issued >= CHALLENGE_MS || p.kind != START || !verify(p) ||
        !same(request, p.request) || !same(challenge, p.challenge)) return false;
    active = false; return true;
  }
};
} // namespace remoteota
