// Every hairstyle of both genders in the character creator's Hair list, on every face, while an enabled mod names
// AVATAR_HAIR_FEATURE in its mod.json, and the fit of a hair cut for the other gender, which needs no mod
// (docs/character-creator.md; the sites are in recomp/avatar_hair.py).
#pragma once
#include <stdint.h>
#include "cpu.h"

// The feature and, in a build with the hooks, the capability of the same name (mod_state.h).
#define AVATAR_HAIR_FEATURE "creator-hairstyles"
// c->x[30] at the record loader's entry when the creator's constructor calls it (after main+0x7683f4).
#define AVATAR_HAIR_CREATOR_OPENS 0x70007683f8ull

// 1 when base face (0 to 13) lists ITM_AvatarHairList's row: with the feature on every creator hairstyle of either gender,
// with it off the face's own ones and the kept row (avatar_hair_loaded). 0 for a story character's row.
int avatar_hair_listed(uint32_t face, uint32_t row);

// Entry of the AvtChrID reader (main+0x54674c, x0 = the row handle, its first word the row). While the creator is up, a row
// listed for the creator's face answers that face in x0, so the creator's readers count it as the face's own; 1 then, and the
// reader returns at once. 0 leaves the reader to run.
int avatar_hair_avt(Cpu *c);

// Entry of the grid widget's "set the cursor to an item" (main+0x5ac570: grid in x0, item in w1, scroll flag in w2). For the
// creator's Hair grid a flag of 0 becomes 1, so an item past the first page scrolls into view, and a position word the record
// loader wrote in row order is handed over as the worn hairstyle's place in the grid's order.
void avatar_hair_setcursor(Cpu *c);

// After the grid's items are built (main+0x76de70, UI in x19, the worn hairstyle's position in w1): the items go in the grid's
// order (the wearer's gender first, then the other's, each in row order) unless they are in it already, an item of the other
// gender takes that gender's icon sheet, and the worn hairstyle's position in that order is stored and returned for w1.
uint64_t avatar_hair_items(uint64_t ui, uint64_t pos);
// After the pick handler stores the cursor's position (main+0x778c10, UI in x19, the picked row in x21).
void avatar_hair_picked(uint64_t ui, uint32_t row);
// Entry of the record loader (main+0x769ee0, UI in x0, the avatar record in x1): the position word it writes counts in row
// order. Its first run of a creator, from the constructor, asks whether the feature is on. With it off, a hairstyle the
// record wears that the game's list of its face lacks stays on that list (the kept row), so the creator does not change it.
void avatar_hair_loaded(Cpu *c);
// After the hair tab's category list is built (main+0x76dd54, UI in x27): the Style row's picture of an other-gender
// hairstyle comes from that gender's icon sheet.
void avatar_hair_cats(uint64_t ui);
// Entry of the creator UI's per-frame update (main+0x768d50): notes the hairstyle on show for the fit.
void avatar_hair_tick(uint64_t ui);

// The fit, off with XCX_HAIR_FIT=0. After the pose feed's store of one skin bone's pose (main+0x317a60; wrap = x0, chr = x19):
// keeps the creator's male and female skeletons, which the game poses before the creator is up. After the palette builder's
// last load of a bone's inverse bind (main+0x9bca1c; skin = x19, elem = x9, m = the matrix, v2, v3, v4, v6): while the creator
// is up, a bone of a hair cut for the other gender gets the wearer's bind, scaled and shifted to the head; outside it, a
// bone of the hair of the player's own avatar, while the player's record wears a hairstyle of the other gender.
void avatar_hair_pose(uint64_t wrap, uint64_t chr);
void avatar_hair_ibind(__uint128_t m[4], uint64_t skin, uint64_t elem);
// Whether that hook has anything to do: the site runs for every bone of every skinned model, so it asks here, inline, and
// neither calls the hook nor takes the matrix out of its registers while no hairstyle of the other gender is worn or shown.
extern uint64_t avatar_hair_fit_word;    // the creator's hairstyle on show (runtime/avatar_hair.c)
#define AVATAR_HAIR_FIT_CROSS (1u << 16)  // in it: a hairstyle of the other gender was on show for this face
extern uint32_t avatar_hair_field_gen;   // not 0 while the player's record wears a hairstyle of the other gender
static inline int avatar_hair_binds(void) {
    return __builtin_expect((__atomic_load_n(&avatar_hair_fit_word, __ATOMIC_RELAXED) & AVATAR_HAIR_FIT_CROSS)
                            || __atomic_load_n(&avatar_hair_field_gen, __ATOMIC_RELAXED), 0);
}
// The model controller's facial-hair loop (main+0x32c8a4, the game's thread; runtime/avatar_beard.c passes it on): while
// the player's record wears a hairstyle of the other gender, an avatar controller that may be the record's wearer is asked about
// (runtime/player_model.c) and kept when it is the player's model or a copy of it, for avatar_hair_ibind.
void avatar_hair_field_ctl(uint64_t ctl);
// Each present (runtime/boot.c rt_frame_presented): while a copy is kept, asks again about it every 30 ticks, and a yes makes
// it the player's model. One load while no copy is kept. With XCX_HAIR_TRACE it also logs the counts.
void avatar_hair_present(void);
