// Lifts in a co-op room: each game's lift platforms told to the others, so the players ride one lift
// (runtime/coop_lift.c, docs/sim-online/world.md "Lifts").
#ifndef COOP_LIFT_H
#define COOP_LIFT_H

#include <stdint.h>

#include "cpu.h"

enum {
    COOP_LIFTS = 12,            // platforms of one game told at once: the ones it runs now (one lift has one)
    COOP_LIFT_BYTES = 4,        // per platform on the wire
    // where a platform is: resting in one of the game's two resting states, or anything else (riding, waiting)
    COOP_LIFT_NONE = 0, COOP_LIFT_A = 1, COOP_LIFT_B = 2, COOP_LIFT_BUSY = 3,
    // a platform this game has not updated for this long is gone (its area unloaded)
    COOP_LIFT_GONE_MS = 4000,
    // how long a game waits after another game's ride began before its own platform rides, when the game did not
    // carry that ride to this game's platform model: the game's own carried ride showed on the other model 110 to 180
    // ms after the start in the sessions this was measured in
    COOP_LIFT_GRACE_MS = 600,
};

// One platform of a game: its key (the first word of its data, the same on every game), where it rests, and how many
// rides of that game's own state machine have begun (modulo 64) and ended (modulo 256); only a change of the two
// counts matters. place 0: no platform.
typedef struct {
    uint16_t key;
    uint8_t place, starts, rides;
} CoopLift;

static inline void coop_lift_encode(const CoopLift *p, uint8_t out[COOP_LIFT_BYTES]) {
    out[0] = (uint8_t)p->key, out[1] = (uint8_t)(p->key >> 8);
    out[2] = (uint8_t)((p->place & 3u) | (p->starts & 63u) << 2), out[3] = p->rides;
}
static inline int coop_lift_decode(const uint8_t in[COOP_LIFT_BYTES], CoopLift *p) {
    p->key = (uint16_t)(in[0] | in[1] << 8), p->place = in[2] & 3u, p->starts = in[2] >> 2, p->rides = in[3];
    return p->key && p->place != COOP_LIFT_NONE;
}

// What a resting platform does about another game's platform of its key.
enum { COOP_LIFT_WAIT = 0, COOP_LIFT_RIDE = 1, COOP_LIFT_SETUP = 2, COOP_LIFT_NOTHING = 3 };
// The other game's ride began COOP_LIFT_GRACE_MS ago. own: where this platform rests; model: where its model answers
// (A or B at an end, anything else between them). RIDE when the model still stands at this platform's own end while
// the other one rides: the game did not carry the ride over.
static inline int coop_lift_begun(unsigned own, unsigned model, int other_riding) {
    if (own != COOP_LIFT_A && own != COOP_LIFT_B) return COOP_LIFT_NOTHING;     // riding already (both pressed)
    return other_riding && model == own ? COOP_LIFT_RIDE : COOP_LIFT_NOTHING;
}
// The other game's ride ended at other. SETUP: the model is there already (the game carried the ride over), so only
// the object takes that place; RIDE: the model is still at this end (not carried over); WAIT: the model is between.
static inline int coop_lift_ended(unsigned own, unsigned other, unsigned model) {
    if (own == other) return COOP_LIFT_NOTHING;
    return model == other ? COOP_LIFT_SETUP : model == own ? COOP_LIFT_RIDE : COOP_LIFT_WAIT;
}
// Whether this game takes the other's resting place. WAIT: not yet, one of the two is not resting. NOTE: remember the
// other's ride count, take nothing. TAKE: remember it and take the other's place.
// - first sight: a game that joined takes the owner's place if they differ; the owner and a joiner beside another
//   joiner only note (the owner's world does not change because a game joins);
// - after that: only when a ride has ended on the other game since, and then if the places differ.
enum { COOP_LIFT_TAKE_WAIT = 0, COOP_LIFT_TAKE_NOTE = 1, COOP_LIFT_TAKE_TAKE = 2 };
static inline int coop_lift_take(int from_owner, int seen_before, unsigned seen_rides, unsigned other_rides,
                                 int own_resting, int other_resting, int differ) {
    if (!seen_before && !from_owner) return COOP_LIFT_TAKE_NOTE;
    if (seen_before && seen_rides == other_rides) return COOP_LIFT_TAKE_NOTE;
    if (!own_resting || !other_resting) return COOP_LIFT_TAKE_WAIT;
    return differ ? COOP_LIFT_TAKE_TAKE : COOP_LIFT_TAKE_NOTE;
}

// The session's side, on the co-op controller's thread. coop_lift_start: a session with this game at station self and
// the owner at owner; coop_lift_stop: none (the hook does nothing then).
void coop_lift_start(unsigned self, unsigned owner);
void coop_lift_stop(void);
// This game's platforms to tell the others, encoded; returns how many (0: none, which coop_game.c tells once, so the
// others forget them).
unsigned coop_lift_own(uint8_t out[COOP_LIFTS * COOP_LIFT_BYTES], uint64_t now);
// The platforms of the game at station, as it told them last (count records); 0 records: it runs none.
void coop_lift_given(unsigned station, const uint8_t *records, unsigned count);
void coop_lift_left(unsigned station);

// Hook at the entry of the platform's update, main+0x38fdc8(platform).
void rt_coop_lift(Cpu *c);

#endif
