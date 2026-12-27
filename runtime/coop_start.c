// Starting and ending the game's play session on the co-op provider (coop_start.h).
#include "coop_start.h"
#include "hooks.h"

#include <stdatomic.h>
#include <string.h>

#define ALLOCATOR COOP_MAIN(0x1d81d78)
#define TASK_VTABLE COOP_MAIN(0x1ca14d8)

// The online controller (the hook's object) and its session.
enum {
    CONTROLLER_ENVIRONMENT = 0x8, CONTROLLER_SESSION = 0x18, CONTROLLER_PLAYERS = 0x92b0,
    SESSION_MANAGER = 0x38, SESSION_TASK = 0x48, SESSION_ADAPTER = 0x58, SESSION_PARTS = 0x68, SESSION_CLOCK = 0x88,
    SESSION_LISTENER = 0xa8, SESSION_BACKEND = 0x108,
    TASK_CANCEL = 8, TASK_DONE = 9, TASK_LOCK = 0x138, TASK_WAIT = 0x158,
    PLAYERS_MAX = 4,
};

// The start asks the environment for the service's configuration (a FlatBuffer) and takes one thing from it, the name
// space its rooms are in. There is none offline, so this one is given: a table with only that field, "coop".
typedef struct {
    uint32_t root;
    char identifier[4];
    uint16_t vtable_size, table_size, field[4];
    int32_t to_vtable;          // the table begins here
    uint32_t to_text, text_size;
    char text[8];
} Config;
_Static_assert(offsetof(Config, to_vtable) == 20 && offsetof(Config, vtable_size) == 8, "the table's offsets below");
static const Config config_image = {
    .root = 20, .identifier = {'S', 'S', 'C', 'N'}, .vtable_size = 12, .table_size = 8, .field = {0, 0, 0, 4},
    .to_vtable = 12, .to_text = 4, .text_size = 4, .text = "coop"};

// Guest-visible memory for the calls of a start.
typedef struct {
    CoopPair result, backend, adapter;
    uint64_t callable[4], search[8], parameter;
    char name[16];
    Config config;
} Scratch;

static Scratch *scratch;
static struct {
    atomic_int on;                  // a session of ours is being started or is there: the hooks look further
    uint64_t thread, controller;
    CoopProvider *provider;
    CoopPair session, operation;    // our references, which keep both alive until the end was seen
    uint64_t task;
    int starting, host, replaced, built, end_asked;
} s;

int coop_start_register(void) {
    if (!scratch) scratch = mem_kernel_alloc(sizeof *scratch, 16);
    return scratch != NULL;
}

static int mine(void) { return atomic_load_explicit(&s.on, memory_order_acquire) && s.thread == plat_thread_id(); }

static int task_idle(uint64_t task) {
    return coop_u64(task, 0) == TASK_VTABLE && !coop_u8(task, TASK_CANCEL) && !coop_u8(task, TASK_DONE);
}

const char *coop_start_blocked(uint64_t controller) {
    uint64_t root = coop_u64(COOP_MAIN(0x1e0cc48), 0), scene = coop_u64(root, 0x78);
    uint64_t app = coop_u64(COOP_MAIN(0x1ff39b8), 0);
    if (atomic_load(&s.on)) return "the last session has not ended";
    if (coop_u64(controller, CONTROLLER_SESSION)) return "the game has a session of its own";
    if (coop_u64(scene, 0xcf0) != controller || !coop_u64(scene, 0xcf8) || !coop_u64(app, 0x18))
        return "the world is not up";
    // The start puts work on both tasks and one command in the world's ring of 64, with no check of its own.
    if (!task_idle(coop_u64(root, 0x30)) || !task_idle(coop_u64(app, 0x60))) return "the game's tasks are busy";
    if (coop_u32(coop_u64(controller, CONTROLLER_ENVIRONMENT), 0xc98) >= 64) return "the world's commands are waiting";
    return NULL;
}

// Memory for one of the session's parts as the game allocates them: its own allocator and control block, so that its
// own destructor can free it.
static CoopPair part_new(Cpu *c, unsigned size, unsigned vtable_slot) {
    uint64_t block = coop_call(c, coop_u64(coop_u64(ALLOCATOR, 0), 0x10), ALLOCATOR, size + 0x20ull, 8, 0, 0);
    if (!coop_pointer(block)) return (CoopPair){0, 0};
    uint64_t control[4] = {coop_u64(COOP_MAIN(vtable_slot), 0) + 0x10, 0, 0, ALLOCATOR};
    memcpy((void *)(uintptr_t)block, control, sizeof control);
    return (CoopPair){block + 0x20, block};
}
static int field_set(uint64_t object, unsigned offset, CoopPair pair) {
    if (coop_u64(object, offset) || coop_u64(object, offset + 8)) return 0;
    memcpy((void *)(uintptr_t)(object + offset), &pair, sizeof pair);
    return 1;
}

