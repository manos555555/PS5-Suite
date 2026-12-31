// ============================================================================
// VIRTUAL CONTROLLERS — extra players from the network.
// How a virtual controller is created comes from YetAnotherControllerEnabler
// by megacadedev (GPL-3.0):
// https://github.com/megacadedev/yetanothercontrollerenabler
// The pad service can create a controller that exists only in software; games
// read it like a DualSense, and the console asks who is using it, exactly as for
// a real one. Commands (CMD_VPAD):
//   "add"                                        → "<slot> <device id>"
//   "s <slot> <buttons hex> <lx> <ly> <rx> <ry> <l2> <r2> [side]"   no reply
//        side: 1 / 2 = a click on the left / right half of the touchpad
//   "del <slot>"                                 → OK
//   "list"                                       → one line per controller
// A controller belongs to the connection that added it and goes with it.
// ============================================================================
#define VPAD_MAX        3       // the console takes four controllers in all
#define VPAD_STALE_MS   1500    // no news this long: everything released
#define VPAD_FILE       "/data/ps5suite/vpad_devices"

extern int sceUserServiceIsGuestUser(int, int *);
extern int sceUserServiceLogout(int);
extern int scePadSetProcessPrivilege(int);
extern int scePadVirtualDeviceAddDevice(void *, int);
extern int scePadVirtualDeviceInsertData(int, const void *);
extern int scePadVirtualDeviceDeleteDevice(int);
extern uint64_t sceKernelGetProcessTime(void);
extern int sceKernelDebugOutText(int, const char *);

typedef struct { uint16_t x, y; uint8_t id, res[3]; } vpad_touch_t;
typedef struct {
    uint32_t buttons;
    uint8_t lx, ly, rx, ry, l2, r2, analog_res[2];
    float orient[4], accel[3], angvel[3];
    uint8_t touch_count, touch_res[7];
    vpad_touch_t touch[2];
    int32_t connected;
    uint64_t timestamp;
    uint32_t ext_id;
    uint8_t ext_res, ext_len, ext_data[10];
    uint8_t connected_count, res[2], unique_len, unique[12];
} vpad_sample_t;
_Static_assert(sizeof(vpad_sample_t) == 120, "pad sample size");

typedef struct {
    bool used;
    int handle;
    const void *owner;
    uint32_t buttons;
    uint8_t lx, ly, rx, ry, l2, r2;
    uint8_t side, finger;
    long long updated_ms;
    int last_rc;
} vpad_slot_t;

static vpad_slot_t g_vpad[VPAD_MAX];
static pthread_mutex_t g_vpad_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_vpad_add_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_vpad_feeding;

// The console answers in the return value: 1 for a guest, 0 for an account,
// an error code for an id it does not know.
static int vpad_is_guest(int user_id) {
    int out = 0;
    return sceUserServiceIsGuestUser(user_id, &out) == 1;
}

static long long vpad_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void vpad_neutral(vpad_slot_t *p) {
    p->buttons = 0;
    p->lx = p->ly = p->rx = p->ry = 128;
    p->l2 = p->r2 = 0;
    p->side = 0;
}

static int vpad_insert(const vpad_slot_t *p) {
    vpad_sample_t s;
    memset(&s, 0, sizeof(s));
    s.buttons = p->buttons;
    if (p->l2 >= 30) s.buttons |= 0x100;
    if (p->r2 >= 30) s.buttons |= 0x200;
    s.lx = p->lx; s.ly = p->ly; s.rx = p->rx; s.ry = p->ry;
    s.l2 = p->l2; s.r2 = p->r2;
    s.orient[3] = 1.0f;
    if (p->side) {   // one finger on the asked half, and the click with it
        s.buttons |= 0x100000;
        s.touch_count = 1;
        s.touch[0].x = p->side == 2 ? 1440 : 480;
        s.touch[0].y = 471;
        s.touch[0].id = p->finger;
    }
    s.connected = 1;
    s.connected_count = 1;
    uint64_t t = sceKernelGetProcessTime();   // the service drops other clocks
    s.timestamp = t > 1000 ? t - 1000 : t;
    return scePadVirtualDeviceInsertData(p->handle, &s);
}

static void *vpad_feed_thread(void *arg) {
    (void)arg;
    for (;;) {
        bool any = false;
        pthread_mutex_lock(&g_vpad_lock);
        long long now = vpad_now_ms();
        for (int i = 0; i < VPAD_MAX; i++) {
            vpad_slot_t *p = &g_vpad[i];
            if (!p->used) continue;
            any = true;
            if (now - p->updated_ms > VPAD_STALE_MS) vpad_neutral(p);
            p->last_rc = vpad_insert(p);
        }
        pthread_mutex_unlock(&g_vpad_lock);
        usleep(any ? 8000 : 100000);
    }
    return NULL;
}

// The handles in use, so that a later payload can remove what this one left.
static void vpad_save_handles(void) {
    FILE *f = fopen(VPAD_FILE, "w");
    if (!f) return;
    for (int i = 0; i < VPAD_MAX; i++)
        if (g_vpad[i].used) fprintf(f, "%d\n", g_vpad[i].handle);
    fclose(f);
}

