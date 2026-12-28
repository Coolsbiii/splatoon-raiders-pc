// The amiibo outfits of Splatoon Raiders without the figures (F1 menu, Game tab).
//
// Reading a figure leaves four flags in the save: IsRegisterAnyAmiibo and the three entries of IsRegisterIdolAmiiboAry.
// The game looks at them each time it asks whether an outfit is unlocked (0x311c180, conditions 35 to 38). This sets
// the same flags in the loaded save, then marks the save changed the way the amiibo reader does (0x2bc1368, 0x2bc1464),
// and the game writes them with its next save.
#include <stdint.h>
#include <string.h>

#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define ANY_CONDITION 0x311c20c
#define SAVE_HOLDER 0x4c4d3c8
enum { IDOLS = 3 };

// The code of condition 35, which reads the first flag: another game version puts all of this elsewhere.
static const uint32_t any_code[] = {
    0xb000d993, 0xf941e673, 0xf9400268, 0xb941191f, 0xf9408914, 0x91048100, 0x9438c967, 0xf94e5688, 0x3941c114,
};

typedef struct {
    uint8_t *any, *idol[IDOLS];
    uint32_t *state;
} SaveFlags;

static uint64_t ptr(uint64_t at) { return at ? *(const uint64_t *)(uintptr_t)at : 0; }

// 0 when no save is loaded, or on another game version.
static int find(SaveFlags *f) {
    uint64_t code = MOD_MAIN_BASE + ANY_CONDITION, holder_at = MOD_MAIN_BASE + SAVE_HOLDER;
    // the menu also opens while the game is still being loaded
    if (!plat_mem_readable(code, sizeof any_code) || !plat_mem_readable(holder_at, 8)) return 0;
    if (memcmp((const void *)(uintptr_t)code, any_code, sizeof any_code)) return 0;
    uint64_t holder = ptr(ptr(holder_at)), save = holder ? ptr(holder + 0x110) : 0;
    uint64_t part = save ? ptr(save + 0x1ca8) : 0;
    if (!part) return 0;
    // the array is a ring: data, capacity, first, count
    int32_t ring[3];
    memcpy(ring, (const void *)(uintptr_t)(part + 0x80), sizeof ring);
    uint64_t data = ptr(part + 0x78);
    if (!data || ring[2] < IDOLS || ring[0] < IDOLS || ring[1] < 0 || ring[1] >= ring[0]) return 0;
    f->state = (uint32_t *)(uintptr_t)(holder + 0x118);
    f->any = (uint8_t *)(uintptr_t)(part + 0x70);
    for (int i = 0; i < IDOLS; i++) f->idol[i] = (uint8_t *)(uintptr_t)(data + (ring[1] + i) % ring[0]);
    return 1;
}

// 0: not available now, 1: some outfit is still locked, 2: all four flags are set.
int raiders_outfits(int unlock) {
    SaveFlags f;
    if (!find(&f)) return 0;
    if (unlock) {
        __atomic_store_n(f.any, 1, __ATOMIC_RELEASE);
        for (int i = 0; i < IDOLS; i++) __atomic_store_n(f.idol[i], 1, __ATOMIC_RELEASE);
        uint32_t state = __atomic_load_n(f.state, __ATOMIC_ACQUIRE);
        while (!(state & 1) && !__atomic_compare_exchange_n(f.state, &state, (state & 0xffffff0f) | 0x10, 0,
                                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
        rt_log("outfits: the amiibo outfits are unlocked in the loaded save");
    }
    int all = __atomic_load_n(f.any, __ATOMIC_ACQUIRE);
    for (int i = 0; i < IDOLS; i++) all = all && __atomic_load_n(f.idol[i], __ATOMIC_ACQUIRE);
    return all ? 2 : 1;
}
