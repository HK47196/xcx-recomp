// Positive and negative ThreadSanitizer self-tests for runtime/platform/linux.c and runtime/platform/common.c:
// PlatMutex (static zero-init, heap init/reuse, exclusive, shared, trylock success & failure), PlatRMutex, PlatOnce,
// PlatCond, and PlatEvent.
//
// Modes:
//   ok                    run every positive concurrency check (must exit 0 cleanly)
//   race_shared           force two successive shared-lock acquisitions via a relaxed atomic turn flag and write the
//                         same non-atomic variable; proves PlatMutex TSan annotations prevent false reader-to-reader
//                         synchronization from the internal futex atomics
//   deadlock              acquire two PlatMutex locks in A->B then B->A order; proves TSan deadlock detection tracks
//                         PlatMutex
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/platform.h"

// Minimal stubs required by runtime/platform/linux.c when linked standalone.
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}

// ---- positive controls --------------------------------------------------------------------------------------------

static PlatMutex g_static_mu = PLAT_MUTEX_INIT;
static uint64_t g_static_counter;
static int g_trylock_fail_seen;
static int g_tryread_fail_seen;

typedef struct {
    PlatMutex *mu;
    uint64_t *val;
    int iters;
} IncArg;

static void inc_worker(void *p) {
    IncArg *a = (IncArg *)p;
    for (int i = 0; i < a->iters; i++) {
        if ((i & 3) == 0 && plat_mutex_trylock(a->mu)) {
            (*a->val)++;
            plat_mutex_unlock(a->mu);
        } else {
            plat_mutex_lock(a->mu);
            (*a->val)++;
            plat_mutex_unlock(a->mu);
        }
    }
}

static void trylock_fail_worker(void *p) {
    PlatMutex *mu = (PlatMutex *)p;
    if (!plat_mutex_trylock(mu)) __atomic_store_n(&g_trylock_fail_seen, 1, __ATOMIC_RELEASE);
    else plat_mutex_unlock(mu);
    if (!plat_mutex_trylock_shared(mu)) __atomic_store_n(&g_tryread_fail_seen, 1, __ATOMIC_RELEASE);
    else plat_mutex_unlock_shared(mu);
}

static void test_mutex_positive(void) {
    // Static zero-initialized lock + concurrent exclusive & trylock paths.
    g_static_counter = 0;
    IncArg a = {&g_static_mu, &g_static_counter, 5000};
    PlatThread *t[4];
    for (int i = 0; i < 4; i++) t[i] = plat_thread_new(inc_worker, &a, "mu_inc");
    for (int i = 0; i < 4; i++) plat_thread_join(t[i]);
    if (g_static_counter != 20000) {
        fprintf(stderr, "FAIL: static mutex counter %llu != 20000\n", (unsigned long long)g_static_counter);
        exit(1);
    }

    // Exercise failed trylock + failed trylock_shared while held exclusively.
    g_trylock_fail_seen = 0;
    g_tryread_fail_seen = 0;
    plat_mutex_lock(&g_static_mu);
    PlatThread *tf = plat_thread_new(trylock_fail_worker, &g_static_mu, "mu_tryfail");
    plat_thread_join(tf);
    plat_mutex_unlock(&g_static_mu);
    if (!__atomic_load_n(&g_trylock_fail_seen, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&g_tryread_fail_seen, __ATOMIC_ACQUIRE)) {
        fprintf(stderr, "FAIL: expected failed trylock and trylock_shared\n");
        exit(1);
    }

    // Heap-allocated, plat_mutex_init()-initialized, freed and reallocated locks.
    for (int round = 0; round < 4; round++) {
        PlatMutex *hm = (PlatMutex *)malloc(sizeof *hm);
        plat_mutex_init(hm);
        uint64_t val = 0;
        IncArg ha = {hm, &val, 1000};
        PlatThread *h1 = plat_thread_new(inc_worker, &ha, "h1");
        PlatThread *h2 = plat_thread_new(inc_worker, &ha, "h2");
        plat_thread_join(h1);
        plat_thread_join(h2);
        if (val != 2000) {
            fprintf(stderr, "FAIL: heap mutex counter %llu != 2000\n", (unsigned long long)val);
            exit(1);
        }
        // Shared trylock succeeds when uncontended.
        if (!plat_mutex_trylock_shared(hm)) {
            fprintf(stderr, "FAIL: uncontended trylock_shared failed\n");
            exit(1);
        }
        plat_mutex_unlock_shared(hm);
        free(hm);
    }
}

// ---- PlatRMutex ---------------------------------------------------------------------------------------------------

static PlatRMutex g_rmu = PLAT_RMUTEX_INIT;
static uint64_t g_rcounter;

static void rmu_worker(void *p) {
    (void)p;
    for (int i = 0; i < 2000; i++) {
        plat_rmutex_lock(&g_rmu);
        plat_rmutex_lock(&g_rmu);
        g_rcounter++;
        plat_rmutex_unlock(&g_rmu);
        plat_rmutex_unlock(&g_rmu);
    }
}

