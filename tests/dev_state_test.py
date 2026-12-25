"""runtime/dev_state.c through tests/dev_state_check.c: XCX_DEV_STATE's file is in before the game's load step copies
the accepted missions (rt_dev_state_load), whatever the watching thread has seen of the load. A mission accepted after
that copy is lost at the next save. One thread plays both sides, so the game waiting for the thread is not tested here.
No game files.

    python tests/dev_state_test.py        (needs clang, or XCX_CLANG=<path to clang>; it skips without one, unless
                                           XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import re
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STEP = 'dev_state: applied x.txt, {} of {} values changed, before the game copied its accepted list'
QUIET = 'dev_state: applied x.txt, {} of {} values changed'


def clang():
    # XCX_CLANG may be a path or a name on PATH (CI's Linux job gives just 'clang')
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class DevState(unittest.TestCase):
    parts = None

    @classmethod
    def setUpClass(cls):
        cc = clang()
        if not cc:
            return
        work = ROOT / 'build' / 'test' / 'dev_state'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('dev_state_check.exe' if os.name == 'nt' else 'dev_state_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        subprocess.run([cc, '-O1', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-Wno-bitwise-instead-of-logical',   # Ubuntu's clang on runtime/simd_fp.h (through host.h)
                        '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'dev_state_check.c'), '-o', str(exe)],
                       check=True, env=env)
        r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
        if r.returncode:
            raise AssertionError('dev_state_check: exit %d\n%s%s' % (r.returncode, r.stdout, r.stderr))
        cls.out = r.stdout
        cls.parts = {}
        for line in r.stdout.splitlines():
            if line.startswith('== '):
                part = cls.parts[line[3:]] = []
            elif line.startswith(('copied', 'LOCKED', 'UNLOCKED', 'dev_state: applied')) or 'was not applied' in line:
                part.append(re.sub(r'then \d+ ms', 'then 0 ms', line))

    def setUp(self):
        if self.parts is None:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')

    def is_(self, part, *lines):
        self.assertEqual(self.parts[part], list(lines))

    def test_nothing_without_the_variable(self):
        self.is_('off', 'copied 7')

    def test_the_missions_are_in_the_list_before_the_copy(self):
        self.is_('the step before any look', STEP.format(4, 4), 'copied 7 300 301')
        self.is_('the step between the load and the quiet looks', STEP.format(4, 4), 'copied 7 300 301')
        self.is_('the step once the thread has applied the file', QUIET.format(4, 4), STEP.format(0, 4), 'copied 7 300 301')

    def test_the_step_logs_only_what_changes(self):
        """A file with hundreds of missions would otherwise log each of them a second time."""
        out = self.out.split('== three missions\n')[1].split('\n== ')[0]
        before, step = out.split(QUIET.format(3, 3) + '\n')
        self.assertIn('accept 300: added', before)
        self.assertNotIn('already in the accepted list', step)

    def test_a_load_the_thread_cannot_tell_from_play(self):
        self.is_('the same save again', STEP.format(4, 4), 'copied 7 300 301')

    def test_a_list_the_game_fills_after_the_threads_pass(self):
        self.is_("the game fills the accepted list after the thread's pass", QUIET.format(4, 4), STEP.format(4, 4),
                 'copied 7 300 301')

    def test_the_thread_applies_a_load_without_a_step(self):
        self.is_('no step at all', QUIET.format(4, 4))

    def test_the_log_says_when_nothing_could_be_applied(self):
        self.is_('no store', "dev_state: the game's load step waited 0 ms for the thread, then 0 ms; the file was not "
                             'applied (no flag store)', 'copied 7')

    def test_none_one_and_three_missions(self):
        self.is_('no mission in the file', STEP.format(1, 1), 'copied 7')
        self.is_('one mission, already accepted', STEP.format(0, 1), 'copied 7')
        self.is_('three missions', QUIET.format(3, 3), STEP.format(0, 3), 'copied 7 300 301 302')

    def test_the_second_pass_leaves_the_same_list(self):
        self.is_('a list written again, twice', QUIET.format(3, 3), STEP.format(3, 3), 'copied 301 300')
        self.is_('a mission taken out', QUIET.format(2, 2), STEP.format(0, 2), 'copied 300')


if __name__ == '__main__':
    unittest.main()
