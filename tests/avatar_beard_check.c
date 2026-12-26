// runtime/avatar_beard.c (with runtime/creator_ui.c) on a made-up creator UI object, model controller and head
// (tests/avatar_beard_check.py). Guest addresses are host addresses, so every guest object is a host buffer. The mod
// folder and the profile folder are real folders under the folder given; the enabled mods are a stand-in.
//
//   avatar_beard_check <mode> <folder>
//     main     the manifest, the grids' counts and ids, picks and loads, the picks file, the head's components, the
//              cursor, HigeType, without the mod
//     full     a picks file of 512 lines: the line used the longest time ago is dropped, a line used again is kept
//     skip     lines that are not ours are dropped at the next write
//     header   a picks file with another first line is left as it is
//     toolong  a picks file with more lines than this build keeps is left as it is
//     window   loading a slot of the Save/Load Avatar Data window after another preset, and a slot without a line
//     field    the player's own avatar in the field: the picks of the game data's record, which models are asked about
//              (the answers of runtime/player_model.c are stood in for)
//     styles   the manifest's styles line against each line's: the same, another (kept, nothing worn), none, and a
//              version 1 file
//     write    the picks file is written a second after the last change, when the creator closes, and at the exit
//     plan     the test hooks' plan lines "face" and "facialhair" (runtime/test_avatar.c)
//     pictures the style pictures (runtime/avatar_beard_icons.c, with stand-ins for the game's archive and the sheet
//              code, which tests/collect_sheets_check.c covers): when the grown sheets are served, each item's id and
//              the cell of each id
//     ioerr    a picks file with a read error partway is left as it is (only with tests/avatar_beard_ioerr.h, which
//              avatar_beard_check.py builds runtime/avatar_beard.c with for this mode)
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#endif

#include "avatar_beard.h"
#include "avatar_beard_icons.h"
#include "collect_sheets.h"
#include "creator_ui.h"
#include "flag_store.h"
#include "host.h"
#include "player_model.h"
#include "platform/platform.h"
#include "rom_archive.h"
#include "romfs_mods.h"
#include "test_hooks.h"

// ---- stand-ins for the runtime

static uint64_t ticks;
uint64_t frame_step_ticks(void) { return ticks; }
int g_test_hooks;
int test_key_set(const char *name) { (void)name; return 0; }

static char logbuf[1 << 16];
void rt_log(const char *fmt, ...) {
    size_t n = strlen(logbuf);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(logbuf + n, sizeof logbuf - n, fmt, ap);
    va_end(ap);
    n = strlen(logbuf);
    if (n + 1 < sizeof logbuf) strcpy(logbuf + n, "\n");
}

static char folder[600], profile[700], moddir[700], side_file[800], manifest_file[800];
static RtConfig config;
const RtConfig *rt_config(void) { return &config; }

#include "plat_mutex_check.h"   // the locks are checked: none is taken twice or released unheld

// runtime/creator_ui.c reads the UI object's state word only while its page is committed. Here the page counts as given
// back, so the creator is gone once its update stops, as before the question check (tests/avatar_hair_check.c covers it).
int plat_mem_state(uint64_t addr, uint64_t limit, uint64_t *end) {
    (void)addr;
    *end = limit;
    return PLAT_MEM_FREE;
}

static int writes;   // the picks file's writes
int plat_file_write_atomic(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n;
    ok &= fclose(f) == 0;
    writes++;
    return ok;
}

static int mod_on;
static uint32_t generation = 1;
uint32_t romfs_mods_generation(void) { return generation; }
static int mod_has_sheet;   // some enabled mod ships the game's icon sheets
int romfs_mod_file(const char *path, char *out, size_t cap) {
    if (!strncmp(path, "ui/", 3)) return mod_has_sheet;
    if (!mod_on) return 0;
    return snprintf(out, cap, "%s/romfs/%s", moddir, path) < (int)cap;
}

uint64_t plat_now_ns(void) { return 0; }

uint8_t *plat_file_read(const char *path, uint64_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *d = malloc(1 << 16);
    *n = fread(d, 1, 1 << 16, f);
    fclose(f);
    return d;
}
void plat_file_mkdir_p(const char *path) {
#ifdef _WIN32
    CreateDirectoryA(path, NULL);
#else
    mkdir(path, 0755);
#endif
}

// The game's icon sheet and the sheet code: the "sheet" is its cell count, the grown one is what it was grown with.
static uint32_t sheet_cells = 2;   // the game's sheets have two
uint8_t *rom_archive_find(const char *key, size_t *n, int *lasting) {
    (void)key;
    if (lasting) *lasting = 0;
    uint32_t *d = malloc(sizeof *d);
    *d = sheet_cells;
    *n = sizeof *d;
    return (uint8_t *)d;
}
int collect_sheet_parse(const uint8_t *d, size_t n, CollectSheetInfo *s) {
    memset(s, 0, sizeof *s);
    if (n != 4) return -1;
    memcpy(&s->count, d, 4);
    s->cw = s->ch = 104;
    return 0;
}
uint32_t collect_sheet_whole_mips(const CollectSheetInfo *s) { (void)s; return 2; }
static struct { uint32_t cells, first, last; int n, gap; } grown;   // the last grow
uint8_t *collect_sheet_grow(const uint8_t *src, size_t n, uint32_t cells, const CollectSheetPic *pics, int npics,
                            size_t *out_n) {
    (void)src, (void)n;
    grown.cells = cells, grown.n = npics, grown.first = pics[0].cell, grown.last = pics[npics - 1].cell, grown.gap = 0;
    for (int i = 0; i < npics; i++)   // a picture is its 104x104 blocks, then its 52x52 blocks
        grown.gap += pics[i].cell != pics[0].cell + (uint32_t)i || pics[i].nmips != 2 ||
                     pics[i].mip[1] != pics[i].mip[0] + 26 * 26 * 16 || pics[i].mip[0] != pics[0].mip[0] + 13520 * i;
    char *out = malloc(32);
    *out_n = (size_t)snprintf(out, 32, "grown %u", cells);
    return (uint8_t *)out;
}

// player_model.c's answers: a table of controllers, every other one not known
static struct { const void *ctl; int answer; } answers[3];
static int questions;
int player_model_is_players(uint64_t c) {
    questions++;
    for (size_t i = 0; i < sizeof answers / sizeof *answers; i++)
        if (answers[i].ctl && (uint64_t)(uintptr_t)answers[i].ctl == c) return answers[i].answer;
    return PLAYER_MODEL_UNKNOWN;
}
// runtime/avatar_hair.c learns the player's models from the facial-hair loop (tests/avatar_hair_check.c covers it)
static uint64_t hair_field_ctl;
void avatar_hair_field_ctl(uint64_t ctl) { hair_field_ctl = ctl; }
PlayerModelCounts player_model_counts(void) {
    PlayerModelCounts c;
    memset(&c, 0, sizeof c);
    return c;
}

// runtime/memory.c: the test hooks' plan line reads a controller only while its page is mapped; here every one is
int mem_alias_read(uint64_t a, void *out, size_t n) {
    memcpy(out, (const void *)(uintptr_t)a, n);
    return 1;
}

// runtime/test_avatar.c's two plan lines, as runtime/test_hooks.c would keep them; the build of the game has the hooks
static TestPlanOp face_line, facialhair_line;
void test_plan_op(const char *name, TestPlanOp run) {
    if (!strcmp(name, "face")) face_line = run;
    if (!strcmp(name, "facialhair")) facialhair_line = run;
}
int dev_warp_available(void) { return 1; }
static int in_field;   // dev_warp_player_pos: the player stands in the field
int dev_warp_player_pos(float p[3]) {
    p[0] = p[1] = p[2] = 0;
    return in_field;
}
int avatar_beard_hooks_built(void) { return 1; }
// The game's function "face" calls on the game thread: kept here, and it clobbers registers as a real one may.
static int applies;
static uint64_t apply_fn, apply_slot;
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    va_list ap;
    va_start(ap, n);
    apply_slot = n == 1 ? va_arg(ap, uint64_t) : ~0ull;
    va_end(ap);
    apply_fn = fn, applies++;
    c->x[0] = c->x[8] = c->x[30] = 0xdead;
    c->v[0] = 0xdead;
    return 0;
}

