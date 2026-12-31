// ==================== SUITE LINK (zero-infra remote access) ====================
// Included into main.c — shares its statics (dbg_log, sockets, helpers).
//
// Design: the console can't receive inbound connections behind NAT, but it
// CAN go outbound. So:
//   1. We ask the router itself to forward the remoteplayd ports via
//      UPnP IGD (SSDP discover -> SOAP AddPortMapping TCP 9295, UDP 9295-9297).
//   2. If a global IPv6 exists, that's an even better direct path.
//   3. The resulting public endpoint is published to a PUBLIC MQTT broker
//      (plain rendezvous — the broker never sees stream bytes, only the
//      endpoint advertisement + a "who wants me" ping).
//   4. The phone resolves code -> endpoint via the same broker, then runs
//      the normal Remote Play session straight to that endpoint.
//
// Rendezvous topics:
//   ps5s/l/<CODE>/req   — phones publish "HELLO" to ask for the endpoint
//   ps5s/l/<CODE>/info  — console publishes "SL1|<ip>|<v6>|<ts>"

#define SL_CODE_FILE   "/data/suite_link_code.txt"
#define SL_CODE_LEN    8
#define SL_MQTT_HOST   "broker.hivemq.com"
#define SL_MQTT_PORT   1883
#define SL_LOG_FILE    "/data/suite_link.log"
// The public relay nodes let 10 messages through at once and about 10 a
// second after that, and drop the rest without a word. So the TCP channels
// send few, large messages, at a pace below that.
#define SL_UP_MAX      40960     // largest app -> console relay message
#define SL_RL_TCP      32000     // TCP bytes per console -> app message
#define SL_PACE_MS     110
#define SL_PACE_BURST  8
#define SL_KEY_FILE    "/data/suite_link_key.txt"
#define SL_KEY_LEN     16
// The public broker's delivery can stall for half a minute and then hand
// everything over at once. So the console writes to itself and starts over on
// a connection that has gone quiet.
#define SL_HB_MS       2000
#define SL_STALL_MS    7000

#include "sl_secure.c"

#ifndef IPPROTO_TCP
#define IPPROTO_TCP 6
#endif
#ifndef TCP_NODELAY
#define TCP_NODELAY 1
#endif

// ---------- small utils ----------

static int sl_log_fd = -1;
static void sl_log(const char *fmt, ...) {
    if (sl_log_fd < 0) return;
    char b[512];
    // seconds since boot, so a delay shows in the log
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int h = snprintf(b, sizeof(b), "[%ld.%02ld] ", (long)ts.tv_sec,
                     ts.tv_nsec / 10000000);
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(b + h, sizeof(b) - h, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n > (int)sizeof(b) - h - 1) n = (int)sizeof(b) - h - 1;
    write(sl_log_fd, b, h + n);
}

