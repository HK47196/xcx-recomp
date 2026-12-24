"""ThreadSanitizer self-tests for Linux PlatMutex annotations, PlatRMutex, PlatOnce, PlatCond, PlatEvent, and C/C++
TSan toolchain smoke checks.

Run directly on Linux:
    python tests/plat_sync_tsan_test.py -v
"""
import os
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402

CPP_SMOKE = r'''
#include <atomic>
#include <thread>
int main() {
    int shared = 0;
    std::atomic<int> ready{0};
    std::thread t([&] {
        shared = 42;
        ready.store(1, std::memory_order_release);
    });
    while (!ready.load(std::memory_order_acquire)) {}
    t.join();
    return shared == 42 ? 0 : 1;
}
'''


@unittest.skipUnless(sys.platform == 'linux', 'TSan self-tests are Linux-only')
class PlatSyncTsanTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cc = tsan_util.clang()
        cls.cxx = tsan_util.clangxx()
        if not cls.cc or not cls.cxx:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                raise AssertionError('clang/clang++ missing (XCX_CLANG / CC / CXX)')
            raise unittest.SkipTest('needs clang and clang++')
        cls.work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'plat_sync_tsan', tsan=True)
        cls.exe = cls.work / 'plat_sync_tsan_check'
        cls.cpp_exe = cls.work / 'tsan_cpp_smoke'
        rt = ROOT / 'runtime'
        subprocess.run([
            cls.cc, *tsan_util.compile_flags(tsan=True), '-std=gnu11', '-Wall',
            f'-I{rt}', f'-I{rt / "platform"}',
            str(ROOT / 'tests' / 'plat_sync_tsan_check.c'),
            str(rt / 'platform' / 'linux.c'),
            str(rt / 'platform' / 'common.c'),
            *tsan_util.link_flags(tsan=True), '-ldl', '-lm',
            '-o', str(cls.exe),
        ], check=True)
        cpp_src = cls.work / 'tsan_cpp_smoke.cpp'
        cpp_src.write_text(CPP_SMOKE, encoding='utf-8')
        subprocess.run([
            cls.cxx, *tsan_util.compile_flags(tsan=True), '-std=c++17', '-Wall', '-Wextra',
            str(cpp_src), *tsan_util.link_flags(tsan=True),
            '-o', str(cls.cpp_exe),
        ], check=True)

    def run_mode(self, mode):
        env = tsan_util.run_env(tsan=True, cc=self.cc)
        cmd = tsan_util.wrap_cmd([str(self.exe), mode], tsan=True)
        return subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=60)

    def test_cpp_tsan_smoke(self):
        env = tsan_util.run_env(tsan=True, cc=self.cxx)
        r = subprocess.run(tsan_util.wrap_cmd([str(self.cpp_exe)], tsan=True),
                           capture_output=True, text=True, env=env, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_positive_sync_primitives(self):
        r = self.run_mode('ok')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('ok plat_sync_tsan', r.stdout)

    def test_negative_successive_shared_writers_race_detected(self):
        r = self.run_mode('race_shared')
        tsan_util.assert_tsan_report(r, 'data race', 'shared_writer_')

    def test_negative_lock_order_inversion_detected(self):
        r = self.run_mode('deadlock')
        tsan_util.assert_tsan_report(r, 'lock-order-inversion', 'deadlock_ab_ba')


if __name__ == '__main__':
    unittest.main()
