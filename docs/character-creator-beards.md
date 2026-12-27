# Character creator: Mustache and Beard styles

What the Mustache and Beard rows of the creator's Hair tab do with the facial hair head mod installed, how the game draws and stores facial hair, and what the hooks cost. The head mod itself is in [facial-hair-mod.md](facial-hair-mod.md); hairstyles and the creator's UI object are in [character-creator.md](character-creator.md). All addresses are offsets in the 2.0.0 `main`.

The hooks (`recomp/avatar_beard.py`, `runtime/avatar_beard.c`) are in every build lifted from the 2.0.0 `main`, and do nothing until the facial hair head mod is installed. They cover the creator and, in the field, the player's own avatar on foot and in a Skell's cockpit ("The field"). Party members, hired avatars and a cutscene's copy of the avatar show the game's own facial hair, with the mod's numbered styles off.

## What the player gets

With the mod installed and enabled, every male face (0 to 6) has both rows, and the Mustache grid holds none plus one item per mustache style, the Beard grid none plus one item per beard style. The counts are the `upper` and `lower` lines of the mod's `facial-hair-styles.txt`, limited to 4 and 8 (the most `tools/beard_mod.py` builds). Style n is the same shape on every face ([facial-hair-mod.md](facial-hair-mod.md), "The style list").

- The cursor on an item shows that style on the avatar; A picks it and the game's check mark moves to it. B, another category, another tab and opening the grid again keep the pick, and the grid opens with the cursor on it.
- Icons: every item of the two grids, and the Mustache and Beard rows of the category list, show a picture of their style, or of the bare face for none, on the face being edited ("The pictures"). When there are no pictures (another style list), the style items show the game's own icon of the face's second item.
- Female faces, and every face without the mod, have the game's own rows.

Without the mod the game's `HigeType` per male face is 0, 1, 1, 2, 2, 2, 2 (0: no facial hair rows, 1: Beard only, 2: both), so faces 0 to 2 lose rows the mod gives them.

## How the game draws and stores facial hair

- A head's facial hair is named components: `higeUA` to `higeUD` for the mustache, `higeDA` to `higeDD` for the beard. The game draws such a mesh only while its component's float is 1. The model controller's facial-hair loop (`main+0x32c8a4`, controller in x0) finds the components by name and the setter `main+0x962e24` stores the float (x0 the finder, w1 the index, s0 the value; entries of `0xb0` bytes at the finder's `+0x10`, the float at `+0xa4`, the count at `[finder]+0x74`).
- The choice is two bits of the avatar record, byte `+0x57` bits 5 (Mustache) and 6 (Beard): on or off, no style number. The creator's words are `UI+0x714` and `+0x718`; the record loader (`main+0x769ee0`) sets them to 0 or 1 on every apply.
- The grid's item loop (`main+0x76dd90`) loops over a vector of item ids, two for these grids. The pick handler (`main+0x778b90`) stores the picked item in `UI+0x714` or `+0x718`.
- The category list asks the face's `HigeType` (reader `main+0x5461e8`, return address `main+0x76d814`) to decide which rows the face has.

The mod adds numbered components `higeU<n>` and `higeD<n>` to the seven male heads. They start at 1, and the game never sets them.

## What the hooks do

