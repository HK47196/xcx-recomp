"""Every hairstyle of both genders in the character creator's Hair list, on every face, with the game's own icons, and a
hair cut for the other gender fitted to the wearer's head, for the verified XCX DE 2.0.0 main (docs/character-creator.md).
Every lift of that main gets these hooks; the lists stay the game's own until a mod switches the feature on.

The creator lists the rows of ITM_AvatarHairList whose AvtChrID (read by main+0x54674c) equals the base face it edits,
the UI's word +0x7c8. Its four callers compare with that word: the record loader main+0x769ee0 (it sets the word from
+0x7cc first, then finds the worn hairstyle's position), the grid's item loop main+0x76dd90, main+0x770e70, and the list
builder main+0x7799b0 (given the same face by its callers). The hooks at function entries:
  main+0x54674c  the AvtChrID reader (x0 = the row handle): a creator row of either gender answers the face
                 (runtime/avatar_hair.c, avatar_hair_avt)
  main+0x5ac570  the grid widget's "set the cursor to an item" (grid in x0, item in w1, scroll flag in w2): for the
                 creator's Hair grid a flag of 0 becomes 1, so a cursor past the first page scrolls into view, and the record
                 loader's position word becomes the grid's position (avatar_hair_setcursor)
  main+0x768d50  the creator UI's per-frame update (UI object in x0): the creator is up (runtime/creator_ui.c), and the
                 hairstyle on show is noted for the fit (avatar_hair_tick)
  main+0x769ee0  the record loader (UI object in x0, the avatar record in x1): it also runs from the creator's constructor,
                 before the first update, where the feature is asked; the position word it writes counts in row order, and
                 with the feature off a worn hairstyle the face's own list lacks stays listed (avatar_hair_loaded)
The hooks after an instruction:
  main+0x76de70  `ldr w1, [x19, #0x70c]` (UI in x19): the grid's items are built and the worn hairstyle's position goes to
                 the widget; the items are put in the grid's order with the other gender's icon sheet (avatar_hair_items)
  main+0x778c10  `str w20, [x19, #0x70c]` in the pick handler (UI in x19, the picked row in x21) (avatar_hair_picked)
  main+0x76dd54  `ldr w1, [x27, #0x708]` (UI in x27): the hair tab's category list is built; the Style row's picture of an
                 other-gender hairstyle comes from that gender's sheet (avatar_hair_cats)
  main+0x317a60  `str s0, [sp, #0xb8]` in the pose feed main+0x3177a0 (x0 the skin's wrapper, x19 the character): the
                 creator's male and female skeletons are kept (avatar_hair_pose)
  main+0x9bca1c  `ldur q6, [x9, #104]`, the palette builder's last load of a bone's inverse bind (skin in x19, bone element
                 in x9, the matrix in v2, v3, v4, v6): a hair cut for the other gender takes the wearer's (avatar_hair_ibind)
"""

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'
AVT_READER = 0x54674c
SET_CURSOR = 0x5ac570
UI_UPDATE = 0x768d50
RECORD_LOADER = 0x769ee0
ITEMS_DONE = 0x76de70
PICK = 0x778c10
CATS = 0x76dd54
POSE = 0x317a60
IBIND = 0x9bca1c
HOOKS = {AVT_READER: 'if (avatar_hair_avt(c)) return;',
         SET_CURSOR: 'avatar_hair_setcursor(c);',
         UI_UPDATE: 'creator_ui_tick(c); avatar_hair_tick(c->x[0]);',
         RECORD_LOADER: 'creator_ui_seen(c->x[0]); avatar_hair_loaded(c);'}
AFTER = {ITEMS_DONE: 'c->x[1] = avatar_hair_items(c->x[19], c->x[1]);',
         PICK: 'avatar_hair_picked(c->x[19], (uint32_t)c->x[21]);',
         CATS: 'avatar_hair_cats(c->x[27]);',
         POSE: 'avatar_hair_pose(c->x[0], c->x[19]);',
         # runs for every bone of every skinned model. It names the four registers and never passes c: a call that takes
         # the Cpu would keep every V register of this loop in memory (vlocals.py foreign)
         IBIND: 'if (avatar_hair_binds()) { u128 m_[4] = {c->v[2], c->v[3], c->v[4], c->v[6]}; '
                'avatar_hair_ibind(m_, c->x[19], c->x[9]); '
                'c->v[2] = m_[0]; c->v[3] = m_[1]; c->v[4] = m_[2]; c->v[6] = m_[3]; }'}
WORDS = {AVT_READER: 0xb9400008,     # ldr w8, [x0]: the row id of the handle in x0
         SET_CURSOR: 0xa9bd7bfd,     # stp x29, x30, [sp, #-48]!
         UI_UPDATE: 0xa9be7bfd,      # stp x29, x30, [sp, #-32]!
         RECORD_LOADER: 0xd10183ff,  # sub sp, sp, #0x60
         ITEMS_DONE: 0xb9470e61,     # ldr w1, [x19, #0x70c]
         PICK: 0xb9070e74,           # str w20, [x19, #0x70c]
         CATS: 0xb9470b61,           # ldr w1, [x27, #0x708]
         POSE: 0xbd00bbe0,           # str s0, [sp, #0xb8]
         IBIND: 0x3cc68126}          # ldur q6, [x9, #104]


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; a pinned build whose words differ is an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('Avatar hair: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'Avatar hair: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    """C at the first instruction of the function at address, or ''."""
    return HOOKS.get(address - mod.base, '')


def after(mod, address):
    """C to run after the instruction at address, or None."""
    return AFTER.get(address - mod.base)


def validate_patches(table):
    """An instruction patch on a hooked site would replace the instruction the hook is verified against (at an entry) or
    drop the hook (gen.py emits a patched instruction without its after hook)."""
    for off in table.sites.get('main', {}):
        if off in WORDS:
            raise ValueError(f'Avatar hair: patch at the hooked site main+{off:#x}')
