"""Multithreaded concurrency test for runtime/gfx_shader.c async translation queue and worker pool."""
import os
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import tsan_util  # noqa: E402

MOCK_XLATE_SRC = r'''
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint32_t g_vs_spv[] = {
    0x07230203, 0x00010300, 0, 5, 0,
    (2u << 16) | 17, 1,
    (3u << 16) | 14, 0, 1,
    (5u << 16) | 15, 0, 4, 0x6e69616d, 0,
    (2u << 16) | 19, 1,
    (3u << 16) | 33, 2, 1,
    (5u << 16) | 54, 1, 4, 0, 2,
    (2u << 16) | 248, 3,
    (1u << 16) | 253,
    (1u << 16) | 56,
};

static int extract_str(const char *line, const char *field, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":\"", field);
    const char *p = strstr(line, pat);
    if (!p) return 0;
    p += strlen(pat);
    const char *e = strchr(p, '"');
    if (!e || (size_t)(e - p) >= cap) return 0;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = 0;
    return 1;
}

int main(int argc, char **argv) {
    (void)argc, (void)argv;
    const char *log_path = getenv("XCX_MOCK_XLATE_LOG");
    int log_fd = (log_path && *log_path) ? open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644) : -1;
    char line[65536];
    while (fgets(line, sizeof line, stdin)) {
        char key[128] = {0}, stage[16] = {0};
        if (!extract_str(line, "key", key, sizeof key) || !extract_str(line, "stage", stage, sizeof stage)) {
            printf("fail unknown bad_request\n");
            fflush(stdout);
            continue;
        }
        if (log_fd >= 0) {
            char rec[144];
            int n = snprintf(rec, sizeof rec, "%s\n", key);
            if (n > 0) (void)write(log_fd, rec, (size_t)n);
        }
        usleep(2000);
        if (strstr(line, "deadbeef") || strstr(line, "DEADBEEF")) {
            printf("fail %s synthetic_error\n", key);
            fflush(stdout);
            continue;
        }
        char res[128];
        snprintf(res, sizeof res, "{\"stage\":\"%s\",\"cbufs\":[],\"sbufs\":[],\"textures\":[],\"images\":[]}", stage);
        size_t res_len = strlen(res);
        size_t spv_len = sizeof g_vs_spv;
        printf("ok %s %zu %zu\n", key, spv_len, res_len);
        fwrite(g_vs_spv, 1, spv_len, stdout);
        fwrite(res, 1, res_len, stdout);
        fflush(stdout);
    }
    return 0;
}
'''


@unittest.skipUnless(sys.platform == 'linux', 'Linux gfx_shader concurrency test')
class GfxShaderMtTest(unittest.TestCase):
    def test_async_translate_and_failure_wakeups(self):
        cc = tsan_util.clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        tsan = tsan_util.enabled()
        env = tsan_util.run_env(tsan=tsan, cc=cc)
        work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'gfx_shader_mt', tsan=tsan)
        cache = work / 'cache'
        if cache.exists():
            shutil.rmtree(cache)
        cache.mkdir(parents=True, exist_ok=True)
        mock_c = work / 'mock_xlate.c'
        mock_exe = work / 'mock_xlate'
        mock_c.write_text(MOCK_XLATE_SRC, encoding='utf-8')
        subprocess.run([cc, '-O1', '-Wall', str(mock_c), '-o', str(mock_exe)], check=True, env=env)

        exe = work / 'gfx_shader_mt_check'
        rt = ROOT / 'runtime'
        opt = '-O1' if tsan else '-O2'
        subprocess.run([
            cc, *tsan_util.compile_flags(tsan=tsan, opt=opt), '-std=gnu11', '-Wall',
            '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
            f'-I{rt}', f'-I{rt / "platform"}',
            str(ROOT / 'tests' / 'gfx_shader_mt_check.c'),
            str(rt / 'gfx_shader.c'),
            str(rt / 'sha256.c'),
            str(rt / 'platform' / 'linux.c'),
            str(rt / 'platform' / 'common.c'),
            *tsan_util.link_flags(tsan=tsan), '-lpthread', '-ldl', '-lm',
            '-o', str(exe),
        ], check=True, env=env)
        xlate_log = work / 'xlate.log'
        xlate_log.unlink(missing_ok=True)
        run_env = dict(env, XCX_MOCK_XLATE_LOG=str(xlate_log))
        r = subprocess.run(tsan_util.wrap_cmd([str(exe), str(mock_exe), str(cache)], tsan=tsan),
                           capture_output=True, text=True, env=run_env, timeout=tsan_util.scale_s(60, tsan=tsan))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('ok gfx_shader_mt', r.stdout)
        # Prove coalescing across all 4 concurrent callers: 16 valid + 1 failing shader = 17 distinct requests total.
        reqs = [ln.strip() for ln in xlate_log.read_text(encoding='utf-8').splitlines() if ln.strip()]
        self.assertEqual(len(reqs), 17, f'expected 17 coalesced mock_xlate requests, got {len(reqs)}')
        self.assertEqual(len(set(reqs)), 17, f'duplicate keys sent to mock_xlate: {len(reqs)} vs {len(set(reqs))}')


if __name__ == '__main__':
    unittest.main()
