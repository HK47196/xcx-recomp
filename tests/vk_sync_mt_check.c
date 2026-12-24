// Multithreaded concurrency test for runtime/vk_sync.c: stateful fake timeline semaphore + asynchronous GPU
// worker thread advancing timeline values out of lockstep with submissions, concurrent fence waiters, ordered
// vk_completion_add() callbacks + vk_mem_collect() before vk_sync_fence_done() advances, >1,024 ts_busy[] timestamp
// pairs wrapping under delayed completion, and clean vk_sync_shutdown() + restart.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "gfx.h"
#include "host.h"
#include "nvn_api.h"
#include "vk.h"
#include "platform/platform.h"

// ---- runtime stubs ------------------------------------------------------------------------------------------------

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

void (*perf_gpu_stats)(PerfGpu *g);
int perf_gpu_timing(void) { return 1; }
uint64_t perf_begin(void) { return plat_now_ns(); }
void perf_end(int kind, uint64_t t0) { (void)kind, (void)t0; }
void perf_replay(uint64_t t0) { (void)t0; }
void perf_gpu_wait(uint64_t t0) { (void)t0; }
void perf_gpu_busy(uint64_t ns) { (void)ns; }
uint64_t kern_now_ns(void) { return plat_now_ns(); }

static VkCtx g_ctx;
static int g_inited;
int vk_init(void) {
    if (!g_inited) {
        memset(&g_ctx, 0, sizeof g_ctx);
        g_ctx.phys = (VkPhysicalDevice)(uintptr_t)0x1001u;
        g_ctx.device = (VkDevice)(uintptr_t)0x1002u;
        g_ctx.gfx_queue = (VkQueue)(uintptr_t)0x1003u;
        g_ctx.timeline = (VkSemaphore)(uintptr_t)0x1004u;
        g_ctx.props.limits.timestampPeriod = 10.0f;
        g_inited = 1;
    }
    return 1;
}
VkCtx *vk_ctx(void) { return &g_ctx; }
void vk_device_fault_report(VkResult r) { (void)r; }
void vk_crumb(VkCommandBuffer cb, int kind, uint64_t n) { (void)cb, (void)kind, (void)n; }
int vk_astc_mode(void) { return 0; }

static PlatRMutex g_q_mu = PLAT_RMUTEX_INIT;
void vk_queue_lock(void) { plat_rmutex_lock(&g_q_mu); }
void vk_queue_unlock(void) { plat_rmutex_unlock(&g_q_mu); }

void vk_mem_staging_start(void) {}
void vk_mem_dirty_submit(void) {}
void vk_mem_note_submit(uint64_t fence) { (void)fence; }
void vk_mem_shadow_sync(void) {}
int vk_mem_mirror_pending(void) { return 0; }
void vk_mem_mirror_prologue(VkCommandBuffer cb, uint64_t fence) { (void)cb, (void)fence; }
int vk_mem_vram(uint64_t *u, uint64_t *b, int *e) { *u = 0, *b = 0, *e = 0; return 0; }
uint64_t vk_upload_flush(int wait) { (void)wait; return 0; }
int vk_texture_readbacks_pending(void) { return 0; }
void vk_texture_record_readbacks(VkCommandBuffer cb, uint64_t fence) { (void)cb, (void)fence; }

void rec_begin(VkCommandBuffer cb) { (void)cb; }
int rec_end_cb(VkCommandBuffer cb, int crumb, uint64_t n) { (void)cb, (void)crumb, (void)n; return 0; }
void rec_stats_log(void) {}
static volatile uint64_t g_ts_resets;
static volatile uint64_t g_ts_pair0_resets;
void rc_vkCmdResetQueryPool(VkCommandBuffer cb, VkQueryPool p, uint32_t f, uint32_t n) {
    (void)cb, (void)p, (void)n;
    __atomic_fetch_add(&g_ts_resets, 1, __ATOMIC_RELAXED);
    if (f == 0) __atomic_fetch_add(&g_ts_pair0_resets, 1, __ATOMIC_RELAXED);
}
void rc_vkCmdWriteTimestamp(VkCommandBuffer cb, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t q) { (void)cb, (void)s, (void)p, (void)q; }

// ---- stateful fake Vulkan timeline + GPU worker -------------------------------------------------------------------

static PlatMutex g_gpu_mu = PLAT_MUTEX_INIT;
static PlatCond g_gpu_cv = PLAT_COND_INIT;
static uint64_t g_gpu_submitted;
static uint64_t g_gpu_reached;
static int g_gpu_stop;
static uint64_t g_ts_clock = 1000;