static void test_rmutex_positive(void) {
    g_rcounter = 0;
    PlatThread *t[4];
    for (int i = 0; i < 4; i++) t[i] = plat_thread_new(rmu_worker, NULL, "rmu");
    for (int i = 0; i < 4; i++) plat_thread_join(t[i]);
    if (g_rcounter != 8000) {
        fprintf(stderr, "FAIL: rmutex counter %llu != 8000\n", (unsigned long long)g_rcounter);
        exit(1);
    }
}

// ---- PlatOnce -----------------------------------------------------------------------------------------------------

static PlatOnce g_once = PLAT_ONCE_INIT;
static int g_once_calls;
static uint64_t g_once_payload;

static void once_init_fn(void *arg) {
    (void)arg;
    g_once_calls++;
    g_once_payload = 0x123456789abcdef0ull;
}

static void once_worker(void *arg) {
    uint64_t *seen = (uint64_t *)arg;
    plat_once(&g_once, once_init_fn, NULL);
    *seen = g_once_payload;
}

static void test_once_positive(void) {
    uint64_t seen[8] = {0};
    PlatThread *t[8];
    for (int i = 0; i < 8; i++) t[i] = plat_thread_new(once_worker, &seen[i], "once");
    for (int i = 0; i < 8; i++) plat_thread_join(t[i]);
    if (g_once_calls != 1) {
        fprintf(stderr, "FAIL: plat_once ran %d times\n", g_once_calls);
        exit(1);
    }
    for (int i = 0; i < 8; i++) {
        if (seen[i] != 0x123456789abcdef0ull) {
            fprintf(stderr, "FAIL: once payload mismatch on thread %d\n", i);
            exit(1);
        }
    }
}

// ---- PlatCond & PlatEvent -----------------------------------------------------------------------------------------

static PlatMutex g_cv_mu = PLAT_MUTEX_INIT;
static PlatCond g_cv = PLAT_COND_INIT;
static int g_cv_ready;
static uint64_t g_cv_payload;

static void cv_producer(void *arg) {
    (void)arg;
    plat_mutex_lock(&g_cv_mu);
    g_cv_payload = 0xfeedfacecafebeefull;
    g_cv_ready = 1;
    plat_cond_broadcast(&g_cv);
    plat_mutex_unlock(&g_cv_mu);
}

static void test_cond_and_event_positive(void) {
    g_cv_ready = 0;
    g_cv_payload = 0;
    PlatThread *p = plat_thread_new(cv_producer, NULL, "cv_prod");
    plat_mutex_lock(&g_cv_mu);
    while (!g_cv_ready) plat_cond_wait(&g_cv, &g_cv_mu);
    uint64_t got = g_cv_payload;
    plat_mutex_unlock(&g_cv_mu);
    plat_thread_join(p);
    if (got != 0xfeedfacecafebeefull) {
        fprintf(stderr, "FAIL: cond payload mismatch\n");
        exit(1);
    }

    // Event handoff (auto-reset).
    typedef struct {
        PlatEvent ev;
        uint64_t payload;
    } EvBox;
    EvBox box;
    plat_event_init(&box.ev, 0, 0);
    box.payload = 0;

    // Inline worker via static pointer for C11 compatibility.
    static EvBox *s_box;
    s_box = &box;
    // Helper function defined below via file-scope prototype.
    extern void ev_producer(void *arg);
    PlatThread *ep = plat_thread_new(ev_producer, s_box, "ev_prod");
    if (!plat_event_wait_ns(&box.ev, 5000000000ull)) {
        fprintf(stderr, "FAIL: plat_event_wait_ns timed out\n");
        exit(1);
    }
    if (box.payload != 0xdeadbeef12345678ull) {
        fprintf(stderr, "FAIL: event payload mismatch\n");
        exit(1);
    }
    plat_thread_join(ep);
}

void ev_producer(void *arg) {
    struct {
        PlatEvent ev;
        uint64_t payload;
    } *box = arg;
    box->payload = 0xdeadbeef12345678ull;
    plat_event_set(&box->ev);
}

// ---- PlatFiber (including cross-thread fiber migration under TSan) ------------------------------------------------

typedef struct {
    PlatFiber *fiber;
    PlatFiber *ret_a;
    PlatFiber *ret_b;
    uint64_t val;
    int steps;
    uint32_t tid_a;
    uint32_t tid_b;
} FiberCtx;

static void fiber_migrate_entry(void *arg) {
    FiberCtx *c = (FiberCtx *)arg;
    uint64_t local = 0x1122334455667788ull;
    c->tid_a = plat_thread_id();
    c->val = 100;
    c->steps = 1;
    // Yield back to thread A; thread B resumes this same fiber on another OS thread.
    plat_fiber_switch(c->ret_a);
    c->tid_b = plat_thread_id();
    c->val += 23 + (local == 0x1122334455667788ull ? 1 : 0);
    c->steps++;
    plat_fiber_switch(c->ret_b);
}

