// The render job and its command lists against the slot flip, and the map objects' frame step against the render
// thread's setup (XCX DE 2.0.0; recomp/render_lists.py adds the hooks for that build alone).
//
// The game records the render-state commands its render job makes into command lists in two slots and replays the
// previous slot's lists on the render thread. main+0x2a2a50 opens a list: it stores the slot's write pointer as the
// list's start in the slot's table, and the table index under the list's id in a per-slot array. main+0x2a2b60 closes
// it: the size is the write pointer minus that start. Both read the current slot (the int at main+0x26d48b0)
// themselves. main+0x2a3050 flips it once a frame: the replay slot (main+0x1d81680) takes the current slot, the other
// slot becomes current and its table is zeroed (not its index array). main+0x2a2c60 replays a list by id.
//
// The render job (main+0x272004) opens and closes the frame's five lists. It runs on its own worker thread
// (main+0x272280), which sets a "has run" bit at the start of each job. The game's wait for the job before the next
// flip (main+0x2728b0) skips the wait while that bit is clear, i.e. until the worker has started its first job. A flip
// that passed that check can then land inside the job:
// - between a list's open and close: the close writes into the freshly zeroed slot (size = the write pointer, start 0)
//   and the next replay of that slot walks the list from address 0. The replay is reached through the call at
//   main+0x294f4c (in main+0x294eb8, right after its nvnCommandBufferSetRenderTargets call) or the call at
//   main+0x972110 (in main+0x972020). It happens in the first seconds, when the worker is slow to start, so more often
//   on a busy PC;
// - between two lists: the later lists go into the new slot while its index array still holds the indexes of two
//   frames before, so for a frame a list can replay under another list's id.
//
// The hooks keep the game's rule from the first frame on: the flip waits while a job runs, a job waits while a flip
// runs (a seq-cst handshake on two counters: each side announces itself, then checks the other). The job and the flip
// run their own bodies through rt_call so their hooks know when they are done. A thread that waits gives its virtual
// core up (kern_core_away): the worker may need a core to finish its job. When the job runs on the render thread itself
// (the game's mode without the worker, main+0x271ff4), it ends before that thread can flip.
//
// Cost: an atomic add and a few loads per job and per flip, plus their rt_call; a short lock at each list open and
// close, so at most ten a frame, and one more for each batch of waiting frees; a free costs three short calls and a
// lock, the job's own neither and the graphics thread's no lock; the map objects' frame step, one load per frame. The
// flip waits only in the first seconds, for at most tens of milliseconds in our runs. A flip that has waited
// WAIT_LIMIT_MS goes ahead with the job running and turns the waits off for the rest of the run (logged), so a job
// that waits for the render thread costs one stall, never a hang.
//
// A second thread in an open list. The recorders (one function per state command, main+0x2a0830 to main+0x2a27e0)
// write at the slot's write pointer, without a lock, when the caller is not the graphics thread and a list is open.
// The job is meant to be the only one, but main+0x2a1520, which frees a graphics resource, is also called by the
// game's main thread, for each buffer of a character's model that it drops (main+0x284e40). The game's online
// controller drops the models of other players' characters that way in the middle of play. Both threads then write at
// the same place: the replay meets a record of size 0 and never ends, or takes something else for a record and
// crashes; or main+0x2a2670, which clears a pointer in the list, takes it back and calls through it unless it is null,
// finds a free's header there and crashes the job. The hook on main+0x2a1520 leaves the graphics thread and the job
// alone. For any other thread it queues the free while a list is open, and the job records the queue at the end of
// that list, when it closes it. With no list open the hook calls the game's direct path (main+0x2a3dd0), as the
// recorder does. No lock is held while game code runs, so a thread that gives its core up never holds one.
//
// x0 is the address of the field that holds the resource, in the model's own memory; the free reads and clears the
// field. For a recorded free that happens when the list is replayed, after the flip, so the field has to last until
// then. The hook changes nothing about that: the frees that wait are in effect those that the game would have recorded
// in the same list, and the others are made at once, as in the game. (The hooks run just before the game sets and
// clears its own open byte. A free in between is only made a little later or earlier than in the game; it never writes
// to the list from the second thread.)
//
// This is the only recorder that another thread called in runs with a check on all of them. By the code,
// main+0x285250, for a dropped model's instances, can also reach main+0x2a1ab0; that one is not covered.
//
// Test keys (runtime/cfg_rows/test_render_lists.inc; environment only, not in builds made with --no-test-hooks):
//   XCX_RENDER_LIST_WATCH=1        the flip does not wait; the first LOGGED flips that meet a running job are logged.
//   XCX_RENDER_LIST_DELAY_MS=<ms>  once the render thread has flipped, the first DELAYED_CLOSES closes on another thread
//                                  wait that long first (at most MAX_DELAY_MS), which keeps a list of the worker's first
//                                  jobs open across a flip: with XCX_RENDER_LIST_WATCH=1 it brings the crash out.
// With either key, the first LOGGED lists that close in another slot than they opened in are logged. The counts are
// logged once, at flip FLIPS_REPORT (about a minute in).

