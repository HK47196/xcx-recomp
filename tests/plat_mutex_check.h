// A stand-in for plat_mutex_lock and plat_mutex_unlock in the unit checks that run runtime code on one thread
// (tests/avatar_beard_check.c, tests/player_model_check.c). The platform's lock is not recursive
// (runtime/platform/platform.h), so a thread that takes a lock it already holds waits on itself forever. This stand-in
// (and the shared side: a lock taken shared is not taken exclusively meanwhile, nor the other way round) notes each held lock and the thread that holds it, and ends the check with a failure when a thread takes a lock it
// holds, takes one another thread holds (on one thread that wait would never end), or releases one it does not hold.
// Include it in one file of a check, in place of that check's own definitions.
#ifndef PLAT_MUTEX_CHECK_H
#define PLAT_MUTEX_CHECK_H
#include <stdio.h>
#include <stdlib.h>

#include "platform/platform.h"

static struct { const PlatMutex *m; const void *owner; } check_held[16];
static struct { const PlatMutex *m; int readers; } check_shared[16];   // shared holders per lock (one thread in these checks)
static _Thread_local char check_thread;   // its address tells the threads apart

static void check_mutex_fail(const PlatMutex *m, const char *what) {
    printf("FAIL lock %p: %s\n", (const void *)m, what);
    fflush(stdout);
    exit(1);
}

void plat_mutex_lock(PlatMutex *m) {
    int free_at = -1;
    for (int i = 0; i < (int)(sizeof check_shared / sizeof *check_shared); i++)
        if (check_shared[i].m == m && check_shared[i].readers) check_mutex_fail(m, "taken exclusively while held shared");
    for (int i = 0; i < (int)(sizeof check_held / sizeof *check_held); i++) {
        if (check_held[i].m == m)
            check_mutex_fail(m, check_held[i].owner == &check_thread ? "taken again by the thread that holds it"
                                                                      : "taken while another thread holds it");
        if (!check_held[i].m && free_at < 0) free_at = i;
    }
    if (free_at < 0) check_mutex_fail(m, "more locks held at once than this check keeps");
    check_held[free_at].m = m;
    check_held[free_at].owner = &check_thread;
}

void plat_mutex_unlock(PlatMutex *m) {
    for (int i = 0; i < (int)(sizeof check_held / sizeof *check_held); i++) {
        if (check_held[i].m != m) continue;
        if (check_held[i].owner != &check_thread) check_mutex_fail(m, "released by a thread that does not hold it");
        check_held[i].m = NULL;
        return;
    }
    check_mutex_fail(m, "released while not held");
}


void plat_mutex_lock_shared(PlatMutex *m) {
    int free_at = -1;
    for (int i = 0; i < (int)(sizeof check_held / sizeof *check_held); i++)
        if (check_held[i].m == m) check_mutex_fail(m, "taken shared while held exclusively");
    for (int i = 0; i < (int)(sizeof check_shared / sizeof *check_shared); i++) {
        if (check_shared[i].m == m) {
            check_shared[i].readers++;
            return;
        }
        if (!check_shared[i].m && free_at < 0) free_at = i;
    }
    if (free_at < 0) check_mutex_fail(m, "more shared locks held at once than this check keeps");
    check_shared[free_at].m = m;
    check_shared[free_at].readers = 1;
}

void plat_mutex_unlock_shared(PlatMutex *m) {
    for (int i = 0; i < (int)(sizeof check_shared / sizeof *check_shared); i++)
        if (check_shared[i].m == m && check_shared[i].readers) {
            if (!--check_shared[i].readers) check_shared[i].m = NULL;
            return;
        }
    check_mutex_fail(m, "released shared while not held");
}

#endif
