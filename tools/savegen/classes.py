"""What a character's class teaches (save generator): the arts and battle skills learned by rank, and the arts palette
they start on.

The rule, read off 73 real saves: what a member has learned is exactly what the rows of its class's growth
table (CHR_ClassNNGrowth) up to its rank name, 1,606 of 1,606 members. Cross has the same over every class of the class
table, and besides that arts no class names: 118 to 121 always, and those that heart-to-hearts and missions teach.
The palette fills by itself until it is full: a member starts with the one DEF_PcList names, and each art learned later
takes the next free slot, from the two ends inward (927 of 932 members whose arts were never upgraded; the others were
changed by hand). Skills are never worn by themselves.
"""
from gameconst import CHAR_NAME_BASE, CHAR_SIZE

# from a character entry's name: eight arts and five skills worn (u16 level << 8 | row), the learned level of each art
# and skill (u8 at + row)
ARTS, SKILLS, ARTS_LEARNED, SKILLS_LEARNED = 0x2F8, 0x308, 0x5B0, 0x6B0
PALETTE, SKILL_SLOTS = 8, 5
LEARN_ARTS, LEARN_SKILLS = ('4740DC84', 'C009D20D'), ('9D485BDB', '627BC788')    # CHR_ClassNNGrowth, one row a rank
MEMBER_CLASS = {**{pc: 16 + pc for pc in range(1, 19)}, 19: 37, 20: 35, 21: 36, 22: 38}
FILL = (0, 7, 1, 6, 2, 5, 3, 4)                   # the order free palette slots fill in
# DEF_PcList: the palette of a member before joining, by slot
START_ARTS = {0: '095CB7E9', 1: '3BB6CD7B', 2: '02C60E82', 5: 'EBFD69A2', 6: 'C98F6019', 7: '91243022'}


def learned(tables, cls, rank):
    """([arts], [skills]) a class teaches up to a rank, in the order it teaches them."""
    rows = tables.by_id('CHR_Class%02dGrowth' % cls)
    up_to = [rows[r] for r in sorted(rows) if r <= rank]
    return tuple([r[c] for r in up_to for c in cols if r[c]] for cols in (LEARN_ARTS, LEARN_SKILLS))


def fill(slots, arts):
    """The palette after learning these arts: each takes the next free slot, until none is left."""
    out = list(slots)
    for a in arts:
        free = [s for s in FILL if not out[s]]
        if not free:
            break
        if a not in out:
            out[free[0]] = a
    return out


def own_palette(tables, pc, arts):
    """The palette of a member nobody changed, with these arts learned in this order."""
    start = tables.by_id('DEF_PcList')[pc]
    return fill([start[START_ARTS[s]] if s in START_ARTS else 0 for s in range(PALETTE)], arts)


def write(put, tables, k, arts, skills, worn_arts, worn_skills, level=1):
    """Character k (0 Cross, else pc id) has learned these arts and skills at this level and wears those; put(offset,
    type, value). worn_arts None leaves the palette and the skills worn alone, else eight slots (0 empty)."""
    me = CHAR_NAME_BASE + k * CHAR_SIZE
    for at, rows in ((ARTS_LEARNED, arts), (SKILLS_LEARNED, skills)):
        for r in rows:
            put(me + at + r, 'u8', level)
    if worn_arts is not None:
        for at, rows, n in ((ARTS, worn_arts, PALETTE), (SKILLS, worn_skills, SKILL_SLOTS)):
            for j in range(n):
                r = rows[j] if j < len(rows) else 0
                put(me + at + 2 * j, 'u16', level << 8 | r if r else 0)


def member(put, tables, pc, rank):
    """A member at a class rank: what the class taught it by then, and the palette that gives."""
    arts, skills = learned(tables, MEMBER_CLASS[pc], rank)
    write(put, tables, pc, arts, skills, own_palette(tables, pc, arts), [])