static void vpad_cleanup_stale(void) {
    FILE *f = fopen(VPAD_FILE, "r");
    if (!f) return;
    int handle;
    sceUserServiceInitialize(NULL);
    scePadInit();
    scePadSetProcessPrivilege(1);
    while (fscanf(f, "%d", &handle) == 1) scePadVirtualDeviceDeleteDevice(handle);
    fclose(f);
    unlink(VPAD_FILE);
}

// Ids of software controllers that the kernel log announces after `from`.
static int vpad_log_ids(const char *log, const char *from, int *ids, int max) {
    int n = 0;
    const char *p = from ? from : log;
    while ((p = strstr(p, "SCE_MBUS_EVENT_DEVICE_ADDED [DeviceId:0x")) != NULL) {
        p += strlen("SCE_MBUS_EVENT_DEVICE_ADDED [DeviceId:0x");
        unsigned long long id = strtoull(p, NULL, 16);
        const char *end = strchr(p, '\n');
        const char *kind = strstr(p, "[subType:22]");
        if (!kind || (end && kind > end) || id > 0x7fffffffULL) continue;
        if (n == max) { memmove(ids, ids + 1, (max - 1) * sizeof(*ids)); n--; }
        ids[n++] = (int)id;
    }
    return n;
}

static char *vpad_read_log(void) {
    size_t size = 0;
    if (sysctlbyname("kern.msgbuf", NULL, &size, NULL, 0) != 0 || !size) return NULL;
    if (size > 512 * 1024) size = 512 * 1024;
    char *buf = malloc(size + 1);
    if (!buf) return NULL;
    size_t got = size;
    if (sysctlbyname("kern.msgbuf", buf, &got, NULL, 0) != 0) { free(buf); return NULL; }
    for (size_t i = 0; i < got; i++)
        if (!buf[i]) buf[i] = ' ';
    buf[got] = 0;
    return buf;
}

// Creates one controller. Returns its device id, or a negative service code.
static int vpad_create(void) {
    static unsigned serial;
    int before[32], nbefore = 0;
    char *log = vpad_read_log();
    if (log) { nbefore = vpad_log_ids(log, NULL, before, 32); free(log); }

    char marker[64];
    snprintf(marker, sizeof(marker), "ps5suite-vpad-%d-%u\n", getpid(), ++serial);
    sceKernelDebugOutText(0, marker);
    marker[strlen(marker) - 1] = 0;

    sceUserServiceInitialize(NULL);
    scePadInit();
    scePadSetProcessPrivilege(1);
    struct { int32_t size, user_id, pad[6]; } param;
    memset(&param, 0, sizeof(param));
    param.size = sizeof(param);
    param.user_id = 1;
    for (int i = 0; i < 6; i++) param.pad[i] = 0x7eadbeef;
    // 0x803B0006 comes back while the console still has to ask who is using
    // it: the controller exists all the same, so the log has the last word
    int rc = scePadVirtualDeviceAddDevice(&param, 3 /* DualSense */);

    for (int tries = 0; tries < 60; tries++) {
        usleep(50000);
        if (!(log = vpad_read_log())) break;
        const char *from = strstr(log, marker);
        int ids[32], n = vpad_log_ids(log, from, ids, 32), found = -1;
        for (int i = n - 1; i >= 0 && found < 0; i--) {
            bool old = false;
            for (int k = 0; !from && k < nbefore; k++) old = old || before[k] == ids[i];
            if (!old) found = ids[i];
        }
        free(log);
        if (found >= 0) return found;
    }
    return rc < 0 ? rc : -1;
}

static void vpad_remove_slot(int i) {
    pthread_mutex_lock(&g_vpad_lock);
    if (g_vpad[i].used) {
        vpad_neutral(&g_vpad[i]);
        vpad_insert(&g_vpad[i]);
        scePadVirtualDeviceDeleteDevice(g_vpad[i].handle);
        g_vpad[i].used = false;
        g_vpad[i].owner = NULL;
        vpad_save_handles();
    }
    pthread_mutex_unlock(&g_vpad_lock);
}

static void vpad_release_owner(const void *owner) {
    for (int i = 0; i < VPAD_MAX; i++)
        if (g_vpad[i].used && g_vpad[i].owner == owner) vpad_remove_slot(i);
}

