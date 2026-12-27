// The chest a defeated enemy leaves: mods can raise the chance of a better one (docs/mod-logic.md, "Answers").
//
// main+0x84d04 rolls the rank of each chest (an enemy can leave several, each with its roll; its one caller is the spoils
// record maker, main+0x84bc0). w1 is the enemy's DRP_BoxTable row, w2 the bonus the game gives this roll in percentage
// points, added to every rank's chance from DRP_LotRankTable: a chance stops at 100 and one of 0 stays 0. The hook
// (recomp/field.py) runs before it and adds what the mods answer to "chest-bonus" to w2, so mods only shift the odds the
// game already rolls: an enemy never leaves a rank it can't drop. With no answer w2 is not touched.
#include "hooks.h"
#include "host.h"
#include "mod_events.h"
#include "mod_rules.h"
#include "test_hooks.h"

void rt_chest_roll(Cpu *c) {
    const uint32_t add = mod_answer(MOD_Q_CHEST_BONUS), own = (uint32_t)c->x[2];
    if (add) c->x[2] = own + add;
    if (TEST_HOOKS_ON() && mod_events_test_log())
        rt_log("chest roll: test: table row %u, the game's bonus %d, the mods' %u, rolled with %d", (uint32_t)c->x[1] & 0xffff,
               (int32_t)own, add, (int32_t)(uint32_t)c->x[2]);
}
