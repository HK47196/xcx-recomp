"""Multithreaded concurrency test for runtime/nvn_api_cmd.c copies, deferred binds, cloning, and zombies."""
import os
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402


@unittest.skipUnless(sys.platform == 'linux', 'Linux NVN command buffer concurrency test')
class NvnCmdMtTest(unittest.TestCase):
    def test_async_submit_clone_and_zombie_reclaim(self):
        cc = tsan_util.clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        tsan = tsan_util.enabled()
        env = tsan_util.run_env(tsan=tsan, cc=cc)
        work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'nvn_cmd_mt', tsan=tsan)
        (work / 'layout.h').write_text('#pragma once\n#define MOD_MAIN_BASE 0x500000000000ull\n', encoding='utf-8')
        exe = work / 'nvn_cmd_mt_check'
        rt = ROOT / 'runtime'
        opt = '-O1' if tsan else '-O2'
        subprocess.run([
            cc, *tsan_util.compile_flags(tsan=tsan, opt=opt), '-std=gnu11', '-Wall',
            '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
            f'-I{work}', f'-I{rt}', f'-I{rt / "platform"}',
            str(ROOT / 'tests' / 'nvn_cmd_mt_check.c'),
            str(rt / 'nvn_api_cmd.c'),
            str(rt / 'platform' / 'linux.c'),
            str(rt / 'platform' / 'common.c'),
            *tsan_util.link_flags(tsan=tsan), '-lpthread', '-ldl', '-lm',
            '-o', str(exe),
        ], check=True, env=env)
        r = subprocess.run(tsan_util.wrap_cmd([str(exe)], tsan=tsan), capture_output=True, text=True,
                           env=env, timeout=tsan_util.scale_s(60, tsan=tsan))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('ok nvn_cmd_mt', r.stdout)


if __name__ == '__main__':
    unittest.main()
