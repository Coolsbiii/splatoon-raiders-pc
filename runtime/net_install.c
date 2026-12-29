// The optional network programs (net_install.h). A file with a pinned version is verified for exact size and SHA-256
// in a temporary file, flushed to disk, and atomically published only on match, so a cut, changed or replaced download
// never gets started. Addresses and hashes are fixed in the program on purpose: a setting for them would let a text
// file choose what runs.
#include "net_install.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#ifndef NET_INSTALL_TEST
#include <winhttp.h>
#endif
#define SEP "\\"
#define LIB_EXT ".dll"
#define STEAM_LIB "steam_api64.dll"
#define EOS_LIB "EOSSDK-Win64-Shipping.dll"
#else
#include <SDL3/SDL_misc.h>
#include <unistd.h>
#define SEP "/"
#ifdef __APPLE__
#define LIB_EXT ".dylib"
#define STEAM_LIB "libsteam_api.dylib"
#define EOS_LIB "libEOSSDK-Mac-Shipping.dylib"
#else
#define LIB_EXT ".so"
#define STEAM_LIB "libsteam_api.so"
#define EOS_LIB "libEOSSDK-Linux-Shipping.so"
#endif
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "platform/platform.h"

static const struct { const char *label, *folder, *program, *licence, *none; } fws[NET_FW_COUNT] = {
    [NET_FW_STEAM] = {"Steam Networking", "steam", "spr-steam-bridge" PLAT_EXE_SUFFIX,
                      "https://partner.steamgames.com/documentation/sdk_access_agreement",
                      "the Steam bridge is not installed"},
    [NET_FW_EOS] = {"Epic Online Services", "eos", "spr-eos-bridge" PLAT_EXE_SUFFIX,
                    "https://dev.epicgames.com/en-US/services/terms/agreements",
                    "the EOS bridge is not installed"},
    [NET_FW_DIRECT] = {"direct connections", "direct", "spr-direct-bridge" PLAT_EXE_SUFFIX, NULL,
                       "the direct connection's helper program is missing"},
};

typedef struct {
    int fw;
    const char *name, *missing, *wrong;
    const char *host, *at;   // the download is https://<host><at>; NULL: the player puts the file there
    uint32_t size;           // 0: not pinned, any non-empty version is taken
    uint8_t sha[32];
} NetFile;

#define NET_FILE(f, folder, file) .fw = f, .name = file, .missing = file " is missing in net/" folder, \
    .wrong = file " in net/" folder " is damaged or of another version"

// Every file here is needed. To offer a download, give host, at, size and sha together: without a size there is none.
// The server must answer with the file itself, because redirects are refused.
static const NetFile base_files[] = {
    {NET_FILE(NET_FW_STEAM, "steam", "spr-steam-bridge" PLAT_EXE_SUFFIX)},
    {NET_FILE(NET_FW_STEAM, "steam", STEAM_LIB)},
    {NET_FILE(NET_FW_STEAM, "steam", "steam_appid.txt")},
    {NET_FILE(NET_FW_EOS, "eos", "spr-eos-bridge" PLAT_EXE_SUFFIX)},
#if defined(_WIN32) && !defined(NET_INSTALL_TEST) && !defined(NET_INSTALL_UNPINNED)   // the tests use stand-ins
    // Epic's own signed library of SDK 1.20.1.3, unchanged, from the repository of the EOS plugin for Unity: Epic's site
    // gives the SDK out only after a login. It is a large file there (Git LFS), which this host serves directly.
    {NET_FILE(NET_FW_EOS, "eos", EOS_LIB), .host = "media.githubusercontent.com",
     .at = "/media/EOS-Contrib/eos_plugin_for_unity/5079d0ff3c5dafc463f53272f93504e054089702"
           "/Assets/Plugins/Windows/x64/EOSSDK-Win64-Shipping.dll",
     .size = 19922872,
     .sha = {0x83, 0x88, 0xbf, 0x14, 0xd8, 0x62, 0xea, 0xc5, 0x27, 0x26, 0x3d, 0x76, 0xa5, 0xfb, 0x14, 0x40,
             0x62, 0x62, 0x2b, 0x3c, 0x38, 0xb6, 0x04, 0x32, 0x86, 0xcc, 0xb7, 0x76, 0x7e, 0xd6, 0xaa, 0xf9}},
#else
    {NET_FILE(NET_FW_EOS, "eos", EOS_LIB)},
#endif
    {NET_FILE(NET_FW_EOS, "eos", "eos_config.ini")},
    {NET_FILE(NET_FW_DIRECT, "direct", "spr-direct-bridge" PLAT_EXE_SUFFIX)},
};
enum { FILES = sizeof base_files / sizeof *base_files };

