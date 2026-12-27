"""Check that frees from another thread stay out of the render job's open command list, without game files."""
import os
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    # XCX_CLANG may be a path or a name on PATH (CI's Linux job gives just 'clang')
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class RenderListFrees(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'render_list_frees'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('render_list_frees_check.exe' if os.name == 'nt' else 'render_list_frees_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        threads = ['-static', '-lpthread'] if os.name == 'nt' else ['-lpthread']
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-bitwise-instead-of-logical', '-I', str(ROOT / 'runtime'),
                            str(ROOT / 'tests' / 'render_list_frees_check.c'), *threads, '-o', str(exe)], check=True,
                           env=env)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            print(opt, r.stdout.strip().splitlines()[-1] if r.stdout.strip() else '')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
