// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// The host's end of "Play together", on the console. It speaks what the app's
// PlayHost.cs speaks, so the app's "Join" needs no change:
//
//   meeting   public MQTT brokers, topic and key made from the play code
//   stream    UDP straight to the player, sealed per player
//   picture   the console's H.264 samples cut into 900-byte pieces
//   sound     IMA ADPCM
//   buttons   the owner's go into the Remote Play session (player 1);
//             a friend's go to an extra controller of the main payload

#include "rphost.h"
#include "../payload/sl_secure.c"       // SHA-256, HMAC, AES-GCM, sealed datagrams

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

enum { P_HELLO = 1, P_VIDEO, P_AUDIO, P_STATE, P_INPUT, P_NACK, P_KEYREQUEST, P_BYE, P_ASKAGAIN, P_VOICE };
enum { S_NOPICTURE, S_PLAYING, S_FULL, S_REMOVED, S_STOPPED, S_NOCONSOLE };
enum { FLAG_KEY = 1, FLAG_HEADER = 2 };

#define CHUNK        900
#define MAX_CLIENTS  4                  // the owner and three friends
#define QUEUE        2048
#define KEPT         180                // pictures kept for resending
#define SUITE_PORT   9113
#define CMD_VPAD     0x8B

#include <strings.h>
#include "upnp.h"

static volatile int g_stop;
static char g_owner_code[16], g_friend_code[16];

// ============================ extra controllers =============================
// One connection to the payload: the controllers live as long as it does.
static struct {
    pthread_mutex_t lock;
    int sock;
    int used;
    unsigned line;                  // counts broken connections
} g_pads = { PTHREAD_MUTEX_INITIALIZER, -1, 0, 0 };

static void pads_drop(void) {
    if (g_pads.sock >= 0) { close(g_pads.sock); g_pads.line++; }
    g_pads.sock = -1;
    g_pads.used = 0;
}

static int pads_write(const char *text) {
    if (g_pads.sock < 0) {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) return -1;
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_len = sizeof(a);
        a.sin_family = AF_INET;
        a.sin_port = htons(SUITE_PORT);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        struct timeval tv = { 10, 0 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (__real_connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) { close(s); return -1; }
        g_pads.sock = s;
    }
    uint8_t f[128];
    int n = strlen(text);
    if (n > (int)sizeof(f) - 5) return -1;
    f[0] = CMD_VPAD;
    f[1] = n; f[2] = 0; f[3] = 0; f[4] = 0;
    memcpy(f + 5, text, n);
    return send(g_pads.sock, f, n + 5, 0) == n + 5 ? 0 : -1;
}

static int pads_read(void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = recv(g_pads.sock, p, n, 0);
        if (r <= 0) return -1;
        p += r; n -= r;
    }
    return 0;
}

// the reply's code, its text in body; -1 when the line broke
static int pads_ask(const char *text, char *body, size_t size) {
    uint8_t head[5];
    if (pads_write(text) || pads_read(head, 5)) return -1;
    uint32_t n = head[1] | head[2] << 8 | head[3] << 16 | (uint32_t)head[4] << 24;
    if (n >= size || pads_read(body, n)) return -1;
    body[n] = 0;
    return head[0];
}

static int pads_add(unsigned *line) {
    char body[256];
    int slot = -1;
    pthread_mutex_lock(&g_pads.lock);
    int code = pads_ask("add", body, sizeof(body));
    if (code == 3 && sscanf(body, "%d", &slot) == 1) { g_pads.used++; *line = g_pads.line; }
    else {
        slot = -1;
        if (code < 0) pads_drop(); else say("no controller: %s", body);
    }
    pthread_mutex_unlock(&g_pads.lock);
    return slot;
}

static void pads_remove(int slot, unsigned line) {
    char body[256], text[24];
    pthread_mutex_lock(&g_pads.lock);
    if (slot >= 0 && g_pads.sock >= 0 && line == g_pads.line) {
        snprintf(text, sizeof(text), "del %d", slot);
        if (pads_ask(text, body, sizeof(body)) < 0) pads_drop();
        else if (--g_pads.used <= 0) pads_drop();
    }
    pthread_mutex_unlock(&g_pads.lock);
}

// app button bits -> the console's pad bits
static uint32_t pad_bits(uint32_t b) {
    static const struct { uint32_t from, to; } map[] = {
        { 1u << 0, 0x4000 }, { 1u << 1, 0x2000 }, { 1u << 2, 0x8000 }, { 1u << 3, 0x1000 },
        { 1u << 4, 0x80 }, { 1u << 5, 0x20 }, { 1u << 6, 0x10 }, { 1u << 7, 0x40 },
        { 1u << 8, 0x400 }, { 1u << 9, 0x800 }, { 1u << 16, 0x100 }, { 1u << 17, 0x200 },
        { 1u << 10, 0x2 }, { 1u << 11, 0x4 }, { 1u << 12, 0x8 }, { 1u << 13, 0x1 },
        { 1u << 14, 0x100000 },
    };       // the PS button (1 << 15) is the owner's alone
    uint32_t o = 0;
    for (unsigned i = 0; i < sizeof(map) / sizeof(*map); i++)
        if (b & map[i].from) o |= map[i].to;
    return o;
}

static int stick_byte(int16_t v) { return (v + 32768) >> 8; }

// ================================ clients ====================================
typedef struct {
    uint32_t id;
    size_t size;
    uint8_t flags;
    uint8_t *data;
} kept_t;

typedef struct {
    volatile int used;              // the slot is taken
    volatile int ended;
    int owner;
    char join_id[17], name[64];
    int s4, s6;                     // its own sockets
    int port4, port6;
    int forwarded;                  // the router forwards port4
    int outside;                    // a STUN server told us how we are seen
    sl_sess_t secure;
    struct sockaddr_storage cand[12];
    int ncand;
    struct sockaddr_storage peer;
    volatile int connected;
    long long born, heard, pad_tried;
    int pad;                        // extra controller, -1 = none
    unsigned pad_line;              // the connection it was made on
    uint32_t input_seq;
    int input_seen;

    pthread_mutex_t lock;           // queue, kept pictures, need_key
    uint8_t *q[QUEUE];
    uint16_t qlen[QUEUE];
    unsigned qhead, qtail;
    uint32_t frame;
    kept_t kept[KEPT];
    int need_key;
} client_t;

