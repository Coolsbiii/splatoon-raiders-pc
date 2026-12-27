"""RenHDrum's audio start-up (runtime/renhdrum_host_win.c) keeps one SDL audio reference however often it is asked.

The bridge asks for SDL audio at every attempt to open a USB DualSense's own audio device, every few seconds for as long
as Windows has that device disabled. SDL counts the references in 8 bits: the 256th made it start audio again, which
closed the game's output for good. The host file is compiled against a stand-in SDL that counts the same way. No SDL, no
device, no game files. Windows only, as the file is.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SDL = '''#include <stdbool.h>
#include <stdint.h>
#define SDL_INIT_AUDIO 0x10u
bool SDL_InitSubSystem(uint32_t flags);
'''
MAIN = r'''#include <stdint.h>
#include <stdio.h>
#include <SDL3/SDL.h>
#include "platform/platform.h"
int rh_host_sdl_init(uint32_t subsystems);
static uint8_t refs;      // SDL.c SDL_SubsystemRefCount
static int starts, calls, fail_next;
bool SDL_InitSubSystem(uint32_t flags) {
    if (flags != SDL_INIT_AUDIO) return false;
    calls++;
    if (fail_next) { fail_next = 0; return false; }
    if (!refs) starts++;
    refs++;
    return true;
}
void rt_log(const char *format, ...) { (void)format; }
uint64_t plat_now_ns(void) { return 0; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
int main(void) {
    int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
    SDL_InitSubSystem(SDL_INIT_AUDIO);   // the game's output (audio_mixer.c output_open)
    CHECK(rh_host_sdl_init(0x2000) && refs == 1);   // no audio asked for
    fail_next = 1;
    CHECK(!rh_host_sdl_init(0x10));   // a failure is reported, and tried again by the next call
    for (int i = 0; i < 1000; i++) CHECK(rh_host_sdl_init(0x10));
    CHECK(starts == 1);
    CHECK(refs == 2);   // the bridge holds its own reference: the game closing its output keeps the bridge's stream
    printf("%s: SDL audio started %d time(s), %d references\n", bad ? "FAIL" : "PASS", starts, refs);
    return bad;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'SDL3').mkdir()
        (tmp / 'SDL3/SDL.h').write_text(SDL)
        (tmp / 'main.c').write_text(MAIN)
        exe = tmp / 'test.exe'
        subprocess.run([args.cc, '-std=gnu11', '-O1', '-I', str(tmp), '-I', str(ROOT / 'runtime'), str(tmp / 'main.c'),
                        str(ROOT / 'runtime/renhdrum_host_win.c'), '-o', str(exe)], check=True, timeout=60)
        return subprocess.run([str(exe)], timeout=30).returncode


if __name__ == '__main__':
    raise SystemExit(main())
