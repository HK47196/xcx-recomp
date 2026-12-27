"""Renamed settings of a mod (runtime/mod_was.c): "was" in mod.json, the stored values read with it, forward to the new
version and back to the old one.

    python tests/mod_was_test.py -v      (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>)

Builds tests/mod_was_check.c with the runtime's own page reader, settings files and platform layer. No game needed.
"""
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from mod_page_test import ROOT, clang

LIMIT = 4096


def integer(i, lo=0, hi=10, default=5):
    return {'id': i, 'label': i, 'type': 'integer', 'min': lo, 'max': hi, 'default': default}


def boolean(i, default=False):
    return {'id': i, 'label': i, 'type': 'bool', 'default': default}


def enum(i, *options):
    return {'id': i, 'label': i, 'type': 'enum', 'default': options[0], 'options': [{'id': o, 'label': o} for o in options]}


# one mod, before and after its author renamed things
OLD = [integer('pace'), enum('mode', 'calm', 'quick'), boolean('free-camera'), boolean('on', True)]
NEW = [integer('speed'), enum('mode', 'calm', 'fast'), enum('camera', 'fixed', 'free'), boolean('on', True)]
WAS = {'settings': {'speed': ['pace', 'rate'], 'mode.fast': ['quick'],
                    'camera': [{'key': 'free-camera', 'values': {'false': 'fixed', 'true': 'free'}}]}}


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
class ModWasTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        tmp, rt = Path(cls.build.name), ROOT / 'runtime'
        plat = 'win32' if os.name == 'nt' else 'linux'
        libs = ['-lwinmm', '-lbcrypt'] if os.name == 'nt' else ['-lpthread', '-lm', '-ldl']
        stub = []
        if os.name != 'nt':   # linux.c's one SDL call, so no SDL headers are needed
            (tmp / 'sdl/SDL3').mkdir(parents=True)
            (tmp / 'sdl/SDL3/SDL_clipboard.h').write_text('#include <stdbool.h>\nbool SDL_SetClipboardText(const char *t);\n')
            (tmp / 'sdl/stub.c').write_text('#include <SDL3/SDL_clipboard.h>\n'
                                            'bool SDL_SetClipboardText(const char *t) { (void)t; return false; }\n')
            stub = [f'-I{tmp / "sdl"}', str(tmp / 'sdl/stub.c')]
        cls.exe = tmp / ('mod_was_check' + ('.exe' if os.name == 'nt' else ''))
        subprocess.run([clang(), '-O1', '-Wall', '-Wextra', '-Werror=implicit-function-declaration', f'-I{rt}', f'-I{rt / "platform"}', *stub,
                        *[str(ROOT / f) for f in ('tests/mod_was_check.c', 'runtime/folder_json.c',
                                                  f'runtime/platform/{plat}.c', 'runtime/platform/common.c')],
                        *libs, '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.mods, self.dir = Path(self.tmp.name) / 'mods', Path(self.tmp.name) / 'mod-settings'
        (self.mods / 'demo').mkdir(parents=True)
        self.dir.mkdir()
        self.ini, self.copy = self.dir / 'demo.ini', self.dir / 'demo.ini.bak'
        self.json = self.mods / 'demo' / 'mod.json'

    def version(self, fields, was=None, page=2):
        """The mod's version on disk; was: any value, or the file's own text for it."""
        text = json.dumps({'id': 'demo', 'settings': {'version': page, 'id': 'p', 'title': 'T', 'fields': fields}})
        if was is not None:
            text = text[:-1] + ', "was": ' + (was if isinstance(was, str) else json.dumps(was)) + '}'
        self.json.write_text(text, encoding='utf-8')

    def stored(self, text):
        self.ini.write_text('version=1\n' + text, newline='\n')

    def run_check(self, *commands):
        r = subprocess.run([str(self.exe), self.mods.as_posix(), self.dir.as_posix(), *commands], capture_output=True,
                           text=True, encoding='utf-8', timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.splitlines()

    def load(self, *more, page='load'):
        """A new start: the values, the note under the page, and what the log says to the author."""
        out = self.run_check(page, *more)
        line = next(x for x in out if x.startswith('load '))
        values, note = line.removeprefix('load ').split(' note=', 1)
        return values, note, [x for x in out if x.startswith('log ')]

    # ---- reading

    def test_values_follow_new_names(self):
        self.stored('pace=i:7\nmode=e:quick\nfree-camera=b:1\non=b:0\n')
        before = self.ini.read_bytes()
        self.version(NEW, WAS)
        self.assertEqual(self.load(), ('speed=7 mode=fast camera=free on=0', '', []))
        self.assertEqual(self.ini.read_bytes(), before)   # reading writes nothing
        self.assertFalse(self.copy.exists())

    def test_without_was_they_are_the_defaults(self):
        self.stored('pace=i:7\nfree-camera=b:1\non=b:0\n')
        self.version(NEW)
        self.assertEqual(self.load()[0], 'speed=5 mode=calm camera=fixed on=0')

    def test_the_new_name_wins_then_the_newest_old_one(self):
        self.version(NEW, WAS)
        self.stored('rate=i:1\npace=i:2\nspeed=i:3\n')
        self.assertIn('speed=3', self.load()[0])
        self.stored('rate=i:1\npace=i:2\n')
        self.assertIn('speed=2', self.load()[0])
        self.stored('rate=i:1\n')
        self.assertIn('speed=1', self.load()[0])

    def test_a_new_line_that_does_not_fit_is_no_reason_to_take_an_old_one(self):
        self.version(NEW, WAS)
        self.stored('pace=i:2\nspeed=i:99\n')
        values, note, _ = self.load()
        self.assertIn('speed=5', values)
        self.assertIn('1', note)

    def test_an_old_value_of_the_wrong_kind(self):
        self.version(NEW, WAS)
        for bad in ('pace=b:1', 'pace=e:fast', 'pace=i:', 'pace=i:7x', 'pace=7', 'pace=i:99999999999999999999', 'pace='):
            with self.subTest(bad):
                self.stored(bad + '\non=b:0\n')
                values, note, _ = self.load()
                self.assertEqual(values, 'speed=5 mode=calm camera=fixed on=0')
                self.assertIn('1', note)
                self.assertIn('set 1', self.run_check('load', 'set:on=1')[-1])
                self.assertIn(bad + '\n', self.ini.read_text())   # kept for the version it is from
                self.assertFalse(self.copy.exists())
                self.ini.unlink()

    def test_a_range_that_changed(self):
        self.version([integer('speed', 2, 6, 4)], {'settings': {'speed': ['pace']}})
        for old, new in ((0, 2), (3, 3), (9, 6), (99999999999, 6), (-99999999999, 2)):
            self.stored(f'pace=i:{old}\n')
            self.assertEqual(self.load()[:2], (f'speed={new}', ''))
        self.stored('speed=i:9\n')   # its own name: only when the author lists it
        self.assertEqual(self.load()[0], 'speed=4')
        self.version([integer('speed', 2, 6, 4)], {'settings': {'speed': ['speed']}})
        self.assertEqual(self.load(), ('speed=6', '', []))
        self.assertIn('demo.ini.bak', self.run_check('load', 'save')[-1])   # the save writes over the 9: the copy has it
        self.assertEqual(self.ini.read_text(), 'version=1\nspeed=i:6\n')
        self.assertEqual(self.copy.read_text(), 'version=1\nspeed=i:9\n')

    def test_a_type_that_changed_under_the_same_name(self):
        self.version([enum('camera', 'fixed', 'free')],
                     {'settings': {'camera': [{'key': 'camera', 'values': {'true': 'free', 'false': 'fixed'}}]}})
        self.stored('camera=b:1\n')
        self.assertEqual(self.load(), ('camera=free', '', []))
        self.run_check('load', 'save')
        self.assertEqual(self.ini.read_text(), 'version=1\ncamera=e:free\n')
        self.assertEqual(self.copy.read_text(), 'version=1\ncamera=b:1\n')
        self.assertEqual(self.load()[0], 'camera=free')

    def test_one_old_setting_split_in_two(self):
        self.version([integer('walk'), integer('run')], {'settings': {'walk': ['pace'], 'run': ['pace']}})
        self.stored('pace=i:8\n')
        self.assertEqual(self.load(), ('walk=8 run=8', '', []))

    def test_numbers_as_new_values(self):
        self.version([integer('speed'), boolean('shake')],
                     {'settings': {'speed': [{'key': 'pace', 'values': {'slow': 2, 'fast': '9'}}],
                                   'shake': [{'key': 'jolt', 'values': {'0': False, '3': True}}]}})
        self.stored('pace=e:fast\njolt=i:3\n')
        self.assertEqual(self.load(), ('speed=9 shake=1', '', []))
        self.stored('pace=e:slow\njolt=i:0\n')
        self.assertEqual(self.load()[0], 'speed=2 shake=0')

    def test_ids_with_a_dot_on_a_version_1_page(self):
        self.version([integer('a.b'), enum('a', 'b', 'c.d')], {'settings': {'a.b': ['x'], 'a.c.d': ['y']}}, page=1)
        self.stored('x=i:3\na=e:y\n')
        self.assertEqual(self.load(), ('a.b=3 a=c.d', '', []))

    # ---- what an author gets wrong skips only itself

    def test_mistakes_skip_themselves(self):
        self.stored('pace=i:7\n')
        good = '"speed": ["pace"]'
        for bad, why in (('"gone": ["x"]', 'no such setting'), ('"mode.gone": ["x"]', 'no such setting'),
                         ('"on": ["Bad Id"]', 'not an id'), ('"on": [3]', 'not an id'), ('"on": "x"', 'not a list'),
                         ('"on": ["speed"]', 'still a setting'), ('"mode.fast": ["calm"]', 'still an option'),
                         ('"on": ["x", "x"]', 'twice'), ('"on": [{"values": {}}]', 'not an id'),
                         ('"camera": [{"key": "x", "values": {"a": "gone"}}]', "doesn't have"),
                         ('"camera": [{"key": "x", "values": 3}]', 'not an object'),
                         ('"on": [' + ', '.join(f'"x{i}"' for i in range(12)) + ']', '8 old names'),
                         ('"camera": [{"key": "x", "values": {' + ', '.join(f'"{i}": "free"' for i in range(20)) + '}}]',
                          '16 at most')):
            with self.subTest(bad):
                self.version(NEW, '{"settings": {%s, %s}}' % (bad, good))
                values, note, log = self.load()
                self.assertIn('speed=7', values)
                self.assertEqual(note, '')
                self.assertIn(why, '\n'.join(log))
        for was in ('3', '[]', '{"settings": 3}', '{"id": ["other"]}'):
            with self.subTest(was):
                self.version(NEW, was)
                values, _, log = self.load()
                self.assertIn('speed=5', values)   # and the page is there
                self.assertEqual(len(log), 1)

    def test_a_setting_listed_twice_counts_once(self):
        self.stored('pace=i:7\nmode=e:quick\n')
        self.version(NEW, '{"settings": {"speed": ["pace"], "mode.fast": ["quick"], "speed": ["rate"], "mode.fast": ["slow"]}}')
        values, _, log = self.load()
        self.assertEqual(values, 'speed=7 mode=fast camera=fixed on=1')
        self.assertEqual([x.split('mod.json: ')[1] for x in log],
                         ['was.settings.speed: there twice; the first counts', 'was.settings.mode.fast: there twice; the first counts'])
        self.stored('rate=i:3\n')
        self.assertIn('speed=5', self.load()[0])

    def test_a_big_file_costs_no_more_than_a_page_has_room_for(self):
        # close to the 1 MB a mod.json may have: what is kept and what is logged stay the same small numbers
        page = [enum(f'f{i}', *(f'o{k}' for k in range(8))) for i in range(8)]
        keys = [f'f{i}' for i in range(8)] + [f'f{i}.o{k}' for i in range(8) for k in range(8)]
        def big(entries):
            out, size = [], 0
            for e in entries:
                size += len(e) + 2
                if size > 1_000_000:
                    break
                out.append(e)
            self.assertGreater(size, 900_000)
            return '{"settings": {%s}}' % ', '.join(out)
        many = range(200_000)
        for what, was, names in (
                ('one setting again and again', big(f'"f0": ["a{i}"]' for i in many), 1),
                ('all of them again and again', big(f'"{keys[i % 72]}": [%s]' % ', '.join(f'"a{i}-{n}"' for n in range(8)) for i in many), 72 * 8),
                ('one long list', '{"settings": {"f0": [%s]}}' % ', '.join(f'"a{i}"' for i in range(90_000)), 8),
                ('settings that are none', big(f'"x{i}": ["a"]' for i in many), 0),
                ('no ids', '{"settings": {"f0": [%s]}}' % ', '.join(['"A"'] * 180_000), 0)):
            with self.subTest(what):
                self.version(page, was)
                self.assertLess(self.json.stat().st_size, 1024 * 1024)
                out = self.run_check('load', 'names')
                self.assertEqual(out[-1], f'names {names}')
                self.assertLessEqual(len(out) - 2, 21)
                if not what.startswith(('one long', 'no ids')):   # past the eighth name a list says one line
                    self.assertEqual(out[-2], 'log mods: demo/mod.json: was: more entries are skipped, not listed here')

    def test_depth_as_the_page_reader_has_it(self):
        self.stored('pace=i:7\n')
        for deep, speed in ((31, 7), (32, 5)):   # inside the file's own object: 32 levels, and 33
            nested = '{"x-deep": ' + '[' * deep + ']' * deep
            for text in (nested + ', "was": {"settings": {"speed": ["pace"]}}}',
                         '{"was": {"settings": {"speed": ["pace"]}}, ' + nested[1:] + '}'):
                self.json.write_text(text)
                values, _, log = self.load(page='script')
                self.assertEqual(values, f'speed={speed}')
                self.assertEqual(log, [] if speed == 7 else
                                 ["log mods: demo/mod.json: was: mod.json can't be read to its end; no old name is used"])
        self.json.write_text(nested + '}')   # no "was" that would be lost
        self.assertEqual(self.load(page='script')[2], [])

    def test_a_page_a_script_registered(self):
        self.stored('pace=i:7\n')
        self.json.write_text('{"id": "demo", "was": {"settings": {"speed": ["pace"]}}}')
        self.assertEqual(self.load(page='script'), ('speed=7', '', []))

    def test_two_options_from_one_old_one(self):
        self.version([enum('mode', 'calm', 'fast', 'wild')], {'settings': {'mode.fast': ['quick'], 'mode.wild': ['quick']}})
        self.stored('mode=e:quick\n')
        values, _, log = self.load()
        self.assertEqual(values, 'mode=fast')
        self.assertEqual(len(log), 1)

    # ---- forward and back

    def test_forward_back_and_forward(self):
        self.version(OLD)
        self.run_check('load', 'set:pace=7', 'set:free-camera=1')
        self.version(NEW, WAS)
        self.run_check('load', 'set:speed=8')
        self.version(OLD)   # the old version finds its own values of the time of the update
        self.assertEqual(self.load()[:2], ('pace=7 mode=calm free-camera=1 on=1', ''))
        self.run_check('load', 'set:pace=2')
        self.version(NEW, WAS)   # and the new one its own
        self.assertEqual(self.load()[:2], ('speed=8 mode=calm camera=free on=1', ''))
        self.assertFalse(self.copy.exists())

    def test_back_after_an_option_got_a_new_name(self):
        # one line holds the setting, so the old version doesn't know the new option: that setting alone is at its default
        self.version(OLD)
        self.run_check('load', 'set:mode=quick', 'set:pace=7')
        before = self.ini.read_text()
        self.version(NEW, WAS)
        self.run_check('load', 'save')
        self.assertEqual(self.copy.read_text(), before)   # the one line is written over, so the file was copied
        self.version(OLD)
        values, note, _ = self.load()
        self.assertEqual(values, 'pace=7 mode=calm free-camera=0 on=1')
        self.assertIn('1', note)

    def full(self, size=LIMIT):
        """An old version's file of just that size: its page's lines, others of other versions, then the old name, last."""
        head, tail = 'version=1\nmode=e:calm\non=b:0\n', 'free-camera=b:1\npace=i:7\n'
        body = ''
        while len(head + body + tail) + 24 <= size:
            body += f'other{len(body):04}=i:1234567\n'
        rest = size - len(head + body + tail)
        if rest:
            body = body[:-1] + '0' * rest + '\n'
        self.ini.write_text(head + body + tail, newline='\n')
        self.assertEqual(self.ini.stat().st_size, size)

    def test_a_full_file_forward_and_back(self):
        for size in (LIMIT, LIMIT - 1, LIMIT - 30, LIMIT - 60):
            with self.subTest(size):
                self.copy.unlink(missing_ok=True)
                self.full(size)
                first = self.ini.read_text()
                self.version(NEW, WAS)
                self.assertEqual(self.load()[:2], ('speed=7 mode=calm camera=free on=0', ''))
                self.run_check('load', 'set:speed=9')
                self.assertLessEqual(self.ini.stat().st_size, LIMIT)
                self.assertIn('pace=i:7\n', self.ini.read_text())   # the old names stay before other lines
                dropped = [x for x in first.splitlines() if x.startswith('other') and x not in self.ini.read_text().splitlines()]
                self.assertEqual(self.copy.exists(), bool(dropped))   # what had no room is in the copy
                if dropped:
                    self.assertEqual(self.copy.read_text(), first)
                self.version(OLD)
                self.assertEqual(self.load()[:2], ('pace=7 mode=calm free-camera=1 on=0', ''))
                self.run_check('load', 'set:pace=3')
                self.version(NEW, WAS)
                self.assertEqual(self.load()[:2], ('speed=9 mode=calm camera=free on=0', ''))
                self.assertLessEqual(self.ini.stat().st_size, LIMIT)


if __name__ == '__main__':
    unittest.main()
