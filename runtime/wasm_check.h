// What is asked of a mod's .wasm before a compiler sees it, and the step limit put into the C wasm2c makes of it. The file comes
// from a stranger: both work on bytes in memory, do no I/O and refuse whatever they don't know. For wasm_build.c.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define WASM2C_VERSION "1.0.42"   // wasm_step_pass reads this version's C: another one is refused

extern const char *const wasm_export_names[];   // the handlers a mod may export for the game to call; NULL at the end

typedef struct {
    uint8_t *bytes;     // the module without its custom parts (names, debug data): free it
    size_t n;
    int imports;        // how many calls of the game's it asks for
    uint64_t exports;   // a bit for each of wasm_export_names it has
} WasmChecked;

// 1 with *out filled, 0 with why (a sentence's end: "it asks for host.x, which the game does not have"). What is inside a function
// is wasm2c's to judge.
int wasm_check(const uint8_t *data, size_t n, WasmChecked *out, char *why, size_t cap);

// The C with a step for each function entry and loop turn, one more for every 32 lines of C in it, so a long body can't hide work, and
// bulk memory calls counted by their bytes (tools/wasm_mod/shim.c has the macros). NULL with why; free it.
char *wasm_step_pass(const char *c, size_t n, size_t *out_n, char *why, size_t cap);
