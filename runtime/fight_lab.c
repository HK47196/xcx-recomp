// Test hook (test_hooks.h, docs/testing.md "The fight lab"): the plan line "lab", which changes a running fight, so that
// a question about it (what a boss does at 30% of its HP) need not be fought out from the start each time. XCX DE 2.0.0 only.
//
//   lab foehp <n>|<percent>%              the HP of the enemy the driven character targets
//   lab hp <n>|<percent>%, lab tp <n>     the driven character's own
//   lab cool                              their arts ready again, at the first level
//   lab buff me|foe <row> <level>, lab unbuff me|foe <row>   a buff or debuff (BTL_BuffList row, level 1 to 6) on or off
//   lab again <x>,<y>,<z> [@<deg>]       start over at that place, after a win, a death or in the middle of a fight
//   lab put <x>,<y>,<z> [<row>], lab put off   the targeted enemy (or the nearest of that CHR_EnList row) at a place, kept there
//
// A fight with any of this is no honest win: every use logs "fight lab: USED ...", and one that was refused "fight lab: NOT
// done ...". Every line logs one of the two, and an "again" that went wrong after its jump logs both.
//
// The plan runs in the present; the changes are made on the game thread, from the hook at the entry of the game's frame
// update (dev_warp.c rt_dev_warp_frame), one request at a time, with the game's own functions (the arts' charge apart):
// - HP and TP: the battle part's setters (its vtable +0xf0 and +0x150; (part, value, 2): the three sets of values it keeps,
//   2 the one a fight uses). main+0x1ce590, which takes a hit off, stores through the same one. Both stop at the maximum. The
//   HP never goes below 1: what follows a death hangs on the hit, not on the value.
// - Arts: main+0x24f990 (arts, slot, share of the cooldown) starts one again, as the AI's SetForceRecast does, here with
//   next to nothing left, so the game itself ends it; the line waits for that. The charge at +0x4c is put to 0 before it, or
//   the call would take only one level off.
// - Buffs: the battle part's table of them (its +0x358), as the script command that gives a party member an aura does it:
//   main+0x55544 (table, row, level, 0) says whether the buff can go on (0: immune, or its place is held), main+0x55954
//   (table, request) puts it on, main+0x570fc (table, row) ends it. The table has 63 places and the second does not check the
//   row's, so the lab reads it first, from the game's list of rows ([main+0x1d55718], 0x30 bytes each from +0x10, the place at
//   +4). Rows 1 to 246 and levels 1 to 6, as the AI's SetBuff takes them; the 42 rows after those are effects of their own
//   kind. The AI's SetBuff sends an event instead (0x53 to the actor's +0x1e0), which a driven character does not act on. The
//   line looks again ten frames later and logs whether the buff is there.
// - Starting over: a map jump, also to a place nearby, whose load brings the enemies back at full HP and the party back on
//   their feet with arts ready and no Overdrive; TP stays as it is (0 after a death). Who is down is left to the game first: with
//   nobody to help them up it takes them to the last landmark by itself after about three seconds. The jump goes 3 m beside
//   the place, the last step is a plain warp, so one who stands there already goes through the load too, and a jump the game
//   dropped shows: the leader is not beside the place after it. A Skell with its weapon drawn comes out of any map jump stuck (it
//   neither walks nor targets), so that one is refused.
// - Places: main+0x1ed3f8 (actor, position, s0 = yaw in radians), the call that puts an ally who is left behind next to the
//   leader (the AI's ExecWarp), and main+0x1f0b40 once after it as the map jump does. It moves the body, not the will: the
//   enemy goes on flying or walking its way and is put back each frame.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "battle_actors.h"
#include "cpu.h"
#include "dev_warp.h"
#include "host.h"
#include "platform/platform.h"
#include "test_hooks.h"

#define MAIN 0x7000000000ull
#define F_SET_HP (MAIN + 0x1cc8f4)
#define F_SET_TP (MAIN + 0x1cca44)
#define F_RECAST (MAIN + 0x24f990)
#define F_BUFF_CAN (MAIN + 0x55544)
#define F_BUFF_ON (MAIN + 0x55954)
#define F_BUFF_OFF (MAIN + 0x570fc)
#define BUFF_ROWS 0x1d55718u
#define F_PLACE (MAIN + 0x1ed3f8)
#define F_PLACED (MAIN + 0x1f0b40)
#define IN_FIGHT 2ull            // the battle part's third set of values
#define PLACE_LIMIT 99990.0f     // dev_warp.h refuses 1e5, and a start over jumps 3 m beside the place
#define WAIT_FRAMES 300          // the game's frame update did not come by this long: the request is withdrawn
#define COOL_FRAMES 900          // the arts were not ready by this long: logged. One being performed is not until it ends
#define SETTLE_FRAMES 10         // a buff that ends goes with the game's next update
#define HOLD_LOG 1800            // a line about the enemy held, every that many frames