static struct {
    int busy, cancel, fw;       // busy: the thread runs. All atomic.
    uint32_t got, all;          // bytes of this download
    int failed[NET_FW_COUNT];
    char why[160];              // written by the thread before failed is set
} N;

static int known(int fw) { return fw >= 0 && fw < NET_FW_COUNT; }

// ---- effective descriptors (production tables, or synthetic manifests under NET_INSTALL_TEST)

static NetFile effective_file(int i, int *synthetic) {
    NetFile f = base_files[i];
    if (synthetic) *synthetic = 0;
#ifdef NET_INSTALL_TEST
    const char *name = NULL;
    uint32_t size = 0;
    uint8_t sha[32] = {0};
    if (ni_test_manifest(&name, &size, sha) && name && size && !strcmp(f.name, name)) {
        f.host = "test.invalid";
        f.at = "/synthetic";
        f.size = size;
        memcpy(f.sha, sha, sizeof f.sha);
        if (synthetic) *synthetic = 1;
    }
#endif
    return f;
}

// ---- the folder & path guards

// The path of net (fw below 0), of fw's folder (name NULL) or of a file in it; 0 and an empty out when it does not fit.
static int place(char *out, size_t cap, int fw, const char *name) {
    char exe[PLAT_PATH_MAX];
    if (!cap) return 0;
    out[0] = 0;
    char *cut = plat_exe_path(exe, sizeof exe) ? plat_last_sep(exe) : NULL;
    if (!cut) return 0;
    *cut = 0;
    int n = fw < 0 ? snprintf(out, cap, "%s" SEP "net", exe)
                   : snprintf(out, cap, "%s" SEP "net" SEP "%s%s%s", exe, fws[fw].folder, name ? SEP : "",
                              name ? name : "");
    if (n > 0 && (size_t)n < cap) return 1;
    out[0] = 0;
    return 0;
}

