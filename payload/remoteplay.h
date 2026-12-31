// Remote Play: the console's switch for it, and pairing a new device by PIN.
// Included once, by main.c.
//
// CMD_REMOTEPLAY takes "verb" or "verb|value":
//   status                     what the console says right now
//   enable | disable           the Remote Play switch
//   enableuser | disableuser   the user's own permission (firmware 10 and later)
//   restart                    a fresh SceRemotePlay
//   pin [|account id]          ask for a PIN and start waiting for a device
//   poll | cancel              follow the waiting PIN, or give it up
//   unpair                     forget every paired device
// The answer is JSON: the report built by rplay_report().

#define RPLAY_USERS        16
#define RPLAY_PIN_MS       (5 * 60 * 1000)
#define RPLAY_SWITCH_KEY   0x41810000u

// Error values of libSceRemoteplay, and what a registration check can answer.
#define RPLAY_E_STARTED    ((int)0x80FC0003)
#define RPLAY_E_ACCOUNT    0x80FC1040u
#define RPLAY_E_WRONG_PIN  0x80FC1047u
enum { RPLAY_REG_DONE = 2, RPLAY_REG_REFUSED = 3, RPLAY_REG_DROPPED = 4 };

// ---------------- registry -------------------------------------------------
// Numbered records (one per user, or per paired device) sit 0x10000 apart.
#define RPLAY_AT(first, n)     ((uint32_t)(first) + ((uint32_t)(n) - 1u) * 0x10000u)
#define RPLAY_USER_ID(n)       RPLAY_AT(0x07800100u, n)
#define RPLAY_USER_NAME(n)     RPLAY_AT(0x07800200u, n)
#define RPLAY_USER_ACCOUNT(n)  RPLAY_AT(0x07800500u, n)
#define RPLAY_USER_ALLOWED(n)  RPLAY_AT(0x07807801u, n)
#define RPLAY_USER_KIND(n)     RPLAY_AT(0x0780B007u, n)

// Paired devices are kept in up to three tables, depending on the firmware.
// The newer two also hold the keys of the pairing; 0 = not in that table.
static const struct rplay_table {
    int      number, records;
    uint32_t owner, secret, aes, kind;
} rplay_tables[] = {
    { 1, 32, 0x41010100u, 0,           0,           0x41010400u },
    { 2, 16, 0x42800100u, 0x42800200u, 0x42800300u, 0x42800400u },
    { 3, 16, 0x43800100u, 0x43800200u, 0x43800300u, 0x43800400u },
};
#define RPLAY_TABLES (int)(sizeof(rplay_tables) / sizeof(rplay_tables[0]))

// ---------------- Sony libraries, looked up when first needed --------------
// Neither is linked: a firmware without one of them must not stop the payload.
static struct {
    int (*get_int)(uint32_t key, int *value);
    int (*set_int)(uint32_t key, int value);
    int (*get_str)(uint32_t key, char *text, size_t size);
    int (*get_bin)(uint32_t key, void *data, size_t size);
} rplay_reg;

static struct {
    int (*start)(void *, size_t);
    int (*stop)(void);
    int (*new_pin)(uint32_t *pin);
    int (*check)(uint32_t *state, uint32_t *error);
    int (*drop_pin)(int);
    int (*forget_all)(void);
} rplay_api;

static void *rplay_open(const char *file) {
    static const char *const dirs[] = {
        "/system/common/lib", "/system_ex/common/lib", "/system/priv/lib" };
    char path[128];
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "%s/%s", dirs[i], file);
        void *h = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
        if (h) return h;
    }
    return NULL;
}

