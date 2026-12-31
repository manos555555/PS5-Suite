/*
 * Trophies of a running PS4 game.
 *
 * PS4 trophy state lives in an encrypted image (trophy.img), so nothing is
 * read from disk: the game's own libSceNpTrophy is called inside the game
 * process. The game therefore has to be running.
 *
 * Included from main.c, after the rpc_ and krpc_ helpers.
 *
 * Request: "list" or "unlock:<id>"
 * "list" answers one header line and one line per trophy, tab separated:
 *   PS4 <title id> <game title> <trophies> <unlocked>
 *   <id> <grade> <unlocked 0|1> <hidden 0|1> <unix time> <name> <description>
 * grade: 1 platinum, 2 gold, 3 silver, 4 bronze
 */

/* sizes of the libSceNpTrophy structures; each starts with its own size */
#define P4_GAME_DETAILS   0x4A0
#define P4_GAME_DATA      0x20
#define P4_TROPHY_DETAILS 0x498
#define P4_TROPHY_DATA    0x18

/* offsets inside the remote scratch buffer */
#define P4_AT_CTX    0x00
#define P4_AT_HND    0x08
#define P4_AT_PLAT   0x10
#define P4_AT_GDET   0x20
#define P4_AT_GDAT   0x500
#define P4_AT_TDET   0x600
#define P4_AT_TDAT   0xB00

#define P4_EPOCH_SECONDS 62135596800ULL   /* 0001-01-01 → 1970-01-01 */

static pthread_mutex_t g_trp_ps4_mtx = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    rpc_sess_t s;
    pid_t pid;
    int attached;
    intptr_t create_ctx, create_hnd, reg_ctx, game_info, trophy_info, unlock,
             destroy_hnd, destroy_ctx;
    int ctx, hnd;
    int own_ctx;            /* we created the context, so we destroy it */
} p4_t;

static int p4_put_size(p4_t *p, int at, uint64_t size) {
    static const uint8_t zero[P4_GAME_DETAILS];
    size_t n = (size_t)size <= sizeof(zero) ? (size_t)size : sizeof(zero);
    if (rpc_write(p->pid, p->s.scratch + at, zero, n) != 0) return -1;
    return rpc_write(p->pid, p->s.scratch + at, &size, sizeof(size));
}

/* 0 when the context answers with the game's trophy set */
static int p4_game_info(p4_t *p, int ctx) {
    if (p4_put_size(p, P4_AT_GDET, P4_GAME_DETAILS) != 0 ||
        p4_put_size(p, P4_AT_GDAT, P4_GAME_DATA) != 0) return -1;
    long rc = rpc_call(&p->s, p->game_info, ctx, p->hnd,
                       p->s.scratch + P4_AT_GDET, p->s.scratch + P4_AT_GDAT, 0, 0);
    return p->s.dead ? -1 : (int32_t)rc;
}

static void p4_close(p4_t *p) {
    if (!p->attached) return;
    if (p->hnd > 0 && !p->s.dead)
        rpc_call(&p->s, p->destroy_hnd, p->hnd, 0, 0, 0, 0, 0);
    if (p->own_ctx && p->ctx > 0 && !p->s.dead)
        rpc_call(&p->s, p->destroy_ctx, p->ctx, 0, 0, 0, 0, 0);
    rpc_detach(&p->s);
    p->attached = 0;
}

/*
 * The game's own registered context, looked for just below `newest`, an id
 * made a moment ago: an id is a small group number above a counter that only
 * grows. 1 with p->ctx set when one answers.
 */
static int p4_find_ctx(p4_t *p, int newest) {
    int low = (newest & 0xFFFF) > 0x1000 ? newest - 0x1000 : (newest & ~0xFFFF) + 1;
    for (int c = newest - 1; c >= low && !p->s.dead; c--)
        if (p4_game_info(p, c) == 0) { p->ctx = c; return 1; }
    return 0;
}

