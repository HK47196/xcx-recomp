// Loads the library made of a mod's .wasm (wasm_build.h). It is in mods-built/ beside the game: <SHA-256 of the .wasm>.<dll or so>.json
// names it and gives its own hash and its builder's. Only a library whose bytes match that note, and whose note names this game's own
// builder, is loaded, and never one from a mod's folder.
#pragma once
#include "wasm_mod.h"

// The library of the module with this hash (a handle for plat_lib_close) and what it offers; NULL with why.
void *wasm_lib_open(const char *sha, const WasmModApi **api, const char **why);
