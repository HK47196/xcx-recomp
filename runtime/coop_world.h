// The world state the room's owner gives the other games: its clock and its weather (docs/sim-online/world.md).
#ifndef XCX_COOP_WORLD_H
#define XCX_COOP_WORLD_H

#include "cpu.h"
#include <stdint.h>

enum {
    COOP_WORLD_DAY = 1440,      // minutes in the game's day
    // Two clocks that run at the same rate are a minute apart around each minute's turn; a set-time call there would
    // run the game's time listeners every game minute. A difference of two minutes is a real one.
    COOP_WORLD_MINUTES_APART = 2,
};

typedef struct {
    uint16_t minute;        // of the day, 0 to COOP_WORLD_DAY - 1
    uint16_t weather;       // the weather type; 0: the game has none yet
} CoopWorld;

// This game's clock and weather. 0 while either is not there, as during a load.
int coop_world_read(CoopWorld *now);

// Gives this game the clock and the weather of want where they differ, with the game's own routines. Returns what it
// changed: COOP_WORLD_SET_CLOCK, COOP_WORLD_SET_WEATHER.
enum { COOP_WORLD_SET_CLOCK = 1, COOP_WORLD_SET_WEATHER = 2 };
unsigned coop_world_apply(Cpu *c, const CoopWorld *want);

// A place in the world: the zone (0: not known, or the open sea), the position and the way the party faces, in the
// game's degrees (0 is +z, 90 is +x).
typedef struct {
    uint32_t zone;
    float p[3];
    float facing;
} CoopPlace;

// Where this game's party leader is, on foot or in the Skell they pilot. 0 with no player (the title, a load).
int coop_world_place(CoopPlace *at);
// Asks for this game's party to travel there, or to make the game's fast travel to a skip travel id, at the game's next
// frame update. 0 when it cannot be asked for now (another move waits); ask again later.
int coop_world_go(const CoopPlace *to);
int coop_world_go_skip(uint32_t skip_travel_id);
// The travel asked for last: COOP_GO_WAITING while it waits for the frame that makes it, COOP_GO_NEAR when it moved
// the player within its zone (made at once, no load), COOP_GO_LOAD when it was a map jump or a fast travel (a load),
// COOP_GO_NONE when its frame came and no move was made (the dev warp had no player or no guest memory to move).
enum { COOP_GO_WAITING = -1, COOP_GO_NONE = 0, COOP_GO_NEAR = 1, COOP_GO_LOAD = 2 };
int coop_world_went(void);
// How many fast travels this game's player made from the map, and the skip travel id of the last one.
unsigned coop_world_map_travels(uint32_t *last_id);
// 1 while this game runs its game over: the party is down and the game takes it back to a landmark.
int coop_world_game_over(void);

// Whether the clock at minute have is to be set to minute want: COOP_WORLD_MINUTES_APART or more, the shorter way
// round midnight.
static inline int coop_world_clock_differs(unsigned want, unsigned have) {
    if (want >= COOP_WORLD_DAY || have >= COOP_WORLD_DAY) return 0;
    unsigned d = want > have ? want - have : have - want;
    if (d > COOP_WORLD_DAY / 2) d = COOP_WORLD_DAY - d;
    return d >= COOP_WORLD_MINUTES_APART;
}

#endif
