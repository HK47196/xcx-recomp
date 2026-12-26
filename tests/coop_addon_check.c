// The built-in co-op add-on (runtime/coop_addon.c, docs/sim-online/addon.md) with the host around it replaced: the
// settings, the log, the add-on registration, the cards' waits and reports, the toast and online_ext_session are in
// this file, so each case says what the screens and the log were told. The session, the transport and its loopback
// backend are the real ones: the other members of a room are sessions this file opens beside the add-on's.
// tests/coop_addon_test.py builds it with the platform file of the system it runs on.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the clipboard is this file's: a test leaves the computer's alone
#define plat_clipboard_set test_clipboard_set
#include "../runtime/coop_addon.c"

// The sockets are this file's too: every one is opened on 127.0.0.1, so no case listens on the computer's network (a
// socket on all of them makes Windows ask whoever runs the check to let it through the firewall, for each new build
// of it). "This computer's address" is one kept for documentation (RFC 5737), the same on every computer, so the
// invite that adds it is checked everywhere. A datagram from a loopback socket to another address never leaves the
// computer; the transport ignores the failed send, as it ignores a send nobody answers.
#define plat_udp_open udp_open_any
#define plat_udp_own_ip4 udp_own_ip4_any
#include "../runtime/platform/udp.c"
#undef plat_udp_open
#undef plat_udp_own_ip4
PlatUdp *plat_udp_open(uint32_t ip4, uint16_t port, size_t buffer) {
    return udp_open_any(ip4 ? ip4 : PLAT_UDP_LOCALHOST, port, buffer);
}
uint32_t plat_udp_own_ip4(void) { return 0xc0000201u; }   // 192.0.2.1

// the game adapter, as this file plays it: what the add-on told it
static int game_registered, game_rooms, game_station, game_members, game_messages, game_message_from, game_message_kind;
static int game_message_byte;
int coop_game_register(const char *owner) { return game_registered += !strcmp(owner, "co-op"); }
static unsigned couch_port;   // the room coop_couch.c was told of, for a second player on this computer
void coop_couch_room(unsigned port) { couch_port = port; }
void coop_game_room(int on, unsigned station) { game_rooms += on ? 1 : -1, game_station = (int)station, game_members = 0; }
void coop_game_member(const CoopPeer *peer, int joined) { (void)peer, game_members += joined ? 1 : -1; }
void coop_game_message(const CoopPeer *from, unsigned kind, const uint8_t *bytes, size_t size) {
    game_messages++, game_message_from = from->station, game_message_kind = (int)kind;
    game_message_byte = size ? bytes[0] : -1;
}

static int failures, checks;
#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        checks++;                                                                                                     \
        if (!(cond)) {                                                                                                \
            failures++;                                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                               \
            printf(__VA_ARGS__);                                                                                      \
            printf("\n");                                                                                             \
        }                                                                                                             \
    } while (0)

// A check inside the host's functions: it fails the test like CHECK, but is not counted, since how often the add-on
// calls the host depends on the order in which the hub hears the games.
#define MUST(cond, ...)                                                                                               \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            failures++;                                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                               \
            printf(__VA_ARGS__);                                                                                      \
            printf("\n");                                                                                             \
        }                                                                                                             \
    } while (0)

// ---- the host, as this file plays it

// The log since the last host_clear, one line after the other.
static char logged[16384];
void rt_log(const char *fmt, ...) {
    size_t n = strlen(logged);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(logged + n, sizeof logged - n, fmt, ap);
    va_end(ap);
    n = strlen(logged);
    if (n + 1 < sizeof logged) logged[n] = '\n', logged[n + 1] = 0;
}
static int log_has(const char *text) { return strstr(logged, text) != NULL; }

static char clipboard[128];
int test_clipboard_set(const char *utf8) { return snprintf(clipboard, sizeof clipboard, "%s", utf8) > 0; }

static const char *set_addon, *set_port, *set_start, *set_network, *set_address, *set_secret, *set_players;
const char *cfg_get(const char *name) {
    if (!strcmp(name, "XCX_COOP_ADDON")) return set_addon;
    if (!strcmp(name, "XCX_COOP_PORT")) return set_port;
    if (!strcmp(name, "XCX_COOP_START")) return set_start;
    if (!strcmp(name, "XCX_COOP_NETWORK")) return set_network;
    if (!strcmp(name, "XCX_COOP_ADDRESS")) return set_address;
    if (!strcmp(name, "XCX_COOP_SECRET")) return set_secret;
    return NULL;
}
// The one setting the add-on reads with its default: NULL here stands for the row's "2".
const char *cfg_value(const char *name) {
    MUST(!strcmp(name, "XCX_COOP_PLAYERS"), "cfg_value(%s)", name);
    return set_players ? set_players : "2";
}

static OnlineAddon kept;            // the registration, as online_route.c keeps it
static int kept_on, registrations;
static const OnlineAddon *other_addon;   // an add-on that registered before ours
static int accept_registration = 1;
int online_addon_register(const OnlineAddon *a) {
    registrations++;
    if (!accept_registration) return 0;
    kept = *a;
    kept_on = 1;
    return 1;
}
const OnlineAddon *online_addon(void) { return other_addon ? other_addon : kept_on ? &kept : NULL; }

static int mode = ONLINE_COOP;
int online_mode(void) { return mode; }

static unsigned wait_now;           // the card's open wait
unsigned online_addon_wait(void) { return wait_now; }

