// The optional programs that carry LAN Play over the internet, each in a fixed folder beside this program: net/steam/
// for Steam Networking and net/eos/ for Epic Online Services. None is part of this program. net/direct/ holds this
// project's own helper for direct connections, which needs nothing else and has no download. The player puts the files
// (a package may bring the helper of this project and Steam's number) there, or accepts a download of those with a pinned public version. Nothing here runs or connects before the player
// asks for it in the menu.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NET_FW_STEAM, NET_FW_EOS, NET_FW_DIRECT, NET_FW_COUNT };   // the frameworks
enum { NET_FW_NONE, NET_FW_HERE, NET_FW_PARTIAL, NET_FW_LOADING, NET_FW_FAILED };   // net_install_state

// For the menu, cheap enough for every frame: the folder is looked at once a second.
// PARTIAL: some files are there, but one is missing or is not the pinned one (net_install_problem names it).
// percent (may be NULL) is the progress while LOADING, else 0.
int net_install_state(int fw, int *percent);
// What keeps fw from being HERE, "" when nothing does. A fixed English text without paths, valid for the process.
const char *net_install_problem(int fw);
// 1 when net_install_start would fetch something: a file is missing or wrong and has a pinned public download.
int net_install_can_download(int fw);

// Call only after the player accepted the licence. Fetches on a thread of its own, one framework at a time. 1 when it
// started. Files without a pinned download are left alone.
int net_install_start(int fw);
void net_install_cancel(void);
// Why the last download failed, "" otherwise. English, as in the log.
const char *net_install_error(void);

// The full path of local.txt in fw's folder, where the game keeps what belongs to this computer only. make: makes the
// folder when it is missing. 0 when a link or a folder is in the way.
int net_install_local_file(int fw, int make, char *out, size_t cap);

int net_install_open_folder(int fw);     // makes the folder and shows it in the file manager; 1 on success
void net_install_open_licence(int fw);   // shows the maker's licence in the web browser

// For starting the program: these look at the files now, pinned hashes included, from any thread.
// NET_FW_HERE, NET_FW_PARTIAL or NET_FW_NONE; *why (may be NULL) as net_install_problem.
int net_install_verify_file(int fw, const char **why);
// The full path of fw's program into out, hashing at most once: 1 only when HERE, else 0, empty out and *why set.
int net_install_resolve_bridge(int fw, char *out, size_t cap, const char **why);
// The full path of fw's program into out: 1 only when the state is HERE, else 0 and an empty out.
int net_install_bridge_path(int fw, char *out, size_t cap);

// Checks whether an explicit bridge path (net_settings.h) is a non-empty regular file on a fixed local
// drive (Windows: full drive-letter .exe path without UNC or ADS; POSIX: single-slash absolute path).
int net_install_path_valid(const char *path, const char **why);
// Cached (1 s) readiness check for such a path in the menu.
int net_install_override_ok(const char *path);

#ifdef NET_INSTALL_TEST
// Offline test hooks: when built with NET_INSTALL_TEST, HTTP is compiled out and these drive the download pipeline.
// ni_test_manifest returns 1 to pin and supply a synthetic download for *name, or 0 for manual-only mode.
int ni_test_manifest(const char **name, uint32_t *size, uint8_t sha[32]);
// ni_test_read returns bytes read (>0), 0 for EOF, or -1 for a simulated connection error.
int ni_test_read(void *out, size_t cap);
// ni_test_before_publish runs after the verified temporary file is flushed and closed, right before atomic rename.
void ni_test_before_publish(const char *temporary, const char *destination);
void net_install_reset_cache_for_test(void);
#endif

#ifdef __cplusplus
}
#endif