static void fiber_thread_b(void *arg) {
    FiberCtx *c = (FiberCtx *)arg;
    c->ret_b = plat_fiber_self();
    plat_fiber_switch(c->fiber);
    plat_fiber_unself();
}

static void test_fiber_positive(void) {
    FiberCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.ret_a = plat_fiber_self();
    ctx.fiber = plat_fiber_new(65536, fiber_migrate_entry, &ctx);
    if (!ctx.fiber) {
        fprintf(stderr, "FAIL: plat_fiber_new returned NULL\n");
        exit(1);
    }
    plat_fiber_switch(ctx.fiber);
    if (ctx.steps != 1 || ctx.val != 100) {
        fprintf(stderr, "FAIL: fiber step 1 mismatch (steps=%d val=%llu)\n", ctx.steps, (unsigned long long)ctx.val);
        exit(1);
    }
    PlatThread *tb = plat_thread_new(fiber_thread_b, &ctx, "fib_b");
    plat_thread_join(tb);
    plat_fiber_free(ctx.fiber);
    plat_fiber_unself();
    if (ctx.steps != 2 || ctx.val != 124 || ctx.tid_a == 0 || ctx.tid_b == 0 || ctx.tid_a == ctx.tid_b) {
        fprintf(stderr, "FAIL: fiber migration mismatch (steps=%d val=%llu tid_a=%u tid_b=%u)\n",
                ctx.steps, (unsigned long long)ctx.val, ctx.tid_a, ctx.tid_b);
        exit(1);
    }
}

// ---- negative controls --------------------------------------------------------------------------------------------

static PlatMutex g_rw_mu = PLAT_MUTEX_INIT;
static int g_turn;
static uint64_t g_shared_race_var;

// Forces two threads to acquire plat_mutex_lock_shared strictly sequentially (using a relaxed atomic turn flag so
// there is NO happens-before edge from the turn flag). Without __tsan_mutex_* annotations, the internal futex RMWs
// (__ATOMIC_RELEASE in unlock_shared -> __ATOMIC_ACQUIRE in lock_shared) create a false happens-before edge and TSan
// misses this write-write race.
static void shared_writer_a(void *arg) {
    (void)arg;
    plat_mutex_lock_shared(&g_rw_mu);
    g_shared_race_var = 1;
    plat_mutex_unlock_shared(&g_rw_mu);
    __atomic_store_n(&g_turn, 1, __ATOMIC_RELAXED);
    // Stay alive until B finishes so A's thread_reg[] slot release in linux.c cannot synchronize-with B's startup.
    while (__atomic_load_n(&g_turn, __ATOMIC_RELAXED) < 2) plat_yield();
}

static void shared_writer_b(void *arg) {
    (void)arg;
    while (__atomic_load_n(&g_turn, __ATOMIC_RELAXED) == 0) plat_yield();
    plat_mutex_lock_shared(&g_rw_mu);
    g_shared_race_var = 2;
    plat_mutex_unlock_shared(&g_rw_mu);
    __atomic_store_n(&g_turn, 2, __ATOMIC_RELAXED);
}

static void run_race_shared(void) {
    g_turn = 0;
    g_shared_race_var = 0;
    PlatThread *ta = plat_thread_new(shared_writer_a, NULL, "rw_a");
    PlatThread *tb = plat_thread_new(shared_writer_b, NULL, "rw_b");
    plat_thread_join(ta);
    plat_thread_join(tb);
    printf("shared_race_var=%llu\n", (unsigned long long)g_shared_race_var);
}

static PlatMutex g_dl_a = PLAT_MUTEX_INIT;
static PlatMutex g_dl_b = PLAT_MUTEX_INIT;

static void deadlock_ab_ba(void) {
    plat_mutex_lock(&g_dl_a);
    plat_mutex_lock(&g_dl_b);
    plat_mutex_unlock(&g_dl_b);
    plat_mutex_unlock(&g_dl_a);

    plat_mutex_lock(&g_dl_b);
    plat_mutex_lock(&g_dl_a);
    plat_mutex_unlock(&g_dl_a);
    plat_mutex_unlock(&g_dl_b);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "ok";
    if (!strcmp(mode, "ok")) {
        test_mutex_positive();
        test_rmutex_positive();
        test_once_positive();
        test_cond_and_event_positive();
        test_fiber_positive();
        puts("ok plat_sync_tsan");
        return 0;
    }
    if (!strcmp(mode, "race_shared")) {
        run_race_shared();
        return 0;
    }
    if (!strcmp(mode, "deadlock")) {
        deadlock_ab_ba();
        return 0;
    }
    fprintf(stderr, "unknown mode: %s\n", mode);
    return 2;
}
