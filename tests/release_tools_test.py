"""The tools the release ships import on their own, without the rest of the checkout's tools/.

tools/make_release.py copies only TOOLS_FILES and TOOLS_DIRS into the release's tools/ (make_release_linux.py reuses
both), and Setup runs those copies. A module that one of them imports but the list leaves out works in a checkout and
fails on every install, so this test copies exactly the shipped set into a temporary folder and imports each module
from there in a fresh, isolated Python. No game files.

    python tests/release_tools_test.py
"""
import hashlib
import io
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import make_release as mr  # noqa: E402
import make_release_linux as mrl  # noqa: E402


class ShippedToolsTest(unittest.TestCase):
    def test_each_shipped_module_imports_from_the_shipped_set_alone(self):
        with tempfile.TemporaryDirectory() as tmp:
            tools = Path(tmp) / 'tools'
            tools.mkdir()
            for name in mr.TOOLS_FILES:
                shutil.copy2(ROOT / 'tools' / name, tools / name)
            for d in mr.TOOLS_DIRS:
                shutil.copytree(ROOT / 'tools' / d, tools / d, ignore=shutil.ignore_patterns('__pycache__'))
            modules = [Path(n).stem for n in mr.TOOLS_FILES if n.endswith('.py')]
            # The release's python puts tools/ and recomp/ on sys.path (make_release.py's ._pth, make_release_linux.py's
            # .pth); recomp/ ships whole, so the checkout's copy stands in for it. -I keeps the caller's PYTHONPATH and
            # current folder out, so a module found only in the checkout's tools/ fails here.
            # Each import that fails on a missing module prints "<module> <missing name>".
            code = ('import importlib, sys\n'
                    f'sys.path[:0] = [{str(tools)!r}, {str(ROOT / "recomp")!r}]\n'
                    f'for m in {modules!r}:\n'
                    '    try:\n'
                    '        importlib.import_module(m)\n'
                    '    except ModuleNotFoundError as e:\n'
                    '        print(m, e.name)\n')
            out = subprocess.run([sys.executable, '-I', '-c', code], cwd=tmp, capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stderr)
        # Only our own modules count: a third-party package (cryptography, lz4) is in the release's python
        # (tools/requirements-installer.txt) but may be missing from the python running this test.
        left_out = [line for line in out.stdout.splitlines()
                    if self.is_ours(line.split()[1].split('.')[0])]
        self.assertEqual(left_out, [], 'shipped tools import a tools/ module the release leaves out of TOOLS_FILES')

    @staticmethod
    def is_ours(name):
        tools = ROOT / 'tools'
        return (tools / f'{name}.py').is_file() or (tools / name / '__init__.py').is_file()

    def test_cfg_rows_is_shipped(self):
        # tools/build_game.py writes runtime/cfg.c's row list with tools/cfg_rows.py at every compile, Setup's included.
        self.assertIn('cfg_rows.py', mr.TOOLS_FILES)
        self.assertIn('.inc', mr.RUNTIME_SUFFIXES)   # runtime/cfg_rows/*.inc ship with the runtime headers

    def test_the_font_ships_with_its_license(self):
        self.assertTrue((ROOT / 'runtime' / mr.FONT_LICENSE).is_file())
        for tool in ('make_release.py', 'make_release_linux.py'):
            self.assertRegex((ROOT / 'tools' / tool).read_text(encoding='utf-8'), r'copy2\(.*FONT_LICENSE, rt /')

    def test_row_list_without_row_files(self):
        # An install compiles only the install-side files, never cfg.c, so a runtime/ without cfg_rows/ must still get
        # a list (one with no includes) rather than an error.
        import cfg_rows
        with tempfile.TemporaryDirectory() as tmp:
            path = cfg_rows.write_list(Path(tmp) / 'out', Path(tmp) / 'runtime')
            text = path.read_text(encoding='utf-8')
        self.assertNotIn('#include', text)