static client_t g_clients[MAX_CLIENTS];
static pthread_mutex_t g_clients_lock = PTHREAD_MUTEX_INITIALIZER;

static uint8_t *g_header;           // the picture's shape (SPS/PPS)
static size_t g_header_size;
static pthread_mutex_t g_header_lock = PTHREAD_MUTEX_INITIALIZER;

static void queue_locked(client_t *c, const uint8_t *p, size_t n) {
    if (c->qtail - c->qhead >= QUEUE) return;       // full: it is live, drop
    uint8_t *copy = malloc(n);
    if (!copy) return;
    memcpy(copy, p, n);
    c->q[c->qtail % QUEUE] = copy;
    c->qlen[c->qtail % QUEUE] = n;
    c->qtail++;
}

static void queue_picture_piece(client_t *c, uint32_t id, const uint8_t *s, size_t size,
                                uint8_t flags, unsigned i) {
    unsigned count = size ? (size + CHUNK - 1) / CHUNK : 1;
    if (i >= count) return;
    size_t len = size - (size_t)i * CHUNK;
    if (len > CHUNK) len = CHUNK;
    uint8_t p[10 + CHUNK];
    p[0] = P_VIDEO;
    p[1] = id >> 24; p[2] = id >> 16; p[3] = id >> 8; p[4] = id;
    p[5] = i >> 8; p[6] = i;
    p[7] = count >> 8; p[8] = count;
    p[9] = flags;
    memcpy(p + 10, s + (size_t)i * CHUNK, len);
    queue_locked(c, p, 10 + len);
}

static void queue_picture_locked(client_t *c, const uint8_t *s, size_t size, uint8_t flags) {
    uint32_t id = c->frame++;
    unsigned count = size ? (size + CHUNK - 1) / CHUNK : 1;
    if (count > 2000) return;
    for (unsigned i = 0; i < count; i++) queue_picture_piece(c, id, s, size, flags, i);
    kept_t *k = &c->kept[id % KEPT];
    free(k->data);
    k->data = malloc(size);
    if (k->data) { memcpy(k->data, s, size); k->id = id; k->size = size; k->flags = flags; }
    else k->size = 0;
}

static uint8_t video_flags(const uint8_t *s, size_t n) {
    uint8_t flags = 0;
    for (size_t i = 0; i + 3 < n; i++) {
        if (s[i] || s[i + 1] || s[i + 2] != 1) continue;
        int t = s[i + 3] & 0x1f;
        if (t == 5) return flags | FLAG_KEY;
        if (t == 7) flags |= FLAG_HEADER;
        else if (t == 1) return flags;
        i += 3;
    }
    return flags;
}

void play_picture(const uint8_t *s, size_t size) {
    uint8_t flags = video_flags(s, size);
    if (flags & FLAG_HEADER) {
        pthread_mutex_lock(&g_header_lock);
        uint8_t *copy = malloc(size);
        if (copy) {
            memcpy(copy, s, size);
            free(g_header);
            g_header = copy;
            g_header_size = size;
        }
        pthread_mutex_unlock(&g_header_lock);
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_t *c = &g_clients[i];
        if (!c->used || !c->connected || c->ended) continue;
        pthread_mutex_lock(&c->lock);
        if (!c->connected || c->ended) {            // left while we waited
            pthread_mutex_unlock(&c->lock);
            continue;
        }
        if (c->need_key) {
            if (!(flags & FLAG_KEY)) {
                if (flags & FLAG_HEADER) queue_picture_locked(c, s, size, flags);
                else engine_want_key_picture();
                pthread_mutex_unlock(&c->lock);
                continue;
            }
            // the decoder wants to know the picture's shape first
            if (!(flags & FLAG_HEADER)) {
                pthread_mutex_lock(&g_header_lock);
                if (g_header) queue_picture_locked(c, g_header, g_header_size, FLAG_HEADER);
                pthread_mutex_unlock(&g_header_lock);
            }
            c->need_key = 0;
        }
        queue_picture_locked(c, s, size, flags);
        pthread_mutex_unlock(&c->lock);
    }
}

// ---- sound: IMA ADPCM, every packet with its own starting state -------------
typedef struct { int value, step; } adpcm_t;

