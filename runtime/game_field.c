// What features that draw on the field or count what happens there share (game_field.h): the mods' toast cards and
// enemy.defeated. The hooks are recomp/field.py's; the addresses are game version 2.0.0's, and on another build nothing
// here runs.
#include "cfg.h"
#include "game_field.h"
#include "game_watch.h"
#include "hooks.h"
#include "host.h"
#include "mod_events.h"
#include <stdatomic.h>

// What hides the field's HUD:
// - the game's map or main menu: its screen mode, [main+0x1fefb70] + 0xb0, is 4 (0 on
//   the field). Other values seen: 7 for a moment after each defeat (the battle spoils window's turn, shown or not), 32
//   once while the save loads; the HUD stays for those.
// - a cutscene (the game's event state main+0x1fefaf4 is 2 or more, as frame_rate.c reads it) or a movie
enum { SCREEN_OBJ = 0x1fefb70, SCREEN_MODE = 0xb0, SCREEN_MENU = 4, EVENT_STATE = 0x1fefaf4, EVENT_CUTSCENE = 2 };
static atomic_int away;
static atomic_uint presents;
int field_hud_away(void) { return atomic_load(&away); }
const char *field_hud_why(uint32_t mode, uint32_t event, int movie) {
    return mode == SCREEN_MENU ? "map or menu" : event >= EVENT_CUTSCENE ? "cutscene" : movie ? "movie" : NULL;
}

void rt_field_update(void) {
    static uint64_t base;
    atomic_fetch_add(&presents, 1);
    if (!mod_toast_pending() || !rt_world_loaded()) {   // nobody asks; 0 on another game build
        atomic_store(&away, 0);
        return;
    }
    if (!base) {
        const RtLoaded *m = ldr_module(0);
        if (!m) return;
        base = m->base;
    }
    const uint64_t so = LD64(base + SCREEN_OBJ);
    const uint32_t mode = so ? LD32(so + SCREEN_MODE) : 0;
    const char *why = field_hud_why(mode, LD32(base + EVENT_STATE), movie_playing());
    if ((why != NULL) == atomic_load(&away)) return;
    atomic_store(&away, why != NULL);
    rt_log("field: %s%s", why ? why : "back on the field", why ? ": the HUD is away" : "");
}

// The game's own top-left notices (titles, achievements, division news) are one window, main+0x8ec808 its update while it
// works through them: x0 + 0x6a is its state (0 = nothing up), + 0x58 how many wait. The time it was last busy says
// whether one is up, and the presents since then: after a hitch the time alone has run out before the game had a frame to
// say it is still busy.
enum { NOTICE_STATE = 0x6a, NOTICE_WAITING = 0x58, NOTICE_HOLD_MS = 300, NOTICE_HOLD_FRAMES = 6 };
static _Atomic uint64_t notice_ms;
static atomic_uint notice_present;
void rt_field_notice(Cpu *c) {
    if (LD16(c->x[0] + NOTICE_STATE) || LD64(c->x[0] + NOTICE_WAITING))
        atomic_store(&notice_present, atomic_load(&presents)), atomic_store(&notice_ms, kern_now_ns() / 1000000);
}
int field_notice_up(void) {
    const uint64_t busy = atomic_load(&notice_ms);
    return busy && (kern_now_ns() / 1000000 < busy + NOTICE_HOLD_MS ||
                    atomic_load(&presents) - atomic_load(&notice_present) < NOTICE_HOLD_FRAMES);
}

// The game reported a defeated enemy (w1 = its CHR_EnList row). Its kind is the family, or the row for an enemy the game
// counts under none.
void rt_field_defeat(Cpu *c) {
    const uint32_t enemy = (uint32_t)c->x[1], family = game_watch_family_take();   // noted just before (game_watch.c)
    const uint32_t fam = family >= 512 && family < 1024 ? family : 0;
    const uint32_t ev[3] = {enemy, fam, fam ? fam : 0x10000u | enemy};
    mod_event_fire(MOD_EV_ENEMY_DEFEATED, ev, 3);
}
