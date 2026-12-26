// runtime/frame_rate.c's shared host 30 Hz timers on the patch page (sim pulse at +0x90, render Q32.32 phase pair at
// +0xa0..+0xaf with little-endian ticks alias at +0xac), run through the public entry points with minimal stubs.
// Built and run by tests/frame_rate_timers_test.py (one fresh process per scenario so function-local statics start
// clean). No game files.
#include <math.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *test_main_mem;

#include "../runtime/frame_rate.c"

#define MAIN_MEM_SIZE 0x2000000u
#define EV_STATE_OFF  0x1fefaf4u

static _Alignas(4096) uint8_t test_page[4096];
static int test_use_page = 1, test_xcx60_on = 1;
static const char *test_cfg_fps_limit = "60";
static const char *test_cfg_fps_unlock = NULL, *test_cfg_fps60 = NULL;
static unsigned test_cfg_ver = 1;
static int fails, checks;

uint64_t rt_guest_start_ns = 1000000000ull;
unsigned rt_trace = 0;

const char *cfg_get(const char *name) {
    if (!strcmp(name, "XCX_FPS_LIMIT")) return test_cfg_fps_limit;
    if (!strcmp(name, "XCX_CUTSCENE_30")) return "1";
    if (!strcmp(name, "XCX_FPS_UNLOCK")) return test_cfg_fps_unlock;
    if (!strcmp(name, "XCX_FPS60")) return test_cfg_fps60 ? test_cfg_fps60 : (test_xcx60_on ? "1" : "0");
    return NULL;
}
unsigned cfg_version(void) { return test_cfg_ver; }
double gfx_window_refresh_hz(void) { return 60.0; }
uint64_t kern_now_ns(void) { return 1000000000ull; }
int movie_playing(void) { return 0; }
void rt_log(const char *fmt, ...) { (void)fmt; }
int rt_patch_set(const char *name) {
    if (!test_use_page) return -1;
    return !strcmp(name, "xcx60") ? 0 : -1;
}
int rt_patch_enabled(int set) { return test_use_page && set == 0 && test_xcx60_on; }
void *rt_patch_page(void) { return test_use_page ? test_page : NULL; }

int plat_mem_read(uint64_t addr, void *out, size_t n) {
    uint64_t base = (uint64_t)(uintptr_t)test_main_mem;
    if (!test_main_mem || addr < base) return 0;
    uint64_t off = addr - base;
    if (off > MAIN_MEM_SIZE || n > MAIN_MEM_SIZE - off) return 0;
    memcpy(out, test_main_mem + off, n);
    return 1;
}

#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        checks++;                                                                                                     \
        if (!(cond)) {                                                                                                \
            fails++;                                                                                                  \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                               \
            printf(__VA_ARGS__);                                                                                      \
            puts("");                                                                                                 \
        }                                                                                                             \
    } while (0)

typedef struct {
    uint64_t old_q, new_q;
    uint32_t ticks, old_frac, new_frac;
} Pub;

static void seed_sentinels(void) {
    memset(test_page + 0x80, 0xa5, 0x10);   // uifit
    memset(test_page + 0x94, 0xa5, 0x0c);   // gap before render timer
    memset(test_page + 0xb0, 0xa5, 0x10);   // gap after render timer
}

static void check_sentinels(const char *where) {
    static const size_t ranges[][2] = {{0x80, 0x90}, {0x94, 0xa0}, {0xb0, 0xc0}};
    for (size_t r = 0; r < 3; r++)
        for (size_t o = ranges[r][0]; o < ranges[r][1]; o++)
            CHECK(test_page[o] == 0xa5, "%s: byte +0x%zx clobbered (0x%02x)", where, o, test_page[o]);
}

static Pub read_pub(void) {
    uint64_t old_q = atomic_load_explicit((_Atomic uint64_t *)(test_page + 0xa0), memory_order_acquire);
    uint64_t new_q = atomic_load_explicit((_Atomic uint64_t *)(test_page + 0xa8), memory_order_acquire);
    uint32_t ticks_word = 0;
    memcpy(&ticks_word, test_page + 0xac, sizeof ticks_word);   // byte-copy avoids overlapping atomic access
    CHECK((old_q >> 32) == 0, "old_q high 32 bits must be 0, got %#llx", (unsigned long long)old_q);
    CHECK(ticks_word == (uint32_t)(new_q >> 32), "ticks alias +0xac (%u) != new_q >> 32 (%u)",
          ticks_word, (unsigned)(new_q >> 32));
    return (Pub){old_q, new_q, ticks_word, (uint32_t)old_q, (uint32_t)new_q};
}