enum { LAB_NONE, LAB_FOEHP, LAB_HP, LAB_TP, LAB_COOL, LAB_BUFF, LAB_UNBUFF, LAB_PUT, LAB_FREE, LAB_AGAIN };
typedef struct {
    int kind, percent, foe, refused;
    double value;
    uint32_t row, level;
    float at[3];
    char text[80], face[16];   // face: " @<deg>" of again, as the warp line takes it
} Lab;

// step: the plan's thread moves IDLE -> WAIT (written), the game's WAIT -> BUSY -> DONE, the plan's DONE -> IDLE, or WAIT ->
// IDLE when the game did not take it
enum { IDLE, WAIT, BUSY, DONE };
static volatile int step;
static Lab lab;
static int holding;   // an enemy is held; this and hold belong to the game's thread
static struct { uint32_t handle, row, frames, moved; float at[3], most; } hold;

static int rd(uint64_t a, void *out, uint64_t n) { return a && a < RT_ADDRESS_LIMIT && plat_mem_read(a, out, n); }
static uint64_t rd64(uint64_t a) {
    uint64_t v = 0;
    return rd(a, &v, 8) ? v : 0;
}

// ---------------------------------------------------------------- the line

static int number(const char *s, double least, double most, double *out, const char **end) {
    char *e;
    // strtod would take nan, inf, a blank and hex too
    if ((*s != '-' && *s != '.' && (*s < '0' || *s > '9')) || strpbrk(s, "xX")) return 0;
    *out = strtod(s, &e), *end = e;
    return e != s && *out >= least && *out <= most;
}

static int whole(const char **s, uint32_t most, uint32_t *out) {   // blanks and a whole number, 1 to most
    const char *p = *s;
    uint32_t n = 0;
    while (*p == ' ') p++;
    if (p == *s) return 0;
    for (; *p >= '0' && *p <= '9'; p++)
        if ((n = n * 10 + (uint32_t)(*p - '0')) > most) return 0;
    *s = p, *out = n;
    return n > 0;
}

static int lab_parse(const char *s, Lab *l) {
    char op[12], who[8] = "";
    const char *end;
    int used = 0;
    *l = (Lab){0};
    if (strlen(s) >= sizeof l->text || sscanf(s, "%11s %n", op, &used) < 1) return 0;
    snprintf(l->text, sizeof l->text, "%s", s);
    s += used;
    if (!strcmp(op, "cool") && !*s) return l->kind = LAB_COOL;
    if (!strcmp(op, "foehp") || !strcmp(op, "hp") || !strcmp(op, "tp")) {
        if (!number(s, 0, *op == 't' ? INT32_MAX : 4e9, &l->value, &end)) return 0;   // the TP's setter compares signed
        l->percent = *end == '%' && *op != 't';
        if (end[l->percent] || (l->percent && l->value > 100)) return 0;
        return l->kind = *op == 'f' ? LAB_FOEHP : *op == 'h' ? LAB_HP : LAB_TP;
    }
    if (!strcmp(op, "buff") || !strcmp(op, "unbuff")) {
        const int on = *op == 'b';
        used = 0, sscanf(s, "%7s%n", who, &used), s += used;
        l->foe = !strcmp(who, "foe");
        if ((!l->foe && strcmp(who, "me")) || !whole(&s, 246, &l->row) || (on && !whole(&s, 6, &l->level)) || *s) return 0;
        return l->kind = on ? LAB_BUFF : LAB_UNBUFF;
    }
    const int again = !strcmp(op, "again");
    if (!again && strcmp(op, "put")) return 0;
    if (!again && !strcmp(s, "off")) return l->kind = LAB_FREE;
    for (int i = 0; i < 3; i++) {
        double v;
        if (!number(s, -(double)PLACE_LIMIT, (double)PLACE_LIMIT, &v, &end) || (i < 2 && *end != ',')) return 0;
        l->at[i] = (float)v, s = end + (i < 2);
    }
    if (again) {
        double deg = 0;
        if (*s && (strncmp(s, " @", 2) || !number(s + 2, -360, 360, &deg, &end) || *end)) return 0;
        if (snprintf(l->face, sizeof l->face, "%s", s) >= (int)sizeof l->face) return 0;
        return l->kind = LAB_AGAIN;
    }
    if (*s && (!whole(&s, 99999, &l->row) || *s)) return 0;
    return l->kind = LAB_PUT;
}

