// Offline tests for runtime/net_install.c: discovery, validation, override guards, SHA-256 verification, atomic
// publication, cancel, race preservation, and zero-WinHTTP enforcement. No network or Steam SDK access.
#ifndef NET_INSTALL_TEST
#error Build this test with NET_INSTALL_TEST
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "net_install.h"
#include "platform/platform.h"
#include "sha256.h"

#define CHECK(x) do {                                                \
    if (!(x)) {                                                      \
        fprintf(stderr, "net_install line %d: %s\n", __LINE__, #x);  \
        fflush(stderr);                                              \
        exit(1);                                                     \
    }                                                                \
} while (0)

#ifdef _WIN32
#define STEAM_LIB_NAME "steam_api64.dll"
#define EOS_LIB_NAME "EOSSDK-Win64-Shipping.dll"
#elif defined(__APPLE__)
#define STEAM_LIB_NAME "libsteam_api.dylib"
#define EOS_LIB_NAME "libEOSSDK-Mac-Shipping.dylib"
#else
#define STEAM_LIB_NAME "libsteam_api.so"
#define EOS_LIB_NAME "libEOSSDK-Linux-Shipping.so"
#endif

static const char *scenario;
static char root[PLAT_PATH_MAX];
static char exe[PLAT_PATH_MAX];
static char dll[PLAT_PATH_MAX];
static char appid[PLAT_PATH_MAX];
static char eos_root[PLAT_PATH_MAX];
static char eos_exe[PLAT_PATH_MAX];
static char eos_dll[PLAT_PATH_MAX];
static char eos_cfg[PLAT_PATH_MAX];

static int started;
static int reads;
static int release_read;
static int published;
static size_t offset;
static PlatFileId staged_id;

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }

static int is_case(const char *s) { return !strcmp(scenario, s); }

static void make_path(char *out, size_t cap, const char *dir, const char *name) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    CHECK(n > 0 && (size_t)n < cap);
}

static void make_file(const char *path, const char *data) {
    plat_fs_unlink(path);
    int err = 0;
    PlatFile *f = plat_fs_create(path, &err);
    CHECK(f != NULL);
    size_t n = strlen(data);
    if (n) CHECK(plat_file_pwrite(f, data, (uint32_t)n, 0) == (int64_t)n);
    CHECK(plat_file_fsync(f));
    plat_file_close(f);
}

// A stand-in for a helper program: outside Windows it only counts when it is executable.
static void make_program(const char *path, const char *data) {
    make_file(path, data);
#ifndef _WIN32
    CHECK(!chmod(path, 0755));
#endif
}

static void expect_file(const char *path, const char *data) {
    char buf[64];
    size_t n = strlen(data);
    CHECK(n < sizeof buf);
    CHECK(plat_file_size(path) == (int64_t)n);
    PlatFile *f = plat_file_open(path);
    CHECK(f != NULL);
    CHECK(plat_file_pread(f, buf, (uint32_t)n, 0) == (int64_t)n);
    plat_file_close(f);
    CHECK(!memcmp(buf, data, n));
}

static PlatFileId file_id(const char *path) {
    PlatFileId id = {0};
    PlatFile *f = plat_file_open(path);
    CHECK(f != NULL);
    CHECK(plat_file_id(f, &id));
    plat_file_close(f);
    return id;
}

static int same_file(const char *a, const char *b) {
    PlatFileId x = file_id(a);
    PlatFileId y = file_id(b);
    return x.volume == y.volume && x.file_id == y.file_id;
}

static int wait_fw_state(int fw, int expected) {
    uint64_t end = plat_now_ms() + 5000;
    int state = -1;
    do {
        net_install_reset_cache_for_test();
        state = net_install_state(fw, NULL);
        if (state == expected) return 1;
        plat_sleep_ms(10);
    } while (plat_now_ms() < end);
    fprintf(stderr, "fw %d state %d, expected %d\n", fw, state, expected);
    return 0;
}

static int wait_state(int expected) { return wait_fw_state(NET_FW_STEAM, expected); }

