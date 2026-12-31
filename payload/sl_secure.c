// ==================== SUITE LINK SECURITY ====================
// Included from suite_link.c. Mirror of client-avalonia/SecureLink.cs.
//
// The link code only says where to meet; the link key says who may come in.
// Everything that reaches the console from outside the home network must be
// AES-128-GCM sealed under per-session keys derived from that key.
//
//   HELLO  [E1]"SL2"[sid:8][client nonce:16][mac:16]     app -> console
//   ACCEPT [E2]"SL2"[sid:8][console nonce:16][mac:16]    console -> app
//   DATA   [E3][sid:8][counter:8][ciphertext][tag:16]    both ways

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <emmintrin.h>
#include <tmmintrin.h>
#include <wmmintrin.h>

#define SL_CRYPTO __attribute__((target("aes,pclmul,ssse3")))

#define SL_T_HELLO   0xE1
#define SL_T_ACCEPT  0xE2
#define SL_T_DATA    0xE3
#define SL_HS_LEN    44
#define SL_SEC_HEAD  17                 // type + sid + counter
#define SL_TAG       16
#define SL_SEC_OVER  (SL_SEC_HEAD + SL_TAG)
#define SL_WINDOW    1024               // datagrams may arrive out of order

// ---------- SHA-256 ----------

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    int fill;
} sl_sha_t;

static uint32_t sl_ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