static void handle_vpad(client_session_t *session, const char *arg) {
    unsigned buttons, lx, ly, rx, ry, l2, r2, side = 0;
    int slot;
    if (sscanf(arg, "s %d %x %u %u %u %u %u %u %u", &slot, &buttons,
               &lx, &ly, &rx, &ry, &l2, &r2, &side) >= 8) {
        pthread_mutex_lock(&g_vpad_lock);
        if (slot >= 0 && slot < VPAD_MAX && g_vpad[slot].used &&
            g_vpad[slot].owner == session) {
            vpad_slot_t *p = &g_vpad[slot];
            p->buttons = buttons;
            p->lx = lx; p->ly = ly; p->rx = rx; p->ry = ry;
            p->l2 = l2; p->r2 = r2;
            if (side && !p->side) p->finger = (p->finger + 1) & 0x7f;
            p->side = side <= 2 ? side : 0;
            p->updated_ms = vpad_now_ms();
        }
        pthread_mutex_unlock(&g_vpad_lock);
        return;
    }
    if (!strcmp(arg, "add")) {
        pthread_mutex_lock(&g_vpad_add_lock);
        slot = -1;
        for (int i = 0; i < VPAD_MAX && slot < 0; i++)
            if (!g_vpad[i].used) slot = i;
        if (slot < 0) {
            pthread_mutex_unlock(&g_vpad_add_lock);
            send_error(session->sock, "All extra controllers are taken");
            return;
        }
        int id = vpad_create();
        if (id < 0) {
            char why[80];
            snprintf(why, sizeof(why), "The console refused the controller (0x%08x)", (unsigned)id);
            pthread_mutex_unlock(&g_vpad_add_lock);
            send_error(session->sock, why);
            return;
        }
        pthread_mutex_lock(&g_vpad_lock);
        vpad_slot_t *p = &g_vpad[slot];
        memset(p, 0, sizeof(*p));
        vpad_neutral(p);
        p->handle = id;
        p->owner = session;
        p->updated_ms = vpad_now_ms();
        p->used = true;
        vpad_save_handles();
        if (!g_vpad_feeding) {
            pthread_t t;
            if (pthread_create(&t, NULL, vpad_feed_thread, NULL) == 0) {
                pthread_detach(t);
                g_vpad_feeding = true;
            }
        }
        pthread_mutex_unlock(&g_vpad_lock);
        pthread_mutex_unlock(&g_vpad_add_lock);
        char reply[48];
        int n = snprintf(reply, sizeof(reply), "%d %d", slot, id);
        send_response(session->sock, RESP_DATA, reply, n);
        return;
    }
    if (sscanf(arg, "del %d", &slot) == 1) {
        if (slot >= 0 && slot < VPAD_MAX && g_vpad[slot].used &&
            g_vpad[slot].owner == session) {
            vpad_remove_slot(slot);
            send_ok(session->sock, "Controller removed");
        } else {
            send_error(session->sock, "No such controller of yours");
        }
        return;
    }
    if (!strcmp(arg, "users")) {   // how many are signed in (four is full)
        sceUserServiceInitialize(NULL);
        int ids[4] = { -1, -1, -1, -1 }, count = 0;
        sceUserServiceGetLoginUserIdList(ids);
        for (int i = 0; i < 4; i++)
            if (ids[i] > 0) count++;
        char reply[16];
        int n = snprintf(reply, sizeof(reply), "%d", count);
        send_response(session->sock, RESP_DATA, reply, n);
        return;
    }
    if (!strcmp(arg, "who")) {   // the signed-in ids; a guest also by name
        sceUserServiceInitialize(NULL);
        int ids[4] = { -1, -1, -1, -1 };
        sceUserServiceGetLoginUserIdList(ids);
        char reply[256];
        int n = 0;
        for (int i = 0; i < 4; i++) {
            if (ids[i] <= 0) continue;
            int guest = vpad_is_guest(ids[i]);
            char name[32] = "-";
            if (guest) sceUserServiceGetUserName(ids[i], name, sizeof(name));
            name[sizeof(name) - 1] = 0;
            n += snprintf(reply + n, sizeof(reply) - n, "%d %d %s\n", ids[i], guest, name);
        }
        send_response(session->sock, RESP_DATA, reply, n);
        return;
    }
    if (!strncmp(arg, "signout ", 8)) {   // guests only, never an account
        sceUserServiceInitialize(NULL);
        int id = atoi(arg + 8);
        if (id <= 0 || !vpad_is_guest(id)) {
            send_error(session->sock, "Not a signed-in guest");
            return;
        }
        int rc = sceUserServiceLogout(id);
        char reply[16];
        int n = snprintf(reply, sizeof(reply), "0x%08x", (unsigned)rc);
        send_response(session->sock, RESP_DATA, reply, n);
        return;
    }
    if (!strcmp(arg, "list")) {
        char reply[256];
        int n = 0;
        pthread_mutex_lock(&g_vpad_lock);
        for (int i = 0; i < VPAD_MAX; i++)
            if (g_vpad[i].used)
                n += snprintf(reply + n, sizeof(reply) - n, "%d %d %s 0x%08x %x %u,%u %u\n", i,
                              g_vpad[i].handle, g_vpad[i].owner == session ? "yours" : "other",
                              (unsigned)g_vpad[i].last_rc, g_vpad[i].buttons,
                              g_vpad[i].lx, g_vpad[i].ly, g_vpad[i].side);
        pthread_mutex_unlock(&g_vpad_lock);
        send_response(session->sock, RESP_DATA, reply, n);
        return;
    }
    send_error(session->sock, "Unknown controller command");
}
