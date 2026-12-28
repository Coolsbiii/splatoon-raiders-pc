// Frame generation "auto" (vk_fgauto.cpp, frame_gen = auto, 120, 144 or 240): a picture for each refresh of the display,
// up to four a game frame, made from the last two finished pictures. Present thread only (vk_backend.c), but for
// vk_fgauto_drain (the exit too), vk_fgauto_wanted and vk_fgauto_shown (any thread).
#pragma once

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

int vk_fgauto_wanted(void);   // the setting asks for this mode (not off, not 2x)
// The game's frame src (GENERAL, fmt, w x h, crop {x, y, w, h} or NULL), all its writes submitted: records and submits
// its copy and the pictures made between the last frame and it. at: its display time from the pacer (kern_now_ns
// clock). 0: not run (off, not an 8-bit picture, no memory): the caller presents src itself.
int vk_fgauto_record(VkImage src, VkFormat fmt, int w, int h, const int crop[4], uint64_t at);
// Hands what the last vk_fgauto_record made to the display thread, which presents each picture at its time.
void vk_fgauto_queue(void);
// Waits until the display thread has shown everything, and forgets the last frame.
void vk_fgauto_drain(void);
int vk_fgauto_shown(void);    // pictures shown for the last game frame (1 with nothing made)

#ifdef __cplusplus
}
#endif
