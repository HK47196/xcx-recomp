// Test hooks: what lets a run drive the game with no player (a virtual gamepad, a test plan, pinned settings, clean
// pictures). docs/testing.md describes them for people writing tests.
//
// Off, they cost nothing measurable: every place on a hot path (per draw, per present, per frame, per input poll)
// is one TEST_HOOKS_ON() test of a global that is set once at start-up, the same pattern as FN_ENTER's g_fnprof
// (cpu.h), and the hooks' own code runs only behind it. tests/test_hooks_gate_test.py fails when a hot-path file
// calls into a hook without that test. The one check that is not ours: ImGui's own test-engine item hooks
// (IMGUI_ENABLE_TEST_ENGINE, tools/build_game.py) test ImGui's TestEngineHookItems flag at each item while the overlay
// lays out a frame; only a plan with a padpress line sets it. Built with -DXCX_NO_TEST_HOOKS (tools/build_game.py
// --no-test-hooks), TEST_HOOKS_ON() is the constant 0 and the compiler removes every TEST_HOOKS_ON() site, ImGui's
// hooks are not built, XCX_INI is not read, and the hook functions are left with no callers but two: main.c fnprof_hit
// calls test_fnrec_hit, reached only while g_fnprof is set, which only the fnrec plan line (never registered there)
// does; test_world_loaded stays in use: the input script's "every ... until world" lines (input.c) are not a test hook
// and work in every build.
// The weather pin's two sites (patch set "weather", recomp/patches-upd.txt) are not TEST_HOOKS_ON() sites: they are the
// patch sets' own switch test (rt_patch_on), off by default, and the generator writes them into every build, a
// --no-test-hooks one included.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "perfmon.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef XCX_NO_TEST_HOOKS
#define TEST_HOOKS_ON() 0
#else
extern int g_test_hooks;   // 1 when any key of a runtime/cfg_rows/test_*.inc file is set; set once by test_hooks_init
#define TEST_HOOKS_ON() __builtin_expect(g_test_hooks, 0)
#endif

// main.c, once the settings are read and the log is open: sets g_test_hooks and logs the keys that set it.
void test_hooks_init(void);
// A test key is set when its value in the environment is anything but empty or "0"; test keys are never read from
// xcx.ini. Every hook asks this, so a key means the same everywhere. Without XCX_INI, a run with the hooks on writes
// no settings file at all (cfg_hold_saves).
int test_key_set(const char *name);       // set in the environment, to anything but "" or "0"
const char *test_key(const char *name);   // its value from the environment, or NULL

// Once per presented frame, behind TEST_HOOKS_ON() (boot.c rt_frame_presented, on the guest render thread): the frame
// functions below, in the order they were added. Returns 1 when a test asks the game to quit (the plan ended).
int test_hooks_frame(uint64_t frame);
typedef void (*TestFrameFn)(uint64_t frame);
void test_hooks_on_frame(TestFrameFn fn);   // a hook's own per-frame work; at start-up, before the first frame
void test_hooks_request_quit(void);         // the next test_hooks_frame returns 1

// Test plan lines that live outside the menu (ui/menu.cpp has the plan's runner and its own lines; docs/testing.md
// lists them all). run gets the rest of the line and the presented frame, and returns 0 to go on with the next line
// at once, n > 0 to go on n frames later, or -1 to run this line again next frame. Added at start-up, before the plan
// is read (the menu reads it at its first frame). Plan lines run in the present (ui/menu.cpp menu_overlay_frame): the
// guest render thread, or the Vulkan replay thread with replay_async; state they share with a frame function (guest
// render thread) needs atomics.
typedef int (*TestPlanOp)(const char *args, uint64_t frame);
void test_plan_op(const char *name, TestPlanOp run);
TestPlanOp test_plan_find(const char *name);

// 1 once a save is loading or loaded: the game has shown the title and then started reading the world's files. Unlike
// romfs_game_in_world (which counts "not known yet" as in the world), it waits for the title first. Each call that
// finds the game outside the world records the title, so a caller that asks from the start sees the change: the test
// hooks at every present, and the input script's "every ... until world" lines in any build.
int test_world_loaded(void);

// Hide the game's UI (XCX_HIDE_UI=1, or the plan's "hideui on|off"): XCX draws its whole UI into the image it presents,
// after the scene, and the scene never draws there, so every draw whose first color target is a presented image is
// skipped. nvn_api_obj.c notes each presented image; vk_exec_draw.c asks per draw, only while g_test_hide_ui is set.
// Both behind TEST_HOOKS_ON().
extern int g_test_hide_ui;   // XCX_HIDE_UI set at start-up, then the plan's hideui lines
void test_hooks_note_present(const void *mem);
void test_hooks_window_reset(void);   // nvnWindowInitialize: a new window, so the list starts again
int test_hooks_ui_hidden(const void *target_mem);
void test_hooks_set_hide_ui(int on);
int test_hooks_hide_ui_on(void);