- **Rows.** Asked by the category list, a male face's `HigeType` is 2 while the mod's manifest has styles.
- **Grids.** After the `ldp` that loads the id vector's begin and end, the end moves so the loop runs once per item. The id of an item past the vector is where its icon comes from: with pictures the first id plus the item's index, without them the vector's second id.
- **Icons.** The cell lookup of an icon id (`main+0x546aec`, x0 = `{u32 id, u16 kind}`) answers our cell for a Mustache (kind 7) or Beard (kind 8) id while the game has the grown sheet: ids are 1 (none) and 1 + style, and the face is `UI+0x7c8` at the time of the call. Every other call goes to the game's table.
- **Picks.** The pick handler's item is kept. The creator UI's update writes it back to `UI+0x714` and `+0x718` (the record loader collapses them), which keeps the check mark and the grid's cursor on it.
- **Preview.** While a Mustache or Beard grid has the focus (`UI+0x758`), the update reads the grid's cursor. When the item the avatar should draw changes, it sets bit 2 of the controller's dirty word (`+0x2c0`; controller `[[[UI+0x69b30]+0x28]+0x7e8]`) so the facial-hair loop runs again. A new controller (after a hairstyle or color change) counts as a change.
- **Components.** Each time the loop sets a `hige` component, the hook sets the head's whole list: on the creator's avatar the numbered component of the item picked or under the cursor is 1 and every other `hige` component is 0, the game's own included. In the field the player's own avatar gets the styles of its record's line of the picks file the same way ("The field"). On any other model the numbered components are 0 and the game's own are left to the game, so a hired avatar or NPC on the same head file never shows every style at once.
- **Records.** The record loader's hook tells a preset, an edit and a saved avatar apart. A record that differs from the last in at most 6 bytes (a slider step) is the player's edit and keeps the picks. The first record that differs in more after the base selection is the preset the player chose and starts with what it says: a face's own style (faces 3 to 6) or style 1 when its bit is on. Any later record that differs in more is a saved avatar, which gets its line of the picks file, or the same avatar with another hairstyle, which keeps the picks. Records the game loads while the cursor is on an item are previews and change nothing. A record the Save/Load Avatar Data window loads (the tab word is 10) is always a saved avatar: after a preset nothing else may have loaded, and a slot with the preset's face differs from it by no more than an edit.
- Going back to the base selection clears everything.
- With the test hooks on, test key `XCX_BEARD_TRACE=1` logs the picks, the records loaded, what the avatar draws, which field models are the player's, and every 600 ticks how often the hooks ran and what the player-model looks cost.

## The pictures

The game's icons of the two come from `ui/image/icon_avatarmake_m_moustache_img.wilay` and `..._beard_img.wilay`: two 104x104 BC7 cells each (the bare face and one sample style), the same for every face. When the game looks one up while the installed mod's styles are the pictures' (`runtime/avatar_beard_icons.c`), the runtime grows the game's copy with our pictures (`runtime/collect_sheets.c`, `collect_sheet_grow`), writes it to `<profile>/creator-layout/` and serves that file. The game draws the cells like any of its icons, so the frame, check mark, dimming and fades are its own.

- The pictures are `mustache.bc7` and `beard.bc7` in [assets/creator-facial-hair](../assets/creator-facial-hair/README.md), built into the program: nothing is encoded in the game. The game's two cells stay cells 0 and 1; picture `n` is cell `2 + n`, so style `s` (0: none) of face `f` is cell `2 + f * 5 + s` (mustache) or `2 + f * 9 + s` (beard).
- A picture has the 104 and 52 pixel sizes. The smaller sizes of the sheet's 8 do not fit whole BC7 blocks and stay empty for our cells.
- They are of the styles of one list of donor heads. A mod built with fewer styles (`--upper`, `--lower`) has the same first shapes and shows them; a mod with another list, or without a `styles` line, keeps the game's icon.
- The grids keep the game's icon, with an `avatar beard: pictures off:` log line, when the installed styles are not the pictures', the game's sheet is not the expected two cells, or the file cannot be written. A mod that ships one of the two sheets itself wins, and that grid keeps the game's ids. Without pictures the category row, which asks for the picked style's id, is answered as the grid's items are, with the sample picture.
- Whether the pictures are on follows the game's last look-up of the sheet, or its open of a mod's copy of it (`runtime/fs_host.c`): after a change of the mods that brings them back, they show once the game loads the sheet again.

## The picks file

`<profile>/facial-hair.txt`. The first line is `xcx-facial-hair-sidecar 2`, then one line `<key> <Mustache style> <Beard style> <styles>` per avatar, the line used the longest time ago first. The key is an FNV-1a hash of the avatar record (the `0x94` bytes at `UI+0xac`) without the two on/off bits. The styles are the `styles` line of the mod's manifest when the picks were made ([facial-hair-mod.md](facial-hair-mod.md), "The manifest"); both are 16 hex digits, and styles of `0000000000000000` are not known.