// The bridge only starts from a fixed drive, so the menu must not call it installed elsewhere.
static int fixed_drive(const char *path) {
#ifdef _WIN32
    int letter = (path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z');
    wchar_t root[4] = {(wchar_t)path[0], L':', L'\\', 0};
    return letter && path[1] == ':' && GetDriveTypeW(root) == DRIVE_FIXED;
#else
    return path[0] == '/';
#endif
}

// Resolves parent junctions/symlinks on Windows via GetFinalPathNameByHandleW so a junction to a UNC share or
// removable drive cannot bypass fixed_drive().
static int resolved_fixed_file(const char *path) {
#ifdef _WIN32
    wchar_t wpath[PLAT_PATH_MAX], final[PLAT_PATH_MAX];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, PLAT_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(wpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD n = GetFinalPathNameByHandleW(h, final, PLAT_PATH_MAX, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (!n || n >= PLAT_PATH_MAX) return 0;
    // Normalized DOS paths start with \\?\X:\; UNC paths start with \\?\UNC\.
    if (n < 7 || wcsncmp(final, L"\\\\?\\", 4) != 0 || wcsncmp(final, L"\\\\?\\UNC\\", 8) == 0) return 0;
    wchar_t drv = final[4];
    int letter = (drv >= L'A' && drv <= L'Z') || (drv >= L'a' && drv <= L'z');
    if (!letter || final[5] != L':' || final[6] != L'\\') return 0;
    wchar_t root[4] = {drv, L':', L'\\', 0};
    return GetDriveTypeW(root) == DRIVE_FIXED;
#else
    return fixed_drive(path);
#endif
}

int net_install_path_valid(const char *p, const char **why) {
    if (why) *why = "";
    if (!p || !*p) {
        if (why) *why = "the helper override path is empty";
        return 0;
    }
#ifdef _WIN32
    size_t n = strlen(p);
    int full = n > 7 && fixed_drive(p) && (p[2] == '\\' || p[2] == '/') && !strchr(p + 2, ':') &&
               p[n - 4] == '.' && (p[n - 3] | 32) == 'e' && (p[n - 2] | 32) == 'x' && (p[n - 1] | 32) == 'e';
#else
    int full = p[0] == '/' && p[1] != '/';
#endif
    if (!full) {
        if (why) *why = "the helper override path must be the full path of a program on this computer";
        return 0;
    }
    if (plat_fs_kind(p) != PLAT_FS_FILE || plat_file_size(p) <= 0) {
        if (why) *why = "the helper program is not installed";
        return 0;
    }
#ifndef _WIN32
    if (access(p, X_OK) != 0) {
        if (why) *why = "the helper program is not executable";
        return 0;
    }
#endif
    if (!resolved_fixed_file(p)) {
        if (why) *why = "the helper override path must be the full path of a program on this computer";
        return 0;
    }
    return 1;
}

enum { FILE_MISSING, FILE_WRONG, FILE_OK };
typedef struct { PlatFileId id; uint8_t sha[32]; uint32_t size; int is; } Memo;

static int file_check(const char *path, const NetFile *f, Memo *memo) {
    int kind = plat_fs_kind(path);
    if (kind == PLAT_FS_MISSING) return FILE_MISSING;
    if (kind != PLAT_FS_FILE) return FILE_WRONG;   // a link too: it could lead anywhere
    if (!resolved_fixed_file(path)) return FILE_WRONG;
    int64_t size = plat_file_size(path);
    if (size <= 0) return FILE_WRONG;
#ifndef _WIN32
    if (!strcmp(f->name, fws[f->fw].program) && access(path, X_OK) != 0) return FILE_WRONG;
#endif
    if (!f->size) return FILE_OK;
    if (size != (int64_t)f->size) return FILE_WRONG;
    PlatFileId id = {0};
    if (memo) {
        PlatFile *h = plat_fs_open(path, 0, NULL);
        if (!h || !plat_file_id(h, &id)) memo = NULL;
        if (h) plat_file_close(h);
        if (memo && memo->size == f->size && !memcmp(memo->sha, f->sha, sizeof f->sha) &&
            !memcmp(&memo->id, &id, sizeof id))
            return memo->is;
    }
    uint64_t n = 0;
    uint8_t sha[32], *data = plat_file_read(path, &n);
    if (!data) return FILE_WRONG;   // still being copied, perhaps: not remembered
    int is = FILE_WRONG;
    if (n == f->size) {
        rt_sha256(data, (size_t)n, sha);
        if (!memcmp(sha, f->sha, sizeof sha)) is = FILE_OK;
    }
    free(data);
    if (memo) {
        memo->id = id;
        memo->size = f->size;
        memcpy(memo->sha, f->sha, sizeof f->sha);
        memo->is = is;
    }
    return is;
}

static int source(const NetFile *f) {   // has a download on this system
#if defined(_WIN32) || defined(NET_INSTALL_TEST)
    return f->host && f->at && f->size;
#else
    (void)f;
    return 0;
#endif
}

typedef struct { int fw, found; } ExtraLibCtx;

static int ascii_eq_ci(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static int ends_with_ci(const char *s, const char *suffix) {
    size_t sl = strlen(s), xl = strlen(suffix);
    return sl >= xl && ascii_eq_ci(s + sl - xl, suffix);
}

static int check_extra_lib_cb(const char *name, void *ctx) {
    ExtraLibCtx *c = ctx;
    int is_lib = ends_with_ci(name, LIB_EXT);
#if !defined(_WIN32) && !defined(__APPLE__)
    if (!is_lib && strstr(name, ".so.") != NULL) is_lib = 1;
#endif
    if (!is_lib) return 1;
    for (int i = 0; i < FILES; i++) {
        if (base_files[i].fw != c->fw) continue;
#ifdef _WIN32
        if (ascii_eq_ci(name, base_files[i].name)) return 1;
#else
        if (!strcmp(name, base_files[i].name)) return 1;
#endif
    }
    c->found = 1;
    return 0;
}

typedef struct { int state, fetch; const char *why; } Look;   // fetch: files a download would bring

// memo (may be NULL): one entry for each of files, so that an unchanged file is hashed once.
static Look look(int fw, Memo *memo) {
    Look r = {NET_FW_NONE, 0, fws[fw].none};
    char path[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    if (!place(path, sizeof path, -1, NULL)) {
        r.why = "the program's folder has too long a path";
        return r;
    }
    if (!fixed_drive(path)) {
        r.why = "the program is not on a fixed drive of this computer";
        return r;
    }
    int kind = plat_fs_kind(path);
    if (kind == PLAT_FS_DIR) {
        kind = place(dir, sizeof dir, fw, NULL) ? plat_fs_kind(dir) : PLAT_FS_MISSING;
    }
    if (kind != PLAT_FS_DIR && kind != PLAT_FS_MISSING) {
        r.why = "the folder net beside the program, or the one in it, is a link or a file";
        return r;
    }
    if (kind == PLAT_FS_DIR) {
        // Refuse unexpected libraries (e.g., planted winmm.dll / bcrypt.dll) beside the bridge binary.
        ExtraLibCtx extra = {fw, 0};
        if (!plat_file_list(dir, "", check_extra_lib_cb, &extra)) {
            r.state = NET_FW_PARTIAL;
            r.fetch = 0;
            r.why = "the network folder could not be read";
            return r;
        }
        if (extra.found) {
            r.state = NET_FW_PARTIAL;
            r.fetch = 0;
            r.why = "an unexpected library file is in the network folder";
            return r;
        }
    }
    int all = 0, have = 0, good = 0;
    const char *bad = NULL;
    for (int i = 0; i < FILES; i++) {
        NetFile f = effective_file(i, NULL);
        if (f.fw != fw) continue;
        int is = kind == PLAT_FS_DIR && place(path, sizeof path, fw, f.name) ? file_check(path, &f, memo ? &memo[i] : NULL)
                                                                             : FILE_MISSING;
        all++;
        have += is != FILE_MISSING;
        good += is == FILE_OK;
        if (is == FILE_OK) continue;
        if (is == FILE_MISSING) r.fetch += source(&f) ? 1 : 0;
        if (!bad) bad = is == FILE_MISSING ? f.missing : f.wrong;
    }
    if (good == all) r.state = NET_FW_HERE, r.why = "";
    else if (have) r.state = NET_FW_PARTIAL, r.why = bad;
    return r;
}

// What the menu shows, looked up at most once a second.
static struct {
    PlatMutex lock;
    uint64_t at;
    Memo memo[FILES];
    Look look[NET_FW_COUNT];
    struct { uint64_t at; int ok; char path[PLAT_PATH_MAX]; } ov[NET_FW_COUNT];
} C;

static Look cached(int fw) {
    plat_mutex_lock(&C.lock);
    uint64_t now = plat_now_ns();
    if (!C.at || now - C.at > 1000000000ull) {
        for (int i = 0; i < NET_FW_COUNT; i++) C.look[i] = look(i, C.memo);
        C.at = now;
    }
    Look r = C.look[fw];
    plat_mutex_unlock(&C.lock);
    return r;
}

static void look_again(void) {
    plat_mutex_lock(&C.lock);
    C.at = 0;
    for (int i = 0; i < NET_FW_COUNT; i++) C.ov[i].at = 0;
    plat_mutex_unlock(&C.lock);
}

#ifdef NET_INSTALL_TEST
void net_install_reset_cache_for_test(void) { look_again(); }
#endif

int net_install_override_ok(const char *path) {
    if (!path || !*path) return 0;
    plat_mutex_lock(&C.lock);
    uint64_t now = plat_now_ns();
    int at = 0;
    for (int i = 0; i < NET_FW_COUNT; i++) {
        if (C.ov[i].at && !strcmp(C.ov[i].path, path)) {
            at = i;
            break;
        }
        if (C.ov[i].at < C.ov[at].at) at = i;
    }
    if (!C.ov[at].at || now - C.ov[at].at > 1000000000ull || strcmp(C.ov[at].path, path)) {
        C.ov[at].ok = net_install_path_valid(path, NULL);
        snprintf(C.ov[at].path, sizeof C.ov[at].path, "%s", path);
        C.ov[at].at = now;
    }
    int ok = C.ov[at].ok;
    plat_mutex_unlock(&C.lock);
    return ok;
}

int net_install_state(int fw, int *percent) {
    if (percent) *percent = 0;
    if (!known(fw)) return NET_FW_NONE;
    if (__atomic_load_n(&N.busy, __ATOMIC_ACQUIRE) && __atomic_load_n(&N.fw, __ATOMIC_RELAXED) == fw) {
        uint32_t got = __atomic_load_n(&N.got, __ATOMIC_RELAXED), all = __atomic_load_n(&N.all, __ATOMIC_RELAXED);
        if (percent && all) *percent = (int)(100ull * got / all);
        return NET_FW_LOADING;
    }
    int state = cached(fw).state;
    return state != NET_FW_HERE && __atomic_load_n(&N.failed[fw], __ATOMIC_ACQUIRE) ? NET_FW_FAILED : state;
}

const char *net_install_problem(int fw) { return known(fw) ? cached(fw).why : ""; }
int net_install_can_download(int fw) { return known(fw) && cached(fw).fetch > 0; }

int net_install_verify_file(int fw, const char **why) {
    Look r = {NET_FW_NONE, 0, "there is no such network program"};
    if (known(fw)) r = look(fw, NULL);
    if (why) *why = r.why;
    return r.state;
}

int net_install_resolve_bridge(int fw, char *out, size_t cap, const char **why) {
    if (why) *why = "";
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!known(fw)) {
        if (why) *why = "there is no such network program";
        return 0;
    }
    Look r = look(fw, NULL);
    if (r.state != NET_FW_HERE) {
        if (why) *why = r.why;
        return 0;
    }
    if (!place(out, cap, fw, fws[fw].program)) {
        out[0] = 0;
        if (why) *why = "the program's folder has too long a path";
        return 0;
    }
    return 1;
}

int net_install_bridge_path(int fw, char *out, size_t cap) {
    return net_install_resolve_bridge(fw, out, cap, NULL);
}

static int make_folder(int fw) {
    char path[PLAT_PATH_MAX];
    for (int i = 0; i < 2; i++) {
        if (!place(path, sizeof path, i ? fw : -1, NULL)) return 0;
        if (plat_fs_kind(path) == PLAT_FS_MISSING) plat_fs_mkdir(path);
        if (plat_fs_kind(path) != PLAT_FS_DIR) return 0;
    }
    return 1;
}

int net_install_local_file(int fw, int make, char *out, size_t cap) {
    if (!out || !cap) return 0;
    if (known(fw) && (!make || make_folder(fw)) && place(out, cap, -1, NULL) && plat_fs_kind(out) == PLAT_FS_DIR &&
        place(out, cap, fw, NULL) && plat_fs_kind(out) == PLAT_FS_DIR && place(out, cap, fw, "local.txt")) {
        int kind = plat_fs_kind(out);
        if (kind == PLAT_FS_FILE || kind == PLAT_FS_MISSING) return 1;
    }
    out[0] = 0;
    return 0;
}

int net_install_open_folder(int fw) {
    char path[PLAT_PATH_MAX];
    if (!known(fw) || !make_folder(fw) || !place(path, sizeof path, fw, NULL)) return 0;
    look_again();
    return plat_open_folder(path);
}

static void licence_main(void *arg) {
    const char *url = arg;
#ifdef _WIN32
    wchar_t w[512];
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, w, 512)) ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
#else
    SDL_OpenURL(url);
#endif
}

void net_install_open_licence(int fw) {
    // the shell can take a while to answer: not on the caller's thread (the present path)
    if (known(fw) && fws[fw].licence) plat_thread_spawn(licence_main, (void *)(uintptr_t)fws[fw].licence, "licence", 0);
}

// ---- the download's thread

static int stop(void) { return __atomic_load_n(&N.cancel, __ATOMIC_RELAXED); }

static int fail(const char *what, unsigned long code) {
    if (code) snprintf(N.why, sizeof N.why, "%s (%lu)", what, code);
    else snprintf(N.why, sizeof N.why, "%s", what);
    return 0;
}

#ifdef NET_INSTALL_TEST
static int https_get_url(const char *host_u8, const char *at_u8, int allow_redirects, uint32_t expected_size, uint8_t *to) {
    (void)host_u8, (void)at_u8, (void)allow_redirects;
    uint32_t got = 0;
    for (;;) {
        uint8_t more = 0;
        uint32_t room = expected_size - got;
        if (stop()) return fail("cancelled", 0);
        int n = ni_test_read(room ? to + got : &more, !room ? 1 : room < 65536 ? room : 65536);
        if (n < 0) return fail("the connection broke", 0);
        if (!n) break;
        if (!room) return fail("the file is larger than it should be", 0);
        got += (uint32_t)n;
        __atomic_add_fetch(&N.got, (uint32_t)n, __ATOMIC_RELAXED);
    }
    return got == expected_size || fail("the download was cut off", 0);
}
#elif defined(_WIN32)
// WinHTTP is loaded when it is needed for the first time: a game that never downloads never has it in its process.
#define HTTP(X) X(WinHttpOpen) X(WinHttpSetTimeouts) X(WinHttpSetOption) X(WinHttpConnect) X(WinHttpOpenRequest) \
    X(WinHttpSendRequest) X(WinHttpReceiveResponse) X(WinHttpQueryHeaders) X(WinHttpReadData) X(WinHttpCloseHandle)
static struct {
    int ready;
#define X(f) __typeof__(&f) f;
    HTTP(X)
#undef X
} H;

static int http_load(void) {
    if (H.ready) return 1;
    void *lib = plat_lib_open("winhttp.dll");   // a bare name: from the system's folder only
    if (!lib) return 0;
#define X(f) if (!(H.f = (__typeof__(H.f))plat_lib_sym(lib, #f))) return 0;
    HTTP(X)
#undef X
    return H.ready = 1;
}

// Exactly expected_size bytes into to. The request carries nothing about the player or the game.
static int https_get_url(const char *host_u8, const char *at_u8, int allow_redirects, uint32_t expected_size, uint8_t *to) {
    wchar_t host[256], at[1024];
    HINTERNET ses = NULL, con = NULL, req = NULL;
    DWORD redir = allow_redirects ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                                  : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD status = 0, n = sizeof status;
    uint32_t got = 0;
    int ok = 0;
    if (!http_load()) return fail("Windows has no WinHTTP", GetLastError());
    if (!MultiByteToWideChar(CP_UTF8, 0, host_u8, -1, host, 256) || !MultiByteToWideChar(CP_UTF8, 0, at_u8, -1, at, 1024))
        return fail("the file's address is too long", 0);
    if (!(ses = H.WinHttpOpen(NULL, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)) ||
        !H.WinHttpSetTimeouts(ses, 10000, 10000, 15000, 15000) ||
        !(con = H.WinHttpConnect(ses, host, INTERNET_DEFAULT_HTTPS_PORT, 0)) ||
        !(req = H.WinHttpOpenRequest(con, L"GET", at, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)) ||
        !H.WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof redir) ||
        !H.WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off)) {
        fail("no connection could be set up", GetLastError());
        goto done;
    }
    if (!H.WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !H.WinHttpReceiveResponse(req, NULL)) {
        fail("no connection to the download server", GetLastError());
        goto done;
    }
    if (!H.WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                               &status, &n, WINHTTP_NO_HEADER_INDEX) || status != 200) {
        fail("the server refused the file, HTTP status", status);
        goto done;
    }
    for (;;) {
        uint8_t more;   // a byte after the last one shows that the file is too large
        uint32_t room = expected_size - got;
        n = 0;
        if (stop()) { fail("cancelled", 0); goto done; }
        if (!H.WinHttpReadData(req, room ? to + got : &more, !room ? 1 : room < 65536 ? room : 65536, &n)) {
            fail("the connection broke", GetLastError());
            goto done;
        }
        if (!n) break;
        if (!room) { fail("the file is larger than it should be", 0); goto done; }
        got += n;
        __atomic_add_fetch(&N.got, n, __ATOMIC_RELAXED);
    }
    ok = got == expected_size || fail("the download was cut off", 0);