static void rplay_load(void) {
    static int loaded;
    if (loaded) return;

    // the registry calls are often in the process already
    if (!dlsym(RTLD_DEFAULT, "sceRegMgrGetInt")) rplay_open("libSceRegMgr.sprx");
    *(void **)&rplay_reg.get_int = dlsym(RTLD_DEFAULT, "sceRegMgrGetInt");
    *(void **)&rplay_reg.set_int = dlsym(RTLD_DEFAULT, "sceRegMgrSetInt");
    *(void **)&rplay_reg.get_str = dlsym(RTLD_DEFAULT, "sceRegMgrGetStr");
    *(void **)&rplay_reg.get_bin = dlsym(RTLD_DEFAULT, "sceRegMgrGetBin");

    void *lib = rplay_open("libSceRemoteplay.sprx");
    if (!lib) lib = RTLD_DEFAULT;
    *(void **)&rplay_api.start      = dlsym(lib, "sceRemoteplayInitialize");
    *(void **)&rplay_api.stop       = dlsym(lib, "sceRemoteplayTerminate");
    *(void **)&rplay_api.new_pin    = dlsym(lib, "sceRemoteplayGeneratePinCode");
    *(void **)&rplay_api.check      = dlsym(lib, "sceRemoteplayConfirmDeviceRegist");
    *(void **)&rplay_api.drop_pin   = dlsym(lib, "sceRemoteplayNotifyPinCodeError");
    *(void **)&rplay_api.forget_all = dlsym(lib, "sceRemoteplayClearAllRegistData");
    loaded = 1;
}

static int rplay_read_int(uint32_t key, int otherwise) {
    int v = otherwise;
    if (!rplay_reg.get_int || rplay_reg.get_int(key, &v) != 0) return otherwise;
    return v;
}

// Opens a session with the library from nothing: one left over from before may
// still point at a SceRemotePlay that is gone.
static int rplay_session(void) {
    if (!rplay_api.start) return -1;
    if (rplay_api.stop) rplay_api.stop();
    int rc = rplay_api.start(NULL, 0);
    if (rc != 0 && rc != RPLAY_E_STARTED) rc = rplay_api.start((void *)1, 0);
    return rc == RPLAY_E_STARTED ? 0 : rc;
}

// ---------------- who we pair for ------------------------------------------
typedef struct {
    int     uid;
    int     record;         // 1..16 in the user registry, 0 = nobody
    uint8_t account[8];     // the PSN account id, all zero = none
} rplay_user_t;

// Fills `who` if this user has a registry record with an account on it.
static int rplay_user_of(int uid, rplay_user_t *who) {
    if (uid <= 0 || !rplay_reg.get_bin) return 0;
    for (int n = 1; n <= RPLAY_USERS; n++) {
        if (rplay_read_int(RPLAY_USER_ID(n), 0) != uid) continue;
        uint8_t id[8] = { 0 }, any = 0;
        if (rplay_reg.get_bin(RPLAY_USER_ACCOUNT(n), id, sizeof(id)) != 0) return 0;
        for (int i = 0; i < 8; i++) any |= id[i];
        if (!any) return 0;
        who->uid = uid;
        who->record = n;
        memcpy(who->account, id, sizeof(id));
        return 1;
    }
    return 0;
}

// The user in front of the console first. There may be none (sitting at the
// dashboard), so any other signed-in user with an account will do.
static int rplay_pick_user(rplay_user_t *who) {
    memset(who, 0, sizeof(*who));
    sceUserServiceInitialize(NULL);
    int front = 0;
    if (sceUserServiceGetForegroundUser(&front) == 0 && rplay_user_of(front, who))
        return 1;
    int signed_in[RPLAY_USERS];
    memset(signed_in, 0xff, sizeof(signed_in));
    if (sceUserServiceGetLoginUserIdList(signed_in) != 0) return 0;
    for (int i = 0; i < RPLAY_USERS; i++)
        if (rplay_user_of(signed_in[i], who)) return 1;
    return 0;
}

static int rplay_per_user(void) {
    return kernel_get_fw_version() >= 0x10000000u;   // unknown (0) counts as no
}