static uint32_t read_sim_ticks(void) {
    return atomic_load_explicit((_Atomic uint32_t *)(test_page + 0x90), memory_order_acquire);
}

static int64_t q32_delta(Pub p, uint32_t k) {
    return (int64_t)(((uint64_t)k * p.new_q + 0x80000000ull) >> 32) -
           (int64_t)(((uint64_t)k * p.old_q + 0x80000000ull) >> 32);
}

static double pub_step(Pub p) { return (double)(p.new_q - p.old_q) / 4294967296.0; }

static float read_page_4c(void) {
    uint32_t u = atomic_load_explicit((_Atomic uint32_t *)(test_page + 0x4c), memory_order_acquire);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static void set_event_state(uint32_t s) { memcpy(test_main_mem + EV_STATE_OFF, &s, 4); }

static void test_fixed(int fps) {
    seed_sentinels();
    char buf[16];
    snprintf(buf, sizeof buf, "%d", fps);
    test_cfg_fps_limit = buf;
    frame_step_init();
    check_sentinels("init");
    CHECK(read_sim_ticks() == 1u, "init +0x90 must be 1");
    Pub p0 = read_pub();
    CHECK(p0.old_q == 0ull && p0.new_q == (1ull << 32), "init render pair must be (0, 1<<32)");

    static const uint32_t ks[] = {1, 15, 20};
    static const int64_t fade15_120[] = {4, 4, 3, 4};
    int64_t tot[3] = {0, 0, 0}, sim_tot = 0;
    uint32_t prev_frac = 0;
    const uint64_t start = 1000000000ull;
    const int frames = (fps == 73 || fps == 144) ? 200000 : 1200;
    for (int i = 1; i <= frames; i++) {
        frame_step_cap_ns();
        uint64_t t = start + (uint64_t)llround((double)i * 1e9 / (double)fps);
        frame_step_present(t, 1);
        frame_step_game_tick();
        uint32_t st = read_sim_ticks();
        sim_tot += (int64_t)st;
        CHECK(sim_tot == (int64_t)30 * i / fps, "fps=%d frame=%d sim=%lld expected=%lld",
              fps, i, (long long)sim_tot, (long long)((int64_t)30 * i / fps));
        CHECK(read_page_4c() == (float)(30.0 / (double)fps), "fps=%d frame=%d +0x4c mismatch", fps, i);

        Pub p = read_pub();
        CHECK(p.old_frac == prev_frac, "fps=%d frame=%d broken continuity %u != %u", fps, i, p.old_frac, prev_frac);
        CHECK(p.new_q >= p.old_q, "fps=%d frame=%d new_q < old_q", fps, i);
        if (fps == 30) CHECK(p.old_q == 0ull && p.new_q == (1ull << 32) && st == 1u, "30fps frame %d drift", i);
        for (size_t j = 0; j < 3; j++) {
            int64_t d = q32_delta(p, ks[j]);
            CHECK(d >= 0, "fps=%d frame=%d k=%u negative delta %lld", fps, i, ks[j], (long long)d);
            tot[j] += d;
            double ideal = (double)i * 30.0 * (double)ks[j] / (double)fps;
            CHECK(fabs((double)tot[j] - ideal) <= 0.500001, "fps=%d frame=%d k=%u tot=%lld ideal=%.6f",
                  fps, i, ks[j], (long long)tot[j], ideal);
        }
        if (fps == 120 && i <= 4)
            CHECK(q32_delta(p, 15) == fade15_120[i - 1], "120fps k=15 frame %d got %lld",
                  i, (long long)q32_delta(p, 15));
        if (fps == 144 && (i == 4 || i == 5))
            CHECK(tot[1] == (i == 4 ? 12 : 16), "144fps k=15 frame %d tot=%lld", i, (long long)tot[1]);
        if (fps == 180 && (i == 5 || i == 6))
            CHECK(tot[1] == (i == 5 ? 12 : 15), "180fps k=15 frame %d tot=%lld", i, (long long)tot[1]);
        prev_frac = p.new_frac;
    }
    check_sentinels("fixed");
}

static void test_boundaries(void) {
    seed_sentinels();
    test_cfg_fps_limit = "180";
    frame_step_init();

    // Quantizer extremes.
    CHECK(xcx_render_frac_to_q32(nextafter(1.0, 0.0)) == UINT32_MAX, "near-1.0 must saturate to UINT32_MAX");
    CHECK(xcx_render_frac_to_q32(-0.1) == 0u, "negative frac must clamp to 0");

    // Near-1.0 phase + exact 1.0 step must preserve fraction bit-for-bit, then 0.25 carries cleanly.
    xcx_render_tick30_phase = nextafter(1.0, 0.0);
    xcx_render_tick30_frac_q32 = UINT32_MAX;
    atomic_store_explicit(&xcx_tick30_inc, 1.0, memory_order_release);
    xcx_render_timer_advance();
    Pub p = read_pub();
    CHECK(p.ticks == 1u && p.old_frac == UINT32_MAX && p.new_frac == UINT32_MAX,
          "exact 1.0 step at near-1.0 phase corrupted fraction (%u, %#x -> %#x)",
          p.ticks, p.old_frac, p.new_frac);
    atomic_store_explicit(&xcx_tick30_inc, 0.25, memory_order_release);
    xcx_render_timer_advance();
    p = read_pub();
    CHECK(p.ticks == 1u && p.old_frac == UINT32_MAX, "0.25 step after near-1.0 failed to carry");

    // Sim (+1e-9) vs render (strict floor()) policy at 180 fps step 6.
    frame_step_init();
    atomic_store_explicit(&xcx_tick30_inc, 30.0 / 180.0, memory_order_release);
    int64_t rsum15 = 0;
    for (int i = 1; i <= 6; i++) {
        xcx_render_timer_advance();
        frame_step_game_tick();
        p = read_pub();
        rsum15 += q32_delta(p, 15);
        uint32_t st = read_sim_ticks();
        CHECK(st == (uint32_t)(i == 6), "180fps sim step %d got %u", i, st);
        if (i == 6) CHECK(p.ticks == 0u && p.new_frac == UINT32_MAX && rsum15 == 15,
                          "180fps render step 6 expected raw 0, 0xffffffff, sum=15 (got %u, %#x, %lld)",
                          p.ticks, p.new_frac, (long long)rsum15);
    }

    // Defensive xcx_tick30_inc bounds.
    static const struct { double in, want; } bounds[] = {
        {NAN, 1.0}, {INFINITY, 1.0}, {-INFINITY, 1.0}, {0.0, 1.0}, {-5.0, 1.0}, {100.0, 30.0},
    };
    for (size_t i = 0; i < sizeof bounds / sizeof *bounds; i++) {
        atomic_store_explicit(&xcx_tick30_inc, bounds[i].in, memory_order_release);
        CHECK(xcx_tick30_inc_load() == bounds[i].want, "bound[%zu] got %.17g want %.17g",
              i, xcx_tick30_inc_load(), bounds[i].want);
    }
    check_sentinels("boundaries");
}

static void test_rates(void) {
    seed_sentinels();
    test_cfg_fps_limit = "60";
    frame_step_init();
    uint64_t t = 1000000000ull;
    t += frame_step_cap_ns();
    frame_step_present(t, 1);
    frame_step_game_tick();   // acc = 0.5
    CHECK(read_sim_ticks() == 0u, "60fps sim tick 1 expected 0");

    // Live cap change 60 -> 120: render uses new inc on the same present; sim keeps acc = 0.5 -> 0.75 -> 1.0.
    test_cfg_fps_limit = "120";
    test_cfg_ver++;
    t += 8333333ull;
    frame_step_present(t, 1);
    Pub p = read_pub();
    CHECK(p.old_frac == 0x80000000u && p.new_frac == 0xc0000000u && p.ticks == 0u,
          "live 60->120 present mismatch (%u, %#x -> %#x)", p.ticks, p.old_frac, p.new_frac);
    frame_step_game_tick();
    CHECK(read_sim_ticks() == 0u, "sim 60->120 tick 2 expected 0 (phase 0.75)");
    frame_step_game_tick();
    CHECK(read_sim_ticks() == 1u, "sim 60->120 tick 3 expected 1 (phase 0.0)");

    // Single off-cap 20 ms sample pulls the average away from 144 fps (0.208) and must apply on that very present.
    test_cfg_fps_limit = "144";
    test_cfg_ver++;
    t += frame_step_cap_ns();
    frame_step_present(t, 1);
    Pub prev = read_pub();
    t += 20000000ull;
    frame_step_present(t, 1);
    p = read_pub();
    float f4c = read_page_4c();
    CHECK(f4c > 0.30f && f4c < 0.40f, "off-cap 20ms sample +0x4c=%.6f", f4c);
    CHECK(p.old_frac == prev.new_frac && fabs(pub_step(p) - f4c) < 1e-6,
          "present must advance with newly measured inc (step=%.9f, +0x4c=%.9f)", pub_step(p), f4c);
    check_sentinels("rates");
}

static void test_cutscene(void) {
    seed_sentinels();
    test_cfg_fps_limit = "120";
    set_event_state(0);
    frame_step_init();
    uint64_t t = 1000000000ull;
    t += frame_step_cap_ns();
    frame_step_present(t, 1);
    frame_step_game_tick();
    CHECK(read_pub().new_frac == 0x40000000u && read_sim_ticks() == 0u, "pre-cutscene phase setup failed");

    set_event_state(2);
    for (int i = 0; i < 3; i++) {
        frame_step_cap_ns();
        t += 33333333ull;
        frame_step_present(t, 2);
        frame_step_game_tick();
        Pub p = read_pub();
        CHECK(p.ticks == 1u && p.old_frac == 0x40000000u && p.new_frac == 0x40000000u && read_sim_ticks() == 1u,
              "cutscene frame %d failed to preserve 0.25 phase", i);
    }

    set_event_state(0);
    for (int i = 1; i <= 3; i++) {
        t += frame_step_cap_ns();
        frame_step_present(t, 1);
        frame_step_game_tick();
        uint32_t want = (uint32_t)(i == 3);
        CHECK(read_pub().ticks == want && read_sim_ticks() == want, "post-cutscene frame %d expected %u", i, want);
    }
    check_sentinels("cutscene");
}

static void test_hitch(void) {
    seed_sentinels();
    test_cfg_fps_limit = "120";
    frame_step_init();
    uint64_t t = 1000000000ull;
    t += frame_step_cap_ns();
    frame_step_present(t, 1);
    Pub prev = read_pub();

    // Five 50 ms frames fill the averaging window at 20 fps (1.5 ticks/frame).
    for (int i = 0; i < 5; i++) {
        t += 50000000ull;
        frame_step_present(t, 1);
        Pub p = read_pub();
        CHECK(p.old_frac == prev.new_frac, "50ms frame %d broke continuity", i);
        prev = p;
    }
    CHECK(fabs(read_page_4c() - 1.5f) < 1e-4f, "expected 1.5 ticks/frame after five 50ms frames");
    // Fractional multi-tick simulation carry: 0.0 -> 1.5 (1, rem 0.5) -> 2.0 (2, rem 0.0).
    frame_step_game_tick();
    CHECK(read_sim_ticks() == 1u, "1.5-tick sim update 1 expected 1");
    frame_step_game_tick();
    CHECK(read_sim_ticks() == 2u, "1.5-tick sim update 2 expected 2");

    // Five 100 ms frames clamp to 1/15 s (2.0 ticks/frame) on render.
    for (int i = 0; i < 5; i++) {
        t += 100000000ull;
        frame_step_present(t, 1);
        Pub p = read_pub();
        CHECK(p.old_frac == prev.new_frac, "100ms frame %d broke continuity", i);
        if (i == 4) CHECK(p.ticks == 2u, "5th 100ms frame expected ticks==2, got %u", p.ticks);
        prev = p;
    }

    // Long gap (> 250 ms) resets averaging without breaking phase, then 120 fps resumes.
    t += 500000000ull;
    frame_step_present(t, 1);
    Pub p_gap = read_pub();
    CHECK(p_gap.old_frac == prev.new_frac, "500ms gap broke continuity");
    t += frame_step_cap_ns();
    frame_step_present(t, 1);
    Pub p_rec = read_pub();
    CHECK(p_rec.old_frac == p_gap.new_frac && fabs(pub_step(p_rec) - 0.25) < 1e-9 && read_page_4c() == 0.25f,
          "post-gap recovery to 120fps failed");
    check_sentinels("hitch");
}

static void test_independence(void) {
    seed_sentinels();
    test_cfg_fps_limit = "90";
    frame_step_init();
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 5; i++) {
        t += frame_step_cap_ns();
        frame_step_present(t, 1);
        CHECK(read_sim_ticks() == 1u, "present %d mutated sim +0x90", i);
    }
    Pub before = read_pub();
    uint32_t sim_sum = 0;
    for (int i = 0; i < 6; i++) {
        frame_step_game_tick();
        sim_sum += read_sim_ticks();
        Pub after = read_pub();
        CHECK(after.old_q == before.old_q && after.new_q == before.new_q, "sim tick %d mutated render pair", i);
    }
    CHECK(sim_sum == 2u, "90fps 6 sim ticks expected sum 2, got %u", sim_sum);
    check_sentinels("independence");
}

