"""tools/ci_tests.py: every test runs exactly once, only those in TOGETHER run at the same time, their names exist, and an
error in the runner itself ends the run. No game files.

    python tests/ci_tests_test.py -v
"""
import sys
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import ci_tests  # noqa: E402


class CiTests(unittest.TestCase):
    def test_names_exist(self):
        self.assertEqual(set(ci_tests.TOGETHER) - {t[0][0] for t in ci_tests.TESTS}, set())

    def test_run_all(self):
        lock, active, beside, ran = threading.Lock(), [], set(), []

        def run(cmd, timeout):
            with lock:
                active.append(cmd[0])
                ran.append(cmd)
                if len(active) > 1:
                    beside.update(active)
            time.sleep(0.005)
            with lock:
                active.remove(cmd[0])
            return 0, '', 0.0

        every = sorted(t[0] for t in ci_tests.TESTS)
        with mock.patch.object(ci_tests, 'run', run):
            for jobs in (1, 4):
                ran.clear()
                self.assertEqual(sorted(t[0] for t, _ in ci_tests.run_all(ci_tests.TESTS, jobs, 1)), every)
                self.assertEqual(sorted(ran), every)
                self.assertLessEqual(beside, set(ci_tests.TOGETHER) if jobs > 1 else set())

    def test_runner_error(self):
        with mock.patch.object(ci_tests, 'run', side_effect=OSError('no process')):
            for names in ci_tests.TOGETHER[:1], ['tests/installer_test.py']:
                with self.assertRaises(OSError):
                    list(ci_tests.run_all([t for t in ci_tests.TESTS if t[0][0] in names], 2, 1))

    def test_tsan_manifest_files_exist(self):
        self.assertTrue(ci_tests.TSAN_TESTS)
        for cmd, oses, _, _ in ci_tests.TSAN_TESTS:
            self.assertEqual(oses, ci_tests.LINUX)
            self.assertTrue((ROOT / cmd[0]).is_file(), f'missing TSAN test {cmd[0]}')


if __name__ == '__main__':
    unittest.main()
