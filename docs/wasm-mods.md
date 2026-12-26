# WebAssembly mods

A mod's script can be written in C, or another language that compiles to plain WebAssembly (`wasm32`). It hears the
[game events](mod-logic.md#events) a Lua mod hears and asks the game for the same things. A mod ships only its `.wasm`, never native code: a library is
made of it on the PC it runs on.

**For now that is a step by hand**, with the command under [The builder](#the-builder), so this is for authors to try. The game will do it by itself.

`mod.json` names the module and says that it needs a game that runs it, so a build that can't run modules leaves the whole mod out (builds before 0.2.0 don't look at `requires`):

```json
{"id": "my-mod", "script": "main.wasm", "requires": ["game-events", "wasm-mods"]}
```

[examples/mods/tally-c](../examples/mods/tally-c) is an example in source, to compile as below: it counts defeats, keeps the count with the save and shows a notice at every tenth.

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

Run it from a checkout of this repository, of the same version as the game. It takes a `clang` with the WebAssembly target and `wasm-ld`: on Windows the MSYS2 packages
`mingw-w64-ucrt-x86_64-clang` and `mingw-w64-ucrt-x86_64-lld`, on Linux your distribution's `clang` and `lld`. The header is made from
`tools/data/mod_calls.json` by `tools/wasm_mod/make_api.py`.

The functions have no arguments and no result, and a module has at least one:

| Function | Called |
|---|---|
| `init` | once when the mod starts, and again when it starts anew |
| `on_started` | once, when every mod has started; not when this one starts anew later, so set up in `init` |
| `on_settings_changed` | when a setting of the mod's page ([mod-settings.md](mod-settings.md)) has another value |
| `on_enemy_defeated`, `on_save_loaded`, `on_zone_entered`, `on_fast_traveled`, `on_party_wiped`, `on_zone_moved`, `on_city_entered` | for that [game event](mod-logic.md#events) |

They run on the mod thread, never on the game's. `event_get` reads the event's fields. Actions, flags, values and settings are those of Lua's
api 2 with the same checks and limits ([lua-mods.md](lua-mods.md)). What differs:

- **`saved_version`** of a loaded save is not there yet, and `has("save.loaded.saved_version")` is 0.
- **Answers** ([mod-logic.md](mod-logic.md#answers)) are given by the mod's rules. A module has no call for them yet, and `has("answer.chest-bonus")` is 0.
- **Before the game has started,** in `init` and `on_started`, flags and values read 0 and actions are refused, with a line in the log. Settings are there.
- **Settings.** A choice is its place in the list, from 0, where Lua gets its id: adding a choice before another changes what a number means. A setting
  the page does not have is 0 with a line in the log, not a fault. A number below 0 needs a cast to `int32_t`.
- **Steps.** Each call has 200,000 steps of its own. Other mods take nothing from it, so it never misses an event for their sake.
- **Starting anew.** A module that was stopped in a game event comes back at the next save load, as a Lua mod does, but from the beginning: its
  memory is as in the file and `init` runs again. A Lua mod keeps its values. One stopped in `init`, `on_started` or `on_settings_changed` stays off until
  the game is started again, as in Lua.
- **Author mode** does the same to both (shuffled order, held events, skipped numbers, a new start at each save load), but a module keeps its 200,000 steps.
- Two mods with the same module file can't both run: the second is refused, and its row on the Mods tab says so.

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

The game looks for both in the folder `mods-built/` beside it when it starts. To try a mod:

1. Put `mod.json` and `main.wasm` in `mods/<id>/` in the game's folder.
2. Make its library with `--out <game folder>/mods-built`. Again after each change of the `.wasm` and after each update of the game.
3. Turn the mod on in the Mods tab and start the game again.

Without a library the mod stays off, and its row on the Mods tab says why. The game loads a library only when its bytes match the note and the note
names this version's builder. That finds damaged files and old builds. It does not prove who made the library, so **never ship `mods-built/` with a mod,
and never unpack one you were given**: what is in it runs as part of the game, without any of the limits below. A library in a mod's own folder is never
looked at.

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