// What both full-start functions (main+0x3bb5f0 as host, main+0x3bbe90 joining) do once the library gave them its
// backend and its operation: the same steps with the same functions.
//
// A step that fails leaves what the steps before it made: the parts in the session go with it, and the rest is lost,
// with the weak count on the backend, only when there is no kernel memory, where the game is about to end.
static int build(Cpu *c, uint64_t session) {
    uint64_t context = coop_u64(coop_u64(session, SESSION_MANAGER), 0x18);
    s.task = coop_u64(session, SESSION_TASK);
    if (!context || !task_idle(s.task)) return 0;
    uint64_t adapter_pair = coop_address(&scratch->adapter);
    CoopPair backend = coop_provider_object(s.provider);

    CoopPair adapter = part_new(c, 0x3f0, 0x1d5a2b0);
    if (!adapter.object) return 0;
    scratch->backend = backend;
    coop_call(c, COOP_MAIN(0xc072f0), adapter.object, context, coop_address(&scratch->backend), 0, 0);
    if (!field_set(session, SESSION_ADAPTER, adapter)) return 0;
    scratch->adapter = adapter;
    coop_shared_watch(backend);         // the session's field is a weak reference; the adapter is the owner
    if (!field_set(session, SESSION_BACKEND, backend)) return 0;

    static const struct { uint32_t size, vtable_slot, construct; } parts[3] = {
        {0x78, 0x1d5a2b8, 0xbeb6a8},    // the reliable channel
        {0xe0, 0x1d5a2c0, 0xbb0664},    // the packet builder
        {0x90, 0x1d5a2c8, 0xba2dc4},    // the shared clock
    };
    for (unsigned i = 0; i < 3; i++) {
        CoopPair part = part_new(c, parts[i].size, parts[i].vtable_slot);
        if (!part.object) return 0;
        coop_call(c, COOP_MAIN(parts[i].construct), part.object, context, 0, 0, 0);
        if (!field_set(session, SESSION_PARTS + 0x10 * i, part)) return 0;
        if (i == 0) {
            coop_call(c, COOP_MAIN(0xbeb9c0), part.object, adapter_pair, 0, 0, 0);
            coop_call(c, COOP_MAIN(0xbebc30), part.object, session + 0x28, 0, 0, 0);
        } else if (i == 1) {
            uint64_t station = coop_call(c, coop_u64(coop_u64(backend.object, 0), 0x28), backend.object, 0, 0, 0, 0);
            coop_call(c, COOP_MAIN(0xbb0c70), part.object, station, adapter_pair, 0, 0);
            coop_call(c, COOP_MAIN(0xbb0fc0), part.object, session + 0x30, 0, 0, 0);
        } else {
            coop_call(c, COOP_MAIN(0xba3080), part.object, adapter_pair, 0, 0, 0);
        }
    }

    // The session's task waits for the operation with the game's own function object, which owns one reference.
    coop_shared_own(s.operation);
    scratch->callable[0] = COOP_MAIN(s.host ? 0x1c52890 : 0x1c52910);
    scratch->callable[1] = s.operation.object;
    scratch->callable[2] = s.operation.control;
    scratch->callable[3] = session;
    uint64_t callable = coop_address(scratch->callable);
    coop_call(c, COOP_MAIN(0x17322b0), s.task + TASK_LOCK, 0, 0, 0, 0);
    coop_call(c, COOP_MAIN(0x160900), s.task + TASK_WAIT, callable, 0, 0, 0);
    // the queue took it over and left an empty function object, whose own destructor is the one to call
    coop_call(c, coop_u64(scratch->callable[0], 0), callable, 0, 0, 0, 0);
    coop_call(c, COOP_MAIN(0x17322c0), s.task + TASK_LOCK, 0, 0, 0, 0);
    coop_call(c, COOP_MAIN(0xc07714), adapter.object, session, 0, 0, 0);
    return 1;
}

// The two full-start functions: (session, ...) with the operation's pair returned at x8. The caller calls through what
// it gets, so it always gets the operation, which has failed when the session could not be built.
static int replace(Cpu *c, int host) {
    if (!mine() || !s.starting || s.host != host || s.replaced) return 0;
    uint64_t session = c->x[0], out = c->x[8];
    s.replaced = 1;
    coop_shared_own(s.operation);
    memcpy((void *)(uintptr_t)out, &s.operation, sizeof s.operation);
    uint64_t control = coop_u64(s.controller, CONTROLLER_SESSION + 8);
    if (session == coop_u64(s.controller, CONTROLLER_SESSION) && coop_shared_lock(c, control)) {
        s.session = (CoopPair){session, control};
        s.built = build(c, session);
    }
    if (!s.built) coop_provider_close(s.provider);
    return 1;
}
int rt_coop_start_host(Cpu *c) { return replace(c, 1); }
int rt_coop_start_join(Cpu *c) { return replace(c, 0); }