static int sl_tcp_connect_addr(const struct sockaddr *sa, socklen_t slen,
                               int timeout_ms) {
    int s = socket(sa->sa_family, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int ok = 0;
    if (connect(s, sa, slen) == 0) ok = 1;
    else if (errno == EINPROGRESS) {
        struct pollfd pfd = { s, POLLOUT, 0 };
        if (poll(&pfd, 1, timeout_ms) > 0) {
            int e = 0; socklen_t el = sizeof(e);
            getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el);
            ok = (e == 0);
        }
    }
    fcntl(s, F_SETFL, fl);
    if (!ok) { close(s); return -1; }
    int nd = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
    struct timeval tv = { 3, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return s;
}

// resolve + connect; falls back to literal IPs when DNS is unavailable.
static int sl_tcp_connect(const char *host, int port,
                          const char **fallback_ips, int nfb) {
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[16];
    snprintf(ps, sizeof(ps), "%d", port);
    int s = -1;
    if (getaddrinfo(host, ps, &hints, &ai) == 0 && ai) {
        for (struct addrinfo *p = ai; p && s < 0; p = p->ai_next)
            s = sl_tcp_connect_addr(p->ai_addr, (socklen_t)p->ai_addrlen, 4000);
        freeaddrinfo(ai);
    }
    for (int i = 0; s < 0 && i < nfb; i++) {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        inet_pton(AF_INET, fallback_ips[i], &sa.sin_addr);
        s = sl_tcp_connect_addr((struct sockaddr *)&sa, sizeof(sa), 4000);
    }
    return s;
}

// ---------- console code ----------

static char g_sl_code[SL_CODE_LEN + 2];

static void sl_code_load(void) {
    FILE *f = fopen(SL_CODE_FILE, "r");
    if (f) {
        if (fgets(g_sl_code, sizeof(g_sl_code), f))
            g_sl_code[strcspn(g_sl_code, "\r\n")] = 0;
        fclose(f);
        if (strlen(g_sl_code) == SL_CODE_LEN) return;
    }
    // generate: unambiguous base32 (no 0/O/1/I)
    static const char ab[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    unsigned int r = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    unsigned char rb[SL_CODE_LEN];
    if (fd >= 0) { if (read(fd, rb, sizeof(rb)) != sizeof(rb)) fd = -1; }
    for (int i = 0; i < SL_CODE_LEN; i++) {
        if (fd < 0) { r = r * 1103515245 + 12345 + (unsigned)time(NULL) + i * 7919;
                      rb[i] = (unsigned char)(r >> 16); }
        g_sl_code[i] = ab[rb[i] % 32];
    }
    if (fd >= 0) close(fd);
    g_sl_code[SL_CODE_LEN] = 0;
    f = fopen(SL_CODE_FILE, "w");
    if (f) { fprintf(f, "%s\n", g_sl_code); fclose(f); }
    sl_log("sl: code=%s\n", g_sl_code);
}

// Set by CMD_SL_CODE "set:..." / "rekey:..." — sl_thread re-advertises under
// the new topics a few seconds later, so the answer still reaches whoever
// asked, even through the tunnel about to be dropped.
#define SL_RELOAD_DELAY_MS 3000
static volatile int g_sl_reload = 0;
static volatile int g_sl_cut = 0;       // the key changed: open links go too

const char *sl_get_code(void) { return g_sl_code; }

// Same alphabet as the generator: A-Z without I/O, digits 2-9.
static int sl_code_normalize(const char *code, char out[SL_CODE_LEN + 1]) {
    static const char ab[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    for (int i = 0; i < SL_CODE_LEN; i++) {
        char c = code[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (!c || !strchr(ab, c)) return -1;
        out[i] = c;
    }
    out[SL_CODE_LEN] = 0;
    return 0;
}

static int sl_code_save(const char *code) {
    FILE *f = fopen(SL_CODE_FILE, "w");
    if (!f) return -1;
    int ok = fprintf(f, "%s\n", code) > 0;
    return fclose(f) == 0 && ok ? 0 : -1;
}

// Validate + persist a user-chosen code. Returns 0 on success.
int sl_set_code(const char *code) {
    char norm[SL_CODE_LEN + 1];
    if (!code || strlen(code) != SL_CODE_LEN ||
        sl_code_normalize(code, norm) != 0 || sl_code_save(norm) != 0) return -1;
    memcpy(g_sl_code, norm, sizeof(norm));
    g_sl_reload = 1;
    sl_log("sl: link code set to %s\n", g_sl_code);
    return 0;
}

// ---------- link key ----------

// Real randomness or nothing: a guessable key or nonce would be worse than
// no remote access at all.
static int sl_random(void *buf, int n) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        int r = read(fd, buf, n);
        close(fd);
        if (r == n) return 0;
    }
#ifdef KERN_ARND
    int mib[2] = { CTL_KERN, KERN_ARND };
    size_t len = (size_t)n;
    if (sysctl(mib, 2, buf, &len, NULL, 0) == 0 && len == (size_t)n) return 0;
#endif
    return -1;
}

static char g_sl_key[SL_KEY_LEN + 2];

// Read the console's key, or make one on the first run. It never goes to the
// broker or the log: apps fetch it over the home network (CMD_SL_CODE).
static void sl_key_load(void) {
    static const char ab[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    FILE *f = fopen(SL_KEY_FILE, "r");
    if (f) {
        if (!fgets(g_sl_key, sizeof(g_sl_key), f)) g_sl_key[0] = 0;
        g_sl_key[strcspn(g_sl_key, "\r\n")] = 0;
        fclose(f);
        if (strlen(g_sl_key) == SL_KEY_LEN && strspn(g_sl_key, ab) == SL_KEY_LEN) {
            sl_sec_set_key(g_sl_key);
            return;
        }
    }
    unsigned char rb[SL_KEY_LEN];
    if (sl_random(rb, sizeof(rb)) != 0) {
        g_sl_key[0] = 0;
        sl_log("sl: no randomness — remote access disabled\n");
        return;
    }
    for (int i = 0; i < SL_KEY_LEN; i++) g_sl_key[i] = ab[rb[i] % 32];
    g_sl_key[SL_KEY_LEN] = 0;
    int fd = open(SL_KEY_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) { write(fd, g_sl_key, SL_KEY_LEN); write(fd, "\n", 1); close(fd); }
    sl_sec_set_key(g_sl_key);
}

const char *sl_get_key(void) { return g_sl_have_psk ? g_sl_key : ""; }

// New code and key in one step, "CODE:KEY". The app makes the key, so it
// knows it even if the answer is lost. Links opened with the old one are
// closed a few seconds later.
int sl_set_link(const char *arg) {
    static const char ab[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    char code[SL_CODE_LEN + 1];
    if (!arg || strlen(arg) != SL_CODE_LEN + 1 + SL_KEY_LEN ||
        arg[SL_CODE_LEN] != ':' || sl_code_normalize(arg, code) != 0) return -1;
    const char *key = arg + SL_CODE_LEN + 1;
    if (strspn(key, ab) != SL_KEY_LEN || sl_code_save(code) != 0) return -1;

    int fd = open(SL_KEY_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    int ok = write(fd, key, SL_KEY_LEN) == SL_KEY_LEN && write(fd, "\n", 1) == 1;
    close(fd);
    if (!ok) return -1;

    memcpy(g_sl_code, code, sizeof(code));
    memcpy(g_sl_key, key, SL_KEY_LEN);
    g_sl_key[SL_KEY_LEN] = 0;
    sl_sec_set_key(g_sl_key);
    g_sl_cut = 1;
    g_sl_reload = 1;
    sl_log("sl: link code and key changed, code %s\n", g_sl_code);
    return 0;
}

// ---------- minimal MQTT 3.1.1 (QoS0 pub/sub) ----------

typedef struct {
    int sock;
    uint16_t pktid;
    long last_io_ms;
} sl_mqtt_t;

static long sl_now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int sl_put_vlen(uint8_t *p, int v) {          // MQTT remaining-length
    int n = 0;
    do { uint8_t b = v % 128; v /= 128; if (v) b |= 0x80; p[n++] = b; }
    while (v);
    return n;
}

static int sl_mqtt_write(sl_mqtt_t *m, const uint8_t *b, int n) {
    int off = 0;
    while (off < n) {
        int r = send(m->sock, b + off, n - off, 0);
        if (r <= 0) return -1;
        off += r;
    }
    m->last_io_ms = sl_now_ms();
    return 0;
}

// All MQTT writes go through this mutex — the relay bridge thread
// publishes dn frames while the main loop pings/publishes.
static pthread_mutex_t g_sl_io_mtx = PTHREAD_MUTEX_INITIALIZER;

static int sl_mqtt_write_locked(sl_mqtt_t *m, const uint8_t *b, int n) {
    pthread_mutex_lock(&g_sl_io_mtx);
    int r = sl_mqtt_write(m, b, n);
    pthread_mutex_unlock(&g_sl_io_mtx);
    return r;
}

// CONNECT on an open socket; 0 once the broker answers CONNACK.
static int sl_mqtt_hello(sl_mqtt_t *m, int sock, const char *clientid) {
    memset(m, 0, sizeof(*m));
    m->sock = sock;
    {   // ~450ms relay RTT hard-caps throughput at window/RTT — small
        // buffers starve the video stream before it leaves the console
        int bufsz = 1 << 20;
        setsockopt(m->sock, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));
        setsockopt(m->sock, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
        // a wedged broker connection must not hold the io mutex forever
        struct timeval stv = { 5, 0 };
        setsockopt(m->sock, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
    }
    uint8_t pk[128];
    int cidlen = strlen(clientid);
    int rl = 10 + 2 + cidlen;                       // varhdr + cid
    int n = 0;
    pk[n++] = 0x10;
    n += sl_put_vlen(pk + n, rl);
    pk[n++] = 0; pk[n++] = 4; memcpy(pk + n, "MQTT", 4); n += 4;
    pk[n++] = 4; pk[n++] = 0x02;                    // v3.1.1, clean session
    pk[n++] = 0; pk[n++] = 60;                      // keepalive 60s
    pk[n++] = (uint8_t)(cidlen >> 8); pk[n++] = (uint8_t)cidlen;
    memcpy(pk + n, clientid, cidlen); n += cidlen;
    if (sl_mqtt_write(m, pk, n) < 0) { close(m->sock); m->sock = -1; return -1; }
    uint8_t ack[4];
    int got = 0;
    while (got < 4) {                               // CONNACK
        int r = recv(m->sock, ack + got, 4 - got, 0);
        if (r <= 0) break;
        got += r;
    }
    if (got != 4 || ack[0] != 0x20 || ack[3] != 0) {
        sl_log("sl: mqtt connack bad r=%d\n", got);
        close(m->sock); m->sock = -1; return -1;
    }
    return 0;
}

// The name resolves to several independent nodes and some accept TCP without
// ever answering, so try each until one completes the MQTT greeting. The one
// that worked is tried first next time.
static int g_sl_mqtt_move = 0;       // the last node went quiet: try another

static int sl_mqtt_open(sl_mqtt_t *m, const char *clientid) {
    static const char *fb[] = { "44.232.241.40", "34.243.217.54", "18.195.7.199" };
    static uint32_t good = 0;
    uint32_t addr[12];
    int n = 0;
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(SL_MQTT_HOST, NULL, &hints, &ai) == 0 && ai) {
        for (struct addrinfo *p = ai; p && n < 8; p = p->ai_next)
            addr[n++] = ((struct sockaddr_in *)p->ai_addr)->sin_addr.s_addr;
        freeaddrinfo(ai);
    }
    for (int i = 0; i < 3 && n < 12; i++) addr[n++] = inet_addr(fb[i]);
    uint32_t avoid = g_sl_mqtt_move ? good : 0;
    if (g_sl_mqtt_move) { g_sl_mqtt_move = 0; good = 0; }

    for (int i = good ? -1 : 0; i < n; i++) {
        uint32_t a = i < 0 ? good : addr[i];
        if (i >= 0 && a == good) continue;          // already tried
        if (avoid && a == avoid) continue;
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(SL_MQTT_PORT);
        sa.sin_addr.s_addr = a;
        int s = sl_tcp_connect_addr((struct sockaddr *)&sa, sizeof(sa), 4000);
        if (s < 0) continue;
        if (sl_mqtt_hello(m, s, clientid) == 0) { good = a; return 0; }
    }
    good = 0;
    m->sock = -1;
    sl_log("sl: mqtt connect fail\n");
    return -1;
}

static int sl_mqtt_subscribe(sl_mqtt_t *m, const char *topic) {
    uint8_t pk[300];
    int tl = strlen(topic);
    int rl = 2 + 2 + tl + 1;
    int n = 0;
    pk[n++] = 0x82;
    n += sl_put_vlen(pk + n, rl);
    m->pktid++;
    pk[n++] = (uint8_t)(m->pktid >> 8); pk[n++] = (uint8_t)m->pktid;
    pk[n++] = (uint8_t)(tl >> 8); pk[n++] = (uint8_t)tl;
    memcpy(pk + n, topic, tl); n += tl;
    pk[n++] = 0;
    return sl_mqtt_write_locked(m, pk, n);
}

static int sl_mqtt_publish_bin(sl_mqtt_t *m, const char *topic,
                               const uint8_t *msg, int ml) {
    // sized for the largest relay batch: [chan][3][cnt]{len:2,data}x200
    // on a 48KB payload + topic + header (~3+2*200+48*1024 ≈ 49.6KB)
    static uint8_t pk[3 + 2 * 200 + 48 * 1024 + 128];
    int tl = strlen(topic);
    int rl = 2 + tl + ml;
    if (ml < 0 || rl + 5 > (int)sizeof(pk)) return -1;
    // the lock covers the shared buffer as well as the socket
    pthread_mutex_lock(&g_sl_io_mtx);
    int n = 0;
    pk[n++] = 0x30;
    n += sl_put_vlen(pk + n, rl);
    pk[n++] = (uint8_t)(tl >> 8); pk[n++] = (uint8_t)tl;
    memcpy(pk + n, topic, tl); n += tl;
    memcpy(pk + n, msg, ml); n += ml;
    int r = sl_mqtt_write(m, pk, n);
    pthread_mutex_unlock(&g_sl_io_mtx);
    return r;
}

static int sl_mqtt_publish(sl_mqtt_t *m, const char *topic, const char *msg) {
    return sl_mqtt_publish_bin(m, topic, (const uint8_t *)msg, strlen(msg));
}

// Reads one packet. Returns packet type (3=PUBLISH delivered, 9=SUBACK,
// 13=PINGRESP) or <=0 on timeout/error. topic/payload out on PUBLISH.
static int sl_mqtt_readpkt(sl_mqtt_t *m, int timeout_ms,
                           char *topic, int tsz, char *pl, int psz,
                           int *plen) {
    struct pollfd pfd = { m->sock, POLLIN, 0 };
    if (poll(&pfd, 1, timeout_ms) <= 0) return 0;
    uint8_t h;
    if (recv(m->sock, &h, 1, 0) != 1) return -1;
    int rl = 0, sh = 0; uint8_t b;
    do {
        if (recv(m->sock, &b, 1, 0) != 1) return -1;
        rl |= (b & 0x7f) << (7 * sh++);
    } while (b & 0x80 && sh < 4);
    static uint8_t buf[SL_UP_MAX + 256];   // main loop only
    int want = rl < (int)sizeof(buf) ? rl : (int)sizeof(buf);
    int got = 0;
    while (got < want) {
        int r = recv(m->sock, buf + got, want - got, 0);
        if (r <= 0) return -1;
        got += r;
    }
    {   // drop oversize tail WITHOUT clobbering the header we just parsed
        uint8_t junk[1024];
        while (got < rl) {
            int r = recv(m->sock, junk,
                         rl - got < (int)sizeof(junk) ? rl - got : (int)sizeof(junk), 0);
            if (r <= 0) break;
            got += r;
        }
    }
    m->last_io_ms = sl_now_ms();
    int type = h >> 4;
    if (type == 3 && got >= 2) {
        int tl = (buf[0] << 8) | buf[1];
        if (tl + 2 <= got) {
            int tl2 = tl < tsz - 1 ? tl : tsz - 1;
            memcpy(topic, buf + 2, tl2); topic[tl2] = 0;
            int pl2 = got - 2 - tl < psz ? got - 2 - tl : psz;
            memcpy(pl, buf + 2 + tl, pl2);
            if (psz > pl2) pl[pl2] = 0;
            if (plen) *plen = pl2;
        }
    }
    return type;
}

// ---------- UPnP IGD (SSDP + minimal SOAP) ----------

typedef struct {
    char base[128];        // http://ip:port
    char ctrl[256];        // control URL path
    char stype[64];        // WANIPConnection / WANPPPConnection
    char ext_ip[64];
    int  ok;
} sl_upnp_t;

static int sl_udp_probe(const char *ip, int port, const char *send, int slen,
                        char *resp, int rsz, int timeout_ms) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons(port);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    sendto(s, send, slen, 0, (struct sockaddr *)&sa, sizeof(sa));
    struct pollfd pfd = { s, POLLIN, 0 };
    int n = -1;
    if (poll(&pfd, 1, timeout_ms) > 0)
        n = recv(s, resp, rsz - 1, 0);
    close(s);
    if (n > 0) resp[n] = 0;
    return n;
}

static int sl_http_get(const char *base, const char *path, char *out, int osz) {
    char host[64]; int port = 80;
    const char *p = strstr(base, "://");
    p = p ? p + 3 : base;
    const char *colon = strchr(p, ':');
    if (colon) {
        int hl = colon - p; if (hl > 63) hl = 63;
        memcpy(host, p, hl); host[hl] = 0;
        port = atoi(colon + 1);
    } else {
        int hl = strlen(p); if (hl > 63) hl = 63;
        memcpy(host, p, hl); host[hl] = 0;
    }
    int s = sl_tcp_connect(host, port, NULL, 0);
    if (s < 0) return -1;
    char req[512];
    int rl = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
        path, host, port);
    send(s, req, rl, 0);
    int n = 0;
    while (n < osz - 1) {
        int r = recv(s, out + n, osz - 1 - n, 0);
        if (r <= 0) break;
        n += r;
    }
    close(s);
    out[n] = 0;
    return n;
}

static int sl_http_post_soap(const char *base, const char *ctrl,
                             const char *stype, const char *action,
                             const char *body, char *out, int osz) {
    char host[64]; int port = 80;
    const char *p = strstr(base, "://");
    p = p ? p + 3 : base;
    const char *colon = strchr(p, ':');
    if (colon) {
        int hl = colon - p; if (hl > 63) hl = 63;
        memcpy(host, p, hl); host[hl] = 0;
        port = atoi(colon + 1);
    } else {
        int hl = strlen(p); if (hl > 63) hl = 63;
        memcpy(host, p, hl); host[hl] = 0;
    }
    int s = sl_tcp_connect(host, port, NULL, 0);
    if (s < 0) return -1;
    char req[4096];
    int rl = snprintf(req, sizeof(req),
        "POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
        "SOAPAction: \"urn:schemas-upnp-org:service:%s#%s\"\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n%s",
        ctrl, host, port, stype, action, (int)strlen(body), body);
    send(s, req, rl, 0);
    int n = 0;
    while (n < osz - 1) {
        int r = recv(s, out + n, osz - 1 - n, 0);
        if (r <= 0) break;
        n += r;
    }
    close(s);
    out[n] = 0;
    return n;
}

static void sl_xml_tag(const char *xml, const char *tag, char *out, int osz) {
    char open[64], close_[72];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close_, sizeof(close_), "</%s>", tag);
    const char *a = strstr(xml, open);
    if (!a) { out[0] = 0; return; }
    a += strlen(open);
    const char *b = strstr(a, close_);
    if (!b) { out[0] = 0; return; }
    int n = b - a; if (n > osz - 1) n = osz - 1;
    memcpy(out, a, n); out[n] = 0;
}

// Discover IGD + WANIP/PPPConnection control URL. Returns 0 on success.
static int sl_upnp_refresh(sl_upnp_t *u) {
    memset(u, 0, sizeof(*u));
    static const char srch[] =
        "M-SEARCH * HTTP/1.1\r\n"
        "HOST: 239.255.255.250:1900\r\n"
        "MAN: \"ssdp:discover\"\r\n"
        "MX: 2\r\n"
        "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
    static char resp[2048];
    if (sl_udp_probe("239.255.255.250", 1900, srch, sizeof(srch) - 1,
                     resp, sizeof(resp), 2500) <= 0) {
        sl_log("sl: upnp no ssdp reply\n");
        return -1;
    }
    const char *lp = strcasestr(resp, "LOCATION:");
    if (!lp) return -1;
    lp += 9; while (*lp == ' ' || *lp == '\t') lp++;
    char loc[256]; int i = 0;
    while (lp[i] && lp[i] != '\r' && lp[i] != '\n' && i < 255) { loc[i] = lp[i]; i++; }
    loc[i] = 0;
    // base = scheme://host:port ; path = rest
    const char *pp = strstr(loc, "://");
    if (!pp) return -1;
    const char *slash = strchr(pp + 3, '/');
    int bl = slash ? slash - loc : (int)strlen(loc);
    if (bl > 127) bl = 127;
    memcpy(u->base, loc, bl); u->base[bl] = 0;
    const char *path = slash ? slash : "/";

    static char desc[8192];
    if (sl_http_get(u->base, path, desc, sizeof(desc)) <= 0) {
        sl_log("sl: upnp desc fetch fail\n");
        return -1;
    }
    // find WANIPConnection or WANPPPConnection service block
    const char *svc = strstr(desc, "WANIPConnection");
    if (!svc) svc = strstr(desc, "WANPPPConnection");
    if (!svc) { sl_log("sl: upnp no wan service\n"); return -1; }
    const char *ctl = strstr(svc, "<controlURL>");
    if (!ctl) return -1;
    // serviceType: "urn:schemas-upnp-org:service:XXX:n" — capture XXX:n
    const char *sn = strstr(desc, ":service:WANIPConnection:");
    if (!sn) sn = strstr(desc, ":service:WANPPPConnection:");
    if (sn) {
        const char *e = strchr(sn + 9, '<');
        int n = e ? (int)(e - (sn + 9)) : 0;
        if (n > 0 && n < (int)sizeof(u->stype)) {
            memcpy(u->stype, sn + 9, n); u->stype[n] = 0;
        }
    }
    if (!u->stype[0]) snprintf(u->stype, sizeof(u->stype), "WANIPConnection:1");
    sl_xml_tag(ctl, "controlURL", u->ctrl, sizeof(u->ctrl));
    // strip trailing whitespace
    int cl = strlen(u->ctrl);
    while (cl > 0 && (u->ctrl[cl-1] == ' ' || u->ctrl[cl-1] == '\r' ||
                      u->ctrl[cl-1] == '\n' || u->ctrl[cl-1] == '\t'))
        u->ctrl[--cl] = 0;
    if (!u->ctrl[0]) return -1;
    if (strncmp(u->ctrl, "http", 4) == 0) {
        // absolute control url — split into base+path
        const char *ap = strstr(u->ctrl, "://");
        const char *as = ap ? strchr(ap + 3, '/') : NULL;
        if (as) { memmove(u->ctrl, as, strlen(as) + 1); }
    }
    u->ok = 1;
    sl_log("sl: upnp %s %s%s\n", u->stype, u->base, u->ctrl);
    return 0;
}

static int sl_upnp_soap_map(sl_upnp_t *u, const char *proto, int ext, int in,
                            const char *inip, const char *desc) {
    char body[2048];
    snprintf(body, sizeof(body),
        "<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:AddPortMapping xmlns:u=\"urn:schemas-upnp-org:service:%s\">"
        "<NewRemoteHost></NewRemoteHost>"
        "<NewExternalPort>%d</NewExternalPort>"
        "<NewProtocol>%s</NewProtocol>"
        "<NewInternalPort>%d</NewInternalPort>"
        "<NewInternalClient>%s</NewInternalClient>"
        "<NewEnabled>1</NewEnabled>"
        "<NewPortMappingDescription>%s</NewPortMappingDescription>"
        "<NewLeaseDuration>0</NewLeaseDuration>"
        "</u:AddPortMapping></s:Body></s:Envelope>",
        u->stype, ext, proto, in, inip, desc);
    static char out[2048];
    int n = sl_http_post_soap(u->base, u->ctrl, u->stype, "AddPortMapping",
                              body, out, sizeof(out));
    int ok = n > 0 && (strstr(out, "AddPortMappingResponse") ||
                       strstr(out, "errorCode") == NULL);
    sl_log("sl: upnp map %s %d->%d %s\n", proto, ext, in, ok ? "ok" : "fail");
    return ok ? 0 : -1;
}

static int sl_upnp_get_ext_ip(sl_upnp_t *u, char *ip, int isz) {
    char body[1024];
    snprintf(body, sizeof(body),
        "<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:GetExternalIPAddress "
        "xmlns:u=\"urn:schemas-upnp-org:service:%s\"/></s:Body></s:Envelope>",
        u->stype);
    static char out[2048];
    if (sl_http_post_soap(u->base, u->ctrl, u->stype, "GetExternalIPAddress",
                          body, out, sizeof(out)) <= 0) return -1;
    sl_xml_tag(out, "NewExternalIPAddress", ip, isz);
    return ip[0] ? 0 : -1;
}

// ---------- ipv6 ----------

static int sl_global_v6(char *out, int osz) {
    struct ifaddrs *ifa, *p;
    if (getifaddrs(&ifa) != 0) return -1;
    int found = -1;
    for (p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET6) continue;
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)p->ifa_addr;
        // skip link-local fe80:: and loopback
        if (a->sin6_addr.s6_addr[0] == 0xfe &&
            (a->sin6_addr.s6_addr[1] & 0xc0) == 0x80) continue;
        // skip ::1 (all zero + last byte 1)
        if (a->sin6_addr.s6_addr[15] == 1) {
            int z = 1;
            for (int i = 0; i < 15; i++) if (a->sin6_addr.s6_addr[i]) z = 0;
            if (z) continue;
        }
        inet_ntop(AF_INET6, &a->sin6_addr, out, osz);
        found = 0;
    }
    freeifaddrs(ifa);
    return found;
}