#include <stdint.h>
#include <stdlib.h>

#include "hooks.h"
#include "host.h"
#include "platform/platform.h"
#include "test_hooks.h"

#define MAIN 0x7000000000ull
#define SLOT (MAIN + 0x26d48b0)       // int: the slot lists are recorded into
#define F_JOB (MAIN + 0x272004)
#define F_FLIP (MAIN + 0x2a3050)
#define F_FREE (MAIN + 0x2a1520)
#define F_FREE_NOW (MAIN + 0x2a3dd0)
#define F_THREAD (MAIN + 0x13d5c60)            // the current thread
#define F_GRAPHICS_KIND (MAIN + 0x13d6154)     // which kind of thread does the graphics, then
#define F_THREAD_OF_KIND (MAIN + 0x13d5c90)    // the thread of that kind: the recorders' own test
#define WAIT_LIMIT_MS 2000u
#define SPIN_NS 1000000u              // a waiting flip yields this long, then sleeps 1 ms a pass
#define DELAYED_CLOSES 5
#define MAX_DELAY_MS 1500             // below WAIT_LIMIT_MS, so a delayed job never outlasts a waiting flip
#define LOGGED 8                      // log lines of each kind; the counts are logged once, at FLIPS_REPORT
#define FLIPS_REPORT 3600u            // about a minute of frames: the start-up window is long over

static int running_jobs, flipping;    // the handshake; seq-cst atomics
static int setup_state;               // 0 not yet, 1 being read, 2 done
static int sync_on = 1, watch, delay_ms;
static int flip_waits, job_at_flip, moved_closes, delayed;
static uint32_t flips;
static PlatMutex frees_lock;          // the four below
static uint64_t *frees;               // the frees' x0, from other threads while a list is open
static uint32_t n_frees, cap_frees;
static int list_open;                 // the job has a list open
static _Thread_local int in_job, in_flip, is_flip_thread, slot_at_open = -1;

static void setup(void) {
    if (__atomic_load_n(&setup_state, __ATOMIC_ACQUIRE) == 2) return;
    int expect = 0;
    if (!__atomic_compare_exchange_n(&setup_state, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&setup_state, __ATOMIC_ACQUIRE) != 2) plat_yield();
        return;
    }
#ifndef XCX_NO_TEST_HOOKS
    watch = test_key_set("XCX_RENDER_LIST_WATCH");
    const char *d = test_key("XCX_RENDER_LIST_DELAY_MS");
    if (d) {
        long v = strtol(d, NULL, 10);
        delay_ms = v < 0 ? 0 : v > MAX_DELAY_MS ? MAX_DELAY_MS : (int)v;
    }
    if (watch) sync_on = 0;
    if (watch || delay_ms)
        rt_log("render lists: test keys: the flip %s; once it has flipped, the first %d closes on another thread "
               "wait %d ms", watch ? "does not wait (XCX_RENDER_LIST_WATCH)" : "waits for the render job",
               DELAYED_CLOSES, delay_ms);
#endif
    __atomic_store_n(&setup_state, 2, __ATOMIC_RELEASE);
}