// ---------------------------------------------------------------- the changes (the game thread)

static int no(const char *why) {
    lab.refused = 1;
    rt_log("fight lab: NOT done %s: %s", lab.text, why);
    return 0;
}

static uint32_t amount(double value, int percent, uint32_t most) {
    const double v = floor(percent ? value * most / 100 : value);
    return v < 1 ? 1 : v > most ? most : (uint32_t)v;
}

static int set_hp(Cpu *c, uint64_t act, const char *who) {
    uint32_t hp, max, now = 0, row = 0;
    if (!battle_actor_hp(act, &hp, &max)) return no("no HP to read");
    if (!hp) return no("down already");
    rt_call(c, F_SET_HP, 3, rd64(act + 0x200), (uint64_t)amount(lab.value, lab.percent, max), IN_FIGHT);
    battle_actor_hp(act, &now, &max), battle_actor_row(act, &row);
    rt_log("fight lab: USED %s: %s (row %u) hp %u -> %u of %u, %.3f%%", lab.text, who, row, hp, now, max, 100.0 * now / max);
    return 1;
}

static int set_tp(Cpu *c, uint64_t act) {
    uint32_t tp, now = 0;
    if (!battle_actor_tp(act, &tp)) return no("no TP to read");
    rt_call(c, F_SET_TP, 3, rd64(act + 0x200), (uint64_t)lab.value, IN_FIGHT);
    battle_actor_tp(act, &now);
    rt_log("fight lab: USED %s: tp %u -> %u", lab.text, tp, now);
    return 1;
}

// The arts of an actor's palette, eight places of 0x130 bytes (battle_actors.c battle_actor_art reads one). Their address, 0
// when they cannot be read.
enum { PALETTE = 8 };
typedef struct {
    uint8_t before[0x38];
    int32_t id;   // -1 none
    uint32_t pad[3];
    float left;       // seconds
    uint32_t charge;  // the level it is at, 0 while it recharges
    uint8_t after[0x130 - 0x50];
} Art;

static uint64_t palette(uint64_t act, Art a[PALETTE]) {
    const uint64_t holder = act ? rd64(act + 0x1e0) : 0, arts = holder ? rd64(holder + 0x12b8) : 0;
    _Static_assert(sizeof(Art) == 0x130, "an art's place");
    return rd(arts, a, PALETTE * sizeof *a) ? arts : 0;
}

static int cool(Cpu *c, uint64_t act) {
    Art a[PALETTE];
    const uint64_t arts = palette(act, a);
    char s[160] = "";
    int n = 0, at = 0;
    for (uint64_t i = 0; arts && i < PALETTE; i++) {
        if (a[i].id <= 0) continue;
        ST32(arts + i * sizeof *a + 0x4c, 0);
        c->v[0] = 0x38d1b717u;   // 0.0001 of its cooldown
        rt_call(c, F_RECAST, 2, arts, i);
        n++;
        if (at < (int)sizeof s)
            at += snprintf(s + at, sizeof s - (size_t)at, " %d:%u:%.1f", a[i].id, a[i].charge, (double)a[i].left);
    }
    if (!n) return no("no arts to read");
    rt_log("fight lab: USED %s: %d arts, before (art:level:seconds)%s", lab.text, n, s);
    return 1;
}

static uint64_t buffed;   // whom the last buff line changed

// Guest memory for a position or a buff's request; process lifetime.
static uint8_t *scratch(void) {
    static uint8_t *b;
    if (!b) b = mem_kernel_alloc(0x40, 16);
    return b;
}

