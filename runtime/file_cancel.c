// One of the game's file holders can cancel a read that is not its own (XCX DE 2.0.0 only; recomp/file_cancel.py checks
// the build before the hooks exist). The holder (type main+0x1c47ca0) starts a read (main+0x31aae0) and keeps the read's
// job at +0x18, to cancel it when nobody uses the file any more. Its listener (main+0x31ab2c) forgets the job only when
// the read succeeded. After a failed read the holder keeps the address of a job that is free again; optional files that do
// not exist do this in every start. (It would also keep it if the read ended before the address was written.) Jobs are
// reused, so when the holder is let go it cancels whatever read has the job by then. That read ends without its owner
// being told: a menu page whose picture layout it was waits for it forever, never appears and takes no button.
//
// A job says whether it is in use and who its listener is, and the holder is its own read's listener. So the holder forgets
// a job that is free or has another listener. The cancel itself (main+0x13a0790) gets only the job, not who asks, so it
// could not tell. A holder without a job is let go a few steps later, the way of one whose read succeeded.
#include "hooks.h"
#include "host.h"
#include <stdatomic.h>

#define HOLDER_JOB 0x18          // in the holder: its read's job, 0 = none
#define HOLDER_NAME 0x20
#define JOB_LISTENER 0x60        // in a job: who is told when the read ends
#define JOB_NAME 0x94
#define JOB_IN_USE 0x1f8         // a byte: set when a read gets the job, cleared when the job is released

// Entry hook of the holder's regular step and of its destructor, the two places that cancel. Jobs live in the file system's
// own pool, so a free one can be read too. A new read's job loses its old listener before it is marked in use, so the mark
// is read first. What is left is a job of the holder's own read that ends and is reused between this look and the cancel.
void rt_file_cancel_check(uint64_t holder) {
    static atomic_int said;
    uint64_t job = LD64(holder + HOLDER_JOB);
    if (!job) return;
    int in_use = LD8(job + JOB_IN_USE) != 0;
    atomic_thread_fence(memory_order_acquire);
    if (in_use && LD64(job + JOB_LISTENER) == holder) return;
    ST64(holder + HOLDER_JOB, 0);
    if (in_use && atomic_fetch_add(&said, 1) < 8)
        rt_log("file cancel: %.96s forgot the job of its ended read, since used for %.96s",
               (const char *)(uintptr_t)(holder + HOLDER_NAME), (const char *)(uintptr_t)(job + JOB_NAME));
}
