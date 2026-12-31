// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// rphost: the PS5 itself hosts "Play together".
//
// It sits idle until somebody joins with one of its two play codes. Then it
// opens a Remote Play session against the console's own daemon (the streaming
// engine is chiaki-ng), sends the picture and the sound to the players, and
// takes their buttons. When the last one leaves, the session is closed again.
//
//   owner code    plays as player 1
//   friend code   gets an extra controller from the main payload
//
// No PC and no other device is involved. The main payload is not changed.
// Log: /data/rphost.log   Codes: /data/ps5suite/rphost_codes.txt
// Control port 9161 (home network only): "status", "stop".

#include "rphost.h"

#include <chiaki/session.h>
#include <chiaki/base64.h>
#include <chiaki/controller.h>
#include <chiaki/log.h>
#include <chiaki/common.h>
#include <chiaki/audio.h>
#include <chiaki/audioreceiver.h>
#include <chiaki/random.h>
#include <opus.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define LOG_FILE      "/data/rphost.log"
#define LOG_MAX       (1024 * 1024)
#define CODES_DIR     "/data/ps5suite"
#define CODES_FILE    CODES_DIR "/rphost_codes.txt"
#define CONTROL_PORT  9161
#define SUITE_PORT    9113
#define IDLE_CLOSE_MS (15 * 1000)               // session closed this long after the last player
#define IDLE_EXIT_MS  (12LL * 3600 * 1000)      // nobody for this long: the program ends

