"""The game's condition rows and quest chains, read one way for every module (save generator).

FLD_GameCondition holds up to ten (condType, cond) pairs that must all hold; each pair names a row of a sub table:
type 1 FLD_ConditionList_Scenario (story range), 2 FLD_ConditionList_Quest (four (mission, min state, max state)
slots), 4 FLD_ConditionList_Flag (flag width type, index, value). Conditions reads them from a gamefiles.Tables;
chain() walks a mission's main chain of step rows.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gamefiles import murmur3  # noqa: E402
from gameconst import QUEST_SLOTS  # noqa: E402

_TYPE_COLS = [('%08X' % murmur3('condType%d' % i), 'condType%d' % i) for i in range(1, 11)]
_COND_COLS = [('%08X' % murmur3('cond%d' % i), 'cond%d' % i) for i in range(1, 11)]


def _get(row, cols):
    """A column of a row by its hash, else by its plain name."""
    h, plain = cols
    return row[h] if h in row else row.get(plain)


class Conditions:
    """Game conditions of one set of common tables. `cond` is {_id: row} of FLD_GameCondition in file order; `sub`
    holds the resolved sub tables by condition type (type 1 rows also answer to S_FLG_MIN / S_FLG_MAX)."""

    def __init__(self, tables):
        self.cond = {r['_id']: r for r in tables.rows('FLD_GameCondition')}
        self.sub = {1: tables.by_id('FLD_ConditionList_Scenario', ['S_FLG_MIN', 'S_FLG_MAX']),
                    2: tables.by_id('FLD_ConditionList_Quest'), 4: tables.by_id('FLD_ConditionList_Flag')}

    def parts(self, gid):
        """(type, sub-row or id) pairs of a FLD_GameCondition row; a pair whose sub row is missing keeps its id."""
        g = self.cond.get(gid)
        if not g:
            return []
        out = []
        for tc, cc in zip(_TYPE_COLS, _COND_COLS):
            ty, c = _get(g, tc), _get(g, cc)
            if ty:
                out.append((ty, self.sub.get(ty, {}).get(c, c)))
        return out

    @staticmethod
    def quest_slots(row):
        """(mission, min state, max state) of each used slot of a FLD_ConditionList_Quest row."""
        return [(row[q], row[lo], row[hi]) for q, lo, hi in QUEST_SLOTS if row.get(q)]


def of(tables):
    """The Conditions of a Tables object, built once."""
    c = getattr(tables, '_conditions', None)
    if c is None:
        c = tables._conditions = Conditions(tables)
    return c


def chain(q, kids, mission):
    """(main-chain rows, other rows sorted by id) of a mission: the step rows reached from the mission's
    next_quest_a through each step's next_quest_a, stopping at a row already taken; `kids` is {_id: row} of the
    mission's step rows (rows whose prt_quest_id is the mission) and `q` {_id: row} of the mission rows."""
    out, seen, nxt = [], set(), q[mission]['next_quest_a']
    while nxt in kids and nxt not in seen:
        seen.add(nxt)
        out.append(kids[nxt])
        nxt = kids[nxt]['next_quest_a']
    rest = [r for i, r in sorted(kids.items()) if i not in seen]
    return out, rest