static void prepare_dir(void) {
    char network[PLAT_PATH_MAX];
    char self[PLAT_PATH_MAX];
    CHECK(plat_exe_path(self, sizeof self));
    char *slash = plat_last_sep(self);
    CHECK(slash != NULL);
    *slash = 0;

    make_path(network, sizeof network, self, "net");
    make_path(root, sizeof root, network, "steam");
    make_path(exe, sizeof exe, root, "spr-steam-bridge" PLAT_EXE_SUFFIX);
    make_path(dll, sizeof dll, root, STEAM_LIB_NAME);
    make_path(appid, sizeof appid, root, "steam_appid.txt");
    make_path(eos_root, sizeof eos_root, network, "eos");
    make_path(eos_exe, sizeof eos_exe, eos_root, "spr-eos-bridge" PLAT_EXE_SUFFIX);
    make_path(eos_dll, sizeof eos_dll, eos_root, EOS_LIB_NAME);
    make_path(eos_cfg, sizeof eos_cfg, eos_root, "eos_config.ini");

    // Checking state must not create folders or load WinHTTP.
    CHECK(plat_fs_kind(network) == PLAT_FS_MISSING);
    CHECK(net_install_state(NET_FW_STEAM, NULL) == NET_FW_NONE);
    CHECK(net_install_state(NET_FW_EOS, NULL) == NET_FW_NONE);
    CHECK(plat_fs_kind(network) == PLAT_FS_MISSING);
    CHECK(net_install_state(-1, NULL) == NET_FW_NONE);
    CHECK(net_install_state(NET_FW_COUNT, NULL) == NET_FW_NONE);
    CHECK(!net_install_bridge_path(-1, self, sizeof self));
    CHECK(!net_install_bridge_path(NET_FW_COUNT, self, sizeof self));

    CHECK(plat_fs_mkdir(network) == PLAT_FS_OK);
    CHECK(plat_fs_mkdir(root) == PLAT_FS_OK);
    CHECK(plat_fs_mkdir(eos_root) == PLAT_FS_OK);
}

// SHA-256("abc") standard NIST vector.
int ni_test_manifest(const char **name, uint32_t *size, uint8_t sha[32]) {
    static const uint8_t expected[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };

    if (is_case("manual") || is_case("state") || is_case("override") ||
        is_case("eos_state") || is_case("independent") || is_case("planted_dll") || is_case("direct_state"))
        return 0;

    *name = "spr-steam-bridge" PLAT_EXE_SUFFIX;
    *size = 3;
    memcpy(sha, expected, sizeof expected);
    return 1;
}

int ni_test_read(void *out, size_t cap) {
    CHECK(__atomic_load_n(&started, __ATOMIC_ACQUIRE));
    __atomic_add_fetch(&reads, 1, __ATOMIC_RELAXED);

    const char *bytes = is_case("hash") ? "abd" :
                        is_case("short") ? "ab" :
                        is_case("long") ? "abcd" : "abc";

    if (is_case("cancel") || is_case("success")) {
        uint64_t end = plat_now_ms() + 5000;
        while (!__atomic_load_n(&release_read, __ATOMIC_ACQUIRE)) {
            CHECK(plat_now_ms() < end);
            plat_sleep_ms(1);
        }
    }

    if (is_case("read_error")) return -1;
    if (offset == strlen(bytes)) return 0;
    CHECK(cap > 0);

    ((uint8_t *)out)[0] = (uint8_t)bytes[offset++];
    return 1;
}

void ni_test_before_publish(const char *temporary, const char *destination) {
    CHECK(is_case("success") || is_case("race"));
    CHECK(plat_fs_kind(destination) == PLAT_FS_MISSING);
    CHECK(plat_fs_kind(exe) == PLAT_FS_MISSING);
    CHECK(strcmp(temporary, destination) != 0);

    expect_file(temporary, "abc");
    staged_id = file_id(temporary);

    if (is_case("race"))
        make_program(exe, "owner");

    __atomic_store_n(&published, 1, __ATOMIC_RELEASE);
}

