// runtime/fight_lab.c on a fake game memory, for tests/fight_lab_test.py: what the plan line "lab" understands, what it asks
// the game for, and that no use of it goes without its line in the log (the guard against taking such a fight for a win).
// No game files.
#include <stdarg.h>
#include <stdio.h>
#include "../runtime/cpu.h"
static void store32(uint64_t a, uint32_t v);   // a write to the game's memory: here through real()
#undef ST32
#define ST32(a, v) store32(a, v)
#include "../runtime/fight_lab.c"

static int fails, checks;
#define WANT(cond, ...)                                                                                               \
    do {                                                                                                              \
        checks++;                                                                                                     \
        if (!(cond)) fails++, printf("FAIL line %d: ", __LINE__), printf(__VA_ARGS__), puts("");                      \
    } while (0)

typedef struct { uint8_t b[0x400]; } Act;
static Act me, boss, other, far;   // far: a second enemy of other's row, farther off
static uint8_t part_me[0x400], part_boss[0x400], holder[0x2000], arts[0x1000], cell[0x40], rows[0x4000];
static int target = 1, leader = 1, blind, gone, used, refused;
static char last[400];

#define P(x) ((uint64_t)(uintptr_t)(x))
static void w32(void *b, uint32_t o, uint32_t v) { memcpy((uint8_t *)b + o, &v, 4); }
static void w64(void *b, uint32_t o, uint64_t v) { memcpy((uint8_t *)b + o, &v, 8); }
static uint32_t r32(const void *b, uint32_t o) { uint32_t v; memcpy(&v, (const uint8_t *)b + o, 4); return v; }
static float rf(const void *b, uint32_t o) { float v; memcpy(&v, (const uint8_t *)b + o, 4); return v; }

static uint64_t low(const void *p) { return P(p) & (RT_ADDRESS_LIMIT - 1); }   // a host address may lie above the game's
static uint8_t *real(uint64_t a) {
    const void *all[] = {&me, &boss, &far, &other, part_me, part_boss, holder, arts, rows, cell};
    const size_t size[] = {sizeof me, sizeof boss, sizeof far, sizeof other, sizeof part_me, sizeof part_boss, sizeof holder, sizeof arts, sizeof rows, sizeof cell};
    for (int i = 0; i < 10; i++)
        if (a >= low(all[i]) && a < low(all[i]) + size[i]) return (uint8_t *)(uintptr_t)all[i] + (a - low(all[i]));
    return NULL;
}
static void store32(uint64_t a, uint32_t v) { memcpy(real(a), &v, 4); }
static uint64_t clock_ns;
uint64_t plat_now_ns(void) { return clock_ns += 16666667; }
static int version = 1;
int battle_actors_available(void) { return version; }
static uint32_t zone_now = 6000;
uint32_t dev_warp_zone(void) { return zone_now; }
static uint64_t hole;   // an address that cannot be read
int plat_mem_read(uint64_t a, void *out, size_t n) {
    if (hole && a == hole) return 0;
    if (a == MAIN + BUFF_ROWS) return w64(out, 0, low(rows)), 1;
    return real(a) ? memcpy(out, real(a), n), 1 : 0;
}
void *mem_kernel_alloc(uint64_t size, uint64_t align) { (void)size, (void)align; return cell; }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt), vsnprintf(last, sizeof last, fmt, ap), va_end(ap);
    used += !strncmp(last, "fight lab: USED ", 16), refused += !strncmp(last, "fight lab: NOT done ", 20);
}
static int jumps, warps, up_after;   // the warp line of world_probe.c: two frames a move
static int armed, moved, stuck;      // stuck 1: a warp is refused, 2: the game drops the map jump, 3: the last step
static float stand[3] = {11, 20, 30};
static char warped[2][96];
static int warp_line(const char *args, uint64_t frame) {
    static int busy;
    (void)frame;
    if ((busy = !busy)) return -1;
    snprintf(warped[warps++ & 1], sizeof warped[0], "%s", args);
    const char *at = strchr(args, ':');
    const int dropped = stuck == 1 || (stuck == 2 && armed) || (stuck == 3 && !armed);
    if (stuck != 1) moved = armed ? DEV_WARP_MAP_JUMP : DEV_WARP_NEAR, armed = 0;
    if (!dropped) sscanf(at ? at + 1 : args, "%f,%f,%f", &stand[0], &stand[1], &stand[2]);
    return 0;
}
TestPlanOp test_plan_find(const char *name) { return strcmp(name, "warp") ? NULL : warp_line; }
int world_probe_jump_next(int on) {
    const int was = armed;
    return jumps += on, armed = on, was;
}
int dev_warp_last_move(void) { return moved; }
int dev_warp_player_pos(float p[3]) { return memcpy(p, stand, sizeof stand), 1; }
static int drawn, seated;
int battle_actor_fights(uint64_t a) { return a && drawn; }
int battle_actor_pilots(BattlePilot out[BATTLE_PARTY]) { return out[0] = (BattlePilot){9, 8, seated}, 1; }
void test_plan_op(const char *name, TestPlanOp run) { (void)name, (void)run; }