static const int adpcm_steps[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
    2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
    10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static const int adpcm_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static int adpcm_code(adpcm_t *c, int sample) {
    int step = adpcm_steps[c->step], diff = sample - c->value, code = 0;
    if (diff < 0) { code = 8; diff = -diff; }
    if (diff >= step) { code |= 4; diff -= step; }
    if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
    if (diff >= step >> 2) code |= 1;
    int d = step >> 3;
    if (code & 4) d += step;
    if (code & 2) d += step >> 1;
    if (code & 1) d += step >> 2;
    c->value += (code & 8) ? -d : d;
    if (c->value > 32767) c->value = 32767;
    if (c->value < -32768) c->value = -32768;
    c->step += adpcm_index[code];
    if (c->step < 0) c->step = 0;
    if (c->step > 88) c->step = 88;
    return code;
}

void play_sound(const int16_t *pcm, int frames) {
    static adpcm_t l, r;
    static uint16_t seq;
    for (int at = 0; at < frames; at += 480) {
        int count = frames - at < 480 ? frames - at : 480;
        uint8_t p[9 + 480];
        p[0] = P_AUDIO;
        p[1] = seq >> 8; p[2] = seq;
        seq++;
        p[3] = l.value & 0xff; p[4] = (l.value >> 8) & 0xff; p[5] = l.step;
        p[6] = r.value & 0xff; p[7] = (r.value >> 8) & 0xff; p[8] = r.step;
        for (int i = 0; i < count; i++) {
            int a = adpcm_code(&l, pcm[(at + i) * 2]);
            int b = adpcm_code(&r, pcm[(at + i) * 2 + 1]);
            p[9 + i] = a | (b << 4);
        }
        for (int k = 0; k < MAX_CLIENTS; k++) {
            client_t *c = &g_clients[k];
            if (!c->used || !c->connected || c->ended) continue;
            pthread_mutex_lock(&c->lock);
            if (c->connected && !c->ended) queue_locked(c, p, 9 + count);
            pthread_mutex_unlock(&c->lock);
        }
    }
}

void play_new_session(void) {
    pthread_mutex_lock(&g_header_lock);
    free(g_header);
    g_header = NULL;
    g_header_size = 0;
    pthread_mutex_unlock(&g_header_lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_t *c = &g_clients[i];
        if (!c->used) continue;
        pthread_mutex_lock(&c->lock);
        c->need_key = 1;
        pthread_mutex_unlock(&c->lock);
    }
}

int play_wanted(void) {
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (g_clients[i].used && g_clients[i].connected && !g_clients[i].ended) return 1;
    return 0;
}

// ---------------------------- one player -------------------------------------
static int same_address(const struct sockaddr_storage *a, const struct sockaddr_storage *b) {
    if (a->ss_family != b->ss_family) return 0;
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *x = (const void *)a, *y = (const void *)b;
        return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    const struct sockaddr_in6 *x = (const void *)a, *y = (const void *)b;
    return x->sin6_port == y->sin6_port && !memcmp(&x->sin6_addr, &y->sin6_addr, 16);
}

static void put_to(client_t *c, const uint8_t *plain, int n, const struct sockaddr_storage *to) {
    uint8_t frame[1100];
    if (n + SL_SEC_OVER > (int)sizeof(frame)) return;
    int len = sl_sec_seal(&c->secure, plain, n, frame);   // only this thread sends
    if (to->ss_family == AF_INET && c->s4 >= 0)
        sendto(c->s4, frame, len, 0, (const struct sockaddr *)to, sizeof(struct sockaddr_in));
    else if (to->ss_family == AF_INET6 && c->s6 >= 0)
        sendto(c->s6, frame, len, 0, (const struct sockaddr *)to, sizeof(struct sockaddr_in6));
}

static void add_pad(client_t *c) {
    if (c->owner) return;
    // A new controller makes the console ask who holds it, and while it asks,
    // Remote Play does not start: so the picture comes first.
    if (!engine_has_picture()) return;
    c->pad_tried = now_ms();
    c->pad = pads_add(&c->pad_line);
    if (c->pad >= 0) say("%s: controller %d", c->name, c->pad);
}

static void apply_input(client_t *c, const uint8_t *p) {
    uint32_t buttons = (uint32_t)p[5] << 24 | p[6] << 16 | p[7] << 8 | p[8];
    int16_t lx = p[9] << 8 | p[10], ly = p[11] << 8 | p[12];
    int16_t rx = p[13] << 8 | p[14], ry = p[15] << 8 | p[16];
    uint8_t l2 = p[17], r2 = p[18];
    if (c->owner) {
        engine_owner_input(buttons, lx, ly, rx, ry, l2, r2);
        return;
    }
    if (c->pad < 0) return;
    int side = buttons & (1u << 18) ? 1 : buttons & (1u << 19) ? 2 : 0;
    char text[96];
    snprintf(text, sizeof(text), "s %d %x %d %d %d %d %u %u %d", c->pad, pad_bits(buttons),
             stick_byte(lx), stick_byte(ly), stick_byte(rx), stick_byte(ry), l2, r2, side);
    pthread_mutex_lock(&g_pads.lock);
    if (g_pads.line != c->pad_line || g_pads.sock < 0) c->pad = -1;
    else if (pads_write(text)) { pads_drop(); c->pad = -1; }
    pthread_mutex_unlock(&g_pads.lock);
}

// one player's voice to all the others: [P_VOICE][who][sound]
static void pass_voice(client_t *from, const uint8_t *p, int n) {
    uint8_t out[1 + 400];
    if (n < 5 || n > 400) return;
    out[0] = P_VOICE;
    out[1] = (uint8_t)(from - g_clients + 1);
    memcpy(out + 2, p + 1, n - 1);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_t *c = &g_clients[i];
        if (c == from || !c->used || !c->connected || c->ended) continue;
        pthread_mutex_lock(&c->lock);
        if (c->connected && !c->ended) queue_locked(c, out, n + 1);
        pthread_mutex_unlock(&c->lock);
    }
}

static void handle(client_t *c, const uint8_t *p, int n) {
    switch (p[0]) {
    case P_HELLO:
        if (n > 1 && p[1] == 0 && c->connected) {
            const uint8_t yes[] = { P_HELLO, 1 };
            put_to(c, yes, 2, &c->peer);
        }
        break;
    case P_INPUT:
        if (n >= 19) {
            uint32_t seq = (uint32_t)p[1] << 24 | p[2] << 16 | p[3] << 8 | p[4];
            if (c->input_seen && (int32_t)(seq - c->input_seq) <= 0) break;     // late
            c->input_seen = 1;
            c->input_seq = seq;
            apply_input(c, p);
        }
        break;
    case P_NACK:
        if (n >= 6) {
            uint32_t id = (uint32_t)p[1] << 24 | p[2] << 16 | p[3] << 8 | p[4];
            int wanted = p[5];
            pthread_mutex_lock(&c->lock);
            kept_t *k = &c->kept[id % KEPT];
            if (k->data && k->id == id && k->size) {
                if (!wanted)
                    for (unsigned i = 0; i < (k->size + CHUNK - 1) / CHUNK; i++)
                        queue_picture_piece(c, id, k->data, k->size, k->flags, i);
                else
                    for (int i = 0; i < wanted && 8 + i * 2 <= n; i++)
                        queue_picture_piece(c, id, k->data, k->size, k->flags, p[6 + i * 2] << 8 | p[7 + i * 2]);
            }
            pthread_mutex_unlock(&c->lock);
        }
        break;
    case P_KEYREQUEST:
        pthread_mutex_lock(&c->lock);
        c->need_key = 1;
        pthread_mutex_unlock(&c->lock);
        engine_want_key_picture();
        break;
    case P_ASKAGAIN:
        if (c->owner || now_ms() - c->pad_tried < 3000) break;
        if (c->pad >= 0) { pads_remove(c->pad, c->pad_line); c->pad = -1; }
        add_pad(c);
        break;
    case P_VOICE:
        pass_voice(c, p, n);
        break;
    case P_BYE:
        say("%s left", c->name);
        announce(g_words->left, c->name);
        c->ended = 1;
        break;
    }
}

