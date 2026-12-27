// The messaging service behind the co-op session's one topic (coop_topic.h, docs/sim-online/provider.md).
#include "coop_topic.h"
#include "hooks.h"

#include <stdatomic.h>
#include <string.h>

// The game's allocator object for its session messages.
#define ALLOCATOR COOP_MAIN(0x1d81d78)

// The context (the service), the room and the topic's own part, as the game's message code walks them.
enum {
    CONTEXT_BYTES = 0x260, CONTEXT_ALLOCATOR = 0, CONTEXT_ROOM = 0x1f8, CONTEXT_LIST = 0x248,
    ROOM_BYTES = 0x30, ROOM_TOPIC = 0x10,
    TOPIC_BYTES = 0x10,
};
// The game's subscriber, which its online controller holds at +0x28; the topic object is inside it.
enum {
    CONTROLLER_SUBSCRIBER = 0x28,
    SUBSCRIBER_BUSY = 0x40, SUBSCRIBER_WORK = 0x78, SUBSCRIBER_CALLS = 0xb8, SUBSCRIBER_CONTEXT = 0xc8,
    SUBSCRIBER_TOPIC = 0xd0, SUBSCRIBER_PHASE = 0x140, SUBSCRIBER_SUBSCRIPTION = 0x148,
    PHASE_STARTING = 1, PHASE_READY = 2,
};
// The two callbacks the game subscribes with: what each kind's object and its copy are, and its functions.
static const struct { uint32_t given, copy, clone, destroy, call; } kinds[2] = {
    {0x1c5b418, 0x1c5b470, 0x4da1d0, 0x4da248, 0x4da318},    // a message came
    {0x1c5b6e8, 0x1c5b740, 0x4dc42c, 0x4dc508, 0x4dc5d8},    // the subscription is ready
};

// Guest-visible memory for calls into the game.
typedef struct {
    uint64_t allocator;                 // what the context's first field points at
    uint64_t callback[2][3];            // our copies of the game's two callbacks
    CoopPair cancel, none, message;
    uint8_t delivery[0x60];
    uint8_t state[0x48];                // the game's three settings as a value of its own type
    uint64_t properties[2];             // the same as a message's properties
    uint8_t proto[0x38];
    CoopPair envelope;
    char name[24];                      // "docs/__gs/m", a short string as the game stores it
    uint8_t text[0x20];
    uint64_t nested[2];
} Scratch;

static struct {
    atomic_int on;                      // the hooks answer for this topic, on this thread
    uint32_t thread;
    CoopPair context, room, topic, cancel, publication;
    uint64_t subscriber, subscriber_control;
    Scratch *scratch;
    int copies;                         // callbacks copied
    int first_given, told_ready, failed;
    atomic_int canceled;
    int to_take;                        // a publication coop_topic_take has not handed out yet
    CoopTopicValue value;
} t;
static uint64_t *cancel_vtable;

static Scratch *scratch(void) { return t.scratch; }
static void write_pair(uint64_t object, unsigned offset, CoopPair pair) {
    memcpy((void *)(uintptr_t)(object + offset), &pair, sizeof pair);
}
static void write_u64(uint64_t address, uint64_t value) { memcpy((void *)(uintptr_t)address, &value, sizeof value); }

// The game ends a subscription by calling its cancel object; it may do that while it tears the session down, so this
// only notes it.
static void abi_cancel(Cpu *c) {
    if (t.cancel.object == c->x[0]) atomic_store(&t.canceled, 1);
    c->x[0] = 0;
}

int coop_topic_register(void) {
    if (cancel_vtable) return 1;
    if (!coop_shared_register()) return 0;
    uint64_t *v = mem_kernel_alloc(sizeof *v, 8);
    Scratch *s = mem_kernel_alloc(sizeof *s, 16);
    if (!v || !s) return 0;
    v[0] = hostfn_register("coop: session messages canceled", abi_cancel);
    cancel_vtable = v;
    t.scratch = s;
    return 1;
}