// The game data pointer at its real address (main + GAME_DATA), null until check_field points it at a record.
#define MAIN_BASE 0x7000000000ull
#define GD_PTR (MAIN_BASE + GAME_DATA)
static void map_game_data_ptr(void) {
    uint64_t at = GD_PTR & ~0xffffull;
#ifdef _WIN32
    void *p = VirtualAlloc((void *)(uintptr_t)at, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *p = mmap((void *)(uintptr_t)at, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) p = NULL;
#endif
    if (p != (void *)(uintptr_t)at) {
        printf("fatal cannot map the game data pointer's address\n");
        exit(2);
    }
}

// ---- checks

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) { printf("FAIL cannot write %s\n", path); exit(1); }
    fputs(text, f);
    fclose(f);
}
static const char *read_text(const char *path) {
    static char buf[1 << 15];
    buf[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

// The mod as the enabled mods show it: its manifest is read again at the next look, as after a change of the list.
static void manifest(const char *text) {
    write_text(manifest_file, text);
    mod_on = 1;
    generation++;
}
static void no_mod(void) {
    mod_on = 0;
    generation++;
}

// ---- the creator's objects

#define UI_RECORD 0xac
#define RECORD_BYTES 0x94
#define RECORD_FLAGS 0x57
static _Alignas(16) uint8_t ui[0x70000];
static _Alignas(16) uint8_t holder[0x30], model[0x800], ctl[0x300], other_ctl[0x300];
static _Alignas(16) uint8_t cats[0x4b0], cat_items[4 * 36], grid[0x860], grid_items[9 * 12];
#define U ((uint64_t)(uintptr_t)ui)

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t addr(const void *p) { return (uint64_t)(uintptr_t)p; }

static void set_face(uint32_t face) { put32(ui + CREATOR_UI_FACE, face); }
static void set_tab(uint16_t tab) { memcpy(ui + 0x5fc, &tab, 2); }
static uint32_t mustache_word(void) { return get32(ui + 0x714); }
static uint32_t beard_word(void) { return get32(ui + 0x718); }

static void rec_fill(uint8_t seed) {
    for (int i = 0; i < RECORD_BYTES; i++) ui[UI_RECORD + i] = (uint8_t)(seed + i * 7);
}
static void rec_flags(int mustache, int beard) {
    uint8_t *f = ui + UI_RECORD + RECORD_FLAGS;
    *f = (uint8_t)((*f & ~0x60) | mustache << 5 | beard << 6);
}
static uint64_t rec_key(void) {   // FNV-1a of the record without its two on/off bits, as the picks file keys it
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < RECORD_BYTES; i++) {
        uint8_t b = ui[UI_RECORD + i];
        if (i == RECORD_FLAGS) b &= (uint8_t)~0x60;
        h = (h ^ b) * 1099511628211ull;
    }
    return h;
}
static void loaded(void) { avatar_beard_loaded(U, U + UI_RECORD); }
static void pick(int upper, uint32_t index) { avatar_beard_pick(U, upper, index); }
static void tick(void) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = U;
    creator_ui_tick(&c);
}
static void settle(void) {   // a second with no change, then the creator's update: the picks file is written
    ticks += 60;
    tick();
}

// The category list's items (kinds 1, 2, 8 Mustache, 9 Beard) and the cursor on one; the grid with n items.
static void set_category(uint32_t index, int focus) {
    put32(ui + 0x708, index);
    put32(ui + 0x758, (uint32_t)focus);
}
static void set_grid(uint32_t n, uint32_t cursor) {
    put64(grid + 0x850, addr(grid_items));
    put64(grid + 0x858, addr(grid_items) + 12ull * n);
    put32(grid + 0xc, cursor);
}

// The picks file's lines (after the first) as key and styles; their number.
static int side_lines(uint64_t keys[], unsigned st[][2], int cap) {
    const char *t = read_text(side_file);
    if (!t) return -1;
    const char *p = strchr(t, '\n');
    int n = 0;
    while (p && *++p) {
        unsigned long long k;
        unsigned a, b;
        if (sscanf(p, "%16llx %u %u", &k, &a, &b) == 3 && n < cap) {
            keys[n] = k;
            st[n][0] = a;
            st[n][1] = b;
        }
        n++;
        p = strchr(p, '\n');
    }
    return n;
}

// ---- the head: named components, each with its float

static const char *const comp_names[] = {"higeUA", "higeDA", "higeU1", "higeU2", "higeU3", "higeU4",
                                         "higeD1", "higeD2", "higeD8", "eye_L",  "higeU10"};
enum { C_UA, C_DA, C_U1, C_U2, C_U3, C_U4, C_D1, C_D2, C_D8, C_EYE, C_U10, C_N };
#define COMP_STRIDE 0xb0
#define UNSET 0.5f
static _Alignas(16) uint8_t comp_def[0x80], comps[C_N * COMP_STRIDE], finder[0x20];

static void head_init(void) {
    put64(finder, addr(comp_def));
    put64(finder + 0x10, addr(comps));
    put32(comp_def + 0x74, C_N);
    for (int i = 0; i < C_N; i++) put64(comps + i * COMP_STRIDE, addr(comp_names[i]));
}
static void head_reset(void) {
    for (int i = 0; i < C_N; i++) memcpy(comps + i * COMP_STRIDE + 0xa4, &(float){UNSET}, 4);
}
static float comp(int i) {
    float f;
    memcpy(&f, comps + i * COMP_STRIDE + 0xa4, 4);
    return f;
}
// The facial-hair loop of controller ctl sets component index to s0: the value the setter is left to store.
static float set_comp(const void *controller, uint32_t index, float s0) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = addr(controller);
    avatar_beard_ctl(&c);
    memset(&c, 0, sizeof c);
    c.x[0] = addr(finder);
    c.x[1] = index;
    memcpy(&c.v[0], &s0, 4);
    head_reset();
    avatar_beard_component(&c);
    float r;
    memcpy(&r, &c.v[0], 4);
    return r;
}

static long hige(uint32_t face, uint64_t caller) {
    uint32_t row = face;
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = addr(&row);
    c.x[30] = caller;
    return avatar_beard_hige(&c) ? (long)c.x[0] : -1;
}
#define HIGE_CALLER 0x700076d814ull

static void creator_up(void) {
    set_face(3);
    set_tab(5);
    set_category(0, 0);
    put64(ui + 0x69b30, addr(holder));
    put64(holder + 0x28, addr(model));
    put64(model + 0x7e8, addr(ctl));
    put64(ui + 0x2918, addr(cats));
    put64(cats + 0x498, addr(cat_items));
    put64(cats + 0x4a0, addr(cat_items) + sizeof cat_items);
    static const uint16_t kinds[4] = {1, 2, 8, 9};
    for (int i = 0; i < 4; i++) memcpy(cat_items + i * 36 + 0xa, &kinds[i], 2);
    put64(ui + CREATOR_UI_GRID, addr(grid));
    set_grid(2, 0);
    ticks = 1000;
    tick();
}

// ---- main: everything the creator meets in one visit

static uint32_t count(int kind, uint32_t real) { return avatar_beard_count(U, kind, real); }
static uint32_t item_id_of(int kind, uint32_t index, uint32_t cur, const uint64_t *vec) {
    return avatar_beard_item(U, kind, index, cur, addr(vec));
}
#define item_id(index, cur, vec) item_id_of(7, index, cur, (const uint64_t *)(uintptr_t)(vec))