static void test_off(void) {
    seed_sentinels();
    test_xcx60_on = 0;
    test_cfg_fps_limit = "144";
    frame_step_init();
    uint64_t cap30 = (uint64_t)(1e9 / 30.0 + 0.5);
    CHECK(frame_rate_unlock_disabled() == 1, "off mode must report unlock disabled");
    CHECK(limit_hz == 30 && frame_step_limit_hz() == 30.0 && frame_step_cap_ns() == cap30,
          "off mode ignored fps_unlock=0: limit_hz=%d limit=%.1f cap=%llu", limit_hz, frame_step_limit_hz(),
          (unsigned long long)frame_step_cap_ns());
    test_cfg_fps_limit = "120";
    test_cfg_ver++;
    CHECK(frame_step_cap_ns() == cap30 && frame_step_limit_hz() == 30.0,
          "live fps_limit change bypassed off-mode 30 fps cap");
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 4; i++) {
        t += (uint64_t)(i + 1) * 7000000ull;
        frame_step_present(t, 1);
        frame_step_game_tick();
        Pub p = read_pub();
        CHECK(read_sim_ticks() == 1u && p.old_q == 0ull && p.new_q == (1ull << 32), "off mode frame %d changed slots", i);
    }
    check_sentinels("off");
}

static void test_restart_only(void) {
    seed_sentinels();
    test_xcx60_on = 1;
    test_cfg_fps_limit = NULL;
    test_cfg_fps_unlock = "1";
    frame_step_init();
    CHECK(frame_rate_unlock_disabled() == 0, "on mode must report unlock enabled");
    CHECK(limit_hz == 60 && frame_step_limit_hz() == 60.0, "unset fps_limit with xcx60 on must default to 60");
    test_cfg_fps_unlock = "0";
    test_cfg_fps60 = "0";
    test_cfg_ver++;
    frame_step_cap_ns();
    CHECK(limit_hz == 60 && frame_step_limit_hz() == 60.0,
          "live fps_unlock=0 / fps60=0 changed restart-only limit: limit_hz=%d limit=%.1f",
          limit_hz, frame_step_limit_hz());
    check_sentinels("restart_only");
}

