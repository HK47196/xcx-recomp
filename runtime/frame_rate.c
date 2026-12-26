// Adapted from MacNativeGames games/totk/runtime/game_patches.c @ ebe621d (MIT, Copyright (c) 2026 MacNativeGames
// contributors): runtime_frame_step_update (2338bb0: no 1/120 s floor).
// Frame rate: the frame limit and measured display-interval stepping for XCX 2.0.0 (patch set xcx60 in
// recomp/patches-upd.txt), with a whole-vsync 30/60 fps fallback when unpatched.
//
// The sample is the display time the pacer gives each present (nvnQueuePresentTexture), so the step follows the
// frames as shown, pacing waits included. With xcx60 enabled, the pacer holds a frame to the frame limit
// (nvn_api_obj.c present_period, XCX_FPS_LIMIT) and switches back to 30 fps (2 vsyncs of 1/60 s) in cutscenes and
// movies unless XCX_CUTSCENE_30 says otherwise.
//
// The world clock (frame_step_world_us) starts at 0 on the first present and sums display intervals (capped at
// STEP_MAX_S). Recorded and scripted input (input.c) runs on it, so a replay presses at the same game time at any
// frame rate. XCX_TRACE=perf adds a line per 120 presents: fps and interval counts.
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "gfx.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define STEP_SAMPLES 5
#define STEP_MAX_S (1.0 / 15.0)    // longest step; a longer frame slows the game down
#define STEP_RESET_S 0.25          // a gap this long (loading, a debugger) restarts the average
#define STEP_FIRST_S (1.0 / 60.0)

static double step_now = STEP_FIRST_S;   // the step the patch page holds: what the game steps each frame
static uint64_t last_ns;
static double samples[STEP_SAMPLES];
static unsigned sample_count, sample_next;

static void frame_limit_live(void);

// XCX 2.0.0 (recomp/patches-upd.txt, set xcx60): the game runs one vsync per frame and its vsync period, frame-rate
// pick and 1/30 s constant read the patch page, +0x40 the period and +0x44 the rate, so the game steps one period per
// frame; +0x4c is 30 / frame rate, the step of the updates that count 30 fps frames. In play the period is the
// measured frame time (the 5-frame average of display intervals, at most 1/15 s, frame_step_present), so the game
// keeps real time when frames miss the limit; in cutscenes it is 1/60 s with 2 vsyncs a frame, as on the console.
// +0x48 is the game limiter's wait, the frame time of the limit; the pacer shows frames at the limit. +0x78 is 1 / the
// frame rate shown (1/30 s in a cutscene), the step of the UI root. +0x80..+0x8f are the interface limits (resolution.c
// ui_fit_init). Two clocks count 30 Hz frames from the same 30 / fps as +0x4c, in double so rounding the float does not move
// tick boundaries. +0x90 is the whole ticks this game update (dev_warp.c
// rt_dev_warp_frame). +0xa0 and +0xa8 are the render phase before and after a present, in Q32.32: +0xa0 holds only the
// fraction, +0xa8 adds the whole ticks crossed (aliased at +0xac). Consumers of step k compute round(k * after) -
// round(k * before), so consecutive steps carry their rounding forward. Each clock is read on the thread that advances
// it; the two render words are stored separately. The guest reads each word whole.
static int xcx_rate = -2;
static _Atomic uint32_t *xcx_words;
enum { XCX_SIM_TICK30_PAGE = 0x90, XCX_RENDER_TIMER_PAGE = 0xa0 };
_Static_assert(XCX_SIM_TICK30_PAGE >= 0x90 && XCX_SIM_TICK30_PAGE + 4 <= XCX_RENDER_TIMER_PAGE &&
               XCX_RENDER_TIMER_PAGE % 8 == 0 && XCX_RENDER_TIMER_PAGE + 16 <= 0x100,
               "30 Hz timers must fit between the interface limits and grass");
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "render timer +0xac whole-tick alias requires little-endian layout"
#endif
static _Atomic uint32_t *xcx_tick30_word;          // patch page +0x90: whole 30 Hz ticks (sim thread)
static _Atomic double xcx_tick30_inc = 1.0;        // 30.0 / fps (paired with +0x4c)
static double xcx_tick30_acc;                      // main simulation thread only (frame_step_game_tick)
static _Atomic uint64_t *xcx_render_timer_words;   // patch page +0xa0 (old_q32), +0xa8 (new_q32; +0xac ticks)
static double xcx_render_tick30_phase;             // [0, 1) fractional 30 Hz phase (present thread only)
static uint32_t xcx_render_tick30_frac_q32;        // last published Q0.32 fraction (present thread only)
static int xcx_cut;   // a cutscene runs at 30 fps: the step stays 1/30 s

