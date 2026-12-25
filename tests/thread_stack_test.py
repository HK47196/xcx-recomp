"""plat_thread_new_ex's minimum stack (runtime/platform/platform.h PLAT_STACK_MIN) through tests/thread_stack_check.c,
built with the real platform file of the system it runs on (linux.c or win32.c; the rest of the game is left out, and
symbols that file needs from it are never called). The program has as many thread-locals as the game: on Linux they
come out of each thread's stack, so without the minimum a 64 KB thread doesn't start and a 128 KB one has almost no stack
left. No game files.

    python tests/thread_stack_test.py      (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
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


class ThreadStack(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'thread_stack'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('thread_stack_check.exe' if os.name == 'nt' else 'thread_stack_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
            plat = ['runtime/platform/win32.c']
            libs = ['-lpdh', '-lbcrypt', '-lpsapi', '-lshell32', '-lwinmm', '-lntdll']
        else:
            plat = ['runtime/platform/linux.c']
            libs = ['-lpthread', '-ldl', '-lm']
        # the rest of the game is left out: thread_stack_check.c stubs the two calls the platform file makes into it
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Wno-unused-function', '-I', str(ROOT / 'runtime'),
                            str(ROOT / 'tests' / 'thread_stack_check.c'),
                            *[str(ROOT / p) for p in plat], '-o', str(exe),
                            *libs], check=True, env=env, cwd=ROOT)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            print(opt, r.stdout.strip().splitlines()[-1] if r.stdout.strip() else '')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
