"""Tier 2 offscreen Mesa Lavapipe + real TSan-instrumented VMA (runtime/vk_vma.cpp) concurrency test."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402

LAVAPIPE_ICDS = [
    '/usr/share/vulkan/icd.d/lvp_icd.x86_64.json',
    '/usr/share/vulkan/icd.d/lvp_icd.json',
]


@unittest.skipUnless(sys.platform == 'linux', 'Linux offscreen Lavapipe TSan test')
class VkLavapipeMtTest(unittest.TestCase):
    def test_offscreen_vma_and_timeline(self):
        cxx = tsan_util.clangxx()
        if not cxx:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang++ (XCX_CLANGXX / CXX)')
            self.skipTest('no clang++')
        tsan = tsan_util.enabled()
        env = tsan_util.run_env(tsan=tsan, cc=cxx)
        vk_inc = tsan_util.vulkan_include_flags(cxx, env, lang='c++')
        if vk_inc is None:
            if os.environ.get('XCX_REQUIRE_VULKAN'):
                self.fail('Vulkan headers unavailable')
            self.skipTest('Vulkan headers unavailable')
        vma_inc = tsan_util.vma_include_flags(cxx, env, ROOT, vk_inc=vk_inc)
        if vma_inc is None:
            if os.environ.get('XCX_REQUIRE_VULKAN'):
                self.fail('vk_mem_alloc.h unavailable (XCX_VMA_DIR / toolchain/vma / system include)')
            self.skipTest('vk_mem_alloc.h unavailable')

        work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'vk_lavapipe_mt', tsan=tsan)
        exe = work / 'vk_lavapipe_mt_check'
        rt = ROOT / 'runtime'
        subprocess.run([
            cxx, *tsan_util.compile_flags(tsan=tsan, opt='-O1'), '-std=c++17', '-Wall',
            '-Wno-nullability-completeness', '-Wno-unused-variable', '-Wno-unused-private-field',
            *vk_inc, *vma_inc, f'-I{rt}',
            str(ROOT / 'tests' / 'vk_lavapipe_mt_check.cpp'),
            str(rt / 'vk_vma.cpp'),
            *tsan_util.link_flags(tsan=tsan), *tsan_util.vulkan_link_flags(cxx, env), '-lpthread', '-ldl',
            '-o', str(exe),
        ], check=True, env=env)

        run_env = dict(env)
        if not run_env.get('VK_ICD_FILENAMES') and not run_env.get('VK_DRIVER_FILES'):
            for icd in LAVAPIPE_ICDS:
                if Path(icd).is_file():
                    run_env['VK_ICD_FILENAMES'] = icd
                    break
        r = subprocess.run(tsan_util.wrap_cmd([str(exe)], tsan=tsan), capture_output=True, text=True,
                           env=run_env, timeout=tsan_util.scale_s(120, tsan=tsan))
        if r.returncode == 77:
            if os.environ.get('XCX_REQUIRE_VULKAN'):
                self.fail(r.stdout + r.stderr)
            self.skipTest('Lavapipe unavailable')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('ok vk_lavapipe_mt', r.stdout)

    def test_vma_include_flags_recognizes_system_and_override_headers(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / 'a' / 'b' / 'repo'
            root.mkdir(parents=True)
            override = Path(td) / 'vma_override'
            override.mkdir()
            (override / 'vk_mem_alloc.h').write_text('// stub\n', encoding='utf-8')
            with mock.patch.dict(os.environ, {'XCX_VMA_DIR': str(override)}, clear=False):
                self.assertEqual(tsan_util.vma_include_flags('clang++', {}, root), [f'-I{override}'])
            ok = subprocess.CompletedProcess(['clang++'], 0, '', '')
            with mock.patch.dict(os.environ, {'XCX_VMA_DIR': ''}, clear=False):
                with mock.patch.object(subprocess, 'run', return_value=ok):
                    self.assertEqual(tsan_util.vma_include_flags('clang++', {}, root), [])


if __name__ == '__main__':
    unittest.main()
