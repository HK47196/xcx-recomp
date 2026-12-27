// Test hooks: the plan lines that change the player's avatar in the field while the game runs, so one run can picture
// several faces and facial hair styles (docs/testing.md, "Test plans").
//
//   face <0..6>                the player's record names that base face of its own gender, and the game copies the record
//                              into the player's party member again, as it does when the world starts. The head on screen
//                              is still the old one: a model built after this shows the face, so a plan jumps to another
//                              zone and back.
//   facialhair <m> <b>         Mustache style m and Beard style b (0 none) on the player's model, in place of the picks
//                              file's line. Needs the facial hair head mod and a build with its hooks
//                              (docs/character-creator-beards.md).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avatar_beard.h"
#include "avatar_record.h"
#include "dev_warp.h"
#include "flag_store.h"
#include "host.h"
#include "romfs_mods.h"
#include "test_hooks.h"

#define MAIN_BASE 0x7000000000ull
// (party slot): copies the record of the member in that slot into the member, the copy its field model is built from.
// The game runs it for the four slots when the world starts and not on a map jump.
#define F_APPLY_MEMBER (MAIN_BASE + 0x17b8a4)

enum { APPLY_NONE, APPLY_ASKED, APPLY_DONE };
static int apply;   // atomic: the plan line asks, the game's frame update makes the call

// A non-negative number of at most 3 digits at *s, then blanks; -1 when there is none.
static int number(const char **s) {
    const char *p = *s;
    int n = 0, digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 3) n = n * 10 + (*p++ - '0'), digits++;
    if (!digits || (*p && *p != ' ' && *p != '\t')) return -1;
    while (*p == ' ' || *p == '\t') p++;
    *s = p;
    return n;
}

// From the game's frame update (dev_warp.c rt_dev_warp_frame), behind TEST_HOOKS_ON(). Everything the game's function
// may change is put back for the update.
void test_avatar_frame(Cpu *c) {
    if (__atomic_load_n(&apply, __ATOMIC_ACQUIRE) != APPLY_ASKED) return;
    uint64_t x[19], lr = c->x[30];
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    rt_call(c, F_APPLY_MEMBER, 1, 0ull);   // slot 0: the player, who always leads the party
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->x[30] = lr;
    __atomic_store_n(&apply, APPLY_DONE, __ATOMIC_RELEASE);
}

static int line_face(const char *args, uint64_t frame) {
    (void)frame;
    // The line waits for the game thread, so a warp on the next line builds the model from the new copy.
    int asked = __atomic_load_n(&apply, __ATOMIC_ACQUIRE);
    if (asked == APPLY_ASKED) return -1;
    if (asked == APPLY_DONE) {
        __atomic_store_n(&apply, APPLY_NONE, __ATOMIC_RELEASE);
        rt_log("menu: test face %.40s: the party member took the record; the next model built shows it", args);
        return 0;
    }
    const char *p = args;
    int n = number(&p);
    if (n < 0 || n >= BASE_FACES || *p) {
        rt_log("menu: test face %.40s: not a base face (0-%d)", args, BASE_FACES - 1);
        return 0;
    }
    // The game's function reads the party member without a look whether there is one: only with the player in the field.
    float here[3];
    uint64_t gd = dev_warp_available() && dev_warp_player_pos(here) ? LD64(MAIN_BASE + GAME_DATA) : 0;
    if (!gd) {
        rt_log("menu: test face %d: NOT set (%s)", n, dev_warp_available() ? "no player in the field" : "the 2.0.0 game only");
        return 0;
    }
    uint64_t at = gd + GD_PLAYER_RECORD + RECORD_FACE;
    uint32_t was = LD16(at);
    uint32_t first = was - MALE_FACE_ROW < BASE_FACES     ? MALE_FACE_ROW
                     : was - FEMALE_FACE_ROW < BASE_FACES ? FEMALE_FACE_ROW
                                                          : 0;
    if (!first) {
        rt_log("menu: test face %d: NOT set (the record's face row %u is no base face)", n, was);
        return 0;
    }
    ST16(at, first + (uint32_t)n);
    rt_log("menu: test face %d: the player's record names face row %u (was %u)", n, first + (uint32_t)n, was);
    __atomic_store_n(&apply, APPLY_ASKED, __ATOMIC_RELEASE);
    return -1;
}

static int line_facialhair(const char *args, uint64_t frame) {
    (void)frame;
    const char *p = args;
    int m = number(&p), b = m < 0 ? -1 : number(&p);
    if (b < 0 || *p) {
        rt_log("menu: test facialhair %.40s: not <Mustache style> <Beard style>", args);
        return 0;
    }
    int redrawn;
    if (!avatar_beard_hooks_built()) {
        rt_log("menu: test facialhair %d %d: NOT set (this build has no facial hair hooks)", m, b);
    } else if (!avatar_beard_test_styles((unsigned)m, (unsigned)b, &redrawn)) {
        rt_log("menu: test facialhair %d %d: NOT set (no facial hair head mod, or it has fewer styles)", m, b);
    } else {
        rt_log("menu: test facialhair %d %d: set, %d of the player's models redraw it", m, b, redrawn);
    }
    return 0;
}

// boot.c, behind TEST_HOOKS_ON().
void test_avatar_init(void) {
    test_plan_op("face", line_face);
    test_plan_op("facialhair", line_facialhair);
}
