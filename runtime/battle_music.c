// Battle music (XCX_BATTLE_MUSIC, the Sound tab's row): original | big_fights. Big fights only leaves the field's music
// playing through an ordinary fight; Tyrants, bosses, fights with a track of their own and scripted fights inside a battle
// lock keep theirs.
//
// Overdrive music (XCX_OVERDRIVE_MUSIC, the row under it): original | battle_track. Keep battle track skips the
// director's call that plays Overdrive's theme on the music manager's third player (main+0xdc05c), so the fight's own
// track plays on at full volume.
//
// The game's music manager has four layers: 0 the field, 1 the battle, 2 events, 3 the result and other special screens.
// Bit 1 of a layer's flags says it is active, and main+0xdb914 plays the highest active one. The battle director
// (*(main+0x1dfc978)) activates layer 1 and keeps the fight's rank at +0x260: 1 ordinary, 2 a Tyrant, 3 a boss, 4 special.
// A new enemy only raises the rank, and a raised rank activates the layer again. So the hook (recomp/battle_music.py)
// takes layer 1's active bit off before the pick while the fight is ordinary, and the rest is the game's own: a Tyrant
// joining the fight starts its track.
//
// Rank 1 alone is not enough: a quarter of the enemy table has rank 1 and a track of its own (Telethia, for one). The
// director keeps the file name of the enemy's track at +0x2e8, so the fight is ordinary only with one of the four names
// the two common rows of the battle music table use. Some story fights use those too; they run inside a battle lock (map
// object type 0x15, its byte +0x158 says on), so a lock keeps the music as well. The game's own lock count
// (main+0x26e1950) is not used: only the script commands change it, and a lock also ends without them. Locks without an
// id are barriers of the area, on from its load; no fight belongs to them, so they don't count.
#include "cfg.h"
#include "hooks.h"
#include "host.h"
#include "romfs_mods.h"
#include <stdint.h>
#include <string.h>

extern const char rt_game_name[];

enum {
    DIRECTOR = 0x1dfc978,   // the battle director's pointer
    DIR_FLAGS = 0x3c,       // in it, u32
    DIR_SPECIAL = 0x400,    // a track of the fight's own is set
    DIR_RANK = 0x260,       // u32
    RANK_ORDINARY = 1,
    DIR_TRACK = 0x2e8,      // char[]: the file name of the enemy's track
    LOCK_ID = 8,            // in a battle lock, u32: what a script or a mission starts it by
    LOCK_ON = 0x158,        // byte
    BATTLE_FLAGS = 0xf0,    // in the music manager, u32: layer 1's flags
    ACTIVE = 2,
};

static int on;               // big fights only
static int od_keep;          // Overdrive music: keep the battle track
static uint64_t base;        // main's, set before on
static unsigned cfg_seen = ~0u;
static int locks;            // battle locks with an id that are on
static int other_build;      // not the build the hook is for: nothing to do

int rt_battle_music_available(void) { return !strcmp(rt_game_name, "2.0.0"); }   // the build the hook is for

// Every present: the setting, read again when the settings change.
void rt_battle_music_update(void) {
    if (!base) {
        if (other_build) return;
        if (!rt_battle_music_available()) { other_build = 1; return; }
        const RtLoaded *m = ldr_module(0);
        if (!m) return;
        base = m->base;
    }
    // No fight runs at the title: a count a lock left behind (an end the hook never saw) ends there. Locks start from the
    // area's scripts once its files are loaded, after the world's first files flip romfs_game_in_world back to 1, and
    // the exchange only clears the count it read.
    int n = __atomic_load_n(&locks, __ATOMIC_ACQUIRE);
    if (n && !romfs_game_in_world()) __atomic_compare_exchange_n(&locks, &n, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    unsigned v = cfg_version();
    if (v == cfg_seen) return;
    cfg_seen = v;
    int want = !strcmp(cfg_value("XCX_BATTLE_MUSIC"), "big_fights");
    if (want != on) {
        rt_log("battle music: %s", want ? "big fights only" : "original");
        __atomic_store_n(&on, want, __ATOMIC_RELEASE);
    }
    int keep = !strcmp(cfg_value("XCX_OVERDRIVE_MUSIC"), "battle_track");
    if (keep != od_keep) {
        rt_log("overdrive music: %s", keep ? "keep battle track" : "original");
        __atomic_store_n(&od_keep, keep, __ATOMIC_RELEASE);
    }
}

// Before a battle lock (x0) starts or ends. The game's functions return at once when it already is that way. Every end
// goes through the hooked function, the lock object's own teardown included (main+0x3894f0, from its vtable), so an
// area unload or a save load during a scripted fight brings the count back down as well.
void rt_battle_music_lock(Cpu *c, int start) {
    int is_on = *(volatile uint8_t *)(c->x[0] + LOCK_ON) != 0;
    if (is_on == start) return;
    if (!*(volatile uint32_t *)(c->x[0] + LOCK_ID)) return;
    if (start) { __atomic_add_fetch(&locks, 1, __ATOMIC_RELEASE); return; }
    // an end never takes the count below 0 (a lock that was on before the hook saw it start)
    int n = __atomic_load_n(&locks, __ATOMIC_ACQUIRE);
    while (n > 0 && !__atomic_compare_exchange_n(&locks, &n, n - 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
}

static int ordinary_fight(uint64_t d) {
    static const char *const tracks[] = {"x45_00", "x07_01", "x46_00", "x48_00"};
    if (*(volatile uint32_t *)(d + DIR_RANK) != RANK_ORDINARY) return 0;
    if (*(volatile uint32_t *)(d + DIR_FLAGS) & DIR_SPECIAL) return 0;
    if (__atomic_load_n(&locks, __ATOMIC_ACQUIRE)) return 0;
    // each name is 6 characters and its NUL: a bounded compare, whatever the rest of the field holds
    for (size_t i = 0; i < sizeof tracks / sizeof *tracks; i++)
        if (!memcmp((const void *)(d + DIR_TRACK), tracks[i], 7)) return 1;
    return 0;
}

// Before the game picks the layer to play; x0 is the music manager. The pick and the director's writes of the layer flags
// share one guest thread, one after the other: the director's update (main+0xdd8d0) sets the battle layer and the pick
// request (main+0xddc80) and then tail-calls the music manager's update (its vtable +0x20, main+0xdb8e0), which runs the
// pick. The game's other writers of a layer's flags (main+0xdc034, main+0xdc1c0) are plain read-modify-writes without a
// lock too, so the game keeps these words on one thread, and nothing writes the word between the hook's read and its
// write. A Tyrant joining raises the rank first; the director's next update then sets the layer and the hook, reading the
// new rank, leaves it.
void rt_battle_music_pick(Cpu *c) {
    if (!__atomic_load_n(&on, __ATOMIC_ACQUIRE)) return;
    uint64_t d = *(volatile uint64_t *)(base + DIRECTOR);
    if (d && ordinary_fight(d)) *(volatile uint32_t *)(c->x[0] + BATTLE_FLAGS) &= ~(uint32_t)ACTIVE;
}

// Before the battle director plays Overdrive's theme (main+0xdc05c; x0 the music manager, w1 whose Overdrive):
// 1 = skipped, so the battle layer goes on with the fight's own track. The director's update calls it only while the battle layer
// plays, once for each Overdrive start it was told of (main+0xdea50), and clears the request afterwards either way.
int rt_battle_music_overdrive(Cpu *c) {
    (void)c;
    return __atomic_load_n(&od_keep, __ATOMIC_ACQUIRE);
}