// What the add-on told the screens, in order: "D<wait>:<passcode>:<mode>:<label>:<status>" for a report with
// details, "F<wait>:<text>" ("F<wait>:(the game's)" for no text) and "K<wait>" for a plain report, "T:<text>" for a toast, "S:<status>" for a status,
// "E1" and "E0" for online_ext_session.
static char told[4096];
static int details_open;            // the details screen is open: a status is accepted
static int details_later;           // the answer leaves the screen closed (it opens some frames later in the game)
static int session_on, sessions_begun;
static void tell(const char *fmt, ...) {
    size_t n = strlen(told);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(told + n, sizeof told - n, fmt, ap);
    va_end(ap);
    n = strlen(told);
    if (n + 1 < sizeof told) told[n] = ' ', told[n + 1] = 0;
}
int online_addon_report(unsigned wait, int ok, const char *text) {
    if (!wait || wait != wait_now) return 0;
    if (ok) tell("K%u", wait);
    else tell("F%u:%s", wait, text ? text : "(the game's)");
    wait_now = 0;
    return 1;
}
int online_addon_report_details(unsigned wait, const OnlineAddonDetails *d) {
    if (!wait || wait != wait_now) return 0;
    tell("D%u:%s:%d:%s:%s", wait, d->passcode ? d->passcode : "", d->mode, d->label ? d->label : "",
         d->status ? d->status : "");
    MUST(!d->passcode || (strlen(d->passcode) >= 1 && strlen(d->passcode) <= ONLINE_ADDON_PASSCODE_MAX &&
                          (strlen(d->passcode) > ONLINE_ADDON_FIELD_MAX) == (d->field != NULL)),
         "the passcode %s fits the screen's field, or the field has words", d->passcode);
    MUST(!d->field || strlen(d->field) <= ONLINE_ADDON_FIELD_MAX, "and the words fit");
    MUST(!d->label || strlen(d->label) <= ONLINE_ADDON_LABEL_MAX, "the label fits");
    MUST(!d->status || strlen(d->status) <= ONLINE_ADDON_STATUS_MAX, "the status fits");
    wait_now = 0;
    details_open = !details_later;
    return 1;
}
int online_addon_details_status(const char *status) {
    MUST(strlen(status) >= 1 && strlen(status) <= ONLINE_ADDON_STATUS_MAX, "the status %s fits", status);
    if (!details_open) return 0;
    tell("S:%s", status);
    return 1;
}
// The text catalog (runtime/ui_text.c) in English: the add-on takes its words on the game's screens from it. The catalog's
// own entries and their fit in each language's rows are checked by tests/native_ui (message_text_test.c).
const char *ui_text(UiTextId id) {
    switch (id) {
    case UI_COOP_SQUAD_FULL: return "The squad is full.";
    case UI_COOP_REMOVED: return "You were removed from the squad.";
    case UI_COOP_ENDED: return "The squad has ended.";
    case UI_COOP_PLAYERS: return "Players:";
    case UI_COOP_COPIED: return "Copied";
    default: return "";
    }
}
int online_addon_toast(const char *text) {
    MUST(strlen(text) >= 1 && strlen(text) <= 46, "the toast fits: %s", text);
    tell("T:%s", text);
    return 1;
}
void online_ext_session(int on) {
    MUST(on != session_on, "online_ext_session(%d) is a change", on);
    session_on = on;
    sessions_begun += on;
    tell("E%d", on);
}

void rt_mods_shutdown(void) {}      // the rest of the game's one call into the platform file's exit path

static void host_clear(void) { logged[0] = 0, told[0] = 0; }

// A new run of the game: the add-on as it is before coop_addon_init, and the host with nothing registered.
static void new_run(const char *addon, const char *port, const char *start) {
    coop_addon_close();
    memset(&g, 0, sizeof g);
    memset(&kept, 0, sizeof kept);
    kept_on = registrations = 0;
    other_addon = NULL;
    accept_registration = 1;
    mode = ONLINE_COOP;
    wait_now = 0;
    details_open = details_later = session_on = sessions_begun = 0;
    set_addon = addon, set_port = port, set_start = start, set_network = set_address = set_secret = NULL;
    set_players = "4";  // most cases fill a room of four; test_capacity takes the default
    clipboard[0] = 0;
    // short periods, so a member that is lost and a room that never answers are seen in a second
    addon_times = (CoopTpConfig){.alive_ms = 50, .loss_ms = 700, .hold_ms = 100};
    host_clear();
}

// ---- the other games of a room: sessions on the real transport

enum { OTHERS = 4 };
static CoopSession *other[OTHERS];
static void others_poll(void) {
    for (int i = 0; i < OTHERS; i++)
        if (other[i]) coop_session_poll(other[i]);
}
static CoopSession *other_new(int i) {
    if (!other[i]) other[i] = coop_session_new(NULL, NULL);
    return other[i];
}
static void others_free(void) {
    for (int i = 0; i < OTHERS; i++)
        if (other[i]) coop_session_free(other[i]), other[i] = NULL;
}
static CoopTpConfig other_config(unsigned port) {
    CoopTpConfig c = {.backend = COOP_TP_LOOPBACK, .capacity = COOP_MAX_PEERS, .port = (uint16_t)port,
                      .alive_ms = 50, .loss_ms = 700, .hold_ms = 100};
    return c;
}

// Polls the add-on and the other games until done() or five seconds.
static int until(int (*done)(void)) {
    for (uint64_t t0 = plat_now_ms(); plat_now_ms() - t0 < 5000; plat_sleep_ms(2)) {
        coop_addon_poll();
        others_poll();
        if (done()) return 1;
    }
    return 0;
}
static int addon_active(void) { return g.session && coop_session_state(g.session) == COOP_SESSION_ACTIVE; }
static int addon_idle(void) { return !g.session || coop_session_state(g.session) == COOP_SESSION_IDLE; }
static unsigned want_count;
static int addon_counts(void) { return addon_active() && coop_roster_count(g.session) == want_count; }
static int other0_active(void) { return coop_session_state(other[0]) == COOP_SESSION_ACTIVE; }
static int other0_knows_two(void) { return other0_active() && coop_roster_count(other[0]) == 2; }
static int two_active(void) { return other0_active() && coop_session_state(other[1]) == COOP_SESSION_ACTIVE; }
static int count_is(unsigned n) { return want_count = n, until(addon_counts); }

static unsigned third_reason;
static void third_hears(void *context, int started, unsigned reason) {
    (void)context;
    if (!started) third_reason = reason;
}
static int third_ended(void) { return third_reason != 0; }

