// Pure WPA2-PSK key math for the on-device password quick-check (PW Test). No Arduino, no mbedTLS, so
// every primitive is unit-tested on a PC against published vectors (see tests/):
//   - SHA1            (FIPS 180-1 "abc")
//   - HMAC-SHA1       (RFC 2202)
//   - PBKDF2-HMAC-SHA1(RFC 6070)
// On top of those: the 802.11i PMK (PBKDF2), the pairwise-key PRF, and a 4-way-handshake MIC check.
//
// Supports key-descriptor version 2 only (HMAC-SHA1 MIC, the usual WPA2-PSK/CCMP case). Version 1
// (HMAC-MD5, old TKIP) and version 3 (AES-CMAC, 802.11w) are not handled - the caller checks the
// version. This is for testing your own passphrase against a handshake you captured; the ESP32 is far
// too slow to be a real cracker, so it is meant for a short list of weak/common candidates.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// ---- SHA1 ----
typedef struct { uint32_t h[5]; uint64_t bits; uint8_t buf[64]; uint32_t idx; } WcSha1;

static inline uint32_t wcRol(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }

static inline void wcSha1Block(WcSha1 *c, const uint8_t *p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) | ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
    for (int i = 16; i < 80; i++) w[i] = wcRol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & cc) | (~b & d);            k = 0x5A827999; }
        else if (i < 40) { f = b ^ cc ^ d;                     k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d);  k = 0x8F1BBCDC; }
        else             { f = b ^ cc ^ d;                     k = 0xCA62C1D6; }
        uint32_t t = wcRol(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = wcRol(b, 30); b = a; a = t;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static inline void wcSha1Init(WcSha1 *c)
{
    c->h[0] = 0x67452301; c->h[1] = 0xEFCDAB89; c->h[2] = 0x98BADCFE; c->h[3] = 0x10325476; c->h[4] = 0xC3D2E1F0;
    c->bits = 0; c->idx = 0;
}

static inline void wcSha1Update(WcSha1 *c, const uint8_t *p, size_t n)
{
    c->bits += (uint64_t)n * 8;
    while (n--) { c->buf[c->idx++] = *p++; if (c->idx == 64) { wcSha1Block(c, c->buf); c->idx = 0; } }
}

static inline void wcSha1Final(WcSha1 *c, uint8_t out[20])
{
    uint64_t bits = c->bits;
    c->buf[c->idx++] = 0x80;
    if (c->idx > 56) { while (c->idx < 64) c->buf[c->idx++] = 0; wcSha1Block(c, c->buf); c->idx = 0; }
    while (c->idx < 56) c->buf[c->idx++] = 0;
    for (int i = 7; i >= 0; i--) c->buf[c->idx++] = (uint8_t)(bits >> (i * 8));
    wcSha1Block(c, c->buf);
    for (int i = 0; i < 5; i++) {
        out[i*4]   = (uint8_t)(c->h[i] >> 24);
        out[i*4+1] = (uint8_t)(c->h[i] >> 16);
        out[i*4+2] = (uint8_t)(c->h[i] >> 8);
        out[i*4+3] = (uint8_t)(c->h[i]);
    }
}

static inline void wcSha1(const uint8_t *p, size_t n, uint8_t out[20])
{
    WcSha1 c; wcSha1Init(&c); wcSha1Update(&c, p, n); wcSha1Final(&c, out);
}

// ---- HMAC-SHA1 ----
static inline void wcHmacSha1(const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[20])
{
    uint8_t k[64];
    if (klen > 64) { uint8_t t[20]; wcSha1(key, klen, t); memcpy(k, t, 20); memset(k + 20, 0, 44); }
    else           { memcpy(k, key, klen); memset(k + klen, 0, 64 - klen); }
    uint8_t ip[64], op[64];
    for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
    WcSha1 c; uint8_t inner[20];
    wcSha1Init(&c); wcSha1Update(&c, ip, 64); wcSha1Update(&c, msg, mlen); wcSha1Final(&c, inner);
    wcSha1Init(&c); wcSha1Update(&c, op, 64); wcSha1Update(&c, inner, 20); wcSha1Final(&c, out);
}

// ---- PBKDF2-HMAC-SHA1 ----
static inline void wcPbkdf2Sha1(const uint8_t *pass, size_t plen, const uint8_t *salt, size_t slen,
                                uint32_t iters, uint8_t *out, size_t outlen)
{
    uint32_t blk = 1;
    while (outlen) {
        uint8_t sb[160];
        size_t sl = slen > 150 ? 150 : slen;
        memcpy(sb, salt, sl);
        sb[sl] = (uint8_t)(blk >> 24); sb[sl+1] = (uint8_t)(blk >> 16); sb[sl+2] = (uint8_t)(blk >> 8); sb[sl+3] = (uint8_t)blk;
        uint8_t u[20], t[20];
        wcHmacSha1(pass, plen, sb, sl + 4, u);
        memcpy(t, u, 20);
        for (uint32_t j = 1; j < iters; j++) {
            wcHmacSha1(pass, plen, u, 20, u);
            for (int k = 0; k < 20; k++) t[k] ^= u[k];
        }
        size_t take = outlen < 20 ? outlen : 20;
        memcpy(out, t, take);
        out += take; outlen -= take; blk++;
    }
}

// ---- 802.11i helpers ----

// PMK = PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 32 bytes).
static inline void wcWpaPmk(const char *pass, const char *ssid, uint8_t pmk[32])
{
    wcPbkdf2Sha1((const uint8_t *)pass, strlen(pass), (const uint8_t *)ssid, strlen(ssid), 4096, pmk, 32);
}

// PRF-n per 802.11i: R = HMAC-SHA1(key, label || 0x00 || data || i) for i = 0, 1, ... truncated to outlen.
static inline void wcWpaPrf(const uint8_t *key, size_t klen, const char *label,
                            const uint8_t *data, size_t dlen, uint8_t *out, size_t outlen)
{
    uint8_t i = 0;
    size_t llen = strlen(label);
    while (outlen) {
        uint8_t buf[160]; size_t n = 0;
        memcpy(buf, label, llen); n += llen;
        buf[n++] = 0x00;
        memcpy(buf + n, data, dlen); n += dlen;
        buf[n++] = i;
        uint8_t r[20];
        wcHmacSha1(key, klen, buf, n, r);
        size_t take = outlen < 20 ? outlen : 20;
        memcpy(out, r, take);
        out += take; outlen -= take; i++;
    }
}

// KCK (first 16 bytes of the PTK) from PMK, the two MACs and the two nonces.
static inline void wcWpaKck(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t sa[6],
                            const uint8_t anonce[32], const uint8_t snonce[32], uint8_t kck[16])
{
    uint8_t data[76]; size_t n = 0;
    const uint8_t *lo = memcmp(aa, sa, 6) < 0 ? aa : sa;
    const uint8_t *hi = memcmp(aa, sa, 6) < 0 ? sa : aa;
    memcpy(data + n, lo, 6); n += 6;
    memcpy(data + n, hi, 6); n += 6;
    const uint8_t *nlo = memcmp(anonce, snonce, 32) < 0 ? anonce : snonce;
    const uint8_t *nhi = memcmp(anonce, snonce, 32) < 0 ? snonce : anonce;
    memcpy(data + n, nlo, 32); n += 32;
    memcpy(data + n, nhi, 32); n += 32;
    uint8_t ptk[16];
    wcWpaPrf(pmk, 32, "Pairwise key expansion", data, 76, ptk, 16);
    memcpy(kck, ptk, 16);
}

// True if HMAC-SHA1(KCK, eapol)[0:16] equals `mic`. `eapol` must be the full EAPOL-Key frame of
// handshake message 2 with its 16-byte MIC field already zeroed. (Key descriptor version 2 only.)
static inline bool wcWpaMicOk(const uint8_t kck[16], const uint8_t *eapol, size_t len, const uint8_t mic[16])
{
    uint8_t full[20];
    wcHmacSha1(kck, 16, eapol, len, full);
    return memcmp(full, mic, 16) == 0;
}

// Convenience: does `pass` produce the captured handshake's MIC? `m2eapol` is message 2's EAPOL-Key
// frame with the MIC field zeroed.
static inline bool wcWpaTest(const char *pass, const char *ssid, const uint8_t aa[6], const uint8_t sa[6],
                             const uint8_t anonce[32], const uint8_t snonce[32],
                             const uint8_t *m2eapol, size_t m2len, const uint8_t mic[16])
{
    uint8_t pmk[32]; wcWpaPmk(pass, ssid, pmk);
    uint8_t kck[16]; wcWpaKck(pmk, aa, sa, anonce, snonce, kck);
    return wcWpaMicOk(kck, m2eapol, m2len, mic);
}
