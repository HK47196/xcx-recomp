// Multithreaded concurrency test for runtime/vk_usnap.c: exercises arena free-list locking (free_lock),
// asynchronous completion retirement (arena_done via vk_completion_add), delayed/out-of-order arena return, live
// guest UBO mutations after vk_usnap_begin, vk_usnap_drop invalidation, and vk_usnap_shutdown cleanup.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "cfg.h"
#include "host.h"
#include "nvn_api.h"
#include "vk.h"
#include "platform/platform.h"

// ---- minimal stubs ------------------------------------------------------------------------------------------------

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}
int rt_knob(const char *name, const char *def) { (void)name; return def && def[0] == '1'; }
int rt_ab(void) { return 0; }
int cfg_int(const char *k) { return k && !strcmp(k, "XCX_BRIGHTNESS") ? 100 : 0; }
uint64_t kern_now_ns(void) { return plat_now_ns(); }
uint64_t vk_mvprev_step(int stage, int index, uint64_t size) { (void)stage, (void)index, (void)size; return 0; }
uint64_t vk_mem_gen(void) { return 1; }

_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static VkCtx g_ctx;
VkCtx *vk_ctx(void) { return &g_ctx; }

// ---- synthetic guest memory pool ----------------------------------------------------------------------------------

static uint8_t g_pool_mem[128 * 1024] __attribute__((aligned(4096)));
static pool_t g_pool;

int vk_mem_resolve(uint64_t addr, uint64_t len, VkMemSpan *out) {
    uint64_t base = (uint64_t)(uintptr_t)g_pool_mem;
    if (addr < base || addr + len > base + sizeof g_pool_mem) return 0;
    memset(out, 0, sizeof *out);
    out->pool = &g_pool;
    out->cls = VK_MCLS_HOST_CACHED;
    out->avail = base + sizeof g_pool_mem - addr;
    return 1;
}

// ---- fake VMA allocator tracking arena allocations & verifying no use-after-free / premature reuse ----------------

typedef struct FakeAlloc {
    void *mem;
    uint64_t size;
    volatile int32_t inflight;
    volatile int32_t destroyed;
} FakeAlloc;

static volatile int32_t g_vma_created;
static volatile int32_t g_vma_destroyed;
static volatile int32_t g_reuse_violations;