char g_fake_peer[64] = "10.77.77.2";   // set by sl_ensure_fake_route; skip our own lo0 alias when picking the LAN ip
static void sl_lan_ip(char *out, int osz) {
    out[0] = 0;
    struct ifaddrs *ifa, *p;
    if (getifaddrs(&ifa) != 0) return;
    for (p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        struct sockaddr_in *a = (struct sockaddr_in *)p->ifa_addr;
        uint32_t ip = ntohl(a->sin_addr.s_addr);
        if ((ip >> 24) == 127) continue;
        if ((ip >> 24) == 169 && ((ip >> 16) & 0xff) == 254) continue;
        char ipb[64];
        inet_ntop(AF_INET, &a->sin_addr, ipb, sizeof ipb);
        if (g_fake_peer[0] && !strcmp(ipb, g_fake_peer)) continue;
        memcpy(out, ipb, osz);
        out[osz - 1] = 0;
        break;
    }
    freeifaddrs(ifa);
}

// ---------- foreign-peer source for the remoteplayd bridges ----------
// remoteplayd refuses to complete a takion association whose peer address
// is one of the console's own (the stateless INIT gets an ack; the stateful
// COOKIE is silently dropped — the same gate that 403s /rgst from a self
// peer). The regist daemon is stricter still: it only accepts pairing from
// a peer inside the console's own LAN subnet — a foreign-subnet source gets
// 403 "PIN invalid" even with the right digits. So bridge sockets get a
// fake source that is neither the console nor outside its subnet: an IP
// alias on lo0 inside the LAN range (e.g. 192.168.0.77) — kernel-delivered
// via the /32 host route, looking to remoteplayd like a LAN neighbor.
static int sl_fake_route_done = 0;
static void sl_ensure_fake_route(void) {
    if (sl_fake_route_done) return;
    // first resolve the LAN ip+mask so the fake peer lands inside the
    // console's subnet (regist daemon 403s foreign-subnet peers); a stale
    // alias from an older build (10.77.77.2) must NOT count as "done"
    uint32_t lan = 0, lmask = 0;
    struct ifaddrs *ifa, *p;
    if (getifaddrs(&ifa) == 0) {
        for (p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            if (p->ifa_name && !strcmp(p->ifa_name, "lo0")) continue;   // our alias lives on lo0 — never a "LAN"
            uint32_t a4 = ntohl(((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr);
            if ((a4 >> 24) == 127) continue;
            if ((a4 >> 24) == 169 && ((a4 >> 16) & 0xff) == 254) continue;
            char a4b[64]; inet_ntop(AF_INET,
                &((struct sockaddr_in *)p->ifa_addr)->sin_addr, a4b, sizeof a4b);
            if (g_fake_peer[0] && !strcmp(a4b, g_fake_peer)) continue;  // stale fake alias ≠ lan
            if (!lan && p->ifa_netmask) {
                lan = a4;
                lmask = ntohl(((struct sockaddr_in *)p->ifa_netmask)->sin_addr.s_addr);
            }
        }
        freeifaddrs(ifa);
    }
    if (lan && lmask) {
        // first free-ish host slot inside the subnet (.77 in a /24); skip the
        // network addr, broadcast, the console itself and the usual gateway .1
        uint32_t hostmask = ~lmask;
        uint32_t pick = 0x4D & hostmask;
        if (!pick) pick = hostmask;
        uint32_t fake = (lan & lmask) | pick;
        if (fake == lan || fake == (lan & lmask) || fake == (lan | hostmask) ||
            (fake & 0xff) == 1)
            fake = (lan & lmask) | ((pick + 1) & hostmask);
        snprintf(g_fake_peer, sizeof g_fake_peer, "%u.%u.%u.%u",
            (fake >> 24) & 255, (fake >> 16) & 255, (fake >> 8) & 255, fake & 255);
    }
    // idempotent: skip the ioctl if the (final, LAN-subnet) fake peer is
    // already aliased — e.g. set up by a previous payload instance
    if (getifaddrs(&ifa) == 0) {
        for (p = ifa; p && !sl_fake_route_done; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            char ip[64]; inet_ntop(AF_INET,
                &((struct sockaddr_in *)p->ifa_addr)->sin_addr, ip, sizeof ip);
            if (!strcmp(ip, g_fake_peer)) sl_fake_route_done = 1;
        }
        freeifaddrs(ifa);
    }
    if (sl_fake_route_done) return;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { sl_log("sl: alias sock fail %d\n", errno); return; }
    struct ifaliasreq ra;
    memset(&ra, 0, sizeof(ra));
    snprintf(ra.ifra_name, sizeof(ra.ifra_name), "lo0");
    struct sockaddr_in *a;
    a = (struct sockaddr_in *)&ra.ifra_addr;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET;
    inet_pton(AF_INET, g_fake_peer, &a->sin_addr);
    a = (struct sockaddr_in *)&ra.ifra_mask;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET;
    a->sin_addr.s_addr = 0xffffffff;
    a = (struct sockaddr_in *)&ra.ifra_broadaddr;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET;
    a->sin_addr.s_addr = 0;
    if (ioctl(s, SIOCAIFADDR, &ra) < 0)
        sl_log("sl: alias add fail %d\n", errno);
    else {
        sl_log("sl: alias %s on lo0\n", g_fake_peer);
        sl_fake_route_done = 1;   // only on success — retry if the ioctl failed
    }
    close(s);
}

// socket bound to the alias source — the daemon sees g_fake_peer, a LAN
// neighbor that is not the console itself.
static int sl_fake_peer_socket(int type, uint16_t dst_port, int dst_ip) {
    sl_ensure_fake_route();
    int s = socket(AF_INET, type, 0);
    if (s < 0) return -1;
    struct sockaddr_in b;
    memset(&b, 0, sizeof(b));
    b.sin_family = AF_INET;
    b.sin_port = 0;
    inet_pton(AF_INET, g_fake_peer, &b.sin_addr);
    if (bind(s, (struct sockaddr *)&b, sizeof(b)) < 0) {
        // Unbound = the socket would source the console's own address —
        // a self-peer that remoteplayd rejects anyway. Fail instead of
        // bridging with a poisoned source.
        sl_log("sl: fake bind fail %d\n", errno);
        close(s);
        return -1;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(dst_port);
    a.sin_addr.s_addr = htonl(dst_ip);
    if (type == SOCK_STREAM) {
        // bounded connect — a refused/timed-out SYN must not stall relay
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
        int rc = connect(s, (struct sockaddr *)&a, sizeof(a));
        if (rc < 0 && errno == EINPROGRESS) {
            fd_set wf; FD_ZERO(&wf); FD_SET(s, &wf);
            struct timeval tv = { 3, 0 };
            rc = select(s + 1, NULL, &wf, NULL, &tv);
            if (rc > 0) {
                int so = 0; socklen_t sl_ = sizeof(so);
                getsockopt(s, SOL_SOCKET, SO_ERROR, &so, &sl_);
                rc = so ? -1 : 0; if (so) errno = so;
            } else if (rc == 0) { rc = -1; errno = ETIMEDOUT; }
        }
        if (rc < 0) {
            sl_log("sl: fake tcp connect port %d fail %d\n", dst_port, errno);
            close(s); return -1;
        }
        sl_log("sl: fake tcp connect port %d ok\n", dst_port);
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);
        return s;
    }
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        int e = errno; close(s); errno = e; return -1;
    }
    return s;
}

// ---------- STUN (RFC 5389 binding request) ----------
static int sl_stun_ask(int s, const struct sockaddr_in *to, char *ip, int isz, int *port);

// s = the punch socket itself — the external mapping we learn is the one
// that matters: the peer fires at THIS socket's external ip:port.
static int sl_stun_public_addr(int s, char *ip, int isz, int *port) {
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    static const char *stun_hosts[] = { "stun.l.google.com", "stun.ekiga.net" };
    struct sockaddr_in srv;
    memset(&srv, 0, sizeof(srv));
    srv.sin_family = AF_INET; srv.sin_port = htons(19302);
    int have = 0;
    for (int h = 0; h < 2 && !have; h++) {
        if (getaddrinfo(stun_hosts[h], NULL, &hints, &ai) == 0 && ai) {
            memcpy(&srv.sin_addr, &((struct sockaddr_in *)ai->ai_addr)->sin_addr, 4);
            have = 1;
            freeaddrinfo(ai); ai = NULL;
        }
    }
    if (!have) { inet_pton(AF_INET, "74.125.250.129", &srv.sin_addr); }
    return sl_stun_ask(s, &srv, ip, isz, port);
}

// Asks one STUN server how it sees socket s.
static int sl_stun_ask(int s, const struct sockaddr_in *to, char *ip, int isz, int *port) {
    struct sockaddr_in srv = *to;

    // STUN binding request: type 0x0001, len 0, magic cookie + 12B txid
    uint8_t req[20] = { 0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xa4, 0x42 };
    unsigned int seed = (unsigned)time(NULL) ^ (unsigned)getpid();
    for (int i = 8; i < 20; i++) { seed = seed * 1103515245 + 12345; req[i] = seed >> 16; }
    int ok = -1;
    for (int tries = 0; tries < 3 && ok < 0; tries++) {
        sendto(s, req, 20, 0, (struct sockaddr *)&srv, sizeof(srv));
        struct pollfd pfd = { s, POLLIN, 0 };
        if (poll(&pfd, 1, 2000) <= 0) continue;
        uint8_t r[512];
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        int n = recvfrom(s, r, sizeof(r), 0, (struct sockaddr *)&from, &fl);
        if (n < 20 || r[0] != 0x01 || r[1] != 0x01) continue;
        if (memcmp(r + 8, req + 8, 12) != 0) continue;   // answer to another question
        // walk attributes for XOR-MAPPED-ADDRESS (0x0020) / MAPPED (0x0001)
        int off = 20;
        while (off + 4 <= n && ok < 0) {
            uint16_t at = (r[off] << 8) | r[off+1];
            uint16_t al = (r[off+2] << 8) | r[off+3];
            if (off + 4 + al > n) break;
            if ((at == 0x0020 || at == 0x0001) && al >= 8 && r[off+5] == 0x01) {
                // port(2) + address(4), in network order. The XOR form masks
                // them with the magic cookie byte for byte.
                static const uint8_t mask[6] = { 0x21, 0x12, 0x21, 0x12, 0xa4, 0x42 };
                uint8_t b[6];
                memcpy(b, r + off + 6, sizeof(b));
                if (at == 0x0020)
                    for (int i = 0; i < 6; i++) b[i] ^= mask[i];
                *port = (b[0] << 8) | b[1];
                snprintf(ip, isz, "%u.%u.%u.%u", b[2], b[3], b[4], b[5]);
                ok = 0;
            }
            off += 4 + ((al + 3) & ~3);
        }
    }
    return ok;                    // socket stays open — it's the punch socket
}

// ---------- punch + tunnel bridge ----------
//
// One punched UDP channel carries everything:
//   chan 0: remoteplayd TCP 9295 byte stream (reliable: seq/ack/retransmit)
//   chan 1..3: remoteplayd UDP 9295/9296/9297 datagrams (raw passthrough)
//   chan 4: suite protocol port byte stream
//
// Wire format:  [2B 0][2B magic 0x534C][1B type][2B chan][4B seq][payload]
//   type 0 = stream data (ack'd), 1 = ack, 2 = datagram, 3 = open, 4 = close
// Every packet travels sealed (sl_secure.c). The only clear packets are the
// signed hello/accept of the handshake.

#define SL_MAGIC   0x534C
#define SL_HDR     11
// Some paths (seen on a mobile network) silently drop packets over ~1050
// bytes on the wire, so nothing larger than SL_SPLIT is sent in one piece.
#define SL_MTU     900                  // reliable stream payload
#define SL_DGRAM   1400                 // largest datagram carried in one piece
#define SL_SPLIT   900                  // bigger ones go in two, if the app joins them
#define SL_WHOLE   (2 * SL_SPLIT)       // largest datagram carried in two
#define SL_PARTS   16                   // datagrams being joined
#define SL_WIN     64                   // unacked stream packets
#define SL_PUNCH_PORT 39295

typedef struct {
    uint32_t id;
    uint16_t chan;
    int have;                   // bit per part
    int len[2];
    uint8_t buf[SL_WHOLE];
} sl_join_t;

typedef struct {
    int sock;
    struct sockaddr_in peer;
    sl_sess_t sec;
    uint32_t send_seq;      // next seq for reliable stream data
    uint32_t recv_expect;   // next expected seq
    struct { uint32_t seq; uint16_t chan; int len; long last_ms; uint8_t buf[SL_MTU]; } rtx[SL_WIN];
    int rtx_n;
    int tcp_fd;             // local bridge to 127.0.0.1:9295
    int suite_fd;           // local bridge to 127.0.0.1:<g_bound_port>
    int udp_fds[3];         // local bridge sockets to 9295/9296/9297
    // per-chan conn tag — TCP frames carry [sess:2][conn:1] so stale
    // conns/sessions can never contaminate a fresh bridge
    uint16_t sess[5];
    uint8_t  conn[5];
    int peer_splits;            // the app joins two-part datagrams
    uint32_t split_id;
    sl_join_t part[SL_PARTS];
    uint8_t  plain[SL_HDR + SL_DGRAM + 64];
    uint8_t  wire[SL_HDR + SL_DGRAM + 64 + SL_SEC_OVER];
} sl_punch_t;

static long sl_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec*1000L + ts.tv_nsec/1000000L; }

