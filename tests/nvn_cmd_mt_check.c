// Multithreaded concurrency test for runtime/nvn_api_cmd.c recording copies, deferred binds,
// cloning, zombie reclamation, pin tables, and copy_lock shared/exclusive contention.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "host.h"
#include "nvn_api.h"
#include "platform/platform.h"

void nvn_called(uint8_t *seen, const char *name) {
    (void)name;
    __atomic_store_n(seen, 1, __ATOMIC_RELAXED);
}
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
uint64_t rt_call(Cpu *c, uint64_t addr, int nargs, ...) {
    (void)c, (void)addr, (void)nargs;
    return 0;
}
int kern_core_away(void) { return 0; }
void kern_core_back(int *away) { (void)away; }
uint64_t appendage_glyph_handle(const Cpu *c, uint64_t original) {
    (void)c;
    return original;
}
uint32_t rt_trace = 0;

static uint64_t g_replayed;
uint64_t gfx_replayed_submits(void) { return __atomic_load_n(&g_replayed, __ATOMIC_ACQUIRE); }

void nvnp_nvnCommandBufferInitialize(Cpu *c);
void nvnp_nvnCommandBufferFinalize(Cpu *c);
void nvnp_nvnCommandBufferAddCommandMemory(Cpu *c);
void nvnp_nvnCommandBufferAddControlMemory(Cpu *c);
void nvnp_nvnCommandBufferBeginRecording(Cpu *c);
void nvnp_nvnCommandBufferEndRecording(Cpu *c);
void nvnp_nvnCommandBufferCallCommands(Cpu *c);
void nvnp_nvnCommandBufferBindTexturesDeferred(Cpu *c);
void nvnp_nvnCommandBufferClearColor(Cpu *c);
void nvnp_nvnCommandBufferSetCommandMemoryCallbackEnabled(Cpu *c);

static void call_cmd_init(NVNcommandBuffer *cb) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    c.x[1] = 0x1000;
    nvnp_nvnCommandBufferInitialize(&c);
}
static void call_cmd_fini(NVNcommandBuffer *cb) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    nvnp_nvnCommandBufferFinalize(&c);
}
static void call_add_cmd_mem(NVNcommandBuffer *cb, pool_t *pool, size_t sz) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    c.x[1] = (uintptr_t)pool;
    c.x[2] = 0;
    c.x[3] = sz;
    nvnp_nvnCommandBufferAddCommandMemory(&c);
}
static void call_add_ctl_mem(NVNcommandBuffer *cb, void *ctl, size_t sz) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    c.x[1] = (uintptr_t)ctl;
    c.x[2] = sz;
    nvnp_nvnCommandBufferAddControlMemory(&c);
}
static void call_begin(NVNcommandBuffer *cb) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    nvnp_nvnCommandBufferBeginRecording(&c);
}
static uint64_t call_end(NVNcommandBuffer *cb) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    nvnp_nvnCommandBufferEndRecording(&c);
    return c.x[0];
}
static void call_bind_tex_def(NVNcommandBuffer *cb, int stage, int first, int n, const uint64_t *h) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    c.x[1] = (uint64_t)stage;
    c.x[2] = (uint64_t)first;
    c.x[3] = (uint64_t)n;
    c.x[4] = (uintptr_t)h;
    nvnp_nvnCommandBufferBindTexturesDeferred(&c);
}
static void call_call_cmds(NVNcommandBuffer *cb, int n, const uint64_t *h) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    c.x[1] = (uint64_t)n;
    c.x[2] = (uintptr_t)h;
    nvnp_nvnCommandBufferCallCommands(&c);
}
static void call_cb_enable(NVNcommandBuffer *cb, int en) {
    Cpu c = {0};
    c.x[0] = (uintptr_t)cb;
    c.x[1] = (uint64_t)en;
    nvnp_nvnCommandBufferSetCommandMemoryCallbackEnabled(&c);
}

