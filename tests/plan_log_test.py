"""runtime/plan_log.cpp through tests/plan_log_check.cpp: what a test plan's `log:<regex>` condition (docs/testing.md,
"Plan conditions") sees. A line written before the wait began never satisfies it, one written after does (a line that
arrives in pieces, or with others in one write, counts once whole), the trailing /<n> and the '|' between terms are no
part of a regex, a regex that does not compile is refused, and lines from several threads are all seen. A log write only
queues its line (no regex work, a bounded queue that drops the oldest and says so, no hang on a held lock); the plan's
check does the matching. Made-up log
lines only: no game files, no window.

    python tests/plan_log_test.py       (needs clang++: MSYS2 UCRT64, or XCX_CLANGXX=<path to clang++>; it skips without
                                          one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clangxx():
    found = shutil.which(os.environ.get('XCX_CLANGXX', '')) or os.environ.get('XCX_CLANGXX') or \
        shutil.which(os.environ.get('CXX', '')) or shutil.which('clang++') or \
        ('C:/msys64/ucrt64/bin/clang++.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class PlanLog(unittest.TestCase):
    def test_check(self):
        cxx = clangxx()
        if not cxx:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang++ (XCX_CLANGXX)')
            self.skipTest('no clang++')
        work = ROOT / 'build' / 'test' / 'plan_log'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('plan_log_check.exe' if os.name == 'nt' else 'plan_log_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cxx).parent) + os.pathsep + env.get('PATH', '')
        for opt in ('-O0', '-O2'):
            subprocess.run([cxx, opt, '-std=gnu++17', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'plan_log_check.cpp'),
                            str(ROOT / 'runtime' / 'plan_log.cpp'), '-o', str(exe)], check=True, env=env)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            print(opt, r.stdout.splitlines()[-1])


if __name__ == '__main__':
    unittest.main()