- A file that starts with `xcx-facial-hair-sidecar 1` (from earlier builds: lines without the styles) is read as lines of unknown styles and written as version 2.
- A saved avatar whose line has other styles than the installed mod's keeps its line as it is and wears no style until the player picks one, which replaces the line. One log line says so. A line of unknown styles is worn, and takes the installed mod's styles.
- A manifest without the `styles` line (a mod built before it) makes every line count as the mod's, with one log line a run.

- A change (a pick, an edit of an avatar that wears a style, a saved avatar's line moved last) is written once a second passed without another (60 ticks, checked by the creator's update), when the creator closes (the first present after it is gone) and when the game exits (the window closed, the game's own exit, the end of a `--seconds` run).
- A line the file has is never renamed, since a saved game can hold the record it is for: an edit of that avatar adds a line, and the 512-line limit bounds the file. Only a line this visit added and that is not written yet takes the edit's key, so a slider dragged in one go leaves one line.
- It holds at most 512 lines. A new line beyond that drops the one used the longest time ago, with a log line.
- A file this build cannot read whole is left as it is, and the picks of that run are not kept (one log line): another first line, more than 512 lines, a file that exists but cannot be opened, or a read that fails partway. Lines that are not ours (another shape, a style above the limits) are skipped and dropped at the next write.
- Limits: two avatars whose records differ only in the two bits share a line. An avatar saved from the creator's save list less than a second after a pick, and edited before that pick is written, loses its line to the edit's key.

## The field

The game keeps the player's avatar record in its game data object (the pointer at `main+0x1DC1408`, the one `runtime/mod_state.c` reads), `0xf8` bytes in, in the `0x94` byte layout the creator edits. Its key finds the line the creator wrote, so the field needs no file of its own. The field reads the picks table in memory under the lock the creator's hooks change it under, so it sees a pick before the file has it (the file is written a second after the last change), and never half a line. A line whose picks were made from another list of styles than the installed mod's wears nothing in the field either. `runtime/avatar_beard.c` reads that record at most once every 30 ticks while facial-hair loops run, and only while the picks file has a style for it does it ask which model is the player's. The same loop hands each controller to the hairstyle fit in the field (`avatar_hair_field_ctl`, [character-creator.md](character-creator.md), "The fit in the field"), which asks its own questions only while the record wears a hairstyle of the other gender.

Which model is the player's is `runtime/player_model.c` (`player_model_is_players`), the one place that answers it:

- Every avatar model the game builds has a holder record: the controller's address, then a word whose low 48 bits are the tag `0x010100000008` (the game writes the top 16 bits after the model is built: `0x3f80`, `0x3f7f`, `0x3f73`, `0x3f6e`, `0x3ffd`, `0x0018` and `0x0404` were read there, so they are masked off, in the look and when a kept holder is read again), and 96 bytes before the controller's address a pointer to the request the model was built from. The request's first word is the vtable at `main+0x1c4a368`, and its name is inline at `+0x20`: `myAvatar` for the player on foot, `cockpit_myAvatar` in a Skell's cockpit, `uiavatar<number>` for the equipment screen's preview, which gets an answer of its own (`PLAYER_MODEL_PREVIEW`): the name does not say whose gear it shows. The facial hair leaves a preview alone; the hair fit treats it as a copy ([character-creator.md](character-creator.md)).
- Nothing points from a controller to its holder. Every holder record seen sits `0xb28` bytes into a 4 KiB page of the alias region, so a controller not known yet is looked for by reading that one word of each mapped page from 64 MiB below it to 128 MiB above it (`mem_alias_runs` in `runtime/memory.c`, which holds the memory lock for a few thousand pages at a time and skips pages the game has not mapped).
- Every holder a look finds is kept, the player's and the others', up to 256. A look keeps at most 64, two of them for the controller asked about wherever they come in address order, so a crowd of other models' holders cannot push its own out; a look that leaves holders out is logged. A full list is logged and starts again.
- An answer from the list reads its holder again first: it must still hold that controller, the tag and the same request. A kept holder answers for 1 s after the look that found it; a question after that looks again.
- Two holders for one controller that give different answers (one names the player's model, the other not), both in one look or one in a look and the other still holding in the list, answer nothing: that controller is not known and leaves the list. The game may free a model without clearing its holder, and a model built later at the same address gets a holder of its own, so neither is trusted. Two that agree answer: that is the player's model freed and built again at the same address, after a cutscene or an area load, which leaves two `myAvatar` holders. Within the second after its look a freed model's holder still answers.
- A controller found not known is answered not known without another look for 100 ms. A copy kept as not known is asked again from the present on a hair skin's schedule (`avatar_hair_present` in `runtime/avatar_hair.c`): 30 ticks after it was kept, then after gaps that double, the last 7200 ticks after it was kept, so a cutscene's copy, which has no holder, costs nine looks. The list is asked first, so a holder another look found answers at once; one that appears with no other look is found at most 100 ms late.
- The question is asked once per facial-hair loop, for a male avatar's controller only (flags `+0x2bc` & `0x1c` is `0xc`), and only while the player's record has a style. A model whose holder is not found keeps the game's look.

What was measured (Linux, the template save, NLA Commercial District, several boots):

| | |
|---|---|
| Holder records found | 1 to 3 per boot, all avatars; NPC models have none |
| Holder distance from its controller | 12.5 MiB below to 112 MiB above, measured with a scan of the whole alias region for every controller left not known, over 20 map jumps on two Windows PCs and on Linux: on-foot `myAvatar` holders up to 46 MiB above with a clean tag and up to 72 MiB with the top bits written, the cockpit copy's `cockpit_myAvatar` 37 to 84 MiB above. Earlier single reads: `+0x41718` (on foot, 0.26 MiB), `+0xc81318` (cockpit, 12.5 MiB). On the laptop (Linux, the hair-test save, three runs of 20 map jumps with 64 MiB below) 7 of the 22 holders found below their controller lay 34 to 49.7 MiB below it |
| One look (64 MiB below, 128 MiB above) | 0.53 ms on average, about 35,600 mapped pages a look (three runs of 20 map jumps on the laptop, 126 looks; `XCX_HAIR_TRACE=1`: the line `avatar hair: player model:` gives the looks, their time and pages every 600 ticks). With 32 MiB below it was 0.37 ms and about 27,000 pages (five runs, 306 looks; 0.16 to 1.17 ms in single 600-tick windows); with 32 MiB either side it was 6,000 to 13,000 mapped pages, 0.2 to 0.6 ms (200 to 510 µs on an i7-12700K desktop, 580 to 620 µs on the laptop) |
| Names seen | `myAvatar`, `cockpit_myAvatar` (also built on foot, at every load: it holds the player's hair skin), `uiavatar<number>` (the equipment screen's preview models) |

A look reads from 64 MiB below the controller to 128 MiB above it: 14 MiB below and 16 MiB above the farthest holders seen (49.7 MiB below on Linux, 112 MiB above on Windows), for about 3 times the pages of 32 MiB either side. A window of 128 MiB alone did not raise the fit count while the whole tag word was compared, and the mask alone left the holders past 32 MiB. On the laptop, from the hair-test save, the fit came back after 117 of 120 map jumps with the mask alone (32 MiB either side, six runs), after 110 of 120 with 32 MiB below and 128 MiB above (six runs; one of them 13 of 20, with 13 models whose holder lay 34 to 49.7 MiB below kept as copies), and after 60 of 60 with 64 MiB below (three runs).

Evidence: `main` holds the string `myAvatar` once (`main+0x1787414`), passed to `main+0xfb4` from three places between `main+0xc3b34` and `main+0xc3d18`, and the format `cockpit_%s` (`main+0x177f33e`); the requests read in the game carry those names. The `0xb28` offset is measured only: every holder seen ended in it and named its controller, and the code that allocates holders was not read. A holder elsewhere is not found and that model keeps the game's look; the trace logs the farthest holder found, so a change shows. Until the tag word was masked, the holders with top bytes other than 0 were missed: the `cockpit_myAvatar` model that holds the player's hair after a load stayed not known, was kept as a copy, and its hair kept the game's bind (fit lost after 2 to 6 of 20 map jumps, after gear changes and about 8 s after a load). A scan of the whole alias region for each such controller found its holder at `0xb28` in its page, with the top bits set.

Limits: the dirty bit cannot rerun the facial-hair loop from inside it, so a model asked about before its holder exists stays unstyled until the game builds it again. A Skell's cockpit copy and the on-foot model each get their own look.

Nothing ties a holder to its model: a freed model's holder that a look meets on its own (the new model's holder not written yet) still answers for the model now at its controller's address, and gets a fresh second.

## What the hooks cost

| Hook | Runs | Cost |
|---|---|---|
| Component setter entry `main+0x962e24` | each time any model's controller sets a named head component: when a model is built and when its dirty bit is set, not per frame | a name that is not `hige*`: three loads and a 4-byte compare. A `hige*` name: one pass over the head's components (a few dozen) |
| Facial-hair loop entry `main+0x32c8a4` | once per loop run | one thread-local store, and the hair fit's look at the player's record ([character-creator.md](character-creator.md), "The fit in the field") |
| `HigeType` reader entry `main+0x5461e8` | each call of the reader | one compare of the return address |
| Grid item loop, after two instructions per grid | while a Mustache or Beard grid is built | one call per item |
| Cell lookup entry `main+0x546aec` | each time an icon is set, not per frame | another kind: two loads and a compare; a Mustache or Beard id: a few loads and compares without pictures |
| Pick handler, record loader | once per pick or apply | a record hash; no file access |
| Component setter, field | as above, outside the creator | without picks for the player's record: the feature check (`feature_on`), `frame_step_ticks` and two atomic loads, and at most once per 30 ticks a record hash and a lookup under a lock (`side_find`). With them: one question per facial-hair loop of a male avatar: a bsearch and a 112-byte read when the model's holder was found in the last second; else a scan of 16 entries, and one look (0.2 to 1.2 ms) unless the model was found not known in the last 100 ms |
| Creator UI update `main+0x768d50` (`runtime/creator_ui.c` calls `avatar_beard_tick`) | each frame while the creator is up; never otherwise, since it is the creator's own update | without the mod: two atomic loads and a compare. With it: about twenty loads, and the picks file's write a second after a change |
| Each present (`runtime/boot.c` `rt_frame_presented` calls `avatar_beard_present`) | every frame | one atomic load; the picks file's write once, at the first present after the creator closed with a change not written |

The manifest is read once at start and again only when the enabled mods change (`romfs_mods_generation`).

## A mod without the hooks

The numbered components start visible, so the head mod on a build without these hooks would show every style at once on every male head. On such a build `runtime/romfs_mods.c` keeps a mod folder that holds `facial-hair-styles.txt` in the enabled list but does not serve its files: `romfs_mod_declines` and `romfs_mod_file` leave them to the game's archive, so the game reads its own heads, and the other mods' files are served as usual. The log says `... is a facial hair head mod, and this build has no facial hair hooks: the game reads its own heads`.

The build says whether it has the hooks through `avatar_beard_hooks_built()`. The runtime library is built before any game is lifted (`tools/build_game.py --make-runtime-lib`), so `romfs_mods.c` holds only a weak copy that returns 0. `gen.py` adds a copy that returns 1 to `main_table.c` when it lifts the verified 2.0.0 `main` (`recomp/avatar_beard.py`, `TABLE_TEXT`). The install step compiles that file next to the generated code, and the linker takes it over the weak one. For any other `main` it leaves the function out. A lift whose `--modules` leaves out `main` keeps the `main_table.c` of the last lift of `main`.
