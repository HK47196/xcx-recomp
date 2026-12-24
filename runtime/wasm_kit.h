// Our own half of a mod's library, the files its C is compiled with, carried in the game so they always are this game's:
// the shim and its guards (tools/wasm_mod/), wasm_mod.h and wasm2c's runtime (deps/wabt).
#pragma once
#include <stddef.h>

#ifdef _WIN32
#define WASM_LIB_EXT "dll"
#else
#define WASM_LIB_EXT "so"
#endif

void wasm_hash(const void *p, size_t n, char out[65]);   // SHA-256 in hex, as files and notes are named by it
int wasm_kit_write(const char *dir);       // each file into dir; 0 when one could not be written
const char *wasm_kit_hash(void);           // 64 letters over all of it and the code that checks and builds: another builder, another hash