done:
    if (req) H.WinHttpCloseHandle(req);
    if (con) H.WinHttpCloseHandle(con);
    if (ses) H.WinHttpCloseHandle(ses);
    return ok;
}
#else   // source() offers nothing here
static int https_get_url(const char *host_u8, const char *at_u8, int allow_redirects, uint32_t expected_size, uint8_t *to) {
    (void)host_u8, (void)at_u8, (void)allow_redirects, (void)expected_size, (void)to;
    return fail("downloads are offered on Windows only", 0);
}
#endif

static int https_get(const NetFile *f, uint8_t *to) {
    return https_get_url(f->host, f->at, 0, f->size, to);
}

// Writes verified bytes to a sibling temporary file, flushes it, and publishes it atomically without replacing any
// existing file (player-supplied builds are never overwritten).
static int publish_verified(const char *path, const uint8_t *data, uint32_t size) {
    char tmp[PLAT_PATH_MAX];
    int n = snprintf(tmp, sizeof tmp, "%s.%u.%u.part", path, plat_process_id(), plat_thread_id());
    if (n <= 0 || (size_t)n >= sizeof tmp) return fail("the program's folder has too long a path", 0);
    plat_fs_unlink(tmp);
    int err = 0;
    PlatFile *h = plat_fs_create(tmp, &err);
    if (!h) return fail("the file could not be made, is the folder read-only?", 0);
    int ok = plat_file_pwrite(h, data, size, 0) == (int64_t)size && plat_file_fsync(h);
    plat_file_close(h);
    if (!ok) {
        plat_fs_unlink(tmp);
        return fail("the file could not be written", 0);
    }
#ifdef NET_INSTALL_TEST
    ni_test_before_publish(tmp, path);
#endif
    int r = plat_fs_rename(tmp, path, 1);
    if (r == PLAT_FS_EXISTS) {
        plat_fs_unlink(tmp);
        return fail("a file was placed there while downloading", 0);
    }
    if (r != PLAT_FS_OK) {
        plat_fs_unlink(tmp);
        return fail("the file could not be put in place, is it in use or the folder read-only?", 0);
    }
    return 1;
}

