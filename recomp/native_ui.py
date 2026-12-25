"""Verified XCX DE 2.0.0 hook points of the native Online screens, for Lua mods (docs/mods/05-native-ui-hooks.md).

Each hook is one guest function entry that the generator starts with `if (rt_native_ui_hook(id, c)) return;`. The
runtime (runtime/native_ui_adapter.c) answers a hook only when its caller is the one guarded call (`caller`, the return
address of that call) and the Online mode in effect asks for it (Co-op or Hybrid, see docs/sim-online/coop.md), so a
hook never changes any other use of the same function. Every hooked entry and every guarded call is checked against
its original instruction word; another build gets no hook.
"""

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'
BASE = 0x7000000000

# (id, name, function entry, return address of the guarded call), main-relative offsets.
HOOKS = (
    (0, 'connect.story', 0xc89f0, 0x8383e8),    # the story condition 0x2280 of the connect entry's enabled check
    (1, 'connect.online', 0x4e3ae4, 0x78b8e4),  # the connect state machine's online query (state 14)
    (2, 'connect.flag', 0x54ace0, 0x78bab4),    # the connect state machine's named-flag check (state 18)
    (3, 'squad.idle_online', 0xc8860, 0x71632c),  # the squad screen view's idle connection query
    (4, 'squad.input', 0x717460, 0x716338),     # the squad screen view's idle input handler
    (5, 'squad.state', 0x716370, 0x71631c),     # the squad screen view's state handler (dialog answers and waits)
    (6, 'squad.message', 0x9262a0, 0x716cb8),   # the message post inside the create-failure state (0x17)
    # The details screen, opened by the adapter after a create or join succeeded; each answers only while it is open.
    (7, 'details.online', 0xc8960, 0x715c84),   # the details update's "still online?" query, and the session query (answer table, hook 10)
    (8, 'details.timer', 0x715e84, 0x715ca4),   # the details update's countdown refresh
    (9, 'details.close', 0x8f0218, 0x715d78),   # the details screen closing after a button press (logged, never answered); the game's own
                                                # close after its window for an ended squad returns to main+0x715c78
    # The "online state ready" query the main menu's Online rows ask after the session query (hook 7). It answers only through the
    # answer table (runtime/session_answers.c), by caller. `caller` is one of its sites.
    (10, 'online.ready', 0xc8908, 0x838448),
)
NAMES = {name: hook_id for hook_id, name, _, _ in HOOKS}
ENTRIES = {entry: f'if (rt_native_ui_hook({hook_id}, c)) return;' for hook_id, _, entry, _ in HOOKS}

# The online query (hook 1) is also called by the squad screen input handler for every card; that call site is answered for
# the create and join cards only, so the game's own confirmation window appears.
SQUAD_INPUT_ONLINE = 0x7174a4

# Original instruction words: each hooked function's first instruction, and the bl in front of each guarded return address.
WORDS = {
    0xc89f0: 0xd10203ff,
    0x8383e4: 0x97e24183,
    0x4e3ae4: 0xa9be7bfd, 0x54ace0: 0xd100c3ff, 0xc8860: 0xa9be7bfd, 0x717460: 0xa9ba7bfd, 0x716370: 0xa9ba7bfd, 0x9262a0: 0xa9be7bfd,
    0x78b8e0: 0x97f56081, 0x78bab0: 0x97f6fc8c, 0x716328: 0x97e6c94e, 0x716334: 0x9400044b, 0x716318: 0x94000016, 0x716cb4: 0x94083d7b,
    0x7174a0: 0x97f73191,
    # the guest functions the input hook calls: the pad poll and the button animation
    0x40b93c: 0xa9bd7bfd, 0x55faf4: 0xa9bd7bfd,
    # the busy window's on and off (the squad state hook calls them). Both, and the accessor after them, start with the same adrp (the
    # dialog holder's page), so that word alone does not tell them apart: each is also checked at its tail branch, which goes to a
    # different method (on: main+0x9291e4, off: main+0x929340)
    0x40f1dc: 0xd000cd88, 0x40f1e8: 0x141467ff,
    0x40f1ec: 0xd000cd88, 0x40f1f8: 0x14146852,
    # the details screen's hooked entries and guarded calls
    0xc8960: 0x9000ea28, 0x715e84: 0xd101c3ff, 0x8f0218: 0xa9be7bfd, 0x715c80: 0x97e6cb38, 0x715ca0: 0x94000079, 0x715d74: 0x94076929,
    0x715c74: 0x94076969,
    # the "online state ready" query and its guarded call
    0xc8908: 0xa9be7bfd, 0x838444: 0x97e24131,
}


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; a pinned build whose words differ is an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != BASE:
        raise ValueError('Native UI: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'Native UI: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    return ENTRIES.get(address - mod.base, '')


def validate_patches(table):
    """A patch on a checked word would change what a hook was checked against: a hooked entry or a guarded call."""
    for off in table.sites.get('main', {}):
        if off in WORDS:
            raise ValueError(f'Native UI: patch at the hooked site main+{off:#x}')
