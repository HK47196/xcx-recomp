// The pictures of the facial hair styles in the creator's Mustache and Beard grids and category rows
// (avatar_beard_icons.c; docs/character-creator-beards.md, "The pictures").
#pragma once
#include <stddef.h>
#include <stdint.h>

// For romfs_mods_claim_also (runtime/boot.c, builds with the facial hair hooks): 1 for the lookup of one of the game's
// two icon sheets when the runtime serves it grown with the pictures. The sheet is made at the first such lookup.
int avatar_beard_icons_claims(const char *key);
// At the game's RomFS opens (runtime/fs_host.c): the grown sheet's host path in out (out NULL: only whether there is
// one) and 1 once it was made this run; else 0.
int avatar_beard_icons_file(const char *path, char *out, size_t cap);
// At the game's RomFS opens of a mod's file (runtime/fs_host.c): when it is one of the two sheets, the game loads the
// mod's copy, which does not have our cells, so that sheet's pictures are off until the game looks it up again.
void avatar_beard_icons_mod_opened(const char *path);
// 1 while the Mustache (beard = 0) or Beard (beard = 1) sheet the game looked up last is the grown one.
int avatar_beard_icons_on(int beard);
// The grown sheet's cell with the picture of style (0 "none") on the male base face (0 to 6).
uint32_t avatar_beard_icons_cell(int beard, uint32_t face, uint32_t style);
// 1 when the pictures show the styles of a head mod with these style counts and manifest styles hash: the hash of the
// first mustaches and beards styles of the lists the pictures were made from.
int avatar_beard_icons_match(uint32_t mustaches, uint32_t beards, uint64_t styles);
