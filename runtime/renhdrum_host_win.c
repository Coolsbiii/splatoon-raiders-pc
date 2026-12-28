// Host services used by the official RenHDrum 0.7.2 recomp C bridge.
#ifdef _WIN32
#include <SDL3/SDL.h>
#include <stdarg.h>
#include <stdio.h>
#include "host.h"
#include "platform/platform.h"

void rh_host_log(const char *fmt, ...) {
    char message[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    const char *body = strncmp(message, "renhdrum: ", 9) == 0 ? message + 9 : message;
    rt_log("renhdrum: %s", body);
}

int64_t rh_host_now_ns(void) {
    return (int64_t)plat_now_ns();
}

// The bridge asks at every attempt to open a DualSense's audio device, every few seconds while Windows has it disabled.
// One reference is taken for all of them: SDL counts references in 8 bits, and the 256th started its audio again, which
// closed the game's output for good.
int rh_host_sdl_init(uint32_t subsystems) {
    static PlatMutex lock = PLAT_MUTEX_INIT;
    static int held;
    if (!(subsystems & 0x10u)) return 1;
    plat_mutex_lock(&lock);
    if (!held) held = SDL_InitSubSystem(SDL_INIT_AUDIO);
    int ok = held;
    plat_mutex_unlock(&lock);
    return ok;
}
#endif
