"""runtime/pad_choice.h through tests/pad_choice_check.c: which controller each of two games on one computer uses, also
after controllers went off and came back in another order.
No game files.

    python tests/pad_choice_test.py       (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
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


class PadChoice(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'pad_choice'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('pad_choice_check.exe' if os.name == 'nt' else 'pad_choice_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-c23-extensions',
                            '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'pad_choice_check.c'),
                            '-o', str(exe)], check=True, env=env)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            print(opt, r.stdout.splitlines()[-1])


if __name__ == '__main__':
    unittest.main()
