/* SPDX-License-Identifier: MIT */
#ifndef ESP_COMMON_H
#define ESP_COMMON_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Reusable Espressif infrastructure shared across ESP32-C3 (Milestone 4) and ESP32/S3 Xtensa (Milestone 5). */

#define ESP_FIFO_CAP 128u
#define ESP_WIFI_MAX_PKT 256u
#define ESP_WIFI_QUEUE_DEPTH 4u

typedef struct {
    uint8_t buf[ESP_FIFO_CAP];
    uint32_t head, tail, count;
} esp_fifo_t;

static inline int esp_fifo_push(esp_fifo_t *f, uint8_t b) {
    if (f->count >= ESP_FIFO_CAP) return 0;
    f->buf[f->head] = b;
    f->head = (f->head + 1u) % ESP_FIFO_CAP;
    f->count++;
    return 1;
}

static inline int32_t esp_fifo_pop(esp_fifo_t *f) {
    if (f->count == 0u) return -1;
    uint8_t b = f->buf[f->tail];
    f->tail = (f->tail + 1u) % ESP_FIFO_CAP;
    f->count--;
    return (int32_t)b;
}

/* Reusable Espressif virtual Wi-Fi / BLE interface.
   When `attached == 0`, status reports explicit UNSUPPORTED / NOT_ATTACHED (never silent fake init success).
   When `attached == 1`, virtual packet TX/RX queues and IRQ status operate for protocol-level testing. */
typedef struct {
    uint32_t attached;
    uint32_t ctrl;
    uint32_t status; /* bit 0 = ready (only when attached), bit 1 = tx_done, bit 2 = rx_ready, bit 31 = err_no_radio */
    uint32_t int_ena;
    uint32_t int_raw;
    uint8_t tx_pkt[ESP_WIFI_QUEUE_DEPTH][ESP_WIFI_MAX_PKT];
    uint16_t tx_len[ESP_WIFI_QUEUE_DEPTH];
    uint32_t tx_head, tx_tail, tx_count;
    uint8_t rx_pkt[ESP_WIFI_QUEUE_DEPTH][ESP_WIFI_MAX_PKT];
    uint16_t rx_len[ESP_WIFI_QUEUE_DEPTH];
    uint32_t rx_head, rx_tail, rx_count;
} esp_wifi_bt_t;

/* Compact FIPS 180-4 SHA-256 compression function (reused by ESP32-C3 and ESP32/S3 SHA accelerator). */
static inline uint32_t esp_rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static inline void esp_sha256_init(uint32_t h[8]) {
    h[0] = 0x6A09E667u;
    h[1] = 0xBB67AE85u;
    h[2] = 0x3C6EF372u;
    h[3] = 0xA54FF53Au;
    h[4] = 0x510E527Fu;
    h[5] = 0x9B05688Cu;
    h[6] = 0x1F83D9ABu;
    h[7] = 0x5BE0CD19u;
}

