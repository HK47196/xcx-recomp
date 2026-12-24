// Multithreaded concurrency test for runtime/vk_memory.c page-generation tracking (gen_lock shared/exclusive upgrade,
// vk_guest_written, vk_mem_gen_mark, and vk_mem_changed_snap).
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "host.h"
#include "vk.h"
#include "platform/platform.h"

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}
int mem_frozen(uint64_t addr) { (void)addr; return 0; }
// Return no OS write-watch dirty pages so every observed page change comes from explicit vk_guest_written() calls.
uint64_t mem_written_pages(uint64_t addr, uint64_t size, uint64_t *out, uint64_t max) {
    (void)addr, (void)size, (void)out, (void)max;
    return 0;
}
_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

// Synthetic addresses well within SNAP_REGIONS (RT_ADDRESS_LIMIT >> 21) and outside the GPU-only window.
static const uint64_t BASE_ADDR = 0x10000000ull;   // 256 MiB
static volatile int32_t g_stop;
static volatile int32_t g_readers_ready;
static volatile int32_t g_reader_passes;
static uint32_t g_start_gen;
static volatile uint64_t g_snap_calls;
static volatile uint64_t g_changed_seen;
static volatile uint64_t g_unchanged_seen;

static void writer_worker(void *arg) {
    uint64_t id = (uint64_t)(uintptr_t)arg;
    // Wait until readers have started so writes and snap queries overlap concurrently.
    while (__atomic_load_n(&g_readers_ready, __ATOMIC_ACQUIRE) < 2) plat_yield();
    for (int i = 0; i < 400; i++) {
        uint64_t addr = BASE_ADDR + (((uint64_t)i * 7u + id * 13u) & 63u) * 0x10000ull;
        vk_guest_written(addr, 0x2000);
        if ((i & 15) == 0) (void)vk_mem_gen_mark();
        if (i == 200) {
            while (__atomic_load_n(&g_reader_passes, __ATOMIC_ACQUIRE) < 2) plat_yield();
        }
    }
}

static void reader_pass(uint32_t tid_off, uint32_t since[16], uint32_t epoch,
                        uint64_t *calls, uint64_t *changes, uint64_t *unchanged) {
    for (int k = 0; k < 16; k++) {
        uint64_t addr = BASE_ADDR + (uint64_t)((k * 4 + (int)tid_off) & 63) * 0x10000ull;
        uint32_t now = 0;
        int r = vk_mem_changed_snap(addr, 0x2000, since[k], epoch, &now);
        if (r > 0) (*changes)++;
        else if (r == 0) (*unchanged)++;
        since[k] = now;
        (*calls)++;
    }
}

static void reader_worker(void *arg) {
    uint32_t tid_off = (uint32_t)(uintptr_t)arg;
    uint32_t since[16];
    for (int k = 0; k < 16; k++) since[k] = g_start_gen;
    uint64_t calls = 0, changes = 0, unchanged = 0;
    uint32_t epoch = 10 + tid_off;
    __atomic_fetch_add(&g_readers_ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        reader_pass(tid_off, since, epoch++, &calls, &changes, &unchanged);
        __atomic_fetch_add(&g_reader_passes, 1, __ATOMIC_RELEASE);
    }
    // Writers have joined before g_stop: one catch-up pass sees all remaining writes, and one quiescent pass
    // confirms every range returns unchanged once its per-range baseline has advanced.
    reader_pass(tid_off, since, epoch++, &calls, &changes, &unchanged);
    reader_pass(tid_off, since, epoch++, &calls, &changes, &unchanged);
    __atomic_fetch_add(&g_snap_calls, calls, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_changed_seen, changes, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_unchanged_seen, unchanged, __ATOMIC_RELAXED);
}

int main(void) {
    // Explicit control with zero OS write-watch hits: untouched page must report unchanged, vk_guest_written() must
    // flip it to changed for both vk_mem_changed and vk_mem_changed_snap, and a follow-up query with since=now must
    // report unchanged again.
    uint32_t g0 = vk_mem_gen_mark();
    uint32_t now = 0;
    int ch0 = vk_mem_changed_snap(BASE_ADDR, 0x1000, g0, 1, &now);
    if (ch0 != 0) {
        fprintf(stderr, "FAIL: untouched page reported changed=%d before vk_guest_written\n", ch0);
        return 1;
    }
    vk_guest_written(BASE_ADDR, 0x1000);
    uint32_t g1 = 0;
    int ch1 = vk_mem_changed_snap(BASE_ADDR, 0x1000, now, 2, &g1);
    if (ch1 != 1 || g1 <= now) {
        fprintf(stderr, "FAIL: expected vk_mem_changed_snap=1 after vk_guest_written (ch=%d now=%u g1=%u)\n",
                ch1, now, g1);
        return 1;
    }
    uint32_t g2 = 0;
    int ch2 = vk_mem_changed_snap(BASE_ADDR, 0x1000, g1, 3, &g2);
    if (ch2 != 0) {
        fprintf(stderr, "FAIL: expected unchanged=0 after advancing since (ch=%d)\n", ch2);
        return 1;
    }

    g_start_gen = vk_mem_gen_mark();
    PlatThread *r1 = plat_thread_new(reader_worker, (void *)(uintptr_t)0, "mem_rd1");
    PlatThread *r2 = plat_thread_new(reader_worker, (void *)(uintptr_t)1, "mem_rd2");
    PlatThread *w1 = plat_thread_new(writer_worker, (void *)(uintptr_t)0, "mem_wr1");
    PlatThread *w2 = plat_thread_new(writer_worker, (void *)(uintptr_t)1, "mem_wr2");

    plat_thread_join(w1);
    plat_thread_join(w2);
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    plat_thread_join(r1);
    plat_thread_join(r2);

    uint64_t calls = __atomic_load_n(&g_snap_calls, __ATOMIC_RELAXED);
    uint64_t changed = __atomic_load_n(&g_changed_seen, __ATOMIC_RELAXED);
    uint64_t unchanged = __atomic_load_n(&g_unchanged_seen, __ATOMIC_RELAXED);
    if (calls == 0 || changed == 0 || unchanged == 0) {
        fprintf(stderr, "FAIL: expected both changed and unchanged snap queries (calls=%llu changed=%llu unchanged=%llu)\n",
                (unsigned long long)calls, (unsigned long long)changed, (unsigned long long)unchanged);
        return 1;
    }
    printf("ok vk_mem_gen_mt calls=%llu changed=%llu unchanged=%llu\n",
           (unsigned long long)calls, (unsigned long long)changed, (unsigned long long)unchanged);
    return 0;
}
