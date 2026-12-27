"""Mustache and Beard styles in the character creator, for the verified XCX DE 2.0.0 main
(docs/character-creator-beards.md). Every lift of that main gets these hooks, and
runtime/avatar_beard.c leaves the game's values alone until the head mod of tools/beard_mod.py is installed.

The creator's Mustache and Beard grids have two items (none, the face's own). These hooks give them one item per style of
the head mod and choose which style the avatar's head draws:
  main+0x962e24  entry: the setter of one named head component's float (x0 the component finder, w1 the index, s0 the
                 value): which facial-hair components draw (avatar_beard_component)
  main+0x32c8a4  entry: the model controller's facial-hair loop (controller in x0): whose components the setter sets next
  main+0x5461e8  entry: the reader of a base face's HigeType (0 none, 1 Mustache, 2 Mustache and Beard; x0 the face's
                 row). Asked by the creator's category list (return address main+0x76d814), a male face answers 2.
  main+0x76e204  after `ldp x9, x8, [sp, #24]` in the Mustache grid's item loop (main+0x76dd90, UI in x19): the end of
                 the id vector moves so the loop runs once per item
  main+0x76e3f4  the same in the Beard grid's loop
  main+0x546aec  entry: the cell lookup of an icon id (x0 = {u32 id, u16 kind}): a Mustache (kind 7) or Beard (kind 8)
                 id answers the cell of our picture of it (avatar_beard_icon_cell)
  main+0x76e26c  after `mov w26, w22` in the Mustache loop: the id of an item past the id vector
  main+0x76e45c  the same in the Beard loop
  main+0x778d3c  after `str w20, [x19, #0x714]` in the pick handler (main+0x778b90, UI in x19): the Mustache item picked
  main+0x778d78  after `str w20, [x19, #0x718]`: the Beard item picked
  main+0x76a000  after `str w8, [x20, #0x718]` in the record loader (main+0x769ee0, record in x19, UI in x20): the picked
                 items are put back, as the game keeps only on or off
The creator UI's per-frame update (main+0x768d50) is recomp/avatar_hair.py's hook; runtime/creator_ui.c calls
avatar_beard_tick from it.
"""
import avatar_hair

BUILD = avatar_hair.BUILD
SHA256 = avatar_hair.SHA256
COMPONENT = 0x962e24
LOOP = 0x32c8a4
HIGE_TYPE = 0x5461e8
ICON_CELL = 0x546aec
ENTRIES = {COMPONENT: 'avatar_beard_component(c);',
           LOOP: 'avatar_beard_ctl(c);',
           HIGE_TYPE: 'if (avatar_beard_hige(c)) return;',
           ICON_CELL: 'if (avatar_beard_icon_cell(c)) return;'}
GRID_END = {0x76e204: 7, 0x76e3f4: 8}     # the grid item loop's kinds: 7 Mustache, 8 Beard
GRID_ITEM = {0x76e26c: 7, 0x76e45c: 8}
PICK = {0x778d3c: 1, 0x778d78: 0}         # 1 the Mustache, 0 the Beard
LOADED = 0x76a000
WORDS = {COMPONENT: 0xf9400808,   # ldr x8, [x0, #0x10]
         LOOP: 0xd10143ff,        # sub sp, sp, #0x50
         HIGE_TYPE: 0xb9400008,   # ldr w8, [x0]: the face's row
         ICON_CELL: 0xb9400008,   # ldr w8, [x0]: the icon id
         0x76e204: 0xa941a3e9,    # ldp x9, x8, [sp, #24]: the Mustache items' id vector, begin and end
         0x76e3f4: 0xa941a3e9,    # the same, Beard
         0x76e26c: 0x2a1603fa,    # mov w26, w22: Mustache loop, an item's id is its index
         0x76e45c: 0x2a1603fa,    # the same, Beard
         0x778d3c: 0xb9071674,    # str w20, [x19, #0x714]
         0x778d78: 0xb9071a74,    # str w20, [x19, #0x718]
         LOADED: 0xb9071a88}      # str w8, [x20, #0x718]


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; a pinned build whose words differ is an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('Avatar beard: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'Avatar beard: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    """C at the first instruction of the function at address, or ''."""
    return ENTRIES.get(address - mod.base, '')


def after(mod, address):
    """C to run after the instruction at address, or None. Registers through c->x[], which the register planner sees."""
    offset = address - mod.base
    if offset in GRID_END:   # x9 begin, x8 end of the id vector at sp+24
        return (f'c->x[8] = c->x[9] + 4ull * avatar_beard_count(c->x[19], {GRID_END[offset]}, '
                '(uint32_t)((c->x[8] - c->x[9]) >> 2));')
    if offset in GRID_ITEM:   # w22 the item's index, w26 its id
        return (f'c->x[26] = avatar_beard_item(c->x[19], {GRID_ITEM[offset]}, (uint32_t)c->x[22], '
                '(uint32_t)c->x[26], c->sp + 24);')
    if offset in PICK:
        return f'avatar_beard_pick(c->x[19], {PICK[offset]}, (uint32_t)c->x[20]);'
    if offset == LOADED:
        return 'avatar_beard_loaded(c->x[20], c->x[19]);'
    return None


# Written into main_table.c of a build that has these hooks and the hairstyles' (avatar_hair.py: same main; gen.py table_text), which the install step compiles next to
# the generated code: runtime/romfs_mods.c asks it at start-up, and its weak copy in the runtime library, built before
# any game is lifted, answers 0 for every other build.
TABLE_TEXT = ('\n// runtime/romfs_mods.c: this build has the Mustache and Beard hooks, so facial hair head mods are served\n'
              'int avatar_beard_hooks_built(void) { return 1; }\n')


def validate_patches(table):
    """An instruction patch on a hook's site would replace the instruction the hook is verified against and sits beside."""
    for off in table.sites.get('main', {}):
        if off in WORDS:
            raise ValueError(f'Avatar beard: patch at the hooked site main+{off:#x}')