static void test_no_page(void) {
    test_use_page = 0;
    test_xcx60_on = 0;
    test_cfg_fps_limit = NULL;
    test_cfg_fps60 = "0";
    CHECK(frame_step_limit_hz() == 0.0, "limit_hz before init must be 0");
    CHECK(frame_step_world_us() == -1, "world_us before first present must be -1");
    frame_step_init();
    frame_step_cap_ns();
    CHECK(frame_step_limit_hz() == 30.0, "unpatched unset fps_limit with XCX_FPS60=0 must be 30, got %.1f",
          frame_step_limit_hz());

    test_cfg_fps60 = "1";
    test_cfg_ver++;
    frame_step_cap_ns();
    CHECK(frame_step_limit_hz() == 60.0, "unpatched unset fps_limit with XCX_FPS60=1 must be 60, got %.1f",
          frame_step_limit_hz());

    test_cfg_fps_limit = "120";
    test_cfg_ver++;
    frame_step_cap_ns();
    CHECK(frame_step_limit_hz() == 60.0, "unpatched fps_limit=120 must cap to 60, got %.1f", frame_step_limit_hz());

    test_cfg_fps_limit = "display";
    test_cfg_ver++;
    frame_step_cap_ns();
    CHECK(frame_step_limit_hz() == 60.0, "unpatched fps_limit=display must cap to 60, got %.1f", frame_step_limit_hz());

    // First present sets world_us to 0 while still counting interval/60 s in game_us (1 tick at interval=1).
    uint64_t t = 1000000000ull;
    frame_step_present(t, 1);
    CHECK(frame_step_world_us() == 0, "first present must set world_us=0, got %lld", (long long)frame_step_world_us());
    CHECK(frame_step_ticks() == 1ull, "first present interval=1 must yield 1 tick, got %llu",
          (unsigned long long)frame_step_ticks());
    // Second present with interval=2 and a 200 ms hitch: world_us clamps to STEP_MAX_S (66667 us), game_us adds 2 ticks.
    t += 200000000ull;
    frame_step_present(t, 2);
    CHECK(frame_step_world_us() == 66667, "hitch must clamp world_us to STEP_MAX_S (66667 us), got %lld",
          (long long)frame_step_world_us());
    CHECK(frame_step_ticks() == 3ull, "interval=2 after interval=1 must yield 3 ticks, got %llu",
          (unsigned long long)frame_step_ticks());
    frame_step_game_tick();
    CHECK(!xcx_words && !xcx_tick30_word && !xcx_render_timer_words, "null page left pointers non-null");
}

