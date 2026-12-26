// Makes the library of a mod's .wasm: the module is checked (wasm_check.h), wasm2c turns it into C, that gets its step limit, and Clang
// compiles it with our shim (wasm_kit.h). Nothing in the game calls it yet; tools/wasm_mod/build_mod.py does (docs/wasm-mods.md).
#pragma once
#include <stddef.h>

typedef struct {
    char clang[1300], wasm2c[1300], sysroot[1300];   // full paths; sysroot: Linux
    char id[80];        // which compiler this is: a library is named after it too
} WasmTools;

// One module, on the calling thread, into the folder out: <hash>.<dll or so> and a note that names it, <SHA-256 of the .wasm>.<dll or
// so>.json with "library", "sha256" (the library's), "builder" (wasm_kit_hash) and "compiler". 1 made, 0 with a sentence in why.
int wasm_build_one(const char *wasm, const char *out, const WasmTools *tools, char *why, size_t cap);
