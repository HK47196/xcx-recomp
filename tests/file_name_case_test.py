"""File names are spelled one way: Windows opens README.MD for README.md, Linux does not.

A name in an #include, in a mod's mod.json or in a page's link that differs from the file only in upper and lower case
works on Windows and fails on Linux without a word (a missing picture, a table that isn't there). This reads the names
in the repository and compares them with the tracked files, so either system finds the fault. No compiler, no game files.

    python tests/file_name_case_test.py -v
"""
import json
import posixpath
import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODS = ('tools/data/builtin-mods/', 'examples/mods/')
# names the game or Setup looks for in a mod's folder (runtime/mod_library.c, installer/mods.py)
FIXED = {n.lower(): n for n in ('mod.json', 'mod.ini', 'library.ini', 'info.ini', 'main.lua', 'README.md')}
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"([^"\n]+)"', re.M)
LINK = re.compile(r'\]\(\s*<?([^)\s>#?]+)')


def tracked():
    if (ROOT / '.git').exists():
        out = subprocess.run(['git', 'ls-files', '-z'], cwd=ROOT, capture_output=True, check=True).stdout
        return [n for n in out.decode('utf-8').split('\0') if n]
    # an unpacked archive of a commit: the folders this reads, as they are
    return [p.relative_to(ROOT).as_posix() for d in ('runtime', 'tests', 'docs', 'tools', 'examples', 'installer')
            for p in sorted((ROOT / d).rglob('*')) if p.is_file() and '__pycache__' not in p.parts] + \
           [p.name for p in sorted(ROOT.glob('*.md'))]


class Names:
    """The tracked files and folders, found by name whatever its case."""

    def __init__(self, files):
        self.exact, self.folded = set(), {}
        for f in files:
            while f:
                if f not in self.exact:
                    self.exact.add(f)
                    self.folded.setdefault(f.lower(), []).append(f)
                f = posixpath.dirname(f)

    def wrong(self, *candidates):
        """The file a name only finds where case doesn't matter; None when it is spelled right or names nothing here."""
        paths = [posixpath.normpath(c) for c in candidates]
        if any(p in self.exact for p in paths):
            return None
        return next((self.folded[p.lower()][0] for p in paths if p.lower() in self.folded), None)

    def twins(self):
        return [v for v in self.folded.values() if len(v) > 1]


def strings(value):
    if isinstance(value, str):
        yield value
    elif isinstance(value, (list, dict)):
        for v in value.values() if isinstance(value, dict) else value:
            yield from strings(v)


def text(name):
    return (ROOT / name).read_text(encoding='utf-8-sig', errors='replace')


class FileNameCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = [f for f in tracked() if (ROOT / f).is_file()]
        cls.names = Names(cls.files)

    def check(self, found, seen, least):
        self.assertGreaterEqual(seen, least, 'too few names read: this checked nothing')
        self.assertEqual(found, [], 'names that only Windows finds')

    def test_no_two_names_differ_only_in_case(self):
        self.assertGreater(len(self.files), 500)
        self.assertEqual(self.names.twins(), [])

    def test_includes(self):
        found, seen = [], 0
        dirs = ('runtime', 'runtime/ui', 'runtime/platform', 'tests')
        for f in self.files:
            if f.startswith(('runtime/', 'tests/')) and f.endswith(('.c', '.cpp', '.h', '.inc')):
                for inc in INCLUDE.findall(text(f)):
                    seen += 1
                    real = self.names.wrong(posixpath.join(posixpath.dirname(f), inc), *(f'{d}/{inc}' for d in dirs))
                    if real:
                        found.append(f'{f}: "{inc}" is {real}')
        self.check(found, seen, 500)

    def test_files_named_by_a_mod(self):
        found, seen = [], 0
        for f in self.files:
            if f.startswith(MODS) and posixpath.basename(f) == 'mod.json':
                for s in strings(json.loads(text(f))):
                    if re.search(r'\.[A-Za-z0-9]{2,5}$', s) and '//' not in s and ' ' not in s:
                        seen += 1
                        real = self.names.wrong(posixpath.join(posixpath.dirname(f), s))
                        if real:
                            found.append(f'{f}: "{s}" is {real}')
        self.check(found, seen, 1)

    def test_names_the_game_looks_for(self):
        found, seen = [], 0
        for f in self.files:
            if f.startswith(MODS):
                name = posixpath.basename(f)
                want = FIXED.get(name.lower())
                seen += want is not None
                if want and want != name:
                    found.append(f'{f}: the game looks for {want}')
        self.check(found, seen, 3)

    def test_links_in_pages(self):
        found, seen = [], 0
        for f in self.files:
            if f.endswith('.md') and f.startswith(MODS + ('docs/', 'README', 'CONTRIBUTING')):
                for link in LINK.findall(text(f)):
                    if '://' not in link and not link.startswith(('mailto:', '/')):
                        seen += 1
                        real = self.names.wrong(posixpath.join(posixpath.dirname(f), link))
                        if real:
                            found.append(f'{f}: "{link}" is {real}')
        self.check(found, seen, 100)

    def test_the_check_finds_a_wrong_name(self):
        n = Names(['a/Pictures/Cover.jpg', 'a/mod.json'])
        self.assertIsNone(n.wrong('a/Pictures/Cover.jpg'))
        self.assertIsNone(n.wrong('a/none.jpg'))
        self.assertIsNone(n.wrong('b/mod.json', 'a/mod.json'))
        self.assertEqual(n.wrong('a/Pictures/cover.jpg'), 'a/Pictures/Cover.jpg')
        self.assertEqual(n.wrong('a/pictures/Cover.jpg'), 'a/Pictures/Cover.jpg')
        self.assertEqual(n.twins(), [])
        self.assertEqual(Names(['x/README.md', 'x/Readme.md']).twins(), [['x/README.md', 'x/Readme.md']])


if __name__ == '__main__':
    unittest.main()