// ---- the cases

// Without the setting nothing registers and the poll does nothing; with another add-on there first, ours stays out.
static void test_not_asked(void) {
    const char *off[] = {NULL, "", "0"};
    for (int i = 0; i < 3; i++) {
        new_run(off[i], NULL, "create");
        coop_addon_init();
        CHECK(!registrations && !g.registered, "coop_addon %s registers nothing", off[i] ? off[i] : "(unset)");
        for (int k = 0; k < 3; k++) coop_addon_poll();
        CHECK(!g.session && !logged[0] && !told[0], "and a poll does nothing, coop_start included");
    }
    new_run("1", NULL, "create");
    static const OnlineAddon lua = {.size = sizeof lua, .name = "a mod's add-on"};
    other_addon = &lua;
    coop_addon_init();
    CHECK(!registrations && !g.registered && log_has("another add-on registered first"),
          "another add-on keeps the place");
    coop_addon_poll();
    CHECK(!g.session && !told[0], "and nothing is started");
    new_run("1", NULL, "create");
    accept_registration = 0;   // the Online mode had applied, or the table refused it
    coop_addon_init();
    CHECK(registrations == 1 && !g.registered, "a refused registration");
    coop_addon_poll();
    CHECK(!g.session && !told[0], "starts nothing");
}

static void test_registration(void) {
    new_run("1", NULL, NULL);
    coop_addon_init();
    CHECK(registrations == 1 && g.registered == 1, "registered once");
    CHECK(kept.size == sizeof kept && !strcmp(kept.name, "co-op"), "size and name");
    CHECK(kept.options == (1u << OPT_CREATE | 1u << OPT_PASSCODE),
          "serves create and passcode only (%#x)", kept.options);
    CHECK(kept.create && kept.join && kept.leave && !kept.friends, "handlers for what it serves");
    CHECK(kept.flags == ONLINE_ADDON_DETAILS && kept.start, "a details screen with Start");
    CHECK(!kept.credit, "no credit of its own: the row file's line stands");
    for (int k = 0; k < 3; k++) coop_addon_poll();
    CHECK(!g.session && !told[0] && !logged[0], "no room until a card or a setting asks");
    CHECK(kept.join("") == 0, "the join card with a session up, and none is: 0");
    kept.leave();
    kept.start();
    CHECK(!g.session && !told[0] && !logged[0], "leave and Start with no room do nothing");
}

// The create card: the wait is answered with the room's passcode once the room is up, the session is told on, other
// games join and leave by that passcode, and Leave ends it.
static void test_create_card(void) {
    new_run("1", NULL, NULL);
    coop_addon_init();
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1] = "x";
    wait_now = 7;
    CHECK(kept.create(passcode, sizeof passcode) == 2, "create answers pending");
    unsigned port = (unsigned)atoi(passcode);
    CHECK(port >= 1 && port <= 65535 && port == g.port, "the buffer has the room's port (%s)", passcode);
    CHECK(!told[0] && wait_now == 7, "nothing is told before the room is up");
    CHECK(log_has("coop: creating a room on port"), "the log says so");
    CHECK(kept.join("") == 0, "the join card's question while the room is still being made: not in a session yet");
    CHECK(until(addon_active), "the room comes up");
    char want[128];
    snprintf(want, sizeof want, "D7:%s:%d:Players::1 / 4 E1 ", passcode, ONLINE_ADDON_MODE_DEFAULT);
    CHECK(!strcmp(told, want), "the wait's answer, then the session on: %s", told);
    CHECK(couch_port == g.port, "a room on this computer is told to coop_couch.c");
    couch_port = 0;
    CHECK(log_has("coop: session started: room on port") &&
          log_has("this game is peer 1 at station 1, the owner is peer 1"),
          "the start in the log: %s", logged);
    CHECK(kept.join("") == 1, "the join card with the session up: this game is in it");
    char second[ONLINE_ADDON_PASSCODE_MAX + 1];
    wait_now = 8;
    CHECK(kept.create(second, sizeof second) == 0 && !second[0] && log_has("create refused"), "no second room");
    CHECK(kept.join("12345") == 0 && log_has("join refused: this game is already in the room"),
          "and no join elsewhere");
    wait_now = 0;

    host_clear();
    CoopTpConfig c = other_config(port);
    CHECK(coop_session_join(other_new(0), &c) && coop_session_join(other_new(1), &c), "two games join by the passcode");
    CHECK(count_is(3) && until(two_active), "the add-on's roster has them");
    CHECK(log_has("joined at station 2") && log_has("joined at station 3") && log_has("3 in the room"),
          "log: %s", logged);
    CHECK(strstr(told, "S:2 / 4 ") && strstr(told, "S:3 / 4 "), "the details screen's count follows: %s", told);
    host_clear();
    kept.start();
    CHECK(log_has("Start pressed with 3 in the room (members 0x7)") && !told[0], "Start only logs: %s", logged);

    host_clear();
    unsigned leaver = coop_session_self(other[0]);   // 2 or 3: the hub seats the two in the order it heard them
    coop_session_leave(other[0]);
    CHECK(count_is(2), "one leaves");
    snprintf(want, sizeof want, "peer %u left station %u: left (reason 1): 2 in the room", leaver, leaver);
    CHECK(leaver >= 2 && log_has(want) && !strcmp(told, "S:2 / 4 "), "%s|%s", logged, told);
    host_clear();
    coop_session_free(other[1]), other[1] = NULL;   // as a game that closes
    CHECK(count_is(1), "the other goes");
    CHECK(session_on == 1 && !strstr(told, "E0"), "the session stays on with this game alone");

    host_clear();
    kept.leave();
    CHECK(addon_idle() && !strcmp(told, "E0 "), "Leave ends it, with no toast and no report: %s", told);
    CHECK(log_has("coop: leaving the room on port") && log_has("coop: session ended: left (reason 1)"),
          "log: %s", logged);
    CHECK(kept.join("") == 0 && !atomic_load(&g.live), "and this game is in no room");
    others_free();
}