static void test_local_state(void) {
    char resolved[PLAT_PATH_MAX];
    const char *why = NULL;

    CHECK(wait_state(NET_FW_NONE));
    CHECK(!net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved));
    CHECK(!resolved[0]);

    make_program(exe, "local helper");
    CHECK(wait_state(NET_FW_PARTIAL));
    CHECK(strstr(net_install_problem(NET_FW_STEAM), STEAM_LIB_NAME) != NULL);
    CHECK(!net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved));

    make_file(dll, "local runtime");
    CHECK(wait_state(NET_FW_PARTIAL));
    CHECK(strstr(net_install_problem(NET_FW_STEAM), "steam_appid.txt") != NULL);

    make_file(appid, "480\n");
    CHECK(wait_state(NET_FW_HERE));
    CHECK(net_install_verify_file(NET_FW_STEAM, &why) == NET_FW_HERE && why && !*why);
    CHECK(net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved));
    CHECK(same_file(resolved, exe));

    char tiny[2];
    CHECK(!net_install_bridge_path(NET_FW_STEAM, tiny, sizeof tiny));
    CHECK(!tiny[0]);

    // Empty file must fail as PARTIAL.
    CHECK(plat_fs_unlink(dll) == PLAT_FS_OK);
    make_file(dll, "");
    CHECK(wait_state(NET_FW_PARTIAL));
    CHECK(!net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved));

    // Directory in place of a required file must fail as PARTIAL.
    CHECK(plat_fs_unlink(dll) == PLAT_FS_OK);
    CHECK(plat_fs_mkdir(dll) == PLAT_FS_OK);
    CHECK(wait_state(NET_FW_PARTIAL));
    CHECK(!net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved));
    CHECK(plat_fs_rmdir(dll) == PLAT_FS_OK);

    make_file(dll, "local runtime");
    CHECK(wait_state(NET_FW_HERE));

    CHECK(plat_fs_unlink(exe) == PLAT_FS_OK);
    CHECK(plat_fs_unlink(dll) == PLAT_FS_OK);
    CHECK(plat_fs_unlink(appid) == PLAT_FS_OK);
    CHECK(wait_state(NET_FW_NONE));
}

static void test_override(void) {
    char custom[PLAT_PATH_MAX];
    const char *why = NULL;

    make_program(exe, "local helper");
    make_file(dll, "local runtime");
    make_file(appid, "480\n");
    CHECK(wait_state(NET_FW_HERE));

    make_path(custom, sizeof custom, root, "custom" PLAT_EXE_SUFFIX);
    make_program(custom, "custom helper");

    CHECK(net_install_path_valid(custom, &why));
    CHECK(net_install_override_ok(custom));

    // Invalid overrides must fail closed.
    CHECK(!net_install_path_valid("relative.exe", &why) && why && *why);
    CHECK(!net_install_override_ok("relative.exe"));
#ifdef _WIN32
    CHECK(!net_install_path_valid("\\\\evil\\share\\bridge.exe", &why));
    CHECK(!net_install_path_valid("C:\\Windows\\notepad.exe:ads", &why));
    CHECK(!net_install_path_valid(root, &why));
#endif

    // Empty custom file must fail.
    make_program(custom, "");
    net_install_reset_cache_for_test();
    CHECK(!net_install_path_valid(custom, &why));
    CHECK(!net_install_override_ok(custom));
    make_program(custom, "custom helper");
}