uint64_t battle_actor_leader(void) { return leader ? low(&me) : 0; }
int battle_actor_target(uint64_t a, uint64_t *out) { return a && !blind ? *out = target ? low(&boss) : 0, 1 : 0; }
int battle_actor_dist(uint64_t a, uint64_t b, float *out) { (void)a; *out = b == low(&boss) ? 20 : b == low(&far) ? 90 : 50; return 1; }
int battle_actor_row(uint64_t a, uint32_t *out) { *out = a == low(&me) ? 1 : a == low(&boss) ? 3662 : 2528; return 1; }
int battle_actor_hp(uint64_t a, uint32_t *hp, uint32_t *max) {
    if (up_after && !--up_after) w32(part_me, 0x250, 7619);   // the game has them back on their feet
    const uint8_t *p = a == low(&me) ? part_me : part_boss;
    *hp = r32(p, 0x250), *max = r32(p, 0x254);
    return 1;
}
int battle_actor_tp(uint64_t a, uint32_t *out) { (void)a; *out = r32(part_me, 0x268); return 1; }
int battle_actor_read(uint32_t h, uint32_t side, BattleActor *out) {
    Act *a = h == 2 ? &boss : h == 3 ? &other : h == 9 ? &me : &far;
    if (gone) return 0;
    *out = (BattleActor){.act = low(a), .handle = h, .side = side};
    memcpy(out->pos, a->b + 0x50, 12);
    return 1;
}
int battle_actors(BattleActor *out, int max, int fighting) {
    (void)max, (void)fighting;
    return battle_actor_read(4, ACTOR_ENEMY, out) + battle_actor_read(2, ACTOR_ENEMY, out + 1) + battle_actor_read(3, ACTOR_ENEMY, out + 2);
}

static BattleBuff on[2];   // one place each: the driven character's, the boss's
static int unread, lose, lost;   // the target is lost right after the buff; the leader right after the arts
int battle_actor_buffs(uint64_t a, BattleBuff out[BATTLE_BUFFS]) {
    const BattleBuff *b = &on[a == low(&boss)];
    return unread ? -1 : b->row ? out[0] = *b, 1 : 0;
}
static uint64_t call[40][5];
static int calls, changes, can = 3, ready;   // ready: frames until the game has the arts back
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    uint64_t a[4] = {0};
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) a[i] = va_arg(ap, uint64_t);
    va_end(ap);
    if (calls < 40) call[calls][0] = fn - MAIN, memcpy(&call[calls][1], a, sizeof a);
    calls++, changes += fn != F_BUFF_CAN;   // that one only asks
    BattleBuff *b = &on[a[0] == low(part_boss) + 0x358];
    if (fn == F_BUFF_ON && lose) target = 0;
    if (fn == F_BUFF_ON) *b = (BattleBuff){r32(cell, 0), cell[8], 60, 0};
    if (fn == F_BUFF_OFF && b->row == a[1]) b->row = 0;
    uint8_t *p = fn == F_SET_HP || fn == F_SET_TP ? real(a[0]) : NULL;
    if (p) w32(p, fn == F_SET_HP ? 0x250 : 0x268, (uint32_t)a[1]);
    if (fn == F_PLACE) memcpy((a[0] == low(&boss) ? &boss : a[0] == low(&other) ? &other : &far)->b + 0x50, cell, 12);
    memset(c->x, 0xee, 19 * 8), c->x[30] = 0xee, memset(c->v, 0xee, sizeof c->v);   // the game's functions change the registers
    return fn == F_BUFF_CAN ? (uint64_t)can : 0;
}