// A create with the port set, and one whose port is taken.
static void test_create_port(void) {
    CoopTpConfig c = other_config(0);
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "another game's room");
    unsigned taken = coop_session_port(other[0]);
    char text[16];
    snprintf(text, sizeof text, "%u", taken);
    new_run("1", text, NULL);
    coop_addon_init();
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1] = "x";
    wait_now = 3;
    CHECK(kept.create(passcode, sizeof passcode) == 0 && !passcode[0], "create on a taken port fails at once");
    CHECK(log_has("create failed") && !told[0] && addon_idle() && !atomic_load(&g.live), "and nothing is left over");
    others_free();
    // the same port, free now
    wait_now = 4;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && (unsigned)atoi(passcode) == taken,
          "coop_port is the room's port");
    CHECK(until(addon_active), "it comes up");
    const char *bad[] = {"port", "70000", "-1", "80a"};
    for (int i = 0; i < 4; i++) {
        new_run("1", bad[i], NULL);
        coop_addon_init();
        wait_now = 5;
        CHECK(kept.create(passcode, sizeof passcode) == 2 && log_has("is not a port"),
              "coop_port %s: any free port", bad[i]);
    }
    new_run("1", "0", NULL);
    coop_addon_init();
    wait_now = 6;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && !log_has("is not a port"), "coop_port 0 is any free port");
}

// The join card: by passcode into another game's room; the room's end reaches the screens.
static void test_join_card(void) {
    couch_port = 0;
    CoopTpConfig c = other_config(0);
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "another game's room");
    char passcode[16];
    snprintf(passcode, sizeof passcode, "%u", coop_session_port(other[0]));
    new_run("1", NULL, NULL);
    coop_addon_init();
    wait_now = 11;
    CHECK(kept.join(passcode) == 2 && !told[0], "join answers pending");
    CHECK(until(addon_active), "the seat comes");
    char want[128];
    snprintf(want, sizeof want, "D11:%s:%d:Players::1 / 4 E1 S:2 / 4 ", passcode, ONLINE_ADDON_MODE_DEFAULT);
    CHECK(count_is(2) && !strcmp(told, want), "the answer, the session on, then the creator as a member: %s", told);
    CHECK(couch_port != g.port, "somebody else's room is not");
    CHECK(log_has("this game is peer 2 at station 2, the owner is peer 1") && log_has("peer 1 joined at station 1"),
          "log: %s", logged);
    CHECK(kept.join("") == 1, "in the session");

    host_clear();
    coop_session_leave(other[0]);   // the creator leaves: the room ends
    CHECK(until(addon_idle), "the end reaches the add-on");
    CHECK(!strcmp(told, "S:1 / 4 T:The squad has ended. E0 "), "the creator left, a toast, the session off: %s", told);
    CHECK(log_has("coop: session ended: the room closed (reason 4)"), "log: %s", logged);
    CHECK(kept.join("") == 0, "in no session");

    // the same games again: a second session in one process
    CHECK(coop_session_create(other[0], &c) && until(other0_active), "the room again");
    snprintf(passcode, sizeof passcode, "%u", coop_session_port(other[0]));
    host_clear();
    wait_now = 12;
    CHECK(kept.join(passcode) == 2 && count_is(2), "a second join");
    CHECK(strstr(told, "D12:") && strstr(told, " E1 ") && sessions_begun == 2, "told as the first was: %s", told);
    host_clear();
    coop_session_leave(other[0]);
    CHECK(until(addon_idle) && strstr(told, "E0"), "and ended as the first was");

    // the screen opens after the creator arrived (as in the game): the poll gives it the count it missed, once
    CHECK(coop_session_create(other[0], &c) && until(other0_active), "the room a third time");
    snprintf(passcode, sizeof passcode, "%u", coop_session_port(other[0]));
    host_clear();
    wait_now = 13, details_later = 1;
    CHECK(kept.join(passcode) == 2 && count_is(2), "a third join");
    snprintf(want, sizeof want, "D13:%s:%d:Players::1 / 4 E1 ", passcode, ONLINE_ADDON_MODE_DEFAULT);
    CHECK(!strcmp(told, want), "the creator's arrival found no screen: %s", told);
    details_open = 1;
    for (int i = 0; i < 3; i++) coop_addon_poll();
    CHECK(!strcmp(told + strlen(want), "S:2 / 4 "), "the open screen got the count once: %s", told);
    CHECK(log_has("coop: the details screen shows 1 / 4") && log_has("coop: the details screen shows 2 / 4"),
          "the counts the screen took are in the log: %s", logged);
    details_later = 0;
    host_clear();
    coop_session_leave(other[0]);
    CHECK(until(addon_idle) && strstr(told, "E0"), "and ended");
    others_free();
}

// Passcodes that name no room, a room that does not answer, and a full room.
static void test_join_fails(void) {
    new_run("1", NULL, NULL);
    coop_addon_init();
    const char *bad[] = {"abc", "0", "65536", "123456", "000080", "12-3", "1 2", " 80", "0x50", "99999999999999999999"};
    for (int i = 0; i < 10; i++) {
        wait_now = 30;
        CHECK(kept.join(bad[i]) == 0 && addon_idle() && !told[0], "passcode %s is refused at once", bad[i]);
    }
    CHECK(log_has("the passcode is no invite and not a room's port") && !g.session, "with a line and no session made");

    // a port nobody listens on: another game's room that has ended
    CoopTpConfig c = other_config(0);
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "a room");
    char passcode[16];
    snprintf(passcode, sizeof passcode, "%u", coop_session_port(other[0]));
    others_free();
    host_clear();
    wait_now = 31;
    CHECK(kept.join(passcode) == 2, "join answers pending");
    CHECK(until(addon_idle), "it gives up after loss_ms");
    CHECK(!strcmp(told, "F31:(the game's) "), "the game's own message, in its language, and no session: %s", told);
    CHECK(log_has("coop: session ended: no answer (reason 16)") && !session_on, "log: %s", logged);

    // a full room
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "a room");
    c.port = (uint16_t)coop_session_port(other[0]);
    snprintf(passcode, sizeof passcode, "%u", c.port);
    for (int i = 1; i < OTHERS; i++) CHECK(coop_session_join(other_new(i), &c), "member %d", i);
    for (uint64_t t0 = plat_now_ms(); plat_now_ms() - t0 < 5000 && coop_roster_count(other[0]) < 4; plat_sleep_ms(2))
        others_poll();
    CHECK(coop_roster_count(other[0]) == 4, "four games fill it");
    host_clear();
    wait_now = 32;
    CHECK(kept.join(passcode) == 2 && until(addon_idle), "a fifth is turned away");
    CHECK(!strcmp(told, "F32:The squad is full. ") && log_has("the room is full (reason 17)"), "%s|%s", told, logged);
    others_free();
}