#define QCAP 4096
typedef struct {
    uint64_t submit_no;
    uint64_t handle;
    uint64_t exp_h[2];
} QItem;

static PlatMutex g_submit_lock = PLAT_MUTEX_INIT;
static PlatMutex g_q_lock = PLAT_MUTEX_INIT;
static PlatCond g_q_nonempty = PLAT_COND_INIT;
static PlatCond g_q_nonfull = PLAT_COND_INIT;
static QItem g_q[QCAP];
static uint32_t g_q_head, g_q_tail, g_q_count;
static int g_submitters_done;

static uint64_t g_submitted;
static uint64_t g_replayed_ops;
static uint64_t g_replayed_count;
static uint64_t g_live_checks;
static uint64_t g_ctl_pins;
static volatile int32_t g_churn_stop;
static uint64_t g_shared_handle;

static void q_push(uint64_t submit_no, uint64_t handle, uint64_t h0, uint64_t h1) {
    plat_mutex_lock(&g_q_lock);
    while (g_q_count == QCAP) plat_cond_wait(&g_q_nonfull, &g_q_lock);
    g_q[g_q_tail] = (QItem){submit_no, handle, {h0, h1}};
    g_q_tail = (g_q_tail + 1) % QCAP;
    g_q_count++;
    plat_cond_signal(&g_q_nonempty);
    plat_mutex_unlock(&g_q_lock);
}

static int q_pop(QItem *out) {
    plat_mutex_lock(&g_q_lock);
    while (!g_q_count && !g_submitters_done) plat_cond_wait(&g_q_nonempty, &g_q_lock);
    if (!g_q_count) {
        plat_mutex_unlock(&g_q_lock);
        return 0;
    }
    *out = g_q[g_q_head];
    g_q_head = (g_q_head + 1) % QCAP;
    g_q_count--;
    plat_cond_signal(&g_q_nonfull);
    plat_mutex_unlock(&g_q_lock);
    return 1;
}

static void submitter_fn(void *arg) {
    int tid = (int)(intptr_t)arg;
    NVNcommandBuffer cb;
    uint8_t cmd_mem[4096];
    uint8_t ctl_mem[65536];
    pool_t pool = {.magic = NVN_POOL_MAGIC, .mem = cmd_mem, .size = sizeof cmd_mem};
    uint64_t tex_src[4];

    call_cmd_init(&cb);
    call_add_cmd_mem(&cb, &pool, sizeof cmd_mem);
    call_add_ctl_mem(&cb, ctl_mem, sizeof ctl_mem);

    const int iters = 3800; // 2 threads * 3800 = 7600 >= 7400 (hits now % 7200 == 0 log path)
    uint64_t prev_h = 0;
    for (int i = 0; i < iters; i++) {
        tex_src[0] = ((uint64_t)tid << 32) | (uint64_t)(i + 1);
        tex_src[1] = tex_src[0] ^ 0x55aaull;

        uint64_t h;
        if (i > 0 && (i % 3 == 0) && prev_h) {
            // Re-submit prev_h while it may still be queued in replay: triggers cloning + zombie_add(cl).
            h = prev_h;
        } else {
            call_begin(&cb);
            call_bind_tex_def(&cb, 1, 0, 2, tex_src);
            h = call_end(&cb);
            prev_h = h;
            if (tid == 0 && (i & 31) == 0) __atomic_store_n(&g_shared_handle, h, __ATOMIC_RELEASE);
        }

        uint64_t out_h = 0;
        plat_mutex_lock(&g_submit_lock);
        nvn_submit_prepare_async(&h, &out_h, 1);
        uint64_t sno = nvn_submit_count();
        q_push(sno, out_h, tex_src[0], tex_src[1]);
        plat_mutex_unlock(&g_submit_lock);
        __atomic_fetch_add(&g_submitted, 1, __ATOMIC_RELAXED);

        // Mutate the deferred source array immediately after submit returns (game behavior).
        tex_src[0] ^= 0xffffffffull;
        tex_src[1] ^= 0x12345678ull;

        // Periodically recycle control memory while previous handle may still sit in replay queue.
        if ((i % 64) == 63) {
            if (tid == 0) __atomic_store_n(&g_shared_handle, 0, __ATOMIC_RELEASE);
            call_add_ctl_mem(&cb, ctl_mem, sizeof ctl_mem);
            prev_h = 0;
        }
    }

    call_add_ctl_mem(&cb, ctl_mem, sizeof ctl_mem);
    call_cmd_fini(&cb);
}