// A newer punch request bumps the generation and the running tunnel leaves.
static volatile unsigned int g_sl_punch_gen = 0;
static volatile int g_sl_punch_active = 0;
static pthread_mutex_t g_sl_punch_mtx = PTHREAD_MUTEX_INITIALIZER;

static void sl_send_pkt(sl_punch_t *p, uint8_t type, uint16_t chan,
                        uint32_t seq, const void *pl, int plen) {
    uint8_t b[SL_HDR + SL_DGRAM];
    uint8_t w[sizeof(b) + SL_SEC_OVER];
    b[0] = 0; b[1] = 0; b[2] = (SL_MAGIC >> 8) & 0xff; b[3] = SL_MAGIC & 0xff;
    b[4] = type;
    b[5] = (chan >> 8) & 0xff; b[6] = chan & 0xff;
    b[7] = (seq >> 24) & 0xff; b[8] = (seq >> 16) & 0xff;
    b[9] = (seq >> 8) & 0xff; b[10] = seq & 0xff;
    if (plen > SL_DGRAM) return;            // never cut a packet short
    if (plen) memcpy(b + SL_HDR, pl, plen);
    int n = sl_sec_seal(&p->sec, b, SL_HDR + plen, w);
    sendto(p->sock, w, n, 0, (struct sockaddr *)&p->peer, sizeof(p->peer));
}

// payload of an open/keepalive packet: "I join two-part datagrams"
static const uint8_t sl_can_split = 1;

static void sl_note_splits(sl_punch_t *p, const uint8_t *pl, int plen) {
    if (plen >= 1 && pl[0] == sl_can_split) p->peer_splits = 1;
}

// one datagram from remoteplayd to the app
static void sl_punch_datagram(sl_punch_t *p, uint16_t chan,
                              const uint8_t *d, int n) {
    if (!p->peer_splits || n <= SL_SPLIT) {
        // too big to travel: dropped whole, never cut
        if (n <= SL_DGRAM) sl_send_pkt(p, 2, chan, 0, d, n);
        return;
    }
    if (n > SL_WHOLE) return;
    uint32_t id = p->split_id++;
    uint8_t part[1 + SL_SPLIT];
    for (int i = 0; i < 2; i++) {
        int len = i ? n - SL_SPLIT : SL_SPLIT;
        part[0] = (uint8_t)i;
        memcpy(part + 1, d + i * SL_SPLIT, len);
        sl_send_pkt(p, 5, chan, id, part, 1 + len);
    }
}

// one part from the app; the datagram goes on once both are here
static void sl_punch_part(sl_punch_t *p, uint16_t chan, uint32_t id,
                          const uint8_t *pl, int plen) {
    if (plen < 2 || pl[0] > 1 || plen - 1 > SL_SPLIT) return;
    int i = pl[0];
    sl_join_t *s = &p->part[id % SL_PARTS];
    if (!s->have || s->id != id || s->chan != chan) {
        s->id = id;
        s->chan = chan;
        s->have = 0;
    }
    memcpy(s->buf + i * SL_SPLIT, pl + 1, plen - 1);
    s->len[i] = plen - 1;
    s->have |= 1 << i;
    if (s->have != 3) return;
    s->have = 0;
    int fd = p->udp_fds[chan - 1];
    if (fd >= 0 && s->len[0] == SL_SPLIT) send(fd, s->buf, SL_SPLIT + s->len[1], 0);
}

// the caller polls the bridges only while the window has room
static void sl_punch_reliable_send(sl_punch_t *p, uint16_t chan,
                                   const void *pl, int plen) {
    if (p->rtx_n >= SL_WIN || plen > SL_MTU) return;
    int i = p->rtx_n++;
    uint32_t seq = p->send_seq++;
    p->rtx[i].seq = seq;
    p->rtx[i].chan = chan;
    p->rtx[i].len = plen;
    p->rtx[i].last_ms = sl_ms();
    if (plen) memcpy(p->rtx[i].buf, pl, plen);
    sl_send_pkt(p, 0, chan, seq, pl, plen);
}

static void sl_punch_ack(sl_punch_t *p, uint32_t seq) {
    for (int i = 0; i < p->rtx_n; i++) {
        if (p->rtx[i].seq == seq) {
            memmove(&p->rtx[i], &p->rtx[i + 1], (p->rtx_n - i - 1) * sizeof(p->rtx[0]));
            p->rtx_n--;
            return;
        }
    }
}

// retransmit unacked stream data every 500ms
static void sl_punch_rtx(sl_punch_t *p) {
    long now = sl_ms();
    for (int i = 0; i < p->rtx_n; i++) {
        if (now - p->rtx[i].last_ms > 500) {
            p->rtx[i].last_ms = now;
            sl_send_pkt(p, 0, p->rtx[i].chan, p->rtx[i].seq,
                        p->rtx[i].buf, p->rtx[i].len);
        }
    }
}

// UDP bridges to remoteplayd (from the LAN-neighbour alias: the daemon
// refuses takion from itself). The TCP bridges open on first use.
static void sl_open_local_udp(sl_punch_t *p) {
    char lan[64] = {0};
    sl_lan_ip(lan, sizeof(lan));
    for (int i = 0; i < 3; i++) {
        int s = lan[0] ? sl_fake_peer_socket(SOCK_DGRAM, 9295 + i,
                                             ntohl(inet_addr(lan)))
                       : -1;
        if (s < 0) {
            s = socket(AF_INET, SOCK_DGRAM, 0);
            if (s < 0) continue;
            struct sockaddr_in t;
            memset(&t, 0, sizeof(t));
            t.sin_family = AF_INET;
            t.sin_addr.s_addr = inet_addr(lan[0] ? lan : "127.0.0.1");
            t.sin_port = htons(9295 + i);
            connect(s, (struct sockaddr *)&t, sizeof(t));
        }
        int rcv = 1 << 20;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
        p->udp_fds[i] = s;
    }
}

static void sl_write_all_fd(int fd, const uint8_t *d, int n) {
    int off = 0;
    while (off < n) {
        int w = send(fd, d + off, n - off, 0);
        if (w <= 0) return;
        off += w;
    }
}

// one in-order reliable packet for a TCP chan
static void sl_punch_stream(sl_punch_t *p, uint16_t chan,
                            const uint8_t *pl, int plen) {
    if ((chan != 0 && chan != 4) || plen < 3) return;
    int *fdp = (chan == 4) ? &p->suite_fd : &p->tcp_fd;
    // payload starts with [sess:2][conn:1] — pins the frame to one conn;
    // stale tags drop, new tags reset
    uint16_t ts = (pl[0] << 8) | pl[1];
    uint8_t  tc = pl[2];
    int8_t cd = (int8_t)(tc - p->conn[chan]);
    if (ts == p->sess[chan] && cd < 0) return;          // stale conn's data
    if (ts != p->sess[chan] || cd != 0 || *fdp < 0) {
        if (*fdp >= 0) { close(*fdp); *fdp = -1; }
        p->sess[chan] = ts; p->conn[chan] = tc;
        char lan[64] = {0};
        sl_lan_ip(lan, sizeof(lan));
        if (chan != 4 && lan[0])
            *fdp = sl_fake_peer_socket(SOCK_STREAM, 9295, ntohl(inet_addr(lan)));
        else {
            struct sockaddr_in lo;
            memset(&lo, 0, sizeof(lo));
            lo.sin_family = AF_INET;
            inet_pton(AF_INET, "127.0.0.1", &lo.sin_addr);
            lo.sin_port = htons(chan == 4 ? g_bound_port : 9295);
            *fdp = sl_tcp_connect_addr((struct sockaddr *)&lo, sizeof(lo), 3000);
        }
    }
    if (*fdp >= 0 && plen > 3) sl_write_all_fd(*fdp, pl + 3, plen - 3);
}

// payload-side tunnel endpoint: punches to the phone endpoint learned via
// the rendezvous, then shuttles bytes both ways until the peer goes quiet.
// sock is the persistent punch socket (its STUN-discovered mapping is what
// the phone fires at; we must NOT close it on teardown).
typedef struct {
    int sock;
    struct sockaddr_in peer;
    unsigned int gen;
    sl_sess_t sec;
} sl_punch_req;

static void sl_punch_run(sl_punch_req *req) {
    int s = req->sock;
    struct sockaddr_in peer = req->peer;
    sl_punch_t *p = calloc(1, sizeof(*p));
    if (!p) return;
    p->tcp_fd = -1;
    p->suite_fd = -1;
    for (int i = 0; i < 3; i++) p->udp_fds[i] = -1;
    p->peer = peer;
    p->sock = s;
    p->sec = req->sec;

    // The phone may sit behind symmetric CGNAT: its real external port for
    // destination=us differs arbitrarily from its STUN-advertised one.
    // Strategy: quick burst at advertised port +-64, then sweep the common
    // CGN port range (1024-16383) for the remainder of the window. The first
    // sealed packet from the phone reveals where it really is.
    long t0 = sl_ms();
    int base = ntohs(peer.sin_port);
    int sweep = 1024;
    int open = 0;
    while (!open && sl_ms() - t0 < 12000 && req->gen == g_sl_punch_gen) {
        long el = sl_ms() - t0;
        int lo, hi;
        if (el < 1500)      { lo = base - 64;   hi = base + 64; }
        else                { lo = sweep;       hi = sweep + 700; }
        for (int tp = lo; tp <= hi; tp++) {
            if (tp <= 0 || tp >= 65536) continue;
            struct sockaddr_in t = peer;
            t.sin_port = htons((uint16_t)tp);
            sendto(s, p->sec.accept, SL_HS_LEN, 0, (struct sockaddr *)&t, sizeof(t));
        }
        if (el >= 1500) { sweep += 701; if (sweep > 16383) sweep = 1024; }
        for (int i = 0; i < 8 && !open; i++) {
            struct sockaddr_in from; socklen_t fl = sizeof(from);
            int n = recvfrom(s, p->wire, sizeof(p->wire), 0, (struct sockaddr *)&from, &fl);
            if (n <= 0) break;
            if (n == SL_HS_LEN && p->wire[0] == SL_T_HELLO) {
                // the phone's own probe: answer on the port it came from
                if (sl_sec_hello_ok(p->wire, n) && sl_sec_same_hello(&p->sec, p->wire))
                    sendto(s, p->sec.accept, SL_HS_LEN, 0, (struct sockaddr *)&from, fl);
                continue;
            }
            int m = sl_sec_open(&p->sec, p->wire, n, p->plain);
            if (m >= SL_HDR) {
                p->peer = from;
                open = 1;
                if (p->plain[4] == 3) sl_note_splits(p, p->plain + SL_HDR, m - SL_HDR);
            }
        }
        if (!open) usleep(40000);
    }
    if (!open) { sl_log("sl: punch failed\n"); free(p); return; }
    sl_log("sl: punch open to %08x:%d\n", ntohl(p->peer.sin_addr.s_addr), ntohs(p->peer.sin_port));
    sl_send_pkt(p, 3, 0, 0, &sl_can_split, 1);
    sl_open_local_udp(p);

    // relay loop: UDP<->bridges until 60s idle
    long last_rx = sl_ms();
    while (req->gen == g_sl_punch_gen) {
        struct pollfd fds[6];
        int room = p->rtx_n < SL_WIN;
        fds[0].fd = s;                          fds[0].events = POLLIN;
        fds[1].fd = room ? p->tcp_fd : -1;      fds[1].events = POLLIN;
        fds[2].fd = room ? p->suite_fd : -1;    fds[2].events = POLLIN;
        for (int i = 0; i < 3; i++) { fds[3 + i].fd = p->udp_fds[i]; fds[3 + i].events = POLLIN; }
        for (int i = 0; i < 6; i++) fds[i].revents = 0;
        poll(fds, 6, 100);
        long now = sl_ms();
        if (now - last_rx > 60000) break;    // idle → teardown

        // inbound from peer (drain what is queued)
        for (int k = 0; k < 64 && (fds[0].revents & POLLIN); k++) {
            struct sockaddr_in from; socklen_t fl = sizeof(from);
            int n = recvfrom(s, p->wire, sizeof(p->wire), 0, (struct sockaddr *)&from, &fl);
            if (n <= 0) break;
            if (n == SL_HS_LEN && p->wire[0] == SL_T_HELLO) {
                if (sl_sec_hello_ok(p->wire, n) && sl_sec_same_hello(&p->sec, p->wire))
                    sendto(s, p->sec.accept, SL_HS_LEN, 0, (struct sockaddr *)&from, fl);
                continue;
            }
            int m = sl_sec_open(&p->sec, p->wire, n, p->plain);
            const uint8_t *pkt = p->plain;
            if (m < SL_HDR || pkt[2] != ((SL_MAGIC >> 8) & 0xff) ||
                pkt[3] != (SL_MAGIC & 0xff)) continue;
            p->peer = from;                  // authentic: follow a NAT rebind
            last_rx = now;
            uint8_t type = pkt[4];
            uint16_t chan = (pkt[5] << 8) | pkt[6];
            uint32_t seq = ((uint32_t)pkt[7] << 24) | ((uint32_t)pkt[8] << 16) |
                           ((uint32_t)pkt[9] << 8) | pkt[10];
            const uint8_t *pl = pkt + SL_HDR;
            int plen = m - SL_HDR;
            if (type == 0) {             // reliable stream → local TCP
                // strictly in order: a later packet stays unacked so that
                // it comes again after the missing one
                if (seq > p->recv_expect) continue;
                sl_send_pkt(p, 1, 0, seq, NULL, 0);
                if (seq < p->recv_expect) continue;   // duplicate
                p->recv_expect++;
                sl_punch_stream(p, chan, pl, plen);
            } else if (type == 1) {      // ack
                sl_punch_ack(p, seq);
            } else if (type == 2 && chan >= 1 && chan <= 3) {
                int fd = p->udp_fds[chan - 1];
                if (fd >= 0) send(fd, pl, plen, 0);
            } else if (type == 3) {      // open / keepalive: answer it
                sl_note_splits(p, pl, plen);
                sl_send_pkt(p, 3, 0, 0, &sl_can_split, 1);
            } else if (type == 5 && chan >= 1 && chan <= 3) {
                sl_punch_part(p, chan, seq, pl, plen);
            } else if (type == 4) {      // close one chan's bridge
                // tag-matched: only a close for the live conn applies
                int *fdp = (chan == 4) ? &p->suite_fd
                         : (chan == 0) ? &p->tcp_fd : NULL;
                if (fdp && *fdp >= 0 && plen >= 3) {
                    uint16_t ts = (pl[0] << 8) | pl[1];
                    if (ts == p->sess[chan] && pl[2] == p->conn[chan]) {
                        close(*fdp); *fdp = -1;
                    }
                }
            }
        }
        // outbound: local TCPs → reliable stream (tag-prefixed like MQTT)
        for (int ci = 0; ci < 2; ci++) {
            int *fdp = ci == 0 ? &p->tcp_fd : &p->suite_fd;
            if (*fdp >= 0 && fds[1 + ci].fd == *fdp &&
                (fds[1 + ci].revents & (POLLIN | POLLHUP | POLLERR)) &&
                p->rtx_n < SL_WIN) {
                uint16_t c = ci == 0 ? 0 : 4;
                uint8_t tb[SL_MTU];
                tb[0] = p->sess[c] >> 8; tb[1] = p->sess[c] & 0xff;
                tb[2] = p->conn[c];
                int n = recv(*fdp, tb + 3, SL_MTU - 3, 0);
                if (n <= 0) {
                    sl_send_pkt(p, 4, c, 0, tb, 3);
                    close(*fdp); *fdp = -1;
                }
                else sl_punch_reliable_send(p, c, tb, n + 3);
            }
        }
        // outbound: local UDP → datagrams
        for (int i = 0; i < 3; i++) {
            if (!(fds[3 + i].revents & POLLIN)) continue;
            for (int k = 0; k < 64; k++) {
                uint8_t ub[2048];
                int n = recv(p->udp_fds[i], ub, sizeof(ub), 0);
                if (n <= 0) break;
                sl_punch_datagram(p, i + 1, ub, n);
            }
        }
        sl_punch_rtx(p);
    }

    if (p->tcp_fd >= 0) close(p->tcp_fd);
    if (p->suite_fd >= 0) close(p->suite_fd);
    for (int i = 0; i < 3; i++) if (p->udp_fds[i] >= 0) close(p->udp_fds[i]);
    // s (punch socket) stays open — it's shared across tunnels
    free(p);
    sl_log("sl: punch tunnel closed\n");
}

