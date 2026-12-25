// runtime/battle_music.c on its own, for tests/battle_music_test.py: the settings and the game's memory (the battle
// director's rank, flags and track name, the music manager's battle layer, a battle lock's byte) are the test's.
// No game files.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/battle_music.c"

const char rt_game_name[] = "2.0.0";
static const char *setting = "original", *od_setting = "original";
static unsigned version;
static RtLoaded module;
static int module_there, fails;
static uint8_t *mem, director[0x400], manager[0x800], lock_a[0x160], lock_b[0x160], barrier[0x160];

const char *cfg_value(const char *name) { return !strcmp(name, "XCX_OVERDRIVE_MUSIC") ? od_setting : setting; }
unsigned cfg_version(void) { return version; }
const RtLoaded *ldr_module(int i) { return i == 0 && module_there ? &module : NULL; }
int64_t frame_step_world_us(void) { return 0; }
void rt_log(const char *fmt, ...) { (void)fmt; }
static int in_world = 1;
int romfs_game_in_world(void) { return in_world; }

#define CHECK(x, ...) do { if (!(x)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static void set(const char *v) { setting = v; version++; rt_battle_music_update(); }
static void set_od(const char *v) { od_setting = v; version++; rt_battle_music_update(); }

// 1 when the hook skips the game's function that plays Overdrive's theme
static int od_skipped(void) {
    Cpu c = {0};
    c.x[0] = (uint64_t)manager;
    return rt_battle_music_overdrive(&c);
}

// The game's own start and end of a lock: the hook comes first, and both return at once when nothing changes.
static void lock(uint8_t *l, int start) {
    Cpu c = {0};
    c.x[0] = (uint64_t)l;
    rt_battle_music_lock(&c, start);
    l[LOCK_ON] = (uint8_t)start;
}

// 1 when the battle's music plays: layer 1 is still active after the hook. The other flag bits must stay.
static int plays(uint32_t rank, uint32_t flags, const char *track) {
    uint32_t layer = 0x105 | ACTIVE, after;
    memcpy(director + DIR_RANK, &rank, 4);
    memcpy(director + DIR_FLAGS, &flags, 4);
    snprintf((char *)director + DIR_TRACK, sizeof director - DIR_TRACK, "%s", track);
    memcpy(manager + BATTLE_FLAGS, &layer, 4);
    Cpu c = {0};
    c.x[0] = (uint64_t)manager;
    rt_battle_music_pick(&c);
    memcpy(&after, manager + BATTLE_FLAGS, 4);
    CHECK((after | ACTIVE) == layer, "flags %x became %x", layer, after);
    return (after & ACTIVE) != 0;
}

int main(void) {
    mem = calloc(1, DIRECTOR + 8);
    if (!mem) return 2;
    module.base = (uint64_t)mem;
    setting = "big_fights";
    rt_battle_music_update();
    CHECK(plays(1, 0, "x45_00"), "changed before main was there");
    module_there = 1;
    rt_battle_music_update();   // big_fights from xcx.ini, at version 0
    CHECK(plays(1, 0, "x45_00"), "changed without a director");
    lock_a[LOCK_ID] = 1, lock_b[LOCK_ID] = 2;
    uint64_t d = (uint64_t)director;
    memcpy(mem + DIRECTOR, &d, 8);

    static const char *const ordinary[] = {"x45_00", "x07_01", "x46_00", "x48_00"};
    for (int i = 0; i < 4; i++) {
        CHECK(!plays(1, 0, ordinary[i]), "%s plays in an ordinary fight", ordinary[i]);
        for (uint32_t r = 2; r <= 4; r++) CHECK(plays(r, 0, ordinary[i]), "%s held back at rank %u", ordinary[i], r);
        CHECK(plays(1, DIR_SPECIAL, ordinary[i]), "a fight with a special track is held back");
    }
    static const char *const own[] = {"", "x53_00", "x45_0", "x45_001", "x45_01", "/x45_00"};   // "" is no track
    for (int i = 0; i < 6; i++) CHECK(plays(1, 0, own[i]), "\"%s\" held back", own[i]);
    CHECK(plays(0, 0, "x45_00"), "rank 0 held back");

    // battle locks: a lock keeps the music, ends once however often it is ended, and two locks count as two
    lock(lock_a, 0);
    CHECK(!plays(1, 0, "x45_00"), "ending a lock that is off changed something");
    lock(lock_a, 1), lock(lock_a, 1);
    CHECK(plays(1, 0, "x45_00"), "held back inside a lock");
    lock(lock_b, 1), lock(lock_a, 0), lock(lock_a, 0);
    CHECK(plays(1, 0, "x45_00"), "held back inside the second lock");
    lock(lock_b, 0);
    CHECK(!plays(1, 0, "x45_00"), "plays after the locks ended");

    // a second start of a lock that is on is not counted: one end frees the music
    lock(lock_a, 1), lock(lock_a, 1), lock(lock_a, 0);
    CHECK(!plays(1, 0, "x45_00"), "a doubled start was counted twice");

    // a barrier of the area has no id and doesn't count
    lock(barrier, 1);
    CHECK(!plays(1, 0, "x45_00"), "a barrier without an id counts");
    lock(lock_a, 1), lock(barrier, 0);
    CHECK(plays(1, 0, "x45_00"), "a barrier's end ended a lock");
    lock(lock_a, 0);

    // Original changes nothing, and a lock started at Original counts after a change
    set("original");
    CHECK(plays(1, 0, "x45_00"), "held back at Original");
    lock(lock_a, 1);
    set("big_fights");
    CHECK(plays(1, 0, "x45_00"), "a lock started at Original is not counted");
    lock(lock_a, 0);
    CHECK(!plays(1, 0, "x45_00"), "plays after that lock ended");

    // an end the count never saw start doesn't take it below 0: the next lock still counts, and its end frees the music
    lock_a[LOCK_ON] = 1;
    lock(lock_a, 0);
    CHECK(!plays(1, 0, "x45_00"), "an unseen lock's end changed something");
    lock(lock_b, 1);
    CHECK(plays(1, 0, "x45_00"), "a lock after an unseen end is not counted");
    lock(lock_b, 0);
    CHECK(!plays(1, 0, "x45_00"), "the count went below 0");

    // a lock whose end the hook never sees is forgotten at the title
    lock(lock_a, 1);
    lock_a[LOCK_ON] = 0;
    CHECK(plays(1, 0, "x45_00"), "held back inside a lock");
    in_world = 0;
    rt_battle_music_update();
    in_world = 1;
    CHECK(!plays(1, 0, "x45_00"), "a lock left over is still counted after the title");

    // Overdrive music: Original lets the theme play; Keep battle track skips it; each setting leaves the other alone
    CHECK(!od_skipped(), "Overdrive's theme skipped at Original");
    set_od("battle_track");
    CHECK(od_skipped(), "Overdrive's theme plays at Keep battle track");
    CHECK(!plays(1, 0, "x45_00"), "Keep battle track changed Big fights only");
    set("original");
    CHECK(od_skipped(), "Battle music's change undid Keep battle track");
    CHECK(plays(1, 0, "x45_00"), "Keep battle track held back an ordinary fight at Original");
    set_od("nonsense");
    CHECK(!od_skipped(), "an unknown word skips Overdrive's theme");
    set_od("battle_track");
    set_od("original");
    CHECK(!od_skipped(), "Overdrive's theme skipped after going back to Original");

    printf(fails ? "%d failure(s)\n" : "battle music: all checks passed\n", fails);
    free(mem);
    return fails != 0;
}
