"""tools/build_game.py: how many compiles run side by side (compile_jobs) and the free-memory reading behind
--free-memory, which Setup's background build passes because the game holds part of the RAM beside it. No compiler,
Ninja or game files needed."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_game  # noqa: E402

GiB = 1 << 30
JOB = build_game.JOB_MEM


class CompileJobs(unittest.TestCase):
    def test_processors_bound_when_memory_is_plenty(self):
        self.assertEqual(build_game.compile_jobs(8, 64 * GiB), 8)

    def test_memory_bound_from_the_ram_given(self):
        # 80 % of the RAM, a job's share each: 10 jobs' worth of memory gives 8
        self.assertEqual(build_game.compile_jobs(32, 10 * JOB), 8)

    def test_free_memory_gives_fewer_than_installed(self):
        installed, free = 16 * GiB, 3 * GiB   # a game running beside the build holds most of it
        self.assertLess(build_game.compile_jobs(16, free), build_game.compile_jobs(16, installed))
        self.assertEqual(build_game.compile_jobs(16, free), int(free * 0.8) // JOB)

    def test_never_fewer_than_one(self):
        self.assertEqual(build_game.compile_jobs(16, 0), 1)
        self.assertEqual(build_game.compile_jobs(16, JOB // 2), 1)
        self.assertEqual(build_game.compile_jobs(1, 0, max_jobs=4), 1)

    def test_max_jobs_caps_and_zero_means_none(self):
        self.assertEqual(build_game.compile_jobs(16, 64 * GiB, max_jobs=2), 2)
        self.assertEqual(build_game.compile_jobs(16, 64 * GiB, max_jobs=0), 16)
        self.assertEqual(build_game.compile_jobs(4, 64 * GiB, max_jobs=8), 4)

    def test_budget_caps_huge_ram(self):
        self.assertEqual(build_game.compile_jobs(1024, 4096 * GiB), build_game.MEM_BUDGET // JOB)


class FreeRam(unittest.TestCase):
    def test_reads_this_machine(self):
        free = build_game.free_ram()
        self.assertIsNotNone(free)
        self.assertGreater(free, 0)
        self.assertLessEqual(free, build_game.total_ram())


if __name__ == '__main__':
    unittest.main()
