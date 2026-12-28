// The F1 menu's updater (runtime/updater.c) without the network: GitHub's answer is made here, "curl" writes files this
// test prepares, and "tar" is left out. The folders are real, under the folder given as argument 1. No game files.
//   updater_test <folder>                 the checks
//   updater_test --run <folder> <argv...> plat_run on a real program, its exit code printed
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "platform/platform.h"

static int fake_run(const char *const *argv, const char *dir);
static int fake_launch(const char *const *argv, const char *dir, const char *name, const char *value);
static int fake_exe_path(char *out, size_t cap);
static int fake_spawn(PlatThreadFn fn, void *arg, const char *name, size_t stack);
#define plat_run fake_run
#define plat_launch fake_launch
#define plat_exe_path fake_exe_path
#define plat_thread_spawn fake_spawn
#include "updater.c"
#undef plat_run

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

const char rt_port_version[] = "0.4.0+44c62af";
const char rt_game_target[] = "raiders";
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("  log: "), vprintf(fmt, ap), putchar('\n');
    va_end(ap);
}
int cfg_bool(const char *name) { (void)name; return 1; }

static char root[PLAT_PATH_MAX], launched[PLAT_PATH_MAX], launch_env[2 * PLAT_PATH_MAX];
static const char *answer;            // what the API gives; NULL: no network
static const char *payload = "setup"; // what the download gives
static int runs;
static PlatThreadFn pending;

static int fake_exe_path(char *out, size_t cap) { return snprintf(out, cap, "%s/My game \xC3\xA9/spr-recomp", root) > 0; }
static int fake_spawn(PlatThreadFn fn, void *arg, const char *name, size_t stack) {
    (void)arg, (void)name, (void)stack;
    pending = fn;   // run by pump: the updater starts its thread with its lock held
    return 1;
}
static void pump(void) {
    PlatThreadFn fn = pending;
    pending = NULL;
    if (fn) fn(NULL);
}
static int press(void) {
    int leave = updater_press();
    pump();
    return leave;
}
static int fake_launch(const char *const *argv, const char *dir, const char *name, const char *value) {
    (void)dir;
    snprintf(launched, sizeof launched, "%s", argv[0]);
    snprintf(launch_env, sizeof launch_env, "%s=%s", name, value);
    return 1;
}
static int fake_run(const char *const *argv, const char *dir) {
    runs++;
    char path[PLAT_PATH_MAX];
    if (!strstr(argv[0], "curl")) {   // tar or chmod: the unpacked setup appears
        snprintf(path, sizeof path, "%s/SPR-Setup", dir);
        plat_file_mkdir_p(path);
        snprintf(path, sizeof path, "%s/SPR-Setup/SPR-Setup.exe", dir);
        return !plat_file_write(path, "x", 1);
    }
    const char *name = NULL, *url = NULL;
    for (int i = 1; argv[i]; i++) {
        if (!strcmp(argv[i], "--output")) name = argv[i + 1];
        url = argv[i];
    }
    const char *data = strcmp(url, API_URL) ? payload : answer;
    if (!data) return 6;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return !plat_file_write(path, data, strlen(data));
}

#define HEX "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
static const char *release(const char *tag, const char *name, const char *url, const char *digest, int size) {
    static char out[4][2048];
    static int k;
    char *o = out[k++ & 3];
    snprintf(o, sizeof out[0], "{\"url\": \"x\", \"author\": {\"login\": \"a\", \"n\": [1, {\"tag_name\": \"v9.9.9\"}]}, \"tag_name\": \"%s\",\n"
             "\"draft\": false, \"prerelease\": false, \"body\": \"a \\\"quote\\\"\\r\\n{[\", \"assets\": [\n"
             "{\"name\": \"notes.txt\", \"size\": 3}, {\"name\": \"%s\", \"uploader\": {\"id\": 1}, \"size\": %d,"
             " \"digest\": %s, \"browser_download_url\": \"%s\"}]}", tag, name, size, digest, url);
    return o;
}

static int parsed(const char *json) { Release r; return release_parse(json, rt_port_version, &r); }

