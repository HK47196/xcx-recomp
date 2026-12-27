// The player's screenshot (runtime/screenshot.c) without a GPU: made-up pictures go in, PNG files come out for
// tests/screenshot_test.py to read. argv[1]: the folder that stands for the game's.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "screenshot.h"
#include "platform/platform.h"

const char rt_port_version[] = "1.2.3+ab/cd";   // the slash can't be in a file name
static const char *folder;
static int fail_write, hdr_calls;

void rt_log(const char *fmt, ...) { (void)fmt; }
void plat_local_time(struct tm *t) { *t = (struct tm){.tm_year = 126, .tm_mon = 0, .tm_mday = 2, .tm_hour = 3, .tm_min = 4, .tm_sec = 5}; }
uint64_t plat_now_ns(void) { return 0; }
int plat_exe_path(char *out, size_t cap) { return snprintf(out, cap, "%s/xcx.exe", folder) < (int)cap; }
void plat_thread_priority(int prio) { (void)prio; }
void plat_sleep_ms(uint32_t ms) { (void)ms; }
void plat_file_mkdir_p(const char *path) { (void)path; }   // the test made it
int plat_file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}
int plat_file_write_atomic(const char *path, const void *data, size_t n) {
    FILE *f = fail_write ? NULL : fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n;
    return !fclose(f) && ok;
}
int plat_file_write(const char *path, const void *data, size_t n) { (void)path, (void)data, (void)n; return 0; }   // mod_zip.c's unpacker, not used
int plat_thread_spawn(PlatThreadFn fn, void *arg, const char *name, size_t stack) { (void)name, (void)stack; fn(arg); return 1; }
void vk_hdr_to_srgb8(const uint8_t *in, uint8_t *out, size_t px, int a2r) { (void)a2r; hdr_calls++; memcpy(out, in, 4 * px); }

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(int argc, char **argv) {
    enum { W = 61, H = 40 };
    static uint8_t px[W * H * 4];
    char name[128] = "";
    if (argc < 2) return 2;
    folder = argv[1];
    uint32_t seed = 1;   // the test makes the same picture
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            for (int c = 0; c < 4; c++) {
                seed = seed * 1103515245u + 12345u;
                px[4 * (y * W + x) + c] = y < 10 ? (uint8_t)(seed >> 16) : y < 25 ? (uint8_t)(3 * x + 5 * y + 40 * c) : 200;
            }
    CHECK(!screenshot_take() && !screenshot_busy() && !screenshot_result(name, sizeof name));
    static const int formats[] = {SHOT_RGBA, SHOT_BGRA, SHOT_HDR_A2B10G10R10};
    static const char *const names[] = {"xcx-1.2.3+ab_cd-20260102-030405.png", "xcx-1.2.3+ab_cd-20260102-030405-2.png",
                                        "xcx-1.2.3+ab_cd-20260102-030405-3.png"};
    for (int i = 0; i < 3; i++) {
        CHECK(screenshot_ask() && !screenshot_ask() && screenshot_busy());   // one at a time
        CHECK(screenshot_take() && !screenshot_take() && screenshot_busy());
        screenshot_write(px, W, H, formats[i]);
        CHECK(!screenshot_busy() && screenshot_result(name, sizeof name) == 1 && !strcmp(name, names[i]));
        CHECK(!screenshot_result(name, sizeof name));
    }
    CHECK(hdr_calls == 1);
    fail_write = 1;
    CHECK(screenshot_ask() && screenshot_take());
    screenshot_write(px, W, H, SHOT_RGBA);
    CHECK(screenshot_result(name, sizeof name) == -1 && !screenshot_busy() && screenshot_ask());
    return 0;
}
