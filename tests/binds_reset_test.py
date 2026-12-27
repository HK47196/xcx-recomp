"""The Controls tab's two resets (runtime/input_map.c) through tests/binds_reset_check.c: resetting the keys keeps the
controller's buttons and the other way round. No game files, no SDL.

    python tests/binds_reset_test.py       (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                            one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class BindsReset(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'binds_reset'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('binds_reset_check.exe' if os.name == 'nt' else 'binds_reset_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        subprocess.run([cc, '-O1', '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests' / 'binds_reset_check.c'), str(ROOT / 'runtime' / 'input_map.c'),
                        *([] if os.name == 'nt' else ['-lm']), '-o', str(exe)], check=True, env=env)
        r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