static void test_clocks(void) {
    seed_sentinels();
    test_cfg_fps_limit = "120";
    CHECK(frame_step_limit_hz() == 0.0, "limit_hz before init must be 0");
    CHECK(frame_step_world_us() == -1, "world_us before first present must be -1");
    frame_step_init();
    CHECK(frame_step_limit_hz() == 120.0, "paced limit_hz at 120 must be 120, got %.1f", frame_step_limit_hz());
    test_cfg_fps_limit = "360";
    test_cfg_ver++;
    frame_step_cap_ns();
    CHECK(frame_step_limit_hz() == 360.0, "paced limit_hz at 360 must be 360, got %.1f", frame_step_limit_hz());

    // First present starts world_us at 0 while game_us already counts step_now (1/360 s here).
    uint64_t t = 1000000000ull;
    frame_step_present(t, 1);
    CHECK(frame_step_world_us() == 0, "first present world_us expected 0, got %lld", (long long)frame_step_world_us());
    CHECK(atomic_load_explicit(&game_us, memory_order_relaxed) == 2778ull,
          "first present game_us at 360 fps expected 2778, got %llu",
          (unsigned long long)atomic_load_explicit(&game_us, memory_order_relaxed));

    // A 500 ms gap resets the step average (keeps step_now) and clamps world_us delta to STEP_MAX_S (66667 us).
    t += 500000000ull;
    frame_step_present(t, 1);
    CHECK(frame_step_world_us() == 66667, "500ms hitch world_us expected 66667, got %lld",
          (long long)frame_step_world_us());
    CHECK(atomic_load_explicit(&game_us, memory_order_relaxed) == 5556ull,
          "game_us must keep step_now across reset, got %llu",
          (unsigned long long)atomic_load_explicit(&game_us, memory_order_relaxed));

    // Switch to 60 fps and verify ticks reach 6 after 6 frames (first two presents contributed 2/360 s).
    test_cfg_fps_limit = "60";
    test_cfg_ver++;
    for (int i = 0; i < 6; i++) {
        t += 16666667ull;
        frame_step_present(t, 1);
    }
    CHECK(frame_step_ticks() == 6ull, "expected 6 ticks after 6 frames at 60 fps, got %llu",
          (unsigned long long)frame_step_ticks());
    check_sentinels("clocks");
}

int main(int argc, char **argv) {
    test_main_mem = calloc(1, MAIN_MEM_SIZE);
    if (!test_main_mem || argc < 2) return 2;
    const char *name = argv[1];
    if (!strcmp(name, "fixed") && argc == 3) test_fixed(atoi(argv[2]));
    else if (!strcmp(name, "boundaries")) test_boundaries();
    else if (!strcmp(name, "rates")) test_rates();
    else if (!strcmp(name, "cutscene")) test_cutscene();
    else if (!strcmp(name, "hitch")) test_hitch();
    else if (!strcmp(name, "independence")) test_independence();
    else if (!strcmp(name, "off")) test_off();
    else if (!strcmp(name, "restart_only")) test_restart_only();
    else if (!strcmp(name, "no_page")) test_no_page();
    else if (!strcmp(name, "clocks")) test_clocks();
    else { printf("unknown scenario: %s\n", name); return 2; }
    free(test_main_mem);
    if (fails) { printf("%s: %d failure(s) in %d checks\n", name, fails, checks); return 1; }
    return 0;
}
