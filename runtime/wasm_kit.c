// The files a mod's library is made with (wasm_kit.h).
#include "wasm_kit.h"
#include "platform/platform.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"   // the runtime builds as C17; clang has #embed in every mode
static const unsigned char shim[] = {
#embed "../tools/wasm_mod/shim.c"
};
#ifdef _WIN32
#define GUARD "guard_win.inc"
static const unsigned char guard[] = {
#embed "../tools/wasm_mod/guard_win.inc"
};
#else
#define GUARD "guard_linux.inc"
static const unsigned char guard[] = {
#embed "../tools/wasm_mod/guard_linux.inc"
};
#endif
static const unsigned char api[] = {
#embed "wasm_mod.h"
};
static const unsigned char rt[] = {
#embed "../deps/wabt/pristine/wasm2c/wasm-rt.h"
};
static const unsigned char rt_impl[] = {
#embed "../deps/wabt/pristine/wasm2c/wasm-rt-impl.h"
};
static const unsigned char rt_table[] = {
#embed "../deps/wabt/pristine/wasm2c/wasm-rt-impl-tableops.inc"
};
static const unsigned char rt_mem[] = {
#embed "../deps/wabt/pristine/wasm2c/wasm-rt-mem-impl.c"
};
static const unsigned char rt_mem_help[] = {
#embed "../deps/wabt/pristine/wasm2c/wasm-rt-mem-impl-helper.inc"
};
// Not written, only counted: a fix in how a mod is checked or compiled must not leave libraries made before it in use.
static const unsigned char check[] = {
#embed "wasm_check.c"
};
static const unsigned char check_h[] = {
#embed "wasm_check.h"
};
static const unsigned char calls[] = {
#embed "wasm_calls.inc"
};
static const unsigned char build[] = {
#embed "wasm_build.c"
};
static const unsigned char wabt[] = {
#embed "../deps/wabt/pins.json"
};
static const unsigned char build_wabt[] = {
#embed "../tools/build_wasm2c.py"
};
static const unsigned char wabt_config[] = {
#embed "../deps/wabt/wabt/config.h"
};
static const unsigned char wabt_older[] = {
#embed "../deps/wabt/wabt/older_libstdcxx.h"
};
#pragma clang diagnostic pop

static const struct { const char *name; const unsigned char *data; size_t size; } files[] = {
    {"shim.c", shim, sizeof shim}, {GUARD, guard, sizeof guard}, {"wasm_mod.h", api, sizeof api}, {"wasm-rt.h", rt, sizeof rt},
    {"wasm-rt-impl.h", rt_impl, sizeof rt_impl}, {"wasm-rt-impl-tableops.inc", rt_table, sizeof rt_table},
    {"wasm-rt-mem-impl.c", rt_mem, sizeof rt_mem}, {"wasm-rt-mem-impl-helper.inc", rt_mem_help, sizeof rt_mem_help},
    {NULL, check, sizeof check}, {NULL, check_h, sizeof check_h}, {NULL, calls, sizeof calls}, {NULL, build, sizeof build},
    {NULL, wabt, sizeof wabt}, {NULL, build_wabt, sizeof build_wabt}, {NULL, wabt_config, sizeof wabt_config}, {NULL, wabt_older, sizeof wabt_older},
};

int wasm_kit_write(const char *dir) {
    char path[1300];
    for (size_t i = 0; i < sizeof files / sizeof *files; i++)
        if (files[i].name && (snprintf(path, sizeof path, "%s/%s", dir, files[i].name) >= (int)sizeof path ||
                              !plat_file_write(path, files[i].data, files[i].size))) return 0;
    return 1;
}

static void hex(const uint8_t h[32], char out[65]) {
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}
void wasm_hash(const void *p, size_t n, char out[65]) {
    uint8_t h[32];
    sha256(p, n, h);
    hex(h, out);
}

static char hash[65];
static void make_hash(void *none) {
    (void)none;
    Sha256 s;
    uint8_t h[32];
    sha256_init(&s);
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        const uint64_t n = files[i].size;
        sha256_update(&s, &n, sizeof n), sha256_update(&s, files[i].data, files[i].size);
    }
    sha256_final(&s, h);
    hex(h, hash);
}
const char *wasm_kit_hash(void) {
    static PlatOnce once;
    plat_once(&once, make_hash, NULL);
    return hash;
}
