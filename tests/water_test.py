"""runtime/water.c: the water shaders' rewrite and its inputs (no game files).

Builds tests/water_check.c with runtime/water.c and runs it, and validates the modules it wrote when spirv-val is there.
Needs clang (XCX_CLANG, else clang on PATH, else MSYS2).
"""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RT = ROOT / 'runtime'


def tool(name, env=''):
    found = shutil.which(os.environ.get(env, '')) or os.environ.get(env) or shutil.which(name) or \
        (f'C:/msys64/ucrt64/bin/{name}.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class WaterTest(unittest.TestCase):
    def check(self, tmp):   # runs water_check, which writes the rewritten modules to tmp
        exe = Path(tmp) / ('water_check' + ('.exe' if os.name == 'nt' else ''))
        # -Wno-bitwise-instead-of-logical: Ubuntu's clang warns on runtime/simd_fp.h (macro FOK, through host.h)
        subprocess.run([tool('clang', 'XCX_CLANG'), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                        '-Wno-bitwise-instead-of-logical', f'-I{RT}', str(ROOT / 'tests/water_check.c'),
                        str(RT / 'water.c'), '-o', str(exe), *([] if os.name == 'nt' else ['-lm'])], check=True)
        run = subprocess.run([str(exe), tmp], capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    @unittest.skipUnless(tool('clang', 'XCX_CLANG'), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
    def test_rewrite(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.check(tmp)

    @unittest.skipUnless(tool('clang', 'XCX_CLANG'), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
    @unittest.skipUnless(tool('spirv-val'), 'needs spirv-val (SPIRV-Tools)')
    def test_valid(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.check(tmp)
            for name in ('lake', 'new-la', 'sea'):
                with self.subTest(name):
                    run = subprocess.run([tool('spirv-val'), '--target-env', 'vulkan1.3', str(Path(tmp) / f'{name}.spv')],
                                         capture_output=True, text=True, timeout=60)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