// The context and the room each own the next object; their memory goes with their last owner, so do these.
static void context_dispose(Cpu *c, void *object) {
    CoopPair room;
    memcpy(&room, (uint8_t *)object + CONTEXT_ROOM, sizeof room);
    coop_shared_release(c, &room);
}
static void room_dispose(Cpu *c, void *object) {
    CoopPair topic;
    memcpy(&topic, (uint8_t *)object + ROOM_TOPIC, sizeof topic);
    coop_shared_release(c, &topic);
}

CoopPair coop_topic_new(Cpu *c) {
    Scratch *keep = t.scratch;
    (void)c;
    if (!cancel_vtable || atomic_load(&t.on)) return (CoopPair){0, 0};
    memset(&t, 0, sizeof t);
    memset(keep, 0, sizeof *keep);
    t.scratch = keep;
    t.context = coop_shared_new(CONTEXT_BYTES, context_dispose);
    t.room = coop_shared_new(ROOM_BYTES, room_dispose);
    t.topic = coop_shared_new(TOPIC_BYTES, NULL);
    t.cancel = coop_shared_new(sizeof(uint64_t), NULL);
    // out of kernel memory: the game is about to end, so what was made of the four stays
    if (!t.context.object || !t.room.object || !t.topic.object || !t.cancel.object) return (CoopPair){0, 0};
    keep->allocator = ALLOCATOR;
    write_u64(t.context.object + CONTEXT_ALLOCATOR, coop_address(&keep->allocator));
    write_pair(t.context.object, CONTEXT_ROOM, t.room);
    uint64_t list = t.context.object + CONTEXT_LIST;    // an empty list: it points at itself
    write_u64(list + 8, list);
    write_u64(list + 16, list);
    write_pair(t.room.object, ROOM_TOPIC, t.topic);
    write_u64(t.cancel.object, coop_address(cancel_vtable));
    keep->cancel = t.cancel;
    coop_shared_own(t.context);                         // the caller's, beside ours
    t.thread = plat_thread_id();
    atomic_store(&t.on, 1);
    return t.context;
}

static int mine(void) { return atomic_load(&t.on) && t.thread == plat_thread_id(); }

// Whether a call that names our topic (`named`) is answered: only on the thread the topic was made on. One on another
// thread is turned away and logged once: the game is not expected to make it.
static int here(int named) {
    if (!named) return 0;
    if (mine()) return 1;
    static atomic_int told;
    if (!atomic_exchange(&told, 1)) rt_log("coop: session messages: the game named our topic on another thread; turned away");
    return 0;
}

// Whether the game's topic object at `address` is of this service: it begins with a reference to the topic's part.
static int ours(uint64_t address) {
    return here(atomic_load(&t.on) && t.topic.object && coop_u64(address, 0) == t.topic.object);
}

int rt_coop_topic_allocator(Cpu *c) {
    if (!ours(c->x[0])) return 0;
    c->x[0] = ALLOCATOR;
    return 1;
}

// subscribe(topic, message callback, ready callback), the subscription's handle returned at x8. The callbacks stay the
// game's until it returns, so they are copied with their own function.
int rt_coop_topic_subscribe(Cpu *c) {
    if (!ours(c->x[0])) return 0;
    uint64_t out = c->x[8], given[2] = {c->x[1], c->x[2]};
    Scratch *s = scratch();
    int ok = !t.subscriber && !t.copies;
    for (int i = 0; ok && i < 2; i++) {
        ok = coop_u64(given[i], 0) == COOP_MAIN(kinds[i].given);
        if (!ok) break;
        coop_call(c, COOP_MAIN(kinds[i].clone), given[i], coop_address(s->callback[i]), 0, 0, 0);
        t.copies = i + 1;
        ok = s->callback[i][0] == COOP_MAIN(kinds[i].copy);
    }
    if (!ok) {
        rt_log("coop: session messages: the game's subscription has another shape than expected");
        t.failed = 1;
    } else {
        t.subscriber = c->x[0] - SUBSCRIBER_TOPIC;
    }
    // a handle that cancels this subscription, or an empty one
    s->none = (CoopPair){0, 0};
    coop_call(c, COOP_MAIN(0x1046a40), out, coop_address(ok ? &s->cancel : &s->none), (uint64_t)ok,
              coop_address(&s->none), 0);
    return 1;
}

