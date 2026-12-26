// The library side of runtime/wasm_mod.h: wasm2c's C, after wasm_check.c's step pass, with what it needs, as one file.
#ifdef _WIN32
#define _WIN32_WINNT 0x0A00
#else
#define _GNU_SOURCE
#endif
#include "wasm-rt.h"
#include "wasm_mod.h"
#ifdef _WIN32
#include "guard_win.inc"
#include <windows.h>
#define EXPORT __declspec(dllexport)
static void stack_limits(uintptr_t *low, uintptr_t *high) {
    ULONG_PTR l, h;
    GetCurrentThreadStackLimits(&l, &h);
    *low = l, *high = h;
}
#else
#include "guard_linux.inc"
#include <pthread.h>
#define EXPORT __attribute__((visibility("default")))
// Asked once a thread: glibc allocates for the answer, and reads /proc for the first thread.
static void stack_limits(uintptr_t *low, uintptr_t *high) {
    static _Thread_local uintptr_t l, h;
    if (__builtin_expect(!h, 0)) {
        pthread_attr_t a;
        void *base = NULL;
        size_t size = 0;
        if (!pthread_getattr_np(pthread_self(), &a)) pthread_attr_getstack(&a, &base, &size), pthread_attr_destroy(&a);
        l = (uintptr_t)base, h = l + size;   // both 0 after a failure: no address is inside, so the call is refused
    }
    *low = l, *high = h;
}
#endif
#include <stddef.h>
#include <string.h>
enum { STACK = 64 << 10, SPARE = 64 << 10 /* the game answers the mod's calls on this stack */, CALL_COST = 32 };
// The counters lie right in front of the instance, which every function wasm2c writes has as `instance`: a thread-local or global
// lookup at each step would cost more than the step.
typedef struct {
    int64_t steps_left;
    char *stack_floor;
} Limits;
_Static_assert(sizeof(Limits) == 16, "in front of the instance without a gap");
#define LIMITS ((Limits *)(void *)instance - 1)
__attribute__((noreturn, cold, noinline)) static void stop(int code);
void wasm_rt_trap(wasm_rt_trap_t code) { stop((int)code); }
void wasm_rt_init(void) {}
bool wasm_rt_is_initialized(void) { return true; }
#define MOD_STEP(n) do { if (__builtin_expect((LIMITS->steps_left -= (n)) < 0, 0)) stop(WASM_MOD_OUT_OF_STEPS); } while (0)
#define MOD_STEP_N(n) do { if (__builtin_expect((LIMITS->steps_left -= 1 + ((uint64_t)(n) >> 6)) < 0, 0)) stop(WASM_MOD_OUT_OF_STEPS); } while (0)
#define MOD_ENTER() do { if (__builtin_expect((char *)__builtin_frame_address(0) < LIMITS->stack_floor, 0)) stop(WASM_RT_TRAP_EXHAUSTION); } while (0)
struct w2c_host;
#include MOD_C

static struct {
    _Alignas(16) Limits lim;
    w2c_mod inst;
    uint32_t steps_given;
    int live, was;   // was: inst holds memory to free
    void *save[2];
    const uint32_t *fields;
    WasmModAnswer answer;
    void *mod;
} m;
_Static_assert(offsetof(__typeof__(m), inst) == sizeof(Limits), "the counters lie in front of the instance");
static const uint32_t no_fields[WASM_FIELDS];
static void stop(int code) { guard_trap(m.save, code); }

static void cost(uint64_t size) {
    if ((m.lim.steps_left -= CALL_COST + (int64_t)size) < 0) stop(WASM_MOD_OUT_OF_STEPS);
}

