// runtime/game_menu.c on a made-up main menu: what each gamemenu line presses and logs, written to stdout for
// tests/game_menu_test.py. No game: the menu object, the row descriptors and the message lookup are stand-ins here, and
// the menu follows the fake pad's buttons the way the game's does (the main list wraps, A opens a sub-list later).
#include <stdarg.h>

#include "../runtime/game_menu.c"

int g_test_hooks = 1;
static TestFrameFn on_frame;
static TestPlanOp op_move, op_pick;
static uint8_t menu[0x1200], table_100[16], table_ours[16];
static Cpu cpu;
static int pad = 1, shown, active_list, main_row, sub_row, opening = -1, open_after = 5, late_after = -1;
static uint64_t now;

static const char *const MAIN_TEXT[MAIN_ROWS] = {"Party", "Missions", "Map", "Members", "Intel", "Online", "Data", "System"};
static const char *const SUB_TEXT[] = {"Settings", "Tips", "System", "Late", "Row Test"};
enum { SUBS = 5, LATE = 3, OURS = 4 };

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}
void test_hooks_on_frame(TestFrameFn fn) { on_frame = fn; }
void test_plan_op(const char *name, TestPlanOp run_) { *(strcmp(name, "gamemenu") ? &op_pick : &op_move) = run_; }

uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    va_list ap;
    va_start(ap, n);
    uint64_t a = va_arg(ap, uint64_t), b = n > 1 ? va_arg(ap, uint64_t) : 0;
    va_end(ap);
    memset(c->x, 0xEE, sizeof c->x);   // a call leaves the caller's registers changed
    if (fn == F_MSG_TABLE) return (uint64_t)(uintptr_t)table_100;
    if (a != (uint64_t)(uintptr_t)table_100) printf("BAD LOOKUP\n");   // the game would read through a bad pointer
    return (uint64_t)(uintptr_t)(b >= 0x200 ? SUB_TEXT[b - 0x200] : MAIN_TEXT[b - 0x100]);
}

static void label(int level, int slot, const void *table, uint32_t id) {
    uint64_t span[2] = {(uint64_t)(uintptr_t)table, id};
    cpu.x[1] = (uint64_t)level, cpu.x[2] = (uint64_t)slot, cpu.x[3] = (uint64_t)(uintptr_t)span, cpu.x[30] = 77;
    game_menu_label(&cpu);
    if (cpu.x[1] != (uint64_t)level || cpu.x[2] != (uint64_t)slot || cpu.x[30] != 77) printf("REGISTERS CHANGED\n");
}

int input_fake_pad_button(int bit, int down) {
    if (!pad) return 0;
    if (!down) return 1;
    int rows = active_list ? SUBS : MAIN_ROWS, *row = active_list ? &sub_row : &main_row;
    if (bit == B_PLUS) {
        shown = 1, active_list = 0;
        for (int i = 0; i < MAIN_ROWS; i++) label(0, i, table_100, 0x100u + (uint32_t)i);
    } else if (bit == B_UP) *row = (*row + rows - 1) % rows;
    else if (bit == B_DOWN) *row = (*row + 1) % rows;
    else if (bit == B_B) active_list = 0;
    else if (bit == B_A && !active_list && main_row == 7) opening = open_after;   // System has the sub-list
    else if (bit == B_A && !active_list && main_row == 2) shown = 0;              // Map has a screen of its own
    return 1;
}

static void put(int at, int v) { memcpy(menu + at, &v, 4); }
static void tick(void) {
    now++;
    if (opening >= 0 && !opening--) {
        active_list = 1, sub_row = 0;
        for (int i = 0; i < SUBS; i++)
            if (i != LATE && i != OURS) label(1, i, table_100, 0x200u + (uint32_t)i);
        label(1, OURS, table_ours, 0x55), game_menu_label_text(1, OURS, SUB_TEXT[OURS]);
        late_after = 60;
    }
    if (late_after >= 0 && !late_after--) label(1, LATE, table_100, 0x200 + LATE);
    put(0xda8, active_list), put(0x1108, main_row), put(0x1190, sub_row), put(0x1188, SUBS);
    if (shown) game_menu_update((uint64_t)(uintptr_t)menu);
    on_frame(now);
}
static void plan(int pick, const char *want) {
    printf("== %s %s\n", pick ? "pick" : "move", want);
    uint64_t t0 = now;
    int r;
    while ((r = (pick ? op_pick : op_move)(want, now)) < 0) tick();
    printf("frames %d\n", (int)(now - t0));
    if (r) printf("RETURNED %d\n", r);
}

int main(void) {
    test_game_menu_init();
    pad = 0, plan(0, "Party"), pad = 1;
    plan(0, "");
    plan(0, "mAP");
    plan(0, "system");
    plan(0, "0x101");
    plan(0, "No Such Row");
    open_after = 40;
    plan(1, "System");       // a slow sub-list
    plan(0, "System");       // on both lists: the open one counts
    plan(0, "Late");         // its label comes 60 frames after the list
    plan(0, "Row Test");     // a row without the game's table
    plan(0, "Nope");
    plan(1, "Map");          // leaves the sub-list, and the menu closes behind the map
    for (int i = 0; i < 10; i++) tick();
    plan(0, "Gone");         // opens the menu again; the closed sub-list's labels are still in the table
    printf("== long text\n");
    char text[80] = {0};
    memset(text, 'a', TEXT_MAX - 2), strcat(text, "\xC3\xA9 more");   // a two-byte letter across the cut
    game_menu_label_text(0, 0, text);
    Label l;
    label_of(0, 0, &l);
    printf("%d %d\n", (int)strlen(l.text), find(0, text, MAIN_ROWS));
    return 0;
}