// The seats of a room this game creates (coop_players), and the count a joiner reads from the room itself.
static void test_capacity(void) {
    new_run("1", NULL, NULL);
    set_players = NULL;     // the default
    coop_addon_init();
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1];
    wait_now = 33;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && until(addon_active), "a room with the default seats");
    char want[128];
    snprintf(want, sizeof want, "D33:%s:%d:Players::1 / 2 E1 ", passcode, ONLINE_ADDON_MODE_DEFAULT);
    CHECK(!strcmp(told, want) && log_has("the owner is peer 1, 2 seats"), "%s|%s", told, logged);
    CoopTpConfig c = other_config((unsigned)atoi(passcode));
    CHECK(coop_session_join(other_new(0), &c) && count_is(2) && until(other0_active), "a second player");
    CHECK(coop_session_capacity(other[0]) == 2, "who reads the room's seats from it, not from its own config");
    CoopSession *third = other_new(1);
    coop_on_session(third, third_hears, NULL);
    third_reason = 0;
    CHECK(coop_session_join(third, &c) && until(third_ended), "a third is turned away");
    CHECK(third_reason == COOP_TP_FULL && coop_roster_count(g.session) == 2, "as full (%u)", third_reason);
    kept.leave();
    others_free();

    // another game's room of three: the joining add-on shows its seats
    c = other_config(0);
    c.capacity = 3;
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "another game's room of three");
    snprintf(passcode, sizeof passcode, "%u", coop_session_port(other[0]));
    new_run("1", NULL, NULL);
    coop_addon_init();
    wait_now = 34;
    CHECK(kept.join(passcode) == 2 && until(addon_active) && count_is(2), "the join");
    CHECK(strstr(told, "Players::1 / 3 ") && strstr(told, "S:2 / 3 "), "%s", told);
    kept.leave();
    others_free();

    // a value that is no room size
    new_run("1", NULL, NULL);
    set_players = "9";
    coop_addon_init();
    wait_now = 35;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && until(addon_active), "a room all the same");
    CHECK(log_has("coop_players 9 is not 2 to 4: 2") && coop_session_capacity(g.session) == 2, "%s", logged);
    kept.leave();
}

// The card's wait times out (the host calls leave), or the screen closed it: the late outcome reports nothing.
static void test_wait_closed(void) {
    new_run("1", NULL, NULL);
    coop_addon_init();
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1];
    wait_now = 41;
    CHECK(kept.create(passcode, sizeof passcode) == 2, "create pending");
    kept.leave();       // the wait timed out: the host calls leave, and the card already shows the failure
    CHECK(addon_idle() && !told[0] && wait_now == 41, "leave drops the attempt and answers no wait: %s", told);
    wait_now = 0;
    CHECK(log_has("coop: session ended: left"), "log: %s", logged);
    for (int k = 0; k < 50; k++) coop_addon_poll(), plat_sleep_ms(2);
    CHECK(!told[0] && !session_on, "and nothing comes later");

    // the wait closed (the player left the screen) and the room still came up: the session is on, with no answer
    host_clear();
    wait_now = 42;
    CHECK(kept.create(passcode, sizeof passcode) == 2, "create pending again");
    wait_now = 0;
    CHECK(until(addon_active), "the room comes up");
    CHECK(!strcmp(told, "E1 ") && log_has("did not take the answer"),
          "the session on, the refused answer logged: %s", told);
    host_clear();
    kept.leave();
    CHECK(!strcmp(told, "E0 "), "and Leave ends it: %s", told);
}

// coop_start: a room with no card.
static void test_start_setting(void) {
    new_run("1", NULL, "create");
    coop_addon_init();
    CHECK(!g.session, "nothing before the first poll");
    CHECK(until(addon_active), "coop_start create makes a room");
    CHECK(!strcmp(told, "E1 ") && log_has("coop: coop_start: creating a room on port"),
          "no card is answered: %s", told);
    unsigned port = coop_session_port(g.session);
    CoopTpConfig c = other_config(port);
    CHECK(coop_session_join(other_new(0), &c) && count_is(2), "another game joins it");
    CHECK(!strstr(told, "S:"), "no status while no details screen is open: %s", told);
    others_free();
    CHECK(count_is(1), "and goes");

    // a second copy: coop_start with the passcode
    c = other_config(0);
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "another game's room");
    char passcode[16];
    snprintf(passcode, sizeof passcode, "%u", coop_session_port(other[0]));
    new_run("1", NULL, passcode);
    coop_addon_init();
    CHECK(until(addon_active) && count_is(2), "coop_start with a passcode joins");
    CHECK(strstr(told, "E1 ") && log_has("coop: coop_start: joining the room on port"), "log: %s", logged);
    others_free();
    CHECK(until(addon_idle), "the room ends");

    // read once: the room is not made again after it ended
    host_clear();
    for (int k = 0; k < 20; k++) coop_addon_poll();
    CHECK(addon_idle() && !logged[0], "coop_start is read once");

    const char *bad[] = {"host", "0", "70000", "create "};
    for (int i = 0; i < 4; i++) {
        new_run("1", NULL, bad[i]);
        coop_addon_init();
        for (int k = 0; k < 3; k++) coop_addon_poll();
        CHECK(!g.session && log_has("is not create, an invite or a room's port"), "coop_start %s is ignored, with a line",
              bad[i]);
    }
    // not in Online mode Off or Simulated, and not when the add-on was let go
    int modes[] = {ONLINE_OFF, ONLINE_SIMULATED};
    for (int i = 0; i < 2; i++) {
        new_run("1", NULL, "create");
        coop_addon_init();
        mode = modes[i];
        for (int k = 0; k < 3; k++) coop_addon_poll();
        CHECK(!g.session && !told[0] && log_has("coop_start ignored"), "mode %d makes no room", modes[i]);
    }
    new_run("1", NULL, "create");
    coop_addon_init();
    kept_on = 0;    // online_route_close: this game build has no online play
    for (int k = 0; k < 3; k++) coop_addon_poll();
    CHECK(!g.session && log_has("coop_start ignored"), "an add-on that was let go makes no room");
    new_run("1", NULL, "create");
    coop_addon_init();
    mode = ONLINE_HYBRID;
    CHECK(until(addon_active), "Hybrid makes the room");
}