// Runs one of the game's callbacks, which queues the work for the subscriber's own update.
static void callback(Cpu *c, int kind, uint64_t argument) {
    coop_call(c, COOP_MAIN(kinds[kind].call), coop_address(scratch()->callback[kind]), argument, 0, 0, 0);
}

static void string_free(Cpu *c, uint8_t *s) {   // the game's string: the low bit says that its text is allocated
    uint64_t f[4];
    memcpy(f, s, sizeof f);
    if (s[0] & 1) coop_call(c, coop_u64(coop_u64(f[3], 0), 0x18), f[3], f[2], f[0] & ~1ull, 1, 0);
}

// Gives the game a value as a message on its topic, built with the game's own functions: its settings value, that
// value as message properties, a publish record with them, and the envelope its message callback takes.
static int deliver(Cpu *c, const CoopTopicValue *value) {
    Scratch *s = scratch();
    uint64_t state = coop_address(s->state), properties = coop_address(s->properties), proto = coop_address(s->proto);
    uint64_t envelope = coop_address(&s->envelope);
    memset(s->state, 0, sizeof s->state);
    memset(s->properties, 0, sizeof s->properties);
    memset(s->proto, 0, sizeof s->proto);
    s->envelope = (CoopPair){0, 0};
    memset(s->name, 0, sizeof s->name);
    memcpy(s->name, "docs/__gs/m", sizeof "docs/__gs/m");
    coop_call(c, COOP_MAIN(0x101ec00), state, 0, 0, 0, 0);
    s->state[1] = value->can_join;
    s->state[2] = value->in_progress;
    s->state[0x28] = value->flag;
    coop_call(c, COOP_MAIN(0x101ed18), state, 0, 0, 0, properties);
    coop_call(c, COOP_MAIN(0x107acb4), proto, 0, 0, 0, 0);
    coop_call(c, COOP_MAIN(0x1016274), proto, coop_address(s->name), 0, 0, 0);
    memcpy(s->proto + 0x18, &s->properties[0], sizeof s->properties[0]);    // the record takes the properties over
    s->properties[0] = 0;
    coop_call(c, COOP_MAIN(0x101dd54), envelope, proto, ALLOCATOR, 0, 0);
    int ok = s->envelope.object && (coop_call(c, COOP_MAIN(0x101ddc4), envelope, 0, 0, 0, 0) & 1);
    if (ok) {
        memset(s->delivery, 0, sizeof s->delivery);
        memcpy(s->delivery + 0x50, &s->envelope, sizeof s->envelope);
        callback(c, 0, coop_address(s->delivery));
    }
    coop_shared_release(c, &s->envelope);
    coop_call(c, COOP_MAIN(0x107ad1c), proto, 0, 0, 0, 0);
    coop_call(c, COOP_MAIN(0x10161ac), properties, 0, 0, 0, 0);
    string_free(c, s->state + 8);
    coop_call(c, COOP_MAIN(0xca3aac), state + 0x40, 0, 0, 0, 0);
    return ok;
}

static uint32_t phase(void) { return t.subscriber_control ? coop_u32(t.subscriber, SUBSCRIBER_PHASE) : 0; }
int coop_topic_ready(void) { return t.told_ready && phase() == PHASE_READY; }

int coop_topic_pump(Cpu *c, uint64_t controller) {
    if (t.failed || !atomic_load(&t.on)) return 0;
    if (!t.subscriber) return 1;
    if (!t.subscriber_control) {
        CoopPair held;
        if (!coop_read(controller + CONTROLLER_SUBSCRIBER, &held, sizeof held) || held.object != t.subscriber) return 1;
        if (!coop_shared_lock(c, held.control)) return 1;
        t.subscriber_control = held.control;
    }
    if (!t.told_ready && phase() == PHASE_STARTING) {
        // A room that was just made has the settings' default value; the service would send it, then "ready".
        CoopTopicValue first = {0};
        if (!t.first_given && !deliver(c, &first)) {
            t.failed = 1;
            return 0;
        }
        t.first_given = t.told_ready = 1;
        callback(c, 1, 0);
    }
    return 1;
}

