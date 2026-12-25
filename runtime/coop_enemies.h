// The room owner's enemies on the other games (runtime/coop_enemies.c, docs/sim-online/enemies.md).
#ifndef COOP_ENEMIES_H
#define COOP_ENEMIES_H

#include <stdint.h>

#include "cpu.h"

enum {
    COOP_ENEMIES_OWNED = 256,   // the owner's enemies whose objects this game updates
    COOP_ENEMIES_COPIES = 128,  // the owner's enemies a game that joined knows of (it can show 64, the game's list)
    COOP_ENEMIES_BUILDS = 4,    // copies built in one update at most
    COOP_ENEMIES_SPAWNED = 128, // bodies spawned locally whose placement is noted
};

int coop_enemies_register(void);        // once; 0 without memory
// A session with this game at station self and the owner at owner, on the game's controller.
void coop_enemies_begin(uint64_t controller, unsigned self, unsigned owner);
// Each update while the session is up; actor: this game's player, 0 while it is not in the world.
void coop_enemies_update(Cpu *c, uint64_t actor);
// A joined game hears that the owner's world went down (a load, a game over): its player leaves the owner's battles,
// whose rows are gone with that world (coop_enemies.c).
void coop_enemies_owner_down(Cpu *c, uint64_t actor);
// The end: the owner's enemies keep their bodies and lose their objects, a joining game's copies are retired. 1 when
// done; attached: the game's session still holds the objects.
int coop_enemies_end(Cpu *c, int attached);
// A joined game: the handles of the owner's enemies' copies that stand now, at most `most`; how many.
unsigned coop_enemies_copies(uint32_t *out, unsigned most);

// Hooks: a placement's spawning update main+0x383e40 (1: the function does not run), the spawn main+0x384c60 (1:
// answered, the function does not run), the body factory main+0xfcc90, the placement's set-up main+0x384f70 and the
// enemy object's step after a read, main+0x43b77c.
int rt_coop_enemy_placement(Cpu *c);
int rt_coop_enemy_spawn(Cpu *c);
void rt_coop_enemy_body(Cpu *c);
void rt_coop_enemy_placed(Cpu *c);
void rt_coop_enemy_read(Cpu *c);

#endif
