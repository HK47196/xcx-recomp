// Calls into the game and objects of ours in its shared pointers (coop_guest.h).
#include "coop_guest.h"

#include <stdatomic.h>
#include <string.h>

#include "dispatch.h"

// The SDK's and main's shared pointer functions: every shared object of the game goes through them.
#define SHARED_RELEASE COOP_SDK(0x5b7970)
#define WEAK_RELEASE COOP_MAIN(0x17329c0)
#define WEAK_LOCK COOP_MAIN(0x1732d30)

// libc++'s control block. Both counts are one less than the number of owners; all strong owners together count as one
// weak owner.
typedef struct {
    uint64_t vtable;
    int64_t strong, weak;
    uint64_t unused;
} Control;

// What a shared object of ours is made of. The game sees the control block and the object; the head is ours.
typedef struct {
    uint64_t size;                          // of the whole allocation
    void (*dispose)(Cpu *c, void *object);
    Control control;
} Block;
_Static_assert(sizeof(Control) == 0x20, "the game finds an object 0x20 bytes after its control block");

typedef struct {
    uint64_t vtable;
    _Atomic uint32_t status;
} Operation;

static uint64_t *vtables;                   // the control block's five, then the operation's five
enum { CONTROL_DISPOSE = 2, CONTROL_FREE = 4, OPERATION = 5, OPERATION_STATUS = 4, VTABLE_WORDS = 10 };

uint64_t coop_call(Cpu *c, uint64_t fn, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t x8) {
    Cpu saved = *c;
    uint64_t fpcr = rt_get_fpcr(), fpsr = rt_get_fpsr();
    c->x[8] = x8;
    uint64_t result = rt_call(c, fn, 4, a, b, d, e);
    *c = saved;
    rt_set_fpcr(fpcr);
    rt_set_fpsr(fpsr);
    rt_fpcr_sync(c);
    return result;
}

uint64_t coop_actor(uint32_t handle) {
    uint32_t generation = handle & 0x7ffff;
    uint64_t row = COOP_MAIN(0x1dc1868) + (uint64_t)(handle >> 19 & 0xfff) * 0x18 + (handle >> 31 ? 0x1a028 : 0);
    if (!generation || coop_u32(row, 0x20) != generation) return 0;
    uint64_t actor = coop_u64(row, 0x10);
    return coop_u32(actor, 0x130) == handle ? actor : 0;
}

static Block *block_of(uint64_t control) { return (Block *)(uintptr_t)(control - offsetof(Block, control)); }

// The control block's two functions, called by the game's release: the last owner went, and the last weak owner went.
static void abi_dispose(Cpu *c) {
    Block *b = block_of(c->x[0]);
    if (b->dispose) b->dispose(c, b + 1);
}
static void abi_free(Cpu *c) {
    Block *b = block_of(c->x[0]);
    mem_kernel_free(b, b->size);
}
static void abi_operation_status(Cpu *c) {
    c->x[0] = atomic_load(&((Operation *)(uintptr_t)c->x[0])->status);
}

int coop_shared_register(void) {
    if (vtables) return 1;
    uint64_t *v = mem_kernel_alloc(VTABLE_WORDS * sizeof *v, 8);
    if (!v) return 0;
    v[CONTROL_DISPOSE] = hostfn_register("coop: shared object disposed", abi_dispose);
    v[CONTROL_FREE] = hostfn_register("coop: shared object freed", abi_free);
    v[OPERATION + OPERATION_STATUS] = hostfn_register("coop: operation status", abi_operation_status);
    vtables = v;
    return 1;
}

CoopPair coop_shared_new(size_t size, void (*dispose)(Cpu *c, void *object)) {
    Block *b = vtables ? mem_kernel_alloc(sizeof *b + size, 16) : NULL;
    if (!b) return (CoopPair){0, 0};
    b->size = sizeof *b + size;
    b->dispose = dispose;
    b->control.vtable = coop_address(vtables);
    return (CoopPair){coop_address(b + 1), coop_address(&b->control)};
}

static Control *control_of(CoopPair pair) { return (Control *)(uintptr_t)pair.control; }
void coop_shared_own(CoopPair pair) { __atomic_add_fetch(&control_of(pair)->strong, 1, __ATOMIC_RELAXED); }
void coop_shared_watch(CoopPair pair) { __atomic_add_fetch(&control_of(pair)->weak, 1, __ATOMIC_RELAXED); }
void coop_shared_release(Cpu *c, CoopPair *pair) {
    uint64_t control = pair->control;
    *pair = (CoopPair){0, 0};
    if (control) coop_call(c, SHARED_RELEASE, control, 0, 0, 0, 0);
}
void coop_shared_unwatch(Cpu *c, CoopPair *pair) {
    uint64_t control = pair->control;
    *pair = (CoopPair){0, 0};
    if (control) coop_call(c, WEAK_RELEASE, control, 0, 0, 0, 0);
}
int coop_shared_lock(Cpu *c, uint64_t control) {
    return coop_pointer(control) && coop_call(c, WEAK_LOCK, control, 0, 0, 0, 0) == control;
}
int coop_shared_owners(CoopPair pair) {
    int64_t strong = -1;
    return coop_pointer(pair.control) && coop_read(pair.control + offsetof(Control, strong), &strong, sizeof strong) &&
           strong >= 0 ? (int)(strong + 1) : 0;
}

CoopPair coop_operation_new(unsigned status) {
    CoopPair pair = coop_shared_new(sizeof(Operation), NULL);
    if (!pair.object) return pair;
    Operation *o = (Operation *)(uintptr_t)pair.object;
    o->vtable = coop_address(vtables + OPERATION);
    atomic_store(&o->status, status);
    return pair;
}
void coop_operation_set(CoopPair operation, unsigned status) {
    uint32_t pending = COOP_OPERATION_PENDING;
    if (operation.object)
        atomic_compare_exchange_strong(&((Operation *)(uintptr_t)operation.object)->status, &pending, status);
}