static void rplay_base64(const uint8_t *data, int len, char *out) {
    static const char digits[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t held = 0;
    int bits = 0, n = 0;
    for (int i = 0; i < len; i++) {
        held = (held << 8) | data[i];
        for (bits += 8; bits >= 6; bits -= 6)
            out[n++] = digits[(held >> (bits - 6)) & 63];
    }
    if (bits) out[n++] = digits[(held << (6 - bits)) & 63];
    while (n & 3) out[n++] = '=';
    out[n] = 0;
}

// ---------------- what we remember between commands ------------------------
typedef enum {
    RPLAY_IDLE, RPLAY_WAITING, RPLAY_PAIRED, RPLAY_FAILED, RPLAY_EXPIRED
} rplay_phase_t;

static struct {
    rplay_phase_t phase;
    char    pin[9];
    char    problem[160];
    char    account[32];        // what the device has to pair with, base64
    int64_t until_ms;
    int     devices_before;
    int     from_shellui;       // which side made the PIN
    int     restart_needed;     // after a refusal SceRemotePlay stays stuck
} rplay;

static int64_t rplay_clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void rplay_set_phase(rplay_phase_t phase, const char *problem) {
    rplay.phase = phase;
    snprintf(rplay.problem, sizeof(rplay.problem), "%s", problem ? problem : "");
    if (phase != RPLAY_WAITING) {
        rplay.pin[0] = 0;
        rplay.until_ms = 0;
    }
}

// ---------------- the report -----------------------------------------------
typedef struct {
    char  *at;
    size_t size, used;
} rplay_text_t;

static void rplay_put(rplay_text_t *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->at + t->used, t->size - t->used, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t room = t->size - t->used - 1;
    t->used += (size_t)n < room ? (size_t)n : room;
}

static void rplay_put_string(rplay_text_t *t, const char *name, const char *value) {
    rplay_put(t, "\"%s\":\"", name);
    for (const unsigned char *c = (const unsigned char *)value; *c; c++) {
        if (*c == '"' || *c == '\\') rplay_put(t, "\\%c", *c);
        else if (*c < 0x20)          rplay_put(t, "\\u%04x", *c);
        else                         rplay_put(t, "%c", *c);
    }
    rplay_put(t, "\",");
}

static int rplay_device_count(void) {
    int count = 0;
    for (int i = 0; i < RPLAY_TABLES; i++)
        for (int n = 1; n <= rplay_tables[i].records; n++) {
            int uid = rplay_read_int(RPLAY_AT(rplay_tables[i].owner, n), 0);
            if (uid != 0 && uid != -1) count++;
        }
    return count;
}

// "devices":[...],"device_count":n,
static void rplay_put_devices(rplay_text_t *t) {
    int count = 0;
    rplay_put(t, "\"devices\":[");
    for (int i = 0; i < RPLAY_TABLES; i++) {
        const struct rplay_table *tab = &rplay_tables[i];
        for (int n = 1; n <= tab->records; n++) {
            int uid = rplay_read_int(RPLAY_AT(tab->owner, n), 0);
            if (uid == 0 || uid == -1) continue;
            if (t->size - t->used < 256) break;     // keep room for the rest
            rplay_put(t, "%s{\"table\":%d,\"slot\":%d,\"user_id\":%d,\"client_type\":%d",
                      count++ ? "," : "", tab->number, n, uid,
                      rplay_read_int(RPLAY_AT(tab->kind, n), 0));
            if (tab->secret) {
                uint8_t aes[16] = { 0 };
                if (rplay_reg.get_bin)
                    rplay_reg.get_bin(RPLAY_AT(tab->aes, n), aes, sizeof(aes));
                rplay_put(t, ",\"regist_key\":\"0x%08X\",\"aes\":\"",
                          (unsigned)rplay_read_int(RPLAY_AT(tab->secret, n), 0));
                for (int b = 0; b < 16; b++) rplay_put(t, "%02X", aes[b]);
                rplay_put(t, "\"");
            }
            rplay_put(t, "}");
        }
    }
    rplay_put(t, "],\"device_count\":%d,", count);
}

// The console's network MAC as 12 hex digits, or "" — a device reusing an
// earlier pairing has to present it.
static void rplay_mac(char *out, size_t size) {
    uint8_t mac[6] = { 0 };
    out[0] = 0;
    if (g_netctl_inited < 0)
        g_netctl_inited = wdg_fn_call((void *)sceNetCtlInit, NULL, NULL, NULL, NULL,
                                      NETCTL_CALL_TIMEOUT_MS) == 0;
    if (g_netctl_inited) {
        static uint8_t info[NETCTL_INFO_BUFSZ];
        memset(info, 0, sizeof(info));
        if (netctl_getinfo(NETCTL_INFO_ETHER_ADDR, info) == 0) memcpy(mac, info, 6);
    }
    struct ifaddrs *all = NULL;
    if (!(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) && getifaddrs(&all) == 0) {
        for (struct ifaddrs *a = all; a; a = a->ifa_next) {
            if (!a->ifa_addr || a->ifa_addr->sa_family != AF_LINK) continue;
            const struct sockaddr_dl *link = (const struct sockaddr_dl *)a->ifa_addr;
            if (link->sdl_alen != 6) continue;
            memcpy(mac, link->sdl_data + link->sdl_nlen, 6);
            if (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) break;
        }
        freeifaddrs(all);
    }
    if (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5])
        snprintf(out, size, "%02x%02x%02x%02x%02x%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void rplay_report(char *out, size_t size) {
    static const char *const phases[] =
        { "idle", "waiting", "paired", "failed", "timeout" };
    rplay_text_t t = { out, size, 0 };
    rplay_user_t who;
    char account[32] = "", kind[24] = "", name[40] = "", mac[16];
    int allowed = 0;

    if (rplay_pick_user(&who)) {
        rplay_base64(who.account, sizeof(who.account), account);
        if (rplay_reg.get_str) {
            rplay_reg.get_str(RPLAY_USER_KIND(who.record), kind, sizeof(kind) - 1);
            rplay_reg.get_str(RPLAY_USER_NAME(who.record), name, sizeof(name) - 1);
        }
        if (rplay_per_user())
            allowed = rplay_read_int(RPLAY_USER_ALLOWED(who.record), 0);
    }
    int64_t left = rplay.phase == RPLAY_WAITING ? rplay.until_ms - rplay_clock_ms() : 0;

    rplay_put(&t, "{");
    rplay_put_string(&t, "state", phases[rplay.phase]);
    rplay_put_string(&t, "pin", rplay.pin);
    rplay_put_string(&t, "err", rplay.problem);
    rplay_put_string(&t, "pin_via", rplay.phase != RPLAY_WAITING ? "" :
                                    rplay.from_shellui ? "shellui" : "local");
    rplay_put_string(&t, "account_id", rplay.account[0] ? rplay.account : account);
    rplay_put_string(&t, "account_type", kind);
    rplay_put_string(&t, "user_name", name);
    rplay_put(&t, "\"seconds_left\":%d,\"account_uid\":%d,",
              left > 0 ? (int)((left + 999) / 1000) : 0, who.uid);
    rplay_put(&t, "\"service_enabled\":%d,\"has_per_user\":%d,\"user_enabled\":%d,",
              rplay_read_int(RPLAY_SWITCH_KEY, 0) != 0, rplay_per_user(), allowed != 0);
    rplay_put(&t, "\"symbols_ok\":%d,\"regmgr_ok\":%d,",
              rplay_api.start && rplay_api.new_pin && rplay_api.check,
              rplay_reg.get_int != NULL);
    rplay_put_devices(&t);
    rplay_mac(mac, sizeof(mac));
    rplay_put_string(&t, "mac", mac);
    if (t.used && t.at[t.used - 1] == ',') t.used--;
    rplay_put(&t, "}");
}

// ---------------- SceRemotePlay --------------------------------------------
static void rplay_restart_service(void) {
    pid_t old = proc_find_name("SceRemotePlay");
    if (old <= 0) return;
    kill(old, SIGKILL);
    for (int waited = 0; waited < 6000; waited += 200) {
        usleep(200000);
        pid_t now = proc_find_name("SceRemotePlay");
        if (now > 0 && now != old) break;
    }
    usleep(500000);                     // time to start listening again
}

// ---------------- the same calls, made inside SceShellUI -------------------
// SceRemotePlay only accepts a new device for a PIN that an application asked
// for. A PIN made from this payload is a number nobody listens for (idlesauce
// found this), so the calls are made in ShellUI, briefly stopped each time.
enum { RPLAY_UI_NEW_PIN, RPLAY_UI_CHECK, RPLAY_UI_DROP };

static intptr_t rplay_ui_words;     // inside ShellUI: pin, state, error

static long rplay_in_shellui(int what, uint32_t *out) {
    static pid_t words_in;          // a restarted ShellUI forgets our words
    pid_t ui = proc_find_name("SceShellUI");
    if (ui <= 0) return -1;
    if (ui != words_in) {
        rplay_ui_words = 0;
        words_in = ui;
    }
    if (what != RPLAY_UI_NEW_PIN && !rplay_ui_words) return -1;

    intptr_t new_pin = scp_sym_mod(ui, "libSceRemoteplay.sprx", "sceRemoteplayGeneratePinCode");
    intptr_t check   = scp_sym_mod(ui, "libSceRemoteplay.sprx", "sceRemoteplayConfirmDeviceRegist");
    intptr_t drop    = scp_sym_mod(ui, "libSceRemoteplay.sprx", "sceRemoteplayNotifyPinCodeError");
    intptr_t alloc   = scp_sym_mod(ui, "libSceLibcInternal.sprx", "calloc");
    intptr_t release = scp_sym_mod(ui, "libSceLibcInternal.sprx", "free");
    if (!new_pin || !check || !alloc) return -1;

    pid_t me = getpid();
    uint64_t authid = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);
    rpc_sess_t s;
    memset(&s, 0, sizeof(s));
    long rc = rpc_attach(&s, ui, new_pin);
    if (rc == 0) {
        switch (what) {
        case RPLAY_UI_NEW_PIN:
            if (drop) rpc_call(&s, drop, 1, 0, 0, 0, 0, 0);     // an older PIN
            if (!rplay_ui_words) {
                intptr_t mem = rpc_call(&s, alloc, 3, sizeof(uint32_t), 0, 0, 0, 0);
                if (mem > 0) rplay_ui_words = mem;
            }
            rc = rplay_ui_words ? rpc_call(&s, new_pin, rplay_ui_words, 0, 0, 0, 0, 0) : -1;
            if (rc == 0) rpc_read(ui, rplay_ui_words, out, sizeof(uint32_t));
            break;
        case RPLAY_UI_CHECK:
            rc = rpc_call(&s, check, rplay_ui_words + 4, rplay_ui_words + 8, 0, 0, 0, 0);
            if (rc == 0) rpc_read(ui, rplay_ui_words + 4, out, 2 * sizeof(uint32_t));
            break;
        case RPLAY_UI_DROP:
            if (drop) rpc_call(&s, drop, 1, 0, 0, 0, 0, 0);
            if (release) {
                rpc_call(&s, release, rplay_ui_words, 0, 0, 0, 0, 0);
                rplay_ui_words = 0;
            }
            break;
        }
    }
    rpc_detach(&s);                     // also after a failed attach
    kernel_set_ucred_authid(me, authid);
    return rc;
}

