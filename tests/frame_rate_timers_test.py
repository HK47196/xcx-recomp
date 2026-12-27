"""runtime/frame_rate.c's shared host 30 Hz timers (+0x90 sim pulse, +0xa0..+0xaf render Q32.32 phase pair with +0xac
ticks alias) through tests/frame_rate_timers_check.c. No game files.

    python tests/frame_rate_timers_test.py   (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; skips without
                                              one, unless XCX_REQUIRE_CLANG=1 makes that a failure)
"""
import os
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    # XCX_CLANG may be a path or a name on PATH (CI's Linux job gives just 'clang').
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class FrameRateTimers(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'frame_rate_timers'
        work.mkdir(parents=True, exist_ok=True)
        (work / 'layout.h').write_text('#pragma once\n#define MOD_MAIN_BASE ((uint64_t)(uintptr_t)test_main_mem)\n')
        exe = work / ('frame_rate_timers_check.exe' if os.name == 'nt' else 'frame_rate_timers_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')

        scenarios = [
            *[['fixed', str(fps)] for fps in (30, 60, 73, 120, 144, 180, 360)],
            ['boundaries'],
            ['rates'],
            ['cutscene'],
            ['hitch'],
            ['independence'],
            ['off'],
            ['restart_only'],
            ['no_page'],
            ['clocks'],
        ]
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-bitwise-instead-of-logical',
                            '-I', str(work), '-I', str(ROOT / 'runtime'),
                            str(ROOT / 'tests' / 'frame_rate_timers_check.c'), '-lm', '-o', str(exe)],
                           check=True, env=env)
            for args in scenarios:
                with self.subTest(opt=opt, scenario=args):
                    r = subprocess.run([str(exe), *args], capture_output=True, text=True, env=env, timeout=60)
                    self.assertEqual(r.returncode, 0, f'{opt} {args}: {r.stdout}{r.stderr}')
            print(opt, f'{len(scenarios)} scenarios exercised')


if __name__ == '__main__':
    unittest.main()
