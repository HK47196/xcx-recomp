// Priority inheritance for the virtual cores (kernel.c): a thread that owns a guest mutex counts at the priority of
// the best thread blocked on it. kernel.c's scheduling decisions ask for the priority of several threads in a row
// (every waiter for a core, every core owner); finding each one's best blocked waiter by walking the whole wait list
// cost the game thread 17% of its time in a busy scene (one walk per thread asked about, while holding the kernel
// lock). A table built from one walk answers them all: one entry per mutex owner with the best priority blocked on
// it. Lower numbers are better priorities, as in Horizon.
#pragma once
#include <stdint.h>

// A guest mutex word: the owner's handle, with this bit set while threads wait for it (kernel.c, "locks").
#define KERN_WAITERS_BIT 0x40000000u

#define KERN_BOOST_MAX 32   // distinct owners a table holds; past that the caller walks the list itself

typedef struct {
    int n, over;   // entries; over: an owner did not fit
    uint32_t owner[KERN_BOOST_MAX];
    int prio[KERN_BOOST_MAX];
} KernBoost;

// A thread of priority prio is blocked on a mutex owned by the thread with handle owner.
static inline void kern_boost_add(KernBoost *b, uint32_t owner, int prio) {
    for (int i = 0; i < b->n; i++)
        if (b->owner[i] == owner) {
            if (prio < b->prio[i]) b->prio[i] = prio;
            return;
        }
    if (b->n == KERN_BOOST_MAX) {
        b->over = 1;
        return;
    }
    b->owner[b->n] = owner;
    b->prio[b->n++] = prio;
}

// A thread of priority prio waits for the mutex whose word reads word.
static inline void kern_boost_add_word(KernBoost *b, uint32_t word, int prio) {
    kern_boost_add(b, word & ~KERN_WAITERS_BIT, prio);
}

// The priority the thread with handle h and its own priority prio counts at. Only valid when !b->over.
static inline int kern_boost_prio(const KernBoost *b, uint32_t h, int prio) {
    for (int i = 0; i < b->n; i++)
        if (b->owner[i] == h) return b->prio[i] < prio ? b->prio[i] : prio;
    return prio;
}
