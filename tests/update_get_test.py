"""runtime/update_get.c: the in-game update's download and switch (download, SHA-256 check, unpack, cancel, offline,
no room, a damaged package, a ready package found again at the next start, cleanup of old packages, the helper's
command line at quit, result.json), and mod_zip.c's mod_zip_unpack_all that it unpacks with.

tests/update_get_check.c includes update_check.c and update_get.c, stubs the settings, the network and the helper's
start, and reads zips this script writes (shaped like make_release.py's: one XCX-Setup/ top folder). Needs clang
(MSYS2 UCRT64, or XCX_CLANG=<path>, or Setup's llvm). Both systems: the Windows package is unpacked, the Linux
AppImage only put in place.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402


def clang():
    found = os.environ.get('XCX_CLANG') or shutil.which('clang') or ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


def write_zip(path, files):
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in files.items():
            z.writestr(name, data)


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64)')
class UpdateGet(unittest.TestCase):
    def test_update_get(self):
        rt = ROOT / 'runtime'
        cc = clang()
        tsan = tsan_util.enabled()
        with tempfile.TemporaryDirectory() as td:
            t = Path(td)
            plat = 'win32' if os.name == 'nt' else 'linux'
            libs = ['-lwinmm', '-lbcrypt'] if os.name == 'nt' else ['-lpthread', '-lm', '-ldl']
            exe = t / ('update_get_check' + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([cc, '-O1', *tsan_util.compile_flags(tsan=tsan, opt=None), '-Wall', '-Wextra',
                            '-Werror=implicit-function-declaration', f'-I{rt}', f'-I{rt / "platform"}',
                            str(ROOT / 'tests/update_get_check.c'), str(rt / 'mod_zip.c'), str(rt / 'sha256.c'),
                            str(rt / f'platform/{plat}.c'), str(rt / 'platform/common.c'),
                            *tsan_util.link_flags(tsan=tsan), *libs, '-o', str(exe)], check=True)
            inputs = t / 'in'
            inputs.mkdir()
            write_zip(inputs / 'good.zip', {'XCX-Setup/python/python.exe': b'MZ not really', 'XCX-Setup/VERSION': b'0.2.1\n',
                                            'XCX-Setup/installer/update.py': b'# stand-in\n' * 50})
            write_zip(inputs / 'noexe.zip', {'XCX-Setup/VERSION': b'0.2.1\n'})
            (inputs / 'notzip.zip').write_bytes(b'this is not a zip file ' * 100)
            write_zip(inputs / 'big.zip', {'XCX-Setup/python/python.exe': os.urandom(4 << 20)})   # stored-size data
            game = t / 'game'
            game.mkdir()
            env = tsan_util.run_env(tsan=tsan, cc=cc)
            env.pop('RECOMPLAUNCHER', None)
            env.pop('XCX_UPDATE_TEST_SLOW_MS', None)
            r = subprocess.run(tsan_util.wrap_cmd([str(exe), str(inputs), str(game)], tsan=tsan), capture_output=True,
                               text=True, timeout=tsan_util.scale_s(180, tsan=tsan), env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('ok ', r.stdout)
            print(r.stdout.strip())


if __name__ == '__main__':
    unittest.main()