static void sl_sha_block(sl_sha_t *s, const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) |
               ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sl_ror(w[i-15], 7) ^ sl_ror(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = sl_ror(w[i-2], 17) ^ sl_ror(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = sl_ror(e, 6) ^ sl_ror(e, 11) ^ sl_ror(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = sl_ror(a, 2) ^ sl_ror(a, 13) ^ sl_ror(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sl_sha_init(sl_sha_t *s) {
    static const uint32_t iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                    0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(s->h, iv, sizeof(iv));
    s->len = 0; s->fill = 0;
}

static void sl_sha_update(sl_sha_t *s, const void *data, size_t n) {
    const uint8_t *p = data;
    s->len += n;
    while (n) {
        size_t take = 64 - s->fill;
        if (take > n) take = n;
        memcpy(s->buf + s->fill, p, take);
        s->fill += (int)take; p += take; n -= take;
        if (s->fill == 64) { sl_sha_block(s, s->buf); s->fill = 0; }
    }
}

static void sl_sha_final(sl_sha_t *s, uint8_t out[32]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, zero = 0, be[8];
    sl_sha_update(s, &pad, 1);
    while (s->fill != 56) sl_sha_update(s, &zero, 1);
    for (int i = 0; i < 8; i++) be[i] = (uint8_t)(bits >> (56 - 8 * i));
    sl_sha_update(s, be, 8);
    for (int i = 0; i < 8; i++) {
        out[4*i]   = (uint8_t)(s->h[i] >> 24);
        out[4*i+1] = (uint8_t)(s->h[i] >> 16);
        out[4*i+2] = (uint8_t)(s->h[i] >> 8);
        out[4*i+3] = (uint8_t)s->h[i];
    }
}

// HMAC over up to four parts; keys here are always 32 bytes.
typedef struct { const void *p; size_t n; } sl_part_t;

static void sl_hmac(const uint8_t key[32], const sl_part_t *parts, int nparts,
                    uint8_t out[32]) {
    uint8_t pad[64], inner[32];
    sl_sha_t s;
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)((i < 32 ? key[i] : 0) ^ 0x36);
    sl_sha_init(&s);
    sl_sha_update(&s, pad, 64);
    for (int i = 0; i < nparts; i++) sl_sha_update(&s, parts[i].p, parts[i].n);
    sl_sha_final(&s, inner);
    for (int i = 0; i < 64; i++) pad[i] ^= 0x36 ^ 0x5c;
    sl_sha_init(&s);
    sl_sha_update(&s, pad, 64);
    sl_sha_update(&s, inner, 32);
    sl_sha_final(&s, out);
}

// ---------- AES-128-GCM (AES-NI + PCLMULQDQ) ----------

typedef struct {
    __m128i rk[11];
    __m128i h;          // hash subkey, byte-reflected
} sl_gcm_t;

SL_CRYPTO static __m128i sl_expand(__m128i key, __m128i gen) {
    gen = _mm_shuffle_epi32(gen, 0xff);
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    return _mm_xor_si128(key, gen);
}

SL_CRYPTO static __m128i sl_aes(const sl_gcm_t *g, __m128i block) {
    block = _mm_xor_si128(block, g->rk[0]);
    for (int i = 1; i < 10; i++) block = _mm_aesenc_si128(block, g->rk[i]);
    return _mm_aesenclast_si128(block, g->rk[10]);
}

SL_CRYPTO static __m128i sl_bswap(__m128i v) {
    return _mm_shuffle_epi8(v, _mm_set_epi8(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15));
}

SL_CRYPTO static void sl_gcm_init(sl_gcm_t *g, const uint8_t key[16]) {
    __m128i k = _mm_loadu_si128((const __m128i *)key);
    g->rk[0] = k;
#define SL_ROUND(i, rcon) g->rk[i] = k = sl_expand(k, _mm_aeskeygenassist_si128(k, rcon))
    SL_ROUND(1, 0x01); SL_ROUND(2, 0x02); SL_ROUND(3, 0x04); SL_ROUND(4, 0x08);
    SL_ROUND(5, 0x10); SL_ROUND(6, 0x20); SL_ROUND(7, 0x40); SL_ROUND(8, 0x80);
    SL_ROUND(9, 0x1b); SL_ROUND(10, 0x36);
#undef SL_ROUND
    g->h = sl_bswap(sl_aes(g, _mm_setzero_si128()));
}

// Multiplication in GF(2^128), Intel carry-less multiplication white paper.
SL_CRYPTO static __m128i sl_gfmul(__m128i a, __m128i b) {
    __m128i t2, t3, t4, t5, t6, t7, t8, t9;
    t3 = _mm_clmulepi64_si128(a, b, 0x00);
    t4 = _mm_clmulepi64_si128(a, b, 0x10);
    t5 = _mm_clmulepi64_si128(a, b, 0x01);
    t6 = _mm_clmulepi64_si128(a, b, 0x11);
    t4 = _mm_xor_si128(t4, t5);
    t5 = _mm_slli_si128(t4, 8);
    t4 = _mm_srli_si128(t4, 8);
    t3 = _mm_xor_si128(t3, t5);
    t6 = _mm_xor_si128(t6, t4);
    t7 = _mm_srli_epi32(t3, 31);
    t8 = _mm_srli_epi32(t6, 31);
    t3 = _mm_slli_epi32(t3, 1);
    t6 = _mm_slli_epi32(t6, 1);
    t9 = _mm_srli_si128(t7, 12);
    t8 = _mm_slli_si128(t8, 4);
    t7 = _mm_slli_si128(t7, 4);
    t3 = _mm_or_si128(t3, t7);
    t6 = _mm_or_si128(t6, t8);
    t6 = _mm_or_si128(t6, t9);
    t7 = _mm_slli_epi32(t3, 31);
    t8 = _mm_slli_epi32(t3, 30);
    t9 = _mm_slli_epi32(t3, 25);
    t7 = _mm_xor_si128(t7, t8);
    t7 = _mm_xor_si128(t7, t9);
    t8 = _mm_srli_si128(t7, 4);
    t7 = _mm_slli_si128(t7, 12);
    t3 = _mm_xor_si128(t3, t7);
    t2 = _mm_srli_epi32(t3, 1);
    t4 = _mm_srli_epi32(t3, 2);
    t5 = _mm_srli_epi32(t3, 7);
    t2 = _mm_xor_si128(t2, t4);
    t2 = _mm_xor_si128(t2, t5);
    t2 = _mm_xor_si128(t2, t8);
    t3 = _mm_xor_si128(t3, t2);
    return _mm_xor_si128(t6, t3);
}

SL_CRYPTO static __m128i sl_ghash(const sl_gcm_t *g, __m128i x,
                                  const uint8_t *p, size_t n) {
    while (n >= 16) {
        x = sl_gfmul(_mm_xor_si128(x, sl_bswap(_mm_loadu_si128((const __m128i *)p))), g->h);
        p += 16; n -= 16;
    }
    if (n) {
        uint8_t last[16] = {0};
        memcpy(last, p, n);
        x = sl_gfmul(_mm_xor_si128(x, sl_bswap(_mm_loadu_si128((const __m128i *)last))), g->h);
    }
    return x;
}

// Encrypt or decrypt n bytes (in may equal out); tag is computed over the
// ciphertext either way.
SL_CRYPTO static void sl_gcm_crypt(const sl_gcm_t *g, int decrypt,
                                   const uint8_t nonce[12],
                                   const uint8_t *aad, size_t aad_n,
                                   const uint8_t *in, uint8_t *out, size_t n,
                                   uint8_t tag[16]) {
    uint8_t ctr[16];
    memcpy(ctr, nonce, 12);
    uint32_t count = 1;
    __m128i x = sl_ghash(g, _mm_setzero_si128(), aad, aad_n);
    if (decrypt) x = sl_ghash(g, x, in, n);
    for (size_t off = 0; off < n; off += 16) {
        count++;
        ctr[12] = (uint8_t)(count >> 24); ctr[13] = (uint8_t)(count >> 16);
        ctr[14] = (uint8_t)(count >> 8);  ctr[15] = (uint8_t)count;
        __m128i ks = sl_aes(g, _mm_loadu_si128((const __m128i *)ctr));
        if (n - off >= 16) {
            __m128i b = _mm_loadu_si128((const __m128i *)(in + off));
            _mm_storeu_si128((__m128i *)(out + off), _mm_xor_si128(b, ks));
        } else {
            uint8_t k8[16];
            _mm_storeu_si128((__m128i *)k8, ks);
            for (size_t i = 0; i < n - off; i++) out[off + i] = in[off + i] ^ k8[i];
        }
    }
    if (!decrypt) x = sl_ghash(g, x, out, n);
    uint8_t lens[16];
    uint64_t abits = (uint64_t)aad_n * 8, cbits = (uint64_t)n * 8;
    for (int i = 0; i < 8; i++) {
        lens[i] = (uint8_t)(abits >> (56 - 8 * i));
        lens[8 + i] = (uint8_t)(cbits >> (56 - 8 * i));
    }
    x = sl_ghash(g, x, lens, 16);
    ctr[12] = ctr[13] = ctr[14] = 0; ctr[15] = 1;
    __m128i t = _mm_xor_si128(sl_bswap(x), sl_aes(g, _mm_loadu_si128((const __m128i *)ctr)));
    _mm_storeu_si128((__m128i *)tag, t);
}

static int sl_equal(const uint8_t *a, const uint8_t *b, int n) {
    uint8_t d = 0;
    for (int i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}

// ---------- sessions ----------

static uint8_t g_sl_psk[32];
static int g_sl_have_psk = 0;

typedef struct {
    int valid;
    uint8_t sid[8], nc[16];
    uint8_t accept[SL_HS_LEN];          // resent when the hello comes again
    sl_gcm_t rx, tx;
    uint64_t tx_ctr, rx_max;
    int rx_any;
    uint8_t seen[SL_WINDOW];
} sl_sess_t;

static void sl_sec_set_key(const char *key) {
    static const char label[] = "PS5SL-key-v2|";
    sl_sha_t s;
    sl_sha_init(&s);
    sl_sha_update(&s, label, sizeof(label) - 1);
    sl_sha_update(&s, key, strlen(key));
    sl_sha_final(&s, g_sl_psk);
    g_sl_have_psk = 1;
}

// Does this greeting come from someone who holds the key?
static int sl_sec_hello_ok(const uint8_t *m, int len) {
    if (!g_sl_have_psk || len != SL_HS_LEN || m[0] != SL_T_HELLO ||
        memcmp(m + 1, "SL2", 3) != 0) return 0;
    uint8_t mac[32];
    sl_part_t p[] = { { "c", 1 }, { m + 4, 8 }, { m + 12, 16 } };
    sl_hmac(g_sl_psk, p, 3, mac);
    return sl_equal(mac, m + 28, 16);
}

// New session for a verified greeting: fresh console nonce, so nothing
// recorded earlier can ever be replayed into it.
static void sl_sec_accept(sl_sess_t *s, const uint8_t *hello, const uint8_t ns[16]) {
    memset(s, 0, sizeof(*s));
    memcpy(s->sid, hello + 4, 8);
    memcpy(s->nc, hello + 12, 16);

    uint8_t mac[32], master[32], k[32];
    sl_part_t ps[] = { { "s", 1 }, { s->sid, 8 }, { s->nc, 16 }, { ns, 16 } };
    sl_hmac(g_sl_psk, ps, 4, mac);
    s->accept[0] = SL_T_ACCEPT;
    memcpy(s->accept + 1, "SL2", 3);
    memcpy(s->accept + 4, s->sid, 8);
    memcpy(s->accept + 12, ns, 16);
    memcpy(s->accept + 28, mac, 16);

    sl_part_t pk[] = { { "k", 1 }, { s->sid, 8 }, { s->nc, 16 }, { ns, 16 } };
    sl_hmac(g_sl_psk, pk, 4, master);
    sl_part_t c2s = { "c2s", 3 }, s2c = { "s2c", 3 };
    sl_hmac(master, &c2s, 1, k);
    sl_gcm_init(&s->rx, k);
    sl_hmac(master, &s2c, 1, k);
    sl_gcm_init(&s->tx, k);
    s->valid = 1;
}

static int sl_sec_same_hello(const sl_sess_t *s, const uint8_t *hello) {
    return s->valid && !memcmp(s->sid, hello + 4, 8) && !memcmp(s->nc, hello + 12, 16);
}

// out needs n + SL_SEC_OVER bytes; returns the frame length.
static int sl_sec_seal(sl_sess_t *s, const uint8_t *in, int n, uint8_t *out) {
    uint64_t ctr = s->tx_ctr++;
    out[0] = SL_T_DATA;
    memcpy(out + 1, s->sid, 8);
    for (int i = 0; i < 8; i++) out[9 + i] = (uint8_t)(ctr >> (56 - 8 * i));
    uint8_t nonce[12] = {0};
    memcpy(nonce + 4, out + 9, 8);
    sl_gcm_crypt(&s->tx, 0, nonce, out, SL_SEC_HEAD, in, out + SL_SEC_HEAD, (size_t)n,
                 out + SL_SEC_HEAD + n);
    return n + SL_SEC_OVER;
}

static uint64_t sl_sec_counter(const uint8_t *frame) {
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) c = (c << 8) | frame[9 + i];
    return c;
}

// Plaintext length, or -1 when forged, replayed or from another session.
// out needs len - SL_SEC_OVER bytes and must not overlap in.
static int sl_sec_open(sl_sess_t *s, const uint8_t *in, int len, uint8_t *out) {
    if (!s->valid || len < SL_SEC_OVER || in[0] != SL_T_DATA ||
        memcmp(in + 1, s->sid, 8) != 0) return -1;
    uint64_t ctr = sl_sec_counter(in);
    if (s->rx_any && ctr <= s->rx_max &&
        (s->rx_max - ctr >= SL_WINDOW || s->seen[ctr % SL_WINDOW])) return -1;
    int n = len - SL_SEC_OVER;
    uint8_t nonce[12] = {0}, tag[16];
    memcpy(nonce + 4, in + 9, 8);
    sl_gcm_crypt(&s->rx, 1, nonce, in, SL_SEC_HEAD, in + SL_SEC_HEAD, out, (size_t)n, tag);
    if (!sl_equal(tag, in + SL_SEC_HEAD + n, SL_TAG)) return -1;

    if (!s->rx_any || ctr > s->rx_max) {        // forget the slots slid past
        uint64_t from = s->rx_any ? s->rx_max + 1 : 0;
        if (ctr - from >= SL_WINDOW) memset(s->seen, 0, sizeof(s->seen));
        else for (uint64_t i = from; i <= ctr; i++) s->seen[i % SL_WINDOW] = 0;
        s->rx_max = ctr;
        s->rx_any = 1;
    }
    s->seen[ctr % SL_WINDOW] = 1;
    return n;
}
