// Lifts in a co-op room (docs/sim-online/world.md, "Lifts").
//
// A lift is three kinds of object: its consoles, its gates and its platform (vtable main+0x1c4e660). The platform's
// state function is at +0x138, run each frame by its update main+0x38fdc8. It rests in one of two states, whose
// addresses the image keeps at main+0x1d59cd8 (main+0x38fecc) and main+0x1d59ce0 (main+0x38ff54); a ride is asked for
// by a request byte, +0x151 in the first and +0x150 in the second, which the console's event script command
// main+0x3edcb0 sets on the game whose player pressed; the moving state main+0x39081c then waits for the platform's
// model (the actor main+0x38b980 gives) to leave an end and travels in main+0x390da0 or main+0x390a4c, which end with
// the model's resting animation (main+0x18cb94(model, 0x1ca, 1 or 0), main+0x18cb88(model, 0)). Where it rests is
// written to a game flag (type 1, key + 0x9c19, main+0x38fbd0), which is how a save keeps it, and at load the set-up
// state main+0x390664 (its address at main+0x1d59cc0) reads that flag and sets the platform, its gates and consoles.
// Nothing tells another game's platform: in an online mission no second player stands at a lift of the open world.
// The game does carry the model's ride to another game's model of that lift sometimes, but not that game's platform:
// it stays in its resting state, its gates and consoles and flag as they were, and the players there are carried by a
// model whose object does not know it moved.
//
// So each game tells the others, for each platform it runs, where it rests and how many rides of its own began and
// ended (coop_game.c sends them), and a game whose platform rests acts on another's, at the platform's update:
// - the other's ride ended in another place, and this game's model is there too (the game carried the ride): the
//   platform takes that place, by the flag that resting state writes (main+0xc94a0, no notify) and the set-up state,
//   and the model gets the arrival's resting animation, which only a game whose own platform rode gives it (without
//   it the next ride starts nothing);
// - the other's ride was not carried to this model (it still stands at this platform's end, a moment after the other
//   began, or after it ended): this platform rides too, by the request byte its resting state acts on;
// - a request byte that is set while this model is already riding (the two players pressed at once) asks for the
//   ride that is already happening: it is cleared, or the platform would wait at the wrong end.
// A game that joins takes the owner's resting place by the set-up once, when it first sees it; the owner's lift does
// not change because a game joins. Rides made for another game's ride are not counted, so they are not answered in
// turn.
#include "coop_lift.h"
#include "hooks.h"

#include <stdatomic.h>
#include <string.h>

#include "coop_guest.h"
#include "coop_wire.h"

enum { STATIONS = COOP_MAX_PEERS };

static atomic_int on;
static uint32_t thread;
static unsigned self, owner;

// This game's platforms, by key: where each rests, the counts told, and what the update keeps of its own rides.
static struct {
    CoopLift lift;
    uint64_t updated;               // the last update of the platform; 0: the record is free
    uint8_t rest;                   // where it rested before its ride
    uint8_t rode;                   // its state machine is in a ride now
    uint8_t echo;                   // that ride was asked for by us, for another game's ride: not counted
} own[COOP_LIFTS];

// The others' platforms as they told them, and what this game has seen of each.
static CoopLift other[STATIONS + 1][COOP_LIFTS];
static struct {
    uint16_t key;
    uint8_t valid, rides, starts, begun;
    uint64_t begun_ms;
} seen[STATIONS + 1][COOP_LIFTS];
static unsigned lines;

void coop_lift_start(unsigned self_station, unsigned owner_station) {
    memset(own, 0, sizeof own), memset(other, 0, sizeof other), memset(seen, 0, sizeof seen);
    lines = 0;
    self = self_station, owner = owner_station, thread = plat_thread_id();
    atomic_store_explicit(&on, 1, memory_order_release);
}
void coop_lift_stop(void) { atomic_store_explicit(&on, 0, memory_order_release); }

unsigned coop_lift_own(uint8_t out[COOP_LIFTS * COOP_LIFT_BYTES], uint64_t now) {
    unsigned n = 0;
    for (unsigned i = 0; i < COOP_LIFTS; i++) {
        if (!own[i].updated) continue;
        if (now - own[i].updated > COOP_LIFT_GONE_MS) {
            own[i].updated = 0;
            continue;
        }
        coop_lift_encode(&own[i].lift, out + COOP_LIFT_BYTES * n++);
    }
    return n;
}

void coop_lift_given(unsigned station, const uint8_t *records, unsigned count) {
    if (station < 1 || station > STATIONS) return;
    memset(other[station], 0, sizeof other[station]);
    for (unsigned i = 0, n = 0; i < count && n < COOP_LIFTS; i++)
        if (coop_lift_decode(records + COOP_LIFT_BYTES * i, &other[station][n])) n++;
}
void coop_lift_left(unsigned station) {
    if (station < 1 || station > STATIONS) return;
    memset(other[station], 0, sizeof other[station]), memset(seen[station], 0, sizeof seen[station]);
}

