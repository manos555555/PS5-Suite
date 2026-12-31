// PS5 Suite installer helper.
//
// The package installer calls of Sony have frozen the calling process beyond
// recovery before. So they live here, in a small process of their own: if it
// freezes, the suite server carries on and only this helper is lost. The server
// loads it through the console's ELF loader and talks to it on 127.0.0.1.
//
// Every Sony call is made on the main thread (on 13.60 installs issued from a
// helper thread have been refused).

#include <dlfcn.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "pkg_ipc.h"

#define IDLE_EXIT_MS   (15 * 60 * 1000)   // leave when nobody asks for this long
#define CALL_LIMIT_SEC 90                 // a call longer than this is wedged

static int (*g_init)(void);
static int (*g_install)(sony_source_t *, sony_result_t *, sony_playgo_t *);
static int (*g_status)(const char *, void *);
static int (*g_content_id)(const char *, char *, bool *);   // may be absent

static volatile time_t g_call_started;    // 0 = no Sony call in progress

// The ELF loader hands a helper's output back on the connection that loaded it,
// which shows how far it got when something does not work.
static void trace(const char *step) {
    write(1, step, strlen(step));
    write(1, "\n", 1);
}

static time_t now_sec(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static void *watchdog(void *arg) {
    (void)arg;
    for (;;) {
        sleep(2);
        time_t started = g_call_started;
        if (started && now_sec() - started > CALL_LIMIT_SEC) _exit(3);
    }
    return NULL;
}

// Same privileges as the server: Sce service IPC only answers ShellCore-level
// callers, and blocks the others forever.
static void elevate(void) {
    pid_t me = getpid();
    intptr_t root = kernel_get_root_vnode();
    static const uint8_t caps_all[16] = {
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff
    };
    if (!root) return;
    if (kernel_set_proc_rootdir(me, root) != 0 ||
        kernel_set_proc_jaildir(me, 0)    != 0 ||
        kernel_set_ucred_uid(me, 0)       != 0 ||
        kernel_set_ucred_caps(me, caps_all) != 0)
        return;
    kernel_set_ucred_authid(me, 0x4801000000000013ULL);
}

static void resolve(void) {
    void *h = dlopen("/system/common/lib/libSceAppInstUtil.sprx", RTLD_LAZY);
    if (!h) return;
    g_init = (int (*)(void))dlsym(h, "sceAppInstUtilInitialize");
    g_install = (int (*)(sony_source_t *, sony_result_t *, sony_playgo_t *))
        dlsym(h, "sceAppInstUtilInstallByPackage");
    g_status = (int (*)(const char *, void *))dlsym(h, "sceAppInstUtilGetInstallStatus");
    g_content_id = (int (*)(const char *, char *, bool *))
        dlsym(h, "sceAppInstUtilGetContentIdFromPkg");
}

static int init_once(void) {
    static int done, rc;
    if (!done) {
        if (!g_init) return -1;
        rc = g_init();
        // 0x80990001: already initialized
        if (rc == (int)0x80990001) rc = 0;
        done = (rc == 0);
    }
    return rc;
}

static void handle(const pkg_ipc_request_t *q, pkg_ipc_reply_t *r) {
    static sony_source_t meta;
    static sony_result_t info;
    static sony_playgo_t playgo;

    switch (q->op) {
    case PKG_OP_HELLO:
        r->rc = PKG_IPC_VERSION;
        break;
    case PKG_OP_INIT:
        r->rc = (g_install && g_status) ? init_once() : -1;
        break;
    case PKG_OP_PROBE: {
        bool is_app = false;
        if (!g_content_id) { r->rc = -1; break; }
        r->rc = g_content_id(q->uri, r->content_id, &is_app);
        r->is_app = is_app;
        break;
    }
    case PKG_OP_INSTALL:
        if (!g_install || init_once() != 0) { r->rc = -1; break; }
        memset(&meta, 0, sizeof(meta));
        memset(&info, 0, sizeof(info));
        memset(&playgo, 0, sizeof(playgo));
        meta.source = q->uri;
        meta.extra_source = "";
        meta.scenario = "";
        meta.content_id = "";
        meta.title = q->name;
        meta.icon = "";
        r->rc = g_install(&meta, &info, &playgo);
        memcpy(r->content_id, info.content_id, PKG_CONTENTID_SIZE);
        break;
    case PKG_OP_STATUS:
        if (!g_status) { r->rc = -1; break; }
        r->rc = g_status(q->content_id, &r->status);
        break;
    default:
        r->rc = -1;
    }
}

static int read_all(int fd, void *buf, size_t len) {
    char *p = buf;
    while (len) {
        struct pollfd pf = { fd, POLLIN, 0 };
        if (poll(&pf, 1, 5000) <= 0) return -1;
        ssize_t n = recv(fd, p, len, 0);
        if (n <= 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void write_all(int fd, const void *buf, size_t len) {
    const char *p = buf;
    while (len) {
        ssize_t n = send(fd, p, len, 0);
        if (n <= 0) return;
        p += n;
        len -= (size_t)n;
    }
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    trace("helper: started");
    // own name, so a newly loaded server does not take this for a stale copy
    syscall(SYS_thr_set_name, (long)-1, PKG_HELPER_NAME);
    elevate();
    trace("helper: elevated");

    // resolve before taking the port: if loading ever hangs, a frozen helper
    // must not be left holding it
    resolve();
    trace(g_install && g_status ? "helper: ready" : "helper: installer library not available");

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return 1;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(PKG_IPC_PORT);
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 4) != 0) {
        trace("helper: port taken, leaving");
        close(ls);
        return 1;               // another helper is serving
    }

    trace("helper: listening");
    pthread_t t;
    if (pthread_create(&t, NULL, watchdog, NULL) == 0) pthread_detach(t);

    static pkg_ipc_request_t q;
    static pkg_ipc_reply_t r;
    for (;;) {
        struct pollfd pf = { ls, POLLIN, 0 };
        int n = poll(&pf, 1, IDLE_EXIT_MS);
        if (n == 0) break;
        if (n < 0) { if (errno == EINTR) continue; break; }
        int c = accept(ls, NULL, NULL);
        if (c < 0) continue;
        if (read_all(c, &q, sizeof(q)) == 0 && q.magic == PKG_IPC_MAGIC) {
            q.uri[sizeof(q.uri) - 1] = 0;
            q.name[sizeof(q.name) - 1] = 0;
            q.content_id[sizeof(q.content_id) - 1] = 0;
            memset(&r, 0, sizeof(r));
            r.magic = PKG_IPC_MAGIC;
            if (q.op != PKG_OP_QUIT) {
                g_call_started = now_sec();
                handle(&q, &r);
                g_call_started = 0;
            }
            write_all(c, &r, sizeof(r));
            if (q.op == PKG_OP_QUIT) { close(c); break; }
        }
        close(c);
    }
    close(ls);
    return 0;
}