static void check_main(void) {
    static const uint32_t ids[2] = {40, 41};
    uint64_t vec[2] = {addr(ids), addr(ids) + sizeof ids};
    uint64_t empty[2] = {addr(ids), addr(ids) + 4};
    creator_up();

    // no mod: the game's own grids
    CHECK(count(7, 2) == 2 && count(8, 2) == 2, "no mod: the grids' counts changed");
    CHECK(item_id(2, 2, addr(vec)) == 2, "no mod: an item's id changed");
    CHECK(hige(3, HIGE_CALLER) == -1, "no mod: HigeType answered");

    // the manifest: counts, other lines skipped, limits, the version line
    char line[200];
    snprintf(line, sizeof line, "mesh fc121001 U2 %0*d", 79 - (int)strlen("mesh fc121001 U2 "), 0);
    char text[600];
    snprintf(text, sizeof text, "xcx-facial-hair-styles 1\nupper 4\n%supper 1\nlower 8\n# upper 1: fc121003\nmesh fc121001 U2 4096 16 3 40\n", line);
    manifest(text);
    CHECK(count(7, 2) == 5 && count(8, 2) == 9, "4 and 8 styles: counts %u, %u", count(7, 2), count(8, 2));
    manifest("upper 3\nlower 6\n");
    CHECK(count(7, 2) == 2 && count(8, 2) == 2, "no version line: counts %u, %u", count(7, 2), count(8, 2));
    CHECK(strstr(logbuf, "does not start with its version line"), "no version line: not logged");
    manifest("upper 3\nxcx-facial-hair-styles 1\nlower 6\n");
    CHECK(count(7, 2) == 2 && count(8, 2) == 2, "the version line second: counts %u, %u", count(7, 2), count(8, 2));
    manifest("\n# made by hand\n  \nxcx-facial-hair-styles 1\nupper 3\nlower 6\n");
    CHECK(count(7, 2) == 4 && count(8, 2) == 7, "blank lines and a comment first: counts %u, %u", count(7, 2), count(8, 2));
    manifest("xcx-facial-hair-styles 1\nupper 9\nlower -3\n");
    CHECK(count(7, 2) == 5 && count(8, 2) == 1, "limits: counts %u, %u", count(7, 2), count(8, 2));
    CHECK(strstr(logbuf, "upper 9 is limited to 4") && strstr(logbuf, "lower -3 is limited to 0"), "limits: not logged");
    manifest("xcx-facial-hair-styles 2\nupper 4\nlower 8\n");
    CHECK(count(7, 2) == 2 && count(8, 2) == 2, "version 2: the grids changed");
    CHECK(strstr(logbuf, "format version this build does not know"), "version 2: not logged");
    manifest("xcx-facial-hair-styles 1\nupper 0\nlower 0\n");
    CHECK(count(7, 2) == 2 && hige(3, HIGE_CALLER) == -1, "no styles: the grids changed");
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\n");
    CHECK(count(7, 2) == 5, "4 and 8 styles again: count %u", count(7, 2));
    write_text(manifest_file, "xcx-facial-hair-styles 1\nupper 2\nlower 2\n");
    CHECK(count(7, 2) == 5, "the manifest was read again without a change of the enabled mods");
    generation++;
    CHECK(count(7, 2) == 3, "the manifest was not read again after a change of the enabled mods");
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\n");

    // the grids: male faces only, the game's count of 2 only; the extra items take the game's second id
    static const uint32_t male[] = {0, 3, 6}, other[] = {7, 13, 0xffffffffu};
    for (int i = 0; i < 3; i++) {
        set_face(male[i]);
        CHECK(count(7, 2) == 5 && count(8, 2) == 9, "male face %u: counts %u, %u", male[i], count(7, 2), count(8, 2));
        CHECK(count(7, 1) == 1, "male face %u: a count of 1 changed", male[i]);
        CHECK(hige(male[i], HIGE_CALLER) == 2, "male face %u: HigeType not 2", male[i]);
        CHECK(hige(male[i], HIGE_CALLER + 4) == -1, "male face %u: another caller answered", male[i]);
        set_face(other[i]);
        CHECK(count(7, 2) == 2 && count(8, 2) == 2, "face %u: the grids changed", other[i]);
        CHECK(hige(other[i], HIGE_CALLER) == -1, "face %u: HigeType answered", other[i]);
        CHECK(item_id(3, 3, addr(vec)) == 3, "face %u: an item's id changed", other[i]);
    }
    set_face(3);
    static const uint32_t items[] = {2, 4, 8};
    for (int i = 0; i < 3; i++)
        CHECK(item_id(items[i], items[i], addr(vec)) == 41, "item %u: id not the second", items[i]);
    CHECK(item_id(0, 40, addr(vec)) == 40 && item_id(1, 41, addr(vec)) == 41, "the game's items changed");
    CHECK(item_id(2, 2, addr(empty)) == 2, "a vector of one id: item 2 changed");

    // back at the base selection, then a preset with a mustache: the face's own style (face 3: style 1)
    set_tab(0);
    tick();
    set_tab(5);
    rec_fill(1);
    rec_flags(1, 0);
    loaded();
    CHECK(mustache_word() == 1 && beard_word() == 0, "preset: words %u, %u", mustache_word(), beard_word());
    settle();
    CHECK(side_lines(NULL, NULL, 0) == -1, "preset: the picks file was written");

    // a pick keeps one line for the record; a pick past the styles is none; the same pick again writes nothing
    uint64_t k1 = rec_key();
    pick(1, 3);
    settle();
    uint64_t keys[600];
    unsigned st[600][2];
    CHECK(side_lines(keys, st, 600) == 1 && keys[0] == k1 && st[0][0] == 3 && st[0][1] == 0, "pick: the file's line");
    pick(1, 9);
    settle();
    CHECK(side_lines(keys, st, 600) == 1 && st[0][0] == 0, "a pick past the styles: Mustache %u", st[0][0]);
    pick(1, 3);
    settle();
    int w = writes;
    pick(1, 3);
    settle();
    CHECK(writes == w, "the same pick wrote the file again");
    CHECK(mustache_word() == 3, "the update did not put the pick in the UI's word: %u", mustache_word());

    // an edit (one byte) of a line the file has adds a line: a saved game may hold the record the line is for. Edits
    // before the next write (a slider dragged) rename the line they added. The on/off bits are not part of the key.
    ui[UI_RECORD + 0x10]++;
    loaded();
    ui[UI_RECORD + 0x10]++;
    loaded();
    uint64_t k1e = rec_key();
    settle();
    CHECK(side_lines(keys, st, 600) == 2 && keys[0] == k1 && st[0][0] == 3 && keys[1] == k1e && st[1][0] == 3,
          "edit: the written line was renamed, or the drag left more than one line");
    rec_flags(1, 1);
    CHECK(rec_key() == k1e, "the Beard bit changed the key");
    rec_flags(1, 0);
    uint8_t saved1[RECORD_BYTES];
    memcpy(saved1, ui + UI_RECORD, sizeof saved1);

    // another avatar: the first after the base selection is the preset, so it starts with the record's own
    rec_fill(50);
    rec_flags(1, 0);
    loaded();
    CHECK(mustache_word() == 1, "second preset: Mustache word %u", mustache_word());
    uint64_t k2 = rec_key();
    pick(0, 5);
    settle();
    CHECK(side_lines(keys, st, 600) == 3 && keys[2] == k2 && st[2][0] == 1 && st[2][1] == 5, "second avatar's line");

    // the first avatar again: its picks are back, and its line is now the one used last
    memcpy(ui + UI_RECORD, saved1, sizeof saved1);
    loaded();
    CHECK(mustache_word() == 3 && beard_word() == 0, "saved avatar: words %u, %u", mustache_word(), beard_word());
    CHECK(strstr(logbuf, "its picks were kept"), "saved avatar: not logged");
    settle();
    CHECK(side_lines(keys, st, 600) == 3 && keys[1] == k2 && keys[2] == k1e, "saved avatar: its line did not move last");

    // an unknown record that differs in many bytes (another hairstyle): the picks are kept and get a line
    rec_fill(90);
    rec_flags(1, 0);
    loaded();
    CHECK(mustache_word() == 3, "another hairstyle: Mustache word %u", mustache_word());
    uint64_t k3 = rec_key();
    settle();
    CHECK(side_lines(keys, st, 600) == 4 && keys[1] == k2 && keys[2] == k1e && keys[3] == k3 && st[3][0] == 3,
          "another hairstyle: the lines");

    // the head: on the creator's avatar exactly the picked style; on another model the numbered ones off
    head_init();
    tick();
    float v = set_comp(ctl, C_U3, 0.25f);
    CHECK(v == 1.0f && comp(C_U3) == 1.0f, "creator: higeU3 %g, set %g", comp(C_U3), v);
    static const int off_on_creator[] = {C_UA, C_DA, C_U1, C_U2, C_U4, C_D1, C_D2, C_D8, C_U10};
    for (size_t i = 0; i < sizeof off_on_creator / sizeof *off_on_creator; i++)
        CHECK(comp(off_on_creator[i]) == 0.0f, "creator: %s is %g", comp_names[off_on_creator[i]], comp(off_on_creator[i]));
    CHECK(comp(C_EYE) == UNSET, "creator: a component that is not facial hair was set");
    CHECK(set_comp(ctl, C_UA, 1.0f) == 0.0f, "creator: the game's own Mustache was left on");
    v = set_comp(other_ctl, C_UA, 0.75f);
    CHECK(hair_field_ctl == addr(other_ctl), "the facial-hair loop did not pass its controller on to the hair fit");
    CHECK(v == 0.75f && comp(C_UA) == UNSET && comp(C_DA) == UNSET, "another model: the game's own were set");
    static const int numbered[] = {C_U1, C_U2, C_U3, C_U4, C_D1, C_D2, C_D8};
    for (size_t i = 0; i < sizeof numbered / sizeof *numbered; i++)
        CHECK(comp(numbered[i]) == 0.0f, "another model: %s is %g", comp_names[numbered[i]], comp(numbered[i]));
    CHECK(set_comp(ctl, C_EYE, 0.25f) == 0.25f && comp(C_U1) == UNSET, "a component that is not facial hair swept the head");
    CHECK(set_comp(ctl, C_N, 0.25f) == 0.25f && comp(C_U1) == UNSET, "an index past the head's count swept the head");

    // the cursor: the grid opens on the worn item, then the item under it is what the avatar draws
    set_category(2, 1);
    set_grid(5, 1);
    put32(ctl + 0x2c0, 0x10);   // another dirty bit of the game's
    tick();
    CHECK(get32(grid + 0xc) == 3, "the grid opened on item %u, not the worn 3", get32(grid + 0xc));
    for (int i = 0; i < 4; i++) tick();
    put32(grid + 0xc, 4);
    tick();
    CHECK(get32(ctl + 0x2c0) == 0x14, "the cursor's move: dirty word %#x, not 0x14", get32(ctl + 0x2c0));
    set_comp(ctl, C_U4, 0.0f);
    CHECK(comp(C_U4) == 1.0f && comp(C_U3) == 0.0f, "cursor on 4: higeU4 %g, higeU3 %g", comp(C_U4), comp(C_U3));
    CHECK(mustache_word() == 3, "cursor on 4: the pick changed to %u", mustache_word());
    rec_fill(130);   // the game's preview record while the cursor is on an item: not another avatar
    rec_flags(1, 0);
    loaded();
    CHECK(side_lines(keys, st, 600) == 4, "a preview record changed the picks file");
    set_category(2, 0);
    tick();
    set_comp(ctl, C_U3, 0.0f);
    CHECK(comp(C_U3) == 1.0f && comp(C_U4) == 0.0f, "grid left: the avatar does not draw the pick again");
    set_category(3, 1);   // Beard grid
    set_grid(9, 7);
    tick();
    set_comp(ctl, C_D1, 0.0f);
    CHECK(comp(C_D8) == 0.0f && comp(C_U3) == 1.0f, "Beard cursor 7: a style that has no component was drawn");
    set_category(3, 0);
    tick();

    // a category cursor past every category (idx + 1 wraps in 32 bits): no category, nothing read past the list
    set_category(0xffffffffu, 1);
    tick();
    CHECK(mustache_word() == 3, "category cursor 0xffffffff: Mustache word %u", mustache_word());
    set_category(3, 0);
    tick();

    // a female face: the cursor is not followed, the head is not touched by the creator's picks
    set_face(8);
    tick();
    CHECK(count(8, 2) == 2, "female face: the Beard grid changed");
    set_face(3);

    // the creator gone: its avatar's controller counts as any other model's
    ticks += CREATOR_UI_LIVE_TICKS;
    set_comp(ctl, C_UA, 1.0f);
    CHECK(comp(C_UA) == UNSET && comp(C_U3) == 0.0f, "creator gone: the picks still drawn");
    ticks += 1;
    tick();

    // back at the base selection: the picks are cleared
    set_tab(1);
    tick();
    set_tab(5);
    tick();
    CHECK(mustache_word() == 0 && beard_word() == 0, "base selection: words %u, %u", mustache_word(), beard_word());

    // without the mod: the game's own grids again, and nothing is written
    no_mod();
    w = writes;
    pick(1, 2);
    settle();
    CHECK(count(7, 2) == 2 && hige(3, HIGE_CALLER) == -1 && writes == w, "mod removed: the hooks still act");
    set_comp(ctl, C_UA, 1.0f);
    CHECK(comp(C_UA) == UNSET && comp(C_U2) == 0.0f, "mod removed: the head's numbered components not off");
}

