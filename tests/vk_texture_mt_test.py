"""Multithreaded concurrency test for runtime/vk_texture.c slot registration, slot tokens, and slots_gen."""
import os
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402


@unittest.skipUnless(sys.platform == 'linux', 'Linux Vulkan texture registration test')
class VkTextureMtTest(unittest.TestCase):
    def test_concurrent_register_and_slot_token(self):
        cc = tsan_util.clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        tsan = tsan_util.enabled()
        env = tsan_util.run_env(tsan=tsan, cc=cc)
        vk_inc = tsan_util.vulkan_include_flags(cc, env)
        if vk_inc is None:
            if os.environ.get('XCX_REQUIRE_VULKAN'):
                self.fail('Vulkan headers unavailable')
            self.skipTest('Vulkan headers unavailable')

        work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'vk_texture_mt', tsan=tsan)
        tsan_util.write_vma_stub(work)
        exe = work / 'vk_texture_mt_check'
        rt = ROOT / 'runtime'
        subprocess.run([
            cc, *tsan_util.compile_flags(tsan=tsan, opt='-O1'), '-std=gnu11', '-Wall',
            '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
            *vk_inc, f'-I{work}', f'-I{rt}', f'-I{rt / "platform"}',
            str(ROOT / 'tests' / 'vk_texture_mt_check.c'),
            str(rt / 'vk_texture.c'),
            str(rt / 'platform' / 'linux.c'),
            str(rt / 'platform' / 'common.c'),
            *tsan_util.link_flags(tsan=tsan), '-lpthread', '-ldl', '-lm',
            '-o', str(exe),
        ], check=True, env=env)
        r = subprocess.run(tsan_util.wrap_cmd([str(exe)], tsan=tsan), capture_output=True, text=True,
                           env=env, timeout=tsan_util.scale_s(60, tsan=tsan))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('ok vk_texture_mt', r.stdout)


if __name__ == '__main__':
    unittest.main()
