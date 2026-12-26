# WebAssembly mods

**The game does not load these yet.** This page describes the part that is here: the builder that checks a module and makes a library of
it, and the calls a module will have.

A mod can be written in C, or another language that compiles to plain WebAssembly (`wasm32`). It has functions for the
[game events](mod-logic.md#events) a Lua mod hears, and calls for the same things. One thing of Lua's is not there yet: the version a save was made
with (`saved_version`). A mod ships only its `.wasm`: the library is made on the player's PC, by the game's own
code, so no mod brings native code of its own.

## A module

In C, with the header `tools/wasm_mod/mod_api.h`:

```c
#include "mod_api.h"

static uint32_t defeats;

void MOD_EXPORT(on_enemy_defeated)(void) {
    if (++defeats % 10 == 0) action_toast("Ten more down");
}
```

```sh
clang --target=wasm32 -O2 -nostdlib -ffreestanding -I tools/wasm_mod -Wl,--no-entry,-z,stack-size=8192,--max-memory=131072 main.c -o main.wasm
```

Run it from a checkout of this repository. It takes a `clang` with the WebAssembly target and `wasm-ld`: on Windows the MSYS2 packages
`mingw-w64-ucrt-x86_64-clang` and `mingw-w64-ucrt-x86_64-lld`, on Linux your distribution's `clang` and `lld`. The header is made from
`tools/data/mod_calls.json` by `tools/wasm_mod/make_api.py`.

The functions have no arguments and no result, and a module has at least one: `init`, `on_started`, `on_settings_changed`,
`on_enemy_defeated`, `on_save_loaded`, `on_zone_entered`, `on_fast_traveled`, `on_party_wiped`, `on_zone_moved`, `on_city_entered`.
`event_get` reads the event's fields.

## The builder

```sh
python tools/build_wasm2c.py --cc clang++
python tools/wasm_mod/build_mod.py main.wasm --clang clang --check
python tools/wasm_mod/build_mod.py main.wasm --clang clang --wasm2c build/wasm2c/wasm2c --out built
```

Here `clang` is the one the game is built with ([building.md](building.md)), version 19 or newer. The first line makes `wasm2c`, once. The second is
the first check alone, and quick. The third looks at everything and makes the library. Both print one line of JSON, with the reason when a module is
refused. On Linux the compiler needs `lld` beside it.

1. **The check** (`runtime/wasm_check.c`). Only the calls and functions above, each in its form, and nothing else going in or out. Custom sections are
   dropped. The limits are below.
2. **C.** WABT's `wasm2c`, version 1.0.42 from `deps/wabt`, turns the module into C. `wasm_step_pass` puts the step limit into it: at
   every loop and function, and at bulk memory calls by their size. C in a form it does not know is refused. So are SIMD, threads, exceptions, tail
   calls, 64-bit memory and references as values; what `clang` writes for `wasm32` without being asked for more is taken.
3. **The library.** Clang compiles that C with `tools/wasm_mod/shim.c`, which answers the module's calls through one table
   (`runtime/wasm_mod.h`). The library exports one function, which gives that table.

Both programs run in a folder that is removed afterwards, with two minutes and 2 GB each, low priority, no window and nothing of the game's
environment or open files (`runtime/platform/tool_run.c`). The result is the library and a note named after the SHA-256 of the `.wasm`, with the
library's own hash and what made it.

| Of a module | At most |
|---|---|
| The file | 1 MB |
| Code | 256 KB, 32 KB a function |
| Memory | 1 MB, with a largest size declared (`--max-memory`) |
| Functions | 1,000, with 1,000 local variables each |
| Function pointers | 1,024 |
| Global variables | 256 |
| Pieces of data | 1,000 |
| Stack of one function, as compiled | 4 KB (large arrays in C are in the module's own memory and don't count) |

## What stops a module

A call into a module has a number of steps, and the limit counts those, not time, so it is the same on every PC. A step is a loop turn or a
function call, one more for every 32 lines of C in it; a call to the game is 32 and its text's length. Past its steps, outside its memory, too
deep, on a trap, when the PC has no memory for it, or when the game refuses what it asks, the call ends with a code and the module does not run again until it is started anew, with its
memory as in the file. It needs no exceptions, guard pages or `longjmp`: each access is checked, and the way out is a few instructions of our own
(`tools/wasm_mod/guard_win.inc`, `guard_linux.inc`).
