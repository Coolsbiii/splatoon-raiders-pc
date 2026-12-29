// A short on-screen message (the input recording's Mark confirmations, marks.c; the game's errors, ov_system.c), drawn by the menu overlay into the
// presented image in the top left corner. Never in a game texture shot: those read the game's own image.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Shows text (replacing a toast still shown) for 1.5 s. Any thread.
void menu_toast(const char *text);
// The same for ms milliseconds. text may have several lines.
void menu_toast_for(const char *text, unsigned ms);
// ui/menu.cpp menu_overlay_frame, present thread: whether a toast is shown now, and its drawing inside the ImGui frame.
int menu_toast_active(void);
void menu_toast_draw(float scale);

#ifdef __cplusplus
}
#endif
