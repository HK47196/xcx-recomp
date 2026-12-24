// Multithreaded concurrency test for runtime/gfx_shader.c background translation queue,
// X.waits coalescing, flight_enter/flight_leave, child pool, cache_lock, and failure wakeups.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "gfx.h"
#include "host.h"
#include "platform/platform.h"
#include "sha256.h"

void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}
_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}
int kern_core_away(void) { return 0; }
void kern_core_back(int *away) { (void)away; }
uint64_t perf_begin(void) { return 0; }
void perf_end(int kind, uint64_t t0) { (void)kind, (void)t0; }
void vk_hdr_shader_swap(uint32_t **spirv, uint64_t *words) { (void)spirv, (void)words; }
void grass_bend_shader_swap(uint32_t **spirv, uint64_t *words) { (void)spirv, (void)words; }

static char g_xlate[1024];
static char g_cache[1024];
const char *cfg_get(const char *name) {
    if (!strcmp(name, "XCX_XLATE")) return g_xlate;
    if (!strcmp(name, "XCX_SHADER_CACHE")) return g_cache;
    if (!strcmp(name, "XCX_XLATE_ID")) return "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    if (!strcmp(name, "XCX_XLATE_PROCS")) return "4";
    if (!strcmp(name, "XCX_XLATE_INLINE")) return "1";
    if (!strcmp(name, "XCX_XLATE_KEEP")) return "0";
    if (!strcmp(name, "XCX_NAN_MINMAX")) return "0";
    return NULL;
}
int rt_knob(const char *name, const char *def) {
    char key[64];
    snprintf(key, sizeof key, "XCX_%s", name);
    const char *v = cfg_get(key);
    if (!v) v = def;
    return v && strcmp(v, "0") != 0;
}

#define N_VALID 16
#define N_THREADS 4

typedef struct {
    int stage;
    uint8_t control[0x880];
    uint8_t code[0x60];
    GfxShaderAnswers ans;
} Blob;

static Blob g_valid[N_VALID];
static Blob g_fail;
static const GfxShader *g_results[N_THREADS][N_VALID];
static int g_fail_ok[N_THREADS];

static void init_blob(Blob *b, int stage, uint8_t tag, int fail_marker) {
    memset(b, 0, sizeof *b);
    b->stage = stage;
    uint32_t c1_off = (uint32_t)(sizeof b->code - 8);
    uint32_t length = (uint32_t)sizeof b->code;
    memcpy(b->control + 0x700, &c1_off, 4);
    memcpy(b->control + 0x704, &length, 4);
    b->control[0] = tag;
    for (size_t i = 0; i < sizeof b->code; i++) b->code[i] = (uint8_t)(tag ^ i);
    if (fail_marker) {
        // mock_xlate triggers fail reply when c1 contains 0xde 0xad 0xbe 0xef ("deadbeef").
        b->code[c1_off + 0] = 0xde;
        b->code[c1_off + 1] = 0xad;
        b->code[c1_off + 2] = 0xbe;
        b->code[c1_off + 3] = 0xef;
    }
    if (stage == GFX_STAGE_CS) {
        b->ans.local[0] = 1;
        b->ans.local[1] = 1;
        b->ans.local[2] = 1;
    }
}