static void *sl_punch_thread(void *arg) {
    sl_punch_req *req = arg;
    // wait for the previous tunnel to let go of the socket
    for (;;) {
        pthread_mutex_lock(&g_sl_punch_mtx);
        if (req->gen != g_sl_punch_gen) {       // superseded while waiting
            pthread_mutex_unlock(&g_sl_punch_mtx);
            free(req);
            return NULL;
        }
        if (!g_sl_punch_active) {
            g_sl_punch_active = 1;
            pthread_mutex_unlock(&g_sl_punch_mtx);
            break;
        }
        pthread_mutex_unlock(&g_sl_punch_mtx);
        usleep(50000);
    }
    sl_punch_run(req);
    free(req);
    pthread_mutex_lock(&g_sl_punch_mtx);
    g_sl_punch_active = 0;
    pthread_mutex_unlock(&g_sl_punch_mtx);
    return NULL;
}

// ---------- MQTT relay (guaranteed fallback transport) ----------
//
// When neither side can be reached by UDP (CGNAT/symmetric), the broker
// itself carries the bytes. Frame on wire (binary MQTT payloads):
//   [chan:1][op:1][data]
//   chan 0 = TCP to remoteplayd:9295, 1..3 = UDP to remoteplayd:9295..9297,
//   chan 4 = TCP to the suite port. op 0 = stream, 1 = close, 2 = datagram.
// Topics: ps5s/l/<code>/up (phone->console), .../dn (console->phone).
// MQTT sits on one ordered TCP per direction — no seq/ack needed.

#define SL_RL_IDLE_MS 120000
#define SL_RL_CHUNK    1800

static sl_mqtt_t *g_sl_mqtt = NULL;              // main loop's session
static char       g_sl_dn_topic[64];             // ps5s/l/<code>/dn

typedef struct {
    int tcp9295;          // chan 0
    int udp[3];           // chans 1..3 (connected UDP to 9295/9296/9297)
    int suite;            // chan 4
    // TCP chans carry [sess:2][conn:1] tags so frames from old conns or
    // older client sessions can never contaminate a fresh conn
    uint16_t sess[5];
    uint8_t  conn[5];
    int running;
    long last_io_ms;
} sl_relay_t;
static sl_relay_t g_relay = { -1, { -1, -1, -1 }, -1,
                              {0,0,0,0,0}, {0,0,0,0,0}, 0, 0 };

static int sl_relay_open_chan(int chan) {
    int *fdp = NULL;
    if (chan == 0) fdp = &g_relay.tcp9295;
    else if (chan == 4) fdp = &g_relay.suite;
    else if (chan >= 1 && chan <= 3) fdp = &g_relay.udp[chan - 1];
    else return -1;
    if (*fdp >= 0) return *fdp;
    // remoteplayd rejects regist that arrives from a loopback peer — connect
    // to the console's LAN IP instead so the source looks like a LAN client.
    char lan[64] = {0};
    sl_lan_ip(lan, sizeof(lan));
    uint32_t dst = (chan == 4 || !lan[0]) ? 0x7f000001
                 : ntohl(inet_addr(lan));
    int s;
    if (chan != 4 && lan[0]) {
        // remoteplayd bridge — foreign peer source so the daemon doesn't
        // see the console talking to itself (takion cookie gate).
        s = sl_fake_peer_socket(
                (chan >= 1 && chan <= 3) ? SOCK_DGRAM : SOCK_STREAM,
                chan == 0 ? 9295 : 9294 + chan, dst);
        if (s < 0) return -1;
    } else if (chan >= 1 && chan <= 3) {
        s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) return -1;
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(9294 + chan);          // 9295..9297
        a.sin_addr.s_addr = htonl(dst);
        if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
            close(s); return -1;
        }
    } else {
        s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) return -1;
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(chan == 4 ? g_bound_port : 9295);
        a.sin_addr.s_addr = htonl(dst);
        if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
            close(s); return -1;
        }
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    if (chan == 0 || chan == 4) {
        int nd = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
    }
    if (chan >= 1 && chan <= 3) {
        // video bursts (~50 datagrams/frame) overflow a small kernel
        // buffer while the thread is busy publishing — give it headroom
        int rcv = 1 << 20;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    }
    *fdp = s;
    sl_log("sl: relay chan %d open -> %08x\n", chan, dst);
    return s;
}

static void sl_relay_close_chan(int chan) {
    int *fdp = chan == 0 ? &g_relay.tcp9295
           : chan == 4 ? &g_relay.suite
           : (chan >= 1 && chan <= 3) ? &g_relay.udp[chan - 1] : NULL;
    if (fdp && *fdp >= 0) { close(*fdp); *fdp = -1; }
}

static void sl_relay_close_all(void) {
    sl_relay_close_chan(0);
    sl_relay_close_chan(4);
    for (int i = 1; i <= 3; i++) sl_relay_close_chan(i);
}

// Encrypted sessions: the one in use, plus greetings not yet confirmed by a
// sealed frame — so a replayed greeting cannot push out the live session.
#define SL_PENDING 4
static sl_sess_t g_rl_sess;
static sl_sess_t g_rl_pend[SL_PENDING];
static int g_rl_pend_next = 0;
static pthread_mutex_t g_sl_sess_mtx = PTHREAD_MUTEX_INITIALIZER;

// console -> phone. Without a confirmed session nothing leaves.
static void sl_relay_publish(const uint8_t *frame, int len, int copies) {
    static uint8_t sealed[3 + 2 * 200 + 48 * 1024 + SL_SEC_OVER + 64];
    if (!g_sl_mqtt || len + SL_SEC_OVER > (int)sizeof(sealed)) return;
    pthread_mutex_lock(&g_sl_sess_mtx);
    int n = g_rl_sess.valid ? sl_sec_seal(&g_rl_sess, frame, len, sealed) : -1;
    pthread_mutex_unlock(&g_sl_sess_mtx);
    for (int i = 0; n > 0 && i < copies; i++)
        sl_mqtt_publish_bin(g_sl_mqtt, g_sl_dn_topic, sealed, n);
}

// phone -> console frame (decrypted)
static void sl_relay_on_frame(const uint8_t *pl, int plen) {
    if (plen < 2) return;
    int chan = pl[0], op = pl[1];
    g_relay.last_io_ms = sl_now_ms();
    const uint8_t *data = pl + 2;
    int dlen = plen - 2;
    if (chan == 0 || chan == 4) {
        // TCP chans: [chan][op][sess:2][conn:1][data] — tag pins every frame
        // to one conn; a tag mismatch means the bridge must be reset.
        if (plen < 5) return;
        uint16_t ts = (pl[2] << 8) | pl[3];
        uint8_t  tc = pl[4];
        data = pl + 5; dlen = plen - 5;
        if (op == 1) {
            if (ts == g_relay.sess[chan] && tc == g_relay.conn[chan])
                sl_relay_close_chan(chan);
            return;
        }
        if (op != 0) return;
        int8_t cd = (int8_t)(tc - g_relay.conn[chan]);
        if (ts == g_relay.sess[chan] && cd < 0) {
            sl_log("sl: relay rx c%d stale data %04x.%d\n", chan, ts, tc);
            return;
        }
        if (ts != g_relay.sess[chan] || cd != 0 ||
            (chan == 0 ? g_relay.tcp9295 : g_relay.suite) < 0) {
            sl_relay_close_chan(chan);      // new conn — drop the old bridge
            g_relay.sess[chan] = ts;
            g_relay.conn[chan] = tc;
        }
    } else {
        if (op == 1) { sl_relay_close_chan(chan); return; }
        if (op != 2) return;
    }
    sl_log("sl: relay rx c%d o%d %dB\n", chan, op, dlen);
    int fd = sl_relay_open_chan(chan);
    if (fd < 0) { sl_log("sl: relay c%d open fail\n", chan); return; }
    if (dlen > 0) {
        // sockets are nonblocking — a single send() can short-write or
        // EAGAIN; push the whole frame with a short drain budget
        int off = 0, tries = 0;
        int limit = (chan == 0 || chan == 4) ? 2500 : 50;   // TCP may not lose bytes
        while (off < dlen && tries < limit) {
            int w = send(fd, data + off, dlen - off, 0);
            if (w < 0) {
                if (errno == EAGAIN) { usleep(2000); tries++; continue; }
                break;
            }
            off += w;
            tries = 0;
        }
        if (off < dlen) {
            sl_log("sl: relay c%d send fail\n", chan);
            // TCP: dead conn — drop so next frame reopens. UDP: transient ICMP
            // unreachable — keep the socket or the source port changes and
            // remoteplayd drops the whole Takion flow.
            if (chan == 0 || chan == 4)
                sl_relay_close_chan(chan);
        }
    }
}