static void test_download(void) {
    make_file(dll, "owner runtime");
    make_file(appid, "480\n");
    if (is_case("preserve_wrong")) {
        // Player's custom build with a different hash must NEVER be offered for overwrite or replaced.
        make_program(exe, "old");
        CHECK(wait_state(NET_FW_PARTIAL));
        CHECK(!net_install_can_download(NET_FW_STEAM));
        CHECK(!net_install_start(NET_FW_STEAM));
        expect_file(exe, "old");
        expect_file(dll, "owner runtime");
        expect_file(appid, "480\n");
        return;
    }
    CHECK(wait_state(NET_FW_PARTIAL));
    CHECK(net_install_can_download(NET_FW_STEAM));

    for (int i = 0; i < 50; i++) {
        int pct = -1;
        CHECK(net_install_state(NET_FW_STEAM, &pct) == NET_FW_PARTIAL);
        CHECK(net_install_can_download(NET_FW_STEAM));
    }

    CHECK(!__atomic_load_n(&reads, __ATOMIC_ACQUIRE));

    // Seed a stale .part file on success to confirm cleanup removes installer-owned leftovers before publishing.
    if (is_case("success")) {
        char stale[PLAT_PATH_MAX];
        make_path(stale, sizeof stale, root, "spr-steam-bridge" PLAT_EXE_SUFFIX ".stale.part");
        make_file(stale, "leftover");
    }

    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
    CHECK(net_install_start(NET_FW_STEAM));

    if (is_case("success") || is_case("cancel")) {
        uint64_t end = plat_now_ms() + 5000;
        while (!__atomic_load_n(&reads, __ATOMIC_ACQUIRE)) {
            CHECK(plat_now_ms() < end);
            plat_sleep_ms(1);
        }

        int pct = -1;
        CHECK(net_install_state(NET_FW_STEAM, &pct) == NET_FW_LOADING);
        CHECK(pct >= 0 && pct <= 100);
        CHECK(!net_install_start(NET_FW_STEAM));
        CHECK(plat_fs_kind(exe) == PLAT_FS_MISSING);

        if (is_case("cancel")) net_install_cancel();
        __atomic_store_n(&release_read, 1, __ATOMIC_RELEASE);
    }

    if (is_case("success")) {
        CHECK(wait_state(NET_FW_HERE));
        CHECK(__atomic_load_n(&published, __ATOMIC_ACQUIRE));
        expect_file(exe, "abc");
        PlatFileId final_id = file_id(exe);
        CHECK(final_id.volume == staged_id.volume && final_id.file_id == staged_id.file_id);

        char path[PLAT_PATH_MAX];
        CHECK(net_install_bridge_path(NET_FW_STEAM, path, sizeof path));
        CHECK(same_file(path, exe));
    } else if (is_case("cancel")) {
        CHECK(wait_state(NET_FW_PARTIAL));
        CHECK(!__atomic_load_n(&published, __ATOMIC_ACQUIRE));
        CHECK(plat_fs_kind(exe) == PLAT_FS_MISSING);
    } else if (is_case("race")) {
        CHECK(wait_state(NET_FW_FAILED));
        CHECK(__atomic_load_n(&published, __ATOMIC_ACQUIRE));
        expect_file(exe, "owner");
    } else {
        CHECK(wait_state(NET_FW_FAILED));
        CHECK(!__atomic_load_n(&published, __ATOMIC_ACQUIRE));
        CHECK(plat_fs_kind(exe) == PLAT_FS_MISSING);
        const char *why = net_install_error();
        CHECK(why && *why);
        if (is_case("hash")) CHECK(strstr(why, "SHA-256") != NULL);
    }

    expect_file(dll, "owner runtime");
    expect_file(appid, "480\n");
}

static void test_eos_state(void) {
    char resolved[PLAT_PATH_MAX];
    const char *why = NULL;

    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_NONE));
    CHECK(!net_install_can_download(NET_FW_EOS));
    CHECK(!net_install_start(NET_FW_EOS));
    CHECK(!net_install_bridge_path(NET_FW_EOS, resolved, sizeof resolved));

    make_program(eos_exe, "eos helper");
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));
    CHECK(strstr(net_install_problem(NET_FW_EOS), EOS_LIB_NAME) != NULL);

    make_file(eos_dll, "eos runtime");
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));
    CHECK(strstr(net_install_problem(NET_FW_EOS), "eos_config.ini") != NULL);

    make_file(eos_cfg, "product_id = test\n");
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_HERE));
    CHECK(net_install_verify_file(NET_FW_EOS, &why) == NET_FW_HERE && why && !*why);
    CHECK(net_install_bridge_path(NET_FW_EOS, resolved, sizeof resolved));
    CHECK(same_file(resolved, eos_exe));

    char tiny[2];
    CHECK(!net_install_bridge_path(NET_FW_EOS, tiny, sizeof tiny) && !tiny[0]);

    // Empty config must fail as PARTIAL.
    make_file(eos_cfg, "");
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));
    CHECK(!net_install_bridge_path(NET_FW_EOS, resolved, sizeof resolved));

    // Directory replacing runtime DLL must fail as PARTIAL.
    make_file(eos_cfg, "product_id = test\n");
    CHECK(plat_fs_unlink(eos_dll) == PLAT_FS_OK);
    CHECK(plat_fs_mkdir(eos_dll) == PLAT_FS_OK);
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));
    CHECK(plat_fs_rmdir(eos_dll) == PLAT_FS_OK);

    make_file(eos_dll, "eos runtime");
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_HERE));

    CHECK(plat_fs_unlink(eos_exe) == PLAT_FS_OK);
    CHECK(plat_fs_unlink(eos_dll) == PLAT_FS_OK);
    CHECK(plat_fs_unlink(eos_cfg) == PLAT_FS_OK);
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_NONE));
}