static void worker_fn(void *arg) {
    int tid = (int)(intptr_t)arg;
    // Queue async work in overlapping permuted orders.
    for (int i = 0; i < N_VALID; i++) {
        int idx = (i * 5 + tid * 3) % N_VALID;
        int pending = 0;
        const GfxShader *s = gfx_shader_get_async(g_valid[idx].stage, g_valid[idx].control, g_valid[idx].code,
                                                  sizeof g_valid[idx].code, &g_valid[idx].ans, &pending);
        (void)s;
    }
    // Queue failing shader concurrently.
    int fpend = 0;
    (void)gfx_shader_get_async(g_fail.stage, g_fail.control, g_fail.code, sizeof g_fail.code, &g_fail.ans, &fpend);

    // Poll/await all valid shaders plus failing shader.
    for (int i = 0; i < N_VALID; i++) {
        int idx = (i * 3 + tid * 7) % N_VALID;
        const GfxShader *s = gfx_shader_await(g_valid[idx].stage, g_valid[idx].control, g_valid[idx].code,
                                              sizeof g_valid[idx].code, &g_valid[idx].ans);
        g_results[tid][idx] = s;
        if (s && (i & 3) == 0) {
            uint64_t keys = 0, xlated = 0;
            gfx_shader_counts(&keys, &xlated);
            (void)gfx_shader_async_done();
            (void)gfx_shader_load_input(gfx_shader_input_id(s), 0);
            gfx_shader_record_flush(0);
        }
    }
    const GfxShader *fs = gfx_shader_await(g_fail.stage, g_fail.control, g_fail.code,
                                           sizeof g_fail.code, &g_fail.ans);
    int pend_after = 1;
    const GfxShader *fs2 = gfx_shader_get_async(g_fail.stage, g_fail.control, g_fail.code,
                                                sizeof g_fail.code, &g_fail.ans, &pend_after);
    g_fail_ok[tid] = (fs == NULL && fs2 == NULL && pend_after == 0);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: gfx_shader_mt_check <mock_xlate> <cache_dir>\n");
        return 1;
    }
    snprintf(g_xlate, sizeof g_xlate, "%s", argv[1]);
    snprintf(g_cache, sizeof g_cache, "%s", argv[2]);

    for (int i = 0; i < N_VALID; i++) {
        int stage = (i % 3 == 0) ? GFX_STAGE_VS : (i % 3 == 1) ? GFX_STAGE_FS : GFX_STAGE_CS;
        init_blob(&g_valid[i], stage, (uint8_t)(i + 1), 0);
    }
    init_blob(&g_fail, GFX_STAGE_FS, 0xee, 1);

    PlatThread *t[N_THREADS];
    for (int i = 0; i < N_THREADS; i++) t[i] = plat_thread_new(worker_fn, (void *)(intptr_t)i, "sh_caller");
    for (int i = 0; i < N_THREADS; i++) plat_thread_join(t[i]);

    for (int i = 0; i < N_VALID; i++) {
        const GfxShader *ref = g_results[0][i];
        if (!ref) {
            fprintf(stderr, "FAIL: valid shader %d returned NULL on thread 0\n", i);
            return 1;
        }
        for (int th = 1; th < N_THREADS; th++) {
            if (g_results[th][i] != ref) {
                fprintf(stderr, "FAIL: shader %d pointer mismatch across threads (%p vs %p)\n",
                        i, (const void *)ref, (const void *)g_results[th][i]);
                return 1;
            }
        }
    }
    for (int th = 0; th < N_THREADS; th++) {
        if (!g_fail_ok[th]) {
            fprintf(stderr, "FAIL: failing shader did not stay permanently failed on thread %d\n", th);
            return 1;
        }
    }

    uint64_t keys = 0, xlated = 0, async_done = gfx_shader_async_done();
    // xlate_worker() broadcasts X.done before incrementing n_async, so poll briefly for the counter to catch up.
    uint64_t deadline = plat_now_ns() + 2000000000ull;
    while (async_done < N_VALID && plat_now_ns() < deadline) {
        plat_sleep_ms(1);
        async_done = gfx_shader_async_done();
    }
    gfx_shader_counts(&keys, &xlated);
    // Verify coalescing: all N_THREADS concurrent callers share one translation per valid shader.
    if (async_done != N_VALID || keys != N_VALID || xlated != N_VALID) {
        fprintf(stderr, "FAIL: expected exact coalescing (async_done=%llu keys=%llu xlated=%llu want=%d)\n",
                (unsigned long long)async_done, (unsigned long long)keys, (unsigned long long)xlated, N_VALID);
        return 1;
    }
    printf("ok gfx_shader_mt: async_done=%llu keys=%llu xlated=%llu\n",
           (unsigned long long)async_done, (unsigned long long)keys, (unsigned long long)xlated);
    return 0;
}