static void *sl_relay_thread(void *arg) {
    (void)arg;
    g_relay.last_io_ms = sl_now_ms();
    static uint8_t frame[5 + SL_RL_TCP];
    long pace = SL_PACE_BURST * SL_PACE_MS, pace_at = sl_now_ms();
    // outbound batch stats — lets us verify aggregation without app-side logs
    long st_last = sl_now_ms();
    int st_batches[4] = {0}, st_dgrams[4] = {0}, st_bytes[4] = {0};
    for (;;) {
        if (sl_now_ms() - g_relay.last_io_ms > SL_RL_IDLE_MS) break;
        long now0 = sl_now_ms();
        if (now0 - st_last >= 2000) {
            for (int c = 1; c <= 3; c++)
                if (st_batches[c])
                    sl_log("sl: tx c%d %d batches %d dgrams %dB (avg %d dg/batch)\n",
                           c, st_batches[c], st_dgrams[c], st_bytes[c],
                           st_dgrams[c] / st_batches[c]);
            memset(st_batches, 0, sizeof st_batches);
            memset(st_dgrams, 0, sizeof st_dgrams);
            memset(st_bytes, 0, sizeof st_bytes);
            st_last = now0;
        }
        int worked = 0;
        struct pollfd pf[5];
        int chans[5], nf = 0;
        int fds[5] = { g_relay.tcp9295, g_relay.udp[0],
                       g_relay.udp[1], g_relay.udp[2], g_relay.suite };
        int cids[5] = { 0, 1, 2, 3, 4 };
        pace += now0 - pace_at;
        pace_at = now0;
        if (pace > SL_PACE_BURST * SL_PACE_MS) pace = SL_PACE_BURST * SL_PACE_MS;
        int held = 0;               // a TCP chan waiting for its turn
        for (int i = 0; i < 5; i++) {
            if (fds[i] >= 0) {
                // left unread, the data backs up into the sender's socket
                if ((cids[i] == 0 || cids[i] == 4) && pace < SL_PACE_MS) { held = 1; continue; }
                pf[nf].fd = fds[i]; pf[nf].events = POLLIN; pf[nf].revents = 0;
                chans[nf] = cids[i]; nf++;
            }
        }
        if (nf == 0) { usleep(held ? 10000 : 250000); continue; }  // nothing to read — wait
        int r = poll(pf, nf, held ? 10 : 250);
        if (r > 0) {
            for (int i = 0; i < nf; i++) {
                if (!(pf[i].revents & (POLLIN | POLLERR | POLLHUP))) continue;
                int chan = chans[i];
                // the fd may have been closed (and even recycled) by
                // on_frame while we polled — never touch a stale fd
                int cur = chan == 0 ? g_relay.tcp9295
                        : chan == 4 ? g_relay.suite
                        : g_relay.udp[chan - 1];
                if (pf[i].fd != cur) continue;
                int off = (chan == 0 || chan == 4) ? 5 : 2;
                if ((chan == 0 || chan == 4) && pace < SL_PACE_MS) continue;
                int n = recv(pf[i].fd, frame + off,
                             (chan == 0 || chan == 4) ? SL_RL_TCP : SL_RL_CHUNK, 0);
                // gather what is still arriving: one large message, not many
                while ((chan == 0 || chan == 4) && n > 0 && n < SL_RL_TCP) {
                    struct pollfd more = { cur, POLLIN, 0 };
                    if (poll(&more, 1, 4) <= 0) break;
                    int k = recv(cur, frame + off + n, SL_RL_TCP - n, 0);
                    if (k <= 0) break;
                    n += k;
                }
                if (n <= 0 && chan >= 1 && chan <= 3)
                    continue;   // UDP: transient ICMP error — keep socket
                if (chan >= 1 && chan <= 3) {
                    // Video floods the pipe one datagram at a time — a
                    // per-datagram publish at ~1500pps overruns the broker's
                    // QoS0 queue toward the phone and loses most of each
                    // frame. Accumulate a whole burst into ONE publish:
                    //   [chan][3][count]{[len:2][data]}x  (~1 msg per frame)
                    // A burst's datagrams land within ms of each other —
                    // wait out a short window after each one so the batch
                    // actually fills instead of publishing 1-2 at a time.
                    static uint8_t batch[3 + 2 * 200 + 48 * 1024];
                    batch[0] = (uint8_t)chan; batch[1] = 3; batch[2] = 0;
                    int o = 3, cnt = 0;
                    long deadline = sl_now_ms() + 4;
                    for (;;) {
                        if (o + 2 + n > (int)sizeof(batch)) break;
                        batch[o] = (uint8_t)(n >> 8);
                        batch[o + 1] = (uint8_t)n;
                        memcpy(batch + o + 2, frame + off, n);
                        o += 2 + n; cnt++;
                        if (cnt >= 200 || o > 8192) break;
                        struct pollfd wf = { cur, POLLIN, 0 };
                        int wait = (int)(deadline - sl_now_ms());
                        if (wait <= 0 || poll(&wf, 1, wait) <= 0) break;
                        n = recv(cur, frame + off, SL_RL_CHUNK, 0);
                        if (n <= 0) break;
                    }
                    batch[2] = (uint8_t)cnt;
                    st_batches[chan]++; st_dgrams[chan] += cnt; st_bytes[chan] += o;
                    // QoS0 drops ~1% under load and one lost batch = 3-6
                    // corrupt frames; a duplicate makes that ~0.01%.
                    // The receiver discards the repeat.
                    sl_relay_publish(batch, o, chan == 2 ? 2 : 1);
                    g_relay.last_io_ms = sl_now_ms();
                    worked = 1;
                    continue;
                }
                frame[0] = chan;
                if (chan >= 1 && chan <= 3) frame[1] = 2;
                else {
                    frame[1] = (n <= 0) ? 1 : 0;
                    frame[2] = g_relay.sess[chan] >> 8;
                    frame[3] = g_relay.sess[chan] & 0xff;
                    frame[4] = g_relay.conn[chan];
                }
                if (n <= 0) {
                    // TCP conn closed — tell the phone, drop the bridge
                    sl_relay_publish(frame, off, 1);
                    pace -= SL_PACE_MS;
                    sl_relay_close_chan(chan);
                    continue;
                }
                sl_relay_publish(frame, off + n, 1);
                if (chan == 0 || chan == 4) pace -= SL_PACE_MS;
                g_relay.last_io_ms = sl_now_ms();
                worked = 1;
            }
        }
        if (!worked) usleep(5000);
    }
    g_relay.running = 0;        // mark dead BEFORE closing so a late /up
    sl_relay_close_all();       // frame can kick a fresh thread
    sl_log("sl: relay closed\n");
    return NULL;
}

static void sl_relay_kick(void) {
    if (g_relay.running) return;
    g_relay.running = 1;
    pthread_t th; pthread_attr_t pa;
    pthread_attr_init(&pa);
    pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);
    pthread_create(&th, &pa, sl_relay_thread, NULL);
    pthread_attr_destroy(&pa);
    sl_log("sl: relay started\n");
}

// Anything published on the up topic. Only a signed greeting or a sealed
// frame gets anywhere; unencrypted frames are ignored.
static void sl_relay_on_up(sl_mqtt_t *m, const uint8_t *pl, int plen) {
    static uint8_t plain[SL_UP_MAX];
    if (plen == SL_HS_LEN && pl[0] == SL_T_HELLO) {
        if (!sl_sec_hello_ok(pl, plen)) { sl_log("sl: relay greeting refused\n"); return; }
        uint8_t accept[SL_HS_LEN], ns[16];
        sl_sess_t *s = NULL;
        pthread_mutex_lock(&g_sl_sess_mtx);
        if (sl_sec_same_hello(&g_rl_sess, pl)) s = &g_rl_sess;
        for (int i = 0; !s && i < SL_PENDING; i++)
            if (sl_sec_same_hello(&g_rl_pend[i], pl)) s = &g_rl_pend[i];
        if (!s && sl_random(ns, sizeof(ns)) == 0) {
            s = &g_rl_pend[g_rl_pend_next++ % SL_PENDING];
            sl_sec_accept(s, pl, ns);
        }
        if (s) memcpy(accept, s->accept, SL_HS_LEN);
        pthread_mutex_unlock(&g_sl_sess_mtx);
        if (s) sl_mqtt_publish_bin(m, g_sl_dn_topic, accept, SL_HS_LEN);
        return;
    }
    if (plen < SL_SEC_OVER || pl[0] != SL_T_DATA || plen > (int)sizeof(plain)) return;

    int fresh = 0;
    pthread_mutex_lock(&g_sl_sess_mtx);
    int n = sl_sec_open(&g_rl_sess, pl, plen, plain);
    for (int i = 0; n < 0 && i < SL_PENDING; i++) {
        n = sl_sec_open(&g_rl_pend[i], pl, plen, plain);
        if (n >= 0) {                       // confirmed: it takes over
            g_rl_sess = g_rl_pend[i];
            g_rl_pend[i].valid = 0;
            fresh = 1;
        }
    }
    pthread_mutex_unlock(&g_sl_sess_mtx);
    if (n < 2) return;
    if (fresh) {
        sl_relay_close_all();
        memset(g_relay.sess, 0, sizeof(g_relay.sess));
        memset(g_relay.conn, 0, sizeof(g_relay.conn));
        sl_log("sl: relay session up\n");
    }
    if (plain[0] == 255) {                                   // keepalive
        g_relay.last_io_ms = sl_now_ms();
        // answering tells the app this console accepts large messages
        static const uint8_t big_ok[2] = { 255, 1 };
        uint8_t out[sizeof(big_ok) + SL_SEC_OVER];
        pthread_mutex_lock(&g_sl_sess_mtx);
        int k = g_rl_sess.valid ? sl_sec_seal(&g_rl_sess, big_ok, sizeof(big_ok), out) : -1;
        pthread_mutex_unlock(&g_sl_sess_mtx);
        if (k > 0) sl_mqtt_publish_bin(m, g_sl_dn_topic, out, k);
    }
    else sl_relay_on_frame(plain, n);
    sl_relay_kick();
}

// ---------- presence ----------

static char g_sl_pub_ip[64] = {0};
static int  g_sl_pub_port = 0;
static int  g_sl_punch_sock = -1;   // persistent UDP socket — STUN + punching
static int  g_sl_punch_lport = 0;   // its actual local port
static volatile int g_sl_sock_ready = 0;   // punch socket set up (or given up)
static volatile int g_sl_info_dirty = 0;   // fresh addresses to publish now

// ---------- housekeeping snapshot ----------
// STUN/UPnP/v6 discovery is SLOW — getaddrinfo has no timeout, SSDP waits
// 2.5s, and the SOAP chain is 6 blocking HTTP calls (~20-45s worst case).
// It must NEVER run on the mqtt read loop: that loop is the only path that
// dispatches /up relay frames, and a queued session-request frame would
// wait out the entire block (observed: session response ~20s late, after
// the phone's own timeout had already fired). This thread owns all of it
// and publishes a snapshot the read loop consumes.
typedef struct {
    char ext_ip[64];                    // UPnP external IP ("" if none)
    char pub_ip[64];                    // STUN public ip
    int  pub_port;
    char v6[INET6_ADDRSTRLEN];
    int  have_v6;
    int  have_upnp;
} sl_hk_t;
static sl_hk_t g_sl_hk;
static pthread_mutex_t g_sl_hk_mtx = PTHREAD_MUTEX_INITIALIZER;

static void *sl_housekeep_thread(void *arg) {
    (void)arg;
    // the punch socket is created by sl_thread shortly after start; without
    // one, addresses are still discovered
    while (!g_sl_sock_ready) sleep(1);
    sl_upnp_t u;
    memset(&u, 0, sizeof(u));
    for (;;) {
        sl_hk_t hk;
        memset(&hk, 0, sizeof(hk));
        if (g_sl_punch_active) {
            // a tunnel owns the socket — keep the last known endpoint
            pthread_mutex_lock(&g_sl_hk_mtx);
            snprintf(hk.pub_ip, sizeof(hk.pub_ip), "%s", g_sl_hk.pub_ip);
            hk.pub_port = g_sl_hk.pub_port;
            pthread_mutex_unlock(&g_sl_hk_mtx);
        } else if (g_sl_punch_sock >= 0 &&
                   sl_stun_public_addr(g_sl_punch_sock, hk.pub_ip, sizeof(hk.pub_ip),
                                       &hk.pub_port) == 0)
            sl_log("sl: stun endpoint %s:%d (local %d)\n",
                   hk.pub_ip, hk.pub_port, g_sl_punch_lport);
        if (sl_upnp_refresh(&u) == 0) {
            sl_upnp_get_ext_ip(&u, hk.ext_ip, sizeof(hk.ext_ip));
            char lanip[64];
            sl_lan_ip(lanip, sizeof(lanip));
            if (lanip[0]) {
                sl_upnp_soap_map(&u, "TCP", 9295, 9295, lanip, "PS5Suite-RP");
                sl_upnp_soap_map(&u, "UDP", 9295, 9295, lanip, "PS5Suite-RP");
                sl_upnp_soap_map(&u, "UDP", 9296, 9296, lanip, "PS5Suite-RP");
                sl_upnp_soap_map(&u, "UDP", 9297, 9297, lanip, "PS5Suite-RP");
                // suite protocol port — full remote management, not just RP
                sl_upnp_soap_map(&u, "TCP", g_bound_port, g_bound_port,
                                 lanip, "PS5Suite-Core");
            }
        }
        hk.have_upnp = u.ok;
        hk.have_v6 = sl_global_v6(hk.v6, sizeof(hk.v6)) == 0;
        pthread_mutex_lock(&g_sl_hk_mtx);
        g_sl_hk = hk;
        snprintf(g_sl_pub_ip, sizeof(g_sl_pub_ip), "%s", hk.pub_ip);
        g_sl_pub_port = hk.pub_port;
        pthread_mutex_unlock(&g_sl_hk_mtx);
        g_sl_info_dirty = 1;
        sleep(90);
    }
    return NULL;
}

static void sl_publish_info(sl_mqtt_t *m, const char *ext_ip, const char *v6) {
    char topic[64], msg[256];
    snprintf(topic, sizeof(topic), "ps5s/l/%s/info", g_sl_code);
    const char *ip = (ext_ip && ext_ip[0]) ? ext_ip : "-";
    // 4th field = suite protocol port. Over IPv6 every port is reachable
    // directly; over v4+UPnP we also map the same port for full-suite access.
    // 5th field = public v4 punch endpoint (from STUN) — phone and console
    // fire UDP at each other simultaneously to open a NAT hole.
    char pend[48] = "-";
    if (g_sl_pub_port > 0)
        snprintf(pend, sizeof(pend), "%s:%d", g_sl_pub_ip, g_sl_pub_port);
    // 6th field "k2": remote access needs the link key, traffic is encrypted
    snprintf(msg, sizeof(msg), "SL1|%s|%s|%ld|%d|%s|k2",
             ip, (v6 && v6[0]) ? v6 : "-", (long)time(NULL), g_bound_port, pend);
    sl_mqtt_publish(m, topic, msg);
    sl_log("sl: published %s\n", msg);
}

// ---------- suite port, sealed ----------
// A client that is not on the home network speaks this on the suite port:
//   app:     F5 'S' 'L' '2' + greeting        console: accept
// then records [len:4 big-endian][data frame] both ways. The app's first
// record is empty: it proves possession of the key before anything is
// connected behind it. A stream may not skip or reorder, so each direction
// expects consecutive counters.

#define SL_GATE_CHUNK (64 * 1024)

typedef struct {
    int remote, local;
    sl_sess_t sec;                  // the two directions use separate halves
    uint8_t up_wire[SL_GATE_CHUNK + SL_SEC_OVER], up_plain[SL_GATE_CHUNK];
    uint8_t dn_wire[4 + SL_GATE_CHUNK + SL_SEC_OVER], dn_plain[SL_GATE_CHUNK];
} sl_gate_t;

static int sl_recv_all(int fd, uint8_t *b, int n) {
    int got = 0;
    while (got < n) {
        int r = recv(fd, b + got, n - got, 0);
        if (r <= 0) return -1;
        got += r;
    }
    return 0;
}

static int sl_send_all(int fd, const uint8_t *b, int n) {
    int off = 0;
    while (off < n) {
        int r = send(fd, b + off, n - off, 0);
        if (r <= 0) return -1;
        off += r;
    }
    return 0;
}