static void client_free(client_t *c) {
    c->ended = 1;
    c->connected = 0;
    if (c->pad >= 0) { pads_remove(c->pad, c->pad_line); c->pad = -1; }
    if (c->owner) engine_owner_input(0, 0, 0, 0, 0, 0, 0);
    pthread_mutex_lock(&c->lock);
    while (c->qhead != c->qtail) free(c->q[c->qhead++ % QUEUE]);
    for (int i = 0; i < KEPT; i++) { free(c->kept[i].data); c->kept[i].data = NULL; c->kept[i].size = 0; }
    pthread_mutex_unlock(&c->lock);
    if (c->forwarded) { upnp_close(c->port4); c->forwarded = 0; }
    if (c->s4 >= 0) close(c->s4);
    if (c->s6 >= 0) close(c->s6);
    c->s4 = c->s6 = -1;
    pthread_mutex_lock(&g_clients_lock);
    c->used = 0;
    pthread_mutex_unlock(&g_clients_lock);
}

// receives, sends what is queued, and reports the state, until the player goes
static void client_run(client_t *c) {
    uint8_t in[2048], plain[2048];
    long long greeted = 0, told = 0;
    while (!c->ended && !g_stop) {
        long long now = now_ms();
        if (!c->connected) {
            if (now - c->born > 20000) { say("%s could not be reached", c->name); break; }
            if (now - greeted > 150) {
                greeted = now;
                const uint8_t hello[] = { P_HELLO, 0 };
                for (int i = 0; i < c->ncand; i++) put_to(c, hello, 2, &c->cand[i]);
            }
        }

        pthread_mutex_lock(&c->lock);
        int pending = c->qtail != c->qhead;
        pthread_mutex_unlock(&c->lock);

        struct pollfd fds[2] = { { c->s4, POLLIN, 0 }, { c->s6, POLLIN, 0 } };
        poll(fds, 2, pending ? 1 : 4);
        for (int f = 0; f < 2; f++) {
            if (fds[f].fd < 0 || !(fds[f].revents & POLLIN)) continue;
            for (int burst = 0; burst < 32; burst++) {
                struct sockaddr_storage from;
                socklen_t fl = sizeof(from);
                memset(&from, 0, sizeof(from));
                int n = recvfrom(fds[f].fd, in, sizeof(in), MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
                if (n <= 0) break;
                int len = sl_sec_open(&c->secure, in, n, plain);
                if (len <= 0) continue;
                now = now_ms();
                if (!c->connected) {
                    c->peer = from;
                    c->heard = now;
                    c->connected = 1;
                    say("%s connected over %s", c->name, from.ss_family == AF_INET6 ? "IPv6" : "IPv4");
                    const uint8_t yes[] = { P_HELLO, 1 };
                    put_to(c, yes, 2, &from);
                    add_pad(c);
                    if (c->owner) announce(g_words->joined_as, c->name, 1);
                    else if (c->pad >= 0) announce(g_words->joined_as, c->name, c->pad + 2);
                    else announce(g_words->joined, c->name);
                    engine_want_key_picture();
                } else if (!same_address(&from, &c->peer)) {
                    if (now - c->heard < 1500) { if (plain[0] == P_HELLO) continue; }
                    else c->peer = from;        // genuine, and the old address is quiet
                }
                c->heard = now;
                handle(c, plain, len);
                if (c->ended) break;
            }
        }
        if (!c->connected) continue;

        for (int i = 0; i < 4; i++) {           // some 4000 packets a second at most
            uint8_t *p = NULL;
            int n = 0;
            pthread_mutex_lock(&c->lock);
            if (c->qtail != c->qhead) {
                p = c->q[c->qhead % QUEUE];
                n = c->qlen[c->qhead % QUEUE];
                c->qhead++;
            }
            pthread_mutex_unlock(&c->lock);
            if (!p) break;
            put_to(c, p, n, &c->peer);
            free(p);
        }

        now = now_ms();
        if (now - c->heard > 8000) {
            say("%s lost the connection", c->name);
            announce(g_words->lost, c->name);
            break;
        }
        if (now - told > 400) {
            told = now;
            if (c->pad >= 0 && c->pad_line != g_pads.line) c->pad = -1;
            if (!c->owner && c->pad < 0 && now - c->pad_tried > 5000) {
                add_pad(c);
                if (c->pad >= 0) announce(g_words->player, c->name, c->pad + 2);
            }
            uint8_t state = !engine_has_picture() ? S_NOPICTURE
                          : !c->owner && c->pad < 0 ? S_NOCONSOLE : S_PLAYING;
            uint8_t player = c->owner ? 1 : (c->pad >= 0 ? c->pad + 2 : 0);
            const uint8_t st[] = { P_STATE, state, player, 0 };
            put_to(c, st, 4, &c->peer);
        }
    }
    if (c->connected && g_stop) {
        const uint8_t st[] = { P_STATE, S_STOPPED, 0, 0 };
        for (int i = 0; i < 3; i++) put_to(c, st, 4, &c->peer);
    }
}

// ================================ addresses ==================================
static int stun_ask(int s, char *out, size_t size) {
    struct sockaddr_in srv;
    memset(&srv, 0, sizeof(srv));
    srv.sin_len = sizeof(srv);
    srv.sin_family = AF_INET;
    srv.sin_port = htons(19302);
    inet_pton(AF_INET, "74.125.250.129", &srv.sin_addr);
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo("stun.l.google.com", NULL, &hints, &ai) == 0 && ai) {
        srv.sin_addr = ((struct sockaddr_in *)ai->ai_addr)->sin_addr;
        freeaddrinfo(ai);
    }
    uint8_t req[20] = { 0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xa4, 0x42 };
    random_bytes(req + 8, 12);
    for (int attempt = 0; attempt < 3; attempt++) {
        sendto(s, req, sizeof(req), 0, (struct sockaddr *)&srv, sizeof(srv));
        long long until = now_ms() + 700;
        while (now_ms() < until) {
            struct pollfd fd = { s, POLLIN, 0 };
            if (poll(&fd, 1, 100) <= 0) continue;
            uint8_t r[512];
            int n = recv(s, r, sizeof(r), 0);
            if (n < 20 || r[0] != 1 || r[1] != 1 || memcmp(r + 8, req + 8, 12)) continue;
            for (int off = 20; off + 4 <= n;) {
                int type = r[off] << 8 | r[off + 1], len = r[off + 2] << 8 | r[off + 3];
                if (off + 4 + len > n) break;
                if (type == 0x0020 && len >= 8 && r[off + 5] == 1) {
                    snprintf(out, size, "%d.%d.%d.%d:%d", r[off + 8] ^ 0x21, r[off + 9] ^ 0x12,
                             r[off + 10] ^ 0xa4, r[off + 11] ^ 0x42, (r[off + 6] << 8 | r[off + 7]) ^ 0x2112);
                    return 0;
                }
                off += 4 + ((len + 3) & ~3);
            }
        }
    }
    return -1;
}

