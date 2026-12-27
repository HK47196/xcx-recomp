// The library made of a mod's .wasm (wasm_lib.h).
#include "wasm_lib.h"
#include "mod_json.h"
#include "platform/platform.h"
#include "wasm_kit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LIB_MAX = 16 << 20 };   // as the builder's (wasm_build.c)

static int is_hex64(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return n == 64;
}

static char built[1100];
static void find_dir(void *none) {
    (void)none;
    char dir[1024], *cut;
    if (!plat_exe_path(dir, sizeof dir) || !(cut = plat_last_sep(dir))) return;
    *cut = 0;
    snprintf(built, sizeof built, "%s/mods-built", dir);
}
static const char *built_dir(void) {
    static PlatOnce once;
    plat_once(&once, find_dir, NULL);
    return built;
}

// Where the library made of the module is, 0 with why. Its bytes are read and hashed before the system loads any of it, against a damaged
// or half copied file and one from an older build. It is no proof of who made it: whoever can write into the game's folder can write a note
// that fits, or change the file between the hash and the load, and can as well replace the game.
static int library(const char *sha, char path[1300], const char **why) {
    char name[80], want[65], got[65], builder[80];
    *why = "it is not made ready for this PC yet: tools/wasm_mod/build_mod.py (docs/wasm-mods.md)";
    if (!built_dir()[0]) return 0;
    uint64_t n = 0;
    snprintf(path, 1300, "%s/%s." WASM_LIB_EXT ".json", built, sha);
    char *note = (char *)plat_file_read(path, &n);
    if (!note) return 0;
    const int by = json_copy(note, n, "builder", builder, sizeof builder);
    if (by && strcmp(builder, wasm_kit_hash())) {
        *why = "it was made ready for another version of the game: make it again (docs/wasm-mods.md)";
        return free(note), 0;
    }
    const int ok = by && json_copy(note, n, "library", name, sizeof name) && json_copy(note, n, "sha256", want, sizeof want);
    free(note);
    const size_t len = ok ? strlen(name) : 0;
    *why = "the note of its build is damaged";
    if (!ok || len != 64 + sizeof WASM_LIB_EXT || !is_hex64(name, 64) || strcmp(name + 64, "." WASM_LIB_EXT) || !is_hex64(want, strlen(want))) return 0;
    snprintf(path, 1300, "%s/%s", built, name);
    const int64_t size = plat_file_size(path);
    uint8_t *bytes = size > 0 && size <= LIB_MAX ? plat_file_read(path, &n) : NULL;
    *why = "its library is not the one that was built";
    if (!bytes) return 0;
    wasm_hash(bytes, n, got);
    free(bytes);
    return !strcmp(got, want);
}

void *wasm_lib_open(const char *sha, const WasmModApi **api, const char **why) {
    char path[1300];
    if (!library(sha, path, why)) return NULL;
    *why = "its library does not load";
    void *lib = plat_lib_open(path);
    if (!lib) return NULL;
    const WasmModApi *(*get)(void) = (const WasmModApi *(*)(void))plat_lib_sym(lib, "wasm_mod_api");
    *api = get ? get() : NULL;
    if (*api && (*api)->abi == WASM_MOD_ABI && (*api)->size == sizeof **api) return lib;
    *why = "its library was built for another version of the game";
    plat_lib_close(lib);
    return NULL;
}