/* Attaches to the game and gets a registered trophy context and a handle. */
static int p4_open(p4_t *p, char *err, size_t esz) {
    memset(p, 0, sizeof(*p));
    uint32_t tr2 = 0, lib = 0;
    char diag[128];
    p->pid = trp_find_trophy_proc(&tr2, diag, sizeof(diag));
    if (p->pid <= 0 || krpc_dynlib_handle(p->pid, "libSceNpTrophy.sprx", &lib) != 0 || !lib) {
        snprintf(err, esz, "no PS4 game with trophies is running — start it first");
        return -1;
    }
    uint32_t h2 = 0;
    if (krpc_dynlib_handle(p->pid, "libSceNpTrophy2.sprx", &h2) == 0 && h2) {
        snprintf(err, esz, "the running game is a PS5 title");
        return -1;
    }
    /* only ever a PS4 title: the process search can also turn up system
     * processes that have the library, and those are never attached to */
    char tid[16] = "", tdiag[128];
    running_game_tid(p->pid, tid, tdiag, sizeof(tdiag));
    if (strncmp(tid, "CUSA", 4)) {
        snprintf(err, esz, "no PS4 game with trophies is running — start it first");
        return -1;
    }
#define P4_SYM(field, name) p->field = krpc_resolve_by_name(p->pid, lib, name)
    P4_SYM(create_ctx,  "sceNpTrophyCreateContext");
    P4_SYM(create_hnd,  "sceNpTrophyCreateHandle");
    P4_SYM(reg_ctx,     "sceNpTrophyRegisterContext");
    P4_SYM(game_info,   "sceNpTrophyGetGameInfo");
    P4_SYM(trophy_info, "sceNpTrophyGetTrophyInfo");
    P4_SYM(unlock,      "sceNpTrophyUnlockTrophy");
    P4_SYM(destroy_hnd, "sceNpTrophyDestroyHandle");
    P4_SYM(destroy_ctx, "sceNpTrophyDestroyContext");
#undef P4_SYM
    if (p->create_ctx <= 0 || p->create_hnd <= 0 || p->reg_ctx <= 0 ||
        p->game_info <= 0 || p->trophy_info <= 0 || p->unlock <= 0 ||
        p->destroy_hnd <= 0 || p->destroy_ctx <= 0) {
        snprintf(err, esz, "trophy functions not found in the game");
        return -1;
    }

    /* the signed-in user is asked from inside the game: the payload has no
     * user service session of its own */
    uint32_t ush = 0;
    intptr_t get_fg = 0, get_first = 0;
    if (krpc_dynlib_handle(p->pid, "libSceUserService.sprx", &ush) == 0 && ush) {
        get_fg    = krpc_resolve_by_name(p->pid, ush, "sceUserServiceGetForegroundUser");
        get_first = krpc_resolve_by_name(p->pid, ush, "sceUserServiceGetInitialUser");
    }

    int arc = rpc_attach(&p->s, p->pid, p->create_ctx);
    if (arc != 0) {
        snprintf(err, esz, "cannot attach to the game (%d)", arc);
        return -1;
    }
    p->attached = 1;
    /* a trophy call can take seconds when the game is busy, and abandoning
     * one half way can leave a lock held inside the game */
    p->s.timeout_ms = 15000;

    int v = 0;
    if (rpc_write(p->pid, p->s.scratch + P4_AT_HND, &v, 4) != 0) {
        snprintf(err, esz, "cannot write to the game's memory");
        return -1;
    }
    int user = 0;
    intptr_t asks[2] = { get_fg, get_first };
    for (int i = 0; i < 2 && user <= 0 && !p->s.dead; i++) {
        if (asks[i] <= 0) continue;
        rpc_write(p->pid, p->s.scratch + P4_AT_CTX, &v, 4);
        if ((int32_t)rpc_call(&p->s, asks[i], p->s.scratch + P4_AT_CTX, 0, 0, 0, 0, 0) == 0)
            rpc_read(p->pid, p->s.scratch + P4_AT_CTX, &user, 4);
    }
    if (p->s.dead || user <= 0) {
        snprintf(err, esz, "cannot tell which user is playing");
        return -1;
    }
    long rc = rpc_call(&p->s, p->create_hnd, p->s.scratch + P4_AT_HND, 0, 0, 0, 0, 0);
    rpc_read(p->pid, p->s.scratch + P4_AT_HND, &p->hnd, 4);
    if (p->s.dead || (int32_t)rc != 0 || p->hnd <= 0) {
        snprintf(err, esz, "cannot create a trophy handle (0x%08x)", (unsigned)rc);
        p->hnd = 0;
        return -1;
    }

    /*
     * The game's own context comes first: a collection has one list per
     * service label, and a context of ours on label 0 would always be the
     * first game's. Making a context also tells where the ids have got to.
     * A label the game already holds is refused, so the next one is tried.
     */
    long crc = -1;
    for (int label = 0; label < 4 && !p->s.dead; label++) {
        int made = 0;
        rpc_write(p->pid, p->s.scratch + P4_AT_CTX, &v, 4);
        long r = rpc_call(&p->s, p->create_ctx, p->s.scratch + P4_AT_CTX, user, label, 0, 0, 0);
        if (label == 0) crc = r;
        if (p->s.dead || (int32_t)r != 0) continue;
        rpc_read(p->pid, p->s.scratch + P4_AT_CTX, &made, 4);
        if (made <= 0) continue;
        int found = p4_find_ctx(p, made);
        if (!found && label == 0) {
            /* the game keeps none: ours serves */
            p->ctx = made;
            p->own_ctx = 1;
            rc = rpc_call(&p->s, p->reg_ctx, p->ctx, p->hnd, 0, 0, 0, 0);
            if (!p->s.dead && p4_game_info(p, p->ctx) == 0) return 0;
            snprintf(err, esz, "cannot register a trophy context (0x%08x)", (unsigned)rc);
            return -1;
        }
        if (!p->s.dead) rpc_call(&p->s, p->destroy_ctx, made, 0, 0, 0, 0, 0);
        if (found) return 0;
        break;
    }

    /* no label could be used: try the low ids of every group */
    char seen[120] = "";
    for (int hi = 0; hi < 16 && !p->s.dead; hi++)
        for (int lo = 1; lo < 256 && !p->s.dead; lo++) {
            int c = (hi << 16) | lo;
            int grc = p4_game_info(p, c);
            if (grc == 0) { p->ctx = c; return 0; }
            if ((uint32_t)grc != 0x80551609u && strlen(seen) < sizeof(seen) - 24)
                snprintf(seen + strlen(seen), sizeof(seen) - strlen(seen),
                         " %x:%08x", c, (unsigned)grc);
        }
    snprintf(err, esz, "cannot get a trophy context (0x%08x, handle 0x%x,%s) — play until "
             "the game has loaded its trophies, then try again",
             (unsigned)crc, p->hnd, seen);
    return -1;
}