static void rplay_drop_pin(void) {
    rplay_in_shellui(RPLAY_UI_DROP, NULL);
    if (rplay_api.drop_pin) rplay_api.drop_pin(1);
}

// ---------------- pairing ---------------------------------------------------
// A PIN from ShellUI, or from our own session where ShellUI cannot be used.
static int rplay_make_pin(uint32_t *pin) {
    long ui = rplay_in_shellui(RPLAY_UI_NEW_PIN, pin);
    if (ui == 0) {
        rplay.from_shellui = 1;
        return 0;
    }
    int rc = -1;
    for (int attempt = 0; attempt < 2 && rc != 0; attempt++) {
        if (attempt) rplay_restart_service();
        rc = rplay_session();
        if (rc == 0 && rplay_api.drop_pin) rplay_api.drop_pin(1);
        if (rc == 0) rc = rplay_api.new_pin(pin);
    }
    if (rc != 0) {
        char why[96];
        snprintf(why, sizeof(why), "the console gave no PIN (0x%08X, ShellUI %ld)",
                 (unsigned)rc, ui);
        rplay_set_phase(RPLAY_FAILED, why);
        return -1;
    }
    rplay.from_shellui = 0;
    return 0;
}

static void rplay_start_pairing(const char *account, char *notice, size_t notice_size) {
    rplay_user_t who;
    if (!rplay_api.start || !rplay_api.new_pin || !rplay_api.check) {
        rplay_set_phase(RPLAY_FAILED, "this firmware does not offer Remote Play pairing here");
        return;
    }
    // with the switch off the PIN would be useless
    if (rplay_reg.set_int && rplay_read_int(RPLAY_SWITCH_KEY, 1) != 1)
        rplay_reg.set_int(RPLAY_SWITCH_KEY, 1);
    int found = rplay_pick_user(&who);
    if (!found && !account[0]) {
        rplay_set_phase(RPLAY_FAILED, "no signed-in user with a PSN account");
        return;
    }
    if (rplay.restart_needed) {
        rplay_restart_service();
        rplay.restart_needed = 0;
    }
    rplay.devices_before = rplay_device_count();

    uint32_t pin = 0;
    if (rplay_make_pin(&pin) != 0) return;

    if (account[0]) snprintf(rplay.account, sizeof(rplay.account), "%s", account);
    else            rplay_base64(who.account, sizeof(who.account), rplay.account);
    snprintf(rplay.pin, sizeof(rplay.pin), "%08u", (unsigned)(pin % 100000000u));
    rplay.until_ms = rplay_clock_ms() + RPLAY_PIN_MS;
    rplay_set_phase(RPLAY_WAITING, NULL);
    snprintf(notice, notice_size, "Remote Play PIN: %s", rplay.pin);
}

