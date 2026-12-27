// Test hook: reads the game's own main menu (the list that opens with Plus) so a test can find a row by what it says
// instead of counting presses, which breaks as soon as a row is added or the menu remembers another cursor.
//
// Two of load_menu.c's hooks feed it, behind TEST_HOOKS_ON() (2.0.0 only, like those hooks):
//   - the menu's label setter (main+0x66bee8, (view, level, slot, {text table, message id})) gives each slot's message
//     id; the text comes from the game's own lookup (main+0x3de0e4), so it is in the game's language. load_menu.c and the
//     mod menu write their own rows' text after that; game_menu_label_text records it.
//   - the menu's per-frame update (main+0x839910) gives the cursor: the menu object's active list (+0xda8: 0 main,
//     1 sub-list), the selected main row (+0x1108), and the sub-list's selected slot (+0x1190) and slot count (+0x1188)
//     (docs/menu-rows.md).
// Each change is logged ("game menu: ..."; a row with our own text each time it is set), and the plan lines use it:
//   gamemenu <text|0xid>      moves the cursor to that row of the list on screen (main list or open sub-list), pressing
//                             Plus first when the menu is closed and B when the row is on the main list but a sub-list is open;
//   gamemenupick <text|0xid>  the same, then A.
// Text is matched without regard to case, against the whole label; an id (0x...) matches in every language. A row that
// does not come on screen within LOOK frames ends the line with the labels that are; the plan goes on with its next line
// either way. Presses go through the fake pad (XCX_FAKE_PAD=1).
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "test_hooks.h"
#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAIN 0x7000000000ull
#define F_MSG_TABLE (MAIN + 0x34bbb0)  // (table number) -> the message table; the menu labels are table 0x100
#define F_MSG_TEXT (MAIN + 0x3de0e4)   // (text table, message id) -> UTF-8 text
#define MENU_TABLE 0x100
#define LEVELS 2
#define SLOTS 10                       // main list 8, sub-lists 9
#define TEXT_MAX 48
#define MAIN_ROWS 8                    // the main list always has eight rows (docs/menu-rows.md)

typedef struct {
    uint32_t id;      // message id, 0 = none: a slot never labelled, or a row of ours without a game message
    char text[TEXT_MAX];
} Label;

static Label labels[LEVELS][SLOTS];   // written on the game thread, read by plan lines: under lock
static atomic_flag lock = ATOMIC_FLAG_INIT;
static atomic_uint updates;           // the update hook's calls; the frame function sees the menu close when it stops
static atomic_int open_, active, main_sel = -1, sub_sel = -1, sub_count;

static void take(void) { while (atomic_flag_test_and_set_explicit(&lock, memory_order_acquire)) {} }
static void give(void) { atomic_flag_clear_explicit(&lock, memory_order_release); }

static void copy_text(char *dst, const char *src) {
    size_t n = 0;
    if (src) for (; src[n] && n < TEXT_MAX - 1; n++) dst[n] = src[n] == '\n' ? ' ' : src[n];
    if (src && src[n]) while (n && (src[n] & 0xC0) == 0x80) n--;   // cut between two characters
    dst[n] = 0;
}

static void label_of(int level, int slot, Label *out) {
    take();
    *out = labels[level][slot];
    give();
}

// The label setter's entry (load_menu.c rt_load_menu_label, before it answers for its own rows).
void game_menu_label(Cpu *c) {
    uint32_t level = (uint32_t)c->x[1], slot = (uint32_t)c->x[2];
    uint64_t span = c->x[3];
    if (level >= LEVELS || slot >= SLOTS || !span || !LD64(span)) return;
    // Only a slot whose descriptor points at the game's own menu message table is looked up there. A row our hooks add
    // (the mod menu's) can carry a descriptor with no game table behind it, and the lookup would read through a bad
    // pointer. Such a row has no id here and gets its text from game_menu_label_text.
    uint32_t id = 0;
    const char *text = NULL;
    uint64_t saved[19], lr = c->x[30];
    memcpy(saved, c->x, sizeof saved);
    uint64_t table = rt_call(c, F_MSG_TABLE, 1, (uint64_t)MENU_TABLE);
    if (table && LD64(span) == table) {
        id = LD16(span + 8);
        text = (const char *)(uintptr_t)rt_call(c, F_MSG_TEXT, 2, table, (uint64_t)id);
    }
    memcpy(c->x, saved, sizeof saved);
    c->x[30] = lr;
    Label l = {id, {0}};
    copy_text(l.text, text);
    take();
    int changed = labels[level][slot].id != id || strcmp(labels[level][slot].text, l.text);
    labels[level][slot] = l;
    give();
    if (changed) rt_log("game menu: %s slot %u: 0x%x '%s'", level ? "sub" : "main", slot, id, l.text);
}