// A room for other computers: created with coop_network, joined with its invite, from the cards and the settings.
static int other1_idle(void) { return coop_session_state(other[1]) == COOP_SESSION_IDLE; }
static CoopTpConfig by_invite(const CoopInvite *invite, unsigned i) {
    CoopTpConfig c = other_config((unsigned)(invite->address[i] & 0xffff));
    c.backend = COOP_TP_DTLS, c.ip4 = (uint32_t)(invite->address[i] >> 16);
    c.secret = invite->secret, c.secret_size = COOP_INVITE_SECRET;
    return c;
}
static void test_invite(void) {
    couch_port = 0;
    new_run("1", NULL, NULL);
    set_network = "1";
    set_address = "203.0.113.7:40000, 10.1.2, 127.0.0.1";
    coop_addon_init();
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1] = "x", want[256];
    wait_now = 61;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && until(addon_active), "a room for others");
    CoopInvite invite;
    CHECK(coop_invite_get(passcode, &invite), "its passcode is an invite: %s", passcode);
    CHECK(invite.count == 3 && invite.address[0] == plat_udp_address(0xcb007107u, 40000) &&
              invite.address[1] == plat_udp_address(PLAT_UDP_LOCALHOST, (uint16_t)g.port) &&
              invite.address[2] == plat_udp_address(plat_udp_own_ip4(), (uint16_t)g.port),
          "the addresses of the setting, with the room's port where they name none, then this computer's (%u)",
          invite.count);
    CHECK(log_has("entry 2 is no address") && !log_has("10.1.2") && !log_has("203.0.113.7"),
          "and a line for what is none, without the setting's text: %s", logged);
    snprintf(want, sizeof want, "D61:%s:%d:Players::1 / 4 E1 ", passcode, ONLINE_ADDON_MODE_DEFAULT);
    CHECK(!strcmp(told, want) && !clipboard[0], "the card gets the invite: %s", told);
    CHECK(!couch_port, "nor is a room by invite");
    CHECK(log_has(", by invite") && !log_has(passcode) && !log_has(invite.secret), "the log has no invite: %s", logged);

    CoopTpConfig c = by_invite(&invite, 1);
    CHECK(coop_session_join(other_new(0), &c) && count_is(2) && until(other0_active), "another game joins by it");
    c.secret = "ZZZZZZZZ";
    CHECK(coop_session_join(other_new(1), &c), "a game with another secret asks");
    CHECK(until(other1_idle) && coop_session_last_end(other[1]) == COOP_HUB_REFUSED &&
              coop_roster_count(g.session) == 2, "and is refused");
    others_free();
    kept.leave();
    char before[sizeof passcode];
    strcpy(before, passcode);
    wait_now = 62;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && coop_invite_get(passcode, &invite) &&
              strncmp(before + 1, passcode + 1, 4), "the next room has another secret");

    // The join card with an invite, typed small and without hyphens; the first two addresses answer nothing.
    c = by_invite(&invite, 0);
    c.ip4 = PLAT_UDP_LOCALHOST, c.port = 0, c.secret = "7Q2M9XKD";
    new_run("1", NULL, NULL);
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "another game's room");
    CoopInvite theirs = {.count = 3, .secret = "7Q2M9XKD"};
    theirs.address[0] = plat_udp_address(0xcb007107u, 40000), theirs.address[1] = plat_udp_address(0xc6336407u, 1);
    theirs.address[2] = plat_udp_address(PLAT_UDP_LOCALHOST, (uint16_t)coop_session_port(other[0]));
    char typed[COOP_INVITE_MAX + 1], *t = typed;
    coop_invite_put(&theirs, passcode);
    for (const char *p = passcode; *p; p++)
        if (*p != '-') *t++ = (char)(*p >= 'A' ? *p - 'A' + 'a' : *p);
    *t = 0;
    coop_addon_init();
    wait_now = 63;
    CHECK(kept.join(typed) == 2 && count_is(2), "the join card takes an invite, whatever coop_network says");
    CHECK(strstr(told, passcode) && strstr(told, "E1 "), "and shows it in full: %s", told);
    CHECK(log_has(", by invite") && !log_has("7Q2M9XKD"), "log: %s", logged);
    kept.leave();

    // The wrong secret from the card.
    theirs.secret[0] = '8';
    coop_invite_put(&theirs, passcode);
    host_clear();
    wait_now = 64;
    CHECK(kept.join(passcode) == 2 && until(addon_idle) && !strcmp(told, "F64:(the game's) ") &&
              log_has("another secret than the room's (reason 7)"), "another secret: %s|%s", told, logged);
    others_free();

    // From the settings, with a secret of the player's own: the invite is the same every time.
    char first[sizeof clipboard];
    for (int round = 0; round < 2; round++) {
        char text[16];
        snprintf(text, sizeof text, "%u", round ? g.port : 0);
        new_run("1", text, "create");
        set_network = "1", set_secret = "7q2m9xkd";
        coop_addon_init();
        CHECK(until(addon_active) && coop_invite_get(clipboard, &invite) && !strcmp(invite.secret, "7Q2M9XKD") &&
                  log_has("the room's invite is on the clipboard"), "coop_start create: %s|%s", clipboard, logged);
        if (round) CHECK(!strcmp(first, clipboard), "the same port and secret give the same invite");
        strcpy(first, clipboard);
    }
    new_run("1", NULL, "create");
    set_network = "1", set_secret = "short";
    coop_addon_init();
    CHECK(until(addon_active) && log_has("coop_secret is not 8 letters and digits") && clipboard[0], "a bad secret");

    c = by_invite(&theirs, 2);
    c.port = 0, c.secret = "7Q2M9XKD";
    CHECK(coop_session_create(other_new(0), &c) && until(other0_active), "another game's room");
    theirs.address[2] = plat_udp_address(PLAT_UDP_LOCALHOST, (uint16_t)coop_session_port(other[0]));
    theirs.secret[0] = '7';
    coop_invite_put(&theirs, passcode);
    new_run("1", NULL, passcode);
    coop_addon_init();
    CHECK(until(addon_active) && count_is(2) && !clipboard[0] && !log_has(passcode), "coop_start with an invite joins");
    others_free();
}

