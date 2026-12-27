"""The accepted list in a made state (tools/savegen/savegen.py State.lines): no game, no game data.

    python tests/savegen_accepted_test.py -v

The game copies the list once while the save loads. The lines are written meanwhile, so the order has to hold wherever
the copy falls: it must find every mission listed so far and none that its filter leaves out.
"""
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'tools' / 'savegen'))
import savegen  # noqa: E402
from gameconst import MISSION_INDEX, TAKEN_BASE  # noqa: E402

DONE, OPEN = (30, 10, 20), 40       # mission ids in the order taken; mission <m> has the state index 100 + m


def state():
    st = savegen.State(SimpleNamespace(q={m: {MISSION_INDEX: 100 + m} for m in (*DONE, OPEN, 50)}))
    st.story = 1234
    st.accept = [*DONE, OPEN]
    st.flags = {(2, 100 + m): 2 for m in DONE}
    st.flags.update({(2, 100 + OPEN): 1, (1, TAKEN_BASE + OPEN): 1, (1, TAKEN_BASE + DONE[0]): 1, (2, 150): 2})
    st.flags.update({(1, i): 1 for i in range(40)})
    st.data = {0x100: ('u16', 7)}
    st.data_or = {0x200: 4}
    return st


def copied(lines):
    """What the game's copy of the list holds when it is taken after these lines."""
    listed, flags = [], {}
    for line in lines:
        key, _, value = line.partition('=')
        if key == 'accept':
            listed.append(int(value))
        elif key.startswith('flag:'):
            bits, index = key[5:].split(':')
            flags[int(bits), int(index)] = int(value)
    return [m for m in listed if flags.get((1, TAKEN_BASE + m)) or flags.get((2, 100 + m), 0) >= 2]


class AcceptedTest(unittest.TestCase):
    def check(self, st, lines):
        """Every mission is kept from its own accept= line on, and the list ends before the long blocks."""
        for n, line in enumerate(lines, 1):
            if line.startswith('accept='):
                self.assertEqual(copied(lines[:n])[-1:], [int(line[7:])])
        last = lines.index('accept=%d' % st.accept[-1])
        self.assertEqual(copied(lines[:last + 1]), st.accept)
        self.assertEqual(copied(lines), st.accept)
        # before it: the comment, the story, one flag and one line for each mission
        self.assertLessEqual(last + 1, 2 + 2 * len(st.accept))

    def test_the_list_follows_the_flags_its_copy_tests(self):
        st = state()
        self.check(st, st.lines())
        self.assertEqual(st.lines()[1], 'scenario=1234')

    def test_each_setting_is_written_once(self):
        lines = state().lines()
        self.assertEqual(len(lines), len(set(lines)))
        self.assertEqual(len(lines), 2 + len(state().flags) + 4 + 1 + 1)

    def test_a_mission_without_flags_of_its_own_is_still_listed(self):
        st = state()
        st.accept.append(99)                                         # not in the mission table
        self.assertIn('accept=99', st.lines())


if __name__ == '__main__':
    unittest.main()