// A hook that writes its own text into a slot (load_menu.c's Data and Load rows, the mod menu's rows).
void game_menu_label_text(uint32_t level, uint32_t slot, const char *text) {
    if (level >= LEVELS || slot >= SLOTS) return;
    take();
    copy_text(labels[level][slot].text, text);
    give();
    rt_log("game menu: %s slot %u: '%s' (our text)", level ? "sub" : "main", slot, text);
}

// The menu's per-frame update (load_menu.c rt_load_menu_update), with the menu object.
void game_menu_update(uint64_t menu) {
    atomic_fetch_add(&updates, 1);
    int a = (int)LD32(menu + 0xda8), m = (int)LD32(menu + 0x1108), s = (int)LD32(menu + 0x1190), n = (int)LD32(menu + 0x1188);
    if (!atomic_exchange(&open_, 1)) rt_log("game menu: open");
    int was_a = atomic_exchange(&active, a), was_m = atomic_exchange(&main_sel, m);
    int was_s = atomic_exchange(&sub_sel, s), was_n = atomic_exchange(&sub_count, n);
    if (a == was_a && m == was_m && (!a || (s == was_s && n == was_n))) return;
    Label lm = {0}, ls = {0};
    if (m >= 0 && m < SLOTS) label_of(0, m, &lm);
    if (!a) { rt_log("game menu: on main row %d '%s' (0x%x)", m, lm.text, lm.id); return; }
    if (s >= 0 && s < SLOTS) label_of(1, s, &ls);
    rt_log("game menu: on sub row %d of %d '%s' (0x%x), under '%s'", s, n, ls.text, ls.id, lm.text);
}

// Per present: the menu is closed once its update hook has not run for a few frames.
static void frame(uint64_t f) {
    static unsigned last;
    static uint64_t still;
    (void)f;
    unsigned u = atomic_load(&updates);
    if (u != last) { last = u; still = 0; return; }
    if (atomic_load(&open_) && ++still > 6) {
        atomic_store(&open_, 0);
        atomic_store(&main_sel, -1);
        atomic_store(&sub_sel, -1);
        rt_log("game menu: closed");
    }
}

// ---- plan lines

enum { HOLD = 4, SETTLE = 10, OPEN_WAIT = 60, LOOK = 90, TIMEOUT = 900 };

// One gamemenu line at a time. A plan line that returns n > 0 moves on to the next line after n frames, so the line
// keeps its own wait and returns -1 (run again next frame) until it has finished.
static struct {
    int busy;            // a line is running
    uint64_t start;      // its first frame
    uint64_t wait_until; // run again from this frame
    int presses, opened, backed;
    int looks;           // frames spent waiting for the row, or for a picked row's sub-list, to come on screen
    int held;            // the button held down (B_*), -1 none
    int picked;          // A was pressed: the line ends once it is released
    int picked_main;     // on a main row: the line also waits for its sub-list, or for the menu to close
    Label chosen;        // the row A was pressed on
} nav;

static int find(int level, const char *want, int count) {
    uint32_t id = 0;
    char text[TEXT_MAX];
    copy_text(text, want);   // cut like the labels
    if (want[0] == '0' && (want[1] == 'x' || want[1] == 'X')) id = (uint32_t)strtoul(want, NULL, 16);
    for (int i = 0; i < count && i < SLOTS; i++) {
        Label l;
        label_of(level, i, &l);
        if (!l.id && !l.text[0]) continue;
        if (id ? l.id == id : !strcasecmp(l.text, text)) return i;
    }
    return -1;
}

