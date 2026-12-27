"""Save generator, game data fields: funds, Miranium, tickets, division, affinity, the active party and
classes, written into the game data object (main+0x1DC1408) through XCX_DEV_STATE data: lines
(runtime/dev_state.c), and Affinity Chart links as the flag store values the game's own setter writes. The offsets are
in gameconst.py.

Recipe keys (docs/save-generator.md), each also a command-line option of `savegen.py state`:
    "funds": 500000, "miranium": 30000, "tickets": 1000        plain amounts
    "division": 4                                               1..8 (the game's division ids, in menu order)
    "affinity": {"Elma": 3, "Lin": 2.5}                         hearts per member (0..5, in tenths)
    "party": ["Elma", "Lin", "Irina"]  or  "solo"               the active party after Cross (up to 3)
    "class": {"cross": 7, "cross_rank": 5, "Lin": 20}           Cross's class (CHR_ClassInfo row) and rank; members'
                                                                class ranks (each member has one class). What a
                                                                class teaches up to the rank is learned (classes.py)
    "links": [1, 2, 5]  or  "all"                               Affinity Chart links (npc_relatelist rows): 4-bit flag
                                                                <flagname> = 1, as evt_status.set RELATE <row> 1 does
                                                                (a value the state already sets for it is kept)
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import classes  # noqa: E402
from didyoumean import fail, is_number, number, unknown  # noqa: E402
from gameconst import CHAR_NAME_BASE, CHAR_SIZE  # noqa: E402

CLASS, RANK, CLASS_EXP = 0x2F0, 0x2F4, 0x2F6
AFF_POINTS, AFF_LEVEL, ROSTER_STATE = 0x7B0, 0x7B2, 0x7F4
FUNDS, MIRANIUM, TICKETS = 0x1B5CC, 0x1B5D0, 0x1B5D4
# 8-byte slots {u16 slot id, u16 the game's own, u32 5 (Cross) / 10 (member)}
PARTY, PARTY_SLOTS = 0x1B5DC, 4
DIVISION = 0x79ACC                            # u8 1..8
# Cross's class table: one 0x24-byte row per class (CHR_ClassInfo row 1..16), u16 rank then u16 class EXP; rank >= 1
# means learned. On the chapter 3 save: Drifter 10, its three promotions 1, the rest 0.
CROSS_CLASSES, CROSS_CLASS_ROW = 0x1B38C, 0x24
CROSS_CLASS_COUNT = 16
MEMBER_RANK_MAX = 20
PROMOTIONS = ('promotion_A', 'promotion_B', 'promotion_C')      # CHR_ClassInfo
# a row per affinity level 0..50, ten per heart: the points the level starts at
AFF_TABLE, AFF_START = 'TWN_FriendRank', 'BCA71842'

KEYS = {'funds': 'an amount, up to 99999999', 'miranium': 'an amount, up to 99999999',
        'tickets': 'an amount, up to 9999', 'division': "1 to 8, in the game's menu order",
        'affinity': 'hearts per member, 0 to 5: Elma=3,Lin=2.5',
        'party': 'up to three members after Cross, or solo',
        'class': "cross=<1-16>, cross_rank=<n>, and members' class ranks, Lin=20",
        'links': 'comma list of Affinity Chart link rows, or all'}


def entry(k):
    return CHAR_NAME_BASE + k * CHAR_SIZE


def pc_of(name, names):
    s = str(name).strip()
    if is_number(s):
        return number('pc id', s, min(names), max(names))
    low = {v.lower(): k for k, v in names.items()}
    if s.lower() not in low:
        unknown('member', s, names.values(), 'or a pc id')
    return low[s.lower()]


def pairs(v):
    """'Elma=3,Lin=2.5' or a dict -> [(key, value str)]."""
    if isinstance(v, dict):
        return [(str(k), str(x)) for k, x in v.items()]
    out = []
    for part in str(v).split(','):
        if part.strip():
            k, _, x = part.partition('=')
            if k.strip().lower() in [o.lower() for o, _ in out]:
                fail("'%s' is given twice in '%s'" % (k.strip(), v))
            out.append((k.strip(), x.strip()))
    return out


def as_cli(key, v):
    """A recipe value as the command-line string of its option."""
    if isinstance(v, dict):
        return ','.join('%s=%s' % kv for kv in v.items())
    if isinstance(v, list):
        return ','.join(str(x) for x in v)
    return str(v)


def class_rows(tables):
    rows = {r['_id']: r for r in tables.rows('CHR_ClassInfo', [*PROMOTIONS, 'MaxLevel'])}
    return {k: r for k, r in rows.items() if 1 <= k <= CROSS_CLASS_COUNT}


def class_path(rows, target):
    """Classes from Drifter (1) to the target along the promotions, the target last."""
    parent = {}
    for k, r in rows.items():
        for c in (r['promotion_A'], r['promotion_B'], r['promotion_C']):
            if c:
                parent[c] = k
    path, k = [target], target
    while k in parent and parent[k] not in path:
        k = parent[k]
        path.insert(0, k)
    if path[0] != 1:
        fail('class %d is not reached from Drifter by promotions' % target)
    return path


def apply(st, opts, names, tables):
    """Write the options' fields into the state (st.data, st.grants); opts = {key: command-line string}."""
    def u(off, ty, v):
        st.data[off] = (ty, int(v))

    # every member recruited in this state gets the roster state a real join leaves (6; 3 = met, 0 = never met), as
    # the recruit flag alone leaves it at the base save's value
    for pc in sorted(st.roster):
        if 1 <= pc <= 22:
            u(entry(pc) + ROSTER_STATE, 'u8', 6)

    for key, off, cap in (('funds', FUNDS, 99999999), ('miranium', MIRANIUM, 99999999), ('tickets', TICKETS, 9999)):
        v = opts.get(key)
        if v not in (None, ''):
            n = number(key, v, 0, cap)
            u(off, 'u32', n)
            st.notes.append('%s %d' % (key, n))
            if key == 'miranium' and n > 16000:
                st.notes.append('Miranium above the storage the save has (16,000 on the chapter 3 save; FN Miranium '
                                'probes raise it) shows red in the menu')
    v = opts.get('division')
    if v not in (None, ''):
        n = number('division', v, 1, 8)
        u(DIVISION, 'u8', n)
        st.notes.append('division %d' % n)
    v = opts.get('affinity')
    if v not in (None, ''):
        start = {r['_id']: r[AFF_START] for r in tables.rows(AFF_TABLE)}
        if len({pc_of(who, names) for who, _ in pairs(v)}) < len(pairs(v)):
            fail("affinity '%s': a member twice" % v)
        for who, hearts in pairs(v):
            pc = pc_of(who, names)
            if not re.fullmatch(r'[0-4](\.[0-9])?|5(\.0)?', hearts):
                fail('affinity %s=%s: hearts from 0 to 5, in tenths' % (who, hearts))
            lv = round(float(hearts) * 10)
            # the points and the level byte together: the game reads the level byte, it does not recompute it
            u(entry(pc) + AFF_POINTS, 'u16', start[lv])
            u(entry(pc) + AFF_LEVEL, 'u8', lv)
            if pc not in st.roster:
                st.notes.append('affinity for %s, who is not recruited in this state' % names.get(pc, pc))
        st.notes.append('affinity %s' % ', '.join('%s %s hearts' % p for p in pairs(v)))
    v = opts.get('party')
    if v not in (None, ''):
        solo = str(v).strip().lower() in ('solo', 'none', 'alone')
        who = [] if solo else [pc_of(k, names) for k, _ in pairs(v)]
        if len(set(who)) < len(who):
            fail("party '%s': a member twice" % v)
        if len(who) > PARTY_SLOTS - 1:
            fail('party: at most %d members besides Cross' % (PARTY_SLOTS - 1))
        slots = [(0x0001, 5)] + [(2 | pc << 8, 10) for pc in who]
        slots += [(0, 0)] * (PARTY_SLOTS - len(slots))
        for i, (sid, val) in enumerate(slots):
            # a filled slot's high half is the game's (0x0306 for Cross in class 16): only the id is
            # written there; an empty slot is cleared whole
            u(PARTY + 8 * i, 'u16' if sid else 'u32', sid)
            u(PARTY + 8 * i + 4, 'u32', val)
        for pc in who:
            if pc not in st.roster:
                st.notes.append('party member %s is not recruited in this state (add them to members)' %
                                names.get(pc, pc))
        st.notes.append('party: Cross%s' % ''.join(', ' + names.get(pc, str(pc)) for pc in who))
    v = opts.get('class')
    if v not in (None, ''):
        rows = None
        cross, cross_rank = None, None
        members = set()
        for who, x in pairs(v):
            w = who.lower()
            if w == 'cross':
                cross = number('class cross', x, 1, CROSS_CLASS_COUNT)
            elif w == 'cross_rank':
                cross_rank = number('class cross_rank', x, 1, 99)      # the class's own top rank is checked below
            else:
                pc = pc_of(who, names)
                if pc in members:
                    fail("class '%s': a member twice" % v)
                members.add(pc)
                r = number('class rank of %s' % who, x, 1, MEMBER_RANK_MAX)
                u(entry(pc) + RANK, 'u16', r)
                u(entry(pc) + CLASS_EXP, 'u16', 0)
                classes.member(u, tables, pc, r)
                st.notes.append('%s class rank %d' % (names.get(pc, pc), r))
        if cross is not None or cross_rank is not None:
            rows = class_rows(tables)
            cross = 1 if cross is None else cross
            top = rows[cross]['MaxLevel'] or 10
            rank = cross_rank if cross_rank is not None else top
            if not 1 <= rank <= top:
                fail('Cross rank %d: 1..%d for class %d' % (rank, top, cross))
            path = class_path(rows, cross)
            learned = {}
            # every class on the way there mastered (the game opens a promotion at the earlier class's top rank),
            # their promotions opened (rank 1), the asked class at the asked rank
            for k in path[:-1]:
                learned[k] = rows[k]['MaxLevel'] or 10
            for k in path[:-1]:
                for c in (rows[k]['promotion_A'], rows[k]['promotion_B'], rows[k]['promotion_C']):
                    if c and c not in learned:
                        learned[c] = 1
            learned[cross] = rank
            for k, r in sorted(learned.items()):
                u(CROSS_CLASSES + (k - 1) * CROSS_CLASS_ROW, 'u16', r)
                classes.write(u, tables, 0, *classes.learned(tables, k, r), None, None)
            u(entry(0) + CLASS, 'u32', cross)
            u(entry(0) + RANK, 'u16', rank)
            u(entry(0) + CLASS_EXP, 'u16', 0)
            u(CROSS_CLASSES + (cross - 1) * CROSS_CLASS_ROW + 2, 'u16', 0)
            st.notes.append('Cross class %d rank %d (path %s)' % (
                cross, rank, '>'.join(map(str, path))))
    v = opts.get('links')
    if v not in (None, ''):
        ids = []
        if str(v).strip().lower() == 'all':
            ids = sorted(r['_id'] for r in tables.rows('npc_relatelist'))
        else:
            ids = [number('Affinity Chart link', x, 1, 65535) for x in str(v).split(',') if x.strip()]
        # what the game's own setter (evt_status.set RELATE <row> 1) writes: the 4-bit flag at the row's flagname
        flag = {r['_id']: r['flagname'] for r in tables.rows('npc_relatelist', ['flagname'])}
        for i in ids:
            if i not in flag:
                fail('no Affinity Chart link %d (npc_relatelist rows 1..%d)' % (i, max(flag)))
            if not st.flags.get((4, flag[i])):   # a value the state already has (later play: 6 in real saves) is kept
                st.flags[(4, flag[i])] = 1
        st.notes.append('%d Affinity Chart links' % len(ids))