// The environment's configuration, asked by the host's start (main+0x45cab0) alone.
int rt_coop_start_config(Cpu *c) {
    if (!mine() || !s.starting || !s.host || c->x[30] != COOP_MAIN(0x45cbbc)) return 0;
    c->x[0] = coop_address(&scratch->config.to_vtable);
    return 1;
}

// "Is the network there", asked by the session's own update: it closes the session when the answer is no. For this
// session that is the provider's connection, not the system's.
int rt_coop_start_connection(Cpu *c) {
    if (!mine() || !s.built || c->x[30] != COOP_MAIN(0x3bd080) || c->x[19] != s.session.object) return 0;
    c->x[0] = !coop_provider_closing(s.provider);
    return 1;
}

// A station left: the game removes the character and the Skell in the party entry with the number of that station's
// player (main+0x44661c). In a mission that is the player; here the party is this game's own, so it would be a story
// member. The lookup finds nobody for a number above 3.
void rt_coop_start_left(Cpu *c) {
    if (mine()) c->x[0] = 4;
}

// The game's handler for the end of a session (main+0x446e18) does not look whether the world is there: an online
// mission ends before the player can leave it. This session is still up when the player goes back to the title.
int rt_coop_start_over(Cpu *c) { return mine() && !c->x[0]; }

int coop_start_begin(Cpu *c, uint64_t controller, int host, CoopProvider *provider) {
    if (!scratch || atomic_load(&s.on)) return 0;
    memset(scratch, 0, sizeof *scratch);
    memcpy(scratch->name, "co-op", sizeof "co-op");
    scratch->config = config_image;
    s.thread = plat_thread_id();
    s.controller = controller;
    s.provider = provider;
    s.operation = coop_provider_operation(provider);
    coop_shared_own(s.operation);
    s.session = (CoopPair){0, 0};
    s.task = 0;
    s.host = host;
    s.replaced = s.built = s.end_asked = 0;
    s.starting = 1;
    atomic_store_explicit(&s.on, 1, memory_order_release);
    uint64_t result = coop_address(&scratch->result);
    if (host) coop_call(c, COOP_MAIN(0x45cab0), controller, PLAYERS_MAX, coop_address(scratch->name), 0, result);
    else
        coop_call(c, COOP_MAIN(0x45d180), controller, coop_address(scratch->search), coop_address(&scratch->parameter),
                  0, result);
    s.starting = 0;
    coop_shared_release(c, &scratch->result);
    return s.built;
}

int coop_start_attached(void) {
    return s.session.object && coop_u64(s.controller, CONTROLLER_SESSION) == s.session.object;
}

// One of the controller's two listener lists (a count, then entries of 0x40) holds the game's own function object.
static int listens(unsigned count_at, unsigned entries_at, uint64_t vtable) {
    enum { LIST_MAX = 8 };
    uint64_t count = coop_u64(s.controller, count_at);
    for (uint64_t i = 0; i < count && count <= LIST_MAX; i++) {
        unsigned entry = entries_at + 0x40 * (unsigned)i;
        if (coop_u64(s.controller, entry + 0x10) == vtable && coop_u64(s.controller, entry + 0x18) == s.controller)
            return 1;
    }
    return 0;
}
int coop_start_listening(int host) {
    if (!coop_start_attached()) return 0;
    if (!host) return coop_u64(s.session.object, SESSION_LISTENER) == s.controller + 0x10d8;
    // the host is in its own list, and "a station was added" and "was removed" (main+0x4621a0, 0x462500) are set
    return coop_start_players() && listens(0x880, 0x680, COOP_MAIN(0x1c57308)) &&
           listens(0xa90, 0x890, COOP_MAIN(0x1c57350));
}
int coop_start_ready(Cpu *c) {
    return coop_start_attached() && (uint32_t)coop_call(c, COOP_MAIN(0x3bcd08), s.session.object, 0, 0, 0, 0) == 1;
}
int coop_start_clock(void) {
    return coop_start_attached() && coop_u8(coop_u64(s.session.object, SESSION_CLOCK), 0x31);
}
unsigned coop_start_players(void) { return coop_start_attached() ? coop_u32(s.controller, CONTROLLER_PLAYERS) : 0; }

void coop_start_end(Cpu *c) {
    if (!atomic_load(&s.on) || s.end_asked) return;
    s.end_asked = 1;
    coop_provider_close(s.provider);
    if (coop_start_attached()) coop_call(c, COOP_MAIN(0x4dd2ec), s.controller, 0, 0, 0, 0);
}
int coop_start_ended(Cpu *c) {
    if (!atomic_load(&s.on)) return 1;
    if (!s.end_asked || coop_start_attached()) return 0;
    if (s.built && !coop_u8(s.task, TASK_DONE)) return 0;
    // ours alone: one of the session, and of the operation this one and the provider's
    if (s.session.object && coop_shared_owners(s.session) != 1) return 0;
    if (coop_shared_owners(s.operation) != 2) return 0;
    coop_shared_release(c, &s.session);
    coop_shared_release(c, &s.operation);
    atomic_store(&s.on, 0);
    return 1;
}