static int buff(Cpu *c, uint64_t act) {
    const uint64_t part = rd64(act + 0x200), buffs = part + 0x358;
    const int on = lab.kind == LAB_BUFF;
    uint8_t *q = scratch(), at[12], slot = 0xff;
    uint32_t flags = 0, row = 0;
    if (!q || !part || !rd(act + 0xd0, &flags, 4) || !rd(act + 0x50, at, sizeof at)) return no("nothing that takes a buff");
    if (flags & 0x40) return no(   // the script command leaves such an actor out
            "the game gives this one no buffs");
    if (on) {
        if (!(uint32_t)rt_call(c, F_BUFF_CAN, 4, buffs, (uint64_t)lab.row, (uint64_t)lab.level, 0ull))
            return no("the game would not put it on (immune, or as strong a one holds its place)");
        const uint64_t rows = rd64(MAIN + BUFF_ROWS);
        if (!rows || !rd(rows + (lab.row - 1) * 0x30ull + 0x14, &slot, 1) || slot >= BATTLE_BUFFS)
            return no("this row has no place among the buffs");
        // the row at +0, the level at +8, where it comes from at +0x10 (its own place), 1 at +0x20: over what is there
        memset(q, 0, 0x40);
        memcpy(q, &lab.row, 4), q[8] = (uint8_t)lab.level, memcpy(q + 0x10, at, sizeof at), q[0x20] = 1;
        rt_call(c, F_BUFF_ON, 2, buffs, (uint64_t)(uintptr_t)q);
    } else rt_call(c, F_BUFF_OFF, 2, buffs, (uint64_t)lab.row);
    battle_actor_row(act, &row), buffed = act;
    rt_log("fight lab: USED %s: asked for (actor of row %u)", lab.text, row);
    return 1;
}

static int place(Cpu *c, uint64_t act, const float at[3], int first) {
    uint8_t *b = scratch();
    uint32_t yaw = 0;
    if (!b || !rd(act + 0x64, &yaw, 4)) return 0;   // facing as it faces now
    memcpy(b, at, 12);
    c->v[0] = yaw;
    rt_call(c, F_PLACE, 2, act, (uint64_t)(uintptr_t)b);
    if (first) rt_call(c, F_PLACED, 1, act);
    return 1;
}

static void let_go(const char *why) {
    if (!holding) return;
    rt_log("fight lab: USED put: row %u let go after %u frames (%s); it had moved in %u of them, at most %.2f m", hold.row,
           hold.frames, why, hold.moved, (double)hold.most);
    holding = 0;
}

static int put(Cpu *c, uint64_t leader, uint64_t foe) {
    static BattleActor a[512];
    const BattleActor *pick = NULL;
    float best = INFINITY;
    uint32_t row, hp, max;
    int down = 0;
    const int n = battle_actors(a, 512, 0);
    for (int i = 0; i < n; i++) {
        float d;
        if (a[i].side != ACTOR_ENEMY) continue;
        if (lab.row ? !battle_actor_row(a[i].act, &row) || row != lab.row : a[i].act != foe) continue;
        if (battle_actor_hp(a[i].act, &hp, &max) && !hp) down = 1;   // it stays loaded for a while
        else if (battle_actor_dist(leader, a[i].act, &d) && d < best) pick = &a[i], best = d;
    }
    if (!pick && down) return no("down already");
    if (!pick) return no(lab.row ? "no enemy of that row is loaded" : "no enemy targeted");
    if (!battle_actor_row(pick->act, &row)) return no("its row cannot be read");
    if (!place(c, pick->act, lab.at, 1)) return no("the enemy cannot be moved");
    let_go("another place");
    hold.handle = pick->handle, hold.row = row, hold.frames = hold.moved = 0, hold.most = 0;
    memcpy(hold.at, lab.at, sizeof hold.at);
    holding = 1;
    rt_log("fight lab: USED %s: row %u from %.1f %.1f %.1f, held there until lab put off", lab.text, row, (double)pick->pos[0],
           (double)pick->pos[1], (double)pick->pos[2]);
    return 1;
}

static void keep(Cpu *c) {
    BattleActor a;
    uint32_t row = 0, hp, max;
    if (!battle_actor_read(hold.handle, ACTOR_ENEMY, &a) || !battle_actor_row(a.act, &row) || row != hold.row)
        return let_go("it is gone");
    if (battle_actor_hp(a.act, &hp, &max) && !hp) return let_go("it is down");
    const float d = hypotf(hypotf(a.pos[0] - hold.at[0], a.pos[2] - hold.at[2]), a.pos[1] - hold.at[1]);
    if (d > hold.most) hold.most = d;
    if (d > 0.01f) hold.moved++, place(c, a.act, hold.at, 0);
    if (++hold.frames % HOLD_LOG == 0)
        rt_log("fight lab: USED put: row %u held for %u frames, it had moved in %u of them, at most %.2f m", hold.row,
               hold.frames, hold.moved, (double)hold.most);
}

