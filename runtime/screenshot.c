// The player's screenshots (screenshot.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "screenshot.h"
#include "host.h"
#include "platform/platform.h"
#include "png_pack.h"

void vk_hdr_to_srgb8(const uint8_t *in, uint8_t *out, size_t px, int a2r);   // vk.h, which needs the Vulkan headers

enum { IDLE, ASKED, TAKEN };
static volatile int32_t state;
static volatile int32_t result;       // what screenshot_result hands out next
static char saved_name[128];          // written before result becomes 1, read before the next ask can change it
static struct { const uint8_t *px; uint32_t w, h; int format; } job;
static struct tm asked_at;            // the press, for the name

int screenshot_ask(void) {
    if (screenshot_busy()) return 0;
    plat_local_time(&asked_at);
    return plat_cas32(&state, ASKED, IDLE) == IDLE;
}
int screenshot_take(void) { return plat_cas32(&state, TAKEN, ASKED) == ASKED; }
int screenshot_busy(void) { return plat_cas32(&state, IDLE, IDLE) != IDLE; }

static void finish(int r) {
    plat_xchg32(&result, r);
    plat_xchg32(&state, IDLE);
}

void screenshot_fail(const char *why) {
    rt_log("screenshot: not saved: %s", why);
    finish(-1);
}

int screenshot_result(char *name, size_t cap) {
    if (!plat_cas32(&result, 0, 0)) return 0;
    int r = plat_xchg32(&result, 0);
    if (r > 0) snprintf(name, cap, "%s", saved_name);
    return r;
}

// ---- the file: screenshots/xcx-<version>-<date>-<time>.png beside the game, as the bug-reports folder is
static int make_path(char *path, size_t cap, char *name, size_t name_cap) {
    char dir[PLAT_PATH_MAX], version[48];
    if (!plat_exe_path(dir, sizeof dir) || !plat_last_sep(dir)) return 0;
    *plat_last_sep(dir) = 0;
    size_t v = 0;
    for (const char *s = rt_port_version; *s && v < sizeof version - 1; s++)
        version[v++] = (*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || strchr(".+-_", *s)
                           ? *s : '_';
    version[v] = 0;
    const struct tm t = asked_at;
    char base[112];
    snprintf(base, sizeof base, "xcx-%s-%04d%02d%02d-%02d%02d%02d", version, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
             t.tm_hour, t.tm_min, t.tm_sec);
    snprintf(path, cap, "%s/screenshots", dir);
    plat_file_mkdir_p(path);
    for (int i = 1; i < 100; i++) {   // more than one in a second: -2, -3, ...
        if (i == 1) snprintf(name, name_cap, "%s.png", base);
        else snprintf(name, name_cap, "%s-%d.png", base, i);
        if (snprintf(path, cap, "%s/screenshots/%s", dir, name) >= (int)cap) return 0;
        if (!plat_file_exists(path)) return 1;
    }
    return 0;
}

static void write_thread(void *arg) {
    (void)arg;
    plat_thread_priority(PLAT_PRIO_BELOW_NORMAL);
    const uint64_t t0 = plat_now_ns();
    const size_t px = (size_t)job.w * job.h;
    uint8_t *rgba = malloc(4 * px);
    if (!rgba) {
        screenshot_fail("out of memory");
        return;
    }
    if (job.format == SHOT_HDR_A2B10G10R10 || job.format == SHOT_HDR_A2R10G10B10) {
        vk_hdr_to_srgb8(job.px, rgba, px, job.format == SHOT_HDR_A2R10G10B10);
    } else {
        const int r = job.format == SHOT_BGRA ? 2 : 0;
        for (size_t i = 0; i < 4 * px; i += 4) {
            rgba[i] = job.px[i + (size_t)r];
            rgba[i + 1] = job.px[i + 1];
            rgba[i + 2] = job.px[i + 2 - (size_t)r];
        }
    }
    size_t n = 0;
    uint8_t *png = png_pack(rgba, job.w, job.h, &n);
    free(rgba);
    if (!png) {
        screenshot_fail("out of memory");
        return;
    }
    char path[PLAT_PATH_MAX * 2], name[sizeof saved_name];
    int ok = make_path(path, sizeof path, name, sizeof name) && plat_file_write_atomic(path, png, n);
    free(png);
    if (!ok) {
        screenshot_fail("the file could not be written");
        return;
    }
    rt_log("screenshot: screenshots/%s (%ux%u%s, %.1f MB, %u ms)", name, job.w, job.h,
           job.format >= SHOT_HDR_A2B10G10R10 ? ", from HDR" : "", (double)n / 1e6,
           (unsigned)((plat_now_ns() - t0) / 1000000));
    memcpy(saved_name, name, sizeof saved_name);
    finish(1);
}

void screenshot_flush(void) {
    for (int i = 0; i < 300 && screenshot_busy(); i++) plat_sleep_ms(10);
}

void screenshot_write(const uint8_t *px, uint32_t w, uint32_t h, int format) {
    job.px = px, job.w = w, job.h = h, job.format = format;
    if (!plat_thread_spawn(write_thread, NULL, "screenshot", 0)) screenshot_fail("no thread");
}