static void replay_fn(void *arg) {
    (void)arg;
    QItem it;
    uint64_t ops = 0, cnt = 0;
    while (q_pop(&it)) {
        const op_hdr *op = nvn_op_first(it.handle);
        if (op->op != OP_BEGIN) rt_fatal("expected OP_BEGIN, got %u", op->op);
        int saw_end = 0, saw_bind = 0;
        for (int guard = 0; guard < 128; guard++) {
            ops++;
            if (op->op == OP_BIND_TEX) {
                const p_bind_handles *b = nvn_op_payload(op);
                if (b->n != 2 || b->h[0] != it.exp_h[0] || b->h[1] != it.exp_h[1]) {
                    rt_fatal("deferred bind mismatch on submit %llu: n=%d got (%#llx, %#llx) exp (%#llx, %#llx)",
                             (unsigned long long)it.submit_no, b->n,
                             (unsigned long long)(b->n > 0 ? b->h[0] : 0),
                             (unsigned long long)(b->n > 1 ? b->h[1] : 0),
                             (unsigned long long)it.exp_h[0], (unsigned long long)it.exp_h[1]);
                }
                saw_bind++;
            } else if (op->op == OP_END) {
                saw_end = 1;
                break;
            }
            op = nvn_op_next(op);
        }
        if (!saw_end || saw_bind != 1)
            rt_fatal("invalid op stream in replayed handle (saw_end=%d saw_bind=%d)", saw_end, saw_bind);
        cnt++;
        // Advance g_replayed monotonically (handles may be popped in submission order under g_submit_lock).
        uint64_t cur = __atomic_load_n(&g_replayed, __ATOMIC_RELAXED);
        if (it.submit_no > cur) __atomic_store_n(&g_replayed, it.submit_no, __ATOMIC_RELEASE);
        // Occasionally yield so submitters run ahead and exercise cloning/zombies.
        if ((cnt & 15) == 0) plat_sleep_ms(0);
    }
    __atomic_fetch_add(&g_replayed_ops, ops, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_replayed_count, cnt, __ATOMIC_RELAXED);
}