int main(int argc, char **argv) {
    if (argc > 3 && !strcmp(argv[1], "--run")) return printf("exit %d\n", plat_run((const char *const *)argv + 3, argv[2])), 0;
    if (argc != 2) return 2;
    plat_full_path(argv[1], root, sizeof root);

    CHECK(newer("v0.5.0", "0.4.0+44c62af") && newer("0.4.1", "0.4.0-dev+1") && newer("0.10", "0.9.9") && newer("1", "0.4.0"));
    CHECK(!newer("0.4.0", "0.4.0+44c62af") && !newer("0.3.9", "0.4.0") && !newer("0.5.0-rc1", "0.4.0") && !newer("", "0.4.0"));
    CHECK(!newer("0.5.0", "unknown") && !newer("0.123456789", "0.4.0") && !newer("0.5.0x", "0.4.0"));

    const char *good = "SPR-Setup-0.5.0" ASSET_END, *at = DOWNLOADS "v0.5.0/x.zip", *hash = "\"sha256:" HEX "\"";
    Release r;
    CHECK(release_parse(release("v0.5.0", good, at, hash, 12345), rt_port_version, &r) == 1);
    CHECK(!strcmp(r.version, "0.5.0") && !strcmp(r.name, good) && !strcmp(r.url, at) && r.size == 12345);
    CHECK(r.sha[0] == 0x01 && r.sha[31] == 0xef);
    CHECK(parsed(release("v0.4.0", good, at, hash, 1)) == 0);
    CHECK(parsed(release("v0.5.0-rc1", good, at, hash, 1)) == 0);
    CHECK(parsed(release("v0.5.0", "SPR-Setup-0.5.0-other.zip", at, hash, 1)) == 0);
    CHECK(parsed(release("v0.5.0", "SPR-Setup-../../x" ASSET_END, at, hash, 1)) == -1);
    CHECK(parsed(release("v0.5.0", good, "https://example.com/x.zip", hash, 1)) == -1);
    CHECK(parsed(release("v0.5.0", good, DOWNLOADS "../../../../other/x.zip", hash, 1)) == -1);
    CHECK(parsed(release("v0.5.0", good, DOWNLOADS "a b", hash, 1)) == -1);
    CHECK(parsed(release("v0.5.0", good, at, "null", 1)) == -1);
    CHECK(parsed(release("v0.5.0", good, at, "\"sha256:12\"", 1)) == -1);
    CHECK(parsed(release("v0.5.0", good, at, hash, 0)) == -1);
    CHECK(parsed("") == -1 && parsed("[") == -1 && parsed("{\"tag_name\": \"v0.5.0\"") == -1 && parsed("{\"a\": \"\\") == -1);
    CHECK(parsed("{\"message\": \"API rate limit exceeded\"}") == -1);

    char install[PLAT_PATH_MAX], path[PLAT_PATH_MAX], work[PLAT_PATH_MAX];
    snprintf(install, sizeof install, "%s/My game \xC3\xA9", root);
    snprintf(work, sizeof work, "%s/" WORK_DIR, root);
    plat_file_mkdir_p(install);
    snprintf(path, sizeof path, "%s/" INSTALL_RECORD, install);
    plat_file_write(path, "{}", 2);

    UpdaterStatus u;
    updater_status(&u);
    CHECK(u.state == UPDATER_IDLE && !*u.version);
    updater_menu_opened(), pump();                       // no network
    updater_status(&u);
    CHECK(u.state == UPDATER_FAILED && runs == 1);
    updater_menu_opened(), pump();                       // once a run
    CHECK(runs == 1);
    answer = release("v0.4.0", good, at, hash, 5);
    press(), updater_status(&u);
    CHECK(u.state == UPDATER_CURRENT);
    answer = release("v0.5.0", good, at, hash, 5);
    press(), updater_status(&u);
    CHECK(u.state == UPDATER_AVAILABLE && !strcmp(u.version, "0.5.0"));

    plat_file_mkdir_p(work);                     // a folder of that name with something of the player's in it
    snprintf(path, sizeof path, "%s/mine.txt", work);
    plat_file_write(path, "x", 1);
    press(), updater_status(&u);
    CHECK(u.state == UPDATER_FAILED && plat_file_exists(path));
    plat_file_delete(path);
    plat_fs_rmdir(work);

    press(), press(), updater_status(&u);   // the hash is not that of the file
    CHECK(u.state == UPDATER_FAILED);
    snprintf(path, sizeof path, "%s/%s", work, good);
    CHECK(!plat_file_exists(path));

    char digest[96] = "\"sha256:";
    uint8_t sha[32];
    sha256(payload, strlen(payload), sha);
    for (int i = 0; i < 32; i++) snprintf(digest + 8 + 2 * i, 4, "%02x", sha[i]);
    strcat(digest, "\"");
    answer = release("v0.5.0", good, at, digest, 5);
    snprintf(path, sizeof path, "%s/old/deep", work);
    plat_file_mkdir_p(path);                     // left over from the last update: emptied
    press(), press(), updater_status(&u);
    CHECK(u.state == UPDATER_READY && !plat_dir_exists(path));
    CHECK(press() == 1);
    CHECK(strstr(launched, WORK_DIR "/SPR-Setup") != NULL);
    char want[2 * PLAT_PATH_MAX];
    snprintf(want, sizeof want, SETUP_DEST "=%s", install);
    CHECK(!strcmp(launch_env, want));

    printf("updater: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