// ---- the Save/Load Avatar Data window (the creator's tab 10)

#define RECORD_PICKS 0x10   // a byte of the record that picking a style changes, besides the two on/off bits

// Back at the base selection, the preset whose record is rec_fill(seed) is picked, and the editing tabs come up: the
// preset loads at the base selection and nothing loads after it (as in the game).
static void from_base_selection(uint32_t face, uint8_t seed) {
    set_tab(2);
    tick();
    set_face(face);
    rec_fill(seed);
    rec_flags(0, 0);
    loaded();
    set_tab(3);
    tick();
}
// The window loads the record given: the game's loader runs twice with it.
static void window_load(uint32_t face, const uint8_t *record) {
    set_tab(10);
    tick();
    set_face(face);
    memcpy(ui + UI_RECORD, record, RECORD_BYTES);
    loaded();
    loaded();
    set_tab(3);
    tick();
    settle();
}
static int line_is(uint64_t key, unsigned mustache, unsigned beard) {
    static uint64_t keys[600];
    static unsigned st[600][2];
    int n = side_lines(keys, st, 600);
    for (int i = 0; i < n; i++)
        if (keys[i] == key) return st[i][0] == mustache && st[i][1] == beard;
    return 0;
}

static void check_window(void) {
    creator_up();
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\n");

    // face 3's preset gets Mustache 2 and Beard 5 and is saved to a slot
    from_base_selection(3, 1);
    set_tab(5);
    rec_flags(1, 1);
    ui[UI_RECORD + RECORD_PICKS]++;
    loaded();
    pick(1, 2);
    pick(0, 5);
    settle();
    uint8_t saved[RECORD_BYTES];
    memcpy(saved, ui + UI_RECORD, sizeof saved);
    uint64_t key = rec_key();
    CHECK(line_is(key, 2, 5), "saved: no line");

    // another face's preset, then the slot
    from_base_selection(4, 60);
    window_load(3, saved);
    CHECK(mustache_word() == 2 && beard_word() == 5, "another face, then the slot: words %u, %u", mustache_word(), beard_word());
    CHECK(line_is(key, 2, 5), "another face, then the slot: the line changed");

    // the same face's preset: the slot differs from it in no more bytes than an edit does
    from_base_selection(3, 1);
    window_load(3, saved);
    CHECK(mustache_word() == 2 && beard_word() == 5, "same face, then the slot: words %u, %u", mustache_word(), beard_word());
    CHECK(line_is(key, 2, 5), "same face, then the slot: the line changed");

    // a female preset first (nothing is noted for it), then the male slot
    from_base_selection(9, 120);
    window_load(3, saved);
    CHECK(mustache_word() == 2 && beard_word() == 5, "female, then the slot: words %u, %u", mustache_word(), beard_word());
    CHECK(line_is(key, 2, 5), "female, then the slot: the line changed");

    // a slot without a line (saved without the mod) over one with picks: the record's own, face 3's styles 1 and 3
    uint8_t plain[RECORD_BYTES];
    memcpy(plain, saved, sizeof plain);
    plain[RECORD_PICKS] += 3;
    window_load(3, plain);
    CHECK(mustache_word() == 1 && beard_word() == 3, "a slot without a line: words %u, %u", mustache_word(), beard_word());
    CHECK(line_is(key, 2, 5), "a slot without a line: the other slot's line changed");

    // a preset still starts with what its record says, not with a line
    set_tab(2);
    tick();
    memcpy(ui + UI_RECORD, saved, sizeof saved);
    loaded();
    CHECK(mustache_word() == 1 && beard_word() == 3, "the saved record as a preset: words %u, %u", mustache_word(), beard_word());
}