class FetchTest(unittest.TestCase):
    """make_release.fetch takes a pinned file from release-dl or downloads it, and refuses one that does not match."""

    def run_fetch(self, cached, served):
        """fetch() with release-dl holding `cached` (None: no file) and the URL serving `served`; returns
        (path's bytes afterwards, whether it downloaded, SystemExit message or None)."""
        good = b'the pinned file'
        with tempfile.TemporaryDirectory() as tmp:
            dl, src = Path(tmp) / 'dl', Path(tmp) / 'src.tar.gz'
            dl.mkdir()
            src.write_bytes(served)
            if cached is not None:
                (dl / 'src.tar.gz').write_bytes(cached)
            pins = {'x': (src.as_uri(), hashlib.sha256(good).hexdigest())}
            out, err = StringIO(), None
            with mock.patch.object(mr, 'PINS', pins), mock.patch.object(mr, 'DL', dl), redirect_stdout(out):
                try:
                    mr.fetch('x')
                except SystemExit as e:
                    err = str(e)
            return (dl / 'src.tar.gz').read_bytes(), 'download ' in out.getvalue(), err

    def test_downloads_when_nothing_is_cached(self):
        self.assertEqual(self.run_fetch(None, b'the pinned file'), (b'the pinned file', True, None))

    def test_keeps_a_cached_file_that_matches(self):
        self.assertEqual(self.run_fetch(b'the pinned file', b'served bytes'), (b'the pinned file', False, None))

    def test_downloads_again_over_a_stale_cached_file(self):
        self.assertEqual(self.run_fetch(b'an older file', b'the pinned file'), (b'the pinned file', True, None))

    def test_refuses_a_download_that_does_not_match(self):
        data, downloaded, err = self.run_fetch(b'an older file', b'something else')
        self.assertTrue(downloaded)
        self.assertIn('pinned', err)


class UnpackTest(unittest.TestCase):
    """make_release.unpack extracts a pinned tarball once per pin, and only the members its filter keeps."""

    FILES = ('x-1.0/a.txt', 'x-1.0/lib/c.txt', 'x-1.0/pkgs/b.txt', 'x-1.0/pkgs/d/e.txt')

    def unpack(self, stamp=None, member_filter=None):
        """unpack() of the tarball of FILES and a pkgs/ folder entry into a release-work holding `stamp`
        (None: nothing unpacked yet);
        returns (the files extracted, sorted; the stamp afterwards)."""
        with tempfile.TemporaryDirectory() as tmp:
            dl, work, src = Path(tmp) / 'dl', Path(tmp) / 'work', Path(tmp) / 'x-1.0.tar.gz'
            dl.mkdir()
            with tarfile.open(src, 'w:gz') as t:
                folder = tarfile.TarInfo('x-1.0/pkgs')
                folder.type = tarfile.DIRTYPE
                t.addfile(folder)
                for name in self.FILES:
                    info = tarfile.TarInfo(name)
                    info.size = 1
                    t.addfile(info, io.BytesIO(b'1'))
            pin = hashlib.sha256(src.read_bytes()).hexdigest()
            dest = work / 'x'
            if stamp is not None:
                dest.mkdir(parents=True)
                (dest / 'old.txt').write_text('from an earlier pin')
                (dest / '.unpacked').write_text(pin if stamp == 'pin' else stamp)
            patches = (mock.patch.object(mr, 'PINS', {'x': (src.as_uri(), pin)}), mock.patch.object(mr, 'DL', dl),
                       mock.patch.object(mr, 'WORK', work))
            with patches[0], patches[1], patches[2], redirect_stdout(StringIO()):
                mr.unpack('x', member_filter)
            files = sorted(p.relative_to(dest).as_posix() for p in dest.rglob('*')
                           if p.is_file() and p.name != '.unpacked')
            self.kept_pkgs = (dest / 'x-1.0' / 'pkgs').exists()
            return files, (dest / '.unpacked').read_text() == pin

    def test_unpacks_and_stamps_the_pin(self):
        self.assertEqual(self.unpack(), (sorted(self.FILES), True))

    def test_keeps_a_tree_stamped_with_the_same_pin(self):
        self.assertEqual(self.unpack(stamp='pin'), (['old.txt'], True))

    def test_unpacks_again_over_an_earlier_pin_or_an_empty_stamp(self):
        for stamp in ('0' * 64, ''):
            with self.subTest(stamp=stamp):
                self.assertEqual(self.unpack(stamp=stamp), (sorted(self.FILES), True))

    def test_tcltk_filter_leaves_pkgs_out(self):
        files, _ = self.unpack(member_filter=mrl.tcltk_member)
        self.assertEqual(files, ['x-1.0/a.txt', 'x-1.0/lib/c.txt'])
        self.assertFalse(self.kept_pkgs)


if __name__ == '__main__':
    unittest.main()
