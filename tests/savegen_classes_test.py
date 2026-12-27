"""tools/savegen/classes.py on invented tables: what a class teaches by rank, and the palette it starts with.

    python tests/savegen_classes_test.py -v

Runs on any Python 3.11 or newer; no game, no game data.
"""
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools' / 'savegen'))
import classes as C  # noqa: E402
import fields  # noqa: E402
from gameconst import CHAR_NAME_BASE, CHAR_SIZE  # noqa: E402

A, B, X, Y = C.LEARN_ARTS + C.LEARN_SKILLS


def grow(*rows):
    return {i + 1: dict({A: 0, B: 0, X: 0, Y: 0}, **r) for i, r in enumerate(rows)}


# member 2's class: two arts at rank 1, one at each later rank, skills from rank 3 in either column
GROWTH = {18: grow({A: 10, B: 1}, {B: 2}, {A: 11, X: 5}, {A: 12, Y: 6}, {A: 13}, {B: 3}, {A: 14}, {A: 15}),
          1: grow({A: 10}, {A: 11, X: 7}), 2: grow({B: 1}, {B: 2, Y: 8})}
# member 2 joins at rank 2 with two arts on the palette; DEF_PcList names it
START = {2: dict({c: 0 for c in C.START_ARTS.values()}, **{C.START_ARTS[0]: 10, C.START_ARTS[7]: 1})}
TABLES = dict({'CHR_Class%02dGrowth' % c: r for c, r in GROWTH.items()},
              DEF_PcList=START,
              BTL_ArtsList={i: {'WpnType': 10 if i >= 10 else 6} for i in (1, 2, 3, 10, 11, 12, 13, 14, 15)},
              CHR_ClassInfo={1: {'promotion_A': 2, 'promotion_B': 0, 'promotion_C': 0, 'MaxLevel': 10, '_id': 1},
                             2: {'promotion_A': 0, 'promotion_B': 0, 'promotion_C': 0, 'MaxLevel': 10, '_id': 2}})
T = SimpleNamespace(by_id=lambda n, c=(): TABLES[n], rows=lambda n, c=(): list(TABLES[n].values()))


def made(text):
    st = SimpleNamespace(data={}, notes=[], roster={2}, grants=[])
    fields.apply(st, {'class': text}, {2: 'L'}, T)

    def at(k, off):
        return st.data.get(CHAR_NAME_BASE + k * CHAR_SIZE + off, (0, 0))[1]
    return at


class Classes(unittest.TestCase):
    def test_learned_up_to_the_rank(self):
        self.assertEqual(C.learned(T, 18, 2), ([10, 1, 2], []))
        self.assertEqual(C.learned(T, 18, 4), ([10, 1, 2, 11, 12], [5, 6]))      # both skill columns

    def test_member_rank_teaches(self):
        at = made('L=4')
        self.assertEqual([r for r in range(1, 20) if at(2, C.ARTS_LEARNED + r)], [1, 2, 10, 11, 12])
        self.assertEqual([r for r in range(1, 20) if at(2, C.SKILLS_LEARNED + r)], [5, 6])
        self.assertEqual([at(2, C.ARTS + 2 * j) & 255 for j in range(8)], [10, 2, 12, 0, 0, 0, 11, 1])
        self.assertEqual([at(2, C.SKILLS + 2 * j) for j in range(5)], [0] * 5)    # skills are not worn by themselves

    def test_palette_fills_from_the_ends_inward_in_learned_order(self):
        at = made('L=8')
        self.assertEqual([at(2, C.ARTS + 2 * j) & 255 for j in range(8)], [10, 2, 12, 3, 14, 13, 11, 1])

    def test_cross_has_every_class_he_took(self):
        at = made('cross=2,cross_rank=1')                # Drifter mastered, his promotion at rank 1
        self.assertEqual([r for r in range(1, 20) if at(0, C.ARTS_LEARNED + r)], [1, 10, 11])
        self.assertEqual([r for r in range(1, 20) if at(0, C.SKILLS_LEARNED + r)], [7])


if __name__ == '__main__':
    unittest.main()
