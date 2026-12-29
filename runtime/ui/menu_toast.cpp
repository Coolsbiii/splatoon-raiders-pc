// A short on-screen message drawn by the menu overlay (menu_toast.h).
#include <stdint.h>
#include <stdio.h>

#include "imgui.h"

extern "C" {
#include "platform/platform.h"
#include "ui/menu_toast.h"
}

enum { TOAST_MS = 1500, TOAST_BYTES = 512 };

static PlatMutex toast_lock = PLAT_MUTEX_INIT;
static char toast_text[TOAST_BYTES];
static volatile uint64_t toast_until;   // plat_now_ns at which it goes, 0 none

extern "C" void menu_toast(const char *text) { menu_toast_for(text, TOAST_MS); }

extern "C" void menu_toast_for(const char *text, unsigned ms) {
    plat_mutex_lock(&toast_lock);
    snprintf(toast_text, sizeof toast_text, "%s", text ? text : "");
    __atomic_store_n(&toast_until, plat_now_ns() + ms * 1000000ull, __ATOMIC_RELEASE);
    plat_mutex_unlock(&toast_lock);
}

extern "C" int menu_toast_active(void) {
    uint64_t until = __atomic_load_n(&toast_until, __ATOMIC_ACQUIRE);
    return until && plat_now_ns() < until;
}

// The top left corner: the performance overlay has the top right one.
extern "C" void menu_toast_draw(float scale) {
    if (!menu_toast_active()) return;
    char text[TOAST_BYTES];
    plat_mutex_lock(&toast_lock);
    snprintf(text, sizeof text, "%s", toast_text);
    plat_mutex_unlock(&toast_lock);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 sz = ImGui::CalcTextSize(text);
    float pad = 8 * scale;
    ImVec2 p(16 * scale, 16 * scale);
    dl->AddRectFilled(p, ImVec2(p.x + sz.x + pad * 2, p.y + sz.y + pad * 2), IM_COL32(0, 0, 0, 170), 4 * scale);
    dl->AddText(ImVec2(p.x + pad, p.y + pad), IM_COL32(255, 255, 255, 240), text);
}