static void test_independent(void) {
    char resolved[PLAT_PATH_MAX];

    // Steam ready while EOS partial.
    make_program(exe, "steam helper");
    make_file(dll, "steam dll");
    make_file(appid, "480\n");
    make_program(eos_exe, "eos helper");
    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_HERE));
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));
    CHECK(net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved) && same_file(resolved, exe));
    CHECK(!net_install_bridge_path(NET_FW_EOS, resolved, sizeof resolved));

    // Complete EOS, then remove one Steam file -> EOS must remain HERE.
    make_file(eos_dll, "eos dll");
    make_file(eos_cfg, "product_id = test\n");
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_HERE));
    CHECK(plat_fs_unlink(appid) == PLAT_FS_OK);
    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_PARTIAL));
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_HERE));
    CHECK(net_install_bridge_path(NET_FW_EOS, resolved, sizeof resolved) && same_file(resolved, eos_exe));

    // Reverse: restore Steam, remove one EOS file -> Steam must remain HERE.
    make_file(appid, "480\n");
    CHECK(plat_fs_unlink(eos_cfg) == PLAT_FS_OK);
    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_HERE));
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));

    // Dual overrides must both cache cleanly without thrashing.
    CHECK(net_install_override_ok(exe));
    CHECK(net_install_override_ok(eos_exe));
    CHECK(net_install_override_ok(exe));
    CHECK(net_install_override_ok(eos_exe));
}

static void test_planted_dll(void) {
    char resolved[PLAT_PATH_MAX], bad_steam[PLAT_PATH_MAX], bad_eos[PLAT_PATH_MAX];
    const char *why = NULL;

    // Complete Steam and EOS installations first.
    make_program(exe, "steam helper");
    make_file(dll, "steam dll");
    make_file(appid, "480\n");
    make_program(eos_exe, "eos helper");
    make_file(eos_dll, "eos dll");
    make_file(eos_cfg, "product_id = test\n");
    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_HERE));
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_HERE));

    // Plant an unexpected OS-import library in each folder (case-variant on Windows too).
#ifdef _WIN32
    make_path(bad_steam, sizeof bad_steam, root, "WINMM.DLL");
    make_path(bad_eos, sizeof bad_eos, eos_root, "bcrypt.dll");
#elif defined(__APPLE__)
    make_path(bad_steam, sizeof bad_steam, root, "libevil.dylib");
    make_path(bad_eos, sizeof bad_eos, eos_root, "libevil.dylib");
#else
    make_path(bad_steam, sizeof bad_steam, root, "libevil.so");
    make_path(bad_eos, sizeof bad_eos, eos_root, "libevil.so");
#endif
    make_file(bad_steam, "planted");
    make_file(bad_eos, "planted");

    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_PARTIAL));
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_PARTIAL));
    CHECK(strstr(net_install_problem(NET_FW_STEAM), "unexpected library") != NULL);
    CHECK(strstr(net_install_problem(NET_FW_EOS), "unexpected library") != NULL);
    CHECK(net_install_verify_file(NET_FW_STEAM, &why) == NET_FW_PARTIAL);
    CHECK(net_install_verify_file(NET_FW_EOS, &why) == NET_FW_PARTIAL);
    CHECK(!net_install_bridge_path(NET_FW_STEAM, resolved, sizeof resolved));
    CHECK(!net_install_bridge_path(NET_FW_EOS, resolved, sizeof resolved));
    CHECK(!net_install_can_download(NET_FW_STEAM));
    CHECK(!net_install_can_download(NET_FW_EOS));

    // Removing the planted libraries restores NET_FW_HERE.
    CHECK(plat_fs_unlink(bad_steam) == PLAT_FS_OK);
    CHECK(plat_fs_unlink(bad_eos) == PLAT_FS_OK);
    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_HERE));
    CHECK(wait_fw_state(NET_FW_EOS, NET_FW_HERE));
}