static void list_seen(const char *line, const char *want) {
    char buf[1024];
    size_t n = 0;
    for (int level = 0; level < LEVELS && n < sizeof buf - 64; level++) {
        // the slots on screen: a sub-list's labels stay behind when it closes, and past a shorter one's rows
        int count = !level ? MAIN_ROWS : atomic_load(&active) ? atomic_load(&sub_count) : 0;
        for (int i = 0; i < count && i < SLOTS && n < sizeof buf - 64; i++) {
            Label l;
            label_of(level, i, &l);
            if (l.id || l.text[0])
                n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s %d '%s' 0x%x", n ? ", " : "", level ? "sub" : "main", i, l.text, l.id);
        }
    }
    rt_log("game menu: %s %s: not found; seen: %s", line, want, n ? buf : "no labels");
}

static int done(void) { nav.busy = 0; return 0; }

// Holds a button down for HOLD frames (the release step lets the menu settle); ends the line without a fake pad.
static int press(uint64_t f, int bit) {
    if (!input_fake_pad_button(bit, 1)) { rt_log("game menu: the fake pad did not take the press (XCX_FAKE_PAD=1)"); return done(); }
    nav.held = bit;
    nav.presses++;
    nav.wait_until = f + HOLD;
    return -1;
}

static int run(const char *line, const char *want, int pick, uint64_t f) {
    if (!want[0]) { rt_log("game menu: %s needs a label or an id", line); return 0; }
    if (!nav.busy) {
        memset(&nav, 0, sizeof nav);
        nav.busy = 1, nav.start = f, nav.held = -1;
    }
    if (f < nav.wait_until) return -1;
    if (nav.held >= 0) {   // release the last press, then let the menu move
        int open_press = nav.held == B_PLUS;
        input_fake_pad_button(nav.held, 0);
        nav.held = -1;
        nav.wait_until = f + SETTLE + (open_press ? OPEN_WAIT : 0);
        return -1;
    }
    if (nav.picked) {
        // A main row's sub-list opens some frames after A. The next line has to look in it: a label that is on both
        // lists would be taken from the main one. A greyed row opens nothing, so this ends after LOOK frames.
        if (nav.picked_main && atomic_load(&open_) && !atomic_load(&active) && nav.looks++ < LOOK) return -1;
        rt_log("game menu: %s %s: chose '%s' (0x%x) after %d presses", line, want, nav.chosen.text, nav.chosen.id, nav.presses);
        return done();
    }
    if (f - nav.start > TIMEOUT) {
        rt_log("game menu: %s %s: gave up after %d presses", line, want, nav.presses);
        return done();
    }
    if (!atomic_load(&open_)) {
        nav.looks = 0;
        if (nav.opened++ >= 2) { rt_log("game menu: %s %s: the menu does not open", line, want); return done(); }
        return press(f, B_PLUS);
    }
    int a = atomic_load(&active), n = atomic_load(&sub_count);
    int at = -1, level = 0;
    if (a && (at = find(1, want, n)) >= 0) level = 1;
    else if ((at = find(0, want, MAIN_ROWS)) >= 0) level = 0;
    if (at < 0) {
        if (nav.looks++ < LOOK) return -1;
        list_seen(line, want);
        return done();
    }
    nav.looks = 0;
    if (a && level == 0) {   // the row is on the main list: back out of the sub-list
        if (nav.backed++ >= 2) { rt_log("game menu: %s %s: B does not leave the sub-list", line, want); return done(); }
        return press(f, B_B);
    }
    int sel = level ? atomic_load(&sub_sel) : atomic_load(&main_sel);
    if (sel != at) {
        // the main list wraps (Up on its first row goes to the last), so take the shorter way round; whether a
        // sub-list wraps was not checked, so there the cursor goes straight
        int down = at > sel;
        if (!level && sel >= 0 && (at > sel ? at - sel : sel - at) > MAIN_ROWS / 2) down = !down;
        return press(f, down ? B_DOWN : B_UP);
    }
    Label l;
    label_of(level, at, &l);
    if (pick) {
        nav.picked = 1, nav.picked_main = !level, nav.chosen = l;
        return press(f, B_A);
    }
    rt_log("game menu: %s %s: on '%s' (0x%x) after %d presses", line, want, l.text, l.id, nav.presses);
    return done();
}

static int line_gamemenu(const char *a, uint64_t f) { return run("gamemenu", a, 0, f); }
static int line_gamemenupick(const char *a, uint64_t f) { return run("gamemenupick", a, 1, f); }

void test_game_menu_init(void) {
    test_hooks_on_frame(frame);
    test_plan_op("gamemenu", line_gamemenu);
    test_plan_op("gamemenupick", line_gamemenupick);
}