typedef struct {
    int32_t type, unk1[3], target_id, unk2[5], unk3;
    uint8_t use_icon_uri;
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

// ---------------- log --------------------------------------------------------
static int g_log_fd = -1;
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;

long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

void say(const char *fmt, ...) {
    char b[1024];
    static long long start;
    static int written;
    if (!start) start = now_ms();
    int h = snprintf(b, sizeof(b), "[%9.2f] ", (now_ms() - start) / 1000.0);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b + h, sizeof(b) - h - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    n += h;
    if (n > (int)sizeof(b) - 2) n = sizeof(b) - 2;
    b[n++] = '\n';
    pthread_mutex_lock(&g_log_lock);
    if (g_log_fd >= 0) {
        if (written + n > LOG_MAX) {            // start over rather than grow for ever
            ftruncate(g_log_fd, 0);
            lseek(g_log_fd, 0, SEEK_SET);
            written = 0;
        }
        write(g_log_fd, b, n);
        written += n;
    }
    pthread_mutex_unlock(&g_log_lock);
}

static void notify(const char *text) {
    notify_request_t req;                       // on the stack: every player has a thread
    memset(&req, 0, sizeof(req));
    req.target_id = -1;
    snprintf(req.message, sizeof(req.message), "%s", text);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

void announce(const char *fmt, ...) {
    char text[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    notify(text);
}

void random_bytes(void *p, size_t n) {
    if (chiaki_random_bytes_crypt(p, n) != CHIAKI_ERR_SUCCESS) arc4random_buf(p, n);
}

static void engine_log(ChiakiLogLevel level, const char *msg, void *user) {
    (void)user;
    say("engine%s %s", level == CHIAKI_LOG_ERROR ? " ERROR" :
                       level == CHIAKI_LOG_WARNING ? " warn" : "", msg);
}

// ---------------- a LAN neighbour that is not the console --------------------
// The Remote Play daemon does not serve a caller whose address is one of the
// console's own, so the engine's sockets are given an extra address of ours
// inside the same subnet (the same way Suite Link's tunnel does it).
static uint32_t g_console_ip;          // host order
static uint32_t g_neighbour_ip;        // host order

static int find_addresses(void) {
    struct ifaddrs *ifa, *p;
    uint32_t mask = 0, console = 0;
    if (getifaddrs(&ifa) != 0) return -1;
    for (p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET || !p->ifa_netmask) continue;
        if (p->ifa_name && !strcmp(p->ifa_name, "lo0")) continue;
        uint32_t a = ntohl(((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr);
        if ((a >> 24) == 127 || (a >> 16) == 0xa9fe) continue;
        console = a;
        mask = ntohl(((struct sockaddr_in *)p->ifa_netmask)->sin_addr.s_addr);
        break;
    }
    freeifaddrs(ifa);
    if (!console || !mask) return -1;

    uint32_t host = ~mask, pick = 0x4D & host;
    if (!pick) pick = host;
    uint32_t n = (console & mask) | pick;
    if (n == console || n == (console & mask) || n == (console | host) || (n & 0xff) == 1)
        n = (console & mask) | ((pick + 1) & host);
    g_console_ip = console;
    g_neighbour_ip = n;
    return 0;
}

static void add_neighbour_alias(void) {
    struct ifaddrs *ifa, *p;
    if (getifaddrs(&ifa) == 0) {
        int have = 0;
        for (p = ifa; p; p = p->ifa_next)
            if (p->ifa_addr && p->ifa_addr->sa_family == AF_INET &&
                ntohl(((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr) == g_neighbour_ip)
                have = 1;
        freeifaddrs(ifa);
        if (have) return;
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { say("alias socket failed %d", errno); return; }
    struct ifaliasreq ra;
    memset(&ra, 0, sizeof(ra));
    snprintf(ra.ifra_name, sizeof(ra.ifra_name), "lo0");
    struct sockaddr_in *a = (struct sockaddr_in *)&ra.ifra_addr;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(g_neighbour_ip);
    a = (struct sockaddr_in *)&ra.ifra_mask;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET;
    a->sin_addr.s_addr = 0xffffffff;
    a = (struct sockaddr_in *)&ra.ifra_broadaddr;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET;
    if (ioctl(s, SIOCAIFADDR, &ra) < 0) say("alias add failed %d", errno);
    else say("neighbour address added");
    close(s);
}

// every connection the engine makes to the console comes from the neighbour
int __wrap_connect(int s, const struct sockaddr *name, socklen_t len) {
    if (name && name->sa_family == AF_INET && g_neighbour_ip &&
        ntohl(((const struct sockaddr_in *)name)->sin_addr.s_addr) == g_console_ip) {
        struct sockaddr_in b;
        memset(&b, 0, sizeof(b));
        b.sin_len = sizeof(b);
        b.sin_family = AF_INET;
        b.sin_addr.s_addr = htonl(g_neighbour_ip);
        if (bind(s, (struct sockaddr *)&b, sizeof(b)) < 0 && errno != EINVAL)
            say("neighbour bind failed %d", errno);
    }
    return __real_connect(s, name, len);
}

// ---------------- the pairing the console already has ------------------------
// Read anew for every session, so a re-paired console is picked up.
typedef struct {
    char regist_key[17];    // text of the key, as the engine wants it
    uint8_t rp_key[16];
    uint8_t account_id[8];
} pairing_t;

static int json_text(const char *from, const char *key, char *out, size_t size) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(from, pat);
    if (!p) return -1;
    p += strlen(pat);
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < size) out[n++] = *p++;
    out[n] = 0;
    return *p == '"' ? 0 : -1;
}

static int read_all(int s, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = recv(s, p, n, 0);
        if (r <= 0) return -1;
        p += r; n -= r;
    }
    return 0;
}

static int load_pairing(pairing_t *out) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = AF_INET;
    a.sin_port = htons(SUITE_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct timeval tv = { 15, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (__real_connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        say("main payload not reachable (%d)", errno);
        close(s);
        return -1;
    }
    const uint8_t req[] = { 0x84, 6, 0, 0, 0, 's', 't', 'a', 't', 'u', 's' };
    uint8_t head[5];
    static char body[16384];
    int ok = -1;
    if (send(s, req, sizeof(req), 0) == sizeof(req) && read_all(s, head, 5) == 0) {
        uint32_t len = head[1] | head[2] << 8 | head[3] << 16 | (uint32_t)head[4] << 24;
        if (len < sizeof(body) && read_all(s, body, len) == 0) {
            body[len] = 0;
            char account[40], key[40], aes[40];
            // the device list follows the account; take its first device that has keys
            const char *dev = strstr(body, "\"devices\"");
            if (dev && json_text(body, "account_id", account, sizeof(account)) == 0 &&
                json_text(dev, "regist_key", key, sizeof(key)) == 0 &&
                json_text(dev, "aes", aes, sizeof(aes)) == 0 && strlen(aes) == 32) {
                const char *k = key;
                if (k[0] == '0' && (k[1] == 'x' || k[1] == 'X')) k += 2;
                while (*k == '0' && k[1]) k++;
                size_t n = strlen(k);
                if (n > 0 && n <= 15) {
                    memset(out, 0, sizeof(*out));
                    for (size_t i = 0; i < n; i++)
                        out->regist_key[i] = (k[i] >= 'A' && k[i] <= 'F') ? k[i] + 32 : k[i];
                    for (int i = 0; i < 16; i++) {
                        unsigned v = 0;
                        sscanf(aes + 2 * i, "%2x", &v);
                        out->rp_key[i] = v;
                    }
                    size_t id_len = sizeof(out->account_id);
                    if (chiaki_base64_decode(account, strlen(account), out->account_id, &id_len) == CHIAKI_ERR_SUCCESS)
                        ok = 0;
                }
            }
        }
    }
    close(s);
    return ok;
}

// ---------------- the session -------------------------------------------------
static ChiakiSession g_session;
static ChiakiLog g_log;
static pthread_mutex_t g_session_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_live;                      // g_session may be called into
static int g_up;                        // started and not yet torn down (main thread)
static volatile int g_connected, g_quit, g_pin_wanted;
static volatile long long g_last_picture, g_pictures;
static ChiakiControllerState g_pad;
static int g_touch_side;
static int8_t g_touch_id = -1;
static long long g_key_asked;
static OpusDecoder *g_opus;

static bool on_picture(uint8_t *buf, size_t size, int32_t frames_lost, bool recovered, void *user) {
    (void)frames_lost; (void)recovered; (void)user;
    if (!g_last_picture) say("first picture: %u bytes", (unsigned)size);
    g_last_picture = now_ms();
    g_pictures++;
    play_picture(buf, size);
    return true;
}

static void on_sound_header(ChiakiAudioHeader *h, void *user) {
    (void)user;
    say("sound: %u Hz, %u channels", (unsigned)h->rate, (unsigned)h->channels);
}

static void on_sound(uint8_t *buf, size_t size, void *user) {
    (void)user;
    static int16_t pcm[5760 * 2];
    if (!g_opus || !play_wanted()) return;
    int frames = opus_decode(g_opus, buf, size, pcm, 5760, 0);
    if (frames > 0) play_sound(pcm, frames);
}

static void on_event(ChiakiEvent *ev, void *user) {
    (void)user;
    if (ev->type == CHIAKI_EVENT_CONNECTED) {
        g_connected = 1;
        say("session connected");
        pthread_mutex_lock(&g_session_lock);
        if (g_live) chiaki_session_set_controller_state(&g_session, &g_pad);
        pthread_mutex_unlock(&g_session_lock);
    } else if (ev->type == CHIAKI_EVENT_LOGIN_PIN_REQUEST) {
        say("the console asks for the profile passcode: cannot go on");
        g_pin_wanted = 1;
        g_quit = 1;
    } else if (ev->type == CHIAKI_EVENT_QUIT) {
        say("session quit, reason %d %s", (int)ev->quit.reason,
            ev->quit.reason_str ? ev->quit.reason_str : "");
        g_quit = 1;
    }
}

void engine_owner_input(uint32_t buttons, int16_t lx, int16_t ly, int16_t rx, int16_t ry,
                        uint8_t l2, uint8_t r2) {
    // bits 18 and 19 are a click on the left or the right half of the touchpad
    int side = buttons & (1u << 18) ? 1 : buttons & (1u << 19) ? 2 : 0;
    buttons &= ~((1u << 18) | (1u << 19));
    if (side) buttons |= 1u << 14;
    pthread_mutex_lock(&g_session_lock);
    if (side != g_touch_side) {
        if (g_touch_id >= 0) chiaki_controller_state_stop_touch(&g_pad, (uint8_t)g_touch_id);
        g_touch_id = -1;
        if (side) g_touch_id = chiaki_controller_state_start_touch(&g_pad, side == 2 ? 1440 : 480, 471);
        g_touch_side = side;
    }
    g_pad.buttons = buttons;
    g_pad.left_x = lx; g_pad.left_y = ly;
    g_pad.right_x = rx; g_pad.right_y = ry;
    g_pad.l2_state = l2; g_pad.r2_state = r2;
    if (g_live && g_connected) chiaki_session_set_controller_state(&g_session, &g_pad);
    pthread_mutex_unlock(&g_session_lock);
}

void engine_want_key_picture(void) {
    long long now = now_ms();
    pthread_mutex_lock(&g_session_lock);
    if (g_live && g_connected && now - g_key_asked > 700) {
        g_key_asked = now;
        chiaki_session_request_idr(&g_session);
    }
    pthread_mutex_unlock(&g_session_lock);
}

int engine_has_picture(void) {
    return g_connected && g_last_picture && now_ms() - g_last_picture < 3000;
}

static int session_open(void) {
    pairing_t pair;
    if (find_addresses() < 0) { say("no network address"); return -1; }
    add_neighbour_alias();
    if (load_pairing(&pair) < 0) { say("no paired device to use (pair once from the app)"); return -1; }

    char host[INET_ADDRSTRLEN];
    struct in_addr in = { .s_addr = htonl(g_console_ip) };
    inet_ntop(AF_INET, &in, host, sizeof(host));

    ChiakiConnectInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.ps5 = true;
    ci.host = host;
    memcpy(ci.regist_key, pair.regist_key, CHIAKI_SESSION_AUTH_SIZE);
    memcpy(ci.morning, pair.rp_key, 16);
    memcpy(ci.psn_account_id, pair.account_id, CHIAKI_PSN_ACCOUNT_ID_SIZE);
    ci.video_profile.width = 1280;
    ci.video_profile.height = 720;
    ci.video_profile.max_fps = 30;
    ci.video_profile.bitrate = 4000;
    ci.video_profile.codec = CHIAKI_CODEC_H264;
    ci.audio_video_disabled = CHIAKI_NONE_DISABLED;
    ci.packet_loss_max = 0.05;

    ChiakiErrorCode err = chiaki_session_init(&g_session, &ci, &g_log);
    memset(&pair, 0, sizeof(pair));
    if (err != CHIAKI_ERR_SUCCESS) { say("session init: %s", chiaki_error_string(err)); return -1; }

    g_connected = g_quit = g_pin_wanted = 0;
    g_last_picture = 0;
    play_new_session();
    chiaki_session_set_event_cb(&g_session, on_event, NULL);
    chiaki_session_set_video_sample_cb(&g_session, on_picture, NULL);
    ChiakiAudioSink sink;
    memset(&sink, 0, sizeof(sink));
    sink.header_cb = on_sound_header;
    sink.frame_cb = on_sound;
    chiaki_session_set_audio_sink(&g_session, &sink);
    if (g_opus) opus_decoder_ctl(g_opus, OPUS_RESET_STATE);

    pthread_mutex_lock(&g_session_lock);
    g_live = 1;
    pthread_mutex_unlock(&g_session_lock);
    err = chiaki_session_start(&g_session);
    if (err != CHIAKI_ERR_SUCCESS) {
        say("session start: %s", chiaki_error_string(err));
        pthread_mutex_lock(&g_session_lock);
        g_live = 0;
        pthread_mutex_unlock(&g_session_lock);
        chiaki_session_fini(&g_session);
        return -1;
    }
    g_up = 1;
    return 0;
}

static void session_close(void) {
    if (!g_up) return;
    pthread_mutex_lock(&g_session_lock);
    g_live = 0;                 // nobody calls into it from here on
    pthread_mutex_unlock(&g_session_lock);
    chiaki_session_stop(&g_session);
    chiaki_session_join(&g_session);
    chiaki_session_fini(&g_session);
    g_up = g_connected = 0;
    say("session closed");
}

// ---------------- the two play codes -----------------------------------------
static const char ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

static int code_ok(const char *c) {
    return strlen(c) == 12 && strspn(c, ALPHABET) == 12;
}

static void load_codes(char owner[16], char friend_[16]) {
    char text[128] = { 0 };
    owner[0] = friend_[0] = 0;
    int fd = open(CODES_FILE, O_RDONLY);
    if (fd >= 0) {
        read(fd, text, sizeof(text) - 1);
        close(fd);
        const char *p = strstr(text, "owner=");
        if (p) snprintf(owner, 13, "%s", p + 6);
        p = strstr(text, "friend=");
        if (p) snprintf(friend_, 13, "%s", p + 7);
    }
    if (code_ok(owner) && code_ok(friend_) && strcmp(owner, friend_)) return;

    uint8_t r[24];
    random_bytes(r, sizeof(r));
    for (int i = 0; i < 12; i++) {
        owner[i] = ALPHABET[r[i] & 31];
        friend_[i] = ALPHABET[r[12 + i] & 31];
    }
    owner[12] = friend_[12] = 0;
    mkdir(CODES_DIR, 0777);
    fd = open(CODES_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        int n = snprintf(text, sizeof(text), "owner=%s\nfriend=%s\n", owner, friend_);
        write(fd, text, n);
        close(fd);
    }
}

// ---------------- control port ------------------------------------------------
static int at_home(uint32_t ip) {       // host order
    return (ip >> 24) == 127 || (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}

static int control_listen(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = AF_INET;
    a.sin_port = htons(CONTROL_PORT);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) {
        close(s);
        return -1;
    }
    return s;
}

// an older copy of this program is asked to leave
static int take_over(void) {
    int s = control_listen();
    if (s >= 0) return s;
    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = AF_INET;
    a.sin_port = htons(CONTROL_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (__real_connect(c, (struct sockaddr *)&a, sizeof(a)) == 0) send(c, "stop\n", 5, 0);
    usleep(200 * 1000);
    close(c);
    for (int i = 0; i < 50; i++) {
        usleep(200 * 1000);
        if ((s = control_listen()) >= 0) return s;
    }
    return -1;
}

static int control_serve(int listener) {        // 1 = asked to stop
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    int c = accept(listener, (struct sockaddr *)&from, &fl);
    if (c < 0) return 0;
    int stop = 0;
    if (at_home(ntohl(from.sin_addr.s_addr))) {
        struct timeval tv = { 2, 0 };
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        char cmd[32] = { 0 };
        int n = recv(c, cmd, sizeof(cmd) - 1, 0);
        if (n > 0 && !strncmp(cmd, "stop", 4)) {
            stop = 1;
            send(c, "stopping\n", 9, 0);
        } else if (n > 0 && !strncmp(cmd, "status", 6)) {
            char r[160];
            int len = snprintf(r, sizeof(r), "running players=%d session=%d connected=%d picture=%d pictures=%lld\n",
                               play_players(), g_up, g_connected, engine_has_picture(), g_pictures);
            send(c, r, len, 0);
        }
    }
    close(c);
    return stop;
}

// ---------------- run --------------------------------------------------------
static void on_crash(int sig) {
    say("CRASH signal %d", sig);
    _exit(3);
}

void stub_hit(const char *name) {
    say("CRASH a stand-in was called: %s", name);
}

const words_t *g_words;

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGALRM, SIG_DFL);
    alarm(60);                          // re-armed by the loop: a hung loop ends the process
    syscall(SYS_thr_set_name, -1, "rphost.elf");

    int listener = take_over();
    if (listener < 0) return 1;
    alarm(60);
    g_log_fd = open(LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    say("rphost, pid %d", (int)getpid());
    int language = console_language();
    g_words = words_for(language);
    say("console language %d", language);
    const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGSYS, SIGTRAP };
    for (unsigned i = 0; i < sizeof(sigs) / sizeof(*sigs); i++) signal(sigs[i], on_crash);

    ChiakiErrorCode err = chiaki_lib_init();
    if (err != CHIAKI_ERR_SUCCESS) { say("engine init: %s", chiaki_error_string(err)); return 1; }
    chiaki_log_init(&g_log, CHIAKI_LOG_WARNING | CHIAKI_LOG_ERROR, engine_log, NULL);
    int oe = 0;
    g_opus = opus_decoder_create(48000, 2, &oe);
    if (!g_opus) say("no sound decoder (%d)", oe);
    chiaki_controller_state_set_idle(&g_pad);

    char owner[16], friend_[16];
    load_codes(owner, friend_);
    if (play_start(owner, friend_) < 0) { say("could not start listening"); return 1; }

    char note[512];
    snprintf(note, sizeof(note), g_words->ready,
             owner, owner + 4, owner + 8, friend_, friend_ + 4, friend_ + 8);
    notify(note);
    memset(note, 0, sizeof(note));

    long long retry_at = 0, empty_since = now_ms(), opened_at = 0;
    for (;;) {
        alarm(60);
        struct pollfd fd = { listener, POLLIN, 0 };
        if (poll(&fd, 1, 200) > 0 && control_serve(listener)) break;

        long long now = now_ms();
        int wanted = play_wanted();
        if (wanted) empty_since = now;
        else if (now - empty_since > IDLE_EXIT_MS) { say("nobody for a long time: leaving"); break; }

        if (!g_up) {
            if (wanted && now >= retry_at) {
                say("opening the session");
                if (session_open() < 0) retry_at = now_ms() + 8000;
                opened_at = now_ms();
            }
        } else if (g_quit) {
            retry_at = now + (g_pin_wanted ? 60000 : 5000);
            session_close();
        } else if (!wanted && now - empty_since > IDLE_CLOSE_MS) {
            session_close();
        } else if (now - opened_at > 30000 && (!g_last_picture || now - g_last_picture > 20000)) {
            say("no picture for a long time: opening the session again");
            session_close();
            retry_at = now_ms() + 3000;
        }
    }

    say("stopping");
    alarm(20);
    play_stop();
    session_close();
    close(listener);
    say("done");
    return 0;
}