// The direct connection: one file of this project, nothing to download, and the player's own local.txt beside it.
static void test_direct_state(void) {
    char dir[PLAT_PATH_MAX], net_dir[PLAT_PATH_MAX], helper[PLAT_PATH_MAX], planted[PLAT_PATH_MAX], address_file[PLAT_PATH_MAX], got[PLAT_PATH_MAX];
    const char *why = NULL;
    snprintf(net_dir, sizeof net_dir, "%s", root);
    *plat_last_sep(net_dir) = 0;
    make_path(dir, sizeof dir, net_dir, "direct");
    make_path(helper, sizeof helper, dir, "spr-direct-bridge" PLAT_EXE_SUFFIX);
    make_path(address_file, sizeof address_file, dir, "local.txt");
    make_path(planted, sizeof planted, dir, EOS_LIB_NAME);

    CHECK(wait_fw_state(NET_FW_DIRECT, NET_FW_NONE));
    CHECK(!strcmp(net_install_problem(NET_FW_DIRECT), "the direct connection's helper program is missing"));
    CHECK(!net_install_can_download(NET_FW_DIRECT) && !net_install_start(NET_FW_DIRECT));
    net_install_open_licence(NET_FW_DIRECT);   // there is none to show
    CHECK(!net_install_local_file(NET_FW_DIRECT, 0, got, sizeof got) && !got[0] && plat_fs_kind(dir) == PLAT_FS_MISSING);
    CHECK(net_install_local_file(NET_FW_DIRECT, 1, got, sizeof got) && plat_fs_kind(dir) == PLAT_FS_DIR);
    make_file(address_file, "address = 1.2.3.4\n");
    CHECK(same_file(got, address_file) && net_install_local_file(NET_FW_DIRECT, 0, got, sizeof got));
    CHECK(!net_install_local_file(NET_FW_DIRECT, 0, got, 8) && !got[0] && !net_install_local_file(NET_FW_COUNT, 1, got, sizeof got));
    CHECK(net_install_verify_file(NET_FW_DIRECT, &why) == NET_FW_NONE && !net_install_bridge_path(NET_FW_DIRECT, got, sizeof got));

    make_program(helper, "helper");
    CHECK(wait_fw_state(NET_FW_DIRECT, NET_FW_HERE) && !*net_install_problem(NET_FW_DIRECT));
    CHECK(net_install_bridge_path(NET_FW_DIRECT, got, sizeof got) && same_file(got, helper));
    CHECK(wait_fw_state(NET_FW_STEAM, NET_FW_NONE) && wait_fw_state(NET_FW_EOS, NET_FW_NONE));
    make_file(planted, "planted");
    CHECK(wait_fw_state(NET_FW_DIRECT, NET_FW_PARTIAL) && !net_install_bridge_path(NET_FW_DIRECT, got, sizeof got));
    CHECK(plat_fs_unlink(planted) == PLAT_FS_OK && wait_fw_state(NET_FW_DIRECT, NET_FW_HERE));

    CHECK(plat_fs_unlink(address_file) == PLAT_FS_OK && plat_fs_mkdir(address_file) == PLAT_FS_OK);
    CHECK(!net_install_local_file(NET_FW_DIRECT, 1, got, sizeof got) && !got[0]);   // a folder is in the way
    CHECK(plat_fs_rmdir(address_file) == PLAT_FS_OK);
    make_file(address_file, "address = 1.2.3.4\n");
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    scenario = argv[1];

    prepare_dir();

    if (is_case("state")) {
        test_local_state();
    } else if (is_case("override")) {
        test_override();
    } else if (is_case("eos_state")) {
        test_eos_state();
    } else if (is_case("direct_state")) {
        test_direct_state();
    } else if (is_case("independent")) {
        test_independent();
    } else if (is_case("planted_dll")) {
        test_planted_dll();
    } else if (is_case("manual")) {
        CHECK(!net_install_can_download(NET_FW_STEAM));
        CHECK(!net_install_can_download(NET_FW_EOS));
        CHECK(!net_install_start(NET_FW_STEAM));
        CHECK(!net_install_start(NET_FW_EOS));
        CHECK(wait_state(NET_FW_NONE));
        CHECK(wait_fw_state(NET_FW_EOS, NET_FW_NONE));
    } else {
        test_download();
    }

    if (is_case("state") || is_case("manual") || is_case("override") ||
        is_case("eos_state") || is_case("independent") || is_case("planted_dll") || is_case("direct_state"))
        CHECK(!__atomic_load_n(&reads, __ATOMIC_ACQUIRE));

#ifdef _WIN32
    // WinHTTP must never be loaded without an explicit real download.
    CHECK(GetModuleHandleW(L"winhttp.dll") == NULL);
#endif

    printf("net_install %s passed\n", scenario);
    return 0;
}
