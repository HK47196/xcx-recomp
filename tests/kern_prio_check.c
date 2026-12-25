// The priority inheritance table (runtime/kern_prio.h) against the walk it replaces (runtime/kernel.c eff_prio): on
// random wait lists, every thread asked about gets the same priority from both, and a list with more mutex owners than
// the table holds marks it over, so kernel.c falls back to the walk. Exit 0 when all agree.
#include <stdio.h>
#include <stdlib.h>

#include "kern_prio.h"

enum { W_NONE, W_LOCK, W_OTHER };

typedef struct {
    int wkind, prio;
    uint32_t handle, word;   // word: the mutex word the thread waits on, its owner's handle (0: unowned), maybe with
                             // KERN_WAITERS_BIT
    int has_addr;            // eff_prio skips a lock wait with no address
} Th;

// kernel.c eff_prio, on an array instead of the wait list.
static int walk_prio(const Th *w, int n, const Th *o) {
    int p = o->prio;
    for (int i = 0; i < n; i++)
        if (w[i].wkind == W_LOCK && w[i].prio < p && w[i].has_addr && (w[i].word & ~KERN_WAITERS_BIT) == o->handle)
            p = w[i].prio;
    return p;
}

static void build(KernBoost *b, const Th *w, int n) {
    b->n = b->over = 0;
    for (int i = 0; i < n; i++)
        if (w[i].wkind == W_LOCK && w[i].has_addr)   // as runtime/kernel.c boost_build
            kern_boost_add_word(b, w[i].word, w[i].prio);
}

int main(void) {
    srand(1);
    long asked = 0, boosted = 0, overs = 0;
    for (int round = 0; round < 20000; round++) {
        Th th[80];
        // every tenth list: up to one owner per waiter, so some lists hold more owners than the table does
        int wide = round % 10 == 0, nt = wide ? 40 + rand() % 41 : 1 + rand() % 80, owners = wide ? nt : 1 + rand() % 8;
        for (int i = 0; i < nt; i++) {
            th[i].handle = 0x100 + (uint32_t)i;
            th[i].prio = rand() % 64;   // Horizon's range, lower is better
            int k = rand() % 4;
            th[i].wkind = k == 0 ? W_NONE : k == 3 ? W_OTHER : W_LOCK;
            th[i].has_addr = rand() % 16 != 0;
            // 0: an unowned mutex word; in a wide list, the next thread owns it
            int o = wide ? (i + 1) % nt + 1 : rand() % (owners + 1);
            th[i].word = (o ? 0x100 + (uint32_t)(o - 1) % (uint32_t)nt : 0) | (rand() % 2 ? KERN_WAITERS_BIT : 0);
        }
        KernBoost b;
        build(&b, th, nt);
        int distinct = 0;
        for (int i = 0; i < nt; i++) {
            int seen = 0;
            for (int j = 0; j < i; j++)
                seen |= th[j].wkind == W_LOCK && th[j].has_addr &&
                        (th[j].word & ~KERN_WAITERS_BIT) == (th[i].word & ~KERN_WAITERS_BIT);
            distinct += th[i].wkind == W_LOCK && th[i].has_addr && !seen;
        }
        if (b.over != (distinct > KERN_BOOST_MAX)) {
            printf("FAIL: round %d: over %d with %d owners\n", round, b.over, distinct);
            return 1;
        }
        if (b.over) {
            overs++;
            continue;
        }
        for (int i = 0; i < nt; i++) {
            int want = walk_prio(th, nt, &th[i]), got = kern_boost_prio(&b, th[i].handle, th[i].prio);
            asked++, boosted += want < th[i].prio;
            if (want != got) {
                printf("FAIL: round %d thread %d: walk %d, table %d\n", round, i, want, got);
                return 1;
            }
        }
    }
    printf("ok: %ld threads asked about, %ld boosted, %ld lists over the table's %d owners\n", asked, boosted, overs,
           KERN_BOOST_MAX);
    return boosted && overs ? 0 : 1;
}