static inline void esp_sha256_compress(uint32_t h[8], const uint32_t block[16]) {
    static const uint32_t k[64] = {
        0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u, 0x3956C25Bu, 0x59F111F1u, 0x923F82A4u, 0xAB1C5ED5u, 0xD807AA98u, 0x12835B01u,
        0x243185BEu, 0x550C7DC3u, 0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u, 0xE49B69C1u, 0xEFBE4786u, 0x0FC19DC6u, 0x240CA1CCu,
        0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu, 0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u, 0xC6E00BF3u, 0xD5A79147u,
        0x06CA6351u, 0x14292967u, 0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u, 0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u,
        0xA2BFE8A1u, 0xA81A664Bu, 0xC24B8B70u, 0xC76C51A3u, 0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u, 0x19A4C116u, 0x1E376C08u,
        0x2748774Cu, 0x34B0BCB5u, 0x391C0CB3u, 0x4ED8AA4Au, 0x5B9CCA4Fu, 0x682E6FF3u, 0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u,
        0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u,
    };
    uint32_t w[64];
    for (unsigned i = 0u; i < 16u; ++i) w[i] = block[i];
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = esp_rotr32(w[i - 15u], 7u) ^ esp_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = esp_rotr32(w[i - 2u], 17u) ^ esp_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (unsigned i = 0u; i < 64u; ++i) {
        uint32_t S1 = esp_rotr32(e, 6u) ^ esp_rotr32(e, 11u) ^ esp_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + k[i] + w[i];
        uint32_t S0 = esp_rotr32(a, 2u) ^ esp_rotr32(a, 13u) ^ esp_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

/* FIPS 198-1 HMAC-SHA256 helpers (256-bit key in 8 big-endian words, reused by ESP32-C3 and ESP32-S3). */
static inline void esp_hmac_sha256_init(uint32_t inner_h[8], const uint32_t key_words[8]) {
    uint32_t ipad[16];
    for (unsigned i = 0u; i < 8u; ++i) ipad[i] = key_words[i] ^ 0x36363636u;
    for (unsigned i = 8u; i < 16u; ++i) ipad[i] = 0x36363636u;
    esp_sha256_init(inner_h);
    esp_sha256_compress(inner_h, ipad);
}

static inline void esp_hmac_sha256_finish(const uint32_t inner_h[8], const uint32_t key_words[8], uint32_t out_h[8]) {
    uint32_t opad[16], outer_blk[16];
    for (unsigned i = 0u; i < 8u; ++i) opad[i] = key_words[i] ^ 0x5C5C5C5Cu;
    for (unsigned i = 8u; i < 16u; ++i) opad[i] = 0x5C5C5C5Cu;
    esp_sha256_init(out_h);
    esp_sha256_compress(out_h, opad);
    for (unsigned i = 0u; i < 8u; ++i) outer_blk[i] = inner_h[i];
    outer_blk[8] = 0x80000000u;
    for (unsigned i = 9u; i < 15u; ++i) outer_blk[i] = 0u;
    outer_blk[15] = 768u; /* (64-byte opad + 32-byte inner digest) * 8 bits */
    esp_sha256_compress(out_h, outer_blk);
}

/* Reusable virtual Wi-Fi / BT packet queue helpers (deterministic host/device packet exchange). */
static inline int esp_wifi_push_pkt(uint8_t pkts[ESP_WIFI_QUEUE_DEPTH][ESP_WIFI_MAX_PKT], uint16_t lens[ESP_WIFI_QUEUE_DEPTH],
                                    uint32_t *head, uint32_t *count, const void *data, uint32_t len) {
    if (!data || len == 0u || len > ESP_WIFI_MAX_PKT || *count >= ESP_WIFI_QUEUE_DEPTH) return 0;
    memcpy(pkts[*head], data, len);
    lens[*head] = (uint16_t)len;
    *head = (*head + 1u) % ESP_WIFI_QUEUE_DEPTH;
    (*count)++;
    return 1;
}

static inline int32_t esp_wifi_pop_pkt(uint8_t pkts[ESP_WIFI_QUEUE_DEPTH][ESP_WIFI_MAX_PKT], uint16_t lens[ESP_WIFI_QUEUE_DEPTH],
                                       uint32_t *tail, uint32_t *count, void *out, uint32_t max_len) {
    if (!out || *count == 0u) return -1;
    uint32_t len = lens[*tail];
    if (len > max_len) len = max_len;
    memcpy(out, pkts[*tail], len);
    *tail = (*tail + 1u) % ESP_WIFI_QUEUE_DEPTH;
    (*count)--;
    return (int32_t)len;
}

/* Exact big-integer RSA accelerator primitives (little-endian 32-bit limbs, up to 128 words = 4096 bits).
   Shared by ESP32 (0x3FF02000) and ESP32-C3 (0x6003C000) RSA hardware blocks. */
#define ESP_RSA_MAX_WORDS 128u

static inline int esp_bn_cmp(const uint32_t *a, const uint32_t *b, uint32_t n) {
    for (uint32_t i = n; i-- > 0u;) {
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    }
    return 0;
}

static inline void esp_bn_sub_inplace(uint32_t *a, const uint32_t *b, uint32_t n) {
    uint64_t borrow = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        uint64_t ai = a[i];
        uint64_t bi = (uint64_t)b[i] + borrow;
        a[i] = (uint32_t)(ai - bi);
        borrow = ai < bi ? 1u : 0u;
    }
}

/* Compute out = (a * b) mod m (all n-word little-endian integers, n <= ESP_RSA_MAX_WORDS). */
static inline void esp_rsa_modmult(uint32_t *out, const uint32_t *a, const uint32_t *b, const uint32_t *m, uint32_t n) {
    if (n == 0u || n > ESP_RSA_MAX_WORDS) return;
    int m_zero = 1;
    for (uint32_t i = 0u; i < n; ++i) {
        if (m[i]) {
            m_zero = 0;
            break;
        }
    }
    if (m_zero) {
        memset(out, 0, n * sizeof(uint32_t));
        return;
    }
    uint32_t prod[ESP_RSA_MAX_WORDS * 2u];
    memset(prod, 0, 2u * n * sizeof(uint32_t));
    for (uint32_t i = 0u; i < n; ++i) {
        uint64_t carry = 0u;
        for (uint32_t j = 0u; j < n; ++j) {
            uint64_t cur = (uint64_t)prod[i + j] + (uint64_t)a[i] * (uint64_t)b[j] + carry;
            prod[i + j] = (uint32_t)cur;
            carry = cur >> 32;
        }
        prod[i + n] = (uint32_t)carry;
    }
    /* Bitwise shift-and-subtract reduction mod m (exact for all n <= 128) */
    uint32_t rem[ESP_RSA_MAX_WORDS + 1u];
    memset(rem, 0, (n + 1u) * sizeof(uint32_t));
    for (uint32_t bit = 2u * n * 32u; bit-- > 0u;) {
        uint32_t carry = (prod[bit >> 5] >> (bit & 31u)) & 1u;
        for (uint32_t i = 0u; i <= n; ++i) {
            uint32_t next = rem[i] >> 31;
            rem[i] = (rem[i] << 1) | carry;
            carry = next;
        }
        if (rem[n] || esp_bn_cmp(rem, m, n) >= 0) {
            uint64_t borrow = 0u;
            for (uint32_t i = 0u; i < n; ++i) {
                uint64_t ai = rem[i];
                uint64_t bi = (uint64_t)m[i] + borrow;
                rem[i] = (uint32_t)(ai - bi);
                borrow = ai < bi ? 1u : 0u;
            }
            rem[n] -= (uint32_t)borrow;
        }
    }
    memcpy(out, rem, n * sizeof(uint32_t));
}

/* Compute out = (base ^ exp) mod m (all n-word little-endian integers, n <= ESP_RSA_MAX_WORDS). */
static inline void esp_rsa_modexp(uint32_t *out, const uint32_t *base, const uint32_t *exp, const uint32_t *m, uint32_t n) {
    if (n == 0u || n > ESP_RSA_MAX_WORDS) return;
    uint32_t acc[ESP_RSA_MAX_WORDS], cur[ESP_RSA_MAX_WORDS], tmp[ESP_RSA_MAX_WORDS];
    memset(acc, 0, n * sizeof(uint32_t));
    acc[0] = 1u;
    if (esp_bn_cmp(acc, m, n) >= 0) esp_bn_sub_inplace(acc, m, n);
    /* Reduce base mod m via modmult(base, 1, m) */
    uint32_t one[ESP_RSA_MAX_WORDS];
    memset(one, 0, n * sizeof(uint32_t));
    one[0] = 1u;
    esp_rsa_modmult(cur, base, one, m, n);
    /* Find highest set bit of exp */
    uint32_t top = n * 32u;
    while (top > 0u && !((exp[(top - 1u) >> 5] >> ((top - 1u) & 31u)) & 1u)) top--;
    for (uint32_t b = 0u; b < top; ++b) {
        if ((exp[b >> 5] >> (b & 31u)) & 1u) {
            esp_rsa_modmult(tmp, acc, cur, m, n);
            memcpy(acc, tmp, n * sizeof(uint32_t));
        }
        if (b + 1u < top) {
            esp_rsa_modmult(tmp, cur, cur, m, n);
            memcpy(cur, tmp, n * sizeof(uint32_t));
        }
    }
    memcpy(out, acc, n * sizeof(uint32_t));
}

/* Compute 2n-word product out = a * b (n <= ESP_RSA_MAX_WORDS / 2). */
static inline void esp_rsa_mult(uint32_t *out, const uint32_t *a, const uint32_t *b, uint32_t n) {
    if (n == 0u || n * 2u > ESP_RSA_MAX_WORDS) return;
    memset(out, 0, 2u * n * sizeof(uint32_t));
    for (uint32_t i = 0u; i < n; ++i) {
        uint64_t carry = 0u;
        for (uint32_t j = 0u; j < n; ++j) {
            uint64_t cur = (uint64_t)out[i + j] + (uint64_t)a[i] * (uint64_t)b[j] + carry;
            out[i + j] = (uint32_t)cur;
            carry = cur >> 32;
        }
        out[i + n] = (uint32_t)carry;
    }
}

#endif