typedef struct {
    int32_t grade, hidden, unlocked;
    uint64_t unix_s;
    char name[129], desc[1025];
} p4_trophy_t;

static void p4_one_line(char *text) {
    for (; *text; text++)
        if (*text == '\t' || *text == '\n' || *text == '\r') *text = ' ';
}

static int p4_trophy(p4_t *p, int id, p4_trophy_t *t) {
    uint8_t det[P4_TROPHY_DETAILS], dat[P4_TROPHY_DATA];
    if (p4_put_size(p, P4_AT_TDET, P4_TROPHY_DETAILS) != 0 ||
        p4_put_size(p, P4_AT_TDAT, P4_TROPHY_DATA) != 0) return -1;
    long rc = rpc_call(&p->s, p->trophy_info, p->ctx, p->hnd, id,
                       p->s.scratch + P4_AT_TDET, p->s.scratch + P4_AT_TDAT, 0);
    if (p->s.dead || (int32_t)rc != 0) return -1;
    if (rpc_read(p->pid, p->s.scratch + P4_AT_TDET, det, sizeof(det)) != 0 ||
        rpc_read(p->pid, p->s.scratch + P4_AT_TDAT, dat, sizeof(dat)) != 0) return -1;
    memset(t, 0, sizeof(*t));
    memcpy(&t->grade, det + 12, 4);
    t->hidden = det[20] != 0;
    memcpy(t->name, det + 24, 128);
    memcpy(t->desc, det + 24 + 128, 1024);
    t->unlocked = dat[12] != 0;
    uint64_t tick = 0;
    memcpy(&tick, dat + 16, 8);
    if (t->unlocked && tick / 1000000ULL > P4_EPOCH_SECONDS)
        t->unix_s = tick / 1000000ULL - P4_EPOCH_SECONDS;
    p4_one_line(t->name);
    p4_one_line(t->desc);
    return 0;
}

