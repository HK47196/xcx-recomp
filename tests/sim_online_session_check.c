// Host check of the squad session (runtime/sim_online.c: online_session, online_ext_session, online_ext_on): whose
// squad each reports, above all with both on (Hybrid), and of the answers to the game's "connected?"
// (rt_sim_connected) per object asked and caller. Run by tests/sim_online_session_test.py. No game files.
#include <stdarg.h>
#include <stdio.h>

#include "../runtime/sim_online.c"

// ---- stubs for what sim_online.c reaches
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}
// The boot and routing calls (sim_online_init, the hooked functions): the check calls none of them.
uint64_t hostfn_register(const char *name, GuestFn fn) { (void)name, (void)fn; return 0; }
// The main module: NULL, or one whose base puts the online manager's holder (main+ONLINE_GLOBAL) on fake_global.
static const RtLoaded *module;
const RtLoaded *ldr_module(int i) { (void)i; return module; }
int online_owner(int opt) { (void)opt; return OWN_GAME; }
int online_route_apply(void) { return 0; }
void online_route_close(void) {}
int rt_patch_set(const char *name) { (void)name; return -1; }
static int set_on;       // the sim_online set is on this run
int rt_patch_enabled(int set) { (void)set; return set_on; }
static int mode = ONLINE_SIMULATED, answers_held;
int online_mode(void) { return mode; }
int session_answers_on(void) { return online_ext_on() || answers_held; }
void rt_patch_switch(int set, int on) { (void)set, (void)on; }
void *rt_patch_page(void) { return NULL; }
static int world_loaded;
int rt_world_loaded(void) { return world_loaded; }
int test_key_set(const char *name) { (void)name; return 0; }
const char *test_key(const char *name) { (void)name; return NULL; }
void session_answers_log(void) {}
void party_slots_reset(void) {}
static int titles;       // times the co-op add-on was told of the return to the title
void coop_addon_title(void) { titles++; }
// The squad's BLADEs (sim_roster.c, sim_build.c, sim_looks.c): the Player List records, which the check never fills.
int sim_roster_squad(const char **names, int *divs, int *ids, int cap) { (void)names, (void)divs, (void)ids, (void)cap; return 0; }
void sim_roster_look_key(int id, uint64_t *key, int *sex_hint) { (void)id, *key = 0, *sex_hint = 0; }
int sim_build_level(int id) { (void)id; return 1; }
void sim_build_init(Cpu *c) { (void)c; }
void sim_build_put(uint8_t *block, uint64_t key) { (void)block, (void)key; }
void sim_looks_init(Cpu *c) { (void)c; }
void squad_local_poll(Cpu *c) { (void)c; }
void sim_look_put(uint8_t *avatar, uint64_t key, int sex_hint) { (void)avatar, (void)key, (void)sex_hint; }
int sim_looks_ready(void) { return 1; }
int sim_build_ready(void) { return 1; }

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- "connected?" (rt_sim_connected)
// The manager's chain as main+0x46014c reads it: *(main+ONLINE_GLOBAL) = global, *(global+0x78) = mgr,
// mgr+0xce0 = the squad, mgr+0xcf0 = the room.
static _Alignas(16) uint8_t fake_mgr[0x1000], fake_global[0x100], squad_obj[0x40], room_obj[0x40], room_obj2[0x40],
    other_obj[0x40];
static uint64_t fake_holder;   // main+ONLINE_GLOBAL
static RtLoaded fake_module;
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void manager_up(uint8_t *room) {
    fake_holder = (uint64_t)(uintptr_t)fake_global;
    put64(fake_global + 0x78, (uint64_t)(uintptr_t)fake_mgr);
    put64(fake_mgr + 0xce0, (uint64_t)(uintptr_t)squad_obj);
    put64(fake_mgr + 0xcf0, (uint64_t)(uintptr_t)room);
}
// The callers: main+0x45ea58's call (an ordinary caller of the room) and the two in room_no_callers.
enum { ORDINARY_RET = 0x45ea6c, ROOM_STATE_CHECK_RET = 0x1197c8, MODE_COND_CHECK_RET = 0xc8e40 };
#define OBJ(o) ((uint64_t)(uintptr_t)(o))
// The hook's answer: 1 yes, 0 no, -1 the game's own (x0 must then be as the caller left it).
static int ask(uint64_t receiver, uint64_t ret) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = receiver;
    c.x[30] = (module ? module->base : 0) + ret;
    if (!rt_sim_connected(&c)) return c.x[0] == receiver ? -1 : -2;   // -2: fell through with x0 changed
    return c.x[0] == 0 || c.x[0] == 1 ? (int)c.x[0] : -3;
}
static int fails_connected(void);