static int open_udp(int family, int *port) {
    int s = socket(family, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_storage a;
    memset(&a, 0, sizeof(a));
    socklen_t len;
    if (family == AF_INET) {
        struct sockaddr_in *x = (void *)&a;
        x->sin_len = len = sizeof(*x);
        x->sin_family = AF_INET;
    } else {
        struct sockaddr_in6 *x = (void *)&a;
        x->sin6_len = len = sizeof(*x);
        x->sin6_family = AF_INET6;
        int one = 1;
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
    }
    int big = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
    if (bind(s, (struct sockaddr *)&a, len) < 0 || getsockname(s, (struct sockaddr *)&a, &len) < 0) {
        close(s);
        return -1;
    }
    *port = ntohs(family == AF_INET ? ((struct sockaddr_in *)&a)->sin_port
                                    : ((struct sockaddr_in6 *)&a)->sin6_port);
    return s;
}

// the answer's list: "ip:port","[v6]:port",...
static void my_addresses(client_t *c, char *out, size_t size) {
    int n = 0, count = 0;
    char a[96];
    out[0] = 0;
#define ADD(text) do { if (count < 12 && n + (int)strlen(text) + 4 < (int)size) { \
        n += snprintf(out + n, size - n, "%s\"%s\"", count ? "," : "", text); count++; } } while (0)
    if (c->s4 >= 0 && upnp_open(c->port4, a, sizeof(a)) == 0) { c->forwarded = 1; ADD(a); }
    c->outside = 0;
    if (c->s4 >= 0 && stun_ask(c->s4, a, sizeof(a)) == 0) { c->outside = 1; ADD(a); }
    struct ifaddrs *ifa, *p;
    if (getifaddrs(&ifa) == 0) {
        for (p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_addr || (p->ifa_name && !strcmp(p->ifa_name, "lo0"))) continue;
            char ip[64];
            if (p->ifa_addr->sa_family == AF_INET && c->s4 >= 0) {
                struct sockaddr_in *x = (void *)p->ifa_addr;
                uint32_t v = ntohl(x->sin_addr.s_addr);
                if ((v >> 24) == 127 || (v >> 16) == 0xa9fe) continue;
                inet_ntop(AF_INET, &x->sin_addr, ip, sizeof(ip));
                snprintf(a, sizeof(a), "%s:%d", ip, c->port4);
                ADD(a);
            } else if (p->ifa_addr->sa_family == AF_INET6 && c->s6 >= 0) {
                struct sockaddr_in6 *x = (void *)p->ifa_addr;
                if ((x->sin6_addr.s6_addr[0] & 0xe0) != 0x20) continue;    // public only
                inet_ntop(AF_INET6, &x->sin6_addr, ip, sizeof(ip));
                snprintf(a, sizeof(a), "[%s]:%d", ip, c->port6);
                ADD(a);
            }
        }
        freeifaddrs(ifa);
    }
#undef ADD
}

static int parse_address(const char *text, struct sockaddr_storage *out) {
    char ip[80];
    const char *colon = strrchr(text, ':');
    if (!colon) return -1;
    int port = atoi(colon + 1);
    if (port <= 0 || port > 65535) return -1;
    memset(out, 0, sizeof(*out));
    if (text[0] == '[') {
        size_t n = colon - text - 2;
        if (colon - text < 3 || colon[-1] != ']' || n >= sizeof(ip)) return -1;
        memcpy(ip, text + 1, n);
        ip[n] = 0;
        struct sockaddr_in6 *x = (void *)out;
        x->sin6_len = sizeof(*x);
        x->sin6_family = AF_INET6;
        x->sin6_port = htons(port);
        return inet_pton(AF_INET6, ip, &x->sin6_addr) == 1 ? 0 : -1;
    }
    size_t n = colon - text;
    if (n >= sizeof(ip)) return -1;
    memcpy(ip, text, n);
    ip[n] = 0;
    struct sockaddr_in *x = (void *)out;
    x->sin_len = sizeof(*x);
    x->sin_family = AF_INET;
    x->sin_port = htons(port);
    return inet_pton(AF_INET, ip, &x->sin_addr) == 1 ? 0 : -1;
}

// ================================= meeting ===================================
typedef struct { int s; uint16_t id; } mqtt_t;

static int send_all(int s, const uint8_t *p, int n) {
    while (n > 0) {
        int r = send(s, p, n, 0);
        if (r <= 0) return -1;
        p += r; n -= r;
    }
    return 0;
}

static int recv_all(int s, uint8_t *p, int n) {
    while (n > 0) {
        int r = recv(s, p, n, 0);
        if (r <= 0) return -1;
        p += r; n -= r;
    }
    return 0;
}

static int put_length(uint8_t *p, int v) {
    int n = 0;
    do { uint8_t b = v % 128; v /= 128; if (v) b |= 0x80; p[n++] = b; } while (v);
    return n;
}