// Next record from the client: plaintext length, or -1.
static int sl_gate_record(sl_gate_t *g, uint64_t expect) {
    uint8_t lb[4];
    if (sl_recv_all(g->remote, lb, 4) != 0) return -1;
    uint32_t len = ((uint32_t)lb[0] << 24) | ((uint32_t)lb[1] << 16) |
                   ((uint32_t)lb[2] << 8) | lb[3];
    if (len < SL_SEC_OVER || len > sizeof(g->up_wire)) return -1;
    if (sl_recv_all(g->remote, g->up_wire, (int)len) != 0) return -1;
    if (sl_sec_counter(g->up_wire) != expect) return -1;
    return sl_sec_open(&g->sec, g->up_wire, (int)len, g->up_plain);
}

// console -> client
static void *sl_gate_down(void *arg) {
    sl_gate_t *g = arg;
    for (;;) {
        int n = recv(g->local, g->dn_plain, sizeof(g->dn_plain), 0);
        if (n <= 0) break;
        int m = sl_sec_seal(&g->sec, g->dn_plain, n, g->dn_wire + 4);
        g->dn_wire[0] = (uint8_t)(m >> 24); g->dn_wire[1] = (uint8_t)(m >> 16);
        g->dn_wire[2] = (uint8_t)(m >> 8);  g->dn_wire[3] = (uint8_t)m;
        if (sl_send_all(g->remote, g->dn_wire, 4 + m) != 0) break;
    }
    shutdown(g->remote, SHUT_RDWR);
    shutdown(g->local, SHUT_RDWR);
    return NULL;
}

// open sealed connections (socket + 1; 0 = free)
#define SL_GATES 64
static int g_sl_gate_fd[SL_GATES];
static pthread_mutex_t g_sl_gate_mtx = PTHREAD_MUTEX_INITIALIZER;

static void sl_gate_track(int sock, int open) {
    int from = open ? 0 : sock + 1, to = open ? sock + 1 : 0;
    pthread_mutex_lock(&g_sl_gate_mtx);
    for (int i = 0; i < SL_GATES; i++)
        if (g_sl_gate_fd[i] == from) { g_sl_gate_fd[i] = to; break; }
    pthread_mutex_unlock(&g_sl_gate_mtx);
}

// Runs on the connection's own thread; the caller closes sock afterwards.
void sl_gate_run(int sock, uint8_t first) {
    uint8_t hello[SL_HS_LEN], ns[16];
    hello[0] = first;
    struct timeval tv = { 8, 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (sl_recv_all(sock, hello + 1, SL_HS_LEN - 1) != 0) return;
    if (!sl_sec_hello_ok(hello, SL_HS_LEN) || sl_random(ns, sizeof(ns)) != 0) {
        sl_log("sl: suite greeting refused\n");
        return;
    }
    sl_gate_t *g = malloc(sizeof(*g));
    if (!g) return;
    g->remote = sock;
    g->local = -1;
    sl_sec_accept(&g->sec, hello, ns);
    if (sl_send_all(sock, g->sec.accept, SL_HS_LEN) != 0 ||
        sl_gate_record(g, 0) != 0) {
        free(g);
        return;
    }
    tv.tv_sec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in lo;
    memset(&lo, 0, sizeof(lo));
    lo.sin_family = AF_INET;
    lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    lo.sin_port = htons(g_bound_port);
    g->local = sl_tcp_connect_addr((struct sockaddr *)&lo, sizeof(lo), 3000);
    if (g->local >= 0) {    // an idle app is not a dead one: no read timeout
        struct timeval none = { 0, 0 };
        setsockopt(g->local, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof(none));
    }
    pthread_t down;
    pthread_attr_t da;
    pthread_attr_init(&da);
    pthread_attr_setstacksize(&da, 512 * 1024);
    int made = g->local >= 0 ? pthread_create(&down, &da, sl_gate_down, g) : -1;
    pthread_attr_destroy(&da);
    if (made != 0) {
        if (g->local >= 0) close(g->local);
        free(g);
        return;
    }
    sl_gate_track(sock, 1);
    for (uint64_t expect = 1; ; expect++) {
        int n = sl_gate_record(g, expect);
        if (n < 0 || sl_send_all(g->local, g->up_plain, n) != 0) break;
    }
    shutdown(g->local, SHUT_RDWR);
    shutdown(sock, SHUT_RDWR);
    sl_gate_track(sock, 0);
    pthread_join(down, NULL);
    close(g->local);
    free(g);
}

// "ip:port|<hex greeting>" — the phone's public endpoint, signed with the
// link key. A valid one replaces whatever tunnel is running.
static void sl_on_punch_request(char *arg) {
    static uint8_t last_sid[8];
    char *hex = strchr(arg, '|');
    if (!hex || g_sl_punch_sock < 0) return;
    *hex++ = 0;
    char *colon = strrchr(arg, ':');
    if (!colon || strlen(hex) != SL_HS_LEN * 2) return;
    *colon = 0;
    uint8_t hello[SL_HS_LEN], ns[16];
    for (int i = 0; i < SL_HS_LEN; i++) {
        unsigned int v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) return;
        hello[i] = (uint8_t)v;
    }
    if (!sl_sec_hello_ok(hello, SL_HS_LEN)) { sl_log("sl: punch request refused\n"); return; }
    if (!memcmp(last_sid, hello + 4, 8)) return;            // repeated delivery

    sl_punch_req *req = calloc(1, sizeof(*req));
    if (!req) return;
    req->sock = g_sl_punch_sock;
    req->peer.sin_family = AF_INET;
    req->peer.sin_port = htons(atoi(colon + 1));
    if (inet_pton(AF_INET, arg, &req->peer.sin_addr) != 1 ||
        !req->peer.sin_addr.s_addr || sl_random(ns, sizeof(ns)) != 0) {
        free(req);
        return;
    }
    memcpy(last_sid, hello + 4, 8);
    sl_sec_accept(&req->sec, hello, ns);
    pthread_mutex_lock(&g_sl_punch_mtx);
    req->gen = ++g_sl_punch_gen;
    pthread_mutex_unlock(&g_sl_punch_mtx);
    pthread_t pt; pthread_attr_t pa;
    pthread_attr_init(&pa);
    pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&pt, &pa, sl_punch_thread, req) != 0) free(req);
    pthread_attr_destroy(&pa);
}

// The key changed: whoever is connected with the old one is let go.
static void sl_drop_links(void) {
    pthread_mutex_lock(&g_sl_punch_mtx);
    g_sl_punch_gen++;
    pthread_mutex_unlock(&g_sl_punch_mtx);
    pthread_mutex_lock(&g_sl_sess_mtx);
    memset(&g_rl_sess, 0, sizeof(g_rl_sess));
    memset(g_rl_pend, 0, sizeof(g_rl_pend));
    pthread_mutex_unlock(&g_sl_sess_mtx);
    pthread_mutex_lock(&g_sl_gate_mtx);
    for (int i = 0; i < SL_GATES; i++)
        if (g_sl_gate_fd[i]) shutdown(g_sl_gate_fd[i] - 1, SHUT_RDWR);
    pthread_mutex_unlock(&g_sl_gate_mtx);
}

// The whole line, as the app takes it (CODE-XXXX-XXXX-XXXX-XXXX), on the TV:
// whoever reads it there can connect. It still never goes to the log.
static void sl_notify_link(void) {
    char msg[96];
    if (g_sl_have_psk)
        snprintf(msg, sizeof(msg), "PS5 Suite link code:\n%s-%.4s-%.4s-%.4s-%.4s",
                 g_sl_code, g_sl_key, g_sl_key + 4, g_sl_key + 8, g_sl_key + 12);
    else
        snprintf(msg, sizeof(msg), "PS5 Suite link code: %s", g_sl_code);
    send_notification(msg);
}

static void *sl_thread(void *arg) {
    (void)arg;
    sl_code_load();
    sl_notify_link();

    // persistent punch socket — FIXED port 39295 (never ephemeral: STUN
    // learns THIS mapping and peers fire at it). wildcard → LAN-IP escape
    // if a frozen sibling still holds the wildcard.
    g_sl_punch_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sl_punch_sock >= 0) {
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET; a.sin_port = htons(SL_PUNCH_PORT);
        int one = 1;
        setsockopt(g_sl_punch_sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(g_sl_punch_sock, (struct sockaddr *)&a, sizeof(a)) < 0) {
            char lan[64];
            sl_lan_ip(lan, sizeof(lan));
            if (lan[0]) {
                a.sin_addr.s_addr = inet_addr(lan);
                if (bind(g_sl_punch_sock, (struct sockaddr *)&a, sizeof(a)) < 0)
                    a.sin_addr.s_addr = 0;   // mark failure
            }
            if (!a.sin_addr.s_addr) {
                // any port will do: STUN tells the peer which one it is
                sl_log("sl: punch port %d held — using a free one\n", SL_PUNCH_PORT);
                a.sin_port = 0;
                if (bind(g_sl_punch_sock, (struct sockaddr *)&a, sizeof(a)) < 0) {
                    close(g_sl_punch_sock);
                    g_sl_punch_sock = -1;
                }
            }
        }
        if (g_sl_punch_sock >= 0) {
            int bufsz = 1 << 20;
            setsockopt(g_sl_punch_sock, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
            setsockopt(g_sl_punch_sock, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));
            socklen_t al = sizeof(a);
            if (getsockname(g_sl_punch_sock, (struct sockaddr *)&a, &al) == 0)
                g_sl_punch_lport = ntohs(a.sin_port);
            fcntl(g_sl_punch_sock, F_SETFL,
                  fcntl(g_sl_punch_sock, F_GETFL, 0) | O_NONBLOCK);
            sl_log("sl: punch socket on %d\n", g_sl_punch_lport);
        }
    }
    g_sl_sock_ready = 1;

    sl_mqtt_t m;
    long last_pub = 0, last_ping = 0, last_hb = 0, last_rx = 0;
    char hb_topic[64] = "";
    int warned = 0;
    long reload_at = 0;
    unsigned char tag[2] = { 0, 0 };
    if (sl_random(tag, sizeof(tag)) != 0) tag[0] = (unsigned char)getpid();

    memset(&m, 0, sizeof(m));
    m.sock = -1;
    for (;;) {
        // user changed the link code or key — drop the mqtt session so the
        // reconnect below re-subscribes/re-publishes under the new topics.
        if (g_sl_reload) {
            g_sl_reload = 0;
            reload_at = sl_now_ms() + SL_RELOAD_DELAY_MS;
        }
        if (reload_at && sl_now_ms() >= reload_at) {
            reload_at = 0;
            if (g_sl_cut) { g_sl_cut = 0; sl_drop_links(); }
            if (m.sock >= 0) { g_sl_mqtt = NULL; close(m.sock); m.sock = -1; }
            sl_notify_link();
        }
        // (re)connect mqtt
        if (m.sock < 0) {
            g_sl_mqtt = NULL;   // detach relay publishes while m is rebuilt
            // unique per instance: the broker drops the older holder of an
            // id, so two instances sharing one would kick each other for ever
            char cid[32];
            snprintf(cid, sizeof(cid), "ps5s-%s-%02x%02x", g_sl_code, tag[0], tag[1]);
            if (sl_mqtt_open(&m, cid) != 0) {
                sleep(5);
                continue;
            }
            char reqt[64];
            snprintf(reqt, sizeof(reqt), "ps5s/l/%s/req", g_sl_code);
            sl_mqtt_subscribe(&m, reqt);
            snprintf(reqt, sizeof(reqt), "ps5s/l/%s/up", g_sl_code);
            sl_mqtt_subscribe(&m, reqt);
            snprintf(g_sl_dn_topic, sizeof(g_sl_dn_topic),
                     "ps5s/l/%s/dn", g_sl_code);
            snprintf(hb_topic, sizeof(hb_topic), "ps5s/l/%s/hb/%02x%02x",
                     g_sl_code, tag[0], tag[1]);
            sl_mqtt_subscribe(&m, hb_topic);
            last_rx = sl_now_ms();
            last_hb = 0;
            g_sl_mqtt = &m;
            sl_log("sl: mqtt up, code %s\n", g_sl_code);
            last_pub = 0;   // force an immediate info publish
        }

        long now = sl_now_ms();
        // STUN/UPnP/v6 discovery lives in sl_housekeep_thread — snapshot the
        // latest results; this loop only does io so /up frames dispatch in ms.
        sl_hk_t hk;
        pthread_mutex_lock(&g_sl_hk_mtx);
        hk = g_sl_hk;
        pthread_mutex_unlock(&g_sl_hk_mtx);

        if (g_sl_info_dirty || now - last_pub > 60000) {
            int discovered = g_sl_info_dirty;
            g_sl_info_dirty = 0;
            last_pub = now;
            sl_publish_info(&m, hk.ext_ip, hk.have_v6 ? hk.v6 : NULL);
            if (discovered && !warned && !hk.have_upnp && !hk.have_v6) {
                warned = 1;
                sl_log("sl: no upnp, no v6 — punch and relay only\n");
            }
        }
        if (now - last_ping > 30000) {
            last_ping = now;
            uint8_t ping[2] = { 0xC0, 0x00 };
            if (sl_mqtt_write_locked(&m, ping, 2) < 0) { close(m.sock); m.sock = -1; continue; }
        }

        if (now - last_hb >= SL_HB_MS) {
            last_hb = now;
            if (sl_mqtt_publish(&m, hb_topic, "1") < 0) {
                sl_log("sl: broker write failed, reconnecting\n");
                g_sl_mqtt_move = 1;
                g_sl_mqtt = NULL; close(m.sock); m.sock = -1; continue;
            }
        }

        // handle requests
        char topic[96];
        static char pl[SL_UP_MAX + 1];
        int plen = 0;
        long t_read = sl_now_ms();
        if (t_read - now > 1000)
            sl_log("sl: slow before read: %ld ms\n", t_read - now);
        int t = sl_mqtt_readpkt(&m, 1000, topic, sizeof(topic), pl, sizeof(pl),
                                &plen);
        long t_got = sl_now_ms();
        if (t_got - t_read > 3000)
            sl_log("sl: slow read: %ld ms (type %d)\n", t_got - t_read, t);
        if (t < 0) {
            sl_log("sl: mqtt read failed, reconnecting\n");
            g_sl_mqtt = NULL; close(m.sock); m.sock = -1; continue;
        }
        if (t > 0) last_rx = t_got;
        else if (t_got - last_rx > SL_STALL_MS) {
            sl_log("sl: broker quiet for %ld ms, reconnecting\n", t_got - last_rx);
            g_sl_mqtt_move = 1;
            g_sl_mqtt = NULL; close(m.sock); m.sock = -1; continue;
        }
        if (t == 3 && plen > 0) {
            if (strstr(topic, "/hb/")) continue;         // our own heartbeat
            int tl = strlen(topic);
            if (tl >= 3 && strcmp(topic + tl - 3, "/up") == 0) {
                sl_relay_on_up(&m, (const uint8_t *)pl, plen);
                long t_up = sl_now_ms() - t_got;
                if (t_up > 500)
                    sl_log("sl: slow relay frame: %ld ms (%d B)\n", t_up, plen);
                continue;
            }
            if (plen >= 3072) continue;                  // not a request
            if (strncmp(pl, "PUNCH2|", 7) == 0)
                sl_on_punch_request(pl + 7);
            else if (strncmp(pl, "PUNCH|", 6) == 0)
                sl_log("sl: unencrypted punch request refused\n");
            else
                sl_publish_info(&m, hk.ext_ip, hk.have_v6 ? hk.v6 : NULL);
            long t_req = sl_now_ms() - t_got;
            if (t_req > 500) sl_log("sl: slow request: %ld ms\n", t_req);
        }
    }
    return NULL;
}

