// The logic of WebAssembly mods (runtime/mod_wasm.c): "script": "main.wasm" and "requires": ["wasm-mods"] in mod.json. The module hears
// the game's events on the mod thread, as a Lua script does, and asks for what the table tools/data/mod_calls.json lists.
#pragma once
#include "wasm_mod.h"

enum { MOD_WASM_STEPS = 200000 };   // a handler's, its own: other mods take nothing from it
void mod_wasm_init(void);           // before the mods start (rt_mods_start)