static int install_one(const NetFile *f) {
    char path[PLAT_PATH_MAX];
    if (!place(path, sizeof path, f->fw, f->name)) return fail("the program's folder has too long a path", 0);
    uint8_t sha[32], *data = malloc(f->size);
    if (!data) return fail("not enough memory for the download", 0);
    int ok = https_get(f, data);
    if (ok) {
        rt_sha256(data, f->size, sha);
        if (memcmp(sha, f->sha, sizeof sha)) ok = fail("the file is not the one it should be (SHA-256)", 0);
        else if (stop()) ok = fail("cancelled", 0);
        else ok = publish_verified(path, data, f->size);
    }
    free(data);
    return ok;
}

typedef struct { int fw; const char *dir; } CleanupPartCtx;

static int cleanup_part_cb(const char *name, void *ctx) {
    const CleanupPartCtx *c = ctx;
    int owned = 0;
    for (int i = 0; i < FILES && !owned; i++) {
        if (base_files[i].fw != c->fw) continue;
        size_t nl = strlen(base_files[i].name);
        if (!strncmp(name, base_files[i].name, nl) && name[nl] == '.') owned = 1;
    }
    if (!owned) return 1;
    char full[PLAT_PATH_MAX];
    int n = snprintf(full, sizeof full, "%s" SEP "%s", c->dir, name);
    if (n > 0 && (size_t)n < sizeof full) plat_fs_unlink(full);
    return 1;
}