// ---- What a mod may ask for: tools/data/mod_calls.json. The text is the mod's own memory, which nothing else writes while the game
// reads it.
static u32 ask(uint32_t what, u32 p, u32 n, u32 a, u32 b, u32 c) {
    cost(n);
    if ((uint64_t)p + n > m.inst.w2c_memory.size) stop(WASM_MOD_BAD_POINTER);
    const WasmModAsk k = {.what = what, .text = (const char *)m.inst.w2c_memory.data + p, .len = n, .a = a, .b = b, .c = c};
    uint32_t out = 0;
    if (!m.answer || !m.answer(m.mod, &k, &out)) stop(WASM_MOD_REFUSED);
    return out;
}
#define H struct w2c_host *h
void w2c_host_log(H, u32 p, u32 n) { (void)h, ask(WASM_ASK_LOG, p, n, 0, 0, 0); }
u32 w2c_host_has(H, u32 p, u32 n) { return (void)h, ask(WASM_ASK_HAS, p, n, 0, 0, 0); }
u32 w2c_host_limit(H, u32 p, u32 n) { return (void)h, ask(WASM_ASK_LIMIT, p, n, 0, 0, 0); }
u32 w2c_host_event_get(H, u32 field) { return (void)h, cost(0), field < WASM_FIELDS ? m.fields[field] : 0; }
u32 w2c_host_flag(H, u32 p, u32 n) { return (void)h, ask(WASM_ASK_FLAG, p, n, 0, 0, 0); }
u32 w2c_host_value(H, u32 p, u32 n) { return (void)h, ask(WASM_ASK_VALUE, p, n, 0, 0, 0); }
u32 w2c_host_setting(H, u32 p, u32 n) { return (void)h, ask(WASM_ASK_SETTING, p, n, 0, 0, 0); }
u32 w2c_host_action_flag(H, u32 p, u32 n, u32 v) { return (void)h, ask(WASM_ASK_SET_FLAG, p, n, v, 0, 0); }
u32 w2c_host_action_give(H, u32 type, u32 id, u32 count) { return (void)h, ask(WASM_ASK_GIVE, 0, 0, type, id, count); }
u32 w2c_host_action_toast(H, u32 p, u32 n) { return (void)h, ask(WASM_ASK_TOAST, p, n, 0, 0, 0); }
#undef H

// ---- The calls into the mod
__attribute__((noinline)) static int guarded(void (*fn)(void), uint32_t steps) {
    uintptr_t low, high;
    char *here = __builtin_frame_address(0);
    m.lim.steps_left = m.steps_given = steps;
    stack_limits(&low, &high);
    if ((uintptr_t)here < low || (uintptr_t)here > high || (uintptr_t)here - low < STACK + SPARE) return WASM_MOD_NO_STACK;   // nothing of the mod ran
    m.lim.stack_floor = here - STACK;
    const int code = guard_call(fn, m.save);
    if (__builtin_expect(code != 0, 0)) m.live = 0;
    return code;
}
#ifdef MOD_IMPORTS   // wasm2c leaves the host out for a module that asks for nothing
static void run_start(void) { wasm2c_mod_instantiate(&m.inst, NULL); }
#else
static void run_start(void) { wasm2c_mod_instantiate(&m.inst); }
#endif
// handlers.h, from wasm_build.c: MOD_HANDLERS is X(on_enemy_defeated) for each handler the module has.
#define X(name) static void run_##name(void) { w2c_mod_##name(&m.inst); }
MOD_HANDLERS
#undef X
#define X(name) run_##name,
static void (*const runs[])(void) = {MOD_HANDLERS};
#undef X
#define X(name) #name,
static const char *const handlers[] = {MOD_HANDLERS NULL};
#undef X

static void host(WasmModAnswer answer, void *mod) { m.answer = answer, m.mod = mod; }
static void end(void) {
    if (m.was) wasm2c_mod_free(&m.inst);
    memset(&m.inst, 0, sizeof m.inst), m.was = m.live = 0;
}
static int start(uint32_t steps) {
    end();
    m.was = 1, m.fields = no_fields;
    const int code = guarded(run_start, steps);
    if (code) return code;
    m.live = 1;
    return 0;
}
static int call(int handler, const uint32_t fields[WASM_FIELDS], uint32_t steps) {
    if (!m.live) return WASM_MOD_NOT_LIVE;
    m.fields = fields ? fields : no_fields;
    const int code = guarded(runs[handler], steps);
    m.fields = no_fields;
    return code;
}
static uint32_t steps_used(void) { return (uint32_t)(m.steps_given - m.lim.steps_left); }
static uint32_t memory(void) { return m.live ? (uint32_t)m.inst.w2c_memory.size : 0; }
EXPORT const WasmModApi *wasm_mod_api(void) {
    static const WasmModApi api = {WASM_MOD_ABI, sizeof api, handlers, host, start, call, steps_used, memory, end};
    return &api;
}
// WABT ends the program when the PC has no memory for the module, or goes on without looking: here the call ends.
#include <stdlib.h>
static void *zeroed(size_t n, size_t size) {
    void *p = calloc(n, size);
    if (!p && n) stop(WASM_MOD_NO_MEMORY);
    return p;
}
#define abort() stop(WASM_MOD_NO_MEMORY)
#define calloc zeroed
#include "wasm-rt-mem-impl.c"
#define WASM_RT_TABLE_OPS_FUNCREF
#include "wasm-rt-impl-tableops.inc"
