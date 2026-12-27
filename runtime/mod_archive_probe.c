// Test hook: plan line "archive <starts> [frames]" (needs XCX_ARCHIVE_FAULTS=1): starts the archive reader that many times
// beside the running game and logs how long each took, with the game's frame times over the frames before, during and after; the
// starts come in blocks with quiet blocks of the same length between them, so other work on the PC shows in both; then a
// reader that crashes, one that hangs and one that takes all the memory it can get. docs: mod_archive.h.
#include <stdio.h>
#include <stdlib.h>

#include "mod_archive.h"
#include "platform/platform.h"
#include "host.h"
#include "test_hooks.h"

enum { STARTS_MAX = 1000, FRAMES_MAX = 20000, GAP_MS = 100, HANG_MS = 1000, BLOCK = 10, SLOW_MS = 25, SLOW_START_MS = 100 };
enum { IDLE, BEFORE, STARTS, PAUSES, FAULTS, AFTER, DONE, PHASES };
static const char *const phase_name[PHASES] = {"", "before", "during the starts", "in the pauses between", "during the faults", "after", ""};

static _Atomic int phase;
static int starts, frames;
static float frame_ms[PHASES][FRAMES_MAX];   // written by the frame function alone, read once their phase is over
static int frame_n[PHASES];
static uint64_t frame_last;

static int cmp_float(const void *a, const void *b) {
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static void stats(const char *what, float *ms, int n) {
    if (!n) {
        rt_log("archive probe: %s: nothing measured", what);
        return;
    }
    qsort(ms, (size_t)n, sizeof *ms, cmp_float);
    double sum = 0;
    int over = 0;
    for (int i = 0; i < n; i++) sum += ms[i], over += ms[i] > SLOW_MS;
    rt_log("archive probe: %s: n %d avg %.2f median %.2f p99 %.2f max %.2f ms, over %d ms: %d", what, n, sum / n, ms[n / 2],
           ms[(int)((n - 1) * 0.99f)], ms[n - 1], SLOW_MS, over);
}

static void one_fault(const char *request, uint32_t quiet_ms) {
    char answer[256];
    int code;
    uint64_t t = plat_now_ns();
    int r = mod_archive_ask(request, answer, sizeof answer, quiet_ms, &code);
    rt_log("archive probe: %s: result %d, exit code %d, answer \"%s\", %.0f ms", request, r, code, answer, (double)(plat_now_ns() - t) / 1e6);
}

static void probe_thread(void *unused) {
    (void)unused;
    static float took[STARTS_MAX], up[STARTS_MAX];
    int good = 0;
    float first = 0;
    uint64_t block = plat_now_ms();
    for (int i = 0; i < starts; i++) {
        char answer[256];
        int code;
        unsigned long long us = 0;
        uint64_t t = plat_now_ns();
        int r = mod_archive_ask("ping", answer, sizeof answer, 10000, &code);
        float ms = (float)((double)(plat_now_ns() - t) / 1e6);
        if (r == MOD_ARCHIVE_OK && !code && sscanf(answer, "{\"ok\": true, \"up_us\": %llu}", &us) == 1) {
            if (!good) first = ms;
            took[good] = ms, up[good++] = (float)us / 1000;
        } else {
            rt_log("archive probe: start %d failed: result %d, exit code %d, answer \"%s\"", i, r, code, answer);
        }
        if (ms > SLOW_START_MS) rt_log("archive probe: at %llu ms: start %d took %.1f ms", (unsigned long long)plat_now_ms(), i, ms);
        plat_sleep_ms(GAP_MS);
        if ((i + 1) % BLOCK == 0) {
            const uint64_t now = plat_now_ms();
            phase = PAUSES;
            plat_sleep_ms((uint32_t)(now - block));
            phase = STARTS;
            block = plat_now_ms();
        }
    }
    rt_log("archive probe: %d of %d starts answered, the first after %.1f ms", good, starts, first);
    stats("start to end of the process", took, good);
    stats("of it until main", up, good);
    phase = FAULTS;
    one_fault("crash", 10000);
    one_fault("hang", HANG_MS);
    one_fault("eat", 30000);
    one_fault("ping", 10000);
    phase = AFTER;
}

static void probe_frame(uint64_t frame) {
    (void)frame;
    const int p = phase;
    if (p == IDLE || p == DONE) return;
    const uint64_t now = plat_now_ns();
    if (frame_last && frame_n[p] < FRAMES_MAX) {
        const float ms = (float)((double)(now - frame_last) / 1e6);
        frame_ms[p][frame_n[p]++] = ms;
        if (ms > SLOW_MS) rt_log("archive probe: at %llu ms: a frame of %.1f ms, %s", (unsigned long long)plat_now_ms(), ms, phase_name[p]);
    }
    frame_last = now;
    if (p == BEFORE && frame_n[p] >= frames) {
        phase = STARTS;
        if (!plat_thread_spawn(probe_thread, NULL, "archive probe", 0)) phase = DONE;
    } else if (p == AFTER && frame_n[p] >= frames) {
        phase = DONE;
        for (int i = BEFORE; i <= AFTER; i++) {
            char what[64];
            snprintf(what, sizeof what, "frames %s", phase_name[i]);
            stats(what, frame_ms[i], frame_n[i]);
        }
        rt_log("archive probe: done");
    }
}

static int line_archive(const char *args, uint64_t frame) {
    (void)frame;
    const int p = phase;
    if (p == DONE) return 0;
    if (p != IDLE) return -1;
    frames = 600;
    if (sscanf(args, "%d %d", &starts, &frames) < 1 || starts < 1 || starts > STARTS_MAX || frames < 1 || frames > FRAMES_MAX) {
        rt_log("menu: test archive: \"%s\": archive <starts, 1 to %d> [frames]", args, STARTS_MAX);
        return 0;
    }
    phase = BEFORE;
    return -1;
}

void mod_archive_probe_init(void) {
    test_hooks_on_frame(probe_frame);
    test_plan_op("archive", line_archive);
}
