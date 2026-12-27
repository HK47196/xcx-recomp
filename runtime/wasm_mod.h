// What the game and a compiled WebAssembly mod (a library made from its .wasm) say to each other. The library's side is the shim
// it is built with, tools/wasm_mod/shim.c; the game checks abi and size before it uses one.
#pragma once
#include <stdint.h>

enum { WASM_MOD_ABI = 1 };

// Why a call did not return on its own. Below 100: wasm2c's own traps (out of bounds, deep recursion, division...).
enum { WASM_MOD_OK = 0, WASM_MOD_OUT_OF_STEPS = 100, WASM_MOD_BAD_POINTER, WASM_MOD_NO_STACK, WASM_MOD_NOT_LIVE,
       WASM_MOD_REFUSED /* the game said no, with a reason */, WASM_MOD_NO_MEMORY };

// What the mod asks the game for, answered at once. text is not ended by a 0.
enum { WASM_ASK_LOG = 1, WASM_ASK_HAS, WASM_ASK_LIMIT, WASM_ASK_FLAG, WASM_ASK_VALUE, WASM_ASK_SETTING, WASM_ASK_SET_FLAG, WASM_ASK_GIVE,
       WASM_ASK_TOAST };
typedef struct WasmModAsk {
    uint32_t what, len, a, b, c;
    const char *text;
} WasmModAsk;
typedef int (*WasmModAnswer)(void *mod, const WasmModAsk *ask, uint32_t *out);   // 0: the mod is stopped (WASM_MOD_REFUSED)

// An event's fields by number, as mod_calls.json names them for authors (EVENT_ROW); one the event does not have reads 0.
enum { WASM_FIELD_SEQ, WASM_FIELD_TIME, WASM_FIELD_ROW, WASM_FIELD_FAMILY, WASM_FIELD_KIND, WASM_FIELD_ZONE, WASM_FIELD_FROM, WASM_FIELDS };

// All of it is for one thread at a time. steps: how many the call may take (docs/wasm-mods.md says what one is).
typedef struct {
    uint32_t abi, size;
    // The names of the handlers the mod has ("init", "on_enemy_defeated"), NULL after the last.
    const char *const *handlers;
    void (*host)(WasmModAnswer answer, void *mod);   // who answers what it asks for: before its start
    int (*start)(uint32_t steps);                    // from the beginning, its memory as the file has it; after a stop, the only way back
    int (*call)(int handler, const uint32_t fields[WASM_FIELDS], uint32_t steps);   // one by its place in handlers; fields NULL: no event
    uint32_t (*steps_used)(void);                    // of the last call, for a log line
    uint32_t (*memory)(void);                        // bytes of its memory now
    void (*end)(void);                               // gives its memory back: before the library is closed, which alone would keep it
} WasmModApi;
// The library exports: const WasmModApi *wasm_mod_api(void);