static double xcx_tick30_inc_load(void) {
    double inc = atomic_load_explicit(&xcx_tick30_inc, memory_order_acquire);
    if (!isfinite(inc) || inc <= 0.0) return 1.0;
    return inc > 30.0 ? 30.0 : inc;
}

static inline uint32_t xcx_render_frac_to_q32(double frac) {
    if (!(frac > 0.0)) return 0u;
    double scaled = floor(frac * 4294967296.0 + 0.5);
    return scaled >= 4294967296.0 ? 0xffffffffu : (uint32_t)scaled;
}

static void xcx_render_timer_advance(void) {
    double inc = xcx_tick30_inc_load();
    // Split whole and fractional parts so exact integer steps preserve the phase bit-for-bit.
    double whole = floor(inc);
    double frac = inc - whole;
    double next = xcx_render_tick30_phase + frac;
    double carry = floor(next);
    double after = next - carry;
    uint32_t ticks = (uint32_t)(whole + carry);
    uint32_t old_q = xcx_render_tick30_frac_q32;
    uint32_t new_q = frac == 0.0 ? old_q : xcx_render_frac_to_q32(after);
    xcx_render_tick30_phase = after;
    xcx_render_tick30_frac_q32 = new_q;
    atomic_store_explicit(&xcx_render_timer_words[0], (uint64_t)old_q, memory_order_release);
    atomic_store_explicit(&xcx_render_timer_words[1], ((uint64_t)ticks << 32) | (uint64_t)new_q, memory_order_release);
}

void frame_step_game_tick(void) {
    if (!xcx_words) return;
    double inc = xcx_tick30_inc_load();
    xcx_tick30_acc += inc;
    // At rates such as 73 and 180 fps the last addition can land just short of a whole tick.
    uint32_t t = (uint32_t)(xcx_tick30_acc + 1e-9);
    xcx_tick30_acc -= (double)t;
    if (xcx_tick30_acc < 0.0) xcx_tick30_acc = 0.0;
    atomic_store_explicit(xcx_tick30_word, t, memory_order_release);
}

static void xcx_rate_store(double hz, double fps) {   // hz: the game's vsync rate; fps: frames per second shown
    static double stored, stored_fps;
    if (hz == stored && fps == stored_fps) return;
    stored = hz;
    stored_fps = fps;
    step_now = 1.0 / fps;
    double inc = 30.0 / fps;
    float rate = (float)hz, period = (float)(1.0 / hz), ticks = (float)inc;
    uint32_t r, p, t;
    memcpy(&r, &rate, 4);
    memcpy(&p, &period, 4);
    memcpy(&t, &ticks, 4);
    atomic_store_explicit(&xcx_words[0], p, memory_order_release);
    atomic_store_explicit(&xcx_words[1], r, memory_order_release);
    atomic_store_explicit(&xcx_words[3], t, memory_order_release);   // +0x4c
    atomic_store_explicit(&xcx_tick30_inc, inc, memory_order_release);
    float frame = (float)(1.0 / fps);
    uint32_t f;
    memcpy(&f, &frame, 4);
    atomic_store_explicit(&xcx_words[14], f, memory_order_release);   // +0x78: the time one frame shows
}

static void xcx_wait_store(double seconds) {
    float w = (float)seconds;
    uint32_t b;
    memcpy(&b, &w, 4);
    atomic_store_explicit(&xcx_words[2], b, memory_order_release);   // +0x48
}

// The game's frame interval in vsyncs (main+0x1d943a0, the variable of the setter main+0x13a2fd8; 1.0.1's
// main+0x1da33a0, which the 60FPS mod's cheat sets to 2 in cutscenes): 1, or 2 in a cutscene with the vsync period
// at 1/60 s, so a cutscene runs exactly as on the console at 30 fps: lip sync counts vsyncs.
static void xcx_interval_store(int n) {
    static int stored = 1;
    if (n == stored) return;
    stored = n;
    __atomic_store_n((uint32_t *)(uintptr_t)(MOD_MAIN_BASE + 0x1d943a0), (uint32_t)n, __ATOMIC_RELEASE);
    rt_log("frame rate: %s", n == 2 ? "cutscene, 30 fps (2 vsyncs of 1/60 s)" : "limit again");
}

