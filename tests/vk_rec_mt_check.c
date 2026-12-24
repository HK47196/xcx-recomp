// Multithreaded concurrency test for runtime/vk_rec.c (SPSC command ring, wrap/padding, tail_copy payload lifetime,
// stalled-consumer backpressure, sleeping/wake_ev transitions, and repeated rec_begin/rec_end cycles).
// Links -lvulkan to satisfy unused switch entries in exec_packet() while invoking our own PFN_vkCmd* callbacks through
// rec_bool(), rec_vertex_input(), and rec_blend_enable() on the real rec_main() recorder thread.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "cfg.h"
#include "host.h"
#include "prof.h"
#include "vk.h"
#include "vk_rec.h"
#include "platform/platform.h"

// ---- minimal runtime stubs required by vk_rec.c and platform/linux.c ----------------------------------------------

VkCaps vk_caps = {0};   // amd = 0 so recorder defaults on
uint32_t rt_trace = 0;
volatile uint32_t prof_rec_tid = 0;

const char *cfg_get(const char *k) { (void)k; return NULL; }
int rt_knob(const char *name, const char *def) { (void)name; return def && def[0] == '1'; }
int rt_ab(void) { return 0; }
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}
void vk_crumb(VkCommandBuffer cb, int kind, uint64_t n) { (void)cb, (void)kind, (void)n; }

_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

// ---- recorder callback verification state -------------------------------------------------------------------------

static uint32_t g_prod_tid;
static uint32_t g_rec_tid;
static uint64_t g_expect_seq;
static uint64_t g_bool_seen;
static uint64_t g_vi_seen;
static uint64_t g_blend_seen;
static int g_stall_every;
static int g_errors;
static VkCommandBuffer g_expect_cb;

static void check_rec_thread(VkCommandBuffer cb) {
    uint32_t tid = plat_thread_id();
    if (!g_rec_tid) g_rec_tid = tid;
    if (tid != g_rec_tid || tid == g_prod_tid) g_errors++;
    if (cb != g_expect_cb) g_errors++;
}

static VKAPI_ATTR void VKAPI_CALL fake_set_bool(VkCommandBuffer cb, VkBool32 v) {
    check_rec_thread(cb);
    if ((uint64_t)v != (g_expect_seq & 0xffffffffu)) g_errors++;
    g_expect_seq++;
    g_bool_seen++;
    if (g_stall_every && (g_bool_seen % (uint64_t)g_stall_every) == 0) plat_sleep_ms(1);
}

static VKAPI_ATTR void VKAPI_CALL fake_vertex_input(VkCommandBuffer cb, uint32_t nb,
                                                    const VkVertexInputBindingDescription2EXT *b, uint32_t na,
                                                    const VkVertexInputAttributeDescription2EXT *a) {
    check_rec_thread(cb);
    uint32_t seq = (uint32_t)g_expect_seq;
    for (uint32_t i = 0; i < nb; i++) {
        if (b[i].binding != i || b[i].stride != seq + i * 17u) g_errors++;
    }
    for (uint32_t i = 0; i < na; i++) {
        if (a[i].location != i || a[i].offset != seq * 3u + i * 13u) g_errors++;
    }
    g_expect_seq++;
    g_vi_seen++;
}

static VKAPI_ATTR void VKAPI_CALL fake_blend_enable(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBool32 *v) {
    check_rec_thread(cb);
    uint32_t seq = (uint32_t)g_expect_seq;
    if (first != (seq & 7u)) g_errors++;
    for (uint32_t i = 0; i < n; i++) {
        if (v[i] != ((seq + i) & 1u)) g_errors++;
    }
    g_expect_seq++;
    g_blend_seen++;
}

int main(void) {
    g_prod_tid = plat_thread_id();
    VkCommandBuffer cb1 = (VkCommandBuffer)(uintptr_t)0x11110000u;
    VkCommandBuffer cb2 = (VkCommandBuffer)(uintptr_t)0x22220000u;

    // Phase 1: wrap RING_WORDS (16 MiB) > 2x with variable-size tail_copy packets, immediately clobbering stack
    // inputs on the producer side to prove tail_copy owns its payload cleanly.
    g_expect_cb = cb1;
    g_stall_every = 0;
    rec_begin(cb1);
    uint64_t seq = 0;
    // Each rec_vertex_input with 16 bindings (16*32=512 B) + 32 attrs (32*32=1024 B) is ~1584 B (~199 words).
    // 25,000 packets ~= 39 MiB -> wraps the 16 MiB ring > 2 times, exercising R_PAD and full-ring wait_space().
    for (int i = 0; i < 25000; i++) {
        VkVertexInputBindingDescription2EXT bindings[16];
        VkVertexInputAttributeDescription2EXT attrs[32];
        for (uint32_t k = 0; k < 16; k++)
            bindings[k] = (VkVertexInputBindingDescription2EXT){.binding = k, .stride = (uint32_t)seq + k * 17u};
        for (uint32_t k = 0; k < 32; k++)
            attrs[k] = (VkVertexInputAttributeDescription2EXT){.location = k, .offset = (uint32_t)seq * 3u + k * 13u};
        rec_vertex_input(fake_vertex_input, cb1, 16, bindings, 32, attrs);
        // Immediately poison stack buffers on producer thread.
        memset(bindings, 0xaa, sizeof bindings);
        memset(attrs, 0x55, sizeof attrs);
        seq++;

        VkBool32 blends[8];
        for (uint32_t k = 0; k < 8; k++) blends[k] = (VkBool32)((seq + k) & 1u);
        rec_blend_enable(fake_blend_enable, cb1, (uint32_t)(seq & 7u), 8, blends);
        memset(blends, 0x77, sizeof blends);
        seq++;
    }
    rec_end();

    // Phase 2: sleep/wakeup transitions + repeated rec_begin/rec_drain/rec_end across different command buffers +
    // consumer stalls.
    g_expect_cb = cb2;
    g_stall_every = 40;
    for (int cycle = 0; cycle < 6; cycle++) {
        // Let rec_main finish its 4096-pause spin and enter sleeping/plat_event_wait_ns.
        plat_sleep_ms(6);
        rec_begin(cb2);
        for (int i = 0; i < 120; i++) {
            rec_bool(fake_set_bool, cb2, (VkBool32)(seq & 0xffffffffu));
            seq++;
            if (i == 60) rec_drain();
        }
        rec_end();
    }

    if (g_errors) {
        fprintf(stderr, "FAIL: vk_rec_mt saw %d callback verification error(s)\n", g_errors);
        return 1;
    }
    if (!g_rec_tid || g_rec_tid == g_prod_tid) {
        fprintf(stderr, "FAIL: recorder thread did not execute callbacks (prod=%u rec=%u)\n", g_prod_tid, g_rec_tid);
        return 1;
    }
    if (g_expect_seq != seq) {
        fprintf(stderr, "FAIL: packet count mismatch got=%llu want=%llu\n",
                (unsigned long long)g_expect_seq, (unsigned long long)seq);
        return 1;
    }
    printf("ok vk_rec_mt prod=%u rec=%u packets=%llu (vi=%llu blend=%llu bool=%llu)\n",
           g_prod_tid, g_rec_tid, (unsigned long long)g_expect_seq,
           (unsigned long long)g_vi_seen, (unsigned long long)g_blend_seen, (unsigned long long)g_bool_seen);
    return 0;
}