static int mqtt_open(mqtt_t *m, uint32_t ip) {
    m->id = 0;
    m->s = socket(AF_INET, SOCK_STREAM, 0);
    if (m->s < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = AF_INET;
    a.sin_port = htons(1883);
    a.sin_addr.s_addr = ip;
    struct timeval tv = { 5, 0 };
    setsockopt(m->s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(m->s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (__real_connect(m->s, (struct sockaddr *)&a, sizeof(a)) < 0) goto fail;
    uint8_t id[6], pk[64];
    char client[32];
    random_bytes(id, sizeof(id));
    int cl = snprintf(client, sizeof(client), "pthost%02x%02x%02x%02x%02x%02x",
                      id[0], id[1], id[2], id[3], id[4], id[5]);
    int n = 0;
    pk[n++] = 0x10;
    n += put_length(pk + n, 12 + cl);
    pk[n++] = 0; pk[n++] = 4; memcpy(pk + n, "MQTT", 4); n += 4;
    pk[n++] = 4; pk[n++] = 2; pk[n++] = 0; pk[n++] = 60;
    pk[n++] = 0; pk[n++] = cl; memcpy(pk + n, client, cl); n += cl;
    uint8_t ack[4];
    if (send_all(m->s, pk, n) || recv_all(m->s, ack, 4) || ack[0] != 0x20 || ack[3]) goto fail;
    return 0;
fail:
    close(m->s);
    m->s = -1;
    return -1;
}

static int mqtt_subscribe(mqtt_t *m, const char *topic) {
    uint8_t pk[128];
    int tl = strlen(topic), n = 0;
    pk[n++] = 0x82;
    n += put_length(pk + n, tl + 5);
    m->id++;
    pk[n++] = m->id >> 8; pk[n++] = m->id;
    pk[n++] = tl >> 8; pk[n++] = tl;
    memcpy(pk + n, topic, tl); n += tl;
    pk[n++] = 0;
    return send_all(m->s, pk, n);
}

static int mqtt_publish(mqtt_t *m, const char *topic, const uint8_t *data, int len) {
    uint8_t pk[2200];
    int tl = strlen(topic), n = 0;
    if (tl + len + 8 > (int)sizeof(pk)) return -1;
    pk[n++] = 0x30;
    n += put_length(pk + n, 2 + tl + len);
    pk[n++] = tl >> 8; pk[n++] = tl;
    memcpy(pk + n, topic, tl); n += tl;
    memcpy(pk + n, data, len); n += len;
    return send_all(m->s, pk, n);
}

// 1 = a message, 0 = nothing or something else, -1 = the line is gone
static int mqtt_read(mqtt_t *m, int ms, char *topic, int tsize, uint8_t *data, int dsize, int *len) {
    struct pollfd fd = { m->s, POLLIN, 0 };
    if (poll(&fd, 1, ms) <= 0) return 0;
    uint8_t h, b, buf[2200];
    if (recv_all(m->s, &h, 1)) return -1;
    int rl = 0, shift = 0;
    do {
        if (recv_all(m->s, &b, 1)) return -1;
        rl |= (b & 0x7f) << shift;
        shift += 7;
    } while ((b & 0x80) && shift < 28);
    int want = rl < (int)sizeof(buf) ? rl : (int)sizeof(buf);
    if (recv_all(m->s, buf, want)) return -1;
    for (int left = rl - want; left > 0;) {
        uint8_t junk[256];
        int r = recv(m->s, junk, left < 256 ? left : 256, 0);
        if (r <= 0) return -1;
        left -= r;
    }
    if ((h >> 4) != 3 || want < 2 || rl != want) return 0;
    int tl = buf[0] << 8 | buf[1];
    if (tl + 2 > want || tl >= tsize || want - 2 - tl > dsize) return 0;
    memcpy(topic, buf + 2, tl);
    topic[tl] = 0;
    *len = want - 2 - tl;
    memcpy(data, buf + 2 + tl, *len);
    return 1;
}

static void sha_of(const char *label, const char *code, uint8_t out[32]) {
    sl_sha_t s;
    sl_sha_init(&s);
    sl_sha_update(&s, label, strlen(label));
    sl_sha_update(&s, "|", 1);
    sl_sha_update(&s, code, strlen(code));
    sl_sha_final(&s, out);
}

static void topic_of(const char *code, char out[40]) {
    uint8_t h[32];
    sha_of("PS5PT-id-v1", code, h);
    int n = snprintf(out, 40, "ps5s/p/");
    for (int i = 0; i < 12; i++) n += snprintf(out + n, 40 - n, "%02X", h[i]);
}

static int meet_open(const uint8_t key[16], const uint8_t *f, int len, uint8_t *out) {
    if (len < 28) return -1;
    sl_gcm_t g;
    sl_gcm_init(&g, key);
    uint8_t tag[16];
    int n = len - 28;
    sl_gcm_crypt(&g, 1, f, NULL, 0, f + 12, out, n, tag);
    return sl_equal(tag, f + 12 + n, 16) ? n : -1;
}

static int meet_seal(const uint8_t key[16], const uint8_t *plain, int n, uint8_t *out) {
    sl_gcm_t g;
    sl_gcm_init(&g, key);
    random_bytes(out, 12);
    sl_gcm_crypt(&g, 0, out, NULL, 0, plain, out + 12, n, out + 12 + n);
    return n + 28;
}

// ---- the greeting of a player ---------------------------------------------
typedef struct {
    client_t *client;
    uint32_t node;
    char topic[64];
    uint8_t key[16];
} welcome_t;

static long hex4(const char *p) {
    long v = 0;
    for (int i = 0; i < 4; i++) {
        int c = p[i], d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

static int json_string(const char *j, const char *key, char *out, size_t size) {
    char pat[16];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(j, pat);
    if (!p) return -1;
    p += strlen(pat);
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1] == 'u') {        // the app writes Greek and the like this way
            long c = hex4(p + 2);
            if (c < 0) return -1;
            p += 6;
            if (c >= 0xd800 && c < 0xdc00 && p[0] == '\\' && p[1] == 'u') {
                long low = hex4(p + 2);
                if (low >= 0xdc00 && low < 0xe000) {
                    c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                    p += 6;
                }
            }
            if (c < 32 || (c >= 0xd800 && c < 0xe000)) continue;
            int len = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
            if (n + len >= size) break;         // never half a letter
            if (len == 1) out[n++] = (char)c;
            else {
                out[n++] = (char)(((0xf00 >> len) & 0xff) | (c >> (6 * (len - 1))));
                for (int i = len - 2; i >= 0; i--) out[n++] = (char)(0x80 | ((c >> (6 * i)) & 0x3f));
            }
            continue;
        }
        if (*p == '\\' && p[1]) p++;
        if (n + 1 < size) out[n++] = *p;
        p++;
    }
    out[n] = 0;
    return *p == '"' || n + 4 >= size ? 0 : -1;
}

// The greetings we have had, each with what we answered: a caller who asks
// again did not get it, and is told the same once more.
static pthread_mutex_t g_seen_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { char id[17]; int len; uint8_t sealed[1800]; } g_seen[64];
static unsigned g_seen_at;

static void send_answer(uint32_t node, const char *topic, const uint8_t key[16], const char *id,
                        const char *json) {
    uint8_t sealed[1800];
    int n = strlen(json);
    if (n + 28 > (int)sizeof(sealed)) return;
    int len = meet_seal(key, (const uint8_t *)json, n, sealed);
    pthread_mutex_lock(&g_seen_lock);
    for (int i = 0; i < 64; i++)
        if (!strcmp(g_seen[i].id, id)) {
            memcpy(g_seen[i].sealed, sealed, len);
            g_seen[i].len = len;
        }
    pthread_mutex_unlock(&g_seen_lock);
    mqtt_t m;
    if (mqtt_open(&m, node)) return;
    mqtt_publish(&m, topic, sealed, len);
    usleep(400 * 1000);                 // nothing promises delivery: say it twice
    mqtt_publish(&m, topic, sealed, len);
    usleep(200 * 1000);
    close(m.s);
}

static void *welcome_thread(void *arg) {
    welcome_t *w = arg;
    client_t *c = w->client;
    uint8_t secret[32], k[32];
    random_bytes(secret, sizeof(secret));

    memset(&c->secure, 0, sizeof(c->secure));
    for (int i = 0; i < 8; i++) {
        unsigned v = 0;
        sscanf(c->join_id + 2 * i, "%2x", &v);
        c->secure.sid[i] = v;
    }
    sl_part_t to_host = { "to-host", 7 }, to_guest = { "to-guest", 8 };
    sl_hmac(secret, &to_host, 1, k);
    sl_gcm_init(&c->secure.rx, k);
    sl_hmac(secret, &to_guest, 1, k);
    sl_gcm_init(&c->secure.tx, k);
    c->secure.valid = 1;

    c->s4 = open_udp(AF_INET, &c->port4);
    c->s6 = open_udp(AF_INET6, &c->port6);

    char list[900], b64[64], json[1100];
    my_addresses(c, list, sizeof(list));
    say("%s: answering (router %s, outside address %s, IPv6 %s)", c->name,
        c->forwarded ? "forwards" : "does not forward", c->outside ? "known" : "unknown",
        strchr(list, '[') ? "yes" : "no");
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0;
    for (int i = 0; i < 32; i += 3) {
        uint32_t v = secret[i] << 16 | (i + 1 < 32 ? secret[i + 1] << 8 : 0) | (i + 2 < 32 ? secret[i + 2] : 0);
        b64[o++] = abc[v >> 18 & 63];
        b64[o++] = abc[v >> 12 & 63];
        b64[o++] = i + 1 < 32 ? abc[v >> 6 & 63] : '=';
        b64[o++] = i + 2 < 32 ? abc[v & 63] : '=';
    }
    b64[o] = 0;
    snprintf(json, sizeof(json), "{\"c\":[%s],\"s\":\"%s\",\"e\":\"\"}", list, b64);
    send_answer(w->node, w->topic, w->key, c->join_id, json);

    c->born = now_ms();
    client_run(c);
    client_free(c);
    free(w);
    return NULL;
}

// copies what was answered before into `again`; its length, 0 while there is
// none yet, or -1 for a greeting that is new (and now noted)
static int seen_before(const char *id, uint8_t again[1800]) {
    int len = -1;
    pthread_mutex_lock(&g_seen_lock);
    for (int i = 0; i < 64; i++)
        if (!strcmp(g_seen[i].id, id)) {
            len = g_seen[i].len;
            memcpy(again, g_seen[i].sealed, len);
        }
    if (len < 0) {
        int i = g_seen_at++ % 64;
        snprintf(g_seen[i].id, 17, "%s", id);
        g_seen[i].len = 0;
    }
    pthread_mutex_unlock(&g_seen_lock);
    return len;
}

// `line` is the open connection the greeting arrived on
static void on_join(const char *j, uint32_t node, int owner, const char *base, const uint8_t key[16],
                    mqtt_t *line) {
    char id[24], name[64];
    if (json_string(j, "j", id, sizeof(id)) || strlen(id) != 16) return;
    for (int i = 0; i < 16; i++)
        if (!strchr("0123456789ABCDEFabcdef", id[i])) return;
    const char *t = strstr(j, "\"t\":");
    if (!t || llabs(strtoll(t + 4, NULL, 10) - (long long)time(NULL)) > 600) return;
    uint8_t again[1800];
    int told = seen_before(id, again);
    if (told >= 0) {                        // repeated, or by another broker
        char topic[96];
        snprintf(topic, sizeof(topic), "%s/%s", base, id);
        if (told > 0) mqtt_publish(line, topic, again, told);
        return;
    }
    if (json_string(j, "n", name, sizeof(name)) || !name[0]) snprintf(name, sizeof(name), "%s", g_words->nameless);

    welcome_t *w = calloc(1, sizeof(*w));
    if (!w) return;
    w->node = node;
    memcpy(w->key, key, 16);
    snprintf(w->topic, sizeof(w->topic), "%s/%s", base, id);

    client_t *c = NULL;
    pthread_mutex_lock(&g_clients_lock);
    int friends = 0;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (g_clients[i].used && !g_clients[i].owner) friends++;
    if (owner)                                  // the owner's old link gives way
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (g_clients[i].used && g_clients[i].owner) g_clients[i].ended = 1;
    if (owner || friends < 3)
        for (int i = 0; i < MAX_CLIENTS && !c; i++)
            if (!g_clients[i].used) c = &g_clients[i];
    if (c) {
        c->used = 1;
        c->ended = 0;
        c->connected = 0;
        c->owner = owner;
        c->s4 = c->s6 = -1;
        c->pad = -1;
        c->pad_tried = 0;
        c->forwarded = 0;
        c->input_seen = 0;
        c->qhead = c->qtail = 0;
        c->frame = 0;
        c->need_key = 1;
        c->ncand = 0;
        snprintf(c->join_id, sizeof(c->join_id), "%s", id);
        int o = 0;
        for (const char *p = name; *p && o < (int)sizeof(c->name) - 1; p++)
            if ((unsigned char)*p >= 32) c->name[o++] = *p;
        c->name[o] = 0;
    }
    pthread_mutex_unlock(&g_clients_lock);

    if (!c) {
        send_answer(node, w->topic, key, id, "{\"c\":[],\"s\":\"\",\"e\":\"full\"}");
        free(w);
        return;
    }
    const char *list = strstr(j, "\"c\":[");
    if (list) {
        const char *p = list + 5;
        while (c->ncand < 12) {
            while (*p == ',' || *p == ' ') p++;
            if (*p != '"') break;
            const char *end = strchr(++p, '"');
            if (!end) break;
            char a[96];
            if (end - p < (int)sizeof(a)) {
                memcpy(a, p, end - p);
                a[end - p] = 0;
                if (parse_address(a, &c->cand[c->ncand]) == 0) c->ncand++;
            }
            p = end + 1;
        }
    }
    say("%s is connecting (%s)", c->name, owner ? "owner" : "friend");
    w->client = c;
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 512 * 1024);
    if (pthread_create(&th, &at, welcome_thread, w)) { c->used = 0; free(w); }
    pthread_attr_destroy(&at);
}

// one broker: listen for greetings under both codes
static void *listen_thread(void *arg) {
    uint32_t node = (uint32_t)(uintptr_t)arg;
    char base[2][40], join[2][48], beat[80];
    uint8_t key[2][16], h[32], id[4];
    const char *code[2] = { g_owner_code, g_friend_code };
    for (int i = 0; i < 2; i++) {
        topic_of(code[i], base[i]);
        snprintf(join[i], sizeof(join[i]), "%s/j", base[i]);
        sha_of("PS5PT-key-v1", code[i], h);
        memcpy(key[i], h, 16);
    }
    random_bytes(id, sizeof(id));
    snprintf(beat, sizeof(beat), "%s/b%02x%02x%02x%02x", base[0], id[0], id[1], id[2], id[3]);

    int shown = -1;
    while (!g_stop) {
        mqtt_t m;
        if (mqtt_open(&m, node) == 0 && !mqtt_subscribe(&m, join[0]) && !mqtt_subscribe(&m, join[1])
            && !mqtt_subscribe(&m, beat)) {
            if (shown != 1) say("listening at a broker");
            shown = 1;
            // a word to itself now and then shows the broker still delivers
            long long heard = now_ms(), spoke = 0;
            while (!g_stop) {
                char topic[128];
                uint8_t data[2048], plain[2048];
                int len = 0;
                long long now = now_ms();
                if (now - spoke > 4000) {
                    spoke = now;
                    if (mqtt_publish(&m, beat, (const uint8_t *)".", 1)) break;
                }
                if (now - heard > 14000) break;
                int r = mqtt_read(&m, 500, topic, sizeof(topic), data, sizeof(data), &len);
                if (r < 0) break;
                if (!r) continue;
                heard = now_ms();
                for (int i = 0; i < 2; i++) {
                    if (strcmp(topic, join[i])) continue;
                    int n = meet_open(key[i], data, len, plain);
                    if (n > 0 && n < (int)sizeof(plain)) {
                        plain[n] = 0;
                        on_join((char *)plain, node, i == 0, base[i], key[i], &m);
                    }
                }
            }
        }
        if (m.s >= 0) close(m.s);
        for (int i = 0; i < 30 && !g_stop; i++) usleep(100 * 1000);
    }
    return NULL;
}

int play_start(const char *owner_code, const char *friend_code) {
    snprintf(g_owner_code, sizeof(g_owner_code), "%s", owner_code);
    snprintf(g_friend_code, sizeof(g_friend_code), "%s", friend_code);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        pthread_mutex_init(&g_clients[i].lock, NULL);
        g_clients[i].s4 = g_clients[i].s6 = -1;
        g_clients[i].pad = -1;
    }

    upnp_discover();

    // the app tries every address the broker's name gives, and these
    static const char *fixed[] = { "44.232.241.40", "13.57.198.118", "5.196.95.208", "34.243.217.54" };
    uint32_t node[12];
    int n = 0;
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo("broker.hivemq.com", NULL, &hints, &ai) == 0 && ai) {
        for (struct addrinfo *p = ai; p && n < 6; p = p->ai_next)
            node[n++] = ((struct sockaddr_in *)p->ai_addr)->sin_addr.s_addr;
        freeaddrinfo(ai);
    }
    for (int i = 0; i < 4 && n < 10; i++) {
        uint32_t a = inet_addr(fixed[i]);
        int have = 0;
        for (int k = 0; k < n; k++)
            if (node[k] == a) have = 1;
        if (!have) node[n++] = a;
    }
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256 * 1024);
    int started = 0;
    for (int i = 0; i < n; i++) {
        pthread_t th;
        if (!pthread_create(&th, &at, listen_thread, (void *)(uintptr_t)node[i])) started++;
    }
    pthread_attr_destroy(&at);
    say("asking %d brokers to listen", started);
    return started ? 0 : -1;
}

int play_players(void) {
    int n = 0;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (g_clients[i].used && g_clients[i].connected && !g_clients[i].ended) n++;
    return n;
}

void play_stop(void) {
    g_stop = 1;
    for (int i = 0; i < 30; i++) {
        int busy = 0;
        for (int k = 0; k < MAX_CLIENTS; k++) busy |= g_clients[k].used;
        if (!busy) break;
        usleep(100 * 1000);
    }
}