// ---- the picks file read whole, or left alone

static char head_text[1 << 15];

static void side_preset(const char *first, int lines, uint64_t first_key) {
    int n = snprintf(head_text, sizeof head_text, "%s\n", first);
    for (int i = 0; i < lines; i++)
        n += snprintf(head_text + n, sizeof head_text - (size_t)n, "%016llx 1 1\n",
                      (unsigned long long)(i == 0 && first_key ? first_key : (uint64_t)i + 1));
    write_text(side_file, head_text);
}

static void avatar_up_with(const char *manifest_text) {
    creator_up();
    manifest(manifest_text);
    set_tab(0);
    tick();
    set_tab(5);
    rec_fill(200);   // the base's record, then the preset's
    loaded();
    rec_fill(220);
    loaded();
}
static void avatar_up(void) { avatar_up_with("xcx-facial-hair-styles 1\nupper 4\nlower 8\n"); }

static int occurrences(const char *hay, const char *needle) {
    int n = 0;
    for (const char *p = hay; (p = strstr(p, needle)); p++) n++;
    return n;
}

// A saved avatar is worn when its line's styles are the mod's or not known, and keeps its line but wears nothing when
// they are another list's, with one log line. A version 1 file is read, and written as version 2.
static void check_styles(void) {
    rec_fill(7);
    unsigned long long ka = rec_key();
    rec_fill(8);
    unsigned long long kb = rec_key();
    rec_fill(9);
    unsigned long long kc = rec_key();
    char text[600], want[100];
    snprintf(text, sizeof text, "xcx-facial-hair-sidecar 1\n%016llx 2 3\n%016llx 4 5 1111111111111111\n%016llx 1 6 cdf26da00f3223d9\n",
             ka, kb, kc);
    write_text(side_file, text);
    avatar_up_with("xcx-facial-hair-styles 1\nupper 4\nlower 8\nstyles cdf26da00f3223d9\n");

    rec_fill(7);   // a line of unknown styles: worn
    rec_flags(1, 1);
    loaded();
    CHECK(mustache_word() == 2 && beard_word() == 3, "unknown styles: words %u, %u", mustache_word(), beard_word());
    rec_fill(9);   // the mod's styles: worn
    rec_flags(1, 1);
    loaded();
    CHECK(mustache_word() == 1 && beard_word() == 6, "the same styles: words %u, %u", mustache_word(), beard_word());
    rec_fill(8);   // another list's: nothing worn, though the record's bits are on, and one line says why
    rec_flags(1, 1);
    size_t before = strlen(logbuf);
    loaded();
    CHECK(mustache_word() == 0 && beard_word() == 0, "other styles: words %u, %u", mustache_word(), beard_word());
    CHECK(occurrences(logbuf + before, "\n") == 1 && strstr(logbuf + before, "styles 1111111111111111"),
          "other styles: the log is not one line: %s", logbuf + before);
    loaded();   // the same record applied again changes nothing
    settle();
    const char *now = read_text(side_file);
    CHECK(now && !strncmp(now, "xcx-facial-hair-sidecar 2\n", 26), "not written as version 2");
    snprintf(want, sizeof want, "%016llx 2 3 cdf26da00f3223d9\n", ka);
    CHECK(now && strstr(now, want), "the line of unknown styles did not take the mod's");
    snprintf(want, sizeof want, "%016llx 4 5 1111111111111111\n", kb);
    CHECK(now && strstr(now, want), "the line of other styles changed");
    pick(1, 3);   // a pick replaces it
    settle();
    snprintf(want, sizeof want, "%016llx 3 0 cdf26da00f3223d9\n", kb);
    now = read_text(side_file);
    CHECK(now && strstr(now, want), "a pick did not replace the line of other styles");

    // a manifest without the styles line: every line is worn, and one line a run says so
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\n");
    rec_fill(9);
    rec_flags(1, 1);
    loaded();
    CHECK(mustache_word() == 1 && beard_word() == 6, "no styles line: words %u, %u", mustache_word(), beard_word());
    manifest("xcx-facial-hair-styles 1\nupper 3\nlower 8\n");
    CHECK(count(7, 2) == 4, "the manifest was not read again");
    CHECK(occurrences(logbuf, "has no styles line") == 1, "no styles line: logged %d times", occurrences(logbuf, "has no styles line"));
}

static void check_full(void) {
    // the oldest line is the record used next, so the second oldest is dropped
    rec_fill(7);
    uint64_t used = rec_key();
    side_preset("xcx-facial-hair-sidecar 1", 512, used);
    avatar_up();
    rec_fill(7);
    loaded();
    rec_fill(9);
    loaded();
    pick(1, 2);
    settle();
    uint64_t keys[600];
    unsigned st[600][2];
    CHECK(side_lines(keys, st, 600) == 512, "a full file: %d lines", side_lines(keys, st, 600));
    CHECK(keys[0] == 3 && keys[510] == used && keys[511] == rec_key(), "a full file: the wrong line dropped");
    CHECK(strstr(logbuf, "used the longest time ago, is dropped"), "a full file: not logged");
}

static void check_skip(void) {
    char longline[120];
    memset(longline, 'f', sizeof longline - 1);
    longline[sizeof longline - 1] = 0;
    snprintf(head_text, sizeof head_text,
             "xcx-facial-hair-sidecar 1\n0000000000000001 1 1\nzz 1 1\n0000000000000005 9 0\n0000000000000006 1 1 x\n%s\n\n"
             "0000000000000002 4 8\n", longline);
    write_text(side_file, head_text);
    avatar_up();
    rec_fill(9);
    loaded();
    pick(0, 3);
    settle();
    uint64_t keys[8];
    unsigned st[8][2];
    CHECK(side_lines(keys, st, 8) == 3 && keys[0] == 1 && keys[1] == 2 && st[1][1] == 8, "lines not ours were kept");
    CHECK(strstr(logbuf, "2 lines read") && strstr(logbuf, "not ours"), "lines not ours: not logged");
}

static void check_left_alone(const char *first, int lines, const char *why) {
    side_preset(first, lines, 0);
    avatar_up();
    rec_fill(9);
    loaded();
    pick(1, 2);
    pick(0, 4);
    settle();
    avatar_beard_flush();
    const char *now = read_text(side_file);
    CHECK(now && !strcmp(now, head_text) && writes == 0, "%s: the file was written", why);
    CHECK(strstr(logbuf, "left as it is"), "%s: not logged", why);
    CHECK(count(7, 2) == 5, "%s: the grids are not the mod's", why);
}

// ---- the field: the player's own avatar

#define GD_RECORD 0xf8
static _Alignas(16) uint8_t gamedata[0x200], players[0x300], party[0x300], copy[0x300], elma[0x300];

static void gd_fill(uint8_t seed) {
    for (int i = 0; i < RECORD_BYTES; i++) gamedata[GD_RECORD + i] = (uint8_t)(seed + i * 3);
}
static uint64_t gd_key(void) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < RECORD_BYTES; i++) {
        uint8_t b = gamedata[GD_RECORD + i];
        if (i == RECORD_FLAGS) b &= (uint8_t)~0x60;
        h = (h ^ b) * 1099511628211ull;
    }
    return h;
}
// Another component set of the loop that is running: no new loop
static void set_comp_again(uint32_t index) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = addr(finder);
    c.x[1] = index;
    head_reset();
    avatar_beard_component(&c);
}
static void numbered_off(const char *what) {
    static const int numbered[] = {C_U1, C_U2, C_U3, C_U4, C_D1, C_D2, C_D8};
    for (size_t i = 0; i < sizeof numbered / sizeof *numbered; i++)
        CHECK(comp(numbered[i]) == 0.0f, "%s: %s is %g", what, comp_names[numbered[i]], comp(numbered[i]));
}