int frame_rate_paced(void) { return xcx_words != NULL; }
int frame_rate_unlock_disabled(void) { return xcx_rate >= 0 && !xcx_words; }

// Cutscenes and pre-rendered movies run at 30 fps, as the console runs them: their text and animation advance per frame (a movie's subtitles ran
// ahead of the picture at 120 fps). A movie is a live host decoder (ov_movie.c movie_playing). The game's event state, a 32-bit field at
// main+0x1fefaf4 (+0xcc of the object at main+0x1fefa28, getter main+0xcc5a0), is 0 in normal play and 2 or more
// while a cutscene plays, as the 1.0.1 60FPS mod's cheat reads it (1.0.1 main+0x1ffeaf4). XCX_CUTSCENE_30=0 keeps the
// limit in cutscenes; XCX_CUTSCENE_30=mixed keeps it in state 3 and runs 30 fps in state 4 and in movies only, as the
// mod's "60-30FPS Cutscenes" variant (its cheat: state 3 one vsync per frame, state 4 two).
static int xcx_cutscene(void) {
    static int mode = -1;   // 0 off, 1 every cutscene, 2 mixed
    if (mode < 0) {
        const char *e = cfg_get("XCX_CUTSCENE_30");
        mode = !e ? 1 : !strcmp(e, "mixed") ? 2 : strcmp(e, "0") != 0;
    }
    if (!mode) return 0;
    if (movie_playing()) return 1;
    uint32_t state;
    if (!plat_mem_read(MOD_MAIN_BASE + 0x1fefaf4, &state, 4)) return 0;
    static uint32_t last = 0;
    if (state != last) rt_log("frame rate: event state %u -> %u", last, state), last = state;
    return mode == 2 ? state == 4 : state >= 2;
}

void frame_step_init(void) {
    xcx_rate = rt_patch_set("xcx60");
    atomic_store_explicit(&xcx_tick30_inc, 1.0, memory_order_release);
    xcx_tick30_acc = 0.0;
    xcx_render_tick30_phase = 0.0;
    xcx_render_tick30_frac_q32 = 0u;
    // +0x4c starts at 1.0 (30 fps frames step one each) in every mode: the cheats' per-run steps (tools/cheats.py
    // pace_words) read it whether set xcx60 is on or not, and xcx_rate_store keeps it at 30 / frame rate when it is.
    // +0x90 starts at 1u and +0xa0/+0xa8 start at (0, 1 << 32) so shared 30 Hz consumers stay at one tick when off.
    uint8_t *page = rt_patch_page();
    if (page) {
        uint32_t one = 0x3f800000;   // 1.0f
        atomic_store_explicit((_Atomic uint32_t *)(page + 0x4c), one, memory_order_release);
        xcx_tick30_word = (_Atomic uint32_t *)(page + XCX_SIM_TICK30_PAGE);
        atomic_store_explicit(xcx_tick30_word, 1u, memory_order_release);
        xcx_render_timer_words = (_Atomic uint64_t *)(page + XCX_RENDER_TIMER_PAGE);
        atomic_store_explicit(&xcx_render_timer_words[0], 0ull, memory_order_release);
        atomic_store_explicit(&xcx_render_timer_words[1], 1ull << 32, memory_order_release);
    }
    if (page && rt_patch_enabled(xcx_rate)) {
        xcx_words = (_Atomic uint32_t *)(page + 0x40);
        xcx_rate_store(60, 60);
        xcx_wait_store(1.0 / 60);
        frame_limit_live();
        rt_log("frame rate: one vsync per frame, the game steps the measured frame time (5-frame average of display "
               "intervals, at most 1/15 s)");
        return;
    }
    if (xcx_rate >= 0) {
        const char *req = cfg_get("XCX_FPS_LIMIT");
        frame_limit_live();
        if (req && *req && strcmp(req, "30"))
            rt_log("frame rate: xcx60 patches disabled at boot; ignoring fps_limit=%s and capping at 30 fps", req);
        else
            rt_log("frame rate: xcx60 patches disabled at boot; shipping 30 fps whole-vsync steps");
    } else {
        rt_log("frame rate: no patch table, shipping 30 fps whole-vsync steps");
    }
}