VkResult vmaCreateBuffer(VmaAllocator allocator, const VkBufferCreateInfo *bci, const VmaAllocationCreateInfo *aci,
                         VkBuffer *buf, VmaAllocation *alloc, VmaAllocationInfo *info) {
    (void)allocator, (void)aci;
    FakeAlloc *fa = calloc(1, sizeof *fa);
    if (!fa) return VK_ERROR_OUT_OF_HOST_MEMORY;
    fa->size = bci->size;
    fa->mem = malloc((size_t)bci->size);
    if (!fa->mem) { free(fa); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    __atomic_fetch_add(&g_vma_created, 1, __ATOMIC_RELAXED);
    *buf = (VkBuffer)(uintptr_t)fa;
    *alloc = (VmaAllocation)fa;
    if (info) {
        memset(info, 0, sizeof *info);
        info->pMappedData = fa->mem;
    }
    return VK_SUCCESS;
}

void vmaDestroyBuffer(VmaAllocator allocator, VkBuffer buf, VmaAllocation alloc) {
    (void)allocator, (void)buf;
    FakeAlloc *fa = (FakeAlloc *)alloc;
    if (!fa) return;
    if (__atomic_load_n(&fa->inflight, __ATOMIC_ACQUIRE)) __atomic_fetch_add(&g_reuse_violations, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&fa->destroyed, 1, __ATOMIC_RELEASE);
    free(fa->mem);
    free(fa);
    __atomic_fetch_add(&g_vma_destroyed, 1, __ATOMIC_RELAXED);
}

VkResult vmaFlushAllocation(VmaAllocator allocator, VmaAllocation alloc, VkDeviceSize off, VkDeviceSize size) {
    (void)allocator, (void)alloc, (void)off, (void)size;
    return VK_SUCCESS;
}

// ---- asynchronous completion thread driving arena_done callbacks --------------------------------------------------

typedef struct CompItem {
    uint64_t fence;
    void (*fn)(void *);
    void *arg;
    FakeAlloc *fa;
} CompItem;

static PlatMutex g_comp_mu = PLAT_MUTEX_INIT;
static PlatCond g_comp_cv = PLAT_COND_INIT;
static PlatCond g_comp_empty = PLAT_COND_INIT;
static CompItem g_comp_q[512];
static int g_comp_head, g_comp_tail, g_comp_n;
static int g_comp_stop;
static int g_comp_hold;
static FakeAlloc *g_pending_fa;
static volatile uint64_t g_done_fence;
static volatile uint32_t g_comp_tid;
static volatile uint64_t g_callbacks_ran;

uint64_t vk_sync_fence_done(void) { return __atomic_load_n(&g_done_fence, __ATOMIC_ACQUIRE); }

void vk_completion_add(uint64_t fence, void (*fn)(void *), void *arg) {
    FakeAlloc *fa = g_pending_fa;
    g_pending_fa = NULL;
    plat_mutex_lock(&g_comp_mu);
    while (g_comp_n == 512) plat_cond_wait(&g_comp_empty, &g_comp_mu);
    int idx = g_comp_tail;
    g_comp_tail = (g_comp_tail + 1) & 511;
    g_comp_q[idx] = (CompItem){fence, fn, arg, fa};
    g_comp_n++;
    plat_cond_broadcast(&g_comp_cv);
    plat_mutex_unlock(&g_comp_mu);
}

static void comp_worker(void *p) {
    (void)p;
    __atomic_store_n(&g_comp_tid, plat_thread_id(), __ATOMIC_RELEASE);
    plat_mutex_lock(&g_comp_mu);
    for (;;) {
        while ((!g_comp_stop && g_comp_n == 0) || (g_comp_hold && !g_comp_stop))
            plat_cond_wait(&g_comp_cv, &g_comp_mu);
        if (g_comp_stop && g_comp_n == 0) break;
        CompItem it = g_comp_q[g_comp_head];
        g_comp_head = (g_comp_head + 1) & 511;
        g_comp_n--;
        plat_cond_broadcast(&g_comp_empty);
        plat_mutex_unlock(&g_comp_mu);

        if ((it.fence & 7u) == 0) plat_sleep_ms(1);
        if (it.fa) __atomic_store_n(&it.fa->inflight, 0, __ATOMIC_RELEASE);
        it.fn(it.arg);
        __atomic_fetch_add(&g_callbacks_ran, 1, __ATOMIC_RELAXED);
        uint64_t prev = __atomic_load_n(&g_done_fence, __ATOMIC_RELAXED);
        if (it.fence > prev) __atomic_store_n(&g_done_fence, it.fence, __ATOMIC_RELEASE);

        plat_mutex_lock(&g_comp_mu);
    }
    plat_mutex_unlock(&g_comp_mu);
}

// ---- synthetic command record builder -----------------------------------------------------------------------------

typedef struct {
    op_hdr h;
    p_bind_buf b;
} UboOp;

typedef struct {
    op_hdr begin;
    UboOp ubos[4];
    op_hdr end;
} CmdBuf;

int main(void) {
    uint32_t main_tid = plat_thread_id();
    PlatThread *ct = plat_thread_new(comp_worker, NULL, "usnap_comp");

    CmdBuf cmd;
    memset(&cmd, 0, sizeof cmd);
    cmd.begin = (op_hdr){.op = OP_BEGIN, .size = sizeof(op_hdr)};
    for (int k = 0; k < 4; k++) {
        cmd.ubos[k].h = (op_hdr){.op = OP_BIND_UBO, .size = sizeof(UboOp)};
        cmd.ubos[k].b = (p_bind_buf){
            .stage = 0,
            .index = k,
            .addr = (uint64_t)(uintptr_t)(g_pool_mem + (size_t)k * 4096),
            .size = 1024,
        };
    }
    cmd.end = (op_hdr){.op = OP_END, .size = sizeof(op_hdr)};
    uint64_t handle = (uint64_t)(uintptr_t)&cmd;

    uint64_t last_drop_fence = 0;
    int inflight_exclusions = 0;
    int recovered_after_drop = 0;
    int held_drop_active = 0;
    int await_recovery = 0;
    for (uint64_t fence = 1; fence <= 120; fence++) {
        uint8_t tag = (uint8_t)(fence & 0xffu);
        for (int k = 0; k < 4; k++)
            memset(g_pool_mem + (size_t)k * 4096, (int)(tag + k), 1024);

        uint64_t done_before = vk_sync_fence_done();
        vk_usnap_begin(&handle, 1, fence);

        // Immediately overwrite live guest memory: snapshot must retain the pre-overwrite bytes.
        for (int k = 0; k < 4; k++)
            memset(g_pool_mem + (size_t)k * 4096, 0xee, 1024);

        FakeAlloc *cur_fa = NULL;
        // Slots 0..2 are never GPU-written and must always resolve with intact snapshotted bytes.
        // Slot 3 must be excluded while its dropped fence is held in flight and available again after completion.
        for (int k = 0; k < 4; k++) {
            uint64_t addr = (uint64_t)(uintptr_t)(g_pool_mem + (size_t)k * 4096);
            VkDescriptorBufferInfo bi;
            int found = vk_usnap_find(addr, 1024, 256, &bi);
            if (k == 0 && found) {
                cur_fa = (FakeAlloc *)(uintptr_t)bi.buffer;
                if (__atomic_exchange_n(&cur_fa->inflight, 1, __ATOMIC_ACQ_REL) != 0)
                    __atomic_fetch_add(&g_reuse_violations, 1, __ATOMIC_RELAXED);
                if (cur_fa->destroyed) __atomic_fetch_add(&g_reuse_violations, 1, __ATOMIC_RELAXED);
                g_pending_fa = cur_fa;
            }
            if (k == 3) {
                if (held_drop_active) {
                    if (found) {
                        fprintf(stderr, "FAIL: slot 3 was snapshotted while drop fence %llu was still held in flight\n",
                                (unsigned long long)last_drop_fence);
                        return 1;
                    }
                    inflight_exclusions++;
                    continue;
                }
                if (await_recovery) {
                    if (!found) {
                        fprintf(stderr, "FAIL: slot 3 stayed excluded after drop fence %llu completed (done=%llu)\n",
                                (unsigned long long)last_drop_fence, (unsigned long long)done_before);
                        return 1;
                    }
                    recovered_after_drop++;
                    await_recovery = 0;
                } else if (!found) {
                    if (last_drop_fence <= done_before) {
                        fprintf(stderr, "FAIL: slot 3 excluded after drop fence %llu already completed (done=%llu)\n",
                                (unsigned long long)last_drop_fence, (unsigned long long)done_before);
                        return 1;
                    }
                    inflight_exclusions++;
                    continue;
                }
            }
            if (!found) {
                fprintf(stderr, "FAIL: vk_usnap_find missed slot %d at fence %llu\n", k, (unsigned long long)fence);
                return 1;
            }
            const uint8_t *bytes = vk_usnap_bytes(addr, 1024);
            if (!bytes || bytes[0] != (uint8_t)(tag + k) || bytes[1023] != (uint8_t)(tag + k)) {
                fprintf(stderr, "FAIL: snapshot byte mismatch slot %d at fence %llu\n", k, (unsigned long long)fence);
                return 1;
            }
        }

        // Deterministic drop + held completion check every 20 fences: hold completion so the next fence MUST exclude
        // slot 3, then release and drain completion so the following fence MUST recover slot 3 and recycle arenas.
        if (held_drop_active) {
            vk_usnap_end(fence);
            plat_mutex_lock(&g_comp_mu);
            g_comp_hold = 0;
            plat_cond_broadcast(&g_comp_cv);
            plat_mutex_unlock(&g_comp_mu);
            while (vk_sync_fence_done() < fence) plat_yield();
            held_drop_active = 0;
            await_recovery = 1;
            continue;
        }
        if ((fence % 20) == 10) {
            plat_mutex_lock(&g_comp_mu);
            g_comp_hold = 1;
            plat_mutex_unlock(&g_comp_mu);
            uint64_t addr3 = (uint64_t)(uintptr_t)(g_pool_mem + 3 * 4096);
            vk_usnap_drop(addr3, 1024);
            last_drop_fence = fence;
            if (vk_usnap_bytes(addr3, 1024) != NULL) {
                fprintf(stderr, "FAIL: vk_usnap_drop did not drop slot 3\n");
                return 1;
            }
            held_drop_active = 1;
        }

        vk_usnap_end(fence);
        // Periodically wait for completion so returned arenas are actually recycled by arena_get().
        if (!held_drop_active && (fence % 15) == 0) {
            while (vk_sync_fence_done() < fence) plat_yield();
        }
    }

    // Drain completion thread before vk_usnap_shutdown().
    plat_mutex_lock(&g_comp_mu);
    g_comp_stop = 1;
    plat_cond_broadcast(&g_comp_cv);
    plat_mutex_unlock(&g_comp_mu);
    plat_thread_join(ct);

    vk_usnap_shutdown();

    uint32_t comp_tid = __atomic_load_n(&g_comp_tid, __ATOMIC_ACQUIRE);
    int32_t created = __atomic_load_n(&g_vma_created, __ATOMIC_RELAXED);
    int32_t destroyed = __atomic_load_n(&g_vma_destroyed, __ATOMIC_RELAXED);
    uint64_t cbs = __atomic_load_n(&g_callbacks_ran, __ATOMIC_RELAXED);
    if (!comp_tid || comp_tid == main_tid) {
        fprintf(stderr, "FAIL: completion worker did not run on separate thread\n");
        return 1;
    }
    if (created <= 0 || created != destroyed) {
        fprintf(stderr, "FAIL: VMA arena leak/mismatch created=%d destroyed=%d\n", (int)created, (int)destroyed);
        return 1;
    }
    if ((uint64_t)created >= cbs) {
        fprintf(stderr, "FAIL: arenas were never recycled (created=%d callbacks=%llu)\n",
                (int)created, (unsigned long long)cbs);
        return 1;
    }
    if (inflight_exclusions < 5 || recovered_after_drop < 5) {
        fprintf(stderr, "FAIL: drop exclusion/recovery not exercised (excl=%d recov=%d)\n",
                inflight_exclusions, recovered_after_drop);
        return 1;
    }
    if (__atomic_load_n(&g_reuse_violations, __ATOMIC_RELAXED)) {
        fprintf(stderr, "FAIL: premature arena reuse or destroy while inflight\n");
        return 1;
    }
    printf("ok vk_usnap_mt created=%d destroyed=%d callbacks=%llu excl=%d recov=%d\n", (int)created, (int)destroyed,
           (unsigned long long)cbs, inflight_exclusions, recovered_after_drop);
    return 0;
}