static void check_field(void) {
    put64((uint8_t *)(uintptr_t)GD_PTR, addr(gamedata));
    put32(players + 0x2bc, 0xc);   // male avatars
    put32(party + 0x2bc, 0xc);
    put32(copy + 0x2bc, 0xc);
    put32(elma + 0x2bc, 0x14);     // a female one
    answers[0].ctl = players, answers[0].answer = PLAYER_MODEL_YES;
    answers[1].ctl = party, answers[1].answer = PLAYER_MODEL_NO;
    answers[2].ctl = elma, answers[2].answer = PLAYER_MODEL_YES;   // never asked: not a male avatar
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\nstyles cdf26da00f3223d9\n");
    head_init();
    ticks = 5000;

    // five lines: another avatar's, the player's (Mustache 2, Beard 8, styles not known), one that wears nothing, one
    // picked from another list of styles than the mod's, one from the mod's
    gd_fill(70);
    uint64_t nothing = gd_key();
    gd_fill(100);
    uint64_t stale = gd_key();
    gd_fill(130);
    uint64_t same = gd_key();
    gd_fill(40);
    uint64_t mine = gd_key();
    gd_fill(10);
    char text[400];
    snprintf(text, sizeof text, "xcx-facial-hair-sidecar 2\n%016llx 3 3 cdf26da00f3223d9\n%016llx 2 8 0000000000000000\n"
             "%016llx 0 0 cdf26da00f3223d9\n%016llx 4 5 1111111111111111\n%016llx 1 8 cdf26da00f3223d9\n", 0x1234ull,
             (unsigned long long)mine, (unsigned long long)nothing, (unsigned long long)stale, (unsigned long long)same);
    write_text(side_file, text);

    // the record has no line: no model is asked about, the numbered components are off, the game's own its own
    CHECK(set_comp(players, C_UA, 1.0f) == 1.0f && comp(C_UA) == UNSET, "no picks: the game's own Mustache was set");
    numbered_off("no picks");
    CHECK(questions == 0, "no picks: %d questions", questions);

    // the player's record: read again after 30 ticks, not before
    gd_fill(40);
    ticks += 10;
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 0 && comp(C_U2) == 0.0f, "the record was read again within 30 ticks");
    ticks += 30;
    float v = set_comp(players, C_UA, 1.0f);
    CHECK(questions == 1, "the player's model: %d questions", questions);
    CHECK(v == 0.0f && comp(C_UA) == 0.0f && comp(C_DA) == 0.0f, "the player's model: the game's own left on");
    CHECK(comp(C_U2) == 1.0f && comp(C_D8) == 1.0f, "the player's model: higeU2 %g, higeD8 %g", comp(C_U2), comp(C_D8));
    static const int others[] = {C_U1, C_U3, C_U4, C_D1, C_D2, C_U10};
    for (size_t i = 0; i < sizeof others / sizeof *others; i++)
        CHECK(comp(others[i]) == 0.0f, "the player's model: %s is %g", comp_names[others[i]], comp(others[i]));
    set_comp_again(C_DA);
    set_comp_again(C_U1);
    CHECK(questions == 1 && comp(C_D8) == 1.0f, "one loop asked %d times", questions);

    // a party member, a model with no holder found, a female avatar: the numbered ones off, the game's own its own
    const void *models[3] = {party, copy, elma};
    const int asked[3] = {2, 3, 3};
    for (int i = 0; i < 3; i++) {
        CHECK(set_comp(models[i], C_UA, 0.75f) == 0.75f && comp(C_UA) == UNSET, "model %d: the game's own were set", i);
        numbered_off("not the player's");
        CHECK(questions == asked[i], "model %d: %d questions, not %d", i, questions, asked[i]);
    }

    // every loop asks again: the answer may change when a model is built at the same address
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 4 && comp(C_U2) == 1.0f, "a new loop: %d questions", questions);

    // a record whose line wears nothing: no question
    gd_fill(70);
    ticks += 30;
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 4 && comp(C_UA) == UNSET, "a line of none: %d questions", questions);
    numbered_off("a line of none");

    // a line picked from another list of styles: kept, nothing worn, no question; a line of the mod's styles: worn
    gd_fill(100);
    ticks += 30;
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 4 && comp(C_UA) == UNSET, "a line of other styles: %d questions", questions);
    numbered_off("a line of other styles");
    gd_fill(130);
    ticks += 30;
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 5 && comp(C_U1) == 1.0f && comp(C_D8) == 1.0f && comp(C_U2) == 0.0f,
          "a line of the mod's styles: %d questions, higeU1 %g, higeD8 %g", questions, comp(C_U1), comp(C_D8));

    // no game data (the title screen): no question
    gd_fill(40);
    put64((uint8_t *)(uintptr_t)GD_PTR, 0);
    ticks += 30;
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 5, "no game data: %d questions", questions);

    // without the mod: no question
    put64((uint8_t *)(uintptr_t)GD_PTR, addr(gamedata));
    ticks += 30;
    no_mod();
    set_comp(players, C_UA, 1.0f);
    CHECK(questions == 5 && comp(C_UA) == UNSET, "no mod: %d questions", questions);
}

// The picks file is written once a second passed without a change, when the creator is gone and at the exit, once each.
static void check_write(void) {
    avatar_up();
    rec_fill(9);
    loaded();
    for (uint32_t i = 1; i <= 4; i++) {   // four picks in half a second, and a slider step
        pick(0, i);
        ticks += 6;
        tick();
    }
    ui[UI_RECORD + 0x10]++;
    loaded();
    ticks += 30;
    tick();
    CHECK(writes == 0, "changes less than a second ago: %d writes", writes);
    ticks += 30;
    tick();
    uint64_t keys[8];
    unsigned st[8][2];
    CHECK(writes == 1 && side_lines(keys, st, 8) == 1 && keys[0] == rec_key() && st[0][1] == 4,
          "a second after the last change: %d writes", writes);
    settle();
    avatar_beard_present();
    avatar_beard_flush();
    CHECK(writes == 1, "nothing changed: %d writes", writes);

    // the creator closes: the next present writes, the presents while it is up do not
    pick(1, 2);
    tick();
    avatar_beard_present();
    CHECK(writes == 1, "a present with the creator up wrote the file");
    ticks += CREATOR_UI_LIVE_TICKS;
    avatar_beard_present();
    CHECK(writes == 2 && side_lines(keys, st, 8) == 1 && st[0][0] == 2, "the creator closed: %d writes", writes);
    avatar_beard_present();
    CHECK(writes == 2, "a second present after the close wrote again");

    // the game exits with a change not written yet
    creator_up();
    pick(1, 3);
    avatar_beard_flush();
    CHECK(writes == 3 && side_lines(keys, st, 8) == 1 && st[0][0] == 3, "the exit: %d writes", writes);
}

