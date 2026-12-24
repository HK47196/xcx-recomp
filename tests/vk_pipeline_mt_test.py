"""Multithreaded concurrency test for runtime/vk_pipeline.c on offscreen Mesa Lavapipe."""
import os
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402

LAVAPIPE_ICDS = [
    '/usr/share/vulkan/icd.d/lvp_icd.x86_64.json',
    '/usr/share/vulkan/icd.d/lvp_icd.json',
]


@unittest.skipUnless(sys.platform == 'linux', 'Linux offscreen Lavapipe pipeline concurrency test')
class VkPipelineMtTest(unittest.TestCase):
    def test_async_pipeline_workers_and_save(self):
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

        work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'vk_pipeline_mt', tsan=tsan)
        tsan_util.write_vma_stub(work)
        exe = work / 'vk_pipeline_mt_check'
        cache_path = work / 'pipeline-cache.bin'
        cache_path.unlink(missing_ok=True)
        rt = ROOT / 'runtime'
        opt = '-O1' if tsan else '-O2'
        subprocess.run([
            cc, *tsan_util.compile_flags(tsan=tsan, opt=opt), '-std=gnu11', '-Wall',
            '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
            *vk_inc, f'-I{work}', f'-I{rt}', f'-I{rt / "platform"}',
            str(ROOT / 'tests' / 'vk_pipeline_mt_check.c'),
            str(rt / 'vk_pipeline.c'),
            str(rt / 'platform' / 'linux.c'),
            str(rt / 'platform' / 'common.c'),
            *tsan_util.link_flags(tsan=tsan), *tsan_util.vulkan_link_flags(cc, env), '-lpthread', '-ldl', '-lm',
            '-o', str(exe),
        ], check=True, env=env)

        run_env = dict(env)
        if not run_env.get('VK_ICD_FILENAMES') and not run_env.get('VK_DRIVER_FILES'):
            for icd in LAVAPIPE_ICDS:
                if Path(icd).is_file():
                    run_env['VK_ICD_FILENAMES'] = icd
                    break
        r = subprocess.run(tsan_util.wrap_cmd([str(exe), str(cache_path)], tsan=tsan), capture_output=True, text=True,
                           env=run_env, timeout=tsan_util.scale_s(120, tsan=tsan))
        if r.returncode == 77:
            if os.environ.get('XCX_REQUIRE_VULKAN'):
                self.fail(r.stdout + r.stderr)
            self.skipTest('Lavapipe unavailable')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('ok vk_pipeline_mt', r.stdout)


if __name__ == '__main__':
    unittest.main()