// Asks whoever made the PIN first, then the other one.
static int rplay_check(uint32_t *state, uint32_t *error) {
    for (int turn = 0; turn < 2; turn++) {
        if ((turn == 0) == (rplay.from_shellui != 0)) {
            uint32_t both[2] = { 0, 0 };
            if (rplay_in_shellui(RPLAY_UI_CHECK, both) == 0) {
                *state = both[0];
                *error = both[1];
                return 0;
            }
        } else if (rplay_api.check && rplay_api.check(state, error) == 0) {
            return 0;
        }
    }
    return -1;
}

static void rplay_poll(char *notice, size_t notice_size) {
    if (rplay.phase != RPLAY_WAITING) return;
    if (rplay_clock_ms() >= rplay.until_ms) {
        rplay_set_phase(RPLAY_EXPIRED, "no device used the PIN in time");
        rplay_drop_pin();
        return;
    }
    uint32_t state = 0, error = 0;
    int rc = rplay_check(&state, &error);

    if (rc == 0 && (state == RPLAY_REG_REFUSED || state == RPLAY_REG_DROPPED)) {
        const char *why =
            error == RPLAY_E_WRONG_PIN ? "the device sent a different PIN" :
            error == RPLAY_E_ACCOUNT   ? "the console does not accept this account id" :
            state == RPLAY_REG_DROPPED ? "the console gave up on the device" :
                                         "the console said no to the device";
        char text[160];
        snprintf(text, sizeof(text), "not paired: %s [%u / 0x%08X]",
                 why, (unsigned)state, (unsigned)error);
        rplay_set_phase(RPLAY_FAILED, text);
        rplay_drop_pin();
        rplay.restart_needed = 1;
        return;
    }
    // a new entry in the tables counts too, in case the check never says so
    if ((rc == 0 && state == RPLAY_REG_DONE) || rplay_device_count() > rplay.devices_before) {
        rplay_set_phase(RPLAY_PAIRED, NULL);
        snprintf(notice, notice_size, "Remote Play: device paired");
    }
}