// The test hooks' plan lines (runtime/test_avatar.c): "face" writes the record's face row, "facialhair" dresses the
// player's model in the styles it names in place of the picks file's line and has its facial-hair loop run again.
static int plan(TestPlanOp line, const char *args) {
    logbuf[0] = 0;
    return line(args, 0);
}
static uint32_t face_row(void) { uint16_t v; memcpy(&v, gamedata + GD_RECORD + 0x44, 2); return v; }
static void set_face_row(uint16_t v) { memcpy(gamedata + GD_RECORD + 0x44, &v, 2); }
// A "face" line as the runtime runs it: the plan asks every frame until the game's frame update has made the call.
static void face(const char *args) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = 1, c.x[8] = 2, c.x[30] = 3, c.v[0] = 4;
    int before = applies, got = plan(face_line, args);
    if (got == 0) {
        test_avatar_frame(&c);
        CHECK(applies == before, "a refused face line \"%s\" asked the game", args);
        return;
    }
    CHECK(got == -1 && plan(face_line, args) == -1 && applies == before, "face %s did not wait for the game", args);
    test_avatar_frame(&c);
    CHECK(applies == before + 1 && apply_fn == MAIN_BASE + 0x17b8a4 && apply_slot == 0, "face %s: %d calls, %#llx(%llu)",
          args, applies - before, (unsigned long long)apply_fn, (unsigned long long)apply_slot);
    CHECK(c.x[0] == 1 && c.x[8] == 2 && c.x[30] == 3 && c.v[0] == 4, "face %s: the frame's registers changed", args);
    test_avatar_frame(&c);
    CHECK(applies == before + 1, "face %s: the game was asked twice", args);
    CHECK(plan(face_line, args) == 0 && strstr(logbuf, "took the record"), "face %s never finished: %s", args, logbuf);
}
static void check_plan(void) {
    put32(players + 0x2bc, 0xc);
    put32(party + 0x2bc, 0xc);
    put32(elma + 0x2bc, 0x14);
    answers[0].ctl = players, answers[0].answer = PLAYER_MODEL_YES;
    answers[1].ctl = party, answers[1].answer = PLAYER_MODEL_NO;
    answers[2].ctl = elma, answers[2].answer = PLAYER_MODEL_YES;
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\nstyles cdf26da00f3223d9\n");
    head_init();
    ticks = 5000;
    g_test_hooks = 1;
    test_avatar_init();
    CHECK(face_line && facialhair_line, "the plan lines were not added");
    if (!face_line || !facialhair_line) return;

    // face: with no player in the field nothing is written or asked (at the title the record holds a placeholder and there
    // is no party member); in the field, the row of the record's own gender
    put64((uint8_t *)(uintptr_t)GD_PTR, addr(gamedata));
    gd_fill(10);
    set_face_row(58);
    face("3");
    CHECK(face_row() == 58 && strstr(logbuf, "no player in the field"), "face at the title: row %u, %s", face_row(), logbuf);
    in_field = 1;
    face("3");
    CHECK(face_row() == 61, "male face 3: row %u", face_row());
    face("6");
    CHECK(face_row() == 64, "male face 6: row %u", face_row());
    set_face_row(71);
    face("0");
    CHECK(face_row() == 65, "female face 0: row %u", face_row());
    static const char *const bad_faces[] = {"7", "-1", "x", "", "1 2", "1000"};
    for (size_t i = 0; i < sizeof bad_faces / sizeof *bad_faces; i++) {
        face(bad_faces[i]);
        CHECK(face_row() == 65 && strstr(logbuf, "not a base face"), "face \"%s\": row %u", bad_faces[i], face_row());
    }
    set_face_row(300);
    face("1");
    CHECK(face_row() == 300 && strstr(logbuf, "no base face"), "a record that names no base face was written");

    // facialhair: nothing is read from the record, so the player's model is styled with no line in the picks file
    put64((uint8_t *)(uintptr_t)GD_PTR, addr(gamedata));
    set_comp(players, C_UA, 1.0f);
    set_comp(party, C_UA, 1.0f);
    set_comp(elma, C_UA, 1.0f);
    CHECK(questions == 0 && comp(C_U1) == 0.0f, "no picks: %d questions", questions);
    put32(players + 0x2c0, 0x10);
    put32(party + 0x2c0, 0x10);
    put32(elma + 0x2c0, 0x10);
    plan(facialhair_line, "2 8");
    CHECK(strstr(logbuf, "set, 1 of the player's models"), "facialhair 2 8: %s", logbuf);
    CHECK(get32(players + 0x2c0) == 0x14, "the player's model: dirty word %#x", get32(players + 0x2c0));
    CHECK(get32(party + 0x2c0) == 0x10 && get32(elma + 0x2c0) == 0x10, "another model was marked: %#x, %#x",
          get32(party + 0x2c0), get32(elma + 0x2c0));
    set_comp(players, C_UA, 1.0f);
    CHECK(comp(C_UA) == 0.0f && comp(C_DA) == 0.0f && comp(C_U2) == 1.0f && comp(C_D8) == 1.0f && comp(C_U1) == 0.0f,
          "2 8: higeU2 %g, higeD8 %g, higeUA %g", comp(C_U2), comp(C_D8), comp(C_UA));
    CHECK(set_comp(party, C_UA, 0.75f) == 0.75f, "a party member took the styles");
    numbered_off("a party member");

    // none: the player's model wears no facial hair at all, its own included
    plan(facialhair_line, "0 0");
    set_comp(players, C_UA, 1.0f);
    CHECK(comp(C_UA) == 0.0f && comp(C_DA) == 0.0f, "0 0: the game's own left on");
    numbered_off("0 0");

    // refused lines change nothing
    plan(facialhair_line, "2 8");
    static const char *const bad[] = {"5 0", "0 9", "1", "1 2 3", "a b", "", "-1 0"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        plan(facialhair_line, bad[i]);
        CHECK(strstr(logbuf, "not <") || strstr(logbuf, "NOT set"), "facialhair \"%s\" was taken: %s", bad[i], logbuf);
    }
    set_comp(players, C_UA, 1.0f);
    CHECK(comp(C_U2) == 1.0f && comp(C_D8) == 1.0f, "a refused line changed the styles");

    // without the head mod the line is refused and the models keep the game's look
    no_mod();
    plan(facialhair_line, "1 1");
    CHECK(strstr(logbuf, "NOT set"), "no mod: %s", logbuf);
    set_comp(players, C_UA, 1.0f);
    CHECK(comp(C_UA) == UNSET, "no mod: the game's own were set");
}

// ---- the style pictures

#define MUSTACHE_KEY "ui/image/icon_avatarmake_m_moustache_img.wilay"
#define BEARD_KEY "ui/image/icon_avatarmake_m_beard_img.wilay"
#define ALL_STYLES "xcx-facial-hair-styles 1\nupper 4\nlower 8\nstyles 6f9959d2fc1c5c69\n"

// The cell lookup of icon id (kind 7 Mustache, 8 Beard): the cell it answers, -1 when it leaves it to the game.
static int64_t cell_of(uint16_t kind, uint32_t id) {
    uint8_t s[8] = {0};
    memcpy(s, &id, 4);
    memcpy(s + 4, &kind, 2);
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = addr(s);
    return avatar_beard_icon_cell(&c) ? (int64_t)c.x[0] : -1;
}
// The id the cell lookup leaves in the struct it was asked with, for the game's own table.
static uint32_t id_left(uint16_t kind, uint32_t id) {
    uint8_t s[8] = {0};
    memcpy(s, &id, 4);
    memcpy(s + 4, &kind, 2);
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = addr(s);
    avatar_beard_icon_cell(&c);
    return get32(s);
}
// The game looks both sheets up, as at the creator's opening: how many of them the runtime serves.
static int look_up(void) { return avatar_beard_icons_claims(MUSTACHE_KEY) + avatar_beard_icons_claims(BEARD_KEY); }