static void churn_fn(void *arg) {
    (void)arg;
    NVNcommandBuffer cb1, cb2;
    uint8_t cmd_mem[4096];
    uint8_t ctl_mem[65536];
    pool_t pool = {.magic = NVN_POOL_MAGIC, .mem = cmd_mem, .size = sizeof cmd_mem};
    uint64_t dummy_h[2] = {0x11, 0x22};
    uint8_t ctl_blob[0x880];
    prog_t prog = {.magic = NVN_PROG_MAGIC, .nstage = 1};
    uint64_t local_live = 0, local_pins = 0;

    call_cmd_init(&cb1);
    call_cmd_init(&cb2);
    call_add_cmd_mem(&cb1, &pool, sizeof cmd_mem);
    call_add_ctl_mem(&cb1, ctl_mem, sizeof ctl_mem);
    call_add_cmd_mem(&cb2, &pool, sizeof cmd_mem);
    call_add_ctl_mem(&cb2, ctl_mem, sizeof ctl_mem);

    int iter = 0;
    while (!__atomic_load_n(&g_churn_stop, __ATOMIC_ACQUIRE)) {
        call_cb_enable(&cb1, iter & 1);
        call_begin(&cb1);
        call_bind_tex_def(&cb1, 0, 0, 2, dummy_h);
        uint64_t h1 = call_end(&cb1);

        if (nvn_handle_live(h1) && nvn_handle_bytes(h1) > 16) local_live++;
        call_begin(&cb2);
        call_call_cmds(&cb2, 1, &h1);
        uint64_t h2 = call_end(&cb2);
        if (nvn_handle_live(h2)) local_live++;

        // Deduplicated shader control pins & program pins
        memset(ctl_blob, iter & 0x0f, sizeof ctl_blob);
        if (nvn_pin_shader_control(ctl_blob)) local_pins++;
        if ((iter & 63) == 0) {
            const prog_t *pp = nvn_pin_program(&prog);
            (void)pp;
        }
        if ((iter & 31) == 31) call_add_ctl_mem(&cb1, ctl_mem, sizeof ctl_mem);
        iter++;
    }
    call_add_ctl_mem(&cb1, ctl_mem, sizeof ctl_mem);
    call_cmd_fini(&cb1);
    call_cmd_fini(&cb2);
    __atomic_fetch_add(&g_live_checks, local_live, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_ctl_pins, local_pins, __ATOMIC_RELAXED);
}

int main(void) {
    PlatThread *rep = plat_thread_new(replay_fn, NULL, "nvn_replay");
    PlatThread *ch = plat_thread_new(churn_fn, NULL, "nvn_churn");
    PlatThread *s0 = plat_thread_new(submitter_fn, (void *)(intptr_t)0, "nvn_sub0");
    PlatThread *s1 = plat_thread_new(submitter_fn, (void *)(intptr_t)1, "nvn_sub1");

    plat_thread_join(s0);
    plat_thread_join(s1);
    plat_mutex_lock(&g_q_lock);
    g_submitters_done = 1;
    plat_cond_broadcast(&g_q_nonempty);
    plat_mutex_unlock(&g_q_lock);
    plat_thread_join(rep);
    __atomic_store_n(&g_churn_stop, 1, __ATOMIC_RELEASE);
    plat_thread_join(ch);

    uint64_t submits = nvn_submit_count();
    uint64_t submitted = __atomic_load_n(&g_submitted, __ATOMIC_RELAXED);
    uint64_t replayed = __atomic_load_n(&g_replayed_count, __ATOMIC_RELAXED);
    uint64_t ops = __atomic_load_n(&g_replayed_ops, __ATOMIC_RELAXED);
    uint64_t live = __atomic_load_n(&g_live_checks, __ATOMIC_RELAXED);
    uint64_t ctl_pins = __atomic_load_n(&g_ctl_pins, __ATOMIC_RELAXED);
    uint64_t progs = 0;
    uint32_t ctls = 0;
    nvn_program_pin_stats(&progs, &ctls);

    if (submits < 7400 || replayed != submitted || ops == 0 || live == 0 || ctl_pins == 0 || progs == 0 || ctls == 0) {
        fprintf(stderr,
                "FAIL: submits=%llu submitted=%llu replayed=%llu ops=%llu live=%llu ctl_pins=%llu progs=%llu ctls=%u\n",
                (unsigned long long)submits, (unsigned long long)submitted, (unsigned long long)replayed,
                (unsigned long long)ops, (unsigned long long)live, (unsigned long long)ctl_pins,
                (unsigned long long)progs, (unsigned)ctls);
        return 1;
    }
    printf("ok nvn_cmd_mt: submits=%llu replayed=%llu ops=%llu live=%llu ctl_pins=%llu progs=%llu ctls=%u\n",
           (unsigned long long)submits, (unsigned long long)replayed, (unsigned long long)ops,
           (unsigned long long)live, (unsigned long long)ctl_pins, (unsigned long long)progs, (unsigned)ctls);
    return 0;
}
