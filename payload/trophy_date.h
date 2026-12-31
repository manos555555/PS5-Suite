/* Change the unlock dates of earned PS5 trophies.
 *
 * Pure buffer code, no console calls, so it can be tested on a PC against
 * copies of real files.
 *
 * TRPTITLE.DAT ("T2PD") and stats.dat ("USPD") share one layout: a 0x40 byte
 * header, then 0x400 byte data blocks, each followed by its SHA-256. A file
 * whose checksums do not match is rejected by the trophy daemon, so every
 * changed block is hashed again.
 *
 * Times are big-endian microseconds since 0001-01-01 UTC.
 *
 * The idea of renewing the block checksums, and of carrying the new time over
 * to stats.dat, comes from PS5 Trophy Manager by TMGHD272 (GPL-3.0):
 * https://github.com/tmghd272/PS5-Trophy-Manager
 */
#ifndef TROPHY_DATE_H
#define TROPHY_DATE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRPD_EPOCH      62135596800ULL          /* 0001-01-01 -> 1970-01-01 */
#define TRPD_MIN_UNIX   1356998400ULL           /* 2013-01-01 */
#define TRPD_MAX_IDS    512
#define TRPD_HEADER     0x40
#define TRPD_DATA       0x400
#define TRPD_BLOCK      0x420

typedef struct {
    int      id;
    uint64_t unix_s;
} trpd_req_t;

static void trpd_sha256_block(uint32_t h[8], const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
#define TRPD_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7]
             + (TRPD_ROR(w[i - 15], 7) ^ TRPD_ROR(w[i - 15], 18) ^ (w[i - 15] >> 3))
             + (TRPD_ROR(w[i - 2], 17) ^ TRPD_ROR(w[i - 2], 19) ^ (w[i - 2] >> 10));
    memcpy(v, h, sizeof(v));
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (TRPD_ROR(v[4], 6) ^ TRPD_ROR(v[4], 11) ^ TRPD_ROR(v[4], 25))
                    + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        uint32_t t2 = (TRPD_ROR(v[0], 2) ^ TRPD_ROR(v[0], 13) ^ TRPD_ROR(v[0], 22))
                    + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        for (int j = 7; j > 0; j--) v[j] = v[j - 1];
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
#undef TRPD_ROR
}

/* len must be a multiple of 64. */
static void trpd_sha256(const uint8_t *m, size_t len, uint8_t out[32]) {
    uint32_t h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                      0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    uint8_t pad[64] = { 0x80 };
    for (size_t o = 0; o < len; o += 64) trpd_sha256_block(h, m + o);
    for (int i = 0; i < 8; i++) pad[56 + i] = (uint8_t)(((uint64_t)len * 8) >> (56 - 8 * i));
    trpd_sha256_block(h, pad);
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

static uint32_t trpd_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t trpd_be64(const uint8_t *p) {
    return (uint64_t)trpd_be32(p) << 32 | trpd_be32(p + 4);
}

static void trpd_put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (56 - 8 * i));
}

static int trpd_is_date(uint64_t v) {
    uint64_t s = v / 1000000ULL;
    return s > TRPD_EPOCH + TRPD_MIN_UNIX && s < TRPD_EPOCH + 4102444800ULL;
}

static int trpd_is_rec(const uint8_t *p, uint8_t type, uint32_t size) {
    return p[0] == 0 && p[1] == 0 && p[2] == type && p[3] == 0 && trpd_be32(p + 4) == size;
}

/* Data blocks without their checksums, or NULL if anything looks wrong. */
static uint8_t *trpd_unpack(const uint8_t *raw, size_t len, const char *magic, size_t *plain_len) {
    if (len < TRPD_HEADER + TRPD_BLOCK || len > (8u << 20) ||
        memcmp(raw, magic, 4) || (len - TRPD_HEADER) % TRPD_BLOCK)
        return NULL;
    size_t blocks = (len - TRPD_HEADER) / TRPD_BLOCK;
    uint8_t *plain = malloc(blocks * TRPD_DATA);
    if (!plain) return NULL;
    for (size_t b = 0; b < blocks; b++) {
        const uint8_t *blk = raw + TRPD_HEADER + b * TRPD_BLOCK;
        uint8_t hash[32];
        size_t z = 0;
        while (z < TRPD_BLOCK && !blk[z]) z++;
        if (z != TRPD_BLOCK) {                  /* never-used blocks are all zero */
            trpd_sha256(blk, TRPD_DATA, hash);
            if (memcmp(hash, blk + TRPD_DATA, 32)) { free(plain); return NULL; }
        }
        memcpy(plain + b * TRPD_DATA, blk, TRPD_DATA);
    }
    *plain_len = blocks * TRPD_DATA;
    return plain;
}

/* Put changed blocks back, each with a new checksum. */
static void trpd_repack(uint8_t *raw, const uint8_t *plain, size_t plain_len) {
    for (size_t b = 0; b < plain_len / TRPD_DATA; b++) {
        uint8_t *blk = raw + TRPD_HEADER + b * TRPD_BLOCK;
        if (!memcmp(blk, plain + b * TRPD_DATA, TRPD_DATA)) continue;
        memcpy(blk, plain + b * TRPD_DATA, TRPD_DATA);
        trpd_sha256(blk, TRPD_DATA, blk + TRPD_DATA);
    }
}

/* Every earned trophy: its time before and after. 0 = not earned / no date. */
typedef struct {
    uint64_t was[TRPD_MAX_IDS];
    uint64_t now[TRPD_MAX_IDS];
} trpd_times_t;

/* A custom-protocol row may keep a signature at +0x20 and the time further on. */
static uint64_t trpd_row_time(const uint8_t *row) {
    static const int at[3] = { 0x20, 0x40, 0x50 };
    for (int i = 0; i < 3; i++) {
        uint64_t v = trpd_be64(row + at[i]);
        if (trpd_is_date(v)) return v;
    }
    return 0;
}