// ---- the platform
static int key_of(uint64_t platform, uint16_t *key) {
    uint32_t k = coop_u32(coop_u64(platform, 0x70), 0);
    *key = (uint16_t)k;
    return k && k <= UINT16_MAX;
}
static unsigned place_of(uint64_t platform, uint64_t state) {
    uint64_t a = 0, b = 0;      // the two resting states' addresses as the image keeps them
    if (!coop_read(COOP_MAIN(0x1d59cd8), &a, 8) || !coop_read(COOP_MAIN(0x1d59ce0), &b, 8) || !a || !b)
        return COOP_LIFT_NONE;
    if (coop_u64(platform, 0x140)) return COOP_LIFT_BUSY;     // a resting state that is being left
    return state == a ? COOP_LIFT_A : state == b ? COOP_LIFT_B : COOP_LIFT_BUSY;
}
static uint64_t model_of(Cpu *c, uint64_t platform) {
    uint64_t actor = coop_call(c, COOP_MAIN(0x38b980), platform, 0, 0, 0, 0);
    return coop_pointer(actor) && coop_u64(actor, 0x20) ? actor : 0;
}
// Where the model says it is: the first resting state rests where it answers 0xcf, the second where it answers 0xd0.
static unsigned model_place(Cpu *c, uint64_t platform) {
    uint64_t actor = model_of(c, platform);
    if (!actor) return COOP_LIFT_NONE;
    if (coop_call(c, COOP_MAIN(0x1f81c8), actor, 0xcf, 0, 0, 0) & 1) return COOP_LIFT_A;
    if (coop_call(c, COOP_MAIN(0x1f81c8), actor, 0xd0, 0, 0, 0) & 1) return COOP_LIFT_B;
    return COOP_LIFT_BUSY;
}
static unsigned request_byte(unsigned place) { return place == COOP_LIFT_A ? 0x151 : 0x150; }

static void note(const char *what, uint16_t key, unsigned station, unsigned place, unsigned to) {
    if (lines++ < 64) rt_log("coop: lift %u rests at %u; station %u's at %u: %s", key, place, station, to, what);
}
// The platform takes the place to: the flag its resting state there writes (main+0x38fbd0 writes (data+0x8c == 0) ^
// argument, the first resting state passes 1 and the second 0), and the set-up state, which the update runs next.
static int take_place(Cpu *c, uint64_t platform, uint16_t key, unsigned to) {
    uint64_t data = coop_u64(platform, 0x70), setup = 0;
    uint8_t reversed = 0;
    if (!coop_pointer(data) || !coop_read(data + 0x8c, &reversed, 1) || !coop_read(COOP_MAIN(0x1d59cc0), &setup, 8) ||
        !setup)
        return 0;
    unsigned value = (unsigned)((reversed == 0) ^ (to == COOP_LIFT_A)) & 1u;
    coop_call(c, COOP_MAIN(0xc94a0), 1, (uint64_t)key + 0x9c19, value, 0, 0);
    *(volatile uint64_t *)(uintptr_t)(platform + 0x138) = setup;
    *(volatile uint64_t *)(uintptr_t)(platform + 0x140) = 0;
    return 1;
}
// What the riding game's arrival state does to its model, for the place to.
static void arrive(Cpu *c, uint64_t platform, unsigned to) {
    uint64_t actor = model_of(c, platform);
    if (!actor) return;
    coop_call(c, COOP_MAIN(0x18cb94), actor, 0x1ca, to == COOP_LIFT_A, 0, 0);
    coop_call(c, COOP_MAIN(0x18cb88), actor, 0, 0, 0, 0);
}
static void ride(uint64_t platform, unsigned slot, unsigned place) {
    *(volatile uint8_t *)(uintptr_t)(platform + request_byte(place)) = 1;
    own[slot].echo = 1;
}