static void change(Cpu *c) {
    const uint64_t leader = battle_actor_leader();
    uint64_t foe = 0;
    const int seen = battle_actor_target(leader, &foe);
    if (lab.kind == LAB_FREE) {
        if (!holding) no("no enemy is held");
        else let_go("lab put off");
    } else if (!leader) no("no party leader (or not the 2.0.0 game)");
    else if (!foe && (lab.kind == LAB_FOEHP || lab.foe)) no(seen ? "no enemy targeted" : "the target cannot be read");
    else if (lab.kind == LAB_FOEHP) set_hp(c, foe, "the target");
    else if (lab.kind == LAB_HP) set_hp(c, leader, "the driven character");
    else if (lab.kind == LAB_TP) set_tp(c, leader);
    else if (lab.kind == LAB_COOL) cool(c, leader);
    else if (lab.kind == LAB_PUT) put(c, leader, foe);
    else buff(c, lab.foe ? foe : leader);
}

// Called from the game's frame update hook (dev_warp.c rt_dev_warp_frame), behind TEST_HOOKS_ON(). Everything the
// game's functions may change is put back for the update.
void fight_lab_frame(Cpu *c) {
    int want = WAIT;
    const int asked = __atomic_load_n(&step, __ATOMIC_ACQUIRE) == WAIT &&
                      __atomic_compare_exchange_n(&step, &want, BUSY, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    if (!asked && !holding) return;
    uint64_t x[19], lr = c->x[30];
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    if (holding) keep(c);
    if (asked) change(c);
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->x[30] = lr;
    if (asked) __atomic_store_n(&step, DONE, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------- the plan line

// again: 1 on their feet, 2 the map jump, 3 the last step
static struct { int stage; uint32_t zone; uint64_t since, t0, up; float beside; } over;

static int skell_drawn(uint64_t leader) {   // the leader is a Skell with its weapon drawn
    BattlePilot p[BATTLE_PARTY];
    BattleActor a;
    if (!battle_actor_fights(leader)) return 0;
    for (int i = battle_actor_pilots(p) - 1; i >= 0; i--)
        if (p[i].seated && battle_actor_read(p[i].used, ACTOR_SKELL, &a) && a.act == leader) return 1;
    return 0;
}

static int start_over(uint64_t frame) {
    enum { UP = 30 };                          // frames on their feet before the jump
    static const uint64_t MOST = 60000000000ull;   // ns for the game to get them there
    const TestPlanOp warp = test_plan_find("warp");
    const uint64_t leader = battle_actor_leader();
    uint32_t hp = 0, max = 0, tp = 0;
    char to[96], zone[16] = "";
    float p[3];
    if (!warp) return no("no warp line in this build"), over.stage = 0;
    // These two are worlds of their own, which a death may leave. Any other zone's id would make the last step a second jump:
    // the ids change from place to place in the one world.
    if (over.zone == 6000 || over.zone == 7000) snprintf(zone, sizeof zone, "%u:", over.zone);
    battle_actor_hp(leader, &hp, &max);
    if (over.stage == 1) {
        if (!hp) over.up = 0;
        else if (!over.up) over.up = frame;
        if (!over.up || frame - over.up < UP) {
            if (plat_now_ns() - over.t0 < MOST) return -1;
            return no("the party did not get back on its feet"), over.stage = 0;
        }
        if (skell_drawn(leader))
            return no("a Skell with its weapon drawn is stuck after the jump: put it away first"), over.stage = 0;
        rt_log("fight lab: USED %s: starting over", lab.text);
        over.stage = 2;
        world_probe_jump_next(1);
        // beside the place, on the side the leader is not
        over.beside = dev_warp_player_pos(p) && p[0] > lab.at[0] ? -3 : 3;
    }
    if (over.stage == 2) {
        snprintf(to, sizeof to, "%s%.3f,%.3f,%.3f%s", zone, (double)(lab.at[0] + over.beside),
                 (double)(lab.at[1] + 1), (double)lab.at[2], lab.face);
        const int r = warp(to, frame);
        if (r) return r;
        // the warp line ends the same way when it was refused or gave up
        if (world_probe_jump_next(0) || dev_warp_last_move() != DEV_WARP_MAP_JUMP)
            return no("the map jump was not made"), over.stage = 0;
        if (!dev_warp_player_pos(p) || hypotf(p[0] - lab.at[0] - over.beside, p[2] - lab.at[2]) > 2)
            return no("the map jump did not land there: the fight was not started over"), over.stage = 0;
        over.stage = 3;
    }
    snprintf(to, sizeof to, "%s%.3f,%.3f,%.3f%s", zone, (double)lab.at[0], (double)lab.at[1], (double)lab.at[2], lab.face);
    const int r = warp(to, frame);
    if (r) return r;
    if (!dev_warp_player_pos(p) || hypotf(p[0] - lab.at[0], p[2] - lab.at[2]) > 2)
        return no("the leader did not get there"), over.stage = 0;
    battle_actor_tp(leader, &tp);
    rt_log("fight lab: USED %s: there after %llu frames, hp %u of %u, tp %u, %s", lab.text,
           (unsigned long long)(frame - over.since), hp, max, tp, battle_actor_fights(leader) ? "still in a fight" : "no fight");
    return over.stage = 0;
}

// A buff is only asked for: whether it came, or went, is seen a moment later.
static void buff_came(void) {
    BattleBuff b[BATTLE_BUFFS];
    const int n = battle_actor_buffs(buffed, b);
    if (n < 0) return rt_log("fight lab: %s: ? (its buffs cannot be read now)", lab.text);
    for (int i = 0; i < n; i++)
        if (b[i].row == lab.row) {
            rt_log("fight lab: %s: it is there, level %u, %.1f s", lab.text, b[i].level, (double)b[i].left);
            return;
        }
    rt_log("fight lab: %s: it is NOT there", lab.text);
}

// How many arts of the leader's palette still recharge; -1 when they cannot be read.
static int charging(void) {
    Art a[PALETTE];
    int n = 0;
    if (!palette(battle_actor_leader(), a)) return -1;
    for (int i = 0; i < PALETTE; i++) n += a[i].id > 0 && !a[i].charge;
    return n;
}

static int line_lab(const char *args, uint64_t frame) {
    static uint64_t since, look;
    if (over.stage) return start_over(frame);
    if (!battle_actors_available()) return rt_log("fight lab: NOT done %.80s: the 2.0.0 game only", args), 0;
    int now = __atomic_load_n(&step, __ATOMIC_ACQUIRE);
    if (now == IDLE) {
        if (!lab_parse(args, &lab)) {
            rt_log("fight lab: NOT done %.80s: not foehp|hp <n>|<percent>%%, tp <n>, cool, buff me|foe <row> <level 1 to 6>, "
                   "unbuff me|foe <row>, put <x>,<y>,<z> [<row>], put off or again <x>,<y>,<z> [@<deg>]", args);
            return 0;
        }
        if (lab.kind == LAB_AGAIN) {
            over.stage = 1, over.since = frame, over.t0 = plat_now_ns(), over.up = 0, over.zone = dev_warp_zone();
            return -1;
        }
        since = frame;
        __atomic_store_n(&step, WAIT, __ATOMIC_RELEASE);
        return -1;
    }
    if (now == DONE) {
        if (!lab.refused && lab.kind == LAB_COOL) {
            const int left = charging();
            if (!look) look = frame;
            if (left > 0 && frame - look < COOL_FRAMES) return -1;
            if (left < 0) rt_log("fight lab: %s: ? (the arts cannot be read now)", lab.text);
            else if (left) rt_log("fight lab: %s: NOT all ready after %llu frames", lab.text, (unsigned long long)(frame - look));
            else rt_log("fight lab: %s: all ready after %llu frames", lab.text, (unsigned long long)(frame - look));
        }
        const int buffs = !lab.refused && (lab.kind == LAB_BUFF || lab.kind == LAB_UNBUFF);
        if (buffs && !look) look = frame;
        if (buffs && frame - look < SETTLE_FRAMES) return -1;
        if (buffs) buff_came();
        look = 0;
        __atomic_store_n(&step, IDLE, __ATOMIC_RELEASE);
        return 1;
    }
    int want = WAIT;
    if (frame - since < WAIT_FRAMES || !__atomic_compare_exchange_n(&step, &want, IDLE, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return -1;
    no("the game's frame update did not run");
    return 0;
}

void test_fight_lab_init(void) { test_plan_op("lab", line_lab); }