static int trpd_edit_title(uint8_t *d, size_t len, const trpd_req_t *req, int nreq,
                           trpd_times_t *t, char *err, size_t esz) {
    memset(t, 0, sizeof(*t));
    for (size_t o = 0; o + 0x60 <= len; o += 16) {
        if (!trpd_is_rec(d + o, 8, 0x50) || !(trpd_be32(d + o + 0x14) & 1)) continue;
        uint32_t id = trpd_be32(d + o + 0x10);
        if (id < TRPD_MAX_IDS) t->was[id] = t->now[id] = trpd_row_time(d + o);
    }
    for (int i = 0; i < nreq; i++) {
        if (req[i].id < 0 || req[i].id >= TRPD_MAX_IDS || !t->was[req[i].id]) {
            snprintf(err, esz, "trophy %d is not unlocked or has no date", req[i].id);
            return -1;
        }
        t->now[req[i].id] = (req[i].unix_s + TRPD_EPOCH) * 1000000ULL;
    }

    uint64_t was_latest = 0, now_latest = 0;
    for (int id = 0; id < TRPD_MAX_IDS; id++) {
        if (t->was[id] > was_latest) was_latest = t->was[id];
        if (t->now[id] > now_latest) now_latest = t->now[id];
    }

    for (size_t o = 0; o + 0x10 <= len; o += 16) {
        if (trpd_is_rec(d + o, 8, 0x50) && o + 0x60 <= len) {
            /* the trophy's own record */
            uint32_t id = trpd_be32(d + o + 0x10);
            if (!(trpd_be32(d + o + 0x14) & 1) || id >= TRPD_MAX_IDS || t->was[id] == t->now[id])
                continue;
            for (int k = 0x20; k <= 0x50; k += 0x10)
                if (trpd_be64(d + o + k) == t->was[id]) trpd_put64(d + o + k, t->now[id]);
        } else if (trpd_is_rec(d + o, 7, 0xB0) && o + 0xC0 <= len) {
            /* a group (base game or DLC): newest unlock among its trophies */
            uint64_t was = 0, now = 0;
            for (int id = 0; id < TRPD_MAX_IDS; id++) {
                if (!((d[o + 0x40 + (id >> 3)] >> (id & 7)) & 1)) continue;
                if (t->was[id] > was) was = t->was[id];
                if (t->now[id] > now) now = t->now[id];
            }
            if (was && was != now && trpd_be64(d + o + 0x20) == was) trpd_put64(d + o + 0x20, now);
        } else if (trpd_is_rec(d + o, 6, 0x1F0) && o + 0x200 <= len) {
            /* the set summary: newest unlock overall */
            for (int k = 0x40; k <= 0x70; k += 0x30)
                if (trpd_be64(d + o + k) == was_latest && was_latest != now_latest)
                    trpd_put64(d + o + k, now_latest);
        }
    }
    return 0;
}

/* stats.dat keeps copies of the unlock times. Trophies that shared one old time
 * are handed its copies from the end of the file in id order, platinum first;
 * a copy left over (a "last updated" field) takes the newest of their times. */
static int trpd_edit_stats(uint8_t *d, size_t len, const trpd_times_t *t) {
    static uint8_t used[TRPD_MAX_IDS];
    int hits = 0;
    memset(used, 0, sizeof(used));
    for (size_t o = len & ~(size_t)15; o >= 16; ) {
        o -= 16;
        uint64_t v = trpd_be64(d + o), latest = 0;
        if (!trpd_is_date(v)) continue;
        int pick = -1, shared = 0, changed = 0;
        for (int id = 0; id < TRPD_MAX_IDS; id++) {
            if (t->was[id] != v) continue;
            shared = 1;
            if (t->now[id] != v) changed = 1;
            if (t->now[id] > latest) latest = t->now[id];
            if (!used[id] && (pick < 0 || (id ? id : TRPD_MAX_IDS) > (pick ? pick : TRPD_MAX_IDS)))
                pick = id;
        }
        if (!shared) continue;
        uint64_t ts = pick < 0 ? latest : t->now[pick];
        if (pick >= 0) used[pick] = 1;
        if (changed && ts != v) { trpd_put64(d + o, ts); hits++; }
    }
    return hits;
}

/* Edits both file images in memory. stats may be NULL (length 0).
 * Returns 0, or -1 with err set and both images untouched. */
static int trpd_apply(uint8_t *title, size_t title_len, uint8_t *stats, size_t stats_len,
                      const trpd_req_t *req, int nreq, int *stats_hits, char *err, size_t esz) {
    size_t tlen = 0, slen = 0;
    uint8_t *tp = NULL, *sp = NULL;
    trpd_times_t *t = malloc(sizeof(*t));
    int rc = -1;

    *stats_hits = 0;
    if (!t) { snprintf(err, esz, "out of memory"); goto done; }
    tp = trpd_unpack(title, title_len, "T2PD", &tlen);
    if (!tp) { snprintf(err, esz, "trophy file not as expected"); goto done; }
    if (stats_len) {
        sp = trpd_unpack(stats, stats_len, "USPD", &slen);
        if (!sp) { snprintf(err, esz, "stats file not as expected"); goto done; }
    }
    if (trpd_edit_title(tp, tlen, req, nreq, t, err, esz) != 0) goto done;
    if (sp) *stats_hits = trpd_edit_stats(sp, slen, t);
    trpd_repack(title, tp, tlen);
    if (sp) trpd_repack(stats, sp, slen);
    rc = 0;
done:
    free(tp);
    free(sp);
    free(t);
    return rc;
}

#endif