// The hooks' start-up, from boot.c behind TEST_HOOKS_ON() (each reads its keys and adds its frame work and plan lines).
void test_time_init(void);      // time_of_day.c: XCX_TIME_OF_DAY*, plan line "time"
void test_weather_init(void);   // weather.c, after rt_patches_init: XCX_WEATHER, plan line "weather"
void test_world_probe_init(void);   // world_probe.c: the camera, the party leader, warp, jump, spots, turn
int world_probe_jump_next(int on);  // on: the next warp line's move is a map jump, however near; 0 takes that back. What
                                    // was set before: still 1 when no such move was asked for
void test_perf_init(void);          // perf_step.c: the perf stepper, plan lines "perf" and "perfstep"
void test_avatar_init(void);        // test_avatar.c: plan lines "face", "facialhair", "hair" and "modify"
// perf_step.c, for the perf log (ui/menu.cpp perf_log_tick): each perflog line with its numbers; the stepped setting
// ("XCX_...", NULL with no run on) for the line's tag; the stepper box's text (0 with no run on; out may be NULL); the
// average, 99th percentile and worst of the newest frame times (how many there were)
void rt_perf_step_sample(const char *line, const PerfStats *s, float p99);
const char *rt_perf_step_setting(void);
int rt_perf_step_status(char *out, size_t n);
int rt_perf_step_frames(const PerfStats *s, int want, float *avg, float *p99, float *max);
void test_dev_grant_init(void);     // dev_grant.c: XCX_DEV_GRANT, a Skell, flight, items, named settings, ride
void test_fight_lab_init(void);     // fight_lab.c: plan line "lab", which changes a running fight
void test_save_meta_init(void);     // save_meta.c: XCX_SAVE_META*, plan line "meta"
void test_game_menu_init(void);     // game_menu.c: reads the game's main menu; plan lines gamemenu and gamemenupick
// game_menu.c's feeds, from load_menu.c's hooks and the mod menu behind TEST_HOOKS_ON(): the label setter (its Cpu, at entry),
// a hook's own text for a slot, and the menu's per-frame update (the menu object).
struct Cpu;
void game_menu_label(struct Cpu *c);
void game_menu_label_text(uint32_t level, uint32_t slot, const char *text);
void game_menu_update(uint64_t menu);
void dev_grant_frame(struct Cpu *c);       // dev_grant.c: XCX_DEV_GRANT's grants, from rt_dev_warp_frame behind TEST_HOOKS_ON()
void fight_lab_frame(struct Cpu *c);       // fight_lab.c: the plan line "lab"'s changes, the same way
void test_avatar_frame(struct Cpu *c);     // test_avatar.c: the calls of the plan lines "face" and "hair", the same way
void test_traces_init(void);        // test_traces.c: plan lines fnrec and watch
// save_meta.c, behind TEST_HOOKS_ON() (fs_host.c, a save written): the next present dumps the game data object
void save_meta_committed(void);
void save_meta_flush(void);   // ... and at the run's end (boot.c), behind TEST_HOOKS_ON(): the dumps still queued

// Debug traces (test_traces.c, docs/testing.md "Debug traces"). main.c fnprof_hit forwards every lifted function's
// entry here while a plan's fnrec window has g_fnprof set (cpu.h FN_ENTER tests that flag at every function entry).
void test_fnrec_hit(uint64_t addr, uint64_t lr, uint64_t x0);
void test_romfs_trace(const char *key);   // romfs_mods.c romfs_mod_declines: a path the game looks up (XCX_ROMFS_TRACE)

// What a draw is (test_draw.c): XCX_DRAW_HIDE, XCX_DRAW_CALLERS and the plan line framedump (the frame dump's captures
// on demand, vk_dump.c). test_draw_init reads the keys at start-up and sets the flags; each site tests TEST_HOOKS_ON()
// and then its flag.
extern int g_test_draw_hide;      // XCX_DRAW_HIDE has hashes
extern int g_test_draw_callers;   // XCX_DRAW_CALLERS: 1 instanced draws, 2 every draw
void test_draw_init(void);
// vk_exec_draw.c prepare_draw, per replayed draw: 1 when the draw's vertex or fragment shader (GfxShader, gfx.h) or its
// program's guest code (prog_t, nvn_obj.h) has a hash XCX_DRAW_HIDE names: the draw is skipped.
struct GfxShader;
int test_draw_hidden(const struct GfxShader *vs, const struct GfxShader *fs, const void *prog);
// nvn_api_cmd.c draw_caller, per recorded draw the mode tallies: the game's return address and the two above it on the
// frame-pointer chain (0 where the chain ends), the vertex or index count, the instances (-1 for an indirect draw).
void test_draw_caller(const uint64_t lr[3], int32_t count, int32_t inst);

// A picture of the presented frame a hook asks for (a saved spot's): boot.c rt_frame_presented writes it, without the
// menu's overlay.
void test_hooks_shot(const char *path);
char *test_hooks_take_shot(void);   // the path asked for, once (the caller frees it); NULL none

#ifdef __cplusplus
}
#endif