static void gpu_worker(void *arg) {
    (void)arg;
    plat_mutex_lock(&g_gpu_mu);
    for (;;) {
        while (!g_gpu_stop && g_gpu_reached == g_gpu_submitted) plat_cond_wait(&g_gpu_cv, &g_gpu_mu);
        if (g_gpu_stop && g_gpu_reached == g_gpu_submitted) break;
        uint64_t target = g_gpu_submitted;
        // Advance in small bursts so multiple submissions and timestamp pairs stay in flight concurrently.
        uint64_t step = target - g_gpu_reached > 32 ? g_gpu_reached + 32 : target;
        plat_mutex_unlock(&g_gpu_mu);
        if ((step & 63u) == 0) plat_sleep_ms(1);
        plat_mutex_lock(&g_gpu_mu);
        g_gpu_reached = step;
        plat_cond_broadcast(&g_gpu_cv);
    }
    plat_mutex_unlock(&g_gpu_mu);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice p, uint32_t *n, VkQueueFamilyProperties *out) {
    (void)p;
    if (!out) { *n = 1; return; }
    if (*n >= 1) {
        memset(&out[0], 0, sizeof out[0]);
        out[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
        out[0].queueCount = 1;
        out[0].timestampValidBits = 64;
        *n = 1;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkCommandPool *p) {
    (void)d, (void)ci, (void)a;
    *p = (VkCommandPool)(uintptr_t)0x2001u;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice d, VkCommandPool p, const VkAllocationCallbacks *a) { (void)d, (void)p, (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *cbs) {
    (void)d;
    static volatile uint64_t next_cb = 0x3000u;
    for (uint32_t i = 0; i < ai->commandBufferCount; i++)
        cbs[i] = (VkCommandBuffer)(uintptr_t)__atomic_fetch_add(&next_cb, 1, __ATOMIC_RELAXED);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) { (void)cb, (void)bi; return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer cb) { (void)cb; return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkQueryPool *p) {
    (void)d, (void)ci, (void)a;
    *p = (VkQueryPool)(uintptr_t)0x4001u;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyQueryPool(VkDevice d, VkQueryPool p, const VkAllocationCallbacks *a) { (void)d, (void)p, (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkGetQueryPoolResults(VkDevice d, VkQueryPool p, uint32_t fq, uint32_t qc, size_t sz, void *data, VkDeviceSize st, VkQueryResultFlags fl) {
    (void)d, (void)p, (void)fq, (void)sz, (void)st, (void)fl;
    uint64_t *out = (uint64_t *)data;
    uint64_t base = __atomic_fetch_add(&g_ts_clock, 50, __ATOMIC_RELAXED);
    if (qc >= 2) { out[0] = base; out[1] = base + 25; }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue q, uint32_t count, const VkSubmitInfo2 *si, VkFence f) {
    (void)q, (void)f;
    plat_mutex_lock(&g_gpu_mu);
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t j = 0; j < si[i].signalSemaphoreInfoCount; j++) {
            uint64_t v = si[i].pSignalSemaphoreInfos[j].value;
            if (v > g_gpu_submitted) g_gpu_submitted = v;
        }
    }
    plat_cond_broadcast(&g_gpu_cv);
    plat_mutex_unlock(&g_gpu_mu);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice d, const VkSemaphoreWaitInfo *wi, uint64_t timeout_ns) {
    (void)d;
    uint64_t want = wi->pValues[0];
    uint64_t end = plat_now_ns() + (timeout_ns < 5000000000ull ? timeout_ns : 5000000000ull);
    plat_mutex_lock(&g_gpu_mu);
    while (g_gpu_reached < want) {
        uint64_t now = plat_now_ns();
        if (now >= end) { plat_mutex_unlock(&g_gpu_mu); return VK_TIMEOUT; }
        plat_cond_wait_ns(&g_gpu_cv, &g_gpu_mu, end - now);
    }
    plat_mutex_unlock(&g_gpu_mu);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice d, VkSemaphore s, uint64_t *val) {
    (void)d, (void)s;
    plat_mutex_lock(&g_gpu_mu);
    *val = g_gpu_reached;
    plat_mutex_unlock(&g_gpu_mu);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSignalSemaphore(VkDevice d, const VkSemaphoreSignalInfo *si) {
    (void)d;
    plat_mutex_lock(&g_gpu_mu);
    if (si->value > g_gpu_reached) g_gpu_reached = si->value;
    if (si->value > g_gpu_submitted) g_gpu_submitted = si->value;
    plat_cond_broadcast(&g_gpu_cv);
    plat_mutex_unlock(&g_gpu_mu);
    return VK_SUCCESS;
}

// ---- completion ordering & callback verification ------------------------------------------------------------------

#define TOTAL_SUBS 1400
static volatile uint32_t g_cb_tid;
static volatile uint64_t g_collect_calls;
static volatile uint64_t g_last_cb_fence;
static volatile uint64_t g_last_collect_fence;
static volatile int32_t g_order_errors;
static uint64_t g_side_effect[TOTAL_SUBS + 1];   // written non-atomically in callback, read after fence_wait

static void side_effect_cb(void *arg) {
    uint64_t f = (uint64_t)(uintptr_t)arg;
    __atomic_store_n(&g_cb_tid, plat_thread_id(), __ATOMIC_RELEASE);
    uint64_t prev = __atomic_load_n(&g_last_cb_fence, __ATOMIC_RELAXED);
    // Callbacks must run in strict ascending fence order and BEFORE vk_sync_fence_done() publishes f.
    if (f != prev + 1 || vk_sync_fence_done() >= f) __atomic_fetch_add(&g_order_errors, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_last_cb_fence, f, __ATOMIC_RELAXED);
    g_side_effect[f] = f * 0x9e3779b97f4a7c15ull;
}

void vk_mem_collect(void) {
    __atomic_fetch_add(&g_collect_calls, 1, __ATOMIC_RELAXED);
    uint64_t cb_f = __atomic_load_n(&g_last_cb_fence, __ATOMIC_RELAXED);
    uint64_t col_f = __atomic_load_n(&g_last_collect_fence, __ATOMIC_RELAXED);
    if (cb_f > col_f) {
        // Collection for a completed batch must run BEFORE vk_sync_fence_done() publishes cb_f.
        if (vk_sync_fence_done() >= cb_f) __atomic_fetch_add(&g_order_errors, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_last_collect_fence, cb_f, __ATOMIC_RELAXED);
    }
}

// Override weak vk_exec_record so every submission counts as recorded (exercising ts_open/ts_close > 1024 pairs)
// and registers an ordered completion callback.
int vk_exec_record(VkCommandBuffer cb, const uint64_t *handles, int n, uint64_t fence) {
    (void)cb, (void)handles, (void)n;
    if (fence <= TOTAL_SUBS) vk_completion_add(fence, side_effect_cb, (void *)(uintptr_t)fence);
    return 1;
}

static void waiter_thread(void *arg) {
    uint64_t step = (uint64_t)(uintptr_t)arg;
    for (uint64_t f = step; f <= TOTAL_SUBS; f += step) {
        // Wait until issued (since fence_wait returns 0 for unissued/unreserved values).
        while (vk_sync_issued() < f) plat_yield();
        if (!vk_sync_fence_wait(f, 10000000000ull)) {
            fprintf(stderr, "FAIL: waiter timed out on fence %llu\n", (unsigned long long)f);
            exit(1);
        }
        // After fence_wait returns, side_effect_cb MUST have already completed with happens-before!
        if (g_side_effect[f] != f * 0x9e3779b97f4a7c15ull) {
            fprintf(stderr, "FAIL: side effect missing after fence_wait(%llu)\n", (unsigned long long)f);
            exit(1);
        }
    }
}

int main(void) {
    uint32_t main_tid = plat_thread_id();
    PlatThread *gpu = plat_thread_new(gpu_worker, NULL, "fake_gpu");

    vk_sync_start();
    PlatThread *w1 = plat_thread_new(waiter_thread, (void *)(uintptr_t)17, "wait1");
    PlatThread *w2 = plat_thread_new(waiter_thread, (void *)(uintptr_t)29, "wait2");

    uint64_t total_gpu_parts = 0, total_gpu_ns = 0;
    for (uint64_t i = 1; i <= TOTAL_SUBS; i++) {
        uint64_t f = vk_sync_submit(NULL, 0);
        if (f != i) {
            fprintf(stderr, "FAIL: expected fence %llu got %llu\n", (unsigned long long)i, (unsigned long long)f);
            return 1;
        }
        if (i == 1024 && !vk_sync_fence_wait(512, 10000000000ull)) {
            fprintf(stderr, "FAIL: timed out waiting for fence 512 before timestamp ring wrap\n");
            return 1;
        }
        if ((i % 200) == 0 && perf_gpu_stats) {
            PerfGpu pg = {0};
            perf_gpu_stats(&pg);
            total_gpu_parts += pg.gpu_parts;
            total_gpu_ns += pg.gpu_ns;
        }
    }

    plat_thread_join(w1);
    plat_thread_join(w2);
    vk_sync_finish();

    PerfGpu final_pg = {0};
    if (perf_gpu_stats) {
        perf_gpu_stats(&final_pg);
        total_gpu_parts += final_pg.gpu_parts;
        total_gpu_ns += final_pg.gpu_ns;
    }

    // Test clean shutdown and restart (reset fake timeline to 0 so vk_sync_start must restore it to issued).
    vk_sync_shutdown();
    plat_mutex_lock(&g_gpu_mu);
    g_gpu_reached = 0;
    g_gpu_submitted = 0;
    plat_mutex_unlock(&g_gpu_mu);
    vk_sync_start();
    uint64_t recovered = 0;
    vkGetSemaphoreCounterValue(g_ctx.device, g_ctx.timeline, &recovered);
    if (recovered != TOTAL_SUBS) {
        fprintf(stderr, "FAIL: vk_sync_start did not restore timeline counter (%llu != %d)\n",
                (unsigned long long)recovered, TOTAL_SUBS);
        return 1;
    }
    uint64_t extra = vk_sync_submit(NULL, 0);
    if (extra != TOTAL_SUBS + 1) {
        fprintf(stderr, "FAIL: restart fence %llu != %d\n", (unsigned long long)extra, TOTAL_SUBS + 1);
        return 1;
    }
    vk_sync_shutdown();

    plat_mutex_lock(&g_gpu_mu);
    g_gpu_stop = 1;
    plat_cond_broadcast(&g_gpu_cv);
    plat_mutex_unlock(&g_gpu_mu);
    plat_thread_join(gpu);

    uint32_t cb_tid = __atomic_load_n(&g_cb_tid, __ATOMIC_ACQUIRE);
    uint64_t ts_resets = __atomic_load_n(&g_ts_resets, __ATOMIC_RELAXED);
    uint64_t ts_pair0 = __atomic_load_n(&g_ts_pair0_resets, __ATOMIC_RELAXED);
    if (!cb_tid || cb_tid == main_tid) {
        fprintf(stderr, "FAIL: completion callbacks did not run on completion_thread\n");
        return 1;
    }
    uint64_t last_cb = __atomic_load_n(&g_last_cb_fence, __ATOMIC_RELAXED);
    uint64_t last_col = __atomic_load_n(&g_last_collect_fence, __ATOMIC_RELAXED);
    if (__atomic_load_n(&g_order_errors, __ATOMIC_RELAXED) || last_cb != TOTAL_SUBS || last_col != TOTAL_SUBS) {
        fprintf(stderr, "FAIL: callback/collect ordering error (errors=%d last_cb=%llu last_col=%llu)\n",
                (int)__atomic_load_n(&g_order_errors, __ATOMIC_RELAXED),
                (unsigned long long)last_cb, (unsigned long long)last_col);
        return 1;
    }
    if (!__atomic_load_n(&g_collect_calls, __ATOMIC_RELAXED)) {
        fprintf(stderr, "FAIL: vk_mem_collect never ran\n");
        return 1;
    }
    if (!final_pg.have_gpu || total_gpu_parts <= 1024 || total_gpu_ns == 0 || ts_resets <= 1024 || ts_pair0 < 2) {
        fprintf(stderr, "FAIL: timestamp ring wrap/processing not verified (have_gpu=%d parts=%llu ns=%llu resets=%llu pair0=%llu)\n",
                final_pg.have_gpu, (unsigned long long)total_gpu_parts, (unsigned long long)total_gpu_ns,
                (unsigned long long)ts_resets, (unsigned long long)ts_pair0);
        return 1;
    }
    printf("ok vk_sync_mt subs=%d collects=%llu parts=%llu resets=%llu pair0=%llu\n", TOTAL_SUBS,
           (unsigned long long)__atomic_load_n(&g_collect_calls, __ATOMIC_RELAXED),
           (unsigned long long)total_gpu_parts, (unsigned long long)ts_resets, (unsigned long long)ts_pair0);
    return 0;
}
