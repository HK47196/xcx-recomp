"""tools/extract.py's reading of hactool's merge log: signature lines never fail a merge, hash checks do. The lines are
hactool's own format; no game files, no tools. Also what it makes of xcx-builder's errors, with a stand-in for it.

Run under .venv-py314: python tests/hactool_log_test.py
"""
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import extract  # noqa: E402
from extract import HACTOOL_ERROR, HACTOOL_HASH_FAIL, UNSIGNED  # noqa: E402

# What the Linux release's hactool prints for a genuine update (issue #30).
CLANG_BUILD = '''Fixed-Key Index (GOOD):             0x0
Fixed-Key Signature (FAIL):         <hex removed>
NPDM Signature (FAIL):              <hex removed>
    ACID:
        Signature Key (GOOD):       0
        Signature (FAIL):           <hex removed>
        Level 5 (GOOD):
'''


def checked(log):
    return '\n'.join(line for line in log.splitlines() if not UNSIGNED.match(line))


class HactoolLog(unittest.TestCase):
    def test_signatures_do_not_fail_a_merge(self):
        self.assertIsNone(HACTOOL_ERROR.search(checked(CLANG_BUILD)))

    def test_hash_failures_still_do(self):
        for line in ('        Level 3 (FAIL):', '    Superblock Hash (FAIL):', '    Hash Table (FAIL):'):
            log = checked(CLANG_BUILD + line + '\n')
            self.assertIsNotNone(HACTOOL_HASH_FAIL.search(log), line)
            self.assertIsNotNone(HACTOOL_ERROR.search(log), line)

    def test_other_errors_still_do(self):
        for line in ('Failed to open file', 'Error: section bounds', '    Signature Key (FAIL):       9'):
            self.assertIsNotNone(HACTOOL_ERROR.search(checked(CLANG_BUILD + line + '\n')), line)


class BuilderErrors(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.left = self.dir / 'update-merge-builder-77'
        self.left.mkdir()   # what a killed builder leaves

    def merge(self, error):
        """The exception of a merge whose builder ends with this line."""
        proc = mock.Mock(stderr=io.StringIO(f'xcx-builder error: {error}\n'), stdout=io.StringIO(''), pid=77)
        proc.wait.return_value = proc.poll.return_value = 1
        with mock.patch.object(extract.subprocess, 'Popen', return_value=proc), self.assertRaises(ValueError) as e:
            extract._run_builder_merge('xcx-builder', Path('base.xci'), Path('update.nsp'), 'keys', self.dir / 'romfs',
                                       self.dir / 'merge.log', lambda name: None)
        self.assertFalse(self.left.exists())
        return e.exception

    def test_damage_names_the_file(self):
        for error, path in (('base file: IVFC level 5 block 12 failed', 'base.xci'),
                            ('update file: IVFC level 4 block 0 failed', 'update.nsp'),
                            ('base file: Truncated input', 'base.xci'),
                            ('update file: BKTR relocation table out of order', 'update.nsp')):
            with self.subTest(error):
                e = self.merge(error)
                self.assertIsInstance(e, extract.DamagedFile)
                self.assertEqual((str(e.path), e.detail), (path, error.split(': ', 1)[1]))

    def test_a_block_of_both_files_names_both(self):
        e = self.merge('base or update file: IVFC level 5 block 12 failed')
        self.assertNotIsInstance(e, extract.DamagedFile)
        self.assertIn('base.xci', str(e))
        self.assertIn('update.nsp', str(e))

    def test_other_errors_are_no_damage(self):
        for error in ('base file: Missing header_key in prod.keys', 'write romfs.bin: no space left on device'):
            with self.subTest(error):
                e = self.merge(error)
                self.assertNotIsInstance(e, extract.DamagedFile)
                self.assertIn(error, str(e))

    def test_a_builder_that_ends_without_a_word_leaves_the_merge_to_hactool(self):
        """As on a PC without a DLL the program needs: it starts, then the system ends it with 0xC0000135."""
        class Reached(Exception):
            pass
        proc = mock.Mock(stderr=io.StringIO(''), stdout=io.StringIO(''), pid=77)
        proc.wait.return_value = proc.poll.return_value = 0xC0000135
        phases = []
        with mock.patch.object(extract, 'find_builder', return_value=Path('xcx-builder')), \
                mock.patch.object(extract.subprocess, 'Popen', return_value=proc), \
                mock.patch.object(extract, 'say') as said, \
                mock.patch.object(extract, 'program_ncas', side_effect=Reached), self.assertRaises(Reached):
            extract.merge_update_romfs('base', 'update', 'keys', 'hactool', self.dir / 'romfs', self.dir, phases.append)
        self.assertIn('0xc0000135', said.call_args[0][0])
        self.assertEqual(phases, ['builder'])
        self.assertFalse(self.left.exists())

    def test_a_builder_that_does_not_start_leaves_the_merge_to_hactool(self):
        class Reached(Exception):
            pass
        with mock.patch.object(extract, 'find_builder', return_value=Path('xcx-builder')), \
                mock.patch.object(extract.subprocess, 'Popen', side_effect=PermissionError('blocked')), \
                mock.patch.object(extract, 'say'), \
                mock.patch.object(extract, 'program_ncas', side_effect=Reached), self.assertRaises(Reached):
            extract.merge_update_romfs('base', 'update', 'keys', 'hactool', self.dir / 'romfs', self.dir)


if __name__ == '__main__':
    unittest.main()