// The frame limit (menu, XCX_FPS_LIMIT, live): 30, 60, 120, 144, any whole rate from 30 to 360, or display (the
// refresh rate of the window's monitor). With xcx60 enabled, the pacer holds frames to the limit; disabled at boot,
// the cap stays at 30 fps until restart. Without a patch table, unset XCX_FPS60=0 means 30 and limits above 60 stop
// at 60.
#define LIMIT_MIN_HZ 30
#define LIMIT_MAX_HZ 360
static unsigned limit_seen;
static int limit_read;
static int limit_hz = -1;   // 0: display; -1 before the first read

static int limit_parse(void) {
    const char *e = cfg_get("XCX_FPS_LIMIT");
    if (xcx_rate >= 0) {
        // On XCX 2.0.0, the boot-time xcx60 state wins: disabled stays capped at 30 fps even if fps_limit is set,
        // and enabled defaults to 60 without letting live changes to the restart-only switch take effect.
        if (frame_rate_unlock_disabled()) return 30;
        if (!e || !*e) return 60;
    } else if (!e || !*e) {
        const char *old = cfg_get("XCX_FPS60");
        return old && !strcmp(old, "0") ? 30 : 60;
    }
    if (!strcmp(e, "display")) return 0;
    char *end;
    long n = strtol(e, &end, 10);
    if (!*end && n >= LIMIT_MIN_HZ && n <= LIMIT_MAX_HZ) return (int)n;
    rt_log("frame rate: XCX_FPS_LIMIT=%s is not 30..360 or display; 60", e);
    return 60;
}

static void frame_limit_live(void) {
    unsigned v = cfg_version();
    if (limit_read && v == limit_seen) return;
    limit_read = 1;
    limit_seen = v;
    int hz = limit_parse();
    if (hz == limit_hz) return;
    limit_hz = hz;
    if (xcx_words && !xcx_cut) {
        double r = hz ? hz : gfx_window_refresh_hz();
        r = r < LIMIT_MIN_HZ ? 60 : r > LIMIT_MAX_HZ ? LIMIT_MAX_HZ : r;
        xcx_rate_store(r, r);
    }
    if ((hz > 60 || hz == 0) && !xcx_words)
        rt_log("frame rate: no patch table; limits above 60 capped at 60 fps");
    else if (hz) rt_log("frame rate: limit %d fps", hz);
    else if (gfx_window_refresh_hz() > 0) rt_log("frame rate: limit at the monitor's refresh rate (%.3f Hz now)", gfx_window_refresh_hz());
    else rt_log("frame rate: limit at the monitor's refresh rate (60 until the window measures it)");
}

uint64_t frame_step_cap_ns(void) {
    frame_limit_live();
    double hz = limit_hz ? limit_hz : gfx_window_refresh_hz();
    if (hz < LIMIT_MIN_HZ) hz = 60;   // display rate unknown (no window yet)
    if (hz > LIMIT_MAX_HZ) hz = LIMIT_MAX_HZ;
    if (xcx_words) {   // every frame: the cutscene state, and for "display" the window's measured rate, which settles late
        int cut = hz > 30 && xcx_cutscene();
        if (cut != xcx_cut) sample_count = sample_next = 0;   // the average starts again at the new rate
        if (cut) xcx_rate_store(60, 30);
        else if (xcx_cut || !sample_count) xcx_rate_store(hz, hz);   // until frame_step_present has samples again
        xcx_cut = cut;
        xcx_interval_store(cut ? 2 : 1);
        if (cut) hz = 30;
        xcx_wait_store(1.0 / hz);
    }
    return (uint64_t)(1e9 / hz + 0.5);
}

// The frame rate the limit gives, for the performance overlay: the setting, the monitor's rate for "display", 60 at
// most without the xcx60 patch table; 0 before the first frame read the setting.
double frame_step_limit_hz(void) {
    int hz = limit_hz;
    if (hz < 0) return 0;
    double r = hz ? hz : gfx_window_refresh_hz();
    if (r < LIMIT_MIN_HZ) r = 60;
    return !xcx_words && r > 60 ? 60 : r > LIMIT_MAX_HZ ? LIMIT_MAX_HZ : r;
}

// ---- XCX_TRACE=perf speed lines
static uint64_t win_t0, win_frames, win_hist[4];   // win_hist: frames by present interval 1, 2, 3+ ([0] unused)

