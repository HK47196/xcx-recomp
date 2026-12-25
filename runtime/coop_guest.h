// What the co-op game adapter's files share: the game's addresses, reads that cannot fault, calls into the game, and
// objects of ours that the game holds through its own shared pointers (docs/sim-online/provider.md).
#ifndef COOP_GUEST_H
#define COOP_GUEST_H

#include <stddef.h>
#include <stdint.h>

#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define COOP_MAIN(offset) (MOD_MAIN_BASE + (uint64_t)(offset))
// The sdk module is the third. Its place depends on the size of the modules before it, which the release build of the
// runtime doesn't know (tools/runtime-layout/layout.h).
#define COOP_SDK(offset) (ldr_module(2)->base + (uint64_t)(offset))

// A shared pointer as the game stores it: the object and its control block.
typedef struct {
    uint64_t object, control;
} CoopPair;

static inline int coop_pointer(uint64_t p) { return p >= 0x10000 && p < RT_ADDRESS_LIMIT && !(p & 7); }
static inline int coop_read(uint64_t a, void *out, size_t n) {
    return a >= 0x10000 && a < RT_ADDRESS_LIMIT && n <= RT_ADDRESS_LIMIT - a && plat_mem_read(a, out, n);
}
// The field at base + offset; 0 when base is no pointer or the memory is not there.
static inline uint64_t coop_u64(uint64_t base, unsigned offset) {
    uint64_t v = 0;
    return coop_pointer(base) && coop_read(base + offset, &v, sizeof v) ? v : 0;
}
static inline uint32_t coop_u32(uint64_t base, unsigned offset) {
    uint32_t v = 0;
    return coop_pointer(base) && coop_read(base + offset, &v, sizeof v) ? v : 0;
}
static inline uint8_t coop_u8(uint64_t base, unsigned offset) {
    uint8_t v = 0;
    return coop_pointer(base) && coop_read(base + offset, &v, sizeof v) ? v : 0;
}
// The actor a handle names; 0 for none, and for one whose actor is gone.
uint64_t coop_actor(uint32_t handle);
static inline uint64_t coop_address(const void *p) { return (uint64_t)(uintptr_t)p; }

// Calls the game's function fn with up to four arguments and x8 (where the game returns a structure), and gives the
// caller's registers and floating-point state back: these calls are made from hooks and from the game's calls to us,
// whose caller expects its own registers. Returns x0.
uint64_t coop_call(Cpu *c, uint64_t fn, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t x8);

// ---- objects of ours in the game's shared pointers
// The game's objects are held by libc++ shared pointers, so ours are too: a control block with the two counts in
// front of the object, and the game's own code (the SDK's release functions) counts and ends them.
int coop_shared_register(void);     // before hostfn_seal: the control block's functions and the operation's
// A zeroed object of `size` bytes with one owner, the caller. `dispose` (may be NULL) runs when the last owner is
// gone, before the memory is freed. Returns the object and its control block; {0, 0} without memory.
CoopPair coop_shared_new(size_t size, void (*dispose)(Cpu *c, void *object));
void coop_shared_own(CoopPair pair);                    // one more owner
void coop_shared_watch(CoopPair pair);                  // one more weak owner
void coop_shared_release(Cpu *c, CoopPair *pair);       // one owner less, and the pair is cleared; works for the game's too
void coop_shared_unwatch(Cpu *c, CoopPair *pair);       // one weak owner less, and the pair is cleared
int coop_shared_lock(Cpu *c, uint64_t control);         // one more owner of an object that may be going: 1 when it was not
int coop_shared_owners(CoopPair pair);                  // owners now; 0 for an object that is gone

// An asynchronous operation as the game polls one: pending until it is done or failed.
enum { COOP_OPERATION_PENDING = 0, COOP_OPERATION_DONE = 1, COOP_OPERATION_FAILED = 2 };
CoopPair coop_operation_new(unsigned status);
void coop_operation_set(CoopPair operation, unsigned status);   // only a pending one changes

#endif