// ---------- remoteplayd v6 front-end ----------
// remoteplayd binds only IPv4 (0.0.0.0:9295-9297). When the console has a
// global v6, Suite Link advertises it and the client dials [v6]:9295 — but
// nothing listens there, so direct-v6 sessions time out. We front the
// daemon: v6 listeners on 9295-9297 (IPV6_V6ONLY so the daemon's v4 binds
// keep serving LAN clients unchanged), forwarded through the fake-peer
// bridge so remoteplayd still sees a foreign peer and passes its
// self-peer gates (regist source + takion cookie).

static void *sl_rp6_tcp_conn(void *arg) {
    int c = (int)(intptr_t)arg;
    char lan[64];
    sl_lan_ip(lan, sizeof(lan));
    int rp = lan[0] ? sl_fake_peer_socket(SOCK_STREAM, 9295,
                                          ntohl(inet_addr(lan))) : -1;
    if (rp < 0) { close(c); return NULL; }
    { int nd = 1;
      setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
      setsockopt(rp, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd)); }
    fcntl(c, F_SETFL, fcntl(c, F_GETFL, 0) | O_NONBLOCK);
    fcntl(rp, F_SETFL, fcntl(rp, F_GETFL, 0) | O_NONBLOCK);
    uint8_t buf[16384];
    for (;;) {
        struct pollfd pf[2] = { { c, POLLIN, 0 }, { rp, POLLIN, 0 } };
        if (poll(pf, 2, 300000) <= 0) break;
        int dead = 0;
        for (int i = 0; i < 2 && !dead; i++) {
            if (!(pf[i].revents & (POLLIN | POLLERR | POLLHUP))) continue;
            int n = read(pf[i].fd, buf, sizeof(buf));
            if (n <= 0) { dead = 1; break; }
            int out = i == 0 ? rp : c, off = 0;
            while (off < n && !dead) {
                int w = write(out, buf + off, n - off);
                if (w < 0) {
                    if (errno == EAGAIN) {
                        struct pollfd wf = { out, POLLOUT, 0 };
                        if (poll(&wf, 1, 5000) > 0) continue;
                    }
                    dead = 1;
                } else off += w;
            }
        }
        if (dead) break;
    }
    close(c); close(rp);
    return NULL;
}

// FIXED-port v6 binder for the rp6 front-ends: wildcard first, then the
// console's global v6 specifically (FreeBSD allows specific-over-wildcard —
// a frozen sibling's [::]:port doesn't block it). Never wanders.
static int sl_bind6(int type, uint16_t port) {
    int s = socket(AF_INET6, type, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in6 a6;
    memset(&a6, 0, sizeof(a6));
    a6.sin6_family = AF_INET6;
    a6.sin6_addr = in6addr_any;
    a6.sin6_port = htons(port);
    if (bind(s, (struct sockaddr *)&a6, sizeof(a6)) == 0) return s;
    char v6[INET6_ADDRSTRLEN];
    pthread_mutex_lock(&g_sl_hk_mtx);
    snprintf(v6, sizeof(v6), "%s", g_sl_hk.v6);
    pthread_mutex_unlock(&g_sl_hk_mtx);
    if (v6[0] && inet_pton(AF_INET6, v6, &a6.sin6_addr) == 1 &&
        bind(s, (struct sockaddr *)&a6, sizeof(a6)) == 0) {
        sl_log("rp6: specific-v6 escape bound [%s]:%d\n", v6, port);
        return s;
    }
    close(s);
    return -1;
}

// Wedged earlier copies keep their listeners until a reboot, so the usual
// ports can be taken. Then a spare set inside the same range is used (9285,
// 9275, ...). The app tries them all; only the live copy answers.
#define SL_RP6_SETS 6
static int g_rp6_tcp = -1;
static int g_rp6_udp[3] = { -1, -1, -1 };
static uint16_t g_rp6_base = 0;

// TCP base + UDP base..base+2: one whole set or nothing.
static int sl_rp6_bind_set(uint16_t base) {
    int t = sl_bind6(SOCK_STREAM, base);
    int u[3] = { -1, -1, -1 };
    int ok = t >= 0 && listen(t, 4) == 0;
    for (int i = 0; ok && i < 3; i++)
        ok = (u[i] = sl_bind6(SOCK_DGRAM, base + i)) >= 0;
    if (!ok) {
        int e = errno;
        if (t >= 0) close(t);
        for (int i = 0; i < 3; i++) if (u[i] >= 0) close(u[i]);
        errno = e;
        return 0;
    }
    g_rp6_tcp = t;
    for (int i = 0; i < 3; i++) g_rp6_udp[i] = u[i];
    g_rp6_base = base;
    return 1;
}

static void *sl_rp6_udp_thread(void *arg);

static void *sl_rp6_tcp_thread(void *arg) {
    (void)arg;
    // The usual ports first, for half a minute (a copy being replaced needs
    // a moment to let go of them), then the spare sets as well.
    for (int attempt = 0; attempt < 12 && !g_rp6_base; attempt++) {
        if (attempt) sleep(10);
        int sets = attempt < 3 ? 1 : SL_RP6_SETS;
        for (int k = 0; k < sets; k++)
            if (sl_rp6_bind_set(9295 - 10 * k)) break;
    }
    if (!g_rp6_base) {
        sl_log("rp6: no free port set, last error %d\n", errno);
        return NULL;
    }
    sl_log("rp6: v6 front-end up on %d-%d\n", g_rp6_base, g_rp6_base + 2);
    pthread_t uth;
    pthread_attr_t pa;
    pthread_attr_init(&pa);
    pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&pa, 256 * 1024);
    pthread_create(&uth, &pa, sl_rp6_udp_thread, NULL);
    for (;;) {
        int c = accept(g_rp6_tcp, NULL, NULL);
        if (c < 0) { usleep(100000); continue; }
        pthread_t th;
        if (pthread_create(&th, &pa, sl_rp6_tcp_conn,
                           (void *)(intptr_t)c) != 0)
            close(c);
    }
    return NULL;
}

static void *sl_rp6_udp_thread(void *arg) {
    (void)arg;
    char lan[64];
    sl_lan_ip(lan, sizeof(lan));
    if (!lan[0]) { sl_log("rp6: no lan ip\n"); return NULL; }
    uint32_t dst = ntohl(inet_addr(lan));
    int v6[3] = { -1, -1, -1 }, v4[3] = { -1, -1, -1 };
    struct sockaddr_in6 cli[3];
    socklen_t clen[3] = { 0, 0, 0 };
    memset(cli, 0, sizeof(cli));
    int rcv = 1 << 20;
    for (int i = 0; i < 3; i++) {
        // the daemon always listens on 9295..9297, whatever set faces out
        int u = sl_fake_peer_socket(SOCK_DGRAM, 9295 + i, dst);
        if (u < 0) continue;
        setsockopt(g_rp6_udp[i], SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
        setsockopt(u, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
        v6[i] = g_rp6_udp[i]; v4[i] = u;
    }
    if (v4[0] < 0 && v4[1] < 0 && v4[2] < 0) return NULL;
    static uint8_t buf[65536];
    for (;;) {
        struct pollfd pf[6];
        uint8_t tag[6];
        int np = 0;
        for (int i = 0; i < 3; i++) {
            if (v6[i] >= 0) { pf[np].fd = v6[i]; pf[np].events = POLLIN;
                              pf[np].revents = 0; tag[np] = i * 2; np++; }
            if (v4[i] >= 0) { pf[np].fd = v4[i]; pf[np].events = POLLIN;
                              pf[np].revents = 0; tag[np] = i * 2 + 1; np++; }
        }
        if (np == 0 || poll(pf, np, -1) <= 0) continue;
        for (int k = 0; k < np; k++) {
            if (!(pf[k].revents & POLLIN)) continue;
            int i = tag[k] >> 1;
            if (!(tag[k] & 1)) {
                // phone -> daemon; remember the client address for replies
                struct sockaddr_in6 from;
                socklen_t fl = sizeof(from);
                int n = recvfrom(pf[k].fd, buf, sizeof(buf), 0,
                                 (struct sockaddr *)&from, &fl);
                if (n > 0) {
                    if (!clen[i])
                        sl_log("rp6: udp %d first v6 client pkt\n", 9295 + i);
                    cli[i] = from; clen[i] = fl; send(v4[i], buf, n, 0);
                }
            } else {
                // daemon -> phone
                int n = recv(pf[k].fd, buf, sizeof(buf), 0);
                if (n > 0 && clen[i])
                    sendto(v6[i], buf, n, 0,
                           (struct sockaddr *)&cli[i], clen[i]);
            }
        }
    }
    return NULL;
}

// ---------- public address and NAT type, for the System page ----------
// The same address from two different servers means the router keeps one
// mapping (type 2); a different one per server is a strict NAT (type 3); the
// console holding the public address itself has no NAT (type 1).
static pthread_mutex_t g_sl_wan_mtx = PTHREAD_MUTEX_INITIALIZER;
static char g_sl_wan_ip[48];
static int  g_sl_wan_nat;           // 0 unknown
static long g_sl_wan_at;            // when it was last asked, 0 = never
static int  g_sl_wan_busy;

static void *sl_public_thread(void *arg) {
    (void)arg;
    char ip[48] = {0}, other[48] = {0}, lan[64] = {0};
    int port = 0, other_port = 0, nat = 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
        if (sl_stun_public_addr(s, ip, sizeof(ip), &port) == 0) {
            sl_lan_ip(lan, sizeof(lan));
            struct addrinfo hints, *ai = NULL;
            memset(&hints, 0, sizeof(hints));
            hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
            if (!strcmp(lan, ip)) {
                nat = 1;
            } else if (getaddrinfo("stun.cloudflare.com", "3478", &hints, &ai) == 0 && ai) {
                struct sockaddr_in second = *(struct sockaddr_in *)ai->ai_addr;
                second.sin_port = htons(3478);
                freeaddrinfo(ai);
                if (sl_stun_ask(s, &second, other, sizeof(other), &other_port) == 0)
                    nat = (other_port == port && !strcmp(other, ip)) ? 2 : 3;
            }
        }
        close(s);
    }
    pthread_mutex_lock(&g_sl_wan_mtx);
    snprintf(g_sl_wan_ip, sizeof(g_sl_wan_ip), "%s", ip);
    g_sl_wan_nat = nat;
    g_sl_wan_busy = 0;
    pthread_mutex_unlock(&g_sl_wan_mtx);
    return NULL;
}

// Adds what is known to a net-info reply and, when it is old, asks again in the
// background: the reply itself never waits for the internet.
static void sl_public_info(char *out, int *off, int cap) {
    pthread_mutex_lock(&g_sl_wan_mtx);
    long now = sl_ms();
    long keep = g_sl_wan_ip[0] ? 300000 : 30000;
    if (!g_sl_wan_busy && (g_sl_wan_at == 0 || now - g_sl_wan_at > keep)) {
        pthread_t th;
        g_sl_wan_busy = 1;
        g_sl_wan_at = now;
        if (pthread_create(&th, NULL, sl_public_thread, NULL) == 0) pthread_detach(th);
        else g_sl_wan_busy = 0;
    }
    if (g_sl_wan_ip[0] && *off < cap)
        *off += snprintf(out + *off, cap - *off, "nat_ip=%s\n", g_sl_wan_ip);
    if (g_sl_wan_nat && *off < cap)
        *off += snprintf(out + *off, cap - *off, "nat_type=%d\n", g_sl_wan_nat);
    pthread_mutex_unlock(&g_sl_wan_mtx);
}

void suite_link_start(void) {
    // open the log BEFORE spawning anything — early thread messages
    // (rp6 front-end up/fail) must not race the fd opening
    rename(SL_LOG_FILE, SL_LOG_FILE ".prev");
    sl_log_fd = open(SL_LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    sl_key_load();      // before anything can be asked to check a greeting
    pthread_t th;
    pthread_create(&th, NULL, sl_thread, NULL);
    // remoteplayd v6 front-end — runs independently of broker state so a
    // direct global-v6 client always reaches the daemon.
    pthread_attr_t da;
    pthread_attr_init(&da);
    pthread_attr_setdetachstate(&da, PTHREAD_CREATE_DETACHED);
    pthread_create(&th, &da, sl_rp6_tcp_thread, NULL);   // starts UDP too
    pthread_create(&th, &da, sl_housekeep_thread, NULL);
    pthread_attr_destroy(&da);
}