int main(void) {
    CHECK(online_session() == SESSION_NONE && !online_ext_on());

    // The return to the title is told to the co-op add-on once.
    sim_online_poll();
    world_loaded = 1;
    sim_online_poll();
    sim_online_poll();
    CHECK(!titles);
    world_loaded = 0;
    sim_online_poll();
    sim_online_poll();
    CHECK(titles == 1);

    // The add-on's session alone.
    online_ext_session(1);
    CHECK(online_session() == SESSION_EXT && online_ext_on() == 1);
    online_ext_session(0);
    CHECK(online_session() == SESSION_NONE && !online_ext_on());

    // The generation moves when a session begins, not when it is told again or ends.
    unsigned gen = online_ext_generation();
    online_ext_session(1);
    CHECK(online_ext_generation() == gen + 1);
    online_ext_session(1);
    online_ext_session(5);
    CHECK(online_ext_generation() == gen + 1);
    online_ext_session(0);
    CHECK(online_ext_generation() == gen + 1);
    online_ext_session(0);
    online_ext_session(1);
    CHECK(online_ext_generation() == gen + 2);
    online_ext_session(0);

    // Hybrid: Quick Assignment's squad joined, then the add-on's session. Ours is reported first; the add-on's
    // still shows.
    join("check");
    CHECK(online_session() == SESSION_SIM && !online_ext_on());
    online_ext_session(1);
    CHECK(online_session() == SESSION_SIM && online_ext_on() == 1);
    online_ext_session(0);
    CHECK(online_session() == SESSION_SIM && !online_ext_on());

    // Leaving our squad leaves the add-on's session as it is.
    online_ext_session(7);   // any non-zero is on
    leave("check");
    CHECK(online_session() == SESSION_EXT && online_ext_on() == 1);

    online_ext_session(0);
    fails_connected();

    if (fails) return 1;
    printf("ok: sim_online.c squad session\n");
    return 0;
}

