// Multithreaded concurrency test for runtime/vk_texture.c descriptor slot registration and lock-free reads.
// Stresses concurrent vk_texture_register() (including slot-array growth across 1024 -> 4096 and repeated
// re-registration at shared addresses) alongside lock-free vk_texture_slot_token() and vk_texture_slots_gen() readers.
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
_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static volatile int32_t g_stop;
static volatile int32_t g_readers_saw_nz;
static volatile uint64_t g_reads;
static volatile uint64_t g_nonzero_tokens;
static volatile uint64_t g_gen_sum;
static uint8_t g_fake_storage[4096][64];

static void writer_fn(void *arg) {
    int id_base = (int)(intptr_t)arg;
    tex_t t;
    memset(&t, 0, sizeof t);
    t.d.width = 64;
    t.d.height = 64;
    t.d.depth = 1;
    t.d.levels = 1;
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 2048; i++) {
            int slot = id_base + i;
            t.mem = g_fake_storage[(slot + round * 17) & 4095];
            t.serial = (uint64_t)(round * 4096 + slot + 1);
            vk_texture_register(slot, &t, NULL);
        }
        // Before the final round, wait (bounded) until both readers have observed at least one non-zero token
        // so concurrent registration and lock-free reads always overlap under CPU contention.
        if (round == 1) {
            uint64_t deadline = plat_now_ns() + 2000000000ull;
            while (__atomic_load_n(&g_readers_saw_nz, __ATOMIC_ACQUIRE) < 2 && plat_now_ns() < deadline)
                plat_yield();
        }
    }
}

static void reader_fn(void *arg) {
    int stride = (int)(intptr_t)arg;
    uint64_t local_reads = 0, local_nz = 0, local_gen = 0;
    int signaled = 0;
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 4096; i += stride) {
            uint64_t tok = vk_texture_slot_token(i);
            if (tok) {
                local_nz++;
                if (!signaled) {
                    signaled = 1;
                    __atomic_fetch_add(&g_readers_saw_nz, 1, __ATOMIC_RELEASE);
                }
            }
            local_gen += vk_texture_slots_gen();
            local_reads++;
        }
    }
    __atomic_fetch_add(&g_reads, local_reads, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_nonzero_tokens, local_nz, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_gen_sum, local_gen, __ATOMIC_RELAXED);
}

int main(void) {
    uint32_t gen_start = vk_texture_slots_gen();

    PlatThread *r1 = plat_thread_new(reader_fn, (void *)(intptr_t)1, "tex_rd1");
    PlatThread *r2 = plat_thread_new(reader_fn, (void *)(intptr_t)3, "tex_rd2");
    PlatThread *w1 = plat_thread_new(writer_fn, (void *)(intptr_t)0, "tex_wr1");
    PlatThread *w2 = plat_thread_new(writer_fn, (void *)(intptr_t)2048, "tex_wr2");

    plat_thread_join(w1);
    plat_thread_join(w2);
    uint64_t deadline = plat_now_ns() + 2000000000ull;
    while (__atomic_load_n(&g_readers_saw_nz, __ATOMIC_ACQUIRE) < 2 && plat_now_ns() < deadline)
        plat_sleep_ms(1);
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    plat_thread_join(r1);
    plat_thread_join(r2);

    uint32_t gen_after = vk_texture_slots_gen();
    uint32_t expected_bumps = 2u * 3u * 2048u;
    if ((uint32_t)(gen_after - gen_start) < expected_bumps) {
        fprintf(stderr, "FAIL: slots_gen advanced by %u, expected >= %u\n",
                (unsigned)(gen_after - gen_start), (unsigned)expected_bumps);
        return 1;
    }

    uint64_t reads = __atomic_load_n(&g_reads, __ATOMIC_RELAXED);
    uint64_t nz = __atomic_load_n(&g_nonzero_tokens, __ATOMIC_RELAXED);
    // Final sanity check: every slot [0, 4096) has a nonzero token after writers finish.
    for (int i = 0; i < 4096; i++) {
        if (!vk_texture_slot_token(i)) {
            fprintf(stderr, "FAIL: slot %d has zero token after registration\n", i);
            return 1;
        }
    }
    // Controlled re-registration must bump both slots_gen and the slot's token.
    uint64_t tok_before = vk_texture_slot_token(42);
    tex_t t;
    memset(&t, 0, sizeof t);
    t.d.width = 64;
    t.d.height = 64;
    t.d.depth = 1;
    t.d.levels = 1;
    t.mem = g_fake_storage[99];
    t.serial = 999999;
    vk_texture_register(42, &t, NULL);
    uint32_t gen_rereg = vk_texture_slots_gen();
    uint64_t tok_after = vk_texture_slot_token(42);
    if (gen_rereg == gen_after || tok_after == 0 || tok_after == tok_before) {
        fprintf(stderr, "FAIL: re-registration did not advance slots_gen/token (gen %u->%u tok %llu->%llu)\n",
                gen_after, gen_rereg, (unsigned long long)tok_before, (unsigned long long)tok_after);
        return 1;
    }
    uint64_t gen_sum = __atomic_load_n(&g_gen_sum, __ATOMIC_RELAXED);
    if (reads == 0 || nz == 0 || gen_sum == 0) {
        fprintf(stderr, "FAIL: readers did not observe concurrent registrations (reads=%llu nz=%llu gen=%llu)\n",
                (unsigned long long)reads, (unsigned long long)nz, (unsigned long long)gen_sum);
        return 1;
    }
    printf("ok vk_texture_mt reads=%llu nonzero=%llu gen=%u->%u\n",
           (unsigned long long)reads, (unsigned long long)nz, gen_start, gen_rereg);
    return 0;
}