// One other game's platform of this key. 1 when this platform was changed (nothing more this update).
static int follow(Cpu *c, uint64_t platform, unsigned slot, unsigned s, const CoopLift *o, uint64_t now) {
    CoopLift *me = &own[slot].lift;
    unsigned place = me->place, k = COOP_LIFTS;
    for (unsigned i = 0; i < COOP_LIFTS; i++) {
        if (seen[s][i].valid && seen[s][i].key == me->key) {
            k = i;
            break;
        }
        if (k == COOP_LIFTS && !seen[s][i].valid) k = i;
    }
    if (k == COOP_LIFTS) return 0;
    int resting = place == COOP_LIFT_A || place == COOP_LIFT_B;
    int other_resting = o->place == COOP_LIFT_A || o->place == COOP_LIFT_B;
    int known = seen[s][k].valid && seen[s][k].key == me->key;
    if (!known) seen[s][k].starts = o->starts, seen[s][k].begun = 0;
    if (known && o->starts != seen[s][k].starts)
        seen[s][k].starts = o->starts, seen[s][k].begun = 1, seen[s][k].begun_ms = now;
    if (known && seen[s][k].begun && now - seen[s][k].begun_ms > COOP_LIFT_GRACE_MS) {
        seen[s][k].begun = 0;
        if (coop_lift_begun(place, resting ? model_place(c, platform) : COOP_LIFT_BUSY, o->place == COOP_LIFT_BUSY) ==
            COOP_LIFT_RIDE) {
            ride(platform, slot, place);
            note("its ride began and did not reach this model; this platform rides too", me->key, s, place, o->place);
            return 1;
        }
    }
    int take = coop_lift_take(s == owner && self != owner, known, seen[s][k].rides, o->rides, resting, other_resting,
                              place != o->place);
    if (take == COOP_LIFT_TAKE_WAIT) return 0;
    if (take == COOP_LIFT_TAKE_NOTE || !known) {
        seen[s][k].key = me->key, seen[s][k].rides = o->rides, seen[s][k].valid = 1;
        if (take == COOP_LIFT_TAKE_TAKE && take_place(c, platform, me->key, o->place)) {
            note("first sight of the owner's lift; this platform takes its place", me->key, s, place, o->place);
            return 1;
        }
        return 0;
    }
    switch (coop_lift_ended(place, o->place, model_place(c, platform))) {
    case COOP_LIFT_SETUP:
        seen[s][k].rides = o->rides;
        arrive(c, platform, o->place);
        take_place(c, platform, me->key, o->place);
        note("its ride ended there and this model is there too; this platform takes the place", me->key, s, place,
             o->place);
        return 1;
    case COOP_LIFT_RIDE:
        seen[s][k].rides = o->rides;
        ride(platform, slot, place);
        note("its ride ended and did not reach this model; this platform rides too", me->key, s, place, o->place);
        return 1;
    default:
        return 0;       // the model is between the ends: again at the next update
    }
}

void rt_coop_lift(Cpu *c) {
    if (!atomic_load_explicit(&on, memory_order_acquire) || thread != plat_thread_id()) return;
    uint64_t platform = c->x[0], state = coop_u64(platform, 0x138), now = plat_now_ms();
    uint16_t key = 0;
    unsigned place = state ? place_of(platform, state) : COOP_LIFT_NONE, slot = COOP_LIFTS;
    if (!key_of(platform, &key) || !place) return;
    // a key keeps its record, and its counts, while no other key needs it; a free one, or one that is gone, takes a
    // new key
    for (unsigned i = 0; i < COOP_LIFTS && slot == COOP_LIFTS; i++)
        if (own[i].lift.key == key) slot = i;
    for (unsigned i = 0; i < COOP_LIFTS && slot == COOP_LIFTS; i++)
        if (!own[i].updated || now - own[i].updated > COOP_LIFT_GONE_MS) slot = i;
    if (slot == COOP_LIFTS) return;
    if (!own[slot].updated || now - own[slot].updated > COOP_LIFT_GONE_MS || own[slot].lift.key != key) {
        // loaded again: where it rests now is no ride
        uint8_t starts = own[slot].lift.key == key ? own[slot].lift.starts : 0;
        uint8_t rides = own[slot].lift.key == key ? own[slot].lift.rides : 0;
        memset(&own[slot], 0, sizeof own[slot]);
        own[slot].lift = (CoopLift){.key = key, .starts = starts, .rides = rides};
    }
    own[slot].updated = now;
    CoopLift *me = &own[slot].lift;
    // a ride has begun when the state machine travels; the moving state alone is none (without an answer of the model
    // it goes back to resting)
    int travelling = state == COOP_MAIN(0x390da0) || state == COOP_MAIN(0x390a4c);
    if (travelling && !own[slot].rode) {
        own[slot].rode = 1;
        if (!own[slot].echo) me->starts = (uint8_t)((me->starts + 1) & 63u);
    }
    int resting = place == COOP_LIFT_A || place == COOP_LIFT_B;
    if (resting) {
        uint8_t asked = coop_u8(platform, request_byte(place)) ? 1 : 0;
        if (asked && model_place(c, platform) != place) {
            *(volatile uint8_t *)(uintptr_t)(platform + request_byte(place)) = 0;
            if (lines++ < 64) rt_log("coop: lift %u: a request while its model rides another game's ride is cleared",
                                     key);
        }
        if (own[slot].rode) {
            if (!own[slot].echo && own[slot].rest && own[slot].rest != place) me->rides++;
            own[slot].echo = 0;
        } else if (own[slot].echo && !coop_u8(platform, 0x150) && !coop_u8(platform, 0x151)) {
            own[slot].echo = 0;     // the resting state cleared the request: no ride came of it
        }
        own[slot].rode = 0, own[slot].rest = (uint8_t)place;
    }
    if (me->place != place && lines++ < 64)
        rt_log("coop: lift %u: %u -> %u (1, 2 resting, 3 moving or waiting); rides of its own begun %u, ended %u", key,
               me->place, place, me->starts, me->rides);
    me->place = (uint8_t)place;
    for (unsigned s = 1; s <= STATIONS; s++) {
        if (s == self) continue;
        for (unsigned i = 0; i < COOP_LIFTS; i++)
            if (other[s][i].key == key && other[s][i].place) {
                if (follow(c, platform, slot, s, &other[s][i], now)) return;
                break;
            }
    }
}
