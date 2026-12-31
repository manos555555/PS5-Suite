/* PS5 Suite Server - Custom High-Speed Protocol
 * By Manos
 * Port: 9113
 * Protocol: Custom binary for maximum speed
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/reboot.h>
#include <errno.h>
#include <stdint.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/ptrace.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/mount.h>
#include <fcntl.h>
#include <dirent.h>
#include <pthread.h>
#include <time.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <sys/wait.h>
#include <signal.h>
#include <ucontext.h>
#include <setjmp.h>
#include <poll.h>
#include <stdbool.h>
#include <ctype.h>
#include <stdarg.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <strings.h>
#include <sqlite3.h>
#include <dlfcn.h>

// Sony PS5 kernel functions for hardware monitoring
// IMPORTANT: keep this extern list restricted to symbols PROVEN to resolve at
// runtime in every loader context (etaHEN/elfldr). Extra imports that exist in
// the stub .so but NOT in the runtime libkernel variant kill the ELF at load.
extern int  sceKernelGetCpuTemperature(int *temperature);
extern int  sceKernelGetSocSensorTemperature(int sensor_id, int *temperature);
extern long sceKernelGetCpuFrequency(void);
// Fills a 0x70-byte block: 8 rails of {mW, mV, mA} as uint32, then aux words.
extern int sceKernelGetSocPowerConsumption(uint32_t *power_mw);
extern size_t sceKernelGetDirectMemorySize(void);

// ============================================================================
// OPTIONAL SYSTEM APIs — resolved at RUNTIME via dlopen
//
// Restrictive payload loaders (older etaHEN ELFLDRs, webkit/BD-J loaders)
// only provide the "web" module set: libkernel_web + libSceLibcInternal +
// libSceNet. ELFs that link libkernel_sys / Sce services get REJECTED by
// such loaders ("Failed to load payload") before main() ever runs.
//
// Fix: link ONLY against the default (web) set and dlopen the extra modules
// here. If a module is missing, the affected feature degrades gracefully
// (default values / error responses) instead of the ELF failing to load.
// ============================================================================
// NOTE: The old dlopen/dlsym approach was removed in v6.2.0.
// All Sony APIs now use kernel_dynlib resolution with NIDs for reliability.
// This is the same method used by dump_installer and other proven tools.
// ============================================================================

// ============================================================================
// KERNEL DYNLIB RESOLUTION (dump_installer method)
// Uses kernel_dynlib_handle + kernel_dynlib_resolve with NIDs instead of
// dlopen/dlsym which doesn't work reliably on PS5 for Sony libraries.
// ============================================================================
#include <ps5/kernel.h>
#include <ps5/nid.h>
#include <ps5/mdbg.h>
#include <dlfcn.h>

// ============================================================================
// NID constants for Sony APIs (resolved via kernel_dynlib for reliability)
// NIDs generated with: prospero-nid <function_name>
// ============================================================================

// AppInstUtil NIDs (from dump_installer)
#define NID_APPINSTUTIL_INITIALIZE       "j+-2s3LOD7U"
#define NID_APPINSTUTIL_INSTALLTITLEDIR  "Wudg3Xe3heE"
#define NID_APPINSTUTIL_INSTALLALL       "1t5-jJHSvTs"
#define NID_APPINSTUTIL_UNINSTALL        "p0clsz-J-Gw"

// SystemService NIDs (sceLncUtil + sceSystemService)
#define NID_LNCUTIL_INITIALIZE           "f-Q8Nd33FBc"
#define NID_LNCUTIL_LAUNCHAPP            "+nRJUD-7qCk"
#define NID_SYSTEMSERVICE_LAUNCHAPP      "l4FB3wNa-Ac"

// UserService NIDs
#define NID_USERSERVICE_INITIALIZE       "j3YMu1MVNNo"
#define NID_USERSERVICE_GETFOREGROUNDUSER "eNb53LQJmIM"

// KernelSys NIDs (hardware info)
#define NID_KERNEL_GETHWMODELNAME        "JC7I7J1bllQ"
#define NID_KERNEL_GETHWSERIALNUMBER     "PgGve9EvhPE"

// Extended System Info NIDs — resolved at RUNTIME from the loaded kernel
// module. They cannot be extern-linked: symbols present in the stub .so but
// absent from the runtime libkernel variant make the ELF fail to launch.
#define NID_KERNEL_GETCPUTEMPERATURE     "qiL4fFObAxM"   // verification anchor
#define NID_KERNEL_LOADSTARTMODULE       "wzvqT4UqKX8"
#define NID_KERNEL_GETCPUUSAGEALL        "ToISj0q68Qg"
#define NID_KERNEL_GETCPUUSAGE           "ssmH9nMYO4o"
#define NID_KERNEL_AVAILABLEDIRECTMEMORYSIZE "C0f7TJcbfac"
#define NID_KERNEL_AVAILABLEFLEXIBLEMEMORYSIZE "aNz11fnnzi4"
#define NID_KERNEL_GETSYSTEMSWVERSION    "Mv1zUObHvXI"
#define NID_KERNEL_GETPRODUCTCODE        "pyAyDVpDOhw"
#define NID_KERNEL_GETPRODUCTSTR         "tlLu+KqzgDY"
#define NID_KERNEL_ICCGETHWINFO          "C+i9gJY4A1I"
#define NID_KERNEL_ICCGETTHERMALALERT    "zEmi6zvei2k"
#define NID_KERNEL_ICCGETPOWEROPERATINGTIME "PA6ZwQM5tNQ"
#define NID_KERNEL_ICCGETPOWERNUMBEROFBOOTSHUTDOWN "tCQzG0iC8zw"
#define NID_KERNEL_HWGETBDDRIVEINFO      "3B8820wLyCk"
#define NID_KERNEL_ICCGETBDPOWERSTATE    "zLEuSU+hl-w"
#define NID_KERNEL_GETMODULELIST         "IuxnUuXk6Bg"
#define NID_KERNEL_GETMODULEINFO         "kUpgrXIrz7Q"

// Sony service symbols — resolved via kernel_dynlib (dump_installer method)
// This is more reliable than static linking because it works even when the
// loader doesn't resolve all NEEDED deps.
extern int sceAppInstUtilInitialize(void);
extern int sceAppInstUtilAppInstallAll(void *reserved);
extern int sceAppInstUtilAppUnInstall(const char *title_id);

// ============================================================================
// PKG Install structures and helper messages
// ============================================================================
#include "pkg_ipc.h"

// Extern for InstallByPackage (resolved via kernel_dynlib)
static int (*g_sceAppInstUtilInstallByPackage)(sony_source_t*, sony_result_t*, sony_playgo_t*) = NULL;
static int (*g_sceAppInstUtilGetInstallStatus)(const char*, void*) = NULL;
// Lets us ask Sony's parser whether a file is an installable pkg
// BEFORE InstallByPackage — distinguishes "bad pkg" from "bad URI/authid".
static int (*g_sceAppInstUtilGetContentIdFromPkg)(const char*, char*, bool*) = NULL;
static int g_pkginstutil_resolved = 0;
static pthread_mutex_t g_pkginstutil_lock = PTHREAD_MUTEX_INITIALIZER;

// Active PKG install tracking
static char g_active_pkg_content_id[PKG_CONTENTID_SIZE] = {0};
static int g_pkg_install_active = 0;

// ============================================================================
// AppInstUtil function pointers (resolved via kernel_dynlib for reliability)
static int (*g_sceAppInstUtilAppInstallTitleDir)(const char*, const char*, void*) = NULL;
static int g_appinstutil_resolved = 0;
static pthread_mutex_t g_appinstutil_lock = PTHREAD_MUTEX_INITIALIZER;

// SystemService externs (linked)
extern int sceLncUtilInitialize(void);
extern int sceLncUtilLaunchApp(const char *title_id, char *argv, void *param);
extern int sceSystemServiceLaunchApp(const char *title_id, const char **argv, void *opts);

// UserService externs (linked)
extern int sceUserServiceInitialize(void *priority);
extern int sceUserServiceGetForegroundUser(int *user_id);
extern int sceUserServiceGetLoginUserIdList(int userIdList[4]);
extern int sceUserServiceGetUserName(int user_id, char *userName, size_t size);
// libScePad — linked statically (-lScePad) so the kernel dynlinker loads the
// module at process start. dlopen'ing it later could hard-freeze the server.
extern int scePadInit(void);
extern int scePadOpen(int, int, int, void *);
extern int scePadGetHandle(int, int, int);
extern int scePadClose(int);
extern int scePadReadState(int, void *);
extern int scePadGetControllerInformation(int, void *);
extern int scePadSetLightBar(int, const void *);

// KernelSys function pointers
static int (*g_sceKernelGetHwModelName)(char*) = NULL;
static int (*g_sceKernelGetHwSerialNumber)(char*) = NULL;
static int g_kernelsys_resolved = 0;
static pthread_mutex_t g_kernelsys_lock = PTHREAD_MUTEX_INITIALIZER;

// Extended System Info function pointers (resolved at runtime from the kernel
// module loaded in our process — see find_kernel_module_handle).
static int (*g_sceKernelGetCpuUsageAll)(int*, int) = NULL;
static int (*g_sceKernelGetCpuUsage)(int, int*) = NULL;
// Real Orbis signatures (verified against ps5-hwinfo/shadPS4):
//   int  sceKernelGetCpuUsage(void *proc_stats_out, int32_t *count_inout)
//   int  sceKernelGetThreadName(uint32_t tid, char *out)
//   u64  sceKernelGetDirectMemorySize(void)
//   int  sceKernelAvailableDirectMemorySize(u64 start, u64 end, u64 align,
//                                           u64 *physOut, u64 *sizeOut)
static int (*g_sceKernelGetCpuUsageList)(void*, int32_t*) = NULL;
static int (*g_sceKernelGetThreadName)(uint32_t, char*) = NULL;
static uint64_t (*g_sceKernelGetDirectMemorySizeReal)(void) = NULL;
// int sceKernelGetPageTableStats(int vm, int type, int *total, int *free)
// int sceKernelConfiguredFlexibleMemorySize(u64 *out)  (or u64 fn(void))
static int (*g_sceKernelGetPageTableStats)(int, int, int*, int*) = NULL;
static uint64_t (*g_sceKernelConfiguredFlexibleMemorySize)(void) = NULL;
static size_t (*g_sceKernelAvailableDirectMemorySize)(void) = NULL;
static size_t (*g_sceKernelAvailableFlexibleMemorySize)(void) = NULL;
static int (*g_sceKernelGetSystemSwVersion)(char*, size_t) = NULL;
static int (*g_sceKernelGetProductCode)(char*, size_t) = NULL;
static int (*g_sceKernelGetProductStr)(char*, size_t) = NULL;
static int (*g_sceKernelIccGetHwInfo)(void*, size_t) = NULL;
static int (*g_sceKernelIccGetThermalAlert)(int*) = NULL;
static int (*g_sceKernelIccGetPowerOperatingTime)(uint64_t*) = NULL;
static int (*g_sceKernelIccGetPowerNumberOfBootShutdown)(uint32_t*, uint32_t*) = NULL;
static int (*g_sceKernelHwGetBdDriveInfo)(void*, size_t) = NULL;
static int (*g_sceKernelIccGetBDPowerState)(int*) = NULL;
static int (*g_sceKernelGetModuleList)(uint32_t*, size_t, size_t*) = NULL;
static int (*g_sceKernelGetModuleInfo)(uint32_t, void*, size_t) = NULL;
static int (*g_get_module_info_list)(int, void*, size_t*) = NULL;
static int (*g_sceKernelLoadStartModule)(const char*, size_t, const void*, uint32_t, void*, int*) = NULL;
static int g_extendedinfo_resolved = 0;
static pthread_mutex_t g_extendedinfo_lock = PTHREAD_MUTEX_INITIALIZER;

// ============================================================================
// Crash-surviving trace: every mount/dispatch stage is emitted as a raw UDP
// broadcast datagram (port 9871) AND appended to /data/ps5_suite_trace.log
// via write() — no malloc, no stdio, no locks. Async-signal-safe: even if the
// process wedges in kernel IPC or dies mid-malloc, the last emitted line
// pinpoints where it happened.
// ============================================================================
static int  g_dbg_sock = -1;
static int  g_dbg_fd   = -1;
static struct sockaddr_in g_dbg_bcast;

static void dbg_raw(const char *msg, int len) {
    if (g_dbg_sock >= 0)
        sendto(g_dbg_sock, msg, len, 0,
               (struct sockaddr *)&g_dbg_bcast, sizeof(g_dbg_bcast));
    if (g_dbg_fd >= 0) {
        ssize_t w = write(g_dbg_fd, msg, len); (void)w;
    }
}

static void dbg_log(const char *msg) { dbg_raw(msg, (int)strlen(msg)); }

// msg + unsigned value, manual formatting (no snprintf/malloc — handler-safe)
static void dbg_kv(const char *msg, unsigned long v) {
    char buf[96]; int i = 0;
    while (*msg && i < 80) buf[i++] = *msg++;
    if (v == 0) { buf[i++] = '0'; }
    char tmp[24]; int t = 0;
    while (v) { tmp[t++] = (char)('0' + (v % 10)); v /= 10; }
    while (t) buf[i++] = tmp[--t];
    buf[i++] = '\n';
    dbg_raw(buf, i);
}

// msg + hex value — pointer/fault-address formatting
static void dbg_kx(const char *msg, unsigned long v) {
    char buf[96]; int i = 0;
    while (*msg && i < 80) buf[i++] = *msg++;
    if (v == 0) { buf[i++] = '0'; }
    char tmp[20]; int t = 0;
    while (v) { int d = (int)(v & 0xF); tmp[t++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v >>= 4; }
    while (t) buf[i++] = tmp[--t];
    buf[i++] = '\n';
    dbg_raw(buf, i);
}

static void dbg_init(void) {
    g_dbg_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_dbg_sock >= 0) {
        int one = 1;
        setsockopt(g_dbg_sock, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        memset(&g_dbg_bcast, 0, sizeof(g_dbg_bcast));
        g_dbg_bcast.sin_family = AF_INET;
        g_dbg_bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        g_dbg_bcast.sin_port = htons(9871);
    }
    // the last run's trace is what explains a hang: keep one copy
    rename("/data/ps5_suite_trace.log", "/data/ps5_suite_trace.prev.log");
    g_dbg_fd = open("/data/ps5_suite_trace.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    dbg_log("== trace start ==\n");
}

// ============================================================================
// Kernel read/write serialization. The SDK moves kernel memory in three steps
// (aim socket A, aim socket B, use the pipe) through descriptors that the whole
// process shares, and takes no lock. Two threads doing it at once read or write
// at each other's address. Every kernel_* call ends up in these two functions,
// so the linker routes them here (see --wrap in the Makefile).
// The lock is a plain spinlock: the SDK start-up code calls these before libc
// is ready, so nothing from libc may be used.
// ============================================================================
extern int __crt_syscall(long sysno, ...);
extern int32_t __real_kernel_copyin(const void *udaddr, intptr_t kaddr, size_t len);
extern int32_t __real_kernel_copyout(intptr_t kaddr, void *udaddr, size_t len);
static volatile char g_kmem_busy;

static void kmem_lock(void) {
    while (__atomic_test_and_set(&g_kmem_busy, __ATOMIC_ACQUIRE))
        __crt_syscall(331 /* sched_yield */);
}

int32_t __wrap_kernel_copyin(const void *udaddr, intptr_t kaddr, size_t len) {
    kmem_lock();
    int32_t r = __real_kernel_copyin(udaddr, kaddr, len);
    __atomic_clear(&g_kmem_busy, __ATOMIC_RELEASE);
    return r;
}

int32_t __wrap_kernel_copyout(intptr_t kaddr, void *udaddr, size_t len) {
    kmem_lock();
    int32_t r = __real_kernel_copyout(kaddr, udaddr, len);
    __atomic_clear(&g_kmem_busy, __ATOMIC_RELEASE);
    return r;
}

// ============================================================================
// Kernel-RPC serialization: kernel_dynlib_* talks to the kernel over a shared
// RPC pipe pair. Two threads interleaving requests on it corrupt the stream
// and the payload wedges. EVERY dynlib call goes through these wrappers.
// ============================================================================
static pthread_mutex_t g_krpc_lock = PTHREAD_MUTEX_INITIALIZER;

static int krpc_dynlib_handle(pid_t pid, const char *basename, uint32_t *handle) {
    pthread_mutex_lock(&g_krpc_lock);
    int r = kernel_dynlib_handle(pid, basename, handle);
    pthread_mutex_unlock(&g_krpc_lock);
    return r;
}

static intptr_t krpc_dynlib_resolve(pid_t pid, uint32_t handle, const char *nid) {
    pthread_mutex_lock(&g_krpc_lock);
    intptr_t p = kernel_dynlib_resolve(pid, handle, nid);
    pthread_mutex_unlock(&g_krpc_lock);
    return p;
}

static intptr_t krpc_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym) {
    pthread_mutex_lock(&g_krpc_lock);
    intptr_t p = kernel_dynlib_dlsym(pid, handle, sym);
    pthread_mutex_unlock(&g_krpc_lock);
    return p;
}

// A dynlib resolve returns a PS5 kernel error code (0x8xxxxxxx, ~2GB) instead
// of NULL when the NID isn't exported. Storing that into a function pointer
// makes `if (fp)` pass, and calling it SIGSEGVs the WHOLE payload process —
// even inside a watchdog thread. Validate against the module's own mapbase:
// a real symbol must lie inside the resolved module's mapped image.
static void *krpc_resolve_sym(pid_t pid, uint32_t handle, const char *nid) {
    intptr_t p = krpc_dynlib_resolve(pid, handle, nid);
    if (p <= 0) return NULL;

    pthread_mutex_lock(&g_krpc_lock);
    intptr_t base = kernel_dynlib_mapbase_addr(pid, handle);
    pthread_mutex_unlock(&g_krpc_lock);
    if (base <= 0) {
        // No mapbase available — fall back to rejecting kernel-errno-shaped
        // values and anything outside plausible user VA space.
        if (p < 0x100000000 || p > 0x7FFFFFFFFFFF) return NULL;
        return (void *)p;
    }
    // Modules are < 32 MB; reject anything not inside [base, base+32MB).
    if (p < base || p >= base + 0x2000000) return NULL;
    return (void *)p;
}

// Same validation for a resolve/dlsym result we already hold: reject the
// kernel-errno-shaped values (0x8xxxxxxx, ~2GB) that pass naive range checks
// and SIGSEGV the whole payload when called. Returns the usable pointer or 0.
static intptr_t krpc_ptr_ok(pid_t pid, uint32_t handle, intptr_t p) {
    if (p <= 0) return 0;
    pthread_mutex_lock(&g_krpc_lock);
    intptr_t base = kernel_dynlib_mapbase_addr(pid, handle);
    pthread_mutex_unlock(&g_krpc_lock);
    if (base > 0)
        return (p >= base && p < base + 0x2000000) ? p : 0;
    return (p >= 0x100000000 && p <= 0x7FFFFFFFFFFF) ? p : 0;
}

// dlsym-by-name with the same kernel-errno protection as krpc_resolve_sym.
static void *krpc_dlsym_checked(pid_t pid, uint32_t handle, const char *sym) {
    return (void *)(uintptr_t)krpc_ptr_ok(pid, handle,
        krpc_dynlib_dlsym(pid, handle, sym));
}

// Resolve a symbol by NAME in a remote process, trying NID first (covers
// NID-only exports like libSceNpUniversalDataSystem) then falling back to
// dlsym-by-name (covers debug/string exports like SystemDebugUnlockTrophy).
static intptr_t krpc_resolve_by_name(pid_t pid, uint32_t handle, const char *sym) {
    char nid[12];
    nid_encode(sym, nid);
    void *p = krpc_resolve_sym(pid, handle, nid);
    if (p) return (intptr_t)p;
    return (intptr_t)krpc_dlsym_checked(pid, handle, sym);
}

// Find the handle of the kernel module loaded in THIS process.
// libkernel is typically handle 0x2001 (websrv pt_resolve uses 0x1/0x2001).
// Verification: resolve sceKernelGetCpuTemperature's NID and compare with the
// address our extern import already resolved to — a match proves the handle.
// Keeps the probe list TINY: every resolve is a kernel-RPC round-trip, so a
// big scan here freezes the payload for seconds.
static uint32_t find_kernel_module_handle(void) {
    pid_t pid = getpid();
    intptr_t anchor = (intptr_t)&sceKernelGetCpuTemperature;

    static const uint32_t known[] = { 0x2001, 0x1, 0x2, 0x0 };
    for (unsigned i = 0; i < sizeof(known)/sizeof(known[0]); i++) {
        if (krpc_dynlib_resolve(pid, known[i], NID_KERNEL_GETCPUTEMPERATURE) == anchor)
            return known[i];
    }

    static const char *names[] = {
        "libkernel_web.sprx", "libkernel_web", "libkernel.sprx",
        "libkernel", "libkernel_sys.sprx", "libkernel_sys", NULL
    };
    uint32_t first_ok = 0;
    for (int i = 0; names[i]; i++) {
        uint32_t h = 0;
        if (krpc_dynlib_handle(pid, names[i], &h) != 0 || h == 0)
            continue;
        if (!first_ok) first_ok = h;
        if (krpc_dynlib_resolve(pid, h, NID_KERNEL_GETCPUTEMPERATURE) == anchor)
            return h;
    }
    return first_ok;
}

static void resolve_extendedinfo_functions(void);
void send_progress_message(const char *msg);

// ----------------------------------------------------------------------------
// Watchdog crash containment for DIRECT function pointers.
// A resolved pointer with the wrong ABI can SEGV inside a worker thread — a
// fatal signal would kill the WHOLE process, so every risky worker arms a
// siglongjmp landing pad and the handler bounces faulting threads back
// (marked crashed) instead of dying.
// ----------------------------------------------------------------------------
static __thread sigjmp_buf t_wdg_jmp;
static __thread volatile int t_wdg_armed = 0;

// Where the fault happened: the instruction, and whatever on the stack points
// into our own code (offsets are taken against "here=").
static void wdg_log_where(void *uap) {
    static volatile int busy = 0;
    if (!uap || __atomic_exchange_n(&busy, 1, __ATOMIC_SEQ_CST)) return;
    ucontext_t *u = (ucontext_t *)uap;
    unsigned long here = (unsigned long)&wdg_log_where;
    dbg_kx("  here=0x", here);
    dbg_kx("  rip=0x", (unsigned long)u->uc_mcontext.mc_rip);
    dbg_kx("  libc=0x", (unsigned long)&malloc);
    const unsigned long *sp = (const unsigned long *)u->uc_mcontext.mc_rsp;
    if (sp && !((unsigned long)sp & 7))
        for (int i = 0, n = 0; i < 96 && n < 12; i++)
            if (sp[i] > here - 0x400000 && sp[i] < here + 0x400000) {
                dbg_kx("  ret=0x", sp[i]);
                n++;
            }
    __atomic_store_n(&busy, 0, __ATOMIC_SEQ_CST);
}

static void wdg_fault_handler(int sig, siginfo_t *info, void *uap) {
    dbg_kv("CRASH sig=", sig);   // async-safe: raw write/UDP only
    if (info) {
        dbg_kx("  addr=0x", (unsigned long)info->si_addr);
        dbg_kv("  code=", (unsigned long)info->si_code);
    }
    dbg_kx("  tid=0x", (unsigned long)pthread_self());
    wdg_log_where(uap);
    if (t_wdg_armed) {
        t_wdg_armed = 0;
        siglongjmp(t_wdg_jmp, sig);
    }
    // Not a watchdog worker — restore default behavior and re-raise.
    signal(sig, SIG_DFL);
    raise(sig);
}

static void wdg_install_handler(void) {
    static volatile int installed = 0;
    if (__atomic_exchange_n(&installed, 1, __ATOMIC_SEQ_CST)) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = wdg_fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS,  &sa, NULL);
    sigaction(SIGILL,  &sa, NULL);
}

#define WDG_RESULT_CRASHED (-3)


// Helper: find an ALREADY-loaded module handle. Never loads anything —
// sceKernelLoadStartModule wedges the whole process in kernel IPC, so modules
// we need are statically linked (loader resolves them before main).
static uint32_t get_module_handle(const char *basename, const char *filename) {
    (void)filename;
    uint32_t handle = 0;
    if (krpc_dynlib_handle(getpid(), basename, &handle) == 0 && handle != 0) {
        return handle;
    }
    return 0;
}

// Resolve the extended kernel info functions from the loaded kernel module.
// Must run BEFORE any Sce-module load attempt, because get_module_handle
// relies on g_sceKernelLoadStartModule resolved here.
static void resolve_extendedinfo_functions(void) {
    if (g_extendedinfo_resolved) return;
    pthread_mutex_lock(&g_extendedinfo_lock);
    if (g_extendedinfo_resolved) {
        pthread_mutex_unlock(&g_extendedinfo_lock);
        return;
    }

    uint32_t h = find_kernel_module_handle();
    if (h != 0) {
        g_sceKernelLoadStartModule = (int (*)(const char*, size_t, const void*, uint32_t, void*, int*))
            (uintptr_t)krpc_resolve_sym(getpid(), h, NID_KERNEL_LOADSTARTMODULE);
        // Helper macro isn't available yet; resolve each symbol below.
        // Try NID first, then dlsym by name (some modules export plain names),
        // across both the found kernel module and libkernel_sys.
#define XRES(field, type, nid, sym) \
        do { \
            field = (type)(uintptr_t)krpc_resolve_sym(getpid(), h, nid); \
            uint32_t hs = 0; \
            int have_sys = (krpc_dynlib_handle(getpid(), "libkernel_sys.sprx", &hs) == 0 && hs); \
            if (!field && have_sys) \
                field = (type)(uintptr_t)krpc_resolve_sym(getpid(), hs, nid); \
            if (!field) { \
                intptr_t p = krpc_dynlib_dlsym(getpid(), h, sym); \
                uint32_t hh = h; \
                if (p <= 0 && have_sys) { p = krpc_dynlib_dlsym(getpid(), hs, sym); hh = hs; } \
                if ((p = krpc_ptr_ok(getpid(), hh, p))) \
                    field = (type)(uintptr_t)p; \
            } \
        } while (0)
        XRES(g_sceKernelGetCpuUsageAll, int (*)(int*, int), NID_KERNEL_GETCPUUSAGEALL, "sceKernelGetCpuUsageAll");
        XRES(g_sceKernelGetCpuUsage, int (*)(int, int*), NID_KERNEL_GETCPUUSAGE, "sceKernelGetCpuUsage");
        // Compute NIDs at runtime via nid_encode() for symbols whose NID
        // isn't in our table (nid_encode is linked into every payload).
        {
            char nbuf[12];
            nid_encode("sceKernelGetThreadName", nbuf);
            XRES(g_sceKernelGetThreadName, int (*)(uint32_t, char*), nbuf, "sceKernelGetThreadName");
            nid_encode("sceKernelGetCpuUsage", nbuf);
            XRES(g_sceKernelGetCpuUsageList, int (*)(void*, int32_t*), nbuf, "sceKernelGetCpuUsage");
            nid_encode("sceKernelGetDirectMemorySize", nbuf);
            XRES(g_sceKernelGetDirectMemorySizeReal, uint64_t (*)(void), nbuf, "sceKernelGetDirectMemorySize");
            // Memory APIs: libkernel_web versions are stubs that return
            // 0/ENOMEM for our process type — prefer libkernel_sys.
            uint32_t hs2 = 0;
            if (krpc_dynlib_handle(getpid(), "libkernel_sys.sprx", &hs2) == 0 && hs2) {
                nid_encode("sceKernelGetDirectMemorySize", nbuf);
                void *p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelGetDirectMemorySizeReal = (uint64_t (*)(void))p;
                nid_encode("sceKernelAvailableDirectMemorySize", nbuf);
                p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelAvailableDirectMemorySize = (size_t (*)(void))p;
                nid_encode("sceKernelAvailableFlexibleMemorySize", nbuf);
                p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelAvailableFlexibleMemorySize = (size_t (*)(void))p;
                nid_encode("sceKernelGetModuleList", nbuf);
                p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelGetModuleList = (int (*)(uint32_t*, size_t, size_t*))p;
                nid_encode("sceKernelGetModuleInfo", nbuf);
                p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelGetModuleInfo = (int (*)(uint32_t, void*, size_t))p;
                nid_encode("sceKernelGetPageTableStats", nbuf);
                p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelGetPageTableStats = (int (*)(int, int, int*, int*))p;
                nid_encode("sceKernelConfiguredFlexibleMemorySize", nbuf);
                p = krpc_resolve_sym(getpid(), hs2, nbuf);
                if (p) g_sceKernelConfiguredFlexibleMemorySize = (uint64_t (*)(void))p;
                // get_page_table_stats / get_module_info_list are plain-name
                // exports (not NID)
                intptr_t gp = krpc_dynlib_dlsym(getpid(), hs2, "get_page_table_stats");
                if (gp > 0) {
                    intptr_t mb = kernel_dynlib_mapbase_addr(getpid(), hs2);
                    if (mb > 0 && gp >= mb && gp < mb + 0x2000000)
                        g_sceKernelGetPageTableStats = (int (*)(int,int,int*,int*))gp;
                }
                gp = krpc_dynlib_dlsym(getpid(), hs2, "get_module_info_list");
                if (gp > 0) {
                    intptr_t mb = kernel_dynlib_mapbase_addr(getpid(), hs2);
                    if (mb > 0 && gp >= mb && gp < mb + 0x2000000)
                        g_get_module_info_list = (int (*)(int, void*, size_t*))gp;
                }
            }
        }
        XRES(g_sceKernelAvailableDirectMemorySize, size_t (*)(void), NID_KERNEL_AVAILABLEDIRECTMEMORYSIZE, "sceKernelAvailableDirectMemorySize");
        XRES(g_sceKernelAvailableFlexibleMemorySize, size_t (*)(void), NID_KERNEL_AVAILABLEFLEXIBLEMEMORYSIZE, "sceKernelAvailableFlexibleMemorySize");
        XRES(g_sceKernelGetSystemSwVersion, int (*)(char*, size_t), NID_KERNEL_GETSYSTEMSWVERSION, "sceKernelGetSystemSwVersion");
        XRES(g_sceKernelGetProductCode, int (*)(char*, size_t), NID_KERNEL_GETPRODUCTCODE, "sceKernelGetProductCode");
        XRES(g_sceKernelGetProductStr, int (*)(char*, size_t), NID_KERNEL_GETPRODUCTSTR, "sceKernelGetProductStr");
        XRES(g_sceKernelIccGetHwInfo, int (*)(void*, size_t), NID_KERNEL_ICCGETHWINFO, "sceKernelIccGetHwInfo");
        XRES(g_sceKernelIccGetThermalAlert, int (*)(int*), NID_KERNEL_ICCGETTHERMALALERT, "sceKernelIccGetThermalAlert");
        XRES(g_sceKernelIccGetPowerOperatingTime, int (*)(uint64_t*), NID_KERNEL_ICCGETPOWEROPERATINGTIME, "sceKernelIccGetPowerOperatingTime");
        XRES(g_sceKernelIccGetPowerNumberOfBootShutdown, int (*)(uint32_t*, uint32_t*), NID_KERNEL_ICCGETPOWERNUMBEROFBOOTSHUTDOWN, "sceKernelIccGetPowerNumberOfBootShutdown");
        XRES(g_sceKernelHwGetBdDriveInfo, int (*)(void*, size_t), NID_KERNEL_HWGETBDDRIVEINFO, "sceKernelHwGetBdDriveInfo");
        XRES(g_sceKernelIccGetBDPowerState, int (*)(int*), NID_KERNEL_ICCGETBDPOWERSTATE, "sceKernelIccGetBDPowerState");
        XRES(g_sceKernelGetModuleList, int (*)(uint32_t*, size_t, size_t*), NID_KERNEL_GETMODULELIST, "sceKernelGetModuleList");
        XRES(g_sceKernelGetModuleInfo, int (*)(uint32_t, void*, size_t), NID_KERNEL_GETMODULEINFO, "sceKernelGetModuleInfo");
#undef XRES
    }

    g_extendedinfo_resolved = 1;
    pthread_mutex_unlock(&g_extendedinfo_lock);
}

// ============================================================================
// Service functions are statically linked — no runtime module loading at all.
// ============================================================================
#define WDG_TIMEOUT_MS 10000
static int wdg_fn_call(void *fn, void *a, void *b, void *c, void *d, int timeout_ms);
static int read_sfo_string(const char* path, const char* want_key, char* out, size_t size);
static int appdb_direct_register(const char *title_id, const char *game_path);
static int appdb_direct_unregister(const char *title_id);
static int scb_register_title(const char *title_id);
static int scb_appinst_init(void);
static pid_t proc_find_name(const char *comm);
static int extract_json_string(const char* json, const char* key, char* out, size_t out_size);
static int extract_json_int(const char* json, const char* key, unsigned long long* out);
static int extract_json_object(const char* json, const char* key, char* out, size_t out_size);
static int get_game_name_from_json(const char* json_path, char* name, size_t size);

// Protocol responses (defined early — the PKG-install/fan handlers below
// must frame their replies; a bare send() desyncs the client for 120s)
#define RESP_OK 0x01
#define RESP_ERROR 0x02
#define RESP_DATA 0x03
#define RESP_READY 0x04
#define RESP_PROGRESS 0x05
void send_response(int sock, uint8_t response, const void *data, uint32_t data_len);
static ssize_t send_all(int sock, const void *buf, size_t len);
static void progress_socket_set(int sock);
static void progress_socket_clear(int sock);

// Resolve KernelSys functions (hardware info)
static void resolve_kernelsys_functions(void) {
    if (g_kernelsys_resolved) return;
    pthread_mutex_lock(&g_kernelsys_lock);
    if (g_kernelsys_resolved) {
        pthread_mutex_unlock(&g_kernelsys_lock);
        return;
    }
    
    uint32_t handle = get_module_handle("libkernel_sys.sprx", "libkernel_sys.sprx");
    if (handle != 0) {
        g_sceKernelGetHwModelName = (int (*)(char*))
            (uintptr_t)krpc_resolve_sym(getpid(), handle, NID_KERNEL_GETHWMODELNAME);
        g_sceKernelGetHwSerialNumber = (int (*)(char*))
            (uintptr_t)krpc_resolve_sym(getpid(), handle, NID_KERNEL_GETHWSERIALNUMBER);
    }
    
    g_kernelsys_resolved = 1;
    pthread_mutex_unlock(&g_kernelsys_lock);
}

// ============================================================================
// AppInstUtil Resolution (dump_installer method by EchoStretch)
// Uses kernel_dynlib_handle + kernel_dynlib_resolve with NIDs instead of
// static linking, which is more reliable across different loaders.
// ============================================================================
static void resolve_appinstutil(void) {
    pthread_mutex_lock(&g_appinstutil_lock);
    if (g_appinstutil_resolved) {
        pthread_mutex_unlock(&g_appinstutil_lock);
        return;
    }
    
    uint32_t handle = 0;
    if (!krpc_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle)) {
        g_sceAppInstUtilAppInstallTitleDir =
            (int (*)(const char*, const char*, void*))
            krpc_resolve_sym(-1, handle, NID_APPINSTUTIL_INSTALLTITLEDIR);
    }
    
    g_appinstutil_resolved = 1;
    pthread_mutex_unlock(&g_appinstutil_lock);
}

// ============================================================================
// PKG Install Resolution (only used when the installer helper cannot start)
// Resolves sceAppInstUtilInstallByPackage and GetInstallStatus via kernel_dynlib
// ============================================================================
// NIDs for PKG install functions
#define NID_APPINSTUTIL_INSTALLBYPACKAGE "sceAppInstUtilInstallByPackage"
#define NID_APPINSTUTIL_GETINSTALLSTATUS "sceAppInstUtilGetInstallStatus"

static void resolve_pkginstutil(void) {
    pthread_mutex_lock(&g_pkginstutil_lock);
    if (g_pkginstutil_resolved) {
        pthread_mutex_unlock(&g_pkginstutil_lock);
        return;
    }
    
    // Try to resolve via dlsym first (simpler, works on most FW)
    void *handle = dlopen("/system/common/lib/libSceAppInstUtil.sprx", RTLD_LAZY);
    if (handle) {
        g_sceAppInstUtilInstallByPackage = 
            (int (*)(sony_source_t*, sony_result_t*, sony_playgo_t*))
            dlsym(handle, "sceAppInstUtilInstallByPackage");
        g_sceAppInstUtilGetInstallStatus =
            (int (*)(const char*, void*))
            dlsym(handle, "sceAppInstUtilGetInstallStatus");
        g_sceAppInstUtilGetContentIdFromPkg =
            (int (*)(const char*, char*, bool*))
            dlsym(handle, "sceAppInstUtilGetContentIdFromPkg");
    }
    
    g_pkginstutil_resolved = 1;
    pthread_mutex_unlock(&g_pkginstutil_lock);
}

// ============================================================================
// Localhost PKG responder
// FW>=11 consoles refuse packages not served by the console itself — the
// installer rejects local paths AND remote http URLs with 0x80B2116F.
// Serving the same bytes via http://127.0.0.1 makes the daemon accept them.
// This tiny responder supports HEAD + Range GETs (the daemon fetches the
// pkg header first, then the FIH footer, then ranged chunks).
// ============================================================================
#define PKG_HTTP_PORT 13801
static char g_pkg_serve_path[2048] = {0};      // file served at /local
static char g_pkg_serve_url[1024] = {0};       // remote URL proxied at /remote
static volatile int g_pkg_http_running = 0;
static volatile int g_pkg_http_port = 0;    // actual bound port (falls back if 13801 is taken)
static volatile int g_pkg_http_octet = 1;   // bound 127.0.0.<octet> (fixed port, alt loopback on zombie hold)
static pthread_mutex_t g_pkg_http_lock = PTHREAD_MUTEX_INITIALIZER;

// Relay one remote-URL range request: open socket, forward the Range, stream
// the body back. Connection: close so we stop at EOF (no chunked parsing).
static void pkg_http_log(const char *fmt, ...);

// ---- Persistent upstream connection ---------------------------------------
// The installer daemon fetches the PKG as hundreds of sequential ~18MB range
// requests. Opening a fresh TCP connection per request pays a handshake +
// slow-start penalty each time. Keep the upstream socket open across
// requests (the PC server now supports keep-alive) and reuse it.
static int  g_pkg_up_sock = -1;
static char g_pkg_up_key[64] = {0};   // "host:port" the socket is connected to

static int pkg_up_connect(const char *host, int port) {
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) return -1;
    int rs = socket(AF_INET, SOCK_STREAM, 0);
    if (rs < 0) return -1;
    int np = 1; setsockopt(rs, SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
    struct timeval ctv = {10, 0};
    setsockopt(rs, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));
    setsockopt(rs, SOL_SOCKET, SO_SNDTIMEO, &ctv, sizeof(ctv));
    int sz = 1024 * 1024;
    setsockopt(rs, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz));
    setsockopt(rs, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz));
#ifdef TCP_NODELAY
    setsockopt(rs, IPPROTO_TCP, TCP_NODELAY, &np, sizeof(np));
#endif
    if (connect(rs, (struct sockaddr *)&sa, sizeof(sa)) != 0) { close(rs); return -1; }
    return rs;
}

static int pkg_proxy_remote(int csock, uint64_t rstart, uint64_t rend, int has_end) {
    char host[256]; int port = 80; char rpath[768];
    const char *u = g_pkg_serve_url;
    if (strncmp(u, "http://", 7) != 0) return -1;
    const char *hp = u + 7;
    // Tolerate IPv4-mapped IPv6 hosts ("::ffff:1.2.3.4") — strip the prefix so
    // the port colon is the only ':' before the path.
    if (strncmp(hp, "::ffff:", 7) == 0) hp += 7;
    const char *slash = strchr(hp, '/');
    if (!slash) return -1;
    int hlen = (int)(slash - hp);
    if (hlen <= 0 || hlen >= (int)sizeof(host)) return -1;
    const char *colon = memchr(hp, ':', hlen);
    if (colon) {
        port = atoi(colon + 1);
        hlen = (int)(colon - hp);
    }
    memcpy(host, hp, hlen); host[hlen] = 0;
    snprintf(rpath, sizeof(rpath), "%s", slash);

    char key[64]; snprintf(key, sizeof(key), "%s:%d", host, port);
    char req[1024];
    int qlen = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: %s\r\nRange: bytes=%llu-%llu\r\nConnection: keep-alive\r\n\r\n",
        rpath, host, (unsigned long long)rstart,
        (unsigned long long)(has_end ? rend : 0xFFFFFFFFFFFFFFFFULL));

    // Try to reuse the persistent upstream socket; fall back to a fresh
    // connect on any failure (once).
    int rs = -1, reused = 0;
    if (g_pkg_up_sock >= 0) {
        if (strcmp(g_pkg_up_key, key) == 0) { rs = g_pkg_up_sock; reused = 1; }
        else { close(g_pkg_up_sock); g_pkg_up_sock = -1; }
    }

    char *buf = malloc(512 * 1024);
    if (!buf) return -1;

    int status = 0; uint64_t remaining = 0; int body_bytes = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (rs < 0) {
            rs = pkg_up_connect(host, port);
            if (rs < 0) {
                if (attempt == 0) continue;
                pkg_http_log("  PROXY connect FAILED to %s:%d\n", host, port);
                free(buf); return -1;
            }
            pkg_http_log("  PROXY connect %s %s:%d\n", attempt ? "retry" : "OK", host, port);
        }
        if (send(rs, req, qlen, 0) != qlen) { close(rs); rs = -1; continue; }

        // Read upstream response headers.
        char hdr[4096]; int hn = 0;
        while (hn < (int)sizeof(hdr) - 1) {
            ssize_t n = recv(rs, hdr + hn, sizeof(hdr) - 1 - hn, 0);
            if (n <= 0) break;
            hn += n; hdr[hn] = 0;
            if (strstr(hdr, "\r\n\r\n")) break;
        }
        char *body = strstr(hdr, "\r\n\r\n");
        if (!body) { close(rs); rs = -1; continue; }   // dead reused socket → retry once
        body += 4;
        sscanf(hdr, "HTTP/%*s %d", &status);
        body_bytes = hn - (int)(body - hdr);

        // Content-Length tells us exactly when this response ends — required
        // to keep the socket reusable.
        remaining = UINT64_MAX;
        char *cl = strcasestr(hdr, "Content-Length:");
        if (cl) remaining = strtoull(cl + 15, NULL, 10);

        // Forward a minimal 200/206 response (daemon only cares about bytes).
        char *cr = strcasestr(hdr, "Content-Range:");
        char oh[512]; int on = snprintf(oh, sizeof(oh),
            "HTTP/1.1 %d OK\r\nContent-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\n",
            status == 0 ? 206 : status);
        if (cl) { char v[64]; sscanf(cl + 15, " %63[^\r]", v); on += snprintf(oh + on, sizeof(oh) - on, "Content-Length: %s\r\n", v); }
        if (cr) { char v[96]; sscanf(cr + 14, " %95[^\r]", v); on += snprintf(oh + on, sizeof(oh) - on, "Content-Range: %s\r\n", v); }
        on += snprintf(oh + on, sizeof(oh) - on, "Connection: close\r\n\r\n");
        if (send_all(csock, oh, on) < 0) { close(rs); free(buf); g_pkg_up_sock = -1; return -1; }
        if (body_bytes > 0) {
            if (send_all(csock, body, body_bytes) < 0) { close(rs); free(buf); g_pkg_up_sock = -1; return -1; }
            if (remaining != UINT64_MAX) remaining = remaining > (uint64_t)body_bytes ? remaining - body_bytes : 0;
        }
        break;
    }
    if (rs < 0) { free(buf); return -1; }

    // Relay the body. Stop after Content-Length bytes so the socket stays
    // clean for reuse; if the peer closes early the socket is dead anyway.
    int ok = 1;
    while (remaining > 0) {
        size_t want = remaining > sizeof(buf[0]) * (512 * 1024) ? 512 * 1024 : (size_t)remaining;
        ssize_t n = recv(rs, buf, want, 0);
        if (n <= 0) { ok = 0; break; }
        if (send_all(csock, buf, n) < 0) { ok = 0; break; }
        if (remaining != UINT64_MAX) remaining -= (uint64_t)n;
        else if (n == 0) break;
    }
    free(buf);

    if (ok) {
        g_pkg_up_sock = rs;
        snprintf(g_pkg_up_key, sizeof(g_pkg_up_key), "%s", key);
        if (!reused) pkg_http_log("  PROXY upstream kept-alive\n");
    } else {
        close(rs); g_pkg_up_sock = -1;
        pkg_http_log("  PROXY upstream dropped mid-body\n");
    }
    return 0;
}

// Debug log for daemon requests — lets us see exactly which ranges the
// installer fetches and where the transfer stops.
static void pkg_http_log(const char *fmt, ...) {
    char buf[512];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    int fd = open("/data/pkg_http.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { write(fd, buf, strlen(buf)); close(fd); }
}

static void pkg_serve_one(int csock) {
    char req[2048]; int rn = 0;
    struct timeval tv = {15, 0};
    setsockopt(csock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (rn < (int)sizeof(req) - 1) {
        ssize_t n = recv(csock, req + rn, sizeof(req) - 1 - rn, 0);
        if (n <= 0) { close(csock); return; }
        rn += n; req[rn] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    char method[8] = {0}, upath[256] = {0};
    sscanf(req, "%7s %255s", method, upath);

    uint64_t rstart = 0, rend = 0; int has_range = 0, has_end = 0;
    char *rl = strcasestr(req, "Range:");
    if (rl) {
        const char *p = strstr(rl, "bytes=");
        if (p) {
            has_range = 1;
            p += 6;
            rstart = strtoull(p, (char **)&p, 10);
            if (*p == '-') {
                p++;
                if (*p >= '0' && *p <= '9') { rend = strtoull(p, NULL, 10); has_end = 1; }
            }
        }
    }

    int is_head = (strcmp(method, "HEAD") == 0);
    int is_remote = (strncmp(upath, "/remote", 7) == 0);

    pkg_http_log("%s %s range=%d %llu-%llu port=%d serve_url=%s\n", method, upath, has_range,
                 (unsigned long long)rstart, (unsigned long long)rend,
                 g_pkg_http_port, is_remote ? g_pkg_serve_url : "-");

    if (is_remote) {
        if (!g_pkg_serve_url[0]) { send_all(csock, "HTTP/1.1 404\r\n\r\n", 15); close(csock); return; }
        pkg_proxy_remote(csock, rstart, rend, has_range ? has_end : 0);
        close(csock); return;
    }

    // /local → serve g_pkg_serve_path
    int fd = open(g_pkg_serve_path, O_RDONLY);
    if (fd < 0) { send_all(csock, "HTTP/1.1 404\r\n\r\n", 15); close(csock); return; }
    struct stat st; fstat(fd, &st);
    uint64_t fsize = (uint64_t)st.st_size;
    uint64_t start = has_range ? rstart : 0;
    uint64_t end = has_range ? (has_end ? rend : fsize - 1) : fsize - 1;
    if (end >= fsize) end = fsize - 1;
    uint64_t len = end - start + 1;

    char oh[512];
    int on = snprintf(oh, sizeof(oh),
        "HTTP/1.1 %s\r\nContent-Type: application/octet-stream\r\n"
        "Accept-Ranges: bytes\r\nContent-Length: %llu\r\n",
        has_range ? "206 Partial Content" : "200 OK",
        (unsigned long long)len);
    if (has_range)
        on += snprintf(oh + on, sizeof(oh) - on, "Content-Range: bytes %llu-%llu/%llu\r\n",
                       (unsigned long long)start, (unsigned long long)end, (unsigned long long)fsize);
    on += snprintf(oh + on, sizeof(oh) - on, "Connection: close\r\n\r\n");
    send_all(csock, oh, on);

    if (!is_head) {
        static uint8_t sbuf[256 * 1024];
        uint64_t off = start, rem = len;
        while (rem > 0) {
            ssize_t r = pread(fd, sbuf, rem > sizeof(sbuf) ? sizeof(sbuf) : rem, off);
            if (r <= 0) break;
            if (send_all(csock, sbuf, r) < 0) {
                pkg_http_log("  SEND FAILED at %llu/%llu\n",
                             (unsigned long long)(off - start), (unsigned long long)len);
                break;
            }
            off += r; rem -= r;
        }
    }
    close(fd); close(csock);
}

static void *pkg_http_thread(void *arg) {
    (void)arg;
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1, np = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(ls, SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(PKG_HTTP_PORT);
    // Loopback only — never on LAN. The PORT is fixed (13801); if a frozen
    // sibling still holds 127.0.0.1 we slide to the next loopback address —
    // same port, different host octet, so the install URL stays consistent.
    int octet = 0;
    for (int i = 1; i <= 8; i++) {
        sa.sin_addr.s_addr = htonl(0x7F000000 | i);
        if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) == 0) { octet = i; break; }
    }
    if (!octet || listen(ls, 8) != 0) {
        close(ls); g_pkg_http_running = 0; return NULL;
    }
    g_pkg_http_octet = octet;
    g_pkg_http_port = PKG_HTTP_PORT;
    pkg_http_log("PKG responder bound 127.0.0.%d:%d pid=%d\n", octet, PKG_HTTP_PORT, (int)getpid());
    while (g_pkg_http_running) {
        int cs = accept(ls, NULL, NULL);
        if (cs < 0) { usleep(50000); continue; }
        setsockopt(cs, SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
        pkg_serve_one(cs);
    }
    close(ls);
    return NULL;
}

// Ensure the responder is up and pointing at the right source.
static int pkg_http_point_at(const char *local_path, const char *remote_url) {
    pthread_mutex_lock(&g_pkg_http_lock);
    snprintf(g_pkg_serve_path, sizeof(g_pkg_serve_path), "%s", local_path ? local_path : "");
    snprintf(g_pkg_serve_url, sizeof(g_pkg_serve_url), "%s", remote_url ? remote_url : "");
    if (!g_pkg_http_running) {
        g_pkg_http_running = 1;
        pthread_t t; pthread_attr_t a;
        pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &a, pkg_http_thread, NULL) != 0) g_pkg_http_running = 0;
        pthread_attr_destroy(&a);
    }
    pthread_mutex_unlock(&g_pkg_http_lock);
    usleep(150000); // give the listener a beat to bind
    return g_pkg_http_running ? 0 : -1;
}

// ============================================================================
// PKG Install state, shared by the session threads and the install worker.
// Sony's installer calls run in a separate helper process (pkg_helper.c).
// ============================================================================
typedef struct {
    int      active;                       // an install attempt is in flight/queued
    int      done;                         // terminal state reached
    unsigned error_code;                   // 0 = no error
    int      pct;                          // last known percent
    char     text[160];                    // human-readable phase
    char     content_id[PKG_CONTENTID_SIZE];
} pkg_state_t;
static pkg_state_t g_pkg_state = {0};
static pthread_mutex_t g_pkg_state_lock = PTHREAD_MUTEX_INITIALIZER;

static void pkg_set_text(const char *fmt, ...) {
    char buf[160];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_pkg_state_lock);
    snprintf(g_pkg_state.text, sizeof(g_pkg_state.text), "%s", buf);
    pthread_mutex_unlock(&g_pkg_state_lock);
}

static void pkg_finish(int ok, unsigned err, const char *cid) {
    pthread_mutex_lock(&g_pkg_state_lock);
    g_pkg_state.done = 1;
    g_pkg_state.error_code = err;
    if (cid) snprintf(g_pkg_state.content_id, sizeof(g_pkg_state.content_id), "%s", cid);
    if (!ok) g_pkg_state.active = 0;      // terminal error — nothing queued
    pthread_mutex_unlock(&g_pkg_state_lock);
}

// ---- daemon availability gate --------------------------------------------
// Observed on hardware: under kstuff-light, ANY AppInstUtil daemon call
// (Initialize/InstallByPackage/GetInstallStatus/AppUnInstall) wedges the
// whole process in uninterruptible kernel sleep — SIGKILL can't even land.
// Under etaHEN the same calls work because its daemon initializes/holds the
// service context. etaHEN's daemon always listens on these unix sockets
// while alive, so their presence is the gate for EVERY daemon call.
static int etahen_present(void) {
    if (access("/system_tmp/etaHEN_crit_service", F_OK) == 0 ||
        access("/system_tmp/etaHEN_util_service", F_OK) == 0)
        return 1;
    return 0;
}

static int kstuff_ng_present(void) {
    pid_t me = getpid();
    uint64_t oa = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);
    int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC };
    size_t size = 0;
    int found = 0;
    if (sysctl(mib, 3, NULL, &size, NULL, 0) == 0 && size > 0) {
        size += size / 8;
        char *buf = malloc(size);
        if (buf && sysctl(mib, 3, buf, &size, NULL, 0) == 0) {
            for (char *p = buf; p + sizeof(int) <= buf + size; ) {
                struct kinfo_proc *ki = (struct kinfo_proc *)p;
                if (ki->ki_structsize <= 0) break;
                p += ki->ki_structsize;
                if (strstr(ki->ki_comm, "kstuff") ||
                    strstr(ki->ki_comm, "ps5-kstuff"))
                    { found = 1; break; }
            }
        }
        free(buf);
    }
    kernel_set_ucred_authid(me, oa);
    return found;
}

// ---- installer helper ------------------------------------------------------
// Sony's installer calls have frozen the calling process for good before, so
// they run in a process of their own (pkg_helper.c), loaded through the
// console's ELF loader. If it freezes, this server carries on.
#include "pkg_helper_data.h"   // g_pkg_helper_elf / g_pkg_helper_elf_len

static int g_pkg_helper_stuck;   // this install: the helper stopped answering

static int pkg_wait(int fd, short events, int ms) {
    struct pollfd p = { fd, events, 0 };
    return poll(&p, 1, ms) > 0;
}

// 0 = answered, -1 = no helper there, -2 = it is there but does not answer.
// Used by the install worker only, one install at a time.
static int pkg_ipc(uint32_t op, const char *uri, const char *name,
                   const char *cid, pkg_ipc_reply_t *out, int timeout_ms) {
    static pkg_ipc_request_t q;
    memset(&q, 0, sizeof(q));
    q.magic = PKG_IPC_MAGIC;
    q.op = op;
    if (uri)  snprintf(q.uri, sizeof(q.uri), "%s", uri);
    if (name) snprintf(q.name, sizeof(q.name), "%s", name);
    if (cid)  memcpy(q.content_id, cid, PKG_CONTENTID_SIZE - 1);

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(PKG_IPC_PORT);
    int rc = -1;
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
        size_t off = 0;
        rc = -2;
        while (off < sizeof(q)) {
            if (!pkg_wait(s, POLLOUT, 3000)) break;
            ssize_t n = send(s, (const char *)&q + off, sizeof(q) - off, 0);
            if (n <= 0) break;
            off += (size_t)n;
        }
        size_t got = 0;
        while (off == sizeof(q) && got < sizeof(*out)) {
            if (!pkg_wait(s, POLLIN, timeout_ms)) break;
            ssize_t n = recv(s, (char *)out + got, sizeof(*out) - got, 0);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got == sizeof(*out) && out->magic == PKG_IPC_MAGIC) rc = 0;
    }
    close(s);
    return rc;
}

static int pkg_push_helper(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return -1; }
    size_t off = 0;
    while (off < g_pkg_helper_elf_len) {
        ssize_t n = send(s, g_pkg_helper_elf + off, g_pkg_helper_elf_len - off, 0);
        if (n <= 0) break;
        off += (size_t)n;
    }
    close(s);
    return off == g_pkg_helper_elf_len ? 0 : -1;
}

// 0 = helper ready, -1 = it cannot be started here, -2 = one is there but
// frozen: then nothing of the installer may be called from this process.
static int pkg_helper_ensure(void) {
    static pkg_ipc_reply_t r;
    g_pkg_helper_stuck = 0;
    int rc = pkg_ipc(PKG_OP_HELLO, NULL, NULL, NULL, &r, 3000);
    if (rc == 0) {
        if (r.rc == PKG_IPC_VERSION) return 0;
        pkg_ipc(PKG_OP_QUIT, NULL, NULL, NULL, &r, 3000);   // older helper
        sleep(1);
    } else if (rc == -2) {
        return -2;
    }
    if (pkg_push_helper(9021) != 0 && pkg_push_helper(9020) != 0) return -1;
    for (int i = 0; i < 50; i++) {
        struct timespec ms300 = { 0, 300 * 1000 * 1000 };
        nanosleep(&ms300, NULL);
        if (pkg_ipc(PKG_OP_HELLO, NULL, NULL, NULL, &r, 3000) == 0 &&
            r.rc == PKG_IPC_VERSION)
            return 0;
    }
    return -1;
}

// A newer server must not keep talking to the helper an older one left.
static void pkg_helper_retire(void) {
    static pkg_ipc_reply_t r;
    pkg_ipc(PKG_OP_QUIT, NULL, NULL, NULL, &r, 1000);
}

// The four installer calls, through the helper or (when it cannot be started)
// in this process under the watchdog, as before. -2 = no answer.
static int pkg_call(uint32_t op, const char *uri, const char *name,
                    const char *cid, pkg_ipc_reply_t *out, int timeout_ms) {
    if (g_pkg_helper_stuck) return -2;
    if (pkg_ipc(op, uri, name, cid, out, timeout_ms) != 0) {
        // a slow status answer is counted by the caller; anything else that
        // stays unanswered means the helper is gone or frozen
        if (op != PKG_OP_STATUS) g_pkg_helper_stuck = 1;
        return -2;
    }
    return out->rc;
}

static int pkg_sony_init(int helper) {
    static pkg_ipc_reply_t r;
    if (helper) return pkg_call(PKG_OP_INIT, NULL, NULL, NULL, &r, 30000);
    return wdg_fn_call((void*)sceAppInstUtilInitialize, NULL, NULL, NULL, NULL, 30000);
}

static int pkg_sony_probe(int helper, const char *path, char *cid, bool *is_app) {
    static pkg_ipc_reply_t r;
    if (helper) {
        int rc = pkg_call(PKG_OP_PROBE, path, NULL, NULL, &r, 30000);
        if (rc == 0) {
            memcpy(cid, r.content_id, PKG_CONTENTID_SIZE);
            *is_app = r.is_app;
        }
        return rc;
    }
    if (!g_sceAppInstUtilGetContentIdFromPkg) return -1;
    return wdg_fn_call((void*)g_sceAppInstUtilGetContentIdFromPkg,
                       (void*)path, cid, is_app, NULL, 30000);
}

static int pkg_sony_install(int helper, sony_source_t *meta,
                            sony_result_t *info, sony_playgo_t *playgo) {
    static pkg_ipc_reply_t r;
    if (helper) {
        int rc = pkg_call(PKG_OP_INSTALL, meta->source, meta->title, NULL, &r, 60000);
        if (rc != -2) memcpy(info->content_id, r.content_id, PKG_CONTENTID_SIZE);
        return rc;
    }
    return wdg_fn_call((void*)g_sceAppInstUtilInstallByPackage, meta, info, playgo, NULL, 60000);
}

static int pkg_sony_status(int helper, char *cid, sony_progress_t *st) {
    static pkg_ipc_reply_t r;
    if (helper) {
        int rc = pkg_call(PKG_OP_STATUS, NULL, NULL, cid, &r, 10000);
        if (rc == 0) *st = r.status;
        return rc;
    }
    return wdg_fn_call((void*)g_sceAppInstUtilGetInstallStatus,
                       cid, st, NULL, NULL, 4000);
}

// Worker: the whole install sequence (init → probe → install → status poll)
// lives on this detached thread. Every buffer handed to a call is static, so a
// watchdog-parked in-process call can never write into dead stack memory.
static void *pkg_install_worker(void *arg) {
    char *pkg_path = (char *)arg;
    // "selftest:" loads the helper and initializes the installer, nothing more.
    int selftest = !strcmp(pkg_path, "selftest:");

    pkg_set_text("starting the installer helper");
    int started = pkg_helper_ensure();
    if (started == -2) {
        pkg_set_text("installer helper is frozen - restart the console when you can");
        pkg_finish(0, 0x80EE0008, NULL);
        free(pkg_path);
        return NULL;
    }
    int helper = (started == 0);
    if (selftest && !helper) {
        pkg_set_text("installer helper could not be started (no ELF loader on 9021/9020)");
        pkg_finish(0, 0x80EE0009, NULL);
        free(pkg_path);
        return NULL;
    }
    if (!helper) {
        resolve_pkginstutil();
        if (!g_sceAppInstUtilInstallByPackage || !g_sceAppInstUtilGetInstallStatus) {
            pkg_set_text("AppInstUtil not available");
            pkg_finish(0, 0xFFFFFFFF, NULL);
            free(pkg_path);
            return NULL;
        }
    }
    pkg_set_text("initializing installer");
    int init_rc = pkg_sony_init(helper);
    if (init_rc != 0 && init_rc != 0x80990001) {
        if (init_rc == -2)
            pkg_set_text("the console's installer service did not answer");
        else
            pkg_set_text("installer init failed (0x%08X)", (unsigned)init_rc);
        pkg_finish(0, init_rc == -2 ? 0x80EE0006 : (unsigned)init_rc, NULL);
        free(pkg_path);
        return NULL;
    }
    if (selftest) {
        pkg_set_text("installer helper ready");
        pkg_finish(1, 0, "SELFTEST");
        free(pkg_path);
        return NULL;
    }
    // Static storage for everything handed to a guarded daemon call: if the
    // IPC wedges past the watchdog timeout, the parked worker keeps writing
    // to these — static memory stays valid forever, stack memory would not.
    static sony_source_t meta;
    static sony_result_t pkg_info;
    static sony_playgo_t playgo;
    static char probe_cid[PKG_CONTENTID_SIZE];
    static bool probe_is_app;
    static char file_uri[PATH_MAX + 8];
    memset(&meta, 0, sizeof(meta));
    memset(&pkg_info, 0, sizeof(pkg_info));
    memset(&playgo, 0, sizeof(playgo));

    // Pre-flight: does Sony's parser accept this file at all?
    if (pkg_path[0] == '/') {
        memset(probe_cid, 0, sizeof(probe_cid));
        probe_is_app = false;
        pkg_set_text("probing package");
        int prc = pkg_sony_probe(helper, pkg_path, probe_cid, &probe_is_app);
        pkg_set_text("probe cid='%s' app=%d rc=0x%08X",
                     probe_cid, (int)probe_is_app, (unsigned)prc);
    }

    // Signature sniff: \x7fFIH at 0 with byte 0x05 = 0x80 means a
    // retail/submitted image; 0x00 is a debug (fPKG) image. Only used to
    // explain a refusal — never gates the install attempt itself.
    int pkg_signed_retail = 0;
    if (pkg_path[0] == '/') {
        int hfd = open(pkg_path, O_RDONLY);
        if (hfd >= 0) {
            unsigned char hdr[8] = {0};
            if (read(hfd, hdr, sizeof(hdr)) == sizeof(hdr) &&
                hdr[0] == 0x7F && hdr[1] == 'F' && hdr[2] == 'I' && hdr[3] == 'H' &&
                (hdr[5] & 0x80))
                pkg_signed_retail = 1;
            close(hfd);
        }
    }

    // Display name in the PS5 Downloads notification = the package's own
    // filename (basename, .pkg stripped) instead of a generic suite label.
    // URL sources carry %XX escapes and a query string — decode and trim.
    static char content_name[256];
    const char *pbase = strrchr(pkg_path, '/');
    pbase = pbase ? pbase + 1 : pkg_path;
    snprintf(content_name, sizeof(content_name), "%s", pbase);
    char *q = strchr(content_name, '?');
    if (q) *q = '\0';
    // %XX decode in place (path segments never use '+' for space)
    {
        char *r = content_name, *w = content_name;
        while (*r) {
            if (*r == '%' && r[1] && r[2]) {
                int hi = r[1], lo = r[2];
                int hv = hi >= '0' && hi <= '9' ? hi - '0' : (hi | 32) - 'a' + 10;
                int lv = lo >= '0' && lo <= '9' ? lo - '0' : (lo | 32) - 'a' + 10;
                if (hv >= 0 && hv < 16 && lv >= 0 && lv < 16) {
                    *w++ = (char)((hv << 4) | lv); r += 3; continue;
                }
            }
            *w++ = *r++;
        }
        *w = 0;
    }
    char *ext = strrchr(content_name, '.');
    if (ext && strcasecmp(ext, ".pkg") == 0) *ext = '\0';
    if (!content_name[0]) snprintf(content_name, sizeof(content_name), "PKG Install");

    meta.source = pkg_path;
    meta.extra_source = "";
    meta.scenario = "";
    meta.content_id = "";
    meta.title = content_name;
    meta.icon = "";

    pkg_set_text("queueing install");
    int rc = pkg_sony_install(helper, &meta, &pkg_info, &playgo);
    unsigned first_rc = (unsigned)rc;

    // FW>=11 refusal handling: the console declines pkgs not served by the
    // console itself (0x80B2116F on bare paths/remote http, 0x80B21106 on
    // file://). Route the bytes through our 127.0.0.1 responder and retry —
    // the daemon accepts console-local URLs (seen on 13.60).
    if (rc != 0 && rc != -2) {
        int is_local = (pkg_path[0] == '/');
        int is_http = (strncmp(pkg_path, "http://", 7) == 0 || strncmp(pkg_path, "https://", 8) == 0);

        if (is_local || is_http) {
            pkg_set_text("refused 0x%08X — serving via localhost", first_rc);
            if (pkg_http_point_at(is_local ? pkg_path : NULL,
                                  is_http ? pkg_path : NULL) == 0 && g_pkg_http_port) {
                snprintf(file_uri, sizeof(file_uri), "http://127.0.0.%d:%d/%s",
                         g_pkg_http_octet, g_pkg_http_port, is_local ? "local" : "remote");
                meta.source = file_uri;
                rc = pkg_sony_install(helper, &meta, &pkg_info, &playgo);
            } else {
                pkg_set_text("localhost responder failed to start");
            }
        }
        if (rc != 0 && rc != -2 && is_local) {
            snprintf(file_uri, sizeof(file_uri), "file://%s", pkg_path);
            meta.source = file_uri;
            pkg_set_text("retrying via file:// URI");
            rc = pkg_sony_install(helper, &meta, &pkg_info, &playgo);
        }
    }

    if (rc == -2) {
        pkg_set_text("the console's installer service did not answer");
        pkg_finish(0, 0x80EE0006, NULL);
        free(pkg_path);
        return NULL;
    }
    if (rc != 0) {
        // A retail-signed image (FIH + signed byte 0x80) is rejected by the
        // stock installer daemon - installing one needs patches that
        // k-stuff does not have. AppInstallPkg is NOT a
        // viable fallback: on 13.60 it returns APP_BROKEN, and even when it
        // returns 0 it leaves a dead tile (appmeta written, /user/app never
        // populated). Report honestly instead of trying it.
        if (pkg_signed_retail)
            pkg_set_text("retail-signed pkg - console installer accepts "
                         "debug-signed (fPKG) images only under k-stuff");
        else
            pkg_set_text("install refused (first=0x%08X last=0x%08X)", first_rc, (unsigned)rc);
        pkg_finish(0, (unsigned)rc, NULL);
        free(pkg_path);
        return NULL;
    }

    if (!pkg_info.content_id[0] && probe_cid[0]) {
        memcpy(pkg_info.content_id, probe_cid, PKG_CONTENTID_SIZE);
    }

    pthread_mutex_lock(&g_pkg_state_lock);
    memcpy(g_pkg_state.content_id, pkg_info.content_id, PKG_CONTENTID_SIZE);
    memcpy(g_active_pkg_content_id, pkg_info.content_id, PKG_CONTENTID_SIZE);
    g_pkg_install_active = 1;
    snprintf(g_pkg_state.text, sizeof(g_pkg_state.text), "install task accepted");
    pthread_mutex_unlock(&g_pkg_state_lock);
    free(pkg_path);

    // Poll the daemon ourselves (still this worker — sessions never touch the
    // IPC) so CMD_PKG_INSTALL_STATUS stays an instant state read.
    static char cid_buf[PKG_CONTENTID_SIZE];
    static sony_progress_t st;
    memcpy(cid_buf, pkg_info.content_id, PKG_CONTENTID_SIZE);
    int dead_polls = 0;
    for (int i = 0; i < 1800; i++) {          // up to ~60 min of polling
        memset(&st, 0, sizeof(st));
        int src = pkg_sony_status(helper, cid_buf, &st);
        if (src == 0) {
            dead_polls = 0;
            st.phase[15] = 0;
            int pct = st.all_bytes > 0
                ? (int)((st.done_bytes * 100) / st.all_bytes)
                : (int)st.promote_percent;
            if (strcmp(st.phase, "playable") == 0) {
                pkg_finish(1, 0, cid_buf);
                return NULL;
            }
            if (st.fault.code != 0 ||
                strstr(st.phase, "error") || strstr(st.phase, "fail") ||
                strcmp(st.phase, "none") == 0) {
                unsigned ec = st.fault.code
                              ? (unsigned)st.fault.code : 0x80EE0001;
                st.fault.text[sizeof(st.fault.text) - 1] = 0;
                st.origin[sizeof(st.origin) - 1] = 0;
                pkg_set_text("%s|src=%s|%.80s", st.phase, st.origin,
                             st.fault.text);
                pkg_finish(0, ec, NULL);
                return NULL;
            }
            pthread_mutex_lock(&g_pkg_state_lock);
            g_pkg_state.pct = pct;
            snprintf(g_pkg_state.text, sizeof(g_pkg_state.text), "%s", st.phase);
            pthread_mutex_unlock(&g_pkg_state_lock);
        } else {
            // Timed-out calls mark the function dead — subsequent polls are
            // instant no-ops, so give up after a handful and keep the last
            // known phase text.
            if (++dead_polls >= 5) {
                pkg_set_text("status queries unreachable");
                pkg_finish(0, 0x80EE0007, NULL);
                return NULL;
            }
        }
        sleep(2);
    }
    pkg_set_text("status polling timed out");
    pkg_finish(0, 0x80EE0002, NULL);
    return NULL;
}

static int handle_pkg_install(int sock, const char *pkg_path) {
    pthread_mutex_lock(&g_pkg_state_lock);
    if (g_pkg_state.active && !g_pkg_state.done) {
        pthread_mutex_unlock(&g_pkg_state_lock);
        send_response(sock, RESP_OK, "ERROR:install already running", 29);
        return -1;
    }
    memset(&g_pkg_state, 0, sizeof(g_pkg_state));
    g_pkg_state.active = 1;
    snprintf(g_pkg_state.text, sizeof(g_pkg_state.text), "starting");
    pthread_mutex_unlock(&g_pkg_state_lock);

    char *copy = strdup(pkg_path);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int ok = copy && pthread_create(&t, &a, pkg_install_worker, copy) == 0;
    pthread_attr_destroy(&a);
    if (!ok) {
        free(copy);
        pkg_finish(0, 0xFFFFFFFE, NULL);
        send_response(sock, RESP_OK, "ERROR:cannot start worker", 25);
        return -1;
    }
    send_response(sock, RESP_OK, "STARTED", 7);
    return 0;
}

static int handle_pkg_install_status(int sock) {
    pkg_state_t st;
    pthread_mutex_lock(&g_pkg_state_lock);
    st = g_pkg_state;
    pthread_mutex_unlock(&g_pkg_state_lock);

    // Terminal state first: a failed worker clears active+sets done, and the
    // client must see the error, not IDLE.
    char resp[256];
    if (st.done) {
        if (st.error_code) {
            snprintf(resp, sizeof(resp), "ERROR:0x%08X:%s", st.error_code, st.text);
        } else {
            snprintf(resp, sizeof(resp), "DONE:%s", st.content_id);
        }
        send_response(sock, RESP_OK, resp, strlen(resp));
        return 0;
    }
    if (!st.active) {
        send_response(sock, RESP_OK, "IDLE", 4);
        return 0;
    }

    // Active — the install worker polls the daemon itself; we never touch
    // the IPC from a session thread (it can wedge under loaders without
    // trouble). Just surface the worker's last reported phase.
    snprintf(resp, sizeof(resp), "PROGRESS:%s:%d", st.text[0] ? st.text : "working", st.pct);
    send_response(sock, RESP_OK, resp, strlen(resp));
    return 0;
}

// ============================================================================
// Fan Control (etaHEN/Elf Arsenal compatible)
// Uses /dev/icc_fan ioctl to set fan temperature threshold
// ============================================================================

// Forward declaration (defined later in file)
void send_notification(const char *msg);
void send_notification_pretty(const char *body, const char *sub);

#define ICC_FAN_DEVICE "/dev/icc_fan"
// The size is part of each ioctl number (bits 16-28): the kernel copies that
// many bytes in and out, whatever the caller's buffer is. 0x1C = 28.
#define ICC_FAN_SET_SERVO       0xC01C8F07ul
#define ICC_FAN_GET_SERVO       0xC01C8F08ul
#define ICC_FAN_SET_PATTERN     0x80018F0Aul
#define ICC_FAN_GET_MANUAL_DUTY 0xC0068F06ul
#define FAN_SERVO_LEN 28
#define FAN_SERVO_TARGET 5      // target temperature in the 28-byte object
#define FAN_MIN_C 30
#define FAN_MAX_C 90
#define FAN_STATE_FILE "/data/ps5_suite_fan.cfg"

_Static_assert(((ICC_FAN_SET_SERVO >> 16) & 0x1FFF) == FAN_SERVO_LEN, "fan set size");
_Static_assert(((ICC_FAN_GET_SERVO >> 16) & 0x1FFF) == FAN_SERVO_LEN, "fan get size");

static int find_running_game_app(const char *title_filter);
static void fan_beep(void);     // defined with the other beeper code

// The driver's automatic-control settings (selector 0). Only the target
// temperature is ours to change; the rest goes back exactly as it was read.
static int fan_servo_read(int fd, unsigned char obj[FAN_SERVO_LEN]) {
    memset(obj, 0, FAN_SERVO_LEN);
    return ioctl(fd, ICC_FAN_GET_SERVO, obj);
}

// Target temperature the console is using right now, or -1.
static int fan_target_now(void) {
    int fd = open(ICC_FAN_DEVICE, O_RDONLY);
    if (fd < 0) return -1;
    unsigned char obj[FAN_SERVO_LEN];
    int target = fan_servo_read(fd, obj) == 0 ? obj[FAN_SERVO_TARGET] : -1;
    close(fd);
    return target;
}

// Response: "OK:<target|-1>:<duty0..duty5>"
static int handle_fan_get_threshold(int sock) {
    int target = fan_target_now();

    int duty_rc = -1;
    unsigned char duty[6] = {0};
    int fd = open(ICC_FAN_DEVICE, O_RDONLY);
    if (fd >= 0) {
        duty_rc = ioctl(fd, ICC_FAN_GET_MANUAL_DUTY, duty);
        close(fd);
    }

    char resp[128];
    int off = snprintf(resp, sizeof(resp), "OK:%d:", target);
    if (duty_rc == 0)
        off += snprintf(resp + off, sizeof(resp) - off,
                        "%d,%d,%d,%d,%d,%d",
                        duty[0], duty[1], duty[2], duty[3], duty[4], duty[5]);
    send_response(sock, RESP_OK, resp, strlen(resp));
    return 0;
}

static int fan_reply_error(int sock, const char *what, int code) {
    char err[64];
    snprintf(err, sizeof(err), "ERROR:%s:%d", what, code);
    send_response(sock, RESP_OK, err, strlen(err));
    return -1;
}

// Set fan threshold (30-90°C)
static int handle_fan_set_threshold(int sock, int temp_c) {
    // Clamp to valid range
    if (temp_c < FAN_MIN_C) temp_c = FAN_MIN_C;
    if (temp_c > FAN_MAX_C) temp_c = FAN_MAX_C;

    int fd = open(ICC_FAN_DEVICE, O_RDONLY);
    if (fd < 0) return fan_reply_error(sock, "open", errno);

    // read, change one byte, write, read again
    unsigned char obj[FAN_SERVO_LEN];
    if (fan_servo_read(fd, obj) < 0) {
        int eno = errno;
        close(fd);
        return fan_reply_error(sock, "read", eno);
    }
    obj[FAN_SERVO_TARGET] = (unsigned char)temp_c;
    if (ioctl(fd, ICC_FAN_SET_SERVO, obj) < 0) {
        int eno = errno;
        close(fd);
        return fan_reply_error(sock, "ioctl", eno);
    }
    int now = fan_servo_read(fd, obj) == 0 ? obj[FAN_SERVO_TARGET] : -1;
    close(fd);
    if (now != temp_c) return fan_reply_error(sock, "verify", now);

    FILE *f = fopen(FAN_STATE_FILE, "w");
    if (f) { fprintf(f, "%d\n", temp_c); fclose(f); }

    char resp[64];
    snprintf(resp, sizeof(resp), "OK:%d", temp_c);
    send_response(sock, RESP_OK, resp, strlen(resp));

    char notify[64];
    snprintf(notify, sizeof(notify), "Fan threshold set to %d°C", temp_c);
    send_notification(notify);
    fan_beep();
    return 0;
}

// Factory settings again. Choosing a fan pattern makes the console load its own
// stock parameters; the system uses pattern 1 while a game runs, 0 otherwise.
// Response: "OK:<target|-1>"
static int handle_fan_restore_default(int sock) {
    unsigned char pattern = find_running_game_app(NULL) > 0 ? 1 : 0;

    int fd = open(ICC_FAN_DEVICE, O_RDONLY);
    if (fd < 0) return fan_reply_error(sock, "open", errno);
    int rc = ioctl(fd, ICC_FAN_SET_PATTERN, &pattern);
    int eno = errno;
    close(fd);
    if (rc < 0) return fan_reply_error(sock, "ioctl", eno);

    unlink(FAN_STATE_FILE);
    int target = fan_target_now();

    char resp[64];
    snprintf(resp, sizeof(resp), "OK:%d", target);
    send_response(sock, RESP_OK, resp, strlen(resp));

    send_notification("Fan back to factory settings");
    fan_beep();
    return 0;
}

// Registration using the dump_installer model (by EchoStretch):
//   1. Resolve AppInstallTitleDir via kernel_dynlib (NID)
//   2. Try AppInstallTitleDir first (handles duplicates internally)
//   3. Fallback to AppInstallAll for FW 12.00+
// Note: v7.2.4 removed pre-mount Initialize+UnInstall calls — they caused
// home screen refresh and aren't needed.

// install_app - dump_installer style registration
// Returns 0 on success, negative on failure
static int install_app(const char *title_id, const char *base_path,
                       const char *game_path) {
    int ret;

    // AppInstUtil daemon IPC wedges the whole process under kstuff-light.
    // The registry row AppInstallAll would create is just sqlite rows in
    // app.db — write them directly instead (no IPC, same result).
    if (!etahen_present()) {
        // Official path under kstuff: run the daemon's own installTitleDir
        // through the ShellCore bridge — it writes the registry rows AND
        // notifies the home screen itself (no renderer kill). Fall back to
        // direct SQLite writes only if the bridge cannot be used.
        int brc = scb_register_title(title_id);
        if (brc == 0 || brc == (int)0x80990002) {
            send_progress_message("registered via ShellCore");
            return 0;
        }
        char dbg[128];
        snprintf(dbg, sizeof(dbg),
                 "ShellCore bridge reg failed: 0x%X — fallback app.db", brc);
        send_progress_message(dbg);
        return appdb_direct_register(title_id, game_path);
    }

    // Resolve AppInstallTitleDir via kernel_dynlib (dump_installer method)
    resolve_appinstutil();

    // The daemon session must be initialized before AppInstallTitleDir /
    // AppInstallAll — without it both calls fail and the mount aborts.
    // (v7.2.4 removed it together with AppUnInstall; only UnInstall caused
    // the home-screen refresh flicker — Initialize alone is silent.)
    // 0x80990001 = already initialized, treated as success.
    int init_rc = wdg_fn_call((void*)sceAppInstUtilInitialize, NULL, NULL, NULL, NULL, 30000);
    if (init_rc != 0 && init_rc != 0x80990001) {
        char dbg[128];
        snprintf(dbg, sizeof(dbg), "AppInstUtil init failed: 0x%X", init_rc);
        send_progress_message(dbg);
        return init_rc;
    }

    // Try AppInstallTitleDir first (if resolved)
    if (g_sceAppInstUtilAppInstallTitleDir) {
        ret = g_sceAppInstUtilAppInstallTitleDir(title_id, base_path, 0);
        if (ret == 0) {
            send_progress_message("Used AppInstallTitleDir");
            return 0;
        }
        char dbg[128];
        snprintf(dbg, sizeof(dbg), "AppInstallTitleDir failed: 0x%X", ret);
        send_progress_message(dbg);
    } else {
        send_progress_message("AppInstallTitleDir not available");
    }
    
    // Fallback to AppInstallAll (required for FW 12.00+)
    send_progress_message("Falling back to AppInstallAll...");
    ret = sceAppInstUtilAppInstallAll(0);
    if (ret == 0) {
        send_progress_message("Used AppInstallAll");
        return 0;
    }
    
    char dbg[128];
    snprintf(dbg, sizeof(dbg), "AppInstallAll failed: 0x%X", ret);
    send_progress_message(dbg);
    return ret;
}

// dump_installer style: Initialize + UnInstall are called BEFORE the copy
// operations (in process_game), so this function only does the install step.
// The watchdog wrapper ensures a stalled IPC burns at most one worker thread.
static int appinst_register_work(const char *title_id, const char *game_path) {
    // Just install - Initialize and UnInstall already done in process_game
    return install_app(title_id, "/user/app/", game_path);
}

static int register_title(const char *title_id, const char *game_path) {
    send_progress_message("dbg: AppInstUtil register...");
    int rc = wdg_fn_call((void*)appinst_register_work,
                         (void*)title_id, (void*)game_path, NULL, NULL,
                         WDG_TIMEOUT_MS);
    char dbg[128];
    snprintf(dbg, sizeof(dbg), "dbg: register rc=%d", rc);
    send_progress_message(dbg);
    return rc;
}

// ----------------------------------------------------------------------------
// Generic watchdog for DIRECT function pointers (kernel syscalls like
// nmount/unmount that are already linked into our ELF). Crash containment
// machinery (t_wdg_jmp / wdg_fault_handler / wdg_install_handler) is defined
// further up so the early module-load trampoline can use it too.
// ----------------------------------------------------------------------------

typedef struct {
    void *fn;
    void *args[4];
    int   done;
    int   result;
} wdg_fn_t;

static void *wdg_fn_trampoline(void *arg) {
    wdg_fn_t *c = (wdg_fn_t *)arg;
    int (*fn4)(void *, void *, void *, void *) =
        (int (*)(void *, void *, void *, void *))c->fn;
    if (sigsetjmp(t_wdg_jmp, 1) == 0) {
        t_wdg_armed = 1;
        c->result = fn4(c->args[0], c->args[1], c->args[2], c->args[3]);
        t_wdg_armed = 0;
    } else {
        t_wdg_armed = 0;
        c->result = WDG_RESULT_CRASHED;
    }
    __atomic_store_n(&c->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

// Returns the function's result, or -2 on timeout (worker detached).

// Dead-function registry: once a guarded call times out, its worker stays
// parked inside the kernel IPC forever. Re-calling it on the next refresh
// would just leak another thread AND block for the full timeout again —
// and these calls either answer in a few ms or never, so a function that
// timed out once is marked dead and skipped instantly from then on.
#define WDG_DEAD_MAX 32
static void *g_wdg_dead[WDG_DEAD_MAX];
static volatile int g_wdg_dead_count = 0;

static int wdg_is_dead(void *fn) {
    int n = g_wdg_dead_count;
    if (n > WDG_DEAD_MAX) n = WDG_DEAD_MAX;
    for (int i = 0; i < n; i++)
        if (g_wdg_dead[i] == fn) return 1;
    return 0;
}

static void wdg_mark_dead(void *fn) {
    int i = __atomic_fetch_add(&g_wdg_dead_count, 1, __ATOMIC_SEQ_CST);
    if (i < WDG_DEAD_MAX) g_wdg_dead[i] = fn;
}

static int wdg_fn_call(void *fn, void *a, void *b, void *c, void *d, int timeout_ms) {
    wdg_install_handler();
    if (wdg_is_dead(fn)) return -2;
    wdg_fn_t *call = (wdg_fn_t *)malloc(sizeof(wdg_fn_t));
    if (!call) return -2;
    call->fn = fn;
    call->args[0] = a; call->args[1] = b; call->args[2] = c; call->args[3] = d;
    call->done = 0;
    call->result = -2;

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    int rc = pthread_create(&tid, &at, wdg_fn_trampoline, call);
    pthread_attr_destroy(&at);
    if (rc != 0) {
        free(call);
        return -2;
    }

    int waited = 0;
    while (waited < timeout_ms) {
        if (__atomic_load_n(&call->done, __ATOMIC_SEQ_CST)) {
            int res = call->result;
            free(call);
            if (res == WDG_RESULT_CRASHED) wdg_mark_dead(fn);
            return res;
        }
        struct timespec ms20 = { 0, 20 * 1000 * 1000 };
        nanosleep(&ms20, NULL);
        waited += 20;
    }
    wdg_mark_dead(fn);
    dbg_kv("wdg PARKED timeout_ms=", (unsigned long)timeout_ms);
    return -2;   // timed out — leak the 40-byte state, worker keeps running
}

// 64-bit variant for size_t/intptr_t-returning functions (memory sizes can
// exceed 4 GB — an int result would truncate). Timeout returns INTPTR_MIN.
typedef struct {
    void *fn;
    void *args[5];
    int      done;
    intptr_t result;
} wdg64_t;

static void *wdg64_trampoline(void *arg) {
    wdg64_t *c = (wdg64_t *)arg;
    intptr_t (*fn5)(void *, void *, void *, void *, void *) =
        (intptr_t (*)(void *, void *, void *, void *, void *))c->fn;
    if (sigsetjmp(t_wdg_jmp, 1) == 0) {
        t_wdg_armed = 1;
        c->result = fn5(c->args[0], c->args[1], c->args[2], c->args[3], c->args[4]);
        t_wdg_armed = 0;
    } else {
        t_wdg_armed = 0;
        c->result = (intptr_t)WDG_RESULT_CRASHED;
    }
    __atomic_store_n(&c->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static intptr_t wdg_fn_call64x(void *fn, void *a, void *b, void *c, void *d,
                               void *e, int timeout_ms) {
    wdg_install_handler();
    if (wdg_is_dead(fn)) return INTPTR_MIN;
    wdg64_t *call = (wdg64_t *)malloc(sizeof(wdg64_t));
    if (!call) return INTPTR_MIN;
    call->fn = fn;
    call->args[0] = a; call->args[1] = b; call->args[2] = c; call->args[3] = d;
    call->args[4] = e;
    call->done = 0;
    call->result = INTPTR_MIN;

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    int rc = pthread_create(&tid, &at, wdg64_trampoline, call);
    pthread_attr_destroy(&at);
    if (rc != 0) { free(call); return INTPTR_MIN; }

    int waited = 0;
    while (waited < timeout_ms) {
        if (__atomic_load_n(&call->done, __ATOMIC_SEQ_CST)) {
            intptr_t res = call->result;
            free(call);
            if (res == (intptr_t)WDG_RESULT_CRASHED) wdg_mark_dead(fn);
            return res;
        }
        struct timespec ms20 = { 0, 20 * 1000 * 1000 };
        nanosleep(&ms20, NULL);
        waited += 20;
    }
    wdg_mark_dead(fn);
    return INTPTR_MIN;   // timed out — state leaks, worker keeps running
}

static intptr_t wdg_fn_call64(void *fn, void *a, void *b, void *c, void *d, int timeout_ms) {
    return wdg_fn_call64x(fn, a, b, c, d, NULL, timeout_ms);
}

// ---------------------------------------------------------------------------
// Watchdog wrappers for the extended kernel-info calls.
// Every Sony service/kernel helper can IPC-stall inside a payload process —
// each call is capped at WDG_TIMEOUT_MS on a detached worker. Out-params go
// through rotating STATIC scratch slots so a leaked worker writes to memory
// that stays valid forever, never to a dead stack frame.
// ---------------------------------------------------------------------------
#define WDG_SCRATCH_SLOTS 32
#define WDG_INFO_TIMEOUT_MS 2500

// int fn(int*) — e.g. IccGetThermalAlert, IccGetBDPowerState
static int wdg_out_int(void *fn, int *out) {
    static int s_slots[WDG_SCRATCH_SLOTS];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    s_slots[i] = 0;
    int r = wdg_fn_call(fn, &s_slots[i], NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
    if (r != -2) *out = s_slots[i];
    return r;
}

// int fn(uint64_t*) — e.g. IccGetPowerOperatingTime
static int wdg_out_u64(void *fn, uint64_t *out) {
    static uint64_t s_slots[WDG_SCRATCH_SLOTS];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    s_slots[i] = 0;
    int r = wdg_fn_call(fn, &s_slots[i], NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
    if (r != -2) *out = s_slots[i];
    return r;
}

// int fn(char*, size_t) — e.g. GetSystemSwVersion, GetProductCode, GetProductStr
// Some variants write the string at a nonzero offset inside a fixed-size
// struct, so scan the buffer for the first printable run.
static int wdg_out_str(void *fn, char *buf, size_t n) {
    static char s_slots[WDG_SCRATCH_SLOTS][256];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    memset(s_slots[i], 0, sizeof(s_slots[i]));
    int r = wdg_fn_call(fn, s_slots[i], (void *)n, NULL, NULL, WDG_INFO_TIMEOUT_MS);
    if (r == -2 || r == WDG_RESULT_CRASHED) return r;
    for (int p = 0; p < 240; p++) {
        if (s_slots[i][p] >= 0x20 && s_slots[i][p] < 0x7f) {
            size_t k = 0;
            while (k + 1 < n && s_slots[i][p + k] >= 0x20 && s_slots[i][p + k] < 0x7f) {
                buf[k] = s_slots[i][p + k]; k++;
            }
            buf[k] = '\0';
            if (k) return r;
        }
        if (s_slots[i][p] == '\0' && p > 4) break;
    }
    return r;
}

// Some "string" getters actually fill a struct whose first field is a size
// and whose version text sits at an offset (e.g. SceKernelSwVersion =
// {u32 size; char str[28]}). Call into raw scratch, then locate the first
// printable run that looks like a version ("d.d", "9.00", ...).
static int wdg_out_version(void *fn, char *buf, size_t n) {
    static char s_slots[WDG_SCRATCH_SLOTS][256];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    memset(s_slots[i], 0, sizeof(s_slots[i]));
    // SceKernelSwVersion-style APIs require the caller to set the size field.
    s_slots[i][0] = (char)0x28; s_slots[i][4] = (char)0x28;
    int r = wdg_fn_call(fn, s_slots[i], (void *)sizeof(s_slots[i]), NULL, NULL,
                        WDG_INFO_TIMEOUT_MS);
    if (r != 0) return r;   // on error, keep the caller's default

    const char *s = s_slots[i];
    // Scan for the first digit that begins a dotted version run.
    for (int p = 0; p < 200; p++) {
        if (s[p] >= '0' && s[p] <= '9') {
            int q = p, dots = 0;
            while (q < 232 && ((s[q] >= '0' && s[q] <= '9') || s[q] == '.')) {
                if (s[q] == '.') dots++;
                q++;
            }
            if (dots >= 1 && q > p + 1) {
                size_t len = (size_t)(q - p);
                if (len >= n) len = n - 1;
                memcpy(buf, s + p, len);
                buf[len] = '\0';
                return r;
            }
        }
        if (s[p] == '\0') break;
    }
    // Fallback: copy the buffer's leading printable run verbatim.
    size_t k = 0;
    while (k + 1 < n && s[k] >= 0x20 && s[k] < 0x7F) { buf[k] = s[k]; k++; }
    buf[k] = '\0';
    return r;
}

// Memory-size getters come in two ABIs:
//   int fn(uint64_t *start, uint64_t *end, int *type, uint64_t *flags)  → r=0
//   size_t fn(void) / int fn(uint64_t *size_out)                        → r>0
// Call with ALL args as valid scratch pointers; unused ones are ignored,
// and a timed-out worker still writes to memory that stays valid forever.
int wdg_avail_mem_dbg(void *fn, size_t *out, intptr_t dbg[5]);
static int wdg_avail_mem(void *fn, size_t *out) {
    return wdg_avail_mem_dbg(fn, out, NULL);
}

// dbg (optional): receives {r, out1, out2, type, flags} for diagnosis.
// sceKernelAvailableFlexibleMemorySize(u64 *out) writes the size to arg1.
// sceKernelAvailableDirectMemorySize(start, end, align, *physOut, *sizeOut)
// needs a real search range — handled by wdg_avail_dmem below.
int wdg_avail_mem_dbg(void *fn, size_t *out, intptr_t dbg[5]) {
    static uint64_t s_a[WDG_SCRATCH_SLOTS];
    static uint64_t s_b[WDG_SCRATCH_SLOTS];
    static int      s_type[WDG_SCRATCH_SLOTS];
    static uint64_t s_flags[WDG_SCRATCH_SLOTS];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    s_a[i] = s_b[i] = s_flags[i] = 0;
    s_type[i] = 0;
    intptr_t r = wdg_fn_call64(fn, &s_a[i], &s_b[i], &s_type[i], &s_flags[i],
                               WDG_INFO_TIMEOUT_MS);
    if (dbg) {
        dbg[0] = r; dbg[1] = (intptr_t)s_a[i]; dbg[2] = (intptr_t)s_b[i];
        dbg[3] = s_type[i]; dbg[4] = (intptr_t)s_flags[i];
    }
    if (r == INTPTR_MIN) return -2;
    if (r < 0 || (r >= 0x80000000 && r <= 0x8002FFFF)) return (int)r;  // err
    if (r == 0) {
        // out-param variant: [start,end) range OR single size in s_a
        if (s_b[i] > s_a[i] && s_a[i] != 0) { *out = (size_t)(s_b[i] - s_a[i]); return 0; }
        if (s_a[i] > 0x10000)                 { *out = (size_t)s_a[i];          return 0; }
        return -1;
    }
    *out = (size_t)r;                            // direct size_t return
    return 0;
}

// sceKernelAvailableDirectMemorySize(u64 searchStart, u64 searchEnd,
//   u64 alignment, u64 *physAddrOut, u64 *sizeOut) — verified ABI.
// Query the full range for the largest available contiguous block.
static int wdg_avail_dmem(void *fn, size_t *out, intptr_t dbg[5]) {
    static uint64_t s_phys[WDG_SCRATCH_SLOTS];
    static uint64_t s_size[WDG_SCRATCH_SLOTS];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    s_phys[i] = s_size[i] = 0;
    // Try (0,0) first — Orbis treats a zero range as "anywhere".
    intptr_t r = wdg_fn_call64x(fn, 0, 0, 0,
                                &s_phys[i], &s_size[i], WDG_INFO_TIMEOUT_MS);
    if (r != 0 && r != INTPTR_MIN)
        r = wdg_fn_call64x(fn, 0, (void *)(intptr_t)-1, 0,
                           &s_phys[i], &s_size[i], WDG_INFO_TIMEOUT_MS);
    if (r != 0 && r != INTPTR_MIN)
        r = wdg_fn_call64x(fn, 0, (void *)(intptr_t)0x400000000LL, 0,
                           &s_phys[i], &s_size[i], WDG_INFO_TIMEOUT_MS);
    if (r == INTPTR_MIN) return -2;
    if (dbg) {
        dbg[0] = r; dbg[1] = (intptr_t)s_phys[i]; dbg[2] = (intptr_t)s_size[i];
        dbg[3] = 0; dbg[4] = 0;
    }
    if (r == 0 && s_size[i] > 0) { *out = (size_t)s_size[i]; return 0; }
    return (int)r;
}

// int fn(int, int*) — e.g. GetCpuUsage
static int wdg_cpuusage_one(void *fn, int core, int *out) {
    static int s_slots[WDG_SCRATCH_SLOTS];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    s_slots[i] = 0;
    int r = wdg_fn_call(fn, (void *)(intptr_t)core, &s_slots[i], NULL, NULL, WDG_INFO_TIMEOUT_MS);
    if (r != -2) *out = s_slots[i];
    return r;
}

// int fn(uint32_t*, size_t, size_t*) — e.g. GetModuleList.
// Orbis ABI: fn(handles, max_count, &actual_count).
// Some kernels instead want the count as an in/out pointer in arg2 —
// we try both and keep whichever yields a sane count.
static int wdg_module_list(void *fn, uint32_t *handles, size_t max, size_t *actual) {
    static uint32_t s_handles[WDG_SCRATCH_SLOTS][256];
    static size_t   s_actual[WDG_SCRATCH_SLOTS];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    s_actual[i] = 0;
    memset(s_handles[i], 0, sizeof(s_handles[i]));
    int r = wdg_fn_call(fn, s_handles[i], (void *)max, &s_actual[i], NULL, WDG_INFO_TIMEOUT_MS);
    if (r == 0 && (s_actual[i] == 0 || s_actual[i] > max)) {
        // try count-in/out-pointer variant: fn(handles, &count)
        size_t cnt = max;
        int r2 = wdg_fn_call(fn, s_handles[i], &cnt, NULL, NULL, WDG_INFO_TIMEOUT_MS);
        if (r2 == 0 && cnt > 0 && cnt <= max) { s_actual[i] = cnt; r = r2; }
    }
    if (r != -2 && r != WDG_RESULT_CRASHED) {
        size_t n = s_actual[i];
        if (n > max) n = max;
        memcpy(handles, s_handles[i], n * sizeof(uint32_t));
        *actual = n;
    }
    return r;
}

// int fn(uint32_t handle, SceKernelModuleInfo *info) — the struct's first
// field is a size_t "size" that MUST be preset to sizeof(SceKernelModuleInfo)
// = 0x160 by the caller (Orbis ABI, same convention as SceKernelSwVersion).
// Layout: size @0, name[256] @0x8, handle @0x108... code_base @0x108,
// code_size @0x110, data_base @0x118, data_size @0x120.
static int wdg_module_info(void *fn, uint32_t handle, void *info, size_t n) {
    static char s_slots[WDG_SCRATCH_SLOTS][512];
    static volatile unsigned s_next = 0;
    unsigned i = __atomic_fetch_add(&s_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
    memset(s_slots[i], 0, sizeof(s_slots[i]));
    *(uint64_t *)s_slots[i] = 0x160;
    int r = wdg_fn_call(fn, (void *)(uintptr_t)handle, s_slots[i], NULL, NULL,
                        WDG_INFO_TIMEOUT_MS);
    if (r != -2 && r != WDG_RESULT_CRASHED) memcpy(info, s_slots[i], n < 512 ? n : 512);
    return r;
}

// ============================================================================
// Drop-in wrappers using kernel_dynlib resolution (NID-based, reliable on PS5)
// All Sony APIs are resolved via NIDs and called with watchdog protection.
// ============================================================================

static int sceKernelGetHwModelName(char *name) {
    resolve_kernelsys_functions();
    if (!g_sceKernelGetHwModelName) return -3;
    return wdg_out_str((void*)g_sceKernelGetHwModelName, name, 1024);
}

static int sceKernelGetHwSerialNumber(char *serial) {
    resolve_kernelsys_functions();
    if (!g_sceKernelGetHwSerialNumber) return -3;
    return wdg_out_str((void*)g_sceKernelGetHwSerialNumber, serial, 1024);
}

// Service IPC stays watchdog-guarded: a stalled call burns one worker thread,
// never the server. Symbols are statically linked externs.
// Whole launch sequence on ONE watchdog thread — matches v6 semantics where
// UserService/LncUtil init + launch all ran on the caller's thread (the libs
// can keep thread-local IPC state).
typedef struct {
    const char *title_id;
    int fg_user;
    int ret, ret_null, ret_sys;
    int killed_appid, ret_retry;
} launch_work_t;

// app_id of a currently running game (CUSA/PPSA title), 0 if none.
// title_filter NULL = any game; otherwise the matching title only.
static int find_running_game_app(const char *title_filter);
static void resolve_appmgr_functions(void);
static int (*g_sceLncUtilKillApp)(int);   // real def in the app-manager block

static int launch_work(launch_work_t *w) {
    // Daemon IPC was presumed dead under kstuff, but the AppInstUtil path
    // (Initialize/AppInstallAll/AppUnInstall) proved responsive — try the
    // launch sequence under the watchdog either way.
    resolve_appmgr_functions();
    sceUserServiceInitialize(NULL);
    sceLncUtilInitialize();
    w->fg_user = 0;
    sceUserServiceGetForegroundUser(&w->fg_user);

    // Already running? Report success without touching the foreground app.
    int same = find_running_game_app(w->title_id);
    if (same > 0) { w->ret = same; return 0; }

    char lnc_param[1024];
    memset(lnc_param, 0, sizeof(lnc_param));
    *(uint32_t *)(lnc_param + 0x00) = sizeof(lnc_param);  // size
    *(int32_t  *)(lnc_param + 0x04) = w->fg_user;         // user_id
    *(uint32_t *)(lnc_param + 0x08) = 0;                  // app_opt
    *(uint64_t *)(lnc_param + 0x10) = 0;                  // crash_report
    *(uint64_t *)(lnc_param + 0x18) = 0;                  // check_flag

    w->ret = sceLncUtilLaunchApp(w->title_id, NULL, lnc_param);
    w->ret_null = 0;
    w->ret_sys  = 0;
    if (w->ret < 0) {
        w->ret_null = sceLncUtilLaunchApp(w->title_id, NULL, NULL);
        if (w->ret_null >= 0) w->ret = w->ret_null;
    }
    if (w->ret < 0) {
        w->ret_sys = sceSystemServiceLaunchApp(w->title_id, NULL, NULL);
        if (w->ret_sys == 0) w->ret = 0;
    }
    // The daemon often reports an error yet still performs the launch
    // asynchronously (observed on 13.60: 0x80940010 returned while the game
    // started seconds later). Poll for the target's eboot.bin before giving
    // up or killing anything.
    if (w->ret < 0) {
        for (int i = 0; i < 80; i++) {
            int appid = find_running_game_app(w->title_id);
            if (appid > 0) { w->ret = appid; w->ret_sys = 1; break; }
            usleep(100 * 1000);
        }
    }
    // Still nothing and another game holds the foreground: close it (what the
    // console itself does after "close game?") and retry once.
    if (w->ret < 0) {
        int victim = find_running_game_app(NULL);
        if (victim > 0 && g_sceLncUtilKillApp) {
            w->killed_appid = victim;
            g_sceLncUtilKillApp(victim);
            for (int i = 0; i < 40 && find_running_game_app(NULL) > 0; i++)
                usleep(100 * 1000);
            w->ret_retry = sceLncUtilLaunchApp(w->title_id, NULL, lnc_param);
            if (w->ret_retry < 0)
                w->ret_retry = sceLncUtilLaunchApp(w->title_id, NULL, NULL);
            if (w->ret_retry >= 0) { w->ret = w->ret_retry; }
            else {
                for (int i = 0; i < 60; i++) {
                    int appid = find_running_game_app(w->title_id);
                    if (appid > 0) { w->ret = appid; break; }
                    usleep(100 * 1000);
                }
            }
        }
    }
    return 0;   // completion marker for wdg_fn_call
}

#include <sys/_iovec.h>
#include <sys/param.h>
#include <sys/uio.h>
#include <limits.h>

#define SERVER_PORT 9113
static int g_bound_port = SERVER_PORT;   // moves only when a frozen copy holds it
static uint32_t lan_ip4(void);
static bool peer_is_home(const struct sockaddr_storage *ss);
static int bind_fixed(int type, int port, uint32_t lan_ip, int backlog,
                      int fds[2], FILE *log, const char *tag);
#define BUFFER_SIZE (16 * 1024 * 1024)  // 16MB for maximum throughput - matches socket buffers
#define MAX_PATH 2048
#define DISK_WORKER_COUNT 4
#define QUEUE_MAX_SIZE 32

// Game mounting defines
#define IOVEC_ENTRY(x) { (void*)(x), (x) ? strlen(x) + 1 : 0 }
#define IOVEC_SIZE(x)  (sizeof(x) / sizeof(struct iovec))
#define GAMES_BASE_PATH "/data/etaHEN/games"

// Per-file mutex hash map to prevent corruption during parallel uploads to SAME file
// Different files can write in parallel without blocking each other
typedef struct file_mutex_entry {
    char path[MAX_PATH];
    pthread_mutex_t mutex;
    int ref_count;
    struct file_mutex_entry *next;
} file_mutex_entry_t;

static file_mutex_entry_t *g_file_mutexes = NULL;
static pthread_mutex_t g_mutex_map_lock = PTHREAD_MUTEX_INITIALIZER;

// Get or create mutex for a specific file path
pthread_mutex_t* get_file_mutex(const char *path) {
    pthread_mutex_lock(&g_mutex_map_lock);
    
    // Search for existing mutex
    file_mutex_entry_t *entry = g_file_mutexes;
    while (entry) {
        if (strcmp(entry->path, path) == 0) {
            entry->ref_count++;
            pthread_mutex_unlock(&g_mutex_map_lock);
            return &entry->mutex;
        }
        entry = entry->next;
    }
    
    // Create new mutex for this file
    entry = (file_mutex_entry_t*)malloc(sizeof(file_mutex_entry_t));
    if (!entry) {
        pthread_mutex_unlock(&g_mutex_map_lock);
        return NULL;
    }
    
    strncpy(entry->path, path, sizeof(entry->path) - 1);
    entry->path[sizeof(entry->path) - 1] = '\0';
    pthread_mutex_init(&entry->mutex, NULL);
    entry->ref_count = 1;
    entry->next = g_file_mutexes;
    g_file_mutexes = entry;
    
    pthread_mutex_unlock(&g_mutex_map_lock);
    return &entry->mutex;
}

// Release mutex reference
void release_file_mutex(const char *path) {
    pthread_mutex_lock(&g_mutex_map_lock);
    
    file_mutex_entry_t **ptr = &g_file_mutexes;
    while (*ptr) {
        if (strcmp((*ptr)->path, path) == 0) {
            (*ptr)->ref_count--;
            if ((*ptr)->ref_count == 0) {
                file_mutex_entry_t *to_free = *ptr;
                *ptr = (*ptr)->next;
                pthread_mutex_destroy(&to_free->mutex);
                free(to_free);
            }
            break;
        }
        ptr = &(*ptr)->next;
    }
    
    pthread_mutex_unlock(&g_mutex_map_lock);
}

// Protocol commands
#define CMD_PING 0x01
#define CMD_LIST_STORAGE 0x02
#define CMD_LIST_DIR 0x03
#define CMD_CREATE_DIR 0x04
#define CMD_DELETE_FILE 0x05
#define CMD_DELETE_DIR 0x06
#define CMD_RENAME 0x07
#define CMD_COPY_FILE 0x08
#define CMD_MOVE_FILE 0x09
#define CMD_CHMOD 0x0A
#define CMD_START_UPLOAD 0x10
#define CMD_UPLOAD_CHUNK 0x11
#define CMD_END_UPLOAD 0x12
#define CMD_DOWNLOAD_FILE 0x13
#define CMD_SHELL_OPEN 0x20
#define CMD_SHELL_EXEC 0x21
#define CMD_SHELL_INTERRUPT 0x22
#define CMD_SHELL_CLOSE 0x23
#define CMD_INDEX_START 0x40
#define CMD_INDEX_STATUS 0x41
#define CMD_SEARCH_INDEX 0x42
#define CMD_INDEX_CANCEL 0x43
#define CMD_MOUNT_GAMES 0x30
#define CMD_GET_FILE_INFO 0x31
#define CMD_GET_SYSTEM_INFO 0x32
#define CMD_VERIFY_FILE 0x33
#define CMD_GET_HW_INFO 0x34
#define CMD_GET_TEMPS 0x35
#define CMD_GET_RUNNING_APPS 0x36
#define CMD_KILL_APP 0x37
#define CMD_LAUNCH_BROWSER 0x38
#define CMD_GET_POWER_INFO 0x39
#define CMD_GET_GAME_LIST 0x3A
#define CMD_UNMOUNT_GAME 0x3B
#define CMD_GET_GAME_ICON 0x3C
#define CMD_GET_GAME_DETAILS 0x3D
#define CMD_GET_GAME_PIC 0x3E
#define CMD_LIST_SAVES 0x3F
#define CMD_LAUNCH_GAME 0x44
#define CMD_LIST_SCREENSHOTS 0x45
#define CMD_DELETE_SCREENSHOT 0x46
#define CMD_GET_EXTENDED_INFO 0x47
#define CMD_GET_CPU_USAGE 0x48
#define CMD_GET_MEMORY_INFO 0x49
#define CMD_GET_MODULE_LIST 0x4A

// New features
#define CMD_PKG_INSTALL 0x50        // Install PKG from path or URL
#define CMD_PKG_INSTALL_STATUS 0x51 // Get install progress
#define CMD_FAN_GET_THRESHOLD 0x52  // Get fan threshold
#define CMD_FAN_SET_THRESHOLD 0x53  // Set fan threshold
#define CMD_FAN_RESTORE_DEFAULT 0x54 // Factory fan settings
#define CMD_SAVE_SCAN 0x60          // List save FILES (per image, garlic-style)
#define CMD_SAVE_MOUNT 0x61         // Mount save image decrypted at /data/save_mnt
#define CMD_SAVE_UNMOUNT 0x62       // Unmount + write modified image back
#define CMD_SAVE_MOUNT_STATUS 0x63  // What is mounted at /data/save_mnt
#define CMD_SAVE_DELETE 0x64        // Delete save image (+ .bin companion)
#define CMD_SAVE_ICON   0x65        // "save image path" → per-save icon0.png
#define CMD_PROC_LIST 0x66          // pid|comm list of all processes
#define CMD_RESTART_UI 0x67         // Restart SceShellUI (renderer) → app.db re-read
#define CMD_SELF_UPDATE 0x68        // Stage/URL → hand new ELF to local loader
#define CMD_MEM_READ    0x69        // "pid|addr|len"      → RESP_DATA raw bytes
#define CMD_MEM_WRITE   0x6A        // "pid|addr|hexdata"  → RESP_OK written
#define CMD_MEM_REGIONS 0x6B        // "pid"               → RESP_DATA vm map lines
#define CMD_MEM_SEARCH  0x6C        // "pid|start|end|hex" → RESP_DATA match addrs
#define CMD_KLOG_READ   0x6D        // optional tail bytes  → RESP_DATA kmsg
#define CMD_MOUNT_GAME  0x6F        // "title_id" → mount a single game
#define CMD_UNMOUNT_ALL 0x6E        // unmount every mounted game
#define CMD_REPAIR_REG  0x83        // "repair:<title_id|all>" → re-run title registration

// Payload self-update: the running server pushes a newer ELF to the local
// payload loader (elfldr raw-socket protocol — identical to what the PC
// client does during deploy). The spawned instance sweeps every stale
// "payload*" process and binds the port — no explicit handoff needed.
#define SUITE_VERSION      "8.3.4"
#define SUITE_DIR          "/data/ps5suite"
#define UPDATE_STAGE_PATH  "/data/ps5suite/update.elf"
#define UPDATE_MARKER      "/data/ps5suite/update.marker"
#define UPDATE_LOADER_PORT 9021
// 0x76-0x7F reserved (was used by removed experimental pad commands)

// App Manager v2 — real per-app info, suspend/resume/kill, coredump
#define CMD_APP_LIST_V2    0x70  // "pid|appid|title|comm|apptype|cpu_x100|susp\n"
#define CMD_APP_SUSPEND    0x71  // "appid" → sceLncUtilSuspendApp
#define CMD_APP_RESUME     0x72  // "appid" → sceLncUtilResumeApp
#define CMD_APP_KILL       0x73  // "appid" → ForceKillApp, fallback KillApp
#define CMD_APP_COREDUMP   0x74  // "appid" → KickCoredumpOnlyProcMem
#define CMD_NET_INFO       0x75  // → key=value lines + if|rx|tx counters
#define CMD_NET_SPEEDTEST  0x76  // → 16MB stream, client measures link throughput
#define CMD_POWER_ACTION   0x77  // "reboot"|"shutdown" → reboot() syscall
#define CMD_USB_LIST       0x78  // → usb mount lines "path|fstype|dev|total|free"
#define CMD_PAD_INFO       0x79  // → controller info key=value + raw hex dump
#define CMD_SCREENSHOT     0x7B  // → sceScreenShotCapture (screen grab)
#define CMD_NOTIFY         0x7C  // "text" → PS5 UI notification
#define CMD_PAD_ACTION     0x7D  // "lightbar|r,g,b" | "vibrate|l,s"
#define CMD_ICC_CONTROL    0x7E  // "led|n" "buzzer|n" "buzzervol|n" "buzzermute|n" "ledcolor|b,w,o"
#define CMD_PFS_TEST       0x7F  // "pkgpath" → diagnostic pfs mount probe

// Trophy viewer (NpTrophy V2) — read-only for now: lists every registered
// trophy set and ships the raw tropconf/tropmeta JSON + TRPTITLE.DAT so the
// client can render names/tiers/timestamps.
#define CMD_TROPHY_LIST    0x80  // → RESP_DATA framed blob (see handle_trophy_list)
#define CMD_TROPHY_UNLOCK  0x82  // "unlock:<id|all>" / "lock:<id>" via trophy daemon
#define CMD_TROPHY_ICON    0x81  // "NPWR|entry.png" → RESP_DATA raw PNG bytes

// Remote Play — service enable + PIN pairing (sceRegMgr + libSceRemoteplay,
// resolved at runtime). See the REMOTE PLAY section above handle_remoteplay.
#define CMD_REMOTEPLAY     0x84  // "status|enable|disable|enableuser|disableuser|pin|poll|cancel"
#define CMD_TROPHY_BACKUP  0x85  // "snap:<npwr>" | "list:<npwr>" | "restore:<npwr>:<uid>:<ts>"
#define CMD_TROPHY_PLAN    0x86  // (removed — was "plan:<npwr>" for the abandoned native unlocker)
#define CMD_APP_INSTALL    0x87  // (removed — was "appinstall:<title_id>" for the abandoned native unlocker)
#define CMD_SL_CODE        0x88  // "get" | "set:XXXXXXXX" — view/change the Suite Link code
#define CMD_TROPHY_DATE    0x89  // "<npwr>:<uid>:<id>=<unix>,..." → new unlock dates
#define CMD_TROPHY_PS4     0x8A  // "list" | "unlock:<id>" — the running PS4 game
#define CMD_VPAD           0x8B  // extra players: see vpad.h

#define CMD_SHUTDOWN 0xFF

// Suite Link link-code get/set — implemented in suite_link.c (included below).
const char *sl_get_code(void);
const char *sl_get_key(void);
void sl_gate_run(int sock, uint8_t first);
int sl_set_code(const char *code);
int sl_set_link(const char *code_and_key);   // "CODE:KEY"

// Check whether the peer address of a connected socket is a loopback one.
// Used to gate the CMD_SHUTDOWN kill switch to the console itself.
static bool is_local_connection(int sock) {
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getpeername(sock, (struct sockaddr*)&ss, &slen) != 0)
        return false;
    if (ss.ss_family == AF_INET) {
        struct sockaddr_in *in4 = (struct sockaddr_in*)&ss;
        uint32_t addr = ntohl(in4->sin_addr.s_addr);
        return (addr >> 24) == 127;  // 127.0.0.0/8
    }
    if (ss.ss_family == AF_INET6) {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6*)&ss;
        return IN6_IS_ADDR_LOOPBACK(&in6->sin6_addr);
    }
    return false;
}

// Forward declaration
void send_progress_message(const char *msg);
static void payload_restore_privileges(void);   // defined in main() section

// Mount-run dedup table. v7.2.5: flat array + atomics ONLY — the previous
// pthread_mutex + linked list faulted inside pthread_mutex_lock (SIGBUS on a
// dangling libkernel mutex-object pointer left by an exited detached thread).
// The only writer is the serialized mount worker (g_mount_running), so plain
// atomic publishes are sufficient; readers just need a consistent count.
#define MOUNTED_IDS_MAX 512
static char g_mounted_ids_flat[MOUNTED_IDS_MAX][10];
static volatile int g_mounted_count = 0;
// Remount-pass healing: how many already-mounted titles were missing their
// app.db row and got re-registered this run. Drives the UI refresh gate so
// a pure "already mounted" Mount click never bounces the home screen.
static int g_healed_registrations = 0;
// Set whenever a registration change went through DIRECT app.db writes —
// the only path that leaves SceShellUI unaware (needs a renderer bounce).
// Daemon-path changes (ShellCore bridge register / AppUnInstall) notify the
// UI themselves and never set this.
static volatile int g_ui_dirty = 0;
// In-flight async unregister workers — refresh decisions wait for them.
static volatile int g_unreg_pending = 0;

// ============================================================================
// GLOBAL STATE GUARDS (shared progress socket + counters)
// ============================================================================

// The background delete/mount threads report progress over the socket of the
// client that started them. g_client_sock is guarded by g_progress_mutex and
// ownership is transferred with claim/release so a recycled fd is never
// written to by a stale thread.
static int g_client_sock = 0;
static pthread_mutex_t g_progress_mutex = PTHREAD_MUTEX_INITIALIZER;
static void progress_socket_set(int sock) {
    pthread_mutex_lock(&g_progress_mutex);
    g_client_sock = sock;
    pthread_mutex_unlock(&g_progress_mutex);
}

static void progress_socket_clear(int sock) {
    pthread_mutex_lock(&g_progress_mutex);
    if (g_client_sock == sock) g_client_sock = 0;
    pthread_mutex_unlock(&g_progress_mutex);
}

// (RESP_* response codes are defined near the top of the file — needed by
// the early PKG-install/fan handlers)

// Kernel notification request — 3120-byte buffer, message at offset 45.
// When byte 44 (use_icon_uri) is set, the URI at offset 1069 supplies the
// icon, e.g. "cxml://psnotification/tex_icon_system" (PS4-Notify layout).
typedef struct notify_request {
    int32_t type;             // 0x00 = 0
    int32_t unk1[3];          // 0x04..0x0F
    int32_t target_id;        // 0x10 = -1 → all users
    int32_t unk2[5];          // 0x14..0x27
    int32_t unk3;             // 0x28 = 0
    uint8_t use_icon_uri;     // 0x2C
    char    message[3075];    // 0x2D — icon URI goes at absolute offset 1069
} notify_request_t;

int sceKernelSendNotificationRequest(int, notify_request_t*, size_t, int);

// Supported game paths - internal storage dirs. External drives are
// enumerated dynamically at scan time via collect_storage_roots() — games
// may sit at the drive root or inside ANY first-level folder (games/,
// homebrew/, dumps/, ...), not just the conventional games/ subdir.
static const char* GAME_SCAN_PATHS[] = {
    "/data/etaHEN/games",    // Internal etaHEN storage
    "/data/homebrew",        // Native homebrew apps (homebrew.page catalog)
};
#define NUM_GAME_SCAN_PATHS (sizeof(GAME_SCAN_PATHS) / sizeof(GAME_SCAN_PATHS[0]))

// Mounted external storage roots (/mnt/usb*, /mnt/ext*), filled by
// collect_storage_roots() on each scan/list request.
#define STORAGE_ROOT_MAX 16
static int collect_storage_roots(char roots[][PATH_MAX], int max) {
    int count = 0;
    struct statfs *mnt = NULL;
    int n = getfsstat(NULL, 0, MNT_NOWAIT);
    if (n <= 0) return 0;
    mnt = malloc((size_t)n * sizeof(*mnt));
    if (!mnt) return 0;
    if (getfsstat(mnt, (long)(n * sizeof(*mnt)), MNT_NOWAIT) > 0) {
        for (int i = 0; i < n && count < max; i++) {
            const char *on = mnt[i].f_mntonname;
            if (strncmp(on, "/mnt/", 5) != 0) continue;
            const char *base = on + 5;
            if (strchr(base, '/') != NULL) continue;   // sandbox nullfs mirrors
            if (strncmp(base, "usb", 3) != 0 && strncmp(base, "ext", 3) != 0)
                continue;
            int dup = 0;
            for (int j = 0; j < count; j++)
                if (!strcmp(roots[j], on)) { dup = 1; break; }
            if (dup) continue;
            snprintf(roots[count], PATH_MAX, "%s", on);
            count++;
        }
    }
    free(mnt);
    return count;
}

// A dir is treated as a game only when it actually looks like a dumped
// game (contains sce_sys/) — random drive folders are silently skipped
// instead of producing bogus "Failed" counts.
static int dir_has_sce_sys(const char *path) {
    char p[PATH_MAX];
    struct stat st;
    snprintf(p, sizeof(p), "%s/sce_sys", path);
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

// Track mounted title IDs in a dynamically sized list (title IDs are always
// 9 chars + NUL, so no need for a fixed 256x12 array).
static int is_duplicate_title(const char* title_id) {
    int n = __atomic_load_n(&g_mounted_count, __ATOMIC_SEQ_CST);
    if (n > MOUNTED_IDS_MAX) n = MOUNTED_IDS_MAX;
    for (int i = 0; i < n; i++) {
        if (strncmp(g_mounted_ids_flat[i], title_id, 10) == 0)
            return 1;
    }
    return 0;
}

static void track_mounted_title(const char* title_id) {
    int i = __atomic_load_n(&g_mounted_count, __ATOMIC_SEQ_CST);
    if (i >= MOUNTED_IDS_MAX) return;
    snprintf(g_mounted_ids_flat[i], 10, "%s", title_id);
    __atomic_store_n(&g_mounted_count, i + 1, __ATOMIC_SEQ_CST);
}

void send_notification_ex(const char *msg, const char *icon_uri) {
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    req.target_id = -1;
    strncpy(req.message, msg, sizeof(req.message) - 1);
    if (icon_uri) {
        req.use_icon_uri = 1;
        // icon URI lives at absolute offset 1069 (inside the message region)
        strncpy(req.message + (1069 - 45), icon_uri,
                sizeof(req.message) - (1069 - 45) - 1);
    }
    dbg_log("notify> kernel call\n");
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
    dbg_log("notify< ok\n");
}

void send_notification(const char *msg) {
    send_notification_ex(msg, NULL);
}

// ============================================================================
// Rich system notifications (the "pretty" right-side banner, etaHEN-style)
// ============================================================================
//
// sceKernelSendNotificationRequest only produces the small "Debug:" toast on
// the left. The nice banner is sceNotificationSend(userId, isLogged, json)
// from libSceNotification — resolved at RUNTIME so the ELF never depends on
// the module being present. Falls back to the debug toast when unavailable.

#include "icon_data.h"   // g_ps_icon_png / g_ps_icon_png_len (PS-symbols logo)

// Notification icons resolve under /user/data — the notification daemon
// cannot read /data (proven working path from the JB notification archive).
#define SUITE_ICON_DIR  "/user/data/notifi"
// NOTE: the notification daemon caches icons by URL — bump the filename when
// the icon changes or the old image keeps showing from cache.
#define SUITE_ICON_PATH "/user/data/notifi/ps5suite_logo.png"
#define SCE_NOTIF_SYSTEM_USER 0xFE

static int (*g_sceNotificationSend)(int, int, const char*);
static int g_notif_tried = 0;

static void resolve_sce_notif(void) {
    if (g_notif_tried) return;
    g_notif_tried = 1;
    static const char *paths[] = {
        "libSceNotification.sprx",
        "/system/common/lib/libSceNotification.sprx",
        "/system/vsh/libSceNotification.sprx",
        "/preinst2/common/lib/libSceNotification.sprx",
        "/preinst2/vsh/libSceNotification.sprx",
        NULL
    };
    for (int i = 0; paths[i]; i++) {
        void *h = dlopen(paths[i], RTLD_NOW | RTLD_GLOBAL);
        if (h) {
            g_sceNotificationSend = (int (*)(int,int,const char*))
                dlsym(h, "sceNotificationSend");
            if (g_sceNotificationSend) return;
        }
    }
    // kernel_dynlib fallback (module may be loaded under another context)
    uint32_t mod = 0;
    if (krpc_dynlib_handle(getpid(), "libSceNotification.sprx", &mod) == 0 && mod) {
        char nid[12];
        nid_encode("sceNotificationSend", nid);
        void *vp = krpc_resolve_sym(getpid(), mod, nid);
        if (vp) g_sceNotificationSend = (int (*)(int,int,const char*))vp;
    }
}

// Drop the embedded suite icon to /data so the notification service can
// reach it by file URL (rewritten each boot — it's ~700 bytes).
static void install_suite_icon(void) {
    mkdir(SUITE_ICON_DIR, 0755);
    FILE *f = fopen(SUITE_ICON_PATH, "wb");
    if (f) { fwrite(g_ps_icon_png, 1, g_ps_icon_png_len, f); fclose(f); }
}

// ---- Home-screen tile → embedded Web UI ------------------------------------
// Payload Manager style: an "app launcher" shortcut — just param.json +
// icon0.png under /user/app/<id>/sce_sys, NO eboot.bin. The param's
// applicationCategoryType=0x10000 marks it an app launcher and deeplinkUri
// points at our embedded web UI, so tapping the tile opens the browser to
// http://127.0.0.1:<webui> — the live menu. register_title() (daemon IPC)
// registers it → the home screen notifies itself (tile appears, no UI kill).
#define WEBUI_TILE_DIR   "/user/app/PSUI00001"
#define WEBUI_TILE_TITLE "PSUI00001"
static void install_webui_tile(int port) {
    struct stat _ts;
    if (stat("/data/ps5suite_notile", &_ts) == 0) return;
    mkdir(WEBUI_TILE_DIR, 0755);
    mkdir(WEBUI_TILE_DIR "/sce_sys", 0755);
    char param_json[512];
    snprintf(param_json, sizeof(param_json),
        "{\"titleId\":\"" WEBUI_TILE_TITLE "\","
        "\"applicationCategoryType\":65536,"
        "\"deeplinkUri\":\"http://127.0.0.1:%d/\","
        "\"localizedParameters\":{\"defaultLanguage\":\"en-US\","
        "\"en-US\":{\"titleName\":\"PS5 Suite\"}}}", port);
    FILE *f = fopen(WEBUI_TILE_DIR "/sce_sys/param.json", "w");
    if (f) { fputs(param_json, f); fclose(f); }
    f = fopen(WEBUI_TILE_DIR "/sce_sys/icon0.png", "wb");
    if (f) { fwrite(g_ps_icon_png, 1, g_ps_icon_png_len, f); fclose(f); }
    if (register_title(WEBUI_TILE_TITLE, WEBUI_TILE_DIR) != 0)
        appdb_direct_register(WEBUI_TILE_TITLE, WEBUI_TILE_DIR);   // fallback
}

void send_notification_pretty(const char *body, const char *sub) {
    resolve_sce_notif();
    char fallback[256];
    if (!g_sceNotificationSend) {
        snprintf(fallback, sizeof(fallback), "%s\n%s", body, sub);
        send_notification(fallback);
        return;
    }
    time_t now = time(NULL);
    struct tm tmv;
    gmtime_r(&now, &tmv);
    char ts[40];
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S.000Z", &tmv);
    char json[2048];
    snprintf(json, sizeof(json),
        "{\"rawData\":{"
        "\"viewTemplateType\":\"InteractiveToastTemplateB\","
        "\"channelType\":\"Downloads\","
        "\"useCaseId\":\"IDC\","
        "\"toastOverwriteType\":\"No\","
        "\"isImmediate\":true,"
        "\"priority\":100,"
        "\"viewData\":{"
        "\"icon\":{\"type\":\"Url\",\"parameters\":{\"url\":\"%s\",\"iconSize\":\"Square\"}},"
        "\"message\":{\"body\":\"%s\"},"
        "\"subMessage\":{\"body\":\"%s\"}"
        "},"
        "\"platformViews\":{\"previewDisabled\":{\"viewData\":{"
        "\"icon\":{\"type\":\"Url\",\"parameters\":{\"url\":\"%s\",\"iconSize\":\"Square\"}},"
        "\"message\":{\"body\":\"%s\"}"
        "}}}"
        "},"
        "\"createdDateTime\":\"%s\","
        "\"localNotificationId\":\"%ld\"}",
        SUITE_ICON_PATH, body, sub, SUITE_ICON_PATH, body, ts, (long)now);
    if (g_sceNotificationSend(SCE_NOTIF_SYSTEM_USER, 1, json) != 0) {
        snprintf(fallback, sizeof(fallback), "%s\n%s", body, sub);
        send_notification(fallback);
    }
}

// ============================================================================
// GAME MOUNTING FUNCTIONS
// ============================================================================

// Kernel mount/unmount can BLOCK indefinitely on busy vnodes (e.g. a game
// running from the mount) — every nmount/unmount call below runs under the
// watchdog so a busy kernel object can never freeze a client session.
// (wdg_call4 is defined in the OPTIONAL SYSTEM APIs section near the top.)
static int mount_nullfs(const char* src, const char* dst) {
    struct iovec iov[] = {
        IOVEC_ENTRY("fstype"), IOVEC_ENTRY("nullfs"),
        IOVEC_ENTRY("from"),   IOVEC_ENTRY(src),
        IOVEC_ENTRY("fspath"), IOVEC_ENTRY(dst),
    };
    int rc = wdg_fn_call((void *)nmount, iov, (void *)(long)IOVEC_SIZE(iov), (void *)(long)0, NULL, 5000);
    if (rc == -2) { errno = EBUSY; return -1; }   // timed out — treat as busy
    return rc;
}

// Watchdog-guarded unmount: normal first, forced as fallback, never blocks.
static int unmount_guarded(const char* path, int flags) {
    int rc = wdg_fn_call((void *)unmount, (void *)path, (void *)(long)flags, NULL, NULL, 5000);
    if (rc == -2) { errno = EBUSY; return -1; }   // timed out — treat as busy
    return rc;
}

// Watchdog-guarded unlink/rmdir: on a busy vnode (e.g. ShellCore holding an
// appmeta icon open) unlink() can BLOCK forever inside the kernel — an
// unguarded rmdir_recursive would hang the whole unmount handler. With the
// guard, a stuck call is abandoned after 5s and we move on.
static int unlink_guarded(const char *path) {
    int rc = wdg_fn_call((void *)unlink, (void *)path, NULL, NULL, NULL, 2000);
    if (rc == -2) { errno = EBUSY; return -1; }   // timed out — worker detached
    return rc;
}

static int rmdir_guarded(const char *path) {
    int rc = wdg_fn_call((void *)rmdir, (void *)path, NULL, NULL, NULL, 2000);
    if (rc == -2) { errno = EBUSY; return -1; }
    return rc;
}

static int is_mounted(const char* path) {
    struct statfs sfs;
    if (statfs(path, &sfs) != 0)
        return 0;
    if (strcmp(sfs.f_mntonname, path) != 0)
        return 0;                       // path is not itself a mountpoint
    return strcmp(sfs.f_fstypename, "nullfs") == 0 ||
           strcmp(sfs.f_fstypename, "unionfs") == 0;   // backport overlay sits on top
}

// A mount stack (nullfs + optional unionfs backport) needs one unmount per
// layer — umount() only pops the top. Loop until nothing stacked remains.
static int unmount_stack_guarded(const char* path) {
    int rc = 0;
    for (int i = 0; i < 4 && is_mounted(path); i++) {
        if (unmount_guarded(path, 0) != 0 &&
            unmount_guarded(path, MNT_FORCE) != 0) {
            rc = -1;
            break;                      // stuck on a busy vnode — stop hammering
        }
    }
    return rc;
}

// unionfs backport overlay — ShadowMount-compatible layout: patched files in
// <scan_root>/backports/<TITLE_ID>[-whatever] transparently cover the mounted
// game's files at /system_ex/app/<TID>. copymode=transparent lets the lower
// (game) layer supply anything the overlay doesn't override.
static int mount_unionfs_overlay(const char* src, const char* dst) {
    struct statfs sfs;
    int ro = (statfs(dst, &sfs) == 0 && (sfs.f_flags & MNT_RDONLY));
    struct iovec iov[] = {
        IOVEC_ENTRY("fstype"),   IOVEC_ENTRY("unionfs"),
        IOVEC_ENTRY("from"),     IOVEC_ENTRY(src),
        IOVEC_ENTRY("fspath"),   IOVEC_ENTRY(dst),
        IOVEC_ENTRY("copymode"), IOVEC_ENTRY("transparent"),
        IOVEC_ENTRY("noatime"),  IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("fnodup"),   IOVEC_ENTRY(NULL),
    };
    int rc = wdg_fn_call((void *)nmount, iov, (void *)(long)IOVEC_SIZE(iov),
                         (void *)(long)ro, NULL, 5000);
    if (rc == -2) { errno = EBUSY; return -1; }
    return rc;
}

// Resolve <scan_root>/backports/<title_id>[*] — the alphabetically first dir
// whose name starts with the title id (same rule as ShadowMount: exact name
// wins, otherwise e.g. PPSA01234-backport). Returns 1 + fills `out`.
static int resolve_backport_dir(const char* scan_root, const char* title_id,
                                char* out, size_t out_sz) {
    out[0] = 0;
    if (!scan_root || !*scan_root || !title_id || !*title_id) return 0;
    char root[PATH_MAX];
    snprintf(root, sizeof(root), "%s/backports", scan_root);
    DIR* d = opendir(root);
    if (!d) return 0;
    size_t tid_len = strlen(title_id);
    struct dirent* e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (strncmp(e->d_name, title_id, tid_len) != 0) continue;
        char cand[PATH_MAX];
        snprintf(cand, sizeof(cand), "%s/%s", root, e->d_name);
        struct stat st;
        if (stat(cand, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        // Skip empty dirs: this kernel's unionfs does not merge readdir
        // (listings read empty) so an empty overlay would only hide the
        // game's directory listing without adding any patched files.
        DIR* inner = opendir(cand);
        if (!inner) continue;
        int has_files = 0;
        struct dirent* ie;
        while ((ie = readdir(inner)) != NULL)
            if (ie->d_name[0] != '.') { has_files = 1; break; }
        closedir(inner);
        if (!has_files) continue;
        if (!out[0] || strcmp(e->d_name, strrchr(out, '/') + 1) < 0)
            snprintf(out, out_sz, "%s", cand);
    }
    closedir(d);
    return out[0] != 0;
}

// ============================================================================
// GAME IMAGE MOUNTING (.ffpkg / .exfat) — virtual-disk flow:
// the image file is attached as a virtual block device through /dev/lvdctl,
// nmount'ed as ufs/exfatfs under /mnt/suitemnt/<name>, and the mount point is
// then fed to process_game() — the rest of the pipeline (nullfs into
// /system_ex/app, sce_sys staging, registration, mount.lnk) is identical to
// folder dumps. mount_img.lnk inside /user/app/<TID> records the backing
// image file + device node so unmount can release the virtual disk again.
// ============================================================================
#define SUITE_IMG_MOUNT_BASE "/mnt/suitemnt"
#define SUITE_LVD_CTRL       "/dev/lvdctl"
#define SUITE_LVD_ATTACH_V0  0xC0286D00u
#define SUITE_LVD_DETACH     0xC0286D01u

// LVD attach parameters: SAVE_DATA profile for internal-storage images
// (/data, /user), legacy SINGLE/DOWNLOAD_DATA profiles for external media.
#define SUITE_LVD_SECTOR_UFS    4096u
#define SUITE_LVD_SECTOR_EXFAT  512u
#define SUITE_LVD_SEC2_IMAGE_IO 0x10000u
#define SUITE_LVD_IMG_SINGLE    0
#define SUITE_LVD_IMG_SAVE_DATA 5
#define SUITE_LVD_IMG_DOWNLOAD  7
#define SUITE_LVD_IMG_PFS_INNER 8
#define SUITE_LVD_IMG_PFS_OUTER 9

typedef struct {
    uint16_t source_type;    // 1 = file, 2 = special/device
    uint16_t flags;          // 1 = no bitmap file
    uint32_t reserved0;
    const char *path;
    uint64_t offset;
    uint64_t size;
    const char *bitmap_path;
    uint64_t bitmap_offset;
    uint64_t bitmap_size;
} suite_lvd_layer_t;

typedef struct {
    uint32_t io_version;
    int32_t  device_id;      // in: -1 auto; out: created lvd unit
    uint32_t sector_size;
    uint32_t secondary_unit;
    uint16_t flags;
    uint16_t image_type;
    uint32_t layer_count;
    uint64_t device_size;
    suite_lvd_layer_t *layers_ptr;
} suite_lvd_attach_t;

typedef struct {
    uint32_t reserved0;
    int32_t  device_id;
    uint8_t  reserved[0x20];
} suite_lvd_detach_t;

#define SUITE_IMG_UFS        1   // .ffpkg
#define SUITE_IMG_EXFAT      2   // .exfat
#define SUITE_IMG_PFS        3   // .ffpfs
#define SUITE_IMG_PFSC       4   // .ffpfsc: a PFS that holds the game
#define SUITE_IMG_PFS_INNER  5   // a PFS found inside such a container

// kind of image by file name, 0 = not an image
static int suite_img_fs_type(const char *name) {
    const char *dot = name ? strrchr(name, '.') : NULL;
    if (!dot) return 0;
    if (!strcasecmp(dot, ".ffpkg")) return SUITE_IMG_UFS;
    if (!strcasecmp(dot, ".exfat")) return SUITE_IMG_EXFAT;
    if (!strcasecmp(dot, ".ffpfs")) return SUITE_IMG_PFS;
    if (!strcasecmp(dot, ".ffpfsc")) return SUITE_IMG_PFSC;
    return 0;
}

// the folder of this name on external drives holds games one level further down
static int is_games_dir_of_loader(const char *path) {
    static const char tail[] = "/etaHEN/games";
    size_t n = strlen(path), t = sizeof(tail) - 1;
    return n > t && !strcasecmp(path + n - t, tail);
}

static uint32_t suite_fnv1a32(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

// Deterministic mount point: the same image always lands on the same path,
// so a remount after reboot/re-scan produces the same mount.lnk target.
static void suite_img_mount_point(const char *img_path, char *out, size_t out_sz) {
    const char *base = strrchr(img_path, '/');
    base = base ? base + 1 : img_path;
    char stem[160];
    snprintf(stem, sizeof(stem), "%s", base);
    char *dot = strrchr(stem, '.');
    if (dot) *dot = '\0';
    // The kernel refuses a mount path of MNAMELEN characters or more. Left for
    // the name: minus "<base>/", "_<8 hex>", and ".c" of a container mount.
    size_t room = MNAMELEN - 1 - strlen(SUITE_IMG_MOUNT_BASE "/") - 9;
    if (suite_img_fs_type(img_path) == SUITE_IMG_PFSC) room -= 2;
    if (strlen(stem) > room) stem[room] = '\0';
    snprintf(out, out_sz, "%s/%s_%08x", SUITE_IMG_MOUNT_BASE, stem,
             suite_fnv1a32(img_path));
}

static int suite_lvd_attach(const char *img_path, uint64_t file_size,
                            uint64_t img_offset, int fs,
                            int *unit_out, char *dev_out, size_t dev_sz) {
    int fd = open(SUITE_LVD_CTRL, O_RDWR);
    if (fd < 0) return -1;

    int legacy = strncmp(img_path, "/data", 5) != 0 &&
                 strncmp(img_path, "/user", 5) != 0;

    suite_lvd_layer_t layer;
    memset(&layer, 0, sizeof(layer));
    struct stat fst;
    layer.source_type =
        (stat(img_path, &fst) == 0 &&
         (S_ISCHR(fst.st_mode) || S_ISBLK(fst.st_mode))) ? 2 : 1;
    layer.flags  = 1;                        // no bitmap
    layer.path   = img_path;
    layer.offset = img_offset;               // 0 normally; FIH img_off for .pkg
    layer.size   = file_size;

    uint32_t sector = (fs == SUITE_IMG_EXFAT) ? SUITE_LVD_SECTOR_EXFAT
                                              : SUITE_LVD_SECTOR_UFS;   // PFS too
    int plain_sec2 = fs == SUITE_IMG_PFSC || fs == SUITE_IMG_PFS_INNER ||
                     (legacy && fs != SUITE_IMG_EXFAT);
    uint32_t sec2 = plain_sec2 ? sector
                    : (SUITE_LVD_SEC2_IMAGE_IO % sector == 0
                       ? SUITE_LVD_SEC2_IMAGE_IO : sector);

    // Always attach read-only — game images are never written. Raw flags
    // SINGLE_RO=0x9 / DD_RO=0xD normalized into the kernel-facing bits.
    uint16_t raw = (legacy && fs == 1) ? 0x000D : 0x0009;
    uint16_t flags = 0x0004 | (uint16_t)(raw & 0x8000u);
    if (raw & 0x1) flags |= 0x08;            // RO variant
    if (raw & 0x2) flags |= 0x80;            // inner profile
    if (raw & 0x4) flags |= 0x02;            // download-data profile
    if (raw & 0x8) flags |= 0x10;            // single-save profile

    uint16_t image_type = legacy ? (fs == 1 ? SUITE_LVD_IMG_DOWNLOAD
                                            : SUITE_LVD_IMG_SINGLE)
                                 : SUITE_LVD_IMG_SAVE_DATA;
    if (fs == SUITE_IMG_PFS)            image_type = SUITE_LVD_IMG_SAVE_DATA;
    else if (fs == SUITE_IMG_PFSC)      image_type = SUITE_LVD_IMG_PFS_OUTER;
    else if (fs == SUITE_IMG_PFS_INNER) image_type = SUITE_LVD_IMG_PFS_INNER;

    suite_lvd_attach_t req;
    memset(&req, 0, sizeof(req));
    req.io_version     = 0;
    req.device_id      = -1;
    req.sector_size    = sector;
    req.secondary_unit = sec2;
    req.flags          = flags;
    req.image_type     = image_type;
    req.layer_count    = 1;
    req.device_size    = file_size;
    req.layers_ptr     = &layer;

    int rc = wdg_fn_call((void *)ioctl, (void *)(long)fd,
                         (void *)(long)SUITE_LVD_ATTACH_V0, &req, NULL, 15000);
    int saved = errno;
    close(fd);
    if (rc != 0 || req.device_id < 0) { errno = saved ? saved : EIO; return -1; }
    *unit_out = req.device_id;
    snprintf(dev_out, dev_sz, "/dev/lvd%d", req.device_id);
    // The device node can lag behind the ioctl. On timeout nmount still runs
    // and reports the real error.
    for (int i = 0; i < 50 && access(dev_out, F_OK) != 0; i++)
        usleep(100 * 1000);
    return 0;
}

static int suite_lvd_detach_unit(int unit) {
    if (unit < 0) return -1;
    int fd = open(SUITE_LVD_CTRL, O_RDWR);
    if (fd < 0) return -1;
    suite_lvd_detach_t req;
    memset(&req, 0, sizeof(req));
    req.device_id = unit;
    int rc = wdg_fn_call((void *)ioctl, (void *)(long)fd,
                         (void *)(long)SUITE_LVD_DETACH, &req, NULL, 15000);
    int saved = errno;
    close(fd);
    if (rc != 0) { errno = saved; return -1; }
    return 0;
}

static int suite_img_nmount(const char *devname, const char *mntpt, int fs) {
    char errmsg[256];
    memset(errmsg, 0, sizeof(errmsg));
    struct iovec iov_ufs[] = {
        IOVEC_ENTRY("fstype"),      IOVEC_ENTRY("ufs"),
        IOVEC_ENTRY("from"),        IOVEC_ENTRY(devname),
        IOVEC_ENTRY("fspath"),      IOVEC_ENTRY(mntpt),
        IOVEC_ENTRY("budgetid"),    IOVEC_ENTRY("game"),
        IOVEC_ENTRY("async"),       IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("noatime"),     IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("automounted"), IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("errmsg"),      { (void *)errmsg, sizeof(errmsg) },
    };
    struct iovec iov_exfat[] = {
        IOVEC_ENTRY("from"),        IOVEC_ENTRY(devname),
        IOVEC_ENTRY("fspath"),      IOVEC_ENTRY(mntpt),
        IOVEC_ENTRY("fstype"),      IOVEC_ENTRY("exfatfs"),
        IOVEC_ENTRY("budgetid"),    IOVEC_ENTRY("game"),
        IOVEC_ENTRY("large"),       IOVEC_ENTRY("yes"),
        IOVEC_ENTRY("timezone"),    IOVEC_ENTRY("static"),
        IOVEC_ENTRY("async"),       IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("noatime"),     IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("ignoreacl"),   IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("automounted"), IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("errmsg"),      { (void *)errmsg, sizeof(errmsg) },
    };
    static const char zero_key[] =
        "0000000000000000000000000000000000000000000000000000000000000000";
    struct iovec iov_pfs[] = {
        IOVEC_ENTRY("from"),        IOVEC_ENTRY(devname),
        IOVEC_ENTRY("fspath"),      IOVEC_ENTRY(mntpt),
        IOVEC_ENTRY("fstype"),      IOVEC_ENTRY("pfs"),
        IOVEC_ENTRY("sigverify"),   IOVEC_ENTRY("0"),
        IOVEC_ENTRY("mkeymode"),    IOVEC_ENTRY("AC"),
        IOVEC_ENTRY("budgetid"),    IOVEC_ENTRY("game"),
        IOVEC_ENTRY("playgo"),      IOVEC_ENTRY("0"),
        IOVEC_ENTRY("disc"),        IOVEC_ENTRY("0"),
        IOVEC_ENTRY("ekpfs"),       IOVEC_ENTRY(zero_key),
        IOVEC_ENTRY("async"),       IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("noatime"),     IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("automounted"), IOVEC_ENTRY(NULL),
        IOVEC_ENTRY("errmsg"),      { (void *)errmsg, sizeof(errmsg) },
    };
    struct iovec *iov = (fs == SUITE_IMG_UFS) ? iov_ufs
                        : (fs == SUITE_IMG_EXFAT) ? iov_exfat : iov_pfs;
    int iovlen = (fs == SUITE_IMG_UFS) ? (int)IOVEC_SIZE(iov_ufs)
                 : (fs == SUITE_IMG_EXFAT) ? (int)IOVEC_SIZE(iov_exfat)
                                           : (int)IOVEC_SIZE(iov_pfs);
    int rc = wdg_fn_call((void *)nmount, iov, (void *)(long)iovlen,
                         (void *)(long)MNT_RDONLY, NULL, 15000);
    if (rc == -2) errno = EBUSY;
    if (rc != 0 && errmsg[0]) {
        dbg_log("img nmount errmsg: ");
        dbg_log(errmsg);
        dbg_log("\n");
    }
    return (rc == 0) ? 0 : -1;
}

static int suite_is_mount_point(const char *p) {
    struct statfs sfs;
    return statfs(p, &sfs) == 0 && !strcmp(sfs.f_mntonname, p);
}

// Only I/O-class errors count: a transient failure (no memory, no descriptors)
// must never tear down a healthy mount under a running game.
static int suite_image_mount_dead(const char *mntpt) {
    int err = 0;
    DIR *d = opendir(mntpt);
    if (!d) {
        err = errno;
    } else {
        errno = 0;
        if (!readdir(d)) err = errno;
        closedir(d);
    }
    return err == EIO || err == ENXIO || err == ENODEV || err == ESTALE;
}

static int suite_image_release(const char *mntpt, const char *devname);

// Drop the titles stacked on a dead image mount, then the image itself.
// Returns 0 once the mount point is free for a fresh attach.
static int suite_image_drop_dead(const char *mntpt, const char *devname) {
    DIR *d = opendir("/user/app");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char lnk[PATH_MAX], target[PATH_MAX] = {};
            snprintf(lnk, sizeof(lnk), "/user/app/%s/mount.lnk", e->d_name);
            FILE *f = fopen(lnk, "r");
            if (!f) continue;
            if (fgets(target, sizeof(target), f))
                target[strcspn(target, "\r\n")] = '\0';
            fclose(f);
            if (strcmp(target, mntpt) != 0) continue;
            char sys_app[PATH_MAX];
            snprintf(sys_app, sizeof(sys_app), "/system_ex/app/%s", e->d_name);
            unmount_stack_guarded(sys_app);
        }
        closedir(d);
    }
    if (unmount_guarded(mntpt, 0) != 0 && unmount_guarded(mntpt, MNT_FORCE) != 0)
        return -1;                          // still busy — keep the device attached
    suite_image_release(mntpt, devname);
    return 0;
}

#define SUITE_IMG_SETTLE_SECS 10

// An image still being copied keeps changing; attaching it now would expose a
// truncated filesystem. A timestamp in the future counts as settled.
static int suite_image_still_changing(const struct stat *st) {
    time_t last = st->st_mtime > st->st_ctime ? st->st_mtime : st->st_ctime;
    double age = difftime(time(NULL), last);
    return age >= 0 && age < SUITE_IMG_SETTLE_SECS;
}

// One file -> virtual disk -> filesystem on mntpt. Returns 0 or -1.
static int suite_image_attach(const char *img_path, uint64_t size, int fs,
                              const char *mntpt, char *dev_out, size_t dev_sz,
                              int *unit_out) {
    int unit = -1;
    char dev[64];
    if (suite_lvd_attach(img_path, size, 0, fs, &unit, dev, sizeof(dev)) != 0)
        return -1;

    mkdir(SUITE_IMG_MOUNT_BASE, 0755);
    mkdir(mntpt, 0755);
    if (suite_img_nmount(dev, mntpt, fs) != 0) {
        suite_lvd_detach_unit(unit);
        rmdir(mntpt);
        return -1;
    }
    *unit_out = unit;
    snprintf(dev_out, dev_sz, "%s", dev);
    return 0;
}

// What a container holds: the game folder itself (returns 1) or the image
// with the game (returns 2, its kind in *inner_fs). 0 = neither.
static int suite_container_find(const char *dir, int depth, char *out,
                                size_t out_sz, int *inner_fs) {
    if (dir_has_sce_sys(dir)) { snprintf(out, out_sz, "%s", dir); return 1; }
    struct stat st;
    snprintf(out, out_sz, "%s/pfs_image.dat", dir);
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) {
        *inner_fs = SUITE_IMG_PFS_INNER;
        return 2;
    }
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (stat(p, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            int k = suite_img_fs_type(e->d_name);
            if (!k || k == SUITE_IMG_PFSC) continue;
            *inner_fs = (k == SUITE_IMG_PFS) ? SUITE_IMG_PFS_INNER : k;
            snprintf(out, out_sz, "%s", p);
            found = 2;
        } else if (S_ISDIR(st.st_mode) && depth < 1) {
            found = suite_container_find(p, depth + 1, out, out_sz, inner_fs);
        }
    }
    closedir(d);
    return found;
}

// A container mounts on "<base>.c"; the image inside it mounts on <base>.
// Same return values as suite_image_mount().
static int suite_container_mount(const char *img_path, const char *base,
                                 char *mntpt_out, size_t mntpt_sz,
                                 char *dev_out, size_t dev_sz, int *unit_out) {
    char outer[PATH_MAX];
    snprintf(outer, sizeof(outer), "%s.c", base);
    struct statfs sfs;
    *unit_out = -1;

    if (suite_is_mount_point(base) && statfs(base, &sfs) == 0) {
        snprintf(mntpt_out, mntpt_sz, "%s", base);
        snprintf(dev_out, dev_sz, "%s", sfs.f_mntfromname);
        if (!suite_image_mount_dead(base)) return 1;
        dbg_log("img mount unreadable, reattaching\n");
        if (suite_image_drop_dead(base, dev_out) != 0) return -1;
    }
    if (suite_is_mount_point(outer) && suite_image_mount_dead(outer)) {
        dbg_log("img container unreadable, reattaching\n");
        if (suite_image_drop_dead(outer, NULL) != 0) return -1;
    }

    char outer_dev[64] = {};
    int outer_unit = -1, fresh = 0;
    if (suite_is_mount_point(outer) && statfs(outer, &sfs) == 0) {
        snprintf(outer_dev, sizeof(outer_dev), "%s", sfs.f_mntfromname);
    } else {
        struct stat st;
        if (stat(img_path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
        if (suite_image_still_changing(&st)) return -2;
        if (suite_image_attach(img_path, (uint64_t)st.st_size, SUITE_IMG_PFSC,
                               outer, outer_dev, sizeof(outer_dev),
                               &outer_unit) != 0)
            return -1;
        fresh = 1;
    }

    char inside[PATH_MAX];
    int inner_fs = 0;
    int what = suite_container_find(outer, 0, inside, sizeof(inside), &inner_fs);
    if (what == 1) {                        // the game folder is right there
        snprintf(mntpt_out, mntpt_sz, "%s", inside);
        snprintf(dev_out, dev_sz, "%s", outer_dev);
        *unit_out = outer_unit;
        return fresh ? 0 : 1;
    }
    struct stat ist;
    if (what == 2 && stat(inside, &ist) == 0 &&
        suite_image_attach(inside, (uint64_t)ist.st_size, inner_fs, base,
                           dev_out, dev_sz, unit_out) == 0) {
        snprintf(mntpt_out, mntpt_sz, "%s", base);
        return 0;
    }
    dbg_log(what ? "img container: inner image did not mount\n"
                 : "img container: no game inside\n");
    if (fresh) suite_image_release(outer, outer_dev);
    return -1;
}

// Attach + nmount an image file. Returns 0 = freshly attached (dev_out +
// unit_out filled), 1 = already mounted (reused), -1 = failure,
// -2 = the file is still being written.
static int suite_image_mount(const char *img_path, char *mntpt_out, size_t mntpt_sz,
                             char *dev_out, size_t dev_sz, int *unit_out) {
    int fs = suite_img_fs_type(img_path);
    if (!fs) return -1;
    suite_img_mount_point(img_path, mntpt_out, mntpt_sz);
    if (fs == SUITE_IMG_PFSC) {
        char base[PATH_MAX];
        snprintf(base, sizeof(base), "%s", mntpt_out);
        return suite_container_mount(img_path, base, mntpt_out, mntpt_sz,
                                     dev_out, dev_sz, unit_out);
    }

    struct statfs sfs;
    if (statfs(mntpt_out, &sfs) == 0 &&
        !strcmp(sfs.f_fstypename, (fs == SUITE_IMG_UFS) ? "ufs"
                                  : (fs == SUITE_IMG_EXFAT) ? "exfatfs" : "pfs")) {
        snprintf(dev_out, dev_sz, "%s", sfs.f_mntfromname);
        *unit_out = -1;
        if (!suite_image_mount_dead(mntpt_out)) return 1;
        dbg_log("img mount unreadable, reattaching\n");
        if (suite_image_drop_dead(mntpt_out, dev_out) != 0) return -1;
    }

    struct stat st;
    if (stat(img_path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    if (suite_image_still_changing(&st)) return -2;

    return suite_image_attach(img_path, (uint64_t)st.st_size, fs, mntpt_out,
                              dev_out, dev_sz, unit_out);
}

// Unmount an image filesystem and detach its virtual device. devname may be
// empty — the device is then recovered from statfs before the unmount.
static int suite_image_release(const char *path, const char *devname) {
    // the game may sit in a folder inside the image: work on the mount itself
    char mntpt[PATH_MAX];
    snprintf(mntpt, sizeof(mntpt), "%s", path);
    size_t bl = strlen(SUITE_IMG_MOUNT_BASE "/");
    if (!strncmp(mntpt, SUITE_IMG_MOUNT_BASE "/", bl)) {
        char *slash = strchr(mntpt + bl, '/');
        if (slash) *slash = '\0';
    }
    char dev[64];
    if (devname && devname[0]) {
        snprintf(dev, sizeof(dev), "%s", devname);
    } else {
        struct statfs sfs;
        if (statfs(mntpt, &sfs) != 0) return -1;
        snprintf(dev, sizeof(dev), "%s", sfs.f_mntfromname);
    }
    // Pop every stacked layer (a unionfs backport overlay or manual test
    // mount may sit on top of the image fs) before detaching the device.
    // is_mounted() only knows nullfs/unionfs — the image fs itself (ufs/
    // exfatfs) is checked via statfs mountpoint match instead.
    for (int i = 0; i < 4; i++) {
        struct statfs sfs;
        if (statfs(mntpt, &sfs) != 0 || strcmp(sfs.f_mntonname, mntpt) != 0)
            break;
        if (unmount_guarded(mntpt, 0) != 0 &&
            unmount_guarded(mntpt, MNT_FORCE) != 0)
            break;
    }
    int unit = -1;
    if (sscanf(dev, "/dev/lvd%d", &unit) == 1)
        suite_lvd_detach_unit(unit);
    rmdir_guarded(mntpt);
    // an image that came out of a container takes the container down with it
    char outer[PATH_MAX];
    snprintf(outer, sizeof(outer), "%s.c", mntpt);
    if (!suite_is_mount_point(mntpt) && suite_is_mount_point(outer))
        suite_image_release(outer, NULL);
    return 0;
}

// If /user/app/<tid> tracks an image-backed mount, release the image fs +
// virtual disk. mount.lnk holds the image mount point for those titles;
// mount_img.lnk line 2 holds the device node. Returns 1 when an image was
// released (or attempted), 0 for plain folder mounts.
static int release_title_image(const char *user_app_dir) {
    char lnk[PATH_MAX], mp[PATH_MAX] = {};
    snprintf(lnk, sizeof(lnk), "%s/mount.lnk", user_app_dir);
    FILE *f = fopen(lnk, "r");
    if (!f) return 0;
    if (fgets(mp, sizeof(mp), f)) mp[strcspn(mp, "\r\n")] = '\0';
    fclose(f);
    if (strncmp(mp, SUITE_IMG_MOUNT_BASE "/",
                strlen(SUITE_IMG_MOUNT_BASE) + 1) != 0)
        return 0;
    char dev[64] = {};
    char ilnk[PATH_MAX];
    snprintf(ilnk, sizeof(ilnk), "%s/mount_img.lnk", user_app_dir);
    f = fopen(ilnk, "r");
    if (f) {
        char line[PATH_MAX];
        if (fgets(line, sizeof(line), f)) { /* line 1 = image path, unused */ }
        if (fgets(dev, sizeof(dev), f)) dev[strcspn(dev, "\r\n")] = '\0';
        fclose(f);
    }
    suite_image_release(mp, dev);
    return 1;
}

// ============================================================================
// ANOTHER MOUNTER ON THE SAME CONSOLE
// Auto-mounters can keep their titles exactly like we do (/user/app/<TID>/
// mount.lnk) and prepare every game's sandbox themselves. Two of them working
// on one game and it stops starting, so while another one runs we leave its
// work alone. Every mount of ours is marked, to tell the two apart.
// ============================================================================
#define SUITE_MARK_FILE "mount_suite.lnk"

static int other_mounter_running(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) return 0;
    size += size / 8;
    char *buf = malloc(size);
    if (!buf) return 0;
    int found = 0;
    if (sysctl(mib, 4, buf, &size, NULL, 0) == 0) {
        for (char *p = buf; p + sizeof(int) <= buf + size; ) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            p += ki->ki_structsize;
            if (strstr(ki->ki_tdname, "shadowmount") ||
                strstr(ki->ki_comm, "shadowmount")) { found = 1; break; }
        }
    }
    free(buf);
    return found;
}

// first line of /user/app/<tid>/<name>, empty when there is none
static void read_title_link(const char *tid, const char *name,
                            char *out, size_t out_sz) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/user/app/%s/%s", tid, name);
    out[0] = 0;
    FILE *f = fopen(p, "r");
    if (!f) return;
    if (fgets(out, (int)out_sz, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

static void mark_title_ours(const char *tid, const char *target) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/user/app/%s/" SUITE_MARK_FILE, tid);
    FILE *f = fopen(p, "w");
    if (f) { fputs(target, f); fclose(f); }
}

// A title that another, running, mounter looks after: not ours to unmount,
// remount or clean up.
static int title_is_foreign(const char *tid) {
    char target[PATH_MAX], mark[PATH_MAX];
    read_title_link(tid, "mount.lnk", target, sizeof(target));
    if (!target[0]) return 0;
    // our image mounts, also those made before mounts were marked
    if (!strncmp(target, SUITE_IMG_MOUNT_BASE "/",
                 strlen(SUITE_IMG_MOUNT_BASE) + 1)) return 0;
    read_title_link(tid, SUITE_MARK_FILE, mark, sizeof(mark));
    if (!strcmp(mark, target)) return 0;
    return other_mounter_running();
}

// ============================================================================
// SANDBOX WATCHER — per-launch fakelib/data/fonts/storage injection.
//
// We cannot hook ShellCore's sandbox-ready notification like other tools do,
// but a game's sandbox directory (/mnt/sandbox/<TITLE>_<n>) is created before
// its process execs. A ~120 ms poller catches it in time to mount:
//   <game>/fakelib[2] -> unionfs over <sandbox>/<sub>/common/lib
//   /data             -> <sandbox>/data            (nullfs)
//   /preinst/common/font -> <sandbox>/preinst/common/font (nullfs ro)
//   /mnt/usbN,/mnt/extN,/mnt/disc -> <sandbox>/mnt/<name>  (nullfs)
// so fakelib games (fpkgs-style images that ship their own lib dir) and
// games that expect real /data + fonts see them inside the sandbox.
// Only mounted titles (mount.lnk present) are touched, and none while another
// mounter runs, since that one prepares sandboxes itself; the layers are
// tracked and popped again when the sandbox directory disappears.
// ============================================================================
#define SBX_MAX_SESSIONS 8
#define SBX_MAX_LAYERS   24
#define SBX_MAX_CREATED  12

typedef struct {
    char root[PATH_MAX];                      // /mnt/sandbox/<tid>_<n>
    char title[16];
    int  pending;                             // mounts not applied yet
    long age_ms;
    int  nlayers;
    char layers[SBX_MAX_LAYERS][PATH_MAX];    // mountpoints, unmount order
    int  ncreated;
    char created[SBX_MAX_CREATED][PATH_MAX];  // dirs we mkdir'd, shallow->deep
} sbx_session_t;

static sbx_session_t g_sbx[SBX_MAX_SESSIONS];

static int sbx_is_dir(const char *p) {
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void sbx_track_layer(sbx_session_t *s, const char *mp) {
    if (s->nlayers < SBX_MAX_LAYERS)
        snprintf(s->layers[s->nlayers++], PATH_MAX, "%s", mp);
}
static void sbx_track_created(sbx_session_t *s, const char *mp) {
    if (s->ncreated < SBX_MAX_CREATED)
        snprintf(s->created[s->ncreated++], PATH_MAX, "%s", mp);
}

// mkdir one component under the sandbox root and remember it for cleanup
static int sbx_mkdir1(sbx_session_t *s, const char *path) {
    if (mkdir(path, 0777) == 0) { sbx_track_created(s, path); return 0; }
    return errno == EEXIST && sbx_is_dir(path) ? 0 : -1;
}

// nullfs a real dir into the sandbox (creating the target dir)
static void sbx_bind(sbx_session_t *s, const char *src, const char *dst,
                     int ro) {
    (void)ro;   // nullfs inherits nothing — kernel propagates RO from source
    if (!sbx_is_dir(src)) return;
    if (!sbx_is_dir(dst)) {
        if (mkdir(dst, 0777) == 0) sbx_track_created(s, dst);
        else if (!sbx_is_dir(dst)) return;
    }
    if (mount_nullfs(src, dst) == 0)
        sbx_track_layer(s, dst);
}

static int sbx_title_ours(const char *title) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/user/app/%s/mount.lnk", title);
    struct stat st;
    return stat(p, &st) == 0;
}

// resolve fakelib dir: <src>/fakelib2 > <src>/fakelib > <scan_root>/backports/
// <title>/fakelib[2]. scan_root is the parent of the source dir for folder
// games, or the image file's dir for image mounts (mount_img.lnk line 1).
static int sbx_find_fakelib(const char *src, const char *scan_root,
                            const char *title, char *out, size_t out_sz) {
    char a[PATH_MAX], b[PATH_MAX];
    snprintf(a, sizeof(a), "%s/fakelib2", src);
    snprintf(b, sizeof(b), "%s/fakelib", src);
    if (sbx_is_dir(a)) { snprintf(out, out_sz, "%s", a); return 1; }
    if (sbx_is_dir(b)) { snprintf(out, out_sz, "%s", b); return 1; }
    if (scan_root && *scan_root) {
        char bp[PATH_MAX];
        if (resolve_backport_dir(scan_root, title, bp, sizeof(bp))) {
            snprintf(a, sizeof(a), "%s/fakelib2", bp);
            snprintf(b, sizeof(b), "%s/fakelib", bp);
            if (sbx_is_dir(a)) { snprintf(out, out_sz, "%s", a); return 1; }
            if (sbx_is_dir(b)) { snprintf(out, out_sz, "%s", b); return 1; }
        }
    }
    return 0;
}

static void sbx_apply(sbx_session_t *s) {
    // mount.lnk -> game source path (folder dir or /mnt/suitemnt/<img>);
    // mount_img.lnk line 1 -> the image file (its dir is the scan root for
    // backports). Folder mounts use the mount.lnk parent instead.
    char src[PATH_MAX] = {}, root[PATH_MAX] = {};
    char lnk[PATH_MAX];
    snprintf(lnk, sizeof(lnk), "/user/app/%s/mount.lnk", s->title);
    FILE *f = fopen(lnk, "r");
    if (f) { if (fgets(src, sizeof(src), f)) src[strcspn(src, "\r\n")] = 0; fclose(f); }
    if (!src[0]) snprintf(src, sizeof(src), "/system_ex/app/%s", s->title);
    snprintf(lnk, sizeof(lnk), "/user/app/%s/mount_img.lnk", s->title);
    f = fopen(lnk, "r");
    if (f) {
        if (fgets(root, sizeof(root), f)) {
            root[strcspn(root, "\r\n")] = 0;
            char *sl = strrchr(root, '/');
            if (sl) *sl = 0; else root[0] = 0;
        }
        fclose(f);
    }
    if (!root[0]) {
        snprintf(root, sizeof(root), "%s", src);
        char *sl = strrchr(root, '/');
        if (sl) *sl = 0; else root[0] = 0;
    }

    char app0[PATH_MAX];
    snprintf(app0, sizeof(app0), "%s/app0", s->root);
    if (!sbx_is_dir(app0)) return;           // sandbox not populated yet

    // fakelib: overlay <sibling>/common/lib — sibling dirs appear with app0;
    // a game may have none, so absence is not fatal for the rest.
    {
        char fak[PATH_MAX];
        if (sbx_find_fakelib(src, root, s->title, fak, sizeof(fak))) {
            DIR *d = opendir(s->root);
            if (d) {
                struct dirent *e;
                while ((e = readdir(d))) {
                    if (e->d_name[0] == '.' || !strcmp(e->d_name, "app0"))
                        continue;
                    char clib[PATH_MAX];
                    snprintf(clib, sizeof(clib), "%s/%s/common/lib",
                             s->root, e->d_name);
                    if (!sbx_is_dir(clib)) continue;
                    if (mount_unionfs_overlay(fak, clib) == 0)
                        sbx_track_layer(s, clib);
                    break;
                }
                closedir(d);
            }
        }
    }

    // /data (siblings of app0 live under the same sandbox root)
    {
        char mp[PATH_MAX];
        snprintf(mp, sizeof(mp), "%s/data", s->root);
        sbx_bind(s, "/data", mp, 0);
    }
    // fonts: /preinst/common/font (games crash on font init without it)
    {
        char mp[PATH_MAX], par[PATH_MAX];
        snprintf(par, sizeof(par), "%s/preinst", s->root);        sbx_mkdir1(s, par);
        snprintf(par, sizeof(par), "%s/preinst/common", s->root); sbx_mkdir1(s, par);
        snprintf(mp, sizeof(mp), "%s/preinst/common/font", s->root);
        sbx_bind(s, "/preinst/common/font", mp, 1);
    }
    // storage roots: /mnt/usbN, /mnt/extN, /mnt/disc
    {
        char mroot[PATH_MAX];
        snprintf(mroot, sizeof(mroot), "%s/mnt", s->root);
        int made = (sbx_mkdir1(s, mroot) == 0);
        if (made || sbx_is_dir(mroot)) {
            DIR *d = opendir("/mnt");
            if (d) {
                struct dirent *e;
                while ((e = readdir(d))) {
                    if (e->d_name[0] == '.') continue;
                    if (strncmp(e->d_name, "usb", 3) &&
                        strncmp(e->d_name, "ext", 3) &&
                        strcmp(e->d_name, "disc"))
                        continue;
                    char rsrc[PATH_MAX], mp[PATH_MAX];
                    snprintf(rsrc, sizeof(rsrc), "/mnt/%s", e->d_name);
                    struct statfs sfs;
                    if (statfs(rsrc, &sfs) != 0 ||
                        strcmp(sfs.f_mntonname, rsrc) != 0)
                        continue;          // not a real mounted volume
                    snprintf(mp, sizeof(mp), "%s/%s", mroot, e->d_name);
                    sbx_bind(s, rsrc, mp, 0);
                }
                closedir(d);
            }
        }
    }
}

static void sbx_cleanup(sbx_session_t *s) {
    for (int i = s->nlayers - 1; i >= 0; i--)
        if (s->layers[i][0]) {
            if (unmount_guarded(s->layers[i], 0) != 0)
                unmount_guarded(s->layers[i], MNT_FORCE);
        }
    // rmdir deepest-first (created dirs recorded shallow->deep)
    for (int i = s->ncreated - 1; i >= 0; i--)
        if (s->created[i][0]) rmdir_guarded(s->created[i]);
    memset(s, 0, sizeof(*s));
}

static int sbx_alive(const char *root) {
    char app0[PATH_MAX];
    snprintf(app0, sizeof(app0), "%s/app0", root);
    return sbx_is_dir(app0);
}

// parse "<TITLE>_<n>" sandbox dir names — returns title (<=15 chars) or NULL
static int sbx_parse_name(const char *name, char *title, size_t tsz) {
    const char *us = strrchr(name, '_');
    if (!us || us == name || !us[1]) return 0;
    for (const char *c = us + 1; *c; c++)
        if (*c < '0' || *c > '9') return 0;
    size_t tl = us - name;
    if (tl < 9 || tl >= tsz) return 0;
    for (size_t i = 0; i < tl; i++) {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return 0;
    }
    memcpy(title, name, tl); title[tl] = 0;
    return 1;
}

static void *sbx_watch_thread(void *arg) {
    (void)arg;
    for (;;) {
        DIR *d = opendir("/mnt/sandbox");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                char title[16];
                if (!sbx_parse_name(e->d_name, title, sizeof(title)))
                    continue;
                if (!sbx_title_ours(title)) continue;
                char root[PATH_MAX];
                snprintf(root, sizeof(root), "/mnt/sandbox/%s", e->d_name);
                int found = -1;
                for (int i = 0; i < SBX_MAX_SESSIONS; i++)
                    if (g_sbx[i].root[0] &&
                        !strcmp(g_sbx[i].root, root)) { found = i; break; }
                if (found < 0 && sbx_alive(root)) {
                    for (int i = 0; i < SBX_MAX_SESSIONS; i++)
                        if (!g_sbx[i].root[0]) { found = i; break; }
                    // a closed game keeps its slot while its directory lasts:
                    // take one over, leaving its mounts exactly as they are
                    for (int i = 0; found < 0 && i < SBX_MAX_SESSIONS; i++)
                        if (!sbx_alive(g_sbx[i].root)) found = i;
                    if (found < 0) continue;
                    sbx_session_t *s = &g_sbx[found];
                    memset(s, 0, sizeof(*s));
                    snprintf(s->root, sizeof(s->root), "%s", root);
                    snprintf(s->title, sizeof(s->title), "%s", title);
                    // decided once per launch; a second set of layers on the
                    // same sandbox stops the game from starting
                    s->pending = !other_mounter_running(); s->age_ms = 0;
                    if (!s->pending) dbg_log("sbx: left to the other mounter\n");
                }
            }
            closedir(d);
        }
        for (int i = 0; i < SBX_MAX_SESSIONS; i++) {
            sbx_session_t *s = &g_sbx[i];
            if (!s->root[0]) continue;
            struct stat st;
            if (stat(s->root, &st) != 0) { sbx_cleanup(s); continue; }
            if (s->pending) {
                char app0[PATH_MAX];
                snprintf(app0, sizeof(app0), "%s/app0", s->root);
                if (sbx_is_dir(app0)) {
                    sbx_apply(s);
                    s->pending = 0;
                    dbg_log("sbx: prepared sandbox for ");
                    dbg_log(s->title);
                    dbg_log("\n");
                } else if ((s->age_ms += 120) > 15000) {
                    s->pending = 0;   // never populated — give up
                }
            }
        }
        struct timespec ts = { 0, 120 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return NULL;
}

static void sbx_watcher_start(void) {
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &at, sbx_watch_thread, NULL);
    pthread_attr_destroy(&at);
}

// ---------------- COPY DIRECTORY ----------------
// One reusable 2MB buffer shared by copy_dir() and copy_sce_sys_to_appmeta()
// (was malloc/free per file) 
static char* g_copy_buf = NULL;

// Copy a single file (dump_installer style)
static int copy_file(const char* src, const char* dst) {
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode)) return -1;

    int fd_in = open(src, O_RDONLY);
    if (fd_in < 0) return -1;
    
    int fd_out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode | 0600);
    if (fd_out < 0) { 
        close(fd_in); 
        return -1; 
    }

    if (!g_copy_buf) {
        g_copy_buf = (char*)malloc(2097152);
    }
    
    if (!g_copy_buf) {
        close(fd_in);
        close(fd_out);
        return -1;
    }

    size_t copied = 0;
    ssize_t n;
    while ((n = read(fd_in, g_copy_buf, 2097152)) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(fd_out, g_copy_buf + off, (size_t)(n - off));
            if (w <= 0) break;
            off += w;
            copied += w;
        }
        if (off < n) break;
    }

    close(fd_in);
    close(fd_out);

    return (copied == (size_t)st.st_size) ? 0 : -1;
}

static int copy_dir(const char* src, const char* dst) {
    if (mkdir(dst, 0755) && errno != EEXIST) {
        return -1;
    }

    DIR* d = opendir(src);
    if (!d) return -1;

    if (!g_copy_buf) {
        g_copy_buf = (char*)malloc(2097152);
    }

    struct dirent* e;
    char ss[PATH_MAX], dd[PATH_MAX];
    struct stat st;

    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;

        snprintf(ss, sizeof(ss), "%s/%s", src, e->d_name);
        snprintf(dd, sizeof(dd), "%s/%s", dst, e->d_name);

        if (stat(ss, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            copy_dir(ss, dd);
        } else {
            unlink(dd);
            
            int src_fd = open(ss, O_RDONLY);
            if (src_fd < 0) continue;
            
            int dst_fd = open(dd, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (dst_fd < 0) {
                close(src_fd);
                continue;
            }
            
            if (g_copy_buf) {
                ssize_t n;
                while ((n = read(src_fd, g_copy_buf, 2097152)) > 0) {
                    ssize_t off = 0;
                    while (off < n) {
                        ssize_t w = write(dst_fd, g_copy_buf + off, (size_t)(n - off));
                        if (w <= 0) break;
                        off += w;
                    }
                    if (off < n) break;
                }
            }
            
            close(src_fd);
            close(dst_fd);
        }
    }
    closedir(d);
    return 0;
}

// ---------------- COPY appmeta ----------------
static int is_appmeta_file(const char* name) {
    if (!strcasecmp(name, "param.json") ||
        !strcasecmp(name, "param.sfo"))
        return 1;

    const char* ext = strrchr(name, '.');
    if (!ext) return 0;

    return !strcasecmp(ext, ".png") ||
           !strcasecmp(ext, ".dds") ||
           !strcasecmp(ext, ".at9");
}

static int copy_sce_sys_to_appmeta(const char* src, const char* title_id) {
    char dst[PATH_MAX];
    snprintf(dst, sizeof(dst), "/user/appmeta/%s", title_id);

    mkdir("/user/appmeta", 0777);
    mkdir(dst, 0755);

    DIR* d = opendir(src);
    if (!d) return -1;

    struct dirent* e;
    char ss[PATH_MAX], dd[PATH_MAX];
    struct stat st;

    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;

        if (!is_appmeta_file(e->d_name))
            continue;

        snprintf(ss, sizeof(ss), "%s/%s", src, e->d_name);
        snprintf(dd, sizeof(dd), "%s/%s", dst, e->d_name);

        if (stat(ss, &st) != 0 || !S_ISREG(st.st_mode))
            continue;

        unlink(dd);
        
        int src_fd = open(ss, O_RDONLY);
        if (src_fd < 0) continue;
        
        int dst_fd = open(dd, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (dst_fd < 0) {
            close(src_fd);
            continue;
        }
        
        if (g_copy_buf) {
            ssize_t n;
            while ((n = read(src_fd, g_copy_buf, 2097152)) > 0) {
                ssize_t off = 0;
                while (off < n) {
                    ssize_t w = write(dst_fd, g_copy_buf + off, (size_t)(n - off));
                    if (w <= 0) break;
                    off += w;
                }
                if (off < n) break;
            }
        }
        
        close(src_fd);
        close(dst_fd);
    }

    closedir(d);
    return 0;
}

// ---------------- TROPHY & SND0 UPDATE (dump_installer style) ----------------
// Copy trophy2/npbind.dat, uds/npbind.dat, and param.json to system_data
static int update_trophy(const char* title_id, const char* src_sce_sys) {
    char dst_base[PATH_MAX];
    char src[PATH_MAX];
    char dst[PATH_MAX];

    snprintf(dst_base, sizeof(dst_base), "/system_data/priv/appmeta/%s", title_id);

    // Create only the needed subdirectories
    char trophy2_dir[PATH_MAX];
    char uds_dir[PATH_MAX];
    snprintf(trophy2_dir, sizeof(trophy2_dir), "%s/trophy2", dst_base);
    snprintf(uds_dir, sizeof(uds_dir), "%s/uds", dst_base);

    mkdir(dst_base, 0755);
    mkdir(trophy2_dir, 0755);
    mkdir(uds_dir, 0755);

    // 1. trophy2/npbind.dat
    snprintf(src, sizeof(src), "%s/trophy2/npbind.dat", src_sce_sys);
    snprintf(dst, sizeof(dst), "%s/trophy2/npbind.dat", dst_base);
    if (access(src, F_OK) == 0) {
        copy_file(src, dst);
    }

    // 2. uds/npbind.dat
    snprintf(src, sizeof(src), "%s/uds/npbind.dat", src_sce_sys);
    snprintf(dst, sizeof(dst), "%s/uds/npbind.dat", dst_base);
    if (access(src, F_OK) == 0) {
        copy_file(src, dst);
    }

    // 3. param.json
    snprintf(src, sizeof(src), "%s/param.json", src_sce_sys);
    snprintf(dst, sizeof(dst), "%s/param.json", dst_base);
    if (access(src, F_OK) == 0) {
        copy_file(src, dst);
    }

    return 0;
}

// Update snd0info in app.db (dump_installer style)
// This sets the sound path for the game in the system database.
static int update_snd0info(const char* title_id) {
    sqlite3* db = NULL;
    sqlite3_stmt* stmt = NULL;
    int ret = -1;
    const char* db_path = "/system_data/priv/mms/app.db";
    const char* sql = "UPDATE tbl_contentinfo SET snd0info = '/user/appmeta/' || ?1 || '/snd0.at9' WHERE titleId = ?1;";

    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -1;
    }
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }
    
    sqlite3_bind_text(stmt, 1, title_id, -1, SQLITE_STATIC);
    sqlite3_step(stmt);  // ignore result, we don't care if row existed
    ret = sqlite3_changes(db);

    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return ret;
}

// ============================================================================
// DIRECT app.db REGISTRATION (kstuff-light path)
// ============================================================================
// When etaHEN is absent, the AppInstUtil daemon IPC wedges the process, so
// the icon registration that AppInstallAll normally performs can't run.
// The registry is just /system_data/priv/mms/app.db though — local sqlite,
// no IPC. We insert the same rows the daemon writes (schema verified against
// a real etaHEN-Toolbox entry) into tbl_contentinfo + the per-user
// tbl_iconinfo_*/tbl_concepticoninfo_* tables.
// Returns 0 on success — the mount is then fully registered.
static int appdb_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        char m[160];
        snprintf(m, sizeof(m), "appdb: %s", err ? err : "exec failed");
        send_progress_message(m);
        if (err) sqlite3_free(err);
    }
    return rc;
}

static char *slurp_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || len > 1024 * 1024) { fclose(f); return NULL; }
    char *b = (char *)malloc(len + 1);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, len, f) != (size_t)len) { free(b); fclose(f); return NULL; }
    b[len] = 0;
    fclose(f);
    return b;
}

// Recursive size walk — stat-only, fast even for large trees.
static unsigned long long dir_size_bytes(const char *path, int depth) {
    if (depth > 16) return 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    unsigned long long total = 0;
    struct dirent *e;
    char p[PATH_MAX];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) total += dir_size_bytes(p, depth + 1);
        else if (S_ISREG(st.st_mode)) total += (unsigned long long)st.st_size;
    }
    closedir(d);
    return total;
}

// mode: 1 = register, 0 = unregister
static int appdb_register_work(int mode, const char *title_id,
                               const char *game_path) {
    sqlite3 *db = NULL;
    const char *db_path = "/system_data/priv/mms/app.db";

    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -10;
    }
    sqlite3_busy_timeout(db, 3000);

    // Per-user table suffix (e.g. tbl_iconinfo_0459853461) varies per
    // console/account — discover it from sqlite_master.
    char icon_tbl[64] = {0}, concept_tbl[64] = {0};
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db,
            "SELECT name FROM sqlite_master WHERE type='table' AND (name LIKE 'tbl_iconinfo_%' OR name LIKE 'tbl_concepticoninfo_%')",
            -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *n = (const char *)sqlite3_column_text(st, 0);
            if (!n) continue;
            if (strncmp(n, "tbl_iconinfo_", 13) == 0)
                snprintf(icon_tbl, sizeof(icon_tbl), "%s", n);
            else if (strncmp(n, "tbl_concepticoninfo_", 20) == 0)
                snprintf(concept_tbl, sizeof(concept_tbl), "%s", n);
        }
    }
    sqlite3_finalize(st);

    char sql[16384];
    const char *now = "datetime('now','localtime')";

    // Always start from a clean slate for this title
    int derr = SQLITE_OK;
    snprintf(sql, sizeof(sql),
             "DELETE FROM tbl_contentinfo WHERE titleId='%s';", title_id);
    derr = appdb_exec(db, sql);
    if (icon_tbl[0]) {
        snprintf(sql, sizeof(sql),
                 "DELETE FROM %s WHERE titleId='%s';", icon_tbl, title_id);
        int r = appdb_exec(db, sql); if (derr == SQLITE_OK) derr = r;
    }
    if (concept_tbl[0]) {
        snprintf(sql, sizeof(sql),
                 "DELETE FROM %s WHERE primaryTitleId='%s';", concept_tbl, title_id);
        int r = appdb_exec(db, sql); if (derr == SQLITE_OK) derr = r;
    }

    if (!mode) {                      // unregister = deletes only
        int nch = sqlite3_total_changes(db);
        sqlite3_close(db);
        if (derr != SQLITE_OK) return 1000 + derr;
        return nch;
    }

    // ---- Parse the game's param.json for a daemon-complete row ----
    // The launch deeplink, contentId, conceptId, appType, age levels and the
    // real display name all come from sce_sys/param.json — without them the
    // home-screen icon is a dead entry (hub opens but "Play" errors out).
    char param_path[PATH_MAX];
    char *pj = NULL;
    if (game_path && game_path[0]) {
        snprintf(param_path, sizeof(param_path), "%s/sce_sys/param.json",
                 game_path);
        pj = slurp_file(param_path);
    }
    if (!pj) {
        snprintf(param_path, sizeof(param_path),
                 "/user/app/%s/sce_sys/param.json", title_id);
        pj = slurp_file(param_path);
    }

    char name[128];
    if (get_game_name_from_json(param_path, name, sizeof(name)) != 0)
        snprintf(name, sizeof(name), "%s", title_id);

    char content_id[64] = {0}, content_ver[32] = {0}, sdk_ver[32] = {0};
    char pubtool_ver[32] = {0}, version_uri[256] = {0};
    unsigned long long concept_id = 0, attr = 0, attr2 = 0, attr3 = 0;
    unsigned long long badge = 0, udp1 = 0, dl_size = 0, req_sys = 0;
    char age_level[2048] = {0}, game_intent[512] = {0};
    if (pj) {
        extract_json_string(pj, "contentId", content_id, sizeof(content_id));
        extract_json_string(pj, "contentVersion", content_ver, sizeof(content_ver));
        extract_json_string(pj, "sdkVersion", sdk_ver, sizeof(sdk_ver));
        extract_json_string(pj, "toolVersion", pubtool_ver, sizeof(pubtool_ver));
        extract_json_string(pj, "versionFileUri", version_uri, sizeof(version_uri));
        extract_json_int(pj, "conceptId", &concept_id);
        extract_json_int(pj, "attribute", &attr);
        extract_json_int(pj, "attribute2", &attr2);
        extract_json_int(pj, "attribute3", &attr3);
        extract_json_int(pj, "contentBadgeType", &badge);
        extract_json_int(pj, "userDefinedParam1", &udp1);
        extract_json_int(pj, "downloadDataSize", &dl_size);
        extract_json_int(pj, "requiredSystemSoftwareVersion", &req_sys);
        extract_json_object(pj, "ageLevel", age_level, sizeof(age_level));
        extract_json_object(pj, "gameIntent", game_intent, sizeof(game_intent));
        free(pj);
    }

    unsigned long long app_size = dl_size;
    if (game_path && game_path[0]) {
        unsigned long long sz = dir_size_bytes(game_path, 0);
        if (sz) app_size = sz;
    }
    int is_game = content_id[0] != '\0';

    // SQL-escape the name (quotes) and JSON-escape it (", \)
    char esc[256]; int ei = 0;
    for (const char *p = name; *p && ei < (int)sizeof(esc) - 2; p++) {
        if (*p == '\'') esc[ei++] = '\'';
        esc[ei++] = *p;
    }
    esc[ei] = 0;
    char jesc[256]; int ji = 0;
    for (const char *p = name; *p && ji < (int)sizeof(jesc) - 3; p++) {
        if (*p == '"' || *p == '\\') jesc[ji++] = '\\';
        jesc[ji++] = *p;
    }
    jesc[ji] = 0;

    char lcid[96];
    if (concept_id)
        snprintf(lcid, sizeof(lcid), "cid:scp:%016llx", concept_id);
    else
        snprintf(lcid, sizeof(lcid), "cid:local:%s", title_id);

    char deeplink[96];
    snprintf(deeplink, sizeof(deeplink), "psgm:play?id=%s", title_id);

    // Metadata dir: prefer /user/appmeta (real-game convention — the sce_sys
    // copy already lands there via copy_sce_sys_to_appmeta).
    char metadir[PATH_MAX];
    struct stat st_md;
    snprintf(metadir, sizeof(metadir), "/user/appmeta/%s", title_id);
    if (stat(metadir, &st_md) != 0 || !S_ISDIR(st_md.st_mode))
        snprintf(metadir, sizeof(metadir), "/user/app/%s/sce_sys", title_id);

    long ts = (long)time(NULL);
    char tmp[PATH_MAX];
    char icon_frag[PATH_MAX + 64], pic_frag[PATH_MAX + 64];
    char snd_frag[PATH_MAX + 64];
    snprintf(tmp, sizeof(tmp), "%s/icon0.png", metadir);
    if (stat(tmp, &st_md) == 0)
        snprintf(icon_frag, sizeof(icon_frag), "'%s?ts=%ld'", tmp, ts);
    else
        snprintf(icon_frag, sizeof(icon_frag),
                 "'/user/app/%s/sce_sys/icon0.png?ts=%ld'", title_id, ts);
    snprintf(tmp, sizeof(tmp), "%s/pic0.dds", metadir);
    if (stat(tmp, &st_md) == 0)
        snprintf(pic_frag, sizeof(pic_frag), "'%s?ts=%ld'", tmp, ts);
    else strcpy(pic_frag, "NULL");
    snprintf(tmp, sizeof(tmp), "%s/snd0.at9", metadir);
    if (stat(tmp, &st_md) == 0)
        snprintf(snd_frag, sizeof(snd_frag), "'%s?ts=%ld'", tmp, ts);
    else strcpy(snd_frag, "NULL");

    char age_frag[2200];
    if (age_level[0]) snprintf(age_frag, sizeof(age_frag), "'%s'", age_level);
    else strcpy(age_frag, "NULL");
    char cid_frag[80];
    if (content_id[0]) snprintf(cid_frag, sizeof(cid_frag), "'%s'", content_id);
    else strcpy(cid_frag, "NULL");

    char nowstr[32];
    {
        time_t t = time(NULL);
        struct tm *tmv = localtime(&t);
        strftime(nowstr, sizeof(nowstr), "%Y-%m-%d %H:%M:%S.000", tmv);
    }

    // Daemon-style AppInfoJson — same shape the real appinst writes.
    // JCAT keeps the write offset inside the buffer even if a field is
    // unexpectedly large (snprintf returns the would-be length).
    char json[4608];
    int jn = 0;
#define JCAT(...) do { \
    int _rem = (int)sizeof(json) - jn; \
    if (_rem > 0) { \
        jn += snprintf(json + jn, (size_t)_rem, __VA_ARGS__); \
        if (jn > (int)sizeof(json)) jn = (int)sizeof(json); \
    } \
} while (0)
    JCAT(
        "{\"#_access_index\":0,\"#_contents_status\":0,"
        "\"#_install_time\":\"%s\",\"#_last_access_time\":\"%s\","
        "\"#_mtime\":\"%s\",\"#_promote_time\":\"%s\","
        "\"#_size\":%llu,\"#_size_app_only\":%llu,",
        nowstr, nowstr, nowstr, nowstr, app_size, app_size);
    if (concept_id)
        JCAT(
            "\"#catalog_concept_id\":%llu,\"#catalog_content_badge_type\":%llu,"
            "\"#catalog_content_version\":\"%s\",\"#catalog_ps_platform\":0,"
            "\"#catalog_title\":\"%s\",\"#catalog_title_01\":\"%s\",",
            concept_id, badge,
            content_ver[0] ? content_ver : "01.000.000", jesc, jesc);
    JCAT(
        "\"#exit_type\":0,\"APP_TYPE\":%d,\"ATTRIBUTE\":%llu,\"ATTRIBUTE2\":%llu,"
        "\"ATTRIBUTE3\":%llu,\"ATTRIBUTE4\":0,\"ATTRIBUTE_EXE\":0,"
        "\"ATTRIBUTE_INTERNAL\":0,\"CATEGORY_TYPE\":0,",
        is_game ? 1 : 0, attr, attr2, attr3);
    if (concept_id)
        JCAT(
            "\"CONCEPT_ID\":%llu,", concept_id);
    if (content_id[0])
        JCAT(
            "\"CONTENT_ID\":\"%s\",", content_id);
    if (content_ver[0])
        JCAT(
            "\"CONTENT_VERSION\":\"%s\",", content_ver);
    JCAT(
        "\"CONTENT_BADGE_TYPE\":%llu,\"DEEPLINK_URI\":\"%s\",\"DISPLAYLOCATION\":138,"
        "\"DISP_LOCATION_1\":0,\"DISP_LOCATION_2\":0,\"DOWNLOAD_DATA_SIZE\":%llu,"
        "\"DOWNLOAD_DATA_SIZE_2\":0,\"GAME_INTENT\":%s,"
        "\"HUBAPP_URI\":\"pshome:gamehub?titleId=%s\",\"MASS_SIZE\":0,"
        "\"METADATA_ID\":\"prior:internal:0\",\"NOTICE_SCREEN_VERSION\":0,"
        "\"PARENTAL_LEVEL\":0,\"SERVICE_LAUNCH_BUTTON_KEY_CODE\":0,",
        badge, deeplink, dl_size,
        game_intent[0] ? game_intent
                       : "{\"permittedIntents\":[{\"intentType\":\"launchActivity\"}]}",
        title_id);
    if (pubtool_ver[0])
        JCAT(
            "\"PUBTOOL_VERSION\":\"%s\",", pubtool_ver);
    if (sdk_ver[0])
        JCAT(
            "\"SDK_VERSION\":\"%s\",", sdk_ver);
    if (req_sys)
        JCAT(
            "\"SYSTEM_VER_PPR\":%llu,", req_sys);
    JCAT(
        "\"TITLE\":\"%s\",\"TITLE_01\":\"%s\",\"TITLE_ID\":\"%s\","
        "\"USER_DEFINED_PARAM_1\":%llu,\"USER_DEFINED_PARAM_2\":0,"
        "\"USER_DEFINED_PARAM_3\":0,\"USER_DEFINED_PARAM_4\":0,",
        jesc, jesc, title_id, udp1);
    if (version_uri[0])
        JCAT(
            "\"VERSION_FILE_URI\":\"%s\",", version_uri);
    JCAT(
        "\"_app_format_type\":1,\"_contents_ext_type\":0,\"_contents_location\":2,"
        "\"_current_slot\":0,\"_disable_live_detail\":0,\"_external_hdd_app_status\":0,"
        "\"_hdd_location\":0,\"_install_status\":0,\"_install_sub_status\":1,"
        "\"_large_pkg_type\":0,\"_local_concept_id\":\"%s\",\"_m2_device_id\":0,"
        "\"_metadata_path\":\"%s\",\"_not_install_sub_status\":0,"
        "\"_org_path\":\"/user/app/%s\",\"_path_changeinfo_info\":0,\"_path_info\":0,"
        "\"_path_info_2\":0,\"_primary_title_sort\":196613,\"_ps_platform\":0,"
        "\"_size_other_hdd\":0,\"_sort_priority\":100,\"_uninstallable\":1,"
        "\"_view_category\":0}",
        lcid, metadir, title_id);

    snprintf(sql, sizeof(sql),
        "INSERT INTO tbl_contentinfo ("
        "titleId,contentId,titleName,metaDataPath,lastAccessTime,contentStatus,"
        "contentLocation,sortPriority,pathInfo,lastAccessIndex,dispLocation,"
        "uninstallable,pathInfo2,size,promoteTime,installTime,viewCategory,"
        "hddLocation,externalHddAppStatus,mTime,sizeOtherHdd,appFormatType,"
        "categoryType,pprAttribute3,pprAttribute4,attributeInternal,conceptId,"
        "localConceptId,pprDeeplinkUri,pprHubAppUri,pprAgeLevel,platform,"
        "installStatus,snd0Info,icon0Info,pic0Info,discStatus,isTitleDiscInserted,"
        "appType,primaryTitleSort,appinfoContentType,contentBadgeType,"
        "is3rdPartyVideoApp,packageLocation,AppInfoJson) VALUES ("
        "'%s',%s,'%s','%s',%s,0,2,"
        "100,0,0,138,1,0,"
        "%llu,%s,%s,'game',0,0,"
        "%s,0,1,0,0,0,"
        "0,%llu,'%s','%s','pshome:gamehub?titleId=%s',%s,"
        "0,0,%s,%s,%s,0,0,"
        "%d,196613,1,%llu,"
        "0,1,'%s');",
        title_id, cid_frag, esc, metadir, now,
        app_size, now, now,
        now,
        concept_id, lcid, deeplink, title_id, age_frag,
        snd_frag, icon_frag, pic_frag,
        is_game ? 1 : 0, badge,
        json);
    if (appdb_exec(db, sql) != SQLITE_OK) { sqlite3_close(db); return -11; }

    // The home row orders tiles by lastAccessIndex — a freshly installed
    // title takes MAX+1 so it lands at the front. Index 0 sorts past the
    // visible edge of the row (the tile exists but never shows on screen).
    long long next_idx = 1;
    if (icon_tbl[0]) {
        sqlite3_stmt *st = NULL;
        snprintf(sql, sizeof(sql),
            "SELECT MAX(lastAccessIndex) FROM %s", icon_tbl);
        if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
            if (sqlite3_step(st) == SQLITE_ROW)
                next_idx = sqlite3_column_int64(st, 0) + 1;
            sqlite3_finalize(st);
        }
    }

    if (icon_tbl[0]) {
        snprintf(sql, sizeof(sql),
            "INSERT INTO %s (titleId,titleName,localConceptId,conceptId,"
            "lastAccessTime,lastAccessIndex,recentActivityDatePlayedOrInstalled,"
            "installedDate,installStatus,dispLocation,visible,deeplinkUri,"
            "hubAppUri,platform,appDrmType,primaryTitleSort,discStatus,"
            "contentBadgeType,contentId) VALUES ("
            "'%s','%s','%s',%llu,%s,%lld,%s,%s,2,138,1,"
            "'%s','pshome:gamehub?titleId=%s',0,%d,4295163909,0,%llu,%s);",
            icon_tbl, title_id, esc, lcid, concept_id, now, next_idx, now, now,
            deeplink, title_id, is_game ? 5 : 0, badge, cid_frag);
        appdb_exec(db, sql);
    }

    if (concept_tbl[0]) {
        snprintf(sql, sizeof(sql),
            "INSERT INTO %s (localConceptId,validFlag,conceptId,conceptName,"
            "primaryTitleId,primaryTitleName,lastAccessIndex,lastInteractedTime,"
            "dispLocation,promoteTime,deeplinkUri,hubAppUri,metaDataPath,"
            "icon0Info) VALUES ("
            "'%s',1,%llu,'%s','%s','%s',%lld,%s,1162,%s,'%s',"
            "'pshome:gamehub?titleId=%s','%s',%s);",
            concept_tbl, lcid, concept_id, esc, title_id, esc, next_idx, now,
            now, deeplink, title_id, metadir, icon_frag);
        appdb_exec(db, sql);
    }

    sqlite3_close(db);
    return 0;
}


// ============================================================================
// ShellCore install bridge — registers a title through the daemon's OWN code.
// On fw >= 12 the public
// sceAppInstUtilAppInstallTitleDir RPC is gone and direct SQLite writes leave
// SceShellUI unaware of the change (hence the renderer kill). Instead we
// inject a tiny position-independent stub into a code cave inside
// SceShellCore's executable image and patch the head of its internal
// AppInstallAll dispatcher: while "armed", that dispatcher runs the daemon's
// own installTitleDir(title_id, "/user/app/") — real registry write plus the
// daemon's own UI notification, so the home screen updates live with no
// renderer kill. The hook is only armed for the duration of one call.
// ============================================================================

typedef struct {
    uint32_t fw;          // kernel_get_fw_version() >> 16
    uint32_t cave_off;    // executable code cave (end-of-text padding)
    uint32_t cave_size;
    uint32_t itd_off;     // internal installTitleDir routine
    uint32_t ia_off;      // internal AppInstallAll dispatcher (patch site)
    uint8_t  ia_patch;    // bytes replaced by the jump patch
} scb_fw_t;

// Per-firmware ShellCore image offsets. Runtime prologue checks below
// guard against a wrong entry.
static const scb_fw_t k_scb_fw[] = {
    { 0x0100, 0x1127640, 0x9c0, 0x1adc50, 0xa05c40, 14 }, /* 1.00 */
    { 0x0101, 0x1127640, 0x9c0, 0x1adc50, 0xa05c40, 14 }, /* 1.01 */
    { 0x0102, 0x1127640, 0x9c0, 0x1adc50, 0xa05c40, 14 }, /* 1.02 */
    { 0x0112, 0x11281d0, 0x3e30, 0x1adc30, 0xa063a0, 14 }, /* 1.12 */
    { 0x0114, 0x11285f0, 0x3a10, 0x1adc30, 0xa06660, 14 }, /* 1.14 */
    { 0x0200, 0x12a3cf0, 0x310, 0x1df8f0, 0xaf3740, 14 }, /* 2.00 */
    { 0x0220, 0x12a4160, 0x3ea0, 0x1dfb80, 0xaf3aa0, 14 }, /* 2.20 */
    { 0x0225, 0x12a5070, 0x2f90, 0x1dfb80, 0xaf3fe0, 14 }, /* 2.25 */
    { 0x0226, 0x12a6a00, 0x1600, 0x1e0d50, 0xaf57a0, 14 }, /* 2.26 */
    { 0x0230, 0x12a7880, 0x780, 0x1e0f00, 0xaf6360, 14 }, /* 2.30 */
    { 0x0250, 0x12aa7c0, 0x1840, 0x1e0ca0, 0xaf7700, 14 }, /* 2.50 */
    { 0x0270, 0x12aa7c0, 0x1840, 0x1e0ca0, 0xaf7700, 14 }, /* 2.70 */
    { 0x0300, 0x142c990, 0x3670, 0x2138e0, 0x212ab0, 12 }, /* 3.00 */
    { 0x0310, 0x142c9d0, 0x3630, 0x213920, 0x212af0, 12 }, /* 3.10 */
    { 0x0320, 0x142ce20, 0x31e0, 0x2139d0, 0x212ba0, 12 }, /* 3.20 */
    { 0x0321, 0x142ce20, 0x31e0, 0x2139d0, 0x212ba0, 12 }, /* 3.21 */
    { 0x0400, 0x13bf980, 0x680, 0x226c20, 0x225e40, 12 }, /* 4.00 */
    { 0x0403, 0x13bf990, 0x670, 0x226c20, 0x225e40, 12 }, /* 4.03 */
    { 0x0450, 0x13cb950, 0x6b0, 0x227350, 0x226570, 12 }, /* 4.50 */
    { 0x0451, 0x13cb950, 0x6b0, 0x227350, 0x226570, 12 }, /* 4.51 */
    { 0x0500, 0x14893f0, 0x2c10, 0x2556a0, 0x254900, 12 }, /* 5.00 */
    { 0x0502, 0x14893d0, 0x2c30, 0x2556a0, 0x254900, 12 }, /* 5.02 */
    { 0x0510, 0x148c510, 0x3af0, 0x256570, 0x2557d0, 12 }, /* 5.10 */
    { 0x0550, 0x1490b70, 0x3490, 0x256570, 0x2557d0, 12 }, /* 5.50 */
    { 0x0600, 0x1526ac0, 0x1540, 0x26b9b0, 0x271bb0, 12 }, /* 6.00 */
    { 0x0602, 0x1526ed0, 0x1130, 0x26b9b0, 0x271bb0, 12 }, /* 6.02 */
    { 0x0650, 0x1527440, 0xbc0, 0x26ba20, 0x271c20, 12 }, /* 6.50 */
    { 0x0700, 0x16a8350, 0x3cb0, 0x2852e0, 0x28b690, 12 }, /* 7.00 */
    { 0x0701, 0x16a8350, 0x3cb0, 0x2852e0, 0x28b690, 12 }, /* 7.01 */
    { 0x0720, 0x16a8cf0, 0x3310, 0x2852e0, 0x28b690, 12 }, /* 7.20 */
    { 0x0740, 0x16b6790, 0x1870, 0x2896b0, 0x28fa60, 12 }, /* 7.40 */
    { 0x0760, 0x16b9d90, 0x2270, 0x2896b0, 0x28fa60, 12 }, /* 7.60 */
    { 0x0761, 0x16b9d90, 0x2270, 0x2896b0, 0x28fa60, 12 }, /* 7.61 */
    { 0x0800, 0x1732a90, 0x1570, 0x29a730, 0x2a12f0, 12 }, /* 8.00 */
    { 0x0820, 0x173ee50, 0x11b0, 0x29a9a0, 0x2a1560, 12 }, /* 8.20 */
    { 0x0840, 0x173ee50, 0x11b0, 0x29a9a0, 0x2a1560, 12 }, /* 8.40 */
    { 0x0860, 0x17411b0, 0x2e50, 0x29a750, 0x2a1310, 12 }, /* 8.60 */
    { 0x0900, 0x17ddca0, 0x2360, 0x2b74d0, 0x2be0e0, 12 }, /* 9.00 */
    { 0x0905, 0x17ddca0, 0x2360, 0x2b74d0, 0x2be0e0, 12 }, /* 9.05 */
    { 0x0920, 0x17de380, 0x1c80, 0x2b74d0, 0x2be0e0, 12 }, /* 9.20 */
    { 0x0940, 0x17deb50, 0x14b0, 0x2b7ba0, 0x2be7b0, 12 }, /* 9.40 */
    { 0x0960, 0x17e6f20, 0x10e0, 0x2b7c10, 0x2be820, 12 }, /* 9.60 */
    { 0x1000, 0x17db610, 0x9f0, 0x2b6700, 0x17d1f00, 16 }, /* 10.00 */
    { 0x1001, 0x17db610, 0x9f0, 0x2b6700, 0x17d1f00, 16 }, /* 10.01 */
    { 0x1020, 0x17df8e0, 0x720, 0x2b6700, 0x17d61c0, 16 }, /* 10.20 */
    { 0x1040, 0x17df900, 0x700, 0x2b6760, 0x17d61e0, 16 }, /* 10.40 */
    { 0x1060, 0x17e1180, 0x2e80, 0x2b80c0, 0x17d7a60, 16 }, /* 10.60 */
    { 0x1100, 0x18685a0, 0x3a60, 0x2bd880, 0x2c4e60, 15 }, /* 11.00 */
    { 0x1120, 0x18689a0, 0x3660, 0x2bd930, 0x2c4f10, 15 }, /* 11.20 */
    { 0x1140, 0x186ace0, 0x1320, 0x2be910, 0x2c5ef0, 15 }, /* 11.40 */
    { 0x1160, 0x1873d30, 0x2d0, 0x2c2c10, 0x2ca1f0, 15 }, /* 11.60 */
    { 0x1200, 0x1886360, 0x1ca0, 0x2e0050, 0x2dd100, 12 }, /* 12.00 */
    { 0x1202, 0x1886360, 0x1ca0, 0x2e0050, 0x2dd100, 12 }, /* 12.02 */
    { 0x1220, 0x1887200, 0xe00, 0x2e0050, 0x2dd100, 12 }, /* 12.20 */
    { 0x1240, 0x1887200, 0xe00, 0x2e0050, 0x2dd100, 12 }, /* 12.40 */
    { 0x1260, 0x188dfa0, 0x2060, 0x2e0320, 0x2dd3d0, 12 }, /* 12.60 */
    { 0x1270, 0x188dfa0, 0x2060, 0x2e0320, 0x2dd3d0, 12 }, /* 12.70 */
    { 0x1300, 0x1958090, 0x3f70, 0x31f6e0, 0x31c790, 12 }, /* 13.00 */
    { 0x1320, 0x19619f0, 0x2610, 0x31ff20, 0x31cfd0, 12 }, /* 13.20 */
    { 0x1340, 0x1961b70, 0x2490, 0x3200a0, 0x31d150, 12 }, /* 13.40 */
    { 0x1342, 0x1961b70, 0x2490, 0x3200a0, 0x31d150, 12 }, /* 13.42 */
    { 0x1360, 0x1962700, 0x1900, 0x320c40, 0x31dcf0, 12 }, /* 13.60 */
};

#define SCB_AUTHID_DEBUGGER 0x4800000000010003ull
#define SCB_STR_SIZE 16

// Blob layout (all offsets relative to blob start).
#define SCB_OFF_ARMED   0x01   // imm8 of "mov al, imm"
#define SCB_OFF_TITLE0  0x0c   // movabs rax, title q0
#define SCB_OFF_TITLE1  0x1a   // movabs rax, title q1
#define SCB_OFF_DIR0    0x29   // movabs rax, dir q0
#define SCB_OFF_DIR1    0x38   // movabs rax, dir q1
#define SCB_OFF_ITD     0x57   // movabs r11, installTitleDir
#define SCB_OFF_TRAMP   0x67   // original prologue bytes
#define SCB_BLOB_SIZE   0x90   // tramp offset varies with prologue size

static pthread_mutex_t g_scb_mutex = PTHREAD_MUTEX_INITIALIZER;
static int    g_scb_state;        // 0 unknown, 1 ready, -1 unavailable
static pid_t  g_scb_pid;
static uintptr_t g_scb_bridge;    // remote blob address
static uintptr_t g_scb_ia;        // remote AppInstallAll dispatcher address
static uint8_t  g_scb_orig[16];
static int      g_scb_orig_size;
static int      g_scb_appinst_ready;   // sceAppInstUtilInitialize done

static int scb_remote_read(pid_t pid, uintptr_t addr, void *buf, size_t n) {
    return mdbg_copyout(pid, (intptr_t)addr, buf, n);
}

static uintptr_t scb_vmspace_pmap(uintptr_t vmspace) {
    uint32_t v = kernel_get_fw_version() >> 16;
    if (v >= 0x0100 && v <= 0x0102) return vmspace + 0x2c0;
    if (v >= 0x0105 && v <= 0x0550) return vmspace + 0x2e0;
    if (v >= 0x0600 && v <= 0x1360) return vmspace + 0x2e8;
    return 0;
}

// ShellCore text is execute-only — mdbg_copyin cannot write it on fw > 8.20,
// so writes go through a manual page walk and kernel_copyin on the direct
// map.
static int scb_remote_write(pid_t pid, uintptr_t addr, const void *buf,
                            size_t size) {
    if (!buf || !size) return -1;
    if ((kernel_get_fw_version() >> 16) <= 0x0820)
        return mdbg_copyin(pid, buf, (intptr_t)addr, size);

    intptr_t proc = kernel_get_proc(pid);
    if (!proc) return -1;
    uintptr_t vmspace = (uintptr_t)kernel_getlong(
        proc + (uintptr_t)KERNEL_OFFSET_PROC_P_VMSPACE);
    uintptr_t pmap = vmspace ? scb_vmspace_pmap(vmspace) : 0;
    if (!pmap) return -1;
    uint64_t paging[2];
    if (kernel_copyout((intptr_t)(pmap + 32), paging, sizeof(paging)) != 0 ||
        !paging[0] || !paging[1] || paging[0] <= paging[1])
        return -1;
    const uint64_t cr3 = paging[1];
    const uint64_t dmap = paging[0] - paging[1];

    const uint8_t *src = (const uint8_t *)buf;
    while (size) {
        uint64_t pm = cr3 & 0x000ffffffffff000ull;
        uint64_t phys = ~0ull, limit = 0;
        for (int shift = 39; shift >= 12; shift -= 9) {
            uint64_t idx = (addr >> shift) & 0x1ff;
            pm = kernel_getlong((intptr_t)(dmap + pm + idx * 8));
            if (!(pm & 1)) return -1;
            if ((pm & 0x80) || shift == 12) {
                pm &= (1ull << 52) - (1ull << shift);
                pm |= addr & ((1ull << shift) - 1);
                phys = pm;
                limit = (pm | ((1ull << shift) - 1)) + 1;
                break;
            }
            pm &= 0x000ffffffffff000ull;
        }
        if (phys == ~0ull || limit <= phys) return -1;
        size_t chunk = (size_t)(limit - phys);
        if (chunk > size) chunk = size;
        if (kernel_copyin(src, (intptr_t)(dmap + phys), chunk) != 0)
            return -1;
        addr += chunk; src += chunk; size -= chunk;
    }
    return 0;
}

static int scb_ptrace(int request, pid_t pid, void *addr, int data) {
    static const uint8_t caps[16] = {
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
    pid_t self = getpid();
    uint8_t saved[sizeof(caps)];
    uint64_t auth = kernel_get_ucred_authid(self);
    if (!auth || kernel_get_ucred_caps(self, saved) != 0) return -1;
    if (kernel_set_ucred_authid(self, SCB_AUTHID_DEBUGGER) != 0 ||
        kernel_set_ucred_caps(self, caps) != 0) {
        kernel_set_ucred_authid(self, auth);
        kernel_set_ucred_caps(self, saved);
        return -1;
    }
    int r = ptrace(request, pid, (caddr_t)addr, data);
    kernel_set_ucred_authid(self, auth);
    kernel_set_ucred_caps(self, saved);
    return r;
}

static const scb_fw_t *scb_lookup_fw(void) {
    uint32_t fw = kernel_get_fw_version() >> 16;
    for (size_t i = 0; i < sizeof(k_scb_fw)/sizeof(k_scb_fw[0]); i++)
        if (k_scb_fw[i].fw == fw) return &k_scb_fw[i];
    return NULL;
}

static void scb_set64(uint8_t *blob, int off, uint64_t v) {
    memcpy(blob + off, &v, sizeof(v));
}

// Build the PIC stub:
//   mov al, armed         ; armed flag lives in the imm8
//   test al, al / jz tramp; unarmed calls run the original prologue
//   sub rsp,40; materialize title_id[16]+dir[16] on the stack
//   rdi=title rsi=dir edx=1 ecx=0; call installTitleDir; ret
//   tramp: <original 12 bytes>; movabs r11,ia+patch; jmp r11
static size_t scb_build_blob(uint8_t *b, uintptr_t itd, const uint8_t *orig,
                             int orig_size, uintptr_t ret_addr) {
    memset(b, 0x90, SCB_BLOB_SIZE);
    static const uint8_t head[] = {
        0xB0,0x00,             // mov al, 0            @00 (armed @01)
        0x84,0xC0,             // test al, al          @02
        0x74,0x61,             // jz +0x61 -> 0x67     @04
        0x48,0x83,0xEC,0x28,   // sub rsp, 40          @06
        0x48,0xB8,0,0,0,0,0,0,0,0,  // movabs rax,t0    @0A imm @0C
        0x48,0x89,0x04,0x24,   // mov [rsp], rax       @14
        0x48,0xB8,0,0,0,0,0,0,0,0,  // movabs rax,t1    @18 imm @1A
        0x48,0x89,0x44,0x24,0x08,   // mov [rsp+8],rax  @22
        0x48,0xB8,0,0,0,0,0,0,0,0,  // movabs rax,d0    @27 imm @29
        0x48,0x89,0x44,0x24,0x10,   // mov [rsp+16],rax @31
        0x48,0xB8,0,0,0,0,0,0,0,0,  // movabs rax,d1    @36 imm @38
        0x48,0x89,0x44,0x24,0x18,   // mov [rsp+24],rax @40
        0x48,0x8D,0x3C,0x24,   // lea rdi,[rsp]        @45
        0x48,0x8D,0x74,0x24,0x10,   // lea rsi,[rsp+16] @49
        0xBA,0x01,0x00,0x00,0x00,   // mov edx, 1       @4E
        0x31,0xC9,             // xor ecx, ecx         @53
        0x49,0xBB,0,0,0,0,0,0,0,0,  // movabs r11,itd   @55 imm @57
        0x41,0xFF,0xD3,        // call r11             @5F
        0x48,0x83,0xC4,0x28,   // add rsp, 40          @62
        0xC3                   // ret                  @66
    };
    memcpy(b, head, sizeof(head));   // sizeof(head) == 0x67
    memcpy(b + SCB_OFF_TRAMP, orig, orig_size);
    b[SCB_OFF_TRAMP + orig_size] = 0x49;      // movabs r11
    b[SCB_OFF_TRAMP + orig_size + 1] = 0xBB;
    scb_set64(b, SCB_OFF_TRAMP + orig_size + 2, ret_addr);
    b[SCB_OFF_TRAMP + orig_size + 10] = 0x41; // jmp r11
    b[SCB_OFF_TRAMP + orig_size + 11] = 0xFF;
    b[SCB_OFF_TRAMP + orig_size + 12] = 0xE3;
    scb_set64(b, SCB_OFF_ITD, itd);
    return SCB_OFF_TRAMP + orig_size + 13;
}

static const uint8_t k_scb_prologue[] = {0x55, 0x48, 0x89, 0xE5};

static int scb_verify_remote(pid_t pid, uintptr_t addr, const void *exp,
                             size_t n) {
    uint8_t tmp[64];
    while (n) {
        size_t c = n < sizeof(tmp) ? n : sizeof(tmp);
        if (scb_remote_read(pid, addr, tmp, c) != 0 ||
            memcmp(tmp, exp, c) != 0)
            return -1;
        addr += c; exp = (const uint8_t *)exp + c; n -= c;
    }
    return 0;
}

// The cave is shared ground: other payloads keep their code at the very same
// address. It is ours to write only while empty, or holding our own leftover.
static int scb_cave_free(pid_t pid, uintptr_t cave) {
    static const uint8_t ours[] = {0x84,0xC0,0x74,0x61,0x48,0x83,0xEC,0x28};
    uint8_t cur[SCB_BLOB_SIZE];
    if (scb_remote_read(pid, cave, cur, sizeof(cur)) != 0) return 0;
    if (cur[0] == 0xB0 && !memcmp(cur + 2, ours, sizeof(ours))) return 1;
    for (size_t i = 0; i < sizeof(cur); i++)
        if (cur[i]) return 0;
    return 1;
}

static int scb_attach(pid_t pid) {
    if (scb_ptrace(PT_ATTACH, pid, NULL, 0) != 0) return -1;
    int st = 0;
    pid_t w;
    do { w = waitpid(pid, &st, 0); } while (w < 0 && errno == EINTR);
    if (w == pid && WIFSTOPPED(st)) return 0;
    scb_ptrace(PT_DETACH, pid, NULL, 0);
    return -1;
}

// Put ShellCore back the way it was found, so nothing of ours stays behind for
// another payload to trip over. keep_code: a stuck call may still be inside it.
static void scb_remove_bridge(pid_t pid, int keep_code) {
    if (!g_scb_bridge) return;
    if (scb_attach(pid) != 0) {
        dbg_log("scb: could not attach to remove the bridge\n");
        return;
    }
    if (scb_remote_write(pid, g_scb_ia, g_scb_orig, g_scb_orig_size) == 0) {
        static const uint8_t zero[SCB_BLOB_SIZE];
        if (!keep_code)
            scb_remote_write(pid, g_scb_bridge, zero, sizeof(zero));
        g_scb_bridge = 0;
        g_scb_state = 0;
        dbg_log("scb: bridge removed\n");
    }
    scb_ptrace(PT_DETACH, pid, NULL, 0);
}

// Attach, write the bridge blob, patch the dispatcher head, detach.
static int scb_install_bridge(pid_t pid, const scb_fw_t *fw,
                              uintptr_t base) {
    uintptr_t cave = base + fw->cave_off;
    uintptr_t ia   = base + fw->ia_off;
    uintptr_t itd  = base + fw->itd_off;

    // mdbg_copyout requires an active debugger session on the target —
    // attach BEFORE any remote read.
    if (scb_ptrace(PT_ATTACH, pid, NULL, 0) != 0) {
        dbg_log("scb: ptrace attach failed\n");
        return -5;
    }
    int st = 0;
    pid_t w;
    do { w = waitpid(pid, &st, 0); } while (w < 0 && errno == EINTR);
    int ok = 0;
    int stage = 2;
    int have_orig = 0;
    int foreign = 0;
    if (w == pid && WIFSTOPPED(st)) {
        if (scb_verify_remote(pid, itd, k_scb_prologue, 4) == 0) {
            stage = 3;
            // Recover a stale self-install: a previous run may have left the
            // dispatcher patched — the hook lives in ShellCore memory and
            // survives payload restarts. If ia already jumps to OUR cave,
            // the original prologue is recoverable from the blob's tramp.
            uint8_t cur[16] = {0};
            if (scb_remote_read(pid, ia, cur, sizeof(cur)) == 0 &&
                cur[0] == 0x48 && cur[1] == 0xB8 &&
                cur[10] == 0xFF && cur[11] == 0xE0) {
                uint64_t dst;
                memcpy(&dst, cur + 2, 8);
                if (dst == cave) {
                    uint8_t head[8] = {0};
                    if (scb_remote_read(pid, cave, head, sizeof(head)) == 0 &&
                        head[0] == 0xB0 && head[2] == 0x84 &&
                        head[3] == 0xC0 && head[4] == 0x74 &&
                        scb_remote_read(pid, cave + SCB_OFF_TRAMP,
                                        g_scb_orig, fw->ia_patch) == 0) {
                        g_scb_orig_size = fw->ia_patch;
                        have_orig = 1;
                        dbg_log("scb: recovered stale self-hook\n");
                    } else {
                        dbg_log("scb: foreign bridge at cave — bail\n");
                        foreign = 1;
                    }
                } else {
                    dbg_log("scb: foreign hook on dispatcher — bail\n");
                    foreign = 1;
                }
            } else if (scb_verify_remote(pid, ia, k_scb_prologue, 4) == 0 &&
                       scb_remote_read(pid, ia, g_scb_orig, fw->ia_patch) == 0) {
                if (scb_cave_free(pid, cave)) {
                    g_scb_orig_size = fw->ia_patch;
                    have_orig = 1;
                } else {
                    dbg_log("scb: cave in use by another payload — left alone\n");
                    foreign = 1;
                }
            }
            if (have_orig) {
                stage = 4;
                uint8_t blob[SCB_BLOB_SIZE];
                size_t blob_size = scb_build_blob(blob, itd, g_scb_orig,
                                                  g_scb_orig_size,
                                                  ia + g_scb_orig_size);
                if (blob_size <= fw->cave_size) {
                    stage = 5;
                    if (scb_remote_write(pid, cave, blob, blob_size) == 0 &&
                        scb_verify_remote(pid, cave, blob, blob_size) == 0) {
                        uint8_t patch[16];
                        memset(patch, 0x90, sizeof(patch));
                        patch[0] = 0x48; patch[1] = 0xB8;      // movabs rax
                        uint64_t dst = cave;
                        memcpy(patch + 2, &dst, 8);
                        patch[10] = 0xFF; patch[11] = 0xE0;    // jmp rax
                        if (fw->ia_patch <= (int)sizeof(patch) &&
                            scb_remote_write(pid, ia, patch, fw->ia_patch) == 0 &&
                            scb_verify_remote(pid, ia, patch, fw->ia_patch) == 0) {
                            ok = 1;
                        } else {
                            // A partial dispatcher patch would crash
                            // ShellCore on the next AppInstallAll — put
                            // the original bytes back.
                            scb_remote_write(pid, ia, g_scb_orig,
                                             g_scb_orig_size);
                        }
                    }
                }
            }
        }
    }
    scb_ptrace(PT_DETACH, pid, NULL, 0);
    if (foreign) return -7;
    if (!ok) {
        dbg_kv("scb: install failed stage=", (unsigned long)stage);
        return -stage;
    }
    g_scb_bridge = cave;
    g_scb_ia = ia;
    return 0;
}

// Returns 1 when the bridge is present and the dispatcher still jumps to it.
static int scb_hook_alive(pid_t pid) {
    if (pid <= 0 || !g_scb_bridge) return 0;
    uint8_t cur[16];
    if (scb_remote_read(pid, g_scb_ia, cur, g_scb_orig_size) != 0)
        return 0;
    if (cur[0] != 0x48 || cur[1] != 0xB8) return 0;
    uint64_t dst;
    memcpy(&dst, cur + 2, 8);
    return dst == g_scb_bridge;
}

static int scb_ensure(void) {
    if (g_scb_state == 1) {
        pid_t cur = proc_find_name("SceShellCore");
        if (cur > 0 && cur == g_scb_pid && scb_hook_alive(cur))
            return 0;
        g_scb_state = 0;   // ShellCore restarted or hook lost — reinstall
    }
    const scb_fw_t *fw = scb_lookup_fw();
    if (!fw) { dbg_kv("scb: fw lookup miss fw=", kernel_get_fw_version()); g_scb_state = -1; return -1; }
    pid_t pid = proc_find_name("SceShellCore");
    if (pid <= 0) pid = proc_find_name("SceShellCore.elf");
    if (pid <= 0) { dbg_kv("scb: pid lookup failed rc=", (unsigned long)pid); g_scb_state = -1; return -2; }
    uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
    dbg_kx("scb: pid=", (unsigned long)pid);
    dbg_kx("scb: base=", (unsigned long)base);
    if (!base) { g_scb_state = -1; return -3; }
    int rc = scb_install_bridge(pid, fw, base);
    if (rc != 0) { g_scb_state = -1; return rc; }
    g_scb_pid = pid;
    g_scb_state = 1;
    return 0;
}

// One-time AppInstUtil client init (needed before AppInstallAll reaches the
// daemon). Watchdog-guarded: a wedged IPC marks the bridge unusable instead
// of hanging the server.
static int scb_appinst_init(void) {
    if (g_scb_appinst_ready) return 0;
    int rc = wdg_fn_call((void*)sceAppInstUtilInitialize, NULL, NULL, NULL,
                         NULL, 30000);
    if (rc == 0 || rc == (int)0x80990001) {
        g_scb_appinst_ready = 1;
        return 0;
    }
    return -1;
}

// Register title_id from /user/app/<id> through ShellCore's own
// installTitleDir — daemon writes the DB rows and notifies ShellUI itself.
// Returns the installTitleDir result (0 success, 0x80990002 "restored").
static int scb_register_title(const char *title_id) {
    // a running mounter has its own code in ShellCore: do not even attach
    if (other_mounter_running()) return -0x5000;
    pthread_mutex_lock(&g_scb_mutex);
    int result = -1;
    int erc = scb_ensure();
    if (erc != 0) { result = -0x1000 + erc; goto out; }
    if (scb_appinst_init() != 0) { result = -0x2000; goto out; }

    pid_t pid = g_scb_pid;
    uint8_t str[SCB_STR_SIZE * 2];
    memset(str, 0, sizeof(str));
    snprintf((char*)str, SCB_STR_SIZE, "%s", title_id);
    snprintf((char*)str + SCB_STR_SIZE, SCB_STR_SIZE, "/user/app/");
    // The four qword immediates sit inside movabs opcodes — not contiguous.
    if (scb_remote_write(pid, g_scb_bridge + SCB_OFF_TITLE0, str, 8) != 0 ||
        scb_remote_write(pid, g_scb_bridge + SCB_OFF_TITLE1, str + 8, 8) != 0 ||
        scb_remote_write(pid, g_scb_bridge + SCB_OFF_DIR0, str + SCB_STR_SIZE, 8) != 0 ||
        scb_remote_write(pid, g_scb_bridge + SCB_OFF_DIR1, str + SCB_STR_SIZE + 8, 8) != 0) {
        result = -0x3000;
        goto out;
    }
    uint8_t armed = 1;
    if (scb_remote_write(pid, g_scb_bridge + SCB_OFF_ARMED, &armed, 1) != 0) {
        result = -0x4000;
        goto out;
    }
    result = wdg_fn_call((void*)sceAppInstUtilAppInstallAll, NULL, NULL,
                         NULL, NULL, 30000);
    armed = 0;
    scb_remote_write(pid, g_scb_bridge + SCB_OFF_ARMED, &armed, 1);
    scb_remove_bridge(pid, result == -2);   // -2: wedged IPC
out:
    pthread_mutex_unlock(&g_scb_mutex);
    return result;
}

// Register/unregister a title directly in app.db — used ONLY when etaHEN is
// absent (daemon IPC would wedge). Watchdog-guarded like every risky call.
typedef struct { int mode; char title_id[16]; char game_path[PATH_MAX]; int rc; }
    appdb_job_t;
static int appdb_job_work(appdb_job_t *j) {
    j->rc = appdb_register_work(j->mode, j->title_id, j->game_path);
    return 0;
}
static int appdb_direct_register(const char *title_id, const char *game_path) {
    appdb_job_t *j = (appdb_job_t *)calloc(1, sizeof(*j));
    if (!j) return -1;
    j->mode = 1;
    snprintf(j->title_id, sizeof(j->title_id), "%s", title_id);
    g_ui_dirty = 1;   // direct write — ShellUI won't notice on its own
    if (game_path) snprintf(j->game_path, sizeof(j->game_path), "%s", game_path);
    int wrc = wdg_fn_call((void*)appdb_job_work, j, NULL, NULL, NULL, 15000);
    int rc = (wrc == 0) ? j->rc : -2;
    if (wrc != -2) free(j);   // timeout → parked worker owns it
    return rc;
}

// Is this title already in tbl_contentinfo? Lets the remount path skip the
// idempotent DELETE+INSERT when the row exists — otherwise every "Mount
// Games" click rewrites identical rows and forces a pointless UI refresh.
static int appdb_title_exists(const char *title_id) {
    sqlite3 *db = NULL;
    if (sqlite3_open("/system_data/priv/mms/app.db", &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return 0;   // treat unreadable as missing → heal path runs
    }
    sqlite3_busy_timeout(db, 3000);
    sqlite3_stmt *st = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db,
            "SELECT 1 FROM tbl_contentinfo WHERE titleId=? LIMIT 1",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
        found = (sqlite3_step(st) == SQLITE_ROW);
    }
    sqlite3_finalize(st);
    sqlite3_close(db);
    return found;
}

// Look up the per-user tbl_iconinfo_* name — shared by the helpers below.
static int appdb_icon_table(sqlite3 *db, char *out, size_t out_sz) {
    sqlite3_stmt *st = NULL;
    int ok = 0;
    if (sqlite3_prepare_v2(db,
            "SELECT name FROM sqlite_master WHERE type='table' "
            "AND name LIKE 'tbl_iconinfo_%' LIMIT 1",
            -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            snprintf(out, out_sz, "%s", (const char *)sqlite3_column_text(st, 0));
            ok = 1;
        }
    }
    sqlite3_finalize(st);
    return ok;
}

// 1 when the icon row exists AND carries a real lastAccessIndex. Rows written
// before the index was assigned sit at 0 → invisible past the home row's end.
static int appdb_icon_index_ok(const char *title_id) {
    sqlite3 *db = NULL;
    if (sqlite3_open("/system_data/priv/mms/app.db", &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return 1;   // unreadable → don't churn heals on a guess
    }
    sqlite3_busy_timeout(db, 3000);
    char icon_tbl[64] = "";
    int ok = 0;
    if (appdb_icon_table(db, icon_tbl, sizeof(icon_tbl))) {
        char q[256];
        sqlite3_stmt *st = NULL;
        snprintf(q, sizeof(q),
            "SELECT (lastAccessIndex > 0) FROM %s WHERE titleId=? LIMIT 1",
            icon_tbl);
        if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
            ok = (sqlite3_step(st) == SQLITE_ROW) && sqlite3_column_int(st, 0);
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok;
}

// Move an already-registered title to the front of the home ordering —
// heals rows that were registered with lastAccessIndex=0.
static int appdb_bump_icon_index(const char *title_id) {
    g_ui_dirty = 1;
    sqlite3 *db = NULL;
    if (sqlite3_open("/system_data/priv/mms/app.db", &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -1;
    }
    sqlite3_busy_timeout(db, 3000);
    char icon_tbl[64] = "", q[256];
    int rc = -2;
    if (appdb_icon_table(db, icon_tbl, sizeof(icon_tbl))) {
        long long next_idx = 1;
        sqlite3_stmt *st = NULL;
        snprintf(q, sizeof(q), "SELECT MAX(lastAccessIndex) FROM %s", icon_tbl);
        if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
            if (sqlite3_step(st) == SQLITE_ROW)
                next_idx = sqlite3_column_int64(st, 0) + 1;
            sqlite3_finalize(st);
        }
        snprintf(q, sizeof(q),
            "UPDATE %s SET lastAccessIndex=%lld WHERE titleId=?", icon_tbl,
            next_idx);
        st = NULL;
        if (sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, title_id, -1, SQLITE_STATIC);
            rc = (sqlite3_step(st) == SQLITE_DONE) ? 0 : -3;
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return rc;
}
static int appdb_direct_unregister(const char *title_id) {
    appdb_job_t *j = (appdb_job_t *)calloc(1, sizeof(*j));
    if (!j) return -1;
    j->mode = 0;
    snprintf(j->title_id, sizeof(j->title_id), "%s", title_id);
    int wrc = wdg_fn_call((void*)appdb_job_work, j, NULL, NULL, NULL, 15000);
    int rc = (wrc == 0) ? j->rc : -2;
    if (wrc != -2) free(j);
    return rc;
}

// ---------------- JSON HELPER ----------------
static int extract_json_string(const char* json, const char* key,
                               char* out, size_t out_size) {
    char search[64];
    snprintf(search, sizeof(search), "\"%s\"", key);

    const char* p = strstr(json, search);
    if (!p) return -1;

    p = strchr(p + strlen(search), ':');
    if (!p) return -1;

    while (*++p && isspace(*p));
    if (*p != '"') return -1;
    p++;

    size_t i = 0;
    while (i < out_size - 1 && p[i] && p[i] != '"') {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
    return 0;
}

// Extract an integer value for "key" — handles both bare numbers and
// quoted values (e.g. "requiredSystemSoftwareVersion":"0x1240...").
// Returns 0 on success. Hex ("0x…") is accepted via base-0 strtoull.
static int extract_json_int(const char* json, const char* key,
                            unsigned long long* out) {
    char search[64];
    snprintf(search, sizeof(search), "\"%s\"", key);
    const char* p = strstr(json, search);
    if (!p) return -1;
    p = strchr(p + strlen(search), ':');
    if (!p) return -1;
    while (*++p && isspace(*p));
    if (*p == '"') {
        char tmp[64]; size_t i = 0;
        p++;
        while (i < sizeof(tmp) - 1 && p[i] && p[i] != '"') {
            tmp[i] = p[i];
            i++;
        }
        tmp[i] = 0;
        *out = strtoull(tmp, NULL, 0);
        return 0;
    }
    if (*p == '-' || isdigit((unsigned char)*p)) {
        *out = strtoull(p, NULL, 0);
        return 0;
    }
    return -1;
}

// Extract a raw nested JSON object for "key" (e.g. "ageLevel":{...}) —
// copies "{...}" including braces into out. Depth counter handles nesting.
static int extract_json_object(const char* json, const char* key,
                               char* out, size_t out_size) {
    char search[64];
    snprintf(search, sizeof(search), "\"%s\"", key);
    const char* p = strstr(json, search);
    if (!p) return -1;
    p = strchr(p + strlen(search), ':');
    if (!p) return -1;
    while (*++p && isspace(*p));
    if (*p != '{') return -1;

    int depth = 0, in_str = 0;
    size_t i = 0;
    for (const char* q = p; *q; q++) {
        char c = *q;
        if (in_str) {
            if (c == '\\' && q[1]) { if (i < out_size - 1) out[i++] = c; q++; c = *q; if (i < out_size - 1) out[i++] = c; continue; }
            if (c == '"') in_str = 0;
        } else {
            if (c == '"') in_str = 1;
            else if (c == '{') depth++;
            else if (c == '}') { depth--; if (depth == 0) { if (i < out_size - 1) out[i++] = c; break; } }
        }
        if (i < out_size - 1) out[i++] = c;
    }
    out[i] = 0;
    return (depth == 0) ? 0 : -1;
}

// ---------------- SFO READER FOR PS4 ----------------
typedef struct {
    uint16_t key_offset;
    uint16_t type;
    uint32_t size;
    uint32_t max_size;
    uint32_t data_offset;
} sfo_entry_t;

// Generic SFO string lookup — reads `want_key` ("TITLE_ID", "TITLE", ...)
static int read_sfo_string(const char* path, const char* want_key,
                           char* out, size_t size)
{
    FILE* f = fopen(path, "rb");
    if (!f) return -1;

    uint32_t magic, version, key_off, data_off, count;
    if (fread(&magic, 4, 1, f) != 1 ||
        fread(&version, 4, 1, f) != 1 ||
        fread(&key_off, 4, 1, f) != 1 ||
        fread(&data_off, 4, 1, f) != 1 ||
        fread(&count, 4, 1, f) != 1) {
        fclose(f);
        return -1;
    }

    if (magic != 0x46535000) {
        fclose(f);
        return -1;
    }

    for (uint32_t i = 0; i < count; i++) {
        sfo_entry_t entry;
        if (fseek(f, 0x14 + i * sizeof(sfo_entry_t), SEEK_SET) != 0) continue;
        if (fread(&entry, sizeof(sfo_entry_t), 1, f) != 1) continue;

        char key[128] = {};
        if (fseek(f, key_off + entry.key_offset, SEEK_SET) != 0) continue;
        if (fread(key, 1, sizeof(key) - 1, f) <= 0) continue;

        for (int k = 0; k < sizeof(key); k++) {
            if (key[k] == '\0' || !isprint(key[k])) {
                key[k] = '\0';
                break;
            }
        }

        if (strcmp(key, want_key) == 0) {
            if (fseek(f, data_off + entry.data_offset, SEEK_SET) != 0) continue;
            size_t rlen = (entry.size < size - 1) ? entry.size : size - 1;
            if (fread(out, 1, rlen, f) <= 0) continue;
            out[rlen] = '\0';

            // trim trailing NUL/space only — UTF-8 names must survive
            for (int j = rlen - 1; j >= 0; j--) {
                if (out[j] == '\0' || out[j] == ' ' || out[j] == '\t')
                    out[j] = '\0';
                else
                    break;
            }

            fclose(f);
            return 0;
        }
    }

    fclose(f);
    return -1;
}

static int read_title_id_from_sfo(const char* path,
                                 char* title_id,
                                 size_t size)
{
    return read_sfo_string(path, "TITLE_ID", title_id, size);
}

// ---------------- GET GAME REGION ----------------
static const char* get_game_region(const char* title_id) {
    if (!title_id || strlen(title_id) < 4) return "Unknown";
    
    if (strncmp(title_id, "PPSA", 4) == 0) {
        char region_code = title_id[4];
        switch (region_code) {
            case '0': return "US";
            case '1': return "EU";
            case '2': return "JP";
            case '3': return "Asia";
            case '4': return "UK";
            case '5': return "KR";
            default: return "World";
        }
    }
    
    if (strncmp(title_id, "CUSA", 4) == 0) {
        char region_code = title_id[4];
        switch (region_code) {
            case '0': return "US";
            case '1': return "EU";
            case '2': return "JP";
            case '3': return "Asia";
            case '4': return "UK";
            case '5': return "KR";
            default: return "World";
        }
    }
    
    if (strncmp(title_id, "NPXS", 4) == 0) return "System";
    if (strncmp(title_id, "NPWR", 4) == 0) return "World";
    
    return "Unknown";
}

// ---------------- GET GAME NAME ----------------
static int get_game_name_from_json(const char* json_path, char* name, size_t size) {
    FILE* f = fopen(json_path, "rb");
    if (!f) return -1;

    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (len <= 0 || len > 1024 * 1024) {
        fclose(f);
        return -1;
    }

    char* buf = (char*)malloc(len + 1);
    if (!buf) { fclose(f); return -1; }

    fread(buf, 1, len, f);
    buf[len] = '\0';
    fclose(f);

    if (extract_json_string(buf, "contentName", name, size) == 0) {
        name[strcspn(name, "\r\n")] = '\0';
        free(buf);
        return 0;
    }
    
    if (extract_json_string(buf, "titleName", name, size) == 0) {
        name[strcspn(name, "\r\n")] = '\0';
        free(buf);
        return 0;
    }
    
    const char* title_search = strstr(buf, "\"titleName\"");
    if (title_search) {
        const char* colon = strchr(title_search, ':');
        if (colon) {
            colon++;
            while (*colon == ' ' || *colon == '\t' || *colon == '\n' || *colon == '\r') colon++;
            if (*colon == '\"') {
                colon++;
                const char* end_quote = strchr(colon, '\"');
                if (end_quote && (end_quote - colon) < (long)size) {
                    memcpy(name, colon, end_quote - colon);
                    name[end_quote - colon] = '\0';
                    free(buf);
                    return 0;
                }
            }
        }
    }

    free(buf);
    return -1;
}

// ---------------- GET TITLE_ID ----------------
static int get_title_id_from_dir(const char* game_dir, char* title_id, size_t size) {
    char path[PATH_MAX];

    snprintf(path, sizeof(path), "%s/sce_sys/param.json", game_dir);
    FILE* f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);

        if (len > 0 && len < 1024 * 1024) {
            char* buf = (char*)malloc(len + 1);
            if (buf) {
                fread(buf, 1, len, f);
                buf[len] = '\0';

                if (extract_json_string(buf, "titleId", title_id, size) == 0 ||
                    extract_json_string(buf, "title_id", title_id, size) == 0) {
                    title_id[strcspn(title_id, "\r\n")] = '\0';
                    free(buf);
                    fclose(f);
                    return 0;
                }
                free(buf);
            }
        }
        fclose(f);
    }

    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", game_dir);
    return read_title_id_from_sfo(path, title_id, size);
}

// ---------------- PATCH DRM (PS5 only) ----------------
static int fix_application_drm_type(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;

    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (len <= 0 || len > 1024 * 1024) {
        fclose(f);
        return -1;
    }

    char* buf = (char*)malloc(len + 1);
    if (!buf) { fclose(f); return -1; }

    fread(buf, 1, len, f);
    buf[len] = '\0';
    fclose(f);

    const char* key = "\"applicationDrmType\"";
    char* p = strstr(buf, key);
    if (!p) { free(buf); return 0; }

    char* colon = strchr(p + strlen(key), ':');
    char* q1 = colon ? strchr(colon, '"') : NULL;
    char* q2 = q1 ? strchr(q1 + 1, '"') : NULL;
    if (!q1 || !q2) { free(buf); return -1; }

    if ((q2 - q1 - 1) == strlen("standard") &&
        !strncmp(q1 + 1, "standard", strlen("standard"))) {
        free(buf);
        return 0;
    }

    size_t new_len = (q1 - buf) + 1 + strlen("standard") + 1 + strlen(q2 + 1);
    char* out = (char*)malloc(new_len + 1);
    if (!out) { free(buf); return -1; }

    memcpy(out, buf, q1 - buf + 1);
    memcpy(out + (q1 - buf + 1), "standard", strlen("standard"));
    strcpy(out + (q1 - buf + 1 + strlen("standard")), q2);

    f = fopen(path, "wb");
    if (!f) { free(buf); free(out); return -1; }

    fwrite(out, 1, strlen(out), f);
    fclose(f);

    free(buf);
    free(out);
    return 1;
}

// ---------------- CHECK IF ALREADY MOUNTED ----------------
static int is_game_already_mounted(const char* title_id, const char* game_path) {
    char mount_lnk_path[PATH_MAX];
    char system_ex_app[PATH_MAX];
    
    snprintf(mount_lnk_path, sizeof(mount_lnk_path), 
             "/user/app/%s/mount.lnk", title_id);
    
    FILE* f = fopen(mount_lnk_path, "r");
    if (f) {
        char existing_path[PATH_MAX] = {};
        if (fgets(existing_path, sizeof(existing_path), f)) {
            existing_path[strcspn(existing_path, "\r\n")] = '\0';
            fclose(f);
            
            if (strcmp(existing_path, game_path) == 0) {
                snprintf(system_ex_app, sizeof(system_ex_app),
                         "/system_ex/app/%s", title_id);
                if (is_mounted(system_ex_app)) {
                    return 1;
                }
            }
        } else {
            fclose(f);
        }
    }
    
    return 0;
}

// Full title cleanup (dump_installer order) — defined after the unmount handler.
static int full_title_cleanup(const char *title_id, void (*progress)(const char *));
static void unregister_title_async(const char *title_id);

// ---------------- EXECUTE PERMISSION REPAIR ----------------
// Permissions only mean something on the console's own filesystems, so USB
// (exFAT) and read-only image mounts are skipped.
static int is_writable_local_fs(const char *path) {
    struct statfs fs;
    if (statfs(path, &fs) != 0 || (fs.f_flags & MNT_RDONLY)) return 0;
    if (!strcmp(fs.f_fstypename, "nullfs")) {
        char src[PATH_MAX];
        snprintf(src, sizeof(src), "%s", fs.f_mntfromname);
        if (src[0] != '/' || statfs(src, &fs) != 0 || (fs.f_flags & MNT_RDONLY))
            return 0;
    }
    return !strcmp(fs.f_fstypename, "ufs") || !strcmp(fs.f_fstypename, "bfs");
}

// The loader rejects eboot.bin / PRX modules without execute bits, and FTP or
// archive copies often drop them. Only the x bits are added.
static void repair_exec_bits(const char *dir, int depth, int *fixed) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        const char *dot = strrchr(e->d_name, '.');
        int module = (dot && (!strcasecmp(dot, ".prx") || !strcasecmp(dot, ".sprx"))) ||
                     (depth == 0 && !strcasecmp(e->d_name, "eboot.bin"));
        if (!module && e->d_type != DT_DIR && e->d_type != DT_UNKNOWN) continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 8) repair_exec_bits(p, depth + 1, fixed);
        } else if (module && S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0111) {
            if (chmod(p, (st.st_mode & 07777) | 0111) == 0) (*fixed)++;
        }
    }
    closedir(d);
}

// ---------------- PROCESS ONE GAME ----------------
static int process_game(const char* game_path, char* game_name_out, size_t name_size, char* title_id_out, size_t tid_size, const char* backport_root) {
    char title_id[12] = {};
    char game_name[256] = "Unknown Game";
    char system_ex_app[PATH_MAX];
    char user_app_dir[PATH_MAX];
    char src_sce_sys[PATH_MAX];
    char mount_lnk_path[PATH_MAX];
    char param_json_path[PATH_MAX];

    // Check sce_sys directory exists
    char sce_sys_check[PATH_MAX];
    snprintf(sce_sys_check, sizeof(sce_sys_check), "%s/sce_sys", game_path);
    struct stat sce_st;
    if (stat(sce_sys_check, &sce_st) != 0 || !S_ISDIR(sce_st.st_mode)) {
        return -1;
    }

    if (get_title_id_from_dir(game_path, title_id, sizeof(title_id))) {
        return -1;
    }

    // Duplicate detection
    if (is_duplicate_title(title_id)) {
        return 3;
    }

    {
        char chk[128];
        snprintf(chk, sizeof(chk), "Checking %s...", title_id);
        send_progress_message(chk);
    }

    // Copy title_id out if requested
    if (title_id_out && tid_size > 0) {
        strncpy(title_id_out, title_id, tid_size - 1);
        title_id_out[tid_size - 1] = '\0';
    }

    snprintf(param_json_path, sizeof(param_json_path),
             "%s/sce_sys/param.json", game_path);
    
    if (get_game_name_from_json(param_json_path, game_name, sizeof(game_name)) != 0) {
        snprintf(game_name, sizeof(game_name), "%s", title_id);
    }
    
    const char* region = get_game_region(title_id);
    
    if (game_name_out && name_size > 0) {
        snprintf(game_name_out, name_size, "%s [%s]", game_name, region);
    }
    
    snprintf(system_ex_app, sizeof(system_ex_app),
             "/system_ex/app/%s", title_id);
    if (title_is_foreign(title_id) && is_mounted(system_ex_app)) {
        char chk[128];
        snprintf(chk, sizeof(chk), "%s: mounted by another tool, left as it is",
                 title_id);
        send_progress_message(chk);
        track_mounted_title(title_id);
        return 5;
    }

    if (is_game_already_mounted(title_id, game_path)) {
        mark_title_ours(title_id, game_path);
        // Under kstuff a previous attempt may have mounted fine but never
        // written the registry row — heal ONLY if the row is actually
        // missing, so repeat mounts touch nothing and need no UI refresh.
        // Rows registered before lastAccessIndex was assigned exist but
        // render past the home row's edge — bump them to the front instead
        // of rewriting the whole registration.
        if (!etahen_present()) {
            if (!appdb_title_exists(title_id)) {
                int brc = scb_register_title(title_id);
                if (brc == 0 || brc == (int)0x80990002)
                    g_healed_registrations++;   /* daemon path: no dirty */
                else if (appdb_direct_register(title_id, game_path) == 0)
                    g_healed_registrations++;
            } else if (!appdb_icon_index_ok(title_id)) {
                if (appdb_bump_icon_index(title_id) == 0)
                    g_healed_registrations++;
            }
        }
        track_mounted_title(title_id);
        return 2;
    }

    fix_application_drm_type(param_json_path);

    if (is_writable_local_fs(game_path)) {
        int fixed = 0;
        repair_exec_bits(game_path, 0, &fixed);
        if (fixed) {
            char chk[128];
            snprintf(chk, sizeof(chk), "%s: added execute permission to %d file(s)",
                     title_id, fixed);
            send_progress_message(chk);
        }
    }

    snprintf(system_ex_app, sizeof(system_ex_app),
             "/system_ex/app/%s", title_id);

    mkdir(system_ex_app, 0755);

    if (is_mounted(system_ex_app)) {
        {
            char chk[128];
            snprintf(chk, sizeof(chk), "%s: unmounting stale mount...", title_id);
            send_progress_message(chk);
        }
        unmount_stack_guarded(system_ex_app);
    }

    {
        char chk[128];
        snprintf(chk, sizeof(chk), "%s: mounting game data...", title_id);
        send_progress_message(chk);
    }
    if (mount_nullfs(game_path, system_ex_app)) {
        {
            char chk[128];
            snprintf(chk, sizeof(chk), "%s: ERROR - mount failed", title_id);
            send_progress_message(chk);
        }
        return -1;
    }

    // Backport overlay: <scan_root>/backports/<TITLE_ID>* supplies patched
    // files that transparently cover the mounted game (ShadowMount layout).
    // Non-fatal — a title whose backport fails to mount still runs unpatched.
    {
        char bp[PATH_MAX];
        if (resolve_backport_dir(backport_root, title_id, bp, sizeof(bp))) {
            if (mount_unionfs_overlay(bp, system_ex_app) == 0) {
                char chk[160];
                snprintf(chk, sizeof(chk), "%s: backport applied", title_id);
                send_progress_message(chk);
            } else {
                char chk[160];
                snprintf(chk, sizeof(chk), "%s: backport mount failed errno=%d",
                         title_id, errno);
                send_progress_message(chk);
            }
        }
    }

    // ========================================================================
    // dump_installer EXACT sequence (lines 409-439 of EchoStretch's main.c):
    // 1. Initialize + UnInstall FIRST (before any copy)
    // 2. update_trophy (before copy)
    // 3. mkdir /user/app + sce_sys
    // 4. copy_dir + copy_sce_sys_to_appmeta
    // 5. install_app LAST (after all copies)
    // ========================================================================

    snprintf(src_sce_sys, sizeof(src_sce_sys),
             "%s/sce_sys", game_path);

    // v7.2.4: Removed pre-mount Initialize + UnInstall calls.
    // These daemon IPC calls triggered ShellCore to refresh the home screen,
    // causing visible flicker even when mounting a single game.
    // They're unnecessary — AppInstallTitleDir handles duplicates
    // internally, and our direct SQLite path already DELETEs before INSERT.
    // The old calls were:
    //   sceAppInstUtilInitialize()
    //   sceAppInstUtilAppUnInstall(title_id)
    // Keeping this comment for history.

    // Step 2: Update trophy and sound data (dump_installer: lines 413-414)
    update_trophy(title_id, src_sce_sys);
    update_snd0info(title_id);

    // Step 3: Create directories (dump_installer: lines 426-430)
    snprintf(user_app_dir, sizeof(user_app_dir),
             "/user/app/%s", title_id);
    char user_sce_sys[PATH_MAX];
    snprintf(user_sce_sys, sizeof(user_sce_sys),
             "%s/sce_sys", user_app_dir);

    mkdir(user_app_dir, 0755);
    mkdir(user_sce_sys, 0755);

    // Step 4: Copy files (dump_installer: lines 433-435)
    {
        char chk[128];
        snprintf(chk, sizeof(chk), "%s: copying sce_sys files...", title_id);
        send_progress_message(chk);
    }
    copy_dir(src_sce_sys, user_sce_sys);
    copy_sce_sys_to_appmeta(src_sce_sys, title_id);

    // Step 5: Install app (dump_installer: line 439)
    // This calls install_app which tries AppInstallTitleDir first,
    // then falls back to AppInstallAll for FW 12.00+
    {
        char chk[128];
        snprintf(chk, sizeof(chk), "%s: installing...", title_id);
        send_progress_message(chk);
    }
    int reg_rc = register_title(title_id, game_path);
    {
        char chk[128];
        snprintf(chk, sizeof(chk), "%s: registration result=%d", title_id, reg_rc);
        send_progress_message(chk);
    }
    if (reg_rc == -2 || reg_rc == -3 || reg_rc == -4) {
        send_notification(reg_rc == -4
            ? "Mount: the console's app service is not available\nGame mounted without home-screen entry"
            : "Mount: registration unavailable (loader limits)\nGame mounted without home-screen entry");
    } else if (reg_rc != 0) {
        // v6.1.2: registration failed — the mount is NOT usable (there is no
        // second entry point that ever re-mounts). Clean up in the PROVEN
        // order (unmount → unregister → delete) and report a real failure.
        full_title_cleanup(title_id, NULL);
        return -1;
    }

    // Write mount.lnk AFTER registration to track the source path
    snprintf(mount_lnk_path, sizeof(mount_lnk_path), 
             "/user/app/%s/mount.lnk", title_id);

    FILE* lnk_file = fopen(mount_lnk_path, "w");
    if (lnk_file) {
        fprintf(lnk_file, "%s", game_path);
        fclose(lnk_file);
    }
    mark_title_ours(title_id, game_path);

    track_mounted_title(title_id);
    return 0;
}

// Forward declaration for rmdir_recursive (defined later in file)
int rmdir_recursive(const char *path);

// ---------------- AUTO UNMOUNT DELETED GAMES ----------------
static int auto_unmount_deleted_games(void) {
    DIR* d = opendir("/user/app");
    if (!d) return 0;

    int unmounted = 0;
    struct dirent* e;

    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;

        if ((strncmp(e->d_name, "CUSA", 4) != 0 && 
             strncmp(e->d_name, "PPSA", 4) != 0) || 
            strlen(e->d_name) != 9)
            continue;

        char mount_lnk[PATH_MAX];
        snprintf(mount_lnk, sizeof(mount_lnk), "/user/app/%s/mount.lnk", e->d_name);

        if (title_is_foreign(e->d_name)) continue;

        FILE* f = fopen(mount_lnk, "r");
        if (!f) continue;

        char game_path[PATH_MAX] = {};
        if (fgets(game_path, sizeof(game_path), f)) {
            game_path[strcspn(game_path, "\r\n")] = '\0';
            fclose(f);

            // Image-backed mounts: mount.lnk holds the image mount point —
            // check the real backing file (mount_img.lnk line 1) instead.
            char chk_path[PATH_MAX];
            int check_dir = 1;
            snprintf(chk_path, sizeof(chk_path), "%s", game_path);
            {
                char ilnk[PATH_MAX];
                snprintf(ilnk, sizeof(ilnk), "/user/app/%s/mount_img.lnk", e->d_name);
                FILE *jf = fopen(ilnk, "r");
                if (jf) {
                    if (fgets(chk_path, sizeof(chk_path), jf)) {
                        chk_path[strcspn(chk_path, "\r\n")] = '\0';
                        check_dir = 0;
                    }
                    fclose(jf);
                }
            }

            struct stat st;
            int gone = (stat(chk_path, &st) != 0) ||
                       (check_dir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode));
            if (gone) {
                char system_ex_app[PATH_MAX];                snprintf(system_ex_app, sizeof(system_ex_app), "/system_ex/app/%s", e->d_name);

                unmount_stack_guarded(system_ex_app);

                {
                    char ua[PATH_MAX];
                    snprintf(ua, sizeof(ua), "/user/app/%s", e->d_name);
                    release_title_image(ua);
                }

                // Registry row first (background), then dirs — same model as
                // full_title_cleanup: without AppUnInstall the dead icon
                // stays on the home screen forever.
                unregister_title_async(e->d_name);
                {
                    char ua[PATH_MAX], am[PATH_MAX];
                    snprintf(ua, sizeof(ua), "/user/app/%s", e->d_name);
                    snprintf(am, sizeof(am), "/user/appmeta/%s", e->d_name);
                    rmdir_recursive(ua);
                    rmdir_recursive(am);
                }

                unmounted++;
            }
        } else {
            fclose(f);
        }
    }

    closedir(d);
    return unmounted;
}

// ============================================================================
// GAME MOUNTING FUNCTIONS - END
// ============================================================================

typedef struct {
    int sock;
    int upload_fd;  // File descriptor for direct write (faster than FILE*)
    pthread_mutex_t *file_mutex;  // Per-file mutex
    char upload_path[MAX_PATH];
    uint64_t upload_size;
    uint64_t upload_received;
    uint64_t current_offset;  // Current write offset for pwrite() - set by START_UPLOAD
    // Shell session
    FILE *shell_pipe;
    pid_t shell_pid;
    bool shell_active;
    char shell_cwd[MAX_PATH];
    bool upload_aborted;  // Set when a chunk write fails - server then rejects further chunks
    uint8_t *dl_buf;  // Per-session download buffer (lazy-allocated, 16MB)
    uint32_t cmd_cap; // Command buffer size; 0 = BUFFER_SIZE (file transfers)
    bool remote;      // Not on the home network: must use the sealed channel
} client_session_t;

// Cap concurrent client sessions: each thread allocates an 8MB command
// buffer, so unbounded connection storms could exhaust PS5 memory. The
// desktop client uses up to 24 parallel uploads, so the cap sits above that
// (same worst-case memory as v6.0) and only rejects real connection floods.
#define MAX_CLIENT_SESSIONS 96  // 28 task conns + up to 16 chunk workers + UI needs headroom
static int g_active_sessions = 0;

// Filesystem index entry (in-memory, no SQLite for simplicity).
// Paths/names are heap-allocated with just enough room: a fixed MAX_PATH+name
// struct cost ~2.3KB per entry which exceeded 450MB RAM on 200k-file consoles.
typedef struct index_entry {
    char *path;
    char *name;
    uint64_t size;
    time_t mtime;
    bool is_dir;
    struct index_entry *next;
} index_entry_t;

// Index state
typedef struct {
    index_entry_t *entries;
    int total_files;
    int total_dirs;
    bool indexing;
    bool ready;
    pthread_mutex_t mutex;
    pthread_t thread;
} index_state_t;

static index_state_t g_index = {0};

// Disk write job for queue
typedef struct write_job {
    uint8_t *data;
    size_t len;
    FILE *fp;
    struct write_job *next;
} write_job_t;

// Job queue (producer-consumer pattern)
typedef struct {
    write_job_t *head;
    write_job_t *tail;
    size_t count;
    size_t max;
    int closed;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
} job_queue_t;

// Global queue and workers
static job_queue_t g_queue;
static pthread_t g_workers[DISK_WORKER_COUNT];
static int g_workers_initialized = 0;

// Queue operations
void queue_init(job_queue_t *q, size_t max) {
    memset(q, 0, sizeof(*q));
    q->max = max;
    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    pthread_cond_init(&q->not_full, NULL);
}

int queue_push(job_queue_t *q, write_job_t *job) {
    pthread_mutex_lock(&q->mutex);
    while (!q->closed && q->count >= q->max) {
        pthread_cond_wait(&q->not_full, &q->mutex);
    }
    if (q->closed) {
        pthread_mutex_unlock(&q->mutex);
        return -1;
    }
    job->next = NULL;
    if (!q->tail) {
        q->head = job;
        q->tail = job;
    } else {
        q->tail->next = job;
        q->tail = job;
    }
    q->count++;
    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->mutex);
    return 0;
}

write_job_t *queue_pop(job_queue_t *q) {
    pthread_mutex_lock(&q->mutex);
    while (!q->closed && q->count == 0) {
        pthread_cond_wait(&q->not_empty, &q->mutex);
    }
    if (q->count == 0 && q->closed) {
        pthread_mutex_unlock(&q->mutex);
        return NULL;
    }
    write_job_t *job = q->head;
    q->head = job->next;
    if (!q->head) {
        q->tail = NULL;
    }
    q->count--;
    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
    return job;
}

// Disk worker thread
void *disk_worker(void *arg) {
    (void)arg;
    while (1) {
        write_job_t *job = queue_pop(&g_queue);
        if (!job) break;
        
        if (job->fp && job->data && job->len > 0) {
            fwrite(job->data, 1, job->len, job->fp);
            // No fflush here - let setvbuf handle buffering
        }
        
        free(job->data);
        free(job);
    }
    return NULL;
}

void init_workers() {
    if (g_workers_initialized) return;
    
    queue_init(&g_queue, QUEUE_MAX_SIZE);
    for (int i = 0; i < DISK_WORKER_COUNT; i++) {
        pthread_create(&g_workers[i], NULL, disk_worker, NULL);
    }
    g_workers_initialized = 1;
}

// Reliable send - loops until all bytes are sent or error
static ssize_t send_all(int sock, const void *buf, size_t len) {
    const uint8_t *ptr = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(sock, ptr + sent, len - sent, 0);
        if (n <= 0) return -1;
        sent += n;
    }
    return (ssize_t)sent;
}

// The web menu runs a read command on its own thread and collects the reply in
// memory. This descriptor number stands for "put it in the capture buffer".
#define WEB_CAPTURE_FD (-2)
typedef struct { uint8_t *out; uint32_t cap, len; uint8_t type; } web_capture_t;
static __thread web_capture_t *t_capture;

static void web_capture_put(uint8_t response, const void *data, uint32_t data_len) {
    web_capture_t *c = t_capture;
    if (!c || c->type || response == RESP_PROGRESS) return;   // first result wins
    c->type = response;
    c->len = data_len < c->cap ? data_len : c->cap;
    if (data && c->len) memcpy(c->out, data, c->len);
}

// Send response - combined header+data in single send for speed
void send_response(int sock, uint8_t response, const void *data, uint32_t data_len) {
    if (sock == WEB_CAPTURE_FD) { web_capture_put(response, data, data_len); return; }
    // Combine header and data into single buffer for single send()
    size_t total_len = 5 + data_len;
    uint8_t *combined = malloc(total_len);
    if (!combined) {
        // Fallback to separate sends
        uint8_t header[5];
        header[0] = response;
        memcpy(header + 1, &data_len, 4);
        send_all(sock, header, 5);
        if (data && data_len > 0) {
            send_all(sock, data, data_len);
        }
        return;
    }
    
    combined[0] = response;
    memcpy(combined + 1, &data_len, 4);
    if (data && data_len > 0) {
        memcpy(combined + 5, data, data_len);
    }
    
    send_all(sock, combined, total_len);
    free(combined);
}

// Send OK response
void send_ok(int sock, const char *msg) {
    uint32_t len = msg ? strlen(msg) : 0;
    send_response(sock, RESP_OK, msg, len);
}

// Send error response
void send_error(int sock, const char *msg) {
    uint32_t len = msg ? strlen(msg) : 0;
    send_response(sock, RESP_ERROR, msg, len);
}

// System load averages (1m, 5m, 15m) via the getloadavg() libc call
// (available in the ps5-payload-sdk since v0.39). Returns 0 on success.
static int get_load_averages(double loads[3]) {
    return getloadavg(loads, 3);
}

// ============================================================================
// CRC32 (standard reflected polynomial 0xEDB88320) for file verification
// ============================================================================
static uint32_t g_crc_table[256];
static int g_crc_table_ready = 0;

static uint32_t crc32_compute(const uint8_t *data, size_t len, uint32_t crc) {
    for (size_t i = 0; i < len; i++)
        crc = g_crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

// Fast CRC of an entire file (streamed, low memory)
static int file_crc32(const char *path, uint32_t *out_crc, uint64_t *out_size) {
    if (!g_crc_table_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            g_crc_table[i] = c;
        }
        g_crc_table_ready = 1;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;

    // 256KB on the stack overflows the session thread's stack and kills the
    // whole process (VERIFY_FILE crash) — use a heap buffer instead.
    uint8_t *buf = malloc(256 * 1024);
    if (!buf) { close(fd); return -1; }

    uint32_t crc = 0xFFFFFFFFu;
    uint64_t total = 0;
    ssize_t n;
    while ((n = read(fd, buf, 256 * 1024)) > 0) {
        crc = crc32_compute(buf, (size_t)n, crc);
        total += (uint64_t)n;
    }
    free(buf);
    close(fd);
    if (n < 0) return -1;

    *out_crc = crc ^ 0xFFFFFFFFu;
    if (out_size) *out_size = total;
    return 0;
}

// Normalize path by removing double slashes
void normalize_path(char *path) {
    char *src = path;
    char *dst = path;
    int prev_slash = 0;
    
    while (*src) {
        if (*src == '/') {
            if (!prev_slash) {
                *dst++ = *src;
            }
            prev_slash = 1;
        } else {
            *dst++ = *src;
            prev_slash = 0;
        }
        src++;
    }
    *dst = '\0';
}

// Recursive directory creation
int mkdir_recursive(const char *path) {
    char tmp[MAX_PATH];
    char *p = NULL;
    size_t len;

    snprintf(tmp, sizeof(tmp), "%s", path);
    normalize_path(tmp);  // Remove any double slashes
    len = strlen(tmp);
    if (tmp[len - 1] == '/') {
        tmp[len - 1] = 0;
    }

    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
                return -1;
            }
            chmod(tmp, 0777);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
        return -1;
    }
    chmod(tmp, 0777);
    return 0;
}

// Per-thread deletion context — avoids global counter races when a
// previous detached delete thread is still running after reconnect.
typedef struct {
    int delete_count;
    int total_files;
    int scan_count;
    time_t last_notify;
    time_t last_scan_notify;
    int client_sock;
} delete_ctx_t;

static int count_files_ctx(const char *path, delete_ctx_t *ctx) {
    DIR *dir = opendir(path);
    if (!dir) return 0;

    int count = 0;
    struct dirent *entry;
    char child[MAX_PATH];

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);

        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            count += count_files_ctx(child, ctx);
        } else {
            count++;
            ctx->scan_count++;
            time_t now = time(NULL);
            if (ctx->scan_count % 500 == 0 || (now - ctx->last_scan_notify) >= 3) {
                char msg[256];
                snprintf(msg, sizeof(msg), "📊 Scanning... found %d files so far", ctx->scan_count);
                send_progress_message(msg);
                ctx->last_scan_notify = now;
            }
        }
    }
    closedir(dir);
    return count;
}

// Send progress message to client (thread-safe)
// The client sockets run with NO send timeout (infinite) for bulk transfers —
// so a blocking send_all() here could hold g_progress_mutex forever when the
// client died mid-operation. poll() first: if the socket is not writable
// within 300 ms, drop this message and detach the socket so later messages
// stop trying instantly.
void send_progress_message(const char *msg) {
    dbg_log("prog> "); dbg_log(msg); dbg_log("\n");
    pthread_mutex_lock(&g_progress_mutex);
    int s = g_client_sock;
    if (s > 0) {
        struct pollfd pfd;
        pfd.fd = s;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, 300) == 1 && (pfd.revents & POLLOUT)) {
            uint8_t header[5];
            header[0] = RESP_PROGRESS;
            uint32_t len = strlen(msg) + 1;
            memcpy(header + 1, &len, 4);
            if (send_all(s, header, 5) < 0 || send_all(s, msg, len) < 0)
                g_client_sock = 0;
        } else {
            g_client_sock = 0;   // dead or wedged — stop blocking on it
        }
    }
    pthread_mutex_unlock(&g_progress_mutex);
}

// Send a response header (+optional payload) to a socket under the progress
// lock. Ownership of g_client_sock is transferred via claim/release, so a
// recycled fd is never written to by a stale background thread.
static void send_resp_locked(int sock, uint8_t resp, const void *data, uint32_t data_len) {
    pthread_mutex_lock(&g_progress_mutex);
    if (sock > 0 && g_client_sock == sock) {
        struct pollfd pfd;
        pfd.fd = sock;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, 300) == 1 && (pfd.revents & POLLOUT)) {
            uint8_t header[5];
            header[0] = resp;
            memcpy(header + 1, &data_len, 4);
            if (send_all(sock, header, 5) < 0 ||
                (data && data_len > 0 && send_all(sock, data, data_len) < 0))
                g_client_sock = 0;
        } else {
            g_client_sock = 0;
        }
    }
    pthread_mutex_unlock(&g_progress_mutex);
}

// Recursive directory deletion with per-thread progress reporting
static int rmdir_recursive_ctx(const char *path, delete_ctx_t *ctx) {
    DIR *dir = opendir(path);
    if (!dir) return -1;

    struct dirent *entry;
    char child[MAX_PATH];
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);

        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            rmdir_recursive_ctx(child, ctx);
        } else {
            unlink_guarded(child);
            ctx->delete_count++;
            time_t now = time(NULL);
            if (ctx->delete_count % 50 == 0 || (now - ctx->last_notify) >= 2) {
                int pct = (ctx->total_files > 0) ? (ctx->delete_count * 100 / ctx->total_files) : 0;
                char msg[256];
                snprintf(msg, sizeof(msg), "🗑️ Deleting... %d/%d files (%d%%)",
                         ctx->delete_count, ctx->total_files, pct);
                send_progress_message(msg);
                ctx->last_notify = now;
            }
        }
    }
    closedir(dir);
    return rmdir_guarded(path);
}

// Plain recursive delete (no progress) — used by unmount, cleanup, etc.
int rmdir_recursive(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) return -1;
    struct dirent *entry;
    char child[MAX_PATH];
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode))
            rmdir_recursive(child);
        else
            unlink_guarded(child);
    }
    closedir(dir);
    return rmdir_guarded(path);
}

// Handle PING
void handle_ping(client_session_t *session) {
    send_ok(session->sock, "PONG");
}

#include <sys/disk.h>

static pthread_mutex_t g_storage_mutex = PTHREAD_MUTEX_INITIALIZER;

// Read the disk's GPT to enumerate ALL partitions — the system partitions
// (update, preinst2, eap, vswap, OS images...) are never mounted in our
// namespace so statfs can't see them, but the GPT always lists them.
// Returns media size; *non_user_out = total size of all partitions except
// the largest one (which is /user); *overhang_out = unallocated space.
static int g_disk_media = 0;  // 0=untried, -1=failed, >0=bytes (cache)
static uint64_t g_non_user_parts = 0, g_disk_overhang = 0, g_media_bytes = 0;

static char g_disk_dbg[160];   // which devices were tried / what failed

// kern.geom.conftxt dumps the whole GEOM topology (every provider and its
// mediasize) through sysctl — no raw /dev access needed. Each line is:
//   <level> <class> <name> <mediasize> <sectorsize> ...
// Level-0 DISK lines are physical disks; deeper PART lines under them are
// the partitions (mounted or not). Returns >0 on success.
static int geom_probe(void) {
    size_t sz = 0;
    if (sysctlbyname("kern.geom.conftxt", NULL, &sz, NULL, 0) != 0 ||
        sz < 64 || sz > (1u << 20))
        return -1;
    char *txt = malloc(sz + 1);
    if (!txt) return -1;
    if (sysctlbyname("kern.geom.conftxt", txt, &sz, NULL, 0) != 0) {
        free(txt);
        return -1;
    }
    txt[sz] = 0;

    // Short signature into the debug field so we can see what came back.
    {
        char sig[44];
        int si = 0;
        for (char *p = txt; *p && si < (int)sizeof(sig) - 1; p++) {
            if (*p == '\n') sig[si++] = '/';
            else if (*p >= ' ' && *p < 127) sig[si++] = *p;
        }
        sig[si] = 0;
        snprintf(g_disk_dbg, sizeof(g_disk_dbg), "GEOM:%s", sig);
    }

    struct { char name[64]; uint64_t media, parts, biggest; int used; } disks[16];
    memset(disks, 0, sizeof(disks));
    int cur = -1;
    for (char *ln = strtok(txt, "\n"); ln; ln = strtok(NULL, "\n")) {
        int lv; char cls[32], nm[64]; unsigned long long ms;
        if (sscanf(ln, "%d %31s %63s %llu", &lv, cls, nm, &ms) < 4) continue;
        if (lv == 0 && !strcmp(cls, "DISK")) {
            for (cur = 0; cur < 16 && disks[cur].used; cur++);
            if (cur < 16) {
                disks[cur].used = 1;
                disks[cur].media = ms;
                strncpy(disks[cur].name, nm, sizeof(disks[cur].name) - 1);
            } else {
                cur = -1;
            }
        } else if (cur >= 0 && lv > 0 && !strcmp(cls, "PART")) {
            disks[cur].parts += ms;
            if (ms > disks[cur].biggest) disks[cur].biggest = ms;
        }
    }
    free(txt);

    // Internal disk = the one holding the biggest partition (that's /user).
    int best = -1;
    for (int i = 0; i < 16; i++)
        if (disks[i].used && (best < 0 || disks[i].biggest > disks[best].biggest))
            best = i;
    if (best < 0 || !disks[best].parts || !disks[best].biggest) return -1;

    strncat(g_disk_dbg, disks[best].name,
            sizeof(g_disk_dbg) - strlen(g_disk_dbg) - 1);
    g_media_bytes    = disks[best].media;
    g_non_user_parts = disks[best].parts - disks[best].biggest;
    g_disk_overhang  = (disks[best].media > disks[best].parts)
                       ? disks[best].media - disks[best].parts : 0;
    g_disk_media = 1;
    return 1;
}

static int disk_gpt_probe(void) {
    if (g_disk_media != 0) return g_disk_media;
    g_disk_media = -1;
    g_disk_dbg[0] = 0;

    // Candidate device names: sysctl kern.disks (real disk list) + guesses
    char devs[24][32]; int ndev = 0;
    {
        char names[256] = {0}; size_t nl = sizeof(names);
        if (sysctlbyname("kern.disks", names, &nl, NULL, 0) != 0) {
            snprintf(g_disk_dbg + strlen(g_disk_dbg),
                     sizeof(g_disk_dbg) - strlen(g_disk_dbg), "K%d", errno);
        } else {
            for (char *t = strtok(names, " "); t && ndev < 20; t = strtok(NULL, " ")) {
                // keep only internal SSD-looking names, skip dm/md/usb-ish
                if (!strncmp(t, "da", 2) || !strncmp(t, "nv", 2) ||
                    !strncmp(t, "ad", 2) || !strncmp(t, "nd", 2) ||
                    !strncmp(t, "mmcsd", 5)) {
                    snprintf(devs[ndev++], 32, "/dev/%s", t);
                    strncat(g_disk_dbg, t, 12); strncat(g_disk_dbg, " ", 1);
                }
            }
        }
    }
    // Orbis devfs: partitions appear as /dev/ssd0.<name> (ssd0.system,
    // ssd0.user, ...) and the whole disk as /dev/ssd0. Enumerate /dev — it is
    // plain devfs, so readdir shows every provider node even when the mounts
    // only reference a few of them.
    {
        DIR *dd = opendir("/dev");
        if (dd) {
            struct dirent *de;
            while ((de = readdir(dd)) && ndev < 24) {
                if (strncmp(de->d_name, "ssd0", 4)) continue;
                snprintf(devs[ndev], 32, "/dev/%s", de->d_name);
                strncat(g_disk_dbg, de->d_name, 12);
                strncat(g_disk_dbg, ",", 1);
                ndev++;
            }
            closedir(dd);
        } else {
            snprintf(g_disk_dbg + strlen(g_disk_dbg),
                     sizeof(g_disk_dbg) - strlen(g_disk_dbg), "D%d", errno);
        }
    }
    const char *guess[] = { "/dev/ssd0", "/dev/ssd0.user",
                            "/dev/da0", "/dev/nvd0", "/dev/sflash0", NULL };
    for (int i = 0; guess[i] && ndev < 24; i++) {
        int dup = 0;
        for (int j = 0; j < ndev; j++) if (!strcmp(devs[j], guess[i])) dup = 1;
        if (!dup) snprintf(devs[ndev++], 32, "%s", guess[i]);
    }

    uint64_t parts_sum = 0, parts_max = 0, disk_media = 0;
    for (int i = 0; i < ndev; i++) {
        int fd = open(devs[i], O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            snprintf(g_disk_dbg + strlen(g_disk_dbg),
                     sizeof(g_disk_dbg) - strlen(g_disk_dbg), "(%d)", errno);
            continue;
        }
        off_t media = 0;
        u_int secsize = 512;
        if (ioctl(fd, DIOCGMEDIASIZE, &media) != 0 || media <= 0) { close(fd); continue; }
        ioctl(fd, DIOCGSECTORSIZE, &secsize);
        // Partition node (ssd0.<name>): account its size directly — the GPT
        // parse below will fail for it, but the sum over all ssd0.* nodes
        // gives the same partition accounting.
        if (strstr(devs[i], "ssd0.")) {
            parts_sum += (uint64_t)media;
            if ((uint64_t)media > parts_max) parts_max = (uint64_t)media;
        } else {
            disk_media = (uint64_t)media;
        }
        uint64_t sectors = (uint64_t)media / secsize;
        // backup GPT header is at the last LBA; entries sit in the 32
        // sectors right before it
        size_t tail = 34 * secsize;
        uint8_t *buf = malloc(tail);
        if (!buf) { close(fd); continue; }
        ssize_t got = pread(fd, buf, tail, (off_t)((sectors - 34) * secsize));
        close(fd);
        if (got != (ssize_t)tail) { free(buf); continue; }
        uint8_t *hdr = buf + 32 * secsize;  // backup header at last sector
        if (memcmp(hdr, "EFI PART", 8) != 0) { free(buf); continue; }
        uint64_t entries_lba, first_lba;
        uint32_t nent, entsz;
        memcpy(&entries_lba, hdr + 72, 8);
        memcpy(&first_lba,  hdr + 40, 8);
        memcpy(&nent,  hdr + 80, 4);
        memcpy(&entsz, hdr + 84, 4);
        if (nent == 0 || nent > 1024 || entsz < 128) { free(buf); continue; }
        uint64_t total_part = 0, biggest = 0;
        uint8_t *ent = buf;  // entries start at sectors-34
        for (uint32_t e = 0; e < nent && (size_t)(e + 1) * entsz <= 32 * secsize; e++) {
            uint8_t *en = ent + (size_t)e * entsz;
            uint64_t type0;
            memcpy(&type0, en, 8);
            if (type0 == 0) continue;   // unused entry
            uint64_t fl, ll;
            memcpy(&fl, en + 32, 8);
            memcpy(&ll, en + 40, 8);
            if (ll < fl) continue;
            uint64_t sz = (ll - fl + 1) * secsize;
            total_part += sz;
            if (sz > biggest) biggest = sz;
        }
        free(buf);
        if (!total_part || !biggest) continue;
        g_non_user_parts = total_part - biggest;
        g_disk_overhang  = ((uint64_t)media > total_part) ? (uint64_t)media - total_part : 0;
        g_disk_media = (int)1;   // success flag (media kept separately below)
        g_media_bytes = (uint64_t)media;
        return 1;
    }
    // No whole-disk GPT — but ssd0.* partition nodes may still have answered
    // DIOCGMEDIASIZE. Sum them; biggest partition is /user.
    if (parts_max) {
        g_media_bytes    = disk_media ? disk_media : parts_sum;
        g_non_user_parts = parts_sum - parts_max;
        g_disk_overhang  = (disk_media > parts_sum) ? disk_media - parts_sum : 0;
        g_disk_media = 1;
        return 1;
    }
    return -1;
}

// The GPT probe does raw /dev open+ioctl+pread which may block forever on
// some device nodes (optical drive, locked disks). Run it on a detached
// thread exactly once; the storage handler reads only the cached result and
// never waits on the probe itself.
static volatile int g_probe_state = 0;  // 0=idle, 1=running, 2=finished
static void *gpt_probe_worker(void *arg) {
    (void)arg;
    if (geom_probe() <= 0)
        disk_gpt_probe();
    g_probe_state = 2;
    return NULL;
}
static void gpt_probe_start_async(void) {
    if (g_probe_state != 0) return;
    g_probe_state = 1;
    pthread_t pt;
    if (pthread_create(&pt, NULL, gpt_probe_worker, NULL) == 0)
        pthread_detach(pt);
    else
        g_probe_state = 0;
}

// Console-storage query through the REAL Sony calls (verified live):
// sceShellCoreUtilGetFreeSizeOfUserPartition(u64* free, u64* total) is the
// exact API the Settings UI uses — IPMI method 0x23 of the SceShellCoreUtil
// service client, plain user-mode IPC, instant and safe. Returns 1 and fills
// both outputs on success; 0 when unavailable.
static int console_storage_query(uint64_t *free_out, uint64_t *total_out) {
    static int svc_tried = 0;
    static int (*p_freeuser)(uint64_t *, uint64_t *) = NULL;
    static int (*p_efftotal)(uint64_t *) = NULL;
    if (!svc_tried) {
        svc_tried = 1;
        uint32_t sh = get_module_handle("libSceSystemService.sprx", NULL);
        if (!sh) sh = get_module_handle("libSceSystemService", NULL);
        if (sh) {
            p_freeuser = (void *)(uintptr_t)krpc_resolve_by_name(
                getpid(), sh, "sceShellCoreUtilGetFreeSizeOfUserPartition");
            p_efftotal = (void *)(uintptr_t)krpc_resolve_by_name(
                getpid(), sh, "sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition");
        }
        wdg_install_handler();
    }
    if (p_freeuser) {
        uint64_t fa = 0, fb = 0; int rc = -1;
        if (sigsetjmp(t_wdg_jmp, 1) == 0) {
            t_wdg_armed = 1;
            rc = p_freeuser(&fa, &fb);
            t_wdg_armed = 0;
        } else { t_wdg_armed = 0; }
        if (rc == 0 && fb > 0 && fa <= fb) {
            *free_out = fa; *total_out = fb;
            return 1;
        }
    }
    if (p_efftotal) {
        uint64_t fa = 0; int rc = -1;
        if (sigsetjmp(t_wdg_jmp, 1) == 0) {
            t_wdg_armed = 1;
            rc = p_efftotal(&fa);
            t_wdg_armed = 0;
        } else { t_wdg_armed = 0; }
        if (rc == 0 && fa > 0) { *total_out = fa; }
    }
    return 0;
}

void handle_list_storage(client_session_t *session) {
    // Static response buffer: handle_get_system_info() reads it from another
    // thread, so concurrent list-storage calls must not clobber each other.
    static char g_storage_response_str[4096];
    pthread_mutex_lock(&g_storage_mutex);
    struct statfs sf;
    
    // PS5 Settings "Console Storage" — BFS two-zone model.
    //
    // /user is internally split into the USER region (the advertised capacity
    // — 848.0 GB on the 1TB slim) and a hidden SYSTEM region that statfs can
    // NOT see (the remainder of the partition). Verified live on a CFI-2016:
    //
    //   statfs /user:  total=937.05 GB  bfree=344.15  bavail=229.29  rsvd=114.86
    //   Settings:      total=848.0      free=143.5
    //
    //   hidden_zone_cap  = u_total - 848.0  = 89.05 GB
    //   hidden_zone_used = ~3.26 GB (system content attributed to /user)
    //   free_displayed   = bavail - (cap - used) = 229.29 - 85.79 = 143.5 ✓
    //   total_displayed  = u_total - cap       = 848.0             ✓
    //   used_displayed   = 848 - 143.5 = 704.5 = categories sum    ✓
    //
    // The hidden region grows dynamically ("Other" in Settings absorbs it —
    // its dialog literally says reserved-for-system data that varies with
    // use). sceFs* VSH APIs that would expose the zone table are
    // permission-gated, so the boundary is calibrated per disk size below.
    //
    // === REAL API (verified live) ===
    // console_storage_query() wraps the ShellCoreUtil calls — byte-identical
    // to Settings (143.5 GB free / 848.0 GB total). Zone model = fallback.
    uint64_t sce_free = 0, sce_total = 0;
    console_storage_query(&sce_free, &sce_total);
    if (statfs("/user", &sf) != 0) {
        send_error(session->sock, "statfs /user failed");
        return;
    }
    uint64_t u_blksz  = sf.f_bsize;
    uint64_t u_total  = (uint64_t)sf.f_blocks * u_blksz;
    uint64_t u_bfree  = (uint64_t)sf.f_bfree  * u_blksz;
    uint64_t u_bavail = (sf.f_bavail > 0) ? (uint64_t)sf.f_bavail * u_blksz : u_bfree;
    uint64_t u_rsvd   = (u_bfree > u_bavail) ? (u_bfree - u_bavail) : 0;

    // Advertised user-region capacity by disk size. Verified on CFI-2016 slim
    // (937.05 GB /user → 848.0 GB displayed). Other models use the same ~9.5%
    // zone fraction as a best estimate until calibrated on real hardware.
    uint64_t advertised;
    uint64_t u_gb = u_total / 1000000000ull;
    if (u_gb >= 900 && u_gb <= 980)              // 1TB-class (slim/pro base)
        advertised = 848000000000ull;
    else if (u_gb >= 750 && u_gb < 900)          // 825GB-class (fat CFI-1xxx)
        advertised = 667000000000ull;
    else if (u_gb > 980 && u_gb <= 2100)         // 2TB-class (Pro)
        advertised = (uint64_t)(u_total * 0.957);
    else                                          // unknown — 9.5% hidden zone
        advertised = (uint64_t)(u_total * 0.905);
    if (advertised > u_total) advertised = u_total;
    uint64_t hidden_cap = u_total - advertised;

    // Hidden-zone used share ≈ used space on the small system volumes that the
    // console attributes into /user accounting (~3.3 GB here — tracks live).
    uint64_t hidden_used = 0;
    const char *sys_parts[] = { "/system", "/preinst", "/system_tmp",
        "/system_data/eap/rodata", "/update", "/preinst2", "/safemode",
        "/minvsn_update", "/system_data", "/system_ex", NULL };
    for (int i = 0; sys_parts[i]; i++)
        if (statfs(sys_parts[i], &sf) == 0) {
            uint64_t t = (uint64_t)sf.f_blocks * sf.f_bsize;
            uint64_t a = (sf.f_bavail > 0) ? (uint64_t)sf.f_bavail * sf.f_bsize
                                         : (uint64_t)sf.f_bfree * sf.f_bsize;
            hidden_used += (t > a) ? (t - a) : 0;
        }
    if (hidden_used > hidden_cap) hidden_used = hidden_cap;
    uint64_t hidden_free = hidden_cap - hidden_used;

    uint64_t total_bytes = advertised;
    uint64_t free_bytes  = (u_bavail > hidden_free) ? (u_bavail - hidden_free) : 0;
    if (sce_total > 0) total_bytes = sce_total;
    if (sce_free  > 0) free_bytes  = sce_free;
    uint64_t used_bytes  = (total_bytes > free_bytes) ? (total_bytes - free_bytes) : 0;
    uint64_t reserved_bytes = u_rsvd + hidden_cap;

    // Installed games/apps — the REAL figure the PS5 Settings shows.
    // sceAppInstUtilAppGetAllAppSize(int dest, u64* out) is the exact call:
    // (0,&out) returned 45,116,293,120 = "Παιχνίδια και εφαρμογές 45.12 GB",
    // byte-identical to Settings → Storage. The app.db sum is the fallback.
    uint64_t games_size = 0;
    {
        static int aiu_tried = 0;
        static int (*p_allappsize)(int, uint64_t *) = NULL;
        if (!aiu_tried) {
            aiu_tried = 1;
            uint32_t ah = get_module_handle("libSceAppInstUtil.sprx", NULL);
            if (!ah) ah = get_module_handle("libSceAppInstUtil", NULL);
            if (ah)
                p_allappsize = (void *)(uintptr_t)krpc_resolve_by_name(
                    getpid(), ah, "sceAppInstUtilAppGetAllAppSize");
            wdg_install_handler();
        }
        if (p_allappsize) {
            uint64_t gs = 0; int rc = -1;
            if (sigsetjmp(t_wdg_jmp, 1) == 0) {
                t_wdg_armed = 1;
                rc = p_allappsize(0, &gs);
                t_wdg_armed = 0;
            } else { t_wdg_armed = 0; }
            if (rc == 0) games_size = gs;
        }
    }
    if (!games_size) {
        sqlite3 *db = NULL;
        if (sqlite3_open("/system_data/priv/mms/app.db", &db) == SQLITE_OK) {
            sqlite3_busy_timeout(db, 2000);
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(db,
                    "SELECT COALESCE(SUM(size),0) FROM tbl_contentinfo",
                    -1, &st, NULL) == SQLITE_OK &&
                sqlite3_step(st) == SQLITE_ROW)
                games_size = (uint64_t)sqlite3_column_int64(st, 0);
            sqlite3_finalize(st);
            sqlite3_close(db);
        }
    }

    // User data = used space not attributed to installed titles (saves,
    // captures, system blobs) — derived, never fabricated.
    uint64_t mounted_games_size = games_size;
    uint64_t user_data_size = (used_bytes > games_size) ? used_bytes - games_size : 0;

    snprintf(g_storage_response_str, sizeof(g_storage_response_str),
             "%llu|%llu|%llu|%llu|%llu|%llu|%llu|%s|",
             (unsigned long long)total_bytes,
             (unsigned long long)free_bytes,
             (unsigned long long)free_bytes,
             (unsigned long long)reserved_bytes,
             (unsigned long long)mounted_games_size,
             (unsigned long long)user_data_size,
             (unsigned long long)free_bytes,
             "Console Storage");
    
    send_response(session->sock, RESP_DATA, g_storage_response_str, strlen(g_storage_response_str));
    pthread_mutex_unlock(&g_storage_mutex);
}

// Handle LIST_DIR - Optimized version using d_type only (no stat for dirs)
void handle_list_dir(client_session_t *session, const char *path) {
    char norm_path[MAX_PATH];
    snprintf(norm_path, sizeof(norm_path), "%s", path);
    normalize_path(norm_path);
    
    DIR *dir = opendir(norm_path);
    if (!dir) {
        int32_t count = 0;
        send_response(session->sock, RESP_DATA, &count, 4);
        return;
    }
    
    // Start at 256KB and GROW if a directory needs more room instead of
    // silently truncating the listing (directories with many/long names).
    size_t buf_size = 256 * 1024;
    uint8_t *buffer = malloc(buf_size);
    if (!buffer) {
        closedir(dir);
        int32_t count = 0;
        send_response(session->sock, RESP_DATA, &count, 4);
        return;
    }
    
    uint8_t *ptr = buffer + 4;
    int32_t entry_count = 0;
    
    struct dirent *entry;
    char full_path[MAX_PATH];
    
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        uint16_t name_len = (uint16_t)strlen(entry->d_name);
        size_t needed = 1 + 2 + name_len + 8 + 8 + 4;
        
        if ((size_t)(ptr - buffer) + needed > buf_size) {
            // Try to grow the buffer (up to 32MB) rather than dropping entries
            if (buf_size >= 32 * 1024 * 1024) {
                break;  // Absurdly large directory - hard cap reached
            }
            size_t used = (size_t)(ptr - buffer);
            size_t new_size = buf_size * 2;
            uint8_t *grown = realloc(buffer, new_size);
            if (!grown) break;
            buffer = grown;
            buf_size = new_size;
            ptr = buffer + used;
        }
        
        // Determine type and get file size + permission bits
        uint8_t type = 0;
        uint64_t size = 0;
        uint64_t timestamp = 0;
        uint32_t mode = 0777;
        
        snprintf(full_path, sizeof(full_path), "%s/%s", norm_path, entry->d_name);
        struct stat st;
        int stat_ok = (stat(full_path, &st) == 0);
        
        if (entry->d_type == DT_DIR) {
            type = 1;
        } else if (entry->d_type == DT_UNKNOWN) {
            // d_type not supported on this filesystem - use stat() as fallback
            if (stat_ok && S_ISDIR(st.st_mode)) type = 1;
        }
        if (stat_ok) {
            if (type == 0) size = st.st_size;
            timestamp = st.st_mtime;
            mode = (uint32_t)(st.st_mode & 0777);
        }
        
        *ptr++ = type;
        memcpy(ptr, &name_len, 2);
        ptr += 2;
        memcpy(ptr, entry->d_name, name_len);
        ptr += name_len;
        memcpy(ptr, &size, 8);
        ptr += 8;
        memcpy(ptr, &timestamp, 8);
        ptr += 8;
        memcpy(ptr, &mode, 4);
        ptr += 4;
        
        entry_count++;
    }
    
    closedir(dir);
    memcpy(buffer, &entry_count, 4);
    send_response(session->sock, RESP_DATA, buffer, (uint32_t)(ptr - buffer));
    free(buffer);
}

// Handle CREATE_DIR
void handle_create_dir(client_session_t *session, const char *path) {
    if (mkdir_recursive(path) == 0) {
        send_ok(session->sock, "Directory created");
    } else {
        send_error(session->sock, "Failed to create directory");
    }
}

// Handle CHMOD - Change file/directory permissions
// Data format: mode (4 bytes, uint32) + path (null-terminated string)
void handle_chmod(client_session_t *session, const uint8_t *data, uint32_t data_len) {
    if (data_len < 5) {
        send_error(session->sock, "Invalid chmod data");
        return;
    }

    uint32_t mode;
    memcpy(&mode, data, 4);
    const char *path = (const char *)(data + 4);

    char norm_path[MAX_PATH];
    snprintf(norm_path, sizeof(norm_path), "%s", path);
    normalize_path(norm_path);

    if (chmod(norm_path, (mode_t)mode) == 0) {
        send_ok(session->sock, "Permissions changed");
    } else {
        char err[256];
        snprintf(err, sizeof(err), "Failed to change permissions: %s", strerror(errno));
        send_error(session->sock, err);
    }
}

// Handle DELETE_FILE
void handle_delete_file(client_session_t *session, const char *path) {
    char normalized_path[MAX_PATH];
    snprintf(normalized_path, sizeof(normalized_path), "%s", path);
    normalize_path(normalized_path);
    
    if (unlink(normalized_path) == 0) {
        send_ok(session->sock, "File deleted");
    } else {
        send_error(session->sock, "Failed to delete file");
    }
}

// Background deletion thread data
typedef struct {
    char path[MAX_PATH];
    int client_sock;
    delete_ctx_t ctx;
} delete_thread_data_t;

// Background deletion thread — all counters are per-thread via ctx
void* delete_thread_func(void* arg) {
    delete_thread_data_t* data = (delete_thread_data_t*)arg;

    memset(&data->ctx, 0, sizeof(data->ctx));
    data->ctx.client_sock = data->client_sock;
    data->ctx.last_notify = time(NULL);
    data->ctx.last_scan_notify = time(NULL);
    progress_socket_set(data->client_sock);

    char start_msg[256];
    snprintf(start_msg, sizeof(start_msg), "📊 Scanning folder: %s", data->path);
    send_progress_message(start_msg);

    data->ctx.total_files = count_files_ctx(data->path, &data->ctx);

    if (data->ctx.total_files == 0) {
        // No files, but there may be empty sub-folders: a plain rmdir() would
        // leave the whole tree in place and still report success.
        struct stat gone;
        int rc = (stat(data->path, &gone) != 0 && errno == ENOENT)
                     ? 0 : rmdir_recursive_ctx(data->path, &data->ctx);
        send_progress_message(rc == 0 ? "✅ Folder deleted" : "❌ Failed to delete folder");
        send_resp_locked(data->client_sock, rc == 0 ? RESP_OK : RESP_ERROR, NULL, 0);
        progress_socket_clear(data->client_sock);
        free(data);
        return NULL;
    }

    char count_msg[256];
    snprintf(count_msg, sizeof(count_msg), "📊 Total: %d files to delete", data->ctx.total_files);
    send_progress_message(count_msg);
    send_progress_message("🗑️ Starting deletion...");

    int result = rmdir_recursive_ctx(data->path, &data->ctx);

    struct timespec ts = { 0, 200000000 };
    if (result == 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "✅ Deleted %d files (100%%)", data->ctx.delete_count);
        send_progress_message(msg);
        send_notification(msg);
        send_resp_locked(data->client_sock, RESP_OK, NULL, 0);
        nanosleep(&ts, NULL);
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "❌ Failed to delete folder (%d files removed)", data->ctx.delete_count);
        send_progress_message(msg);
        send_resp_locked(data->client_sock, RESP_ERROR, NULL, 0);
        nanosleep(&ts, NULL);
    }

    progress_socket_clear(data->client_sock);
    free(data);
    return NULL;
}

// Handle DELETE_DIR - BUG FIX: Async deletion with progress reporting
void handle_delete_dir(client_session_t *session, const char *path) {
    // DO NOT send OK immediately - let background thread handle all responses
    // This prevents "Unexpected response: Data" error
    
    // Create background thread for deletion
    delete_thread_data_t* data = malloc(sizeof(delete_thread_data_t));
    if (data) {
        strncpy(data->path, path, MAX_PATH - 1);
        data->path[MAX_PATH - 1] = '\0';
        data->client_sock = session->sock;
        
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        
        if (pthread_create(&thread, &attr, delete_thread_func, data) != 0) {
            // Thread creation failed, delete synchronously and send response
            free(data);
            progress_socket_set(session->sock);
            int result = rmdir_recursive(path);
            if (result == 0) {
                send_ok(session->sock, "Folder deleted");
            } else {
                send_error(session->sock, "Failed to delete folder");
            }
            progress_socket_clear(session->sock);
        }
        
        pthread_attr_destroy(&attr);
    } else {
        // Malloc failed, delete synchronously and send response
        progress_socket_set(session->sock);
        int result = rmdir_recursive(path);
        if (result == 0) {
            send_ok(session->sock, "Folder deleted");
        } else {
            send_error(session->sock, "Failed to delete folder");
        }
        progress_socket_clear(session->sock);
    }
}

// Handle RENAME
void handle_rename(client_session_t *session, const uint8_t *data, uint32_t data_len) {
    const char *old_path = (const char *)data;
    uint32_t old_len = strlen(old_path);
    if (old_len + 2 > data_len) {
        send_error(session->sock, "Invalid rename request");
        return;
    }
    const char *new_path = (const char *)(data + old_len + 1);
    
    char norm_old[MAX_PATH], norm_new[MAX_PATH];
    snprintf(norm_old, sizeof(norm_old), "%s", old_path);
    snprintf(norm_new, sizeof(norm_new), "%s", new_path);
    normalize_path(norm_old);
    normalize_path(norm_new);
    
    if (rename(norm_old, norm_new) == 0) {
        send_ok(session->sock, "Renamed successfully");
    } else {
        send_error(session->sock, "Failed to rename");
    }
}

// Handle COPY_FILE
void handle_copy_file(client_session_t *session, const uint8_t *data, uint32_t data_len) {
    const char *src = (const char *)data;
    uint32_t src_len = strlen(src);
    if (src_len + 2 > data_len) {
        send_error(session->sock, "Invalid copy request");
        return;
    }
    const char *dst = (const char *)(data + src_len + 1);
    
    char norm_src[MAX_PATH], norm_dst[MAX_PATH];
    snprintf(norm_src, sizeof(norm_src), "%s", src);
    snprintf(norm_dst, sizeof(norm_dst), "%s", dst);
    normalize_path(norm_src);
    normalize_path(norm_dst);

    struct stat src_st;
    if (stat(norm_src, &src_st) == 0 && S_ISDIR(src_st.st_mode)) {
        send_error(session->sock, "Folder copy not supported — files only");
        return;
    }

    int src_fd = open(norm_src, O_RDONLY);
    if (src_fd < 0) {
        send_error(session->sock, "Cannot open source file");
        return;
    }
    
    int dst_fd = open(norm_dst, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (dst_fd < 0) {
        close(src_fd);
        send_error(session->sock, "Cannot create destination file");
        return;
    }

    struct stat st;
    uint64_t total = 0;
    if (fstat(src_fd, &st) == 0) total = (uint64_t)st.st_size;

    char *buf = malloc(BUFFER_SIZE);
    if (!buf) {
        close(src_fd);
        close(dst_fd);
        send_error(session->sock, "Memory allocation failed");
        return;
    }

    uint64_t done = 0, last_prog = 0;
    {
        char pm[96];
        snprintf(pm, sizeof(pm), "Copying 0/%llu MB", (unsigned long long)(total >> 20));
        send_response(session->sock, RESP_PROGRESS, pm, (uint32_t)strlen(pm) + 1);
    }
    ssize_t n;
    int success = 1;
    while ((n = read(src_fd, buf, BUFFER_SIZE)) > 0) {
        if (write(dst_fd, buf, n) != n) {
            success = 0;
            break;
        }
        done += (uint64_t)n;
        if (done - last_prog >= 32ULL * 1024 * 1024) {
            last_prog = done;
            char pm[96];
            snprintf(pm, sizeof(pm), "Copying %llu/%llu MB",
                     (unsigned long long)(done >> 20), (unsigned long long)(total >> 20));
            send_response(session->sock, RESP_PROGRESS, pm, (uint32_t)strlen(pm) + 1);
        }
    }
    
    free(buf);
    close(src_fd);
    close(dst_fd);
    chmod(norm_dst, 0777);
    
    if (success) {
        send_ok(session->sock, "File copied");
    } else {
        send_error(session->sock, "Failed to copy file");
    }
}

// Handle MOVE_FILE
void handle_move_file(client_session_t *session, const uint8_t *data, uint32_t data_len) {
    const char *src = (const char *)data;
    uint32_t src_len = strlen(src);
    if (src_len + 2 > data_len) {
        send_error(session->sock, "Invalid move request");
        return;
    }
    const char *dst = (const char *)(data + src_len + 1);
    
    char norm_src[MAX_PATH], norm_dst[MAX_PATH];
    snprintf(norm_src, sizeof(norm_src), "%s", src);
    snprintf(norm_dst, sizeof(norm_dst), "%s", dst);
    normalize_path(norm_src);
    normalize_path(norm_dst);
    
    if (rename(norm_src, norm_dst) == 0) {
        send_ok(session->sock, "File moved");
        return;
    }

    // rename() failed — almost always EXDEV (different mount: usb0 -> data etc).
    // Directories can't be streamed; fail those explicitly instead of the
    // silent half-copy the old code produced.
    struct stat st;
    if (stat(norm_src, &st) == 0 && S_ISDIR(st.st_mode)) {
        send_error(session->sock, "Cannot move a folder across mounts — same-mount only");
        return;
    }
    uint64_t total = 0;
    if (stat(norm_src, &st) == 0) total = (uint64_t)st.st_size;

    int src_fd = open(norm_src, O_RDONLY);
    if (src_fd < 0) { send_error(session->sock, "Cannot open source file"); return; }
    int dst_fd = open(norm_dst, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (dst_fd < 0) { close(src_fd); send_error(session->sock, "Cannot create destination file"); return; }

    char *buf = malloc(BUFFER_SIZE);
    if (!buf) { close(src_fd); close(dst_fd); send_error(session->sock, "Memory allocation failed"); return; }

    uint64_t done = 0, last_prog = 0;
    {
        char pm[96];
        snprintf(pm, sizeof(pm), "Moving 0/%llu MB", (unsigned long long)(total >> 20));
        send_response(session->sock, RESP_PROGRESS, pm, (uint32_t)strlen(pm) + 1);
    }
    ssize_t n;
    int success = 1;
    while ((n = read(src_fd, buf, BUFFER_SIZE)) > 0) {
        if (write(dst_fd, buf, n) != n) { success = 0; break; }
        done += (uint64_t)n;
        if (done - last_prog >= 32ULL * 1024 * 1024) {
            last_prog = done;
            char pm[96];
            snprintf(pm, sizeof(pm), "Moving %llu/%llu MB",
                     (unsigned long long)(done >> 20), (unsigned long long)(total >> 20));
            send_response(session->sock, RESP_PROGRESS, pm, (uint32_t)strlen(pm) + 1);
        }
    }
    free(buf);
    close(src_fd);
    close(dst_fd);

    if (!success) {
        unlink(norm_dst);
        send_error(session->sock, "Move copy failed mid-transfer");
        return;
    }
    chmod(norm_dst, 0777);
    unlink(norm_src);
    send_ok(session->sock, "File moved (copied across mounts)");
}

// Handle START_UPLOAD (with optional chunk offset for parallel upload)
void handle_start_upload(client_session_t *session, const uint8_t *data, uint32_t data_len) {
    if (session->upload_fd >= 0) {
        close(session->upload_fd);
        session->upload_fd = -1;
        // Release previous file mutex to prevent leak
        if (session->file_mutex) {
            release_file_mutex(session->upload_path);
            session->file_mutex = NULL;
        }
    }
    
    // Parse path, size, and optional offset
    const char *path = (const char *)data;
    uint32_t path_len = strlen(path);
    if (path_len + 9 > data_len) {
        send_error(session->sock, "Invalid upload request");
        return;
    }
    
    // Normalize path to remove double slashes
    char norm_path[MAX_PATH];
    snprintf(norm_path, sizeof(norm_path), "%s", path);
    normalize_path(norm_path);
    
    uint64_t file_size;
    memcpy(&file_size, data + path_len + 1, 8);
    
    // Check for optional offset (for chunked parallel upload)
    uint64_t chunk_offset = 0;
    if (path_len + 17 <= data_len) {
        memcpy(&chunk_offset, data + path_len + 9, 8);
    }
    
    // Create parent directories
    char parent[MAX_PATH];
    strncpy(parent, norm_path, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = '\0';
    char *last_slash = strrchr(parent, '/');
    if (last_slash) {
        *last_slash = '\0';
        mkdir_recursive(parent);
    }
    
    // Get per-file mutex for this specific file
    session->file_mutex = get_file_mutex(norm_path);
    if (!session->file_mutex) {
        send_error(session->sock, "Cannot allocate file mutex");
        return;
    }
    
    // CRITICAL: Lock mutex BEFORE opening file to prevent race condition
    // when multiple threads try to create the same file simultaneously
    pthread_mutex_lock(session->file_mutex);
    
    // Open file for writing using direct syscalls (faster than FILE*)
    // For chunked uploads, we need to pre-allocate the file on first chunk
    if (chunk_offset > 0) {
        // Subsequent chunk: open existing file
        session->upload_fd = open(norm_path, O_WRONLY);
        if (session->upload_fd >= 0) {
            // Seek to chunk offset
            lseek(session->upload_fd, chunk_offset, SEEK_SET);
        }
    } else {
        // First chunk or small file: create new file
        session->upload_fd = open(norm_path, O_WRONLY | O_CREAT | O_TRUNC, 0777);
        if (session->upload_fd >= 0 && file_size > 100 * 1024 * 1024) {
            // Large file - pre-allocate full size for chunked upload
            if (lseek(session->upload_fd, file_size - 1, SEEK_SET) < 0 || write(session->upload_fd, "", 1) != 1) {
                // Pre-allocation failed - likely disk full
                close(session->upload_fd);
                session->upload_fd = -1;
                pthread_mutex_unlock(session->file_mutex);
                release_file_mutex(norm_path);
                session->file_mutex = NULL;
                unlink(norm_path); // Remove partial file
                send_error(session->sock, "Disk full - cannot pre-allocate file");
                return;
            }
            
            // Seek back to beginning
            lseek(session->upload_fd, 0, SEEK_SET);
        }
    }
    
    pthread_mutex_unlock(session->file_mutex);
    
    if (session->upload_fd < 0) {
        int err = errno;
        release_file_mutex(norm_path);
        session->file_mutex = NULL;
        char ebuf[128];
        snprintf(ebuf, sizeof(ebuf), "Cannot create file: errno=%d (%s)", err, strerror(err));
        send_error(session->sock, ebuf);
        return;
    }
    
    strncpy(session->upload_path, norm_path, sizeof(session->upload_path) - 1);    session->upload_size = file_size;
    session->upload_received = chunk_offset;
    session->current_offset = chunk_offset;  // Set write offset for pwrite()
    session->upload_aborted = false;
    
    // Increase socket receive buffer for this upload session
    int huge_buf = 16 * 1024 * 1024; // 16MB receive buffer - matches download optimization
    setsockopt(session->sock, SOL_SOCKET, SO_RCVBUF, &huge_buf, sizeof(huge_buf));
    
    send_response(session->sock, RESP_READY, NULL, 0);
}

// Handle UPLOAD_CHUNK
void handle_upload_chunk(client_session_t *session, const uint8_t *data, uint32_t data_len) {
    if (session->upload_fd < 0 || !session->file_mutex) {
        send_error(session->sock, "No upload in progress");
        return;
    }
    
    // After a failed write we are desynced (the client already pushed bytes
    // it thinks we consumed). Fail fast and hard-close the connection so both
    // sides resynchronize with a fresh socket instead of garbage.
    if (session->upload_aborted) {
        send_error(session->sock, "Upload aborted (previous write failed)");
        close(session->sock);
        session->sock = -1;
        return;
    }
    
    // Use pwrite() for TRUE PARALLEL WRITES - no mutex needed!
    // pwrite() is thread-safe and writes to specific offset without moving file position
    // This allows multiple connections to write different chunks simultaneously
    ssize_t written = pwrite(session->upload_fd, data, data_len, session->current_offset);
    
    if (written != data_len) {
        int err = errno;
        char ebuf[128];
        snprintf(ebuf, sizeof(ebuf), "Write failed: errno=%d (%s)", err, strerror(err));
        send_error(session->sock, ebuf);
        close(session->upload_fd);
        session->upload_fd = -1;
        release_file_mutex(session->upload_path);
        session->file_mutex = NULL;
        session->upload_aborted = true;
        return;
    }
    
    // Update current offset for next write
    session->current_offset += written;
    
    // Update total received bytes for progress tracking
    session->upload_received += written;
    
    // No response - zero blocking for maximum speed
}

// Handle END_UPLOAD
void handle_end_upload(client_session_t *session) {
    if (session->upload_fd < 0) {
        send_error(session->sock, "No upload in progress");
        return;
    }
    
    // Direct close syscall (no buffering to flush)
    close(session->upload_fd);
    session->upload_fd = -1;
    
    if (session->file_mutex) {
        release_file_mutex(session->upload_path);
        session->file_mutex = NULL;
    }
    
    chmod(session->upload_path, 0777);
    
    send_ok(session->sock, "Upload complete");
}

// Handle DOWNLOAD_FILE
void handle_download_file(client_session_t *session, const char *path) {
    char norm_path[MAX_PATH];
    snprintf(norm_path, sizeof(norm_path), "%s", path);
    normalize_path(norm_path);
    
    int fd = open(norm_path, O_RDONLY);
    if (fd < 0) {
        send_error(session->sock, "Cannot open file");
        return;
    }
    
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        send_error(session->sock, "Cannot stat file");
        return;
    }
    
    // Send file size first
    uint64_t file_size = st.st_size;
    send_response(session->sock, RESP_DATA, &file_size, sizeof(file_size));
    
    // Manual read/write loop for maximum sustained throughput
    // FreeBSD sendfile has TCP congestion issues with large files
    // Per-session 16MB buffer — the old static shared buffer caused data
    // corruption when two clients downloaded simultaneously.
    if (!session->dl_buf) {
        session->dl_buf = malloc(BUFFER_SIZE);
        if (!session->dl_buf) {
            close(fd);
            send_error(session->sock, "Out of memory");
            return;
        }
    }

    ssize_t n;
    while ((n = read(fd, session->dl_buf, BUFFER_SIZE)) > 0) {
        ssize_t sent = 0;
        while (sent < n) {
            ssize_t s = send(session->sock, session->dl_buf + sent, n - sent, 0);
            if (s <= 0) {
                close(fd);
                return;
            }
            sent += s;
        }
    }
    
    close(fd);
}

// Handle SHELL_OPEN - Initialize shell session
// ============================================================================
// FILESYSTEM INDEXING SYSTEM
// ============================================================================

// Add entry to index
static char *index_strdup(const char *s) {
    size_t len = strlen(s) + 1;
    char *copy = (char*)malloc(len);
    if (copy) memcpy(copy, s, len);
    return copy;
}

void index_add_entry(const char *path, const char *name, uint64_t size, time_t mtime, bool is_dir) {
    index_entry_t *entry = (index_entry_t*)malloc(sizeof(index_entry_t));
    if (!entry) return;
    entry->path = index_strdup(path);
    entry->name = index_strdup(name);
    if (!entry->path || !entry->name) {
        free(entry->path);
        free(entry->name);
        free(entry);
        return;
    }
    entry->size = size;
    entry->mtime = mtime;
    entry->is_dir = is_dir;
    
    pthread_mutex_lock(&g_index.mutex);
    entry->next = g_index.entries;
    g_index.entries = entry;
    if (is_dir) {
        g_index.total_dirs++;
    } else {
        g_index.total_files++;
    }
    pthread_mutex_unlock(&g_index.mutex);
}

// Clear index
void index_clear() {
    pthread_mutex_lock(&g_index.mutex);
    index_entry_t *entry = g_index.entries;
    while (entry) {
        index_entry_t *next = entry->next;
        free(entry->path);
        free(entry->name);
        free(entry);
        entry = next;
    }
    g_index.entries = NULL;
    g_index.total_files = 0;
    g_index.total_dirs = 0;
    pthread_mutex_unlock(&g_index.mutex);
}

// Recursive filesystem scan
void index_scan_directory(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        // Log error but continue
        return;
    }
    
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        char fullpath[MAX_PATH];
        // Handle root path correctly (avoid double slash)
        if (strcmp(path, "/") == 0) {
            snprintf(fullpath, sizeof(fullpath), "/%s", entry->d_name);
        } else {
            snprintf(fullpath, sizeof(fullpath), "%s/%s", path, entry->d_name);
        }
        
        struct stat st;
        if (stat(fullpath, &st) == 0) {
            bool is_dir = S_ISDIR(st.st_mode);
            index_add_entry(fullpath, entry->d_name, st.st_size, st.st_mtime, is_dir);
            
            // Recurse into subdirectories (skip special dirs)
            if (is_dir) {
                // Skip problematic directories that may cause hangs
                if (strcmp(entry->d_name, "dev") != 0 &&
                    strcmp(entry->d_name, "proc") != 0 &&
                    strcmp(entry->d_name, "sys") != 0) {
                    index_scan_directory(fullpath);
                }
            }
        }
    }
    closedir(dir);
}

// Indexing thread
void* index_thread_func(void* arg) {
    const char **paths = (const char**)arg;
    
    pthread_mutex_lock(&g_index.mutex);
    g_index.indexing = true;
    g_index.ready = false;
    pthread_mutex_unlock(&g_index.mutex);
    
    // Clear old index
    index_clear();
    
    // Scan all provided paths
    for (int i = 0; paths[i] != NULL; i++) {
        index_scan_directory(paths[i]);
    }
    
    pthread_mutex_lock(&g_index.mutex);
    g_index.indexing = false;
    g_index.ready = true;
    pthread_mutex_unlock(&g_index.mutex);
    
    // Free individual strdup'd path strings, then the array itself
    for (int i = 0; paths[i] != NULL; i++) {
        free((void*)paths[i]);
    }
    free(paths);
    return NULL;
}

// Case-insensitive character comparison
static inline char to_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (c + 32) : c;
}

// Simple wildcard matching (supports * and ?) - case insensitive
bool wildcard_match(const char *pattern, const char *str) {
    // Collapse consecutive '*' so patterns like "*a*a*a*a*" cannot blow the
    // recursion up exponentially (a hostile/typo query used to freeze the
    // client-handler thread).
    while (*pattern && *str) {
        if (*pattern == '*') {
            while (pattern[1] == '*') pattern++;
            pattern++;
            if (!*pattern) return true;
            while (*str) {
                if (wildcard_match(pattern, str)) return true;
                str++;
            }
            return false;
        } else if (*pattern == '?' || to_lower(*pattern) == to_lower(*str)) {
            pattern++;
            str++;
        } else {
            return false;
        }
    }
    while (*pattern == '*') pattern++;  // trailing stars match empty
    return *pattern == '\0' && *str == '\0';
}

// Parse size filter (e.g., ">1GB", "<100MB")
bool parse_size_filter(const char *filter, int64_t *min_size, int64_t *max_size) {
    if (!filter || strlen(filter) == 0) return false;
    
    char op = filter[0];
    if (op != '>' && op != '<') return false;
    
    char *endptr;
    double value = strtod(filter + 1, &endptr);
    if (endptr == filter + 1) return false;
    
    // Parse unit (KB, MB, GB)
    int64_t multiplier = 1;
    if (strcasecmp(endptr, "KB") == 0) {
        multiplier = 1024;
    } else if (strcasecmp(endptr, "MB") == 0) {
        multiplier = 1024 * 1024;
    } else if (strcasecmp(endptr, "GB") == 0) {
        multiplier = 1024 * 1024 * 1024;
    }
    
    int64_t size = (int64_t)(value * multiplier);
    
    if (op == '>') {
        *min_size = size;
    } else {
        *max_size = size;
    }
    
    return true;
}

// Search index with query
void handle_search_index(client_session_t *session, const char *query) {
    if (!g_index.ready) {
        send_error(session->sock, "Index not ready. Start indexing first.");
        return;
    }
    
    // Parse query: "*.pkg size:>1GB"
    char name_pattern[256];
    int64_t min_size = 0;
    int64_t max_size = INT64_MAX;
    bool has_pattern = false;
    
    // Simple query parser
    char query_copy[1024];
    strncpy(query_copy, query, sizeof(query_copy) - 1);
    query_copy[sizeof(query_copy) - 1] = '\0';
    
    char *token = strtok(query_copy, " ");
    while (token) {
        if (strncmp(token, "size:", 5) == 0) {
            parse_size_filter(token + 5, &min_size, &max_size);
        } else {
            strncpy(name_pattern, token, sizeof(name_pattern) - 1);
            name_pattern[sizeof(name_pattern) - 1] = '\0';
            has_pattern = true;
        }
        token = strtok(NULL, " ");
    }
    
    // If no pattern provided, default to "*" (match all)
    if (!has_pattern) {
        strcpy(name_pattern, "*");
    }
    
    // Search through index.
    // Copy matching entries into a small array under the lock, then send them
    // AFTER releasing it: blocking send() calls under the mutex used to freeze
    // the indexing thread mid-scan.
    typedef struct {
        const char *path;
        const char *name;
        uint64_t size;
        time_t mtime;
        uint8_t is_dir;
    } search_hit_t;
    
    search_hit_t *hits = (search_hit_t*)malloc(sizeof(search_hit_t) * 1000);
    if (!hits) {
        send_error(session->sock, "Out of memory");
        return;
    }
    int result_count = 0;
    
    pthread_mutex_lock(&g_index.mutex);
    
    index_entry_t *entry = g_index.entries;
    while (entry && result_count < 1000) {  // Limit to 1000 results
        // Match name pattern (search in both name and full path)
        bool name_match = wildcard_match(name_pattern, entry->name);
        bool path_match = wildcard_match(name_pattern, entry->path);
        
        if (!name_match && !path_match) {
            entry = entry->next;
            continue;
        }
        
        // Match size filter
        if (entry->size < min_size || entry->size > max_size) {
            entry = entry->next;
            continue;
        }
        
        hits[result_count].path   = entry->path;
        hits[result_count].name   = entry->name;
        hits[result_count].size   = entry->size;
        hits[result_count].mtime  = entry->mtime;
        hits[result_count].is_dir = entry->is_dir ? 1 : 0;
        result_count++;
        entry = entry->next;
    }
    
    pthread_mutex_unlock(&g_index.mutex);
    
    // Send results outside the lock (pointers stay valid: index is only
    // cleared when re-indexing starts, and a fresh search re-reads the list).
    for (int i = 0; i < result_count; i++) {
        uint8_t resp = RESP_DATA;
        send(session->sock, &resp, 1, 0);
        
        uint32_t path_len = (uint32_t)strlen(hits[i].path);
        uint32_t name_len = (uint32_t)strlen(hits[i].name);
        
        send(session->sock, &path_len, 4, 0);
        send(session->sock, hits[i].path, path_len, 0);
        send(session->sock, &name_len, 4, 0);
        send(session->sock, hits[i].name, name_len, 0);
        send(session->sock, &hits[i].size, 8, 0);
        send(session->sock, &hits[i].mtime, 8, 0);
        send(session->sock, &hits[i].is_dir, 1, 0);
    }
    
    free(hits);
    
    char msg[128];
    snprintf(msg, sizeof(msg), "Found %d results", result_count);
    send_ok(session->sock, msg);
}

// Start indexing
void handle_index_start(client_session_t *session, const char *paths_str) {
    if (g_index.indexing) {
        send_error(session->sock, "Indexing already in progress");
        return;
    }
    
    // Parse paths (comma-separated)
    const char **paths = (const char**)malloc(sizeof(char*) * 16);
    int path_count = 0;
    
    char paths_copy[1024];
    strncpy(paths_copy, paths_str, sizeof(paths_copy) - 1);
    paths_copy[sizeof(paths_copy) - 1] = '\0';
    
    char *token = strtok(paths_copy, ",");
    while (token && path_count < 15) {
        // Trim whitespace
        while (*token == ' ') token++;
        char *end = token + strlen(token) - 1;
        while (end > token && *end == ' ') *end-- = '\0';
        
        paths[path_count++] = strdup(token);
        token = strtok(NULL, ",");
    }
    paths[path_count] = NULL;
    
    // Start indexing thread
    if (pthread_create(&g_index.thread, NULL, index_thread_func, paths) != 0) {
        send_error(session->sock, "Failed to start indexing thread");
        for (int i = 0; i < path_count; i++) {
            free((void*)paths[i]);
        }
        free(paths);
        return;
    }
    
    pthread_detach(g_index.thread);
    send_ok(session->sock, "Indexing started");
}

// Get index status
void handle_index_status(client_session_t *session) {
    pthread_mutex_lock(&g_index.mutex);
    
    char status[256];
    if (g_index.indexing) {
        snprintf(status, sizeof(status), "Indexing: %d files, %d dirs", 
                 g_index.total_files, g_index.total_dirs);
    } else if (g_index.ready) {
        snprintf(status, sizeof(status), "Ready: %d files, %d dirs indexed", 
                 g_index.total_files, g_index.total_dirs);
    } else {
        snprintf(status, sizeof(status), "Not started");
    }
    
    pthread_mutex_unlock(&g_index.mutex);
    
    send_ok(session->sock, status);
}

// ============================================================================
// GAME MOUNTING HANDLER
// ============================================================================

// ============================================================================
// FILE INFO / SYSTEM INFO / FILE VERIFICATION (commands 0x31/0x32/0x33)
// ============================================================================

// Forward declarations: sysctl helpers live in the hardware section below
static int sysctl_get_string(const char *name, char *buf, size_t buflen);
static int sysctl_get_uint64(const char *name, uint64_t *val);

// Handle GET_FILE_INFO (0x31) - response: size|mtime|atime|mode|is_dir|is_link
void handle_get_file_info(client_session_t *session, const char *path) {
    char norm_path[MAX_PATH];
    snprintf(norm_path, sizeof(norm_path), "%s", path ? path : "");
    normalize_path(norm_path);

    struct stat st;
    if (stat(norm_path, &st) != 0) {
        send_error(session->sock, "Cannot stat file");
        return;
    }

    struct stat lst;
    int is_link = (lstat(norm_path, &lst) == 0 && S_ISLNK(lst.st_mode)) ? 1 : 0;

    char response[256];
    snprintf(response, sizeof(response), "%lld|%lld|%lld|%o|%d|%d",
             (long long)st.st_size,
             (long long)st.st_mtime,
             (long long)st.st_atime,
             (unsigned)(st.st_mode & 0777),
             S_ISDIR(st.st_mode) ? 1 : 0,
             is_link);
    send_response(session->sock, RESP_DATA, response, strlen(response));
}

// Handle GET_SYSTEM_INFO (0x32) - key=value lines consumed by both clients
void handle_get_system_info(client_session_t *session) {
    char response[1024];
    int off = 0;

    char hostname[128] = {0};
    sysctl_get_string("kern.hostname", hostname, sizeof(hostname));
    if (!hostname[0]) snprintf(hostname, sizeof(hostname), "PS5");

    uint64_t physmem = 0;
    sysctl_get_uint64("hw.physmem", &physmem);
    if (physmem == 0) physmem = (uint64_t)sceKernelGetDirectMemorySize();

    struct timeval boottime;
    size_t bt_len = sizeof(boottime);
    long uptime = 0;
    if (sysctlbyname("kern.boottime", &boottime, &bt_len, NULL, 0) == 0 && boottime.tv_sec > 0) {
        struct timeval now;
        gettimeofday(&now, NULL);
        if (now.tv_sec > boottime.tv_sec) uptime = now.tv_sec - boottime.tv_sec;
    }

    // Storage totals — same real API as handle_list_storage() so every panel
    // shows the Settings-identical numbers; raw statfs stays as fallback.
    uint64_t total_bytes = 0, free_bytes = 0;
    pthread_mutex_lock(&g_storage_mutex);
    struct statfs sf;
    if (console_storage_query(&free_bytes, &total_bytes) == 0) {
        if (statfs("/user", &sf) == 0) {
            uint64_t u_blksz  = sf.f_bsize;
            uint64_t u_total  = (uint64_t)sf.f_blocks * u_blksz;
            uint64_t u_bfree  = (uint64_t)sf.f_bfree  * u_blksz;
            uint64_t u_bavail = (sf.f_bavail > 0) ? (uint64_t)sf.f_bavail * u_blksz : u_bfree;
            total_bytes += u_total - ((u_bfree > u_bavail) ? (u_bfree - u_bavail) : 0);
            free_bytes  += u_bavail;
        }
        if (statfs("/system_data", &sf) == 0)
            free_bytes += (sf.f_bavail > 0) ? (uint64_t)sf.f_bavail * sf.f_bsize : (uint64_t)sf.f_bfree * sf.f_bsize;
        if (statfs("/system_ex", &sf) == 0)
            free_bytes += (sf.f_bavail > 0) ? (uint64_t)sf.f_bavail * sf.f_bsize : (uint64_t)sf.f_bfree * sf.f_bsize;
    }

    int mounted_count = __atomic_load_n(&g_mounted_count, __ATOMIC_SEQ_CST);

    pthread_mutex_lock(&g_index.mutex);
    int idx_files = g_index.total_files;
    int idx_dirs  = g_index.total_dirs;
    bool idx_ready = g_index.ready;
    pthread_mutex_unlock(&g_index.mutex);
    pthread_mutex_unlock(&g_storage_mutex);

    off += snprintf(response + off, sizeof(response) - off,
        "hostname=%s\n"
        "server_version=" SUITE_VERSION "\n"
        "protocol_version=1\n"
        "total_memory=%llu\n"
        "storage_total=%llu\n"
        "storage_free=%llu\n"
        "mounted_games=%d\n"
        "index_ready=%d\n"
        "index_files=%d\n"
        "index_dirs=%d\n"
        "server_uptime=%ld\n",
        hostname,
        (unsigned long long)physmem,
        (unsigned long long)total_bytes,
        (unsigned long long)free_bytes,
        mounted_count,
        idx_ready ? 1 : 0,
        idx_files,
        idx_dirs,
        uptime);

    send_response(session->sock, RESP_DATA, response, off);
}

// Handle VERIFY_FILE (0x33) - response: CRC32|size (8-char hex, compatible with client)
void handle_verify_file(client_session_t *session, const char *path) {
    char norm_path[MAX_PATH];
    snprintf(norm_path, sizeof(norm_path), "%s", path ? path : "");
    normalize_path(norm_path);

    uint32_t crc = 0;
    uint64_t size = 0;
    if (file_crc32(norm_path, &crc, &size) != 0) {
        send_error(session->sock, "Cannot read file for verification");
        return;
    }

    char response[64];
    snprintf(response, sizeof(response), "%08x|%llu", crc, (unsigned long long)size);
    send_response(session->sock, RESP_DATA, response, strlen(response));
}

static int remount_system_ex(void) {
    struct iovec iov[] = {
        IOVEC_ENTRY("from"),      IOVEC_ENTRY("/dev/ssd0.system_ex"),
        IOVEC_ENTRY("fspath"),    IOVEC_ENTRY("/system_ex"),
        IOVEC_ENTRY("fstype"),    IOVEC_ENTRY("exfatfs"),
        IOVEC_ENTRY("large"),     IOVEC_ENTRY("yes"),
        IOVEC_ENTRY("timezone"),  IOVEC_ENTRY("static"),
        IOVEC_ENTRY("async"),     { NULL, 0 },
        IOVEC_ENTRY("ignoreacl"), { NULL, 0 },
    };
    int rc = wdg_fn_call((void *)nmount, iov, (void *)(long)IOVEC_SIZE(iov), (void *)(long)MNT_UPDATE, NULL, 5000);
    if (rc == -2) { errno = EBUSY; return -1; }   // timed out — treat as busy
    return rc;
}

// v6.1.3: job state shared by the mount worker and its heartbeat thread.
typedef struct {
    int client_sock;
    int done;              // atomic: heartbeat stops once the worker finishes
    char title_filter[16]; // empty = mount all; else only dirs starting with it
} mount_job_t;

// v7.2.4: only ONE mount job may run at a time. A second concurrent worker
// runs process_game in parallel — racing nmount/app.db writes/list handling
// can wedge or corrupt the whole process. spawn_mount_job CAS-guards entry;
// the worker clears the flag on both the normal and crash paths.
static int g_mount_running = 0;

// ---- Real game sizes for the game list ----------------------------------
// Walking a whole game folder is too slow to do inside the list request, so
// one background thread does it and the list reports what is known (0 = not
// yet). The walk lets go of everything as soon as a mount or unmount starts:
// an open directory would keep an image mount busy.
#define SIZE_CACHE_MAX   256
#define SIZE_REFRESH_SEC 300

typedef struct {
    char     path[PATH_MAX];
    uint64_t size;       // 0 = not measured yet
    time_t   measured;
    time_t   asked;
    int      queued;
} game_size_t;

static game_size_t g_sizes[SIZE_CACHE_MAX];
static pthread_mutex_t g_sizes_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_sizer_running = 0;   // thread alive (guarded by g_sizes_lock)
static int g_sizer_walking = 0;   // holds directories open right now

// 0 = measured, -1 = gave way to a mount or could not open the folder.
static int size_walk(const char *path, int depth, uint64_t *total) {
    if (__atomic_load_n(&g_mount_running, __ATOMIC_SEQ_CST)) return -1;
    if (depth > 16) return 0;
    DIR *d = opendir(path);
    if (!d) return depth ? 0 : -1;
    int rc = 0;
    struct dirent *e;
    char p[PATH_MAX];
    while (rc == 0 && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (__atomic_load_n(&g_mount_running, __ATOMIC_SEQ_CST)) { rc = -1; break; }
        if ((size_t)snprintf(p, sizeof(p), "%s/%s", path, e->d_name) >= sizeof(p)) continue;
        struct stat st;
        if (lstat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) rc = size_walk(p, depth + 1, total);
        else if (S_ISREG(st.st_mode)) *total += (uint64_t)st.st_size;
    }
    closedir(d);
    return rc;
}

static void *game_sizer(void *arg) {
    (void)arg;
    for (;;) {
        char path[PATH_MAX];
        int idx = -1;
        pthread_mutex_lock(&g_sizes_lock);
        for (int i = 0; i < SIZE_CACHE_MAX; i++)
            if (g_sizes[i].queued) { idx = i; break; }
        if (idx < 0) {
            g_sizer_running = 0;
            pthread_mutex_unlock(&g_sizes_lock);
            return NULL;
        }
        snprintf(path, sizeof(path), "%s", g_sizes[idx].path);
        pthread_mutex_unlock(&g_sizes_lock);

        uint64_t total = 0;
        __atomic_store_n(&g_sizer_walking, 1, __ATOMIC_SEQ_CST);
        int rc = size_walk(path, 0, &total);
        __atomic_store_n(&g_sizer_walking, 0, __ATOMIC_SEQ_CST);

        if (rc != 0 && __atomic_load_n(&g_mount_running, __ATOMIC_SEQ_CST)) {
            sleep(1);            // try again once the mount is over
            continue;
        }

        pthread_mutex_lock(&g_sizes_lock);
        if (!strcmp(g_sizes[idx].path, path)) {
            if (rc == 0) {
                g_sizes[idx].size = total;
                g_sizes[idx].measured = time(NULL);
            }
            g_sizes[idx].queued = 0;
        }
        pthread_mutex_unlock(&g_sizes_lock);
    }
}

// Size of a game folder as last measured, 0 while it is being measured.
static uint64_t game_dir_size(const char *path) {
    if (!path[0]) return 0;
    time_t now = time(NULL);
    pthread_mutex_lock(&g_sizes_lock);
    int idx = -1, oldest = 0;
    for (int i = 0; i < SIZE_CACHE_MAX; i++) {
        if (!strcmp(g_sizes[i].path, path)) { idx = i; break; }
        if (g_sizes[i].asked < g_sizes[oldest].asked) oldest = i;
    }
    if (idx < 0) {
        idx = oldest;
        memset(&g_sizes[idx], 0, sizeof(g_sizes[idx]));
        snprintf(g_sizes[idx].path, sizeof(g_sizes[idx].path), "%s", path);
    }
    g_sizes[idx].asked = now;
    uint64_t size = g_sizes[idx].size;
    if (!g_sizes[idx].measured || now - g_sizes[idx].measured > SIZE_REFRESH_SEC)
        g_sizes[idx].queued = 1;
    if (g_sizes[idx].queued && !g_sizer_running) {
        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &at, game_sizer, NULL) == 0) g_sizer_running = 1;
        pthread_attr_destroy(&at);
    }
    pthread_mutex_unlock(&g_sizes_lock);
    return size;
}

// Mount and unmount call this before they touch anything.
static void game_sizer_yield(void) {
    for (int i = 0; i < 300 && __atomic_load_n(&g_sizer_walking, __ATOMIC_SEQ_CST); i++)
        usleep(10000);
}

// Mount one game image end-to-end: virtual-disk attach → fs nmount under
// /mnt/suitemnt → the regular process_game() pipeline on the mount point.
// On success (or an already-mounted hit) mount_img.lnk records the backing
// image + device so unmount can detach again; on failure anything we
// attached is released right away.
static int process_image_file(const char *img_path, char *game_name_out,
                              size_t name_size, char *title_id_out, size_t tid_size,
                              const char *backport_root) {
    char mntpt[PATH_MAX], dev[64];
    int unit = -1;
    {
        char chk[300];
        const char *bn = strrchr(img_path, '/');
        snprintf(chk, sizeof(chk), "Attaching image %s...",
                 bn ? bn + 1 : img_path);
        send_progress_message(chk);
    }
    int mrc = suite_image_mount(img_path, mntpt, sizeof(mntpt),
                                dev, sizeof(dev), &unit);
    if (mrc == -2) {
        const char *bn = strrchr(img_path, '/');
        bn = bn ? bn + 1 : img_path;
        snprintf(game_name_out, name_size, "%s", bn);
        char msg[320];
        snprintf(msg, sizeof(msg),
                 "%s is still being copied - mount again in a few seconds", bn);
        send_progress_message(msg);
        return 4;
    }
    if (mrc < 0) {
        send_progress_message("Image attach failed (/dev/lvdctl)");
        return -1;
    }
    int prc = process_game(mntpt, game_name_out, name_size, title_id_out, tid_size,
                           backport_root);
    if ((prc == 0 || prc == 2) && title_id_out && title_id_out[0]) {
        // Fresh mounts wrote mount.lnk = mntpt; the already-mounted path is
        // only reached when mount.lnk already equals mntpt — either way the
        // title's tracking now points at this image's mount point, so it is
        // safe to record the backing image + device for later detach.
        char ilnk[PATH_MAX];
        snprintf(ilnk, sizeof(ilnk), "/user/app/%s/mount_img.lnk", title_id_out);
        FILE *f = fopen(ilnk, "w");
        if (f) { fprintf(f, "%s\n%s", img_path, dev); fclose(f); }
        return prc;
    }
    if (mrc == 0)                       // only release what we attached
        suite_image_release(mntpt, dev);
    return prc;
}

// Per-game result bookkeeping shared by the top-level scan and the nested
// image scan (one directory level inside each entry).
typedef struct {
    mount_job_t *job;
    int total_games, current_game;
    int mounted_count, skipped_count, failed_count, duplicate_count, copying_count;
    char mounted_games[20][300];
    int stored_names;
} mount_ctx_t;

static void mount_result_note(mount_ctx_t *ctx, int result,
                              const char *game_name, const char *title_id) {
    ctx->current_game++;
    if (result == 0) {
        if (ctx->stored_names < 20) {
            snprintf(ctx->mounted_games[ctx->stored_names],
                     sizeof(ctx->mounted_games[0]), "%s", game_name);
            ctx->stored_names++;
        }
        ctx->mounted_count++;
        char notify_msg[512];
        snprintf(notify_msg, sizeof(notify_msg), "Mounting %d/%d (%d%%)\n%s",
                 ctx->current_game, ctx->total_games,
                 ctx->total_games > 0 ? (ctx->current_game * 100) / ctx->total_games : 0,
                 game_name);
        send_notification(notify_msg);
    }
    {
        char prog[384];
        snprintf(prog, sizeof(prog), "%d/%d: %s", ctx->current_game,
                 ctx->total_games, game_name[0] ? game_name : title_id);
        send_progress_message(prog);
    }
    if (result == 2 || result == 5) ctx->skipped_count++;
    else if (result == 3) ctx->duplicate_count++;
    else if (result == 4) ctx->copying_count++;
    else if (result != 0) ctx->failed_count++;
}

// Scan one directory level for image files and run the full mount pipeline
// on each (called for every scan-path entry — folder dumps can hold images
// next to their game files, plain dirs can be image containers).
static void scan_nested_images(const char *dir, mount_ctx_t *ctx,
                               const char *backport_root) {
    // The backports dir holds patch files, not games — never descend into it.
    const char *bn = strrchr(dir, '/');
    if (bn && strcmp(bn + 1, "backports") == 0) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    const char *flt = ctx->job->title_filter;
    while ((e = readdir(d))) {
        if (!suite_img_fs_type(e->d_name)) continue;
        if (flt[0] && strncmp(e->d_name, flt, strlen(flt)) != 0) continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        char gn[256] = {}, tid[12] = {};
        dbg_log("img> "); dbg_log(e->d_name); dbg_log("\n");
        int r = process_image_file(p, gn, sizeof(gn), tid, sizeof(tid),
                                   backport_root);
        dbg_kv("img< result=", (unsigned long)r);
        mount_result_note(ctx, r, gn, tid);
    }
    closedir(d);
}

// Handle one candidate entry during a drive scan: image files and game
// dirs are counted (process=0) or mounted (process=1).
static void drive_scan_entry(const char *path, const char *name, int is_dir,
                             mount_ctx_t *ctx, int process,
                             const char *backport_root) {
    const char *flt = ctx->job->title_filter;
    if (flt[0] && strncmp(name, flt, strlen(flt)) != 0) return;
    if (!process) { ctx->total_games++; return; }
    char gn[256] = {}, tid[12] = {};
    int r = is_dir ? process_game(path, gn, sizeof(gn), tid, sizeof(tid),
                                  backport_root)
                   : process_image_file(path, gn, sizeof(gn), tid, sizeof(tid),
                                        backport_root);
    mount_result_note(ctx, r, gn, tid);
}

// Scan the contents of a container dir on a storage drive (e.g.
// /mnt/usb0/games or /mnt/usb0/homebrew): entries that are image files,
// game dirs (sce_sys present), or deeper container dirs (nested image
// files only, one more level).
static void drive_scan_container(const char *dir, mount_ctx_t *ctx,
                                 int process, const char *backport_root) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!strcmp(e->d_name, "backports")) continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            if (suite_img_fs_type(e->d_name))
                drive_scan_entry(p, e->d_name, 0, ctx, process, backport_root);
            continue;
        }
        if (!S_ISDIR(st.st_mode)) continue;
        if (dir_has_sce_sys(p)) {
            drive_scan_entry(p, e->d_name, 1, ctx, process, backport_root);
            scan_nested_images(p, ctx, backport_root);
        } else if (is_games_dir_of_loader(p)) {
            drive_scan_container(p, ctx, process, p);
        } else if (process) {
            scan_nested_images(p, ctx, backport_root);
        } else {
            // count nested images one more level down
            const char *flt = ctx->job->title_filter;
            DIR *sd = opendir(p);
            if (!sd) continue;
            struct dirent *se;
            while ((se = readdir(sd))) {
                if (!suite_img_fs_type(se->d_name)) continue;
                if (flt[0] && strncmp(se->d_name, flt, strlen(flt))) continue;
                char sp[PATH_MAX];
                snprintf(sp, sizeof(sp), "%s/%s", p, se->d_name);
                struct stat sst;
                if (stat(sp, &sst) == 0 && S_ISREG(sst.st_mode))
                    ctx->total_games++;
            }
            closedir(sd);
        }
    }
    closedir(d);
}

// Scan a mounted storage drive root: game dirs and image files at the top
// level, plus every first-level folder as a potential container.
static void drive_scan_root(const char *root, mount_ctx_t *ctx, int process) {
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!strcmp(e->d_name, "backports")) continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", root, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            if (suite_img_fs_type(e->d_name))
                drive_scan_entry(p, e->d_name, 0, ctx, process, root);
            continue;
        }
        if (!S_ISDIR(st.st_mode)) continue;
        if (dir_has_sce_sys(p)) {
            drive_scan_entry(p, e->d_name, 1, ctx, process, root);
            scan_nested_images(p, ctx, root);
        } else {
            // Container dir keeps itself as backport root so patches land
            // in <container>/backports — same convention the games/ path
            // scan used before.
            drive_scan_container(p, ctx, process, p);
        }
    }
    closedir(d);
}

// The real scan/mount/registration body — runs inside the crash guard of
// mount_games_worker so a faulting Sce call can never take the server down.
static void mount_games_body(mount_job_t* job, int sock);

static void* mount_games_worker(void* arg) {
    mount_job_t* job = (mount_job_t*)arg;
    int sock = job->client_sock;
    // Stream RESP_PROGRESS lines to THIS client while the scan runs
    progress_socket_set(sock);
    game_sizer_yield();

    wdg_install_handler();
    if (sigsetjmp(t_wdg_jmp, 1) == 0) {
        t_wdg_armed = 1;
        mount_games_body(job, sock);
        t_wdg_armed = 0;
    } else {
        // Crash path. NOTE: do NOT blindly unlock mutexes here — unlocking a
        // mutex this thread does not own is UB and crashed the process right
        // after the longjmp (observed: second SIGBUS -> SIG_DFL -> dead
        // payload). The body's only mutex window is the short list-reset, and
        // g_extendedinfo_lock is never taken on this path at all.
        dbg_log("mount WORKER CRASHED (longjmp)\n");
        t_wdg_armed = 0;
        __atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
        dbg_log("cp> send_resp\n");
        send_resp_locked(sock, RESP_ERROR, "Mount worker crashed (contained)", 31);
        dbg_log("cp< sent\n");
        progress_socket_clear(sock);
    }
    dbg_log("mount worker exit\n");
    __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
    // job intentionally NOT freed: the heartbeat thread may still be reading
    // job->done (pre-existing pattern, tiny leak).
    return NULL;
}

// Find the SceShellUI renderer pid (-1 if absent). NEVER matches
// SceShellCore — killing THAT crashes the session (proven).
static pid_t find_shellui(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t size = 0;
    pid_t found = -1;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) == 0 && size > 0) {
        size += size / 8;
        char *buf = malloc(size);
        if (buf) {
            if (sysctl(mib, 4, buf, &size, NULL, 0) == 0) {
                for (char *p = buf; p + sizeof(int) <= buf + size; ) {
                    struct kinfo_proc *ki = (struct kinfo_proc *)p;
                    if (ki->ki_structsize <= 0) break;
                    p += ki->ki_structsize;
                    if (strncmp(ki->ki_comm, "SceShellUI", 10) == 0 &&
                        ki->ki_comm[10] == '\0') {
                        found = ki->ki_pid;
                        break;
                    }
                }
            }
            free(buf);
        }
    }
    return found;
}

// Bounce the UI renderer: the compositor respawns it and the fresh instance
// re-reads app.db — needed under kstuff where we register titles by direct
// DB writes (no daemon IPC = no live UI notification). Screen flashes for
// ~10s; this process is unaffected.
static void restart_shellui(void) {
    pid_t p = find_shellui();
    if (p > 0) kill(p, SIGKILL);
}

static void mount_games_body(mount_job_t* job, int sock) {
    dbg_log("mount_body enter\n");
    dbg_kx("  wtid=0x", (unsigned long)pthread_self());
    // Reset dedup table: the mount worker is the only writer (serialized by
    // g_mount_running); readers only sample the count atomically.
    __atomic_store_n(&g_mounted_count, 0, __ATOMIC_SEQ_CST);
    g_healed_registrations = 0;
    g_ui_dirty = 0;
    dbg_log("mb list cleared\n");

    // (AppInstUtil Initialize happens lazily inside register_title() — one
    // shot, watchdog-guarded.)

    // Remount /system_ex as writable
    dbg_log("mb remount>\n");
    remount_system_ex();
    dbg_log("mb remount<\n");

    dbg_log("mb aum>\n");
    int cleaned = auto_unmount_deleted_games();
    dbg_kv("mount_body cleaned=", (unsigned long)cleaned);

    mount_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.job = job;
    struct stat st;

    // First pass: count total games across all paths (folder dumps + image
    // files, both at top level and one level inside each subdirectory).
    for (int pi = 0; pi < (int)NUM_GAME_SCAN_PATHS; pi++) {
        if (stat(GAME_SCAN_PATHS[pi], &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
        DIR* d = opendir(GAME_SCAN_PATHS[pi]);
        if (!d) continue;
        struct dirent* e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            int name_match = !(job->title_filter[0] &&
                strncmp(e->d_name, job->title_filter, strlen(job->title_filter)) != 0);
            char gp[PATH_MAX];
            snprintf(gp, sizeof(gp), "%s/%s", GAME_SCAN_PATHS[pi], e->d_name);
            if (stat(gp, &st) != 0) continue;
            if (S_ISREG(st.st_mode)) {
                if (name_match && suite_img_fs_type(e->d_name))
                    ctx.total_games++;
                continue;
            }
            if (!S_ISDIR(st.st_mode)) continue;
            if (name_match) ctx.total_games++;
            DIR *sd = opendir(gp);
            if (sd) {
                struct dirent *se;
                while ((se = readdir(sd))) {
                    if (!suite_img_fs_type(se->d_name)) continue;
                    if (job->title_filter[0] &&
                        strncmp(se->d_name, job->title_filter,
                                strlen(job->title_filter)) != 0) continue;
                    char sp[PATH_MAX];
                    snprintf(sp, sizeof(sp), "%s/%s", gp, se->d_name);
                    struct stat sst;
                    if (stat(sp, &sst) == 0 && S_ISREG(sst.st_mode))
                        ctx.total_games++;
                }
                closedir(sd);
            }
        }
        closedir(d);
    }

    // Mounted external drives: count candidates at the root and inside
    // each first-level container dir (covers games in non-games folders
    // like /mnt/usb0/homebrew/, and any usbN mount that actually exists).
    char storage_roots[STORAGE_ROOT_MAX][PATH_MAX];
    int nroots = collect_storage_roots(storage_roots, STORAGE_ROOT_MAX);
    for (int ri = 0; ri < nroots; ri++)
        drive_scan_root(storage_roots[ri], &ctx, 0);

    // Send progress: starting
    {
        char prog_msg[256];
        snprintf(prog_msg, sizeof(prog_msg), "Scanning %d games across %d locations...",
                 ctx.total_games, (int)NUM_GAME_SCAN_PATHS + nroots);
        send_notification(prog_msg);
    }

    // Second pass: process all games — folder dumps via process_game(), image
    // files via the virtual-disk pipeline, plus image files one level inside
    // each subdirectory.
    for (int pi = 0; pi < (int)NUM_GAME_SCAN_PATHS; pi++) {
        const char* base_path = GAME_SCAN_PATHS[pi];
        if (stat(base_path, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;

        DIR* d = opendir(base_path);
        if (!d) continue;

        struct dirent* e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;

            char game_path[PATH_MAX];
            snprintf(game_path, sizeof(game_path), "%s/%s", base_path, e->d_name);
            if (stat(game_path, &st) != 0) continue;
            int name_match = !(job->title_filter[0] &&
                strncmp(e->d_name, job->title_filter, strlen(job->title_filter)) != 0);

            char game_name[256] = {};
            char title_id[12] = {};

            if (S_ISREG(st.st_mode)) {
                if (!name_match || !suite_img_fs_type(e->d_name)) continue;
                dbg_log("img> "); dbg_log(e->d_name); dbg_log("\n");
                int result = process_image_file(game_path, game_name,
                                                sizeof(game_name), title_id,
                                                sizeof(title_id), base_path);
                dbg_kv("img< result=", (unsigned long)result);
                mount_result_note(&ctx, result, game_name, title_id);
                continue;
            }
            if (!S_ISDIR(st.st_mode)) continue;
            // The backports dir holds patch trees, not games — skip it as a
            // candidate AND as a nested-image source.
            if (strcmp(e->d_name, "backports") == 0) continue;

            if (name_match) {
                dbg_log("pg> "); dbg_log(e->d_name); dbg_log("\n");
                int result = process_game(game_path, game_name, sizeof(game_name),
                                          title_id, sizeof(title_id), base_path);
                dbg_kv("pg< result=", (unsigned long)result);
                mount_result_note(&ctx, result, game_name, title_id);
            }
            scan_nested_images(game_path, &ctx, base_path);
        }
        closedir(d);
    }

    // Process candidates on the mounted external drives.
    for (int ri = 0; ri < nroots; ri++)
        drive_scan_root(storage_roots[ri], &ctx, 1);

    // Build response message for client
    char response[8192];
    int off = 0;
    
    if (cleaned > 0) {
        off += snprintf(response + off, sizeof(response) - off, 
                       "Cleaned: %d deleted game(s)\n", cleaned);
    }
    
    off += snprintf(response + off, sizeof(response) - off,
                   "New mounts: %d\n", ctx.mounted_count);

    if (ctx.mounted_count > 0 && ctx.stored_names > 0) {
        off += snprintf(response + off, sizeof(response) - off, "Mounted games:\n");
        for (int i = 0; i < ctx.stored_names && off < (int)sizeof(response) - 100; i++) {
            off += snprintf(response + off, sizeof(response) - off,
                          "  %s\n", ctx.mounted_games[i]);
        }
    }

    off += snprintf(response + off, sizeof(response) - off,
                   "Already mounted: %d\n", ctx.skipped_count);
    if (ctx.duplicate_count > 0) {
        off += snprintf(response + off, sizeof(response) - off,
                       "Duplicates skipped: %d\n", ctx.duplicate_count);
    }
    if (ctx.copying_count > 0) {
        off += snprintf(response + off, sizeof(response) - off,
                       "Still copying, try again: %d\n", ctx.copying_count);
    }
    off += snprintf(response + off, sizeof(response) - off,
                   "Failed: %d\nTotal active: %d",
                   ctx.failed_count, ctx.mounted_count + ctx.skipped_count);

    // Send final PS5 notification
    if (ctx.mounted_count > 0) {
        char msg[2048];
        snprintf(msg, sizeof(msg), "Game Mounter\nMounted %d new game(s)\n%d already mounted",
                 ctx.mounted_count, ctx.skipped_count);
        send_notification(msg);
    } else if (ctx.skipped_count > 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Game Mounter\nAll %d game(s) already mounted", ctx.skipped_count);
        send_notification(msg);
    } else if (ctx.copying_count > 0) {
        send_notification("Game Mounter\nImage still being copied - try again shortly");
    } else {
        send_notification("Game Mounter\nNo games found to mount");
    }

    // done BEFORE the final OK so the heartbeat can never interleave a
    // progress frame with the response (mirrors the unmount worker).
    __atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
    dbg_log("mount_body sending final OK\n");
    send_ok(sock, response);
    progress_socket_clear(sock);
    dbg_log("mount_body done\n");

    // Direct-DB registration bypasses the daemon, so nothing tells the UI
    // that the registry changed — bounce SceShellUI so new icons appear (and
    // removed ones disappear) without a console reboot. Only when something
    // actually changed: already-mounted games touch nothing (the heal path
    // only re-registers rows that are missing), so a pure-skip run must not
    // flash the home screen for no reason.
    // Direct-DB registration bypasses the daemon, so nothing tells the UI
    // that the registry changed — bounce SceShellUI so new icons appear.
    // Daemon-path changes (ShellCore bridge / AppUnInstall) notify the UI
    // themselves and never need this. Wait (bounded) for any async
    // unregister workers before deciding.
    if (!etahen_present()) {
        for (int i = 0; i < 400 && g_unreg_pending > 0; i++)
            usleep(100 * 1000);
        if (g_ui_dirty) {
            send_notification("Refreshing home screen...");
            usleep(500 * 1000);
            restart_shellui();
        }
        g_ui_dirty = 0;
    }
}

// Heartbeat thread: streams a RESP_PROGRESS every 3s so the client never sits
// on a silent socket past its read timeout while the mount grinds on.
static void* mount_games_heartbeat(void* arg) {
    mount_job_t* job = (mount_job_t*)arg;
    struct timespec one_sec = { 1, 0 };
    for (int i = 0; i < 40; i++) {              // 40 x 3s = 2 min, then give up
        for (int j = 0; j < 3; j++) {
            if (__atomic_load_n(&job->done, __ATOMIC_SEQ_CST)) return NULL;
            nanosleep(&one_sec, NULL);
        }
        if (__atomic_load_n(&job->done, __ATOMIC_SEQ_CST)) return NULL;
        send_progress_message("Mount Games still working...");
    }
    return NULL;
}

// v6.1.3: Mount Games now runs on a detached worker with its own heartbeat
// thread (same pattern as the unmount path). Before, the whole scan ran on
// the command thread: a single blocked syscall (busy vnode, wedged dlopen)
// froze the command loop — no heartbeats, no other commands, payload looked
// dead and had to be killed from the Toolbox. Now the command loop returns
// immediately and RESP_PROGRESS lines keep the client fed.
static void spawn_mount_job(client_session_t *session, const char *title_filter) {
    // One mount at a time — a second click while one runs must not spawn a
    // parallel worker (see g_mount_running above).
    if (__atomic_exchange_n(&g_mount_running, 1, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "Mount already in progress");
        return;
    }
    mount_job_t* job = (mount_job_t*)malloc(sizeof(mount_job_t));
    if (!job) {
        __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
        send_error(session->sock, "Out of memory");
        return;
    }
    memset(job, 0, sizeof(*job));
    job->client_sock = session->sock;
    if (title_filter) snprintf(job->title_filter, sizeof(job->title_filter), "%s", title_filter);

    // Immediate acknowledgement: the client hears from us within
    // milliseconds. The worker owns progress + final OK from here on.
    progress_socket_set(session->sock);
    send_progress_message(job->title_filter[0] ? "Starting Mount Game..." : "Starting Mount Games...");

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t hb_tid;
    bool hb_ok = (pthread_create(&hb_tid, &at, mount_games_heartbeat, job) == 0);
    if (!hb_ok) pthread_attr_destroy(&at);

    pthread_t w_tid;
    if (pthread_create(&w_tid, hb_ok ? NULL : &at, mount_games_worker, job) != 0) {
        if (hb_ok) pthread_cancel(hb_tid);
        pthread_attr_destroy(&at);
        free(job);
        __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
        progress_socket_clear(session->sock);
        send_error(session->sock, "Failed to start mount worker");
        return;
    }
    if (hb_ok) pthread_attr_destroy(&at);
    // Session thread returns to the command loop immediately.
}

void handle_mount_games(client_session_t *session) {
    spawn_mount_job(session, NULL);
}

// MOUNT_GAME — same worker pipeline filtered to a single title id.
void handle_mount_game(client_session_t *session, const char *title_id) {
    if (!title_id || strlen(title_id) < 4) {
        send_error(session->sock, "Usage: title_id");
        return;
    }
    spawn_mount_job(session, title_id);
}

// ============================================================================
// HARDWARE & SYSTEM INFO FUNCTIONS
// ============================================================================

// Handle GET_GAME_LIST - Get list of all mounted games with details
// Emit one mountable entry into the game-list response buffer.
// Folder candidates need a title-shaped name and sce_sys/param.json
// (same rules as the static-path listing); image files are listed with
// the filename stem as the id — MOUNT_GAME matches it as a name prefix.
// Returns bytes written (0 when the entry isn't mountable/listable).
static int list_candidate(const char *name, const char *path,
                          const struct stat *st, char *out, int space,
                          int *count) {
    if (space < 64) return 0;
    char tid[16] = {}, game_name[256] = "Unknown";
    uint64_t size = 0;

    if (S_ISDIR(st->st_mode)) {
        snprintf(tid, sizeof(tid), "%s", name);
        char *dash = strstr(tid, "-app");
        if (dash) *dash = '\0';
        if ((strncmp(tid, "CUSA", 4) != 0 && strncmp(tid, "PPSA", 4) != 0) ||
            strlen(tid) != 9)
            return 0;
        char param_json[PATH_MAX];
        snprintf(param_json, sizeof(param_json), "%s/sce_sys/param.json", path);
        struct stat pst;
        if (stat(param_json, &pst) != 0) return 0;
        get_game_name_from_json(param_json, game_name, sizeof(game_name));
        size = game_dir_size(path);
    } else if (S_ISREG(st->st_mode) && suite_img_fs_type(name)) {
        snprintf(tid, sizeof(tid), "%s", name);
        char *dot = strrchr(tid, '.');
        if (dot) *dot = '\0';                 // strip .ffpkg/.exfat/etc.
        if (!tid[0] || strchr(tid, '|') || strchr(tid, '\n')) return 0;
        snprintf(game_name, sizeof(game_name), "%s", tid);
        size = st->st_size;
    } else {
        return 0;
    }

    // Skip anything already registered (it was reported in pass 1).
    char ml[PATH_MAX];
    snprintf(ml, sizeof(ml), "/user/app/%s/mount.lnk", tid);
    FILE *lf = fopen(ml, "r");
    if (lf) { fclose(lf); return 0; }

    int n = snprintf(out, space, "%s|%s|%s|%llu|%s|0\n",
                     tid, game_name, path, (unsigned long long)size,
                     get_game_region(tid));
    if (n <= 0 || n >= space) return 0;
    (*count)++;
    return n;
}

// List mountable entries directly inside one container dir.
static int list_scan_dir(const char *dir, char *out, int space, int *count) {
    int off = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) && off < space) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!strcmp(e->d_name, "backports")) continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode) && is_games_dir_of_loader(p)) {
            off += list_scan_dir(p, out + off, space - off, count);
            continue;
        }
        off += list_candidate(e->d_name, p, &st, out + off, space - off, count);
    }
    closedir(d);
    return off;
}

void handle_get_game_list(client_session_t *session) {
    // While a mount/unmount worker runs, concurrent tree walks (this handler
    // stats paths that nmount is actively binding) can park the thread inside
    // a vnode lock — refuse early instead.
    if (__atomic_load_n(&g_mount_running, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "Mount in progress");
        return;
    }
    char *response = malloc(65536);  // 64KB for game list
    if (!response) {
        send_error(session->sock, "Out of memory");
        return;
    }
    
    int off = 0;
    int game_count = 0;
    
    // Scan /user/app for mounted games (those with mount.lnk)
    DIR *d = opendir("/user/app");
    if (!d) {
        send_error(session->sock, "Cannot open /user/app");
        free(response);
        return;
    }
    
    struct dirent *e;
    while ((e = readdir(d)) && off < 60000) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        
        // Check if it's a valid title ID format (CUSA/PPSA + 5 digits)
        if ((strncmp(e->d_name, "CUSA", 4) != 0 && 
             strncmp(e->d_name, "PPSA", 4) != 0) || 
            strlen(e->d_name) != 9)
            continue;
        
        // Check if mount.lnk exists (indicates it's a mounted game)
        char mount_lnk[PATH_MAX];
        snprintf(mount_lnk, sizeof(mount_lnk), "/user/app/%s/mount.lnk", e->d_name);
        
        FILE *f = fopen(mount_lnk, "r");
        if (!f) continue;  // Not a mounted game
        
        char game_path[PATH_MAX];
        memset(game_path, 0, sizeof(game_path));
        if (!fgets(game_path, sizeof(game_path), f)) {
            fclose(f);
            continue;
        }
        fclose(f);
        game_path[strcspn(game_path, "\r\n")] = '\0';
        
        // Get game name from param.json
        char param_json[PATH_MAX];
        snprintf(param_json, sizeof(param_json), "%s/sce_sys/param.json", game_path);
        char game_name[256] = "Unknown";
        get_game_name_from_json(param_json, game_name, sizeof(game_name));
        
        // Size of the whole folder (0 while it is still being measured)
        uint64_t game_size = game_dir_size(game_path);

        // Get region
        const char *region = get_game_region(e->d_name);
        
        // Check if nullfs mount is active
        char system_ex_app[PATH_MAX];
        snprintf(system_ex_app, sizeof(system_ex_app), "/system_ex/app/%s", e->d_name);
        int is_active = is_mounted(system_ex_app);
        
        // Format: title_id|name|path|size|region|active
        off += snprintf(response + off, 65536 - off,
            "%s|%s|%s|%llu|%s|%d\n",
            e->d_name, game_name, game_path, 
            (unsigned long long)game_size, region, is_active);
        
        game_count++;
    }
    closedir(d);

    // Pass 2: games on disk that are NOT mounted — scan the game storage
    // dirs so the client can list (and mount) them individually.
    for (int pi = 0; pi < (int)NUM_GAME_SCAN_PATHS && off < 60000; pi++) {
        const char *base = GAME_SCAN_PATHS[pi];
        DIR *gd = opendir(base);
        if (!gd) continue;
        struct dirent *ge;
        while ((ge = readdir(gd)) && off < 60000) {
            if (!strcmp(ge->d_name, ".") || !strcmp(ge->d_name, "..")) continue;

            char game_path[PATH_MAX];
            snprintf(game_path, sizeof(game_path), "%s/%s", base, ge->d_name);
            struct stat gst;
            if (stat(game_path, &gst) != 0 || !S_ISDIR(gst.st_mode)) continue;

            // Derive a title id from the dir name: "PPSA12345-app" or "PPSA12345"
            char tid[16];
            snprintf(tid, sizeof(tid), "%s", ge->d_name);
            char *dash = strstr(tid, "-app");
            if (dash) *dash = '\0';
            if ((strncmp(tid, "CUSA", 4) != 0 && strncmp(tid, "PPSA", 4) != 0) ||
                strlen(tid) != 9)
                continue;

            // Skip anything already registered (reported in pass 1)
            char ml[PATH_MAX];
            snprintf(ml, sizeof(ml), "/user/app/%s/mount.lnk", tid);
            FILE *lf = fopen(ml, "r");
            if (lf) { fclose(lf); continue; }

            // Must actually look like a game dir
            char param_json[PATH_MAX];
            snprintf(param_json, sizeof(param_json), "%s/sce_sys/param.json", game_path);
            struct stat pst;
            if (stat(param_json, &pst) != 0) continue;

            char game_name[256] = "Unknown";
            get_game_name_from_json(param_json, game_name, sizeof(game_name));

            uint64_t game_size = game_dir_size(game_path);

            const char *region = get_game_region(tid);

            off += snprintf(response + off, 65536 - off,
                "%s|%s|%s|%llu|%s|0\n",
                tid, game_name, game_path,
                (unsigned long long)game_size, region);
            game_count++;
        }
        closedir(gd);
    }

    // Pass 3: mounted external drives — same idea as pass 2 but games can
    // live at the drive root or inside ANY first-level folder (games/,
    // homebrew/, ...). Image files are listed too: the filename stem works
    // as the mount filter (MOUNT_GAME matches the name prefix).
    {
        char roots[STORAGE_ROOT_MAX][PATH_MAX];
        int nroots = collect_storage_roots(roots, STORAGE_ROOT_MAX);
        for (int ri = 0; ri < nroots && off < 60000; ri++) {
            DIR *rd = opendir(roots[ri]);
            if (!rd) continue;
            struct dirent *re;
            while ((re = readdir(rd)) && off < 60000) {
                if (!strcmp(re->d_name, ".") || !strcmp(re->d_name, "..")) continue;
                if (!strcmp(re->d_name, "backports")) continue;
                char rpath[PATH_MAX];
                snprintf(rpath, sizeof(rpath), "%s/%s", roots[ri], re->d_name);
                struct stat rst;
                if (stat(rpath, &rst) != 0) continue;
                if (S_ISDIR(rst.st_mode) && !dir_has_sce_sys(rpath)) {
                    // Container dir — list its mountable contents one level in.
                    off += list_scan_dir(rpath, response + off, 60000 - off,
                                         &game_count);
                    continue;
                }
                off += list_candidate(re->d_name, rpath, &rst, response + off,
                                      60000 - off, &game_count);
            }
            closedir(rd);
        }
    }

    if (game_count == 0) {
        strcpy(response, "NO_GAMES\n");
        off = strlen(response);
    }

    send_response(session->sock, RESP_DATA, response, off);
    free(response);
}

// Locate a title's icon0.png across every known source. Returns an open
// FILE* (found path copied to out_path) or NULL.
static FILE *open_title_icon(const char *title_id, char *out_path, size_t out_sz) {
    FILE *f = NULL;

    // 1. /user/appmeta/{title_id}/icon0.png
    snprintf(out_path, out_sz, "/user/appmeta/%s/icon0.png", title_id);
    f = fopen(out_path, "rb");

    // 2. /user/app/{title_id}/sce_sys/icon0.png
    if (!f) {
        snprintf(out_path, out_sz, "/user/app/%s/sce_sys/icon0.png", title_id);
        f = fopen(out_path, "rb");
    }

    // 3. Follow mount.lnk to the original game path
    if (!f) {
        char mount_lnk[PATH_MAX];
        snprintf(mount_lnk, sizeof(mount_lnk), "/user/app/%s/mount.lnk", title_id);
        FILE *lnk = fopen(mount_lnk, "r");
        if (lnk) {
            char game_path[PATH_MAX] = {0};
            if (fgets(game_path, sizeof(game_path), lnk)) {
                game_path[strcspn(game_path, "\r\n")] = '\0';
                snprintf(out_path, out_sz, "%s/sce_sys/icon0.png", game_path);
                f = fopen(out_path, "rb");
            }
            fclose(lnk);
        }
    }

    // 4. Scan /user/home/*/savedata_*_meta/user/{title_id}/ for any
    //    *_icon0.png — covers saves of games no longer installed/mounted.
    //    PS5 meta is savedata_prospero_meta, PS4 is savedata_meta. Backup
    //    copies (sce_bu_*_icon0.png) are only used as a last resort.
    if (!f) {
        const char *metas[] = { "savedata_prospero_meta", "savedata_meta" };
        for (int mi = 0; mi < 2 && !f; mi++) {
            DIR *home_dir = opendir("/user/home");
            if (!home_dir) break;
            struct dirent *user_ent;
            while ((user_ent = readdir(home_dir)) && !f) {
                if (!strcmp(user_ent->d_name, ".") || !strcmp(user_ent->d_name, "..")) continue;

                char meta_dir[PATH_MAX];
                snprintf(meta_dir, sizeof(meta_dir),
                         "/user/home/%s/%s/user/%s",
                         user_ent->d_name, metas[mi], title_id);

                DIR *md = opendir(meta_dir);
                if (!md) continue;

                char bu_fallback[PATH_MAX] = {0};
                struct dirent *file_ent;
                while ((file_ent = readdir(md))) {
                    // Pick any file ending in "_icon0.png"
                    size_t nlen = strlen(file_ent->d_name);
                    if (nlen > 10 &&
                        strstr(file_ent->d_name, "icon0.png") != NULL) {
                        if (!strncmp(file_ent->d_name, "sce_bu_", 7)) {
                            snprintf(bu_fallback, sizeof(bu_fallback), "%s/%s",
                                     meta_dir, file_ent->d_name);
                            continue;
                        }
                        snprintf(out_path, out_sz, "%s/%s", meta_dir, file_ent->d_name);
                        f = fopen(out_path, "rb");
                        if (f) break;
                    }
                }
                closedir(md);
                if (!f && bu_fallback[0]) {
                    snprintf(out_path, out_sz, "%s", bu_fallback);
                    f = fopen(out_path, "rb");
                }
            }
            closedir(home_dir);
        }
    }

    // 5. Unmounted games on disk — scan the game storage dirs for
    //    {title_id} or {title_id}-app and read sce_sys/icon0.png.
    if (!f) {
        for (int pi = 0; pi < (int)NUM_GAME_SCAN_PATHS && !f; pi++) {
            DIR *gd = opendir(GAME_SCAN_PATHS[pi]);
            if (!gd) continue;
            struct dirent *ge;
            while ((ge = readdir(gd)) && !f) {
                if (!strcmp(ge->d_name, ".") || !strcmp(ge->d_name, "..")) continue;
                if (strncmp(ge->d_name, title_id, strlen(title_id)) != 0) continue;
                snprintf(out_path, out_sz,
                         "%s/%s/sce_sys/icon0.png", GAME_SCAN_PATHS[pi], ge->d_name);
                f = fopen(out_path, "rb");
            }
            closedir(gd);
        }
    }

    // 6. Unmounted games on external drives — same title-prefix match at
    //    the drive root and inside each first-level container dir.
    if (!f) {
        char roots[STORAGE_ROOT_MAX][PATH_MAX];
        int nroots = collect_storage_roots(roots, STORAGE_ROOT_MAX);
        for (int ri = 0; ri < nroots && !f; ri++) {
            DIR *rd = opendir(roots[ri]);
            if (!rd) continue;
            struct dirent *re;
            char subdirs[64][PATH_MAX];
            int nsub = 0;
            while ((re = readdir(rd)) && !f) {
                if (!strcmp(re->d_name, ".") || !strcmp(re->d_name, "..")) continue;
                char rp[PATH_MAX];
                snprintf(rp, sizeof(rp), "%s/%s", roots[ri], re->d_name);
                struct stat rst;
                if (stat(rp, &rst) != 0 || !S_ISDIR(rst.st_mode)) continue;
                if (strncmp(re->d_name, title_id, strlen(title_id)) == 0) {
                    snprintf(out_path, out_sz, "%s/sce_sys/icon0.png", rp);
                    f = fopen(out_path, "rb");
                }
                if (nsub < 64)
                    snprintf(subdirs[nsub++], PATH_MAX, "%s", rp);
            }
            closedir(rd);
            for (int si = 0; si < nsub && !f; si++) {
                DIR *sd = opendir(subdirs[si]);
                if (!sd) continue;
                struct dirent *se;
                while ((se = readdir(sd)) && !f) {
                    if (strncmp(se->d_name, title_id, strlen(title_id)) != 0) continue;
                    snprintf(out_path, out_sz, "%s/%s/sce_sys/icon0.png",
                             subdirs[si], se->d_name);
                    f = fopen(out_path, "rb");
                }
                closedir(sd);
            }
        }
    }

    return f;
}

// Stream an already-open icon file as RESP_DATA.
static void send_icon_payload(client_session_t *session, FILE *f) {
    fseek(f, 0, SEEK_END);
    long icon_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (icon_size <= 0 || icon_size > 2 * 1024 * 1024) {  // Max 2MB
        fclose(f);
        send_error(session->sock, "Invalid icon size");
        return;
    }

    char *icon_data = malloc(icon_size);
    if (!icon_data) {
        fclose(f);
        send_error(session->sock, "Out of memory");
        return;
    }

    size_t read_bytes = fread(icon_data, 1, icon_size, f);
    fclose(f);

    if ((long)read_bytes != icon_size) {
        free(icon_data);
        send_error(session->sock, "Failed to read icon");
        return;
    }

    send_response(session->sock, RESP_DATA, icon_data, icon_size);
    free(icon_data);
}

// Handle GET_GAME_ICON - Send icon0.png binary for a given title_id
void handle_get_game_icon(client_session_t *session, const char *title_id) {
    if (__atomic_load_n(&g_mount_running, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "Mount in progress");
        return;
    }
    if (!title_id || strlen(title_id) == 0) {
        send_error(session->sock, "No title ID provided");
        return;
    }
    
    // Validate title ID format
    if ((strncmp(title_id, "CUSA", 4) != 0 && 
         strncmp(title_id, "PPSA", 4) != 0) || 
        strlen(title_id) != 9) {
        send_error(session->sock, "Invalid title ID format");
        return;
    }
    
    // Try multiple icon paths (prefer appmeta, then user/app, then game source)
    char icon_path[PATH_MAX];
    FILE *f = open_title_icon(title_id, icon_path, sizeof(icon_path));
    if (!f) {
        send_error(session->sock, "Icon not found");
        return;
    }
    send_icon_payload(session, f);
}

// SAVE_ICON — data = full save image path
//   /user/home/<user>/savedata(_prospero)/<TITLE>/<file>
// Per-save icons live at <dir>_meta/user/<TITLE>/<savename>_icon0.png where
// savename drops the `sdimg_` prefix. Falls back to the title-level icon.
void handle_save_icon(client_session_t *session, const char *path) {
    if (__atomic_load_n(&g_mount_running, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "Mount in progress");
        return;
    }
    char user[64] = {0}, title[16] = {0};
    const char *p = path;
    if (!p || strncmp(p, "/user/home/", 11)) { send_error(session->sock, "Bad save path"); return; }
    p += 11;
    const char *s1 = strchr(p, '/');                    // end of <user>
    if (!s1 || s1 - p <= 0 || s1 - p >= (long)sizeof(user)) { send_error(session->sock, "Bad save path"); return; }
    memcpy(user, p, s1 - p);
    p = s1 + 1;
    const char *s2 = strchr(p, '/');                    // end of <dir>
    if (!s2) { send_error(session->sock, "Bad save path"); return; }
    p = s2 + 1;
    const char *s3 = strchr(p, '/');                    // end of <title>
    if (!s3 || s3 - p != 9 || !s3[1]) { send_error(session->sock, "Bad save path"); return; }
    memcpy(title, p, 9);
    const char *file = s3 + 1;
    if (strncmp(title, "CUSA", 4) && strncmp(title, "PPSA", 4)) {
        send_error(session->sock, "Bad save path");
        return;
    }
    const char *savename = !strncmp(file, "sdimg_", 6) ? file + 6 : file;

    char icon_path[PATH_MAX];
    FILE *f = NULL;
    const char *metas[] = { "savedata_meta", "savedata_prospero_meta" };
    for (int mi = 0; mi < 2 && !f; mi++) {
        char mdir[PATH_MAX];
        snprintf(mdir, sizeof(mdir), "/user/home/%s/%s/user/%s", user, metas[mi], title);
        // Exact per-save icon first, then any *_icon0.png (prefer non-sce_bu_).
        snprintf(icon_path, sizeof(icon_path), "%s/%s_icon0.png", mdir, savename);
        f = fopen(icon_path, "rb");
        if (!f) {
            DIR *md = opendir(mdir);
            if (md) {
                char bu_fallback[PATH_MAX] = {0};
                struct dirent *e;
                while ((e = readdir(md))) {
                    size_t nlen = strlen(e->d_name);
                    if (nlen > 10 && strstr(e->d_name, "icon0.png") != NULL) {
                        if (!strncmp(e->d_name, "sce_bu_", 7)) {
                            snprintf(bu_fallback, sizeof(bu_fallback), "%s/%s", mdir, e->d_name);
                            continue;
                        }
                        snprintf(icon_path, sizeof(icon_path), "%s/%s", mdir, e->d_name);
                        f = fopen(icon_path, "rb");
                        if (f) break;
                    }
                }
                closedir(md);
                if (!f && bu_fallback[0]) {
                    snprintf(icon_path, sizeof(icon_path), "%s", bu_fallback);
                    f = fopen(icon_path, "rb");
                }
            }
        }
    }
    if (!f) f = open_title_icon(title, icon_path, sizeof(icon_path));
    if (!f) {
        send_error(session->sock, "Icon not found");
        return;
    }
    send_icon_payload(session, f);
}

// Handle GET_GAME_PIC - Send pic0.png or pic1.png binary for a given title_id
// Request format: "TITLE_ID:PIC_TYPE" where PIC_TYPE is '0' for pic0 or '1' for pic1
void handle_get_game_pic(client_session_t *session, const char *request) {
    if (!request || strlen(request) < 11) {  // Need at least TITLE_ID:X
        send_error(session->sock, "Invalid request format");
        return;
    }
    
    // Parse title_id and pic type
    char title_id[16] = {0};
    char pic_type = '0';
    
    // Find colon separator
    const char *colon = strchr(request, ':');
    if (!colon || (colon - request) != 9) {
        send_error(session->sock, "Invalid request format (expected TITLE_ID:TYPE)");
        return;
    }
    
    strncpy(title_id, request, 9);
    title_id[9] = '\0';
    pic_type = colon[1];
    
    // Validate title ID
    if ((strncmp(title_id, "CUSA", 4) != 0 && 
         strncmp(title_id, "PPSA", 4) != 0) || 
        strlen(title_id) != 9) {
        send_error(session->sock, "Invalid title ID format");
        return;
    }
    
    // Validate pic type
    if (pic_type != '0' && pic_type != '1') {
        send_error(session->sock, "Invalid pic type (use 0 or 1)");
        return;
    }
    
    char pic_filename[16];
    snprintf(pic_filename, sizeof(pic_filename), "pic%c.png", pic_type);
    
    // Try multiple paths
    char pic_path[PATH_MAX];
    FILE *f = NULL;
    
    // 1. /user/app/{title_id}/sce_sys/picN.png
    snprintf(pic_path, sizeof(pic_path), "/user/app/%s/sce_sys/%s", title_id, pic_filename);
    f = fopen(pic_path, "rb");
    
    // 2. /user/appmeta/{title_id}/picN.png
    if (!f) {
        snprintf(pic_path, sizeof(pic_path), "/user/appmeta/%s/%s", title_id, pic_filename);
        f = fopen(pic_path, "rb");
    }
    
    // 3. Follow mount.lnk to original source
    if (!f) {
        char mount_lnk[PATH_MAX];
        snprintf(mount_lnk, sizeof(mount_lnk), "/user/app/%s/mount.lnk", title_id);
        FILE *lnk = fopen(mount_lnk, "r");
        if (lnk) {
            char game_path[PATH_MAX] = {0};
            if (fgets(game_path, sizeof(game_path), lnk)) {
                game_path[strcspn(game_path, "\r\n")] = '\0';
                snprintf(pic_path, sizeof(pic_path), "%s/sce_sys/%s", game_path, pic_filename);
                f = fopen(pic_path, "rb");
            }
            fclose(lnk);
        }
    }
    
    if (!f) {
        send_error(session->sock, "Picture not found");
        return;
    }
    
    fseek(f, 0, SEEK_END);
    long pic_size = ftell(f);
    fseek(f, 0, SEEK_SET);
    
    // pic1 can be larger (up to 8MB, 3840x2160)
    if (pic_size <= 0 || pic_size > 16 * 1024 * 1024) {
        fclose(f);
        send_error(session->sock, "Invalid picture size");
        return;
    }
    
    char *pic_data = malloc(pic_size);
    if (!pic_data) {
        fclose(f);
        send_error(session->sock, "Out of memory");
        return;
    }
    
    size_t read_bytes = fread(pic_data, 1, pic_size, f);
    fclose(f);
    
    if ((long)read_bytes != pic_size) {
        free(pic_data);
        send_error(session->sock, "Failed to read picture");
        return;
    }
    
    send_response(session->sock, RESP_DATA, pic_data, pic_size);
    free(pic_data);
}

// Helper: Read text file contents into buffer (returns bytes read, 0 on error)
static size_t read_file_text(const char *path, char *buf, size_t buflen) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, buflen - 1, f);
    fclose(f);
    buf[n] = '\0';
    return n;
}

// Helper: Recursively calculate directory size
static uint64_t dir_size_recursive(const char *path) {
    uint64_t total = 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        
        if (S_ISDIR(st.st_mode)) {
            total += dir_size_recursive(full);
        } else if (S_ISREG(st.st_mode)) {
            total += st.st_size;
        }
    }
    closedir(d);
    return total;
}

// Handle GET_GAME_DETAILS - Send detailed info about a game (version, size, paths, etc)
void handle_get_game_details(client_session_t *session, const char *title_id) {
    if (!title_id || strlen(title_id) == 0) {
        send_error(session->sock, "No title ID provided");
        return;
    }
    
    if ((strncmp(title_id, "CUSA", 4) != 0 && 
         strncmp(title_id, "PPSA", 4) != 0) || 
        strlen(title_id) != 9) {
        send_error(session->sock, "Invalid title ID format");
        return;
    }
    
    // Read mount.lnk to get game source path
    char mount_lnk[PATH_MAX];
    snprintf(mount_lnk, sizeof(mount_lnk), "/user/app/%s/mount.lnk", title_id);
    char game_path[PATH_MAX] = {0};
    FILE *lnk = fopen(mount_lnk, "r");
    if (lnk) {
        if (fgets(game_path, sizeof(game_path), lnk)) {
            game_path[strcspn(game_path, "\r\n")] = '\0';
        }
        fclose(lnk);
    }
    
    char response[8192];
    int off = 0;
    
    // Game name from param.json
    char param_json[PATH_MAX];
    snprintf(param_json, sizeof(param_json), "%s/sce_sys/param.json", game_path);
    char game_name[256] = "Unknown";
    get_game_name_from_json(param_json, game_name, sizeof(game_name));
    
    // Read full param.json contents
    char param_content[4096] = {0};
    read_file_text(param_json, param_content, sizeof(param_content));
    
    // Escape newlines in param_content for single-line response
    for (char *p = param_content; *p; p++) {
        if (*p == '\n') *p = ' ';
        else if (*p == '\r') *p = ' ';
    }
    
    // Total game size (recursive)
    uint64_t total_size = 0;
    if (game_path[0]) {
        total_size = dir_size_recursive(game_path);
    }
    
    // EBoot size
    char eboot_path[PATH_MAX];
    snprintf(eboot_path, sizeof(eboot_path), "%s/eboot.bin", game_path);
    struct stat st;
    uint64_t eboot_size = 0;
    if (stat(eboot_path, &st) == 0) {
        eboot_size = st.st_size;
    }
    
    // Mount status
    char system_ex_app[PATH_MAX];
    snprintf(system_ex_app, sizeof(system_ex_app), "/system_ex/app/%s", title_id);
    int is_active = is_mounted(system_ex_app);
    
    // Get modification time of game directory (install date)
    time_t install_date = 0;
    if (game_path[0] && stat(game_path, &st) == 0) {
        install_date = st.st_mtime;
    }
    
    // Format timestamps
    char install_date_str[64] = "Unknown";
    if (install_date > 0) {
        struct tm *tm = localtime(&install_date);
        if (tm) {
            strftime(install_date_str, sizeof(install_date_str), "%Y-%m-%d %H:%M:%S", tm);
        }
    }
    
    // Region
    const char *region = get_game_region(title_id);
    
    off += snprintf(response + off, sizeof(response) - off,
        "title_id=%s\n"
        "name=%s\n"
        "path=%s\n"
        "region=%s\n"
        "total_size=%llu\n"
        "eboot_size=%llu\n"
        "install_date=%s\n"
        "is_active=%d\n"
        "param_json=%s\n",
        title_id,
        game_name,
        game_path,
        region,
        (unsigned long long)total_size,
        (unsigned long long)eboot_size,
        install_date_str,
        is_active,
        param_content);
    
    send_response(session->sock, RESP_DATA, response, off);
}

// Handle LIST_SAVES - Scan /user/home/*/savedata/* and return list of saves
// Format: title_id|user_id|save_path|total_size|mtime_unix\n...
void handle_list_saves(client_session_t *session) {
    char *response = malloc(65536);
    if (!response) {
        send_error(session->sock, "Out of memory");
        return;
    }
    
    int off = 0;
    int save_count = 0;
    
    DIR *home = opendir("/user/home");
    if (!home) {
        send_error(session->sock, "Cannot open /user/home");
        free(response);
        return;
    }
    
    // PS5 saves are in `savedata_prospero`, PS4 legacy in `savedata`
    const char *save_dirs[] = { "savedata_prospero", "savedata" };
    
    struct dirent *user_entry;
    while ((user_entry = readdir(home)) && off < 60000) {
        if (!strcmp(user_entry->d_name, ".") || !strcmp(user_entry->d_name, ".."))
            continue;
        
        // Try both savedata dirs for this user
        for (int si = 0; si < 2; si++) {
            char savedata_path[PATH_MAX];
            snprintf(savedata_path, sizeof(savedata_path),
                     "/user/home/%s/%s", user_entry->d_name, save_dirs[si]);
            
            DIR *sdir = opendir(savedata_path);
            if (!sdir) continue;
            
            struct dirent *save_entry;
            while ((save_entry = readdir(sdir)) && off < 60000) {
                if (!strcmp(save_entry->d_name, ".") || !strcmp(save_entry->d_name, ".."))
                    continue;
                
                // Filter by CUSA/PPSA title_id format (9 chars)
                if ((strncmp(save_entry->d_name, "CUSA", 4) != 0 && 
                     strncmp(save_entry->d_name, "PPSA", 4) != 0) || 
                    strlen(save_entry->d_name) != 9) {
                    continue;
                }
                
                char full_save_path[PATH_MAX];
                snprintf(full_save_path, sizeof(full_save_path),
                         "%s/%s", savedata_path, save_entry->d_name);
                
                struct stat st;
                if (stat(full_save_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
                    continue;
                }
                
                uint64_t save_size = dir_size_recursive(full_save_path);
                
                off += snprintf(response + off, 65536 - off,
                    "%s|%s|%s|%llu|%lld\n",
                    save_entry->d_name,      // title_id
                    user_entry->d_name,      // user_id
                    full_save_path,          // save_path
                    (unsigned long long)save_size,
                    (long long)st.st_mtime);
                
                save_count++;
            }
            closedir(sdir);
        }
    }
    closedir(home);
    
    if (save_count == 0) {
        strcpy(response, "NO_SAVES\n");
        off = strlen(response);
    }
    
    send_response(session->sock, RESP_DATA, response, off);
    free(response);
}

// ============================================================================
// SAVE MANAGER (garlic-savemgr style, adapted for the suite protocol)
//
// Scans individual save IMAGE files (not just title dirs), mounts them
// DECRYPTED at SAVE_MNT via sceFsMountSaveData so the regular file commands
// (LIST_DIR / DOWNLOAD / UPLOAD / DELETE / RENAME) can browse and edit the
// plaintext contents, then unmounts — the modified image is written back to
// its original location.
//
// sceFs* symbols are resolved at RUNTIME (dlopen, kernel_dynlib fallback)
// because libSceFsInternalForVsh isn't guaranteed to be a resolvable NEEDED
// dep under every loader — hard-linking it would kill the ELF under
// restrictive loaders.
// ============================================================================
#define SAVE_MNT        "/data/save_mnt"
#define SAVE_LOCAL_DIR  "/data/save_files"
#define PFS_DECRYPT_KEK 0xc0845302
#define SAVE_KEYBUF_LEN 0x200

typedef struct { uint8_t reserved; char *budgetid; } save_mount_opt_t;

static int (*g_sceFsInitMountSaveDataOpt)(save_mount_opt_t*) = NULL;
static int (*g_sceFsInitUmountSaveDataOpt)(save_mount_opt_t*) = NULL;
static int (*g_sceFsMountSaveData)(save_mount_opt_t*, const char*, const char*, void*) = NULL;
static int (*g_sceFsUmountSaveData)(save_mount_opt_t*, const char*, void*, int) = NULL;
static int (*g_sceFsInitMountGamePkgOpt)(save_mount_opt_t*) = NULL;
static int (*g_sceFsMountGamePkg)(save_mount_opt_t*, const char*, const char*, void*) = NULL;
static int (*g_sceFsInitMountDownloadDataOpt)(save_mount_opt_t*) = NULL;
static int (*g_sceFsMountDownloadData)(save_mount_opt_t*, const char*, const char*, void*) = NULL;
static int g_savefs_resolved = 0;

static pthread_mutex_t g_save_mtx = PTHREAD_MUTEX_INITIALIZER;
static int  g_save_mounted = 0;
static int  g_save_is_ps4 = 0;
static char g_save_src[PATH_MAX] = {0};     // original image path
static char g_save_local[PATH_MAX] = {0};   // image actually mounted (staging copy under /data)
static save_mount_opt_t g_save_mopt;
static uint8_t *g_save_keybuf = NULL;       // heap — survives parked wdg workers

static int resolve_savefs(void) {
    if (g_savefs_resolved)
        return g_sceFsMountSaveData != NULL && g_sceFsUmountSaveData != NULL;

    // Try dlopen first — loads the module if absent and gives plain dlsym.
    static const char *paths[] = {
        "/system/vsh/libSceFsInternalForVsh.sprx",
        "/system/common/lib/libSceFsInternalForVsh.sprx",
        "/preinst2/vsh/libSceFsInternalForVsh.sprx",
        "/preinst2/common/lib/libSceFsInternalForVsh.sprx",
        "libSceFsInternalForVsh.sprx",
        NULL
    };
    void *h = NULL;
    const char *used = NULL;
    for (int i = 0; paths[i] && !h; i++) {
        h = dlopen(paths[i], RTLD_NOW | RTLD_GLOBAL);
        if (h) used = paths[i];
    }
    if (h) {
        g_sceFsInitMountSaveDataOpt  = (int (*)(save_mount_opt_t*))dlsym(h, "sceFsInitMountSaveDataOpt");
        g_sceFsInitUmountSaveDataOpt = (int (*)(save_mount_opt_t*))dlsym(h, "sceFsInitUmountSaveDataOpt");
        g_sceFsMountSaveData         = (int (*)(save_mount_opt_t*, const char*, const char*, void*))dlsym(h, "sceFsMountSaveData");
        g_sceFsUmountSaveData        = (int (*)(save_mount_opt_t*, const char*, void*, int))dlsym(h, "sceFsUmountSaveData");
        g_sceFsInitMountGamePkgOpt   = (int (*)(save_mount_opt_t*))dlsym(h, "sceFsInitMountGamePkgOpt");
        g_sceFsMountGamePkg          = (int (*)(save_mount_opt_t*, const char*, const char*, void*))dlsym(h, "sceFsMountGamePkg");
        g_sceFsMountDownloadData     = (int (*)(save_mount_opt_t*, const char*, const char*, void*))dlsym(h, "sceFsMountDownloadData");
        g_sceFsInitMountDownloadDataOpt = (int (*)(save_mount_opt_t*))dlsym(h, "sceFsInitMountDownloadDataOpt");
    }

    // Fallback: module may already be loaded in our process under a different
    // loader context — find its handle and resolve by NID (nid_encode works
    // for any symbol name).
    if (!g_sceFsMountSaveData) {
        uint32_t mod = 0;
        if (krpc_dynlib_handle(getpid(), "libSceFsInternalForVsh.sprx", &mod) == 0 && mod) {
            char nid[12];
            void *vp;
            nid_encode("sceFsInitMountSaveDataOpt", nid);
            vp = krpc_resolve_sym(getpid(), mod, nid);
            if (vp) g_sceFsInitMountSaveDataOpt = (void*)vp;
            nid_encode("sceFsInitUmountSaveDataOpt", nid);
            vp = krpc_resolve_sym(getpid(), mod, nid);
            if (vp) g_sceFsInitUmountSaveDataOpt = (void*)vp;
            nid_encode("sceFsMountSaveData", nid);
            vp = krpc_resolve_sym(getpid(), mod, nid);
            if (vp) g_sceFsMountSaveData = (void*)vp;
            nid_encode("sceFsUmountSaveData", nid);
            vp = krpc_resolve_sym(getpid(), mod, nid);
            if (vp) g_sceFsUmountSaveData = (void*)vp;
        }
    }

    g_savefs_resolved = 1;
    (void)used;
    return g_sceFsMountSaveData && g_sceFsInitMountSaveDataOpt &&
           g_sceFsUmountSaveData && g_sceFsInitUmountSaveDataOpt;
}

// Read 0x60 bytes at `off` from `path` into dst. Returns 0 on success.
static int save_pread60(const char *path, off_t off, uint8_t *dst) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = pread(fd, dst, 0x60, off);
    close(fd);
    return n == 0x60 ? 0 : -1;
}

// Decrypt the 0x20-byte PFS key: caller has placed the encrypted blob at
// keybuf+0x20; after the ioctl the key sits at keybuf+0x60.
// Heap buffer — the ioctl writes beyond the declared struct bounds on some
// FWs and would smash a stack frame.
static int save_decrypt_key(uint8_t *keybuf) {
    int fd = open("/dev/pfsmgr", O_RDWR);
    if (fd < 0) return -1;
    int r = ioctl(fd, PFS_DECRYPT_KEK, keybuf);
    close(fd);
    return r;
}

// Core mount. Runs under g_save_mtx. Returns 0 or -1 with g_save_err filled.
static char g_save_err[256] = {0};
static int save_mount_internal(const char *src) {
    g_save_err[0] = 0;
    if (g_save_mounted) { snprintf(g_save_err, sizeof(g_save_err), "Another save is already mounted at %s", SAVE_MNT); return -1; }

    // Stale mountpoint from a previous run? Clear it first.
    {
        struct stat ma, mb;
        if (stat(SAVE_MNT, &ma) == 0 && stat("/data", &mb) == 0 && ma.st_dev != mb.st_dev) {
            resolve_savefs();
            if (g_sceFsUmountSaveData && g_sceFsInitUmountSaveDataOpt) {
                save_mount_opt_t uopt;
                memset(&uopt, 0, sizeof(uopt));
                g_sceFsInitUmountSaveDataOpt(&uopt);
                signal(SIGPIPE, SIG_IGN);
                // Sealed-image fs calls are gated on the save-manager authid
                // (garlic keeps it for the whole lifecycle).
                pid_t me = getpid();
                uint64_t oa = kernel_get_ucred_authid(me);
                if (oa) kernel_set_ucred_authid(me, 0x4800000000000010ULL);
                wdg_fn_call((void*)g_sceFsUmountSaveData, &uopt, (void*)SAVE_MNT, NULL, NULL, 20000);
                if (oa) kernel_set_ucred_authid(me, oa);
                sync();
            }
        }
    }

    if (!resolve_savefs()) {
        snprintf(g_save_err, sizeof(g_save_err), "libSceFsInternalForVsh not available on this system");
        return -1;
    }

    // PS4 image detection (garlic: first byte 0x01 => PS4 sealed-key format)
    int fd = open(src, O_RDONLY);
    if (fd < 0) { snprintf(g_save_err, sizeof(g_save_err), "Cannot open %s", src); return -1; }
    uint8_t b0 = 0;
    if (read(fd, &b0, 1) != 1) { close(fd); snprintf(g_save_err, sizeof(g_save_err), "Empty save image"); return -1; }
    close(fd);
    int is_ps4 = (b0 == 0x01);

    // Stage the image under /data when it lives elsewhere — mounting straight
    // from savedata_prospero fails with EPIPE on several FWs (garlic does the
    // same copy dance).
    const char *base = strrchr(src, '/');
    base = base ? base + 1 : src;
    // PS4 sealed saves pair sdimg_<name> with a <name>.bin companion — the
    // `sdimg_` prefix is NOT part of the .bin filename (garlic layout,
    // verified on hardware: sdimg_Default-cv1-sv7 ↔ Default-cv1-sv7.bin).
    const char *savename = !strncmp(base, "sdimg_", 6) ? base + 6 : base;
    const char *local = src;
    char staged[PATH_MAX];
    if (strncmp(src, "/data/", 6) != 0) {
        mkdir(SAVE_LOCAL_DIR, 0755);
        snprintf(staged, sizeof(staged), "%s/%s", SAVE_LOCAL_DIR, base);
        if (copy_file(src, staged) != 0) {
            snprintf(g_save_err, sizeof(g_save_err), "Failed to stage save to %s", staged);
            return -1;
        }
        chmod(staged, 0755);
        // PS4 companion sealed-key file rides along under its real name
        if (is_ps4) {
            char bin_src[PATH_MAX], bin_dst[PATH_MAX];
            int dlen = (int)(base - src);  // includes trailing '/'
            if (dlen > 0 && dlen < (int)sizeof(bin_src) - 1) {
                memcpy(bin_src, src, dlen);
                snprintf(bin_src + dlen, sizeof(bin_src) - dlen, "%s.bin", savename);
                snprintf(bin_dst, sizeof(bin_dst), "%s/%s.bin", SAVE_LOCAL_DIR, savename);
                struct stat bst;
                if (stat(bin_src, &bst) == 0)
                    copy_file(bin_src, bin_dst);
            }
        }
        local = staged;
    }

    if (!g_save_keybuf) g_save_keybuf = calloc(1, SAVE_KEYBUF_LEN);
    if (!g_save_keybuf) { snprintf(g_save_err, sizeof(g_save_err), "Out of memory"); return -1; }
    memset(g_save_keybuf, 0, SAVE_KEYBUF_LEN);

    // Encrypted key blob -> keybuf+0x00 (the pfsmgr ioctl reads input at 0
    // and writes the 0x20-byte key at +0x60 — garlic's exact layout).
    if (is_ps4) {
        char bin_path[PATH_MAX];
        if (local == src) {   // already under /data — companion sits beside it
            int dlen = (int)(base - src);  // includes trailing '/'
            if (dlen <= 0 || dlen >= (int)sizeof(bin_path) - 1) {
                snprintf(g_save_err, sizeof(g_save_err), "Bad PS4 save path");
                return -1;
            }
            memcpy(bin_path, src, dlen);
            snprintf(bin_path + dlen, sizeof(bin_path) - dlen, "%s.bin", savename);
        } else {
            snprintf(bin_path, sizeof(bin_path), "%s/%s.bin", SAVE_LOCAL_DIR, savename);
        }
        if (save_pread60(bin_path, 0, g_save_keybuf) != 0) {
            if (local != src) unlink(local);
            snprintf(g_save_err, sizeof(g_save_err), "Missing/unreadable PS4 sealed key: %s", bin_path);
            return -1;
        }
    } else {
        if (save_pread60(local, 0x800, g_save_keybuf) != 0) {
            if (local != src) unlink(local);
            snprintf(g_save_err, sizeof(g_save_err), "Cannot read key blob at offset 0x800");
            return -1;
        }
    }

    if (save_decrypt_key(g_save_keybuf) != 0) {
        if (local != src) unlink(local);
        snprintf(g_save_err, sizeof(g_save_err), "pfsmgr key decryption failed (/dev/pfsmgr unavailable?)");
        return -1;
    }
    uint8_t *key = g_save_keybuf + 0x60;

    // Mount — garlic runs the ENTIRE mount→umount lifecycle under the
    // save-manager authid (0x4800000000000010): the kernel gates both the
    // mount AND the sealed write-back at umount on that credential. Running
    // the umount under our ShellCore authid produced invalidly-sealed images
    // on hardware (saves wiped by the OS integrity check). Swap it in for the
    // call, restore immediately after — and do the same at umount time.
    memset(&g_save_mopt, 0, sizeof(g_save_mopt));
    g_sceFsInitMountSaveDataOpt(&g_save_mopt);
    g_save_mopt.budgetid = "system";

    mkdir(SAVE_MNT, 0777);
    signal(SIGPIPE, SIG_IGN);   // mount may raise SIGPIPE — don't die on it

    pid_t me = getpid();
    uint64_t old_authid = kernel_get_ucred_authid(me);
    if (old_authid) kernel_set_ucred_authid(me, 0x4800000000000010ULL);
    send_progress_message("save: calling sceFsMountSaveData");
    int r = wdg_fn_call((void*)g_sceFsMountSaveData, &g_save_mopt, (void*)local,
                        (void*)SAVE_MNT, key, 45000);
    if (old_authid) kernel_set_ucred_authid(me, old_authid);
    if (r < 0 && r != -2 && old_authid) {
        // Fallback for FWs that reject the save-mgr creds on mount.
        send_progress_message("save: retrying under default creds");
        r = wdg_fn_call((void*)g_sceFsMountSaveData, &g_save_mopt, (void*)local,
                        (void*)SAVE_MNT, key, 45000);
    }

    // Positive return = mount handle (success); negative = error. Verify the
    // mountpoint is really on a different fs — a small positive ret can also
    // be a kernel errno on some FWs.
    if (r >= 0) {
        struct stat ma, mb;
        if (stat(SAVE_MNT, &ma) == 0 && stat("/data", &mb) == 0 && ma.st_dev == mb.st_dev)
            r = -1;   // not actually mounted
    }
    if (r < 0) {
        if (local != src) unlink(local);
        snprintf(g_save_err, sizeof(g_save_err), "sceFsMountSaveData failed: %d (local=%s)", r, local);
        return -1;
    }

    g_save_mounted = 1;
    g_save_is_ps4 = is_ps4;
    snprintf(g_save_src, sizeof(g_save_src), "%s", src);
    snprintf(g_save_local, sizeof(g_save_local), "%s", local);
    return 0;
}

// discard=1 → unmount and THROW AWAY the staged image (read-only sessions
// like backup/browse: the original sealed file is never rewritten).
static int save_umount_internal(int discard) {
    g_save_err[0] = 0;
    int had_state = g_save_mounted;
    if (!had_state) {
        // Best-effort: something may still be mounted at SAVE_MNT from a
        // previous run. Check it's actually a mountpoint by probing dev.
        struct stat a, b;
        if (stat(SAVE_MNT, &a) != 0 || stat("/data", &b) != 0 || a.st_dev == b.st_dev) {
            snprintf(g_save_err, sizeof(g_save_err), "No save is mounted");
            return -1;
        }
    }
    if (!resolve_savefs()) {
        snprintf(g_save_err, sizeof(g_save_err), "libSceFsInternalForVsh not available");
        return -1;
    }

    save_mount_opt_t uopt;
    memset(&uopt, 0, sizeof(uopt));
    g_sceFsInitUmountSaveDataOpt(&uopt);
    signal(SIGPIPE, SIG_IGN);
    // The sealed write-back is gated on the save-manager authid, same as the
    // mount — garlic never drops it for the session. Swap in for the call.
    pid_t me = getpid();
    uint64_t old_authid = kernel_get_ucred_authid(me);
    if (old_authid) kernel_set_ucred_authid(me, 0x4800000000000010ULL);
    int r = wdg_fn_call((void*)g_sceFsUmountSaveData, &uopt, (void*)SAVE_MNT, NULL, NULL, 45000);
    if (old_authid) kernel_set_ucred_authid(me, old_authid);
    sync();

    if (r < 0) {
        // NEVER copy a possibly half-flushed staged image over the original
        // (a timed-out umount can still be writing it in the background).
        // Keep the mounted state so the user can retry the unmount.
        snprintf(g_save_err, sizeof(g_save_err),
                 "sceFsUmountSaveData failed (%d) — save left untouched, still mounted; retry unmount", r);
        return r;
    }

    if (had_state && !discard && strcmp(g_save_local, g_save_src) != 0) {
        // Write the (possibly modified) staged image back over the original —
        // ATOMICALLY: copy to a sibling temp, verify size (PFS images are
        // fixed-size), sync, then rename over the original. A mid-copy
        // failure can never truncate the real save.
        struct stat ss, os;
        if (stat(g_save_local, &ss) == 0 && stat(g_save_src, &os) == 0 &&
            S_ISREG(ss.st_mode) && ss.st_size == os.st_size) {
            char tmp[PATH_MAX];
            snprintf(tmp, sizeof(tmp), "%s.wb", g_save_src);
            if (copy_file(g_save_local, tmp) == 0) {
                sync();
                if (rename(tmp, g_save_src) != 0) {
                    unlink(tmp);
                    snprintf(g_save_err, sizeof(g_save_err),
                             "Unmounted but write-back rename failed — original kept (%s)", g_save_src);
                }
            } else {
                unlink(tmp);
                snprintf(g_save_err, sizeof(g_save_err),
                         "Unmounted but write-back failed (%s -> %s) — original kept", g_save_local, g_save_src);
            }
        } else {
            snprintf(g_save_err, sizeof(g_save_err),
                     "Staged image missing/size mismatch — original untouched (%s)", g_save_src);
        }
    }

    // Drop the staged scratch files — they're copies, safe to unlink now.
    if (had_state && g_save_local[0] && strcmp(g_save_local, g_save_src) != 0)
        unlink(g_save_local);
    if (had_state && g_save_is_ps4) {
        const char *base = strrchr(g_save_local, '/');
        const char *sname = base ? base + 1 : g_save_local;
        if (!strncmp(sname, "sdimg_", 6)) sname += 6;
        char leftover[PATH_MAX];
        snprintf(leftover, sizeof(leftover), "%s/%s.bin", SAVE_LOCAL_DIR, sname);
        unlink(leftover);
    }
    rmdir(SAVE_MNT);

    g_save_mounted = 0;
    g_save_src[0] = g_save_local[0] = 0;
    g_save_is_ps4 = 0;
    return r;
}

// SAVE_SCAN — file-level list, garlic style.
// Line: path|title_id|save_name|user|size|is_ps4|has_bin
void handle_save_scan(client_session_t *session) {
    char *response = malloc(131072);
    if (!response) { send_error(session->sock, "Out of memory"); return; }
    int off = 0, count = 0;

    DIR *home = opendir("/user/home");
    if (!home) { send_error(session->sock, "Cannot open /user/home"); free(response); return; }

    const char *save_dirs[] = { "savedata_prospero", "savedata" };
    struct dirent *ue;
    while ((ue = readdir(home)) && off < 120000) {
        if (ue->d_name[0] == '.') continue;
        for (int si = 0; si < 2; si++) {
            char sroot[PATH_MAX];
            snprintf(sroot, sizeof(sroot), "/user/home/%s/%s", ue->d_name, save_dirs[si]);
            DIR *sdir = opendir(sroot);
            if (!sdir) continue;
            struct dirent *te;
            while ((te = readdir(sdir)) && off < 120000) {
                if (te->d_name[0] == '.') continue;
                if ((strncmp(te->d_name, "CUSA", 4) && strncmp(te->d_name, "PPSA", 4)) ||
                    strlen(te->d_name) != 9) continue;
                char tdir[PATH_MAX];
                snprintf(tdir, sizeof(tdir), "%s/%s", sroot, te->d_name);
                struct stat tst;
                if (stat(tdir, &tst) != 0 || !S_ISDIR(tst.st_mode)) continue;

                DIR *td = opendir(tdir);
                if (!td) continue;
                struct dirent *fe;
                while ((fe = readdir(td)) && off < 120000) {
                    if (fe->d_name[0] == '.') continue;
                    int nlen = (int)strlen(fe->d_name);
                    if (nlen > 4 && !strcmp(fe->d_name + nlen - 4, ".bin")) continue;  // key file, not a save

                    char fpath[PATH_MAX];
                    snprintf(fpath, sizeof(fpath), "%s/%s", tdir, fe->d_name);
                    struct stat fst;
                    if (stat(fpath, &fst) != 0 || !S_ISREG(fst.st_mode)) continue;

                    // In the PS4-legacy `savedata` dir, sdimg_* files are only
                    // real saves when the sealed .bin key companion exists
                    // (garlic's filter). The companion drops the `sdimg_`
                    // prefix: sdimg_Foo pairs with Foo.bin — verified on
                    // hardware (CUSA09417: sdimg_Default-cv1-sv7 ↔
                    // Default-cv1-sv7.bin). PS5 `savedata_prospero` images are
                    // self-contained — no companion needed, name irrelevant.
                    int has_bin = 0;
                    {
                        const char *keyname = fe->d_name;
                        if (!strncmp(keyname, "sdimg_", 6)) keyname += 6;
                        char binp[PATH_MAX];
                        snprintf(binp, sizeof(binp), "%s/%s.bin", tdir, keyname);
                        struct stat bst;
                        if (stat(binp, &bst) == 0) has_bin = 1;
                    }
                    if (si == 1 && !strncmp(fe->d_name, "sdimg_", 6) && !has_bin)
                        continue;

                    // Detect PS4 vs PS5 by first byte (garlic heuristic)
                    int is_ps4 = 0;
                    int ffd = open(fpath, O_RDONLY);
                    if (ffd >= 0) { uint8_t bb = 0; if (read(ffd, &bb, 1) == 1 && bb == 0x01) is_ps4 = 1; close(ffd); }

                    off += snprintf(response + off, 131072 - off,
                        "%s|%s|%s|%s|%llu|%d|%d\n",
                        fpath, te->d_name, fe->d_name, ue->d_name,
                        (unsigned long long)fst.st_size, is_ps4, has_bin);
                    count++;
                }
                closedir(td);
            }
            closedir(sdir);
        }
    }
    closedir(home);
    if (count == 0) { strcpy(response, "NO_SAVES\n"); off = strlen(response); }
    send_response(session->sock, RESP_DATA, response, off);
    free(response);
}

// SAVE_MOUNT — data = full save image path. Mounts it decrypted at SAVE_MNT.
void handle_save_mount(client_session_t *session, const char *path) {
    if (!path || !*path) { send_error(session->sock, "No save path provided"); return; }
    // Sanity: only allow mounting save-image files, not arbitrary paths.
    if (strncmp(path, "/user/home/", 11) && strncmp(path, "/data/", 6) &&
        strncmp(path, "/mnt/usb", 8)) {
        send_error(session->sock, "Refusing to mount a non-save path");
        return;
    }
    send_progress_message("save: mounting...");
    pthread_mutex_lock(&g_save_mtx);
    int r = save_mount_internal(path);
    pthread_mutex_unlock(&g_save_mtx);
    if (r == 0) {
        char msg[PATH_MAX + 64];
        snprintf(msg, sizeof(msg), "MOUNTED|%s|%s|%d", g_save_src, SAVE_MNT, g_save_is_ps4);
        send_response(session->sock, RESP_DATA, msg, strlen(msg));
        send_notification("Save mounted (decrypted) at /data/save_mnt");
    } else {
        send_error(session->sock, g_save_err[0] ? g_save_err : "Mount failed");
    }
}

// SAVE_UNMOUNT — unmount; optional data "discard" drops the staged image
// instead of writing it back (read-only sessions — the original sealed
// image is left byte-identical).
void handle_save_unmount(client_session_t *session, const char *data) {
    int discard = data && !strncmp(data, "discard", 7);
    send_progress_message(discard ? "save: unmounting (discarding staged copy)..."
                                  : "save: unmounting & writing back...");
    pthread_mutex_lock(&g_save_mtx);
    int r = save_umount_internal(discard);
    pthread_mutex_unlock(&g_save_mtx);
    if (r == 0) {
        if (g_save_err[0])
            send_response(session->sock, RESP_DATA, g_save_err, strlen(g_save_err));
        else
            send_response(session->sock, RESP_DATA, "UNMOUNTED", 9);
    } else {
        send_error(session->sock, g_save_err[0] ? g_save_err : "Unmount failed");
    }
}

// SAVE_MOUNT_STATUS — what (if anything) is mounted at SAVE_MNT.
void handle_save_mount_status(client_session_t *session) {
    char msg[PATH_MAX + 32];
    pthread_mutex_lock(&g_save_mtx);
    if (g_save_mounted)
        snprintf(msg, sizeof(msg), "MOUNTED|%s|%s|%d", g_save_src, g_save_local, g_save_is_ps4);
    else
        snprintf(msg, sizeof(msg), "IDLE");
    pthread_mutex_unlock(&g_save_mtx);
    send_response(session->sock, RESP_DATA, msg, strlen(msg));
}

// PROC_LIST — enumerate processes via KERN_PROC_PROC; "pid|comm\n" lines.
void handle_proc_list(client_session_t *session) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) {
        send_error(session->sock, "sysctl failed");
        return;
    }
    size += size / 8;
    char *buf = malloc(size);
    if (!buf) { send_error(session->sock, "no memory"); return; }
    char *out = malloc(size / 4 + 4096);
    if (!out) { free(buf); send_error(session->sock, "no memory"); return; }
    int off = 0;
    if (sysctl(mib, 4, buf, &size, NULL, 0) == 0) {
        for (char *p = buf; p + sizeof(int) <= buf + size; ) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            p += ki->ki_structsize;
            off += snprintf(out + off, size / 4 + 4096 - off,
                            "%d|%s\n", ki->ki_pid, ki->ki_comm);
        }
    }
    send_response(session->sock, RESP_DATA, out, off);
    free(out);
    free(buf);
}

// REPAIR_REGISTRATION — "repair:<title_id|all>"
// Suite-mounted games can end up mounted-but-invisible: registration runs
// only on the FIRST mount, so titles mounted by an older build (or before a
// registration change) never get their home-screen registry entry refreshed.
// Recipe proven by Payload Manager's app_installer (GPL-3.0): ensure
// /user/app/<TID>/sce_sys/{param.json,icon0.png} exist, then re-run
// register_title() — the AppInstallTitleDir path handles duplicates
// internally. Only suite-mounted titles (mount.lnk) are touched by "all";
// real PSN/disc installs are never affected. Restart the UI afterwards if
// tiles still don't render.
static int repair_one_title(const char *tid, char *diag, size_t dsz) {
    diag[0] = 0;
    // Guardrails — repair must NEVER create a registration for an arbitrary
    // string (the repair:* fake-tiles bug): the id must look like a real
    // title id AND the title must already be suite-mounted (mount.lnk).
    int tid_ok = tid && strlen(tid) <= 12;
    for (const char *p = tid; tid_ok && *p; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')))
            tid_ok = 0;
    if (!tid_ok) {
        snprintf(diag, dsz, "rejected: invalid title id");
        return -1;
    }
    char src[PATH_MAX] = {0};
    char lnk_path[PATH_MAX];
    snprintf(lnk_path, sizeof(lnk_path), "/user/app/%s/mount.lnk", tid);
    FILE *lnk = fopen(lnk_path, "r");
    if (!lnk) {
        snprintf(diag, dsz, "skipped: not suite-mounted (no mount.lnk)");
        return -1;
    }
    if (fgets(src, sizeof(src), lnk))
        src[strcspn(src, "\r\n")] = '\0';
    fclose(lnk);
    // ensure the two files the home-screen renderer needs exist
    int copied = 0;
    static const char *files[] = { "param.json", "icon0.png", NULL };
    for (int i = 0; files[i]; i++) {
        char dst[PATH_MAX], s[PATH_MAX];
        snprintf(dst, sizeof(dst), "/user/app/%s/sce_sys/%s", tid, files[i]);
        struct stat st;
        if (stat(dst, &st) == 0 && st.st_size > 0) continue;
        if (!src[0]) continue;
        snprintf(s, sizeof(s), "%s/sce_sys/%s", src, files[i]);
        if (stat(s, &st) != 0 || st.st_size <= 0) continue;
        FILE *in = fopen(s, "rb"), *out = fopen(dst, "wb");
        if (!in || !out) { if (in) fclose(in); if (out) fclose(out); continue; }
        char buf[16384]; size_t n;
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
            fwrite(buf, 1, n, out);
        fclose(in); fclose(out);
        copied++;
    }
    // force re-registration (watchdog-wrapped; AppInstallTitleDir handles dups)
    int rc = register_title(tid, src[0] ? src : "/user/app/");
    snprintf(diag, dsz, "%s sce_sys+%d rc=%d", src[0] ? src : "-", copied, rc);
    return rc;
}

static void handle_repair_registration(client_session_t *session, const char *arg) {
    char resp[8192];
    int o = snprintf(resp, sizeof(resp), "repair:");
    int n_ok = 0, n_fail = 0;
    if (arg && strncmp(arg, "all", 3) == 0) {
        DIR *d = opendir("/user/app");
        if (!d) { send_error(session->sock, "cannot open /user/app"); return; }
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char lnk_path[PATH_MAX];
            snprintf(lnk_path, sizeof(lnk_path), "/user/app/%s/mount.lnk", e->d_name);
            FILE *f = fopen(lnk_path, "r");
            if (!f) continue;               // only suite-mounted titles
            fclose(f);
            char diag[PATH_MAX + 32];
            int rc = repair_one_title(e->d_name, diag, sizeof(diag));
            if (rc == 0) n_ok++; else n_fail++;
            if (o < (int)sizeof(resp) - PATH_MAX)
                o += snprintf(resp + o, sizeof(resp) - o,
                              "\n%s: %s", e->d_name, diag);
        }
        closedir(d);
    } else if (arg && arg[0]) {
        char diag[PATH_MAX + 32];
        int rc = repair_one_title(arg, diag, sizeof(diag));
        if (rc == 0) n_ok++; else n_fail++;
        o += snprintf(resp + o, sizeof(resp) - o, "\n%s: %s", arg, diag);
    } else {
        send_error(session->sock, "Usage: repair:<title_id|all>");
        return;
    }
    o += snprintf(resp + o, sizeof(resp) - o,
                  "\nok=%d fail=%d (no UI restart needed — AppInstallTitleDir "
                  "notifies the home screen itself; restart only helps if a "
                  "title fell back to direct app.db writes)",
                  n_ok, n_fail);
    send_response(session->sock, RESP_DATA, resp, o);
}

// RESTART_UI — kill ONLY SceShellUI (the WebKit UI renderer, pid 59 here).
// The compositor respawns it and the fresh instance re-reads app.db, so our
// direct-registered game icons appear live. Never touches SceShellCore —
// killing THAT crashes the whole session (proven). Screen flashes while the
// UI reloads (~10-20s); this process is unaffected.
void handle_restart_ui(client_session_t *session) {
    pid_t found = find_shellui();
    if (found < 0) {
        send_error(session->sock, "SceShellUI not found");
        return;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "OK:restarting SceShellUI (pid %d)", found);
    send_response(session->sock, RESP_OK, msg, strlen(msg));
    usleep(300 * 1000);           // let the response reach the wire first
    kill(found, SIGKILL);
}

// ============================================================================
// SELF_UPDATE — the payload replaces itself with a newer ELF.
//
// The takeover path already exists and is proven by every PC-side deploy:
// a freshly spawned instance retires the previous one (retire_old_instances)
// and then binds the port. So updating = feed the new ELF to the local payload
// loader (elfldr raw-socket protocol) exactly the way SendPayloadAsync does.
// The incoming instance closes this one — the client just reconnects.
//
// Arg: "<elf_path>" | "<elf_path>|<loader_port>" | "http://url[|<port>]"
// Reply: RESP_OK "UPDATE_LAUNCHED|<new_version>|<loader_port>"
// ============================================================================

// Read an ELF, sanity-check it is a loadable x86-64 binary, and pull the
// embedded "server_version=" string so we can report what we're swapping to.
static int self_update_verify(const char *path, char *ver, size_t ver_sz) {
    if (ver && ver_sz) ver[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 32 * 1024 || sz > 64 * 1024 * 1024) { fclose(f); return -2; }
    uint8_t *buf = malloc(sz);
    if (!buf) { fclose(f); return -3; }
    int rc = -4;
    if (fread(buf, 1, sz, f) == (size_t)sz) {
        // ELF64 header: magic, 64-bit class, ET_EXEC/ET_DYN, EM_X86_64
        if (sz > 20 && buf[0] == 0x7f && buf[1] == 'E' &&
            buf[2] == 'L' && buf[3] == 'F' &&
            buf[4] == 2 && buf[17] == 0 && buf[19] == 0 &&
            (buf[16] == 2 || buf[16] == 3) && buf[18] == 0x3e) {
            rc = 0;
            if (ver && ver_sz) {
                const char *tag = "server_version=";
                size_t tl = strlen(tag);
                for (long i = 0; i + (long)tl < sz; i++) {
                    if (memcmp(buf + i, tag, tl) == 0) {
                        size_t j = 0;
                        while (i + tl + j < (size_t)sz &&
                               buf[i + tl + j] >= '0' && buf[i + tl + j] <= 'z' &&
                               j + 1 < ver_sz) {
                            ver[j] = buf[i + tl + j];
                            j++;
                        }
                        ver[j] = 0;
                        break;
                    }
                }
            }
        } else rc = -5;
    }
    free(buf);
    fclose(f);
    return rc;
}

// Minimal HTTP/1.0 GET — plain http only (LAN servers, PC-hosted files).
// Follows a single http:// redirect. HTTPS needs libSceSsl — later phase.
static int http_get_to_file(const char *url, const char *dest, int depth) {
    if (depth > 1) return -1;
    const char *p = url + 7;   // past "http://"
    char host[256], path[1024] = "/";
    int port = 80;
    const char *slash = strchr(p, '/');
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    if (hl == 0 || hl >= sizeof(host)) return -2;
    memcpy(host, p, hl);
    host[hl] = 0;
    if (slash) snprintf(path, sizeof(path), "%s", slash);
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = 0;
        port = atoi(colon + 1);
        if (port <= 0 || port > 65535) port = 80;
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char portstr[8];
    snprintf(portstr, sizeof(portstr), "%d", port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return -3;

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { freeaddrinfo(res); return -4; }
    int cres = connect(s, res->ai_addr, (socklen_t)res->ai_addrlen);
    freeaddrinfo(res);
    if (cres != 0) { close(s); return -5; }

    char req[1600];
    int rl = snprintf(req, sizeof(req),
        "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    if (send(s, req, rl, 0) <= 0) { close(s); return -6; }

    // Read the whole response (payload ELFs are small), then split headers.
    size_t cap = 1u << 20, len = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) { close(s); return -7; }
    for (;;) {
        if (len == cap) {
            if (cap >= (64u << 20)) break;
            cap <<= 1;
            uint8_t *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
        ssize_t n = recv(s, buf + len, cap - len, 0);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(s);

    uint8_t *body = NULL;
    for (size_t i = 0; i + 3 < len; i++) {
        if (!memcmp(buf + i, "\r\n\r\n", 4)) { body = buf + i + 4; break; }
    }
    if (!body || len < 12 || memcmp(buf, "HTTP/1", 6)) { free(buf); return -8; }
    int status = atoi((char *)buf + 9);
    if (status >= 300 && status < 400) {
        char loc[1200] = {0};
        for (char *c = (char *)buf; c < (char *)body; c++) {
            if (!strncasecmp(c, "Location:", 9)) {
                c += 9;
                while (*c == ' ') c++;
                size_t j = 0;
                while (c[j] && c[j] != '\r' && j + 1 < sizeof(loc)) { loc[j] = c[j]; j++; }
                break;
            }
        }
        free(buf);
        if (loc[0] && !strncmp(loc, "http://", 7)) return http_get_to_file(loc, dest, depth + 1);
        return -9;
    }
    if (status != 200) { free(buf); return -10; }

    FILE *f = fopen(dest, "wb");
    if (!f) { free(buf); return -11; }
    size_t wrote = fwrite(body, 1, len - (size_t)(body - buf), f);
    fclose(f);
    free(buf);
    return wrote ? 0 : -12;
}

// Push the staged ELF to the local payload loader — same wire format as the
// PC client: connect, stream raw bytes, close.
static int push_file_to_loader(const char *path, int port) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { fclose(f); return -2; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        close(s); fclose(f); return -3;
    }
    int rc = 0;
    uint8_t *buf = malloc(65536);
    if (!buf) rc = -4;
    size_t n;
    while (rc == 0 && buf && (n = fread(buf, 1, 65536, f)) > 0) {
        size_t off = 0;
        while (off < n) {
            ssize_t w = send(s, buf + off, n - off, 0);
            if (w <= 0) { rc = -5; break; }
            off += (size_t)w;
        }
    }
    free(buf);
    fclose(f);
    close(s);
    return rc;
}

void handle_self_update(client_session_t *session, const char *arg) {
    if (!arg || !*arg) { send_error(session->sock, "No ELF path or URL provided"); return; }

    // "<src>|<loader_port>" — the port suffix is optional.
    char src[1400];
    int loader_port = UPDATE_LOADER_PORT;
    snprintf(src, sizeof(src), "%s", arg);
    char *bar = strrchr(src, '|');
    if (bar) {
        int p = atoi(bar + 1);
        if (p > 0 && p < 65536) loader_port = p;
        *bar = 0;
    }

    mkdir(SUITE_DIR, 0755);   // fine if it already exists

    char staged[PATH_MAX];
    if (!strncmp(src, "http://", 7)) {
        snprintf(staged, sizeof(staged), "%s", UPDATE_STAGE_PATH);
        int rc = http_get_to_file(src, staged, 0);
        if (rc != 0) {
            char m[128];
            snprintf(m, sizeof(m), "Download failed (rc=%d)", rc);
            send_error(session->sock, m);
            return;
        }
    } else {
        snprintf(staged, sizeof(staged), "%s", src);
    }

    char new_ver[32];
    int vrc = self_update_verify(staged, new_ver, sizeof(new_ver));
    if (vrc != 0) {
        char m[200];
        snprintf(m, sizeof(m), "Not a loadable ELF (rc=%d): %s", vrc, staged);
        send_error(session->sock, m);
        return;
    }

    // Handoff marker for the incoming instance: it forces a full stale sweep
    // (the old instance may hold a FALLBACK port, invisible to the bind-fail
    // path) and produces the "updated" notification. Timestamped — a marker
    // left by a failed update is ignored after 2 minutes.
    {
        FILE *mf = fopen(UPDATE_MARKER, "w");
        if (mf) {
            fprintf(mf, "ts=%lld\nprev=%s\nnext=%s\n",
                    (long long)time(NULL), SUITE_VERSION,
                    new_ver[0] ? new_ver : "unknown");
            fclose(mf);
        }
    }

    // Try the supplied loader port, then the common elfldr ports.
    int ports[3] = { loader_port, 9021, 9020 };
    int used = 0;
    for (int i = 0; i < 3; i++) {
        int dup = 0;
        for (int j = 0; j < i; j++) if (ports[j] == ports[i]) dup = 1;
        if (dup) continue;
        if (push_file_to_loader(staged, ports[i]) == 0) { used = ports[i]; break; }
    }
    if (!used) {
        unlink(UPDATE_MARKER);
        send_error(session->sock,
            "No local payload loader answered (tried supplied/9021/9020)");
        return;
    }

    char m[200];
    snprintf(m, sizeof(m), "UPDATE_LAUNCHED|%s|port=%d",
             new_ver[0] ? new_ver : "unknown", used);
    send_response(session->sock, RESP_OK, m, strlen(m));
    // The spawned instance sweeps stale "payload*" processes — including this
    // one — then takes the port. Nothing left to do; the connection dies here.
}

// ============================================================================
// MEMORY EDITOR — ptrace/PT_IO read-write-search on arbitrary processes.
// Elevated (uid 0 + ShellCore authid) so PT_ATTACH works on most targets.
// Attach → I/O → detach per call; search holds the attach for its whole scan.
// ============================================================================

static int mem_attach(pid_t pid) {
    if (ptrace(PT_ATTACH, pid, 0, 0) != 0) return -1;
    if (waitpid(pid, NULL, 0) < 0) { ptrace(PT_DETACH, pid, 0, 0); return -2; }
    return 0;
}

static int mem_io(pid_t pid, uint64_t addr, void *buf, size_t len, int op) {
    struct ptrace_io_desc iod;
    memset(&iod, 0, sizeof(iod));
    iod.piod_op   = op;
    iod.piod_offs = (void *)(uintptr_t)addr;
    iod.piod_addr = buf;
    iod.piod_len  = len;
    if (ptrace(PT_IO, pid, (caddr_t)&iod, 0) != 0) return -1;
    return (int)iod.piod_len;   // kernel reports bytes actually transferred
}

static void mem_detach(pid_t pid) { ptrace(PT_DETACH, pid, 0, 0); }

// "pid|field2|field3" — split helper returning pointers past each '|'.
static const char *mem_next_field(const char *p) {
    const char *b = strchr(p, '|');
    return b ? b + 1 : NULL;
}

// memmem substitute — prospero libc lacks it. First-byte skip + memcmp.
static uint8_t *mem_find(uint8_t *hay, size_t haylen, const uint8_t *pat, size_t plen) {
    if (plen == 0 || haylen < plen) return NULL;
    uint8_t *end = hay + haylen - plen + 1;
    for (uint8_t *p = hay; p < end; ) {
        p = memchr(p, pat[0], (size_t)(end - p));
        if (!p) return NULL;
        if (!memcmp(p + 1, pat + 1, plen - 1)) return p;
        p++;
    }
    return NULL;
}

static int hex_decode(const char *hex, uint8_t *out, size_t out_sz) {
    size_t n = 0;
    while (hex[0] && hex[1] && n < out_sz) {
        unsigned v;
        if (sscanf(hex, "%2x", &v) != 1) break;
        out[n++] = (uint8_t)v;
        hex += 2;
    }
    return (int)n;
}

void handle_mem_read(client_session_t *session, const char *arg) {
    const char *a2 = mem_next_field(arg), *a3 = a2 ? mem_next_field(a2) : NULL;
    if (!a2 || !a3) { send_error(session->sock, "Usage: pid|addr|len"); return; }
    pid_t pid = (pid_t)strtol(arg, NULL, 0);
    uint64_t addr = strtoull(a2, NULL, 0);
    long len = strtol(a3, NULL, 0);
    if (pid <= 0 || len <= 0 || len > 256 * 1024) {
        send_error(session->sock, "Bad pid/len (len ≤ 256KB)");
        return;
    }
    uint8_t *buf = malloc(len);
    if (!buf) { send_error(session->sock, "no memory"); return; }

    int got = kernel_proc_copyout(pid, (intptr_t)addr, buf, len) == 0
              ? (int)len : -3;
    if (got <= 0 && mem_attach(pid) == 0) {
        got = mem_io(pid, addr, buf, (size_t)len, PIOD_READ_D);
        mem_detach(pid);
    }
    if (got > 0) {
        send_response(session->sock, RESP_DATA, buf, (size_t)got);
    } else {
        send_error(session->sock, "Read failed (attach or unmapped address)");
    }
    free(buf);
}

void handle_mem_write(client_session_t *session, const char *arg) {
    const char *a2 = mem_next_field(arg), *a3 = a2 ? mem_next_field(a2) : NULL;
    if (!a2 || !a3) { send_error(session->sock, "Usage: pid|addr|hexdata"); return; }
    pid_t pid = (pid_t)strtol(arg, NULL, 0);
    uint64_t addr = strtoull(a2, NULL, 0);
    if (pid <= 0) { send_error(session->sock, "Bad pid"); return; }
    if (strlen(a3) > 128 * 1024) { send_error(session->sock, "Write data too large (≤64KB)"); return; }

    uint8_t *buf = malloc(strlen(a3) / 2 + 1);
    if (!buf) { send_error(session->sock, "no memory"); return; }
    int n = hex_decode(a3, buf, strlen(a3) / 2 + 1);
    if (n <= 0) { free(buf); send_error(session->sock, "Empty/invalid hex data"); return; }

    int rc = kernel_proc_copyin(pid, buf, (intptr_t)addr, n);
    if (rc == 0) rc = n;
    if (rc <= 0 && mem_attach(pid) == 0) {
        rc = mem_io(pid, addr, buf, (size_t)n, PIOD_WRITE_D);
        mem_detach(pid);
    }
    free(buf);
    if (rc > 0) {
        char m[64];
        snprintf(m, sizeof(m), "OK:wrote %d bytes @ 0x%llx", rc, (unsigned long long)addr);
        send_response(session->sock, RESP_OK, m, strlen(m));
    } else {
        send_error(session->sock, "Write failed (attach or protected page)");
    }
}

void handle_mem_regions(client_session_t *session, const char *arg) {
    pid_t pid = (pid_t)strtol(arg, NULL, 0);
    if (pid <= 0) { send_error(session->sock, "Usage: pid"); return; }

    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid };
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) {
        send_error(session->sock, "vmmap failed (pid?)");
        return;
    }
    size += size / 4;
    char *buf = malloc(size);
    if (!buf) { send_error(session->sock, "no memory"); return; }
    if (sysctl(mib, 4, buf, &size, NULL, 0) != 0) {
        free(buf);
        send_error(session->sock, "vmmap read failed");
        return;
    }

    size_t cap = size + 4096;
    char *out = malloc(cap);
    if (!out) { free(buf); send_error(session->sock, "no memory"); return; }
    int off = 0;
    for (char *p = buf; p + sizeof(int) <= buf + size && off < (int)cap - 512; ) {
        struct kinfo_vmentry *kv = (struct kinfo_vmentry *)p;
        if (kv->kve_structsize <= 0) break;
        p += kv->kve_structsize;
        char prot[4] = "---";
        if (kv->kve_protection & PROT_READ)  prot[0] = 'r';
        if (kv->kve_protection & PROT_WRITE) prot[1] = 'w';
        if (kv->kve_protection & PROT_EXEC)  prot[2] = 'x';
        off += snprintf(out + off, cap - off, "%llx-%llx|%s|%lld|%s\n",
            (unsigned long long)kv->kve_start, (unsigned long long)kv->kve_end,
            prot, (long long)(kv->kve_end - kv->kve_start), kv->kve_path);
    }
    send_response(session->sock, RESP_DATA, out, (size_t)off);
    free(out);
    free(buf);
}

void handle_mem_search(client_session_t *session, const char *arg) {
    const char *a2 = mem_next_field(arg),
              *a3 = a2 ? mem_next_field(a2) : NULL,
              *a4 = a3 ? mem_next_field(a3) : NULL;
    if (!a2 || !a3 || !a4) { send_error(session->sock, "Usage: pid|start|end|hexpattern"); return; }
    pid_t pid = (pid_t)strtol(arg, NULL, 0);
    uint64_t start = strtoull(a2, NULL, 0), end = strtoull(a3, NULL, 0);
    if (pid <= 0 || end <= start || end - start > (512ull << 20)) {
        send_error(session->sock, "Bad range (≤512MB)");
        return;
    }
    uint8_t pat[64];
    int plen = hex_decode(a4, pat, sizeof(pat));
    if (plen <= 0) { send_error(session->sock, "Empty/invalid hex pattern"); return; }

    // Try kernel copyout first — works on system procs (SceShellCore) and
    // execute-only pages where ptrace attach fails.
    uint8_t buf0[16];
    int use_kcopy = (kernel_proc_copyout(pid, (intptr_t)start, buf0,
                     16) == 0);
    int attached = 0;
    if (!use_kcopy) {
        if (mem_attach(pid) != 0) { send_error(session->sock, "Attach failed"); return; }
        attached = 1;
    }

    const size_t CHUNK = 256 * 1024;
    uint8_t *buf = malloc(CHUNK + 63);
    size_t out_cap = 96 * 1024;
    char *out = malloc(out_cap);
    int off = 0, found = 0, truncated = 0;
    time_t deadline = time(NULL) + 30;
    size_t tail = 0;   // bytes carried over from the previous chunk

    for (uint64_t pos = start; pos < end && buf && out && off < (int)out_cap - 64; ) {
        size_t want = (size_t)((end - pos) > CHUNK ? CHUNK : (end - pos));
        int got;
        if (use_kcopy)
            got = (kernel_proc_copyout(pid, (intptr_t)pos, buf + tail,
                   want) == 0) ? (int)want : 0;
        else
            got = mem_io(pid, pos, buf + tail, want, PIOD_READ_D);
        if (got > 0) {
            size_t span = tail + (size_t)got;
            uint8_t *scan = buf, *hit;
            while ((hit = mem_find(scan, span - (size_t)(scan - buf), pat, plen)) != NULL) {
                off += snprintf(out + off, out_cap - off, "0x%llx\n",
                    (unsigned long long)(pos - tail + (hit - buf)));
                found++;
                if (found >= 1024) { truncated = 1; break; }
                scan = hit + 1;
            }
            // carry tail so a pattern spanning the boundary is still caught
            tail = (span >= (size_t)plen - 1) ? (size_t)plen - 1 : span;
            memcpy(buf, buf + span - tail, tail);
        } else {
            tail = 0;   // read failed (unmapped gap) — no cross-gap carry
        }
        pos += want;
        if (truncated || time(NULL) > deadline) { if (!truncated) truncated = 2; break; }
    }
    if (attached) mem_detach(pid);
    if (truncated == 1) off += snprintf(out + off, out_cap - off, "TRUNCATED\n");
    else if (truncated == 2) off += snprintf(out + off, out_cap - off, "TIMEOUT\n");
    if (found == 0 && off == 0)
        off += snprintf(out + off, out_cap - off, "NO_MATCHES\n");
    if (out) send_response(session->sock, RESP_DATA, out, (size_t)off);
    free(out);
    free(buf);
}

// ============================================================================
// APP MANAGER v2 — real per-app info + suspend/resume/kill/coredump.
// Sony APIs resolved at RUNTIME by NID on already-loaded modules: a missing
// export degrades the feature instead of breaking ELF launch. LncUtil calls
// are daemon IPC → they go through wdg_fn_call (kernel-IPC wedge protection)
// behind the etahen_present() gate, same as install/launch.
// ============================================================================

typedef struct {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char     title_id[10];
    char     unknown2[0x3c];
} app_info_t;

static int (*g_sceKernelGetAppInfo)(pid_t, app_info_t*) = NULL;
static int (*g_sceLncUtilSuspendApp)(int, uint32_t, void*) = NULL;
static int (*g_sceLncUtilResumeApp)(int, uint32_t, void*) = NULL;
static int (*g_sceLncUtilIsAppSuspended)(int) = NULL;
static int (*g_sceLncUtilKillApp)(int) = NULL;
static int (*g_sceLncUtilForceKillApp)(int) = NULL;
static int (*g_sceLncUtilKickCoredumpOnlyProcMem)(int) = NULL;
static int (*g_sceSystemServiceRequestReboot)(int) = NULL;
static int (*g_sceSystemStateMgrTurnOff)(int) = NULL;
static int (*g_sceShellCoreUtilRequestShutdown)(int) = NULL;
static int (*g_sceSystemServiceRequestPowerOff)(int) = NULL;
static int g_appmgr_resolved = 0;
static pthread_mutex_t g_appmgr_lock = PTHREAD_MUTEX_INITIALIZER;

static void resolve_appmgr_functions(void) {
    if (g_appmgr_resolved) return;
    pthread_mutex_lock(&g_appmgr_lock);
    if (g_appmgr_resolved) { pthread_mutex_unlock(&g_appmgr_lock); return; }

    char nid[12];
    // pid → app mapping lives in libkernel_sys (the _web variant stubs it)
    uint32_t kh = find_kernel_module_handle();
    {
        uint32_t hs = 0;
        if (krpc_dynlib_handle(getpid(), "libkernel_sys.sprx", &hs) == 0 && hs)
            kh = hs;
    }
    if (kh) {
        nid_encode("sceKernelGetAppInfo", nid);
        void *p = krpc_resolve_sym(getpid(), kh, nid);
        if (p) g_sceKernelGetAppInfo = (int (*)(pid_t, app_info_t*))p;
    }

    // libSceSystemService is already NEEDED by this ELF (LaunchApp import)
    // → the module is loaded; resolve only, never load.
    uint32_t sh = 0;
    static const char *svc_names[] = {
        "libSceSystemService.sprx", "libSceSystemService",
        "libSceSystemServiceCore.sprx", NULL
    };
    for (int i = 0; svc_names[i] && !sh; i++)
        if (krpc_dynlib_handle(getpid(), svc_names[i], &sh) != 0) sh = 0;
    if (sh) {
#define SVC_RES(field, name, type)                                          \
        do {                                                                \
            nid_encode(name, nid);                                          \
            void *p_ = krpc_resolve_sym(getpid(), sh, nid);                 \
            if (p_) field = (type)p_;                                       \
        } while (0)
        SVC_RES(g_sceLncUtilSuspendApp, "sceLncUtilSuspendApp", int (*)(int, uint32_t, void*));
        SVC_RES(g_sceLncUtilResumeApp, "sceLncUtilResumeApp", int (*)(int, uint32_t, void*));
        SVC_RES(g_sceLncUtilIsAppSuspended, "sceLncUtilIsAppSuspended", int (*)(int));
        SVC_RES(g_sceLncUtilKillApp, "sceLncUtilKillApp", int (*)(int));
        SVC_RES(g_sceLncUtilForceKillApp, "sceLncUtilForceKillApp", int (*)(int));
        SVC_RES(g_sceLncUtilKickCoredumpOnlyProcMem, "sceLncUtilKickCoredumpOnlyProcMem", int (*)(int));
        SVC_RES(g_sceSystemServiceRequestReboot, "sceSystemServiceRequestReboot", int (*)(int));
        SVC_RES(g_sceSystemStateMgrTurnOff, "sceSystemStateMgrTurnOff", int (*)(int));
        SVC_RES(g_sceShellCoreUtilRequestShutdown, "sceShellCoreUtilRequestShutdown", int (*)(int));
        SVC_RES(g_sceSystemServiceRequestPowerOff, "sceSystemServiceRequestPowerOff", int (*)(int));
#undef SVC_RES
    }

    g_appmgr_resolved = 1;
    pthread_mutex_unlock(&g_appmgr_lock);
}

// Daemon-IPC call wrapper: 3 args max, watchdog-contained. Proven to answer
// under kstuff too (AppInstUtil/LncUtil IPC reached the daemons fine).
static int lnc_call3(void *fn, int a, uint32_t b, void *c) {
    if (!fn) return -1000;
    return wdg_fn_call(fn, (void*)(intptr_t)a, (void*)(uintptr_t)b, c, NULL, 15000);
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// Per-process CPU% computed from ki_runtime deltas between list calls —
// ki_pctcpu is not populated by the Orbis scheduler (always 0), but
// ki_runtime (µs of CPU consumed, all threads) works: cpu% = Δruntime/Δwall.
typedef struct { pid_t pid; uint64_t runtime_us; } applist_cpu_t;
static applist_cpu_t g_applist_cpu[512];
static int g_applist_cpu_n = 0;
static uint64_t g_applist_cpu_ms = 0;
static pthread_mutex_t g_applist_lock = PTHREAD_MUTEX_INITIALIZER;

// GetAppInfo results don't change while a process lives — cache keyed on
// pid+start-time (guards against pid reuse) so repeat refreshes stay fast.
typedef struct {
    pid_t    pid;
    long     start_sec;
    app_info_t info;
} appinfo_cache_t;
static appinfo_cache_t g_appinfo_cache[512];
static int g_appinfo_cache_n = 0;
static int g_appinfo_cache_head = 0;

static int appinfo_lookup(pid_t pid, long start_sec, app_info_t *out) {
    if (!g_sceKernelGetAppInfo) return -1;
    for (int i = 0; i < g_appinfo_cache_n; i++) {
        if (g_appinfo_cache[i].pid == pid &&
            g_appinfo_cache[i].start_sec == start_sec) {
            *out = g_appinfo_cache[i].info;
            return 0;
        }
    }
    app_info_t ai;
    memset(&ai, 0, sizeof(ai));
    int ok = (g_sceKernelGetAppInfo(pid, &ai) == 0);
    if (!ok) ai.app_id = 0xFFFFFFFFu;   // negative-cache marker — still cached
    int slot = (g_appinfo_cache_n < 512)
        ? g_appinfo_cache_n++
        : (g_appinfo_cache_head++ % 512);
    g_appinfo_cache[slot].pid = pid;
    g_appinfo_cache[slot].start_sec = start_sec;
    g_appinfo_cache[slot].info = ai;
    *out = ai;
    return ok ? 0 : -1;
}

// app_id of a currently running game (CUSA/PPSA title), 0 if none.
// title_filter NULL = any game; otherwise the matching title only.
static int find_running_game_app(const char *title_filter) {
    resolve_appmgr_functions();
    if (!g_sceKernelGetAppInfo) return 0;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || !len) return 0;
    len += len / 2 + 4096;
    uint8_t *buf = malloc(len);
    if (!buf) return 0;
    int found = 0;
    if (sysctl(mib, 4, buf, &len, NULL, 0) == 0) {
        for (uint8_t *p = buf; p < buf + len; ) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            p += ki->ki_structsize;
            // Only real games run as eboot.bin — system daemons (SceCdlgApp,
            // ShellUI...) carry numeric title_ids too and must never match.
            if (strcmp(ki->ki_comm, "eboot.bin") != 0) continue;
            app_info_t ai;
            if (appinfo_lookup(ki->ki_pid, ki->ki_start.tv_sec, &ai) != 0)
                continue;
            if (ai.app_id == 0xFFFFFFFFu || ai.app_id == 0) continue;
            ai.title_id[9] = '\0';
            if (title_filter) {
                // title_id may be "PPSA10737" or just the numeric tail "10737"
                const char *tail = strlen(title_filter) > 5
                    ? title_filter + strlen(title_filter) - 5 : title_filter;
                if (strcmp(ai.title_id, title_filter) != 0 &&
                    strcmp(ai.title_id, tail) != 0)
                    continue;
            }
            found = (int)ai.app_id;
            break;
        }
    }
    free(buf);
    return found;
}

void handle_app_list_v2(client_session_t *session) {
    resolve_appmgr_functions();

    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) {
        send_error(session->sock, "sysctl failed");
        return;
    }
    size += size / 8;
    char *buf = malloc(size);
    char *out = malloc(size / 2 + 8192);
    if (!buf || !out) { free(buf); free(out); send_error(session->sock, "no memory"); return; }

    int off = 0;
    off += snprintf(out + off, size / 2 + 8192 - off, "appinfo=%s\n",
        g_sceKernelGetAppInfo ? "ok" : "unavailable");
    if (sysctl(mib, 4, buf, &size, NULL, 0) == 0) {
        // snapshot pass 1: current runtime per pid
        uint64_t now = now_ms();
        applist_cpu_t *cur = malloc(sizeof(applist_cpu_t) * 512);
        int cur_n = 0;

        for (char *p = buf; p + sizeof(int) <= buf + size && off < (int)(size / 2 + 8192) - 256; ) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            p += ki->ki_structsize;

            app_info_t ai;
            if (appinfo_lookup(ki->ki_pid, ki->ki_start.tv_sec, &ai) != 0)
                continue;
            if (ai.app_id == 0xFFFFFFFFu ||
                (ai.app_id == 0 && ai.title_id[0] == '\0'))
                continue;   // kernel/system procs — not apps
            ai.title_id[9] = '\0';

            if (cur_n < 512) { cur[cur_n].pid = ki->ki_pid; cur[cur_n].runtime_us = ki->ki_runtime; cur_n++; }

            // cpu% = Δruntime / Δwall since previous sample (×100 for 2 decimals)
            unsigned cpu_x100 = 0;
            pthread_mutex_lock(&g_applist_lock);
            uint64_t dt_ms = (now > g_applist_cpu_ms) ? now - g_applist_cpu_ms : 0;
            if (dt_ms >= 500) {
                for (int i = 0; i < g_applist_cpu_n; i++) {
                    if (g_applist_cpu[i].pid == ki->ki_pid) {
                        uint64_t d_us = (ki->ki_runtime > g_applist_cpu[i].runtime_us)
                            ? ki->ki_runtime - g_applist_cpu[i].runtime_us : 0;
                        cpu_x100 = (unsigned)((d_us * 10000ull) / (dt_ms * 1000ull));
                        break;
                    }
                }
            }
            pthread_mutex_unlock(&g_applist_lock);

            // SSTOP flag is free (ki_stat); per-app IsAppSuspended daemon
            // calls were removed — they were the source of multi-second lag.
            int susp = (ki->ki_stat == 4) ? 1 : 0;
            // Sony's title id starts 4 bytes before our title_id field (inside
            // app_type), so title_id alone is just the digits. Join the two for
            // the listing; other callers match on the digits and stay as is.
            char full_tid[16];
            const char *pre = (const char *)&ai.app_type;
            int has_pre = 1;
            for (int k = 0; k < 4; k++)
                if (pre[k] < 'A' || pre[k] > 'Z') has_pre = 0;
            if (has_pre) snprintf(full_tid, sizeof(full_tid), "%.4s%.5s", pre, ai.title_id);
            else snprintf(full_tid, sizeof(full_tid), "%s", ai.title_id);
            off += snprintf(out + off, size / 2 + 8192 - off,
                "%d|%u|%s|%s|%u|%u|%d\n",
                ki->ki_pid, ai.app_id, full_tid, ki->ki_comm,
                ai.app_type, cpu_x100, susp);
        }

        pthread_mutex_lock(&g_applist_lock);
        memcpy(g_applist_cpu, cur, sizeof(applist_cpu_t) * cur_n);
        g_applist_cpu_n = cur_n;
        g_applist_cpu_ms = now;
        pthread_mutex_unlock(&g_applist_lock);
        free(cur);
    }
    send_response(session->sock, RESP_DATA, out, off);
    free(out);
    free(buf);
}

// "appid|pid" — LncUtil suspend/resume only works for ShellCore-managed app
// states, so the reliable path is process signals: SIGSTOP freezes every
// thread of the game (same mechanism the debugger uses), SIGCONT resumes.
void handle_app_suspend(client_session_t *session, const char *arg) {
    int appid = (int)strtol(arg ? arg : "", NULL, 0);
    const char *p2 = arg ? mem_next_field(arg) : NULL;
    pid_t pid = p2 ? (pid_t)strtol(p2, NULL, 0) : 0;
    resolve_appmgr_functions();
    int sig = pid > 0 ? kill(pid, SIGSTOP) : -1;
    int lnc = appid > 0 ? lnc_call3((void*)g_sceLncUtilSuspendApp, appid, 0, NULL) : -1000;
    char m[160];
    snprintf(m, sizeof(m), "suspend: sigstop=%s lnc=%d",
        sig == 0 ? "ok" : strerror(errno), lnc);
    if (sig == 0 || lnc == 0) send_response(session->sock, RESP_OK, m, strlen(m));
    else                      send_error(session->sock, m);
}

void handle_app_resume(client_session_t *session, const char *arg) {
    int appid = (int)strtol(arg ? arg : "", NULL, 0);
    const char *p2 = arg ? mem_next_field(arg) : NULL;
    pid_t pid = p2 ? (pid_t)strtol(p2, NULL, 0) : 0;
    resolve_appmgr_functions();
    int sig = pid > 0 ? kill(pid, SIGCONT) : -1;
    int lnc = appid > 0 ? lnc_call3((void*)g_sceLncUtilResumeApp, appid, 0, NULL) : -1000;
    char m[160];
    snprintf(m, sizeof(m), "resume: sigcont=%s lnc=%d",
        sig == 0 ? "ok" : strerror(errno), lnc);
    if (sig == 0 || lnc == 0) send_response(session->sock, RESP_OK, m, strlen(m));
    else                      send_error(session->sock, m);
}

void handle_app_coredump(client_session_t *session, const char *arg) {
    int appid = (int)strtol(arg ? arg : "", NULL, 0);
    if (appid <= 0) { send_error(session->sock, "Usage: appid|pid"); return; }
    resolve_appmgr_functions();
    int rc = lnc_call3((void*)g_sceLncUtilKickCoredumpOnlyProcMem, appid, 0, NULL);
    char m[192];
    if (rc == -1000)      snprintf(m, sizeof(m), "coredump unavailable on this module");
    else if (rc == -1001) snprintf(m, sizeof(m), "coredump unavailable on this jailbreak setup");
    else if (rc == 0)     snprintf(m, sizeof(m), "OK:coredump kicked appid=%d — writes process mem to the system dump dir", appid);
    else                  snprintf(m, sizeof(m), "coredump appid=%d rc=%d (SCE err)", appid, rc);
    if (rc == 0) send_response(session->sock, RESP_OK, m, strlen(m));
    else         send_error(session->sock, m);
}

void handle_app_kill(client_session_t *session, const char *arg) {
    int appid = (int)strtol(arg ? arg : "", NULL, 0);
    const char *p2 = arg ? mem_next_field(arg) : NULL;
    pid_t pid = p2 ? (pid_t)strtol(p2, NULL, 0) : 0;
    if (appid <= 0 && pid <= 0) { send_error(session->sock, "Usage: appid|pid"); return; }
    resolve_appmgr_functions();
    int rc = appid > 0 ? lnc_call3((void*)g_sceLncUtilForceKillApp, appid, 0, NULL) : -1000;
    if (rc != 0 && g_sceLncUtilKillApp && appid > 0)
        rc = lnc_call3((void*)g_sceLncUtilKillApp, appid, 0, NULL);
    // Ultimate fallback — a signal the process cannot refuse.
    if (rc != 0 && pid > 0)
        rc = (kill(pid, SIGKILL) == 0) ? 0 : -errno;
    char m[160];
    snprintf(m, sizeof(m), "kill appid=%d pid=%d rc=%d", appid, pid, rc);
    if (rc == 0) send_response(session->sock, RESP_OK, m, strlen(m));
    else         send_error(session->sock, m);
}

// ============================================================================
// NETWORK INFO — sceNetCtl (linked) for connection state / WiFi / NAT +
// getifaddrs if_data for per-interface byte counters (live bandwidth).
// ============================================================================
extern int sceNetCtlInit(void);
extern int sceNetCtlGetState(int *state);
extern int sceNetCtlGetInfo(int code, void *info);
// NOTE: sceNetCtlGetNatInfo is intentionally unused — it performs a real STUN
// lookup against Sony servers (unreachable without PSN) and hangs inside the
// library, blocking/crashing the process even from a detached worker thread.

#define NETCTL_INFO_DEVICE        1
#define NETCTL_INFO_ETHER_ADDR    2
#define NETCTL_INFO_MTU           3
#define NETCTL_INFO_LINK          4
#define NETCTL_INFO_BSSID         5
#define NETCTL_INFO_SSID          6
#define NETCTL_INFO_WIFI_SECURITY 7
#define NETCTL_INFO_RSSI          8
#define NETCTL_INFO_IP_CONFIG     9
#define NETCTL_INFO_IP_ADDRESS    12
#define NETCTL_INFO_NETMASK       13
#define NETCTL_INFO_DEFAULT_ROUTE 14
#define NETCTL_INFO_PRIMARY_DNS   15
#define NETCTL_INFO_SECONDARY_DNS 16

// Every sceNetCtl call goes through wdg_fn_call: the API talks to the netctl
// service over IPC and GetNatInfo performs a real STUN lookup — either can
// block for many seconds or crash. A timed-out function is marked "dead" and
// skipped instantly on later calls.
#define NETCTL_CALL_TIMEOUT_MS 3000
#define NETCTL_CACHE_MS        30000

static int g_netctl_inited = -1;   // -1 unknown, 0 unavailable, 1 ok

// SceNetCtlInfo is a union (~1KB): GetInfo writes the WHOLE union regardless
// of code, so the buffer must be union-sized or the call smashes the stack.
#define NETCTL_INFO_BUFSZ 2048

static int netctl_getinfo(int code, void *buf) {
    return wdg_fn_call((void*)sceNetCtlGetInfo, (void*)(intptr_t)code, buf,
                       NULL, NULL, NETCTL_CALL_TIMEOUT_MS);
}

static void netctl_str(char *out, int *off, int cap, int code, const char *key) {
    static char buf[NETCTL_INFO_BUFSZ];
    memset(buf, 0, sizeof(buf));
    if (netctl_getinfo(code, buf) != 0) return;
    buf[63] = 0;
    *off += snprintf(out + *off, cap - *off, "%s=%s\n", key, buf);
}
static void netctl_int(char *out, int *off, int cap, int code, const char *key) {
    static char buf[NETCTL_INFO_BUFSZ];
    memset(buf, 0, sizeof(buf));
    if (netctl_getinfo(code, buf) != 0) return;
    int v;
    memcpy(&v, buf, sizeof(v));
    *off += snprintf(out + *off, cap - *off, "%s=%d\n", key, v);
}
static void netctl_mac(char *out, int *off, int cap, int code, const char *key) {
    static char buf[NETCTL_INFO_BUFSZ];
    memset(buf, 0, sizeof(buf));
    if (netctl_getinfo(code, buf) != 0) return;
    *off += snprintf(out + *off, cap - *off, "%s=%02x:%02x:%02x:%02x:%02x:%02x\n",
        key, buf[0]&0xff, buf[1]&0xff, buf[2]&0xff, buf[3]&0xff, buf[4]&0xff, buf[5]&0xff);
}

// Cached blob of the netctl-derived fields — refreshed at most every 30s so
// per-tick polls stay cheap (getifaddrs counters are always fresh).
static char      g_netctl_blob[4096];
static int       g_netctl_blob_len = 0;
static long long g_netctl_blob_time = 0;

static void netctl_refresh_blob(void) {
    int off = 0;
    g_netctl_blob[0] = 0;

    if (g_netctl_inited < 0)
        g_netctl_inited =
            (wdg_fn_call((void*)sceNetCtlInit, NULL, NULL, NULL, NULL,
                         NETCTL_CALL_TIMEOUT_MS) == 0) ? 1 : 0;

    if (!g_netctl_inited) {
        off += snprintf(g_netctl_blob + off, sizeof(g_netctl_blob) - off,
                        "netctl=unavailable\n");
    } else {
        char *out = g_netctl_blob;
        int cap = sizeof(g_netctl_blob);
        int state = -1;
        if (wdg_fn_call((void*)sceNetCtlGetState, &state, NULL, NULL, NULL,
                        NETCTL_CALL_TIMEOUT_MS) == 0)
            off += snprintf(out + off, cap - off, "state=%d\n", state);  // 0=off,1=connecting,2=online
        netctl_int(out, &off, cap, NETCTL_INFO_DEVICE,   "device");
        netctl_mac(out, &off, cap, NETCTL_INFO_ETHER_ADDR, "mac");
        netctl_int(out, &off, cap, NETCTL_INFO_MTU,      "mtu");
        netctl_int(out, &off, cap, NETCTL_INFO_LINK,     "link");
        netctl_str(out, &off, cap, NETCTL_INFO_SSID,     "ssid");
        netctl_mac(out, &off, cap, NETCTL_INFO_BSSID,    "bssid");
        netctl_int(out, &off, cap, NETCTL_INFO_WIFI_SECURITY, "wifi_sec");
        netctl_int(out, &off, cap, NETCTL_INFO_RSSI,     "rssi");
        netctl_int(out, &off, cap, NETCTL_INFO_IP_CONFIG,"ip_config");
        // Orbis info-code numbering differs from PS4 docs: emit every IPv4-
        // shaped field for codes 12..20 (fN=a.b.c.d) and let the client
        // classify ip/netmask/gateway/dns. ip= stays at code 12.
        netctl_str(out, &off, cap, NETCTL_INFO_IP_ADDRESS,   "ip");
        for (int code = 13; code <= 20; code++) {
            static char buf[NETCTL_INFO_BUFSZ];
            memset(buf, 0, sizeof(buf));
            if (netctl_getinfo(code, buf) != 0) continue;
            buf[63] = 0;
            // keep only strict a.b.c.d values — skips junk/proxy fields
            int d1 = 0, d2 = 0, d3 = 0, d4 = 0; char tail = 0;
            if (sscanf(buf, "%d.%d.%d.%d%c", &d1, &d2, &d3, &d4, &tail) == 4 &&
                d1 <= 255 && d2 <= 255 && d3 <= 255 && d4 <= 255 &&
                d1 >= 0 && d2 >= 0 && d3 >= 0 && d4 >= 0)
                off += snprintf(out + off, cap - off, "f%d=%s\n", code, buf);
        }
        // public address and NAT type come from our own STUN, not sceNetCtl
    }

    g_netctl_blob_len = off;
    g_netctl_blob_time = now_ms();
}

// Interface byte counters: getifaddrs AF_LINK first (standard BSD), then the
// routing-socket sysctl NET_RT_IFLIST as a fallback — Orbis getifaddrs may
// return no AF_LINK entries, but the kernel still answers the sysctl.
static void net_if_counters(char *out, int *off, int cap) {
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) == 0) {
        for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_LINK || !p->ifa_data)
                continue;
            struct if_data *ifd = (struct if_data *)p->ifa_data;
            if (*off < cap - 80)
                *off += snprintf(out + *off, cap - *off, "if=%s|rx=%llu|tx=%llu\n",
                    p->ifa_name,
                    (unsigned long long)ifd->ifi_ibytes,
                    (unsigned long long)ifd->ifi_obytes);
        }
        freeifaddrs(ifa);
        if (strstr(out, "if=")) return;
    }

    int mib[6] = { CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0 };
    size_t len = 0;
    if (sysctl(mib, 6, NULL, &len, NULL, 0) != 0 || len == 0 || len > (1 << 20))
        return;
    char *buf = malloc(len);
    if (!buf) return;
    if (sysctl(mib, 6, buf, &len, NULL, 0) == 0) {
        for (char *p = buf, *end = buf + len; p < end; ) {
            struct if_msghdr *ifm = (struct if_msghdr *)p;
            if (ifm->ifm_msglen == 0) break;
            if (ifm->ifm_type == RTM_IFINFO) {
                char name[16] = "?";
                struct sockaddr_dl *sdl =
                    (struct sockaddr_dl *)(p + sizeof(struct if_msghdr));
                if ((char *)sdl < end && sdl->sdl_family == AF_LINK &&
                    sdl->sdl_nlen < sizeof(name)) {
                    memcpy(name, sdl->sdl_data, sdl->sdl_nlen);
                    name[sdl->sdl_nlen] = 0;
                }
                if (*off < cap - 80)
                    *off += snprintf(out + *off, cap - *off,
                        "if=%s|rx=%llu|tx=%llu\n", name,
                        (unsigned long long)ifm->ifm_data.ifi_ibytes,
                        (unsigned long long)ifm->ifm_data.ifi_obytes);
            }
            p += ifm->ifm_msglen;
        }
    }
    free(buf);
}

static void sl_public_info(char *out, int *off, int cap);   // suite_link.c

void handle_net_info(client_session_t *session) {
    char *out = malloc(4096);
    if (!out) { send_error(session->sock, "no memory"); return; }
    int off = 0;

    if (g_netctl_blob_len == 0 || now_ms() - g_netctl_blob_time > NETCTL_CACHE_MS)
        netctl_refresh_blob();
    memcpy(out, g_netctl_blob, g_netctl_blob_len);
    off = g_netctl_blob_len;
    out[off] = 0;
    sl_public_info(out, &off, 4096);        // nat_ip= and nat_type=

    // Interface byte counters (live bandwidth source — client computes rate).
    // getifaddrs/sysctl can hang on Orbis — run them under the watchdog too.
    struct { char *out; int *off; int cap; } nc = { out, &off, 4096 };
    wdg_fn_call((void*)net_if_counters, nc.out, nc.off, (void*)(intptr_t)nc.cap,
                NULL, 5000);

    send_response(session->sock, RESP_DATA, out, off);
    free(out);
}

// ============================================================================
// LINK SPEED TEST — streams 16MB to the client; client measures receive rate.
// ============================================================================
#define SPEEDTEST_BYTES (16u * 1024 * 1024)
void handle_net_speedtest(client_session_t *session) {
    uint8_t *buf = malloc(SPEEDTEST_BYTES);
    if (!buf) { send_error(session->sock, "out of memory"); return; }
    memset(buf, 0x5A, SPEEDTEST_BYTES);
    send_response(session->sock, RESP_DATA, buf, SPEEDTEST_BYTES);
    free(buf);
}

// ============================================================================
// KERNEL LOG — read the kernel message buffer (dmesg equivalent) via
// sysctl kern.msgbuf. Arg = optional tail size in bytes (0 = whole buffer).
// ============================================================================
#define KLOG_MAX (512 * 1024)
void handle_klog_read(client_session_t *session, const char *arg) {
    long want = (arg && *arg) ? strtol(arg, NULL, 0) : 0;
    size_t sz = 0;
    if (sysctlbyname("kern.msgbuf", NULL, &sz, NULL, 0) != 0 || sz == 0) {
        send_error(session->sock, "kern.msgbuf unavailable on this kernel");
        return;
    }
    if (sz > KLOG_MAX) sz = KLOG_MAX;
    char *buf = malloc(sz + 1);
    if (!buf) { send_error(session->sock, "Out of memory"); return; }
    size_t got = sz;
    if (sysctlbyname("kern.msgbuf", buf, &got, NULL, 0) != 0 || got == 0) {
        free(buf);
        send_error(session->sock, "kern.msgbuf read failed (denied?)");
        return;
    }
    size_t off = 0;
    if (want > 0 && (size_t)want < got) off = got - (size_t)want;
    send_response(session->sock, RESP_DATA, buf + off, got - off);
    free(buf);
}


// ============================================================================
// POWER ACTION — reboot/shutdown via the reboot() syscall. We run as uid 0
// after elevation; it is a plain syscall (no daemon IPC) so it works under
// every loader. The actual reboot runs on a detached thread a few hundred ms
// later so the RESP_OK reaches the client before the console goes down.
// ============================================================================
static void *reboot_thread(void *arg) {
    int is_reboot = (int)(intptr_t)arg;
    usleep(400 * 1000);
    sync();
    resolve_appmgr_functions();
    // The raw reboot() syscall halts the OS but never signals the ICC, so
    // the console goes black yet stays powered — must pull the plug. The
    // daemon path performs the real power sequence (graceful app close +
    // SoC power-down). Called on this detached thread: if a call wedges,
    // the payload stays alive and the syscall fallback still fires below.
    if (is_reboot) {
        if (g_sceSystemServiceRequestReboot &&
            g_sceSystemServiceRequestReboot(0) == 0)
            return NULL;
    } else {
        if (g_sceSystemStateMgrTurnOff &&
            g_sceSystemStateMgrTurnOff(0) == 0)
            return NULL;
        if (g_sceShellCoreUtilRequestShutdown &&
            g_sceShellCoreUtilRequestShutdown(2) == 0)
            return NULL;
        if (g_sceSystemServiceRequestPowerOff &&
            g_sceSystemServiceRequestPowerOff(0) == 0)
            return NULL;
    }
    reboot(is_reboot ? RB_AUTOBOOT : (RB_HALT | RB_POWEROFF));
    return NULL;    // unreachable unless reboot() failed
}

void handle_power_action(client_session_t *session, const char *arg) {
    int is_reboot;
    if (arg && !strcmp(arg, "reboot")) {
        is_reboot = 1;
    } else if (arg && !strcmp(arg, "shutdown")) {
        is_reboot = 0;
    } else {
        send_error(session->sock, "usage: reboot|shutdown");
        return;
    }
    send_response(session->sock, RESP_OK, arg, strlen(arg));
    pthread_t t;
    if (pthread_create(&t, NULL, reboot_thread, (void *)(intptr_t)is_reboot) == 0)
        pthread_detach(t);
}

// ============================================================================
// USB LIST — mounted USB drives. Enumerated through getfsstat so it works
// without any Sony storage daemon IPC: /mnt/usb* paths, /dev/da* nodes, and
// removable filesystems (exfat/msdosfs) all count.
// ============================================================================
void handle_usb_list(client_session_t *session) {
    char *out = malloc(4096);
    if (!out) { send_error(session->sock, "Out of memory"); return; }
    int off = 0;
    struct statfs *mnt = NULL;
    int n = getfsstat(NULL, 0, MNT_NOWAIT);
    if (n > 0) {
        mnt = malloc((size_t)n * sizeof(*mnt));
        if (mnt && getfsstat(mnt, (long)(n * sizeof(*mnt)), MNT_NOWAIT) > 0) {
            for (int i = 0; i < n && off < 3900; i++) {
                struct statfs *m = &mnt[i];
                int usb = !strncmp(m->f_mntonname, "/mnt/usb", 8) ||
                          !strncmp(m->f_mntfromname, "/dev/da", 7) ||
                          !strncmp(m->f_mntfromname, "/dev/nvd", 8) ||
                          strstr(m->f_mntfromname, "usb") != NULL ||
                          !strcmp(m->f_fstypename, "msdosfs") ||
                          !strcmp(m->f_fstypename, "exfat");
                if (!usb) continue;
                off += snprintf(out + off, 4096 - off, "%s|%s|%s|%llu|%llu\n",
                    m->f_mntonname, m->f_fstypename, m->f_mntfromname,
                    (unsigned long long)m->f_blocks * m->f_bsize,
                    (unsigned long long)m->f_bavail * m->f_bsize);
            }
        }
        free(mnt);
    }
    if (off == 0) off = snprintf(out, 4096, "NONE\n");
    send_response(session->sock, RESP_DATA, out, off);
    free(out);
}

// ============================================================================
// PFS TEST — diagnostics: try to kernel-mount a .pkg (FIH) as a "pfs" image.
// The kernel's pfs driver unwraps the embedded EKC; on a retail console a
// retail-signed image should decrypt. If this mounts, a retail pkg can be
// extracted read-only and repacked — no installer changes needed.
// ============================================================================
#define PFS_TEST_MNT "/data/pkgmnt0"

// FreeBSD md(4): attach a file as vnode-backed block device via /dev/mdctl,
// then the pfs driver can consume it (it demands a block dev — ENOTBLK on files).
// PS5 ABI (from SceShellCore disasm): ioctl 0xC1C06D00, 0x1c0-byte struct,
// version=0, type=2 (MD_VNODE), sectorsize=0x200, options=0x04 (AUTOUNIT).
struct ps5_md_ioctl {
    unsigned  md_version;     // 0x00
    unsigned  md_unit;        // 0x04
    int       md_type;        // 0x08  (2 = vnode)
    char     *md_file;        // 0x10
    long long md_mediasize;   // 0x18
    unsigned  md_sectorsize;  // 0x20
    unsigned  md_options;     // 0x24
    uint64_t  md_base;        // 0x28
    int       md_fwheads;     // 0x30
    int       md_fwsectors;   // 0x34
    int       md_pad[97];     // 0x38..0x1bc
};
#define PS5_MDIOCATTACH 0xC1C06D00

void handle_pfs_test(client_session_t *session, const char *pkgpath) {
    char out[4096]; int off = 0;
    // "q:<path>" = quick mode: skip the (huge) image extraction and try to
    // mount the .pkg directly — first via the retail game-pkg APIs on the
    // pkg file itself, then by lvd-attaching the embedded image region at
    // its FIH offset (zero-copy) and feeding /dev/lvdN to the keyed mounts.
    int quick = 0;
    if (!strncmp(pkgpath, "q:", 2)) { quick = 1; pkgpath += 2; }
    // "d:<unit>" = detach vnode-backed /dev/mdN (FreeBSD MDIOCDETACH)
    if (!strncmp(pkgpath, "d:", 2)) {
        int unit = atoi(pkgpath + 2);
        int mdfd = open("/dev/mdctl", O_RDWR);
        if (mdfd < 0) { send_error(session->sock, "mdctl open failed"); return; }
        static struct ps5_md_ioctl md;
        memset(&md, 0, sizeof(md));
        md.md_unit = (unsigned)unit;
        md.md_mediasize = -1;
        char mdev[32]; snprintf(mdev, sizeof(mdev), "/dev/md%d", unit);
        int rc = -1, e = 0;
        static const unsigned ios[] = { 0x81C06D02u, 0xC1C06D02u, 0x41C06D02u,
                                        0x81C06D01u, 0xC1C06D01u, 0x81C06D03u,
                                        0xC1C06D03u };
        char mbuf[512]; int n = 0;
        for (int i = 0; i < 7 && rc; i++) {
            for (int w = 0; w < 3 && rc; w++) {
                memset(&md, 0, sizeof(md));
                md.md_unit = (unsigned)unit;
                md.md_mediasize = -1;
                if (w == 1) md.md_file = mdev;
                if (w == 2) md.md_file = mdev, md.md_mediasize = 0;
                errno = 0;
                rc = ioctl(mdfd, ios[i], &md);
                e = errno;
                n += snprintf(mbuf + n, sizeof(mbuf) - n,
                              "md%d io=%#x f=%d rc=%d e=%d\n", unit, ios[i], w, rc, e);
            }
        }
        close(mdfd);
        send_response(session->sock, RESP_DATA, mbuf, (size_t)n);
        return;
    }
    // "r:<path>:<off>:<len>" = raw range read → RESP_DATA (max 200KB)
    if (!strncmp(pkgpath, "r:", 2)) {
        const char *p = pkgpath + 2;
        const char *c1 = strrchr(p, ':');
        if (!c1) { send_error(session->sock, "r:path:off:len"); return; }
        long len = strtol(c1 + 1, NULL, 0);
        const char *c0 = c1;
        while (c0 > p && *--c0 != ':') ;
        if (c0 == p) { send_error(session->sock, "r:path:off:len"); return; }
        uint64_t roff = strtoull(c0 + 1, NULL, 0);
        char path[PATH_MAX];
        if ((size_t)(c0 - p) >= sizeof(path)) { send_error(session->sock, "path too long"); return; }
        memcpy(path, p, c0 - p); path[c0 - p] = 0;
        if (len <= 0 || len > 200 * 1024) { send_error(session->sock, "len 1..204800"); return; }
        uint8_t *buf = malloc(len);
        if (!buf) { send_error(session->sock, "no mem"); return; }
        int fd = open(path, O_RDONLY);
        ssize_t n = fd >= 0 ? pread(fd, buf, len, (off_t)roff) : -1;
        if (fd >= 0) close(fd);
        if (n > 0) send_response(session->sock, RESP_DATA, buf, (size_t)n);
        else send_error(session->sock, "read failed");
        free(buf);
        return;
    }
    struct stat st;
    if (stat(pkgpath, &st) != 0) {
        snprintf(out, sizeof(out), "no such pkg: %s (errno=%d)", pkgpath, errno);
        send_error(session->sock, out); return;
    }
    rmdir(PFS_TEST_MNT);
    if (mkdir(PFS_TEST_MNT, 0777) != 0 && errno != EEXIST) {
        snprintf(out, sizeof(out), "mkdir %s failed errno=%d", PFS_TEST_MNT, errno);
        send_error(session->sock, out); return;
    }

    // --- FIH header: image region = [q@0x10, q@0x20) ---
    uint64_t fih[0x10] = {0};
    {
        int fd = open(pkgpath, O_RDONLY);
        if (fd >= 0) { pread(fd, fih, sizeof(fih), 0); close(fd); }
    }
    uint64_t img_off = fih[2];   // 0x10 → image start
    uint64_t img_end = fih[3];   // 0x18 → image end (includes plaintext superblock)
    off += snprintf(out + off, sizeof(out)-off,
                    "FIH: img_off=%#llx img_end=%#llx signed=%d\n",
                    (unsigned long long)img_off, (unsigned long long)img_end,
                    fih[0] >> 40 == 0 ? 0 : (int)((fih[0] >> 40) & 0xff));
    for (int i = 0; i < 16 && off < 3900; i++)
        off += snprintf(out + off, sizeof(out)-off, "fih[%d]=%#llx ",
                        i, (unsigned long long)fih[i]);
    off += snprintf(out + off, sizeof(out)-off, "\n");
    // hexdump the first 0x40 bytes at img_off — find the real superblock
    {
        uint8_t hb[0x40] = {0};
        int hfd = open(pkgpath, O_RDONLY);
        if (hfd >= 0) { pread(hfd, hb, sizeof(hb), (off_t)img_off); close(hfd); }
        off += snprintf(out + off, sizeof(out)-off, "img[0..0x40]: ");
        for (int i = 0; i < 0x40 && off < 3900; i++)
            off += snprintf(out + off, sizeof(out)-off, "%02x", hb[i]);
        off += snprintf(out + off, sizeof(out)-off, "\n");
    }
    if (img_off == 0 || img_end <= img_off || img_end > (uint64_t)st.st_size) {
        off += snprintf(out + off, sizeof(out)-off, "bad FIH fields\n");
        rmdir(PFS_TEST_MNT); send_response(session->sock, RESP_DATA, out, off); return;
    }

    // --- extract image region to a standalone file ---
    const char *img = "/data/pkg_img.pfs";
    if (!quick) {
        unlink(img);
        int in = open(pkgpath, O_RDONLY), o = open(img, O_WRONLY|O_CREAT|O_TRUNC, 0644);
        char *buf = malloc(1 << 20);
        uint64_t left = img_end - img_off, pos = img_off;
        int ok = (in >= 0 && o >= 0 && buf);
        while (ok && left) {
            size_t want = left < (1 << 20) ? (size_t)left : (1 << 20);
            ssize_t n = pread(in, buf, want, (off_t)pos);
            if (n <= 0) { ok = 0; break; }
            if (write(o, buf, (size_t)n) != n) { ok = 0; break; }
            pos += (uint64_t)n; left -= (uint64_t)n;
        }
        if (in >= 0) close(in); if (o >= 0) close(o); free(buf);
        off += snprintf(out + off, sizeof(out)-off,
                        "extract image -> %s (%s)\n", img, ok ? "ok" : "FAILED");
        if (!ok) { rmdir(PFS_TEST_MNT); send_response(session->sock, RESP_DATA, out, off); return; }
    }

    // --- key blob: scan candidate superblock offsets for a non-zero EKC ---
    uint64_t sb_off = fih[4];   // 0x20 → superblock offset (may be 0)
    static uint8_t keybuf[SAVE_KEYBUF_LEN];
    memset(keybuf, 0, sizeof(keybuf));
    {
        static const uint64_t cands[] = { 0 }; // filled below
        uint64_t offs[8]; int no = 0;
        offs[no++] = sb_off ? sb_off + 0x800 : 0;
        offs[no++] = img_off + 0x800;
        offs[no++] = img_off + 0x1000;
        offs[no++] = img_off + 0x400;
        offs[no++] = img_off + 0x0;
        offs[no++] = 0x800;
        (void)cands;
        int picked = -1;
        for (int i = 0; i < no; i++) {
            uint8_t probe[0x20] = {0};
            int pfd = open(pkgpath, O_RDONLY);
            if (pfd < 0) break;
            (void)pread(pfd, probe, sizeof(probe), (off_t)offs[i]);
            close(pfd);
            int nz = 0;
            for (int j = 0; j < 0x20; j++) nz |= probe[j];
            off += snprintf(out + off, sizeof(out)-off,
                            "probe@%#llx: nz=%d first=%02x%02x%02x%02x\n",
                            (unsigned long long)offs[i], nz ? 1 : 0,
                            probe[0], probe[1], probe[2], probe[3]);
            if (nz && picked < 0) picked = i;
        }
        if (picked < 0) {
            off += snprintf(out + off, sizeof(out)-off, "no non-zero EKC candidate\n");
            rmdir(PFS_TEST_MNT); send_response(session->sock, RESP_DATA, out, off); return;
        }
        save_pread60(pkgpath, (off_t)offs[picked], keybuf);
        off += snprintf(out + off, sizeof(out)-off, "ekc @%#llx magic: %.8s\n",
                        (unsigned long long)offs[picked], keybuf);
    }
    errno = 0;
    int kr = save_decrypt_key(keybuf);
    off += snprintf(out + off, sizeof(out)-off,
                    "pfsmgr key decrypt -> rc=%d errno=%d\n", kr, errno);
    if (kr != 0) {
        unlink(img); rmdir(PFS_TEST_MNT); send_response(session->sock, RESP_DATA, out, off); return;
    }

    if (quick) {
        if (!resolve_savefs()) {
            off += snprintf(out + off, sizeof(out)-off, "savefs syms unresolved\n");
            rmdir(PFS_TEST_MNT); send_response(session->sock, RESP_DATA, out, off); return;
        }
        // dump the resolved entry points so we can disasm arg handling locally
        {
            int fd = open("/data/fs_syms.bin", O_WRONLY|O_CREAT|O_TRUNC, 0644);
            if (fd >= 0) {
                uint64_t hdr[4] = {
                    (uint64_t)(uintptr_t)g_sceFsMountGamePkg,
                    (uint64_t)(uintptr_t)g_sceFsMountDownloadData,
                    (uint64_t)(uintptr_t)g_sceFsInitMountGamePkgOpt,
                    (uint64_t)(uintptr_t)g_sceFsInitMountSaveDataOpt };
                write(fd, hdr, sizeof(hdr));
                void *ptrs[3] = { (void*)g_sceFsMountGamePkg,
                                  (void*)g_sceFsMountDownloadData,
                                  (void*)g_sceFsInitMountGamePkgOpt };
                for (int i = 0; i < 3; i++)
                    if (ptrs[i]) write(fd, ptrs[i], 2048);
                close(fd);
            }
            off += snprintf(out + off, sizeof(out)-off,
                "ptrs: gpkg=%p dd=%p gopt_init=%p sopt_init=%p -> /data/fs_syms.bin\n",
                g_sceFsMountGamePkg, g_sceFsMountDownloadData,
                g_sceFsInitMountGamePkgOpt, g_sceFsInitMountSaveDataOpt);
        }
        static uint8_t gopt[0x800];
        int rc = -1;
        const char *used = NULL;
        int unit = -1; char dev[64] = {0};

        // 1) retail game-pkg API straight on the .pkg file. The 4th param is
        //    a WORK directory (scratch space for the mount), not the key —
        //    passing the key blob gives EINVAL 0x80020016.
        const char *workdir = "/data/pkgwork0";
        mkdir(workdir, 0777);
        if (g_sceFsInitMountGamePkgOpt && g_sceFsMountGamePkg) {
            memset(gopt, 0, sizeof(gopt));
            g_sceFsInitMountGamePkgOpt((save_mount_opt_t*)gopt);
            rc = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                             (void*)pkgpath, (void*)PFS_TEST_MNT, (void*)workdir, 30000);
            off += snprintf(out + off, sizeof(out)-off,
                            "sceFsMountGamePkg(pkg,mnt,work) -> rc=%d\n", rc);
            if (rc >= 0) used = "gamepkg(pkg,work)";
            else {
                memset(gopt, 0, sizeof(gopt));
                g_sceFsInitMountGamePkgOpt((save_mount_opt_t*)gopt);
                g_save_mopt.budgetid = "system";
                ((save_mount_opt_t*)gopt)->budgetid = "system";
                rc = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                                 (void*)pkgpath, (void*)PFS_TEST_MNT, (void*)workdir, 30000);
                off += snprintf(out + off, sizeof(out)-off,
                                "sceFsMountGamePkg(pkg,mnt,work,budget) -> rc=%d\n", rc);
                if (rc >= 0) used = "gamepkg(pkg,work,budget)";
            }
            if (rc < 0) {
                // maybe the 4th arg really is the EKC-derived key
                memset(gopt, 0, sizeof(gopt));
                g_sceFsInitMountGamePkgOpt((save_mount_opt_t*)gopt);
                rc = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                                 (void*)pkgpath, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
                off += snprintf(out + off, sizeof(out)-off,
                                "sceFsMountGamePkg(pkg,key) -> rc=%d\n", rc);
                if (rc >= 0) used = "gamepkg(pkg,key)";
            }
        }
        // 2) download-data mount on the .pkg file
        if (rc < 0 && g_sceFsInitMountDownloadDataOpt && g_sceFsMountDownloadData) {
            memset(gopt, 0, sizeof(gopt));
            g_sceFsInitMountDownloadDataOpt((save_mount_opt_t*)gopt);
            rc = wdg_fn_call((void*)g_sceFsMountDownloadData, gopt,
                             (void*)pkgpath, (void*)PFS_TEST_MNT, (void*)workdir, 30000);
            off += snprintf(out + off, sizeof(out)-off,
                            "sceFsMountDownloadData(pkg,work) -> rc=%d\n", rc);
            if (rc >= 0) used = "downloaddata(pkg,work)";
            else {
                memset(gopt, 0, sizeof(gopt));
                g_sceFsInitMountDownloadDataOpt((save_mount_opt_t*)gopt);
                rc = wdg_fn_call((void*)g_sceFsMountDownloadData, gopt,
                                 (void*)pkgpath, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
                off += snprintf(out + off, sizeof(out)-off,
                                "sceFsMountDownloadData(pkg,key) -> rc=%d\n", rc);
                if (rc >= 0) used = "downloaddata(pkg,key)";
            }
        }
        // 3) attach + nmount "pfs".
        //    md(4) first: md_base is the file OFFSET in FreeBSD's vnode-md
        //    ABI, so /dev/mdN can expose the FIH-embedded image region
        //    directly (lvd layer.offset was rejected for every image type).
        if (rc < 0) {
            uint64_t img_len = img_end - img_off;
            int attached = 0;
            int mdu = -1;
            {
                int mdfd = open("/dev/mdctl", O_RDWR);
                if (mdfd >= 0) {
                    static struct ps5_md_ioctl md;
                    memset(&md, 0, sizeof(md));
                    md.md_type       = 2;                 // MD_VNODE
                    md.md_file       = (char *)pkgpath;
                    md.md_mediasize  = (long long)img_len;
                    md.md_sectorsize = 4096;
                    md.md_options    = 0x04 | 0x02;       // AUTOUNIT|READONLY
                    md.md_base       = img_off;
                    errno = 0;
                    int arc = wdg_fn_call((void*)ioctl, (void*)(long)mdfd,
                                          (void*)(long)PS5_MDIOCATTACH, &md, NULL, 15000);
                    int aerr = errno;
                    off += snprintf(out + off, sizeof(out)-off,
                                    "md attach base=%#llx len=%#llx -> rc=%d errno=%d unit=%u\n",
                                    (unsigned long long)img_off,
                                    (unsigned long long)img_len, arc, aerr, md.md_unit);
                    close(mdfd);
                    if (arc == 0) {
                        mdu = (int)md.md_unit;
                        snprintf(dev, sizeof(dev), "/dev/md%u", mdu);
                        attached = 1;
                    }
                } else {
                    off += snprintf(out + off, sizeof(out)-off, "mdctl open errno=%d\n", errno);
                }
            }
            static const struct { uint32_t sec, sec2, img; uint16_t raw; uint64_t off, devsz; } profs[] = {
                { 4096, 4096,    9,  0x0009, 1, 1 },           // AcO + img_off
                { 4096, 4096,    8,  0x0009, 1, 1 },           // AcI + img_off
                { 4096, 4096,    1,  0x0009, 1, 1 },           // GmI + img_off
                { 4096, 4096,    2,  0x0009, 1, 1 },           // GmO + img_off
                { 4096, 4096,    9,  0x0009, 0, 0 },           // AcO whole-file
                { 4096, 4096,    8,  0x0009, 0, 0 },           // AcI whole-file
            };
            for (int pi = 0; pi < 6 && !attached; pi++) {
                uint64_t loff  = profs[pi].off ? img_off : 0;
                uint64_t lsize = profs[pi].off ? img_len : (uint64_t)st.st_size;
                int lfd = open(SUITE_LVD_CTRL, O_RDWR);
                if (lfd < 0) {
                    off += snprintf(out + off, sizeof(out)-off, "lvdctl open errno=%d\n", errno);
                    break;
                }
                suite_lvd_layer_t layer;
                memset(&layer, 0, sizeof(layer));
                struct stat fst;
                layer.source_type =
                    (stat(pkgpath, &fst) == 0 &&
                     (S_ISCHR(fst.st_mode) || S_ISBLK(fst.st_mode))) ? 2 : 1;
                layer.flags  = 1;
                layer.path   = pkgpath;
                layer.offset = loff;
                layer.size   = lsize;
                uint16_t raw = profs[pi].raw;
                uint16_t fl  = 0x0004 | (uint16_t)(raw & 0x8000u);
                if (raw & 0x1) fl |= 0x08;
                if (raw & 0x2) fl |= 0x80;
                if (raw & 0x4) fl |= 0x02;
                if (raw & 0x8) fl |= 0x10;
                suite_lvd_attach_t req;
                memset(&req, 0, sizeof(req));
                req.io_version     = 0;
                req.device_id      = -1;
                req.sector_size    = profs[pi].sec;
                req.secondary_unit = profs[pi].sec2;
                req.flags          = fl;
                req.image_type     = profs[pi].img;
                req.layer_count    = 1;
                req.device_size    = lsize;
                req.layers_ptr     = &layer;
                errno = 0;
                int arc = wdg_fn_call((void *)ioctl, (void *)(long)lfd,
                                      (void *)(long)SUITE_LVD_ATTACH_V0, &req, NULL, 15000);
                int aerr = errno;
                close(lfd);
                off += snprintf(out + off, sizeof(out)-off,
                    "lvd[img=%u off=%#llx fl=%#x] arc=%d errno=%d unit=%d\n",
                    profs[pi].img, (unsigned long long)loff, fl,
                    arc, aerr, req.device_id);
                if (arc != 0 || req.device_id < 0) continue;
                unit = req.device_id;
                snprintf(dev, sizeof(dev), "/dev/lvd%d", unit);
                attached = 1;
            }
            if (attached) {
                // dump the EKC blob head — locate the encrypted key field
                off += snprintf(out + off, sizeof(out)-off, "ekc[0..0x80]: ");
                for (int i = 0; i < 0x80 && off < 3900; i++)
                    off += snprintf(out + off, sizeof(out)-off, "%02x", keybuf[i]);
                off += snprintf(out + off, sizeof(out)-off, "\n");
                // PFS nmount — ekpfs variants: decrypted key, zero, and the
                // raw encrypted 32B chunks inside the EKC blob.
                static const int ekoffs[] = { 0x60, -1, 0x20, 0x40, 0x00, 0x80 };
                char merr[256];
                for (int ei = 0; ei < 6 && rc < 0; ei++) {
                    char ekpfs_hex[65];
                    if (ekoffs[ei] < 0)
                        memset(ekpfs_hex, '0', 64), ekpfs_hex[64] = 0;
                    else
                        for (int i = 0; i < 32; i++)
                            snprintf(ekpfs_hex + i * 2, 3, "%02x", keybuf[ekoffs[ei] + i]);
                    memset(merr, 0, sizeof(merr));
                    struct iovec iov_pfs[] = {
                        IOVEC_ENTRY("from"),        IOVEC_ENTRY(dev),
                        IOVEC_ENTRY("fspath"),      IOVEC_ENTRY(PFS_TEST_MNT),
                        IOVEC_ENTRY("fstype"),      IOVEC_ENTRY("pfs"),
                        IOVEC_ENTRY("sigverify"),   IOVEC_ENTRY("0"),
                        IOVEC_ENTRY("mkeymode"),    IOVEC_ENTRY("AC"),
                        IOVEC_ENTRY("budgetid"),    IOVEC_ENTRY("game"),
                        IOVEC_ENTRY("playgo"),      IOVEC_ENTRY("0"),
                        IOVEC_ENTRY("disc"),        IOVEC_ENTRY("0"),
                        IOVEC_ENTRY("ekpfs"),       IOVEC_ENTRY(ekpfs_hex),
                        IOVEC_ENTRY("async"),       IOVEC_ENTRY(NULL),
                        IOVEC_ENTRY("noatime"),     IOVEC_ENTRY(NULL),
                        IOVEC_ENTRY("automounted"), IOVEC_ENTRY(NULL),
                        IOVEC_ENTRY("errmsg"),      { (void *)merr, sizeof(merr) },
                        IOVEC_ENTRY("force"),       IOVEC_ENTRY(NULL) };
                    rc = wdg_fn_call((void *)nmount, iov_pfs,
                                     (void *)(long)IOVEC_SIZE(iov_pfs),
                                     (void *)(long)MNT_RDONLY, NULL, 30000);
                    off += snprintf(out + off, sizeof(out)-off,
                                    "nmount pfs(ekpfs@%#x) -> rc=%d errno=%d errmsg=%s\n",
                                    ekoffs[ei], rc, errno, merr[0] ? merr : "-");
                }
                if (rc >= 0) used = "nmount-pfs(md)";
                if (rc < 0 && g_sceFsInitMountGamePkgOpt && g_sceFsMountGamePkg) {
                    memset(gopt, 0, sizeof(gopt));
                    g_sceFsInitMountGamePkgOpt((save_mount_opt_t*)gopt);
                    rc = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                                     (void*)dev, (void*)PFS_TEST_MNT, (void*)workdir, 30000);
                    off += snprintf(out + off, sizeof(out)-off,
                                    "sceFsMountGamePkg(lvd,work) -> rc=%d\n", rc);
                    if (rc >= 0) used = "gamepkg(lvd,work)";
                    else {
                        rc = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                                         (void*)dev, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
                        off += snprintf(out + off, sizeof(out)-off,
                                        "sceFsMountGamePkg(lvd,key) -> rc=%d\n", rc);
                        if (rc >= 0) used = "gamepkg(lvd,key)";
                    }
                }
                if (rc < 0 && g_sceFsMountSaveData && g_sceFsInitMountSaveDataOpt) {
                    memset(&g_save_mopt, 0, sizeof(g_save_mopt));
                    g_sceFsInitMountSaveDataOpt(&g_save_mopt);
                    g_save_mopt.budgetid = "system";
                    rc = wdg_fn_call((void*)g_sceFsMountSaveData, &g_save_mopt,
                                     (void*)dev, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
                    off += snprintf(out + off, sizeof(out)-off,
                                    "sceFsMountSaveData(lvd,key) -> rc=%d\n", rc);
                    if (rc >= 0) used = "savedata(lvd,key)";
                }
                if (rc < 0) {
                    if (mdu >= 0) {
                        int mdfd = open("/dev/mdctl", O_RDWR);
                        if (mdfd >= 0) {
                            int mu = mdu;
                            wdg_fn_call((void*)ioctl, (void*)(long)mdfd,
                                        (void*)(long)0xC1C06D01, &mu, NULL, 15000);
                            close(mdfd);
                        }
                    }
                    if (unit >= 0) { suite_lvd_detach_unit(unit); unit = -1; }
                }
            } else {
                off += snprintf(out + off, sizeof(out)-off,
                                "lvd attach off=%#llx len=%#llx FAILED\n",
                                (unsigned long long)img_off,
                                (unsigned long long)img_len);
            }
        }

        if (rc >= 0) {
            off += snprintf(out + off, sizeof(out)-off,
                            "MOUNTED at %s via %s (lvd unit %d)\n",
                            PFS_TEST_MNT, used, unit);
            DIR *d = opendir(PFS_TEST_MNT);
            if (d) {
                struct dirent *e; int cnt = 0;
                while ((e = readdir(d)) && cnt++ < 48 && off < 3800)
                    off += snprintf(out + off, sizeof(out) - off, "  %s%s\n",
                                    e->d_name, e->d_type == 4 ? "/" : "");
                closedir(d);
            } else off += snprintf(out + off, sizeof(out) - off, "opendir errno=%d\n", errno);
            // left mounted on purpose — caller decides what to do with it
        } else {
            rmdir(PFS_TEST_MNT);
        }
        send_response(session->sock, RESP_DATA, out, off);
        return;
    }

    // --- superblock diff vs a real save image ---
    {
        const char *saveimg = "/user/home/1b68ce95/savedata_prospero/PPSA10737/sdimg_LNEESaveSlot1";
        uint8_t sblk[0x100], pblk[0x100];
        int sfd = open(saveimg, O_RDONLY);
        int pfd = open(pkgpath, O_RDONLY);
        memset(sblk, 0, sizeof(sblk)); memset(pblk, 0, sizeof(pblk));
        if (sfd >= 0) { pread(sfd, sblk, sizeof(sblk), 0); close(sfd); }
        if (pfd >= 0) { pread(pfd, pblk, sizeof(pblk), (off_t)sb_off); close(pfd); }
        off += snprintf(out + off, sizeof(out)-off, "save_sblk: ");
        for (int i = 0; i < 64; i++) off += snprintf(out + off, sizeof(out)-off, "%02x", sblk[i]);
        off += snprintf(out + off, sizeof(out)-off, "\npkg_sblk:  ");
        for (int i = 0; i < 64; i++) off += snprintf(out + off, sizeof(out)-off, "%02x", pblk[i]);
        off += snprintf(out + off, sizeof(out)-off, "\ndiff<0x100:");
        for (int i = 0; i < 0x100 && off < 3800; i++)
            if (sblk[i] != pblk[i]) off += snprintf(out + off, sizeof(out)-off, " %02x", i);
        off += snprintf(out + off, sizeof(out)-off, "\nkey: ");
        for (int i = 0; i < 32; i++) off += snprintf(out + off, sizeof(out)-off, "%02x", keybuf[0x60 + i]);
        off += snprintf(out + off, sizeof(out)-off, "\n");
    }

    // --- mount the extracted pfs image with the decrypted key ---
    if (!resolve_savefs()) {
        off += snprintf(out + off, sizeof(out)-off, "savefs syms unresolved\n");
        unlink(img); rmdir(PFS_TEST_MNT); send_response(session->sock, RESP_DATA, out, off); return;
    }
    memset(&g_save_mopt, 0, sizeof(g_save_mopt));
    g_sceFsInitMountSaveDataOpt(&g_save_mopt);
    g_save_mopt.budgetid = "system";
    signal(SIGPIPE, SIG_IGN);
    int rc = wdg_fn_call((void*)g_sceFsMountSaveData, &g_save_mopt,
                         (void*)img, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
    off += snprintf(out + off, sizeof(out)-off, "sceFsMountSaveData -> rc=%d\n", rc);

    // Try the game-pkg mount API — that's the retail path. The opt struct is
    // bigger than the save one — use a fat zeroed buffer and let Init fill it.
    if (rc < 0) {
        static uint8_t gopt[0x800];
        off += snprintf(out + off, sizeof(out)-off, "GamePkg syms: init=%p mnt=%p\n",
                        g_sceFsInitMountGamePkgOpt, g_sceFsMountGamePkg);
        if (g_sceFsInitMountGamePkgOpt && g_sceFsMountGamePkg) {
            memset(gopt, 0, sizeof(gopt));
            g_sceFsInitMountGamePkgOpt((save_mount_opt_t*)gopt);
            int r2 = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                                 (void*)img, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
            off += snprintf(out + off, sizeof(out)-off, "sceFsMountGamePkg(img,key) -> rc=%d\n", r2);
            if (r2 >= 0) rc = r2;
            else {
                memset(gopt, 0, sizeof(gopt));
                g_sceFsInitMountGamePkgOpt((save_mount_opt_t*)gopt);
                r2 = wdg_fn_call((void*)g_sceFsMountGamePkg, gopt,
                                 (void*)pkgpath, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
                off += snprintf(out + off, sizeof(out)-off, "sceFsMountGamePkg(pkg,key) -> rc=%d\n", r2);
                if (r2 >= 0) rc = r2;
            }
        }
        // DownloadData mount — the download0.dat volume path
        if (rc < 0 && g_sceFsInitMountDownloadDataOpt && g_sceFsMountDownloadData) {
            memset(gopt, 0, sizeof(gopt));
            g_sceFsInitMountDownloadDataOpt((save_mount_opt_t*)gopt);
            int r2 = wdg_fn_call((void*)g_sceFsMountDownloadData, gopt,
                                 (void*)pkgpath, (void*)PFS_TEST_MNT, keybuf + 0x60, 30000);
            off += snprintf(out + off, sizeof(out)-off, "sceFsMountDownloadData(pkg,key) -> rc=%d\n", r2);
            if (r2 >= 0) rc = r2;
        }
    }

    const char *used = NULL;
    if (rc >= 0) used = "pfs(key)";
    else {
        // fallback: md-attach the image + raw pfs nmount (no key support but cheap)
        int mdfd = open("/dev/mdctl", O_RDWR);
        if (mdfd >= 0) {
            static struct ps5_md_ioctl md;
            memset(&md, 0, sizeof(md));
            md.md_type = 2; md.md_file = (char *)img;
            md.md_mediasize = (long long)(img_end - img_off);
            md.md_sectorsize = 0x200; md.md_options = 0x04;
            errno = 0;
            int arc = ioctl(mdfd, PS5_MDIOCATTACH, &md);
            off += snprintf(out + off, sizeof(out)-off,
                            "mdctl attach img -> rc=%d errno=%d unit=%u\n", arc, errno, md.md_unit);
            close(mdfd);
        }
    }

    if (used) {
        DIR *d = opendir(PFS_TEST_MNT);
        if (d) {
            struct dirent *e; int cnt = 0;
            while ((e = readdir(d)) && cnt++ < 32 && off < 3800)
                off += snprintf(out + off, sizeof(out) - off, "  %s%s\n",
                                e->d_name, e->d_type == 4 ? "/" : "");
            closedir(d);
        } else off += snprintf(out + off, sizeof(out) - off, "opendir errno=%d\n", errno);
        unmount_guarded(PFS_TEST_MNT, 0);
    }
    rmdir(PFS_TEST_MNT);
    send_response(session->sock, RESP_DATA, out, off);
}

// ============================================================================
// PAD INFO — DualSense status through libScePad. Resolved at runtime like the
// save-fs functions (the lib may not be mapped in a bare payload); the whole
// call sequence runs inside one watchdog worker because scePad* does daemon
// IPC that wedges under kstuff-light. The controller-information struct
// differs between SDK revisions, so we also return a raw hex dump for offset
// mapping (battery level/charge live somewhere in there).
// ============================================================================
static int (*g_scePadInit)(void) = NULL;
static int (*g_scePadOpen)(int, int, int, void *) = NULL;
static int (*g_scePadGetHandle)(int, int, int) = NULL;
static int (*g_scePadReadState)(int, void *) = NULL;
static int (*g_scePadGetControllerInformation)(int, void *) = NULL;
static int (*g_scePadClose)(int) = NULL;
static int g_pad_resolved = 0;

static int resolve_pad(void) {
    if (!g_pad_resolved) {
        // Statically linked — symbols always exist, zero runtime resolution.
        g_scePadInit                     = scePadInit;
        g_scePadOpen                     = scePadOpen;
        g_scePadGetHandle                = scePadGetHandle;
        g_scePadReadState                = scePadReadState;
        g_scePadGetControllerInformation = scePadGetControllerInformation;
        g_scePadClose                    = scePadClose;
        g_pad_resolved = 1;
    }
    return 1;
}

// ============================================================================
// SHELLCORE REMOTE PAD BRIDGE — libScePad refuses payload processes (no UI
// session: every scePadOpen returns 0x809B0081). SceShellCore owns the pad
// session, so we borrow its address space: PT_ATTACH, resolve libScePad inside
// the remote process through kernel RPC, hijack the stopped thread for a
// bounded remote call (pushed fake return address -> int3 gadget -> SIGTRAP),
// then restore its registers and copy results back with PT_IO. Same technique
// as the HID-Dumper payload. The pad handle lives inside ShellCore — it is
// acquired once, cached, never closed.
// ============================================================================
// Remote memory goes through the kernel RPC copy primitives — PT_IO and
// mdbg writes are both denied against system processes, but the kernel's
// own proc_copyin/copyout work under the debugger authid.
static int rpc_read(pid_t pid, intptr_t addr, void *buf, size_t len) {
    pthread_mutex_lock(&g_krpc_lock);
    int r = kernel_proc_copyout(pid, addr, buf, len);
    pthread_mutex_unlock(&g_krpc_lock);
    return r;
}
static int rpc_write(pid_t pid, intptr_t addr, const void *buf, size_t len) {
    pthread_mutex_lock(&g_krpc_lock);
    int r = kernel_proc_copyin(pid, buf, addr, len);
    pthread_mutex_unlock(&g_krpc_lock);
    return r;
}

static pid_t proc_find_name(const char *comm) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    // Second sysctl races new processes — pad the buffer and retry once.
    for (int attempt = 0; attempt < 2; attempt++) {
        size_t len = 0;
        if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || !len) {
            dbg_kv("pfn: sysctl size failed errno=", (unsigned long)errno);
            return -2;
        }
        len += len / 2 + 4096;
        uint8_t *buf = malloc(len);
        if (!buf) return -2;
        pid_t found = -1;
        if (sysctl(mib, 4, buf, &len, NULL, 0) == 0) {
            for (uint8_t *p = buf; p < buf + len; ) {
                struct kinfo_proc *ki = (struct kinfo_proc *)p;
                if (ki->ki_structsize <= 0) break;
                // Match process comm OR the Orbis tdname field (offset 447)
                // — SceShellCore identifies by tdname on some firmwares.
                const char *td = ki->ki_structsize > 447
                    ? (const char *)p + 447 : "";
                if (!strcmp(ki->ki_comm, comm) || !strcmp(td, comm)) {
                    found = ki->ki_pid;
                    break;
                }
                p += ki->ki_structsize;
            }
            free(buf);
            return found;
        }
        free(buf);
        if (errno != ENOMEM) {
            dbg_kv("pfn: sysctl fill failed errno=", (unsigned long)errno);
            return -2;
        }
    }
    dbg_log("pfn: ENOMEM after retry\n");
    return -2;
}

typedef struct {
    volatile int dead;  // a call timed out — stop issuing remote calls
    pid_t pid;
    struct reg bak;
    uint8_t bak_guard[512];  // kernel reg dump may exceed our struct reg
    intptr_t int3;      // remote int3 gadget address
    intptr_t scratch;   // remote scratch buffer (deep below the stopped frame)
    int timeout_ms;     // longest a remote call may take; 0 = 3000
} rpc_sess_t;

static char g_scp_dbg[200];

// Any 0xcc byte inside executable text works as an int3 gadget — compilers pad
// between functions with int3, so the first hit is usually a few hundred
// bytes past the seed.
static intptr_t rpc_find_int3(pid_t pid, intptr_t seed) {
    uint8_t buf[4096];
    for (intptr_t a = seed; a < seed + 0x40000; a += (intptr_t)sizeof(buf)) {
        if (rpc_read(pid, a, buf, sizeof(buf)) != 0) break;
        uint8_t *p = memchr(buf, 0xcc, sizeof(buf));
        if (p) return a + (p - buf);
    }
    return 0;
}

static int rpc_attach(rpc_sess_t *s, pid_t pid, intptr_t int3_seed) {
    memset(s, 0, sizeof(*s));
    s->pid = pid;
    if (ptrace(PT_ATTACH, pid, 0, 0) != 0) return -(0x100 + errno);
    if (waitpid(pid, NULL, 0) < 0) { mem_detach(pid); return -(0x200 + errno); }
    if (ptrace(PT_GETREGS, pid, (caddr_t)&s->bak, 0) != 0) {
        mem_detach(pid);
        return -(0x300 + errno);
    }
    s->scratch = s->bak.r_rsp - 0x8000;  // remote stack, below any live frame
    s->int3 = rpc_find_int3(pid, int3_seed);
    if (!s->int3) {
        uint8_t tbuf[64];
        int got = rpc_read(pid, int3_seed, tbuf, sizeof(tbuf));
        snprintf(g_scp_dbg + strlen(g_scp_dbg),
                 sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                 " rsp=%lx io=%d", (long)s->bak.r_rsp, got);
        mem_detach(pid);
        return -3;
    }
    return 0;
}

// Bounded remote call: write an int3 return address under the stopped thread's
// stack pointer, run the function, wait for the trap (<=3s), restore the
// thread exactly as we found it. Between calls the process stays attached and
// stopped, so rpc_call is cheap to repeat.
__attribute__((noinline))
static long rpc_call(rpc_sess_t *s, intptr_t fn,
                     long a1, long a2, long a3, long a4, long a5, long a6) {
    if (s->dead) {
        snprintf(g_scp_dbg + strlen(g_scp_dbg),
                 sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                 " PREDEAD fn=%lx d=%d", (long)fn, s->dead);
        return -0x7777;
    }
    s->dead = 1;  // re-purposed as stage marker until the call completes
    uint64_t retaddr = (uint64_t)s->int3;
    int wrc = rpc_write(s->pid, s->bak.r_rsp - 8, &retaddr, 8);
    if (wrc != 0) {
        snprintf(g_scp_dbg + strlen(g_scp_dbg),
                 sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                 " wrc=%d@%lx", wrc, (long)(s->bak.r_rsp - 8));
        return -0x1001;
    }
    struct reg j = s->bak;
    j.r_rip = fn;
    j.r_rsp = s->bak.r_rsp - 8;
    j.r_rdi = a1; j.r_rsi = a2; j.r_rdx = a3;
    j.r_rcx = a4; j.r_r8 = a5; j.r_r9 = a6;
    if (ptrace(PT_SETREGS, s->pid, (caddr_t)&j, 0) != 0) { s->dead = 2; return -0x1002; }
    if (ptrace(PT_CONTINUE, s->pid, (caddr_t)1, 0) != 0) { s->dead = 3; return -0x1003; }
    s->dead = 4;  // continued — waiting for the trap now

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        int st = 0;
        if (waitpid(s->pid, &st, WNOHANG) == s->pid && WIFSTOPPED(st)) {
            struct reg cur;
            memset(&cur, 0, sizeof(cur));
            ptrace(PT_GETREGS, s->pid, (caddr_t)&cur, 0);
            snprintf(g_scp_dbg + strlen(g_scp_dbg),
                     sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                     " ev=%d@%lx rax=%lx", WSTOPSIG(st), (long)cur.r_rip,
                     (long)cur.r_rax);
            if (WSTOPSIG(st) == SIGTRAP && cur.r_rip == s->int3 + 1) {
                long rax = (long)cur.r_rax;
                ptrace(PT_SETREGS, s->pid, (caddr_t)&s->bak, 0);
                s->dead = 0;
                return rax;
            }
            // Some other thread event — swallow it and keep waiting.
            ptrace(PT_CONTINUE, s->pid, (caddr_t)1, 0);
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if ((t1.tv_sec - t0.tv_sec) * 1000 +
            (t1.tv_nsec - t0.tv_nsec) / 1000000 >
            (s->timeout_ms > 0 ? s->timeout_ms : 3000)) {
            // The remote call blocked (lock contention inside ShellCore).
            // Force-stop, restore the hijacked thread, then RESUME the
            // process — a timed-out call must never leave the game SIGSTOP'd
            // (frozen). The waitpid is bounded so a missed stop can't hang
            // this payload either.
            kill(s->pid, SIGSTOP);
            int st2 = 0;
            for (int w = 0; w < 200 &&
                 waitpid(s->pid, &st2, WNOHANG) != s->pid; w++)
                usleep(1000);
            ptrace(PT_SETREGS, s->pid, (caddr_t)&s->bak, 0);
            ptrace(PT_CONTINUE, s->pid, (caddr_t)1, 0);
            return -0x1004;
        }
        usleep(1000);
    }
}

static void rpc_detach(rpc_sess_t *s) {
    // A call that timed out left the process running while still traced, and
    // a running process cannot be detached: stop it again first. Staying
    // attached would refuse every later attach until the process exits.
    if (s->dead == 4) {
        kill(s->pid, SIGSTOP);
        int st = 0, stopped = 0;
        for (int w = 0; w < 1000 && !stopped; w++) {
            stopped = waitpid(s->pid, &st, WNOHANG) == s->pid;
            if (!stopped) usleep(1000);
        }
        // never leave a stop pending that would freeze it later
        if (!stopped) kill(s->pid, SIGCONT);
    }
    ptrace(PT_SETREGS, s->pid, (caddr_t)&s->bak, 0);
    mem_detach(s->pid);
}

static intptr_t scp_sym(pid_t pid, const char *name) {
    uint32_t h = 0;
    if (krpc_dynlib_handle(pid, "libScePad.sprx", &h) != 0 || !h) return 0;
    return (intptr_t)krpc_dlsym_checked(pid, h, name);
}

static intptr_t scp_sym_mod(pid_t pid, const char *mod, const char *name) {
    uint32_t h = 0;
    if (krpc_dynlib_handle(pid, mod, &h) != 0 || !h) return 0;
    return (intptr_t)krpc_dlsym_checked(pid, h, name);
}

static pid_t g_scp_pid = -1;
static int   g_scp_handle = -1;
static rpc_sess_t g_scp_sess;              // static: survives stack corruption
static pthread_mutex_t g_scp_mtx = PTHREAD_MUTEX_INITIALIZER;

// One attach session against SceShellCore. op: 0 = read state+info,
// 1 = set lightbar (params = 4B rgba). Returns the remote call rc (or a negative bridge error).
static long scp_session(int op, const uint8_t *params, size_t plen,
                        uint8_t *state_out, uint8_t *info_out) {
    // SceShellCore for state; SceShellUI for lightbar (foreground ownership).
    pid_t pid = proc_find_name(op ? "SceShellUI" : "SceShellCore");
    if (pid < 0 && op) pid = proc_find_name("SceShellCore");
    if (pid < 0) return -10;
    intptr_t fn_open  = scp_sym(pid, "scePadOpen");
    intptr_t fn_geth  = scp_sym(pid, "scePadGetHandle");
    intptr_t fn_read  = scp_sym(pid, "scePadReadState");
    intptr_t fn_info  = scp_sym(pid, "scePadGetControllerInformation");
    intptr_t fn_light = scp_sym(pid, "scePadSetLightBar");
    intptr_t seed = fn_read ? fn_read : (fn_open ? fn_open : 0);
    snprintf(g_scp_dbg, sizeof(g_scp_dbg),
             "pid=%d open=%lx geth=%lx read=%lx info=%lx lb=%lx",
             (int)pid, (long)fn_open, (long)fn_geth, (long)fn_read,
             (long)fn_info, (long)fn_light);
    if (!seed) return -11;

    // PT_ATTACH on a system process needs the debugger authid in our ucred —
    // swap it in for the duration of the session, then restore.
    pid_t me = getpid();
    uint64_t old_authid = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);

    pthread_mutex_lock(&g_scp_mtx);
    rpc_sess_t *sp = &g_scp_sess;
    int arc = rpc_attach(sp, pid, seed);
    snprintf(g_scp_dbg + strlen(g_scp_dbg),
             sizeof(g_scp_dbg) - strlen(g_scp_dbg),
             " arc=%d dead0=%d int3=%lx scr=%lx",
             arc, sp->dead, (long)sp->int3, (long)sp->scratch);
    if (arc != 0) {
        pthread_mutex_unlock(&g_scp_mtx);
        kernel_set_ucred_authid(me, old_authid);
        return arc;
    }

    // Acquire the pad handle inside ShellCore once. Single open only — a
    // multi-open sweep is what historically crashed ShellCore in hidDumper.
    if (g_scp_pid != pid || g_scp_handle < 0) {
        g_scp_pid = pid;
        g_scp_handle = -1;
    }
    if (g_scp_handle < 0) {
        // Ask ShellCore's own UserService who is logged in — its session is
        // the real one (our process gets an empty list).
        int uids[8] = {0};
        intptr_t fn_login = scp_sym_mod(pid, "libSceUserService.sprx",
                                        "sceUserServiceGetLoginUserIdList");
        intptr_t fn_fg = scp_sym_mod(pid, "libSceUserService.sprx",
                                     "sceUserServiceGetForegroundUser");
        if (fn_login && !sp->dead) {
            rpc_call(sp, fn_login, sp->scratch, 0, 0, 0, 0, 0);
            rpc_read(pid, sp->scratch, uids, sizeof(uids));
        }
        if (fn_fg && !sp->dead) {
            rpc_call(sp, fn_fg, sp->scratch + 0x40, 0, 0, 0, 0, 0);
            rpc_read(pid, sp->scratch + 0x40, &uids[4], 4);
        }
        uids[5] = 0x10000000;
        snprintf(g_scp_dbg + strlen(g_scp_dbg),
                 sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                 " uids=%08x %08x %08x %08x %08x",
                 uids[0], uids[1], uids[2], uids[3], uids[4]);

        long h = -1, h2 = -100;
        for (int i = 0; i <= 5 && h <= 0 && !sp->dead; i++) {
            int u = uids[i];
            if (!u) continue;
            long g = fn_geth ? rpc_call(sp, fn_geth, u, 0, 0, 0, 0, 0) : -1;
            snprintf(g_scp_dbg + strlen(g_scp_dbg),
                     sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                     " g%x=%lx", u, g);
            if (g > 0 && g < 0x80000000) { h = g; break; }
            if (fn_open) {
                g = rpc_call(sp, fn_open, u, 0, 0, 0, 0, 0);
                snprintf(g_scp_dbg + strlen(g_scp_dbg),
                         sizeof(g_scp_dbg) - strlen(g_scp_dbg),
                         " o%x=%lx", u, g);
                if (g > 0 && g < 0x80000000) h = g;
            }
        }
        if (h > 0) { g_scp_handle = (int)h; g_scp_pid = pid; }
        (void)h2;
    }

    long rc = g_scp_handle;
    if (g_scp_handle >= 0 && !sp->dead) {
        if (op != 0 && params && plen) {
            if (rpc_write(pid, sp->scratch, params, plen) == 0) {
                if (fn_light) rc = rpc_call(sp, fn_light, g_scp_handle, sp->scratch, 0, 0, 0, 0);
            } else rc = -0x1005;
        }
        if (state_out && !sp->dead) {
            rc = rpc_call(sp, fn_read, g_scp_handle, sp->scratch, 0, 0, 0, 0);
            rpc_read(pid, sp->scratch, state_out, 256);
        }
        if (info_out && fn_info && !sp->dead) {
            rpc_call(sp, fn_info, g_scp_handle, sp->scratch, 0, 0, 0, 0);
            rpc_read(pid, sp->scratch, info_out, 256);
        }
        if (rc < 0 && (rc & 0xffff0000) == 0x80920000)
            g_scp_handle = -1;  // handle died — re-acquire next session
    }
    rpc_detach(sp);
    pthread_mutex_unlock(&g_scp_mtx);
    kernel_set_ucred_authid(me, old_authid);
    return rc;
}

typedef struct {
    int rc_init, rc_open, user, handle, rc_info, rc_state, borrowed;
    int remote;   // 1 when the handle lives inside SceShellCore
    int tries[24]; // per-attempt rc for each (uid,type) attempt
    uint8_t info[256];
    uint8_t state[256];
    int login_uids[4];
    int login_n;
    int ctrlp;
} pad_work_t;

// Tries scePadOpen across a (user, portType) matrix and records every
// attempt's rc so the log shows WHY open fails (bad uid vs bad type vs none).
// Candidates: the real logged-in user ids first, then the known fallbacks.
// Falls back to scePadGetHandle — a pad already opened by another process
// (ShellUI) can't be re-opened, but its handle is still usable. Borrowed
// handles must NOT be closed.
static int pad_open_any(int fg_user, const int *logins, int login_n,
                        int *handle, int tries[24], int *borrowed) {
    // PS5 user ids are 0x10000000-style handles, not small integers.
    int uids[16];
    int un = 0;
    for (int i = 0; i < login_n && un < 16; i++) uids[un++] = logins[i];
    int fallbacks[] = { fg_user, 0x10000000, 0x10000001, 0x10000002,
                        -1, 1, 2, 0 };
    for (unsigned i = 0; i < sizeof(fallbacks)/sizeof(fallbacks[0]) && un < 16; i++)
        uids[un++] = fallbacks[i];
    int n = 0;
    *handle = -1; *borrowed = 0;
    for (int t = 0; t < 2 && *handle < 0; t++)
        for (int i = 0; i < un && *handle < 0; i++) {
            int rc = g_scePadOpen(uids[i], t, 0, NULL);
            if (n < 24) tries[n++] = rc;
            if (rc >= 0) *handle = rc;
        }
    if (*handle < 0 && g_scePadGetHandle) {
        for (int t = 0; t < 2 && *handle < 0; t++)
            for (int i = 0; i < un && *handle < 0; i++) {
                int rc = g_scePadGetHandle(uids[i], t, 0);
                if (n < 24) tries[n++] = rc;
                if (rc >= 0) { *handle = rc; *borrowed = 1; }
            }
    }
    return *handle;
}

static int pad_work(pad_work_t *w) {
    // scePadInit is owned by ShellCore and fails in payloads — harmless, but
    // keep the rc so the log shows it.
    w->rc_init = g_scePadInit ? g_scePadInit() : 0;
    w->user = 0;
    sceUserServiceGetForegroundUser(&w->user);
    memset(w->login_uids, 0, sizeof(w->login_uids));
    w->login_n = sceUserServiceGetLoginUserIdList(w->login_uids);
    if (w->login_n < 0) w->login_n = 0;
    if (w->login_n > 4) w->login_n = 4;
    w->ctrlp = access("/dev/ctrlp", F_OK) == 0;
    pad_open_any(w->user, w->login_uids, w->login_n,
                 &w->handle, w->tries, &w->borrowed);
    w->rc_open = w->handle;
    if (w->handle < 0) {
        // The pad service won't hand a payload a handle — borrow SceShellCore's
        // pad session over ptrace instead (HID-Dumper technique).
        memset(w->info, 0, sizeof(w->info));
        memset(w->state, 0, sizeof(w->state));
        long rrc = scp_session(0, NULL, 0, w->state, w->info);
        if (g_scp_handle >= 0) {
            w->handle = g_scp_handle;
            w->borrowed = 1;
            w->remote = 1;
            w->rc_info = 0;
            w->rc_state = (int)rrc;
            w->rc_open = w->handle;
            return 0;
        }
        w->rc_open = (int)rrc;
        return 0;
    }
    memset(w->info, 0, sizeof(w->info));
    if (g_scePadGetControllerInformation)
        w->rc_info = g_scePadGetControllerInformation(w->handle, w->info);
    memset(w->state, 0, sizeof(w->state));
    if (g_scePadReadState)
        w->rc_state = g_scePadReadState(w->handle, w->state);
    if (!w->borrowed && g_scePadClose) g_scePadClose(w->handle);
    return 0;
}

// resolve_pad() does dlopen + kernel RPCs — both can park. It must NEVER run
// on the command thread: one hang there freezes every later command. Run the
// resolve inside the watchdog worker instead so a park only costs 8s.
static int pad_full_work(pad_work_t *w) {
    if (!resolve_pad()) { w->rc_open = -99; return 0; }
    return pad_work(w);
}

void handle_pad_info(client_session_t *session) {
    char *out = malloc(2048);
    if (!out) { send_error(session->sock, "Out of memory"); return; }
    int off = 0;
    {
        pad_work_t w;
        memset(&w, 0, sizeof(w));
        int wrc = wdg_fn_call((void *)pad_full_work, &w, NULL, NULL, NULL, 8000);
        if (w.rc_open == -99) {
            off = snprintf(out, 2048, "error=libScePad unavailable\n");
        } else
        if (wrc != 0) {
            off = snprintf(out, 2048, "error=pad ipc timeout\n");
        } else {
            off += snprintf(out + off, 2048 - off,
                "user=%d\nhandle=%d\ninit=%d\ninfo=%d\nstate=%d\nopen=%d\nremote=%d\nctrlp=%d\nlogins=",
                w.user, w.handle, w.rc_init, w.rc_info, w.rc_state,
                w.rc_open, w.remote, w.ctrlp);
            for (int i = 0; i < w.login_n; i++)
                off += snprintf(out + off, 2048 - off, "%08x ", (unsigned)w.login_uids[i]);
            off += snprintf(out + off, 2048 - off, "\ndbg=%s\ntries=", g_scp_dbg);
            for (int i = 0; i < 24 && off < 1700; i++)
                off += snprintf(out + off, 2048 - off, "%08x ", (unsigned)w.tries[i]);
            off += snprintf(out + off, 2048 - off, "\n");
            if (w.handle >= 0) {
                off += snprintf(out + off, 2048 - off, "infohex=");
                for (int i = 0; i < 128 && off < 1700; i++)
                    off += snprintf(out + off, 2048 - off, "%02x", w.info[i]);
                off += snprintf(out + off, 2048 - off, "\nstatehex=");
                for (int i = 0; i < 64 && off < 1950; i++)
                    off += snprintf(out + off, 2048 - off, "%02x", w.state[i]);
                off += snprintf(out + off, 2048 - off, "\n");
            }
        }
    }
    send_response(session->sock, RESP_DATA, out, off);
    free(out);
}

// ============================================================================
// SCREENSHOT — removed. The capture IPC client needs a registered app-thread
// context no payload can provide: local calls fail 0x80C1B001, remote calls
// inside ShellUI/ShellCore/eboot.bin all fail 0x80BE0001 even after a remote
// sceSysmoduleLoadModule(0x9C). Feature deleted rather than left broken.
// ============================================================================
// NOTIFY — push a text notification to the PS5 UI (same kernel API the boot
// messages already use; plain syscall, no daemon).
// ============================================================================
void handle_notify(client_session_t *session, const char *arg) {
    if (!arg || !*arg) { send_error(session->sock, "empty message"); return; }
    send_notification(arg);
    send_response(session->sock, RESP_OK, "sent", 4);
}

// ============================================================================
// PAD ACTION — lightbar RGB on the first connected DualSense.
// Reuses the pad resolver; the open→set→close runs in one watchdog worker.
// ============================================================================
static int (*g_scePadSetLightBar)(int, const void *) = NULL;

static int resolve_pad_actions(void) {
    resolve_pad();
    g_scePadSetLightBar = scePadSetLightBar;
    return 1;
}

typedef struct {
    int r, g, b, a;      // lightbar color
    int rc, handle, borrowed;
} pad_action_work_t;

static int pad_action_work(pad_action_work_t *w) {
    int user = 0;
    sceUserServiceGetForegroundUser(&user);
    int logins[4];
    memset(logins, 0, sizeof(logins));
    int login_n = sceUserServiceGetLoginUserIdList(logins);
    if (login_n < 0) login_n = 0;
    if (login_n > 4) login_n = 4;
    int tries[24];
    memset(tries, 0, sizeof(tries));
    pad_open_any(user, logins, login_n, &w->handle, tries, &w->borrowed);
    if (w->handle < 0) {
        // Same story as pad info — run the action inside SceShellCore.
        uint8_t params[4] = {0};
        params[0] = (uint8_t)w->r; params[1] = (uint8_t)w->g;
        params[2] = (uint8_t)w->b; params[3] = (uint8_t)w->a;
        long rc = scp_session(1, params, 4, NULL, NULL);
        w->rc = (int)rc;
        w->handle = g_scp_handle;
        w->borrowed = 1;
        return 0;
    }
    w->borrowed = 0;
    uint8_t color[4] = {(uint8_t)w->r, (uint8_t)w->g, (uint8_t)w->b, (uint8_t)w->a};
    w->rc = g_scePadSetLightBar(w->handle, color);
    return 0;
}

// Resolve inside the watchdog worker — see pad_full_work note above.
static int pad_action_full_work(pad_action_work_t *w) {
    if (!resolve_pad_actions()) { w->rc = -99; return 0; }
    return pad_action_work(w);
}

void handle_pad_action(client_session_t *session, const char *arg) {
    if (!arg || !*arg) { send_error(session->sock, "usage: lightbar|r,g,b"); return; }

    pad_action_work_t w;
    memset(&w, 0, sizeof(w));
    if (sscanf(arg, "lightbar|%d,%d,%d", &w.r, &w.g, &w.b) == 3) {
        w.a = 255;
    } else {
        send_error(session->sock, "usage: lightbar|r,g,b");
        return;
    }
    int wrc = wdg_fn_call((void *)pad_action_full_work, &w, NULL, NULL, NULL, 8000);
    char out[96];
    int n = snprintf(out, sizeof(out), "rc=%d wdg=%d handle=%d", w.rc, wrc, w.handle);
    if (w.rc == 0)
        send_response(session->sock, RESP_OK, out, n);
    else
        send_response(session->sock, RESP_ERROR, out, n);
}

// ============================================================================
// ICC INDICATOR LED — discovered live on the PS5 (via iccprobe/iccraw):
//   /dev/icc_indicator
//   0x40829505  get_dynamic_led  -> reads the 130-byte state struct
//   0x80829504  set_dynamic_led  -> writes the same struct (ICC validates)
//   0x8001950c  dim setting      (0..2 — same as sceKernelIccSetDynamicLedDim)
//   0x8001950e  beeper OFF setting (1=off) — NOT an LED enable flag. Calling it
//              with 1 silently turns the system's beep off in Settings -> Beep
//              and Light (issue #12, confirmed independently by ps5-signal).
//   0x80019501  set_buzzer
// State struct: 4-byte header (00 00 | count u16), then a 42-byte block per
// channel: { u8 channel_id; u8 step_count; step_count * 5-byte steps
// { u8 type; u8 level; u8 t0; u8 t1; u8 t2 } }. A held colour is one step:
//   { id, 1, 0x02, level, 0x05, 0x02, 0x00 } — "off" is the same with level 0.
// Channel ids verified live: 0x01=blue, 0x11=white, 0x21=amber.
// ============================================================================
#define ICC_INDICATOR_DEV  "/dev/icc_indicator"
#define ICC_LED_STATE_SIZE 130
#define ICC_CH_BLUE   0x01
#define ICC_CH_WHITE  0x11
#define ICC_CH_AMBER  0x21
#define ICC_BLOCK_START 4
#define ICC_BLOCK_SIZE  42

static pthread_mutex_t g_led_mtx = PTHREAD_MUTEX_INITIALIZER;

static int icc_dyn_get(uint8_t *st) {
    int fd = open(ICC_INDICATOR_DEV, O_RDWR);
    if (fd < 0) return -errno;
    int r = ioctl(fd, 0x40829505ul, st);
    int rc = r ? -errno : 0;
    close(fd);
    return rc;
}

static int icc_dyn_set(const uint8_t *st) {
    int fd = open(ICC_INDICATOR_DEV, O_RDWR);
    if (fd < 0) return -errno;
    int r = ioctl(fd, 0x80829504ul, (void *)st);
    int rc = r ? -errno : 0;
    close(fd);
    return rc;
}

// Find a channel's 42-byte block inside the state blob; -1 if absent.
// Blocks sit at fixed strides (4 + i*42); the header count says how many.
static int icc_block(const uint8_t *st, uint8_t id) {
    int count = st[2] | (st[3] << 8);
    for (int i = 0; i < count && ICC_BLOCK_START + (i + 1) * ICC_BLOCK_SIZE <= ICC_LED_STATE_SIZE; i++) {
        int at = ICC_BLOCK_START + i * ICC_BLOCK_SIZE;
        if (st[at] == id) return at;
    }
    return -1;
}

// Fallback for state layouts that don't match the 42-byte block model:
// locate the (id, step_count=1) pair floating in the blob; -1 if absent.
static int icc_chan_off(const uint8_t *st, uint8_t id) {
    for (int i = 2; i + 5 < ICC_LED_STATE_SIZE; i++)
        if (st[i] == id && st[i + 1] == 0x01)
            return i;
    return -1;
}

// Read-modify-write the LED state. Levels are 0-255, -1 = leave channel.
// Each touched channel is rewritten as a clean one-step program, which is the
// only encoding the ICC reliably accepts — including all-zero ("off"), which
// is just a program holding level 0 (the old icc_flag() "enable" calls were
// actually toggling the console's beep setting — see issue #12).
static int icc_set_levels(int blue, int white, int amber) {
    pthread_mutex_lock(&g_led_mtx);
    uint8_t st[ICC_LED_STATE_SIZE];
    int rc = icc_dyn_get(st);
    if (rc == 0) {
        const uint8_t ids[3] = { ICC_CH_BLUE, ICC_CH_WHITE, ICC_CH_AMBER };
        const int lv[3] = { blue, white, amber };
        int patched = 0;
        for (int i = 0; i < 3; i++) {
            if (lv[i] < 0) continue;
            int at = icc_block(st, ids[i]);
            if (at >= 0) {
                // Rewrite the whole block as one step holding the level.
                memset(st + at, 0, ICC_BLOCK_SIZE);
                const uint8_t prog[7] = { ids[i], 1, 0x02, (uint8_t)lv[i], 0x05, 0x02, 0x00 };
                memcpy(st + at, prog, sizeof(prog));
                patched = 1;
            } else {
                int o = icc_chan_off(st, ids[i]);
                if (o >= 0) { st[o + 3] = (uint8_t)lv[i]; patched = 1; }
            }
        }
        rc = patched ? icc_dyn_set(st) : -95;
    }
    pthread_mutex_unlock(&g_led_mtx);
    return rc;
}

// Effects run as a detached thread that keeps rewriting the state: the
// dynamic-LED ioctls only carry static levels, so animations are driven in
// software. It also re-asserts periodically in case ShellUI reclaims the LED.
typedef struct { const char *name; int mode; int period_ms;
                 uint8_t lvl[3]; uint8_t lvl2[3]; } led_fx_t;
// mode 0=static hold, 1=breathe lvl2..lvl triangle, 2=alternate lvl<->lvl2
static const led_fx_t g_led_fx[] = {
    { "white",            0, 0,    {0x00,0xff,0x00}, {0,0,0} },
    { "white-dim",        0, 0,    {0x00,0x40,0x00}, {0,0,0} },
    { "blue",             0, 0,    {0xff,0x00,0x00}, {0,0,0} },
    { "orange",           0, 0,    {0x00,0x00,0xff}, {0,0,0} },
    { "purple",           0, 0,    {0xa0,0x00,0xff}, {0,0,0} },
    { "pink",             0, 0,    {0x40,0x30,0xff}, {0,0,0} },
    { "sunrise",          2, 6000, {0x00,0x00,0xff}, {0x00,0xff,0x00} },
    { "blue-breathe",     1, 4000, {0xff,0x00,0x00}, {0x00,0x00,0x00} },
    { "white-breathe",    1, 4000, {0x00,0xff,0x00}, {0x00,0x00,0x00} },
    { "orange-breathe",   1, 4000, {0x00,0x00,0xff}, {0x00,0x00,0x00} },
    { "pink-breathe",     1, 4000, {0x40,0x30,0xff}, {0x00,0x00,0x00} },
    { "pink-breathe-fast",1, 1500, {0x40,0x30,0xff}, {0x00,0x00,0x00} },
    { "blue-to-richblue", 1, 3000, {0xff,0x00,0x00}, {0x40,0x00,0x00} },
    { "blue-white-anim",  2, 2000, {0xff,0x00,0x00}, {0x00,0xff,0x00} },
};

static volatile int g_ledfx_run = 0;
static led_fx_t g_ledfx;

static void led_fx_stop(void) {
    g_ledfx_run = 0;
    // give a running thread a moment to exit its ioctl before we reuse the dev
    for (int i = 0; i < 20 && g_ledfx_run != -1; i++) usleep(20000);
}

static void *led_fx_thread(void *unused) {
    (void)unused;
    int elapsed = 0;
    while (g_ledfx_run == 1) {
        const led_fx_t *fx = &g_ledfx;
        uint8_t lv[3];
        int hold;
        if (fx->mode == 1) {
            int per = fx->period_ms > 100 ? fx->period_ms : 100;
            int ph = elapsed % per;
            float tri = ph < per / 2 ? (float)ph / (per / 2)
                                     : (float)(per - ph) / (per / 2);
            for (int i = 0; i < 3; i++)
                lv[i] = (uint8_t)(fx->lvl2[i] + (fx->lvl[i] - fx->lvl2[i]) * tri);
            hold = 80000;
        } else if (fx->mode == 2) {
            int ph = (elapsed / (fx->period_ms > 1 ? fx->period_ms / 2 : 1)) & 1;
            const uint8_t *src = ph ? fx->lvl2 : fx->lvl;
            memcpy(lv, src, sizeof(lv));
            hold = 80000;
        } else {
            memcpy(lv, fx->lvl, sizeof(lv));
            hold = 500000;  // static: just re-assert every 500ms
        }
        if (icc_set_levels(lv[0], lv[1], lv[2]) != 0)
            usleep(400000);
        usleep(hold);
        elapsed += 80;
    }
    g_ledfx_run = -1;  // thread exited
    return NULL;
}

static int led_fx_start(const led_fx_t *fx) {
    led_fx_stop();
    g_ledfx = *fx;
    g_ledfx_run = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, led_fx_thread, NULL) != 0) {
        g_ledfx_run = 0;
        return -1;
    }
    pthread_detach(t);
    return 0;
}

// ============================================================================
// ICC CONTROL — hardware beeper + power LED through libkernel ICC functions.
// Verified by live-hardware research (ps5-beeper-LED-Controller): all four
// symbols resolve from libkernel via kernel_dynlib and take a plain int.
//   sceKernelIccSetBuzzer(0..3)           — beep pattern (once)
//   sceKernelIccSetBuzzerDimSetting(0..2) — beeper volume (persistent)
//   sceKernelIccSetBuzzerOffSetting(0/1)  — beeper mute (persistent)
//   sceKernelIccSetDynamicLedDimSetting(0..2) — LED brightness (persistent)
// Per-channel color and effects go through /dev/icc_indicator's
// get/set_dynamic_led ioctls (see the ICC INDICATOR LED section above).
// ============================================================================
static int (*g_iccSetBuzzer)(int) = NULL;
static int (*g_iccSetBuzzerDim)(int) = NULL;
static int (*g_iccSetBuzzerOff)(int) = NULL;
static int (*g_iccSetLedDim)(int) = NULL;
static int g_icc_resolved = 0;

static intptr_t krpc_resolve_any(const char *sym) {
    // libkernel exports live under handle 1 for our process (same trick the
    // beeper-LED research used); also probe the kernel module handles. Every
    // result goes through mapbase validation — kernel errno codes otherwise
    // look like valid pointers and SIGSEGV the whole process when called.
    void *p = krpc_dlsym_checked(getpid(), 1, sym);
    if (p) return (intptr_t)p;
    static const char *mods[] = {
        "libkernel_sys.sprx", "libkernel_web.sprx", "libkernel.sprx", NULL
    };
    for (int i = 0; mods[i]; i++) {
        uint32_t h = 0;
        if (krpc_dynlib_handle(getpid(), mods[i], &h) == 0 && h) {
            p = krpc_dlsym_checked(getpid(), h, sym);
            if (p) return (intptr_t)p;
        }
    }
    return 0;
}

static void resolve_icc(void) {
    if (g_icc_resolved) return;
    g_iccSetBuzzer    = (void *)krpc_resolve_any("sceKernelIccSetBuzzer");
    g_iccSetBuzzerDim = (void *)krpc_resolve_any("sceKernelIccSetBuzzerDimSetting");
    g_iccSetBuzzerOff = (void *)krpc_resolve_any("sceKernelIccSetBuzzerOffSetting");
    g_iccSetLedDim    = (void *)krpc_resolve_any("sceKernelIccSetDynamicLedDimSetting");
    g_icc_resolved = 1;
}

// Bounded ioctl probe for icc_indicator: PS5 renumbered the PS4 ioctls.
// Sweep group 0x95, nr 0..15, with IOC_IN and IOC_INOUT at the common arg
// sizes — IOC_VOID is deliberately skipped (PS4's standby/shutdown cmds
// live there). Anything not returning ENOTTY is a real command; hits are
// reported as cmd=errno pairs. IN cmds get a zeroed 256-byte buffer, which
// for a setter just writes zeros to LED state — harmless.
static void icc_probe_sweep(char *out, size_t n) {
    static const int sizes[] = { 1, 4, 8, 26, 64, 128, 130, 256 };
    int off = 0;
    int fd = open(ICC_INDICATOR_DEV, O_RDWR);
    if (fd < 0) { snprintf(out, n, "open failed errno=%d", errno); return; }
    uint8_t *buf = calloc(1, 256);
    for (unsigned dir = 0; dir < 2; dir++) {
        uint32_t dirbits = dir ? 0xC0000000u : 0x80000000u;  // INOUT : IN
        for (int nr = 0; nr < 16; nr++)
            for (unsigned si = 0; si < sizeof(sizes)/sizeof(sizes[0]); si++) {
                uint32_t cmd = dirbits | ((uint32_t)sizes[si] << 16)
                             | (0x95u << 8) | (uint32_t)nr;
                memset(buf, 0, 256);
                errno = 0;
                int r = ioctl(fd, cmd, buf);
                int e = r == 0 ? 0 : errno;
                if (r == 0 || e != ENOTTY)
                    off += snprintf(out + off, n - off, "%08x=%d ",
                                    (unsigned)cmd, e);
                if (off > (int)n - 40) goto done;
            }
    }
done:
    free(buf);
    close(fd);
    if (off == 0) snprintf(out, n, "no hits");
}

// resolve_icc() issues kernel RPCs that can park — run it plus the call
// inside a watchdog worker so the command thread never blocks here.
typedef struct { char sub[32]; char opt[1050]; int v, v2, v3; int rc;
                 char probe[1024]; } icc_work_t;

// "iccraw|0xCMDHEX:deadbeef..." — send an arbitrary hex arg buffer to an
// arbitrary ioctl on /dev/icc_indicator. Debug command: lets us discover the
// real argument layout without rebuilding for every guess. Replies with
// rc + errno + hexdump of the buffer after the call (for IOC_OUT cmds).
static int hex_nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void icc_raw_ioctl(icc_work_t *w, const char *spec) {
    // spec = "<cmd_hex>:<data_hex>"
    char *colon = spec ? strchr(spec, ':') : NULL;
    unsigned long cmd = strtoul(spec ? spec : "", NULL, 0);
    w->probe[0] = 0;
    if (!colon || !cmd) { snprintf(w->probe, sizeof(w->probe), "bad spec"); w->rc = -97; return; }
    const char *hx = colon + 1;
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    size_t blen = 0;
    while (hx[0] && hx[1] && blen < sizeof(buf)) {
        int hi = hex_nib(hx[0]), lo = hex_nib(hx[1]);
        if (hi < 0 || lo < 0) break;
        buf[blen++] = (uint8_t)((hi << 4) | lo);
        hx += 2;
    }
    int fd = open(ICC_INDICATOR_DEV, O_RDWR);
    if (fd < 0) { snprintf(w->probe, sizeof(w->probe), "open errno=%d", errno); w->rc = -1; return; }
    errno = 0;
    int r = ioctl(fd, cmd, buf);
    int e = r ? errno : 0;
    close(fd);
    int off = snprintf(w->probe, sizeof(w->probe), "r=%d errno=%d out=", r, e);
    for (size_t i = 0; i < 160 && off < (int)sizeof(w->probe) - 3; i++)
        off += snprintf(w->probe + off, sizeof(w->probe) - off, "%02x", buf[i]);
    w->rc = r;
}

static int icc_work(icc_work_t *w) {
    resolve_icc();
    w->rc = -99;
    int v = w->v, v2 = w->v2, v3 = w->v3;
    if (!strcmp(w->sub, "iccprobe")) {
        icc_probe_sweep(w->probe, sizeof(w->probe));
        w->rc = 0;
        return 0;
    }
    if (!strcmp(w->sub, "iccraw")) {
        icc_raw_ioctl(w, w->opt);
        return 0;
    }
    if (!strcmp(w->sub, "led")) {
        if (g_iccSetLedDim) w->rc = g_iccSetLedDim(v);
    } else if (!strcmp(w->sub, "buzzer")) {
        if (g_iccSetBuzzer) w->rc = g_iccSetBuzzer(v);
    } else if (!strcmp(w->sub, "buzzervol")) {
        if (g_iccSetBuzzerDim) w->rc = g_iccSetBuzzerDim(v);
    } else if (!strcmp(w->sub, "buzzermute")) {
        if (g_iccSetBuzzerOff) w->rc = g_iccSetBuzzerOff(v);
    } else if (!strcmp(w->sub, "ledcolor")) {
        // ledcolor|b,w,o — live channel levels (0x01 blue / 0x11 white /
        // 0x21 amber). All-zero means "off" -> hold every channel at level 0
        // (a valid one-step program; no enable flag exists — ioctl 0x8001950e
        // was the beeper's off setting, see issue #12).
        if (v <= 0 && v2 <= 0 && v3 <= 0) {
            led_fx_stop();
            w->rc = icc_set_levels(0, 0, 0);
        } else {
            led_fx_t fx = { "custom", 0, 0,
                            { (uint8_t)(v>0?v:0), (uint8_t)(v2>0?v2:0),
                              (uint8_t)(v3>0?v3:0) }, {0,0,0} };
            w->rc = led_fx_start(&fx);
        }
    } else if (!strcmp(w->sub, "ledeffect")) {
        if (!strcmp(w->opt, "off")) {
            led_fx_stop();
            w->rc = icc_set_levels(0, 0, 0);
        } else if (!strcmp(w->opt, "auto")) {
            // hand the indicator back to ShellUI: just stop overwriting —
            // the system's own programs take over on the next LED event
            led_fx_stop();
            w->rc = 0;
        } else {
            const led_fx_t *fx = NULL;
            for (size_t i = 0; i < sizeof(g_led_fx)/sizeof(g_led_fx[0]); i++)
                if (!strcmp(g_led_fx[i].name, w->opt)) { fx = &g_led_fx[i]; break; }
            if (!fx) w->rc = -98;
            else w->rc = led_fx_start(fx);
        }
    }
    return 0;
}

// One short beep, so the change is heard from across the room.
static void fan_beep(void) {
    static icc_work_t w;   // stays valid if the call outlives the wait
    memset(&w, 0, sizeof(w));
    strcpy(w.sub, "buzzer");
    w.v = 1;
    wdg_fn_call((void *)icc_work, &w, NULL, NULL, NULL, 3000);
}

void handle_icc_control(client_session_t *session, const char *arg) {
    icc_work_t w;
    memset(&w, 0, sizeof(w));
    w.v = w.v2 = w.v3 = -1;
    sscanf(arg ? arg : "", "%31[^|]|%1049s", w.sub, w.opt);
    sscanf(w.opt, "%d,%d,%d", &w.v, &w.v2, &w.v3);

    int wrc = wdg_fn_call((void *)icc_work, &w, NULL, NULL, NULL, 8000);
    char out[1536];
    int n = snprintf(out, sizeof(out), "%s rc=%d wdg=%d (buzz=%p dim=%p off=%p led=%p dev=%d fx=%d)",
        w.sub, w.rc, wrc, (void*)g_iccSetBuzzer, (void*)g_iccSetBuzzerDim,
        (void*)g_iccSetBuzzerOff, (void*)g_iccSetLedDim,
        access(ICC_INDICATOR_DEV, F_OK) == 0, g_ledfx_run);
    if (w.probe[0] && n < (int)sizeof(out) - 20)
        n += snprintf(out + n, sizeof(out) - n, " probe=[%s]", w.probe);
    if (w.rc == 0)
        send_response(session->sock, RESP_OK, out, n);
    else
        send_response(session->sock, RESP_ERROR, out, n);
}

#include "remoteplay.h"

// SAVE_DELETE — delete a save image + companion .bin from the console.
void handle_save_delete(client_session_t *session, const char *path) {
    if (!path || !*path) { send_error(session->sock, "No save path provided"); return; }
    pthread_mutex_lock(&g_save_mtx);
    if (g_save_mounted && !strcmp(g_save_src, path)) {
        pthread_mutex_unlock(&g_save_mtx);
        send_error(session->sock, "Save is mounted — unmount it first");
        return;
    }
    pthread_mutex_unlock(&g_save_mtx);

    if (strncmp(path, "/user/home/", 11) && strncmp(path, "/mnt/usb", 8)) {
        send_error(session->sock, "Refusing to delete a non-save path");
        return;
    }
    if (unlink(path) != 0) {
        send_error(session->sock, "Delete failed (file missing or protected)");
        return;
    }
    // Companion sealed key drops the `sdimg_` prefix: sdimg_X pairs with
    // X.bin beside it.
    const char *base = strrchr(path, '/');
    const char *sname = base ? base + 1 : path;
    if (!strncmp(sname, "sdimg_", 6)) sname += 6;
    char binp[PATH_MAX];
    int dlen = base ? (int)(base + 1 - path) : 0;
    if (dlen > 0 && dlen < (int)sizeof(binp) - 1) {
        memcpy(binp, path, dlen);
        snprintf(binp + dlen, sizeof(binp) - dlen, "%s.bin", sname);
    } else {
        snprintf(binp, sizeof(binp), "%s.bin", sname);
    }
    unlink(binp);   // companion sealed key — fine if absent
    send_response(session->sock, RESP_DATA, "DELETED", 7);
    send_notification("Save image deleted");
}

// Handle LAUNCH_GAME - Launch an installed/mounted game by title ID
void handle_launch_game(client_session_t *session, const char *title_id) {
    if (!title_id || strlen(title_id) == 0) {
        send_error(session->sock, "No title ID provided");
        return;
    }
    
    // Validate title ID (CUSA/PPSA + 5 digits)
    if ((strncmp(title_id, "CUSA", 4) != 0 &&
         strncmp(title_id, "PPSA", 4) != 0) ||
        strlen(title_id) != 9) {
        send_error(session->sock, "Invalid title ID format");
        return;
    }
    
    // One guarded call runs the whole init+launch sequence on a single worker
    // thread (v6 same-thread semantics) — a stalled service call burns the
    // worker, never the session. The job lives in static storage: if the
    // launch IPC parks the worker past the watchdog window it may still write
    // results — stack memory here would be long dead. title_id is copied in
    // so it stays valid even after the session buffer is gone.
    static launch_work_t w;
    static char w_title_id[16];
    memset(&w, 0, sizeof(w));
    snprintf(w_title_id, sizeof(w_title_id), "%s", title_id);
    w.title_id = w_title_id;
    int wrc = wdg_fn_call((void*)launch_work, &w, NULL, NULL, NULL, 30000);
    int ret = (wrc == 0) ? w.ret : -100 - wrc;

    char msg[512];
    if (ret >= 0) {
        snprintf(msg, sizeof(msg), "Launched %s (app_id=%d)%s",
                 title_id, ret,
                 w.killed_appid > 0 ? " — closed running game" : "");
        send_ok(session->sock, msg);
    } else {
        snprintf(msg, sizeof(msg),
                 "Launch failed. fg_user=0x%x  lnc_param=0x%x  lnc_null=0x%x  sys=0x%x  retry=0x%x  killed=%d",
                 w.fg_user, ret, w.ret_null, w.ret_sys, w.ret_retry,
                 w.killed_appid);
        send_error(session->sock, msg);
    }
}

// Helper: scan a directory tree for images up to 2 levels deep and append to response.
// Returns number of screenshots added. (Limited depth to avoid runaway scans.)
static int scan_images_recursive(const char *path, int depth, char *response, int *off, int max_len) {
    if (depth > 5) return 0;  // av_contents/thumbnails/photo/NPXS40087/NPXS40087/{bucket}/file = 5 levels
    
    DIR *d = opendir(path);
    if (!d) return 0;
    
    int added = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        
        struct stat st;
        if (stat(full, &st) != 0) continue;
        
        if (S_ISDIR(st.st_mode)) {
            added += scan_images_recursive(full, depth + 1, response, off, max_len);
        } else if (S_ISREG(st.st_mode)) {
            size_t nlen = strlen(e->d_name);
            int is_image =
                (nlen > 4 && (
                    !strcasecmp(e->d_name + nlen - 4, ".jpg") ||
                    !strcasecmp(e->d_name + nlen - 4, ".png") ||
                    !strcasecmp(e->d_name + nlen - 4, ".bmp"))) ||
                (nlen > 5 && !strcasecmp(e->d_name + nlen - 5, ".jpeg"));
            
            if (!is_image) continue;
            
            int written = snprintf(response + *off, max_len - *off,
                                   "%s|%s|%llu|%lld\n",
                                   full, e->d_name,
                                   (unsigned long long)st.st_size,
                                   (long long)st.st_mtime);
            if (written > 0 && *off + written < max_len) {
                *off += written;
                added++;
            }
        }
    }
    closedir(d);
    return added;
}

// Handle DELETE_SCREENSHOT - Delete all files belonging to a PS5 screenshot.
//
// PS5 screenshot layout (current firmware):
//   /user/av_contents/photo/NPXS40087/NPXS40087/{bucket}/YYYYMMDD_hhmmss_xxxxxxxx.dat   (encrypted original)
//   /user/av_contents/photo/NPXS40087/NPXS40087/{bucket}/YYYYMMDD_hhmmss_xxxxxxxx.meta  (metadata)
//   /user/av_contents/thumbnails/photo/NPXS40087/NPXS40087/{bucket}/YYYYMMDD_hhmmss_xxxxxxxx.jpg.jpeg
//                                                                         (visible thumbnail - what the client lists)
//
// The client usually sends us the .jpg.jpeg path (what it saw).
// We need to delete all three files: thumbnail + .dat + .meta.
void handle_delete_screenshot(client_session_t *session, const char *full_path) {
    if (!full_path || strlen(full_path) == 0) {
        send_error(session->sock, "No path provided");
        return;
    }
    
    // Safety: only allow paths under known screenshot roots
    if (strncmp(full_path, "/user/av_contents/", 18) != 0 &&
        strncmp(full_path, "/user/home/", 11) != 0) {
        send_error(session->sock, "Path not in allowed screenshot directory");
        return;
    }
    
    int removed = 0;
    
    // 1. Delete whatever file the client pointed us at
    if (unlink(full_path) == 0) removed++;
    
    // 2. Derive sibling paths.
    //    Case A: input is thumbnail  "…/thumbnails/photo/…/xxx.jpg.jpeg"
    //            → delete "…/photo/…/xxx.dat" and "…/photo/…/xxx.meta"
    //    Case B: input is original   "…/photo/…/xxx.dat" or ".meta"
    //            → delete corresponding thumbnail "…/thumbnails/photo/…/xxx.jpg.jpeg"
    //            → also delete the sibling (.dat/.meta pair)
    
    const char *thumb_root = strstr(full_path, "/av_contents/thumbnails/photo/");
    const char *orig_root  = strstr(full_path, "/av_contents/photo/");
    // (orig_root will also match if thumb_root is present; we handle that via precedence)
    
    // Extract directory + basename for transformations
    char dir_part[PATH_MAX] = {0};
    char base_part[PATH_MAX] = {0};
    const char *last_slash = strrchr(full_path, '/');
    if (!last_slash) {
        char m[64];
        snprintf(m, sizeof(m), "Deleted %d file(s)", removed);
        send_ok(session->sock, m);
        return;
    }
    size_t dir_len = last_slash - full_path;
    memcpy(dir_part, full_path, dir_len);
    dir_part[dir_len] = '\0';
    strncpy(base_part, last_slash + 1, sizeof(base_part) - 1);
    
    // Strip any known extension suffix to get the base stem
    char stem[PATH_MAX] = {0};
    strncpy(stem, base_part, sizeof(stem) - 1);
    const char *suffixes[] = { ".jpg.jpeg", ".jpeg", ".jpg", ".png", ".dat", ".meta" };
    for (size_t i = 0; i < sizeof(suffixes)/sizeof(suffixes[0]); i++) {
        size_t slen = strlen(suffixes[i]);
        size_t blen = strlen(stem);
        if (blen > slen && !strcasecmp(stem + blen - slen, suffixes[i])) {
            stem[blen - slen] = '\0';
            break;
        }
    }
    
    char sibling[PATH_MAX];
    
    if (thumb_root) {
        // Input is a thumbnail. Build original dir by removing "thumbnails/" segment.
        size_t keep = thumb_root - full_path;  // up to "/av_contents"
        char orig_dir[PATH_MAX];
        snprintf(orig_dir, sizeof(orig_dir), "%.*s/av_contents/photo/%s",
                 (int)keep, full_path,
                 dir_part + keep + strlen("/av_contents/thumbnails/photo/"));
        
        // Delete .dat and .meta siblings
        snprintf(sibling, sizeof(sibling), "%s/%s.dat", orig_dir, stem);
        if (unlink(sibling) == 0) removed++;
        snprintf(sibling, sizeof(sibling), "%s/%s.meta", orig_dir, stem);
        if (unlink(sibling) == 0) removed++;
    } else if (orig_root) {
        // Input is an original (.dat/.meta). Delete the paired file and the thumbnail.
        snprintf(sibling, sizeof(sibling), "%s/%s.dat", dir_part, stem);
        if (strcmp(sibling, full_path) != 0 && unlink(sibling) == 0) removed++;
        snprintf(sibling, sizeof(sibling), "%s/%s.meta", dir_part, stem);
        if (strcmp(sibling, full_path) != 0 && unlink(sibling) == 0) removed++;
        
        // Build thumbnail dir by inserting "thumbnails/" before "photo/"
        size_t keep = orig_root - full_path;  // up to "/av_contents"
        char thumb_dir[PATH_MAX];
        snprintf(thumb_dir, sizeof(thumb_dir), "%.*s/av_contents/thumbnails/photo/%s",
                 (int)keep, full_path,
                 dir_part + keep + strlen("/av_contents/photo/"));
        
        snprintf(sibling, sizeof(sibling), "%s/%s.jpg.jpeg", thumb_dir, stem);
        if (unlink(sibling) == 0) removed++;
        snprintf(sibling, sizeof(sibling), "%s/%s.jpeg", thumb_dir, stem);
        if (unlink(sibling) == 0) removed++;
    }
    
    char msg[256];
    snprintf(msg, sizeof(msg), "Deleted %d file(s)", removed);
    send_ok(session->sock, msg);
}

// Handle LIST_SCREENSHOTS - Scan PS5 screenshot directories
// Structure: /user/av_contents/photo/NPXS40087/{TITLE_ID}/*.jpg|png
// Format: full_path|filename|size|mtime_unix\n...
void handle_list_screenshots(client_session_t *session) {
    const int BUF_SIZE = 262144;  // 256 KB for many screenshots
    char *response = malloc(BUF_SIZE);
    if (!response) {
        send_error(session->sock, "Out of memory");
        return;
    }
    response[0] = '\0';
    int off = 0;
    int count = 0;
    
    // Primary PS5 screenshot locations.
    // NOTE: The *visible* JPEG thumbnails live under /thumbnails/photo/…/.jpg.jpeg
    // The encrypted originals (.dat + .meta) live under /photo/…/ but aren't
    // directly viewable, so we list thumbnails instead.
    const char *roots[] = {
        "/user/av_contents/thumbnails/photo",  // visible JPEG thumbnails (primary)
        "/user/av_contents/thumbnails/video",  // video thumbnails
        "/user/av_contents/photo",             // fallback: any direct .jpg/.png originals
        "/user/av_contents/video",
        "/user/av_contents/sdr",
        "/user/av_contents/extra",
    };
    
    for (size_t i = 0; i < sizeof(roots)/sizeof(roots[0]); i++) {
        count += scan_images_recursive(roots[i], 0, response, &off, BUF_SIZE);
    }
    
    // Fallback: legacy user home paths
    if (count == 0) {
        DIR *home = opendir("/user/home");
        if (home) {
            struct dirent *user_ent;
            while ((user_ent = readdir(home))) {
                if (!strcmp(user_ent->d_name, ".") || !strcmp(user_ent->d_name, "..")) continue;
                
                const char *subdirs[] = { "screenshot", "images/screenshot", "shared" };
                for (size_t si = 0; si < sizeof(subdirs)/sizeof(subdirs[0]); si++) {
                    char ss_path[PATH_MAX];
                    snprintf(ss_path, sizeof(ss_path), "/user/home/%s/%s",
                             user_ent->d_name, subdirs[si]);
                    count += scan_images_recursive(ss_path, 0, response, &off, BUF_SIZE);
                }
            }
            closedir(home);
        }
    }
    
    if (count == 0) {
        strcpy(response, "NO_SCREENSHOTS\n");
        off = strlen(response);
    }
    
    send_response(session->sock, RESP_DATA, response, off);
    free(response);
}

// Unmount work executed on a detached thread so the session can keep feeding
// the client heartbeats while kernel calls block. v6.1.1 fix: the 120s client
// read-timeout hit here because rmdir_recursive could stall forever on busy
// vnodes with nobody sending anything on the socket.
typedef struct {
    char title_id[16];
    int  client_sock;
    int  done;              // atomic: heartbeat stops sending once this is set
    int  all;               // unmount every mounted title, not just title_id
} unmount_job_t;

static void unmount_body(unmount_job_t* job);
static void unmount_all_body(unmount_job_t* job);

static void* unmount_worker(void* arg) {
    unmount_job_t* job = (unmount_job_t*)arg;
    int sock = job->client_sock;

    progress_socket_set(sock);
    game_sizer_yield();

    wdg_install_handler();
    if (sigsetjmp(t_wdg_jmp, 1) == 0) {
        t_wdg_armed = 1;
        if (job->all) unmount_all_body(job);
        else          unmount_body(job);
        t_wdg_armed = 0;
    } else {
        dbg_log("unmount WORKER CRASHED (longjmp)\n");
        // Crash path: keep the process alive. No blind mutex unlocks —
        // unlocking an unowned mutex is UB and can kill the process here.
        t_wdg_armed = 0;
        char msg[256];
        snprintf(msg, sizeof(msg), "Unmount of %s crashed (contained)", job->title_id);
        __atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
        send_resp_locked(sock, RESP_ERROR, msg, (uint32_t)strlen(msg) + 1);
        progress_socket_clear(sock);
    }
    dbg_log("unmount worker exit\n");
    __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
    free(job);
    return NULL;
}

static void unmount_body(unmount_job_t* job) {
    const char* title_id = job->title_id;
    int sock = job->client_sock;

    dbg_log("unmount_body enter\n");
    g_ui_dirty = 0;
    // Snapshot whether the title is registered BEFORE cleanup — the UI
    // refresh below is only justified when a registry row actually goes away
    // (icons come from app.db; an unregistered unmount changes nothing).
    int had_row = etahen_present() ? 1 : appdb_title_exists(title_id);
    // game_mounter model — unmount the nullfs FIRST, then delete the
    // /user/app + /user/appmeta dirs. No registry IPC at all.
    int busy = full_title_cleanup(title_id, send_progress_message);
    dbg_kv("unmount_body busy=", (unsigned long)busy);

    char msg[256];
    if (busy) {
        snprintf(msg, sizeof(msg), "Unmounted %s (mount stayed busy — game running? close it and retry)", title_id);
    } else {
        snprintf(msg, sizeof(msg), "Unmounted %s", title_id);
    }
    // done must go up BEFORE the OK so the heartbeat can never emit a progress
    // frame after the final response (would corrupt the client's next read).
    __atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
    send_resp_locked(sock, RESP_OK, msg, (uint32_t)strlen(msg) + 1);
    progress_socket_clear(sock);

    // Same auto-refresh as mount — under kstuff the direct-DB unregister runs
    // on a detached worker, so give it a moment to delete the row before the
    // UI re-reads it (otherwise the dead icon survives this refresh). Skipped
    // entirely when the title was never registered — nothing to redraw.
    if (!etahen_present() && had_row) {
        for (int i = 0; i < 400 && g_unreg_pending > 0; i++)
            usleep(100 * 1000);
        if (g_ui_dirty) {
            send_notification("Refreshing home screen...");
            usleep(500 * 1000);
            restart_shellui();
        }
    }
    g_ui_dirty = 0;
}

// Unmount every registered/mounted title: iterate /user/app, run the same
// full cleanup per title, then a single UI refresh decision at the end.
static void unmount_all_body(unmount_job_t* job) {
    int sock = job->client_sock;
    dbg_log("unmount_all_body enter\n");
    g_ui_dirty = 0;

    // SAFETY: only OUR mounts carry mount.lnk — real PSN/disc installs live
    // in /user/app too and must NEVER be touched here. Collect the list
    // first; cleanup deletes dirs, which would corrupt a live readdir walk.
    static char tids[MOUNTED_IDS_MAX][16];   // unmount jobs are serialized
    int ntids = 0, left = 0;
    DIR *d = opendir("/user/app");
    if (d) {
        struct dirent *e;
        while (ntids < MOUNTED_IDS_MAX && (e = readdir(d))) {
            if ((strncmp(e->d_name, "CUSA", 4) != 0 &&
                 strncmp(e->d_name, "PPSA", 4) != 0) ||
                strlen(e->d_name) != 9)
                continue;
            char lnk[PATH_MAX];
            snprintf(lnk, sizeof(lnk), "/user/app/%s/mount.lnk", e->d_name);
            char mex[PATH_MAX];
            snprintf(mex, sizeof(mex), "/system_ex/app/%s", e->d_name);
            if (access(lnk, F_OK) != 0 && !is_mounted(mex))
                continue;   // real install or foreign dir — skip
            if (title_is_foreign(e->d_name)) { left++; continue; }
            snprintf(tids[ntids++], 16, "%s", e->d_name);
        }
        closedir(d);
    }

    if (ntids == 0) {
        const char *m = left ? "Nothing to unmount: the mounted games belong to another tool"
                             : "No mounted games";
        __atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
        send_resp_locked(sock, RESP_OK, m, (uint32_t)strlen(m) + 1);
        progress_socket_clear(sock);
        return;
    }

    int removed = 0, failed = 0;
    for (int i = 0; i < ntids; i++) {
        char pr[64];
        snprintf(pr, sizeof(pr), "Unmounting %s (%d/%d)...", tids[i], i + 1, ntids);
        send_progress_message(pr);

        int busy = full_title_cleanup(tids[i], send_progress_message);
        if (busy) failed++; else removed++;
    }

    char msg[256];
    int n = snprintf(msg, sizeof(msg),
                     "Unmounted %d game(s)%s", removed,
                     failed ? " (some stayed busy)" : "");
    if (left)
        snprintf(msg + n, sizeof(msg) - n,
                 "\n%d belonging to another tool left alone", left);
    __atomic_store_n(&job->done, 1, __ATOMIC_SEQ_CST);
    send_resp_locked(sock, RESP_OK, msg, (uint32_t)strlen(msg) + 1);
    progress_socket_clear(sock);

    if (!etahen_present()) {
        for (int i = 0; i < 400 && g_unreg_pending > 0; i++)
            usleep(100 * 1000);
        if (g_ui_dirty) {
            send_notification("Refreshing home screen...");
            usleep(500 * 1000);
            restart_shellui();
        }
    }
    g_ui_dirty = 0;
}

// Heartbeat thread: streams a RESP_PROGRESS every 3s so the client never sits
// on a silent socket past its read timeout while the unmount grinds on.
static void* unmount_heartbeat(void* arg) {
    unmount_job_t* job = (unmount_job_t*)arg;   // same allocation, not freed here
    struct timespec one_sec = { 1, 0 };
    for (int i = 0; i < 40; i++) {              // 40 x 3s = 2 min, then give up
        for (int j = 0; j < 3; j++) {
            if (__atomic_load_n(&job->done, __ATOMIC_SEQ_CST)) return NULL;
            nanosleep(&one_sec, NULL);
        }
        if (__atomic_load_n(&job->done, __ATOMIC_SEQ_CST)) return NULL;
        send_progress_message("Still working... (busy files can slow this down)");
    }
    return NULL;
}

// Handle UNMOUNT_GAME - Unmount a specific game by title ID
void handle_unmount_all(client_session_t *session) {
    if (__atomic_exchange_n(&g_mount_running, 1, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "Mount/unmount already in progress");
        return;
    }
    unmount_job_t* job = (unmount_job_t*)malloc(sizeof(unmount_job_t));
    if (!job) {
        __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
        send_error(session->sock, "Out of memory");
        return;
    }
    memset(job, 0, sizeof(*job));
    job->all = 1;
    job->client_sock = session->sock;
    progress_socket_set(session->sock);
    send_progress_message("Unmounting all games...");

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t hb_tid;
    bool hb_ok = (pthread_create(&hb_tid, &at, unmount_heartbeat, job) == 0);
    if (!hb_ok) pthread_attr_destroy(&at);

    pthread_t w_tid;
    if (pthread_create(&w_tid, hb_ok ? NULL : &at, unmount_worker, job) != 0) {
        if (hb_ok) pthread_cancel(hb_tid);
        pthread_attr_destroy(&at);
        free(job);
        __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
        progress_socket_clear(session->sock);
        send_error(session->sock, "Failed to start unmount worker");
        return;
    }
    if (hb_ok) pthread_attr_destroy(&at);
}

void handle_unmount_game(client_session_t *session, const char *title_id) {
    if (!title_id || strlen(title_id) == 0) {
        send_error(session->sock, "No title ID provided");
        return;
    }
    
    // Validate title ID format
    if ((strncmp(title_id, "CUSA", 4) != 0 && 
         strncmp(title_id, "PPSA", 4) != 0) || 
        strlen(title_id) != 9) {
        send_error(session->sock, "Invalid title ID format");
        return;
    }

    // Same one-FS-op-at-a-time rule as mount — a concurrent unmount+mount
    // races on the same vnodes/registry rows.
    if (__atomic_exchange_n(&g_mount_running, 1, __ATOMIC_SEQ_CST)) {
        send_error(session->sock, "Mount/unmount already in progress");
        return;
    }

    unmount_job_t* job = (unmount_job_t*)malloc(sizeof(unmount_job_t));
    if (!job) {
        __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
        send_error(session->sock, "Out of memory");
        return;
    }
    memset(job, 0, sizeof(*job));
    snprintf(job->title_id, sizeof(job->title_id), "%s", title_id);
    job->client_sock = session->sock;

    // Immediate acknowledgement: the client hears from us within milliseconds.
    progress_socket_set(session->sock);
    send_progress_message("Starting unmount...");

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t hb_tid;
    bool hb_ok = (pthread_create(&hb_tid, &at, unmount_heartbeat, job) == 0);
    if (!hb_ok) pthread_attr_destroy(&at);

    pthread_t w_tid;
    if (pthread_create(&w_tid, hb_ok ? NULL : &at, unmount_worker, job) != 0) {
        if (hb_ok) pthread_cancel(hb_tid);
        pthread_attr_destroy(&at);
        free(job);
        __atomic_store_n(&g_mount_running, 0, __ATOMIC_SEQ_CST);
        progress_socket_clear(session->sock);
        send_error(session->sock, "Failed to start unmount worker");
        return;
    }
    if (hb_ok) pthread_attr_destroy(&at);
    // Session thread returns to the command loop immediately — the workers own
    // the response now (progress heartbeats + final OK).
}

// Fire-and-forget unregister: the home screen reads its icon list from the
// app.db registry (populated by AppInstallAll at mount time), NOT from the
// filesystem — deleting /user/app alone leaves a dead icon forever.
// sceAppInstUtilAppUnInstall is the only call that removes the registry row,
// but it can block ~10s while ShellCore commits, so it runs on its own
// detached thread: the unmount returns immediately and the icon disappears
// whenever the registry answers. The call itself still goes through
// wdg_fn_call so a faulting IPC is contained to one leaked worker.
typedef struct { char title_id[16]; } unreg_job_t;
static void* unregister_worker(void* arg) {
    unreg_job_t* j = (unreg_job_t*)arg;
    char *tid = (char*)malloc(16);
    if (!tid) { free(j); return NULL; }
    snprintf(tid, 16, "%s", j->title_id);
    free(j);
    if (!etahen_present()) {
        __atomic_add_fetch(&g_unreg_pending, 1, __ATOMIC_SEQ_CST);
        // Official daemon IPC: ShellCore removes the rows AND notifies the
        // UI itself — no renderer kill needed. Only when this fails do we
        // fall back to direct SQLite writes (which leave the UI unaware,
        // tracked via g_ui_dirty so the caller can refresh).
        int existed = appdb_title_exists(tid);
        int rc = -1;
        if (scb_appinst_init() == 0)
            rc = wdg_fn_call((void*)sceAppInstUtilAppUnInstall, (void*)tid,
                             NULL, NULL, NULL, 20000);
        if (rc != 0 && existed)
            g_ui_dirty = 1;
        if (rc != 0)
            appdb_direct_unregister(tid);
        free(tid);
        __atomic_sub_fetch(&g_unreg_pending, 1, __ATOMIC_SEQ_CST);
        return NULL;
    }
    wdg_fn_call((void*)sceAppInstUtilInitialize, NULL, NULL, NULL, NULL, 30000);
    int rc = wdg_fn_call((void*)sceAppInstUtilAppUnInstall, (void*)tid, NULL, NULL, NULL, 60000);
    if (rc != -2) free(tid);   // timeout → parked worker may still read it
    return NULL;
}
static void unregister_title_async(const char* title_id) {
    unreg_job_t* j = (unreg_job_t*)malloc(sizeof(*j));
    if (!j) return;
    snprintf(j->title_id, sizeof(j->title_id), "%s", title_id);
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    if (pthread_create(&tid, &at, unregister_worker, j) != 0) free(j);
    pthread_attr_destroy(&at);
}

// Full cleanup of one title — dump_installer order (v6.1.2 proven):
//   1. unmount the nullfs overlay first (AppUnInstall on a LIVE mount hangs),
//   2. kick off AppUnInstall in the background (removes the registry row →
//      the home-screen icon actually disappears),
//   3. delete /user/app/<TID> and /user/appmeta/<TID> recursively — clears
//      mount.lnk so our own game list is accurate right away.
// Every delete goes through guarded unlink/rmdir (busy vnode = one watchdog
// deadline, never a wedge). Returns 0 on success.
static int full_title_cleanup(const char *title_id, void (*progress)(const char *)) {
    char system_ex_app[PATH_MAX];
    char user_app_dir[PATH_MAX];
    char appmeta_dir[PATH_MAX];
    int rc = 0;

    snprintf(system_ex_app, sizeof(system_ex_app), "/system_ex/app/%s", title_id);
    snprintf(user_app_dir, sizeof(user_app_dir), "/user/app/%s", title_id);
    snprintf(appmeta_dir, sizeof(appmeta_dir), "/user/appmeta/%s", title_id);

    // 1) Unmount the stack FIRST — unionfs backport on top, nullfs below
    //    (each guarded: 5s normal + 5s forced per layer).
    if (progress) progress("Unmounting game data...");
    if (unmount_stack_guarded(system_ex_app) != 0)
        rc = -1;   // stayed busy (game running?) — keep going anyway
    usleep(100000); // 100ms

    // 1b) Image-backed mounts: release the image fs + virtual disk while
    //     mount.lnk / mount_img.lnk still exist to read.
    if (release_title_image(user_app_dir) && progress)
        progress("Released game image");

    // 2) Remove the registry row in the background — this is what actually
    //    takes the icon off the home screen (filesystem deletes alone don't).
    if (progress) progress("Removing game from home screen...");
    unregister_title_async(title_id);

    // 3) Delete the registration dirs (clears mount.lnk for our game list).
    if (progress) progress("Cleaning up game folders...");
    rmdir_recursive(user_app_dir);
    rmdir_recursive(appmeta_dir);

    if (progress) progress("Finalizing...");
    return rc;
}

// Helper: read a sysctl string value
static int sysctl_get_string(const char *name, char *buf, size_t buflen) {
    size_t len = buflen;
    if (sysctlbyname(name, buf, &len, NULL, 0) == 0) {
        buf[len < buflen ? len : buflen - 1] = '\0';
        return 0;
    }
    return -1;
}

// Helper: read a sysctl integer value
static int sysctl_get_int(const char *name, int *val) {
    size_t len = sizeof(int);
    return sysctlbyname(name, val, &len, NULL, 0);
}

// Helper: read a sysctl uint64 value
static int sysctl_get_uint64(const char *name, uint64_t *val) {
    size_t len = sizeof(uint64_t);
    return sysctlbyname(name, val, &len, NULL, 0);
}

// Numeric-MIB sysctl — sysctlbyname on PS5 lacks several hw.* names, but the
// numeric OIDs often still work. Falls back between them.
static int sysctl_mib_uint64(int mib0, int mib1, uint64_t *val) {
    int mib[2] = { mib0, mib1 };
    size_t len = sizeof(uint64_t);
    return sysctl(mib, 2, val, &len, NULL, 0);
}

// Cached direct-memory total — filled by whichever path reads it first
// (hw_info extern call is proven to work on-device).
static size_t g_direct_total_cache = 0;
static uint64_t g_physmem_cache = 0;   // populated by MEM_INFO page-table stats

// Cache static hardware info (never changes). We read it once at first call
// and serve the cached copy forever after — this avoids hitting the kernel
// APIs on every refresh.
static pthread_mutex_t g_hwinfo_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_hwinfo_response[4096];
static int  g_hwinfo_len = 0;
static int  g_hwinfo_valid = 0;

// Handle GET_HW_INFO - static info served from one-shot cache
void handle_get_hw_info(client_session_t *session) {
    pthread_mutex_lock(&g_hwinfo_lock);
    
    if (!g_hwinfo_valid) {
        char model_name[1024] = {0};
        char serial[1024] = {0};
        
        // One-time reads of static kernel hw info
        if (sceKernelGetHwModelName(model_name) != 0 || model_name[0] == '\0') {
            strcpy(model_name, "PlayStation 5");
        }
        if (sceKernelGetHwSerialNumber(serial) != 0 || serial[0] == '\0') {
            strcpy(serial, "N/A");
        }
        
        char hw_machine[256] = {0};
        char ostype[64] = {0};
        char osrelease[64] = {0};
        sysctl_get_string("hw.machine", hw_machine, sizeof(hw_machine));
        sysctl_get_string("kern.ostype", ostype, sizeof(ostype));
        sysctl_get_string("kern.osrelease", osrelease, sizeof(osrelease));

        // kern.osrelease on Orbis literally reports "0.0-prototype" — Sony
        // never bumped the FreeBSD version string. Show the real OS name +
        // firmware instead.
        {
            pthread_mutex_lock(&g_krpc_lock);
            uint32_t fw = kernel_get_fw_version();
            pthread_mutex_unlock(&g_krpc_lock);
            if (fw) {
                snprintf(ostype, sizeof(ostype), "Orbis OS");
                snprintf(osrelease, sizeof(osrelease), "%x.%02x",
                         (fw >> 24) & 0xFF, (fw >> 16) & 0xFF);
            }
        }
        
        int ncpu = 0;
        sysctl_get_int("hw.ncpu", &ncpu);
        
        // Physical RAM — try PS5-specific API first (ABI-agnostic wrapper),
        // then sysctl chain.
        uint64_t physmem = 0;
        {
            size_t dt = 0;
            if (wdg_avail_mem((void *)&sceKernelGetDirectMemorySize, &dt) == 0 && dt)
                physmem = dt;
        }
        if (physmem != 0) g_direct_total_cache = physmem;
        if (physmem == 0) sysctl_get_uint64("hw.physmem",  &physmem);
        if (physmem == 0) sysctl_get_uint64("hw.realmem",  &physmem);
        if (physmem == 0) sysctl_get_uint64("hw.usermem",  &physmem);
        if (physmem == 0) {
            int pagesize = 0;
            uint64_t page_count = 0;
            sysctl_get_int("hw.pagesize", &pagesize);
            if (sysctl_get_uint64("vm.stats.vm.v_page_count", &page_count) == 0 &&
                pagesize > 0 && page_count > 0) {
                physmem = page_count * (uint64_t)pagesize;
            }
        }
        // If every dynamic source failed, use the page-table value cached
        // by MEM_INFO (real physical RAM on this kernel).
        if (physmem == 0) physmem = g_physmem_cache;
        if (physmem == 0) physmem = g_direct_total_cache;
        
        g_hwinfo_len = snprintf(g_hwinfo_response, sizeof(g_hwinfo_response),
            "model=%s\n"
            "serial=%s\n"
            "has_wlan_bt=1\n"
            "has_optical_out=0\n"
            "hw_model=%s\n"
            "hw_machine=%s\n"
            "os=%s %s\n"
            "ncpu=%d\n"
            "physmem=%llu\n",
            model_name, serial, model_name, hw_machine,
            ostype, osrelease, ncpu, (unsigned long long)physmem);
        g_hwinfo_valid = 1;
    }
    
    // Copy out under lock
    char out[4096];
    int out_len = g_hwinfo_len;
    if (out_len > (int)sizeof(out)) out_len = (int)sizeof(out);
    memcpy(out, g_hwinfo_response, out_len);
    pthread_mutex_unlock(&g_hwinfo_lock);
    
    send_response(session->sock, RESP_DATA, out, out_len);
}

// Serialize sensor reads across concurrent client sessions to avoid
// hitting non-reentrant Sony kernel APIs from multiple threads.
static pthread_mutex_t g_sensor_lock = PTHREAD_MUTEX_INITIALIZER;

// Small short-lived cache (1 second) so rapid-fire polls don't hammer the APIs.
static struct {
    time_t last_read;
    int cpu_temp;
    int soc_temp;
    long cpu_freq_mhz;
    uint32_t power_mw;
    int valid;
} g_sensor_cache = {0};

// Handle GET_TEMPS - Uses verified Sony kernel APIs (new SDK 2026)
void handle_get_temps(client_session_t *session) {
    char response[1024];
    int off = 0;
    
    int cpu_temp = 0;
    int soc_temp = 0;
    long cpu_freq_mhz = 0;
    uint32_t power_mw = 0;
    
    pthread_mutex_lock(&g_sensor_lock);
    
    time_t now = time(NULL);
    if (g_sensor_cache.valid && (now - g_sensor_cache.last_read) < 1) {
        // Serve from cache - avoids hammering the kernel APIs
        cpu_temp     = g_sensor_cache.cpu_temp;
        soc_temp     = g_sensor_cache.soc_temp;
        cpu_freq_mhz = g_sensor_cache.cpu_freq_mhz;
        power_mw     = g_sensor_cache.power_mw;
    } else {
        // Fresh read. Only the APIs that appear in the official SDK sample.
        // Each call is watchdog-guarded: these are kernel/ICC IPC paths that
        // can stall in a payload process, and the shared sensor lock would
        // otherwise wedge every later request.
        int rc;
        
        rc = wdg_out_int((void *)&sceKernelGetCpuTemperature, &cpu_temp);
        if (rc != 0) cpu_temp = 0;
        
        // SocSensorTemperature(int sensor_id, int* out) — sensor 0
        rc = wdg_cpuusage_one((void *)&sceKernelGetSocSensorTemperature, 0, &soc_temp);
        if (rc != 0) soc_temp = 0;
        
        intptr_t freq_hz = wdg_fn_call64((void *)&sceKernelGetCpuFrequency,
                                         NULL, NULL, NULL, NULL, WDG_TIMEOUT_MS);
        cpu_freq_mhz = (freq_hz > 0 && freq_hz != INTPTR_MIN)
                     ? (long)freq_hz / (1000 * 1000) : 0;
        if (cpu_freq_mhz <= 0) {
            uint64_t tsc_freq = 0;
            if (sysctl_get_uint64("machdep.tsc_freq", &tsc_freq) == 0 && tsc_freq > 0) {
                cpu_freq_mhz = (long)(tsc_freq / 1000000ULL);
            }
        }
        
        // Power consumption API — call at most once every 5 seconds.
        // Separate tracker so the 1s sensor cache doesn't force a re-read of this API.
        // NOTE: sceKernelGetSocPowerConsumption fills a 0x70-byte block
        // (8 rails x {mW, mV, mA} as uint32 + aux words), NOT a single int —
        // it needs its own large buffer, never a shared 4-byte slot.
        static time_t last_power_read = 0;
        static uint32_t last_power_mw = 0;
        if ((now - last_power_read) >= 5) {
            static uint32_t pwbuf[32]; // 128 bytes > 0x70
            memset(pwbuf, 0, sizeof(pwbuf));
            int r = wdg_fn_call((void *)&sceKernelGetSocPowerConsumption,
                                pwbuf, NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
            if (r != -2) {
                // Rail mW words at buf[0], buf[3], ..., buf[21]; total = sum.
                uint64_t total = 0; int rails = 0;
                for (int k = 0; k < 8; k++) {
                    uint32_t mw = pwbuf[k * 3];
                    if (mw > 0 && mw < 500000) { total += mw; rails++; }
                }
                if (rails > 0 && total > 0 && total < 500000)
                    last_power_mw = (uint32_t)total;
            }
            last_power_read = now;
        }
        power_mw = last_power_mw;
        
        // Update cache
        g_sensor_cache.last_read    = now;
        g_sensor_cache.cpu_temp     = cpu_temp;
        g_sensor_cache.soc_temp     = soc_temp;
        g_sensor_cache.cpu_freq_mhz = cpu_freq_mhz;
        g_sensor_cache.power_mw     = power_mw;
        g_sensor_cache.valid        = 1;
    }
    
    pthread_mutex_unlock(&g_sensor_lock);
    
    // Real system load via getloadavg() (SDK v0.39+) - map 1/5/15-minute
    // load averages onto the per-core usage bars of the clients.
    double loads[3] = {0, 0, 0};
    int have_loads = (get_load_averages(loads) == 3);
    
    off += snprintf(response + off, sizeof(response) - off,
        "cpu_temp=%d\n"
        "soc_temp=%d\n"
        "cpu_freq_mhz=%ld\n"
        "soc_clock_mhz=0\n"
        "soc_power_mw=%u\n",
        cpu_temp,
        soc_temp,
        cpu_freq_mhz,
        power_mw);
    
    for (int i = 0; i < 8; i++) {
        // Show the 1/5/15m load on the first three bars, then the 1m load
        // (capped at 8.0 = 800%) on the rest; 0 when unavailable.
        double v = have_loads
            ? ((i == 0) ? loads[0] : (i == 1) ? loads[1] : (i == 2) ? loads[2] : loads[0])
            : 0.0;
        int pct = (int)(v * 100.0);
        if (pct < 0) pct = 0;
        if (pct > 800) pct = 800;
        off += snprintf(response + off, sizeof(response) - off,
            "cpu_usage_%d=%d\n", i, pct);
    }
    
    send_response(session->sock, RESP_DATA, response, off);
}

// Handle GET_EXTENDED_INFO - Get extended system information
void handle_get_extended_info(client_session_t *session) {
    char response[4096];
    int off = 0;
    
    // Resolve the extended kernel functions from the loaded kernel module
    resolve_extendedinfo_functions();
    
    // System/Firmware version — kernel_get_fw_version() reads the version
    // straight from kernel memory (kernel RPC), no Sony IPC to stall on.
    char fw_version[64] = "Unknown";
    char prospero_version[64] = "Unknown";
    {
        pthread_mutex_lock(&g_krpc_lock);
        uint32_t fw = kernel_get_fw_version();
        pthread_mutex_unlock(&g_krpc_lock);
        if (fw) {
            // Encoded BCD in the top half: 0x13600007 -> "13.60"
            snprintf(fw_version, sizeof(fw_version), "%x.%02x",
                     (fw >> 24) & 0xFF, (fw >> 16) & 0xFF);
        }
    }
    if (g_sceKernelGetSystemSwVersion && strcmp(fw_version, "Unknown") == 0)
        wdg_out_version((void *)g_sceKernelGetSystemSwVersion, fw_version, sizeof(fw_version));
    strcpy(prospero_version, fw_version);
    
    // Product info — product code/str are plain strings, not version structs.
    char product_code[64] = "Unknown";
    char product_str[128] = "PlayStation 5";
    int dbg_pc = -3, dbg_ps = -3;
    char pc_raw[64], ps_raw[64];
    memset(pc_raw, 0, sizeof(pc_raw)); memset(ps_raw, 0, sizeof(ps_raw));
    if (g_sceKernelGetProductCode) {
        dbg_pc = wdg_fn_call((void *)g_sceKernelGetProductCode, pc_raw,
                             (void *)sizeof(pc_raw), NULL, NULL, WDG_INFO_TIMEOUT_MS);
        // Try single-arg variant if the buffer stayed empty.
        int printable = 0;
        for (int p = 0; p < 64; p++) if (pc_raw[p] >= 0x20 && pc_raw[p] < 0x7f) printable++;
        if (!printable && dbg_pc != -2 && dbg_pc != WDG_RESULT_CRASHED) {
            memset(pc_raw, 0, sizeof(pc_raw));
            int r2 = wdg_fn_call((void *)g_sceKernelGetProductCode, pc_raw,
                                 NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
            dbg_pc = (dbg_pc * 1000) + r2;
        }
    }
    if (g_sceKernelGetProductStr)
        dbg_ps = wdg_fn_call((void *)g_sceKernelGetProductStr, ps_raw,
                             (void *)sizeof(ps_raw), NULL, NULL, WDG_INFO_TIMEOUT_MS);
    for (int p = 0; p < 48 && product_code[0] == 'U'; p++)
        if (pc_raw[p] >= 0x20 && pc_raw[p] < 0x7f) { snprintf(product_code, sizeof(product_code), "%.40s", pc_raw + p); break; }
    for (int p = 0; p < 48 && ps_raw[0]; p++)
        if (ps_raw[p] >= 0x20 && ps_raw[p] < 0x7f) { snprintf(product_str, sizeof(product_str), "%.80s", ps_raw + p); break; }
    
    // ICC Hardware info - Operating time
    uint64_t operating_time_sec = 0;
    int dbg_opt = -3;
    if (g_sceKernelIccGetPowerOperatingTime)
        dbg_opt = wdg_out_u64((void *)g_sceKernelIccGetPowerOperatingTime, &operating_time_sec);
    // Fallback: uptime since boot via kern.boottime (real value — the ICC
    // lifetime counter isn't populated in payload context).
    if (operating_time_sec == 0) {
        struct timeval bt;
        size_t bt_len = sizeof(bt);
        if (sysctlbyname("kern.boottime", &bt, &bt_len, NULL, 0) == 0 && bt.tv_sec > 0) {
            struct timeval now;
            gettimeofday(&now, NULL);
            if (now.tv_sec > bt.tv_sec)
                operating_time_sec = (uint64_t)(now.tv_sec - bt.tv_sec);
        }
    }
    
    // Boot/shutdown counts — verified ABI is int fn(uint64_t *out) returning
    // the packed pair in one u64 (ps5-hwinfo).
    uint32_t boot_count = 0, shutdown_count = 0;
    uint64_t bs_raw = 0;
    if (g_sceKernelIccGetPowerNumberOfBootShutdown) {
        if (wdg_out_u64((void *)g_sceKernelIccGetPowerNumberOfBootShutdown, &bs_raw) == 0) {
            // Elf-arsenal treats the whole u64 as one counter; if the low
            // word is zero the real layout is probably {pad, count} — pick
            // whichever half is nonzero.
            uint32_t lo = (uint32_t)(bs_raw & 0xFFFFFFFFu);
            uint32_t hi = (uint32_t)(bs_raw >> 32);
            boot_count     = lo;
            shutdown_count = hi;
            if (!boot_count && !hi) boot_count = (uint32_t)bs_raw;
            // Some FWs pack {pad, count} — the only nonzero half is the real
            // power-cycle counter, mirror it into boot_count for the UI.
            if (!boot_count && hi) boot_count = hi;
            if (!shutdown_count && lo) shutdown_count = lo;
        }
    }
    
    // Thermal alert
    int thermal_alert = 0;
    if (g_sceKernelIccGetThermalAlert)
        wdg_out_int((void *)g_sceKernelIccGetThermalAlert, &thermal_alert);
    
    // BD Drive state
    int bd_power_state = -1;
    if (g_sceKernelIccGetBDPowerState)
        wdg_out_int((void *)g_sceKernelIccGetBDPowerState, &bd_power_state);
    
    off += snprintf(response + off, sizeof(response) - off,
        "firmware_version=%s\n"
        "prospero_version=%s\n"
        "product_code=%s\n"
        "product_str=%s\n"
        "total_operating_time_sec=%llu\n"
        "total_operating_time_hours=%llu\n"
        "boot_count=%u\n"
        "shutdown_count=%u\n"
        "thermal_alert=%d\n"
        "bd_drive_power=%d\n"
        "dbg_pc=%d dbg_ps=%d dbg_opt=%d dbg_bs=%llu\n"
        "dbg_pc_raw=%02x%02x%02x%02x.%02x%02x%02x%02x\n"
        "dbg_ps_raw=%02x%02x%02x%02x.%02x%02x%02x%02x.%02x%02x%02x%02x\n"
        "dbg_ps_str=%.32s\n",
        fw_version,
        prospero_version,
        product_code,
        product_str,
        (unsigned long long)operating_time_sec,
        (unsigned long long)(operating_time_sec / 3600),
        boot_count,
        shutdown_count,
        thermal_alert,
        bd_power_state,
        dbg_pc, dbg_ps, dbg_opt, (unsigned long long)bs_raw,
        (unsigned char)pc_raw[0], (unsigned char)pc_raw[1], (unsigned char)pc_raw[2], (unsigned char)pc_raw[3],
        (unsigned char)pc_raw[8], (unsigned char)pc_raw[9], (unsigned char)pc_raw[10], (unsigned char)pc_raw[11],
        (unsigned char)ps_raw[0], (unsigned char)ps_raw[1], (unsigned char)ps_raw[2], (unsigned char)ps_raw[3],
        (unsigned char)ps_raw[8], (unsigned char)ps_raw[9], (unsigned char)ps_raw[10], (unsigned char)ps_raw[11],
        (unsigned char)ps_raw[16], (unsigned char)ps_raw[17], (unsigned char)ps_raw[18], (unsigned char)ps_raw[19],
        ps_raw);
    
    send_response(session->sock, RESP_DATA, response, off);
}

// ---- CPU usage via sceKernelGetCpuUsage -------------------------------
// Verified ABI (ps5-hwinfo): fills an array of proc_stats_t
//   { u32 pid; u32 tid; i64 user_sec; i64 user_usec; i64 sys_sec; i64 sys_usec }
// Per-core busy% is computed from the kernel's per-CPU idle threads
// (named "SceIdleCpuN"): busy% = 100 * (1 - idle_delta / wall_delta).
typedef struct { int64_t tv_sec, tv_usec; } orbis_tv_t;
typedef struct {
    uint32_t pid, tid;
    orbis_tv_t user, sys;
} cpu_proc_stat_t;   // 40 bytes

#define CPU_SAMPLE_MAX 3072
#define CPU_LANES 16

static cpu_proc_stat_t *g_cpu_prev = NULL;
static cpu_proc_stat_t *g_cpu_cur  = NULL;
static int32_t          g_cpu_prev_n = 0;
static struct timespec  g_cpu_prev_wall;
static uint32_t         g_idle_tid[CPU_LANES];
static int              g_idle_resolved = 0;
static char             g_idle_names[24][64];
static int              g_idle_names_n = 0;

static double cpu_stat_secs(const cpu_proc_stat_t *p) {
    return (double)(p->user.tv_sec + p->sys.tv_sec)
         + (double)(p->user.tv_usec + p->sys.tv_usec) / 1e6;
}

static int cpu_take_sample(cpu_proc_stat_t *buf, int32_t *count,
                           struct timespec *wall) {
    int32_t cap = CPU_SAMPLE_MAX;
    intptr_t r = wdg_fn_call64((void *)g_sceKernelGetCpuUsageList,
                               buf, &cap, NULL, NULL, WDG_INFO_TIMEOUT_MS);
    if (r != 0 || cap <= 0 || cap > CPU_SAMPLE_MAX) return -1;
    *count = cap;
    clock_gettime(CLOCK_MONOTONIC, wall);
    return 0;
}

static void cpu_resolve_idle(const cpu_proc_stat_t *buf, int32_t count) {
    char name[64];
    int found = 0;
    memset(g_idle_tid, 0, sizeof(g_idle_tid));
    // GetThreadName is a plain libkernel syscall (no ICC/mailbox IPC), so
    // call it directly — a per-thread watchdog spawn over ~1200 threads
    // would take seconds. Stop once every lane is mapped.
    int (*getname)(uint32_t, char*) = g_sceKernelGetThreadName;
    for (int32_t i = 0; i < count; i++) {
        int lane = -1;
        memset(name, 0, sizeof(name));
        if (getname(buf[i].tid, name) != 0)
            continue;
        int rv = !strcmp(name, "SceIdleCpuRv");
        // Catch anything idle-ish for diagnostics (kernel idle threads on
        // some FWs are named differently, e.g. "SceIdleThreadN").
        if (strstr(name, "Idle") || strstr(name, "idle") || strstr(name, "IDLE")) {
            if (g_idle_names_n < 24)
                snprintf(g_idle_names[g_idle_names_n++], 64, "%s", name);
        }
        if ((sscanf(name, "SceIdleCpu%d", &lane) == 1 ||
             sscanf(name, "SceIdleThread%d", &lane) == 1 ||
             sscanf(name, "SceIdle%d", &lane) == 1) &&
            lane >= 0 && lane < CPU_LANES && !g_idle_tid[lane]) {
            g_idle_tid[lane] = buf[i].tid;
            found++;
        } else if (rv && !g_idle_tid[13]) {
            g_idle_tid[13] = buf[i].tid;
            found++;
        }
        if (found >= CPU_LANES) break;
    }
    if (found) g_idle_resolved = 1;
}

void handle_get_cpu_usage(client_session_t *session) {
    static pthread_mutex_t cpuu_lock = PTHREAD_MUTEX_INITIALIZER;
    char response[640];
    int off = 0;
    int usage[CPU_LANES] = {0};
    int nlanes = 8;
    int dbg_rc = -9;
    int32_t cur_n = 0;
    struct timespec cur_wall = {0, 0};

    resolve_extendedinfo_functions();

    pthread_mutex_lock(&cpuu_lock);
    if (!g_cpu_prev) g_cpu_prev = malloc(CPU_SAMPLE_MAX * sizeof(*g_cpu_prev));
    if (!g_cpu_cur)  g_cpu_cur  = malloc(CPU_SAMPLE_MAX * sizeof(*g_cpu_cur));
    if (!g_cpu_prev || !g_cpu_cur) {
        pthread_mutex_unlock(&cpuu_lock);
        send_error(session->sock, "Out of memory");
        return;
    }

    if (!g_sceKernelGetCpuUsageList) {
        pthread_mutex_unlock(&cpuu_lock);
        send_error(session->sock, "CPU usage API unavailable");
        return;
    }

    dbg_rc = cpu_take_sample(g_cpu_cur, &cur_n, &cur_wall);
    if (dbg_rc == 0) {
        if (!g_idle_resolved && g_sceKernelGetThreadName)
            cpu_resolve_idle(g_cpu_cur, cur_n);

        if (g_cpu_prev_n > 0 && g_idle_resolved) {
            double wall = (double)(cur_wall.tv_sec - g_cpu_prev_wall.tv_sec)
                + (double)(cur_wall.tv_nsec - g_cpu_prev_wall.tv_nsec) / 1e9;
            if (wall > 0) {
                for (int lane = 0; lane < CPU_LANES; lane++) {
                    uint32_t tid = g_idle_tid[lane];
                    if (!tid) continue;
                    const cpu_proc_stat_t *pi = NULL, *ci = NULL;
                    for (int32_t i = 0; i < g_cpu_prev_n && !pi; i++)
                        if (g_cpu_prev[i].tid == tid) pi = &g_cpu_prev[i];
                    for (int32_t i = 0; i < cur_n && !ci; i++)
                        if (g_cpu_cur[i].tid == tid) ci = &g_cpu_cur[i];
                    if (!pi || !ci) continue;
                    double idle_d = cpu_stat_secs(ci) - cpu_stat_secs(pi);
                    double ratio = idle_d / wall;
                    if (ratio < 0) ratio = 0;
                    if (ratio > 1) ratio = 1;
                    usage[lane] = (int)((1.0 - ratio) * 100.0);
                }
            }
        }

        // rotate cur -> prev
        cpu_proc_stat_t *tmp = g_cpu_prev;
        g_cpu_prev = g_cpu_cur; g_cpu_cur = tmp;
        g_cpu_prev_n = cur_n;
        g_cpu_prev_wall = cur_wall;
    }
    pthread_mutex_unlock(&cpuu_lock);

    int total = 0, shown = 0;
    for (int i = 0; i < nlanes; i++) {
        if (g_idle_tid[i]) {
            total += usage[i];
            shown++;
        }
        off += snprintf(response + off, sizeof(response) - off,
            "core%d=%d\n", i, usage[i]);
    }
    off += snprintf(response + off, sizeof(response) - off,
        "average=%d\ndbg_rc=%d dbg_n=%d dbg_idle=%d\n",
        shown ? total / shown : 0, dbg_rc, (int)cur_n, g_idle_resolved);
    for (int i = 0; i < g_idle_names_n && off < (int)sizeof(response) - 80; i++)
        off += snprintf(response + off, sizeof(response) - off, "dbg_idle_name=%s\n", g_idle_names[i]);

    send_response(session->sock, RESP_DATA, response, off);
}

// Handle GET_MEMORY_INFO - Get detailed memory information
void handle_get_memory_info(client_session_t *session) {
    char response[3072];
    int off = 0;
    
    resolve_extendedinfo_functions();
    
    // Direct memory (main GDDR6). The real Orbis ABI may be
    // int fn(uint64_t *size) rather than size_t fn(void) — pass the extern
    // through the ABI-agnostic wrapper so both work.
    intptr_t dbg_dm[5] = {0}, dbg_am[5] = {0}, dbg_fx[5] = {0};
    intptr_t dbg_dms_r = INTPTR_MIN;
    size_t direct_total = 0;
    // u64 sceKernelGetDirectMemorySize(void) — direct return value.
    // Try extern import first, then the NID-resolved libkernel_sys export.
    dbg_dms_r = wdg_fn_call64((void *)&sceKernelGetDirectMemorySize,
                              NULL, NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
    if (dbg_dms_r == INTPTR_MIN || dbg_dms_r == 0) {
        if (g_sceKernelGetDirectMemorySizeReal)
            dbg_dms_r = wdg_fn_call64((void *)g_sceKernelGetDirectMemorySizeReal,
                                      NULL, NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
    }
    if (dbg_dms_r != INTPTR_MIN && dbg_dms_r > 0 &&
        !(dbg_dms_r >= 0x80000000 && dbg_dms_r <= 0x8002FFFF))
        direct_total = (size_t)dbg_dms_r;
    if (direct_total == 0) {
        uint64_t v = 0;
        if (sysctl_get_uint64("hw.physmem", &v) != 0)
            sysctl_get_uint64("hw.realmem", &v);
        direct_total = (size_t)v;
    }
    if (direct_total == 0)
        direct_total = g_direct_total_cache;
    else
        g_direct_total_cache = direct_total;
    size_t direct_available = 0;
    if (g_sceKernelAvailableDirectMemorySize)
        wdg_avail_dmem((void *)g_sceKernelAvailableDirectMemorySize,
                       &direct_available, dbg_am);
    
    // Flexible memory
    size_t flexible_available = 0;
    if (g_sceKernelAvailableFlexibleMemorySize)
        wdg_avail_mem_dbg((void *)g_sceKernelAvailableFlexibleMemorySize,
                          &flexible_available, dbg_fx);
    
    // System RAM via get_page_table_stats(vm=0, type=1) — the same source
    // ShellCore-style monitors use (ps5-hwinfo). type=1 is CPU/system RAM,
    // type=2 is GPU. Returns MB units.
    uint64_t physmem = 0, usermem = 0, freemem = 0;
    intptr_t dbg_pts[8] = {0};
    uint64_t cpu_pt_total = 0, cpu_pt_free = 0;
    uint64_t gpu_pt_total = 0, gpu_pt_free = 0;
    if (g_sceKernelGetPageTableStats) {
        static int s_pt_total[WDG_SCRATCH_SLOTS], s_pt_free[WDG_SCRATCH_SLOTS];
        static volatile unsigned s_pt_next = 0;
        unsigned i = __atomic_fetch_add(&s_pt_next, 1, __ATOMIC_SEQ_CST) % WDG_SCRATCH_SLOTS;
        // type=1 → CPU page-table pool (system RAM)
        s_pt_total[i] = s_pt_free[i] = 0;
        intptr_t r = wdg_fn_call64((void *)g_sceKernelGetPageTableStats,
                                   (void *)0, (void *)1, &s_pt_total[i], &s_pt_free[i],
                                   WDG_INFO_TIMEOUT_MS);
        dbg_pts[0] = r; dbg_pts[1] = s_pt_total[i]; dbg_pts[2] = s_pt_free[i];
        if (r == 0 && s_pt_total[i] > 0) {
            cpu_pt_total = (uint64_t)s_pt_total[i] * 1024ULL * 1024ULL;
            cpu_pt_free  = (uint64_t)s_pt_free[i]  * 1024ULL * 1024ULL;
        }
        // type=2 → GPU page-table pool
        s_pt_total[i] = s_pt_free[i] = 0;
        r = wdg_fn_call64((void *)g_sceKernelGetPageTableStats,
                          (void *)0, (void *)2, &s_pt_total[i], &s_pt_free[i],
                          WDG_INFO_TIMEOUT_MS);
        dbg_pts[3] = r; dbg_pts[4] = s_pt_total[i]; dbg_pts[5] = s_pt_free[i];
        if (r == 0 && s_pt_total[i] > 0) {
            gpu_pt_total = (uint64_t)s_pt_total[i] * 1024ULL * 1024ULL;
            gpu_pt_free  = (uint64_t)s_pt_free[i]  * 1024ULL * 1024ULL;
        }
        // The PS5 has unified GDDR6: CPU pool + GPU pool = physical total.
        // Both numbers come from the API — nothing hardcoded.
        physmem = cpu_pt_total + gpu_pt_total;
        freemem = cpu_pt_free + gpu_pt_free;
        usermem = cpu_pt_total;   // CPU pool = system-usable RAM
        g_physmem_cache = physmem;
    }
    // Configured flexible memory total (u64 return) — what the system is
    // allowed to hand out.
    // int fn(size_t *out) — it writes through the pointer, so calling it
    // with no argument faulted on address 0 on the first request of every run.
    intptr_t dbg_cfx = INTPTR_MIN;
    if (g_sceKernelConfiguredFlexibleMemorySize) {
        static size_t s_cfx;
        intptr_t r = wdg_fn_call64((void *)g_sceKernelConfiguredFlexibleMemorySize,
                                   &s_cfx, NULL, NULL, NULL, WDG_INFO_TIMEOUT_MS);
        if (r == 0) dbg_cfx = (intptr_t)s_cfx;
        if (dbg_cfx > 0 && physmem == 0)
            physmem = (uint64_t)dbg_cfx;
    }
    // sysctl fallbacks — ps5-hwinfo gets total RAM from
    // vm.stats.vm.v_page_count * hw.pagesize on this kernel.
    uint64_t v_page_count = 0, v_free_count = 0, pagesize = 0;
    int ps = 0;
    int rc_ps = sysctl_get_int("hw.pagesize", &ps);
    pagesize = (uint64_t)ps;
    int rc_vpc = sysctl_get_uint64("vm.stats.vm.v_page_count", &v_page_count);
    if (physmem == 0 && rc_vpc == 0 && v_page_count > 0 && pagesize > 0)
        physmem = v_page_count * pagesize;
    int rc_phys = -1, rc_user = -1;
    if (physmem == 0) {
        rc_phys = sysctl_get_uint64("hw.physmem", &physmem);
        if (rc_phys != 0) rc_phys = sysctl_mib_uint64(6, 5, &physmem);
        rc_user = sysctl_get_uint64("hw.usermem", &usermem);
        if (rc_user != 0) rc_user = sysctl_mib_uint64(6, 6, &usermem);
    }
    int rc_free = sysctl_get_uint64("vm.stats.vm.v_free_count", &v_free_count);
    uint64_t v_wire0 = 0, v_wire10 = 0;
    int rc_wire0  = sysctl_get_uint64("vm.stats.vm0.v_wire_count",  &v_wire0);
    int rc_wire10 = sysctl_get_uint64("vm.stats.vm10.v_wire_count", &v_wire10);
    if (rc_free == 0 && pagesize > 0) {
        freemem = v_free_count * pagesize;
    }
    
    static uint64_t s_authid;   // debug field only: read from the kernel once
    if (!s_authid) s_authid = kernel_get_ucred_authid(getpid());
    uint64_t dbg_authid = s_authid;
    // In payload context there is no game "direct memory" budget — the
    // page-table CPU pool IS the real system RAM view. Report it through
    // the direct_* fields too so the UI bar shows real usage.
    size_t disp_total = direct_total ? direct_total : (size_t)physmem;
    size_t disp_free  = (size_t)freemem;
    size_t disp_used  = disp_total > disp_free ? disp_total - disp_free : 0;
    int disp_pct = disp_total ? (int)((disp_used * 100) / disp_total) : 0;
    off += snprintf(response + off, sizeof(response) - off,
        "direct_total=%zu\n"
        "direct_available=%zu\n"
        "direct_used=%zu\n"
        "direct_used_percent=%d\n"
        "flexible_available=%zu\n"
        "physical_total=%llu\n"
        "user_memory=%llu\n"
        "free_memory=%llu\n"
        "cpu_pool_total=%llu\n"
        "cpu_pool_free=%llu\n"
        "gpu_pool_total=%llu\n"
        "gpu_pool_free=%llu\n"
        "dbg_physmem_rc=%d dbg_usermem_rc=%d dbg_ps_rc=%d dbg_free_rc=%d dbg_vfree=%llu\n"
        "dbg_vpc=%lld,%llu dbg_wire=%d,%d,%llu,%llu\n"
        "dbg_ptrs=%p,%p,%p,%p dbg_authid=%llx dbg_dms_r=%lld\n"
        "dbg_pts=%lld,%lld,%lld,%lld,%lld,%lld dbg_cfx=%lld\n"
        "dbg_dm=%lld,%lld,%lld,%lld,%lld\n"
        "dbg_am=%lld,%lld,%lld,%lld,%lld\n"
        "dbg_fx=%lld,%lld,%lld,%lld,%lld\n",
        disp_total,
        disp_free,
        disp_used,
        disp_pct,
        flexible_available,
        (unsigned long long)physmem,
        (unsigned long long)usermem,
        (unsigned long long)freemem,
        (unsigned long long)cpu_pt_total,
        (unsigned long long)cpu_pt_free,
        (unsigned long long)gpu_pt_total,
        (unsigned long long)gpu_pt_free,
        rc_phys, rc_user, rc_ps, rc_free,
        (unsigned long long)v_free_count,
        (long long)rc_vpc, (unsigned long long)v_page_count,
        rc_wire0, rc_wire10,
        (unsigned long long)v_wire0, (unsigned long long)v_wire10,
        (void*)g_sceKernelGetDirectMemorySizeReal,
        (void*)g_sceKernelAvailableDirectMemorySize,
        (void*)g_sceKernelAvailableFlexibleMemorySize,
        (void*)g_sceKernelGetCpuUsageList,
        (unsigned long long)dbg_authid, (long long)dbg_dms_r,
        (long long)dbg_pts[0], (long long)dbg_pts[1], (long long)dbg_pts[2],
        (long long)dbg_pts[3], (long long)dbg_pts[4], (long long)dbg_pts[5],
        (long long)dbg_cfx,
        (long long)dbg_dm[0], (long long)dbg_dm[1], (long long)dbg_dm[2],
        (long long)dbg_dm[3], (long long)dbg_dm[4],
        (long long)dbg_am[0], (long long)dbg_am[1], (long long)dbg_am[2],
        (long long)dbg_am[3], (long long)dbg_am[4],
        (long long)dbg_fx[0], (long long)dbg_fx[1], (long long)dbg_fx[2],
        (long long)dbg_fx[3], (long long)dbg_fx[4]);

    // Numeric sysctl MIB scan — sysctlbyname() on this kernel lacks most
    // hw.*/vm.* names, but numeric OIDs may still be wired. Scan CTL_HW (6)
    // and CTL_VM (2) subnodes and report which ones return sane data.
    off += snprintf(response + off, sizeof(response) - off, "dbg_scan=");
    for (int top = 2; top <= 6; top += 4) {          /* CTL_VM=2, CTL_HW=6 */
        for (int sub = 0; sub < 32; sub++) {
            int mib[2] = { top, sub };
            uint64_t buf[8]; size_t len = sizeof(buf);
            memset(buf, 0, sizeof(buf));
            if (sysctl(mib, 2, buf, &len, NULL, 0) == 0 && len > 0) {
                off += snprintf(response + off, sizeof(response) - off,
                    "%d.%d=%llx(%zu);", top, sub,
                    (unsigned long long)buf[0], len);
                if (off > (int)sizeof(response) - 200) break;
            }
        }
    }
    off += snprintf(response + off, sizeof(response) - off, "\n");

    send_response(session->sock, RESP_DATA, response, off);
}

// Module info structure (simplified)
typedef struct {
    char name[256];
    uint64_t base_addr;
    uint64_t size;
} simple_module_info_t;

// Handle GET_MODULE_LIST - Get list of loaded modules
void handle_get_module_list(client_session_t *session) {
    char *response = malloc(32768);
    if (!response) {
        send_error(session->sock, "Out of memory");
        return;
    }
    
    int off = 0;
    off += snprintf(response + off, 32768 - off, "modules=[\n");
    
    resolve_extendedinfo_functions();
    
    // Try to get module list
    uint32_t handles[256];
    size_t actual_count = 0;
    
    int list_rc = -3;
    if (g_sceKernelGetModuleList)
        list_rc = wdg_module_list((void *)g_sceKernelGetModuleList, handles, 256, &actual_count);
    size_t sce_count = actual_count;  // handles[] is only valid up to this
    // Payload processes only register their own eboot in the dynlib module
    // list — sceKernelGetModuleList legitimately returns count=1. To show
    // which system libraries are actually mapped, probe known basenames via
    // kernel_dynlib_handle (returns a handle only if the module is loaded).
    intptr_t dbg_mil[4] = {0};
    if (actual_count <= 1) {
        static const char *known_libs[] = {
            "libkernel_sys.sprx", "libkernel_web.sprx", "libkernel.sprx",
            "libSceLibcInternal.sprx", "libSceNet.sprx", "libSceNetCtl.sprx",
            "libSceSysmodule.sprx", "libSceUserService.sprx",
            "libSceVideoOut.sprx", "libSceGnmDriver.so",
            "libScePad.sprx", "libSceAudioOut.sprx",
            "libSceAppInstUtil.sprx", "libSceSystemService.sprx",
            "libSceHttp.sprx", "libSceSsl.sprx",
            "libSceRegMgr.sprx", "libSceFreeType.sprx",
            "libSceJson2.sprx", "libSceDbg.sprx",
            "libSceGameLiveStreaming.sprx", "libScePngDec.sprx",
            NULL
        };
        int added = 0;
        for (int k = 0; known_libs[k] && off < 30000; k++) {
            uint32_t hmod = 0;
            if (krpc_dynlib_handle(getpid(), known_libs[k], &hmod) == 0 && hmod) {
                off += snprintf(response + off, 32768 - off,
                    "  {\"id\":%u,\"name\":\"%s\",\"loaded\":1},\n", hmod, known_libs[k]);
                added++;
            }
        }
        if (added) actual_count += added;
    }
    if (list_rc == 0) {
        int timeouts = 0;
        for (size_t i = 0; i < sce_count && i < 256 && off < 30000 && timeouts < 3; i++) {
            char info_buf[512] = {0};
            int r = g_sceKernelGetModuleInfo
                ? wdg_module_info((void *)g_sceKernelGetModuleInfo, handles[i], info_buf, sizeof(info_buf))
                : -3;
            if (r == -2) { timeouts++; continue; }
            if (r == 0) {
                // SceKernelModuleInfo: size_t size @0, char name[256] @8,
                // then handle/segment descriptors. Skip all-zero entries.
                char *name = info_buf + 8;
                name[255] = '\0';
                if (name[0] != '\0') {
                    off += snprintf(response + off, 32768 - off,
                        "  {\"id\":%u,\"name\":\"%s\"},\n", handles[i], name);
                }
            }
        }
    } else {
        // Fallback: scan /system/common/lib and /system/priv/lib
        const char *lib_paths[] = {
            "/system/common/lib",
            "/system/priv/lib",
            "/system/sys/lib",
            NULL
        };
        
        for (int p = 0; lib_paths[p] && off < 30000; p++) {
            DIR *d = opendir(lib_paths[p]);
            if (d) {
                struct dirent *e;
                while ((e = readdir(d)) && off < 30000) {
                    if (strstr(e->d_name, ".sprx") || strstr(e->d_name, ".so")) {
                        off += snprintf(response + off, 32768 - off,
                            "  {\"id\":0,\"name\":\"%s\",\"path\":\"%s\"},\n",
                            e->d_name, lib_paths[p]);
                    }
                }
                closedir(d);
            }
        }
    }
    
    // Remove trailing comma and close array
    if (off > 2 && response[off-2] == ',') {
        off -= 2;
        off += snprintf(response + off, 32768 - off, "\n");
    }
    off += snprintf(response + off, 32768 - off, "]\n");
    off += snprintf(response + off, 32768 - off, "count=%zu\n", actual_count);
    off += snprintf(response + off, 32768 - off, "dbg_list_rc=%d dbg_list_ptr=%p dbg_info_ptr=%p dbg_mil=%lld,%lld,%lld,%lld dbg_mil_ptr=%p\n",
                    list_rc, (void*)g_sceKernelGetModuleList, (void*)g_sceKernelGetModuleInfo,
                    (long long)dbg_mil[0], (long long)dbg_mil[1],
                    (long long)dbg_mil[2], (long long)dbg_mil[3],
                    (void*)g_get_module_info_list);
    
    send_response(session->sock, RESP_DATA, response, off);
    free(response);
}

// Handle GET_POWER_INFO - Get power/uptime and real power consumption
void handle_get_power_info(client_session_t *session) {
    char response[1024];
    int off = 0;
    
    // Get uptime via kern.boottime
    struct timeval boottime;
    size_t bt_len = sizeof(boottime);
    uint64_t uptime_sec = 0;
    int bt_rc = sysctlbyname("kern.boottime", &boottime, &bt_len, NULL, 0);
    
    if (bt_rc == 0 && boottime.tv_sec > 0) {
        struct timeval now;
        gettimeofday(&now, NULL);
        if (now.tv_sec > boottime.tv_sec) {
            uptime_sec = (uint64_t)(now.tv_sec - boottime.tv_sec);
        }
    }
    
    // Fallback: use clock() or time-based estimate
    if (uptime_sec == 0) {
        // Simple fallback using time(NULL) - epoch seconds
        // Not real uptime but at least non-zero
        uptime_sec = 0;  // Leave as 0 if we can't determine
    }
    
    uint64_t hours = uptime_sec / 3600;
    uint64_t minutes = (uptime_sec % 3600) / 60;
    
    // Use uptime only (safe) - no Sony kernel calls
    off += snprintf(response + off, sizeof(response) - off,
        "operating_time_sec=%llu\n"
        "operating_time_hours=%llu\n"
        "operating_time_minutes=%llu\n"
        "boot_count=0\n"
        "power_consumption_mw=0\n",
        (unsigned long long)uptime_sec,
        (unsigned long long)hours,
        (unsigned long long)minutes);
    
    send_response(session->sock, RESP_DATA, response, off);
}

// Handle GET_RUNNING_APPS - Get list of running applications
void handle_get_running_apps(client_session_t *session) {
    char *response = malloc(16384);
    if (!response) {
        send_error(session->sock, "Out of memory");
        return;
    }
    
    int off = 0;
    
    // Scan /mnt/sandbox for running apps
    DIR *d = opendir("/mnt/sandbox");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && off < 15000) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            
            // Extract title ID from sandbox name (format: PPSA12345_000 or CUSA12345_000)
            char title_id[16] = "";
            if ((strncmp(e->d_name, "PPSA", 4) == 0 || strncmp(e->d_name, "CUSA", 4) == 0) &&
                strlen(e->d_name) >= 9) {
                strncpy(title_id, e->d_name, 9);
                title_id[9] = '\0';
            } else {
                continue;
            }

            // a closed game can leave its directory behind, without app0
            char root[PATH_MAX];
            snprintf(root, sizeof(root), "/mnt/sandbox/%s", e->d_name);
            if (!sbx_alive(root))
                continue;

            // Format: pid=X|name=Y|title_id=Z|app_id=W
            off += snprintf(response + off, 16384 - off,
                "pid=0|name=%s|title_id=%s|app_id=0\n", e->d_name, title_id);
        }
        closedir(d);
    }
    
    if (off == 0) {
        strcpy(response, "No apps running\n");
        off = strlen(response);
    }
    
    send_response(session->sock, RESP_DATA, response, off);
    free(response);
}

// Handle KILL_APP - Kill a running application
void handle_kill_app(client_session_t *session, const char *title_id) {
    if (!title_id || strlen(title_id) == 0) {
        send_error(session->sock, "No title ID provided");
        return;
    }
    
    // Placeholder - actual app killing requires SceSystemService calls
    char msg[128];
    snprintf(msg, sizeof(msg), "Kill not implemented for %s", title_id);
    send_error(session->sock, msg);
}

// Handle LAUNCH_BROWSER - Open the PS5 browser
void handle_launch_browser(client_session_t *session, const char *url) {
    // Placeholder
    send_error(session->sock, "Browser launch not implemented");
}

// ============================================================================
// SHELL TERMINAL
// ============================================================================

void handle_shell_open(client_session_t *session) {
    if (session->shell_active) {
        send_error(session->sock, "Shell already active");
        return;
    }
    
    // Initialize shell state
    session->shell_active = true;
    strcpy(session->shell_cwd, "/data");
    session->shell_pipe = NULL;
    session->shell_pid = 0;
    
    send_ok(session->sock, "Shell session opened");
}

// Built-in ls command
void builtin_ls(client_session_t *session, const char *path) {
    const char *target = (path && strlen(path) > 0) ? path : session->shell_cwd;
    
    DIR *dir = opendir(target);
    if (!dir) {
        send_error(session->sock, "Cannot open directory");
        return;
    }
    
    struct dirent *entry;
    char output[256];
    
    while ((entry = readdir(dir)) != NULL) {
        snprintf(output, sizeof(output), "%s\n", entry->d_name);
        
        uint8_t resp = RESP_DATA;
        uint32_t data_len = strlen(output);
        send(session->sock, &resp, 1, 0);
        send(session->sock, &data_len, 4, 0);
        send(session->sock, output, data_len, 0);
    }
    
    closedir(dir);
    send_ok(session->sock, "");
}

// Built-in pwd command
void builtin_pwd(client_session_t *session) {
    char output[MAX_PATH + 1];
    snprintf(output, sizeof(output), "%s\n", session->shell_cwd);
    
    uint8_t resp = RESP_DATA;
    uint32_t data_len = strlen(output);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, output, data_len, 0);
    
    send_ok(session->sock, "");
}

// Resolve ".." and "." components in a path in-place
static void resolve_path(char *path) {
    char *parts[128];
    int depth = 0;
    char tmp[MAX_PATH];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    
    char *token = strtok(tmp, "/");
    while (token) {
        if (strcmp(token, "..") == 0) {
            if (depth > 0) depth--;
        } else if (strcmp(token, ".") != 0 && strlen(token) > 0) {
            parts[depth++] = token;
        }
        token = strtok(NULL, "/");
    }
    
    // Rebuild path
    path[0] = '\0';
    for (int i = 0; i < depth; i++) {
        strcat(path, "/");
        strcat(path, parts[i]);
    }
    if (path[0] == '\0') {
        strcpy(path, "/");
    }
}

// Built-in cd command
void builtin_cd(client_session_t *session, const char *path) {
    char new_path[MAX_PATH];
    
    if (!path || strlen(path) == 0 || strcmp(path, "~") == 0) {
        strcpy(new_path, "/data");
    } else if (path[0] == '/') {
        strncpy(new_path, path, sizeof(new_path) - 1);
        new_path[sizeof(new_path) - 1] = '\0';
    } else {
        snprintf(new_path, sizeof(new_path), "%s/%s", session->shell_cwd, path);
    }
    
    // Resolve ".." and "." components
    resolve_path(new_path);
    
    // Check if directory exists
    DIR *dir = opendir(new_path);
    if (!dir) {
        send_error(session->sock, "Directory not found");
        return;
    }
    closedir(dir);
    
    // Update current directory (safe copy with bounds check)
    strncpy(session->shell_cwd, new_path, sizeof(session->shell_cwd) - 1);
    session->shell_cwd[sizeof(session->shell_cwd) - 1] = '\0';
    send_ok(session->sock, "");
}

// Built-in cat command
void builtin_cat(client_session_t *session, const char *path) {
    if (!path || strlen(path) == 0) {
        send_error(session->sock, "Usage: cat <file>");
        return;
    }
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    FILE *fp = fopen(full_path, "r");
    if (!fp) {
        send_error(session->sock, "Cannot open file");
        return;
    }
    
    char buffer[4096];
    size_t total_sent = 0;
    
    while (fgets(buffer, sizeof(buffer), fp) != NULL) {
        size_t len = strlen(buffer);
        if (len > 0) {
            uint8_t resp = RESP_DATA;
            uint32_t data_len = len;
            send(session->sock, &resp, 1, 0);
            send(session->sock, &data_len, 4, 0);
            send(session->sock, buffer, data_len, 0);
            
            total_sent += len;
            if (total_sent > 1024 * 1024) break; // Max 1MB
        }
    }
    
    fclose(fp);
    send_ok(session->sock, "");
}

// Built-in mkdir command
void builtin_mkdir(client_session_t *session, const char *path) {
    if (!path || strlen(path) == 0) {
        send_error(session->sock, "Usage: mkdir <directory>");
        return;
    }
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    if (mkdir(full_path, 0777) == 0) {
        send_ok(session->sock, "Directory created");
    } else {
        send_error(session->sock, "Failed to create directory");
    }
}

// Built-in rm command
void builtin_rm(client_session_t *session, const char *path) {
    if (!path || strlen(path) == 0) {
        send_error(session->sock, "Usage: rm <file>");
        return;
    }
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    if (unlink(full_path) == 0) {
        send_ok(session->sock, "File deleted");
    } else {
        send_error(session->sock, "Failed to delete file");
    }
}

// Built-in rmdir command
void builtin_rmdir(client_session_t *session, const char *path) {
    if (!path || strlen(path) == 0) {
        send_error(session->sock, "Usage: rmdir <directory>");
        return;
    }
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    if (rmdir(full_path) == 0) {
        send_ok(session->sock, "Directory deleted");
    } else {
        send_error(session->sock, "Failed to delete directory");
    }
}

// Built-in touch command
void builtin_touch(client_session_t *session, const char *path) {
    if (!path || strlen(path) == 0) {
        send_error(session->sock, "Usage: touch <file>");
        return;
    }
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    FILE *fp = fopen(full_path, "a");
    if (fp) {
        fclose(fp);
        send_ok(session->sock, "File created/updated");
    } else {
        send_error(session->sock, "Failed to create file");
    }
}

// Built-in echo command
void builtin_echo(client_session_t *session, const char *text) {
    if (!text) text = "";
    
    char output[MAX_PATH + 2];
    snprintf(output, sizeof(output), "%s\n", text);
    
    uint8_t resp = RESP_DATA;
    uint32_t data_len = strlen(output);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, output, data_len, 0);
    send_ok(session->sock, "");
}

// Built-in cp command
void builtin_cp(client_session_t *session, const char *args) {
    if (!args || strlen(args) == 0) {
        send_error(session->sock, "Usage: cp <source> <destination>");
        return;
    }
    
    char args_copy[MAX_PATH * 2];
    strncpy(args_copy, args, sizeof(args_copy) - 1);
    
    char *src = strtok(args_copy, " \t");
    char *dst = strtok(NULL, " \t\n");
    
    if (!src || !dst) {
        send_error(session->sock, "Usage: cp <source> <destination>");
        return;
    }
    
    char src_path[MAX_PATH], dst_path[MAX_PATH];
    if (src[0] == '/') strcpy(src_path, src);
    else snprintf(src_path, sizeof(src_path), "%s/%s", session->shell_cwd, src);
    
    if (dst[0] == '/') strcpy(dst_path, dst);
    else snprintf(dst_path, sizeof(dst_path), "%s/%s", session->shell_cwd, dst);
    
    FILE *src_fp = fopen(src_path, "rb");
    if (!src_fp) {
        send_error(session->sock, "Cannot open source file");
        return;
    }
    
    FILE *dst_fp = fopen(dst_path, "wb");
    if (!dst_fp) {
        fclose(src_fp);
        send_error(session->sock, "Cannot create destination file");
        return;
    }
    
    char buffer[8192];
    size_t bytes;
    while ((bytes = fread(buffer, 1, sizeof(buffer), src_fp)) > 0) {
        fwrite(buffer, 1, bytes, dst_fp);
    }
    
    fclose(src_fp);
    fclose(dst_fp);
    send_ok(session->sock, "File copied");
}

// Built-in mv command
void builtin_mv(client_session_t *session, const char *args) {
    if (!args || strlen(args) == 0) {
        send_error(session->sock, "Usage: mv <source> <destination>");
        return;
    }
    
    char args_copy[MAX_PATH * 2];
    strncpy(args_copy, args, sizeof(args_copy) - 1);
    
    char *src = strtok(args_copy, " \t");
    char *dst = strtok(NULL, " \t\n");
    
    if (!src || !dst) {
        send_error(session->sock, "Usage: mv <source> <destination>");
        return;
    }
    
    char src_path[MAX_PATH], dst_path[MAX_PATH];
    if (src[0] == '/') strcpy(src_path, src);
    else snprintf(src_path, sizeof(src_path), "%s/%s", session->shell_cwd, src);
    
    if (dst[0] == '/') strcpy(dst_path, dst);
    else snprintf(dst_path, sizeof(dst_path), "%s/%s", session->shell_cwd, dst);
    
    if (rename(src_path, dst_path) == 0) {
        send_ok(session->sock, "File moved/renamed");
    } else {
        send_error(session->sock, "Failed to move file");
    }
}

// Built-in stat command
void builtin_stat(client_session_t *session, const char *path) {
    if (!path || strlen(path) == 0) {
        send_error(session->sock, "Usage: stat <file>");
        return;
    }
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    struct stat st;
    if (stat(full_path, &st) != 0) {
        send_error(session->sock, "Cannot stat file");
        return;
    }
    
    char output[512];
    snprintf(output, sizeof(output),
        "File: %s\n"
        "Size: %lld bytes\n"
        "Type: %s\n"
        "Permissions: %o\n",
        path,
        (long long)st.st_size,
        S_ISDIR(st.st_mode) ? "Directory" : S_ISREG(st.st_mode) ? "Regular file" : "Other",
        st.st_mode & 0777);
    
    uint8_t resp = RESP_DATA;
    uint32_t data_len = strlen(output);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, output, data_len, 0);
    send_ok(session->sock, "");
}

// Built-in chmod command
void builtin_chmod(client_session_t *session, const char *args) {
    if (!args || strlen(args) == 0) {
        send_error(session->sock, "Usage: chmod <mode> <file>");
        return;
    }
    
    char args_copy[MAX_PATH];
    strncpy(args_copy, args, sizeof(args_copy) - 1);
    
    char *mode_str = strtok(args_copy, " \t");
    char *path = strtok(NULL, " \t\n");
    
    if (!mode_str || !path) {
        send_error(session->sock, "Usage: chmod <mode> <file>");
        return;
    }
    
    int mode = strtol(mode_str, NULL, 8);
    
    char full_path[MAX_PATH];
    if (path[0] == '/') {
        strcpy(full_path, path);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", session->shell_cwd, path);
    }
    
    if (chmod(full_path, mode) == 0) {
        send_ok(session->sock, "Permissions changed");
    } else {
        send_error(session->sock, "Failed to change permissions");
    }
}

// Built-in df command - dump raw statfs for every candidate mount plus the
// disk GEOM/GPT globals so we can derive the Settings-matching formula.
void builtin_df(client_session_t *session) {
    static const char *mounts[] = {
        "/", "/user", "/system", "/system_ex", "/system_data", "/system_tmp",
        "/preinst", "/preinst2", "/update", "/safemode", "/minvsn_update",
        "/eap_user_vsh", "/data", "/system_data/eap/rodata",
        "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3", "/hostapp",
        // candidate BFS zone/zone-bind points inside /user — the hidden
        // system zone, if it is a real mount, shows DIFFERENT counters here
        "/user/system", "/user/app", "/user/data", "/user/home",
        "/user/savedata", "/user/trophy", "/user/trophy2", "/user/common",
        "/user/priv", "/user/download", "/user/av_contents", "/user/patch",
        "/user/lost+found", "/original_user"
    };

    if (g_probe_state == 0) gpt_probe_start_async();
    else if (g_probe_state == 1) disk_gpt_probe();

    char output[4096];
    int off = snprintf(output, sizeof(output),
        "mount|bsize|blocks|bfree|bavail|total_B|free_B|avail_B|resv_B\n");
    for (size_t i = 0; i < sizeof(mounts) / sizeof(mounts[0]); i++) {
        struct statfs sf;
        if (statfs(mounts[i], &sf) != 0) continue;
        uint64_t blksz  = sf.f_bsize;
        uint64_t total  = (uint64_t)sf.f_blocks * blksz;
        uint64_t bfree  = (uint64_t)sf.f_bfree  * blksz;
        uint64_t bavail = (uint64_t)sf.f_bavail * blksz;
        off += snprintf(output + off, sizeof(output) - off,
            "%s|%llu|%llu|%llu|%llu|%llu|%llu|%llu|%llu\n",
            mounts[i],
            (unsigned long long)blksz,
            (unsigned long long)(uint64_t)sf.f_blocks,
            (unsigned long long)(uint64_t)sf.f_bfree,
            (unsigned long long)(uint64_t)sf.f_bavail,
            (unsigned long long)total,
            (unsigned long long)bfree,
            (unsigned long long)bavail,
            (unsigned long long)(bfree > bavail ? bfree - bavail : 0));
    }
    off += snprintf(output + off, sizeof(output) - off,
        "gpt_media=%llu\ngpt_non_user_parts=%llu\ngpt_overhang=%llu\n"
        "gpt_state=%d\ngpt_dbg=%s\n",
        (unsigned long long)g_media_bytes,
        (unsigned long long)g_non_user_parts,
        (unsigned long long)g_disk_overhang,
        g_disk_media,
        g_disk_dbg);

    uint8_t resp = RESP_DATA;
    uint32_t data_len = strlen(output);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, output, data_len, 0);
    send_ok(session->sock, "");
}

// Built-in geom command - raw kern.geom.conftxt dump (every provider,
// mediasize, sectorsize) plus disk totals for the internal SSD.
void builtin_geom(client_session_t *session) {
    size_t sz = 0;
    if (sysctlbyname("kern.geom.conftxt", NULL, &sz, NULL, 0) != 0 ||
        sz < 64 || sz > (1u << 20)) {
        send_error(session->sock, "geom conftxt unavailable");
        return;
    }
    char *txt = malloc(sz + 1);
    if (!txt) {
        send_error(session->sock, "no memory");
        return;
    }
    if (sysctlbyname("kern.geom.conftxt", txt, &sz, NULL, 0) != 0) {
        free(txt);
        send_error(session->sock, "conftxt read failed");
        return;
    }
    txt[sz] = 0;
    uint8_t resp = RESP_DATA;
    uint32_t data_len = sz;
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, txt, data_len, 0);
    free(txt);
    send_ok(session->sock, "");
}

// Built-in mnt command - dump getmntinfo() entries: every mounted filesystem
// with its statfs block accounting. Reveals mounts a hardcoded list misses.
void builtin_mnt(client_session_t *session) {
    struct statfs *mnts = NULL;
    int n = getmntinfo(&mnts, MNT_NOWAIT);
    if (n <= 0 || !mnts) {
        send_error(session->sock, "getmntinfo failed");
        return;
    }
    char *output = malloc((size_t)n * 320 + 64);
    if (!output) {
        send_error(session->sock, "no memory");
        return;
    }
    int off = snprintf(output, 64, "mnton|fstype|f_from|flags|bsize|blocks|bfree|bavail\n");
    for (int i = 0; i < n; i++) {
        off += snprintf(output + off, (size_t)n * 320 + 64 - off,
            "%s|%s|%s|0x%lx|%llu|%llu|%llu|%lld\n",
            mnts[i].f_mntonname,
            mnts[i].f_fstypename,
            mnts[i].f_mntfromname,
            (unsigned long)mnts[i].f_flags,
            (unsigned long long)mnts[i].f_bsize,
            (unsigned long long)mnts[i].f_blocks,
            (unsigned long long)mnts[i].f_bfree,
            (long long)mnts[i].f_bavail);
    }
    uint8_t resp = RESP_DATA;
    uint32_t data_len = strlen(output);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, output, data_len, 0);
    free(output);
    send_ok(session->sock, "");
}

// sysctl tree walk — FreeBSD-style OID enumeration. The zone accounting the
// Settings app reads may be exposed as vfs.bfs.*/kern.* sysctls; dump every
// name + printable value to /data/sysctls.txt for offline analysis.
static void *sysctl_walk_worker(void *arg) {
    (void)arg;
    FILE *lf = fopen("/data/sysctls.txt", "w");
    if (!lf) return NULL;
    setvbuf(lf, NULL, _IONBF, 0);

    int tops[64]; int ntop = 0;
    /* PS5 kernel lacks {0,0} root-list enum — probe root numbers directly */
    for (int r = 1; r < 32 && ntop < 64; r++) {
        char nm[64]; size_t nml = sizeof(nm); nm[0] = 0;
        int nq[3] = {0, 1, r};
        if (sysctl(nq, 3, nm, &nml, NULL, 0) == 0 && nm[0]) {
            tops[ntop++] = r;
            fprintf(lf, "ROOT %d = %s\n", r, nm);
        }
    }
    fprintf(lf, "TOPLEVEL: %d roots\n", ntop);

    for (int ti = 0; ti < ntop; ti++) {
        int oid[24]; int n = 1; oid[0] = tops[ti];
        int guard = 0;
        for (;;) {
            if (++guard > 4000) { fprintf(lf, "guard hit\n"); break; }
            int q[26];
            q[0] = 0; q[1] = 2;   /* CTL_SYSCTL, KERN_SYSCTL_NEXT */
            memcpy(q + 2, oid, n * sizeof(int));
            int nxt[24]; size_t nl = sizeof(nxt);
            if (sysctl(q, n + 2, nxt, &nl, NULL, 0) != 0) break;
            int nn = (int)(nl / sizeof(int));
            if (nn < 1 || nxt[0] != tops[ti]) break;
            if (nn == n && memcmp(nxt, oid, n * sizeof(int)) == 0) break;
            memcpy(oid, nxt, nl); n = nn;

            // name of this oid: {CTL_SYSCTL, CTL_SYSCTL_NAME, oid...}
            char nm[256]; size_t nml = sizeof(nm);
            int nq[26]; nq[0] = 0; nq[1] = 1;
            memcpy(nq + 2, oid, n * sizeof(int));
            nm[0] = 0;
            if (sysctl(nq, n + 2, nm, &nml, NULL, 0) != 0) {
                snprintf(nm, sizeof(nm), "<oid %d...>", oid[0]);
            } else if (nml > 0 && nm[nml-1] == 0) {
                // ok
            } else nm[nml < sizeof(nm) ? nml : sizeof(nm)-1] = 0;

            // value (bounded read)
            char val[256]; size_t vl = sizeof(val);
            int got = sysctl(oid, n, val, &vl, NULL, 0);
            if (got == 0 && vl > 0) {
                // printable string or hex prefix
                int printable = 1;
                size_t show = vl < 64 ? vl : 64;
                for (size_t i = 0; i < show; i++)
                    if (val[i] != 0 && (val[i] < 32 || val[i] > 126)) { printable = 0; break; }
                if (printable && val[0])
                    fprintf(lf, "%s = %s\n", nm, val);
                else {
                    fprintf(lf, "%s = [", nm);
                    for (size_t i = 0; i < show; i++) fprintf(lf, "%02x", (unsigned char)val[i]);
                    fprintf(lf, "] len=%zu\n", vl);
                }
            } else {
                fprintf(lf, "%s\n", nm);
            }
        }
    }
    fprintf(lf, "DONE\n");
    fclose(lf);
    return NULL;
}

void builtin_sysctlall(client_session_t *session) {
    pthread_t t;
    if (pthread_create(&t, NULL, sysctl_walk_worker, NULL) != 0) {
        send_error(session->sock, "start failed");
        return;
    }
    pthread_detach(t);
    send_ok(session->sock, "sysctl walk -> /data/sysctls.txt");
}

// Built-in devdump - raw pread of a device node into /data for FTP pickup.
// Usage: devdump <dev> <offset> <size>   (offset/size in bytes)
void builtin_devdump(client_session_t *session, const char *arg) {
    char dev[128] = {0}; uint64_t off = 0, size = 0;
    if (!arg || sscanf(arg, "%127s %llu %llu", dev,
                       (unsigned long long*)&off, (unsigned long long*)&size) < 3 ||
        size == 0 || size > (256u << 20)) {
        send_error(session->sock, "Usage: devdump <dev> <off> <size<=256MB>");
        return;
    }
    int fd = open(dev, O_RDONLY | O_NONBLOCK);
    if (fd < 0) { send_error(session->sock, "open failed"); return; }
    int of = open("/data/devdump.bin", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (of < 0) { close(fd); send_error(session->sock, "out failed"); return; }
    uint8_t *buf = malloc(1 << 20);
    uint64_t left = size; int ok = 1;
    while (left && ok) {
        size_t want = left > (1 << 20) ? (1 << 20) : (size_t)left;
        ssize_t r = pread(fd, buf, want, (off_t)off);
        if (r <= 0) { ok = 0; break; }
        off += (uint64_t)r; left -= (uint64_t)r;
        if (write(of, buf, (size_t)r) != r) { ok = 0; break; }
    }
    free(buf); close(of); close(fd);
    char msg[96];
    snprintf(msg, sizeof(msg), "devdump %s %llu bytes", ok ? "ok" : "PARTIAL",
             (unsigned long long)(size - left));
    send_ok(session->sock, msg);
}

// Built-in parts command - every /dev/ssd0.* node with its mediasize, so we
// can see the real partition layout and which ones are hidden from /user.
void builtin_parts(client_session_t *session) {
    char out[8192];
    int off = snprintf(out, sizeof(out), "dev|media_B\n");
    DIR *dd = opendir("/dev");
    if (!dd) { send_error(session->sock, "no /dev"); return; }
    struct dirent *de;
    uint64_t grand = 0;
    while ((de = readdir(dd)) != NULL) {
        if (strncmp(de->d_name, "ssd0", 4)) continue;
        char path[64]; snprintf(path, sizeof(path), "/dev/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) { off += snprintf(out+off, sizeof(out)-off, "%s|OPEN_ERR %d\n", de->d_name, errno); continue; }
        off_t media = 0;
        if (ioctl(fd, DIOCGMEDIASIZE, &media) != 0) { close(fd); off += snprintf(out+off, sizeof(out)-off, "%s|IOCTL_ERR\n", de->d_name); continue; }
        close(fd);
        grand += (uint64_t)media;
        off += snprintf(out+off, sizeof(out)-off, "%s|%llu\n", de->d_name, (unsigned long long)media);
    }
    closedir(dd);
    off += snprintf(out+off, sizeof(out)-off, "TOTAL|%llu\n", (unsigned long long)grand);
    uint8_t resp = RESP_DATA; uint32_t data_len = strlen(out);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, out, data_len, 0);
    send_ok(session->sock, "");
}

// ---- libSceFsInternalForVsh storage probes ---------------------------------
// These are the internal APIs VSH/Settings uses for console storage reporting.
// The module is already mapped in our process (we link its stub), and every
// symbol is resolved at runtime through the kernel-RPC dlsym so a missing
// export prints "unresolved" instead of breaking ELF load. Each candidate is
// called under the watchdog with only valid-pointer/small-int arguments.
typedef int (*fs_any_fn)();

static void dump_u64(char *out, int *off, size_t cap,
                     const unsigned char *buf, int n) {
    const uint64_t *u = (const uint64_t *)buf;
    for (int i = 0; i < n; i++)
        *off += snprintf(out + *off, cap - *off,
                         "  u64[%d]=%llu\n", i, (unsigned long long)u[i]);
}

// The probe runs on a detached thread and writes /data/fstatus_probe.log —
// several sceFs calls can wedge FOREVER inside kernel IPC (the "payload
// wedged" class of bug) and the watchdog only covers crashes, not hangs.
static void *fstatus_worker(void *arg) {
    (void)arg;
    FILE *lf = fopen("/data/fstatus_probe.log", "w");
    if (!lf) return NULL;
    char out[16384];
    int off = 0;
    static unsigned char buf[1024];
    uint64_t v = 0;
    uint64_t a[8];

    uint32_t h = get_module_handle("libSceFsInternalForVsh.sprx", NULL);
    if (!h) h = get_module_handle("libSceFsInternalForVsh", NULL);
    off += snprintf(out+off, sizeof(out)-off, "fshandle=0x%x\n", h);

    // ---- ShellCoreUtil storage queries (system-service user IPC, the same
    // calls the Settings UI uses) — probe FIRST, before the sceFs calls that
    // can wedge inside kernel IPC. ----
    {
        uint32_t sh = get_module_handle("libSceSystemService.sprx", NULL);
        if (!sh) sh = get_module_handle("libSceSystemService", NULL);
        off += snprintf(out+off, sizeof(out)-off, "svchandle=0x%x\n", sh);
        if (sh) {
#define SVCRES(name) (fs_any_fn)(uintptr_t)krpc_resolve_by_name(getpid(), sh, name)
#define SPROBE(fn, tag, ...) do {                                  \
            fs_any_fn fnp = SVCRES(fn);                            \
            if (!fnp) {                                            \
                off += snprintf(out+off, sizeof(out)-off,          \
                                "%s %s unresolved\n", tag, fn);    \
                break;                                             \
            }                                                      \
            memset(buf, 0xAA, sizeof(buf)); v = 0xdeadbeef;        \
            a[0]=a[1]=a[2]=a[3]=a[4]=a[5]=a[6]=a[7]=0xdeadbeef;   \
            int rc = -99999, crashed = 0;                          \
            if (sigsetjmp(t_wdg_jmp, 1) == 0) {                    \
                t_wdg_armed = 1;                                   \
                rc = fnp(__VA_ARGS__);                             \
                t_wdg_armed = 0;                                   \
            } else { t_wdg_armed = 0; crashed = 1; }               \
            off += snprintf(out+off, sizeof(out)-off, "%s rc=%d%s\n", \
                            tag, rc, crashed ? " CRASH" : "");     \
            if (rc == 0 || a[0] != 0xdeadbeef ||                   \
                a[1] != 0xdeadbeef || buf[0] != 0xAA) {            \
                for (int i = 0; i < 8; i++)                        \
                    off += snprintf(out+off, sizeof(out)-off,      \
                                    "  a[%d]=%llu\n", i,           \
                                    (unsigned long long)a[i]);     \
                dump_u64(out, &off, sizeof(out), buf, 16);         \
            }                                                      \
            fwrite(out, 1, off, lf); off = 0;                      \
        } while (0)

            wdg_install_handler();

            SPROBE("sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition",
                   "efftotal(&a0)", &a[0]);
            SPROBE("sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition",
                   "efftotal(&a0,&a1)", &a[0], &a[1]);
            SPROBE("sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition",
                   "efftotal(buf)", buf);
            SPROBE("sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition",
                   "efftotal(buf,1k)", buf, sizeof(buf));
            SPROBE("sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition",
                   "efftotal()", );
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(&a0)", &a[0]);
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(&a0,&a1)", &a[0], &a[1]);
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(buf)", buf);
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(buf,1k)", buf, sizeof(buf));
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser()", );
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(0,&a0)", 0, &a[0]);
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(1,&a0)", 1, &a[0]);
            SPROBE("sceShellCoreUtilGetFreeSizeOfUserPartition",
                   "freeuser(/user,&a0)", "/user", &a[0]);
            SPROBE("sceShellCoreUtilGetFreeSizeOfAvContentsTmp",
                   "avctmp(&a0)", &a[0]);
            SPROBE("sceShellCoreUtilGetFreeSizeOfAvContentsTmp",
                   "avctmp(&a0,&a1)", &a[0], &a[1]);
            SPROBE("sceAppInstUtilGetNeededStorageSize",
                   "needsize(&a0)", &a[0]);
            SPROBE("sceAppInstUtilGetNeededStorageSize",
                   "needsize(&a0,&a1)", &a[0], &a[1]);
            SPROBE("sceAppInstUtilGetNeededStorageSize",
                   "needsize(buf,1k)", buf, sizeof(buf));
            SPROBE("sceShellCoreUtilGetVMStatsForTelemetry",
                   "vmstats(buf,1k)", buf, sizeof(buf));
            SPROBE("sceShellCoreUtilGetVMStatsForTelemetry",
                   "vmstats(buf)", buf);
#undef SPROBE
#undef SVCRES
        }
    }

    if (h) {
#define FSRES(name) (fs_any_fn)(uintptr_t)krpc_resolve_by_name(getpid(), h, name)
#define PROBE(fn, tag, ...) do {                                   \
        fs_any_fn fnp = FSRES(fn);                                 \
        if (!fnp) {                                                \
            off += snprintf(out+off, sizeof(out)-off,              \
                            "%s %s unresolved\n", tag, fn);        \
            break;                                                 \
        }                                                          \
        memset(buf, 0xAA, sizeof(buf)); v = 0xdeadbeef;            \
        a[0]=a[1]=a[2]=a[3]=a[4]=a[5]=a[6]=a[7]=0xdeadbeef;       \
        int rc = -99999, crashed = 0;                              \
        if (sigsetjmp(t_wdg_jmp, 1) == 0) {                        \
            t_wdg_armed = 1;                                       \
            rc = fnp(__VA_ARGS__);                                 \
            t_wdg_armed = 0;                                       \
        } else { t_wdg_armed = 0; crashed = 1; }                   \
        off += snprintf(out+off, sizeof(out)-off, "%s rc=%d%s\n",  \
                        tag, rc, crashed ? " CRASH" : "");         \
        if (crashed) break;                                        \
        if (rc == 0 || buf[0] != 0xAA || a[0] != 0xdeadbeef ||     \
            v != 0xdeadbeef) {                                     \
            off += snprintf(out+off, sizeof(out)-off,              \
                            "  v=%llu buf[0..7]=%02x%02x%02x%02x%02x%02x%02x%02x\n", \
                            (unsigned long long)v,                 \
                            buf[0],buf[1],buf[2],buf[3],           \
                            buf[4],buf[5],buf[6],buf[7]);          \
            dump_u64(out, &off, sizeof(out), buf, 8);              \
            for (int i = 0; i < 8; i++)                            \
                off += snprintf(out+off, sizeof(out)-off,          \
                                "  a[%d]=%llu\n", i,               \
                                (unsigned long long)a[i]);         \
        }                                                          \
        fwrite(out, 1, off, lf); off = 0;                          \
    } while (0)

        wdg_install_handler();

        // ---- sceFsSysStorageGetStatus: whole-system storage status ----
        PROBE("sceFsSysStorageGetStatus", "sysstorage()",
              );
        PROBE("sceFsSysStorageGetStatus", "sysstorage(buf)",
              buf);
        PROBE("sceFsSysStorageGetStatus", "sysstorage(buf,1024)",
              buf, sizeof(buf));
        PROBE("sceFsSysStorageGetStatus", "sysstorage(/user,buf)",
              "/user", buf);
        PROBE("sceFsSysStorageGetStatus", "sysstorage(0,buf)",
              0, buf);
        PROBE("sceFsSysStorageGetStatus", "sysstorage(0,buf,1024)",
              0, buf, sizeof(buf));
        PROBE("sceFsSysStorageGetStatus", "sysstorage(6ptr)",
              &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]);

        // ---- sceFsBfsGetAvailableSize ----
        PROBE("sceFsBfsGetAvailableSize", "bfsavail(/user,&v)",
              "/user", &v);
        PROBE("sceFsBfsGetAvailableSize", "bfsavail(/dev/ssd0.user,&v)",
              "/dev/ssd0.user", &v);
        PROBE("sceFsBfsGetAvailableSize", "bfsavail(&v)",
              &v);
        PROBE("sceFsBfsGetAvailableSize", "bfsavail(&v,/user)",
              &v, "/user");
        PROBE("sceFsBfsGetAvailableSize", "bfsavail(0,&v)",
              0, &v);
        PROBE("sceFsBfsGetAvailableSize", "bfsavail(/data,&v)",
              "/data", &v);

        // ---- sceFsUfsEstimateZoneCapacityForUser ----
        PROBE("sceFsUfsEstimateZoneCapacityForUser", "zonecap(/user,&v)",
              "/user", &v);
        PROBE("sceFsUfsEstimateZoneCapacityForUser", "zonecap(&v)",
              &v);
        PROBE("sceFsUfsEstimateZoneCapacityForUser", "zonecap(&v,0)",
              &v, 0);
        PROBE("sceFsUfsEstimateZoneCapacityForUser", "zonecap(0,&v)",
              0, &v);
        PROBE("sceFsUfsEstimateZoneCapacityForUser", "zonecap(dev,&v)",
              "/dev/ssd0.user", &v);

        // ---- sceFsBfsGetStatus / SCF / metadata ----
        PROBE("sceFsBfsGetStatus", "bfsstatus(/user,buf,1k)",
              "/user", buf, sizeof(buf));
        PROBE("sceFsBfsGetStatus", "bfsstatus(buf,1024)",
              buf, sizeof(buf));
        PROBE("sceFsBfsGetStatus", "bfsstatus(0,buf,1024)",
              0, buf, sizeof(buf));
        PROBE("sceFsBfsGetSCFStatus", "scfstatus(buf)",
              buf);
        PROBE("sceFsBfsGetSCFStatus", "scfstatus(/user,buf)",
              "/user", buf);
        PROBE("sceFsGetFsMetadata", "fsmeta(/user,buf,1k)",
              "/user", buf, sizeof(buf));
        PROBE("sceFsGetClusterStatistics", "clustat(/user,buf)",
              "/user", buf);
        PROBE("sceFsWsGetStatus", "wsstatus(buf)",
              buf);
        PROBE("sceFsWsGetStatus", "wsstatus(buf,1024)",
              buf, sizeof(buf));
        PROBE("sceFsStatWorkspace", "statws(/user,buf)",
              "/user", buf);
        PROBE("sceFsStatWorkspace", "statws(buf)",
              buf);

        // ---- BFS containers (per-zone accounting) ----
        PROBE("sceFsBfsGetSCFStatus", "scf(0,buf)", 0, buf);
        PROBE("sceFsBfsGetSCFStatus", "scf(1,buf)", 1, buf);
        PROBE("sceFsBfsGetSCFStatus", "scf(2,buf)", 2, buf);
        PROBE("sceFsBfsGetSCFStatus", "scf(&v)", &v);
        PROBE("sceFsBfsGetContainers", "containers(buf,1k)",
              buf, sizeof(buf));
        PROBE("sceFsBfsGetContainers", "containers(/user,buf,1k)",
              "/user", buf, sizeof(buf));
        PROBE("sceFsBfsContainerQuery", "contq(buf,1k)",
              buf, sizeof(buf));
        PROBE("sceFsBfsContainerQuery", "contq(/user,buf,1k)",
              "/user", buf, sizeof(buf));
        PROBE("sceFsBfsContainerQuery", "contq(0,buf,1k)",
              0, buf, sizeof(buf));
        PROBE("sceFsBfsContainerQuery", "contq(/user,0,buf,1k)",
              "/user", 0, buf, sizeof(buf));
        PROBE("sceFsBfsGetMapping", "bfsmap(/user,buf,1k)",
              "/user", buf, sizeof(buf));
        PROBE("sceFsGetClusterStatistics", "clustat(buf)",
              buf);
        PROBE("sceFsGetClusterStatistics", "clustat(/user,buf,1k)",
              "/user", buf, sizeof(buf));
        PROBE("sceFsGetFsMetadata", "fsmeta(/user,buf)",
              "/user", buf);
        PROBE("sceFsGetFsMetadata", "fsmeta(buf,1k)",
              buf, sizeof(buf));
        PROBE("sceFsGetFsMetadata", "fsmeta(0,buf,1k)",
              0, buf, sizeof(buf));

#undef PROBE
#undef FSRES
    }

    // Flush partial progress as we go is impossible (single buffer), but the
    // log survives if a later probe wedges — the FILE is unbuffered.
    setvbuf(lf, NULL, _IONBF, 0);
    fwrite(out, 1, off, lf);
    fclose(lf);
    return NULL;
}

void builtin_fstatus(client_session_t *session) {
    // Keep the DT_NEEDED on libSceFsInternalForVsh so the module is mapped in
    // our process — everything else is runtime-resolved so a missing export
    // can never break the ELF at load.
    {
        extern int sceFsBfsGetAvailableSize(const char *, uint64_t *);
        (void)&sceFsBfsGetAvailableSize;
    }
    pthread_t t;
    if (pthread_create(&t, NULL, fstatus_worker, NULL) != 0) {
        send_error(session->sock, "probe start failed");
        return;
    }
    pthread_detach(t);
    send_ok(session->sock, "probe running -> /data/fstatus_probe.log");
}

// svcprobe — call the ShellCoreUtil storage queries with their CONFIRMED
// signatures (from disasm): freeuser(u64*,u64*), efftotal(u64*), avctmp(u64*).
// Logs BEFORE each call so a wedge identifies the exact culprit.
typedef int (*svc_fn2_t)(uint64_t *, uint64_t *);
typedef int (*svc_fn1_t)(uint64_t *);
static void *svcprobe_worker(void *arg) {
    (void)arg;
    FILE *lf = fopen("/data/svcprobe.log", "w");
    if (!lf) return NULL;
    setvbuf(lf, NULL, _IONBF, 0);
    fprintf(lf, "start\n");
    uint32_t h = get_module_handle("libSceSystemService.sprx", NULL);
    if (!h) h = get_module_handle("libSceSystemService", NULL);
    fprintf(lf, "handle=0x%x\n", h);
    if (!h) { fclose(lf); return NULL; }

    struct { const char *name; int nargs; } fns[] = {
        { "sceShellCoreUtilGetFreeSizeOfUserPartition", 2 },
        { "sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition", 1 },
        { "sceShellCoreUtilGetFreeSizeOfAvContentsTmp", 1 },
        { NULL, 0 }
    };
    wdg_install_handler();
    for (int i = 0; fns[i].name; i++) {
        fprintf(lf, "resolve %s\n", fns[i].name);
        intptr_t va = krpc_resolve_by_name(getpid(), h, fns[i].name);
        fprintf(lf, "  va=0x%lx\n", (unsigned long)va);
        if (!va) continue;
        uint64_t a = 0xdead, b = 0xdead;
        int rc = -99999, crashed = 0;
        fprintf(lf, "  calling...\n");
        if (sigsetjmp(t_wdg_jmp, 1) == 0) {
            t_wdg_armed = 1;
            if (fns[i].nargs == 2) rc = ((svc_fn2_t)va)(&a, &b);
            else                   rc = ((svc_fn1_t)va)(&a);
            t_wdg_armed = 0;
        } else { t_wdg_armed = 0; crashed = 1; }
        fprintf(lf, "  rc=%d%s a=%llu b=%llu\n", rc, crashed ? " CRASH" : "",
                (unsigned long long)a, (unsigned long long)b);
    }
    // --- phase 2: identify the method-0x25 wrapper VA (0x8002e30c0) ---
    {
        static const char *cands[] = {
            "sceShellCoreUtilGetUIStatus",
            "sceShellCoreUtilGetVMStatsForTelemetry",
            "sceShellCoreUtilGetNeedSizeOfAppContent",
            "sceShellCoreUtilGetCloudClientStatus",
            "sceShellCoreUtilGetRemotePlayStatus",
            "sceShellCoreUtilGetUmmStatus",
            "sceShellCoreUtilGetManifestFileStatus",
            "sceShellCoreUtilGetSplashScreenState",
            NULL
        };
        for (int i = 0; cands[i]; i++) {
            intptr_t va = krpc_resolve_by_name(getpid(), h, cands[i]);
            if (va) fprintf(lf, "va 0x%lx %s\n", (unsigned long)va, cands[i]);
        }
    }

    // --- phase 3: AppInstUtil size calls (normal app APIs, should be safe) ---
    {
        uint32_t ah = get_module_handle("libSceAppInstUtil.sprx", NULL);
        if (!ah) ah = get_module_handle("libSceAppInstUtil", NULL);
        fprintf(lf, "appinst handle=0x%x\n", ah);
        if (ah) {
            static unsigned char b2[1024];
            uint64_t a[8];
            static const char *afns[] = {
                "sceAppInstUtilAppGetAllAppSize",
                "sceAppInstUtilAppGetStorageDestType",
                "sceAppInstUtilGetNeededStorageSize",
                NULL
            };
            for (int i = 0; afns[i]; i++) {
                intptr_t va = krpc_resolve_by_name(getpid(), ah, afns[i]);
                fprintf(lf, "resolve %s va=0x%lx\n", afns[i], (unsigned long)va);
                if (!va) continue;
                // signature matrix — log each variant's rc + outputs
                typedef int (*afn_t)();
                static const struct { const char *tag; int kind; } vs[] = {
                    {"(&a0)",0},{"(&a0,&a1)",1},{"(0,&a0)",2},{"(1,&a0)",3},
                    {"(buf,1k)",4},{"(buf)",5},{NULL,0}
                };
                for (int k = 0; vs[k].tag; k++) {
                    memset(b2, 0xAA, sizeof(b2));
                    for (int j = 0; j < 8; j++) a[j] = 0xdeadbeef;
                    int rc = -99999, crashed = 0;
                    fprintf(lf, "  %s%s ...\n", afns[i], vs[k].tag);
                    if (sigsetjmp(t_wdg_jmp, 1) == 0) {
                        t_wdg_armed = 1;
                        afn_t f = (afn_t)va;
                        switch (vs[k].kind) {
                        case 0: rc = f(&a[0]); break;
                        case 1: rc = f(&a[0], &a[1]); break;
                        case 2: rc = f(0, &a[0]); break;
                        case 3: rc = f(1, &a[0]); break;
                        case 4: rc = f(b2, sizeof(b2)); break;
                        case 5: rc = f(b2); break;
                        }
                        t_wdg_armed = 0;
                    } else { t_wdg_armed = 0; crashed = 1; }
                    fprintf(lf, "    rc=%d%s a0=%llu a1=%llu buf0=%02x\n", rc,
                            crashed ? " CRASH" : "",
                            (unsigned long long)a[0], (unsigned long long)a[1], b2[0]);
                    if (crashed) break;
                }
            }
        }
    }
    fprintf(lf, "done\n");
    fclose(lf);
    return NULL;
}

void builtin_svcprobe(client_session_t *session) {
    pthread_t t;
    if (pthread_create(&t, NULL, svcprobe_worker, NULL) != 0) {
        send_error(session->sock, "start failed");
        return;
    }
    pthread_detach(t);
    send_ok(session->sock, "svcprobe -> /data/svcprobe.log");
}

// symdump — resolve a symbol in OUR process and dump 32KB of its code to
// /data. Pure local reads: the decrypted module text lives in our own address
// space, so no IPC calls and no wedge risk. Usage:
//   symdump                     — canned storage-symbol list
//   symdump:<module>:<symbol>   — custom
void builtin_symdump(client_session_t *session, const char *arg) {
    struct tgt { const char *mod, *sym; };
    static const struct tgt targets[] = {
        { "libSceSystemService.sprx", "sceShellCoreUtilGetFreeSizeOfUserPartition" },
        { "libSceSystemService.sprx", "sceShellCoreUtilGetEffectiveTotalSizeOfUserPartition" },
        { "libSceSystemService.sprx", "sceShellCoreUtilGetFreeSizeOfAvContentsTmp" },
        { "libSceSystemService.sprx", "sceAppInstUtilGetNeededStorageSize" },
        { "libSceFsInternalForVsh.sprx", "sceFsBfsGetAvailableSize" },
        { "libSceFsInternalForVsh.sprx", "sceFsSysStorageGetStatus" },
        { "libSceFsInternalForVsh.sprx", "sceFsUfsEstimateZoneCapacityForUser" },
        { "libSceFsInternalForVsh.sprx", "sceFsBfsGetSCFStatus" },
        { "libSceFsInternalForVsh.sprx", "sceFsBfsGetContainers" },
        { "libSceFsInternalForVsh.sprx", "sceFsBfsContainerQuery" },
        { NULL, NULL }
    };
    FILE *lf = fopen("/data/symdump.txt", "w");
    if (!lf) { send_error(session->sock, "log open fail"); return; }
    setvbuf(lf, NULL, _IONBF, 0);

    char mods[64][128]; uint32_t hs[64]; int nm = 0;
    char resp[2048]; int ro = 0;
    int ndumped = 0;

    struct tgt list[12]; int nt = 0;
    if (arg && strchr(arg, ':')) {
        char tmp[300];
        strncpy(tmp, arg, sizeof(tmp) - 1); tmp[sizeof(tmp) - 1] = 0;
        char *colon = strchr(tmp, ':');
        if (colon) {
            *colon = 0;
            list[0].mod = tmp;  // tmp lifetime: only used within this call
            list[0].sym = colon + 1;
            nt = 1;
            /* leak a copy so list[] outlives tmp */
            static char keep[300];
            strncpy(keep, tmp, sizeof(keep));
            list[0].mod = keep;
            strncat(keep + strlen(keep), "", 0);
            static char keep2[256];
            strncpy(keep2, colon + 1, sizeof(keep2));
            list[0].sym = keep2;
        }
    }
    if (!nt) { memcpy(list, targets, sizeof(targets)); nt = 10; }

    for (int i = 0; i < nt; i++) {
        if (!list[i].mod || !list[i].sym) break;
        // resolve module handle (cache)
        uint32_t h = 0;
        for (int j = 0; j < nm; j++)
            if (!strcmp(mods[j], list[i].mod)) { h = hs[j]; break; }
        if (!h && nm < 64) {
            h = get_module_handle(list[i].mod, NULL);
            if (h) { strncpy(mods[nm], list[i].mod, 127); hs[nm] = h; nm++; }
        }
        if (!h) {
            fprintf(lf, "%s !module\n", list[i].mod);
            ro += snprintf(resp + ro, sizeof(resp) - ro, "%s: NO MOD\n", list[i].mod);
            continue;
        }
        intptr_t va = krpc_resolve_by_name(getpid(), h, list[i].sym);
        if (!va) {
            fprintf(lf, "%s %s !sym\n", list[i].mod, list[i].sym);
            ro += snprintf(resp + ro, sizeof(resp) - ro, "%s: NO SYM\n", list[i].sym);
            continue;
        }
        // dump 32KB starting a bit before the symbol (prologue context)
        const size_t DUMP = 32768;
        intptr_t base = va - 4096;
        char fn[64];
        snprintf(fn, sizeof(fn), "/data/sym_%02d.bin", ndumped);
        int fd = open(fn, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        long got = 0;
        if (fd >= 0) {
            // Module text is XOM (execute-only) — user-mode reads EFAULT.
            // Go through the kernel copy primitive instead.
            pid_t me = getpid();
            uint64_t oa = kernel_get_ucred_authid(me);
            kernel_set_ucred_authid(me, 0x4800000000010003ULL);
            uint8_t *page = malloc(4096);
            for (long off = 0; off < (long)DUMP; off += 4096) {
                memset(page, 0, 4096);
                if (kernel_proc_copyout(me, base + off, page, 4096) != 0)
                    memset(page, 0, 4096);
                if (write(fd, page, 4096) != 4096) break;
                got += 4096;
            }
            free(page);
            kernel_set_ucred_authid(me, oa);
            close(fd);
        }
        fprintf(lf, "%d %s %s va=0x%lx dump=%ld -> %s\n",
                ndumped, list[i].mod, list[i].sym, (unsigned long)va, got, fn);
        ro += snprintf(resp + ro, sizeof(resp) - ro, "%s@0x%lx->%ldB\n",
                       list[i].sym, (unsigned long)va, got);
        ndumped++;
    }
    fclose(lf);
    ro += snprintf(resp + ro, sizeof(resp) - ro, "dumped=%d log=/data/symdump.txt", ndumped);
    send_response(session->sock, RESP_DATA, resp, (uint32_t)ro);
}

// Built-in du command - recursive size of each entry in a directory.
// Usage: du /user  →  one line per child: path|bytes
static uint64_t du_walk(const char *path, int depth) {
    uint64_t total = 0;
    DIR *d = opendir(path);
    if (!d) {
        struct stat st;
        return (stat(path, &st) == 0) ? (uint64_t)st.st_size : 0;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char child[MAX_PATH];
        snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
        if (de->d_type == DT_DIR) {
            // never descend into mount points — nullfs loops would double-count
            if (depth > 0 && is_mounted(child)) continue;
            total += du_walk(child, depth + 1);
        } else {
            struct stat st;
            if (stat(child, &st) == 0) total += (uint64_t)st.st_size;
        }
    }
    closedir(d);
    return total;
}

void builtin_du(client_session_t *session, const char *path) {
    if (!path || !*path) {
        send_error(session->sock, "Usage: du <dir>");
        return;
    }
    char full[MAX_PATH];
    snprintf(full, sizeof(full), "%s", path);
    size_t l = strlen(full);
    while (l > 1 && full[l - 1] == '/') full[--l] = 0;

    DIR *d = opendir(full);
    if (!d) {
        send_error(session->sock, "Cannot open directory");
        return;
    }
    char *output = malloc(256 * 1024);
    int off = snprintf(output, 64, "path|bytes\n");
    struct dirent *de;
    while ((de = readdir(d)) != NULL && off < 256 * 1024 - 512) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char child[MAX_PATH];
        snprintf(child, sizeof(child), "%s/%s", full, de->d_name);
        uint64_t sz;
        if (de->d_type == DT_DIR)
            sz = is_mounted(child) ? 0 : du_walk(child, 1);
        else {
            struct stat st;
            sz = (stat(child, &st) == 0) ? (uint64_t)st.st_size : 0;
        }
        off += snprintf(output + off, 256 * 1024 - off, "%s|%llu\n",
                        de->d_name, (unsigned long long)sz);
    }
    closedir(d);
    uint8_t resp = RESP_DATA;
    uint32_t data_len = strlen(output);
    send(session->sock, &resp, 1, 0);
    send(session->sock, &data_len, 4, 0);
    send(session->sock, output, data_len, 0);
    free(output);
    send_ok(session->sock, "");
}

// Handle SHELL_EXEC - Execute command and stream output
void handle_shell_exec(client_session_t *session, const char *command) {
    if (!session->shell_active) {
        send_error(session->sock, "Shell not active");
        return;
    }
    
    if (!command || strlen(command) == 0) {
        send_error(session->sock, "Empty command");
        return;
    }
    
    // Parse command and arguments
    char cmd_copy[MAX_PATH];
    strncpy(cmd_copy, command, sizeof(cmd_copy) - 1);
    cmd_copy[sizeof(cmd_copy) - 1] = '\0';
    
    char *cmd = strtok(cmd_copy, " \t\n");
    char *arg = strtok(NULL, "\n");
    
    if (!cmd) {
        send_error(session->sock, "Empty command");
        return;
    }
    
    // Handle built-in commands
    if (strcmp(cmd, "ls") == 0) {
        builtin_ls(session, arg);
    } else if (strcmp(cmd, "pwd") == 0) {
        builtin_pwd(session);
    } else if (strcmp(cmd, "cd") == 0) {
        builtin_cd(session, arg);
    } else if (strcmp(cmd, "cat") == 0) {
        builtin_cat(session, arg);
    } else if (strcmp(cmd, "mkdir") == 0) {
        builtin_mkdir(session, arg);
    } else if (strcmp(cmd, "rm") == 0) {
        builtin_rm(session, arg);
    } else if (strcmp(cmd, "rmdir") == 0) {
        builtin_rmdir(session, arg);
    } else if (strcmp(cmd, "touch") == 0) {
        builtin_touch(session, arg);
    } else if (strcmp(cmd, "echo") == 0) {
        builtin_echo(session, arg);
    } else if (strcmp(cmd, "cp") == 0) {
        builtin_cp(session, arg);
    } else if (strcmp(cmd, "mv") == 0) {
        builtin_mv(session, arg);
    } else if (strcmp(cmd, "stat") == 0) {
        builtin_stat(session, arg);
    } else if (strcmp(cmd, "df") == 0) {
        builtin_df(session);
    } else if (strcmp(cmd, "geom") == 0) {
        builtin_geom(session);
    } else if (strcmp(cmd, "mnt") == 0) {
        builtin_mnt(session);
    } else if (strcmp(cmd, "fstatus") == 0) {
        builtin_fstatus(session);
    } else if (strcmp(cmd, "parts") == 0) {
        builtin_parts(session);
    } else if (strcmp(cmd, "devdump") == 0) {
        builtin_devdump(session, arg);
    } else if (strcmp(cmd, "sysctlall") == 0) {
        builtin_sysctlall(session);
    } else if (strncmp(cmd, "symdump", 7) == 0) {
        builtin_symdump(session, cmd + 7);
    } else if (strcmp(cmd, "svcprobe") == 0) {
        builtin_svcprobe(session);
    } else if (strcmp(cmd, "du") == 0) {
        builtin_du(session, arg);
    } else if (strcmp(cmd, "chmod") == 0) {
        builtin_chmod(session, arg);
    } else if (strcmp(cmd, "help") == 0) {
        const char *help_text = 
            "PS5 Shell Terminal - Available Commands:\n"
            "\n"
            "FILE OPERATIONS:\n"
            "  ls [path]         - List directory contents\n"
            "  cat <file>        - Display file contents\n"
            "  touch <file>      - Create empty file\n"
            "  rm <file>         - Delete file\n"
            "  cp <src> <dst>    - Copy file\n"
            "  mv <src> <dst>    - Move/rename file\n"
            "  stat <file>       - Show file information\n"
            "  chmod <mode> <f>  - Change file permissions\n"
            "\n"
            "DIRECTORY OPERATIONS:\n"
            "  pwd               - Print working directory\n"
            "  cd [path]         - Change directory\n"
            "  mkdir <dir>       - Create directory\n"
            "  rmdir <dir>       - Delete empty directory\n"
            "\n"
            "UTILITIES:\n"
            "  echo <text>       - Print text\n"
            "  help              - Show this help\n"
            "\n"
            "TIPS:\n"
            "  - Use absolute paths (/data/file) or relative (file)\n"
            "  - Press UP/DOWN arrows for command history\n"
            "  - Type 'cd' or 'cd ~' to go to /data\n";
        
        uint8_t resp = RESP_DATA;
        uint32_t data_len = strlen(help_text);
        send(session->sock, &resp, 1, 0);
        send(session->sock, &data_len, 4, 0);
        send(session->sock, help_text, data_len, 0);
        send_ok(session->sock, "");
    } else {
        send_error(session->sock, "Command not found. Type 'help' for available commands.");
    }
}

// Handle SHELL_INTERRUPT - Not implemented (would need fork/exec for proper signal handling)
void handle_shell_interrupt(client_session_t *session) {
    send_error(session->sock, "Interrupt not supported in this implementation");
}

// Handle SHELL_CLOSE - Close shell session
void handle_shell_close(client_session_t *session) {
    if (!session->shell_active) {
        send_error(session->sock, "Shell not active");
        return;
    }
    
    session->shell_active = false;
    session->shell_pipe = NULL;
    session->shell_pid = 0;
    
    send_ok(session->sock, "Shell session closed");
}

// ============================================================================
// TROPHY VIEWER (NpTrophy V2) — read-only listing of registered trophy sets.
// On-device layout (verified):
//   /user/trophy2/nobackup/conf/<NPWR>/TROPHY.UCP        per-set archive
//   /system_data/priv/appmeta/<TID>/trophy2/npbind.dat   embeds "NPWRxxxxx_00"
//   /user/app/<TID>/sce_sys/trophy2/npbind.dat           fallback map source
//   /user/home/<uid>/trophy2/nobackup/data/<NPWR>/TRPTITLE.DAT  per-user state
// ============================================================================

static uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint64_t rd64be(const uint8_t *p) {
    return ((uint64_t)rd32be(p) << 32) | rd32be(p + 4);
}

// Extract one entry from a UCP archive. name == NULL → no-op; prefix mode via
// ucp_extract_prefix. Returns malloc'd blob (caller frees) or -1.
static int ucp_extract(const char *path, const char *name, uint8_t **out, size_t *out_sz) {
    *out = NULL; *out_sz = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t hdr[0x40];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || rd32be(hdr) != 0xB228C60A) {
        fclose(f); return -1;
    }
    uint32_t n = rd32be(hdr + 0x10), toc = rd32be(hdr + 0x14);
    if (n > 4096 || toc < 0x40 || toc > 0x1000000) { fclose(f); return -1; }
    for (uint32_t i = 0; i < n; i++) {
        uint8_t e[0x40];
        if (fseek(f, (long)(toc + 0x20 + i * 0x40), SEEK_SET) != 0) break;
        if (fread(e, 1, 0x40, f) != 0x40) break;
        char nm[0x21];
        memcpy(nm, e, 0x20); nm[0x20] = 0;
        if (strcmp(nm, name) != 0) continue;
        uint64_t fo = rd64be(e + 0x20), fs = rd64be(e + 0x28);
        if (fs == 0 || fs > 16u * 1024 * 1024) { fclose(f); return -1; }
        uint8_t *b = (uint8_t *)malloc((size_t)fs + 1);
        if (!b) { fclose(f); return -1; }
        if (fseek(f, (long)fo, SEEK_SET) != 0 || fread(b, 1, (size_t)fs, f) != fs) {
            free(b); fclose(f); return -1;
        }
        fclose(f);
        b[fs] = 0;
        *out = b; *out_sz = (size_t)fs;
        return 0;
    }
    fclose(f);
    return -1;
}

// First entry whose name starts with `prefix` (e.g. "tropmeta_" when the
// preferred language file is absent).
static int ucp_extract_prefix(const char *path, const char *prefix,
                              uint8_t **out, size_t *out_sz, char *found_name, size_t fn_sz) {
    *out = NULL; *out_sz = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t hdr[0x40];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || rd32be(hdr) != 0xB228C60A) {
        fclose(f); return -1;
    }
    uint32_t n = rd32be(hdr + 0x10), toc = rd32be(hdr + 0x14);
    if (n > 4096 || toc < 0x40 || toc > 0x1000000) { fclose(f); return -1; }
    for (uint32_t i = 0; i < n; i++) {
        uint8_t e[0x40];
        if (fseek(f, (long)(toc + 0x20 + i * 0x40), SEEK_SET) != 0) break;
        if (fread(e, 1, 0x40, f) != 0x40) break;
        char nm[0x21];
        memcpy(nm, e, 0x20); nm[0x20] = 0;
        if (strncmp(nm, prefix, strlen(prefix)) != 0) continue;
        uint64_t fo = rd64be(e + 0x20), fs = rd64be(e + 0x28);
        if (fs == 0 || fs > 16u * 1024 * 1024) { fclose(f); return -1; }
        uint8_t *b = (uint8_t *)malloc((size_t)fs + 1);
        if (!b) { fclose(f); return -1; }
        if (fseek(f, (long)fo, SEEK_SET) != 0 || fread(b, 1, (size_t)fs, f) != fs) {
            free(b); fclose(f); return -1;
        }
        fclose(f);
        b[fs] = 0;
        if (found_name && fn_sz) snprintf(found_name, fn_sz, "%s", nm);
        *out = b; *out_sz = (size_t)fs;
        return 0;
    }
    fclose(f);
    return -1;
}

// Pull "NPWRxxxxx_00" out of an npbind.dat blob. Returns 1 if found.
static int npbind_npwr(const char *path, char out[16]) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t buf[4096];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    for (size_t i = 0; i + 12 <= n; i++) {
        if (!memcmp(buf + i, "NPWR", 4)) {
            memcpy(out, buf + i, 12);
            out[12] = 0;
            return 1;
        }
    }
    return 0;
}

// NPWR → title_id map built from npbind.dat files (appmeta + live game dirs).
typedef struct { char npwr[24]; char tid[16]; } npwr_map_t;
static int build_npwr_map(npwr_map_t *map, int max) {
    int count = 0;
    const char *roots[] = {
        "/system_data/priv/appmeta",
        "/user/app",
        NULL
    };
    for (int r = 0; roots[r] && count < max; r++) {
        DIR *d = opendir(roots[r]);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) && count < max) {
            if (e->d_name[0] == '.') continue;
            char p[PATH_MAX];
            snprintf(p, sizeof(p), "%s/%s/trophy2/npbind.dat", roots[r], e->d_name);
            char npwr[24];
            if (npbind_npwr(p, npwr)) {
                // A game shows up under both roots: one slot per set, or the
                // duplicates fill the map and later games fall off it.
                int dup = 0;
                for (int i = 0; i < count && !dup; i++) dup = !strcmp(map[i].npwr, npwr);
                if (dup) continue;
                snprintf(map[count].npwr, sizeof(map[count].npwr), "%s", npwr);
                snprintf(map[count].tid, sizeof(map[count].tid), "%s", e->d_name);
                count++;
            }
        }
        closedir(d);
    }
    return count;
}

static const char *npwr_to_tid(npwr_map_t *map, int n, const char *npwr) {
    for (int i = 0; i < n; i++)
        if (!strcmp(map[i].npwr, npwr)) return map[i].tid;
    return "";
}

// access() lies in this sandboxed runtime — stat() is the reliable probe.
static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

// Locate the TROPHY.UCP for an NPWR id. Prefers the registered conf copy;
// falls back to the installed appmeta copy, then the live game dir.
static int find_trophy_ucp(const char *npwr, const char *tid, char *out, size_t out_sz) {
    snprintf(out, out_sz, "/user/trophy2/nobackup/conf/%s/TROPHY.UCP", npwr);
    if (file_exists(out)) return 0;
    if (tid && *tid) {
        snprintf(out, out_sz, "/system_data/priv/appmeta/%s/trophy2/trophy00.ucp", tid);
        if (file_exists(out)) return 0;
        snprintf(out, out_sz, "/user/app/%s/sce_sys/trophy2/trophy00.ucp", tid);
        if (file_exists(out)) return 0;
    }
    return -1;
}

// Read a whole file (cap 1 MB) into malloc'd buffer — TRPTITLE.DAT is ~10-20KB.
static int read_whole_file(const char *path, uint8_t **out, size_t *out_sz) {
    *out = NULL; *out_sz = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > 1024 * 1024) { fclose(f); return -1; }
    rewind(f);
    uint8_t *b = (uint8_t *)malloc((size_t)sz);
    if (!b) { fclose(f); return -1; }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return -1; }
    fclose(f);
    *out = b; *out_sz = (size_t)sz;
    return 0;
}

// How many trophy sets are listed, and how many entries the reply may hold: a
// set takes one entry for every profile that has played it.
#define TRP_MAX_SETS    500
#define TRP_MAX_ENTRIES (TRP_MAX_SETS * 4)

// Response body layout (all integers little-endian, network order of our
// protocol):
//   u16 count
//   per set: u8 npwrLen|npwr, u8 tidLen|tid, u8 uidLen|uid, u8 nameLen|uname,
//            u32 confLen|tropconf.json, u32 metaLen|tropmeta.json,
//            u32 trpLen|TRPTITLE.DAT (0 if the user never registered it)
void handle_trophy_list(client_session_t *session) {
    npwr_map_t map[TRP_MAX_SETS];
    int mapn = build_npwr_map(map, TRP_MAX_SETS);
    dbg_kv("tl mapn=", (unsigned long)mapn);

    // Merge NPWR ids from conf directory and npbind map so games whose
    // conf entry hasn't been created yet still appear in the list.
    char npwr_ids[TRP_MAX_SETS][24];
    int npwr_count = 0;
    DIR *conf = opendir("/user/trophy2/nobackup/conf");
    if (conf) {
        dbg_log("tl conf open\n");
        struct dirent *e;
        while ((e = readdir(conf)) && npwr_count < TRP_MAX_SETS) {
            if (strncmp(e->d_name, "NPWR", 4) != 0) continue;
            snprintf(npwr_ids[npwr_count++], sizeof(npwr_ids[0]), "%s", e->d_name);
        }
        closedir(conf);
    }
    for (int mi = 0; mi < mapn && npwr_count < TRP_MAX_SETS; mi++) {
        int dup = 0;
        for (int i = 0; i < npwr_count; i++)
            if (!strcmp(npwr_ids[i], map[mi].npwr)) { dup = 1; break; }
        if (!dup)
            snprintf(npwr_ids[npwr_count++], sizeof(npwr_ids[0]), "%s", map[mi].npwr);
    }
    dbg_kv("tl npwrs=", (unsigned long)npwr_count);
    if (npwr_count == 0) { send_error(session->sock, "No trophy storage found"); return; }

    size_t cap = 48u * 1024 * 1024;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) { send_error(session->sock, "Out of memory"); return; }
    size_t off = 2;   // count backfilled at the end
    int count = 0;

    for (int ni = 0; ni < npwr_count && count < TRP_MAX_ENTRIES; ni++) {
        const char *npwr = npwr_ids[ni];
        dbg_log("tl ent "); dbg_log(npwr); dbg_log("\n");

        char ucp_path[PATH_MAX];
        snprintf(ucp_path, sizeof(ucp_path),
                 "/user/trophy2/nobackup/conf/%s/TROPHY.UCP", npwr);
        if (!file_exists(ucp_path)) {
            const char *tid0 = npwr_to_tid(map, mapn, npwr);
            if (find_trophy_ucp(npwr, tid0, ucp_path, sizeof(ucp_path)) != 0) {
                dbg_log("tl skip ucp\n"); continue;
            }
        }
        const char *tid = npwr_to_tid(map, mapn, npwr);

        uint8_t *cf = NULL, *mt = NULL; size_t cfs = 0, mts = 0;
        if (ucp_extract(ucp_path, "tropconf.json", &cf, &cfs) != 0) {
            dbg_log("tl skip conf\n"); continue;
        }

        // Language pick: conf's defaultLanguage → tropmeta_<lang>.json, else
        // en-US, else first tropmeta_* present.
        char meta_name[64] = "tropmeta_en-US.json";
        const char *dl = cf ? strstr((const char *)cf, "\"defaultLanguage\":\"") : NULL;
        if (dl) {
            dl += 18;
            const char *end = strchr(dl, '"');
            if (end && end - dl < 16)
                snprintf(meta_name, sizeof(meta_name), "tropmeta_%.*s.json", (int)(end - dl), dl);
        }
        if (ucp_extract(ucp_path, meta_name, &mt, &mts) != 0) {
            if (strcmp(meta_name, "tropmeta_en-US.json") != 0)
                ucp_extract(ucp_path, "tropmeta_en-US.json", &mt, &mts);
            if (!mt)
                ucp_extract_prefix(ucp_path, "tropmeta_", &mt, &mts, NULL, 0);
        }

        // Per-user unlock state — emit one set entry per uid that has
        // TRPTITLE.DAT, so the client can show/filter by profile.
        int emitted = 0;
        DIR *home = opendir("/user/home");
        if (home) {
            struct dirent *he;
            while ((he = readdir(home)) && count < TRP_MAX_ENTRIES) {
                if (he->d_name[0] == '.') continue;
                char tp[PATH_MAX];
                snprintf(tp, sizeof(tp),
                         "/user/home/%s/trophy2/nobackup/data/%s/TRPTITLE.DAT",
                         he->d_name, npwr);
                uint8_t *trp = NULL; size_t trp_sz = 0;
                if (read_whole_file(tp, &trp, &trp_sz) != 0) continue;

                // Resolve the hex uid to the profile display name — the
                // client shows this instead of the opaque hex string.
                // UserService is daemon IPC → watchdog-wrapped; a wedged
                // call leaks one worker instead of hanging the list reply.
                char uname[32] = {0};
                {
                    static int usvc_init_tried = 0;
                    if (!usvc_init_tried) {
                        usvc_init_tried = 1;
                        wdg_fn_call((void*)sceUserServiceInitialize, NULL, NULL,
                                    NULL, NULL, 10000);
                    }
                    unsigned long uid_n = strtoul(he->d_name, NULL, 16);
                    if (uid_n)
                        wdg_fn_call((void*)sceUserServiceGetUserName,
                                    (void*)(intptr_t)uid_n, uname,
                                    (void*)(uintptr_t)sizeof(uname), NULL, 5000);
                    uname[sizeof(uname) - 1] = 0;
                }

                size_t need = 1 + strlen(npwr) + 1 + strlen(tid) + 1 + strlen(he->d_name)
                            + 1 + strlen(uname)
                            + 4 + cfs + 4 + mts + 4 + trp_sz;
                if (off + need >= cap) { free(trp); break; }

                buf[off++] = (uint8_t)strlen(npwr); memcpy(buf + off, npwr, strlen(npwr)); off += strlen(npwr);
                buf[off++] = (uint8_t)strlen(tid);  memcpy(buf + off, tid, strlen(tid));   off += strlen(tid);
                buf[off++] = (uint8_t)strlen(he->d_name); memcpy(buf + off, he->d_name, strlen(he->d_name)); off += strlen(he->d_name);
                buf[off++] = (uint8_t)strlen(uname); memcpy(buf + off, uname, strlen(uname)); off += strlen(uname);
                uint32_t l;
                l = (uint32_t)cfs;    memcpy(buf + off, &l, 4); off += 4; memcpy(buf + off, cf, cfs);  off += cfs;
                l = (uint32_t)mts;    memcpy(buf + off, &l, 4); off += 4; if (mt) { memcpy(buf + off, mt, mts); off += mts; }
                l = (uint32_t)trp_sz; memcpy(buf + off, &l, 4); off += 4; memcpy(buf + off, trp, trp_sz); off += trp_sz;
                free(trp);
                count++;
                emitted++;
            }
            closedir(home);
        }
        if (emitted == 0 && count < TRP_MAX_ENTRIES) {
            size_t need = 1 + strlen(npwr) + 1 + strlen(tid) + 1 + 1
                        + 4 + cfs + 4 + mts + 4;
            if (off + need < cap) {
                buf[off++] = (uint8_t)strlen(npwr); memcpy(buf + off, npwr, strlen(npwr)); off += strlen(npwr);
                buf[off++] = (uint8_t)strlen(tid);  memcpy(buf + off, tid, strlen(tid));   off += strlen(tid);
                buf[off++] = 0;
                buf[off++] = 0;
                uint32_t l;
                l = (uint32_t)cfs; memcpy(buf + off, &l, 4); off += 4; memcpy(buf + off, cf, cfs); off += cfs;
                l = (uint32_t)mts; memcpy(buf + off, &l, 4); off += 4; if (mt) { memcpy(buf + off, mt, mts); off += mts; }
                l = 0;             memcpy(buf + off, &l, 4); off += 4;
                count++;
            }
        }
        free(cf); free(mt);
    }

    uint16_t c16 = (uint16_t)count;
    memcpy(buf, &c16, 2);
    dbg_kv("tl count=", (unsigned long)count);
    dbg_kv("tl bytes=", (unsigned long)off);
    send_response(session->sock, RESP_DATA, buf, (uint32_t)off);
    free(buf);
}

// "NPWR|entry.png" — raw PNG bytes from the set's UCP (icons on demand).
void handle_trophy_icon(client_session_t *session, const char *arg) {
    if (!arg || !*arg) { send_error(session->sock, "Usage: NPWR|file.png"); return; }
    char npwr[24] = {0};
    const char *bar = strchr(arg, '|');
    if (!bar || bar - arg >= 23) { send_error(session->sock, "Usage: NPWR|file.png"); return; }
    memcpy(npwr, arg, bar - arg);
    const char *entry = bar + 1;
    // Path traversal guard — entry names are flat PNG filenames only.
    if (strchr(entry, '/') || strstr(entry, "..") || !*entry) {
        send_error(session->sock, "Bad entry name");
        return;
    }
    char ucp_path[PATH_MAX];
    if (find_trophy_ucp(npwr, "", ucp_path, sizeof(ucp_path)) != 0) {
        send_error(session->sock, "Trophy set not found");
        return;
    }
    uint8_t *png = NULL; size_t sz = 0;
    if (ucp_extract(ucp_path, entry, &png, &sz) != 0) {
        // Localized icon variants (icon0_ja-JP.png etc.) — fall back to the
        // first icon0* entry when the exact name misses.
        if (strncmp(entry, "icon0", 5) == 0 &&
            ucp_extract_prefix(ucp_path, "icon0", &png, &sz, NULL, 0) != 0) {
            send_error(session->sock, "Icon not found in archive");
            return;
        } else if (strncmp(entry, "icon0", 5) != 0) {
            send_error(session->sock, "Icon not found in archive");
            return;
        }
    }
    send_response(session->sock, RESP_DATA, png, (uint32_t)sz);
    free(png);
}

// ============================================================================
// TROPHY UNLOCK (CMD 0x82) — "unlock:<id|all>" / "lock:<id>"
// Routes through the trophy daemon's own debug API
// (sceNpTrophy2SystemDebugUnlockTrophy → IPMI unlock job) so TRPTITLE.DAT is
// updated by Sony's code path — correct mask, timestamps and section hashes.
//
// The daemon binds the npCommunicationId from the CALLING process, so the
// target game must be RUNNING: we borrow its address space with the same
// PT_ATTACH/register-hijack remote-call machinery as the ShellCore pad borrow.
// ============================================================================
// Trophies one set may have (ids 0..TROPHY_SET_MAX-1). Sets past 256 exist.
#define TROPHY_SET_MAX 1024

// Marker libs that flag a trophy-capable game process. Newer-SDK titles
// (Onimusha WotS, Pragmata) never map libSceNpTrophy2 — their trophy flow runs
// purely through libSceNpUniversalDataSystem — so UDS must qualify too.
static const char *g_trp_marker_libs[] = {
    "libSceNpTrophy2.sprx", "libSceNpTrophy.sprx",
    "libSceNpUniversalDataSystem.sprx", NULL
};
static pid_t trp_proc_marker(pid_t p, uint32_t *tr2h_out, const char **mark) {
    for (int i = 0; g_trp_marker_libs[i]; i++) {
        uint32_t h = 0;
        if (krpc_dynlib_handle(p, g_trp_marker_libs[i], &h) == 0 && h) {
            if (i == 0) *tr2h_out = h;    // keep the NpTrophy2 handle semantics
            if (mark) *mark = g_trp_marker_libs[i];
            return 1;
        }
    }
    return 0;
}
static int running_game_tid(pid_t pid, char tid[16], char *diag, size_t dsz);
static int trp_find_trophy_proc(uint32_t *tr2h_out, char *diag, size_t dsz) {
    if (diag) diag[0] = 0;
    *tr2h_out = 0;
    // Prefer the game executable names.
    static const char *names[] = { "eboot.bin", "eboot", NULL };
    for (int i = 0; names[i]; i++) {
        pid_t p = proc_find_name(names[i]);
        if (p > 0) {
            const char *mark = NULL;
            if (trp_proc_marker(p, tr2h_out, &mark)) {
                if (diag) snprintf(diag + strlen(diag), dsz - strlen(diag),
                                   " via:%s", mark);
                return p;
            }
            if (diag) snprintf(diag + strlen(diag), dsz - strlen(diag),
                               " eboot:%d(noLib)", (int)p);
        }
    }
    // Walk all processes. An eboot-like comm wins ("PS/eboot.bin" in some
    // collections), then a process running under a game's title id (games
    // named "kh02.elf" and the like), then any process with the library.
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    uint8_t *buf = NULL;
    size_t len = 0;
    // the list can grow between asking its size and reading it
    for (int attempt = 0; attempt < 3 && !buf; attempt++) {
        if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || !len) return -1;
        len += len / 2 + 4096;
        buf = malloc(len);
        if (!buf) return -1;
        if (sysctl(mib, 4, buf, &len, NULL, 0) != 0) { free(buf); buf = NULL; }
    }
    if (!buf) return -1;
    pid_t found = -1, titled = -1;
    for (uint8_t *p = buf; p < buf + len; ) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid == getpid() || ki->ki_pid <= 0) continue;
        const char *mark = NULL;
        uint32_t h = 0;
        if (!trp_proc_marker(ki->ki_pid, &h, &mark)) continue;
        if (diag && strlen(diag) < dsz - 48)
            snprintf(diag + strlen(diag), dsz - strlen(diag),
                     " %d:%s(%s)", (int)ki->ki_pid, ki->ki_comm, mark);
        if (strstr(ki->ki_comm, "eboot")) {
            free(buf);
            *tr2h_out = h;
            return ki->ki_pid;
        }
        if (found < 0) found = ki->ki_pid;
        char tid[16] = "", td[64];
        if (titled < 0 && running_game_tid(ki->ki_pid, tid, td, sizeof(td)) == 0 &&
            (!strncmp(tid, "PPSA", 4) || !strncmp(tid, "CUSA", 4)))
            titled = ki->ki_pid;
    }
    free(buf);
    if (titled > 0) found = titled;
    if (found > 0) trp_proc_marker(found, tr2h_out, NULL);
    return found;
}

// Async libSceNpTrophy unlock job. Every NP API call below can wedge inside
// kernel IPC (module load, daemon roundtrip) — they must NEVER run on the
// command thread. The worker writes progress to a shared buffer so a hung
// worker still shows exactly which step blocked.
struct nplib_job {
    volatile int running;
    volatile int step;
    volatile int done;
    int single;                 // -1 = all
    char commid[16];            // optional explicit commId ("" = auto)
    char buf[3072];
    volatile int len;
};
static struct nplib_job g_nplib;
static pthread_mutex_t g_nplib_lock = PTHREAD_MUTEX_INITIALIZER;

static void nplib_log(const char *fmt, ...) {
    if (g_nplib.len >= (int)sizeof(g_nplib.buf) - 160) return;
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(g_nplib.buf + g_nplib.len, sizeof(g_nplib.buf) - g_nplib.len, fmt, ap);
    va_end(ap);
    if (n > 0) g_nplib.len += n;
}

static void *nplib_worker(void *unused) {
    (void)unused;
    pid_t me = getpid();
    uint64_t oa = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);

    // crash pad: a bad signature/segv bounces back here instead of killing
    // the whole payload process.
    wdg_install_handler();
    if (sigsetjmp(t_wdg_jmp, 1) != 0) {
        t_wdg_armed = 0;
        nplib_log("CRASHED at step %d\n", g_nplib.step);
        kernel_set_ucred_authid(me, oa);
        g_nplib.done = 1;
        return NULL;
    }
    t_wdg_armed = 1;

    // hoisted so nplib_out cleanup is safe from every goto
    int (*pGetRunning)(int, void*) = NULL;
    int (*pCreateCtx)(int*, const void*, void*, int) = NULL;
    int (*pCreateHnd)(int*) = NULL;
    int (*pRegister)(int, int, int, int) = NULL;
    int (*pGameInfo)(int, int, void*, int) = NULL;
    int (*pUnlock)(int, int, int, int*) = NULL;
    int (*pDestroyH)(int) = NULL;
    int (*pDestroyC)(int) = NULL;
    int ctx = -1, hnd = -1;

    // --- step 1: resolve helpers. NEVER call sceKernelLoadStartModule — it
    // wedges the whole process in kernel IPC (see get_module_handle note). ---
    g_nplib.step = 1;
    resolve_extendedinfo_functions();
    uint32_t kh = find_kernel_module_handle();
    int (*pKDlsym)(int, const char*, void*) = NULL;
    if (kh) {
        char nb[12]; nid_encode("sceKernelDlsym", nb);
        pKDlsym = (void*)krpc_resolve_sym(me, kh, nb);
        if (!pKDlsym) pKDlsym = (void*)krpc_dlsym_checked(me, kh, "sceKernelDlsym");
    }
    int (*pSysmodLoad)(int) = NULL;
    int (*pSysmodHandle)(int, int*) = NULL;
    uint32_t smh = 0;
    if (krpc_dynlib_handle(me, "libSceSysmodule.sprx", &smh) == 0 && smh) {
        pSysmodLoad   = (void*)krpc_dlsym_checked(me, smh, "sceSysmoduleLoadModuleInternal");
        pSysmodHandle = (void*)krpc_dlsym_checked(me, smh, "sceSysmoduleGetModuleHandleInternal");
    }
    nplib_log("kh=%u dlsym=%p sysmod(load=%p geth=%p) modlist=%p modinfo=%p\n",
              kh, (void*)pKDlsym, (void*)pSysmodLoad, (void*)pSysmodHandle,
              (void*)g_sceKernelGetModuleList, (void*)g_sceKernelGetModuleInfo);

    // --- step 2: sysmodule loads ONLY (LoadStartModule wedges the process) ---
    g_nplib.step = 2;
    int smh22 = 0, smh20 = 0;
    if (pSysmodLoad) {
        int rc;
        rc = pSysmodLoad(0x80000022);
        nplib_log("sysmodLoad(0x80000022)=0x%x\n", rc);
        if (rc == 0 && pSysmodHandle) pSysmodHandle(0x80000022, &smh22);
        rc = pSysmodLoad(0x80000020);
        nplib_log("sysmodLoad(0x80000020)=0x%x\n", rc);
        if (rc == 0 && pSysmodHandle) pSysmodHandle(0x80000020, &smh20);
    }

    // --- step 2b: find dynlib handles. GetModuleList/GetModuleInfo are direct
    // in-process syscalls (no RPC channel) — safe after sysmodule load. ---
    uint32_t th = 0, th1 = 0, th2 = 0;
    if (g_sceKernelGetModuleList && g_sceKernelGetModuleInfo) {
        uint32_t hs[256]; size_t cnt = 0;
        int lrc = g_sceKernelGetModuleList(hs, 256, &cnt);
        nplib_log("GetModuleList rc=%d cnt=%zu\n", lrc, cnt);
        if (lrc == 0) {
            for (size_t i = 0; i < cnt && i < 256; i++) {
                unsigned char mi[0x200]; memset(mi, 0, sizeof(mi));
                *(uint64_t*)mi = sizeof(mi);
                if (g_sceKernelGetModuleInfo(hs[i], mi, sizeof(mi)) != 0) continue;
                const char *nm = (const char*)mi + 8;
                nplib_log("  mod h=%u '%s'\n", hs[i], nm);
                if (strstr(nm, "Trophy2")) { if (!th2) th2 = hs[i]; }
                else if (strstr(nm, "Trophy") || strstr(nm, "trophy")) { if (!th1) th1 = hs[i]; }
            }
        }
    }
    // walk own vmmap — sysmodule-loaded libs appear as file-backed regions
    {
        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, me };
        size_t vsize = 0;
        if (sysctl(mib, 4, NULL, &vsize, NULL, 0) == 0 && vsize) {
            char *vb = malloc(vsize + vsize / 4);
            if (vb) {
                size_t vs2 = vsize + vsize / 4;
                if (sysctl(mib, 4, vb, &vs2, NULL, 0) == 0) {
                    for (char *pp = vb; pp + sizeof(int) <= vb + vs2; ) {
                        struct kinfo_vmentry *kv = (struct kinfo_vmentry *)pp;
                        if (kv->kve_structsize <= 0) break;
                        pp += kv->kve_structsize;
                        if (kv->kve_path[0])
                            nplib_log("  vmmap %llx-%llx '%s' p=%x\n",
                                (unsigned long long)kv->kve_start,
                                (unsigned long long)kv->kve_end,
                                kv->kve_path, kv->kve_protection);
                    }
                }
                free(vb);
            }
        }
    }
    if (!th1) krpc_dynlib_handle(me, "libSceNpTrophy.sprx", &th1);
    if (!th2) krpc_dynlib_handle(me, "libSceNpTrophy2.sprx", &th2);
    nplib_log("handles: trophy=%u trophy2=%u\n", th1, th2);

    // --- step 2c: probe exports via sceKernelDlsym (direct, in-process) ---
    // Candidates: dynlib handles AND the raw sysmodule handles — the kernel
    // dlsym may accept the sysmodule handle namespace directly.
    const char *fam = NULL;
    int cand_h[4] = { (int)th1, (int)th2, smh22, smh20 };
    const char *cand_tag[4] = { "trophy", "trophy2", "sm22", "sm20" };
    if (pKDlsym) {
        for (int i = 0; i < 4; i++) {
            if (!cand_h[i]) continue;
            void *pp = NULL;
            int drc = pKDlsym(cand_h[i], "sceNpTrophyCreateContext", &pp);
            nplib_log("dlsym %s(%d,CreateCtx)=0x%x p=%p\n", cand_tag[i], cand_h[i], drc, pp);
            if (!pp) {
                drc = pKDlsym(cand_h[i], "sceNpTrophy2CreateContext", &pp);
                nplib_log("dlsym %s(%d,2CreateCtx)=0x%x p=%p\n", cand_tag[i], cand_h[i], drc, pp);
                if (pp) { th = cand_h[i]; fam = "sceNpTrophy2"; }
            } else { th = cand_h[i]; fam = "sceNpTrophy"; }
            if (fam) break;
        }
    }
    // last resort: krpc dlsym on the handles we found
    if (!fam) {
        for (int i = 0; i < 4; i++) {
            if (!cand_h[i]) continue;
            intptr_t p1 = (intptr_t)krpc_dlsym_checked(me, cand_h[i], "sceNpTrophyCreateContext");
            intptr_t p2 = (intptr_t)krpc_dlsym_checked(me, cand_h[i], "sceNpTrophy2CreateContext");
            nplib_log("krpc probe %s(h=%d): v1=%lx v2=%lx\n", cand_tag[i], cand_h[i], (long)p1, (long)p2);
            if (p1) { th = cand_h[i]; fam = "sceNpTrophy"; break; }
            if (p2) { th = cand_h[i]; fam = "sceNpTrophy2"; break; }
        }
    }
    nplib_log("th=%u fam=%s\n", th, fam ? fam : "none");
    if (!th || !fam) goto nplib_out;

    // --- step 3: resolve the exports in the detected family ---

    g_nplib.step = 3;
    char sn[96];
    #define NPSYM(field, suffix, proto) do { \
        snprintf(sn, sizeof(sn), "%s%s", fam, suffix); \
        void *pp_ = NULL; \
        int drc_ = pKDlsym ? pKDlsym((int)th, sn, &pp_) : -1; \
        if (!pp_) pp_ = krpc_dlsym_checked(me, th, sn); \
        field = (proto)pp_; \
        nplib_log("  %s rc=%d p=%p\n", sn, drc_, pp_); \
    } while (0)
    NPSYM(pGetRunning, "IntGetRunningTitle", int(*)(int,void*));
    NPSYM(pCreateCtx, "CreateContext", int(*)(int*,const void*,void*,int));
    NPSYM(pCreateHnd, "CreateHandle", int(*)(int*));
    NPSYM(pRegister,  "RegisterContext", int(*)(int,int,int,int));
    NPSYM(pGameInfo,  "GetGameInfo", int(*)(int,int,void*,int));
    NPSYM(pUnlock,    "UnlockTrophy", int(*)(int,int,int,int*));
    NPSYM(pDestroyH,  "DestroyHandle", int(*)(int));
    NPSYM(pDestroyC,  "DestroyContext", int(*)(int));
    #undef NPSYM
    nplib_log("getrun=%p cctx=%p chnd=%p reg=%p ginfo=%p unl=%p dh=%p dc=%p\n",
              (void*)pGetRunning, (void*)pCreateCtx, (void*)pCreateHnd,
              (void*)pRegister, (void*)pGameInfo, (void*)pUnlock,
              (void*)pDestroyH, (void*)pDestroyC);
    if (!pCreateCtx || !pCreateHnd || !pRegister || !pUnlock) goto nplib_out;

    // --- step 4: commId ---
    g_nplib.step = 4;
    unsigned char commid[12];
    memset(commid, 0, sizeof(commid));
    if (g_nplib.commid[0]) {
        size_t cl = strlen(g_nplib.commid);
        memcpy(commid, g_nplib.commid, cl > 11 ? 11 : cl);
        nplib_log("commId='%s' (explicit)\n", g_nplib.commid);
    } else {
        int grc = pGetRunning ? pGetRunning(0, commid) : -1;
        nplib_log("GetRunningTitle=0x%x comm='%.9s' num=%u\n", grc, commid, commid[10]);
        if (grc || !commid[0]) goto nplib_out;
    }

    // --- step 5: context + handle + register ---
    g_nplib.step = 5;
    unsigned char unk[0xa0]; memset(unk, 0, sizeof(unk));
    int rc = pCreateCtx(&ctx, commid, unk, 0);
    nplib_log("CreateContext=0x%x ctx=%d\n", rc, ctx);
    if (rc) goto nplib_out;
    rc = pCreateHnd(&hnd);
    nplib_log("CreateHandle=0x%x hnd=%d\n", rc, hnd);
    if (rc) goto nplib_out;
    rc = pRegister(ctx, hnd, 0, 0);
    nplib_log("RegisterContext=0x%x\n", rc);
    // 0x80553921 = already registered — context still usable, continue.

    // --- step 6: unlock ---
    g_nplib.step = 6;
    int first2 = g_nplib.single, last2 = g_nplib.single;
    if (g_nplib.single < 0) {
        unsigned char gi[0x4a0]; memset(gi, 0, sizeof(gi));
        *(uint32_t*)gi = sizeof(gi);
        int grc2 = pGameInfo ? pGameInfo(ctx, hnd, gi, 0) : -1;
        int count = grc2 == 0 ? (int)*(uint32_t*)(gi + 0xc) : 0;
        nplib_log("GetGameInfo=0x%x count=%d title='%.40s'\n", grc2, count, gi + 0x20);
        first2 = 0; last2 = (count > 0 && count <= 128) ? count - 1 : 127;
    }
    int ok = 0, already = 0, err = 0;
    for (int id = first2; id <= last2; id++) {
        int plat = -1;
        int urc = pUnlock(ctx, hnd, id, &plat);
        if (urc == 0) { ok++; nplib_log("  [%d] UNLOCKED plat=%d\n", id, plat); }
        else if (urc == (int)0x80551611) already++;
        else if (urc == (int)0x80551606) { }
        else { err++; nplib_log("  [%d] rc=0x%x\n", id, urc); }
    }
    nplib_log("done: %d unlocked, %d already, %d err\n", ok, already, err);

nplib_out:
    t_wdg_armed = 0;
    if (pDestroyH && hnd >= 0) pDestroyH(hnd);
    if (pDestroyC && ctx >= 0) pDestroyC(ctx);
    kernel_set_ucred_authid(me, oa);
    g_nplib.done = 1;
    return NULL;
}

// ============================================================================
// REAL TROPHY UNLOCK via the game's own UDS event pipeline.
// Verified on-device: a properly serialized _UnlockTrophy /
// _UpdateTrophyProgress event posted through libSceNpUniversalDataSystem is
// extracted by the UDS daemon into a stat update; the trophy evaluator then
// grants the trophy and fires a real system notification. Critical detail:
// the trophy id must live INSIDE the event's properties object — CreateEvent
// returns that object through its 4th argument (out-param), and the property
// setters must target it. Fields set on the event itself land at the
// messagepack root where the extractor never looks (silent drop).
// ============================================================================

// Bounded substring find — no memmem() in this libc.
static const char *memfind(const char *h, const char *hend, const char *nd) {
    size_t nl = strlen(nd);
    if (!nl) return h;
    for (; h && h + nl <= hend; h++)
        if (!memcmp(h, nd, nl)) return h;
    return NULL;
}

// Per-trophy unlock plan. The event that unlocks a trophy is resolved from
// the game's own stats_extraction.json — NOT hardcoded: Astro Bot feeds
// progressive trophies from custom COUNT__* events with a uint64 "counter"
// property, while Little Nightmares uses _UnlockTrophy/_UpdateTrophyProgress.
// evkind: 0=_UnlockTrophy, 1=_UpdateTrophyProgress, 2=custom event, -1 unknown
typedef struct {
    int id, prog, target, statid, gid;
    int evkind, evwide;          // evwide: 0=i32/other, 1=i64, 2=u32, 3=u64
    long evval;                  // rule's required condition value (-1=none)
                                 // long: selector hashes are uint32 > INT_MAX
    int evbase;                  // event schema declares $.counterBase
    int evcwide;
    long evcval;                 // condition prop dtype + value (when separate)
    char evname[64], evprop[64], evcprop[64]; // evcprop: condition prop name
    char evsval[64];             // non-numeric condition value ("" = none)
} trop_ent_t;

// Scan the "trophies" array. Each entry that carries an "unlockCondition" is
// a trophy (group records share the "id" key but lack it). Returns count or -1.
static int tropconf_parse(const uint8_t *j, size_t n, trop_ent_t *out, int cap) {
    const char *end = (const char *)j + n;
    const char *s = memfind((const char *)j, end, "\"trophies\"");
    if (!s) return -1;
    int cnt = 0;
    while (cnt < cap && (s = memfind(s, end, "\"id\":\"")) != NULL) {
        const char *q = s + 6;
        const char *nx = memfind(q, end, "\"id\":\"");
        const char *lim = nx ? nx : end;
        if (!memfind(q, lim, "\"unlockCondition\"")) { s = q; continue; }
        out[cnt].id = atoi(q);
        out[cnt].prog = memfind(q, lim, "\"progressive\":true") != NULL;
        out[cnt].target = 1;
        out[cnt].statid = -1;
        const char *tv = memfind(q, lim, "\"targetValue\":\"");
        if (tv) { int t = atoi(tv + 15); if (t > 0) out[cnt].target = t; }
        const char *si = memfind(q, lim, "\"udsStatId\":\"");
        if (si) out[cnt].statid = atoi(si + 13);
        out[cnt].gid = 0;
        const char *gi = memfind(q, lim, "\"groupId\":\"");
        if (gi) out[cnt].gid = atoi(gi + 11);
        out[cnt].evkind = -1; out[cnt].evwide = 0; out[cnt].evval = -1;
        out[cnt].evbase = 0;
        out[cnt].evname[0] = 0; out[cnt].evprop[0] = 0; out[cnt].evsval[0] = 0;
        cnt++;
        s = q;
    }
    return cnt;
}

// stats_extraction.json: locate the rule that feeds stat `sid` — a rule's
// action.output.statId == sid — and return its condition.eventName plus the
// action.input property path (e.g. "counter" from "$.counter"). Prefers the
// standard trophy events over custom ones and skips reset rules. Events with
// "Clear"/"eset" in the name (StageClear, PresetSelected) are usually real
// triggers, so they are used when nothing else feeds the stat.
// Returns 1 on hit.
static int udsrule_for_stat(const uint8_t *j, size_t n, int sid,
                            char *evname, size_t esz, char *prop, size_t psz,
                            long *cval, char *cprop, size_t csz,
                            char *sval, size_t ssz) {
    const char *end = (const char *)j + n;
    const char *s = (const char *)j;
    int kind = -1;
    char best_ev[64] = "", best_prop[64] = "", best_cprop[64] = "";
    char best_sval[64] = "";
    long best_val = -1;
    while ((s = memfind(s, end, "\"statId\"")) != NULL) {
        const char *q = s + 8;
        while (q < end && (*q == ' ' || *q == ':')) q++;
        if (atoi(q) != sid) { s = q; continue; }
        // rule starts at the nearest "ruleId" before this statId
        const char *rs = (const char *)j;
        for (const char *m = memfind(rs, s, "\"ruleId\""); m;
             m = memfind(m + 1, s, "\"ruleId\""))
            rs = m;
        // eventName: the last "eventName" string value within [rs, s)
        const char *ev = NULL;
        for (const char *m = memfind(rs, s, "\"eventName\""); m;
             m = memfind(m + 1, s, "\"eventName\"")) {
            const char *v = m + 11;
            while (v < end && (*v == ' ' || *v == ':')) v++;
            if (v < end && *v == '"') ev = v + 1;
        }
        if (!ev) { s = q; continue; }
        const char *ne = strchr(ev, '"');
        if (!ne || ne - ev >= 64) { s = q; continue; }
        char en[64]; memcpy(en, ev, ne - ev); en[ne - ev] = 0;
        if (!strncmp(en, "reset", 5) || strstr(en, "Reset") ||
            strstr(en, "_reset")) { s = q; continue; }
        // Condition property: "path":"$.X" + "value":N — rules like Onimusha's
        // UnlockTrophy fire only when the property equals a specific value
        // (per-trophy id), and they carry no action.input at all. The path is
        // the property to set and the value is what we must post.
        const char *cp = NULL;
        for (const char *m = memfind(rs, s, "\"path\""); m;
             m = memfind(m + 1, s, "\"path\"")) {
            const char *v = m + 6;
            while (v < end && (*v == ' ' || *v == ':')) v++;
            if (v + 2 < end && v[0] == '"' && v[1] == '$' && v[2] == '.')
                cp = v + 3;
        }
        long cv = -1;
        char sv[64] = "";
        for (const char *m = memfind(rs, s, "\"value\""); m;
             m = memfind(m + 1, s, "\"value\"")) {
            const char *v = m + 7;
            while (v < end && (*v == ' ' || *v == ':')) v++;
            if (v < end && (*v == '"' || (*v >= '0' && *v <= '9') || *v == '-')) {
                sv[0] = 0;
                if (*v == '"') {
                    v++;
                    const char *d = (v < end && *v == '-') ? v + 1 : v;
                    const char *w = d;
                    while (w < end && *w >= '0' && *w <= '9') w++;
                    if (!(w > d && w < end && *w == '"')) {   // not a number
                        const char *qe = memchr(v, '"', end - v);
                        if (qe && qe - v < (long)sizeof(sv)) {
                            memcpy(sv, v, qe - v); sv[qe - v] = 0;
                        }
                    }
                }
                // strtoll: selector hashes exceed INT_MAX (Ratchet's
                // TrophyCodeNameHash values are full uint32) — atoi
                // truncates them negative, the >=0 post guard then wrote 0
                // and the daemon dropped every event at extraction.
                cv = strtoll(v, NULL, 10);
            }
        }
        // input prop: the last "input": "$.X" within [rs, s)
        const char *ip = NULL;
        for (const char *m = memfind(rs, s, "\"input\""); m;
             m = memfind(m + 1, s, "\"input\"")) {
            const char *v = m + 7;
            while (v < end && (*v == ' ' || *v == ':')) v++;
            if (v + 2 < end && v[0] == '"' && v[1] == '$' && v[2] == '.')
                ip = v + 3;
        }
        char pp[64] = "", cq[64] = "";
        // Two-prop rules (Ratchet-style SetTrophyProgress): the condition
        // carries the selector prop (TrophyCodeNameHash=<hash>) while the
        // action input carries the value prop (Progress). Both must be set
        // on the posted event or the daemon never matches the rule.
        if (ip && cp && strncmp(ip, cp, 64)) {
            const char *pe = strchr(ip, '"');
            if (pe && pe - ip < 64) { memcpy(pp, ip, pe - ip); pp[pe - ip] = 0; }
            pe = strchr(cp, '"');
            if (pe && pe - cp < 64) { memcpy(cq, cp, pe - cp); cq[pe - cp] = 0; }
        } else {
            const char *sel = ip ? ip : cp;
            if (sel) {
                const char *pe = strchr(sel, '"');
                if (pe && pe - sel < 64) { memcpy(pp, sel, pe - sel); pp[pe - sel] = 0; }
            }
        }
        int k = !strcmp(en, "_UnlockTrophy") ? 0
              : !strcmp(en, "_UpdateTrophyProgress") ? 1
              : (strstr(en, "eset") || strstr(en, "lear")) ? 3 : 2;
        if (kind < 0 || k < kind) {
            kind = k;
            snprintf(best_ev, sizeof(best_ev), "%s", en);
            snprintf(best_prop, sizeof(best_prop), "%s", pp);
            snprintf(best_cprop, sizeof(best_cprop), "%s", cq);
            snprintf(best_sval, sizeof(best_sval), "%s", sv);
            best_val = cv;
        }
        s = q;
    }
    if (kind < 0) return 0;
    snprintf(evname, esz, "%s", best_ev);
    snprintf(prop, psz, "%s", best_prop);
    if (cprop) snprintf(cprop, csz, "%s", best_cprop);
    if (cval) *cval = best_val;
    if (sval) snprintf(sval, ssz, "%s", best_sval);
    return 1;
}

// events_definition.json: is property `prop` of event `ev` declared 64-bit
// (int64/uint64)? Needed to pick SetInt32 vs SetInt64 — the daemon validates
// the messagepack type against the schema.
// Returns the property's declared type: 0=int32/other,
// 1=int64, 2=uint32, 3=uint64, 4=string. NB "uint64"/"uint32" contain the
// "int64"/"int32" substrings — the unsigned tests must run first.
static int udsprop_dtype(const uint8_t *j, size_t n,
                         const char *ev, const char *prop) {
    const char *end = (const char *)j + n;
    char nk[96];
    snprintf(nk, sizeof(nk), "\"%s\"", ev);
    const char *e = memfind((const char *)j, end, nk);   // matches eventName value
    if (!e) return 0;
    snprintf(nk, sizeof(nk), "\"$.%s\"", prop);
    const char *pp = memfind(e, end, nk);
    if (!pp) return 0;
    const char *lim = pp + 200 < end ? pp + 200 : end;
    const char *dt = memfind(pp, lim, "\"dataType\"");
    if (!dt) return 0;
    const char *dlim = dt + 40 < end ? dt + 40 : end;
    if (memfind(dt, dlim, "uint64")) return 3;
    if (memfind(dt, dlim, "uint32")) return 2;
    if (memfind(dt, dlim, "int64")) return 1;
    if (memfind(dt, dlim, "string") || memfind(dt, dlim, "String")) return 4;
    return 0;
}

// Does the event's own definition declare "$.<prop>"? Limits the scan to the
// event block (up to the next "eventName") so a prop from another event's
// schema doesn't leak in.
static int udsev_has_prop(const uint8_t *j, size_t n,
                          const char *ev, const char *prop) {
    const char *end = (const char *)j + n;
    char nk[96];
    snprintf(nk, sizeof(nk), "\"%s\"", ev);
    const char *e = memfind((const char *)j, end, nk);
    if (!e) return 0;
    const char *nx = memfind(e + 1, end, "\"eventName\"");
    const char *lim = nx ? nx : end;
    snprintf(nk, sizeof(nk), "\"$.%s\"", prop);
    return memfind(e, lim, nk) != NULL;
}

// pid → title_id via sceKernelGetAppInfo. The field offset varies across
// app_info layouts — find the "AAAA#####" pattern (PPSA/CUSA/NPXS…) inside
// the returned struct instead of trusting a fixed offset.
static int running_game_tid(pid_t pid, char tid[16], char *diag, size_t dsz) {
    resolve_appmgr_functions();
    if (!g_sceKernelGetAppInfo) {
        snprintf(diag, dsz, "noGetAppInfo"); return -1;
    }
    app_info_t ai; memset(&ai, 0, sizeof(ai));
    int grc = g_sceKernelGetAppInfo(pid, &ai);
    tid[0] = 0;
    const uint8_t *raw = (const uint8_t *)&ai;
    for (size_t i = 0; i + 9 <= sizeof(ai) && !tid[0]; i++) {
        int ok = 1;
        for (int k = 0; k < 4; k++)
            if (raw[i + k] < 'A' || raw[i + k] > 'Z') { ok = 0; break; }
        if (!ok) continue;
        for (int k = 4; k < 9; k++)
            if (raw[i + k] < '0' || raw[i + k] > '9') { ok = 0; break; }
        if (ok) { memcpy(tid, raw + i, 9); tid[9] = 0; }
    }
    if (grc != 0 || !tid[0]) {
        snprintf(diag, dsz, "appinfo rc=%d raw='%.24s'", grc, (const char *)raw);
        return -1;
    }
    return 0;
}

// The running game's tropconf.json: tid → npbind.dat → NPWR → registered
// TROPHY.UCP (appmeta/user-app fallbacks).
static int running_game_tropconf(pid_t pid, uint8_t **out, size_t *out_sz,
                                 char *diag, size_t dsz) {
    *out = NULL; *out_sz = 0;
    char tid[16];
    if (running_game_tid(pid, tid, diag, dsz) != 0) return -1;
    char npwr[24] = {0}, pb[PATH_MAX];
    snprintf(pb, sizeof(pb), "/system_data/priv/appmeta/%s/trophy2/npbind.dat", tid);
    if (!npbind_npwr(pb, npwr)) {
        snprintf(pb, sizeof(pb), "/user/app/%s/sce_sys/trophy2/npbind.dat", tid);
        npbind_npwr(pb, npwr);
    }
    char ucp[PATH_MAX];
    if (find_trophy_ucp(npwr, tid, ucp, sizeof(ucp)) != 0) {
        snprintf(diag, dsz, "noUCP tid=%s npwr=%s", tid, npwr); return -1;
    }
    int rc = ucp_extract(ucp, "tropconf.json", out, out_sz);
    if (rc != 0) snprintf(diag, dsz, "ucp=%s noTropconf", ucp);
    else snprintf(diag, dsz, "ucp=%s sz=%zu", ucp, *out_sz);
    return rc;
}

// The running game's uds00.ucp member (stats_extraction.json etc.) —
// /user/app/<tid>/sce_sys/uds/ or the appmeta copy. First-gen UDS titles
// (Astro's Playroom PPSA01325) ship NO uds00.ucp on disk — the daemon keeps
// the registered schema package at /user/np_uds/nobackup/conf/<NPWR>/uds.ucp,
// reached via tid → npbind.dat → NPWR.
static int running_game_uds_member(pid_t pid, const char *name,
                                   uint8_t **out, size_t *out_sz) {
    *out = NULL; *out_sz = 0;
    char tid[16], diag[64];
    if (running_game_tid(pid, tid, diag, sizeof(diag)) != 0) return -1;
    char ucp[PATH_MAX];
    snprintf(ucp, sizeof(ucp), "/system_data/priv/appmeta/%s/uds/uds00.ucp", tid);
    if (!file_exists(ucp))
        snprintf(ucp, sizeof(ucp), "/user/app/%s/sce_sys/uds/uds00.ucp", tid);
    if (!file_exists(ucp)) {
        char npwr[24] = {0}, pb[PATH_MAX];
        snprintf(pb, sizeof(pb), "/system_data/priv/appmeta/%s/trophy2/npbind.dat", tid);
        if (!npbind_npwr(pb, npwr)) {
            snprintf(pb, sizeof(pb), "/user/app/%s/sce_sys/trophy2/npbind.dat", tid);
            npbind_npwr(pb, npwr);
        }
        if (!npwr[0]) {
            snprintf(pb, sizeof(pb), "/system_data/priv/appmeta/%s/uds/npbind.dat", tid);
            npbind_npwr(pb, npwr);
        }
        if (npwr[0])
            snprintf(ucp, sizeof(ucp),
                     "/user/np_uds/nobackup/conf/%s/uds.ucp", npwr);
        if (!npwr[0] || !file_exists(ucp)) return -1;
    }
    return ucp_extract(ucp, name, out, out_sz);
}

// Defined further below (next to trp_lock_file). Returns files edited.
static int trophy_force_unlock_file(const char *npwr, int tid, int gid,
                                    char *diag, size_t dsz);

// PostEvent signature probe. On 13.60+ option 1 is the stat-extraction
// signature; on FW 5.50 option 1 is rejected with 0x80553102 (invalid
// argument) and option 0 — the journaled 7.6.0 signature — is the one that
// awards. Try 1 first, fall back to 0; *opt_out reports which one worked
// (-1 if both failed).
static long uds_post_try(rpc_sess_t *s, intptr_t f_post, int32_t c, int32_t h,
                         long ev, int *opt_out) {
    static const int opts[2] = { 1, 0 };
    long rp = -1;
    *opt_out = -1;
    for (int i = 0; i < 2 && (int32_t)rp < 0 && !s->dead; i++) {
        rp = rpc_call(s, f_post, c, h, ev, opts[i], 0, 0);
        if ((int32_t)rp >= 0) *opt_out = opts[i];
    }
    return rp;
}

// Query the daemon's own unlock state for one trophy via the borrowed
// Trophy2 pair (GetTrophyInfo). Returns 1 = unlocked, 0 = locked,
// -1 = query impossible (no pair / call failed).
static int t2_query_unlocked(rpc_sess_t *s, pid_t pid, intptr_t f_tti,
                             int32_t tctx, int32_t thnd, int tid) {
    if (f_tti <= 0 || tctx <= 0 || thnd <= 0) return -1;
    long rt = rpc_call(s, f_tti, tctx, thnd, tid,
                       s->scratch + 0x400, s->scratch + 0xa00, 0);
    if ((int32_t)rt < 0) return -1;
    uint32_t un = 0;
    rpc_read(pid, s->scratch + 0xa04, &un, 4);
    return un != 0;
}

// One UDS session in the game process → per-trophy events. want_all posts
// every entry in the game's tropconf (each with its own event type/target);
// a single id uses its tropconf entry, or — if the config can't be read —
// both event shapes in turn (the extractor only applies the rule whose
// eventName matches that trophy's stat, so the unmatched post is a no-op).
static void uds_trophy_unlock(client_session_t *session, int want_all, int want_id) {
    pid_t me = getpid();
    time_t t_start = time(NULL);
    uint64_t oa = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);
    char cand[256]; uint32_t th = 0;
    pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
    if (pid <= 0) {
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock, "no trophy-capable game running — launch the title first");
        return;
    }
    uint32_t uh = 0;
    krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
    // NID-based resolution (krpc_resolve_by_name) — NID-only exports like
    // libSceNpUniversalDataSystem are invisible to dlsym-by-name.
    intptr_t f_init = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemInitialize") : 0;
    intptr_t f_cctx = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateContext") : 0;
    intptr_t f_chnd = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateHandle") : 0;
    intptr_t f_reg  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemRegisterContext") : 0;
    intptr_t f_cev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateEvent") : 0;
    intptr_t f_si3  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt32") : 0;
    if (f_si3 <= 0 && uh)
        f_si3 = krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt64");
    intptr_t f_post = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemPostEvent") : 0;
    intptr_t f_dev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyEvent") : 0;
    intptr_t f_dh   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyHandle") : 0;
    intptr_t f_dc   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyContext") : 0;
    intptr_t f_si64 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt64") : 0;
    intptr_t f_su64 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetUInt64") : 0;
    intptr_t f_su32 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetUInt32") : 0;
    intptr_t f_ss = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetString") : 0;
    // NP callback pump — the daemon only processes the posted event queue /
    // delivers trophy notifications when the game-side NP runtime is pumped
    // (verified against a working trophy unlocker, which pumps
    // sceNpCheckCallback around RegisterContext and after every post).
    intptr_t f_chk = 0;
    {
        const char *npmods[] = { "libSceNpManager.sprx", "libSceNpUtility.sprx",
                                 "libSceNp.sprx", NULL };
        for (int i = 0; npmods[i] && !f_chk; i++) {
            uint32_t nh = 0;
            if (krpc_dynlib_handle(pid, npmods[i], &nh) == 0 && nh)
                f_chk = krpc_resolve_by_name(pid, nh, "sceNpCheckCallback");
        }
    }
    if (!uh || f_cctx <= 0 || f_chnd <= 0 || f_cev <= 0 || f_si3 <= 0 || f_post <= 0) {
        kernel_set_ucred_authid(me, oa);
        char errmsg[512];
        snprintf(errmsg, sizeof(errmsg),
            "UDS resolve failed: uh=%u init=%lx cctx=%lx chnd=%lx reg=%lx cev=%lx si3=%lx post=%lx",
            uh, (long)f_init, (long)f_cctx, (long)f_chnd, (long)f_reg,
            (long)f_cev, (long)f_si3, (long)f_post);
        send_error(session->sock, errmsg);
        return;
    }
    rpc_sess_t s;
    if (rpc_attach(&s, pid, f_cctx) != 0 || s.dead) {
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock, "remote attach to game process failed");
        return;
    }
    // foreground user — the trophy profile the events must credit
    uint32_t uid = 0;
    uint32_t ush = 0;
    if (krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush) == 0 && ush) {
        intptr_t f_fg = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        if (f_fg && !s.dead) {
            rpc_call(&s, f_fg, s.scratch + 0x40, 0, 0, 0, 0, 0);
            rpc_read(pid, s.scratch + 0x40, &uid, 4);
        }
    }
    if (!uid) {
        DIR *home = opendir("/user/home");
        if (home) {
            struct dirent *he;
            while ((he = readdir(home))) {
                if (he->d_name[0] == '.') continue;
                uid = (uint32_t)strtoul(he->d_name, NULL, 16);
                if (uid) break;
            }
            closedir(home);
        }
    }
    // Borrow the game's own registered UDS ctx/hnd from the singleton table
    // BEFORE creating our fresh ctx/hnd — otherwise CreateHandle pollutes
    // the table and the scan picks up our handle instead of the game's.
    int32_t game_ctx = 0, game_hnd = 0;
    int game_hnd_minted = 0;
    intptr_t ubase = f_post - 0x9c90;
    intptr_t singleton = 0;
    if (ubase > 0 && !s.dead) rpc_read(pid, ubase + 0x24088, &singleton, 8);
    if (singleton && !s.dead) {
        for (intptr_t sl = singleton + 0x28; sl <= singleton + 0x160 && !game_ctx; sl += 8) {
            intptr_t node = 0; rpc_read(pid, sl, &node, 8);
            if (!node) continue;
            int32_t cid = 0; uint8_t act = 0;
            rpc_read(pid, node + 8, &cid, 4); rpc_read(pid, node + 0x14, &act, 1);
            if (cid > 0 && act) game_ctx = cid;
        }
        for (intptr_t sl = singleton + 0x8; sl <= singleton + 0x800 && !game_hnd; sl += 8) {
            intptr_t node = 0; rpc_read(pid, sl, &node, 8);
            if (!node || (node & 0xf) || node < 0x100000 || (uintptr_t)node > 0x800000000000ULL) continue;
            int32_t cid = 0; uint8_t act = 0;
            rpc_read(pid, node + 8, &cid, 4); rpc_read(pid, node + 0x14, &act, 1);
            if (cid >= 0x20000 && cid < 0x40000 && act) game_hnd = cid;
        }
        if (game_ctx > 0 && game_hnd <= 0 && !s.dead) {
            int32_t fh = 0;
            rpc_call(&s, f_chnd, s.scratch + 0x50, 0, 0, 0, 0, 0);
            rpc_read(pid, s.scratch + 0x50, &fh, 4);
            if (fh > 0 && f_reg > 0) {
                rpc_call(&s, f_reg, game_ctx, fh, 0, 0, 0, 0);
                game_hnd = fh;
                game_hnd_minted = 1;
            }
        }
    }
    // Create a fresh UDS context+handle as fallback and for journal flush.
    int32_t ctx = 0, hnd = 0;
    long rc_cc = -1, rc_ch = -1, rc_reg = -1;
    if (!s.dead) rc_cc = rpc_call(&s, f_cctx, s.scratch, uid, 0, 0, 0, 0);
    if (!s.dead) rpc_read(pid, s.scratch, &ctx, 4);
    if (!s.dead) rc_ch = rpc_call(&s, f_chnd, s.scratch + 8, 0, 0, 0, 0, 0);
    if (!s.dead) rpc_read(pid, s.scratch + 8, &hnd, 4);
    if (ctx > 0 && hnd > 0 && f_reg > 0 && !s.dead)
        rc_reg = rpc_call(&s, f_reg, ctx, hnd, 0, 0, 0, 0);
    if (ctx <= 0 || hnd <= 0 || s.dead) {
        if (hnd > 0 && f_dh > 0 && !s.dead) rpc_call(&s, f_dh, hnd, 0, 0, 0, 0, 0);
        if (ctx > 0 && f_dc > 0 && !s.dead) rpc_call(&s, f_dc, ctx, 0, 0, 0, 0, 0);
        if (game_hnd_minted && game_hnd > 0 && f_dh > 0 && !s.dead)
            rpc_call(&s, f_dh, game_hnd, 0, 0, 0, 0, 0);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock, "UDS context/handle setup failed in game process");
        return;
    }
    // event name + property key strings, staged in the remote scratch page
    intptr_t st_unl = s.scratch + 0x100, st_tid = s.scratch + 0x120;
    intptr_t st_upg = s.scratch + 0x160, st_tpg = s.scratch + 0x180;
    rpc_write(pid, st_unl, "_UnlockTrophy", 14);
    rpc_write(pid, st_tid, "_trophy_id", 11);
    rpc_write(pid, st_upg, "_UpdateTrophyProgress", 22);
    rpc_write(pid, st_tpg, "_trophy_progress", 17);

    // Work list: the running game's own tropconf decides event type+target.
    trop_ent_t *plan = (trop_ent_t *)malloc(TROPHY_SET_MAX * sizeof(trop_ent_t));
    trop_ent_t *work = (trop_ent_t *)malloc(TROPHY_SET_MAX * sizeof(trop_ent_t));
    if (!plan || !work) {
        free(plan); free(work);
        if (f_dh > 0) rpc_call(&s, f_dh, hnd, 0, 0, 0, 0, 0);
        if (f_dc > 0) rpc_call(&s, f_dc, ctx, 0, 0, 0, 0, 0);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock, "out of memory");
        return;
    }
    char conf_diag[256] = "n/a";
    int np = -1;
    uint8_t *cf = NULL; size_t cfs = 0;
    if (running_game_tropconf(pid, &cf, &cfs, conf_diag, sizeof(conf_diag)) == 0)
        np = tropconf_parse(cf, cfs, plan, TROPHY_SET_MAX);
    if (cf) free(cf);
    if (want_all && np <= 0) {
        free(plan); free(work);
        if (f_dh > 0) rpc_call(&s, f_dh, hnd, 0, 0, 0, 0, 0);
        if (f_dc > 0) rpc_call(&s, f_dc, ctx, 0, 0, 0, 0, 0);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock,
            "cannot read the running game's trophy config — unlock-all needs it");
        return;
    }

    int nw = 0;
    if (want_all) { memcpy(work, plan, np * sizeof(trop_ent_t)); nw = np; }
    else {
        work[0].id = want_id; work[0].prog = -1; work[0].target = 1;
        work[0].statid = -1; work[0].gid = 0; work[0].evkind = -1;
        work[0].evwide = 0; work[0].evval = -1; work[0].evbase = 0;
        work[0].evcwide = 0; work[0].evcval = -1; work[0].evcprop[0] = 0;
        work[0].evname[0] = 0; work[0].evprop[0] = 0; work[0].evsval[0] = 0;
        if (np > 0)
            for (int i = 0; i < np; i++)
                if (plan[i].id == want_id) { work[0] = plan[i]; break; }
        nw = 1;
    }
    free(plan);

    // Resolve each trophy's real extractor event from the game's own
    // stats_extraction.json (uds00.ucp): udsStatId → eventName + input prop.
    // Games differ — Astro Bot feeds progressive trophies from COUNT__*
    // counter events, LNEE from _UnlockTrophy/_UpdateTrophyProgress. No rule
    // → fall back to the conf's progressive flag, or both standard events.
    uint8_t *xj = NULL, *ej = NULL; size_t xn = 0, ejn = 0;
    running_game_uds_member(pid, "stats_extraction.json", &xj, &xn);
    running_game_uds_member(pid, "events_definition.json", &ej, &ejn);
    for (int i = 0; i < nw; i++) {
        work[i].evkind = -1;
        if (work[i].statid >= 0 && xj) {
            char ev[64] = "", pr[64] = "";
            if (udsrule_for_stat(xj, xn, work[i].statid,
                                 ev, sizeof(ev), pr, sizeof(pr), &work[i].evval,
                                 work[i].evcprop, sizeof(work[i].evcprop),
                                 work[i].evsval, sizeof(work[i].evsval))) {
                snprintf(work[i].evname, sizeof(work[i].evname), "%s", ev);
                snprintf(work[i].evprop, sizeof(work[i].evprop), "%s", pr);
                work[i].evkind = !strcmp(ev, "_UnlockTrophy") ? 0
                               : !strcmp(ev, "_UpdateTrophyProgress") ? 1 : 2;
                work[i].evwide = (ej && work[i].evprop[0])
                    ? udsprop_dtype(ej, ejn, ev, pr) : 0;
                work[i].evcwide = (ej && work[i].evcprop[0])
                    ? udsprop_dtype(ej, ejn, ev, work[i].evcprop) : 0;
                work[i].evcval = work[i].evcprop[0] ? work[i].evval : -1;
                work[i].evbase = ej
                    ? udsev_has_prop(ej, ejn, ev, "counterBase") : 0;
            }
        }
        if (work[i].evkind < 0 && work[i].prog >= 0)
            work[i].evkind = work[i].prog;
    }
    if (xj) free(xj); if (ej) free(ej);

    // The daemon extracts custom events at activity boundaries, not on
    // every sceNpCheckCallback pump — so post a synthetic activityEnd to
    // trigger the extraction pass.  This now includes COUNT-* events: their
    // stats use "latest" aggregation, and since the counter fix posts the
    // trophy's target value, the re-evaluation MEETS the threshold instead
    // of clearing it (the old counter=0 posts made activityEnd wipe edits —
    // that is no longer the case).
    int need_extract = 0;
    for (int i = 0; i < nw; i++)
        if (work[i].evkind == 2)
            need_extract = 1;

    // Up to 64 bytes each, clear of the activity buffers at 0x1c0-0x210.
    intptr_t st_dev = s.scratch + 0x500;   // custom event name (per entry)
    intptr_t st_dpp = s.scratch + 0x540;   // custom property name
    intptr_t st_sval = s.scratch + 0x580;  // string condition value

    char r2[6144];
    int o2 = snprintf(r2, sizeof(r2), "pid=%d ctx=%d hnd=%d gc=%d gh=%d cc=%lx ch=%lx reg=%lx plan=%d conf=%s",
                      (int)pid, ctx, hnd, game_ctx, game_hnd, rc_cc, rc_ch, rc_reg, np, conf_diag);
    // NPWR id of the running set — lifted from the tropconf path embedded
    // in conf_diag ("ucp=/user/trophy2/nobackup/conf/NPWR24170_00/TROPHY.UCP").
    char npwr[24] = "";
    {
        const char *nps = strstr(conf_diag, "NPWR");
        if (nps) {
            size_t nl = 0;
            while (nps[nl] && nps[nl] != '/' && nps[nl] != ' ' &&
                   nl < sizeof(npwr) - 1)
                nl++;
            memcpy(npwr, nps, nl); npwr[nl] = 0;
        }
    }
    int ok = 0, fail = 0;
    int req_ids[TROPHY_SET_MAX], req_gid[TROPHY_SET_MAX];
    uint8_t layer[TROPHY_SET_MAX];
    memset(layer, 0, sizeof(layer));
    int nreq = 0;
    // Open OUR OWN activity on the game's ctx (unique id "ps5suite") so the
    // custom stat events (COUNT-*) are counted by the extraction: stat-based
    // trophies need their events inside an activity, otherwise the daemon
    // drops them at commit (the 41/49 wall — the 8 COUNT ones never persist).
    // A distinct activityId is CRITICAL: posting activityEnd with the game's
    // own id closed its real activity and killed the session; ours is new.
    intptr_t st_act = s.scratch + 0x1c0, st_aid = s.scratch + 0x1d0;
    if (f_ss > 0 && game_ctx > 0 && game_hnd > 0 && !s.dead) {
        rpc_write(pid, st_act, "activityStart", 14);
        rpc_write(pid, st_aid, "activityId", 11);
        uint64_t aev = 0;
        rpc_call(&s, f_cev, st_act, 0, s.scratch + 0x1e8, s.scratch + 0x1f0, 0, 0);
        rpc_read(pid, s.scratch + 0x1e8, &aev, 8);
        uint64_t apobj = 0;
        rpc_read(pid, s.scratch + 0x1f0, &apobj, 8);
        if (!apobj) apobj = aev;
        if (aev && !s.dead) {
            intptr_t vid = s.scratch + 0x1f8;
            rpc_write(pid, vid, "ps5suite", 9);
            rpc_call(&s, f_ss, (long)apobj, st_aid, vid, 0, 0, 0);
            int aopt = -1;
            uds_post_try(&s, f_post, game_ctx, game_hnd, (long)aev, &aopt);
            if (f_dev > 0) rpc_call(&s, f_dev, (long)aev, 0, 0, 0, 0, 0);
        }
    }
    for (int i = 0; i < nw && !s.dead; i++) {
        int id = work[i].id, target = work[i].target;
        int posted = 0;
        if (nreq < TROPHY_SET_MAX) { req_ids[nreq] = id; req_gid[nreq] = work[i].gid; nreq++; }
        // Verified live (ASTRO BOT 50/50): custom counter events DO award —
        // the daemon extracts $.counter into the stat (latest agg), evaluates
        // unlockCondition "stat ge target" at activity commit and writes the
        // earned row itself. The old misses were schema-type bugs: counter is
        // uint64 and a SetInt64 post gets dropped at extraction. _UnlockTrophy
        // is still ignored for progressive:true trophies, and
        // _UpdateTrophyProgress is attempted too as belt & suspenders.
        int kinds[4]; int natt = 0;
        if (work[i].evkind == 0) { kinds[natt++] = 0; kinds[natt++] = 1; }
        else if (work[i].evkind > 0) { kinds[natt++] = work[i].evkind; kinds[natt++] = 1; kinds[natt++] = 0; }
        else { kinds[natt++] = 0; kinds[natt++] = 1; }
        for (int t = 0; t < natt && !s.dead; t++) {
            int k = kinds[t];
            intptr_t nev = (k == 1) ? st_upg : st_unl;
            if (k == 2) {
                rpc_write(pid, st_dev, work[i].evname,
                          strlen(work[i].evname) + 1);
                nev = st_dev;
            }
            uint64_t ev = 0, pobj = 0;
            rpc_call(&s, f_cev, nev, 0,
                     s.scratch + 0x10, s.scratch + 0x60, 0, 0);
            rpc_read(pid, s.scratch + 0x10, &ev, 8);
            rpc_read(pid, s.scratch + 0x60, &pobj, 8);
            if (!pobj) pobj = ev;
            if (!ev || s.dead) {
                if (o2 < (int)sizeof(r2) - 200)
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2, " [id%d cev-fail]", id);
                break;
            }
            const char *knm = k == 2 ? work[i].evname
                            : (k == 1 ? "prog" : "unlock");
            if (k == 2) {
                rpc_write(pid, st_dpp, work[i].evprop,
                          strlen(work[i].evprop) + 1);
                // The daemon validates the messagepack property type against
                // the schema — a uint64 property set via SetInt64 is dropped
                // at extraction, which is why the COUNT stats never moved.
                intptr_t fset = f_si3;
                if (work[i].evwide == 3 && f_su64 > 0) fset = f_su64;
                else if (work[i].evwide == 2 && f_su32 > 0) fset = f_su32;
                else if (work[i].evwide == 1 && f_si64 > 0) fset = f_si64;
                // COUNT-style events carry the increment in the event itself:
                // the rule has no value (0), so the counter must be the
                // trophy's target — otherwise the daemon extracts stat += 0,
                // never meets the threshold, and wipes the unlock at the
                // next session flush (ASTRO BOT wipe, journal showed
                // "counter": 0).  Condition-value rules (Onimusha-style)
                // keep their explicit evval.  Two-prop rules (Ratchet's
                // SetTrophyProgress): the condition value feeds the selector
                // prop (TrophyCodeNameHash), NOT the input — the input takes
                // the progress target instead.
                long pv = work[i].evcprop[0]
                          ? (target > 100 ? target : 100)
                          : (work[i].evval > 0 ? work[i].evval
                             : (target > 0 ? target : 1));
                if (work[i].evcprop[0] && !s.dead) {
                    intptr_t fcs = f_si3;
                    if (work[i].evcwide == 3 && f_su64 > 0) fcs = f_su64;
                    else if (work[i].evcwide == 2 && f_su32 > 0) fcs = f_su32;
                    else if (work[i].evcwide == 1 && f_si64 > 0) fcs = f_si64;
                    intptr_t kp = s.scratch + 0x2a0;
                    rpc_write(pid, kp, work[i].evcprop,
                              strlen(work[i].evcprop) + 1);
                    if (work[i].evcwide == 4 && work[i].evsval[0] && f_ss > 0) {
                        rpc_write(pid, st_sval, work[i].evsval,
                                  strlen(work[i].evsval) + 1);
                        rpc_call(&s, f_ss, (long)pobj, kp, st_sval, 0, 0, 0);
                    } else {
                        rpc_call(&s, fcs, (long)pobj, kp,
                                 work[i].evcval >= 0 ? work[i].evcval : 0,
                                 0, 0, 0);
                    }
                }
                if (!work[i].evcprop[0] && work[i].evwide == 4 &&
                    work[i].evsval[0] && f_ss > 0 && !s.dead) {
                    rpc_write(pid, st_sval, work[i].evsval,
                              strlen(work[i].evsval) + 1);
                    rpc_call(&s, f_ss, (long)pobj, st_dpp, st_sval, 0, 0, 0);
                } else {
                    rpc_call(&s, fset, (long)pobj, st_dpp, pv, 0, 0, 0);
                }
                // Schemas that declare $.counterBase expect it present too —
                // post it as the delta base (0 → stat = counter outright).
                // Skip when the rule's own input IS counterBase (Astro's
                // Playroom: PIECE__*/GATCHA__SECRET feed a stat from
                // $.counterBase) — zeroing it would wipe the value we just set.
                if (work[i].evbase && strcmp(work[i].evprop, "counterBase") &&
                    !s.dead) {
                    intptr_t fb = f_su64 > 0 ? f_su64
                                : (f_si64 > 0 ? f_si64 : f_si3);
                    intptr_t kb = s.scratch + 0x260;
                    rpc_write(pid, kb, "counterBase", 12);
                    rpc_call(&s, fb, (long)pobj, kb, 0, 0, 0, 0);
                }
            } else {
                rpc_call(&s, f_si3, (long)pobj, st_tid, id, 0, 0, 0);
                if (k == 1)
                    rpc_call(&s, f_si3, (long)pobj, st_tpg,
                             target > 0 ? target : 255, 0, 0, 0);
            }
            // Post under the game's borrowed ctx first (daemon-bound); fall
            // back to a fresh per-post handle on our private ctx, then the
            // registered handle.  Each pair is probed with options=1 then
            // options=0 (see uds_post_try — FW 5.50 only accepts option 0).
            long rp = -1;
            int used_opt = -1;
            int32_t phnd = 0;
            if (game_ctx > 0 && game_hnd > 0 && !s.dead)
                rp = uds_post_try(&s, f_post, game_ctx, game_hnd,
                                  (long)ev, &used_opt);
            if ((int32_t)rp < 0 && !s.dead) {
                rpc_call(&s, f_chnd, s.scratch + 0x18, 0, 0, 0, 0, 0);
                if (!s.dead) rpc_read(pid, s.scratch + 0x18, &phnd, 4);
                if (phnd > 0 && !s.dead)
                    rp = uds_post_try(&s, f_post, ctx, phnd,
                                      (long)ev, &used_opt);
            }
            if ((int32_t)rp < 0 && hnd > 0 && !s.dead)
                rp = uds_post_try(&s, f_post, ctx, hnd, (long)ev, &used_opt);
            if (phnd > 0 && f_dh > 0 && !s.dead)
                rpc_call(&s, f_dh, phnd, 0, 0, 0, 0, 0);
            if (f_dev > 0 && !s.dead) rpc_call(&s, f_dev, (long)ev, 0, 0, 0, 0, 0);
            if ((int32_t)rp >= 0) posted = 1;
            if (o2 < (int)sizeof(r2) - 200) {
                if (used_opt >= 0)
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                                   " [id%d %.28s=%lx(o%d)]", id, knm, rp,
                                   used_opt);
                else
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                                   " [id%d %.28s=%lx]", id, knm, rp);
            }
            // Pump NP callbacks after each post — the daemon only processes
            // the event queue when the game-side NP runtime is pumped.
            if (posted && f_chk > 0 && !s.dead)
                rpc_call(&s, f_chk, 0, 0, 0, 0, 0, 0);
        }
        if (posted) { ok++; layer[i] = 1; }
        else fail++;
        // Throttle: the UDS daemon drops events when flooded in rapid
        // succession (observed on Ghost of Yōtei DLC — after ~5 rapid
        // posts the daemon sets the mask bit but never completes the
        // award, producing false unlocks with no timestamp).  A short
        // delay + extra callback pumps lets the daemon finish processing
        // each trophy before the next event arrives.
        if (posted && nw > 1 && i < nw - 1 && !s.dead) {
            usleep(600000);
            if (f_chk > 0 && !s.dead)
                for (int pc = 0; pc < 3 && !s.dead; pc++)
                    rpc_call(&s, f_chk, 0, 0, 0, 0, 0, 0);
        }
    }
    free(work);
    // Close OUR activity (same unique id "ps5suite") — commits the stat
    // extraction pass for the COUNT events posted inside it. The game's own
    // activity is untouched (different id), so its session stays healthy.
    if (f_ss > 0 && game_ctx > 0 && game_hnd > 0 && !s.dead) {
        rpc_write(pid, st_act, "activityEnd", 12);
        uint64_t aev = 0;
        rpc_call(&s, f_cev, st_act, 0, s.scratch + 0x1e8, s.scratch + 0x1f0, 0, 0);
        rpc_read(pid, s.scratch + 0x1e8, &aev, 8);
        uint64_t apobj = 0;
        rpc_read(pid, s.scratch + 0x1f0, &apobj, 8);
        if (!apobj) apobj = aev;
        if (aev && !s.dead) {
            intptr_t vid = s.scratch + 0x1f8;
            rpc_call(&s, f_ss, (long)apobj, st_aid, vid, 0, 0, 0);
            // "completed" is 10 bytes: the buffers must not touch each other.
            intptr_t v_out = s.scratch + 0x5c0, k_out = s.scratch + 0x5d0;
            rpc_write(pid, k_out, "outcome", 8);
            rpc_write(pid, v_out, "completed", 10);
            rpc_call(&s, f_ss, (long)apobj, k_out, v_out, 0, 0, 0);
            int aopt = -1;
            uds_post_try(&s, f_post, game_ctx, game_hnd, (long)aev, &aopt);
            if (f_dev > 0) rpc_call(&s, f_dev, (long)aev, 0, 0, 0, 0, 0);
        }
    }
    (void)need_extract;
    // Detach so the game keeps running while the daemon extracts the posted
    // events — the game pumps sceNpCheckCallback on its own threads, and a
    // frozen process can't receive the trophy notification. Re-attach only
    // for the verification poll + cleanup.
    rpc_detach(&s);
    if (ok > 0) usleep(2500000);
    memset(&s, 0, sizeof(s));
    if (rpc_attach(&s, pid, f_cctx) != 0) s.dead = 1;
    if (f_chk > 0 && !s.dead)
        for (int i = 0; i < 4 && !s.dead; i++) {
            if (rpc_call(&s, f_chk, 0, 0, 0, 0, 0, 0) < 0) break;
        }
    // The Trophy2 verification cascade is DISABLED: it runs a per-trophy
    // GetTrophyInfo query + debug-unlock + netsync probe (~3 rpc calls per
    // trophy), each of which can sit in the ShellCore lock for up to 3 s.
    // For unlock:all that is ~150 calls = many minutes with the game held
    // suspended — the client read times out (IO error) and the queued
    // trophy toasts only fire once the game finally detaches. The event
    // posts above are the real award path (trophies persist); this whole
    // block is diagnostic/fallback overhead that the debug op never
    // succeeds at anyway (0x80553908). Skip it — just detach and report.
    int t2_verified = 0;
    if (0 && !s.dead) {
        uint32_t t2h = 0;
        intptr_t f_tcc = 0, f_tch = 0, f_trg = 0, f_tgi = 0, f_tti = 0;
        if (krpc_dynlib_handle(pid, "libSceNpTrophy2.sprx", &t2h) == 0 && t2h) {
            f_tcc = krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateContext");
            f_tch = krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateHandle");
            f_trg = krpc_resolve_by_name(pid, t2h, "sceNpTrophy2RegisterContext");
            f_tgi = krpc_resolve_by_name(pid, t2h, "sceNpTrophy2GetGameInfo");
            f_tti = krpc_resolve_by_name(pid, t2h, "sceNpTrophy2GetTrophyInfo");
        }
        intptr_t f_tdh = t2h
            ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2DestroyHandle") : 0;
        intptr_t f_nst = t2h
            ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemNetSyncTitles") : 0;
        intptr_t f_cns = t2h
            ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemCheckNetSyncTitles") : 0;
        intptr_t f_t2du = t2h
            ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDebugUnlockTrophy") : 0;
        if (f_tcc > 0 && f_tch > 0 && f_trg > 0 && f_tgi > 0) {
            // A foreign Trophy2 ctx can never register (the game holds the
            // title binding — every label fails 0x8055391a). Borrow the game's
            // own registered pair from the libSceNpTrophy2 singleton instead —
            // verified 13.60 layout: singleton ptr at lib_base+0x18080, ctx
            // nodes at singleton+0x158..+0x250, hnd nodes at +0x38..+0x130,
            // node+0x08 = id, node+0x14 = active.
            int32_t tctx = -1, thnd = -1;
            intptr_t tbl = 0;
            rpc_read(pid, (f_tcc - 0x150) + 0x18080, &tbl, 8);
            for (intptr_t o = 0x158; tbl && o <= 0x250; o += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + o, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { tctx = cid; break; }
            }
            for (intptr_t o = 0x38; tbl && o <= 0x130; o += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + o, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { thnd = cid; break; }
            }
            // The ctx is the session binding; op handles are throwaway —
            // mint one when the game's table has none.
            int minted = 0;
            if (tctx > 0 && thnd <= 0 && f_tch > 0 && !s.dead) {
                rpc_call(&s, f_tch, s.scratch + 0x28, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x28, &thnd, 4);
                minted = thnd > 0;
            }
            if (o2 < (int)sizeof(r2) - 200)
                o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                               " t2tbl=%lx,ctx=%d,hnd=%d,du=%lx",
                               (long)tbl, tctx, thnd, (long)f_t2du);
            // Verified cascade — the daemon's own state decides, not our
            // assumptions: (1) query which requested trophies already read
            // as unlocked, (2) debug-unlock the rest via IPMI, (3) re-query.
            if (tctx > 0 && thnd > 0 && f_tti > 0) {
                t2_verified = 1;
                for (int i = 0; i < nreq && !s.dead; i++) {
                    int q = t2_query_unlocked(&s, pid, f_tti, tctx, thnd,
                                              req_ids[i]);
                    if (q == 1) layer[i] = layer[i] == 1 ? 1 : 4;
                    else if (q == 0) layer[i] = 0;
                }
            }
            long rg = -1;
            if (tctx > 0 && thnd > 0 && !s.dead)
                rg = rpc_call(&s, f_tgi, tctx, thnd,
                              s.scratch + 0x200, s.scratch + 0x300, 0, 0);
            if (tctx > 0 && thnd > 0 && !s.dead) {
                uint32_t unlocked = 0;
                rpc_read(pid, s.scratch + 0x300, &unlocked, 4);
                if (o2 < (int)sizeof(r2) - 200)
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                                   " t2[g=%lx,unl=%u]", rg, unlocked);
            }
            // Trophy2 debug unlock — IPMI to SceShellCore, persists through
            // game restart because the daemon writes its own persistent db.
            // Without verification (t2_verified=0) every id is attempted —
            // the debug op is a no-op on already-unlocked trophies.
            int ndunl = 0, ndutry = 0;
            if (tctx > 0 && thnd > 0 && f_t2du > 0 && !s.dead) {
                int32_t prm[16];
                memset(prm, 0, sizeof(prm));
                prm[0] = 2;
                for (int i = 0; i < nreq && !s.dead; i++) {
                    if (t2_verified && layer[i] != 0) continue;
                    prm[1] = req_ids[i];
                    rpc_write(pid, s.scratch + 0x80, prm, sizeof(prm));
                    long ru = rpc_call(&s, f_t2du, tctx, thnd,
                                       s.scratch + 0x80, 0, 0, 0);
                    ndutry++;
                    if ((int32_t)ru >= 0) ndunl++;
                    else if (o2 < (int)sizeof(r2) - 80)
                        o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                                       " [du%d=%lx]", req_ids[i], ru);
                }
            }
            // Re-query after the debug pass — only verified unlocks count.
            if (t2_verified && !s.dead)
                for (int i = 0; i < nreq && !s.dead; i++) {
                    if (layer[i] != 0) continue;
                    if (t2_query_unlocked(&s, pid, f_tti, tctx, thnd,
                                          req_ids[i]) == 1)
                        layer[i] = 2;
                }
            if (o2 < (int)sizeof(r2) - 200)
                o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                               " du=%d/%d", ndunl, ndutry);
            // Probe the daemon-side sync triggers on the borrowed pair.
            if (tctx > 0 && thnd > 0 && !s.dead) {
                if (!s.dead && o2 < (int)sizeof(r2) - 300) {
                    if (f_cns > 0)
                        o2 += snprintf(r2 + o2, sizeof(r2) - o2, " cns=%lx",
                            rpc_call(&s, f_cns, tctx, thnd, 0, 0, 0, 0));
                    if (f_nst > 0)
                        o2 += snprintf(r2 + o2, sizeof(r2) - o2, " nst=%lx",
                            rpc_call(&s, f_nst, tctx, thnd, 0, 0, 0, 0));
                }
                // Never destroy the borrowed pair — it belongs to the game.
                if (minted && f_tdh > 0)
                    rpc_call(&s, f_tdh, thnd, 0, 0, 0, 0, 0);
            } else if (o2 < (int)sizeof(r2) - 200) {
                o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                               " t2ctx-fail(%d,%d)", tctx, thnd);
            }
        }
    }
    // Clean up the minted handle we bound to the game's ctx (if any).
    if (game_hnd_minted && game_hnd > 0 && f_dh > 0 && !s.dead)
        rpc_call(&s, f_dh, game_hnd, 0, 0, 0, 0, 0);
    // Destroy our fresh context+handle — this triggers the daemon's journal
    // flush and extraction pass.
    if (hnd > 0 && f_dh > 0 && !s.dead) rpc_call(&s, f_dh, hnd, 0, 0, 0, 0, 0);
    if (ctx > 0 && f_dc > 0 && !s.dead) rpc_call(&s, f_dc, ctx, 0, 0, 0, 0, 0);
    rpc_detach(&s);
    // Deferred file-level unlock is DISABLED: writing TRPTITLE.DAT by hand
    // leaves it internally inconsistent (no hash/state rebuild), the daemon
    // detects it, drops into a degraded state (GetGameInfo → 0x80553998) and
    // stops firing awards/toasts for the whole title. Posts only from here.
    (void)req_ids; (void)req_gid;
    kernel_set_ucred_authid(me, oa);
    int n_post = 0, n_du = 0, n_file = 0, n_alr = 0, n_stuck = 0;
    char stuck[160] = ""; int so = 0;
    for (int i = 0; i < nreq; i++) {
        if (layer[i] == 1) n_post++;
        else if (layer[i] == 2) n_du++;
        else if (layer[i] == 3) n_file++;
        else if (layer[i] == 4) n_alr++;
        else {
            n_stuck++;
            if (so < (int)sizeof(stuck) - 12)
                so += snprintf(stuck + so, sizeof(stuck) - so, "%s%d",
                               so ? "," : "", req_ids[i]);
        }
    }
    o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                   " ok=%d fail=%d dead=%d | post=%d du=%d file=%d"
                   " already=%d stuck=%d[%s]",
                   ok, fail, s.dead, n_post, n_du, n_file, n_alr,
                   n_stuck, stuck);
    // Persistence probe: the daemon flushes the UDS stat store
    // (/user/home/<uid>/np_uds/nobackup/stats/<NPWR>/stats.dat) — if its
    // mtime moved past the unlock start, the session stats reached disk and
    // the unlocks survive the game-exit re-evaluation (the ASTRO BOT wipe
    // happened because stats.dat stayed at its old mtime with zero values).
    {
        char sp[PATH_MAX];
        struct stat st;
        snprintf(sp, sizeof(sp),
                 "/user/home/%08x/np_uds/nobackup/stats/%s/stats.dat",
                 uid, npwr);
        if (uid && npwr[0] && stat(sp, &st) == 0)
            o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                           " statsflush=%ld", (long)(st.st_mtime - t_start));
    }
    send_response(session->sock, RESP_DATA, r2, (uint32_t)o2);
}

// ---------------------------------------------------------------------------
// TROPHY LOCK — revert an unlocked trophy by editing TRPTITLE.DAT in place.
// Unlike unlock (daemon-bound UDS events), this is a pure file rewrite:
//   - clear bit <id> in the global unlock bitmask
//   - clear bit <id> in every 0x700 group-mask record where it is set
//   - zero the 0x800 per-trophy row flag (body+0x04) and timestamp (+0x10)
// Wire format: "lock:<npwr>:<id>". The client knows the set's NPWR, so no
// running game is required. The trophy daemon may hold the file cached — a
// home-screen/game refresh may be needed for the UI to reflect the change.
// ---------------------------------------------------------------------------
static int trp_is_rec(const uint8_t *d, size_t len, size_t o,
                      uint8_t type_hi, uint8_t sz_lo) {
    return o + 8 <= len && d[o] == 0 && d[o + 1] == 0 &&
           d[o + 2] == type_hi && d[o + 3] == 0 &&
           d[o + 4] == 0 && d[o + 5] == 0 && d[o + 6] == 0 && d[o + 7] == sz_lo;
}

static uint32_t trp_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

// Returns 0 on successful rewrite, -1 on parse failure, -2 on I/O failure,
// 1 if the file parsed but the trophy was already locked.
static int __attribute__((unused)) trp_lock_file(const char *path, int tid, char *diag, size_t dsz) {
    FILE *f = fopen(path, "rb");
    if (!f) return -2;
    fseek(f, 0, SEEK_END);
    long flen = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (flen < 0x200 || flen > 1024 * 1024) { fclose(f); return -1; }
    uint8_t *d = malloc(flen);
    if (!d) { fclose(f); return -2; }
    if (fread(d, 1, flen, f) != (size_t)flen) { free(d); fclose(f); return -2; }
    fclose(f);

    if (d[0] != 'T' || d[1] != '2' || d[2] != 'P' || d[3] != 'D') {
        free(d); return -1;
    }

    // 1) max trophy id from 0x500 definition records (id at rec+0x10 u32be)
    int max_id = -1;
    for (size_t o = 0x200; o + 0x14 <= (size_t)flen; o += 4) {
        if (!trp_is_rec(d, flen, o, 5, 0xC0)) continue;
        int id = (int)trp_u32be(d + o + 0x10);
        if (id < 512 && id > max_id) max_id = id;
    }
    if (max_id < 0 || tid < 0 || tid > max_id) { free(d); return -1; }
    int nbits = max_id + 1, nb = (nbits + 7) / 8;
    int tbyte = tid >> 3, tbit = tid & 7;

    // 2) union of the 0x700 group masks (mask at rec+0x40) + collect offsets
    size_t group_mask_off[64]; int group_recs = 0;
    uint8_t *union_mask = calloc(nb, 1);
    if (!union_mask) { free(d); return -2; }
    for (size_t o = 0x800; o + 0x10 + 0x30 + (size_t)nb <= (size_t)flen; o += 4) {
        if (!trp_is_rec(d, flen, o, 7, 0xB0)) continue;
        if (group_recs < 64) group_mask_off[group_recs++] = o + 0x10 + 0x30;
        for (int j = 0; j < nb; j++) union_mask[j] |= d[o + 0x40 + j];
    }
    if (group_recs == 0) { free(union_mask); free(d); return -1; }

    // Newer titles (e.g. Onimusha NPWR49248_00) store hash/random bytes in the
    // 0x700 mask field — any set bit above max_id proves it is not a bitmask.
    int mask_valid = 1;
    for (int i = 0; i < nb * 8; i++) {
        if (((union_mask[i >> 3] >> (i & 7)) & 1) && i >= nbits) {
            mask_valid = 0; break;
        }
    }

    // 3) 0x800 state row for this trophy: flag at rec+0x14, ts at rec+0x20
    size_t row_flag_off = 0, row_ts_off = 0; int have_row = 0;
    for (size_t o = 0x800; o + 0x10 + 0x18 <= (size_t)flen; o += 4) {
        if (!trp_is_rec(d, flen, o, 8, 0x50)) continue;
        if ((int)trp_u32be(d + o + 0x10) == tid) {
            row_flag_off = o + 0x14; row_ts_off = o + 0x20; have_row = 1;
            break;
        }
    }

    // "already locked": the 0x800 row flag is authoritative when present;
    // otherwise the union mask (only when it actually looks like a bitmask —
    // the popcount-scan for a separate "global" mask is unreliable, ASCII
    // strings like "P2M\x08" can match popcount+trailing-zero criteria).
    int already;
    if (have_row)      already = !(trp_u32be(d + row_flag_off) & 1);
    else if (mask_valid) already = !((union_mask[tbyte] >> tbit) & 1);
    else               already = 0;
    if (already) { free(union_mask); free(d); return 1; }

    // 4) edits:
    //   a) every 0x700 group-mask record where the bit is set
    //   b) ANY other byte window identical to the union mask — catches a
    //      separate global/copy mask without the fragile popcount signature
    //   c) the 0x800 row flag + timestamp
    // (a)+(b) only apply to real bitmask fields — never write into hash bytes.
    int cleared_groups = 0, cleared_copies = 0;
    if (mask_valid) {
        for (int g = 0; g < group_recs; g++) {
            uint8_t *m = d + group_mask_off[g];
            if ((m[tbyte] >> tbit) & 1) { m[tbyte] &= (uint8_t)~(1 << tbit); cleared_groups++; }
        }
        for (size_t o = 0x200; o + (size_t)nb <= (size_t)flen; o += 4) {
            if (memcmp(d + o, union_mask, nb) != 0) continue;
            if ((d[o + tbyte] >> tbit) & 1) { d[o + tbyte] &= (uint8_t)~(1 << tbit); cleared_copies++; }
        }
    }
    free(union_mask);
    if (have_row) {
        d[row_flag_off] = d[row_flag_off + 1] = d[row_flag_off + 2] = d[row_flag_off + 3] = 0;
        memset(d + row_ts_off, 0, 8);
    }

    // Safety net: keep a one-shot backup of the pre-edit file so a daemon-side
    // regeneration (or a bad rewrite) doesn't permanently zero the user's set.
    {
        char bak[PATH_MAX];
        snprintf(bak, sizeof(bak), "%s.bak", path);
        FILE *in = fopen(path, "rb");
        int bak_ok = 0;
        if (in) {
            FILE *out = fopen(bak, "wb");
            if (out) {
                uint8_t cpb[8192]; size_t r;
                bak_ok = 1;
                while ((r = fread(cpb, 1, sizeof(cpb), in)) > 0)
                    if (fwrite(cpb, 1, r, out) != r) { bak_ok = 0; break; }
                fclose(out);
                if (!bak_ok) unlink(bak);
            }
            fclose(in);
        }
        if (!bak_ok) { free(union_mask); free(d); return -2; }
    }

    // 6) atomic-ish rewrite: tmp + rename so a crash mid-write can't leave a
    //    truncated trophy file.
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) { free(d); return -2; }
    int wok = fwrite(d, 1, flen, f) == (size_t)flen;
    fclose(f);
    free(d);
    if (!wok) { unlink(tmp); return -2; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -2; }
    // Same rule as unlock: a leftover .bak makes the daemon freeze its own
    // writes and recovery-wipe the set on the next title load.
    {
        char bak2[PATH_MAX];
        snprintf(bak2, sizeof(bak2), "%s.bak", path);
        unlink(bak2);
    }

    if (diag) snprintf(diag, dsz, "cleared %d group masks + %d copies%s",
                       cleared_groups, cleared_copies, have_row ? "" : ", no row");
    return 0;
}

// Reverse of trp_lock_file: set the trophy's bit in its owning 0x700 group
// mask (+ any byte window mirroring the pre-edit union mask) and mark the
// 0x800 row earned (flag 0x11, the 0x2000 marker field, and a big-endian
// "µs since 0001-01-01" timestamp — matching what the daemon writes).
// Fallback for sets whose UDS event plan can't reach the stat (missing
// extraction rule, non-schema titles). With schema-typed COUNT posts the
// daemon does award stat trophies itself — this path is the last resort.
// Returns 0 rewritten, 1 already unlocked, -1 parse, -2 io.
static int trp_unlock_file(const char *path, int tid, int gid,
                           char *diag, size_t dsz) {
    FILE *f = fopen(path, "rb");
    if (!f) return -2;
    fseek(f, 0, SEEK_END);
    long flen = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (flen < 0x200 || flen > 1024 * 1024) { fclose(f); return -1; }
    uint8_t *d = malloc(flen);
    if (!d) { fclose(f); return -2; }
    if (fread(d, 1, flen, f) != (size_t)flen) { free(d); fclose(f); return -2; }
    fclose(f);
    if (d[0] != 'T' || d[1] != '2' || d[2] != 'P' || d[3] != 'D') {
        free(d); return -1;
    }

    int max_id = -1;
    for (size_t o = 0x200; o + 0x14 <= (size_t)flen; o += 4) {
        if (!trp_is_rec(d, flen, o, 5, 0xC0)) continue;
        int id = (int)trp_u32be(d + o + 0x10);
        if (id < 512 && id > max_id) max_id = id;
    }
    if (max_id < 0 || tid < 0 || tid > max_id) { free(d); return -1; }
    int nbits = max_id + 1, nb = (nbits + 7) / 8;
    int tbyte = tid >> 3, tbit = tid & 7;

    size_t goff[64]; int ggid[64]; int ngrp = 0;
    uint8_t *union_mask = calloc(nb, 1);
    if (!union_mask) { free(d); return -2; }
    for (size_t o = 0x800; o + 0x10 + 0x30 + (size_t)nb <= (size_t)flen; o += 4) {
        if (!trp_is_rec(d, flen, o, 7, 0xB0)) continue;
        if (ngrp < 64) {
            goff[ngrp] = o + 0x40;
            ggid[ngrp] = (int)trp_u32be(d + o + 0x10);
            ngrp++;
        }
        for (int j = 0; j < nb; j++) union_mask[j] |= d[o + 0x40 + j];
    }
    if (ngrp == 0) { free(union_mask); free(d); return -1; }

    // Newer titles (e.g. Onimusha NPWR49248_00) store hash/random bytes in the
    // 0x700 mask field — any set bit above max_id proves it is not a bitmask.
    int mask_valid = 1;
    for (int i = 0; i < nb * 8; i++) {
        if (((union_mask[i >> 3] >> (i & 7)) & 1) && i >= nbits) {
            mask_valid = 0; break;
        }
    }

    // Locate the 0x800 row first — its flag is the authoritative "already
    // unlocked" check when the mask field can't be trusted.
    size_t row_off = 0; int have_row = 0;
    for (size_t o = 0x800; o + 0x10 + 0x18 <= (size_t)flen; o += 4) {
        if (!trp_is_rec(d, flen, o, 8, 0x50)) continue;
        if ((int)trp_u32be(d + o + 0x10) == tid) { row_off = o; have_row = 1; break; }
    }

    int already;
    if (have_row)        already = (int)(trp_u32be(d + row_off + 0x14) & 1);
    else if (mask_valid) already = (union_mask[tbyte] >> tbit) & 1;
    else                 already = 0;
    if (already) { free(union_mask); free(d); return 1; }

    // Mask writes only when the field is a real bitmask — on hash-format
    // records a stray bit flip would corrupt the record.
    int set_groups = 0, set_copies = 0;
    if (mask_valid) {
        for (int g = 0; g < ngrp; g++) {
            uint8_t *m = d + goff[g];
            if (ggid[g] == gid && !((m[tbyte] >> tbit) & 1)) {
                m[tbyte] |= (uint8_t)(1 << tbit); set_groups++;
            }
        }
        // Unknown/unsupported group id → fall back to the first (base) record.
        if (!set_groups && !((d[goff[0] + tbyte] >> tbit) & 1)) {
            d[goff[0] + tbyte] |= (uint8_t)(1 << tbit); set_groups++;
        }
        for (size_t o = 0x200; o + (size_t)nb <= (size_t)flen; o += 4) {
            if (memcmp(d + o, union_mask, nb) != 0) continue;
            if (!((d[o + tbyte] >> tbit) & 1)) {
                d[o + tbyte] |= (uint8_t)(1 << tbit); set_copies++;
            }
        }
    }
    free(union_mask);

    if (have_row) {
        d[row_off + 0x14] = 0; d[row_off + 0x15] = 0; d[row_off + 0x16] = 0; d[row_off + 0x17] = 0x11;
        d[row_off + 0x18] = 0; d[row_off + 0x19] = 0; d[row_off + 0x1a] = 0x20; d[row_off + 0x1b] = 0;
        uint64_t ts = 62135596800000000ULL + (uint64_t)time(NULL) * 1000000ULL;
        for (int b = 0; b < 8; b++)
            d[row_off + 0x20 + b] = (uint8_t)(ts >> (56 - 8 * b));
    }

    // Same safety net as lock: pre-edit .bak, then tmp + rename.
    {
        char bak[PATH_MAX];
        snprintf(bak, sizeof(bak), "%s.bak", path);
        FILE *in = fopen(path, "rb");
        int bak_ok = 0;
        if (in) {
            FILE *out = fopen(bak, "wb");
            if (out) {
                uint8_t cpb[8192]; size_t r;
                bak_ok = 1;
                while ((r = fread(cpb, 1, sizeof(cpb), in)) > 0)
                    if (fwrite(cpb, 1, r, out) != r) { bak_ok = 0; break; }
                fclose(out);
                if (!bak_ok) unlink(bak);
            }
            fclose(in);
        }
        if (!bak_ok) { free(d); return -2; }
    }
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) { free(d); return -2; }
    int wok = fwrite(d, 1, flen, f) == (size_t)flen;
    fclose(f);
    free(d);
    if (!wok) { unlink(tmp); return -2; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -2; }
    // The trophy daemon treats a sibling .bak as an uncommitted edit: it
    // stops writing the file itself and runs a state-recovery wipe on the
    // next title load (observed: the unlock file froze at 9/49 the moment
    // the first .bak appeared, and every load with a .bak present reset
    // the set to 0%).  Our edit is byte-precise, so drop the backup now.
    {
        char bak2[PATH_MAX];
        snprintf(bak2, sizeof(bak2), "%s.bak", path);
        unlink(bak2);
    }

    if (diag) snprintf(diag, dsz, "set %d group masks + %d copies%s",
                       set_groups, set_copies, have_row ? "" : ", no row");
    return 0;
}

// Apply trp_unlock_file for every user that has this set registered.
// Quiet helper — reports back via diag so the caller can append it to the
// UDS post result line.
__attribute__((unused))
static int trophy_force_unlock_file(const char *npwr, int tid, int gid,
                                    char *diag, size_t dsz) {
    DIR *home = opendir("/user/home");
    if (!home) { if (diag) snprintf(diag, dsz, "file:nohome"); return 0; }
    int edited = 0, already = 0, failed = 0;
    struct dirent *e;
    while ((e = readdir(home))) {
        if (e->d_name[0] == '.') continue;
        char path[PATH_MAX];
        snprintf(path, sizeof(path),
                 "/user/home/%s/trophy2/nobackup/data/%s/TRPTITLE.DAT",
                 e->d_name, npwr);
        FILE *probe = fopen(path, "rb");
        if (!probe) continue;   // this user never registered the set
        fclose(probe);
        char dd[96] = "";
        int rc = trp_unlock_file(path, tid, gid, dd, sizeof(dd));
        if (rc == 0) edited++;
        else if (rc == 1) already++;
        else failed++;
    }
    closedir(home);
    if (diag) snprintf(diag, dsz, "file:%ded %dalrdy %dfail",
                       edited, already, failed);
    return edited;
}

// ---------------------------------------------------------------------------
// TROPHY BACKUP — persistent snapshots of a set's full state, stored OUTSIDE
// the trophy2/np_uds trees so the daemon never treats them as uncommitted
// edits (a sibling .bak is what wiped sets before).
//   /user/data/ps5suite/trophy_backup/<uid>/<NPWR>/<unix>/
//       stats.dat | events.dat | TRPTITLE.DAT
// Kept at 10 per (uid,set) — oldest pruned.
// ---------------------------------------------------------------------------
static void trp_mkdirs(const char *path) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s", path);
    for (char *c = p + 1; *c; c++) {
        if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    }
    mkdir(p, 0755);
}

// NPWR → title-id, for the UDS event store keyed by "<TID>_00" (not NPWR).
static void trp_events_key(const char *npwr, char out[32]) {
    out[0] = 0;
    npwr_map_t map[TRP_MAX_SETS];
    int mn = build_npwr_map(map, TRP_MAX_SETS);
    for (int i = 0; i < mn; i++)
        if (!strcmp(map[i].npwr, npwr)) {
            snprintf(out, 32, "%s_00", map[i].tid);
            return;
        }
}

static int trp_snap_set(const char *npwr) {
    DIR *home = opendir("/user/home");
    if (!home) return 0;
    long now = (long)time(NULL);
    int snapped = 0;
    struct dirent *e;
    char evkey[32];
    trp_events_key(npwr, evkey);
    static const char *rel[][2] = {
        { "/user/home/%s/np_uds/nobackup/stats/%s/stats.dat",    "stats.dat"    },
        { "/user/home/%s/trophy2/nobackup/data/%s/TRPTITLE.DAT", "TRPTITLE.DAT" },
    };
    while ((e = readdir(home))) {
        if (e->d_name[0] == '.') continue;
        const char *u = e->d_name;
        // Snap only users that actually have data for this set.
        char probe[PATH_MAX];
        struct stat st;
        snprintf(probe, sizeof(probe), rel[1][0], u, npwr);
        if (stat(probe, &st) != 0) {
            snprintf(probe, sizeof(probe), rel[0][0], u, npwr);
            if (stat(probe, &st) != 0) continue;
        }
        char bdir[PATH_MAX];
        snprintf(bdir, sizeof(bdir),
                 "/user/data/ps5suite/trophy_backup/%s/%s/%ld", u, npwr, now);
        trp_mkdirs(bdir);
        for (int i = 0; i < 2; i++) {
            char src[PATH_MAX], dst[PATH_MAX];
            snprintf(src, sizeof(src), rel[i][0], u, npwr);
            snprintf(dst, sizeof(dst), "%s/%s", bdir, rel[i][1]);
            copy_file(src, dst);
        }
        if (evkey[0]) {
            char src[PATH_MAX], dst[PATH_MAX];
            snprintf(src, sizeof(src),
                     "/user/home/%s/np_uds/nobackup/events/%s/events.dat", u, evkey);
            snprintf(dst, sizeof(dst), "%s/events.dat", bdir);
            copy_file(src, dst);
        }
        snapped++;
        // Prune: keep newest 10 snapshot dirs for this (uid,set).
        char pdir[PATH_MAX];
        snprintf(pdir, sizeof(pdir),
                 "/user/data/ps5suite/trophy_backup/%s/%s", u, npwr);
        DIR *pd = opendir(pdir);
        if (pd) {
            long ts[64]; int tn = 0;
            struct dirent *de;
            while ((de = readdir(pd)) && tn < 64) {
                if (de->d_name[0] == '.') continue;
                ts[tn++] = atol(de->d_name);
            }
            closedir(pd);
            // selection-sort desc, delete beyond index 9
            for (int i = 0; i < tn; i++)
                for (int j = i + 1; j < tn; j++)
                    if (ts[j] > ts[i]) { long t = ts[i]; ts[i] = ts[j]; ts[j] = t; }
            for (int i = 10; i < tn; i++) {
                char ddir[PATH_MAX], fp[PATH_MAX];
                snprintf(ddir, sizeof(ddir), "%s/%ld", pdir, ts[i]);
                static const char *fn[] = { "stats.dat", "events.dat", "TRPTITLE.DAT" };
                for (int k = 0; k < 3; k++) {
                    snprintf(fp, sizeof(fp), "%s/%s", ddir, fn[k]);
                    unlink(fp);
                }
                rmdir(ddir);
            }
        }
    }
    closedir(home);
    return snapped;
}

// Snapshot every set with a TRPTITLE.DAT — used before daemon-driven unlocks
// where the target NPWR is resolved later (inside the game's own pipeline).
static int trp_snap_all(void) {
    int n = 0;
    DIR *home = opendir("/user/home");
    if (!home) return 0;
    struct dirent *e;
    while ((e = readdir(home))) {
        if (e->d_name[0] == '.') continue;
        char dpath[PATH_MAX];
        snprintf(dpath, sizeof(dpath),
                 "/user/home/%s/trophy2/nobackup/data", e->d_name);
        DIR *dd = opendir(dpath);
        if (!dd) continue;
        struct dirent *ne;
        while ((ne = readdir(dd))) {
            if (strncmp(ne->d_name, "NPWR", 4) != 0) continue;
            n += trp_snap_set(ne->d_name);
        }
        closedir(dd);
    }
    closedir(home);
    return n;
}

// "snap:<npwr>" | "list:<npwr>" | "restore:<npwr>:<uid>:<ts>"
static void handle_trophy_backup(client_session_t *session, const char *arg) {
    char resp[4096];
    if (!arg || !*arg) { send_error(session->sock, "usage: snap|list|restore"); return; }
    const char *p = arg;

    if (!strncmp(p, "snap:", 5)) {
        int n = trp_snap_set(p + 5);
        if (n <= 0) { send_error(session->sock, "no trophy data to snapshot"); return; }
        int off = snprintf(resp, sizeof(resp), "snapshot saved for %d user(s)", n);
        send_response(session->sock, RESP_DATA, resp, (uint32_t)off);
        return;
    }

    if (!strncmp(p, "list:", 5)) {
        const char *npwr = p + 5;
        int off = snprintf(resp, sizeof(resp), "");
        DIR *root = opendir("/user/data/ps5suite/trophy_backup");
        if (!root) { send_response(session->sock, RESP_DATA, resp, (uint32_t)off); return; }
        struct dirent *ue;
        while ((ue = readdir(root)) && off < (int)sizeof(resp) - 128) {
            if (ue->d_name[0] == '.') continue;
            char sdir[PATH_MAX];
            snprintf(sdir, sizeof(sdir),
                     "/user/data/ps5suite/trophy_backup/%s/%s", ue->d_name, npwr);
            DIR *sd = opendir(sdir);
            if (!sd) continue;
            struct dirent *te;
            while ((te = readdir(sd)) && off < (int)sizeof(resp) - 128) {
                if (te->d_name[0] == '.') continue;
                off += snprintf(resp + off, sizeof(resp) - off,
                                "%s|%s\n", ue->d_name, te->d_name);
            }
            closedir(sd);
        }
        closedir(root);
        send_response(session->sock, RESP_DATA, resp, (uint32_t)off);
        return;
    }

    if (!strncmp(p, "restore:", 8)) {
        char npwr[24], uid[32], ts[24];
        if (sscanf(p + 8, "%23[^:]:%31[^:]:%23s", npwr, uid, ts) != 3) {
            send_error(session->sock, "usage: restore:<npwr>:<uid>:<ts>");
            return;
        }
        // Snapshot current state first — restore is itself destructive.
        trp_snap_set(npwr);
        char evkey[32];
        trp_events_key(npwr, evkey);
        static const char *dst_rel[] = {
            "/user/home/%s/np_uds/nobackup/stats/%s/stats.dat",
            "/user/home/%s/trophy2/nobackup/data/%s/TRPTITLE.DAT",
        };
        static const char *names[] = { "stats.dat", "TRPTITLE.DAT" };
        int copied = 0;
        for (int i = 0; i < 2; i++) {
            char src[PATH_MAX], dst[PATH_MAX];
            snprintf(src, sizeof(src),
                     "/user/data/ps5suite/trophy_backup/%s/%s/%s/%s",
                     uid, npwr, ts, names[i]);
            snprintf(dst, sizeof(dst), dst_rel[i], uid, npwr);
            char *slash = strrchr(dst, '/');
            if (slash) { *slash = 0; trp_mkdirs(dst); *slash = '/'; }
            if (copy_file(src, dst) == 0) copied++;
        }
        if (evkey[0]) {
            char src[PATH_MAX], dst[PATH_MAX];
            snprintf(src, sizeof(src),
                     "/user/data/ps5suite/trophy_backup/%s/%s/%s/events.dat",
                     uid, npwr, ts);
            snprintf(dst, sizeof(dst),
                     "/user/home/%s/np_uds/nobackup/events/%s/events.dat", uid, evkey);
            char *slash = strrchr(dst, '/');
            if (slash) { *slash = 0; trp_mkdirs(dst); *slash = '/'; }
            if (copy_file(src, dst) == 0) copied++;
        }
        if (!copied) { send_error(session->sock, "snapshot not found or empty"); return; }
        int off = snprintf(resp, sizeof(resp),
                           "restored %d files for %s @%s — reopen the game for the daemon to re-read",
                           copied, uid, ts);
        send_response(session->sock, RESP_DATA, resp, (uint32_t)off);
        return;
    }

    send_error(session->sock, "usage: snap:<npwr> | list:<npwr> | restore:<npwr>:<uid>:<ts>");
}

static void __attribute__((unused)) trophy_lock(client_session_t *session, const char *npwr, int tid) {
    int snapped = trp_snap_set(npwr);
    char resp[2048];
    int off = snprintf(resp, sizeof(resp),
                       "lock trophy #%d in %s%s\n",
                       tid, npwr, snapped ? " [snapshot saved]" : "");

    pid_t me = getpid();
    uint64_t oa = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);

    uint32_t tr2h = 0;
    char cand[256] = "";
    pid_t pid = trp_find_trophy_proc(&tr2h, cand, sizeof(cand));
    if (pid <= 0) {
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock,
            "no trophy-capable game running — launch the game first");
        return;
    }

    intptr_t fn_lck = (intptr_t)krpc_dlsym_checked(pid, tr2h,
        "sceNpTrophy2SystemDebugLockTrophy");
    intptr_t fn_cc  = (intptr_t)krpc_dlsym_checked(pid, tr2h,
        "sceNpTrophy2CreateContext");
    intptr_t fn_ch  = (intptr_t)krpc_dlsym_checked(pid, tr2h,
        "sceNpTrophy2CreateHandle");
    intptr_t fn_reg = (intptr_t)krpc_dlsym_checked(pid, tr2h,
        "sceNpTrophy2RegisterContext");
    intptr_t fn_dh  = (intptr_t)krpc_dlsym_checked(pid, tr2h,
        "sceNpTrophy2DestroyHandle");

    off += snprintf(resp + off, sizeof(resp) - off,
                    "  pid=%d lck=%lx%s\n", (int)pid, (long)fn_lck, cand);

    if (fn_lck <= 0 || fn_cc <= 0) {
        kernel_set_ucred_authid(me, oa);
        off += snprintf(resp + off, sizeof(resp) - off,
            "=> DebugLockTrophy not found in game — symbol missing");
        send_response(session->sock, RESP_DATA, resp, (uint32_t)off);
        return;
    }

    rpc_sess_t s;
    memset(&s, 0, sizeof(s));
    if (rpc_attach(&s, pid, fn_cc) != 0 || s.dead) {
        kernel_set_ucred_authid(me, oa);
        send_error(session->sock, "attach to game process failed");
        return;
    }

    uint32_t uid = 0;
    {
        intptr_t fn_fg = 0;
        uint32_t ush = 0;
        if (krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush) == 0 && ush)
            fn_fg = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        if (fn_fg && !s.dead) {
            rpc_call(&s, fn_fg, s.scratch + 0x40, 0, 0, 0, 0, 0);
            rpc_read(pid, s.scratch + 0x40, &uid, 4);
        }
        if (!uid) {
            DIR *home = opendir("/user/home");
            if (home) {
                struct dirent *he;
                while ((he = readdir(home)))
                    if (he->d_name[0] != '.') {
                        uid = (uint32_t)strtoul(he->d_name, NULL, 16);
                        if (uid) break;
                    }
                closedir(home);
            }
        }
    }

    static const uint8_t caps_all[16] = {
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff
    };
    static const uint8_t attrs_sc[32] = {
        0x00,0x00,0x00,0x80,0x00,0x40,0x00,0x40,0x00,0x00,0x00,0x00,
        0x00,0x00,0x00,0x80,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,
        0x00,0x40,0xff,0xff,0x00,0x00,0x00,0xf0
    };
    uint64_t old_gid = kernel_get_ucred_authid(pid);
    uint8_t old_gcaps[16], old_gattrs[32];
    int gsaved = 0;
    if (kernel_get_ucred_caps(pid, old_gcaps) == 0 &&
        kernel_get_ucred_attrs(pid, old_gattrs) == 0) {
        kernel_set_ucred_caps(pid, caps_all);
        kernel_set_ucred_attrs(pid, attrs_sc);
        kernel_set_ucred_authid(pid, 0x4800000000010003ULL);
        gsaved = 1;
    }

    int32_t ctx = 0, hnd = 0;
    int ctx_ours = 0, minted = 0;
    intptr_t tbl = 0;
    rpc_read(pid, (fn_cc - 0x150) + 0x18080, &tbl, 8);

    long rc_ctx = -1;
    if (uid && !s.dead) {
        rc_ctx = rpc_call(&s, fn_cc, s.scratch, uid, 0, 0, 0, 0);
        rpc_read(pid, s.scratch, &ctx, 4);
        ctx_ours = (rc_ctx >= 0 && ctx > 0);
    }
    if (ctx <= 0) {
        for (intptr_t o = 0x158; tbl && o <= 0x250; o += 8) {
            intptr_t node = 0;
            rpc_read(pid, tbl + o, &node, 8);
            if (!node) continue;
            uint8_t active = 0; int32_t cid = 0;
            rpc_read(pid, node + 0x14, &active, 1);
            rpc_read(pid, node + 0x08, &cid, 4);
            if (active && cid > 0) { ctx = cid; break; }
        }
    }

    if (ctx > 0 && fn_ch > 0 && !s.dead) {
        rpc_call(&s, fn_ch, s.scratch + 8, 0, 0, 0, 0, 0);
        rpc_read(pid, s.scratch + 8, &hnd, 4);
        if (hnd > 0 && fn_reg > 0 && !s.dead) {
            rpc_call(&s, fn_reg, ctx, hnd, 0, 0, 0, 0);
            minted = 1;
        }
    }

    off += snprintf(resp + off, sizeof(resp) - off,
                    "  uid=%08x rc_ctx=%lx ctx=%d hnd=%d\n",
                    uid, rc_ctx, ctx, hnd);

    if (ctx <= 0 || hnd <= 0 || s.dead) {
        if (minted && fn_dh > 0 && hnd > 0 && !s.dead)
            rpc_call(&s, fn_dh, hnd, 0, 0, 0, 0, 0);
        rpc_detach(&s);
        if (gsaved) {
            kernel_set_ucred_caps(pid, old_gcaps);
            kernel_set_ucred_attrs(pid, old_gattrs);
            kernel_set_ucred_authid(pid, old_gid);
        }
        kernel_set_ucred_authid(me, oa);
        off += snprintf(resp + off, sizeof(resp) - off,
            "=> ctx/hnd failed — is the game fully loaded?");
        send_response(session->sock, RESP_DATA, resp, (uint32_t)off);
        return;
    }

    int32_t prm[16];
    memset(prm, 0, sizeof(prm));
    prm[0] = 2;
    prm[1] = tid;
    rpc_write(pid, s.scratch + 0x80, prm, sizeof(prm));
    long r1 = rpc_call(&s, fn_lck, ctx, hnd, s.scratch + 0x80, 0, 0, 0);
    long r2 = s.dead ? r1 :
        rpc_call(&s, fn_lck, hnd, ctx, s.scratch + 0x80, 0, 0, 0);
    long rc = ((int32_t)r1 >= 0) ? r1 : r2;

    off += snprintf(resp + off, sizeof(resp) - off,
                    "  debug: cxh=%lx hcx=%lx\n", r1, r2);

    if (minted && fn_dh > 0 && hnd > 0 && !s.dead)
        rpc_call(&s, fn_dh, hnd, 0, 0, 0, 0, 0);
    {
        intptr_t fn_dc = (intptr_t)krpc_dlsym_checked(pid, tr2h,
            "sceNpTrophy2DestroyContext");
        if (ctx_ours && fn_dc > 0 && ctx > 0 && !s.dead)
            rpc_call(&s, fn_dc, ctx, 0, 0, 0, 0, 0);
    }
    rpc_detach(&s);

    if (gsaved) {
        kernel_set_ucred_caps(pid, old_gcaps);
        kernel_set_ucred_attrs(pid, old_gattrs);
        kernel_set_ucred_authid(pid, old_gid);
    }
    kernel_set_ucred_authid(me, oa);

    if ((int32_t)rc >= 0) {
        off += snprintf(resp + off, sizeof(resp) - off,
            "=> trophy #%d locked successfully", tid);
        send_notification("Trophy locked via debug API");
    } else {
        off += snprintf(resp + off, sizeof(resp) - off,
            "=> lock failed (0x%08x) — try sul:%d for SceShellUI path",
            (uint32_t)rc, tid);
    }
    send_response(session->sock, RESP_DATA, resp, (uint32_t)off);
}

// ---------------------------------------------------------------------------
// TROPHY DATE — new unlock dates for already earned PS5 trophies.
// Wire format: "<npwr>:<uid>:<id>=<unix>,<id>=<unix>,..."
// The game must be closed: the trophy daemon keeps a running title's set in
// memory and would write the old dates back.
// ---------------------------------------------------------------------------
#include "trophy_date.h"
#include "trophy_ps4.h"
#include "vpad.h"

static pthread_mutex_t g_trp_date_mtx = PTHREAD_MUTEX_INITIALIZER;

static uint8_t *trp_date_read(const char *path, size_t *len, struct stat *st) {
    *len = 0;
    if (stat(path, st) != 0 || st->st_size <= 0 || st->st_size > (8 << 20)) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *d = malloc((size_t)st->st_size);
    if (d && fread(d, 1, (size_t)st->st_size, f) != (size_t)st->st_size) { free(d); d = NULL; }
    fclose(f);
    if (d) *len = (size_t)st->st_size;
    return d;
}

// Writes the new image beside the original, with the same owner and mode.
static int trp_date_stage(const char *tmp, const uint8_t *d, size_t len, const struct stat *st) {
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int ok = fwrite(d, 1, len, f) == len;
    if (fclose(f) != 0) ok = 0;
    if (ok) {
        chown(tmp, st->st_uid, st->st_gid);
        chmod(tmp, st->st_mode & 07777);
    } else {
        unlink(tmp);
    }
    return ok ? 0 : -1;
}

// The files as they were before the first date change; never overwritten.
static int trp_date_keep(const char *dir, const char *name, const char *src) {
    char dst[PATH_MAX];
    struct stat st;
    snprintf(dst, sizeof(dst), "%s/%s", dir, name);
    if (stat(dst, &st) == 0 && st.st_size > 0) return 0;
    return copy_file(src, dst);
}

static void handle_trophy_date(client_session_t *session, const char *arg) {
    char npwr[16] = "", uid[12] = "", err[160] = "", msg[320];
    int used = 0, n = 0;
    if (sscanf(arg, "%15[A-Z0-9_]:%11[0-9a-fA-F]:%n", npwr, uid, &used) != 2 || !used ||
        strlen(npwr) != 12 || strncmp(npwr, "NPWR", 4) || strlen(uid) != 8) {
        send_error(session->sock, "usage: <npwr>:<uid>:<id>=<unix>,...");
        return;
    }
    trpd_req_t *req = malloc(sizeof(*req) * TRPD_MAX_IDS);
    if (!req) { send_error(session->sock, "out of memory"); return; }
    uint64_t latest_ok = (uint64_t)time(NULL) + 86400;
    for (const char *s = arg + used; *s; ) {
        char *end;
        long id = strtol(s, &end, 10);
        if (end == s || *end != '=' || id < 0 || id >= TRPD_MAX_IDS || n >= TRPD_MAX_IDS) { n = 0; break; }
        s = end + 1;
        unsigned long long when = strtoull(s, &end, 10);
        if (end == s || (*end && *end != ',') || when < TRPD_MIN_UNIX || when > latest_ok) { n = 0; break; }
        req[n].id = (int)id;
        req[n].unix_s = when;
        n++;
        s = *end ? end + 1 : end;
    }
    if (!n) {
        free(req);
        send_error(session->sock, "bad date list — dates must be between 2013 and today");
        return;
    }
    if (find_running_game_app(NULL) > 0) {
        free(req);
        send_error(session->sock, "close the running game first");
        return;
    }

    pthread_mutex_lock(&g_trp_date_mtx);
    char tpath[PATH_MAX], spath[PATH_MAX], keep[PATH_MAX], ttmp[PATH_MAX], stmp[PATH_MAX];
    struct stat tst, sst;
    size_t tlen = 0, slen = 0;
    int stats_hits = 0;
    const char *fail = NULL;
    snprintf(tpath, sizeof(tpath), "/user/home/%s/trophy2/nobackup/data/%s/TRPTITLE.DAT", uid, npwr);
    snprintf(spath, sizeof(spath), "/user/home/%s/np_uds/nobackup/stats/%s/stats.dat", uid, npwr);
    snprintf(keep, sizeof(keep), "/user/data/ps5suite/trophy_original/%s/%s", uid, npwr);
    snprintf(ttmp, sizeof(ttmp), "%s.ps5s", tpath);
    snprintf(stmp, sizeof(stmp), "%s.ps5s", spath);
    uint8_t *title = trp_date_read(tpath, &tlen, &tst);
    uint8_t *stats = trp_date_read(spath, &slen, &sst);

    if (!title) fail = "trophy file not found";
    else if (!stats && access(spath, F_OK) == 0) fail = "stats file could not be read";
    else if (trpd_apply(title, tlen, stats, slen, req, n, &stats_hits, err, sizeof(err)) != 0) fail = err;
    if (!fail) {
        trp_mkdirs(keep);
        if (trp_date_keep(keep, "TRPTITLE.DAT", tpath) != 0 ||
            (stats && trp_date_keep(keep, "stats.dat", spath) != 0) ||
            trp_snap_set(npwr) <= 0)        // what the Restore button uses
            fail = "could not save a backup";
    }
    if (!fail) {
        if (trp_date_stage(ttmp, title, tlen, &tst) != 0) {
            fail = "could not write the trophy file";
        } else if (stats_hits && trp_date_stage(stmp, stats, slen, &sst) != 0) {
            unlink(ttmp);
            fail = "could not write the stats file";
        } else if (rename(ttmp, tpath) != 0) {
            unlink(ttmp);
            if (stats_hits) unlink(stmp);
            fail = "could not replace the trophy file";
        } else if (stats_hits && rename(stmp, spath) != 0) {
            unlink(stmp);
            fail = "trophy dates were set but the stats copy was not — use Restore";
        }
        sync();
    }
    free(title);
    free(stats);
    free(req);
    pthread_mutex_unlock(&g_trp_date_mtx);

    if (fail) {
        snprintf(msg, sizeof(msg), "%s", fail);
        send_error(session->sock, msg);
        return;
    }
    snprintf(msg, sizeof(msg), "%d date(s) set, %d updated in stats. Originals kept in %s",
             n, stats_hits, keep);
    send_response(session->sock, RESP_DATA, msg, (uint32_t)strlen(msg));
}

void handle_trophy_unlock(client_session_t *session, const char *arg) {
    char resp[4096];
    if (!arg || !*arg) { send_error(session->sock, "Usage: unlock:<id|all>"); return; }
    const char *p = arg;
    if (!strncmp(p, "lock:", 5)) {
        send_error(session->sock, "trophy lock is disabled");
        return;
    }
    if (!strncmp(p, "unlock:", 7)) p += 7;
    // "<id>:batch" — one of a run of unlocks that the client snapshotted before
    // it began. A snapshot per trophy would push that one out of the 10 kept,
    // and Restore takes the newest.
    int batch = strstr(p, ":batch") != NULL;
    // Pick the award path by the game's trophy stack. Any title with
    // libSceNpUniversalDataSystem mapped goes through the UDS event
    // pipeline — its real unlock event is resolved per-trophy from the
    // game's stats_extraction.json (appmeta, sce_sys, or the daemon's
    // /user/np_uds schema copy), and the daemon performs the award:
    // real toast + profile + daemon-written TRPTITLE.DAT. Only titles
    // with NO UDS lib at all fall through to the legacy sceNpTrophy2 path.
    if (!strcmp(p, "all") || (p[0] >= '0' && p[0] <= '9')) {
        int id = -1;
        if (p[0] != 'a') {
            id = atoi(p);
            if (id < 0 || id >= TROPHY_SET_MAX) { send_error(session->sock, "bad trophy id"); return; }
        }
        pid_t me0 = getpid();
        uint64_t oa0 = kernel_get_ucred_authid(me0);
        kernel_set_ucred_authid(me0, 0x4800000000010003ULL);
        uint32_t tr2h0 = 0; char cd[128];
        pid_t g0 = trp_find_trophy_proc(&tr2h0, cd, sizeof(cd));
        uint32_t uh0 = 0;
        if (g0 > 0)
            krpc_dynlib_handle(g0, "libSceNpUniversalDataSystem.sprx", &uh0);
        kernel_set_ucred_authid(me0, oa0);
        if (g0 <= 0) {
            send_error(session->sock, "no trophy-capable game running — launch the title first");
            return;
        }
        if (uh0) {                    // UDS-capable title → event path
            if (!batch) trp_snap_all();   // pre-mutation safety snapshot
            uds_trophy_unlock(session, id < 0, id);
            return;
        }
        // else: no UDS — fall through to the legacy NpTrophy2 path,
        // which parses "all"/digits itself.
    }
    // "probe": report which trophy-related libs/exports exist in the game
    // process. No remote calls — pure dynlib handle + dlsym resolution.
    // "probe:<lib>|<sym1>,<sym2>,..." resolves arbitrary names (custom list).
    if (!strncmp(p, "probe", 5) && (p[5] == 0 || p[5] == ':')) {
        pid_t me2 = getpid();
        uint64_t oa = kernel_get_ucred_authid(me2);
        kernel_set_ucred_authid(me2, 0x4800000000010003ULL);
        uint32_t th = 0;
        char c2[256];
        pid_t gp = trp_find_trophy_proc(&th, c2, sizeof(c2));
        if (gp <= 0) {
            // Games that lazy-load (or never link) libSceNpTrophy2 still expose
            // the UDS path. Probe the eboot process directly so the report
            // shows which NP libs are actually mapped.
            pid_t eb = proc_find_name("eboot.bin");
            if (eb <= 0) eb = proc_find_name("eboot");
            if (eb > 0) gp = eb;
        }
        char r2[2048]; int o2 = snprintf(r2, sizeof(r2), "pid=%d%s", (int)gp, c2);
        if (gp > 0 && p[5] == ':') {
            // custom: probe:libname|sym1,sym2,... or probe:<pid>:libname|syms
            char spec[1024];
            snprintf(spec, sizeof(spec), "%s", p + 6);
            pid_t tpid = gp;
            char *colon = strchr(spec, ':');
            if (colon) {
                char *sep = strchr(colon + 1, '|');
                if (sep) {
                    int v = atoi(spec);
                    if (v > 0) { tpid = v; memmove(spec, colon + 1, strlen(colon)); }
                }
            }
            char *bar = strchr(spec, '|');
            if (bar) {
                *bar = 0;
                uint32_t h = 0;
                if (krpc_dynlib_handle(tpid, spec, &h) == 0 && h) {
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2, " %s=H%u[", spec, h);
                    char *t = strtok(bar + 1, ",");
                    while (t && o2 < (int)sizeof(r2) - 200) {
                        intptr_t fn = krpc_resolve_by_name(tpid, h, t);
                        if (fn > 0)
                            o2 += snprintf(r2 + o2, sizeof(r2) - o2, "%s=%lx,", t, (long)fn);
                        t = strtok(NULL, ",");
                    }
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2, "]");
                }
            }
            kernel_set_ucred_authid(me2, oa);
            send_response(session->sock, RESP_DATA, r2, (uint32_t)o2);
            return;
        }
        if (gp > 0) {
            static const char *libs[] = {
                "libSceNpTrophy2.sprx", "libSceNpTrophy.sprx",
                "libSceNpManager.sprx", "libSceNpCommon.sprx",
                "libSceNpUniversalDataSystem.sprx", "libSceNpUniversalDataSystemGameplay.sprx",
                "libSceNpTus.sprx", "libSceNpProfile2.sprx", NULL };
            static const char *syms[] = {
                "sceNpTrophyUnlockTrophy", "sceNpTrophy2UnlockTrophy",
                "sceNpTrophyUnlockTrophyGroup", "sceNpTrophy2UnlockTrophyGroup",
                "sceNpTrophy2SystemDebugUnlockTrophy", "sceNpTrophy2SystemDebugLockTrophy",
                "sceNpTrophyGetTrophyUnlockState", "sceNpTrophy2GetTrophyUnlockState",
                "sceNpTrophyVshInit", "sceNpTrophy2VshInit", NULL };
            for (int li = 0; libs[li] && o2 < (int)sizeof(r2) - 200; li++) {
                uint32_t h = 0;
                if (krpc_dynlib_handle(gp, libs[li], &h) != 0 || !h) continue;
                o2 += snprintf(r2 + o2, sizeof(r2) - o2, " %s=H%u[", libs[li], h);
                for (int si = 0; syms[si]; si++) {
                    intptr_t fn = (intptr_t)krpc_dlsym_checked(gp, h, syms[si]);
                    if (fn > 0)
                        o2 += snprintf(r2 + o2, sizeof(r2) - o2, "%s=%lx,", syms[si], (long)fn);
                }
                o2 += snprintf(r2 + o2, sizeof(r2) - o2, "]");
            }
        }
        kernel_set_ucred_authid(me2, oa);
        send_response(session->sock, RESP_DATA, r2, (uint32_t)o2);
        return;
    }

    // "nplib[:<id|all>[:<commId>]]" — run the legacy libSceNpTrophy sequence in
    // OUR OWN process, inside a worker thread with progress + timeout. Any NP
    // call can wedge in IPC; the command thread must never block on it.
    if (!strncmp(p, "nplib", 5)) {
        int single = -1;                      // -1 = all trophies
        const char *commarg = NULL;
        if (p[5] == ':') {
            const char *a = p + 6;
            const char *c2 = strchr(a, ':');
            if (c2) { commarg = c2 + 1; }
            if (strncmp(a, "all", 3)) {
                single = atoi(a);
                if (single < 0 || single > 127) { send_error(session->sock, "bad id"); return; }
            }
        } else if (p[5]) { send_error(session->sock, "usage: nplib[:id|all][:commId]"); return; }

        pthread_mutex_lock(&g_nplib_lock);
        if (g_nplib.running && !g_nplib.done) {
            char rr[3400];
            int n = snprintf(rr, sizeof(rr), "STILL RUNNING step=%d:\n%s",
                             g_nplib.step, g_nplib.buf);
            pthread_mutex_unlock(&g_nplib_lock);
            send_response(session->sock, RESP_DATA, rr, (uint32_t)n);
            return;
        }

        memset(g_nplib.buf, 0, sizeof(g_nplib.buf));
        g_nplib.len = 0;
        g_nplib.step = 0;
        g_nplib.done = 0;
        g_nplib.single = single;
        memset(g_nplib.commid, 0, sizeof(g_nplib.commid));
        if (commarg) snprintf(g_nplib.commid, sizeof(g_nplib.commid), "%s", commarg);

        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 * 1024);
        g_nplib.running = 1;
        if (pthread_create(&t, &at, nplib_worker, NULL) != 0) {
            g_nplib.running = 0;
            pthread_mutex_unlock(&g_nplib_lock);
            send_error(session->sock, "nplib worker spawn failed");
            return;
        }
        pthread_detach(t);
        pthread_mutex_unlock(&g_nplib_lock);

        // poll up to ~40s; a wedged IPC leaves the worker parked but the
        // payload stays alive and the partial log shows the blocking step.
        for (int i = 0; i < 800 && !g_nplib.done; i++) usleep(50000);
        pthread_mutex_lock(&g_nplib_lock);
        if (g_nplib.done) g_nplib.running = 0;
        char rr[3400];
        int n = snprintf(rr, sizeof(rr), "%s%s",
                         g_nplib.done ? "" : "TIMED OUT — worker parked at step ",
                         g_nplib.done ? "" : "");
        if (!g_nplib.done)
            n += snprintf(rr + n, sizeof(rr) - n, "%d\n", g_nplib.step);
        n += snprintf(rr + n, sizeof(rr) - n, "%s", g_nplib.buf);
        pthread_mutex_unlock(&g_nplib_lock);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)n);
        return;
    }

    // "lnc" — fast in-payload scan of SceShellCore text for the B5_LNC gate:
    // `test/and ... & 6 ; jz` near an `0x8094000f` error return. Local
    // kernel_proc_copyout — avoids holding the socket for a net-side scan.
    // "lncp" — same scan but NOPs the JZ after each `test [r+x],6` site
    // (B5_LNC bypass: lnc attr gate per PHU).
    if (!strcmp(p, "lnc") || !strcmp(p, "lncp") || !strcmp(p, "lnca")) {
        int do_patch = (p[3] == 'p');
        pid_t sc = proc_find_name("SceShellCore");
        if (sc <= 0) { send_error(session->sock, "ShellCore not found"); return; }
        // exec regions
        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, sc };
        size_t size = 0;
        if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || !size) {
            send_error(session->sock, "vmmap fail"); return;
        }
        size += size / 4;
        char *vmbuf = malloc(size);
        if (!vmbuf || sysctl(mib, 4, vmbuf, &size, NULL, 0) != 0) {
            if (vmbuf) free(vmbuf);
            send_error(session->sock, "vmmap read fail"); return;
        }
        int all_sites = (p[3] == 'a');   // "lnca" — list every test&6 site
        uint64_t xr[256][2]; int xn = 0;
        for (char *pp = vmbuf; pp + sizeof(int) <= vmbuf + size && xn < 256; ) {
            struct kinfo_vmentry *kv = (struct kinfo_vmentry *)pp;
            if (kv->kve_structsize <= 0) break;
            pp += kv->kve_structsize;
            if ((kv->kve_protection & (PROT_READ|PROT_EXEC)) == (PROT_READ|PROT_EXEC)
                || (kv->kve_protection & PROT_EXEC)) {
                xr[xn][0] = kv->kve_start; xr[xn][1] = kv->kve_end; xn++;
            }
            (void)kv;
        }
        free(vmbuf);
        char *out = malloc(16384); int o = 0;
        o += snprintf(out, 16384, "pid=%d exec_regions=%d\n", (int)sc, xn);
        const uint8_t imm[4] = { 0x0f, 0x00, 0x94, 0x80 };
        static const size_t CH = 0x80000;
        uint8_t *buf = malloc(CH + 96);
        for (int r = 0; r < xn && buf; r++) {
            for (uint64_t pos = xr[r][0]; pos < xr[r][1] && o < 15000; ) {
                size_t want = (size_t)((xr[r][1] - pos) > CH ? CH : (xr[r][1] - pos));
                if (kernel_proc_copyout(sc, (intptr_t)pos, buf, want) != 0) {
                    pos += want; continue;
                }
                for (size_t i = 0; i + 4 <= want; i++) {
                    if (all_sites) {
                        // raw scan for `test/and &6` + conditional jump
                        int t6 = -1;
                        uint8_t b0 = buf[i], b1 = (i+1<want)?buf[i+1]:0;
                        if (b0 == 0xa8 && b1 == 0x06) t6 = 2;
                        else if (b0 == 0x83 && (b1 & 0xf8) == 0xe0 &&
                                 i + 2 < want && buf[i+2] == 0x06) t6 = 3;
                        else if (b0 == 0xf6 && (b1 == 0x46 || b1 == 0x86 ||
                                 b1 == 0x8e || b1 == 0xbe || b1 == 0xa6) &&
                                 i + 6 < want && buf[i+6] == 0x06) t6 = 7;
                        else if (b0 == 0x41 && b1 == 0xf6 &&
                                 i + 7 < want && buf[i+7] == 0x06) t6 = 8;
                        if (t6 < 0) continue;
                        size_t j = i + t6;
                        const char *kind = NULL;
                        if (j + 1 < want && buf[j] == 0x74) kind = "jz.s";
                        else if (j + 1 < want && buf[j] == 0x75) kind = "jnz.s";
                        else if (j + 5 < want && buf[j] == 0x0f && buf[j+1] == 0x84) kind = "jz.l";
                        else if (j + 5 < want && buf[j] == 0x0f && buf[j+1] == 0x85) kind = "jnz.l";
                        if (!kind) continue;
                        o += snprintf(out + o, 16384 - o, "site @0x%llx %s: ",
                            (unsigned long long)(pos + i), kind);
                        for (int k = 0; k < 20 && i + k < want; k++)
                            o += snprintf(out + o, 16384 - o, "%02x", buf[i + k]);
                        o += snprintf(out + o, 16384 - o, "\n");
                        if (o > 15000) break;
                        continue;
                    }
                    if (memcmp(buf + i, imm, 4) != 0) continue;
                    // check preceding ~96 bytes for a mask-6 test
                    int found6 = -1;
                    for (int j = (int)i - 96; j <= (int)i - 4; j++) {
                        if (j < 0) continue;
                        uint8_t b0 = buf[j], b1 = buf[j + 1];
                        // f6 /4x|8x disp8/32 ,6   | 41 f6 ... | a8 06 | 83 eX 06
                        if ((b0 == 0xf6 || b0 == 0xa8) && 0) {}
                        if (b0 == 0xa8 && b1 == 0x06) { found6 = j; break; }
                        if (b0 == 0x83 && (b1 & 0xf8) == 0xe0 && buf[j+2] == 0x06) { found6 = j; break; }
                        if (b0 == 0xf6 && (b1 == 0x46 || b1 == 0x86 || b1 == 0x8e ||
                            b1 == 0xbe || b1 == 0xa6) && buf[j+6] == 0x06) { found6 = j; break; }
                        if (b0 == 0x41 && b1 == 0xf6 && buf[j+6] == 0x06) { found6 = j; break; }
                    }
                    if (found6 >= 0) {
                        o += snprintf(out + o, 16384 - o,
                            "hit @0x%llx test6@-0x%x: ",
                            (unsigned long long)(pos + i), (unsigned)(i - found6));
                        for (int k = found6; k < (int)i + 8 && k < (int)want; k++)
                            o += snprintf(out + o, 16384 - o, "%02x", buf[k]);
                        o += snprintf(out + o, 16384 - o, "\n");
                        if (do_patch) {
                            // JZ expected immediately after the test insn;
                            // instruction length depends on the encoding form.
                            uint8_t b0 = buf[found6];
                            int tlen = 0;
                            if (b0 == 0xa8) tlen = 2;                    // a8 06
                            else if (b0 == 0x83) tlen = 3;               // 83 e? 06
                            else if (b0 == 0xf6) tlen = 7;               // f6 86 d32 06
                            else if (b0 == 0x41) tlen = 8;               // 41 f6 .. 06
                            int j = found6 + tlen;
                            int jzlen = 0;
                            if (tlen && j + 1 < (int)want) {
                                if (buf[j] == 0x74) jzlen = 2;
                                else if (buf[j] == 0x0f && buf[j+1] == 0x84) jzlen = 6;
                            }
                            if (jzlen) {
                                uint64_t va = pos + (uint64_t)j;
                                uint8_t nops[6] = {0x90,0x90,0x90,0x90,0x90,0x90};
                                int prc = kernel_proc_copyin(sc, nops, (intptr_t)va, jzlen);
                                o += snprintf(out + o, 16384 - o,
                                    "PATCH jz+%d @0x%llx rc=%d\n",
                                    jzlen, (unsigned long long)va, prc);
                            } else {
                                o += snprintf(out + o, 16384 - o,
                                    "NOPATCH no-jz (tlen=%d)\n", tlen);
                            }
                        }
                    }
                }
                pos += (want > 96) ? want - 96 : want;
            }
        }
        free(buf);
        send_response(session->sock, RESP_DATA, out, (uint32_t)o);
        free(out);
        return;
    }

    // "kread:<pid>:<va_hex>:<len>" — raw kernel_proc_copyout hexdump of any
    // process VA. mem_read (0x69) reads our own map; this path reads the
    // target's real pages via the kernel.
    if (!strncmp(p, "kread:", 6)) {
        int kpid = 0; uint64_t kva = 0; int klen = 0;
        sscanf(p + 6, "%d:%llx:%d", &kpid, (unsigned long long *)&kva, &klen);
        if (kpid <= 0 || !kva || klen <= 0 || klen > 65536) {
            send_error(session->sock, "usage kread:pid:va:len"); return;
        }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint8_t *kb = malloc(klen);
        int rc = kb ? kernel_proc_copyout(kpid, (intptr_t)kva, kb, klen) : -1;
        kernel_set_ucred_authid(me, oa);
        if (rc != 0) { if (kb) free(kb); send_error(session->sock, "copyout fail"); return; }
        send_response(session->sock, RESP_DATA, kb, (uint32_t)klen);
        free(kb);
        return;
    }

    // "kscan:<pid>:<hexpat>" — in-payload exec-region pattern scan via kernel
    // copyout. Prints "hit @0x<va>" lines only (bounded).
    if (!strncmp(p, "kscan:", 6)) {
        int kpid = 0; char hbuf[64];
        if (sscanf(p + 6, "%d:%63s", &kpid, hbuf) != 2 || kpid <= 0) {
            send_error(session->sock, "usage kscan:pid:hexbytes"); return;
        }
        uint8_t pat[32]; int plen = 0;
        for (const char *q = hbuf; *q && q[1] && plen < 32; q += 2) {
            unsigned v; sscanf(q, "%02x", &v); pat[plen++] = (uint8_t)v;
        }
        int all_regions = (plen > 0 && pat[plen - 1] == 0x7e);   // trailing '~'
        if (all_regions) plen--;
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, kpid };
        size_t size = 0;
        sysctl(mib, 4, NULL, &size, NULL, 0);
        size += size / 4;
        char *vmbuf = malloc(size);
        char *out = malloc(16384); int o = 0;
        if (vmbuf && sysctl(mib, 4, vmbuf, &size, NULL, 0) == 0) {
            const size_t CH = 0x80000;
            uint8_t *buf = malloc(CH + 64);
            for (char *pp = vmbuf; pp + sizeof(int) <= vmbuf + size && o < 15000; ) {
                struct kinfo_vmentry *kv = (struct kinfo_vmentry *)pp;
                if (kv->kve_structsize <= 0) break;
                pp += kv->kve_structsize;
                if (!(kv->kve_protection & (PROT_EXEC | PROT_READ)) ||
                    (!all_regions && !(kv->kve_protection & PROT_EXEC))) continue;
                for (uint64_t pos = kv->kve_start; pos < kv->kve_end && o < 15000; ) {
                    size_t want = (kv->kve_end - pos) > CH ? CH : (size_t)(kv->kve_end - pos);
                    if (kernel_proc_copyout(kpid, (intptr_t)pos, buf, want) != 0) {
                        pos += want; continue;
                    }
                    for (size_t i = 0; i + plen <= want && o < 15000; i++) {
                        if (memcmp(buf + i, pat, plen) == 0) {
                            o += snprintf(out + o, 16384 - o, "@0x%llx: ",
                                (unsigned long long)(pos + i));
                            int st = (i > 24) ? (int)i - 24 : 0;
                            for (int k = st; k < (int)i + 24 && k < (int)want; k++)
                                o += snprintf(out + o, 16384 - o, "%02x", buf[k]);
                            o += snprintf(out + o, 16384 - o, "\n");
                        }
                    }
                    pos += (want > 32) ? want - 32 : want;
                }
            }
            free(buf);
        }
        kernel_set_ucred_authid(me, oa);
        free(vmbuf);
        if (o == 0) o += snprintf(out, 16384, "no hits");
        send_response(session->sock, RESP_DATA, out, (uint32_t)o);
        free(out);
        return;
    }

    // "pinfo:<pid>" — dump the proc struct so we can locate the exec-time
    // authinfo (the signed-attributes field the daemon's debug check reads,
    // distinct from the ucred's mutable cr_sceAttrs). Compare a debug-authority
    // process (SceShellCore) against a game to find which field carries bit-30.
    // "pinfo:<pid>:<kaddr_hex>" — dump 0x80 bytes at a KERNEL address (to
    // follow proc pointer fields like p_authinfo/p_ucred).
    if (!strncmp(p, "pinfo:", 6)) {
        char *colon = strchr(p + 6, ':');
        if (colon) {
            intptr_t kaddr = (intptr_t)strtoull(colon + 1, NULL, 16);
            if (!kaddr) { send_error(session->sock, "usage pinfo:pid:kaddr"); return; }
            pid_t me = getpid();
            uint64_t oa = kernel_get_ucred_authid(me);
            kernel_set_ucred_authid(me, 0x4800000000010003ULL);
            char *m = malloc(4096); int n = 0;
            for (int off = 0; off < 0x80 && n < 3900; off += 8)
                n += snprintf(m + n, 4096 - n, "+%02x:%016lx\n", off,
                              (unsigned long)kernel_getlong(kaddr + off));
            kernel_set_ucred_authid(me, oa);
            send_response(session->sock, RESP_DATA, m, (uint32_t)n);
            free(m);
            return;
        }
        int kpid = atoi(p + 6);
        if (kpid <= 0) { send_error(session->sock, "usage pinfo:pid"); return; }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        intptr_t proc = kernel_get_proc(kpid);
        char *m = malloc(16384); int n = 0;
        if (!proc) {
            n += snprintf(m + n, 16384 - n, "pid=%d no proc\n", kpid);
        } else {
            n += snprintf(m + n, 16384 - n, "pid=%d proc=%lx\n", kpid, (long)proc);
            // dump a wide window of proc fields as u64 — authinfo is a
            // distinctive region of the exec-time signed attributes.
            for (long off = 0; off < 0x400 && n < 15000; off += 8) {
                uint64_t v = kernel_getlong((intptr_t)(proc + off));
                n += snprintf(m + n, 16384 - n, "+%03lx:%016llx\n",
                              off, (unsigned long long)v);
            }
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, m, (uint32_t)n);
        free(m);
        return;
    }

    // "ucred:<pid>" — dump authid + caps + attrs (find the authinfo bit30 field).
    // "kset:<kaddr_hex>:<val_hex>" — write a u64 to a kernel address (e.g.
    // proc->p_authinfo). Used to lend a process another's signed attributes.
    if (!strncmp(p, "kset:", 5)) {
        char *colon = strchr(p + 5, ':');
        if (!colon) { send_error(session->sock, "usage kset:kaddr:val"); return; }
        intptr_t kaddr = (intptr_t)strtoull(p + 5, NULL, 16);
        uint64_t kval = strtoull(colon + 1, NULL, 16);
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        kernel_setlong(kaddr, kval);
        kernel_set_ucred_authid(me, oa);
        char m[64]; int n = snprintf(m, 64, "set %lx = %lx\n",
                                     (long)kaddr, (long)kval);
        send_response(session->sock, RESP_DATA, m, (uint32_t)n);
        return;
    }
    if (!strncmp(p, "ucred:", 6)) {
        int kpid = atoi(p + 6);
        if (kpid <= 0) { send_error(session->sock, "usage ucred:pid"); return; }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint64_t authid = kernel_get_ucred_authid(kpid);
        uint8_t caps[16], attrs[32];
        memset(caps, 0, sizeof(caps)); memset(attrs, 0, sizeof(attrs));
        int c1 = kernel_get_ucred_caps(kpid, caps);
        int c2 = kernel_get_ucred_attrs(kpid, attrs);
        kernel_set_ucred_authid(me, oa);
        char m[256]; int n = snprintf(m, sizeof(m),
            "pid=%d authid=%llx caps_rc=%d attrs_rc=%d\ncaps:", kpid,
            (unsigned long long)authid, c1, c2);
        for (int i = 0; i < 16; i++) n += snprintf(m + n, sizeof(m) - n, "%02x", caps[i]);
        n += snprintf(m + n, sizeof(m) - n, "\nattrs:");
        for (int i = 0; i < 32; i++) n += snprintf(m + n, sizeof(m) - n, "%02x", attrs[i]);
        send_response(session->sock, RESP_DATA, m, (uint32_t)n);
        return;
    }

    // "kwrite:<pid>:<va_hex>:<hexdata>" — kernel_proc_copyin write.
    if (!strncmp(p, "kwrite:", 7)) {
        int kpid = 0; uint64_t kva = 0; char hbuf[96];
        if (sscanf(p + 7, "%d:%llx:%95s", &kpid, (unsigned long long *)&kva, hbuf) != 3
            || kpid <= 0 || !kva) {
            send_error(session->sock, "usage kwrite:pid:va:hex"); return;
        }
        uint8_t wbuf[48]; int wlen = 0;
        for (const char *q = hbuf; *q && q[1] && wlen < 48; q += 2) {
            unsigned v; sscanf(q, "%02x", &v); wbuf[wlen++] = (uint8_t)v;
        }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        int rc = kernel_proc_copyin(kpid, wbuf, (intptr_t)kva, wlen);
        kernel_set_ucred_authid(me, oa);
        char m[96];
        snprintf(m, sizeof(m), "wrote %dB @0x%llx pid=%d rc=%d", wlen,
                 (unsigned long long)kva, kpid, rc);
        send_response(session->sock, RESP_DATA, m, (uint32_t)strlen(m));
        return;
    }

    // "kdump:<pid>:<va_hex>:<len>:<path>" — dump target process memory to a
    // file under /data so it can be pulled via FTP for offline disasm.
    if (!strncmp(p, "kdump:", 6)) {
        int kpid = 0; uint64_t kva = 0; int klen = 0; char path[200];
        if (sscanf(p + 6, "%d:%llx:%d:%199s", &kpid,
                   (unsigned long long *)&kva, &klen, path) != 4
            || kpid <= 0 || !kva || klen <= 0 || klen > 8 * 1024 * 1024) {
            send_error(session->sock, "usage kdump:pid:va:len:/data/path");
            return;
        }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int bad = 0; long done = 0;
        if (fd >= 0) {
            uint8_t *buf = malloc(65536);
            for (long off = 0; off < klen && buf; off += 65536) {
                size_t want = (klen - off) > 65536 ? 65536 : (size_t)(klen - off);
                if (kernel_proc_copyout(kpid, (intptr_t)(kva + off), buf, want) != 0) {
                    memset(buf, 0, want); bad++;
                }
                if (write(fd, buf, want) != (ssize_t)want) { bad++; break; }
                done += want;
            }
            free(buf);
            close(fd);
        }
        kernel_set_ucred_authid(me, oa);
        char m[256];
        snprintf(m, sizeof(m), "dump %ld/%dB pid=%d va=%llx -> %s badchunks=%d fd=%d",
                 done, klen, kpid, (unsigned long long)kva, path, bad, fd);
        send_response(session->sock, RESP_DATA, m, (uint32_t)strlen(m));
        return;
    }

    // "udsr" — resolve the Int* (internal record/stat) API symbols inside the
    // game process and hexdump their prologues so signatures can be derived.
    if (!strcmp(p, "udsr")) {
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running");
            return;
        }
        uint32_t uh = 0;
        krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        if (!uh) { kernel_set_ucred_authid(me, oa); send_error(session->sock, "no uds lib"); return; }
        static const char *syms[] = {
            "sceNpUniversalDataSystemIntInitialize",
            "sceNpUniversalDataSystemIntCreateContext",
            "sceNpUniversalDataSystemIntCreateHandle",
            "sceNpUniversalDataSystemIntRegisterContext",
            "sceNpUniversalDataSystemIntCreateRecordObject",
            "sceNpUniversalDataSystemIntCreateRecordData",
            "sceNpUniversalDataSystemIntRecordObjectSetInt32",
            "sceNpUniversalDataSystemIntRecordObjectSetInt64",
            "sceNpUniversalDataSystemIntRecordObjectSetString",
            "sceNpUniversalDataSystemIntPostRecordData",
            "sceNpUniversalDataSystemIntDebugGetStatData",
            "sceNpUniversalDataSystemIntDebugDumpStats",
            "sceNpUniversalDataSystemIntNetSyncTitles",
            "sceNpUniversalDataSystemPostEvent",
            "sceNpUniversalDataSystemRegisterContext",
            NULL
        };
        char *out = malloc(8192); int o = 0;
        o += snprintf(out, 8192, "pid=%d uh=%x\n", (int)pid, uh);
        for (int i = 0; syms[i] && o < 7000; i++) {
            intptr_t f = (intptr_t)krpc_dlsym_checked(pid, uh, syms[i]);
            o += snprintf(out + o, 8192 - o, "%s=%lx\n", syms[i] + 24, (long)f);
            if (f > 0) {
                uint8_t code[64];
                if (rpc_read(pid, f, code, sizeof(code)) == 0) {
                    for (int k = 0; k < 48; k++)
                        o += snprintf(out + o, 8192 - o, "%02x", code[k]);
                    o += snprintf(out + o, 8192 - o, "\n");
                }
            }
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, out, (uint32_t)o);
        free(out);
        return;
    }

    // "auth" — scan ShellCore text for the B5 debug-auth function:
    // it tests bit 30 of authinfo (shr reg,0x1e ; and reg,1) — a very
    // distinctive pattern. "authp" patches every match to `mov eax,1; ret`.
    if (!strcmp(p, "auth") || !strcmp(p, "authp") ||
        !strncmp(p, "auth:", 5) || !strncmp(p, "authp:", 6)) {
        int do_patch = (p[4] == 'p');
        pid_t sc = 0;
        const char *colon = strchr(p, ':');
        if (colon) sc = (pid_t)strtol(colon + 1, NULL, 0);
        if (sc <= 0) sc = proc_find_name("SceShellCore");
        if (sc <= 0) { send_error(session->sock, "ShellCore not found"); return; }
        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, sc };
        size_t size = 0;
        if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || !size) {
            send_error(session->sock, "vmmap fail"); return;
        }
        size += size / 4;
        char *vmbuf = malloc(size);
        if (!vmbuf || sysctl(mib, 4, vmbuf, &size, NULL, 0) != 0) {
            if (vmbuf) free(vmbuf);
            send_error(session->sock, "vmmap read fail"); return;
        }
        uint64_t xr[256][2]; int xn = 0;
        for (char *pp = vmbuf; pp + sizeof(int) <= vmbuf + size && xn < 256; ) {
            struct kinfo_vmentry *kv = (struct kinfo_vmentry *)pp;
            if (kv->kve_structsize <= 0) break;
            pp += kv->kve_structsize;
            if (kv->kve_protection & PROT_EXEC) {
                xr[xn][0] = kv->kve_start; xr[xn][1] = kv->kve_end; xn++;
            }
        }
        free(vmbuf);
        char *out = malloc(16384); int o = 0;
        o += snprintf(out, 16384, "pid=%d exec_regions=%d\n", (int)sc, xn);
        const size_t CH = 0x80000;
        uint8_t *buf = malloc(CH + 8);
        for (int r = 0; r < xn && buf; r++) {
            for (uint64_t pos = xr[r][0]; pos < xr[r][1] && o < 14000; ) {
                size_t want = (size_t)((xr[r][1]-pos) > CH ? CH : (xr[r][1]-pos));
                if (kernel_proc_copyout(sc, (intptr_t)pos, buf, want) != 0) {
                    pos += want; continue;
                }
                for (size_t i = 0; i + 4 <= want; i++) {
                    // 0x805539xx = trophy debug-auth rejection family —
                    // `b8 XX 39 55 80` = mov eax,<err>. authp zeroes the imm.
                    if (i + 5 <= want && buf[i] == 0xb8 &&
                        buf[i+2] == 0x39 && buf[i+3] == 0x55 && buf[i+4] == 0x80) {
                        uint8_t ec = buf[i+1];   // error low byte
                        o += snprintf(out + o, 16384 - o, "err805539%02x @0x%llx: ",
                            ec, (unsigned long long)(pos + i));
                        int st = (i > 32) ? (int)i - 32 : 0;
                        for (int k = st; k < (int)i + 16 && k < (int)want; k++)
                            o += snprintf(out + o, 16384 - o, "%02x", buf[k]);
                        // trace the auth-check call: nearest `e8 rel32` in the
                        // ~20 bytes before the mov — report its target so we
                        // can find the shared gate function.
                        for (int k = (int)i - 1; k >= st && k >= (int)i - 20; k--) {
                            if (buf[k] == 0xe8) {
                                int32_t rel; memcpy(&rel, buf + k + 1, 4);
                                uint64_t tgt = pos + k + 5 + (int64_t)rel;
                                o += snprintf(out + o, 16384 - o,
                                    " call@0x%llx->0x%llx",
                                    (unsigned long long)(pos + k),
                                    (unsigned long long)tgt);
                                break;
                            }
                        }
                        o += snprintf(out + o, 16384 - o, "\n");
                        if (do_patch) {
                            // turn `mov eax,0x805539xx` into `mov eax,0`
                            uint8_t z[4] = {0,0,0,0};
                            int prc = kernel_proc_copyin(sc, z, (intptr_t)(pos+i+1), 4);
                            o += snprintf(out + o, 16384 - o,
                                "PATCH err->0 @0x%llx rc=%d\n",
                                (unsigned long long)(pos+i), prc);
                        }
                        continue;
                    }
                    // bit-30 test: `test reg,0x40000000` (f7 cX 00000040) or
                    // `test eax,0x40000000` (a9 00000040)
                    int b0 = buf[i];
                    if ((b0 == 0xf7 && (buf[i+1] & 0xf8) == 0xc0 &&
                         i + 5 < want && buf[i+2] == 0x00 && buf[i+3] == 0x00 &&
                         buf[i+4] == 0x00 && buf[i+5] == 0x40) ||
                        (b0 == 0xa9 && i + 4 < want && buf[i+1] == 0x00 &&
                         buf[i+2] == 0x00 && buf[i+3] == 0x00 && buf[i+4] == 0x40)) {
                        o += snprintf(out + o, 16384 - o, "test30 @0x%llx: ",
                            (unsigned long long)(pos + i));
                        int st = (i > 24) ? (int)i - 24 : 0;
                        for (int k = st; k < (int)i + 16 && k < (int)want; k++)
                            o += snprintf(out + o, 16384 - o, "%02x", buf[k]);
                        o += snprintf(out + o, 16384 - o, "\n");
                        continue;
                    }
                    // shr reg,0x1e followed by and reg,1 — the debug-auth
                    // bit-30 test per PHU FUN_019f0660.
                    {
                    int is_shr = 0; size_t sl = 0;
                    if (b0 == 0xc1 && (buf[i+1] & 0xf8) == 0xe8 && buf[i+2] == 0x1e) { is_shr=1; sl=3; }
                    else if (b0 == 0x41 && buf[i+1] == 0xc1 && (buf[i+2] & 0xf8) == 0xe8 && buf[i+3] == 0x1e) { is_shr=1; sl=4; }
                    if (!is_shr) continue;
                    // require `and <same-or-any-reg>,1` within next 6 bytes
                    int has_and1 = 0;
                    for (size_t k = i + sl; k < i + sl + 6 && k + 2 < want; k++) {
                        if (buf[k] == 0x83 && (buf[k+1] & 0xf8) == 0xe0 && buf[k+2] == 0x01) { has_and1 = 1; break; }
                        if (buf[k] == 0x41 && buf[k+1] == 0x83 && (buf[k+2] & 0xf8) == 0xe0 && buf[k+3] == 0x01) { has_and1 = 1; break; }
                        if (buf[k] == 0x25 && buf[k+1] == 0x01 && buf[k+2] == 0x00) { has_and1 = 1; break; } // and eax,1
                    }
                    if (!has_and1) continue;
                    o += snprintf(out + o, 16384 - o, "shr30 @0x%llx: ",
                        (unsigned long long)(pos + i));
                    int st = (i > 24) ? (int)i - 24 : 0;
                    for (int k = st; k < (int)i + 16 && k < (int)want; k++)
                        o += snprintf(out + o, 16384 - o, "%02x", buf[k]);
                    o += snprintf(out + o, 16384 - o, "\n");
                    }
                }
                pos += (want > 8) ? want - 8 : want;
            }
        }
        free(buf);
        send_response(session->sock, RESP_DATA, out, (uint32_t)o);
        free(out);
        (void)do_patch;
        return;
    }

    // "udsn:<id>" — post _UnlockTrophy then call IntNetSyncTitles to force
    // the daemon to drain the persisted event queue (events.dat → stats).
    if (!strncmp(p, "udsn:", 5)) {
        int tid = atoi(p + 5);
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t uh = 0;
        krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        intptr_t f_init = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemInitialize") : 0;
        intptr_t f_cctx = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateContext") : 0;
        intptr_t f_chnd = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateHandle") : 0;
        intptr_t f_reg  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemRegisterContext") : 0;
        intptr_t f_cev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateEvent") : 0;
        intptr_t f_si3  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt32") : 0;
        intptr_t f_post = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemPostEvent") : 0;
        intptr_t f_nst  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemIntNetSyncTitles") : 0;
        intptr_t f_dev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyEvent") : 0;
        intptr_t f_dh   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyHandle") : 0;
        intptr_t f_dc   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyContext") : 0;
        intptr_t f_fg   = 0;
        uint32_t ush = 0;
        if (krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush) == 0 && ush)
            f_fg = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        char rr[3000];
        int o = snprintf(rr, sizeof(rr), "pid=%d nst=%lx", (int)pid, (long)f_nst);
        if (!f_cctx || !f_chnd || !f_cev || !f_si3 || !f_post || !f_nst) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, rr); return;
        }
        rpc_sess_t s;
        if (rpc_attach(&s, pid, f_cctx) != 0 || s.dead) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "attach fail"); return;
        }
        uint32_t uid = 0;
        if (f_fg) { rpc_call(&s, f_fg, s.scratch + 0x40, 0,0,0,0,0); rpc_read(pid, s.scratch+0x40, &uid, 4); }
        if (!uid) uid = 0x1b68ce95;
        intptr_t sn = s.scratch + 0x100, st = s.scratch + 0x120;
        rpc_write(pid, sn, "_UnlockTrophy", 14);
        rpc_write(pid, st, "_trophy_id", 11);
        if (f_init && !s.dead) {
            uint64_t ip[2] = { 16, 128u * 1024 };
            rpc_write(pid, s.scratch + 0x60, ip, sizeof(ip));
            rpc_call(&s, f_init, s.scratch + 0x60, 0,0,0,0,0);
        }
        int32_t ctx = 0, hnd = 0;
        rpc_call(&s, f_cctx, s.scratch, uid, 0, 0, 0, 0);
        rpc_read(pid, s.scratch, &ctx, 4);
        rpc_call(&s, f_chnd, s.scratch + 8, 0, 0, 0, 0, 0);
        rpc_read(pid, s.scratch + 8, &hnd, 4);
        long r_reg = rpc_call(&s, f_reg, ctx, hnd, 0, 0, 0, 0);
        uint64_t ev = 0;
        rpc_call(&s, f_cev, sn, 0, s.scratch + 0x10, s.scratch + 0x60, 0, 0);
        rpc_read(pid, s.scratch + 0x10, &ev, 8);
        uint64_t pobj = 0;
        rpc_read(pid, s.scratch + 0x60, &pobj, 8);
        if (!pobj) pobj = ev;
        long r_s = ev ? rpc_call(&s, f_si3, (long)pobj, st, tid, 0, 0, 0) : -1;
        long r_post = ev ? rpc_call(&s, f_post, ctx, hnd, (long)ev, 1, 0, 0) : -1;
        if (!s.dead) usleep(300000);
        // probe the IntNetSyncTitles arg space — IPC cmd 0x10012 takes
        // {ctx(32b), a2(32b), a3(64b)}; a2 is likely an enum, a3 a timeout/flags
        long nst_try[8];
        memset(nst_try, 0, sizeof(nst_try));
        // also try the game's own ctx (borrowed from the UDS singleton table)
        intptr_t ubase = f_post ? (f_post - 0x9c90) : 0;
        intptr_t singleton = 0;
        int32_t gctx = 0;
        if (ubase) {
            rpc_read(pid, ubase + 0x24088, &singleton, 8);
            for (intptr_t sl = singleton + 0x28; sl <= singleton + 0x160; sl += 8) {
                intptr_t node = 0; rpc_read(pid, sl, &node, 8);
                if (!node) continue;
                int32_t cid = 0; uint8_t act = 0;
                rpc_read(pid, node + 8, &cid, 4); rpc_read(pid, node + 0x14, &act, 1);
                if (cid > 0 && act && cid != ctx) { gctx = cid; break; }
            }
        }
        struct { int a2; long a3; } nst_args[4] = {
            {0, 0}, {1, 0}, {0, 60000000}, {1, 60000000},
        };
        for (int i = 0; i < 4 && !s.dead; i++)
            nst_try[i] = rpc_call(&s, f_nst, ctx, nst_args[i].a2, nst_args[i].a3, 0, 0, 0);
        long nst_g[4] = {0,0,0,0};
        if (gctx > 0)
            for (int i = 0; i < 4 && !s.dead; i++)
                nst_g[i] = rpc_call(&s, f_nst, gctx, nst_args[i].a2, nst_args[i].a3, 0, 0, 0);
        intptr_t f_term = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemTerminate") : 0;
        intptr_t f_abort = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemAbortHandle") : 0;
        // Terminate is risky inside the live game (tears down its UDS client
        // state) — only run it when explicitly asked via udsn:<id>:t
        long r_term = (f_term > 0 && !s.dead && strstr(p, ":t"))
            ? rpc_call(&s, f_term, 0,0,0,0,0,0) : -999;
        o += snprintf(rr + o, sizeof(rr) - o,
            " uid=%x ctx=%d hnd=%d reg=%lx ev=%lx s=%lx post=%lx"
            " nst[00]=%lx nst[10]=%lx nst[0t]=%lx nst[1t]=%lx"
            " gctx=%d gnst[00]=%lx gnst[10]=%lx gnst[0t]=%lx gnst[1t]=%lx"
            " term=%lx abort=%lx dead=%d",
            uid, ctx, hnd, r_reg, (long)ev, r_s, r_post,
            nst_try[0], nst_try[1], nst_try[2], nst_try[3],
            gctx, nst_g[0], nst_g[1], nst_g[2], nst_g[3], r_term, (long)f_abort, s.dead);
        if (!s.dead) {
            usleep(500000);
            if (ev && f_dev) rpc_call(&s, f_dev, (long)ev, 0,0,0,0,0);
            if (hnd && f_dh) rpc_call(&s, f_dh, hnd, 0,0,0,0,0);
            if (ctx && f_dc) rpc_call(&s, f_dc, ctx, 0,0,0,0,0);
        }
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "t2u:<id>" — direct award via the daemon debug op. The export exists on
    // this firmware as sceNpTrophy2SystemDebugUnlockTrophy(ctx, hnd, params*):
    // params[0]=2 selects unlock-by-id (validated 1..49), params[1]=trophy id.
    // The lib resolves ctx/hnd to daemon session ids and IPMIs the award to
    // SceShellCore — the same op the trophy service itself performs. Runs on
    // the game's borrowed registered pair.
    if (!strncmp(p, "t2u:", 4)) {
        int tid = atoi(p + 4);
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t t2h = 0;
        krpc_dynlib_handle(pid, "libSceNpTrophy2.sprx", &t2h);
        intptr_t f_tcc = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateContext") : 0;
        intptr_t f_tch = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateHandle") : 0;
        intptr_t f_unl = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDebugUnlockTrophy") : 0;
        intptr_t f_lck = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDebugLockTrophy") : 0;
        intptr_t f_tgi = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2GetGameInfo") : 0;
        intptr_t f_tti = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2GetTrophyInfo") : 0;
        intptr_t f_tdh = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2DestroyHandle") : 0;
        char rr[2048];
        int o = snprintf(rr, sizeof(rr), "pid=%d t2h=%x tcc=%lx unl=%lx lck=%lx",
                         (int)pid, t2h, (long)f_tcc, (long)f_unl, (long)f_lck);
        rpc_sess_t s;
        memset(&s, 0, sizeof(s));
        if (f_tcc > 0 && rpc_attach(&s, pid, f_tcc) == 0) {
            int32_t tctx = -1, thnd = -1;
            intptr_t tbl = 0;
            rpc_read(pid, (f_tcc - 0x150) + 0x18080, &tbl, 8);
            for (intptr_t off = 0x158; tbl && off <= 0x250; off += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + off, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { tctx = cid; break; }
            }
            for (intptr_t off = 0x38; tbl && off <= 0x130; off += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + off, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { thnd = cid; break; }
            }
            int minted = 0;
            if (tctx > 0 && thnd <= 0 && f_tch > 0 && !s.dead) {
                rpc_call(&s, f_tch, s.scratch + 0x28, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x28, &thnd, 4);
                minted = thnd > 0;
            }
            o += snprintf(rr + o, sizeof(rr) - o, " tbl=%lx ctx=%d hnd=%d",
                          (long)tbl, tctx, thnd);
            if (tctx > 0 && thnd > 0 && f_unl > 0 && !s.dead) {
                // params: +0=2 (unlock-by-id), +4=trophyId, rest zero
                int32_t prm[16];
                memset(prm, 0, sizeof(prm));
                prm[0] = 2;
                prm[1] = tid;
                rpc_write(pid, s.scratch + 0x80, prm, sizeof(prm));
                long ru = rpc_call(&s, f_unl, tctx, thnd,
                                   s.scratch + 0x80, 0, 0, 0);
                o += snprintf(rr + o, sizeof(rr) - o, " unlock=%lx", ru);
                // post-state readback via GetTrophyInfo on the same pair
                if (f_tti > 0 && !s.dead) {
                    long rt = rpc_call(&s, f_tti, tctx, thnd, tid,
                                       s.scratch + 0x400, s.scratch + 0xa00, 0);
                    uint32_t un = 0;
                    rpc_read(pid, s.scratch + 0xa04, &un, 4);
                    o += snprintf(rr + o, sizeof(rr) - o, " info=%lx,u=%u", rt, un);
                }
                if (f_tgi > 0 && !s.dead) {
                    long rg = rpc_call(&s, f_tgi, tctx, thnd,
                                       s.scratch + 0x200, s.scratch + 0x300, 0, 0);
                    uint32_t unl2 = 0;
                    rpc_read(pid, s.scratch + 0x300, &unl2, 4);
                    o += snprintf(rr + o, sizeof(rr) - o, " game=%lx,unl=%u", rg, unl2);
                }
            }
            if (minted && f_tdh > 0 && !s.dead)
                rpc_call(&s, f_tdh, thnd, 0, 0, 0, 0, 0);
            o += snprintf(rr + o, sizeof(rr) - o, " dead=%d", s.dead);
            rpc_detach(&s);
        } else {
            o += snprintf(rr + o, sizeof(rr) - o, " attach-fail");
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "t2ui:" — borrow the game's Trophy2 ctx and invoke
    // sceNpTrophy2ShowTrophyList(ctx): the system trophy-list UI call is the
    // same trigger the XMB uses to force the daemon to evaluate pending
    // extraction before rendering the list.
    if (!strncmp(p, "t2ui", 4)) {
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t t2h = 0;
        krpc_dynlib_handle(pid, "libSceNpTrophy2.sprx", &t2h);
        intptr_t f_tcc = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateContext") : 0;
        intptr_t f_stl = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2ShowTrophyList") : 0;
        intptr_t f_tgi = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2GetGameInfo") : 0;
        intptr_t f_tti = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2GetTrophyInfo") : 0;
        intptr_t f_cb  = 0;
        {
            uint32_t nmh = 0;
            static const char *np_libs[] = { "libSceNpCommon.sprx", "libSceNpManager.sprx", NULL };
            for (int i = 0; np_libs[i] && !f_cb; i++) {
                krpc_dynlib_handle(pid, np_libs[i], &nmh);
                if (nmh) f_cb = krpc_resolve_by_name(pid, nmh, "sceNpCheckCallback");
            }
        }
        char rr[1024];
        int o = snprintf(rr, sizeof(rr), "pid=%d tcc=%lx stl=%lx cb=%lx",
                         (int)pid, (long)f_tcc, (long)f_stl, (long)f_cb);
        rpc_sess_t s;
        memset(&s, 0, sizeof(s));
        if (f_tcc > 0 && rpc_attach(&s, pid, f_tcc) == 0) {
            int32_t tctx = -1;
            intptr_t tbl = 0;
            rpc_read(pid, (f_tcc - 0x150) + 0x18080, &tbl, 8);
            for (intptr_t off = 0x158; tbl && off <= 0x250; off += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + off, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { tctx = cid; break; }
            }
            int32_t thnd = -1;
            for (intptr_t off = 0x38; tbl && off <= 0x130; off += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + off, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { thnd = cid; break; }
            }
            o += snprintf(rr + o, sizeof(rr) - o, " tbl=%lx ctx=%d hnd=%d",
                          (long)tbl, tctx, thnd);
            if (tctx > 0 && f_stl > 0 && !s.dead) {
                long rs = rpc_call(&s, f_stl, tctx, 0, 0, 0, 0, 0);
                o += snprintf(rr + o, sizeof(rr) - o, " showlist=%lx", rs);
            }
            if (thnd > 0 && f_tgi > 0 && !s.dead) {
                long rg = rpc_call(&s, f_tgi, tctx, thnd,
                                   s.scratch + 0x200, s.scratch + 0x300, 0, 0);
                uint32_t unl2 = 0;
                rpc_read(pid, s.scratch + 0x300, &unl2, 4);
                o += snprintf(rr + o, sizeof(rr) - o, " game=%lx,unl=%u", rg, unl2);
            }
            for (int i = 1; i <= 3 && thnd > 0 && f_tti > 0 && !s.dead; i++) {
                long rt = rpc_call(&s, f_tti, tctx, thnd, i,
                                   s.scratch + 0x400, s.scratch + 0xa00, 0);
                uint32_t un = 0;
                rpc_read(pid, s.scratch + 0xa04, &un, 4);
                o += snprintf(rr + o, sizeof(rr) - o, " t%d=%lx,u=%u", i, rt, un);
            }
            if (f_cb > 0 && !s.dead)
                rpc_call(&s, f_cb, 0, 0, 0, 0, 0, 0);
            o += snprintf(rr + o, sizeof(rr) - o, " dead=%d", s.dead);
            rpc_detach(&s);
        } else {
            o += snprintf(rr + o, sizeof(rr) - o, " attach-fail");
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "su:<id>" — call the daemon debug-unlock op from inside SceShellUI.
    // The op is auth-gated for game callers (0x80553908); a vsh process is
    // the intended caller class. Probes libSceNpTrophy2 in SceShellUI,
    // creates its own ctx+handle pair and IPMIs the award.
    if (!strncmp(p, "su:", 3) || !strncmp(p, "sul:", 4)) {
        int tid = atoi(p + (p[2] == 'l' ? 4 : 3));
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        pid_t pid = proc_find_name("SceShellUI");
        char rr[1024];
        int o = snprintf(rr, sizeof(rr), "shellpid=%d", (int)pid);
        uint32_t t2h = 0;
        if (pid > 0)
            krpc_dynlib_handle(pid, "libSceNpTrophy2.sprx", &t2h);
        intptr_t f_tcc = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemCreateContext") : 0;
        if (!f_tcc) f_tcc = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateContext") : 0;
        intptr_t f_tch = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemCreateHandle") : 0;
        if (!f_tch) f_tch = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2CreateHandle") : 0;
        intptr_t f_reg = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2RegisterContext") : 0;
        intptr_t f_unl = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDebugUnlockTrophy") : 0;
        intptr_t f_lck = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDebugLockTrophy") : 0;
        int want_lock = (p[2] == 'l');   // "sul:<id>" uses the debug LOCK op
        intptr_t f_op = want_lock ? f_lck : f_unl;
        intptr_t f_tdh = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDestroyHandle") : 0;
        if (!f_tdh) f_tdh = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2DestroyHandle") : 0;
        intptr_t f_tdc = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemDestroyContext") : 0;
        if (!f_tdc) f_tdc = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2DestroyContext") : 0;
        intptr_t f_fgu = 0;
        {
            uint32_t ush = 0;
            krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush);
            if (ush) f_fgu = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        }
        o += snprintf(rr + o, sizeof(rr) - o, " t2h=%x tcc=%lx unl=%lx fgu=%lx",
                      t2h, (long)f_tcc, (long)f_unl, (long)f_fgu);
        // The daemon auth-gates RegisterContext/DebugUnlock on the CALLER's
        // ucred authinfo bit 30 → 0x80553908 for a plain caller. The rpc calls
        // run in SceShellUI's context, so lend THAT process full caps + the
        // ShellCore authid for the duration, then restore at the end.
        static const uint8_t caps_all[16] = {
            0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
            0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff
        };
        // SceShellCore's own authinfo attrs — has the bit-30 debug authority.
        // Lend SceShellUI the same attrs (not just caps/authid) so the daemon's
        // authinfo check sees the privileged bit.
        static const uint8_t attrs_shellcore[32] = {
            0x00,0x00,0x00,0x80,0x00,0x40,0x00,0x40,0x00,0x00,0x00,0x00,
            0x00,0x00,0x00,0x80,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,
            0x00,0x40,0xff,0xff,0x00,0x00,0x00,0xf0
        };
        uint64_t old_sh_authid = 0;
        uint8_t old_sh_caps[16], old_sh_attrs[32];
        int sh_cred_saved = 0;
        if (pid > 0) {
            old_sh_authid = kernel_get_ucred_authid(pid);
            if (kernel_get_ucred_caps(pid, old_sh_caps) == 0 &&
                kernel_get_ucred_attrs(pid, old_sh_attrs) == 0) {
                kernel_set_ucred_caps(pid, caps_all);
                kernel_set_ucred_attrs(pid, attrs_shellcore);
                kernel_set_ucred_authid(pid, 0x4800000000010003ULL);
                sh_cred_saved = 1;
            }
        }
        rpc_sess_t s;
        memset(&s, 0, sizeof(s));
        if (f_tcc > 0 && f_unl > 0 && rpc_attach(&s, pid, f_tcc) == 0) {
            int32_t tctx = -1, thnd = -1;
            intptr_t tbl = 0;
            rpc_read(pid, (f_tcc - 0x150) + 0x18080, &tbl, 8);
            for (intptr_t off = 0x158; tbl && off <= 0x250; off += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + off, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { tctx = cid; break; }
            }
            for (intptr_t off = 0x38; tbl && off <= 0x130; off += 8) {
                intptr_t node = 0;
                rpc_read(pid, tbl + off, &node, 8);
                if (!node) continue;
                uint8_t active = 0; int32_t cid = 0;
                rpc_read(pid, node + 0x14, &active, 1);
                rpc_read(pid, node + 0x08, &cid, 4);
                if (active && cid > 0) { thnd = cid; break; }
            }
            int minted = 0;
            int32_t fuid = 0;
            if (tctx <= 0 && f_fgu > 0 && !s.dead) {
                rpc_call(&s, f_fgu, s.scratch + 0x30, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x30, &fuid, 4);
            }
            long rreg = -999, rcc = -999;
            if (tctx <= 0 && fuid != 0 && !s.dead) {
                // SystemCreateContext(out, uid, params*, 0) — disasm shows
                // a3 must be non-NULL and a4 must be zero. params carries the
                // title binding — try the NpTitleId string first.
                char tp[64];
                memset(tp, 0, sizeof(tp));
                memcpy(tp, "PPSA01325_00", 12);
                rpc_write(pid, s.scratch + 0x100, tp, sizeof(tp));
                rcc = rpc_call(&s, f_tcc, s.scratch + 0x20, fuid,
                               s.scratch + 0x100, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x20, &tctx, 4);
                minted = 2;
            }
            if (tctx > 0 && thnd <= 0 && f_tch > 0 && !s.dead) {
                rpc_call(&s, f_tch, s.scratch + 0x28, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x28, &thnd, 4);
                if (minted == 0) minted = thnd > 0;
            }
            if (minted == 2 && tctx > 0 && thnd > 0 && f_reg > 0 && !s.dead)
                rreg = rpc_call(&s, f_reg, tctx, thnd, 0, 0, 0, 0);
            o += snprintf(rr + o, sizeof(rr) - o,
                          " tbl=%lx fuid=%x cc=%lx ctx=%d hnd=%d reg=%lx",
                          (long)tbl, fuid, rcc, tctx, thnd, rreg);
            intptr_t f_nst2 = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemNetSyncTitles") : 0;
            intptr_t f_cns2 = t2h ? krpc_resolve_by_name(pid, t2h, "sceNpTrophy2SystemCheckNetSyncTitles") : 0;
            if (tctx > 0 && thnd > 0 && !s.dead) {
                int32_t prm[16];
                memset(prm, 0, sizeof(prm));
                prm[0] = 2;
                prm[1] = tid;
                rpc_write(pid, s.scratch + 0x80, prm, sizeof(prm));
                long ru = rpc_call(&s, f_op, tctx, thnd,
                                   s.scratch + 0x80, 0, 0, 0);
                o += snprintf(rr + o, sizeof(rr) - o, " %s=%lx",
                              want_lock ? "lock" : "unlock", ru);
                if (f_cns2 > 0 && !s.dead) {
                    long rc2 = rpc_call(&s, f_cns2, tctx, thnd,
                                        s.scratch + 0x100, s.scratch + 0x140,
                                        0, 0);
                    uint32_t ov[4] = {0};
                    rpc_read(pid, s.scratch + 0x140, ov, 16);
                    o += snprintf(rr + o, sizeof(rr) - o,
                                  " cns=%lx[%x,%x]", rc2, ov[0], ov[1]);
                }
                if (f_nst2 > 0 && !s.dead) {
                    long rc3 = rpc_call(&s, f_nst2, tctx, thnd,
                                        s.scratch + 0x180, s.scratch + 0x1c0,
                                        0, 0);
                    uint32_t ov[4] = {0};
                    rpc_read(pid, s.scratch + 0x1c0, ov, 16);
                    o += snprintf(rr + o, sizeof(rr) - o,
                                  " nst=%lx[%x,%x]", rc3, ov[0], ov[1]);
                }
            }
            if (minted && f_tdh > 0 && thnd > 0 && !s.dead)
                rpc_call(&s, f_tdh, thnd, 0, 0, 0, 0, 0);
            (void)f_tdc;
            o += snprintf(rr + o, sizeof(rr) - o, " dead=%d", s.dead);
            rpc_detach(&s);
        } else {
            o += snprintf(rr + o, sizeof(rr) - o, " attach-fail");
        }
        if (sh_cred_saved) {
            kernel_set_ucred_caps(pid, old_sh_caps);
            kernel_set_ucred_attrs(pid, old_sh_attrs);
            kernel_set_ucred_authid(pid, old_sh_authid);
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "usync:<tid>" — drive the UDS internal net-sync path in SceShellUI:
    // IntCreateContext(out, uid, "<TID>_00", 0) → IntCreateHandle →
    // IntCheckNetSyncTitles / IntNetSyncTitles — the daemon-side pipeline
    // that drains the events journal and evaluates trophy stats.
    if (!strncmp(p, "usync:", 6)) {
        const char *tid = p + 6;
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        pid_t pid = proc_find_name("SceShellUI");
        char rr[1024];
        int o = snprintf(rr, sizeof(rr), "pid=%d", (int)pid);
        uint32_t uh = 0;
        if (pid > 0)
            krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        intptr_t f_icc = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemIntCreateContext") : 0;
        intptr_t f_ich = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemIntCreateHandle") : 0;
        intptr_t f_cns = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemIntCheckNetSyncTitles") : 0;
        intptr_t f_nst = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemIntNetSyncTitles") : 0;
        intptr_t f_fgu = 0;
        {
            uint32_t ush = 0;
            krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush);
            if (ush) f_fgu = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        }
        o += snprintf(rr + o, sizeof(rr) - o, " uh=%x icc=%lx nst=%lx fgu=%lx",
                      uh, (long)f_icc, (long)f_nst, (long)f_fgu);
        rpc_sess_t s;
        memset(&s, 0, sizeof(s));
        if (f_icc > 0 && rpc_attach(&s, pid, f_icc) == 0) {
            int32_t fuid = 0;
            if (f_fgu > 0) {
                rpc_call(&s, f_fgu, s.scratch + 0x30, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x30, &fuid, 4);
            }
            char tp[32]; memset(tp, 0, sizeof(tp));
            snprintf(tp, sizeof(tp), "%.9s_00", tid);
            rpc_write(pid, s.scratch + 0x100, tp, sizeof(tp));
            int32_t uctx = -1, uhnd = -1;
            long rcc = rpc_call(&s, f_icc, s.scratch + 0x20, fuid,
                                s.scratch + 0x100, 0, 0, 0);
            rpc_read(pid, s.scratch + 0x20, &uctx, 4);
            long rch = -999;
            if (uctx > 0 && f_ich > 0 && !s.dead) {
                rch = rpc_call(&s, f_ich, s.scratch + 0x28, uctx, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 0x28, &uhnd, 4);
            }
            o += snprintf(rr + o, sizeof(rr) - o,
                          " fuid=%x tp='%s' cc=%lx ctx=%d ch=%lx hnd=%d",
                          fuid, tp, rcc, uctx, rch, uhnd);
            if (uctx > 0 && f_cns > 0 && !s.dead) {
                long rc1 = rpc_call(&s, f_cns, uctx, uhnd > 0 ? uhnd : 0,
                                    0, s.scratch + 0x600, 0, 0);
                uint32_t outv[4] = {0};
                rpc_read(pid, s.scratch + 0x600, outv, 16);
                o += snprintf(rr + o, sizeof(rr) - o,
                              " cns=%lx out=%x,%x", rc1, outv[0], outv[1]);
            }
            if (uctx > 0 && f_nst > 0 && !s.dead) {
                long rc2 = rpc_call(&s, f_nst, uctx, uhnd > 0 ? uhnd : 0,
                                    0, s.scratch + 0x640, 0, 0);
                uint32_t outv[4] = {0};
                rpc_read(pid, s.scratch + 0x640, outv, 16);
                o += snprintf(rr + o, sizeof(rr) - o,
                              " nst=%lx out=%x,%x", rc2, outv[0], outv[1]);
            }
            o += snprintf(rr + o, sizeof(rr) - o, " dead=%d", s.dead);
            rpc_detach(&s);
        } else {
            o += snprintf(rr + o, sizeof(rr) - o, " attach-fail");
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "npdat" — inspect the game's NpAsmClient cache (B2 diagnostic):
    // call sceNpAsmClientGetNpTitleId(titleId, secret) directly; then locate
    // the singleton through the function's [rip+X] global load and dump the
    // cache flags (+0xa4/+0xa5/+0xa6) and subsystem_state (+0xbc).
    if (!strncmp(p, "npdat", 5)) {
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t nmh = 0;
        krpc_dynlib_handle(pid, "libSceNpManager.sprx", &nmh);
        intptr_t f_get = nmh ? (intptr_t)krpc_dlsym_checked(pid, nmh, "sceNpAsmClientGetNpTitleId") : 0;
        char rr[2048];
        int o = snprintf(rr, sizeof(rr), "pid=%d nmh=%x get=%lx",
                         (int)pid, nmh, (long)f_get);
        rpc_sess_t s;
        memset(&s, 0, sizeof(s));
        if (f_get > 0 && rpc_attach(&s, pid, f_get) == 0) {
            long rc = rpc_call(&s, f_get, s.scratch + 0x400, s.scratch + 0x500, 0, 0, 0, 0);
            char tid16[17]; memset(tid16, 0, sizeof(tid16));
            rpc_read(pid, s.scratch + 0x400, tid16, 16);
            uint8_t sec4[4] = {0};
            rpc_read(pid, s.scratch + 0x500, sec4, 4);
            o += snprintf(rr + o, sizeof(rr) - o,
                          " call=%lx title='%s' sec4=%02x%02x%02x%02x",
                          rc, tid16, sec4[0], sec4[1], sec4[2], sec4[3]);
            // find singleton: scan function prologue for mov reg,[rip+disp]
            uint8_t code[0x400];
            memset(code, 0, sizeof(code));
            rpc_read(pid, f_get, code, sizeof(code));
            intptr_t single_ptr_addr = 0;
            for (int i = 0; i < 0x3f0; i++) {
                if (code[i] == 0x48 && (code[i+1] & 0xc7) == 0x05 &&
                    (code[i+1] == 0x05 || code[i+1] == 0x0d ||
                     code[i+1] == 0x15 || code[i+1] == 0x1d ||
                     code[i+1] == 0x25 || code[i+1] == 0x2d ||
                     code[i+1] == 0x35 || code[i+1] == 0x3d)) {
                    int32_t disp = *(int32_t *)(code + i + 3);
                    intptr_t cand_addr = f_get + i + 7 + disp;
                    intptr_t val = 0;
                    rpc_read(pid, cand_addr, &val, 8);
                    if (val > 0x10000) { single_ptr_addr = cand_addr;
                        o += snprintf(rr + o, sizeof(rr) - o,
                                      " glob[%lx]=%lx", (long)cand_addr, (long)val);
                        break; }
                }
            }
            if (single_ptr_addr) {
                intptr_t st = 0;
                rpc_read(pid, single_ptr_addr, &st, 8);
                if (st) {
                    uint8_t fl[8]; uint32_t bc = 0;
                    rpc_read(pid, st + 0xa4, fl, 4);
                    rpc_read(pid, st + 0xbc, &bc, 4);
                    char t2[17]; memset(t2, 0, sizeof(t2));
                    rpc_read(pid, st + 0x14, t2, 16);
                    o += snprintf(rr + o, sizeof(rr) - o,
                                  " st=%lx a4=%u a5=%u a6=%u bc=%x title2='%s'",
                                  (long)st, fl[0], fl[1], fl[2], bc, t2);
                }
            }
            o += snprintf(rr + o, sizeof(rr) - o, " dead=%d", s.dead);
            rpc_detach(&s);
        } else {
            o += snprintf(rr + o, sizeof(rr) - o, " attach-fail");
        }
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "udsb:<id>" — borrow the GAME's own registered UDS ctx/hnd pair from the
    // libSceNpUniversalDataSystem singleton tables (ctx array at singleton+0x20
    // slots 1..40 → +0x28..+0x160; hnd array at +0x180 → +0x188..+0x2c0;
    // node+0x08=id, +0x14=active) and post _UnlockTrophy through it. Events
    // posted under the game's own session may reach the extraction pass that
    // runs on the game's real activity (checkpoint saves).
    if (!strncmp(p, "udsb:", 5)) {
        int tid = atoi(p + 5);
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t uh = 0;
        krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        intptr_t f_cev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateEvent") : 0;
        intptr_t f_si3  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt32") : 0;
        intptr_t f_post = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemPostEvent") : 0;
        intptr_t f_dev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyEvent") : 0;
        intptr_t f_chnd = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateHandle") : 0;
        intptr_t f_reg  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemRegisterContext") : 0;
        intptr_t f_chk = 0;
        {
            const char *npmods[] = { "libSceNpManager.sprx", "libSceNpUtility.sprx",
                                     "libSceNp.sprx", NULL };
            for (int i = 0; npmods[i] && !f_chk; i++) {
                uint32_t nh = 0;
                if (krpc_dynlib_handle(pid, npmods[i], &nh) == 0 && nh)
                    f_chk = (intptr_t)krpc_dlsym_checked(pid, nh, "sceNpCheckCallback");
            }
        }
        // PostEvent resolved = uds_base + 0x9c90; singleton ptr at base+0x24088
        intptr_t ubase = f_post ? (f_post - 0x9c90) : 0;
        char rr[3000]; int o = snprintf(rr, sizeof(rr), "pid=%d uh=%x ubase=%lx", (int)pid, uh, (long)ubase);
        if (!uh || !f_cev || !f_si3 || !f_post || !ubase) {
            kernel_set_ucred_authid(me, oa); send_error(session->sock, rr); return;
        }
        intptr_t singleton = 0;
        rpc_read(pid, ubase + 0x24088, &singleton, 8);
        o += snprintf(rr + o, sizeof(rr) - o, " single=%lx", (long)singleton);
        rpc_sess_t s;
        if (rpc_attach(&s, pid, f_cev) != 0 || s.dead) {
            kernel_set_ucred_authid(me, oa);
            o += snprintf(rr + o, sizeof(rr) - o, " attachfail %s", g_scp_dbg);
            send_error(session->sock, rr); return;
        }
        // scan ctx slots singleton+0x28..+0x160, hnd slots singleton+0x188..+0x2c0
        int32_t ctxs[40], hnds[40]; int nc = 0, nh = 0;
        char rr2[1200]; int o2 = 0;
        for (intptr_t sl = singleton + 0x28; sl <= singleton + 0x160 && nc < 40; sl += 8) {
            intptr_t node = 0; rpc_read(pid, sl, &node, 8);
            if (!node) continue;
            int32_t cid = 0; uint8_t act = 0;
            rpc_read(pid, node + 8, &cid, 4); rpc_read(pid, node + 0x14, &act, 1);
            if (cid > 0 && act) {
                ctxs[nc++] = cid;
                // dump the whole ctx node — the bound handle id (0x2xxxx range)
                // should live inside the node or an adjacent registration rec
                if (o2 < (int)sizeof(rr2) - 80) {
                    uint8_t nd[80];
                    for (int k = 0; k < 80; k += 8)
                        rpc_read(pid, node + k, nd + k, 8);
                    o2 += snprintf(rr2 + o2, sizeof(rr2) - o2, " n@%lx:", (long)node);
                    for (int k = 0; k < 80; k++)
                        o2 += snprintf(rr2 + o2, sizeof(rr2) - o2, "%02x", nd[k]);
                }
            }
        }
        // widened hnd scan: sweep the whole first 0x800 of the singleton for
        // nodes whose id sits in the handle range (0x20000..0x3ffff)
        for (intptr_t sl = singleton + 0x8; sl <= singleton + 0x800 && nh < 40; sl += 8) {
            intptr_t node = 0; rpc_read(pid, sl, &node, 8);
            if (!node || (node & 0xf) != 0 || node < 0x100000 || node > 0x800000000000) continue;
            int32_t cid = 0; uint8_t act = 0;
            rpc_read(pid, node + 8, &cid, 4); rpc_read(pid, node + 0x14, &act, 1);
            if (cid >= 0x20000 && cid < 0x40000 && act) {
                int dup = 0;
                for (int i = 0; i < nh; i++) if (hnds[i] == cid) dup = 1;
                if (!dup) {
                    hnds[nh++] = cid;
                    if (o2 < (int)sizeof(rr2) - 90) {
                        o2 += snprintf(rr2 + o2, sizeof(rr2) - o2, " h@%lx(sl+%lx)", (long)node, (long)(sl - singleton));
                    }
                }
            }
        }
        o += snprintf(rr + o, sizeof(rr) - o, " nctx=%d[", nc);
        for (int i = 0; i < nc && o < 2700; i++) o += snprintf(rr + o, sizeof(rr) - o, "%d,", ctxs[i]);
        o += snprintf(rr + o, sizeof(rr) - o, "]%s nhnd=%d[", rr2, nh);
        for (int i = 0; i < nh && o < 2750; i++) o += snprintf(rr + o, sizeof(rr) - o, "%d,", hnds[i]);
        o += snprintf(rr + o, sizeof(rr) - o, "]");
        if (nc <= 0) {
            rpc_detach(&s); kernel_set_ucred_authid(me, oa);
            send_response(session->sock, RESP_DATA, rr, (uint32_t)o); return;
        }
        // No live game handle in the table — mint a fresh handle and BIND it
        // to the game's ctx via RegisterContext: the daemon only extracts
        // posts that arrive on the ctx's registered handle.
        if (nh <= 0 && f_chnd > 0) {
            int32_t fh = 0;
            rpc_call(&s, f_chnd, s.scratch + 0x8, 0, 0, 0, 0, 0);
            rpc_read(pid, s.scratch + 0x8, &fh, 4);
            if (fh > 0) {
                long rb = f_reg > 0
                    ? rpc_call(&s, f_reg, ctxs[0], fh, 0, 0, 0, 0) : -1;
                hnds[nh++] = fh;
                o += snprintf(rr + o, sizeof(rr) - o,
                              " fresh-hnd=%d,bind=%lx", fh, rb);
            }
        }
        if (nh <= 0) {
            rpc_detach(&s); kernel_set_ucred_authid(me, oa);
            send_response(session->sock, RESP_DATA, rr, (uint32_t)o); return;
        }
        intptr_t sn = s.scratch + 0x100, st = s.scratch + 0x120;
        rpc_write(pid, sn, "_UnlockTrophy", 14);
        rpc_write(pid, st, "_trophy_id", 11);
        uint64_t ev = 0;
        rpc_call(&s, f_cev, sn, 0, s.scratch + 0x10, s.scratch + 0x60, 0, 0);
        rpc_read(pid, s.scratch + 0x10, &ev, 8);
        uint64_t pobj = 0;
        rpc_read(pid, s.scratch + 0x60, &pobj, 8);
        if (!pobj) pobj = ev;
        long r_s = ev ? rpc_call(&s, f_si3, (long)pobj, st, tid, 0, 0, 0) : -1;
        // post under EVERY active ctx/hnd pair — the game's registered pair is
        // in there; one of them is bound to NPWR33521_00 daemon-side
        o += snprintf(rr + o, sizeof(rr) - o, " ev=%lx s=%lx", (long)ev, r_s);
        for (int i = 0; i < nc && !s.dead; i++) {
            for (int j = 0; j < nh && !s.dead; j++) {
                long rp = rpc_call(&s, f_post, ctxs[i], hnds[j], (long)ev, 1, 0, 0);
                o += snprintf(rr + o, sizeof(rr) - o, " p[%d,%d]=%lx", ctxs[i], hnds[j], rp);
            }
        }
        if (f_chk > 0)
            for (int i = 0; i < 8 && !s.dead; i++) {
                long rc8 = rpc_call(&s, f_chk, 0,0,0,0,0,0);
                if (i == 0 || i == 7)
                    o += snprintf(rr + o, sizeof(rr) - o, " chk%d=%lx", i, rc8);
                if (rc8 < 0) break;
                usleep(50000);
            }
        if (ev && f_dev && !s.dead) rpc_call(&s, f_dev, (long)ev, 0,0,0,0,0);
        // "udsb:<id>:a" — also post a synthetic activityEnd through the game ctx
        // to mimic the checkpoint-time event batch that kicks extraction.
        if (strstr(p, ":a") && !s.dead) {
            intptr_t f_ss = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetString") : 0;
            intptr_t s_ev   = s.scratch + 0x140;  // "activityEnd"
            intptr_t s_zone = s.scratch + 0x160;  // "zoneId"
            intptr_t s_act  = s.scratch + 0x180;  // "activityId"
            intptr_t s_out  = s.scratch + 0x1a0;  // "outcome"
            intptr_t s_scr  = s.scratch + 0x1c0;  // "score"
            intptr_t s_dif  = s.scratch + 0x1e0;  // "difficultySetting"
            intptr_t v_zone = s.scratch + 0x200;  // "ThePrison"
            intptr_t v_act  = s.scratch + 0x220;  // "ThePrison"
            intptr_t v_out  = s.scratch + 0x240;  // "completed"
            rpc_write(pid, s_ev,   "activityEnd", 12);
            rpc_write(pid, s_zone, "zoneId", 7);
            rpc_write(pid, s_act,  "activityId", 11);
            rpc_write(pid, s_out,  "outcome", 8);
            rpc_write(pid, s_scr,  "score", 6);
            rpc_write(pid, s_dif,  "difficultySetting", 18);
            rpc_write(pid, v_zone, "ThePrison", 10);
            rpc_write(pid, v_act,  "ThePrison", 10);
            rpc_write(pid, v_out,  "completed", 10);
            uint64_t aev = 0;
            long r_ce = rpc_call(&s, f_cev, s_ev, 0, s.scratch + 0x18, s.scratch + 0x60, 0, 0);
            rpc_read(pid, s.scratch + 0x18, &aev, 8);
            uint64_t apobj = 0;
            rpc_read(pid, s.scratch + 0x60, &apobj, 8);
            if (!apobj) apobj = aev;
            o += snprintf(rr + o, sizeof(rr) - o, " aev_ce=%lx aev=%lx", r_ce, (long)aev);
            if (aev && f_ss > 0) {
                o += snprintf(rr + o, sizeof(rr) - o, " ssz=%lx ssa=%lx sso=%lx",
                    rpc_call(&s, f_ss, (long)apobj, s_zone, v_zone, 0, 0, 0),
                    rpc_call(&s, f_ss, (long)apobj, s_act,  v_act,  0, 0, 0),
                    rpc_call(&s, f_ss, (long)apobj, s_out,  v_out,  0, 0, 0));
                o += snprintf(rr + o, sizeof(rr) - o, " sisc=%lx sidif=%lx",
                    rpc_call(&s, f_si3, (long)apobj, s_scr, 0, 0, 0, 0),
                    rpc_call(&s, f_si3, (long)apobj, s_dif, 0, 0, 0, 0));
            }
            if (aev)
                o += snprintf(rr + o, sizeof(rr) - o, " apost=%lx",
                    rpc_call(&s, f_post, ctxs[0], hnds[0], (long)aev, 0, 0, 0));
            if (aev && f_dev) rpc_call(&s, f_dev, (long)aev, 0,0,0,0,0);
        }
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "udst:<id>[:g][:s]" — post the trophy's REAL extraction event (resolved
    // from the game's stats_extraction.json — e.g. Onimusha's custom
    // "UnlockTrophy" with $.trophyId == "<n>") WITHOUT the file fallback, so
    // we can tell whether daemon-side extraction actually awards the trophy.
    //   :g — borrow the game's own registered ctx from the UDS singleton and
    //        bind a fresh handle to it (posts under the game's session)
    //   :s — set the property as STRING instead of int32 (type-mismatch test)
    if (!strncmp(p, "udst:", 5)) {
        int want_id = atoi(p + 5);
        int borrow = strstr(p, ":g") != NULL;
        int as_str = strstr(p, ":s") != NULL;
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        char cand[256]; uint32_t th = 0;
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t uh = 0;
        krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        intptr_t f_cev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateEvent") : 0;
        intptr_t f_si3  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt32") : 0;
        intptr_t f_si64 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt64") : 0;
        intptr_t f_su64 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetUInt64") : 0;
        intptr_t f_su32 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetUInt32") : 0;
        intptr_t f_ss   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetString") : 0;
        intptr_t f_post = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemPostEvent") : 0;
        intptr_t f_dev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyEvent") : 0;
        intptr_t f_chnd = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateHandle") : 0;
        intptr_t f_cctx = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateContext") : 0;
        intptr_t f_reg  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemRegisterContext") : 0;
        intptr_t f_dh   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyHandle") : 0;
        intptr_t f_dc   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyContext") : 0;
        char rr[3000];
        int o = snprintf(rr, sizeof(rr), "pid=%d uh=%x cctx=%lx chnd=%lx reg=%lx cev=%lx si3=%lx si64=%lx su64=%lx ss=%lx post=%lx",
                         (int)pid, uh, (long)f_cctx, (long)f_chnd, (long)f_reg,
                         (long)f_cev, (long)f_si3, (long)f_si64,
                         (long)f_su64, (long)f_ss, (long)f_post);
        if (!uh || !f_cev || !f_post || !f_chnd) {
            kernel_set_ucred_authid(me, oa); send_error(session->sock, rr); return;
        }
        // resolve the plan entry for want_id (statid → event/prop/cond value)
        trop_ent_t ent; memset(&ent, 0, sizeof(ent));
        ent.id = want_id; ent.prog = -1; ent.target = 1; ent.statid = -1;
        ent.gid = 0; ent.evkind = -1; ent.evwide = 0; ent.evval = -1;
        ent.evbase = 0; ent.evsval[0] = 0;
        trop_ent_t *plan = (trop_ent_t *)malloc(TROPHY_SET_MAX * sizeof(trop_ent_t));
        if (plan) {
            uint8_t *cf = NULL; size_t cfs = 0; char cd[128] = "";
            if (running_game_tropconf(pid, &cf, &cfs, cd, sizeof(cd)) == 0) {
                int np = tropconf_parse(cf, cfs, plan, TROPHY_SET_MAX);
                for (int i = 0; i < np; i++)
                    if (plan[i].id == want_id) { ent = plan[i]; break; }
            }
            if (cf) free(cf);
            free(plan);
        }
        uint8_t *xj = NULL, *ej = NULL; size_t xn = 0, ejn = 0;
        running_game_uds_member(pid, "stats_extraction.json", &xj, &xn);
        running_game_uds_member(pid, "events_definition.json", &ej, &ejn);
        if (ent.statid >= 0 && xj) {
            char ev[64] = "", pr[64] = "";
            if (udsrule_for_stat(xj, xn, ent.statid, ev, sizeof(ev),
                                 pr, sizeof(pr), &ent.evval,
                                 ent.evcprop, sizeof(ent.evcprop),
                                 ent.evsval, sizeof(ent.evsval))) {
                snprintf(ent.evname, sizeof(ent.evname), "%s", ev);
                snprintf(ent.evprop, sizeof(ent.evprop), "%s", pr);
                ent.evkind = !strcmp(ev, "_UnlockTrophy") ? 0
                           : !strcmp(ev, "_UpdateTrophyProgress") ? 1 : 2;
                ent.evwide = (ej && ent.evprop[0])
                    ? udsprop_dtype(ej, ejn, ev, pr) : 0;
                ent.evcwide = (ej && ent.evcprop[0])
                    ? udsprop_dtype(ej, ejn, ev, ent.evcprop) : 0;
                ent.evcval = ent.evcprop[0] ? ent.evval : -1;
                ent.evbase = ej
                    ? udsev_has_prop(ej, ejn, ev, "counterBase") : 0;
            }
        }
        if (xj) free(xj); if (ej) free(ej);
        o += snprintf(rr + o, sizeof(rr) - o,
                      " ent{id=%d statid=%d ev='%s' prop='%s' val=%ld wide=%d}",
                      ent.id, ent.statid, ent.evname, ent.evprop,
                      ent.evval, ent.evwide);
        rpc_sess_t s;
        if (rpc_attach(&s, pid, f_cev) != 0 || s.dead) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "attach fail"); return;
        }
        int32_t ctx = 0, hnd = 0;
        if (borrow) {
            intptr_t ubase = f_post - 0x9c90;   // same derivation as udsb
            intptr_t singleton = 0;
            rpc_read(pid, ubase + 0x24088, &singleton, 8);
            o += snprintf(rr + o, sizeof(rr) - o, " single=%lx", (long)singleton);
            for (intptr_t sl = singleton + 0x28;
                 sl <= singleton + 0x160; sl += 8) {
                intptr_t node = 0;
                rpc_read(pid, sl, &node, 8);
                if (!node) continue;
                int32_t cid = 0; uint8_t act = 0;
                rpc_read(pid, node + 8, &cid, 4);
                rpc_read(pid, node + 0x14, &act, 1);
                if (cid > 0 && act) { ctx = cid; break; }
            }
            if (ctx > 0 && !s.dead) {
                rpc_call(&s, f_chnd, s.scratch + 8, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 8, &hnd, 4);
                if (hnd > 0 && f_reg > 0 && !s.dead)
                    rpc_call(&s, f_reg, ctx, hnd, 0, 0, 0, 0);
            }
        } else {
            uint32_t uid = 0, ush = 0;
            if (krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush) == 0 && ush) {
                intptr_t f_fg = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
                if (f_fg && !s.dead) {
                    rpc_call(&s, f_fg, s.scratch + 0x40, 0, 0, 0, 0, 0);
                    rpc_read(pid, s.scratch + 0x40, &uid, 4);
                }
            }
            if (!uid) {
                DIR *home = opendir("/user/home");
                if (home) {
                    struct dirent *he;
                    while ((he = readdir(home))) {
                        if (he->d_name[0] == '.') continue;
                        uid = (uint32_t)strtoul(he->d_name, NULL, 16);
                        if (uid) break;
                    }
                    closedir(home);
                }
            }
            intptr_t f_ini = uh ? (intptr_t)krpc_dlsym_checked(
                pid, uh, "sceNpUniversalDataSystemInitialize") : 0;
            if (f_ini && !s.dead) {
                uint64_t ip[2] = { 16, 128u * 1024 };
                rpc_write(pid, s.scratch + 0x40, ip, sizeof(ip));
                rpc_call(&s, f_ini, s.scratch + 0x40, 0, 0, 0, 0, 0);
            }
            if (f_cctx && !s.dead) {
                rpc_call(&s, f_cctx, s.scratch, uid, 0, 0, 0, 0);
                rpc_read(pid, s.scratch, &ctx, 4);
            }
            if (!s.dead) {
                rpc_call(&s, f_chnd, s.scratch + 8, 0, 0, 0, 0, 0);
                rpc_read(pid, s.scratch + 8, &hnd, 4);
            }
            if (ctx > 0 && hnd > 0 && f_reg && !s.dead)
                rpc_call(&s, f_reg, ctx, hnd, 0, 0, 0, 0);
        }
        o += snprintf(rr + o, sizeof(rr) - o, " ctx=%d hnd=%d", ctx, hnd);
        if (ctx <= 0 || hnd <= 0 || s.dead) {
            rpc_detach(&s); kernel_set_ucred_authid(me, oa);
            send_error(session->sock, rr); return;
        }
        intptr_t s_ev = s.scratch + 0x100;
        intptr_t s_pp = s.scratch + 0x180;
        intptr_t s_vv = s.scratch + 0x1c0;
        const char *evn = ent.evname[0] ? ent.evname : "_UnlockTrophy";
        const char *evp = ent.evprop[0] ? ent.evprop : "_trophy_id";
        rpc_write(pid, s_ev, evn, strlen(evn) + 1);
        rpc_write(pid, s_pp, evp, strlen(evp) + 1);
        uint64_t ev = 0, pobj = 0;
        rpc_call(&s, f_cev, s_ev, 0, s.scratch + 0x10, s.scratch + 0x60, 0, 0);
        rpc_read(pid, s.scratch + 0x10, &ev, 8);
        rpc_read(pid, s.scratch + 0x60, &pobj, 8);
        if (!pobj) pobj = ev;
        o += snprintf(rr + o, sizeof(rr) - o, " ev=%lx pobj=%lx",
                      (long)ev, (long)pobj);
        long r_set = -1;
        if (ev && !s.dead) {
            long pv = ent.evcprop[0]
                      ? (ent.target > 100 ? ent.target : 100)
                      : (ent.evval >= 0 ? ent.evval
                         : (ent.target > 0 ? ent.target : want_id));
            if (as_str && f_ss > 0) {
                char vs[16];
                snprintf(vs, sizeof(vs), "%03d", (int)pv);
                rpc_write(pid, s_vv, vs, strlen(vs) + 1);
                r_set = rpc_call(&s, f_ss, (long)pobj, s_pp, s_vv, 0, 0, 0);
            } else {
                // Two-prop rules: set the condition selector prop first
                // (e.g. TrophyCodeNameHash=<hash>), then the value prop.
                if (ent.evcprop[0] && !s.dead) {
                    intptr_t fcs = f_si3;
                    if (ent.evcwide == 3 && f_su64 > 0) fcs = f_su64;
                    else if (ent.evcwide == 2 && f_su32 > 0) fcs = f_su32;
                    else if (ent.evcwide == 1 && f_si64 > 0) fcs = f_si64;
                    intptr_t kp = s.scratch + 0x2e0;
                    rpc_write(pid, kp, ent.evcprop, strlen(ent.evcprop) + 1);
                    rpc_call(&s, fcs, (long)pobj, kp,
                             ent.evcval >= 0 ? ent.evcval : 0, 0, 0, 0);
                }
                intptr_t fset = f_si3;
                if (ent.evwide == 3 && f_su64 > 0) fset = f_su64;
                else if (ent.evwide == 2 && f_su32 > 0) fset = f_su32;
                else if (ent.evwide == 1 && f_si64 > 0) fset = f_si64;
                r_set = rpc_call(&s, fset, (long)pobj, s_pp, pv, 0, 0, 0);
                if (ent.evbase && strcmp(evp, "counterBase") && !s.dead) {
                    intptr_t fb = f_su64 > 0 ? f_su64
                                : (f_si64 > 0 ? f_si64 : f_si3);
                    intptr_t kb = s.scratch + 0x260;
                    rpc_write(pid, kb, "counterBase", 12);
                    rpc_call(&s, fb, (long)pobj, kb, 0, 0, 0, 0);
                }
            }
        }
        long rp = (ev && !s.dead)
            ? rpc_call(&s, f_post, ctx, hnd, (long)ev, 1, 0, 0) : -1;
        if (!s.dead) usleep(50000);
        if (ev && f_dev > 0 && !s.dead)
            rpc_call(&s, f_dev, (long)ev, 0, 0, 0, 0, 0);
        if (hnd > 0 && f_dh > 0 && !s.dead)
            rpc_call(&s, f_dh, hnd, 0, 0, 0, 0, 0);
        // guard against a garbage ctx id (failed CreateContext leaves *out
        // untouched — DestroyContext on it kills the game thread)
        if (!borrow && ctx > 0 && ctx < 0x40000000 && f_dc > 0 && !s.dead)
            rpc_call(&s, f_dc, ctx, 0, 0, 0, 0, 0);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        o += snprintf(rr + o, sizeof(rr) - o,
                      " set=%lx post=%lx dead=%d", r_set, rp, s.dead);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // "uds:<id|all>[:gid]" — post a real _UnlockTrophy UDS event from inside
    // the game process (the path games use: libSceNpUniversalDataSystem
    // "evpost:<eventName>[:prop=val ...][:act=<activityId>]" — generic UDS
    // event poster on the game's borrowed ctx/hnd. Property types come from
    // the title's own events_definition.json (u64/u32/i64/i32/string), so
    // schema validation is satisfied the same way the game satisfies it.
    // act=<id> wraps the post in an activityStart/End bracket (the proven
    // extraction-commit path); without it the post is bare. Used to probe
    // daemon semantics (ResetAllCounters, real activity ids, _matchEnd).
    if (!strncmp(p, "evpost:", 7)) {
        char spec[512];
        snprintf(spec, sizeof(spec), "%s", p + 7);
        char *fields[16]; int nf = 0;
        for (char *tk = strtok(spec, ":"); tk && nf < 16; tk = strtok(NULL, ":"))
            fields[nf++] = tk;
        if (nf < 1) { send_error(session->sock, "usage: evpost:<ev>[:p=v][:act=id]"); return; }
        const char *evname = fields[0];
        const char *actid = "ps5suite"; int do_act = 1;
        char *props[16]; const char *vals[16]; int npr = 0;
        for (int i = 1; i < nf; i++) {
            if (!strncmp(fields[i], "act=", 4)) { actid = fields[i] + 4; do_act = 1; continue; }
            if (!strcmp(fields[i], "noact")) { do_act = 0; continue; }
            char *eq = strchr(fields[i], '=');
            if (!eq) continue;
            *eq = 0; props[npr] = fields[i]; vals[npr] = eq + 1; npr++;
        }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0; char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running"); return;
        }
        uint32_t uh = 0;
        krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        intptr_t f_cev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateEvent") : 0;
        intptr_t f_si3  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt32") : 0;
        intptr_t f_si64 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt64") : 0;
        intptr_t f_su64 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetUInt64") : 0;
        intptr_t f_su32 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetUInt32") : 0;
        intptr_t f_ss   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetString") : 0;
        intptr_t f_post = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemPostEvent") : 0;
        intptr_t f_dev  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyEvent") : 0;
        intptr_t f_chnd = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateHandle") : 0;
        intptr_t f_reg  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemRegisterContext") : 0;
        intptr_t f_chk = 0;
        {
            const char *npmods[] = { "libSceNpManager.sprx", "libSceNpUtility.sprx",
                                     "libSceNp.sprx", NULL };
            for (int i = 0; npmods[i] && !f_chk; i++) {
                uint32_t nh = 0;
                if (krpc_dynlib_handle(pid, npmods[i], &nh) == 0 && nh)
                    f_chk = (intptr_t)krpc_dlsym_checked(pid, nh, "sceNpCheckCallback");
            }
        }
        char rr[2500];
        int o = snprintf(rr, sizeof(rr), "pid=%d uh=%x cev=%lx su64=%lx post=%lx",
                         (int)pid, uh, (long)f_cev, (long)f_su64, (long)f_post);
        if (!uh || !f_cev || !f_post) {
            kernel_set_ucred_authid(me, oa); send_error(session->sock, rr); return;
        }
        // event schema (for dtype lookup)
        uint8_t *ej = NULL; size_t ejn = 0;
        running_game_uds_member(pid, "events_definition.json", &ej, &ejn);
        intptr_t ubase = f_post - 0x9c90;
        intptr_t singleton = 0;
        rpc_read(pid, ubase + 0x24088, &singleton, 8);
        rpc_sess_t s;
        if (rpc_attach(&s, pid, f_cev) != 0 || s.dead) {
            if (ej) free(ej);
            kernel_set_ucred_authid(me, oa); send_error(session->sock, "attach fail"); return;
        }
        int32_t gctx = 0, ghnd = 0;
        for (intptr_t sl = singleton + 0x28; sl <= singleton + 0x160 && !gctx; sl += 8) {
            intptr_t node = 0; rpc_read(pid, sl, &node, 8);
            if (!node) continue;
            int32_t cid = 0; uint8_t act = 0;
            rpc_read(pid, node + 8, &cid, 4); rpc_read(pid, node + 0x14, &act, 1);
            if (cid > 0 && act) gctx = cid;
        }
        if (gctx > 0 && !s.dead) {
            rpc_call(&s, f_chnd, s.scratch + 8, 0, 0, 0, 0, 0);
            rpc_read(pid, s.scratch + 8, &ghnd, 4);
            if (ghnd > 0 && f_reg > 0 && !s.dead)
                rpc_call(&s, f_reg, gctx, ghnd, 0, 0, 0, 0);
        }
        o += snprintf(rr + o, sizeof(rr) - o, " gctx=%d ghnd=%d", gctx, ghnd);
        if (gctx <= 0 || ghnd <= 0 || s.dead) {
            rpc_detach(&s); if (ej) free(ej);
            kernel_set_ucred_authid(me, oa); send_error(session->sock, rr); return;
        }
        intptr_t s_ev = s.scratch + 0x300, s_pp = s.scratch + 0x380,
                 s_vv = s.scratch + 0x3c0;
        rpc_write(pid, s_ev, evname, strlen(evname) + 1);
        // activityStart bracket (commits the enclosed posts at activityEnd)
        if (do_act && f_ss > 0 && !s.dead) {
            intptr_t sa = s.scratch + 0x400, sa2 = s.scratch + 0x430;
            rpc_write(pid, sa, "activityStart", 14);
            rpc_write(pid, sa2, "activityId", 11);
            uint64_t aev = 0, ap = 0;
            rpc_call(&s, f_cev, sa, 0, s.scratch + 0x10, s.scratch + 0x60, 0, 0);
            rpc_read(pid, s.scratch + 0x10, &aev, 8);
            rpc_read(pid, s.scratch + 0x60, &ap, 8);
            if (!ap) ap = aev;
            if (aev && !s.dead) {
                rpc_write(pid, s_vv, actid, strlen(actid) + 1);
                rpc_call(&s, f_ss, (long)ap, sa2, s_vv, 0, 0, 0);
                int ao = -1;
                uds_post_try(&s, f_post, gctx, ghnd, (long)aev, &ao);
                if (f_dev > 0) rpc_call(&s, f_dev, (long)aev, 0, 0, 0, 0, 0);
            }
        }
        uint64_t ev = 0, pobj = 0;
        rpc_call(&s, f_cev, s_ev, 0, s.scratch + 0x10, s.scratch + 0x60, 0, 0);
        rpc_read(pid, s.scratch + 0x10, &ev, 8);
        rpc_read(pid, s.scratch + 0x60, &pobj, 8);
        if (!pobj) pobj = ev;
        int setok = 0;
        if (ev && !s.dead) {
            for (int i = 0; i < npr && !s.dead; i++) {
                rpc_write(pid, s_pp, props[i], strlen(props[i]) + 1);
                int dt = ej ? udsprop_dtype(ej, ejn, evname, props[i]) : 0;
                char *endv = NULL;
                long long nv = strtoll(vals[i], &endv, 0);
                if (!endv || *endv || !vals[i][0]) {
                    // non-numeric → string property
                    if (f_ss > 0) {
                        rpc_write(pid, s_vv, vals[i], strlen(vals[i]) + 1);
                        rpc_call(&s, f_ss, (long)pobj, s_pp, s_vv, 0, 0, 0);
                        setok++;
                    }
                    continue;
                }
                intptr_t fs = f_si3;
                if (dt == 3 && f_su64 > 0) fs = f_su64;
                else if (dt == 2 && f_su32 > 0) fs = f_su32;
                else if (dt == 1 && f_si64 > 0) fs = f_si64;
                rpc_call(&s, fs, (long)pobj, s_pp, nv, 0, 0, 0);
                setok++;
            }
        }
        long rp = -1; int uopt = -1;
        if (ev && !s.dead) rp = uds_post_try(&s, f_post, gctx, ghnd, (long)ev, &uopt);
        if (f_chk > 0 && !s.dead) rpc_call(&s, f_chk, 0, 0, 0, 0, 0, 0);
        if (ev && f_dev > 0 && !s.dead) rpc_call(&s, f_dev, (long)ev, 0, 0, 0, 0, 0);
        // activityEnd with outcome=completed → extraction commit
        if (do_act && f_ss > 0 && !s.dead) {
            intptr_t sa = s.scratch + 0x400, sa2 = s.scratch + 0x430;
            rpc_write(pid, sa, "activityEnd", 12);
            uint64_t aev = 0, ap = 0;
            rpc_call(&s, f_cev, sa, 0, s.scratch + 0x10, s.scratch + 0x60, 0, 0);
            rpc_read(pid, s.scratch + 0x10, &aev, 8);
            rpc_read(pid, s.scratch + 0x60, &ap, 8);
            if (!ap) ap = aev;
            if (aev && !s.dead) {
                rpc_write(pid, s_vv, actid, strlen(actid) + 1);
                rpc_call(&s, f_ss, (long)ap, sa2, s_vv, 0, 0, 0);
                rpc_write(pid, s_pp, "outcome", 8);
                rpc_write(pid, s_vv, "completed", 10);
                rpc_call(&s, f_ss, (long)ap, s_pp, s_vv, 0, 0, 0);
                int ao = -1;
                uds_post_try(&s, f_post, gctx, ghnd, (long)aev, &ao);
                if (f_dev > 0) rpc_call(&s, f_dev, (long)aev, 0, 0, 0, 0, 0);
            }
        }
        rpc_detach(&s); if (ej) free(ej);
        kernel_set_ucred_authid(me, oa);
        o += snprintf(rr + o, sizeof(rr) - o, " ev=%lx set=%d post=%lx(o%d) dead=%d",
                      (long)ev, setok, rp, uopt, s.dead);
        send_response(session->sock, RESP_DATA, rr, (uint32_t)o);
        return;
    }

    // CreateContext/CreateHandle/RegisterContext → CreateEvent("_UnlockTrophy")
    // → EventPropertyObjectSetInt3(_trophy_id) → PostEvent). Same technique as
    // the trophy-unlocker-uds daemon but using our own rpc_call bridge.
    if (!strncmp(p, "uds:", 4)) {
        const char *a = p + 4;
        int id_first = 0, id_last = 0, gid = 0;
        if (!strncmp(a, "all", 3)) { id_last = 49; }
        else {
            id_first = id_last = atoi(a);
            const char *c = strchr(a, ':');
            if (c) gid = atoi(c + 1);
            if (id_first < 0 || id_first >= TROPHY_SET_MAX) {
                send_error(session->sock, "bad id"); return;
            }
        }
        pid_t me = getpid();
        uint64_t oa = kernel_get_ucred_authid(me);
        kernel_set_ucred_authid(me, 0x4800000000010003ULL);
        uint32_t th = 0;
        char cand[256];
        pid_t pid = trp_find_trophy_proc(&th, cand, sizeof(cand));
        if (pid <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, "no trophy game running");
            return;
        }
        uint32_t uh = 0;
        krpc_dynlib_handle(pid, "libSceNpUniversalDataSystem.sprx", &uh);
        intptr_t f_init  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemInitialize") : 0;
        intptr_t f_cctx  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateContext") : 0;
        intptr_t f_chnd  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateHandle") : 0;
        intptr_t f_reg   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemRegisterContext") : 0;
        intptr_t f_cev   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemCreateEvent") : 0;
        intptr_t f_seti3 = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt32") : 0;
        if (f_seti3 <= 0 && uh)
            f_seti3 = krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventPropertyObjectSetInt64");
        intptr_t f_post  = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemPostEvent") : 0;
        intptr_t f_dev   = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyEvent") : 0;
        intptr_t f_tostr = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemEventToString") : 0;
        intptr_t f_dh    = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyHandle") : 0;
        intptr_t f_dc    = uh ? krpc_resolve_by_name(pid, uh, "sceNpUniversalDataSystemDestroyContext") : 0;
        char r2[3000];
        int o2 = snprintf(r2, sizeof(r2), "pid=%d UH=%u init=%lx cctx=%lx ch=%lx reg=%lx cev=%lx set3=%lx post=%lx%s",
                          (int)pid, uh, (long)f_init, (long)f_cctx, (long)f_chnd,
                          (long)f_reg, (long)f_cev, (long)f_seti3, (long)f_post, cand);
        if (!uh || f_cctx <= 0 || f_chnd <= 0 || f_cev <= 0 || f_seti3 <= 0 || f_post <= 0) {
            kernel_set_ucred_authid(me, oa);
            send_error(session->sock, r2);
            return;
        }
        // foreground user inside the game
        intptr_t f_fg = 0;
        uint32_t ush = 0;
        if (krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush) == 0 && ush)
            f_fg = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        rpc_sess_t s;
        int arc = rpc_attach(&s, pid, f_cctx);
        if (arc != 0 || s.dead) {
            kernel_set_ucred_authid(me, oa);
            o2 += snprintf(r2 + o2, sizeof(r2) - o2, " attach=%d %s", arc, g_scp_dbg);
            send_error(session->sock, r2);
            return;
        }
        uint32_t uid = 0;
        if (f_fg && !s.dead) {
            rpc_call(&s, f_fg, s.scratch + 0x40, 0, 0, 0, 0, 0);
            rpc_read(pid, s.scratch + 0x40, &uid, 4);
        }
        if (!uid) {
            DIR *home = opendir("/user/home");
            if (home) {
                struct dirent *he;
                while ((he = readdir(home))) {
                    if (he->d_name[0] == '.') continue;
                    uid = (uint32_t)strtoul(he->d_name, NULL, 16);
                    if (uid) break;
                }
                closedir(home);
            }
        }
        // stage the event/property name strings in the remote scratch area
        int use_prog = 0, keep = 0, send_gid = 0, dump_ev = 0;
        long post_flags = 0;
        {
            if (strstr(a, ":p")) use_prog = 1;
            if (strstr(a, ":k")) keep = 1;
            if (strstr(a, ":t")) dump_ev = 1;
            const char *ff = strstr(a, ":f");
            if (ff && ff[2] >= '0' && ff[2] <= '9') post_flags = atol(ff + 2);
            const char *gc = strchr(a, ':');
            if (gc && gc[1] >= '0' && gc[1] <= '9')
                send_gid = 1;   // numeric :gid — send _trophy_group_id too
        }
        intptr_t str_unlock = s.scratch + 0x100;
        intptr_t str_tid    = s.scratch + 0x120;
        intptr_t str_gid    = s.scratch + 0x140;
        intptr_t str_prog   = s.scratch + 0x160;
        intptr_t str_tprog  = s.scratch + 0x180;
        rpc_write(pid, str_unlock, "_UnlockTrophy", 14);
        rpc_write(pid, str_tid, "_trophy_id", 11);
        rpc_write(pid, str_gid, "_trophy_group_id", 17);
        rpc_write(pid, str_prog, "_UpdateTrophyProgress", 22);
        rpc_write(pid, str_tprog, "_trophy_progress", 17);
        o2 += snprintf(r2 + o2, sizeof(r2) - o2, " uid=%08x", uid);

        int32_t ctx = 0, hnd = 0;
        long r_init = -999;
        if (f_init > 0 && !s.dead) {
            uint64_t ip[2] = { 16, 128u * 1024 };
            rpc_write(pid, s.scratch + 0x60, ip, sizeof(ip));
            r_init = rpc_call(&s, f_init, s.scratch + 0x60, 0, 0, 0, 0, 0);
        }
        long r_ctx = s.dead ? -1
            : rpc_call(&s, f_cctx, s.scratch, uid, 0, 0, 0, 0);
        if (!s.dead) rpc_read(pid, s.scratch, &ctx, 4);
        long r_h = s.dead ? -1
            : rpc_call(&s, f_chnd, s.scratch + 8, 0, 0, 0, 0, 0);
        if (!s.dead) rpc_read(pid, s.scratch + 8, &hnd, 4);
        long r_reg = (ctx > 0 && hnd > 0 && !s.dead)
            ? rpc_call(&s, f_reg, ctx, hnd, 0, 0, 0, 0) : -1;
        o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                       " init=%lx cctx=%lx(ctx=%d) ch=%lx(hnd=%d) reg=%lx",
                       r_init, r_ctx, ctx, r_h, hnd, r_reg);

        int ok = 0, fail = 0;
        if (ctx > 0 && hnd > 0 && !s.dead) {
            for (int id = id_first; id <= id_last; id++) {
                uint64_t ev = 0;
                long r_ev = rpc_call(&s, f_cev,
                                     use_prog ? str_prog : str_unlock, 0,
                                     s.scratch + 0x10, s.scratch + 0x60, 0, 0);
                rpc_read(pid, s.scratch + 0x10, &ev, 8);
                // CreateEvent arg4 = out-property-object — the event's
                // "properties" holder. SetInt32 must target THAT, not the
                // event, or the field lands at the messagepack root where the
                // extractor can't see it (it reads properties.$._trophy_id).
                uint64_t pobj = 0;
                rpc_read(pid, s.scratch + 0x60, &pobj, 8);
                if (!s.dead && !pobj) pobj = ev;
                if ((int32_t)r_ev < 0 || ev == 0 || s.dead) {
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                                   " [id%d cev=%lx ev=%lx]", id, r_ev, ev);
                    fail++; if (s.dead) break; else continue;
                }
                long r_s1 = rpc_call(&s, f_seti3, (long)pobj, str_tid, id, 0, 0, 0);
                // uds.ucp schema: _UnlockTrophy has ONLY $._trophy_id —
                // _trophy_group_id is not in the schema; sending it may trip
                // strict validation. _UpdateTrophyProgress takes
                // _trophy_id + _trophy_progress. Gid only if explicit.
                long r_s2 = 0;
                if (use_prog)
                    r_s2 = rpc_call(&s, f_seti3, (long)pobj, str_tprog, 100, 0, 0, 0);
                else if (send_gid)
                    r_s2 = rpc_call(&s, f_seti3, (long)pobj, str_gid, gid, 0, 0, 0);
                // :t — serialize the event before posting so we can verify the
                // wire format the daemon will see.
                if (dump_ev && f_tostr > 0 && !s.dead) {
                    long tr = rpc_call(&s, f_tostr, (long)ev, s.scratch + 0x240,
                                       0x200, s.scratch + 0x38, 0, 0);
                    char ej[320]; memset(ej, 0, sizeof(ej));
                    rpc_read(pid, s.scratch + 0x240, ej, sizeof(ej) - 1);
                    int32_t wn = 0;
                    rpc_read(pid, s.scratch + 0x38, &wn, 4);
                    o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                                   " evjson(%lx,n=%d)=%.240s", tr, wn, ej);
                }
                long r_post = rpc_call(&s, f_post, ctx, hnd, (long)ev, post_flags, 0, 0);
                // Post is synchronous IPC; a short drain pause is enough.
                if (!s.dead) usleep(50000);
                if (f_dev > 0 && !s.dead && !keep)
                    rpc_call(&s, f_dev, (long)ev, 0, 0, 0, 0, 0);
                o2 += snprintf(r2 + o2, sizeof(r2) - o2,
                               " [id%d ev=%lx s1=%lx s2=%lx post=%lx]",
                               id, ev, r_s1, r_s2, r_post);
                if ((int32_t)r_post >= 0) ok++; else fail++;
                if (s.dead) break;
            }
        }
        if (hnd > 0 && f_dh > 0 && !s.dead && !keep) rpc_call(&s, f_dh, hnd, 0, 0, 0, 0, 0);
        if (ctx > 0 && f_dc > 0 && !s.dead && !keep) rpc_call(&s, f_dc, ctx, 0, 0, 0, 0, 0);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, oa);
        o2 += snprintf(r2 + o2, sizeof(r2) - o2, " ok=%d fail=%d dead=%d %s",
                       ok, fail, s.dead, g_scp_dbg);
        send_response(session->sock, RESP_DATA, r2, (uint32_t)o2);
        return;
    }

    int do_all = !strcmp(p, "all");
    int probe = !strncmp(p, "deep", 4);
    // "q" — query real unlock state via sceNpTrophy2GetTrophyUnlockState using
    // the game's own registered ctx/hnd (verification, no mutation).
    int query_mode = (p[0] == 'q');
    int first = 0, last = 0;
    if (query_mode) {
        if (p[1] == 0 || !strcmp(p, "qall")) { first = 0; last = 127; }
        else { first = last = atoi(p + 1); }
        if (first < 0 || first >= TROPHY_SET_MAX) { send_error(session->sock, "Bad trophy id"); return; }
    }
    else if (do_all) { last = 127; }
    else if (probe) { first = last = atoi(p + 4); }
    else {
        first = last = atoi(p);
        if (first < 0 || first >= TROPHY_SET_MAX) { send_error(session->sock, "Bad trophy id"); return; }
    }

    // Elevated ucred for PT_ATTACH on the game process (same as ShellCore path).
    pid_t me = getpid();
    uint64_t old_authid = kernel_get_ucred_authid(me);
    kernel_set_ucred_authid(me, 0x4800000000010003ULL);

    uint32_t tr2h = 0;
    char cand[256];
    pid_t pid = trp_find_trophy_proc(&tr2h, cand, sizeof(cand));
    if (pid <= 0) {
        kernel_set_ucred_authid(me, old_authid);
        char e[384];
        snprintf(e, sizeof(e), "No process with libSceNpTrophy2 loaded — launch the game first.%s", cand);
        send_error(session->sock, e);
        return;
    }

    intptr_t fn_create_ctx = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2CreateContext");
    intptr_t fn_create_h   = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2CreateHandle");
    intptr_t fn_register   = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2RegisterContext");
    intptr_t fn_destroy_h  = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2DestroyHandle");
    intptr_t fn_destroy_c  = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2DestroyContext");
    // Primary: the normal game-side unlock (daemon cmd 0x9004a — no debug
    // authority needed). SystemDebug* ops are gated by a ShellCore auth check
    // (authinfo bit 30) that retail processes lack → they return 0x80553908.
    intptr_t fn_unlock_n   = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2UnlockTrophy");
    if (fn_unlock_n <= 0)
        fn_unlock_n = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophyUnlockTrophy");
    intptr_t fn_op         = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2SystemDebugUnlockTrophy");
    intptr_t fn_qstate     = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2GetTrophyInfo");
    if (fn_qstate <= 0)
        fn_qstate = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophy2GetTrophyUnlockState");
    if (fn_qstate <= 0)
        fn_qstate = (intptr_t)krpc_dlsym_checked(pid, tr2h, "sceNpTrophyGetTrophyUnlockState");

    snprintf(resp, sizeof(resp), "pid=%d cctx=%lx ch=%lx reg=%lx unl=%lx op=%lx qs=%lx%s",
             (int)pid, (long)fn_create_ctx, (long)fn_create_h,
             (long)fn_register, (long)fn_unlock_n, (long)fn_op, (long)fn_qstate, cand);

    if (query_mode && fn_qstate <= 0) {
        kernel_set_ucred_authid(me, old_authid);
        send_error(session->sock, resp);
        return;
    }
    if (!query_mode &&
        ((fn_op <= 0 && fn_unlock_n <= 0) || fn_create_ctx <= 0 || fn_create_h <= 0 || fn_register <= 0)) {
        kernel_set_ucred_authid(me, old_authid);
        send_error(session->sock, resp);   // syms missing — report which resolved
        return;
    }

    // UserService syms inside the game process (for the real user id).
    intptr_t fn_fg = 0, fn_login = 0, fn_init = 0;
    uint32_t ush = 0;
    if (krpc_dynlib_handle(pid, "libSceUserService.sprx", &ush) == 0 && ush) {
        fn_fg    = krpc_resolve_by_name(pid, ush, "sceUserServiceGetForegroundUser");
        fn_login = (intptr_t)krpc_dlsym_checked(pid, ush, "sceUserServiceGetLoginUserIdList");
        fn_init  = (intptr_t)krpc_dlsym_checked(pid, ush, "sceUserServiceGetInitialUser");
    }

    rpc_sess_t s;
    int arc = rpc_attach(&s, pid, fn_create_ctx);
    if (arc != 0 || s.dead) {
        kernel_set_ucred_authid(me, old_authid);
        snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp), " attach=%d", arc);
        send_error(session->sock, resp);
        return;
    }

    // user id: foreground → login list → initial → /user/home hex dir fallback
    uint32_t uid = 0;
    if (fn_fg && !s.dead) {
        rpc_call(&s, fn_fg, s.scratch + 0x40, 0, 0, 0, 0, 0);
        rpc_read(pid, s.scratch + 0x40, &uid, 4);
    }
    if (!uid && fn_login && !s.dead) {
        uint32_t uids[8] = {0};
        rpc_call(&s, fn_login, s.scratch + 0x40, 8, 0, 0, 0, 0);
        rpc_read(pid, s.scratch + 0x40, uids, sizeof(uids));
        for (int i = 0; i < 8 && !uid; i++) if (uids[i]) uid = uids[i];
    }
    if (!uid && fn_init && !s.dead) {
        rpc_call(&s, fn_init, s.scratch + 0x40, 0, 0, 0, 0, 0);
        rpc_read(pid, s.scratch + 0x40, &uid, 4);
    }
    if (!uid) {
        DIR *home = opendir("/user/home");
        if (home) {
            struct dirent *he;
            while ((he = readdir(home))) {
                if (he->d_name[0] == '.') continue;
                uid = (uint32_t)strtoul(he->d_name, NULL, 16);
                if (uid) break;
            }
            closedir(home);
        }
    }
    if (!uid) {
        rpc_detach(&s);
        kernel_set_ucred_authid(me, old_authid);
        send_error(session->sock, "Could not resolve user id");
        return;
    }

    // CreateContext(&ctx, uid, 0, 0) → CreateHandle(&h) → RegisterContext(ctx,h,0)
    int32_t ctx = 0, hnd = 0;
    int ctx_ours = 1;
    intptr_t tbl = 0;
    rpc_read(pid, (fn_create_ctx - 0x150) + 0x18080, &tbl, 8);
    if (query_mode) {
        // Borrow the game's own registered ctx — the only one daemon-bound.
        for (intptr_t o = 0x158; tbl && o <= 0x250; o += 8) {
            intptr_t node = 0;
            rpc_read(pid, tbl + o, &node, 8);
            if (!node) continue;
            uint8_t active = 0; int32_t cid = 0;
            rpc_read(pid, node + 0x14, &active, 1);
            rpc_read(pid, node + 0x08, &cid, 4);
            if (active && cid > 0) { ctx = cid; ctx_ours = 0; break; }
        }
    }
    long rc_ctx = (!ctx && !s.dead)
        ? rpc_call(&s, fn_create_ctx, s.scratch, uid, 0, 0, 0, 0) : -1;
    if (!ctx && !s.dead) rpc_read(pid, s.scratch, &ctx, 4);
    if (((uint32_t)rc_ctx == 0x80553910u) || (rc_ctx >= 0 && ctx <= 0)) {
        // Context for this commId already exists in the process — reuse the
        // client's cached one. Verified 13.60 libSceNpTrophy2 layout:
        // singleton ptr at lib_base+0x18080; ctx table at singleton+0x150
        // (32 node ptrs at +0x158..+0x250), hnd table at singleton+0x30
        // (32 node ptrs at +0x38..+0x130). node+0x08 = id, +0x14 = active.
        for (intptr_t o = 0x158; tbl && o <= 0x250; o += 8) {
            intptr_t node = 0;
            rpc_read(pid, tbl + o, &node, 8);
            if (!node) continue;
            uint8_t active = 0; int32_t cid = 0;
            rpc_read(pid, node + 0x14, &active, 1);
            rpc_read(pid, node + 0x08, &cid, 4);
            if (active && cid > 0) { ctx = cid; ctx_ours = 0; break; }
        }
    }
    // Also borrow the game's own registered handle from the +0x30 hnd table —
    // it is already bound to ctx daemon-side, no CreateHandle/Register needed.
    int32_t hnd_borrowed = 0;
    for (intptr_t o = 0x38; tbl && o <= 0x130; o += 8) {
        intptr_t node = 0;
        rpc_read(pid, tbl + o, &node, 8);
        if (!node) continue;
        uint8_t active = 0; int32_t cid = 0;
        rpc_read(pid, node + 0x14, &active, 1);
        rpc_read(pid, node + 0x08, &cid, 4);
        if (active && cid > 0) { hnd_borrowed = cid; break; }
    }
    long rc_h = -1, rc_reg = -1;
    int hnd_ours = 0;
    // PHU B6 flow: ALWAYS create our own fresh handle — re-registering the
    // game's already-bound hnd is a daemon-side no-op (no objects created),
    // which is why DebugUnlock's daemon lookup returned 0x80553909. A fresh
    // hnd forces RegisterContext to run the real bind.
    // Do NOT reuse the game's already-bound hnd: registering it is a
    // daemon-side no-op (no objects created) → DebugUnlock's daemon lookup
    // returns 0x80553909. Always mint + register our own fresh handle so the
    // daemon runs the real bind.
    if (ctx > 0 && hnd <= 0 && !s.dead) {
        rc_h = rpc_call(&s, fn_create_h, s.scratch + 4, 0, 0, 0, 0, 0);
        rpc_read(pid, s.scratch + 4, &hnd, 4);
    }
    if (hnd > 0 && hnd != hnd_borrowed) hnd_ours = 1;
    if (hnd > 0 && hnd_ours && !s.dead)
        rc_reg = rpc_call(&s, fn_register, ctx, hnd, 0, 0, 0, 0);

    // The SystemDebug* calls are gated daemon-side on the CALLER's authinfo
    // bit 30 (FUN_019f0660 in SceShellCore — reads get_authinfo()[12..15]).
    // Retail games lack it → 0x80553908. Lend the game full ucred caps +
    // ShellCore authid for the duration of the op, then restore.
    static const uint8_t caps_all[16] = {
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff
    };
    uint64_t old_game_authid = 0;
    uint8_t  old_game_caps[16]; uint8_t old_game_attrs[32];
    int game_cred_saved = 0;
    if (!query_mode && ctx > 0 && hnd > 0 && !s.dead) {
        old_game_authid = kernel_get_ucred_authid(pid);
        if (kernel_get_ucred_caps(pid, old_game_caps) == 0 &&
            kernel_get_ucred_attrs(pid, old_game_attrs) == 0) {
            kernel_set_ucred_caps(pid, caps_all);
            kernel_set_ucred_authid(pid, 0x4800000000010003ULL);
            game_cred_saved = 1;
        }
    }

    // Diagnostic probe (safe set only — direct internal-lookup calls killed the
    // game thread; keep to the send-wrapper path used by the export itself).
    // 13.60 RE findings:
    //   - export sceNpTrophy2SystemDebugUnlockTrophy sends cmd 0x90018 which
    //     daemon-side maps to CheckRecoveryRequiredJob (NOT debug unlock!)
    //   - real DebugUnlockTrophyJob = cmd 0x90046, sent by internal wrapper
    //     lib+0x3680: phase1 0x90045 [hnd,ctx] then phase2 0x90046 spec(0x9c)
    //   - the export wrapping it (lib+0x3500) does hnd/ctx client lookups like
    //     fn_op but additionally validates node state flags.
    if (probe) {
        intptr_t lbase = fn_create_ctx - 0x150;
        uint8_t spec[0x9c];
        memset(spec, 0, sizeof(spec));
        spec[0] = 1;                          // type=1 (by trophy id)
        spec[4] = (uint8_t)first;             // trophy id
        rpc_write(pid, s.scratch + 0x40, spec, sizeof(spec));
        // probe6: register the EXISTING game pair (ctx/hnd resolved above).
        // Daemon "already claimed" check nop'd at 0x4df47356 — RegisterContext
        // now runs the real bind steps (insert hnd/ctx objects daemon-side).
        // Also force client node +0x30 flags so export local checks pass.
        intptr_t cnode = 0, hnode = 0;
        for (intptr_t o = 0x158; tbl && o <= 0x250; o += 8) {
            intptr_t n = 0; rpc_read(pid, tbl + o, &n, 8);
            if (!n) continue;
            int32_t cid = 0; rpc_read(pid, n + 0x08, &cid, 4);
            if (cid == ctx) { cnode = n; break; }
        }
        for (intptr_t o = 0x38; tbl && o <= 0x130; o += 8) {
            intptr_t n = 0; rpc_read(pid, tbl + o, &n, 8);
            if (!n) continue;
            int32_t cid = 0; rpc_read(pid, n + 0x08, &cid, 4);
            if (cid == hnd) { hnode = n; break; }
        }
        // register requires BOTH nodes +0x30 == 0 (unregistered). Prior probe
        // runs may have left them at 1 — clear first, register, then report.
        int32_t zero = 0, one = 1;
        if (cnode) rpc_write(pid, cnode + 0x30, &zero, 4);
        if (hnode) rpc_write(pid, hnode + 0x30, &zero, 4);
        long rr6 = -1, pw = -1;
        int32_t cf = -1, hf = -1;
        if (ctx > 0 && hnd > 0 && !s.dead)
            rr6 = rpc_call(&s, fn_register, ctx, hnd, 0, 0, 0, 0);
        if (cnode) rpc_read(pid, cnode + 0x30, &cf, 4);
        if (hnode) rpc_read(pid, hnode + 0x30, &hf, 4);
        // export needs +0x30 == 1 — if register didn't set it, force it
        if (cf == 0 && cnode) rpc_write(pid, cnode + 0x30, &one, 4);
        if (hf == 0 && hnode) rpc_write(pid, hnode + 0x30, &one, 4);
        // probe7: run the two-phase debug-unlock manually — separate rc per
        // phase so we can see whether 0x80553909 comes from the 0x90045 bind
        // or the 0x90046 job.
        //   sess = 0x800f1fb70()          (global session wrapper)
        //   buf  = scratch+0x100: 1e9a0(buf) init, 1ea30(buf,hnd) set id
        //   ph1: 1c7d0(sess,&reqid,buf,hnd,ctx,spec) → poll 1ea90(buf,hnd)
        //   ph2: 1c850(sess,reqid)                  → final 1e9f0(buf,hnd)
        intptr_t buf = s.scratch + 0x100;
        long sess = -1, r1 = -1, r2 = -1, r3 = -1, r4 = -1, r5 = -1;
        int32_t reqid = -1;
        // NOTE: lbase = fn_create_ctx-0x150 = lib+0x14000 (not lib base!)
        if (!s.dead) sess = rpc_call(&s, lbase + 0xbb70, 0, 0, 0, 0, 0, 0);
        if (!s.dead) r1 = rpc_call(&s, lbase + 0xa9a0, buf, 0, 0, 0, 0, 0);
        if (!s.dead) r2 = rpc_call(&s, lbase + 0xaa30, buf, hnd, 0, 0, 0, 0);
        if (!s.dead) r3 = rpc_call(&s, lbase + 0x87d0, sess, s.scratch + 0x1f0,
                                   buf, hnd, ctx, s.scratch + 0x40);
        if (!s.dead) rpc_read(pid, s.scratch + 0x1f0, &reqid, 4);
        if (!s.dead) r4 = rpc_call(&s, lbase + 0xaa90, buf, hnd, 0, 0, 0, 0);
        if (!s.dead) r5 = rpc_call(&s, lbase + 0x8850, sess, reqid,
                                   0, 0, 0, 0);
        if (!s.dead) pw = rpc_call(&s, lbase + 0xa9f0, buf, hnd, 0, 0, 0, 0);
        snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
                 " probe7 ctx=%d hnd=%d reg=%lx cf=%d hf=%d sess=%lx"
                 " i=%lx set=%lx ph1=%lx reqid=%d poll=%lx ph2=%lx fin=%lx dead=%d",
                 ctx, hnd, rr6, cf, hf, sess, r1, r2, r3, reqid, r4, r5, pw, s.dead);
        rpc_detach(&s);
        if (game_cred_saved) {
            kernel_set_ucred_caps(pid, old_game_caps);
            kernel_set_ucred_attrs(pid, old_game_attrs);
            kernel_set_ucred_authid(pid, old_game_authid);
        }
        kernel_set_ucred_authid(me, old_authid);
        send_response(session->sock, RESP_DATA, resp, (uint32_t)strlen(resp));
        return;
    }
    // "tcall:<a1_hex>:<a2_hex>" — sentinel arg-delivery test: call the debug
    // export with literal arg values to map which check returns which rc.
    if (!strncmp(p, "tcall:", 6)) {
        long ta1 = strtol(p + 6, NULL, 16);
        const char *c2 = strchr(p + 6, ':');
        long ta2 = c2 ? strtol(c2 + 1, NULL, 16) : 0;
        uint32_t spec[4] = { 1, (uint32_t)first, 0, 0 };
        rpc_write(pid, s.scratch + 0x40, spec, sizeof(spec));
        long r = rpc_call(&s, fn_op, ta1, ta2, s.scratch + 0x40, 0, 0, 0);
        snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
                 " tcall a1=%lx a2=%lx rc=%lx dead=%d", ta1, ta2, r, s.dead);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, old_authid);
        send_response(session->sock, RESP_DATA, resp, (uint32_t)strlen(resp));
        return;
    }
    int ok = 0, fail = 0; long last_rc = 0;
    if (query_mode) {
        // sceNpTrophy2GetTrophyUnlockState(ctx, hnd, id, &state) — report rc and
        // first 16 bytes of the returned state per id. Daemon-authoritative:
        // tells us whether the posted UDS events actually flipped anything.
        int got = 0;
        snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
                 " query ctx=%d hnd=%d:", ctx, hnd);
        for (int id = first; id <= last && !s.dead && got < 24; id++) {
            // GetTrophyInfo(ctx,hnd,id,&details,&data) — two 0x80 out-bufs.
            uint8_t z[0x80]; memset(z, 0, sizeof(z));
            rpc_write(pid, s.scratch + 0x50, z, sizeof(z));
            rpc_write(pid, s.scratch + 0xD0, z, sizeof(z));
            long qr = rpc_call(&s, fn_qstate, ctx, hnd, (long)id,
                               s.scratch + 0x50, s.scratch + 0xD0, 0);
            if ((int32_t)qr < 0) continue;   // id doesn't exist — skip silently
            uint8_t st[0x80], dt[0x80];
            rpc_read(pid, s.scratch + 0x50, st, sizeof(st));
            rpc_read(pid, s.scratch + 0xD0, dt, sizeof(dt));
            // unlocked flag typically lives in data.ts or details; dump the
            // non-zero-looking fields compactly.
            snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
                     " [id%d rc=%lx det=%02x%02x%02x%02x:%02x%02x%02x%02x dat=%02x%02x%02x%02x:%02x%02x%02x%02x:%llx]",
                     id, qr, st[0], st[1], st[2], st[3],
                     st[8], st[9], st[10], st[11],
                     dt[0], dt[1], dt[2], dt[3],
                     dt[4], dt[5], dt[6], dt[7],
                     (unsigned long long)*(uint64_t*)(dt + 8));
            got++;
        }
        snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
                 " dead=%d", s.dead);
        rpc_detach(&s);
        kernel_set_ucred_authid(me, old_authid);
        send_response(session->sock, RESP_DATA, resp, (uint32_t)strlen(resp));
        return;
    }
    if (ctx > 0 && hnd > 0 && !s.dead) {
        for (int id = first; id <= last; id++) {
            long r = -1;
            // Preferred path: sceNpTrophy2UnlockTrophy(ctx, hnd, id, &plat_out)
            if (fn_unlock_n > 0) {
                int32_t plat = -1;
                rpc_write(pid, s.scratch + 0x48, &plat, 4);
                r = rpc_call(&s, fn_unlock_n, ctx, hnd, (long)id,
                             s.scratch + 0x48, 0, 0);
                if ((int32_t)r >= 0) { ok++; last_rc = r; if (s.dead) break; else continue; }
                last_rc = r;
            }
            // Fallback: SystemDebugUnlockTrophy — try both arg orders and log
            // both rcs. 13.60 disasm: arg1 → +0x30 table, arg2 → +0x150 table.
            if (fn_op > 0 && !s.dead) {
                uint32_t spec[2] = { 1, (uint32_t)id };
                rpc_write(pid, s.scratch + 0x40, spec, sizeof(spec));
                long r1 = rpc_call(&s, fn_op, hnd, ctx, s.scratch + 0x40, 0, 0, 0);
                long r2 = s.dead ? -1 : rpc_call(&s, fn_op, ctx, hnd, s.scratch + 0x40, 0, 0, 0);
                snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
                         " [id%d hcx=%lx cxh=%lx]", id, r1, r2);
                r = ((int32_t)r1 >= 0) ? r1 : r2;
                last_rc = r;
                if ((int32_t)r >= 0) ok++; else fail++;
            } else if ((int32_t)r < 0) {
                fail++;
            }
            if (s.dead) break;
        }
    }

    if (hnd > 0 && hnd_ours && fn_destroy_h > 0) rpc_call(&s, fn_destroy_h, hnd, 0, 0, 0, 0, 0);
    if (ctx > 0 && ctx_ours && fn_destroy_c > 0) rpc_call(&s, fn_destroy_c, ctx, 0, 0, 0, 0, 0);
    rpc_detach(&s);
    if (game_cred_saved) {
        kernel_set_ucred_caps(pid, old_game_caps);
        kernel_set_ucred_attrs(pid, old_game_attrs);
        kernel_set_ucred_authid(pid, old_game_authid);
    }
    kernel_set_ucred_authid(me, old_authid);

    snprintf(resp + strlen(resp), sizeof(resp) - strlen(resp),
             " uid=%08x ctx=%d(rc=%lx) hnd=%d%s(rc=%lx) reg=%lx auth=%lx ok=%d fail=%d last=%lx dead=%d",
             uid, ctx, (long)rc_ctx, hnd, hnd_borrowed ? "*" : "", (long)rc_h, (long)rc_reg,
             (long)old_game_authid, ok, fail, (long)last_rc, s.dead);
    send_response(session->sock, RESP_DATA, resp, (uint32_t)strlen(resp));
}

// Handle client
// ============================================================================
// Embedded Web UI — Payload Manager-style menu on the PS5's own browser
// A homebrew tile launches http://127.0.0.1:<port>; this server renders an
// HTML/JS menu whose buttons hit /api?cmd=<name>&arg=<arg>. Each command runs
// through the *existing* client_thread dispatch on a unix socketpair — the
// whole CMD_* table is reused untouched, so every Suite op is reachable.
// ============================================================================
#define WEB_UI_PORT 17382
static volatile int g_webui_running = 0;
static int g_webui_port = 0;

extern void *client_thread(void *arg);
static void dispatch_command(client_session_t *session, uint8_t cmd,
                             uint8_t *data, uint32_t data_len);

// Run one framed command through the real dispatch and capture the framed
// response. A socketpair stands in for the client TCP socket so
// send_response()/recv() work unchanged; the session thread exits on EOF.
static uint32_t web_exec(uint8_t opcode, const char *arg, uint32_t arglen,
                         uint8_t *rtype, uint8_t *out, uint32_t outcap) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return 0;
    int np = 1;
    setsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
    setsockopt(fds[1], SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
    client_session_t *sess = calloc(1, sizeof(client_session_t));
    if (!sess) { close(fds[0]); close(fds[1]); return 0; }
    sess->sock = fds[0];
    // one session per web request, one short command each: not worth 16 MB
    sess->cmd_cap = 64 * 1024;
    pthread_t t; pthread_attr_t a;
    pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 1024 * 1024);
    __sync_fetch_and_add(&g_active_sessions, 1);   // client_thread subtracts it
    if (pthread_create(&t, &a, client_thread, sess) != 0) {
        __sync_fetch_and_sub(&g_active_sessions, 1);
        close(fds[0]); close(fds[1]); free(sess);
        pthread_attr_destroy(&a); return 0;
    }
    pthread_attr_destroy(&a);
    uint8_t hdr[5]; hdr[0] = opcode; memcpy(hdr + 1, &arglen, 4);
    send(fds[1], hdr, 5, 0);
    if (arglen) send(fds[1], arg, arglen, 0);
    // Long operations answer with RESP_PROGRESS lines first and the result
    // last. Read up to the result: closing early would report the first line
    // as the outcome and leave the worker writing into a closed descriptor.
    struct timeval idle = {600, 0};
    setsockopt(fds[1], SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle));
    char last[256]; uint32_t last_len = 0, got = 0;
    for (;;) {
        uint8_t rh[5];
        got = 0;
        if (recv(fds[1], rh, 5, MSG_WAITALL) != 5) { *rtype = 0; break; }
        uint32_t left; memcpy(&left, rh + 1, 4); *rtype = rh[0];
        while (left) {   // whatever does not fit is drained so the sender never blocks
            uint8_t drop[2048];
            uint8_t *dst = got < outcap ? out + got : drop;
            size_t room = got < outcap ? outcap - got : sizeof(drop);
            ssize_t n = recv(fds[1], dst, left < room ? left : room, 0);
            if (n <= 0) break;
            if (dst != drop) got += n;
            left -= n;
        }
        if (left) { *rtype = 0; got = 0; break; }
        if (*rtype != RESP_PROGRESS) break;
        last_len = got < sizeof(last) ? got : sizeof(last);
        memcpy(last, out, last_len);
        while (last_len && !last[last_len - 1]) last_len--;   // sent with its NUL
    }
    // a bare OK/ERROR after progress: the newest line is the message
    if (!got && (*rtype == RESP_OK || *rtype == RESP_ERROR) && last_len && last_len <= outcap) {
        memcpy(out, last, last_len);
        got = last_len;
    }
    shutdown(fds[1], SHUT_RDWR);   // EOF → session loop breaks → frees session
    close(fds[1]);
    return got;
}

// Run one read command on the calling thread. No session thread and no socket
// in between: whole pictures used to travel through a socketpair, and the
// console froze for good in the middle of such requests.
static uint32_t web_call(uint8_t opcode, const char *arg, uint32_t arglen,
                         uint8_t *rtype, uint8_t *out, uint32_t outcap) {
    client_session_t *sess = calloc(1, sizeof(client_session_t));
    uint8_t *data = arglen ? malloc(arglen + 1) : NULL;
    *rtype = 0;
    if (!sess || (arglen && !data)) { free(sess); free(data); return 0; }
    if (data) { memcpy(data, arg, arglen); data[arglen] = 0; }
    sess->sock = WEB_CAPTURE_FD;
    sess->upload_fd = -1;
    web_capture_t cap = { out, outcap, 0, 0 };
    t_capture = &cap;
    dispatch_command(sess, opcode, data, arglen);
    t_capture = NULL;
    *rtype = cap.type;
    free(sess->dl_buf);
    free(sess);
    free(data);
    return cap.len;
}

// ---- the menu page ----
// Source: webui/index.html — the Makefile turns it into webui_data.h
// (g_webui_html / g_webui_html_len).
#include "webui_data.h"

// URL args arrive percent-encoded (api() uses encodeURIComponent) — decode in
// place: %XX bytes and '+' → space.
static void web_urldecode(char *s) {
    if (!s) return;
    char *r = s, *w = s;
    while (*r) {
        if (*r == '%' && r[1] && r[2]) {
            int hi = r[1], lo = r[2], v = -1;
            hi = hi >= '0' && hi <= '9' ? hi - '0' : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10 : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10 : -1;
            lo = lo >= '0' && lo <= '9' ? lo - '0' : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10 : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10 : -1;
            if (hi >= 0 && lo >= 0) { v = (hi << 4) | lo; r += 3; }
            if (v >= 0) { *w++ = (char)v; continue; }
        }
        *w++ = (*r == '+') ? ' ' : *r;
        r++;
    }
    *w = 0;
}

// append `s` to out as a JSON-escaped string body (no surrounding quotes).
// UTF-8 passes through raw; " \ and control bytes are escaped.
static size_t web_json_escape(uint8_t *out, size_t cap, const char *s) {
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && o + 8 < cap; p++) {
        if (*p == '"' || *p == '\\') { out[o++] = '\\'; out[o++] = *p; }
        else if (*p < 0x20) o += snprintf((char *)out + o, cap - o, "\\u%04x", *p);
        else out[o++] = *p;
    }
    return o;
}

// Copy the still-encoded value of query parameter `name` into out.
// Returns -1 when it does not fit: a truncated path must never reach a
// delete or rename command.
static int web_query(const char *query, const char *name, char *out, size_t cap) {
    size_t nl = strlen(name);
    out[0] = 0;
    for (const char *p = query; p && *p; ) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len > nl && !strncmp(p, name, nl) && p[nl] == '=') {
            size_t vl = len - nl - 1;
            if (vl >= cap) return -1;
            memcpy(out, p + nl + 1, vl);
            out[vl] = 0;
            return 0;
        }
        p = amp ? amp + 1 : NULL;
    }
    return 0;
}

// Commands that only read. Everything else needs the X-PS5Suite header that the
// page sends: a foreign web site cannot add it (that needs a CORS preflight,
// which we never approve), so it cannot drive the console through a visitor.
static int web_is_readonly(const char *cmd) {
    static const char *const ro[] = {
        "info", "apps", "running", "games", "installstatus", "ls", "jls", "mntstat",
        "icon", "gicon", "ticon", "saveicon", "screenshots", "trophy", "hw", "temps",
        "mem", "proc", "power", "sysinfo", "saves", "ping", "fanget", "savescan",
        "savemountstatus", "netinfo", "klog", "indexstatus", "search", "padinfo",
        "usb", NULL };
    for (int i = 0; ro[i]; i++)
        if (!strcmp(cmd, ro[i])) return 1;
    return 0;
}

static void web_status(int cs, int code, const char *reason) {
    char h[160];
    int hl = snprintf(h, sizeof(h),
        "HTTP/1.1 %d %s\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", code, reason);
    send_all(cs, (const uint8_t *)h, hl);
}

// /dl?path=<file> — stream one regular file (downloads and image previews)
static void web_send_file(int cs, const char *encoded) {
    char dlpath[4096];
    if (strlen(encoded) >= sizeof(dlpath)) { web_status(cs, 414, "URI Too Long"); return; }
    strcpy(dlpath, encoded);
    web_urldecode(dlpath);

    struct stat dst;
    int dfd = open(dlpath, O_RDONLY);
    if (dfd < 0 || fstat(dfd, &dst) != 0 || !S_ISREG(dst.st_mode)) {
        if (dfd >= 0) close(dfd);
        web_status(cs, 404, "Not Found");
        return;
    }
    const char *ext = strrchr(dlpath, '.');
    const char *ct = "application/octet-stream";
    if (ext) {
        if (!strcasecmp(ext, ".png")) ct = "image/png";
        else if (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg")) ct = "image/jpeg";
        else if (!strcasecmp(ext, ".bmp")) ct = "image/bmp";
        else if (!strcasecmp(ext, ".webp")) ct = "image/webp";
        else if (!strcasecmp(ext, ".gif")) ct = "image/gif";
    }
    // header-safe ASCII name plus the exact UTF-8 name (RFC 5987)
    const char *dname = strrchr(dlpath, '/');
    dname = dname ? dname + 1 : dlpath;
    char plain[256], utf8[800];
    size_t pn = 0, un = 0;
    for (const unsigned char *p = (const unsigned char *)dname; *p; p++) {
        if (pn < sizeof(plain) - 1)
            plain[pn++] = (*p < 0x20 || *p >= 0x7f || *p == '"' || *p == '\\') ? '_' : (char)*p;
        if (un < sizeof(utf8) - 4) {
            if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_')
                utf8[un++] = (char)*p;
            else
                un += snprintf(utf8 + un, sizeof(utf8) - un, "%%%02X", *p);
        }
    }
    plain[pn] = 0;
    utf8[un] = 0;
    char dhdr[1536];
    int dhl = snprintf(dhdr, sizeof(dhdr),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %llu\r\n"
        "X-Content-Type-Options: nosniff\r\nConnection: close\r\n"
        "Content-Disposition: %s; filename=\"%s\"; filename*=UTF-8''%s\r\n\r\n",
        ct, (unsigned long long)dst.st_size,
        strncmp(ct, "image/", 6) == 0 ? "inline" : "attachment",
        plain, utf8);
    send_all(cs, (const uint8_t *)dhdr, dhl);
    uint8_t *dchunk = malloc(65536);
    if (dchunk) {
        ssize_t drd;
        while ((drd = read(dfd, dchunk, 65536)) > 0)
            if (send_all(cs, dchunk, drd) < 0) break;
        free(dchunk);
    }
    close(dfd);
}

// serve one HTTP connection — /, /dl?path=… or /api?cmd=<name>&arg=<arg>
static void web_serve_one(int cs) {
    struct timeval tv = {5, 0};
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char req[8192]; int n = 0;
    req[0] = 0;
    while (n < (int)sizeof(req) - 1) {
        int r = recv(cs, req + n, sizeof(req) - 1 - n, 0);
        if (r <= 0) break;
        n += r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (n <= 0) { close(cs); return; }
    if (n >= (int)sizeof(req) - 1 && !strstr(req, "\r\n\r\n")) {
        web_status(cs, 431, "Request Header Fields Too Large"); close(cs); return;
    }
    if (strncmp(req, "GET ", 4) != 0) { web_status(cs, 405, "Method Not Allowed"); close(cs); return; }
    int has_suite_hdr = strcasestr(req, "\r\nX-PS5Suite:") != NULL;
    char *path = req + 4;
    char *end = strchr(path, ' ');
    if (!end) { close(cs); return; }
    *end = 0;

    if (strncmp(path, "/dl?path=", 9) == 0) {
        web_send_file(cs, path + 9);
        close(cs); return;
    }
    if (strncmp(path, "/api?", 5) == 0) {
        // /api?cmd=<name>&arg=<arg> → map name → opcode + run
        char cname[32] = {0}, carg[4096] = {0};
        if (web_query(path + 5, "cmd", cname, sizeof(cname)) != 0 ||
            web_query(path + 5, "arg", carg, sizeof(carg)) != 0) {
            web_status(cs, 414, "URI Too Long"); close(cs); return;
        }
        web_urldecode(carg);
        if (!web_is_readonly(cname) && !has_suite_hdr) {
            web_status(cs, 403, "Forbidden"); close(cs); return;
        }
        struct { const char *name; uint8_t op; int takes_arg; } map[] = {
            {"info",0x32,0},{"apps",0x70,0},{"running",0x36,0},{"games",0x3A,0},
            {"mount",0x30,0},{"unmount",0x6E,0},{"unmountgame",0x3B,1},{"mountgame",0x6F,1},
            {"install",0x50,1},{"installstatus",0x51,0},{"ls",0x03,1},
            {"launch",0x38,1},{"launchgame",0x44,1},{"kill",0x37,1},
            {"icon",0x3C,1},{"gicon",0x3C,1},{"ticon",0x81,1},
            {"screenshot",0x7B,0},{"notify",0x7C,1},{"reboot",0x77,0},
            {"shutdown",0x77,0},{"trophy",0x80,0},{"unlock",0x82,1},
            {"repair",0x83,1},{"shell",0x21,1},{"usb",0x78,0},
            {"hw",0x34,0},{"temps",0x35,0},{"mem",0x49,0},{"proc",0x66,0},
            {"power",0x39,0},
            {"sysinfo",0x47,0},{"saves",0x3F,0},{"ping",0x01,0},
            {"screenshots",0x45,0},{"delscreenshot",0x46,1},
            {"fanget",0x52,0},{"fanset",0x53,1},{"fandefault",0x54,0},
            {"savescan",0x60,0},{"savemount",0x61,1},{"saveunmount",0x62,0},
            {"savemountstatus",0x63,0},{"savedelete",0x64,1},{"saveicon",0x65,1},
            {"appsuspend",0x71,1},{"appresume",0x72,1},{"appkill",0x73,1},
            {"netinfo",0x75,0},{"klog",0x6D,0},
            {"createdir",0x04,1},{"deletefile",0x05,1},{"deletedir",0x06,1},
            {"renamefile",0x07,1},
            {"indexstart",0x40,0},{"indexstatus",0x41,0},{"search",0x42,1},
            {"padinfo",0x79,0},{"icc",0x7E,1},{"pad",0x7D,1},{"restartui",0x67,0},
            {"rp",0x84,1},
            {0,0,0}};
        const char *res = "unknown command"; int res_len = 0, http_st = 200;
        const char *ctype = "text/plain; charset=utf-8";
        // the trophy list carries every set's files and can reach tens of MB
        const size_t bufcap = strcmp(cname, "trophy") ? (1u << 20) : (48u << 20) + 64;
        uint8_t *buf = malloc(bufcap); uint8_t rtype = 0;
        int handled = 0;
        if (!buf) { web_status(cs, 503, "Out of memory"); close(cs); return; }
        // direct-call specials (no framed protocol): unreg:<title> removes a
        // stale/bogus app.db registration — e.g. the repair:* tiles an arg bug
        // once wrote — via AppUnInstall which notifies the home screen itself.
        if (!strcmp(cname, "unreg")) {
            handled = 1;
            if (!carg[0]) { res = "usage: unreg:<title>"; res_len = strlen(res); http_st = 400; }
            else { // daemon IPC remove (notifies UI itself) + direct DB fallback
                   int arc = -1;
                   if (scb_appinst_init() == 0)
                       arc = wdg_fn_call((void*)sceAppInstUtilAppUnInstall, (void*)carg, NULL,NULL,NULL, 20000);
                   int drc = appdb_direct_unregister(carg);
                   g_ui_dirty = 1;
                   static char ures[96]; snprintf(ures, sizeof(ures), "unreg daemon=%d db=%d", arc, drc);
                   res = ures; res_len = strlen(res); }
        } else if (!strcmp(cname, "rmtile")) {
            handled = 1;
            int arc = -1;
            if (scb_appinst_init() == 0)
                arc = wdg_fn_call((void*)sceAppInstUtilAppUnInstall,
                        (void*)WEBUI_TILE_TITLE, NULL, NULL, NULL, 20000);
            appdb_direct_unregister(WEBUI_TILE_TITLE);
            rmdir_recursive(WEBUI_TILE_DIR);
            FILE *sf = fopen("/data/ps5suite_notile", "w");
            if (sf) fclose(sf);
            g_ui_dirty = 1;
            static char rmres[80];
            snprintf(rmres, sizeof(rmres), "Tile removed (ipc=%d)", arc);
            res = rmres; res_len = strlen(res);
        } else if (!strcmp(cname, "addtile")) {
            handled = 1;
            unlink("/data/ps5suite_notile");
            install_webui_tile(g_webui_port);
            g_ui_dirty = 1;
            res = "Tile installed"; res_len = strlen(res);
        } else if (!strcmp(cname, "jls")) {
            // jls:<dir> — JSON directory listing for the embedded file manager
            // (ls's framed binary format is unreadable from a browser).
            handled = 1; ctype = "application/json; charset=utf-8";
            const char *dirp = carg[0] ? carg : "/data";
            const size_t cap = (1 << 20) - 64;
            size_t jo = snprintf((char *)buf, cap, "{\"dir\":\"");
            jo += web_json_escape(buf + jo, cap - jo, dirp);
            jo += snprintf((char *)buf + jo, cap - jo, "\",\"e\":[");
            DIR *jd = opendir(dirp);
            const int failed = jd == NULL;
            if (jd) {
                struct dirent *e; int first = 1; char full[4400];
                while ((e = readdir(jd)) != NULL && jo < cap - 768) {
                    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                    snprintf(full, sizeof(full), "%s/%s", dirp, e->d_name);
                    struct stat st; int sok = (stat(full, &st) == 0);
                    int isdir = e->d_type == DT_DIR ||
                                (e->d_type == DT_UNKNOWN && sok && S_ISDIR(st.st_mode));
                    if (!first) buf[jo++] = ',';
                    first = 0;
                    jo += snprintf((char *)buf + jo, cap - jo, "{\"n\":\"");
                    jo += web_json_escape(buf + jo, cap - jo, e->d_name);
                    jo += snprintf((char *)buf + jo, cap - jo,
                                   "\",\"d\":%d,\"s\":%llu}", isdir,
                                   (unsigned long long)(sok ? st.st_size : 0));
                }
                closedir(jd);
            }
            jo += snprintf((char *)buf + jo, cap - jo, "],\"err\":%d}", failed);
            res = (char *)buf; res_len = (int)jo;
        } else if (!strcmp(cname, "mntstat")) {
            // mntstat:<path> — debug: statfs + stacked mount-table entries
            handled = 1;
            struct statfs ms;
            size_t mo = 0;
            if (statfs(carg, &ms) == 0)
                mo += snprintf((char *)buf + mo, (1 << 20) - 64 - mo,
                    "statfs %s\n  type=%s from=%s on=%s flags=0x%lx\n",
                    carg, ms.f_fstypename, ms.f_mntfromname, ms.f_mntonname,
                    (unsigned long)ms.f_flags);
            else
                mo += snprintf((char *)buf + mo, (1 << 20) - 64 - mo,
                    "statfs %s failed errno=%d\n", carg, errno);
            int mn = getfsstat(NULL, 0, MNT_NOWAIT);
            struct statfs *mt = NULL;
            if (mn > 0 && (mt = malloc((size_t)mn * sizeof(*mt))) != NULL)
                mn = getfsstat(mt, (long)(mn * sizeof(*mt)), MNT_NOWAIT);
            else
                mn = 0;
            if (!strcmp(carg, "*"))
                for (int i = 0; i < mn && mo < (1 << 20) - 256; i++)
                    mo += snprintf((char *)buf + mo, (1 << 20) - 64 - mo,
                        "%s type=%s from=%s flags=0x%lx\n",
                        mt[i].f_mntonname, mt[i].f_fstypename,
                        mt[i].f_mntfromname, (unsigned long)mt[i].f_flags);
            for (int i = 0; i < mn && mo < (1 << 20) - 256; i++)
                if (!strcmp(mt[i].f_mntonname, carg))
                    mo += snprintf((char *)buf + mo, (1 << 20) - 64 - mo,
                        "layer: type=%s from=%s flags=0x%lx\n",
                        mt[i].f_fstypename, mt[i].f_mntfromname,
                        (unsigned long)mt[i].f_flags);
            if (mt) free(mt);
            res = (char *)buf; res_len = (int)mo;
        } else
        for (int i = 0; map[i].name; i++) {
            if (strcmp(cname, map[i].name)) continue;
            handled = 1;
            // translate friendly arg → the real arg form
            const char *earg = carg;
            char argbuf[sizeof(carg) + 16];
            if (!strcmp(cname, "unlock") && carg[0] && strcmp(carg, "all")) snprintf(argbuf, sizeof(argbuf), "unlock:%s", carg), earg = argbuf;
            else if (!strcmp(cname, "reboot")) earg = "reboot";
            else if (!strcmp(cname, "shutdown")) earg = "shutdown";
            else if (!strcmp(cname, "unmount")) earg = "all";
            else if (!strcmp(cname, "repair") && !carg[0]) earg = "all";
            uint32_t dl = strlen(earg);
            // two commands do not take plain text
            if (!strcmp(cname, "renamefile")) {
                // wants "old\0new"; the page joins them with a newline
                char *sep = strchr(carg, '\n');
                if (sep) *sep = 0;              // dl already covers both names
            } else if (!strcmp(cname, "fanset")) {
                // wants the temperature as one byte, not as digits
                int deg = atoi(carg);
                argbuf[0] = (char)(deg < 0 ? 0 : deg > 127 ? 127 : deg);
                earg = argbuf; dl = 1;
            }
            // The page asks for many things at once (temps, lists, one icon per
            // game). Run those one at a time: every command costs a session
            // buffer and threads of its own, and a burst of them is the suspect
            // for a whole-process freeze seen on hardware. Actions are not
            // queued, so a long mount never waits behind a poll or vice versa.
            static pthread_mutex_t read_queue = PTHREAD_MUTEX_INITIALIZER;
            int queued = web_is_readonly(cname);
            if (queued) pthread_mutex_lock(&read_queue);
            dbg_log("web> "); dbg_log(cname); dbg_log("\n");
            // reads answer straight into memory; actions, and `search` (which
            // writes its own frames), still run in a session thread
            uint32_t got = queued && strcmp(cname, "search")
                ? web_call(map[i].op, earg, dl, &rtype, buf, (uint32_t)bufcap - 1)
                : web_exec(map[i].op, earg, dl, &rtype, buf, (uint32_t)bufcap - 1);
            dbg_log("web< "); dbg_log(cname); dbg_log("\n");
            if (queued) pthread_mutex_unlock(&read_queue);
            buf[got] = 0; res = (char *)buf; res_len = got;
            if (rtype == RESP_ERROR) http_st = 400;
            else if (rtype == 0) { http_st = 502; res = "the console did not answer"; res_len = strlen(res); }
            else if (!strcmp(cname, "icon") || !strcmp(cname, "gicon") || !strcmp(cname, "ticon") || !strcmp(cname, "saveicon"))
                ctype = "image/png";
            break;
        }
        if (!handled) { res_len = strlen(res); http_st = 404; }
        char h[256];
        int hl = snprintf(h, sizeof(h), "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\nContent-Length: %d\r\n\r\n",
                          http_st, http_st == 200 ? "OK" : "Error", ctype, res_len);
        send_all(cs, (const uint8_t *)h, hl);
        if (res_len) send_all(cs, (const uint8_t *)res, res_len);
        free(buf); close(cs); return;
    }
    if (strcmp(path, "/") != 0 && strcmp(path, "") != 0) {
        web_status(cs, 404, "Not Found");
        close(cs); return;
    }
    char head[256];
    int hn = snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", g_webui_html_len);
    send_all(cs, (const uint8_t *)head, hn);
    send_all(cs, g_webui_html, g_webui_html_len);
    close(cs);
}

static void *webui_tile_wrapper(void *arg) {
    install_webui_tile((int)(intptr_t)arg);
    return NULL;
}

static struct { char msg[128]; char sub[96]; } g_startup_notif;
static void *startup_notif_thread(void *arg) {
    (void)arg;
    install_suite_icon();
    send_notification_pretty(g_startup_notif.msg, g_startup_notif.sub);
    return NULL;
}

static void *web_serve_wrapper(void *arg) {
    int cs = (int)(intptr_t)arg;
    web_serve_one(cs);
    return NULL;
}

static bool port_taken(uint32_t ip, int port);   // defined with the binders

static void *web_ui_thread(void *arg) {
    (void)arg;
    int np = 1;
    int lsv[2] = { -1, -1 };
    // Normally 17382 (wildcard → {LAN, loopback} escape). When a frozen copy
    // holds it, move to the suite port + 4269 or the next free one.
    uint32_t lan = lan_ip4();
    int port = WEB_UI_PORT;
    int nls = bind_fixed(SOCK_STREAM, port, lan, 16, lsv, NULL, "webui");
    for (int i = 0; nls == 0 && i < 30; i++) {
        port = g_bound_port + (WEB_UI_PORT - SERVER_PORT) + i;
        if (port == WEB_UI_PORT ||
            port_taken(htonl(INADDR_LOOPBACK), port) ||
            (lan && port_taken(lan, port))) continue;
        nls = bind_fixed(SOCK_STREAM, port, lan, 16, lsv, NULL, "webui");
    }
    if (nls == 0) { g_webui_running = 0; return NULL; }
    g_webui_port = port;
    dbg_kv("web port=", port);
    {
        pthread_t tt; pthread_attr_t ta;
        pthread_attr_init(&ta); pthread_attr_setdetachstate(&ta, PTHREAD_CREATE_DETACHED);
        pthread_create(&tt, &ta, webui_tile_wrapper, (void*)(intptr_t)port);
        pthread_attr_destroy(&ta);
    }
    while (g_webui_running) {
        struct pollfd pfd[2] = { { lsv[0], POLLIN, 0 },
                                 { nls > 1 ? lsv[1] : -1, POLLIN, 0 } };
        if (poll(pfd, 2, 200) <= 0) continue;
        int lsd = (pfd[0].revents & POLLIN) ? lsv[0]
                : (nls > 1 && (pfd[1].revents & POLLIN)) ? lsv[1] : -1;
        if (lsd < 0) continue;
        struct sockaddr_storage from; socklen_t fl = sizeof(from);
        int cs = accept(lsd, (struct sockaddr *)&from, &fl);
        if (cs < 0) { usleep(30000); continue; }
        if (!peer_is_home(&from)) { close(cs); continue; }   // never over the internet
        setsockopt(cs, SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
        pthread_t ct; pthread_attr_t ca;
        pthread_attr_init(&ca); pthread_attr_setdetachstate(&ca, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&ca, 2 * 1024 * 1024);
        if (pthread_create(&ct, &ca, web_serve_wrapper, (void *)(intptr_t)cs) != 0)
            web_serve_one(cs);
        pthread_attr_destroy(&ca);
    }
    close(lsv[0]); if (nls > 1) close(lsv[1]); return NULL;
}

void web_ui_start(void) {
    if (g_webui_running) return;
    g_webui_running = 1;
    pthread_t t; pthread_attr_t a;
    pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, web_ui_thread, NULL) != 0) g_webui_running = 0;
    pthread_attr_destroy(&a);
}

// CMD_SL_CODE — "get" → current link code; "getkey" → the link key that proves
// who may connect from outside; "set:XXXXXXXX" → validate, persist the code to
// /data/suite_link_code.txt and re-advertise under the new topics (sl_thread
// picks up g_sl_reload a few seconds later); "rekey:CODE:KEY" → both at once,
// closing links opened with the old key. Only reachable from the home network or an
// already authenticated connection.
static void handle_sl_code(client_session_t *session, const char *arg) {
    if (!arg || !*arg || !strcmp(arg, "get")) {
        const char *c = sl_get_code();
        send_ok(session->sock, c && *c ? c : "none");
        return;
    }
    if (!strcmp(arg, "getkey")) {
        const char *k = sl_get_key();
        send_ok(session->sock, k && *k ? k : "none");
        return;
    }
    if (!strncmp(arg, "set:", 4)) {
        if (sl_set_code(arg + 4) == 0) {
            char m[64];
            snprintf(m, sizeof(m), "link code set to %s", sl_get_code());
            send_ok(session->sock, m);
        } else {
            send_error(session->sock,
                "invalid code - need 8 chars: A-Z (no I/O), 2-9");
        }
        return;
    }
    if (!strncmp(arg, "rekey:", 6)) {
        if (sl_set_link(arg + 6) == 0) send_ok(session->sock, "link changed");
        else send_error(session->sock, "invalid link - need CODE:KEY");
        return;
    }
    send_error(session->sock, "usage: get | set:XXXXXXXX | rekey:CODE:KEY");
}

// One command, from any client: a TCP session or the web menu.
static void dispatch_command(client_session_t *session, uint8_t cmd,
                             uint8_t *data, uint32_t data_len) {
    // Console queries go through Sony services and kernel calls. Running
    // them side by side has frozen the whole process beyond recovery (not
    // even SIGKILL lands), so they take turns, whichever client asks —
    // several apps, the web menu, or both. Their replies are small, so a
    // slow client cannot sit on the lock.
    static pthread_mutex_t query_lock = PTHREAD_MUTEX_INITIALIZER;
    int is_query = cmd == CMD_GET_SYSTEM_INFO || cmd == CMD_GET_HW_INFO ||
                   cmd == CMD_GET_TEMPS || cmd == CMD_GET_RUNNING_APPS ||
                   cmd == CMD_GET_POWER_INFO || cmd == CMD_GET_EXTENDED_INFO ||
                   cmd == CMD_GET_CPU_USAGE || cmd == CMD_GET_MEMORY_INFO ||
                   cmd == CMD_GET_MODULE_LIST || cmd == CMD_PROC_LIST ||
                   cmd == CMD_APP_LIST_V2 ||
                   // a new or removed controller too, but never its input
                   (cmd == CMD_VPAD && data && data[0] != 's');
    if (is_query) pthread_mutex_lock(&query_lock);

    // Handle command
    switch (cmd) {
        case CMD_PING:
            handle_ping(session);
            break;
        case CMD_LIST_STORAGE:
            handle_list_storage(session);
            break;
        case CMD_LIST_DIR:
            if (data) {
                handle_list_dir(session, (const char *)data);
            }
            break;
        case CMD_CREATE_DIR:
            if (data) {
                handle_create_dir(session, (const char *)data);
            }
            break;
        case CMD_DELETE_FILE:
            if (data) {
                handle_delete_file(session, (const char *)data);
            }
            break;
        case CMD_DELETE_DIR:
            if (data) {
                handle_delete_dir(session, (const char *)data);
            }
            break;
        case CMD_RENAME:
            if (data) {
                handle_rename(session, data, data_len);
            }
            break;
        case CMD_COPY_FILE:
            if (data) {
                handle_copy_file(session, data, data_len);
            }
            break;
        case CMD_MOVE_FILE:
            if (data) {
                handle_move_file(session, data, data_len);
            }
            break;
        case CMD_CHMOD:
            if (data) {
                handle_chmod(session, data, data_len);
            }
            break;
        case CMD_START_UPLOAD:
            if (data) {
                handle_start_upload(session, data, data_len);
            }
            break;
        case CMD_UPLOAD_CHUNK:
            if (data) {
                handle_upload_chunk(session, data, data_len);
            }
            break;
        case CMD_END_UPLOAD:
            handle_end_upload(session);
            break;
        case CMD_DOWNLOAD_FILE:
            if (data) {
                handle_download_file(session, (const char *)data);
            }
            break;
        case CMD_GET_FILE_INFO:
            if (data) {
                handle_get_file_info(session, (const char *)data);
            }
            break;
        case CMD_GET_SYSTEM_INFO:
            handle_get_system_info(session);
            break;
        case CMD_VERIFY_FILE:
            if (data) {
                handle_verify_file(session, (const char *)data);
            }
            break;
        case CMD_MOUNT_GAMES:
            handle_mount_games(session);
            break;
        case CMD_MOUNT_GAME:
            if (data) handle_mount_game(session, (const char *)data);
            else send_error(session->sock, "Usage: title_id");
            break;
        case CMD_GET_HW_INFO:
            handle_get_hw_info(session);
            break;
        case CMD_GET_TEMPS:
            handle_get_temps(session);
            break;
        case CMD_GET_GAME_LIST:
            handle_get_game_list(session);
            break;
        case CMD_UNMOUNT_GAME:
            if (data) {
                handle_unmount_game(session, (const char *)data);
            } else {
                send_error(session->sock, "No title ID provided");
            }
            break;
        case CMD_UNMOUNT_ALL:
            handle_unmount_all(session);
            break;
        case CMD_GET_GAME_ICON:
            if (data) {
                handle_get_game_icon(session, (const char *)data);
            } else {
                send_error(session->sock, "No title ID provided");
            }
            break;
        case CMD_GET_GAME_DETAILS:
            if (data) {
                handle_get_game_details(session, (const char *)data);
            } else {
                send_error(session->sock, "No title ID provided");
            }
            break;
        case CMD_GET_GAME_PIC:
            if (data) {
                handle_get_game_pic(session, (const char *)data);
            } else {
                send_error(session->sock, "No request data provided");
            }
            break;
        case CMD_TROPHY_LIST:
            handle_trophy_list(session);
            break;
        case CMD_TROPHY_ICON:
            if (data) handle_trophy_icon(session, (const char *)data);
            else send_error(session->sock, "Usage: NPWR|file.png");
            break;
        case CMD_TROPHY_UNLOCK:
            if (data) handle_trophy_unlock(session, (const char *)data);
            else send_error(session->sock, "Usage: unlock:<id|all> | lock:<id>");
            break;
        case CMD_TROPHY_BACKUP:
            if (data) handle_trophy_backup(session, (const char *)data);
            else send_error(session->sock, "Usage: snap|list|restore");
            break;
        case CMD_TROPHY_PS4:
            if (data) handle_trophy_ps4(session, (const char *)data);
            else send_error(session->sock, "Usage: list|unlock:<id>");
            break;
        case CMD_VPAD:
            if (data) handle_vpad(session, (const char *)data);
            else send_error(session->sock, "Usage: add|s|del|list");
            break;
        case CMD_TROPHY_DATE:
            if (data) handle_trophy_date(session, (const char *)data);
            else send_error(session->sock, "Usage: <npwr>:<uid>:<id>=<unix>,...");
            break;
        case CMD_LIST_SAVES:
            handle_list_saves(session);
            break;
        case CMD_SAVE_SCAN:
            handle_save_scan(session);
            break;
        case CMD_SAVE_MOUNT:
            if (data) {
                handle_save_mount(session, (const char *)data);
            } else {
                send_error(session->sock, "No save path provided");
            }
            break;
        case CMD_SAVE_UNMOUNT:
            handle_save_unmount(session, (const char *)data);
            break;
        case CMD_SAVE_MOUNT_STATUS:
            handle_save_mount_status(session);
            break;
        case CMD_SAVE_DELETE:
            if (data) {
                handle_save_delete(session, (const char *)data);
            } else {
                send_error(session->sock, "No save path provided");
            }
            break;
        case CMD_SAVE_ICON:
            if (data) {
                handle_save_icon(session, (const char *)data);
            } else {
                send_error(session->sock, "No save path provided");
            }
            break;
        case CMD_PROC_LIST:
            handle_proc_list(session);
            break;
        case CMD_RESTART_UI:
            handle_restart_ui(session);
            break;
        case CMD_REPAIR_REG:
            if (data) handle_repair_registration(session, (const char *)data);
            else send_error(session->sock, "Usage: repair:<title_id|all>");
            break;
        case CMD_SELF_UPDATE:
            if (data) {
                handle_self_update(session, (const char *)data);
            } else {
                send_error(session->sock, "No ELF path or URL provided");
            }
            break;
        case CMD_MEM_READ:
            if (data) handle_mem_read(session, (const char *)data);
            else send_error(session->sock, "Usage: pid|addr|len");
            break;
        case CMD_MEM_WRITE:
            if (data) handle_mem_write(session, (const char *)data);
            else send_error(session->sock, "Usage: pid|addr|hexdata");
            break;
        case CMD_MEM_REGIONS:
            if (data) handle_mem_regions(session, (const char *)data);
            else send_error(session->sock, "Usage: pid");
            break;
        case CMD_MEM_SEARCH:
            if (data) handle_mem_search(session, (const char *)data);
            else send_error(session->sock, "Usage: pid|start|end|hexpattern");
            break;
        case CMD_KLOG_READ:
            handle_klog_read(session, data ? (const char *)data : "");
            break;
        case CMD_APP_LIST_V2:
            handle_app_list_v2(session);
            break;
        case CMD_APP_SUSPEND:
            if (data) handle_app_suspend(session, (const char *)data);
            else send_error(session->sock, "Usage: app_id");
            break;
        case CMD_APP_RESUME:
            if (data) handle_app_resume(session, (const char *)data);
            else send_error(session->sock, "Usage: app_id");
            break;
        case CMD_APP_KILL:
            if (data) handle_app_kill(session, (const char *)data);
            else send_error(session->sock, "Usage: app_id");
            break;
        case CMD_APP_COREDUMP:
            if (data) handle_app_coredump(session, (const char *)data);
            else send_error(session->sock, "Usage: app_id");
            break;
        case CMD_NET_INFO:
            handle_net_info(session);
            break;
        case CMD_NET_SPEEDTEST:
            handle_net_speedtest(session);
            break;
        case CMD_POWER_ACTION:
            if (data) handle_power_action(session, (const char *)data);
            else send_error(session->sock, "Usage: reboot|shutdown");
            break;
        case CMD_USB_LIST:
            handle_usb_list(session);
            break;
        case CMD_PAD_INFO:
            handle_pad_info(session);
            break;
        case CMD_SCREENSHOT:
            send_error(session->sock, "screenshot capture unsupported");
            break;
        case CMD_NOTIFY:
            if (data) handle_notify(session, (const char *)data);
            else send_error(session->sock, "No message provided");
            break;
        case CMD_PAD_ACTION:
            if (data) handle_pad_action(session, (const char *)data);
            else send_error(session->sock, "Usage: lightbar|r,g,b | vibrate|l,s");
            break;
        case CMD_ICC_CONTROL:
            if (data) handle_icc_control(session, (const char *)data);
            else send_error(session->sock, "Usage: led|n buzzer|n buzzervol|n buzzermute|n ledcolor|b,w,o");
            break;
        case CMD_SL_CODE: {
            char a[64];             // the longest is "rekey:CODE:KEY", 31 chars
            int an = data_len < (int)sizeof(a) - 1 ? (int)data_len : (int)sizeof(a) - 1;
            if (data && an > 0) memcpy(a, data, an);
            a[an > 0 ? an : 0] = 0;
            handle_sl_code(session, a);
            break;
        }
        case CMD_REMOTEPLAY:
            handle_remoteplay(session, data ? (const char *)data : "status");
            break;
        case CMD_PFS_TEST:
            if (data) handle_pfs_test(session, (const char *)data);
            else send_error(session->sock, "Usage: pkgpath");
            break;
        case CMD_LAUNCH_GAME:
            if (data) {
                handle_launch_game(session, (const char *)data);
            } else {
                send_error(session->sock, "No title ID provided");
            }
            break;
        case CMD_LIST_SCREENSHOTS:
            handle_list_screenshots(session);
            break;
        case CMD_DELETE_SCREENSHOT:
            if (data) {
                handle_delete_screenshot(session, (const char *)data);
            } else {
                send_error(session->sock, "No path provided");
            }
            break;
        case CMD_GET_EXTENDED_INFO:
            handle_get_extended_info(session);
            break;
        case CMD_GET_CPU_USAGE:
            handle_get_cpu_usage(session);
            break;
        case CMD_GET_MEMORY_INFO:
            handle_get_memory_info(session);
            break;
        case CMD_GET_MODULE_LIST:
            handle_get_module_list(session);
            break;
        case CMD_GET_POWER_INFO:
            handle_get_power_info(session);
            break;
        case CMD_GET_RUNNING_APPS:
            handle_get_running_apps(session);
            break;
        case CMD_KILL_APP:
            if (data) {
                handle_kill_app(session, (const char *)data);
            }
            break;
        case CMD_LAUNCH_BROWSER:
            if (data) {
                handle_launch_browser(session, (const char *)data);
            }
            break;
        case CMD_SHELL_OPEN:
            handle_shell_open(session);
            break;
        case CMD_SHELL_EXEC:
            if (data) {
                handle_shell_exec(session, (const char *)data);
            }
            break;
        case CMD_SHELL_INTERRUPT:
            handle_shell_interrupt(session);
            break;
        case CMD_SHELL_CLOSE:
            handle_shell_close(session);
            break;
        case CMD_INDEX_START:
            if (data) {
                handle_index_start(session, (const char *)data);
            }
            break;
        case CMD_INDEX_STATUS:
            handle_index_status(session);
            break;
        case CMD_SEARCH_INDEX:
            if (data) {
                handle_search_index(session, (const char *)data);
            }
            break;
        case CMD_INDEX_CANCEL:
            send_error(session->sock, "Index cancel not implemented yet");
            break;
        
        // ============================================================
        // New features
        // ============================================================
        case CMD_PKG_INSTALL:
            if (data) {
                handle_pkg_install(session->sock, (const char *)data);
            } else {
                send_error(session->sock, "PKG path required");
            }
            break;
        case CMD_PKG_INSTALL_STATUS:
            handle_pkg_install_status(session->sock);
            break;
        case CMD_FAN_GET_THRESHOLD:
            handle_fan_get_threshold(session->sock);
            break;
        case CMD_FAN_SET_THRESHOLD:
            if (data && data_len >= 1) {
                int temp = (int)data[0];
                handle_fan_set_threshold(session->sock, temp);
            } else {
                send_error(session->sock, "Temperature value required");
            }
            break;
        
        case CMD_FAN_RESTORE_DEFAULT:
            handle_fan_restore_default(session->sock);
            break;
        
        case CMD_SHUTDOWN:
            // SECURITY: only the console itself (localhost) may kill the
            // server. Reject everyone else - they just get an error.
            if (!is_local_connection(session->sock)) {
                send_error(session->sock, "SHUTDOWN only allowed from localhost");
                break;
            }
            send_ok(session->sock, "Shutting down");
            for (int i = 0; i < VPAD_MAX; i++) vpad_remove_slot(i);
            payload_restore_privileges();  // clean restore of jail/root dirs
            close(session->sock);
            if (session->upload_fd >= 0) {
                close(session->upload_fd);
                if (session->file_mutex) {
                    release_file_mutex(session->upload_path);
                }
            }
            free(session->dl_buf);
            free(session);
            exit(0);
        default:
            send_error(session->sock, "Unknown command");
            break;
    }
    if (is_query) {
        pthread_mutex_unlock(&query_lock);
        dbg_kv("end=", cmd);
    }
}

void *client_thread(void *arg) {
    client_session_t *session = (client_session_t *)arg;
    // The first bytes decide how this connection is spoken to: the sealed
    // channel (from anywhere), or plain commands (home network only).
    uint8_t header[5];
    ssize_t n = recv(session->sock, header, 5, MSG_WAITALL);
    bool have_header = (n == 5);
    if (have_header && !memcmp(header, "\xF5SL2\xE1", 5)) {
        sl_gate_run(session->sock, header[4]);
        have_header = false;
    } else if (have_header && session->remote) {
        send_error(session->sock,
                   "Link key required - connect through Suite Link");
        shutdown(session->sock, SHUT_WR);
        uint8_t skip[256];
        while (recv(session->sock, skip, sizeof(skip), 0) > 0) {}
        have_header = false;
    }

    // +1: the buffer is reused across commands and handlers treat `data` as a
    // C string — without a terminator, strlen() reads a stale byte from the
    // previous command (visible as a garbage char appended to notifications).
    uint32_t cmd_cap = session->cmd_cap ? session->cmd_cap : BUFFER_SIZE;
    uint8_t *buffer = have_header ? malloc(cmd_cap + 1) : NULL;

    if (!buffer) {
        close(session->sock);
        free(session);
        __sync_fetch_and_sub(&g_active_sessions, 1);
        return NULL;
    }

    // Initialize upload_fd to -1 (not open)
    session->upload_fd = -1;
    session->upload_aborted = false;

    // No socket timeout - connection stays open indefinitely until client disconnects

    while (have_header) {
        uint8_t cmd = header[0];
        uint32_t data_len;
        memcpy(&data_len, header + 1, 4);
        if (cmd != CMD_VPAD) dbg_kv("cmd=", cmd);   // controller input streams
        
        // Read data if present
        uint8_t *data = NULL;
        if (data_len > 0) {
            if (data_len > cmd_cap) {
                send_error(session->sock, "Data too large");
                break;
            }
            data = buffer;
            ssize_t received = 0;
            while (received < data_len) {
                n = recv(session->sock, data + received, data_len - received, 0);
                if (n <= 0) {
                    break;
                }
                received += n;
            }
            if (received != data_len) {
                break;
            }
            data[data_len] = 0;
        }
        
        dispatch_command(session, cmd, data, data_len);

        // Read the next command header (5 bytes: 1 cmd + 4 data_len)
        have_header = recv(session->sock, header, 5, MSG_WAITALL) == 5;
    }

    vpad_release_owner(session);    // its players leave with it
    free(buffer);
    // A failed chunk write hard-closes the socket (upload_aborted) and marks
    // ownership of the shared progress socket gone - clean it up here.
    if (session->sock >= 0) {
        progress_socket_clear(session->sock);
        close(session->sock);
    }
    if (session->upload_fd >= 0) {
        close(session->upload_fd);
        if (session->file_mutex) {
            release_file_mutex(session->upload_path);
        }
    }
    free(session->dl_buf);
    free(session);
    __sync_fetch_and_sub(&g_active_sessions, 1);
    return NULL;
}

// ============================================================================
// SELF-ELEVATION (the official ps5-payload-elfldr pattern, elfldr.c:411-433)
//
// Our payload runs as an un-privileged process spawned by the loader. Sce
// service IPC (AppInstUtil/UserService/LncUtil) is only answered for
// elevated processes — without elevation those calls block forever (seen as
// "Mount Games: No response" / "Unmount hangs"). The SDK exposes the exact
// kernel primitives the official elfldr uses to raise privileges, linked
// statically from crt1.o (no extra -l flags, loader-compatible):
//
//   kernel_get_root_vnode / kernel_set_proc_rootdir / kernel_set_proc_jaildir
//   kernel_set_ucred_uid   / kernel_set_ucred_caps
//
// We keep a backup of the original jaildir/rootdir and restore them when the
// payload shuts down (CMD_SHUTDOWN) so the console stays clean.
// ============================================================================
// Note: <ps5/kernel.h> already included at top of file

static intptr_t g_orig_jaildir = 0;
static intptr_t g_orig_rootdir = 0;
static int      g_elevated     = 0;

// Primary LAN IPv4 in network order, or 0 — needed early for the
// specific-address escape binds (before the slower getifaddrs path in main).
static uint32_t lan_ip4(void) {
    struct ifaddrs *ifa0 = NULL, *ifa;
    if (getifaddrs(&ifa0) != 0) return 0;
    uint32_t ip = 0;
    for (ifa = ifa0; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        uint32_t a = ((struct sockaddr_in *)ifa->ifa_addr)->sin_addr.s_addr;
        if ((ntohl(a) >> 24) == 127) continue;
        ip = a;
        break;
    }
    freeifaddrs(ifa0);
    return ip;
}

// Is this peer on the home network? Only those may speak the plain protocol:
// private and link-local ranges, or the same small subnet as the console.
static bool peer_is_home(const struct sockaddr_storage *ss) {
    const struct sockaddr_in *p4 = (const struct sockaddr_in *)ss;
    const struct sockaddr_in6 *p6 = (const struct sockaddr_in6 *)ss;
    uint32_t a4 = 0;
    if (ss->ss_family == AF_INET) {
        a4 = ntohl(p4->sin_addr.s_addr);
        if ((a4 >> 24) == 127 || (a4 >> 24) == 10 ||
            (a4 >> 20) == 0xac1 || (a4 >> 16) == 0xc0a8 ||
            (a4 >> 16) == 0xa9fe) return true;
    } else if (ss->ss_family == AF_INET6) {
        const uint8_t *b = p6->sin6_addr.s6_addr;
        static const uint8_t loop[16] = { [15] = 1 };
        if (!memcmp(b, loop, 16) || (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) ||
            (b[0] & 0xfe) == 0xfc) return true;
    } else {
        return false;
    }

    struct ifaddrs *ifa0 = NULL, *ifa;
    if (getifaddrs(&ifa0) != 0) return false;
    bool home = false;
    for (ifa = ifa0; ifa && !home; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || !ifa->ifa_netmask ||
            ifa->ifa_addr->sa_family != ss->ss_family) continue;
        if (ss->ss_family == AF_INET) {
            uint32_t mine = ntohl(((struct sockaddr_in *)ifa->ifa_addr)->sin_addr.s_addr);
            uint32_t mask = ntohl(((struct sockaddr_in *)ifa->ifa_netmask)->sin_addr.s_addr);
            home = mask >= 0xffffff00u && (mine & mask) == (a4 & mask);
        } else {
            const uint8_t *mine = ((struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr.s6_addr;
            const uint8_t *mask = ((struct sockaddr_in6 *)ifa->ifa_netmask)->sin6_addr.s6_addr;
            static const uint8_t full[8] = { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
            home = !memcmp(mask, full, 8);          // /64 or longer only
            for (int i = 0; home && i < 16; i++)
                home = !((mine[i] ^ p6->sin6_addr.s6_addr[i]) & mask[i]);
        }
    }
    freeifaddrs(ifa0);
    return home;
}

// Does anything listen there? A frozen listener still accepts, or leaves the
// connection pending; only a free port refuses it.
static bool port_taken(uint32_t ip, int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return true;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port = htons(port);
    bool taken = true;
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        int err = errno;
        if (err == EINPROGRESS) {
            struct pollfd p = { s, POLLOUT, 0 };
            socklen_t el = sizeof(err);
            err = 0;
            if (poll(&p, 1, 200) > 0)
                getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el);
        }
        taken = (err != ECONNREFUSED);
    }
    close(s);
    return taken;
}

// One socket + bind (+listen) attempt on (ip,port). Returns fd or -1.
static int sock_bind_once(int type, uint32_t ip, int port, int backlog) {
    int s = socket(AF_INET, type, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (type == SOCK_STREAM) {
        int np = 1;
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
        int big = 16 * 1024 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port = htons(port);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        (backlog > 0 && listen(s, backlog) != 0)) {
        close(s);
        return -1;
    }
    return s;
}

// FIXED-PORT binder — never wanders to another port number.
// A frozen sibling (SIGKILL pending in uninterruptible kernel sleep) keeps
// its sockets bound forever, so a plain wildcard rebind can fail despite the
// old instance being dead. FreeBSD lets a MORE-SPECIFIC bind coexist with a
// wildcard listener, so the escape order is: wildcard → {LAN-IP, loopback}
// specific pair → wildcard once more (covers the inverse case, a zombie that
// itself bound specifically). One of the two address families is always free
// unless TWO frozen instances exist — handled by the caller's retry loop.
// Returns fd count written to fds[] (0 = still held).
static int bind_fixed(int type, int port, uint32_t lan_ip, int backlog,
                      int fds[2], FILE *log, const char *tag) {
    int s = sock_bind_once(type, htonl(INADDR_ANY), port, backlog);
    if (s >= 0) {
        fds[0] = s;
        if (log) { fprintf(log, "%s: bound *:%d\n", tag, port); fflush(log); }
        return 1;
    }
    int n = 0;
    if (lan_ip) {
        s = sock_bind_once(type, lan_ip, port, backlog);
        if (s >= 0) fds[n++] = s;
    }
    s = sock_bind_once(type, htonl(INADDR_LOOPBACK), port, backlog);
    if (s >= 0) fds[n++] = s;
    if (n > 0 && (!lan_ip || n == 2)) {
        if (log) { fprintf(log, "%s: bound specific :%d (%d addrs)\n", tag, port, n); fflush(log); }
        return n;
    }
    while (n > 0) close(fds[--n]);      // half a port: the other half would hang
    s = sock_bind_once(type, htonl(INADDR_ANY), port, backlog);
    if (s >= 0) {
        fds[0] = s;
        if (log) { fprintf(log, "%s: bound *:%d (post-escape)\n", tag, port); fflush(log); }
        return 1;
    }
    if (log) { fprintf(log, "%s: port %d still held\n", tag, port); fflush(log); }
    return 0;
}

// ---------- single instance ----------
// An older copy of this payload is retired before we bind. A healthy one is
// asked to leave: only our own protocol answers PING with PONG, so no other
// payload is ever touched. Copies that stay behind are killed by name (the
// loader calls every payload "payload.elf", so each copy renames its main
// thread), and so is the one in the PID file. A copy frozen inside the kernel
// cannot die; bind_fixed works around its port.
#define PID_FILE "/data/ps5_suite.pid"
#define SUITE_PROC_NAME "ps5suite.elf"

static long boot_time(void) {
    struct timeval tv;
    size_t len = sizeof(tv);
    int mib[2] = { CTL_KERN, KERN_BOOTTIME };
    return sysctl(mib, 2, &tv, &len, NULL, 0) == 0 ? (long)tv.tv_sec : 0;
}

// Who ran before us since the console started? Read it, then record ourselves
// (in that order — writing first would erase the answer).
static pid_t claim_pid_file(void) {
    int prev = 0;
    long boot = 0, now = boot_time();
    FILE *f = fopen(PID_FILE, "r");
    if (f) {
        if (fscanf(f, "%d %ld", &prev, &boot) != 2) prev = 0;
        fclose(f);
    }
    // a PID from before a reboot could belong to anything by now
    if (!now || labs(now - boot) > 60) prev = 0;
    f = fopen(PID_FILE, "w");
    if (f) { fprintf(f, "%d %ld\n", (int)getpid(), now); fclose(f); }
    return prev > 0 && prev != (int)getpid() ? (pid_t)prev : 0;
}

static int wait_fd(int fd, short events, int ms) {
    struct pollfd p = { fd, events, 0 };
    return poll(&p, 1, ms) > 0;
}

// Bounded at every step: a frozen listener must never stall startup.
static void ask_to_leave(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return;
    int np = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &np, sizeof(np));
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    struct sockaddr_in lo;
    memset(&lo, 0, sizeof(lo));
    lo.sin_family = AF_INET;
    lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    lo.sin_port = htons(port);
    int ok = connect(s, (struct sockaddr *)&lo, sizeof(lo)) == 0;
    if (!ok && errno == EINPROGRESS && wait_fd(s, POLLOUT, 300)) {
        int err = 0;
        socklen_t el = sizeof(err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el);
        ok = (err == 0);
    }
    uint8_t cmd[5] = { CMD_PING, 0, 0, 0, 0 }, re[9];
    int got = 0;
    if (ok && send(s, cmd, 5, 0) == 5) {
        while (got < (int)sizeof(re) && wait_fd(s, POLLIN, 300)) {
            int r = recv(s, re + got, sizeof(re) - got, 0);
            if (r <= 0) break;
            got += r;
        }
    }
    if (got == (int)sizeof(re) && re[0] == RESP_OK && !memcmp(re + 5, "PONG", 4)) {
        cmd[0] = CMD_SHUTDOWN;
        if (send(s, cmd, 5, 0) == 5 && wait_fd(s, POLLIN, 500))
            (void)recv(s, re, sizeof(re), 0);
    }
    close(s);
}

// A process with children is tracing or running something; killing it would
// take them along (a traced process dies with its tracer).
static int has_children(const char *procs, size_t size, pid_t pid) {
    for (const char *p = procs; p + sizeof(int) <= procs + size; ) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_ppid == pid) return 1;
    }
    return 0;
}

static void retire_old_instances(pid_t prev) {
    for (int port = SERVER_PORT; port <= SERVER_PORT + 30; port++)
        ask_to_leave(port);
    struct timespec ts = { 0, 500 * 1000 * 1000 };
    nanosleep(&ts, NULL);                    // let it go and release its ports

    int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC };
    size_t size = 0;
    if (sysctl(mib, 3, NULL, &size, NULL, 0) != 0 || size == 0) return;
    size += size / 8;
    char *buf = malloc(size);
    if (!buf) return;
    if (sysctl(mib, 3, buf, &size, NULL, 0) == 0) {
        for (char *p = buf; p + sizeof(int) <= buf + size; ) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            p += ki->ki_structsize;
            // on PS5 the rename shows as the process name too
            int named = !strcmp(ki->ki_comm, SUITE_PROC_NAME);
            if (ki->ki_pid == getpid() ||
                (!named && strncmp(ki->ki_comm, "payload", 7)))
                continue;
            if (ki->ki_pid == prev ||
                (named && !has_children(buf, size, ki->ki_pid))) {
                kill(ki->ki_pid, SIGKILL);
                nanosleep(&ts, NULL);
            }
        }
    }
    free(buf);
}

static void payload_self_elevate(void) {
    pid_t me = getpid();

    // Backup the current jail/root dirs for a clean restore on shutdown
    g_orig_jaildir = kernel_get_proc_jaildir(me);
    g_orig_rootdir = kernel_get_proc_rootdir(me);

    intptr_t rootvnode = kernel_get_root_vnode();
    if (!rootvnode) {
        send_notification("Elevation: root vnode unavailable (loader limits)");
        return;
    }

    // The exact elfldr_raise_privileges recipe:
    static const uint8_t caps_all[16] = {
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff
    };

    if (kernel_set_proc_rootdir(me, rootvnode) != 0 ||
        kernel_set_proc_jaildir(me, 0)        != 0 ||
        kernel_set_ucred_uid(me, 0)           != 0 ||
        kernel_set_ucred_caps(me, caps_all)   != 0) {
        send_notification("Elevation failed — Sce services may be limited");
        return;
    }

    // ShellCore authid — THE key unlock: Sce service IPC (AppInstUtil,
    // LncUtil, UserService) is only answered for ShellCore-level callers.
    // With any other authid those calls block forever inside the kernel
    // (the "payload wedged" bug). Same value EchoStretch's ps5-app-dumper
    // uses for launches.
    kernel_set_ucred_authid(me, 0x4801000000000013ULL);

    g_elevated = 1;
}

static void payload_restore_privileges(void) {
    if (!g_elevated) return;
    pid_t me = getpid();
    if (g_orig_rootdir) kernel_set_proc_rootdir(me, g_orig_rootdir);
    if (g_orig_jaildir) kernel_set_proc_jaildir(me, g_orig_jaildir);
    g_elevated = 0;
}

// UDP auto-discovery responder. The client broadcasts "PS5SUITE_DISCOVER" to
// the subnet broadcast address; we answer "PS5SUITE|<bound_port>|v7.0.0" from
// our real IP so the client can connect without typing an address.
// The discovery responder binds its UDP socket to the SAME port number as our
// TCP listener (g_bound_port, normally 9113). UDP and TCP port
// spaces are independent — this responder uses the same number.
static void *discovery_thread(void *arg) {
    (void)arg;
    FILE *dl = fopen("/data/ps5_suite_discovery.log", "w");
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        if (dl) { fprintf(dl, "socket failed errno=%d\n", errno); fclose(dl); }
        return NULL;
    }
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));

    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = INADDR_ANY;
    a.sin_port = htons(g_bound_port);
    if (bind(sock, (struct sockaddr*)&a, sizeof(a)) < 0) {
        // A frozen sibling holds *:port. A specific-address bind wouldn't
        // receive broadcast probes, so co-bind with REUSEPORT — the dead
        // holder can't answer, we still reply to most probes.
        setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
        if (bind(sock, (struct sockaddr*)&a, sizeof(a)) < 0) {
            if (dl) { fprintf(dl, "bind failed errno=%d port=%d\n", errno, g_bound_port); fclose(dl); }
            close(sock);
            return NULL;
        }
        if (dl) { fprintf(dl, "co-bound :%d via REUSEPORT (stale holder)\n", g_bound_port); fflush(dl); }
    }
    if (dl) { fprintf(dl, "listening on %d\n", g_bound_port); fflush(dl); }

    char buf[256];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(sock, buf, sizeof(buf) - 1, 0,
                             (struct sockaddr*)&from, &fl);
        if (n <= 0) continue;
        buf[n] = 0;
        if (dl) { fprintf(dl, "rx %zd bytes: %.20s\n", n, buf); fflush(dl); }
        if (strncmp(buf, "PS5SUITE_DISCOVER", 17) != 0) continue;
        char resp[96];
        int rl = snprintf(resp, sizeof(resp), "PS5SUITE|%d|v" SUITE_VERSION, g_bound_port);
        sendto(sock, resp, rl, 0, (struct sockaddr*)&from, fl);
    }
    return NULL;
}

#include "suite_link.c"

int main() {
    // A write to a closed descriptor must return an error, not kill the
    // process: a half-killed payload holds its ports until the console reboots.
    signal(SIGPIPE, SIG_IGN);
    // Elevate BEFORE anything else (elfldr does the same before spawning).
    // NOTE: before this the process is JAILED — /data is not visible, so the
    // boot log can only be opened after elevation.
    payload_self_elevate();
    // how later copies recognise this one (see retire_old_instances)
    syscall(SYS_thr_set_name, (long)-1, SUITE_PROC_NAME);

    pid_t prev_instance = claim_pid_file();

    // Boot log — survives crashes, readable via FTP afterwards
    FILE *blog = fopen("/data/ps5_suite_boot.log", "w");
    if (blog) { fputs("main: elevated ok\n", blog); fflush(blog); }
    dbg_init();
    wdg_install_handler();   // a crash anywhere leaves its place in the trace

    // Self-update handoff: the outgoing instance leaves UPDATE_MARKER when it
    // pushes a new ELF to the loader. A fresh marker means WE are the update.
    char update_prev[32] = "";
    {
        FILE *mf = fopen(UPDATE_MARKER, "r");
        if (mf) {
            char line[128];
            time_t ts = 0;
            while (fgets(line, sizeof(line), mf)) {
                if (!strncmp(line, "ts=", 3)) ts = (time_t)atoll(line + 3);
                else if (!strncmp(line, "prev=", 5)) sscanf(line + 5, "%31s", update_prev);
            }
            fclose(mf);
            unlink(UPDATE_MARKER);
            if (ts <= 0 || time(NULL) - ts > 120)
                update_prev[0] = '\0';   // stale marker — normal boot
        }
    }

    // Initialize worker threads for async disk I/O
    init_workers();
    if (blog) { fputs("main: workers ok\n", blog); fflush(blog); }
    
    // Initialize index system
    pthread_mutex_init(&g_index.mutex, NULL);
    g_index.entries = NULL;
    g_index.total_files = 0;
    g_index.total_dirs = 0;
    g_index.indexing = false;
    g_index.ready = false;
    
    // Single instance: retire the previous copy, then bind the FIXED port.
    retire_old_instances(prev_instance);
    pkg_helper_retire();

    int opt = 1;
    int no_sigpipe = 1;
    uint32_t lan4 = lan_ip4();
    int ls4[2] = { -1, -1 };
    int nls4 = 0;
    for (int attempt = 0; attempt < 40 && nls4 == 0; attempt++) {   // ~20s
        nls4 = bind_fixed(SOCK_STREAM, SERVER_PORT, lan4, 128, ls4, blog, "main");
        if (nls4 == 0) {
            struct timespec ts = { 0, 500 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
    }
    // Still held: a frozen copy, which only a console reboot removes. Rather
    // than demand one (it costs the jailbreak), take the next free port — the
    // apps scan 9113-9143.
    int port = SERVER_PORT;
    while (nls4 == 0 && ++port <= SERVER_PORT + 30) {
        if (port_taken(htonl(INADDR_LOOPBACK), port) ||
            (lan4 && port_taken(lan4, port))) continue;
        nls4 = bind_fixed(SOCK_STREAM, port, lan4, 128, ls4, blog, "main");
    }
    if (nls4 == 0) {
        if (blog) { fputs("main: no free port in 9113-9143\n", blog); fclose(blog); }
        send_notification("PS5 Suite: ports 9113-9143 stuck — reboot the console");
        return 1;
    }
    int server_sock = ls4[0];
    int server_sock2 = (nls4 > 1) ? ls4[1] : -1;
    g_bound_port = port;
    {
        FILE *pf = fopen("/data/ps5_suite_port.txt", "w");
        if (pf) { fprintf(pf, "%d\n", g_bound_port); fclose(pf); }
    }
    if (blog) { fputs("main: LISTENING ok\n", blog); fflush(blog); }

    // IPv6 listener on the same port — global-v6 clients (Suite Link remote)
    // reach the suite port directly, no NAT/forward needed.
    int server_sock6 = -1;
    {
        int s6 = socket(AF_INET6, SOCK_STREAM, 0);
        if (s6 >= 0) {
            int v6only = 1;
            setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
            setsockopt(s6, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
            struct sockaddr_in6 a6;
            memset(&a6, 0, sizeof(a6));
            a6.sin6_family = AF_INET6;
            a6.sin6_addr = in6addr_any;
            a6.sin6_port = htons(g_bound_port);
            if (bind(s6, (struct sockaddr*)&a6, sizeof(a6)) == 0 &&
                listen(s6, 128) == 0) {
                server_sock6 = s6;
            } else close(s6);
        }
    }

    // UDP discovery responder — client broadcasts "PS5SUITE_DISCOVER" and we
    // reply "PS5SUITE|<bound_port>" so it learns IP+port automatically.
    {
        pthread_t dt;
        pthread_attr_t dat;
        pthread_attr_init(&dat);
        pthread_attr_setdetachstate(&dat, PTHREAD_CREATE_DETACHED);
        pthread_create(&dt, &dat, discovery_thread, NULL);
        pthread_attr_destroy(&dat);
    }

    // Get IP address
    char ip_str[INET_ADDRSTRLEN] = "0.0.0.0";
    struct ifaddrs *ifaddr, *ifa;
    if (getifaddrs(&ifaddr) == 0) {
        for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == NULL) continue;
            if (ifa->ifa_addr->sa_family == AF_INET) {
                struct sockaddr_in *addr = (struct sockaddr_in *)ifa->ifa_addr;
                inet_ntop(AF_INET, &addr->sin_addr, ip_str, INET_ADDRSTRLEN);
                if (strcmp(ip_str, "127.0.0.1") != 0) {
                    break;
                }
            }
        }
        freeifaddrs(ifaddr);
    }
    
    int has_etahen = etahen_present();
    int has_kstuff_ng = !has_etahen ? kstuff_ng_present() : 0;
    if (blog) {
        fprintf(blog, "main: env etaHEN=%d kstuff-ng=%d\n", has_etahen, has_kstuff_ng);
        fflush(blog);
    }

    vpad_cleanup_stale();
    sbx_watcher_start();
    suite_link_start();
    if (update_prev[0])
        snprintf(g_startup_notif.msg, sizeof(g_startup_notif.msg),
                 "PS5 Suite updated: v%s → v" SUITE_VERSION, update_prev);
    else
        snprintf(g_startup_notif.msg, sizeof(g_startup_notif.msg),
                 "Welcome to PS5 Suite v" SUITE_VERSION);
    snprintf(g_startup_notif.sub, sizeof(g_startup_notif.sub),
             "Server ready — %s:%d", ip_str, g_bound_port);
    {
        pthread_t nt; pthread_attr_t na;
        pthread_attr_init(&na); pthread_attr_setdetachstate(&na, PTHREAD_CREATE_DETACHED);
        pthread_create(&nt, &na, startup_notif_thread, NULL);
        pthread_attr_destroy(&na);
    }
    web_ui_start();
    { FILE *sf = fopen("/data/ps5_suite_status.txt", "w");
      if (sf) {
          fprintf(sf, "READY port=%d etaHEN=%d kstuff-ng=%d\n",
                  g_bound_port, has_etahen, has_kstuff_ng);
          fclose(sf);
      }
    }

    while (1) {
        struct sockaddr_storage client_addr;
        socklen_t client_len = sizeof(client_addr);

        // wait on all listeners: primary v4 (+ loopback escape socket), v6
        struct pollfd pfds[3] = { { server_sock, POLLIN, 0 },
                                  { server_sock2 >= 0 ? server_sock2 : -1, POLLIN, 0 },
                                  { server_sock6 >= 0 ? server_sock6 : -1, POLLIN, 0 } };
        if (poll(pfds, 3, -1) < 0) continue;
        int ls = (pfds[0].revents & POLLIN) ? server_sock
               : (server_sock2 >= 0 && (pfds[1].revents & POLLIN)) ? server_sock2
               : (server_sock6 >= 0 && (pfds[2].revents & POLLIN)) ? server_sock6 : -1;
        if (ls < 0) continue;

        int client_sock = accept(ls, (struct sockaddr*)&client_addr, &client_len);
        if (client_sock < 0) {
            continue;
        }
        dbg_kv("accept fd=", (unsigned long)client_sock);
        
        // Aggressive TCP socket options for sustained high speed
        setsockopt(client_sock, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe));
        
        // Increase buffers to 16MB for maximum throughput
        int large_buf = 16 * 1024 * 1024;
        setsockopt(client_sock, SOL_SOCKET, SO_RCVBUF, &large_buf, sizeof(large_buf));
        setsockopt(client_sock, SOL_SOCKET, SO_SNDBUF, &large_buf, sizeof(large_buf));
        
        // TCP optimizations - TCP_NODELAY for immediate send
        int nodelay = 1;
        setsockopt(client_sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        
        // TCP_MAXSEG: only lower the MSS on WiFi networks (where PMTUD
        // problems are common); on wired gigabit jumbo frames are common and
        // forcing 1460 reduced throughput.
        // int maxseg = 1460;
        // setsockopt(client_sock, IPPROTO_TCP, TCP_MAXSEG, &maxseg, sizeof(maxseg));
        
        // NOTE: Removed TCP_NOPUSH - it was causing buffering delays!
        
        // CRITICAL: Unlimited timeout for files of ANY size
        // Keepalive will detect and close dead connections (~25s)
        // This allows 50GB+ files to upload without timeout issues
        struct timeval tv;
        tv.tv_sec = 0;  // 0 = unlimited timeout
        tv.tv_usec = 0;
        setsockopt(client_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(client_sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        
        // CRITICAL: Aggressive keepalive to prevent connection drops on large files
        int keepalive = 1;
        setsockopt(client_sock, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
        
        // Set keepalive parameters (FreeBSD/PS5)
        int keepidle = 10;   // Start keepalive after 10 seconds of idle
        int keepintvl = 5;   // Send keepalive every 5 seconds
        int keepcnt = 3;     // Drop connection after 3 failed keepalives
        setsockopt(client_sock, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
        setsockopt(client_sock, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
        setsockopt(client_sock, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
        
        client_session_t *session = malloc(sizeof(client_session_t));
        if (!session) {
            close(client_sock);
            continue;
        }
        
        memset(session, 0, sizeof(client_session_t));
        session->sock = client_sock;
        session->remote = !peer_is_home(&client_addr);
        if (session->remote) {
            // a stranger gets a few seconds to say who they are
            struct timeval hello_tv = { 10, 0 };
            setsockopt(client_sock, SOL_SOCKET, SO_RCVTIMEO, &hello_tv, sizeof(hello_tv));
        }

        // Reject connections beyond the session cap (client retries backoff)
        if (g_active_sessions >= MAX_CLIENT_SESSIONS) {
            const char *busy_msg = "Too many concurrent connections - retry shortly";
            uint8_t header[5];
            header[0] = RESP_ERROR;
            uint32_t mlen = (uint32_t)strlen(busy_msg) + 1;
            memcpy(header + 1, &mlen, 4);
            send_all(client_sock, header, 5);
            send_all(client_sock, busy_msg, mlen);
            usleep(50000);  // let the rejection reach the wire before closing
            close(client_sock);
            free(session);
            continue;
        }
        
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&attr, 1024 * 1024);

        if (pthread_create(&thread, &attr, client_thread, session) != 0) {
            close(client_sock);
            free(session);
        } else {
            __sync_fetch_and_add(&g_active_sessions, 1);
        }
        
        pthread_attr_destroy(&attr);
    }
    
    close(server_sock);
    return 0;
}