// ---------------- commands --------------------------------------------------
static void rplay_switch(const char *verb) {
    int on = !strncmp(verb, "enable", 6);
    uint32_t key = RPLAY_SWITCH_KEY;
    if (!rplay_reg.set_int) {
        rplay_set_phase(RPLAY_FAILED, "the registry is not available on this firmware");
        return;
    }
    if (strstr(verb, "user")) {
        rplay_user_t who;
        if (!rplay_per_user()) {
            rplay_set_phase(RPLAY_FAILED, "the per-user permission needs firmware 10.00 or later");
            return;
        }
        if (!rplay_pick_user(&who)) {
            rplay_set_phase(RPLAY_FAILED, "no signed-in user with a PSN account");
            return;
        }
        key = RPLAY_USER_ALLOWED(who.record);
    }
    int rc = rplay_reg.set_int(key, on);
    if (rc != 0) {
        char why[96];
        snprintf(why, sizeof(why), "the registry refused the change: 0x%08X", (unsigned)rc);
        rplay_set_phase(RPLAY_FAILED, why);
    }
}

typedef struct {
    char verb[24];
    char value[64];
    char reply[4096];
    char notice[96];
    int  started;
} rplay_job_t;

static rplay_job_t rplay_job;
// Who still uses rplay_job: the session that asked and the thread doing the
// work. A thread stuck inside a Sony call keeps it, so nothing overwrites it.
static int rplay_holders;