// The game ends with a room up: the members are told.
static void test_close(void) {
    new_run("1", NULL, NULL);
    coop_addon_init();
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1];
    wait_now = 51;
    CHECK(kept.create(passcode, sizeof passcode) == 2 && until(addon_active), "a room");
    CoopTpConfig c = other_config((unsigned)atoi(passcode));
    CHECK(coop_session_join(other_new(0), &c) && count_is(2) && until(other0_active), "with a member");
    host_clear();
    coop_addon_close();
    CHECK(!g.session && !strcmp(told, "S:1 / 4 E0 "), "close tells the session off, with no toast: %s", told);
    for (uint64_t t0 = plat_now_ms(); plat_now_ms() - t0 < 5000 && other0_active(); plat_sleep_ms(2)) others_poll();
    CHECK(coop_session_state(other[0]) == COOP_SESSION_IDLE && coop_session_last_end(other[0]) == COOP_HUB_CLOSED,
          "and the member's session ended with the room (reason %u)", coop_session_last_end(other[0]));
    coop_addon_close();
    coop_addon_poll();
    CHECK(!g.session, "a second close and a poll after it do nothing");
    others_free();
}

// The exit hook's leave. In the game it runs on any thread, also on one that holds the add-on's lock (a crash inside
// a poll), so it must come back either way.
static atomic_int exit_returned;

static int heard_kind, heard_size;
static void other_hears(void *context, const CoopPeer *from, unsigned kind, const uint8_t *bytes, size_t size, int to_all) {
    (void)context, (void)bytes, (void)to_all;
    if (from->station == 1) heard_kind = (int)kind, heard_size = (int)size;
}
static int other_heard(void) { return heard_kind != 0; }
static int game_heard(void) { return game_messages != 0; }

// The game adapter's side: it is told of the room, the members and their messages; it sends by station; and it, or the
// way back to the title, ends the room with the toast of an end the player did not ask for.
static void test_game_side(void) {
    new_run("1", "0", "create");
    game_registered = game_rooms = game_messages = 0;
    coop_addon_title();
    CHECK(!logged[0], "the title with no room: %s", logged);
    coop_addon_init();
    CHECK(game_registered == 1, "the adapter was not registered");
    CHECK(until(addon_active) && game_rooms == 1 && game_station == 1, "told of the room as station %d", game_station);
    CoopTpConfig c = other_config(g.port);
    CHECK(coop_session_join(other_new(0), &c) && count_is(2) && until(other0_active) && game_members == 1, "a member");
    heard_kind = 0;
    coop_on_message(other[0], other_hears, NULL);
    CHECK(until(other0_knows_two), "the member knows this game");
    CHECK(coop_addon_budget(2) == COOP_TP_BUDGET && !coop_addon_budget(1) && !coop_addon_budget(3), "the budgets");
    CHECK(coop_addon_send(2, COOP_WIRE_CARRIER, "abc", 3) && until(other_heard) && heard_kind == COOP_WIRE_CARRIER &&
          heard_size == 3, "a packet to station 2: kind %d, %d bytes", heard_kind, heard_size);
    CHECK(!coop_addon_send(1, COOP_WIRE_CARRIER, "abc", 3) && !coop_addon_send(3, COOP_WIRE_CARRIER, "abc", 3),
          "a packet to this game, or to nobody");
    CHECK(coop_session_send(other[0], 1, COOP_WIRE_STATE, "x", 1) && until(game_heard) && game_message_from == 2 &&
          game_message_kind == COOP_WIRE_STATE && game_message_byte == 'x', "a message from station %d", game_message_from);
    host_clear();
    coop_addon_title();
    CHECK(game_rooms == 0 && strstr(told, "T:The squad has ended. E0") && log_has("back at the title"), "%s|%s", told, logged);
    for (int k = 0; k < 3; k++) coop_addon_poll();
    CHECK(!g.again && !atomic_load(&g.live), "coop_start is read once");
    others_free();
}

