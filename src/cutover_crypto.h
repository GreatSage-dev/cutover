#ifndef CUTOVER_CRYPTO_H
#define CUTOVER_CRYPTO_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Self-contained FIPS 180-4 SHA-256 + RFC 2104 HMAC-SHA256 for QNX 8.0 */
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} cutover_sha256_ctx_t;

static const uint32_t g_sha256_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static inline uint32_t sha_rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static inline void cutover_sha256_transform(cutover_sha256_ctx_t *ctx, const uint8_t d[64]) {
    uint32_t m[64];
    for (int i = 0; i < 16; i++) {
        m[i] = ((uint32_t)d[i*4] << 24) | ((uint32_t)d[i*4+1] << 16) |
               ((uint32_t)d[i*4+2] << 8) | (uint32_t)d[i*4+3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sha_rotr(m[i-15], 7) ^ sha_rotr(m[i-15], 18) ^ (m[i-15] >> 3);
        uint32_t s1 = sha_rotr(m[i-2], 17) ^ sha_rotr(m[i-2], 19) ^ (m[i-2] >> 10);
        m[i] = m[i-16] + s0 + m[i-7] + s1;
    }
    uint32_t a=ctx->state[0], b=ctx->state[1], c=ctx->state[2], dd=ctx->state[3];
    uint32_t e=ctx->state[4], f=ctx->state[5], g=ctx->state[6], h=ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + g_sha256_k[i] + m[i];
        uint32_t S0 = sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = dd + t1;
        dd = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0]+=a; ctx->state[1]+=b; ctx->state[2]+=c; ctx->state[3]+=dd;
    ctx->state[4]+=e; ctx->state[5]+=f; ctx->state[6]+=g; ctx->state[7]+=h;
}

static inline void cutover_sha256_init(cutover_sha256_ctx_t *ctx) {
    ctx->datalen = 0; ctx->bitlen = 0;
    ctx->state[0]=0x6a09e667u; ctx->state[1]=0xbb67ae85u; ctx->state[2]=0x3c6ef372u; ctx->state[3]=0xa54ff53au;
    ctx->state[4]=0x510e527fu; ctx->state[5]=0x9b05688cu; ctx->state[6]=0x1f83d9abu; ctx->state[7]=0x5be0cd19u;
}

static inline void cutover_sha256_update(cutover_sha256_ctx_t *ctx, const uint8_t *in, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->data[ctx->datalen++] = in[i];
        if (ctx->datalen == 64) {
            cutover_sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static inline void cutover_sha256_final(cutover_sha256_ctx_t *ctx, uint8_t hash[32]) {
    size_t i = ctx->datalen;
    ctx->bitlen += ctx->datalen * 8;
    ctx->data[i++] = 0x80;
    if (i > 56) {
        while (i < 64) ctx->data[i++] = 0;
        cutover_sha256_transform(ctx, ctx->data);
        i = 0;
    }
    while (i < 56) ctx->data[i++] = 0;
    for (int j = 7; j >= 0; j--) ctx->data[56 + (7 - j)] = (uint8_t)(ctx->bitlen >> (j * 8));
    cutover_sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 8; j++) {
        hash[j*4+0] = (uint8_t)(ctx->state[j] >> 24);
        hash[j*4+1] = (uint8_t)(ctx->state[j] >> 16);
        hash[j*4+2] = (uint8_t)(ctx->state[j] >> 8);
        hash[j*4+3] = (uint8_t)(ctx->state[j]);
    }
}

/* Compute RFC 2104 HMAC-SHA256 over (ELF binary bytes || target_version || max_delta_pct) */
static inline int cutover_hmac_elf(const char *path, const uint8_t *key, size_t key_len,
                                   uint32_t version, uint8_t max_delta_pct,
                                   uint8_t out_mac[32], uint32_t *out_bytes) {
    uint8_t k_pad[64];
    memset(k_pad, 0, sizeof(k_pad));
    if (key_len > 64) {
        cutover_sha256_ctx_t kc;
        cutover_sha256_init(&kc);
        cutover_sha256_update(&kc, key, key_len);
        cutover_sha256_final(&kc, k_pad);
    } else {
        memcpy(k_pad, key, key_len);
    }

    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = k_pad[i] ^ 0x36u;
        opad[i] = k_pad[i] ^ 0x5cu;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;

    cutover_sha256_ctx_t inner;
    cutover_sha256_init(&inner);
    cutover_sha256_update(&inner, ipad, 64);

    uint8_t buf[4096];
    uint32_t total = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        total += (uint32_t)n;
        cutover_sha256_update(&inner, buf, n);
    }
    fclose(fp);

    uint8_t manifest[5] = {
        (uint8_t)(version & 0xFFu), (uint8_t)((version >> 8) & 0xFFu),
        (uint8_t)((version >> 16) & 0xFFu), (uint8_t)((version >> 24) & 0xFFu),
        max_delta_pct
    };
    cutover_sha256_update(&inner, manifest, sizeof(manifest));

    uint8_t inner_hash[32];
    cutover_sha256_final(&inner, inner_hash);

    cutover_sha256_ctx_t outer;
    cutover_sha256_init(&outer);
    cutover_sha256_update(&outer, opad, 64);
    cutover_sha256_update(&outer, inner_hash, 32);
    cutover_sha256_final(&outer, out_mac);

    if (out_bytes) *out_bytes = total;
    return 0;
}

static inline int cutover_ct_memeq(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

#endif /* CUTOVER_CRYPTO_H */
