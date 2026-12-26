// Mustache and Beard styles in the character creator (docs/character-creator-beards.md; the sites are in
// recomp/avatar_beard.py). Built in every build; only builds lifted with gen.py --avatar-hair-hook call it, and it does
// nothing until the head mod of tools/beard_mod.py is installed.
#pragma once
#include <stdint.h>
#include "cpu.h"

// The longest style lists tools/beard_mod.py builds (its DONORS_UPPER and DONORS_LOWER): a manifest's counts are limited
// to these (docs/facial-hair-mod.md, "The manifest").
#define AVATAR_BEARD_MAX_MUSTACHES 4
#define AVATAR_BEARD_MAX_BEARDS 8

// Entry of the setter of one named head component's float (main+0x962e24: x0 the component finder, w1 the component's
// index, s0 the value): which facial-hair components of the head draw.
void avatar_beard_component(Cpu *c);
// Entry of the model controller's facial-hair loop (main+0x32c8a4, controller in x0): the controller whose components
// the setter sets next.
void avatar_beard_ctl(Cpu *c);
// Entry of the reader of a base face's HigeType (main+0x5461e8, x0 the face's row): asked by the creator's category list,
// a male face answers 2 (Mustache and Beard) while the head mod is installed. 1 when it answered (x0 holds the answer and
// the reader returns at once).
int avatar_beard_hige(Cpu *c);
// The creator UI's per-frame update (main+0x768d50, called from runtime/creator_ui.c): the grid cursor's preview, the
// picked items kept in the UI's words, the reset at the base selection.
void avatar_beard_tick(uint64_t ui);

// Entry of the cell lookup of an icon id (main+0x546aec, x0 = {u32 id, u16 kind}): while the grids show our pictures
// (avatar_beard_icons.h), a Mustache or Beard id answers the cell of its picture on the face being edited. 1 when it
// answered (x0 holds the cell and the lookup returns at once).
int avatar_beard_icon_cell(Cpu *c);
// 1 while a head mod with styles is installed, with its style counts (n[0] Mustache, n[1] Beard) and manifest styles
// hash (0 without the line). Any thread.
int avatar_beard_installed(uint32_t n[2], uint64_t *styles);

// The Mustache (kind 7) and Beard (kind 8) grids' item loop (main+0x76dd90, UI object ui): the number of items the grid
// has (real: the game's own count), and the id of item index of either grid when the game's id vector (begin and end at
// vec and vec + 8) has none for it.
uint32_t avatar_beard_count(uint64_t ui, int kind, uint32_t real);
uint32_t avatar_beard_item(uint64_t ui, int kind, uint32_t index, uint32_t cur, uint64_t vec);
// The player picked item index of the Mustache (upper = 1) or the Beard grid (main+0x778b90).
void avatar_beard_pick(uint64_t ui, int upper, uint32_t index);
// The record loader (main+0x769ee0) just set the creator's words from the avatar record rec: the picked items are put back.
void avatar_beard_loaded(uint64_t ui, uint64_t rec);
// Each present (runtime/boot.c rt_frame_presented): the picks file is written once the creator is gone, if it changed.
// One atomic load while nothing changed.
void avatar_beard_present(void);
// The game exits: the picks file is written if it changed.
void avatar_beard_flush(void);
// Test hooks, the plan line "facialhair" (runtime/test_avatar.c): from now on the player's model in the field wears
// Mustache and Beard style mustache and beard (0 none) instead of its line of the picks file, and each of the player's
// models seen so far draws them again (*redrawn: how many). 0 when the head mod is not installed or has fewer styles.
int avatar_beard_test_styles(unsigned mustache, unsigned beard, int *redrawn);
