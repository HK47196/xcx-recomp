"""Verified XCX DE 2.0.0 site of the game's session test, the one question its code asks before it shares something with
the other players of a play session ("is a session up?").

main+0x45e710 answers it: it reads the online object's provider (+0x18) and asks the provider (main+0x3bcd08); offline
there is no provider and the answer is no. About 68 places in the game ask, each deciding for itself what "up" means
for it: send an event to the other players, skip a reward that the session hands out, and so on. A co-op add-on that
runs the game's own play session makes the answer "up" everywhere, which is not what every caller wants: Simulated
Online and each add-on name the callers whose answer they need (runtime/session_answers.c, docs/sim-online/coop.md).

The hook is an entry hook, so the function's first instruction stays the game's and is checked. While no add-on's
session is on (online_ext_on), the hook returns at once and the game's own code answers. Another build gets no hook.

main+0x4dd310 ("connected?") is the same kind of check, on one of two objects of the online manager: its squad or its
co-op room. Its entry hook (runtime/sim_online.c, rt_sim_connected) answers per object while simulated online's patch
set is on and otherwise returns at once, so the game's own code answers.
"""

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'

SESSION_TEST = 0x45e710
CONNECTED = 0x4dd310   # "connected?", asked of the online manager's squad or its co-op room (runtime/sim_online.c)
HOOKS = {SESSION_TEST: 'if (rt_session_test(c)) return;',
         CONNECTED: 'if (rt_sim_connected(c)) return;'}
WORDS = {SESSION_TEST: 0xa9bd7bfd,   # stp x29, x30, [sp, #-0x30]!
         CONNECTED: 0xf9400c00}      # ldr x0, [x0, #0x18]


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; a pinned build whose words differ is an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('Session test: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'Session test: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    return HOOKS.get(address - mod.base, '')


def validate_patches(table):
    """An instruction patch on the hooked function's first instruction would replace what the hook sits in front of."""
    for off in table.sites.get('main', {}):
        if off in HOOKS:
            raise ValueError(f'Session test: patch at the hooked entry main+{off:#x}')