// The map objects' frame step (main+0x28ac40; a frame listener's per-frame method, main+0x29493c, ends by
// tail-calling main+0x272864, which tail-calls it) walks the per-frame lists of the map object manager, whose pointer
// is at main+0x20d3d70, without checking it. The render thread makes that manager in the graphics setup the render
// system queues for it at start (main+0x271ce8 queues main+0x272900, which calls main+0x287eb0), so when the render
// thread is slow to start the step can come first and read near address 0, the frame slot's list count at 0x44050
// plus a multiple of 0x3c010 (a FIFO swapchain on a display that takes a present only every 250 ms). The functions
// that read the pointer directly (main+0x281450, main+0x285520, main+0x28d2f0) return early on null; the hook does
// the same: no manager, nothing to step. The skip count is a plain int: at worst a race would miscount a log line.
#define MAP_OBJECT_MANAGER (MAIN + 0x20d3d70)
static int map_objects_skipped;

int rt_map_objects_frame(Cpu *c) {
    (void)c;
    if (LD64(MAP_OBJECT_MANAGER)) {
        if (map_objects_skipped)
            rt_log("render lists: the map objects' frame step skipped %d frame(s) until the render thread had made "
                   "their manager", map_objects_skipped);
        map_objects_skipped = 0;
        return 0;
    }
    if (!map_objects_skipped++)
        rt_log("render lists: the map objects' frame step came before their manager (main+0x20d3d70): skipped");
    return 1;
}

static int on_graphics_thread(const Cpu *c) {
    Cpu k = *c;
    uint64_t me = rt_call(&k, F_THREAD, 0), kind = rt_call(&k, F_GRAPHICS_KIND, 0);
    return rt_call(&k, F_THREAD_OF_KIND, 1, kind) == me;
}

int rt_render_list_free(Cpu *c) {
    if (in_job || on_graphics_thread(c)) return 0;
    plat_mutex_lock(&frees_lock);
    int queue = list_open;
    if (queue) {
        if (n_frees == cap_frees) {
            cap_frees = cap_frees ? 2 * cap_frees : 64;
            frees = realloc(frees, cap_frees * sizeof *frees);
            if (!frees) rt_fatal("render lists: no memory for %u waiting frees", cap_frees);
        }
        frees[n_frees++] = c->x[0];
    }
    plat_mutex_unlock(&frees_lock);
    if (!queue) rt_call(c, F_FREE_NOW, 0);
    return 1;
}

static void frees_wait(void) {
    plat_mutex_lock(&frees_lock);
    list_open = 1;
    plat_mutex_unlock(&frees_lock);
}

// On the job's thread, its list still open: records the waiting frees in it. Once none waits, frees are made at once.
static void frees_record(const Cpu *c) {
    for (;;) {
        plat_mutex_lock(&frees_lock);
        uint64_t *q = frees;
        uint32_t n = n_frees;
        frees = NULL, n_frees = cap_frees = 0;
        if (!n) list_open = 0;
        plat_mutex_unlock(&frees_lock);
        if (!n) return;
        for (uint32_t i = 0; i < n; i++) {
            Cpu k = *c;
            rt_call(&k, F_FREE, 1, q[i]);
        }
        free(q);
    }
}

// Runs the job itself (the hook returns 1 so the generated body is skipped), counted, with no flip under way.
int rt_render_job(Cpu *c) {
    if (in_job) return 0;   // the call below, back in the generated function: run its body
    setup();
    for (;;) {
        if (__atomic_load_n(&sync_on, __ATOMIC_SEQ_CST) && __atomic_load_n(&flipping, __ATOMIC_SEQ_CST)) {
            int away = kern_core_away();
            while (__atomic_load_n(&flipping, __ATOMIC_SEQ_CST)) plat_yield();
            kern_core_back(&away);
        }
        __atomic_add_fetch(&running_jobs, 1, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&sync_on, __ATOMIC_SEQ_CST) || !__atomic_load_n(&flipping, __ATOMIC_SEQ_CST)) break;
        __atomic_sub_fetch(&running_jobs, 1, __ATOMIC_SEQ_CST);
    }
    in_job = 1;
    rt_call(c, F_JOB, 0);
    in_job = 0;
    __atomic_sub_fetch(&running_jobs, 1, __ATOMIC_SEQ_CST);
    return 1;
}