// 1 only when the file is missing and has a pinned download; existing files are never overwritten.
static int needed(int fw, const NetFile *f) {
    char path[PLAT_PATH_MAX];
    return f->fw == fw && source(f) && place(path, sizeof path, fw, f->name) &&
           file_check(path, f, NULL) == FILE_MISSING;
}

static void worker(void *arg) {
    const int fw = (int)(intptr_t)arg;
    uint32_t all = 0;
    int need[FILES] = {0};
    NetFile eff[FILES];
    char dir[PLAT_PATH_MAX];
    rt_log("download: the files for %s, asked for in the menu", fws[fw].label);
    int ok = make_folder(fw) || fail("the folder could not be made, is the program's folder read-only?", 0);
    if (ok && place(dir, sizeof dir, fw, NULL)) {
        CleanupPartCtx c = {fw, dir};
        plat_file_list(dir, ".part", cleanup_part_cb, &c);
    }
    for (int i = 0; i < FILES; i++) {
        eff[i] = effective_file(i, NULL);
        need[i] = needed(fw, &eff[i]);
        if (need[i]) all += eff[i].size;
    }
    __atomic_store_n(&N.all, all, __ATOMIC_RELAXED);
    for (int i = 0; i < FILES && ok; i++)
        if (need[i]) ok = install_one(&eff[i]);
    if (ok) rt_log("download: the files for %s are in place", fws[fw].label);
    else rt_log("download: the files for %s: %s", fws[fw].label, N.why);
    look_again();   // before busy ends, so that the menu's next frame shows what is there now
    __atomic_store_n(&N.failed[fw], !ok && !stop(), __ATOMIC_RELEASE);
    __atomic_store_n(&N.busy, 0, __ATOMIC_RELEASE);
}

int net_install_start(int fw) {
    if (!net_install_can_download(fw) || __atomic_exchange_n(&N.busy, 1, __ATOMIC_ACQ_REL)) return 0;
    for (int i = 0; i < NET_FW_COUNT; i++) __atomic_store_n(&N.failed[i], 0, __ATOMIC_RELEASE);
    N.why[0] = 0;
    __atomic_store_n(&N.cancel, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&N.got, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&N.all, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&N.fw, fw, __ATOMIC_RELAXED);
    if (plat_thread_spawn(worker, (void *)(intptr_t)fw, "net install", 0)) return 1;
    __atomic_store_n(&N.busy, 0, __ATOMIC_RELEASE);
    return 0;
}

void net_install_cancel(void) { __atomic_store_n(&N.cancel, 1, __ATOMIC_RELAXED); }

const char *net_install_error(void) {
    if (__atomic_load_n(&N.busy, __ATOMIC_ACQUIRE)) return "";
    for (int i = 0; i < NET_FW_COUNT; i++)
        if (__atomic_load_n(&N.failed[i], __ATOMIC_ACQUIRE)) return N.why;
    return "";
}
