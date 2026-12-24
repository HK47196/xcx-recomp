// Multithreaded concurrency test for runtime/vk_headroom.c: real headroom_main worker thread + concurrent foreground
// allocator threads invoking VmaDeviceMemoryCallbacks::pfnAllocate + budget pressure + vk_headroom_stop().
// Note: under TSan this reproduces the known non-atomic H.tid/H.other reads in runtime/vk_headroom.c until fixed;
// uninstrumented it validates callback wakeup, block creation, anchor replacement, and stop behavior.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "cfg.h"
#include "host.h"
#include "vk.h"
#include "platform/platform.h"

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}
const char *cfg_get(const char *k) { (void)k; return NULL; }
int cfg_int(const char *k) { (void)k; return 0; }

static VkCtx g_ctx;
VkCtx *vk_ctx(void) { return &g_ctx; }

static const VmaDeviceMemoryCallbacks *g_cb;
static volatile int32_t g_budget_tight;
static volatile int32_t g_worker_allocs;
static volatile int32_t g_worker_frees;
static volatile int32_t g_live_anchors;
static volatile int32_t g_stop_fg;

void vmaGetHeapBudgets(VmaAllocator a, VmaBudget *out) {
    (void)a;
    memset(out, 0, sizeof(VmaBudget) * VK_MAX_MEMORY_HEAPS);
    out[0].budget = 4ull << 30;
    out[0].usage = __atomic_load_n(&g_budget_tight, __ATOMIC_ACQUIRE) ? (3900ull << 20) : (512ull << 20);
}

VkResult vmaAllocateMemory(VmaAllocator a, const VkMemoryRequirements *req, const VmaAllocationCreateInfo *ai,
                           VmaAllocation *out, VmaAllocationInfo *info) {
    (void)ai;
    uint32_t type = req->memoryTypeBits ? (uint32_t)__builtin_ctz(req->memoryTypeBits) : 0;
    int32_t n = __atomic_fetch_add(&g_worker_allocs, 1, __ATOMIC_RELAXED) + 1;
    // Simulate VMA creating a new VkDeviceMemory block on odd calls (firing pfnAllocate on the worker thread).
    if ((n & 1) && g_cb && g_cb->pfnAllocate)
        g_cb->pfnAllocate(a, type, (VkDeviceMemory)(uintptr_t)(0x5000u + (uint32_t)n), req->size * 2, NULL);
    void *tok = malloc(16);
    if (!tok) return VK_ERROR_OUT_OF_HOST_MEMORY;
    __atomic_fetch_add(&g_live_anchors, 1, __ATOMIC_RELAXED);
    *out = (VmaAllocation)tok;
    if (info) memset(info, 0, sizeof *info);
    return VK_SUCCESS;
}

void vmaFreeMemory(VmaAllocator a, VmaAllocation alloc) {
    (void)a;
    if (!alloc) return;
    __atomic_fetch_add(&g_worker_frees, 1, __ATOMIC_RELAXED);
    __atomic_fetch_sub(&g_live_anchors, 1, __ATOMIC_RELAXED);
    free(alloc);
}

static void fg_allocator(void *arg) {
    uint32_t type = (uint32_t)(uintptr_t)arg;
    for (int i = 0; i < 40 && !__atomic_load_n(&g_stop_fg, __ATOMIC_ACQUIRE); i++) {
        g_cb->pfnAllocate(g_ctx.vma, type, (VkDeviceMemory)(uintptr_t)(0x1000u + (uint32_t)i), 64ull << 20, NULL);
        plat_sleep_ms(1);
    }
}

int main(void) {
    memset(&g_ctx, 0, sizeof g_ctx);
    g_ctx.vma = (VmaAllocator)(uintptr_t)0x9001u;
    g_ctx.heap_block = 256ull << 20;
    g_ctx.mem_props.memoryHeapCount = 1;
    g_ctx.mem_props.memoryHeaps[0].size = 4ull << 30;
    g_ctx.mem_props.memoryTypeCount = 2;
    g_ctx.mem_props.memoryTypes[0].heapIndex = 0;
    g_ctx.mem_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    g_ctx.mem_props.memoryTypes[1].heapIndex = 0;
    g_ctx.mem_props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;

    g_cb = vk_headroom_callbacks();
    if (!g_cb || !g_cb->pfnAllocate) {
        fprintf(stderr, "FAIL: vk_headroom_callbacks returned NULL\n");
        return 1;
    }
    vk_headroom_start();

    PlatThread *t0 = plat_thread_new(fg_allocator, (void *)(uintptr_t)0, "fg_alloc0");
    PlatThread *t1 = plat_thread_new(fg_allocator, (void *)(uintptr_t)1, "fg_alloc1");
    plat_sleep_ms(25);
    __atomic_store_n(&g_budget_tight, 1, __ATOMIC_RELEASE);
    plat_sleep_ms(10);
    __atomic_store_n(&g_budget_tight, 0, __ATOMIC_RELEASE);
    plat_thread_join(t0);
    plat_thread_join(t1);
    __atomic_store_n(&g_stop_fg, 1, __ATOMIC_RELEASE);

    vk_headroom_stop();
    // Allow detached worker to observe stop and exit cleanly before process exit.
    plat_sleep_ms(10);

    int32_t allocs = __atomic_load_n(&g_worker_allocs, __ATOMIC_RELAXED);
    int32_t frees = __atomic_load_n(&g_worker_frees, __ATOMIC_RELAXED);
    int32_t live = __atomic_load_n(&g_live_anchors, __ATOMIC_RELAXED);
    if (allocs == 0 || live != 0) {
        fprintf(stderr, "FAIL: headroom worker allocs=%d frees=%d live=%d\n", (int)allocs, (int)frees, (int)live);
        return 1;
    }
    printf("ok vk_headroom_mt allocs=%d frees=%d\n", (int)allocs, (int)frees);
    return 0;
}
