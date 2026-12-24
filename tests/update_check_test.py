"""runtime/update_check.c: the in-game update check's data layer (JSON reader, version compare, release filtering,
skip, critical marker, digests, launcher refusal, due logic, state file, the last check's outcome and its reason, the
one-minute limit on Check now and its hour after the rate limit), and runtime/mod_fetch.c's reading of response headers
(tests/mod_fetch_check.c).

tests/update_check_check.c includes the runtime file, stubs the settings and the download, and reads the hand-written
release list in tests/update_check/feed.json. Needs clang (MSYS2 UCRT64, or XCX_CLANG=<path>, or Setup's llvm).
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402


def clang():
    found = os.environ.get('XCX_CLANG') or shutil.which('clang') or ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64)')
class UpdateCheck(unittest.TestCase):
    def test_update_check(self):
        rt = ROOT / 'runtime'
        plat = 'win32' if os.name == 'nt' else 'linux'
        libs = ['-lwinmm', '-lbcrypt'] if os.name == 'nt' else ['-lpthread', '-lm', '-ldl']
        cc = clang()
        tsan = tsan_util.enabled()
        env = tsan_util.run_env(tsan=tsan, cc=cc)
        with tempfile.TemporaryDirectory() as td:
            t = Path(td)
            exe = t / ('update_check_check' + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([cc, '-O1', *tsan_util.compile_flags(tsan=tsan, opt=None), '-Wall', '-Wextra',
                            '-Werror=implicit-function-declaration', f'-I{rt}', f'-I{rt / "platform"}',
                            str(ROOT / 'tests/update_check_check.c'), str(rt / f'platform/{plat}.c'),
                            str(rt / 'platform/common.c'), *tsan_util.link_flags(tsan=tsan), *libs, '-o', str(exe)],
                           check=True, env=env)
            work = t / 'work'
            work.mkdir()
            shutil.copy(ROOT / 'tests/update_check/feed.json', work / 'feed.json')
            r = subprocess.run(tsan_util.wrap_cmd([str(exe), str(work), str(work)], tsan=tsan), capture_output=True,
                               text=True, env=env, timeout=tsan_util.scale_s(120, tsan=tsan))
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('ok ', r.stdout)
            print(r.stdout.strip())

    def test_fetch_headers(self):
        # runtime/mod_fetch.c's reading of response headers (status, rate limit) for the status window's reasons
        rt = ROOT / 'runtime'
        plat = 'win32' if os.name == 'nt' else 'linux'
        libs = ['-lwinmm', '-lbcrypt', '-lwinhttp'] if os.name == 'nt' else ['-lpthread', '-lm', '-ldl']
        cc = clang()
        tsan = tsan_util.enabled()
        env = tsan_util.run_env(tsan=tsan, cc=cc)
        with tempfile.TemporaryDirectory() as td:
            t = Path(td)
            stub = []
            if os.name != 'nt':
                sdl = t / 'sdl'
                (sdl / 'SDL3').mkdir(parents=True)
                (sdl / 'SDL3' / 'SDL_clipboard.h').write_text('#include <stdbool.h>\nbool SDL_SetClipboardText(const char *t);\n')
                (sdl / 'sdl_stub.c').write_text('#include <SDL3/SDL_clipboard.h>\nbool SDL_SetClipboardText(const char *t) { (void)t; return false; }\n')
                stub = [f'-I{sdl}', str(sdl / 'sdl_stub.c')]
            exe = t / ('mod_fetch_check' + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([cc, '-O1', *tsan_util.compile_flags(tsan=tsan, opt=None), '-Wall', '-Wextra',
                            '-Werror=implicit-function-declaration', f'-I{rt}', f'-I{rt / "platform"}', *stub,
                            str(ROOT / 'tests/mod_fetch_check.c'), str(rt / f'platform/{plat}.c'),
                            str(rt / 'platform/common.c'), *tsan_util.link_flags(tsan=tsan), *libs, '-o', str(exe)],
                           check=True, env=env)
            r = subprocess.run(tsan_util.wrap_cmd([str(exe)], tsan=tsan), capture_output=True, text=True,
                               env=env, timeout=tsan_util.scale_s(60, tsan=tsan))
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('ok ', r.stdout)
            print(r.stdout.strip())


if __name__ == '__main__':
    unittest.main()