// The rest of the open and close hooks serves the test keys only.
void rt_render_list_open(Cpu *c) {
    (void)c;
    if (in_job) frees_wait();
    setup();
    if (watch || delay_ms) slot_at_open = (int)LD32(SLOT);
}

void rt_render_list_close(Cpu *c) {
    if (in_job) frees_record(c);
    setup();
    if (!watch && !delay_ms) return;
    if (delay_ms > 0 && !is_flip_thread && __atomic_load_n(&flips, __ATOMIC_RELAXED) > 0 &&
        __atomic_load_n(&delayed, __ATOMIC_RELAXED) < DELAYED_CLOSES) {
        int n = __atomic_add_fetch(&delayed, 1, __ATOMIC_RELAXED);
        if (n <= DELAYED_CLOSES) {
            rt_log("render lists: test delay %d of %d: closing a list of slot %d in %d ms", n, DELAYED_CLOSES,
                   slot_at_open, delay_ms);
            int away = kern_core_away();
            plat_sleep_ms((uint32_t)delay_ms);
            kern_core_back(&away);
        }
    }
    int now = (int)LD32(SLOT);
    if (slot_at_open >= 0 && now != slot_at_open) {
        int n = __atomic_add_fetch(&moved_closes, 1, __ATOMIC_RELAXED);
        if (n <= LOGGED)
            rt_log("render lists: a list opened in slot %d closes in slot %d (a flip ran while it was open)",
                   slot_at_open, now);
    }
    slot_at_open = -1;
}

// Waits until no job runs, then lets the generated flip run with new jobs held back until it returns.
int rt_render_list_flip(Cpu *c) {
    if (in_flip) return 0;   // the call below
    setup();
    is_flip_thread = 1;
    uint32_t n_flip = __atomic_add_fetch(&flips, 1, __ATOMIC_RELAXED);
    if (n_flip == FLIPS_REPORT)
        rt_log("render lists: after %u flips: %d waited for the render job, %d met it unwaited, %d lists closed in "
               "another slot than they opened in", n_flip, __atomic_load_n(&flip_waits, __ATOMIC_RELAXED),
               __atomic_load_n(&job_at_flip, __ATOMIC_RELAXED), __atomic_load_n(&moved_closes, __ATOMIC_RELAXED));
    // in_job: a flip from inside a job on this thread would wait for itself (no game path does this)
    int wait = __atomic_load_n(&sync_on, __ATOMIC_SEQ_CST) && !in_job;
    if (wait) __atomic_store_n(&flipping, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&running_jobs, __ATOMIC_SEQ_CST) > in_job) {
        if (!wait) {
            int n = __atomic_add_fetch(&job_at_flip, 1, __ATOMIC_RELAXED);
            if (n <= LOGGED) rt_log("render lists: flip while the render job runs, not waited for");
        } else {
            uint64_t t0 = plat_now_ns(), limit = (uint64_t)WAIT_LIMIT_MS * 1000000u, t;
            int late = 0, away = kern_core_away();
            while (__atomic_load_n(&running_jobs, __ATOMIC_SEQ_CST) > 0) {
                t = plat_now_ns() - t0;
                if (t > limit) {
                    late = 1;
                    break;
                }
                if (t < SPIN_NS) plat_yield();
                else plat_sleep_ms(1);
            }
            kern_core_back(&away);
            int n = __atomic_add_fetch(&flip_waits, 1, __ATOMIC_RELAXED);
            if (late) {
                __atomic_store_n(&sync_on, 0, __ATOMIC_SEQ_CST);
                rt_log("render lists: flip waited %u ms for the render job; going ahead, and no flip waits from now on",
                       WAIT_LIMIT_MS);
            } else if (n <= LOGGED) {
                rt_log("render lists: flip waited %.2f ms for the render job", (double)(plat_now_ns() - t0) / 1e6);
            }
        }
    }
    in_flip = 1;
    rt_call(c, F_FLIP, 0);
    in_flip = 0;
    if (wait) __atomic_store_n(&flipping, 0, __ATOMIC_SEQ_CST);
    return 1;
}