// The split screen's first game makes its room again on the same port; a room the player left stays left.
static void test_split(void) {
    plat_setenv("XCX_COUCH_SPLIT", "1280x360");
    new_run("1", NULL, "create");
    couch_port = 0;
    coop_addon_init();
    CHECK(until(addon_active) && couch_port, "a room");
    const unsigned port = couch_port;
    coop_addon_title();
    CHECK(!atomic_load(&g.live) && g.again, "tried again later");
    coop_addon_poll();
    CHECK(!atomic_load(&g.live), "not at once");
    g.again = 1;
    couch_port = 0;
    CHECK(until(addon_active) && couch_port == port, "on port %u, not %u", couch_port, port);
    for (int k = 0; k < 6; k++) {   // rooms that do not last: a longer wait each time, up to the limit, and no toast
        host_clear();
        coop_addon_title();
        CHECK(!told[0] || !strstr(told, "T:"), "no toast again: %s", told);
        CHECK(g.couch_wait == (k == 0 ? 10000u : k == 1 ? 20000u : 40000u), "wait %u after %d", g.couch_wait, k);
        g.again = 1;
        CHECK(until(addon_active), "and back");
    }
    g.up_at -= COUCH_LASTS_MS;
    host_clear();
    coop_addon_title();
    CHECK(g.couch_wait == COUCH_AGAIN_MS && strstr(told, "T:"), "a room that lasted starts over: %u %s", g.couch_wait, told);
    g.again = 1;
    CHECK(until(addon_active), "and back");
    g.again = 0;
    coop_addon_close();
    for (int k = 0; k < 3; k++) coop_addon_poll();
    CHECK(!g.again && !atomic_load(&g.live), "left: not made again");
    couch_port = 0;
    char passcode[ONLINE_ADDON_PASSCODE_MAX + 1];
    CHECK(addon_create(passcode, sizeof passcode) == 2 && until(addon_active) && couch_port == port,
          "the card's room keeps the port: %u", couch_port);
    plat_setenv("XCX_COUCH_SPLIT", NULL);
}

static void exit_thread(void *unused) {
    (void)unused;
    coop_addon_exit();
    atomic_store(&exit_returned, 1);
}
static int other0_told(void) {
    for (uint64_t t0 = plat_now_ms(); plat_now_ms() - t0 < 5000 && other0_active(); plat_sleep_ms(2)) others_poll();
    return coop_session_state(other[0]) == COOP_SESSION_IDLE && coop_session_last_end(other[0]) == COOP_HUB_CLOSED;
}
static int not_live(void) { return !atomic_load(&g.live); }
static void room_with_member(void) {
    new_run("1", NULL, "create");
    coop_addon_init();
    CHECK(until(addon_active), "a room");
    CoopTpConfig c = other_config(coop_session_port(g.session));
    // the creator counts the member before that has its own seat, and a game still joining is told of no room's end
    CHECK(coop_session_join(other_new(0), &c) && count_is(2) && until(other0_active), "with a member");
    host_clear();
}
static void test_exit(void) {
    new_run("1", NULL, NULL);
    coop_addon_init();
    uint64_t t0 = plat_now_ms();
    coop_addon_exit();
    CHECK(plat_now_ms() - t0 < EXIT_WAIT_MS && !g.session && !logged[0], "with no room the exit does nothing");

    room_with_member();
    coop_addon_exit();
    CHECK(not_live() && !strcmp(told, "E0 "), "the room is left when it returns, with no toast: %s", told);
    CHECK(other0_told(), "and the member was told (reason %u)", coop_session_last_end(other[0]));
    coop_addon_exit();      // Windows can run the hook a second time
    coop_addon_close();
    coop_addon_poll();
    CHECK(!g.session, "a second exit, a close and a poll after it do nothing");
    others_free();

    // another thread is inside a poll: the exit waits its turn
    room_with_member();
    atomic_store(&exit_returned, 0);
    plat_mutex_lock(&g.lock);
    PlatThread *t = plat_thread_new(exit_thread, NULL, "test exit");
    plat_sleep_ms(50);
    CHECK(t && !atomic_load(&exit_returned) && !not_live(), "while a poll runs the room stands and the exit waits");
    plat_mutex_unlock(&g.lock);
    if (t) plat_thread_join(t);
    CHECK(not_live() && other0_told(), "then the room is left and the member told");
    others_free();

    // the exiting thread holds the lock itself: it gives up after EXIT_WAIT_MS instead of hanging
    room_with_member();
    plat_mutex_lock(&g.lock);
    t0 = plat_now_ms();
    coop_addon_exit();
    uint64_t took = plat_now_ms() - t0;
    CHECK(took >= EXIT_WAIT_MS && took < EXIT_WAIT_MS + 2000 && !not_live(), "bounded (%u ms)", (unsigned)took);
    plat_mutex_unlock(&g.lock);
    CHECK(until(not_live) && other0_told(), "and the leave it asked for still comes when the lock is free");
    others_free();

    // the exit interrupts the waiting thread while that holds its own lock (SIGHUP on Linux): asking takes no lock,
    // so it is bounded here too
    room_with_member();
    plat_mutex_lock(&exit_lock);
    t0 = plat_now_ms();
    coop_addon_exit();
    took = plat_now_ms() - t0;
    CHECK(took >= EXIT_WAIT_MS && took < EXIT_WAIT_MS + 2000 && !not_live(), "asking takes no lock (%u ms)",
          (unsigned)took);
    plat_mutex_unlock(&exit_lock);
    coop_addon_exit();
    CHECK(not_live() && other0_told(), "and with the lock free the room is left and the member told");
    others_free();
}

// `coop_addon_check exit <code>`: the game ends through plat_exit with a room up. The hook is main.c's, without the
// run marker; what it prints is what the member had heard before the process was gone.
static void exit_hook(void) {
    coop_addon_exit();
    printf("exit hook: the member was %s\n", other0_told() ? "told" : "not told");
}
static int exit_run(int code) {
    room_with_member();
    if (failures) return 1;
    plat_exit_hook(exit_hook);
    plat_exit(code);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 3 && !strcmp(argv[1], "exit")) return exit_run(atoi(argv[2]));
    test_not_asked();
    test_registration();
    test_create_card();
    test_create_port();
    test_join_card();
    test_join_fails();
    test_capacity();
    test_wait_closed();
    test_start_setting();
    test_invite();
    test_split();
    test_game_side();
    test_close();
    test_exit();
    new_run(NULL, NULL, NULL);
    others_free();
    printf("coop_addon_check: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
