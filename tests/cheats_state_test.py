"""runtime/cheats.c: reading mods/cheats-enabled.txt, and code_store's log line for a missed instruction write.

tests/cheats_state_check.c includes cheats.c and prints the lines state_read keeps. The file is written the way
editors write it (a UTF-8 BOM, CRLF line ends, comments); every cheat in it, the first included, must come back.
With --code-store it runs a mixed cheat after one that leaves r0 set (#243): code_store logs the write that missed
its word, once, and stays quiet when the register was cleared.
Needs clang (MSYS2 UCRT64 on Windows).
"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOM = b'\xef\xbb\xbf'


def clang():
    found = shutil.which('clang') or ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64)')
class CheatsState(unittest.TestCase):
    exe = None

    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        rt = ROOT / 'runtime'
        plat = 'win32' if os.name == 'nt' else 'linux'
        libs = ['-lwinmm', '-lbcrypt'] if os.name == 'nt' else ['-lpthread', '-lm', '-ldl']
        cls.exe = Path(cls.build.name) / ('cheats_state_check' + ('.exe' if os.name == 'nt' else ''))
        # cheats.c embeds the built-in cheat list with #embed, which clang 18 (the Ubuntu runner's) does not have and
        # which these tests do not read: the check includes a copy with that one line turned into a single zero byte.
        text = (rt / 'cheats.c').read_text(encoding='utf-8')
        embed = re.search(r'^#embed .*$', text, re.M)
        assert embed, 'cheats.c no longer has its #embed line: update this test'
        copy = Path(cls.build.name) / 'cheats_no_embed.c'
        copy.write_text(text[:embed.start()] + '0' + text[embed.end():], encoding='utf-8', newline='\n')
        subprocess.run([clang(), '-O1', '-Wall', '-Wextra', '-Werror=implicit-function-declaration', f'-I{rt}',
                        f'-I{rt / "platform"}', f'-DCHEATS_SOURCE="{copy.as_posix()}"',
                        str(ROOT / 'tests/cheats_state_check.c'),
                        str(rt / 'cheat_vm.c'), str(rt / f'platform/{plat}.c'), str(rt / 'platform/common.c'), *libs, '-o', str(cls.exe)],
                       check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def lines(self, raw):
        with tempfile.TemporaryDirectory() as mods:
            (Path(mods) / 'cheats-enabled.txt').write_bytes(raw)
            r = subprocess.run([str(self.exe), mods], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return [line[5:] for line in r.stdout.splitlines() if line.startswith('line ')]

    def test_plain_file(self):
        self.assertEqual(self.lines(b'Built-in\tA\nmod\tB\n'), ['Built-in|A', 'mod|B'])

    def test_bom_does_not_hide_the_first_cheat(self):
        self.assertEqual(self.lines(BOM + b'Built-in\tA\nmod\tB\n'), ['Built-in|A', 'mod|B'])

    def test_bom_with_crlf_and_comments(self):
        self.assertEqual(self.lines(BOM + b'# kept by hand\r\nBuilt-in\tA\r\nmod\tB\r\n'), ['Built-in|A', 'mod|B'])

    def clash(self, enabled, *steps, kinds=('on', 'clashes ')):
        """The lines of the check's clash mode that start with one of kinds ("on" and "clashes " unless asked for
        "all ", "sets" or "cut "), then the cheats-enabled.txt it left."""
        with tempfile.TemporaryDirectory() as mods:
            (Path(mods) / 'cheats-enabled.txt').write_bytes(enabled)
            r = subprocess.run([str(self.exe), mods, 'clash', *steps], capture_output=True, text=True, timeout=60)
            left = (Path(mods) / 'cheats-enabled.txt').read_text(encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out = [line for line in r.stdout.splitlines() if line.startswith(kinds)]
        return out, sorted(line for line in left.splitlines() if line and not line.startswith('#'))

    def test_clash_at_load_a_chain_whose_middle_loses(self):
        # F-G and G-H clash, F-H do not: F wins over G, and G, off now, wins over nothing, so H stays on with F. A cheat
        # is on or off as a whole, so G's patch set is off too
        out, left = self.clash(b'test\tH\ntest\tG\ntest\tF\n', kinds=('on', 'sets'))
        self.assertEqual(out, ['on F H', 'sets F H'])
        self.assertEqual(left, ['test\tF', 'test\tH'])

    def test_clash_patch_sets_follow_the_cheats(self):
        # the patch sets themselves, not just the flags: at load, after a switch in the same source, and after a switch
        # in another source, whose clash_off must switch the first source's sets as well
        out, _ = self.clash(b'test\tA\ntest\tB\ntest\tD\n', '+C', '-D', kinds=('sets',))
        self.assertEqual(out, ['sets A D', 'sets C D', 'sets C'])
        out, left = self.clash(b'test\tH\n', '+mod:Y', '+H', kinds=('all', 'sets'))
        self.assertEqual(out, ['all H', 'sets H', 'all mod:Y', 'sets mod:Y', 'all H', 'sets H'])
        self.assertEqual(left, ['test\tH'])

    def test_clash_across_sources_at_load(self):
        # the built-in list comes before the mod folders in the patch file, so its cheat stays on
        out, left = self.clash(b'mod\tY\ntest\tH\n', kinds=('all', 'sets'))
        self.assertEqual(out, ['all H', 'sets H'])
        self.assertEqual(left, ['test\tH'])

    def test_clashing_cheats_with_one_name_keep_their_own_lines(self):
        # mod's two cheats named X: the second one's line is "X#2", so switching one off never takes the other's line
        out, left = self.clash(b'mod\tX\n', '+mod:X#2', kinds=('all', 'sets'))
        self.assertEqual(out, ['all mod:X', 'sets mod:X', 'all mod:X#2', 'sets mod:X#2'])
        self.assertEqual(left, ['mod\tX#2'])
        out, left = self.clash(b'mod\tX#2\n', kinds=('all',))   # the next start keeps the pick
        self.assertEqual(out, ['all mod:X#2'])
        out, left = self.clash(b'mod\tX\nmod\tX#2\n', kinds=('all',))   # both on: the first one stays, by its line
        self.assertEqual(out, ['all mod:X'])
        self.assertEqual(left, ['mod\tX'])

    def test_clash_names_across_sources_and_cut(self):
        out, _ = self.clash(b'', '?H', '?mod:Y', '?G')
        self.assertEqual(out, ['on', 'clashes 2 G, mod: Y', 'clashes 1 test: H', 'clashes 2 F, H'])
        # several rows, as a group row asks: the rows themselves are left out, and C, a clash of both, comes once
        out, _ = self.clash(b'', '?A,B', '?F,G,H')
        self.assertEqual(out, ['on', 'clashes 2 C, E', 'clashes 1 mod: Y'])
        # into 5 bytes: "B, C" fits and E does not, so the menu can add "and 1 more"
        out, _ = self.clash(b'', '%A', kinds=('cut ',))
        self.assertEqual(out, ['cut 3 2 B, C'])

    def test_clash_at_load_keeps_what_runs_today(self):
        # Damage Dealt x4 (A) and One-Hit Kill (B) both in the list: A comes first in the patch file and runs today, so
        # it stays whatever the lines' order; the file follows
        out, left = self.clash(b'test\tB\ntest\tD\ntest\tA\n')
        self.assertEqual(out, ['on A D'])
        self.assertEqual(left, ['test\tA', 'test\tD'])
        out, left = self.clash(b'test\tA\ntest\tB\n')
        self.assertEqual(out, ['on A'])
        self.assertEqual(left, ['test\tA'])

    def test_clash_at_load_three_that_clash_with_each_other(self):
        # Damage Dealt x4, x16 and One-Hit Kill, listed in any order: the first of the patch file stays
        out, left = self.clash(b'test\tC\ntest\tB\ntest\tA\ntest\tD\n')
        self.assertEqual(out, ['on A D'])
        self.assertEqual(left, ['test\tA', 'test\tD'])
        out, left = self.clash(b'test\tC\ntest\tB\n')
        self.assertEqual(out, ['on B'])
        self.assertEqual(left, ['test\tB'])

    def test_clash_at_load_a_chain(self):
        # E clashes with A only: with A off, B and E stay on together; with A on, it wins over both
        out, left = self.clash(b'test\tE\ntest\tB\n')
        self.assertEqual(out, ['on B E'])
        self.assertEqual(left, ['test\tB', 'test\tE'])
        out, left = self.clash(b'test\tE\ntest\tA\ntest\tB\n')
        self.assertEqual(out, ['on A'])
        self.assertEqual(left, ['test\tA'])

    def test_clash_switching_one_on_switches_the_others_off(self):
        out, left = self.clash(b'test\tD\n', '+A', '+B', '+E', '+A', '-A', '+C')
        self.assertEqual(out, ['on D', 'on A D', 'on B D', 'on B D E', 'on A D', 'on D', 'on C D'])
        self.assertEqual(left, ['test\tC', 'test\tD'])

    def test_clash_names(self):
        out, _ = self.clash(b'', '?A', '?B', '?D', '?E')
        self.assertEqual(out, ['on', 'clashes 3 B, C, E', 'clashes 2 A, C', 'clashes 0 ', 'clashes 1 A'])

    def test_a_repeated_cheat_counts_once(self):
        # what a build that missed the line behind the BOM left after the cheat was switched on again in the menu
        self.assertEqual(self.lines(BOM + b'Built-in\tA\nmod\tB\nBuilt-in\tA\n'), ['Built-in|A', 'mod|B'])

    def test_session_mark_is_read(self):
        # "\tsession" after the name: on until the next start only; the reading keeps it apart from the name
        self.assertEqual(self.lines(b'Built-in\tA\tsession\nmod\tB\n'), ['Built-in|A|session', 'mod|B'])
        # two copies of a line, one without the mark: the cheat stays on for good
        self.assertEqual(self.lines(b'mod\tB\tsession\nmod\tB\n'), ['mod|B'])
        # a cheat named "session" is a name: the mark needs a name before it
        self.assertEqual(self.lines(b'mod\tsession\n'), ['mod|session'])

    def test_session_cheats_are_off_at_the_next_start(self):
        # D is marked, A is on for good: the next start drops D's line, and A's stays
        out, left = self.clash(b'test\tA\ntest\tD\tsession\n', kinds=('on', 'marked'))
        self.assertEqual(out, ['on A', 'marked'])
        self.assertEqual(left, ['test\tA'])

    def test_marking_and_unmarking(self):
        out, left = self.clash(b'test\tA\n', '+D', '*D', '*mod:Y', kinds=('on', 'marked'))
        # mod:Y is off, so it takes no mark
        self.assertEqual(out, ['on A', 'marked', 'on A D', 'marked', 'on A D', 'marked D', 'on A D', 'marked D'])
        self.assertEqual(left, ['test\tA', 'test\tD\tsession'])
        # the mark comes off, and switching a marked cheat off and on again leaves it on for good
        out, left = self.clash(b'test\tA\tsession\ntest\tD\n', '*D', '=D', '*D', '-D', '+D', kinds=('marked',))
        self.assertEqual(out, ['marked', 'marked D', 'marked', 'marked D', 'marked', 'marked'])
        self.assertEqual(left, ['test\tD'])

    def test_a_clash_takes_the_mark_with_the_cheat(self):
        # switching B on switches A off (they clash): A's line goes, mark and all
        out, left = self.clash(b'test\tA\n', '*A', '+B', kinds=('on', 'marked'))
        self.assertEqual(out, ['on A', 'marked', 'on A', 'marked A', 'on B', 'marked'])
        self.assertEqual(left, ['test\tB'])

    def test_turn_all_off(self):
        out, left = self.clash(b'test\tA\ntest\tD\nmod\tX#2\n', '*D', '#', '!', '#', '!',
                               kinds=('count', 'off', 'all', 'sets'))
        self.assertEqual(out, ['all A D mod:X#2', 'sets A D mod:X#2', 'all A D mod:X#2', 'sets A D mod:X#2', 'count 3',
                               'off 3', 'all', 'sets', 'count 0', 'off 0', 'all', 'sets'])
        self.assertEqual(left, [])

    def test_bom_alone_and_empty(self):
        self.assertEqual(self.lines(BOM), [])
        self.assertEqual(self.lines(b''), [])

    def code_store(self, mode):
        r = subprocess.run([str(self.exe), '--code-store', mode], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out = r.stdout.splitlines()
        logs = [line[4:] for line in out if line.startswith('log ')]
        return logs, [line[7:] for line in out if line.startswith('shadow ')]

    def test_missed_instruction_write_is_logged_once(self):
        # A leaves r0 = 8, so B's write meant for its word at main+0x310 lands at 0x318 (#243)
        logs, shadow = self.code_store('leak')
        self.assertEqual(shadow, ['0'])
        self.assertEqual(len(logs), 1, logs)
        self.assertIn('mod: B: an instruction write for main+0x310 went to 0x318 instead', logs[0])
        self.assertIn('offset register held 0x8', logs[0])

    def test_cleared_register_reaches_the_word(self):
        logs, shadow = self.code_store('clear')
        self.assertEqual(shadow, ['c'])
        self.assertEqual(logs, [])


if __name__ == '__main__':
    unittest.main()