static int rplay_run(rplay_job_t *job) {
    __atomic_store_n(&job->started, 1, __ATOMIC_SEQ_CST);
    rplay_load();
    const char *v = job->verb;

    if (!strcmp(v, "unpair")) {
        int opened = rplay_session();
        int cleared = opened == 0 && rplay_api.forget_all ? rplay_api.forget_all() : -1;
        snprintf(job->reply, sizeof(job->reply),
                 "{\"unpair\":%s,\"init_rc\":%d,\"clear_rc\":%d}",
                 cleared == 0 ? "true" : "false", opened, cleared);
        rplay_set_phase(RPLAY_IDLE, NULL);
    } else {
        if (!strcmp(v, "pin")) {
            rplay.problem[0] = 0;
            rplay_start_pairing(job->value, job->notice, sizeof(job->notice));
        } else if (!strcmp(v, "poll")) {
            rplay_poll(job->notice, sizeof(job->notice));
        } else if (!strcmp(v, "cancel")) {
            int waiting = rplay.phase == RPLAY_WAITING;
            rplay_set_phase(RPLAY_IDLE, NULL);
            if (waiting) rplay_drop_pin();
        } else if (!strcmp(v, "restart")) {
            rplay_restart_service();
        } else if (strcmp(v, "status") != 0) {
            rplay_switch(v);
        }
        rplay_report(job->reply, sizeof(job->reply));
    }
    __atomic_sub_fetch(&rplay_holders, 1, __ATOMIC_SEQ_CST);
    return 0;
}

void handle_remoteplay(client_session_t *session, const char *arg) {
    static const struct { const char *verb; int pairing; } known[] = {
        { "status", 0 }, { "enable", 0 }, { "disable", 0 }, { "enableuser", 0 },
        { "disableuser", 0 }, { "restart", 0 }, { "pin", 1 }, { "poll", 1 },
        { "cancel", 1 }, { "unpair", 1 },
    };
    char verb[24] = "", value[64] = "";
    sscanf(arg ? arg : "", "%23[^|]|%63s", verb, value);
    if (!verb[0]) snprintf(verb, sizeof(verb), "status");

    int which = -1;
    for (int i = 0; i < (int)(sizeof(known) / sizeof(known[0])); i++)
        if (!strcmp(verb, known[i].verb)) which = i;
    if (which < 0) {
        send_error(session->sock,
            "usage: status|enable|disable|enableuser|disableuser|restart|pin|poll|cancel|unpair");
        return;
    }
    int nobody = 0;
    if (!__atomic_compare_exchange_n(&rplay_holders, &nobody, 2, 0,
                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "a Remote Play call is still running — try again in a few seconds");
        return;
    }
    memset(&rplay_job, 0, sizeof(rplay_job));
    snprintf(rplay_job.verb, sizeof(rplay_job.verb), "%s", verb);
    snprintf(rplay_job.value, sizeof(rplay_job.value), "%s", value);

    // starting a session and making a PIN can take several seconds
    int rc = wdg_fn_call((void *)rplay_run, &rplay_job, NULL, NULL, NULL,
                         known[which].pairing ? 35000 : 20000);
    if (rc != 0) {
        // give up the worker's share too if it never ran or crashed
        if (!__atomic_load_n(&rplay_job.started, __ATOMIC_SEQ_CST) || rc == WDG_RESULT_CRASHED)
            __atomic_sub_fetch(&rplay_holders, 1, __ATOMIC_SEQ_CST);
        send_error(session->sock, "Remote Play did not answer");
    } else {
        if (rplay_job.notice[0]) {
            char note[128];
            snprintf(note, sizeof(note), "PS5 Suite\n%s", rplay_job.notice);
            send_notification(note);
        }
        send_response(session->sock, RESP_DATA, rplay_job.reply, strlen(rplay_job.reply));
    }
    __atomic_sub_fetch(&rplay_holders, 1, __ATOMIC_SEQ_CST);
}