static Cpu cpu;
// The line as the plan runs it, a frame of the game's between two of the plan's. A use that changed anything leaves a "USED",
// any other a "NOT done".
static void run(const char *s) {
    static uint64_t frame;
    const int before = used + refused, was = used;
    calls = changes = 0;
    memset(&cpu, 0x55, sizeof cpu);
    const Cpu whole = cpu;
    for (int r = line_lab(s, ++frame); r < 0; r = line_lab(s, ++frame)) {
        fight_lab_frame(&cpu);
        if (changes && lost) leader = 0;
        if (changes && ready && !--ready)
            for (uint32_t i = 0; i < 8; i++) w32(arts, i * 0x130 + 0x4c, 1);
    }
    WANT(used + refused > before, "no line in the log for: %s", s);
    WANT(!changes || used > was, "changed the fight without a USED: %s", s);
    WANT(!memcmp(cpu.x, whole.x, sizeof cpu.x) && !memcmp(cpu.v, whole.v, sizeof cpu.v), "registers changed by: %s", s);
}

static void refuse(const char *s) {
    const int before = refused;
    run(s);
    WANT(refused == before + 1 && !changes, "not refused: %s (%s)", s, last);
}

int main(void) {
    w64(&me, 0x200, low(part_me)), w64(&me, 0x1e0, low(holder)), w64(holder, 0x12b8, low(arts));
    w64(&boss, 0x200, low(part_boss)), w64(&boss, 0x1e0, low(holder));
    w32(part_me, 0x250, 7000), w32(part_me, 0x254, 7619), w32(part_boss, 0x250, 100000000), w32(part_boss, 0x254, 100000000);

    run("foehp 62%");
    WANT(calls == 1 && call[0][0] == 0x1cc8f4 && call[0][1] == low(part_boss) && call[0][2] == 62000000 && call[0][3] == 2, "62%%: %s", last);
    WANT(strstr(last, "row 3662") && strstr(last, "100000000 -> 62000000"), "%s", last);
    run("foehp 60.05%"); WANT(r32(part_boss, 0x250) == 60050000, "%s", last);
    run("foehp 1234567"); WANT(r32(part_boss, 0x250) == 1234567, "%s", last);
    run("foehp 0%"); WANT(r32(part_boss, 0x250) == 1, "never down by it: %s", last);
    run("hp 50%"); WANT(r32(part_me, 0x250) == 3809, "%s", last);
    run("hp 99999"); WANT(r32(part_me, 0x250) == 7619, "%s", last);
    run("tp 3000"); WANT(call[0][0] == 0x1cca44 && call[0][2] == 3000 && r32(part_me, 0x268) == 3000, "%s", last);
    run("tp 0"); WANT(call[0][2] == 0, "%s", last);

    rows[(85 - 1) * 0x30 + 0x14] = 62, rows[(46 - 1) * 0x30 + 0x14] = 5, rows[(99 - 1) * 0x30 + 0x14] = 63;
    run("buff foe 85 6");
    WANT(call[0][0] == 0x55544 && call[0][1] == low(part_boss) + 0x358 && call[0][2] == 85 && call[0][3] == 6 && !call[0][4], "%s", last);
    WANT(calls == 2 && call[1][0] == 0x55954 && call[1][1] == low(part_boss) + 0x358 && cell[0x20] == 1, "%s", last);
    WANT(strstr(last, "it is there, level 6"), "%s", last);
    run("buff me 46 5"); WANT(on[0].row == 46 && on[1].row == 85 && strstr(last, "it is there, level 5"), "%s", last);
    run("unbuff me 46"); WANT(calls == 1 && call[0][0] == 0x570fc && call[0][2] == 46 && strstr(last, "NOT there"), "%s", last);
    lose = 1, run("buff foe 85 6"), lose = 0, target = 1;
    WANT(strstr(last, "it is there"), "the one that was changed, not the next target: %s", last);
    unread = 1, run("unbuff foe 85"), unread = 0; WANT(strstr(last, "cannot be read"), "%s", last);
    can = 0, refuse("buff me 46 5"), can = 3;
    refuse("buff me 99 1");   // no such place in the table: never written

    w64(holder, 0x12b8, low(arts)), refuse("cool");   // an empty palette
    for (uint32_t i = 0; i < 8; i++) w32(arts, i * 0x130 + 0x38, i == 3 ? 0xffffffffu : 141 + i), w32(arts, i * 0x130 + 0x4c, 2);
    run("cool");
    WANT(calls == 7 && call[0][0] == 0x24f990 && call[0][1] == low(arts) && call[3][2] == 4, "all but the empty slot: %d calls", calls);
    WANT(!r32(arts, 0x4c) && r32(arts, 3 * 0x130 + 0x4c) == 2 && strstr(last, "NOT all ready after 900"), "%s", last);
    ready = 5, run("cool"); WANT(strstr(last, "all ready after 4 frames") && r32(arts, 0x4c) == 1, "%s", last);
    lost = 1, run("cool"), lost = 0, leader = 1; WANT(strstr(last, "cannot be read"), "%s", last);

    static const char *const wrong[] = {"", "foehp", "foehp %", "foehp 101%", "foehp -5", "foehp 5x", "foehp 5 %", "foehp nan", "tp 5%", "tp 3000000000", "foehp 0x10", "buff me -4294967211 1", "buff me 4294967381 1",
                                        "put 1,2,3 -1", "put 1,2,3 4294969824", "buff", "unbuff", "unbuff me 46x", "unbuff me 46 x",
                                        "hp 5%%", "cool 1", "buff foe 85", "buff foe 85 7", "buff foe 85 6 1", "buff you 85 6", "buff me 0 1",
                                        "buff me 247 1", "unbuff me 46 1", "put", "put 1,2", "put 1,2,3x", "put 1,2,3 0", "put 1,2,3 5 6",
                                        "put 1, 2,3", "put 1,2,200000", "put off now", "kill", "again", "again 1,2", "again 1,2,3 90", "again 1,2,3 @", "again 1,2,3 @90x", "again off", "again 1,2,3 @0000000000000090"};
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) refuse(wrong[i]);
    refuse("put off");
    refuse("put 1,2,3 9");
    target = 0, refuse("foehp 5%"), refuse("buff foe 85 6"), refuse("put 1,2,3"), target = 1;
    blind = 1, refuse("foehp 5%"), blind = 0;
    WANT(strstr(last, "cannot be read"), "%s", last);
    version = 0, refuse("tp 1"), refuse("again 1,2,3"), version = 1;
    leader = 0, refuse("hp 5%"), leader = 1;
    w32(part_me, 0x250, 0), refuse("hp 100%"), w32(part_me, 0x250, 7000);
    w32(&boss, 0xd0, 0x40), refuse("buff foe 85 6"), w32(&boss, 0xd0, 0);

    run("put 1.5,2,-3.5");
    WANT(calls == 2 && call[0][0] == 0x1ed3f8 && call[0][1] == low(&boss) && call[1][0] == 0x1f0b40, "%s", last);
    WANT(rf(&boss, 0x50) == 1.5f && rf(&boss, 0x58) == -3.5f && holding, "%s", last);
    const float away[3] = {4.5f, 2, 0.5f};
    memcpy(boss.b + 0x50, away, 12), calls = 0, fight_lab_frame(&cpu);
    WANT(calls == 1 && rf(&boss, 0x50) == 1.5f && hold.moved == 1 && fabsf(hold.most - 5) < 1e-3f, "put back each frame");
    calls = 0, fight_lab_frame(&cpu); WANT(!calls, "left alone where it should be");
    for (int i = 0; i < HOLD_LOG; i++) fight_lab_frame(&cpu);
    WANT(strstr(last, "held for"), "a held enemy is in the log from time to time: %s", last);
    run("put 7,8,9 2528"); WANT(rf(&other, 0x50) == 7 && hold.row == 2528, "%s", last);
    hole = low(&boss) + 0x64, refuse("put 1,2,3"), hole = 0; WANT(holding && rf(&other, 0x50) == 7, "a refused one leaves the hold: %s", last);
    run("put off"); WANT(!holding && strstr(last, "let go"), "%s", last);
    run("put 1,2,3"), w32(part_boss, 0x250, 0), fight_lab_frame(&cpu);
    WANT(!holding && strstr(last, "it is down"), "%s", last);
    refuse("put 1,2,3"), refuse("put 1,2,3 3662"); WANT(strstr(last, "down already"), "a beaten one is not held: %s", last);
    w32(part_boss, 0x250, 9);
    run("put 1,2,3"), gone = 1, fight_lab_frame(&cpu); WANT(!holding && strstr(last, "gone"), "%s", last); gone = 0;

    w32(part_me, 0x250, 0), up_after = 50, run("again 10,20,30 @90");
    WANT(jumps == 1 && warps == 2 && !strcmp(warped[0], "6000:7.000,21.000,30.000 @90"), "a jump beside it first: %s", warped[0]);
    WANT(!strcmp(warped[1], "6000:10.000,20.000,30.000 @90") && strstr(last, "hp 7619 of 7619") && !over.stage, "%s, %s", warped[1], last);
    w32(part_me, 0x250, 0), run("again 10,20,30");
    WANT(strstr(last, "NOT done") && jumps == 1 && !over.stage, "never up: %s", last); w32(part_me, 0x250, 7619);

    stand[0] = 5, run("again 10,20,30"); WANT(!strcmp(warped[(warps - 2) & 1], "6000:13.000,21.000,30.000"), "%s", last);
    zone_now = 1401, stand[0] = 5, run("again 10,20,30");   // the one world: an id would make the last step a jump too
    WANT(!strcmp(warped[(warps - 2) & 1], "13.000,21.000,30.000") && !strcmp(warped[(warps - 1) & 1], "10.000,20.000,30.000"), "%s", last);

    const int before_drawn = warps, uses = used;
    drawn = seated = 1, run("again 10,20,30");
    WANT(strstr(last, "NOT done") && strstr(last, "weapon drawn") && used == uses && warps == before_drawn && !armed && !over.stage, "%s", last);
    seated = 0, run("again 10,20,30"); WANT(strstr(last, "still in a fight") && warps == before_drawn + 2, "on foot it goes: %s", last);
    drawn = 0, seated = 1, run("again 10,20,30"); WANT(strstr(last, "no fight") && warps == before_drawn + 4, "weapon away: %s", last);
    seated = 0;

    stuck = 1, moved = DEV_WARP_NEAR, run("again 10,20,30");
    WANT(strstr(last, "NOT done") && !armed && !over.stage, "refused, and the next warp is a plain one: %s", last);
    stuck = 2, run("again 10,20,30");   // the leader stands there already: only the missing jump shows
    WANT(strstr(last, "NOT done") && strstr(last, "did not land") && !over.stage, "%s", last);
    stuck = 3, run("again 40,20,30"), stuck = 0;
    WANT(strstr(last, "did not get there") && !over.stage, "%s", last);

    const int before = refused;   // the game's frame update never comes
    for (uint64_t f = 1000000; line_lab("tp 1", f) < 0 && f < 1001000; f++) {}
    WANT(refused == before + 1 && step == IDLE, "a request nobody took is withdrawn: %s", last);
    const int lines = used + refused;
    calls = 0, fight_lab_frame(&cpu); WANT(!calls && used + refused == lines, "nothing asked, nothing done");
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
