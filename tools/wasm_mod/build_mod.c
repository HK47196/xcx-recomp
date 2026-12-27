// The game's own builder (runtime/wasm_build.c) as a library for build_mod.py and the tests, without the game around it.
#include "wasm_build.h"
#include <stdarg.h>
#include <stdio.h>

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}   // asked by the platform file's exit

int build_one(const char *wasm, const char *out, const char *clang, const char *wasm2c, const char *sysroot, const char *id, char *why, size_t cap) {
    WasmTools t;
    snprintf(t.clang, sizeof t.clang, "%s", clang), snprintf(t.wasm2c, sizeof t.wasm2c, "%s", wasm2c), snprintf(t.sysroot, sizeof t.sysroot, "%s", sysroot);
    snprintf(t.id, sizeof t.id, "%s", id);
    return wasm_build_one(wasm, out, &t, why, cap);
}