int coop_topic_receive(Cpu *c, const CoopTopicValue *value) {
    return coop_topic_ready() && deliver(c, value);
}

// publish(context, topic, properties), an operation returned at x8.
int rt_coop_topic_publish(Cpu *c) {
    if (!here(atomic_load(&t.on) && c->x[0] == t.context.object)) return 0;
    uint64_t out = c->x[8], properties = c->x[2];
    coop_topic_done(c, 0);      // a publication still under way is overtaken by this one
    CoopTopicValue value = {
        .can_join = (uint8_t)(coop_call(c, COOP_MAIN(0xca4f14), properties, COOP_MAIN(0x17cfc8a), 0, 0, 0) & 1),
        .in_progress = (uint8_t)(coop_call(c, COOP_MAIN(0xca4f14), properties, COOP_MAIN(0x1781948), 0, 0, 0) & 1),
        .flag = (uint8_t)(coop_call(c, COOP_MAIN(0xca4f14), properties, COOP_MAIN(0x17e08b5), 0, 0, 0) & 1),
    };
    CoopPair operation = coop_operation_new(COOP_OPERATION_PENDING);
    if (operation.object) {
        t.publication = operation;
        t.value = value;
        t.to_take = 1;
        coop_shared_own(operation);     // the game's, beside ours
    }
    write_pair(out, 0, operation);
    return 1;
}
int coop_topic_take(CoopTopicValue *out) {
    if (!t.to_take) return 0;
    *out = t.value;
    t.to_take = 0;
    return 1;
}
void coop_topic_done(Cpu *c, int published) {
    if (!t.publication.object) return;
    coop_operation_set(t.publication, published ? COOP_OPERATION_DONE : COOP_OPERATION_FAILED);
    coop_shared_release(c, &t.publication);
    t.to_take = 0;
}

int coop_topic_close(Cpu *c) {
    if (!atomic_load(&t.on)) return 1;
    coop_topic_done(c, 0);
    if (!t.subscriber_control || !coop_shared_owners((CoopPair){t.subscriber, t.subscriber_control})) return 1;
    uint64_t handle = t.subscriber + SUBSCRIBER_SUBSCRIPTION;
    if (coop_u64(handle, 0) == t.cancel.object) coop_call(c, COOP_MAIN(0x1046bc0), handle, 0, 0, 0, 0);
    // What is queued runs in the subscriber's own update; then the game's own unregister.
    if (coop_u64(t.subscriber, SUBSCRIBER_WORK) || coop_u64(t.subscriber, SUBSCRIBER_CALLS) ||
        coop_u8(t.subscriber, SUBSCRIBER_BUSY)) return 0;
    if (coop_u64(t.subscriber, SUBSCRIBER_CONTEXT)) coop_call(c, COOP_MAIN(0x4d9af0), t.subscriber, 0, 0, 0, 0);
    return 1;
}

void coop_topic_free(Cpu *c) {
    if (!atomic_load(&t.on)) return;
    coop_topic_done(c, 0);
    for (int i = 0; i < t.copies; i++)
        if (scratch()->callback[i][0] == COOP_MAIN(kinds[i].copy))
            coop_call(c, COOP_MAIN(kinds[i].destroy), coop_address(scratch()->callback[i]), 0, 0, 0, 0);
    t.copies = 0;
    CoopPair subscriber = {t.subscriber, t.subscriber_control};
    t.subscriber = t.subscriber_control = 0;
    coop_shared_release(c, &subscriber);
    atomic_store(&t.on, 0);
    coop_shared_release(c, &t.cancel);
    coop_shared_release(c, &t.context);     // the room and the topic's part go with it, when the game lets go too
    t.room = t.topic = (CoopPair){0, 0};
}
