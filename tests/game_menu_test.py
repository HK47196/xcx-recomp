"""runtime/game_menu.c through tests/game_menu_check.c: the test plan lines gamemenu and gamemenupick find a row of the
game's main menu by its label or message id, on a made-up menu. No game files.

    python tests/game_menu_test.py        (needs clang, or XCX_CLANG=<path to clang>; it skips without one, unless
                                           XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import re
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    # XCX_CLANG may be a path or a name on PATH (CI's Linux job gives just 'clang')
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class GameMenu(unittest.TestCase):
    out = None

    @classmethod
    def setUpClass(cls):
        cc = clang()
        if not cc:
            return
        work = ROOT / 'build' / 'test' / 'game_menu'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('game_menu_check.exe' if os.name == 'nt' else 'game_menu_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        subprocess.run([cc, '-O1', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-Wno-bitwise-instead-of-logical',   # Ubuntu's clang on runtime/simd_fp.h (through host.h)
                        '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'game_menu_check.c'), '-o', str(exe)],
                       check=True, env=env)
        r = subprocess.run([str(exe)], capture_output=True, env=env, timeout=60)
        cls.out = r.stdout.decode('utf-8')
        if r.returncode:
            raise AssertionError('game_menu_check: exit %d\n%s' % (r.returncode, cls.out))
        cls.parts = {}
        for line in cls.out.splitlines():
            if line.startswith('== '):
                part = cls.parts[line[3:]] = []
            else:
                part.append(line.removeprefix('game menu: '))

    def setUp(self):
        if self.out is None:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')

    def ends(self, part, text):
        self.assertEqual(self.parts[part][-2], text)
        return int(re.fullmatch(r'frames (\d+)', self.parts[part][-1])[1])

    def test_a_row_by_label_or_id(self):
        self.ends('move mAP', "gamemenu mAP: on 'Map' (0x102) after 3 presses")   # Plus, Down, Down
        self.ends('move system', "gamemenu system: on 'System' (0x107) after 3 presses")   # Up over the first row
        self.ends('move 0x101', "gamemenu 0x101: on 'Missions' (0x101) after 2 presses")   # Down over the last row

    def test_the_line_ends_when_it_cannot_run(self):
        self.ends('move Party', 'the fake pad did not take the press (XCX_FAKE_PAD=1)')
        self.ends('move ', 'gamemenu needs a label or an id')

    def test_a_picked_row_waits_for_its_sub_list(self):
        self.ends('pick System', "gamemenupick System: chose 'System' (0x107) after 3 presses")
        self.assertTrue(any(line.startswith('on sub row 0') for line in self.parts['pick System']))
        self.ends('move System', "gamemenu System: on 'System' (0x202) after 2 presses")   # the sub-list's own row

    def test_a_picked_row_that_closes_the_menu(self):
        self.assertLess(self.ends('pick Map', "gamemenupick Map: chose 'Map' (0x102) after 5 presses"), 90)

    def test_a_row_that_comes_late(self):
        self.ends('move Late', "gamemenu Late: on 'Late' (0x203) after 1 presses")

    def test_a_row_without_the_games_table(self):
        self.ends('move Row Test', "gamemenu Row Test: on 'Row Test' (0x0) after 1 presses")

    def test_not_found_names_the_rows_on_screen(self):
        self.assertGreaterEqual(self.ends('move No Such Row', self.parts['move No Such Row'][-2]), 90)
        seen = self.parts['move No Such Row'][-2]
        self.assertIn("not found; seen: main 0 'Party' 0x100, main 1", seen)
        self.assertNotIn('sub ', seen)
        self.assertIn("sub 4 'Row Test' 0x0", self.parts['move Nope'][-2])
        self.assertIn('not found; seen: main 0', self.parts['move Gone'][-2])
        self.assertNotIn('sub ', self.parts['move Gone'][-2])

    def test_a_long_label_is_cut_between_characters(self):
        self.assertEqual(self.parts['long text'][-1], '46 0')   # and the uncut text still finds it

    def test_the_hook_does_no_harm(self):
        for bad in ('BAD LOOKUP', 'REGISTERS CHANGED', 'RETURNED'):
            self.assertNotIn(bad, self.out)


if __name__ == '__main__':
    unittest.main()
