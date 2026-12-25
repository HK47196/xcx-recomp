"""The platform side of the freeze report and of the start-up check for a run that ended without a report
(runtime/platform/platform.h: plat_thread_list, plat_thread_stack, plat_crash_records, plat_exit_hook) through
tests/crash_watch_check.c, built with the real platform file of the system it runs on (linux.c or win32.c; the rest of
the game is left out). No game files.

    python tests/crash_watch_test.py       (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                            one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class CrashWatch(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'crash_watch'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('crash_watch_check.exe' if os.name == 'nt' else 'crash_watch_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
            plat = ['runtime/platform/win32.c']
            libs = ['-lpdh', '-lbcrypt', '-lpsapi', '-lshell32', '-lwinmm', '-lntdll']
        else:
            plat = ['runtime/platform/linux.c']
            libs = ['-lpthread', '-ldl', '-lm']
        # the rest of the game is left out: crash_watch_check.c stubs the calls the platform file makes into it
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Wno-unused-function', '-I', str(ROOT / 'runtime'),
                            str(ROOT / 'tests' / 'crash_watch_check.c'),
                            *[str(ROOT / p) for p in plat], '-o', str(exe),
                            *libs], check=True, env=env, cwd=ROOT)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            print(opt, r.stdout.strip().splitlines()[-1] if r.stdout.strip() else '')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            # plat_exit runs the exit hook (main.c removes the run marker there)
            mark = work / 'exit-hook.txt'
            mark.unlink(missing_ok=True)
            r = subprocess.run([str(exe), 'exit', str(mark)], capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(mark.is_file(), 'plat_exit did not run the hook plat_exit_hook set')
            if sys.platform == 'win32':
                # Ctrl+Break ends the process from Windows' default handler, past plat_exit: the hook runs first
                mark.unlink(missing_ok=True)
                r = subprocess.run([str(exe), 'break', str(mark)], capture_output=True, text=True, env=env,
                                   creationflags=subprocess.CREATE_NEW_PROCESS_GROUP, timeout=60)
                self.assertNotIn(r.returncode, (3, 4), f'Ctrl+Break did not end the process (exit {r.returncode})')
                self.assertTrue(mark.is_file(), 'Ctrl+Break ended the process without running the exit hook')


if __name__ == '__main__':
    unittest.main()