static void check_pictures(void) {
    static const uint32_t ids[2] = {1, 2};
    uint64_t vec[2] = {addr(ids), addr(ids) + sizeof ids};
    creator_up();
    CHECK(look_up() == 0 && !avatar_beard_icons_file(BEARD_KEY, NULL, 0), "no mod: a sheet is served");
    CHECK(cell_of(8, 1) == -1, "no mod: a cell is answered");

    // another layout of the game's sheet: left to the game
    manifest(ALL_STYLES);
    sheet_cells = 3;
    CHECK(avatar_beard_icons_claims(MUSTACHE_KEY) == 0, "a sheet of 3 cells is taken");
    CHECK(strstr(logbuf, "pictures off: " MUSTACHE_KEY), "a sheet of 3 cells: not logged");
    sheet_cells = 2;

    // the styles the pictures were made of: the Beard sheet is grown (the Mustache one stays off this run)
    CHECK(avatar_beard_icons_claims(BEARD_KEY) == 1, "the Beard sheet is not served");
    CHECK(grown.n == 63 && grown.cells == 65 && grown.first == 2 && grown.last == 64 && !grown.gap,
          "beard grow: %d pictures, %u cells, %u to %u, %d out of place", grown.n, grown.cells, grown.first, grown.last, grown.gap);
    char path[800], opened[800];
    CHECK(avatar_beard_icons_file("rom:/" BEARD_KEY, path, sizeof path), "the grown sheet is not opened");
    snprintf(opened, sizeof opened, "%s/creator-layout/icon_avatarmake_m_beard_img.wilay", profile);
    CHECK(!strcmp(path, opened), "the grown sheet's path: %s", path);
    CHECK(read_text(path) && !strcmp(read_text(path), "grown 65"), "the grown sheet's bytes");
    CHECK(!avatar_beard_icons_file("rom:/" MUSTACHE_KEY, NULL, 0) && !avatar_beard_icons_file("rom:/ui/image/x.wilay", NULL, 0),
          "another file is served");
    CHECK(avatar_beard_icons_on(1) && !avatar_beard_icons_on(0), "which sheets are on");
    int w = writes;
    CHECK(avatar_beard_icons_claims(BEARD_KEY) == 1 && writes == w, "the second look up wrote the sheet again");

    // ids and cells: male faces, the first and the last style, the row's "none" too
    static const uint32_t male[] = {0, 3, 6};
    for (int i = 0; i < 3; i++) {
        uint32_t f = male[i];
        set_face(f);
        CHECK(item_id_of(8, 2, 2, vec) == 3 && item_id_of(8, 8, 8, vec) == 9, "face %u: beard ids", f);
        CHECK(item_id_of(7, 4, 4, vec) == 2, "face %u: the Mustache has no pictures: not the second id", f);
        CHECK(cell_of(8, 1) == 2 + 9 * f && cell_of(8, 2) == 3 + 9 * f && cell_of(8, 9) == 10 + 9 * f,
              "face %u: beard cells %d %d %d", f, (int)cell_of(8, 1), (int)cell_of(8, 2), (int)cell_of(8, 9));
        CHECK(cell_of(8, 0) == -1 && cell_of(8, 10) == -1, "face %u: an id past the styles", f);
        CHECK(cell_of(7, 1) == -1 && cell_of(5, 1) == -1, "face %u: another kind", f);
    }
    static const uint32_t other[] = {7, 13, 0xffffffffu};
    for (int i = 0; i < 3; i++) {
        set_face(other[i]);
        CHECK(cell_of(8, 1) == -1 && item_id_of(8, 2, 2, vec) == 2, "face %u: pictures", other[i]);
    }
    set_face(3);
    CHECK(cell_of(8, 1) == 29, "face 3 again");
    ticks += 100;   // the creator is gone
    CHECK(cell_of(8, 1) == -1, "no creator: a cell is answered");
    tick();

    // fewer styles of the same lists keep the pictures; another list, or none named, keeps the game's icon
    manifest("xcx-facial-hair-styles 1\nupper 2\nlower 3\nstyles db6fa253b07545d6\n");
    CHECK(count(8, 2) == 4 && cell_of(8, 4) == 2 + 9 * 3 + 3 && cell_of(8, 5) == -1, "3 beard styles: cell %d", (int)cell_of(8, 4));
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\nstyles 2237a87d046de218\n");
    CHECK(count(8, 2) == 9 && cell_of(8, 1) == -1 && item_id_of(8, 4, 4, vec) == 2, "another list, sheet not looked up again");
    CHECK(look_up() == 0 && cell_of(8, 1) == -1, "another list: served");
    CHECK(strstr(logbuf, "not of the installed list of styles (2237a87d046de218)"), "another list: not logged");
    manifest("xcx-facial-hair-styles 1\nupper 4\nlower 8\n");
    CHECK(look_up() == 0 && item_id_of(8, 4, 4, vec) == 2, "no styles line: served");
    manifest(ALL_STYLES);
    CHECK(item_id_of(8, 4, 4, vec) == 2, "the game has its own sheet since the last look up");

    // the Mustache sheet failed once: off for the run. A mod switched on with the sheet itself takes the Beard's over.
    CHECK(look_up() == 1 && cell_of(8, 1) == 29, "the Beard sheet again");

    // the game loads a mod's copy of the sheet (fs_host.c open_file) and the mod is switched off before the next cell
    // lookup: the game still holds the mod's sheet, so our cells stay off until it looks the sheet up again
    mod_has_sheet = 1;
    generation++;
    avatar_beard_icons_mod_opened("rom:/" MUSTACHE_KEY);
    avatar_beard_icons_mod_opened("rom:/ui/image/x.wilay");
    CHECK(avatar_beard_icons_on(1) == 0, "a mod has the sheet: on");
    mod_has_sheet = 0;
    generation++;
    CHECK(look_up() == 1 && cell_of(8, 1) == 29, "the Beard sheet after the mod");
    avatar_beard_icons_mod_opened("rom:/ui/image/x.wilay");
    CHECK(avatar_beard_icons_on(1) == 1, "another file of a mod: off");
    mod_has_sheet = 1;
    generation++;
    avatar_beard_icons_mod_opened("rom:/" BEARD_KEY);
    mod_has_sheet = 0;
    generation++;
    CHECK(avatar_beard_icons_on(1) == 0 && cell_of(8, 1) == -1 && item_id_of(8, 4, 4, vec) == 2,
          "the mod's sheet was opened: our cells still answered");
    CHECK(look_up() == 1 && cell_of(8, 1) == 29, "the game has the grown sheet again");
    mod_has_sheet = 1;
    generation++;
    CHECK(cell_of(8, 1) == -1 && item_id_of(8, 4, 4, vec) == 2, "a mod has the sheet: our cells still answered");
    // Without pictures a category row asks for 1 + the picked style, past the two ids of the game's table: it gets the
    // sample picture of the grid's items. The Mustache sheet is off since its sheet of 3 cells, the Beard's since the mod.
    CHECK(id_left(8, 6) == 2 && id_left(8, 9) == 2 && id_left(7, 3) == 2, "no pictures: the row's ids %u %u %u",
          id_left(8, 6), id_left(8, 9), id_left(7, 3));
    CHECK(cell_of(8, 6) == -1, "no pictures: a cell is answered");
    CHECK(id_left(8, 1) == 1 && id_left(8, 2) == 2 && id_left(5, 6) == 6, "no pictures: another id changed");
    no_mod();
    CHECK(id_left(8, 6) == 6 && id_left(7, 3) == 3, "no mod: an id changed");
    CHECK(avatar_beard_icons_match(4, 8, 0x6f9959d2fc1c5c69ull) && avatar_beard_icons_match(0, 8, 0x0be61df512f92a9cull) &&
          !avatar_beard_icons_match(5, 8, 0x6f9959d2fc1c5c69ull), "the style lists' hashes");
}

int main(int argc, char **argv) {
    if (argc != 3) {
        printf("usage: avatar_beard_check main|full|skip|header|toolong|window|field|write|styles|plan|pictures|ioerr <folder>\n");
        return 2;
    }
    snprintf(folder, sizeof folder, "%s", argv[2]);
    snprintf(profile, sizeof profile, "%s/profile", folder);
    snprintf(moddir, sizeof moddir, "%s/mods/mm", folder);
    snprintf(side_file, sizeof side_file, "%s/facial-hair.txt", profile);
    snprintf(manifest_file, sizeof manifest_file, "%s/facial-hair-styles.txt", moddir);
    config.profile = profile;
    map_game_data_ptr();
    const char *mode = argv[1];
    if (!strcmp(mode, "main")) check_main();
    else if (!strcmp(mode, "full")) check_full();
    else if (!strcmp(mode, "skip")) check_skip();
    else if (!strcmp(mode, "header")) check_left_alone("xcx-facial-hair-sidecar 3", 3, "another first line");
    else if (!strcmp(mode, "toolong")) check_left_alone("xcx-facial-hair-sidecar 1", 513, "513 lines");
    else if (!strcmp(mode, "field")) check_field();
    else if (!strcmp(mode, "window")) check_window();
    else if (!strcmp(mode, "write")) check_write();
    else if (!strcmp(mode, "plan")) check_plan();
    else if (!strcmp(mode, "pictures")) check_pictures();
    else if (!strcmp(mode, "styles")) check_styles();
    else if (!strcmp(mode, "ioerr")) check_left_alone("xcx-facial-hair-sidecar 1", 3, "a read error");
    else {
        printf("unknown mode %s\n", mode);
        return 2;
    }
    printf("%s %s: %d failures\n", failures ? "FAIL" : "ok", mode, failures);
    return failures != 0;
}
