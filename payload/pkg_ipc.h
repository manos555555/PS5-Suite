// Shared by the suite server (main.c) and the installer helper (pkg_helper.c):
// the structures Sony's package installer takes, and the few messages the two
// processes exchange over 127.0.0.1.
#ifndef PKG_IPC_H
#define PKG_IPC_H

#include <stdint.h>

// ---- what sceAppInstUtil reads and writes ------------------------------
// The SDK declares only the function names. The layouts are what the console
// expects; the names are ours.
#define SONY_LANGUAGES      30
#define SONY_IDS            64
#define SONY_SCENARIO_SIZE  3
#define PKG_CONTENTID_SIZE  0x30
#define SONY_LANGUAGE_SIZE  8

typedef char sony_scenario_t[SONY_SCENARIO_SIZE];
typedef char sony_language_t[SONY_LANGUAGE_SIZE];
typedef char sony_content_id_t[PKG_CONTENTID_SIZE];

// filled in by the install call
typedef struct {
    sony_content_id_t content_id;
    int               content_type;
    int               content_platform;
} sony_result_t;

// what to install
// NOTE: the daemon reads 8 bytes PAST icon (offset 0x30). If nonzero it takes
// the patch path and refuses plain installs (measured on 13.60). Keep the tail
// in the struct and zero it — relying on adjacent .bss is luck.
typedef struct {
    const char *source;            // package path or URL
    const char *extra_source;      // usually empty
    const char *scenario;
    const char *content_id;
    const char *title;             // shown while installing
    const char *icon;
    uint64_t    patch_flag;        // must be 0 for a plain install
    uint64_t    reserved[7];       // keep zero — later firmware reads further
} sony_source_t;

typedef struct {
    sony_language_t   languages[SONY_LANGUAGES];
    sony_scenario_t   scenarios[SONY_IDS];
    sony_content_id_t content_ids[SONY_IDS];
    long              spare[810];
} sony_playgo_t;

// sceAppInstUtilGetInstallStatus
typedef struct {
    int32_t code;
    int32_t version;
    char    text[512];
    char    kind[9];
} sony_fault_t;

typedef struct {
    char         phase[16];
    char         origin[8];
    uint32_t     seconds_left;
    uint64_t     done_bytes;
    uint64_t     first_chunk_bytes;
    uint64_t     all_bytes;
    uint32_t     promote_percent;
    sony_fault_t fault;
    int32_t      copy_percent;
    uint8_t      copy_only;
} sony_progress_t;

// ---- messages ----------------------------------------------------------
#define PKG_HELPER_NAME     "suitepkg.elf"
#define PKG_IPC_PORT        9151            // 127.0.0.1 only
#define PKG_IPC_MAGIC       0x504B4731u     // "PKG1"
#define PKG_IPC_VERSION     1               // bump when the helper changes

enum {
    PKG_OP_HELLO = 1,   // rc = PKG_IPC_VERSION
    PKG_OP_INIT,        // sceAppInstUtilInitialize
    PKG_OP_PROBE,       // uri = local path -> content_id, is_app
    PKG_OP_INSTALL,     // uri, name -> content_id
    PKG_OP_STATUS,      // content_id -> status
    PKG_OP_QUIT
};

typedef struct {
    uint32_t magic;
    uint32_t op;
    char     uri[2048];
    char     name[256];
    char     content_id[PKG_CONTENTID_SIZE];
} pkg_ipc_request_t;

typedef struct {
    uint32_t magic;
    int32_t  rc;
    int32_t  is_app;
    char     content_id[PKG_CONTENTID_SIZE];
    sony_progress_t status;
} pkg_ipc_reply_t;

#endif
