"""tools/cheats.py: a code cave inside main's image, past its code, where the cheat's own branch jumps.

Cheats for this game usually keep their caves past the end of main's image, which is never run and reads as zeros.
A cheat made with a spreadsheet weapon editor (#681) puts its cave in main's read-only data instead, writes the cave
and the bl into it in one cheat, and runs on an emulator. Setup must build that cave like any other: the bl's site
gets the cave's words, so the game never jumps into the data. A small stand-in for main holds the hooked instruction
and some data where the cave goes, so no game files are read.
"""
import struct
import sys
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
try:
    import lz4.block  # noqa: F401  (recomp/nso.py reads NSOs with it; these tests never do)
except ImportError:
    lz4 = types.ModuleType('lz4')
    lz4.block = types.ModuleType('lz4.block')
    sys.modules['lz4'], sys.modules['lz4.block'] = lz4, lz4.block
import cheats  # noqa: E402
from lifter import Lifter  # noqa: E402

SITE = 0x1000          # the hooked instruction
CODE_END = 0x2000      # main's code ends here; read-only data follows
CAVE = 0x3000          # in the data, inside main's image
IMAGE = 0x4000
HOOKED = 0x52802000    # mov w0, #0x100
DATA = 0x3F800000      # what the data holds where the cave goes (1.0f): not zeros
LDP = 0xA9402408       # ldp x8, x9, [x0]
STR = 0xF9015520       # str x0, [x9, #0x2a8]
RET = cheats.RET
LDR_W0_16 = 0x18000080   # ldr w0, <its own address + 0x10>


def stand_in():
    m = cheats.Main.__new__(cheats.Main)
    image = bytearray(IMAGE)
    struct.pack_into('<I', image, SITE, HOOKED)
    for a in range(CAVE - 0x100, CAVE + 0x100, 4):
        struct.pack_into('<I', image, a, DATA)
    m.image, m.text, m.code_end = bytes(image), (0, CODE_END), CODE_END
    m.lifter = Lifter(cheats.BASE, 'c')
    return m


def bl(frm, to):
    return 0x94000000 | ((to - frm) >> 2) & 0x3FFFFFF


def b(frm, to):
    return 0x14000000 | ((to - frm) >> 2) & 0x3FFFFFF


def write8(off, lo, hi):
    return f'08000000 {off:08X} {hi:08X} {lo:08X}'


def write4(off, w):
    return f'04000000 {off:08X} {w:08X}'


def classify(*lines):
    c, = cheats.parse('\n'.join(['[Editor]', *lines]), 'Test')
    cheats.classify(stand_in(), c, {})
    return c


class CaveInImage(unittest.TestCase):
    def test_the_issue_681_shape(self):
        # the cave's two 8-byte writes, then the bl into it, as the weapon editor writes them
        c = classify(write8(CAVE + 8, LDP, RET), write8(CAVE, STR, LDP), write4(SITE, bl(SITE, CAVE)))
        self.assertEqual((c.kind, c.note), ('code', ''))
        self.assertEqual(c.sites, {SITE: [STR, LDP, LDP]})

    def test_bl_first(self):
        c = classify(write4(SITE, bl(SITE, CAVE)), write4(CAVE, LDP), write4(CAVE + 4, RET))
        self.assertEqual(c.kind, 'code')
        self.assertEqual(c.sites, {SITE: [LDP]})

    def test_the_cave_ends_at_its_last_written_word(self):
        # a write elsewhere in the data is not part of the cave: the cheat is not code alone, the VM runs that write
        c = classify(write4(CAVE, LDP), write4(CAVE + 4, RET), write4(CAVE + 0x40, 5), write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'mixed')
        self.assertEqual(c.states, [{SITE: [LDP]}])

    def test_data_writes_without_a_branch_stay_data(self):
        c = classify(write4(CAVE, LDP), write4(CAVE + 4, RET))
        self.assertEqual(c.kind, 'data')

    def test_a_data_write_right_after_the_ret_stays_data(self):
        # the cave ends at its ret: the word after it is a value the VM writes, not part of the cave
        c = classify(write4(CAVE, LDP), write4(CAVE + 4, RET), write4(CAVE + 8, 5), write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'mixed')
        self.assertEqual(c.states, [{SITE: [LDP]}])

    def test_a_data_write_right_after_a_b_back_stays_data(self):
        # a b cave: its last word jumps back past the site; the word after that is a value, not the cave's
        c = classify(write4(CAVE, LDP), write4(CAVE + 4, b(CAVE + 4, SITE + 4)), write4(CAVE + 8, 5),
                     write4(SITE, b(SITE, CAVE)))
        self.assertEqual(c.kind, 'mixed')
        self.assertEqual(c.states, [{SITE: [LDP]}])

    def test_a_data_write_right_after_a_br_stays_data(self):
        # br x16 ends the walk too; the cave cannot end on it, so the cheat is unavailable, for that reason
        c = classify(write4(CAVE, LDP), write4(CAVE + 4, 0xD61F0200), write4(CAVE + 8, 5), write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'unsupported')
        self.assertNotIn(f'main+{CAVE + 8:X}', c.note)

    def test_a_b_over_a_literal(self):
        # ldr w0, L; b over; L: the constant; over: ret
        c = classify(write4(CAVE, 0x18000040), write4(CAVE + 4, b(CAVE + 4, CAVE + 12)), write4(CAVE + 8, 0x1234),
                     write4(CAVE + 12, RET), write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'code')
        self.assertEqual(c.sites[SITE][0], 0x52824680)   # movz w0, #0x1234, then the jump on past the site

    def test_a_literal_behind_a_gap(self):
        # ldr w0, CAVE+0x10; ret; the constant written two words past the ret: part of the cave, built into a movz
        c = classify(write4(CAVE, LDR_W0_16), write4(CAVE + 4, RET), write4(CAVE + 0x10, 0x1234),
                     write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'code')
        self.assertEqual(c.sites, {SITE: [0x52824680]})   # movz w0, #0x1234

    def test_a_literal_the_cheat_does_not_write(self):
        # the constant is the game's own word there, as on the console
        c = classify(write4(CAVE, LDR_W0_16), write4(CAVE + 4, RET), write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'code')
        self.assertEqual(c.sites, {SITE: [0x52800000, 0x72A7F000]})   # movz w0, #0; movk w0, #0x3f80, lsl #16

    def test_a_branch_into_data_the_cheat_does_not_write(self):
        # no game function and no cave there: refused with the reason, not built into a jump the game cannot take
        c = classify(write4(SITE, bl(SITE, CAVE)))
        self.assertEqual(c.kind, 'unsupported')
        self.assertIn(f'main+{CAVE:X}', c.note)


if __name__ == '__main__':
    unittest.main()
