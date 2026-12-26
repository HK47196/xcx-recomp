"""Verified XCX DE 2.0.0 sites that features of the field share (runtime/game_field.c, runtime/game_watch.c,
runtime/chest_roll.c).

Six entry hooks:
- main+0x17dad0, the game's enemy-defeated report (it tells the squad tasks about every defeat; w1 = the enemy's
  CHR_EnList row): mods hear it as enemy.defeated.
- main+0x1d45f0, the game counting a defeat toward the enemy's family (x0 = the enemy; the family's play statistic id
  is its u16 at +0x3d66, as the game passes it on to the statistics): the game watch (runtime/game_watch.c) notes the
  family for the report that follows.
- main+0x12f960 and main+0x130340, the game's two map jumps (x0 = the request): every door, story or mission warp and
  fast travel ends in one of them (main+0x130258 picks between them, the fast travel and some scripts call them
  directly). The game watch tells a move to another zone when one lands the party there.
- main+0x84d04, the rank roll of a chest a defeated enemy leaves (w1 = its DRP_BoxTable row, w2 = a bonus in percentage
  points on each rank's chance): mods' answers to "chest-bonus" are added to w2.
- main+0x8ec808, the update of the window that shows the game's own top-left notices (x0; its state is the u16 at +0x6a,
  how many wait at +0x58): our cards in that corner wait while one is up.
Another build gets no hook.
"""

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'

HOOKS = {0x17dad0: 'rt_field_defeat(c);', 0x8ec808: 'rt_field_notice(c);',
         0x1d45f0: 'rt_watch_family(c);', 0x12f960: 'rt_watch_jump(c);', 0x130340: 'rt_watch_jump(c);',
         0x84d04: 'rt_chest_roll(c);'}
WORDS = {0x17dad0: 0x79403808, 0x8ec808: 0xa9bd7bfd,
         0x1d45f0: 0x5287acc8, 0x12f960: 0xd10203ff, 0x130340: 0xd10503ff, 0x84d04: 0xa9bb7bfd}


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; differing words there are an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('field hooks: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'field hooks: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    return HOOKS.get(address - mod.base, '')
