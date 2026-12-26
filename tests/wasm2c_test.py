"""tools/build_wasm2c.py: every WABT file is the pinned one, and the wasm2c it builds works with nothing beside it.

    python tests/wasm2c_test.py    (building needs clang, or XCX_CLANG=<path>, with its clang++ beside it; it is skipped without)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import build_wasm2c as W   # noqa: E402

CC = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
    ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
CC = CC if CC and Path(CC).is_file() else None


class Wasm2c(unittest.TestCase):
    def test_pins(self):
        W.check_pins()

    def test_licenses(self):
        with tempfile.TemporaryDirectory() as tmp:
            W.copy_license(Path(tmp) / 'licenses')
            self.assertEqual({p.name for p in (Path(tmp) / 'licenses').iterdir()}, {'wabt-LICENSE.txt', 'picosha2-LICENSE.txt'})

    @unittest.skipUnless(CC or os.environ.get('XCX_REQUIRE_CLANG'), 'no clang')
    def test_builds_and_needs_nothing(self):
        cc = Path(CC)
        with tempfile.TemporaryDirectory() as tmp:
            exe = W.build(cc.with_name('clang++' + W.EXE), Path(tmp) / 'made' / ('wasm2c' + W.EXE))
            alone = Path(tmp) / 'a folder é ł'   # its own folder and its own files are found whatever they are called
            alone.mkdir()
            W.smoke(shutil.copy(exe, alone))
            if os.name != 'nt':
                return
            objdump = shutil.which('llvm-objdump', path=cc.parent) or shutil.which('objdump', path=cc.parent)
            dump = subprocess.run([objdump, '-p', exe], capture_output=True, text=True, check=True).stdout
            self.assertIn('KERNEL32.dll', dump)
            other = [n for n in re.findall(r'DLL Name: (\S+)', dump) if not n.lower().startswith(('api-ms-win-crt-', 'kernel32.'))]
            self.assertEqual(other, [])


if __name__ == '__main__':
    unittest.main()
