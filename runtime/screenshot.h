// The player's screenshot key, F12 (idea discussion #567): the picture in the window as a PNG in the screenshots folder beside the
// game. The menu asks, the present copies the swapchain image (gfx_present.c), and a thread of its own converts, packs
// and writes it, so the game never waits for the file.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { SHOT_RGBA, SHOT_BGRA, SHOT_HDR_A2B10G10R10, SHOT_HDR_A2R10G10B10 };   // four bytes a pixel each

int screenshot_ask(void);      // the menu, on the present thread: a picture of the next present; 0 while the last one is still being written
int screenshot_take(void);     // the present: 1 once per ask; screenshot_write or screenshot_fail must follow
// Starts the thread that writes px (w * h * 4 bytes), which must stay as it is while screenshot_busy.
void screenshot_write(const uint8_t *px, uint32_t w, uint32_t h, int format);
void screenshot_fail(const char *why);
int screenshot_busy(void);     // from the ask until the file is written or given up
void screenshot_flush(void);   // the game is closing: waits for a picture not written yet, at most 3 s
// The outcome, once per picture: 1 saved (the file's name into name), -1 failed, 0 nothing new.
int screenshot_result(char *name, size_t cap);

#ifdef __cplusplus
}
#endif