static void handle_trophy_ps4(client_session_t *session, const char *arg) {
    int unlock_id = -1;
    if (!strncmp(arg, "unlock:", 7) && arg[7] >= '0' && arg[7] <= '9') {
        unlock_id = atoi(arg + 7);
        if (unlock_id > 127) { send_error(session->sock, "bad trophy id"); return; }
    } else if (strcmp(arg, "list")) {
        send_error(session->sock, "usage: list | unlock:<id>");
        return;
    }

    pthread_mutex_lock(&g_trp_ps4_mtx);
    pid_t me = getpid();
    uint64_t authid = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);

    enum { OUT_MAX = 256 * 1024 };
    char err[256] = "", msg[256] = "";
    char *out = NULL;
    int n = 0;
    p4_t p;

    if (p4_open(&p, err, sizeof(err)) == 0) {
        uint8_t det[P4_GAME_DETAILS], dat[P4_GAME_DATA];
        uint32_t total = 0, unlocked = 0;
        rpc_read(p.pid, p.s.scratch + P4_AT_GDET, det, sizeof(det));
        rpc_read(p.pid, p.s.scratch + P4_AT_GDAT, dat, sizeof(dat));
        memcpy(&total, det + 12, 4);
        memcpy(&unlocked, dat + 8, 4);
        if (total > 128) total = 128;

        p4_trophy_t t;
        if (unlock_id < 0) {
            char title[129] = "", tid[16] = "", diag[128];
            memcpy(title, det + 32, 128);
            p4_one_line(title);
            running_game_tid(p.pid, tid, diag, sizeof(diag));
            out = malloc(OUT_MAX);
            if (out) {
                n = snprintf(out, OUT_MAX, "PS4\t%s\t%s\t%u\t%u\n", tid, title, total, unlocked);
                for (uint32_t i = 0; i < total && !p.s.dead && n < OUT_MAX - 1400; i++)
                    if (p4_trophy(&p, (int)i, &t) == 0)
                        n += snprintf(out + n, OUT_MAX - n, "%u\t%d\t%d\t%d\t%llu\t%s\t%s\n",
                                      i, t.grade, t.unlocked, t.hidden,
                                      (unsigned long long)t.unix_s, t.name, t.desc);
                if (p.s.dead) snprintf(err, sizeof(err), "the game stopped answering");
            } else snprintf(err, sizeof(err), "out of memory");
        } else if ((uint32_t)unlock_id >= total) {
            snprintf(err, sizeof(err), "trophy %d does not exist", unlock_id);
        } else if (p4_trophy(&p, unlock_id, &t) != 0) {
            snprintf(err, sizeof(err), "cannot read trophy %d", unlock_id);
        } else if (t.unlocked) {
            snprintf(msg, sizeof(msg), "\"%s\" is already unlocked", t.name);
        } else if (t.grade == 1) {
            snprintf(err, sizeof(err), "the platinum unlocks by itself when the others are done");
        } else {
            int v = -1;
            rpc_write(p.pid, p.s.scratch + P4_AT_PLAT, &v, 4);
            long rc = rpc_call(&p.s, p.unlock, p.ctx, p.hnd, unlock_id,
                               p.s.scratch + P4_AT_PLAT, 0, 0);
            if (p.s.dead)
                snprintf(err, sizeof(err), "the game stopped answering — check the trophy list");
            else if ((int32_t)rc != 0)
                snprintf(err, sizeof(err), "unlock refused (0x%08x)", (unsigned)rc);
            else
                snprintf(msg, sizeof(msg), "\"%s\" unlocked", t.name);
        }
    }

    p4_close(&p);
    kernel_set_ucred_authid(me, authid);
    pthread_mutex_unlock(&g_trp_ps4_mtx);

    if (err[0]) send_error(session->sock, err);
    else if (msg[0]) send_response(session->sock, RESP_DATA, msg, (uint32_t)strlen(msg));
    else send_response(session->sock, RESP_DATA, out, (uint32_t)n);
    free(out);
}
