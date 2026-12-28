#define MOD_MAIN_BASE module_base
#include <stdint.h>
static uint64_t module_base;
#include "../runtime/raiders_outfits.c"

#include <stdio.h>
#include <stdlib.h>

static int loaded;
int plat_mem_readable(uint64_t addr, uint64_t n) { (void)addr; (void)n; return loaded; }
void rt_log(const char *fmt, ...) { (void)fmt; }

static void put(uint64_t at, uint64_t v) { memcpy((void *)(uintptr_t)at, &v, sizeof v); }

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void) {
    // reserve the module's span, of which only the code and the pointer are written
    module_base = (uintptr_t)calloc(1, SAVE_HOLDER + 16);
    static uint8_t holder[0x120], save[0x1cb0], part[0x90], ring[8];
    static uint64_t pointer;
    CHECK(raiders_outfits(1) == 0);          // the game is not in memory yet
    loaded = 1;
    CHECK(raiders_outfits(1) == 0);          // another version's code
    memcpy((void *)(uintptr_t)(module_base + ANY_CONDITION), any_code, sizeof any_code);
    CHECK(raiders_outfits(1) == 0);          // no holder yet
    put(module_base + SAVE_HOLDER, (uintptr_t)&pointer);
    CHECK(raiders_outfits(1) == 0);
    pointer = (uintptr_t)holder;
    CHECK(raiders_outfits(1) == 0);          // no save loaded
    put((uintptr_t)holder + 0x110, (uintptr_t)save);
    CHECK(raiders_outfits(1) == 0);
    put((uintptr_t)save + 0x1ca8, (uintptr_t)part);
    CHECK(raiders_outfits(1) == 0);          // the array is not allocated
    put((uintptr_t)part + 0x78, (uintptr_t)ring);
    int32_t shape[3] = {4, 3, 3};            // capacity, first, count: the entries wrap round
    memcpy(part + 0x80, shape, sizeof shape);
    uint32_t *state = (uint32_t *)(void *)(holder + 0x118);
    *state = 0x120;

    CHECK(raiders_outfits(0) == 1);
    CHECK(!part[0x70] && *state == 0x120);   // asking changes nothing
    CHECK(raiders_outfits(1) == 2);
    CHECK(part[0x70] == 1 && ring[3] == 1 && ring[0] == 1 && ring[1] == 1);
    CHECK(!ring[2] && !ring[4]);
    CHECK(*state == 0x110);                  // the save is marked changed
    CHECK(raiders_outfits(0) == 2);
    ring[1] = 0;
    CHECK(raiders_outfits(0) == 1);
    puts("raiders outfits: ok");
    return 0;
}