static void speed_report(uint64_t now, int interval) {
    if (!win_t0) {
        win_t0 = now;
        return;
    }
    win_frames++;
    win_hist[interval < 1 ? 1 : interval > 3 ? 3 : interval]++;
    if (win_frames < 120) return;
    double wall = (double)(now - win_t0) * 1e-9;
    rt_log("fps: %llu frames in %.3f s (%.1f fps), %s; interval 1/2/3+ %llu/%llu/%llu",
           (unsigned long long)win_frames, wall, (double)win_frames / wall,
           xcx_words ? "paced" : "whole-vsync steps",
           (unsigned long long)win_hist[1], (unsigned long long)win_hist[2], (unsigned long long)win_hist[3]);
    win_t0 = now;
    win_frames = 0;
    memset(win_hist, 0, sizeof win_hist);
}

typedef struct {
    double sum, comp;
} KahanClock;

static inline double kahan_add(KahanClock *k, double x) {
    double y = x - k->comp;
    double t = k->sum + y;
    k->comp = (t - k->sum) - y;
    k->sum = t;
    return t;
}

static inline void kahan_reset(KahanClock *k) {
    k->sum = 0.0;
    k->comp = 0.0;
}

static _Atomic int64_t world_us = -1;
static _Atomic uint64_t game_us;   // game time stepped since the first present (frame_step_ticks)
static KahanClock game_sec, world_sec;
static uint64_t presents;

int64_t frame_step_world_us(void) { return atomic_load_explicit(&world_us, memory_order_relaxed); }
uint64_t frame_step_ticks(void) {
    // +30 compensates up to -0.5 us rounding in llround(sec * 1e6) so exact multiples of 1/60 s
    // (e.g. 33333 us at 60/120/180 fps) do not truncate down by one tick.
    return (atomic_load_explicit(&game_us, memory_order_relaxed) * 60 + 30) / 1000000;
}

static void world_clock(double dt) {
    presents++;
    int64_t w = atomic_load_explicit(&world_us, memory_order_relaxed);
    if (w < 0) {
        rt_log("frame step: world clock starts at present %llu, %.2f s after the guest started",
               (unsigned long long)presents, rt_guest_start_ns ? (kern_now_ns() - rt_guest_start_ns) / 1e9 : 0.0);
        kahan_reset(&world_sec);
        atomic_store_explicit(&world_us, 0, memory_order_relaxed);
        return;
    }
    double step = dt > STEP_MAX_S ? STEP_MAX_S : dt;
    if (step < 0.0) step = 0.0;
    double s = kahan_add(&world_sec, step);
    atomic_store_explicit(&world_us, (int64_t)llround(s * 1e6), memory_order_relaxed);
}

void frame_step_present(uint64_t display_ns, int interval) {
    frame_limit_live();
    double dt = last_ns ? (double)(display_ns - last_ns) * 1e-9 : 0;
    if (xcx_words && last_ns) {
        if (dt > STEP_RESET_S || dt < 0.001) {
            sample_count = sample_next = 0;
        } else {
            if (dt > STEP_MAX_S) dt = STEP_MAX_S;
            samples[sample_next++ % STEP_SAMPLES] = dt;
            if (sample_count < STEP_SAMPLES) sample_count++;
            if (!xcx_cut) {
                double sum = 0;
                for (unsigned i = 0; i < sample_count; i++) sum += samples[i];
                double step = sum / sample_count;
                double measured_hz = 1.0 / step;
                // Snap steady capped live play (+/-0.5% of any explicit limit_hz) to exact target Hz so
                // +0x40/+0x4c/+0x78 stay exact (e.g. 1.0f at 30, 0.5f at 60, 0.25f at 120) and frame-stepped
                // countdowns and accumulators do not slip by an extra frame from tiny OS sleep jitter.
                if (limit_hz > 0) {
                    double target = (double)limit_hz;
                    if (measured_hz >= target * 0.995 && measured_hz <= target * 1.005) measured_hz = target;
                }
                xcx_rate_store(measured_hz, measured_hz);
            }
        }
    }
    if (xcx_words) xcx_render_timer_advance();
    last_ns = display_ns;
    // The game clock of untimed script lines: what the game stepped this frame, the patch page's step when paced
    // (kept through a reset), whole vsyncs without it.
    double game = xcx_words ? step_now : (interval > 0 ? interval : 1) / 60.0;
    double gs = kahan_add(&game_sec, game > 0.0 ? game : 0.0);
    atomic_store_explicit(&game_us, (uint64_t)llround(gs * 1e6), memory_order_relaxed);
    world_clock(dt);
    if (rt_trace & RT_TRACE_PERF) speed_report(display_ns, interval);
}