static int fails_connected(void) {
    const uint64_t squad = OBJ(squad_obj), room = OBJ(room_obj), other = OBJ(other_obj);
    const uint64_t rets[] = {ORDINARY_RET, ROOM_STATE_CHECK_RET, MODE_COND_CHECK_RET};
    sim_set = 0;   // this build has the set (sim_online_init is not run here); set_on says whether it is on
    fake_module.base = (uint64_t)(uintptr_t)&fake_holder - ONLINE_GLOBAL;
    module = &fake_module;
    manager_up(room_obj);
    leave("check");
    CHECK(online_session() == SESSION_NONE && !online_ext_on());

    // The set off (Online mode Off, or every option an add-on's): the game's code for every object and caller.
    set_on = 0;
    join("check");
    for (size_t i = 0; i < 3; i++) {
        CHECK(ask(squad, rets[i]) == -1);
        CHECK(ask(room, rets[i]) == -1);
        CHECK(ask(other, rets[i]) == -1);
        CHECK(ask(0, rets[i]) == -1);
    }
    leave("check");

    // Simulated, not in a squad: no, but the room hears the game's own answer.
    set_on = 1, mode = ONLINE_SIMULATED;
    CHECK(ask(squad, ORDINARY_RET) == 0);
    CHECK(ask(room, ORDINARY_RET) == -1);
    CHECK(ask(other, ORDINARY_RET) == 0);
    CHECK(ask(0, ORDINARY_RET) == 0);
    CHECK(ask(room, ROOM_STATE_CHECK_RET) == 0 && ask(room, MODE_COND_CHECK_RET) == 0);

    // Simulated, in a squad: the squad (and any other object) is connected, the room is the game's to answer, and
    // the barracks and the Mode condition hear no whatever object they ask about.
    join("check");
    CHECK(ask(squad, ORDINARY_RET) == 1);
    CHECK(ask(other, ORDINARY_RET) == 1);
    CHECK(ask(0, ORDINARY_RET) == 1);
    CHECK(ask(room, ORDINARY_RET) == -1);
    for (size_t i = 1; i < 3; i++) {
        CHECK(ask(room, rets[i]) == 0);
        CHECK(ask(squad, rets[i]) == 0);
        CHECK(ask(other, rets[i]) == 0);
        CHECK(ask(0, rets[i]) == 0);
    }
    // only the exact return addresses
    CHECK(ask(room, ROOM_STATE_CHECK_RET + 4) == -1 && ask(squad, MODE_COND_CHECK_RET - 4) == 1);

    // The room is read afresh: a new room object is the room, the old one another object.
    manager_up(room_obj2);
    CHECK(ask(OBJ(room_obj2), ORDINARY_RET) == -1);
    CHECK(ask(room, ORDINARY_RET) == 1);
    manager_up(room_obj);

    // No manager yet, at each link of the chain: no object can be told apart, so the squad's answer (in a squad: yes),
    // with the two callers' no.
    fake_holder = 0;
    CHECK(ask(room, ORDINARY_RET) == 1 && ask(room, MODE_COND_CHECK_RET) == 0);
    manager_up(room_obj);
    put64(fake_global + 0x78, 0);
    CHECK(ask(room, ORDINARY_RET) == 1 && ask(room, ROOM_STATE_CHECK_RET) == 0);
    manager_up(room_obj);

    // Hybrid: while an add-on's session is on, or its room still closing (held), the room hears what the squad
    // hears; the two callers still hear no. Both orders of joining and leaving.
    mode = ONLINE_HYBRID;
    CHECK(ask(room, ORDINARY_RET) == -1);
    online_ext_session(1);   // ours first, then the add-on's
    CHECK(ask(room, ORDINARY_RET) == 1 && ask(squad, ORDINARY_RET) == 1);
    CHECK(ask(other, ORDINARY_RET) == 1 && ask(0, ORDINARY_RET) == 1);
    CHECK(ask(room, MODE_COND_CHECK_RET) == 0 && ask(room, ROOM_STATE_CHECK_RET) == 0);
    CHECK(ask(other, MODE_COND_CHECK_RET) == 0 && ask(0, ROOM_STATE_CHECK_RET) == 0);
    leave("check");          // the add-on's alone
    CHECK(online_session() == SESSION_EXT);
    CHECK(ask(room, ORDINARY_RET) == 1 && ask(squad, ORDINARY_RET) == 1 && ask(room, MODE_COND_CHECK_RET) == 0);
    online_ext_session(0);
    answers_held = 1;        // the add-on's room is still closing
    CHECK(ask(room, ORDINARY_RET) == 0);   // held: what the squad hears (no squad: no)
    answers_held = 0;
    CHECK(ask(room, ORDINARY_RET) == -1);
    online_ext_session(1);   // the add-on's first, then ours
    join("check");
    CHECK(ask(room, ORDINARY_RET) == 1);
    online_ext_session(0);
    CHECK(ask(room, ORDINARY_RET) == -1 && ask(squad, ORDINARY_RET) == 1);
    leave("check");

    // Online mode Co-op with the set on: the room hears what the squad hears; the two callers still hear no.
    mode = ONLINE_COOP;
    join("check");
    CHECK(ask(room, ORDINARY_RET) == 1 && ask(squad, ORDINARY_RET) == 1);
    CHECK(ask(other, ORDINARY_RET) == 1 && ask(0, ORDINARY_RET) == 1);
    CHECK(ask(room, MODE_COND_CHECK_RET) == 0 && ask(room, ROOM_STATE_CHECK_RET) == 0);
    leave("check");
    CHECK(ask(room, ORDINARY_RET) == 0);

    // More callers than the log notes: every one still answered, the log says once that it stops.
    mode = ONLINE_SIMULATED;
    join("check");
    for (uint64_t r = 0x100000; r < 0x100000 + 4 * (CONNECTED_SEEN + 50); r += 4) CHECK(ask(squad, r) == 1);
    CHECK(connected_full_said == 1);
    CHECK(ask(room, MODE_COND_CHECK_RET) == 0 && ask(room, ORDINARY_RET) == -1);
    leave("check");

    // No main module: the game's code.
    mode = ONLINE_SIMULATED;
    module = NULL;
    CHECK(ask(room, ORDINARY_RET) == -1 && ask(squad, ORDINARY_RET) == -1);
    set_on = 0;
    return fails;
}
