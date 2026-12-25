"""The priority inheritance table of the virtual cores (runtime/kern_prio.h) through tests/kern_prio_check.c: on random
wait lists it gives every thread the priority runtime/kernel.c eff_prio's walk gives, and it reports a list with more
mutex owners than it holds, where kernel.c walks the list instead. No game files.

    python tests/kern_prio_test.py      (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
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


class KernPrio(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'kern_prio'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('kern_prio_check.exe' if os.name == 'nt' else 'kern_prio_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Werror', '-I', str(ROOT / 'runtime'),
                            str(ROOT / 'tests' / 'kern_prio_check.c'), '-o', str(exe)], check=True, env=env, cwd=ROOT)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            print(opt, r.stdout.strip())
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
