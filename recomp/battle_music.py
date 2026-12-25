"""Verified XCX DE 2.0.0 sites for Battle music and Overdrive music (runtime/battle_music.c, XCX_BATTLE_MUSIC,
XCX_OVERDRIVE_MUSIC).

Four entry hooks. One is on the function that picks which of the four music layers plays (main+0xdb914, run when a layer
changed); it reads one flag and returns at Original. Two more are on the functions that start (main+0x389754) and end
(main+0x389528) a battle lock, the barrier of a scripted fight; they keep a count at every setting, so a change during such
a fight is right too. The last is on the battle director's call that plays Overdrive's theme (main+0xdc05c); it reads one
flag and, at Keep battle track, returns before the game's function runs. An instruction patch on a first instruction is
fine: the hook stays in front of it. Another build gets no hooks.
"""

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'

HOOKS = {0xdb914: 'rt_battle_music_pick(c);',
         0x389754: 'rt_battle_music_lock(c, 1);',
         0x389528: 'rt_battle_music_lock(c, 0);',
         0xdc05c: 'if (rt_battle_music_overdrive(c)) return;'}
WORDS = {0xdb914: 0xa9bc7bfd, 0x389754: 0xa9be7bfd, 0x389528: 0xa9be7bfd, 0xdc05c: 0xd10103ff}


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; differing words there are an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('Battle music: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'Battle music: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    return HOOKS.get(address - mod.base, '')
