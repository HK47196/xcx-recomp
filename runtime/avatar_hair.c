// Every hairstyle of both genders in the character creator's Hair list, on every face, a feature a mod switches on, and the
// fit of a hair cut for the other gender, which needs no mod (avatar_hair.h; docs/character-creator.md).
//
// The creator lists the rows of ITM_AvatarHairList whose AvtChrID equals the base face it edits (the UI's face word).
// Every reader that builds or searches that list compares the AvtChrID with that word, so answering it for a row puts the
// row on the face's list everywhere at once: the grid's items, the cursor's start position, the pick and the stored
// choice. The game keeps the choice as the hairstyle's ResourceID, so it stays when the creator closes.
#include "avatar_hair.h"
#include "avatar_record.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "cfg.h"
#include "creator_ui.h"
#include "flag_store.h"
#include "host.h"
#include "mod_state.h"
#include "player_model.h"
#include "test_hooks.h"
#include "platform/platform.h"

#define MAIN_BASE 0x7000000000ull
#define MALE_FACES 7   // base faces 0 to 6 are male, 7 to 13 female (MNU_AvatarCharList)
#define FACES 14
#define TABLE_ROWS 141 // ITM_AvatarHairList's rows are 1 to 141

// The creator's rows by the gender they are cut for (docs/character-creator.md, "Hairstyles per face"). Rows 114 to 132
// are the story characters' (AvtChrID 14 to 32) and are on no list.
typedef struct { uint16_t first, last; } RowRun;
static const RowRun male_rows[] = {{1, 56}, {134, 136}};
static const RowRun female_rows[] = {{57, 113}, {133, 133}, {137, 141}};

static int in_runs(const RowRun *runs, size_t n, uint32_t row) {
    for (size_t i = 0; i < n; i++)
        if (row >= runs[i].first && row <= runs[i].last) return 1;
    return 0;
}

// 0 for a male creator row, 1 for a female one, -1 for any other row.
static int row_gender(uint32_t row) {
    if (in_runs(male_rows, sizeof male_rows / sizeof *male_rows, row)) return 0;
    if (in_runs(female_rows, sizeof female_rows / sizeof *female_rows, row)) return 1;
    return -1;
}

static int face_gender(uint32_t face) { return face >= MALE_FACES; }

// The face a creator row is on in the game's own lists (docs/character-creator.md, "Hairstyles per face"), or FACES.
static uint32_t own_face(uint32_t row) {
    static const RowRun own[] = {{1, 8}, {9, 16}, {17, 24}, {25, 32}, {33, 40}, {41, 48}, {49, 56},
                                 {57, 64}, {65, 72}, {73, 80}, {81, 88}, {89, 97}, {98, 105}, {106, 113}};
    static const uint8_t extra[] = {10, 0, 1, 2, 9, 7, 8, 7, 10};   // rows 133 to 141
    for (uint32_t f = 0; f < FACES; f++)
        if (row >= own[f].first && row <= own[f].last) return f;
    return row >= 133 && row <= 141 ? extra[row - 133] : FACES;
}

// ---- which rows a face lists
//
// With the feature on (AVATAR_HAIR_FEATURE, asked once when a creator opens, so a mod switched meanwhile changes no open
// list) a face lists every creator row. With it off the lists are the game's own, with one exception. An avatar can wear a
// hairstyle of another face, picked while the feature was on. The record loader looks for the worn hairstyle among the
// face's rows and takes the first one when it is not there, so opening the creator and confirming would change the
// avatar's hair. That one row, the kept row, therefore stays on the face's list until the creator closes or a record
// wearing another such hairstyle is loaded. A face with no kept row is left to the game entirely.
//
// All of this runs on the game's thread.
static int all_rows;                          // the feature, as of this creator's opening
static uint32_t kept_row, kept_face = FACES;  // the kept row (0: none) and the face it is listed on

// The kept row when the feature is off and face lists it, else 0.
static uint32_t kept_on(uint32_t face) { return !all_rows && kept_face == face ? kept_row : 0; }

int avatar_hair_listed(uint32_t face, uint32_t row) {
    if (face >= FACES || row_gender(row) < 0) return 0;
    return all_rows || own_face(row) == face || row == kept_on(face);
}

int avatar_hair_avt(Cpu *c) {
    uint64_t ui = creator_ui();
    if (!ui) return 0;
    uint32_t face = LD32(ui + CREATOR_UI_FACE), row = LD32(c->x[0]);
    if (!all_rows) {   // the reader itself answers for the face's own rows
        if (!row || face >= FACES || row != kept_on(face)) return 0;
        c->x[0] = face;
        return 1;
    }
    if (!avatar_hair_listed(face, row)) return 0;
    static uint32_t logged = ~0u;
    if (logged != face) {
        logged = face;
        rt_log("avatar hair: face %u lists every creator hairstyle", face);
    }
    c->x[0] = face;
    return 1;
}

// ---- the grid's order and the worn hairstyle
//
// The grid (UI + CREATOR_UI_GRID) has its own item array, built by the game in row order. avatar_hair_items puts the
// wearer's gender first and gives each item of the other gender that gender's flags word, so the cell pane draws it from
// the other gender's icon sheet: both halves show the game's own icons.
#define GRID_CURSOR 0xc   // u32: the grid's cursor, an index into its items
#define GRID_ITEMS 0x850  // u64: the first item, then (+8) the end of the items
#define ITEM_BYTES 12     // an item: u16 kind, u32 row at +4, u16 flags at +8 (the gender word: which icon sheet)
#define GRID_MAX_ITEMS 1024   // more than any hairstyle table lists: past it the end pointer is not a grid's, and nothing is written

// The creator's rows in row order (as the game builds the grid and the record loader counts): their number.
static uint32_t rows_in_row_order(uint32_t out[TABLE_ROWS]) {
    uint32_t n = 0;
    for (uint32_t r = 1; r <= TABLE_ROWS; r++)
        if (row_gender(r) >= 0) out[n++] = r;
    return n;
}

// The same rows in the grid's order for a wearer of gender g: g's rows, then the other gender's, each in row order.
static void rows_in_grid_order(int g, uint32_t out[TABLE_ROWS]) {
    uint32_t n = 0;
    for (int other = 0; other < 2; other++)
        for (uint32_t r = 1; r <= TABLE_ROWS; r++)
            if (row_gender(r) == (other ? !g : g)) out[n++] = r;
}

// The worn hairstyle is kept as a row: the UI's position word counts in row order when the record loader wrote it and in
// the grid's order when the pick handler or avatar_hair_items did. The loader, the item loop and the pick handler run on
// the game's thread, as does avatar_hair_tick, the only other reader.
static uint32_t worn_row, worn_face;
static int worn_known;   // worn_row holds for worn_face; every record loader run clears it

static uint32_t worn(uint64_t ui, uint32_t face) {
    if (worn_known && worn_face == face) return worn_row;
    if (!all_rows) {   // the position word always counts the face's rows in row order
        uint32_t left = LD32(ui + CREATOR_UI_POSITION);
        for (uint32_t r = 1; r <= TABLE_ROWS; r++)
            if (avatar_hair_listed(face, r) && !left--) return r;
        return 0;
    }
    static uint32_t rows[TABLE_ROWS], n;   // the creator rows in row order, built on the first call (the game's thread)
    if (!n) n = rows_in_row_order(rows);
    uint32_t pos = LD32(ui + CREATOR_UI_POSITION);
    return pos < n ? rows[pos] : 0;
}

// The worn hairstyle's place among the rows in the grid's order (order, n rows), stored as the position word; UINT32_MAX
// when it is not among them.
static uint32_t place_worn(uint64_t ui, uint32_t face, const uint32_t *order, uint32_t n) {
    uint32_t target = worn(ui, face);
    for (uint32_t i = 0; i < n; i++)
        if (order[i] == target) {
            worn_row = target, worn_face = face, worn_known = 1;
            ST32(ui + CREATOR_UI_POSITION, i);
            return i;
        }
    return UINT32_MAX;
}

// Each item of the grid (b to e) takes the icon sheet of its own row's gender; wf is the wearer's gender word, g their gender.
static void items_sheets(uint64_t b, uint64_t e, int g, uint32_t wf) {
    if (e < b || e - b > GRID_MAX_ITEMS * ITEM_BYTES) return;
    for (uint64_t it = b; it + ITEM_BYTES <= e; it += ITEM_BYTES) {
        int rg = row_gender(LD32(it + 4));
        if (rg >= 0) ST16(it + 8, rg == g ? wf : wf ^ 1u);
    }
}

uint64_t avatar_hair_items(uint64_t ui, uint64_t pos) {
    uint32_t face = LD32(ui + CREATOR_UI_FACE);
    uint64_t grid = LD64(ui + CREATOR_UI_GRID);
    if (face >= FACES || !grid) return pos;
    uint64_t b = LD64(grid + GRID_ITEMS), e = LD64(grid + GRID_ITEMS + 8);
    if (!all_rows) {   // the game's own order; a kept row of the other gender takes that gender's icon sheet
        uint32_t row = kept_on(face);
        if (!row || row_gender(row) == face_gender(face) || e < b || e - b > TABLE_ROWS * ITEM_BYTES) return pos;
        for (uint64_t it = b; it + ITEM_BYTES <= e; it += ITEM_BYTES)
            if (LD32(it + 4) == row) ST16(it + 8, LD32(ui + CREATOR_UI_GENDER) ^ 1u);
        return pos;
    }
    uint32_t natural[TABLE_ROWS], order[TABLE_ROWS], n = rows_in_row_order(natural), wf = LD32(ui + CREATOR_UI_GENDER);
    int g = face_gender(face), in_row_order = 1, in_grid_order = 1;
    if (e < b || e - b != (uint64_t)n * ITEM_BYTES) {   // a mod's table with more or fewer hairstyles: its order stays
        items_sheets(b, e, g, wf);
        return pos;
    }
    rows_in_grid_order(g, order);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t r = LD32(b + ITEM_BYTES * (uint64_t)i + 4);
        in_row_order &= r == natural[i];
        in_grid_order &= r == order[i];
    }
    // The game builds the items in row order; reopening the grid can hand over the items already put in order here.
    if (!in_row_order && !in_grid_order) {   // some other arrangement: it stays
        items_sheets(b, e, g, wf);
        return pos;
    }
    if (in_row_order) {
        uint32_t item[TABLE_ROWS][3], at[TABLE_ROWS + 1];
        for (uint32_t i = 0; i < n; i++) {
            at[natural[i]] = i;
            for (int q = 0; q < 3; q++) item[i][q] = LD32(b + ITEM_BYTES * (uint64_t)i + 4u * q);
        }
        for (uint32_t i = 0; i < n; i++)
            for (int q = 0; q < 3; q++) ST32(b + ITEM_BYTES * (uint64_t)i + 4u * q, item[at[order[i]]][q]);
    }
    items_sheets(b, e, g, wf);
    uint32_t at = place_worn(ui, face, order, n);
    return at == UINT32_MAX ? pos : at;
}

void avatar_hair_setcursor(Cpu *c) {
    if (!all_rows) return;   // a face's own rows and a kept one fit the grid's first page
    uint64_t ui = creator_ui();
    if (!ui || !c->x[0] || c->x[0] != LD64(ui + CREATOR_UI_GRID)) return;
    if ((uint32_t)c->x[2] == 0) c->x[2] = 1;
    // Reopening the grid without building its items again hands over the position word as it stands. After a record
    // loader run it counts in row order, while the items are still in the grid's order.
    uint32_t face = LD32(ui + CREATOR_UI_FACE);
    if (worn_known || face >= FACES || (uint32_t)c->x[1] != LD32(ui + CREATOR_UI_POSITION)) return;
    uint64_t b = LD64(c->x[0] + GRID_ITEMS), e = LD64(c->x[0] + GRID_ITEMS + 8);
    uint32_t order[TABLE_ROWS], natural[TABLE_ROWS], n = rows_in_row_order(natural);
    if (e < b || e - b != (uint64_t)n * ITEM_BYTES) return;
    rows_in_grid_order(face_gender(face), order);
    for (uint32_t i = 0; i < n; i++)
        if (LD32(b + ITEM_BYTES * (uint64_t)i + 4) != order[i]) return;
    uint32_t at = place_worn(ui, face, order, n);
    if (at != UINT32_MAX) c->x[1] = at;
}

void avatar_hair_picked(uint64_t ui, uint32_t row) {
    worn_row = row, worn_face = LD32(ui + CREATOR_UI_FACE), worn_known = 1;
}

// The hair tab's category list (UI + CREATOR_UI_CATS) is a widget over 36-byte items. The Style row shows the worn
// hairstyle's icon from an item of its own: kind 6 at +0xa, the row at +4, icon kind 5 (a hair icon) at +0xc, the gender
// flags byte at +0xe.
#define CAT_ITEMS 0x498   // u64: the first item, then (+8) the end
#define CAT_BYTES 36
#define CAT_KIND_STYLE 6
#define CAT_ICON_HAIR 5
// The hair tab lists at most seven categories (Style, Special, the three colors, Mustache and Beard). A list longer than
// this is not that list (a bad end pointer) and is left alone, so the hook writes nothing past a real list's end.
#define CAT_MAX_ITEMS 16

void avatar_hair_cats(uint64_t ui) {
    uint32_t face = LD32(ui + CREATOR_UI_FACE);
    uint64_t w = LD64(ui + CREATOR_UI_CATS);
    if (face >= FACES || !w || (!all_rows && !kept_on(face))) return;
    uint64_t b = LD64(w + CAT_ITEMS), e = LD64(w + CAT_ITEMS + 8);
    if (e < b || (e - b) % CAT_BYTES) return;
    if (e - b > CAT_MAX_ITEMS * CAT_BYTES) return;
    uint32_t wf = LD32(ui + CREATOR_UI_GENDER) & 0xffu;
    for (uint64_t it = b; it < e; it += CAT_BYTES) {
        int rg = row_gender(LD32(it + 4));
        if (LD16(it + 0xa) == CAT_KIND_STYLE && LD16(it + 0xc) == CAT_ICON_HAIR && rg >= 0)
            ST8(it + 0xe, rg == face_gender(face) ? wf : wf ^ 1u);
    }
}

// ---- the fit of a hair cut for the other gender
//
// A hair model keeps one inverse bind matrix per skin bone: the skin's bone table (skin + SKIN_BONES) holds BONE_BYTES
// elements, each the offset of the bone's name from the table, then the matrix at +BONE_BIND (four columns of four floats,
// translation in the last). The game skins the hair as pose(wearer's bone) * inverse bind. The skeletons differ by gender
// (the head joint 3.5 cm, the hair bones about 5 cm), so a hair bound to the other gender's skeleton floats or sinks into
// the head. avatar_hair_ibind gives each bone of such a hair the inverse of the wearer's own bind of the bone with the same
// name (a bone the wearer lacks moves with the head joint), then scales and shifts the hair about the head: fit_tune for a
// female hair on a male head, the table of runtime/avatar_hair_fits.inc for single male hairs on a female head.
#define SKIN_BONES 0x130
#define BONE_BYTES 0xb8
#define BONE_BIND 0x38
#define HAIR_MAX_BONES 80          // the largest bone table scanned; the table ends at a zero or out-of-range name offset
#define BONE_NAME_MAX 0x8000       // a name offset beyond this ends the table too
#define NAME_CHARS 23
#define HEAD_JOINT "JU_head"
#define HAIR_BONE "DJ_hair"        // every strand bone; "DJ_hairS..." are the side locks
#define FACE_BONE "FC_face"        // a head model lists hair bones as well, but also this one
#define HEAD_CENTER_UP 0.10        // the middle of the skull lies about this far above the head joint (metres)
#define FAR_MIN 0.025              // a hair bone this far (up to FAR_MAX) above or below the wearer's is cut for the other gender
#define FAR_MAX 0.2
#define FIT_MIN_CHANGE 2e-3        // a bind closer than this to the wearer's is left as it is (metres, matrix entries)
#define FIT_MAX_CHANGE 0.5         // a change this large is a wrong match and is left alone

typedef struct { double m[4][4]; } M4;
typedef struct { double scale, up, forward; } FitTune;   // a factor and metres, about the wearer's head joint
typedef struct { uint8_t row; uint16_t res; double scale, x, y, z, tilt; } HairFit;   // res: the row's ResourceID; scale as a change (0.07 = x1.07), metres, degrees
#include "avatar_hair_fits.inc"

// A female hair on a male head: the scalp cap's bone (the head joint) a little larger and back, the side locks' bones back,
// since a male head's ear sits further back than a female hair's cutout. A male hair on a female head has no tune.
static const FitTune tune_cap = {1.06, 0.0, -0.028}, tune_side = {1.0, 0.005, -0.043};

static int fit_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *v = cfg_get("XCX_HAIR_FIT");
        on = !v || strcmp(v, "0");
    }
    return on;
}

static float ldf(uint64_t a) { uint32_t v = LD32(a); float f; memcpy(&f, &v, 4); return f; }
static M4 m4_identity(void) { M4 r = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}}; return r; }
static M4 m4_from_floats(const float f[16]) {   // four columns of four floats
    M4 r;
    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) r.m[i][j] = f[4 * j + i];
    return r;
}
static M4 m4_from_mem(uint64_t a) {
    float f[16];
    for (int k = 0; k < 16; k++) f[k] = ldf(a + 4u * (unsigned)k);
    return m4_from_floats(f);
}
static M4 m4_mul(M4 a, M4 b) {
    M4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += a.m[i][k] * b.m[k][j];
            r.m[i][j] = s;
        }
    return r;
}
static M4 m4_inv(M4 a) {   // affine inverse; the identity for a singular matrix
    double (*m)[4] = a.m;
    double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2], c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    M4 r = m4_identity();
    if (fabs(det) < 1e-12) return r;
    double d = 1.0 / det;
    r.m[0][0] = c00 * d; r.m[1][0] = c01 * d; r.m[2][0] = c02 * d;
    r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * d; r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * d; r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * d;
    r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * d; r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * d; r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * d;
    for (int i = 0; i < 3; i++) r.m[i][3] = -(r.m[i][0] * m[0][3] + r.m[i][1] * m[1][3] + r.m[i][2] * m[2][3]);
    return r;
}
// Scale s and a tilt (degrees about the left/right axis) about pivot pv, then a shift (dx, dy, dz).
static M4 m4_about(double s, double tilt_deg, const double pv[3], double dx, double dy, double dz) {
    double th = tilt_deg * 3.14159265358979 / 180.0, cs = cos(th), sn = sin(th);
    double R[3][3] = {{1, 0, 0}, {0, cs, -sn}, {0, sn, cs}}, d[3] = {dx, dy, dz};
    M4 t = m4_identity();
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) t.m[a][b] = s * R[a][b];
    for (int a = 0; a < 3; a++) t.m[a][3] = pv[a] - (t.m[a][0] * pv[0] + t.m[a][1] * pv[1] + t.m[a][2] * pv[2]) + d[a];
    return t;
}

// A bone name (at most NAME_CHARS characters) and its FNV-1a hash.
static uint32_t read_name(uint64_t at, char out[NAME_CHARS + 1]) {
    uint32_t h = 2166136261u;
    int k = 0;
    for (; k < NAME_CHARS; k++) {
        uint8_t ch = LD8(at + (uint64_t)k);
        if (!ch) break;
        out[k] = (char)ch;
        h = (h ^ ch) * 16777619u;
    }
    out[k] = 0;
    return h;
}
static uint32_t name_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

// ---- the wearer's skeleton
//
// A skeleton file starts with "BC" (RIG_MAGIC); +0x50 the offset of its parent table (s16 per bone), +0x58 the bone count,
// +0x60 the offset of its names (16 bytes per bone, the first word the file offset of the name), +0x70 the offset of its
// local transforms (48 bytes per bone: position, quaternion, scale). The creator's bodies are the skeletons of more than
// RIG_MIN_BONES bones whose head joint stands at a gender's height; the male and the female one are kept as copies.
#define RIG_MAGIC 0x4342
#define RIG_MIN_BONES 100
#define RIG_MAX_BONES 400
#define MODEL_MAGIC 0x4d584d44    // "DMXM", the skin's model data (skin + 0x40)
static const double head_height[2][2] = {{1.595, 1.62}, {1.635, 1.655}};   // the head joint's height, male and female (metres)

typedef struct { int n, head; M4 world[RIG_MAX_BONES]; uint32_t name[RIG_MAX_BONES]; } Rig;   // head: the head joint's bone

// The fit's lock: the kept skeletons and the decisions per bone (the pose feed and the palette builder may run on more
// than one thread).
static PlatMutex fit_lock = PLAT_MUTEX_INIT;
static Rig *kept[2];        // the male and the female wearer's skeleton; replaced and read under fit_lock (only a null test is made outside it)
static uint32_t kept_gen;   // bumped with every change of kept
static int creator_was_up;  // avatar_hair_tick ran since the skeletons were kept
static int fit_closed;      // avatar_hair_fit_word was cleared at the creator's close; avatar_hair_tick starts over

// What the fit depends on besides the model, published by avatar_hair_tick (the game's thread) in one word for the palette
// builder's threads: the hairstyle on show (bits 0 to 7), the face (8 to 15), whether a hairstyle of the other gender was on
// show for this face (AVATAR_HAIR_FIT_CROSS, bit 16), and a generation bumped at every change (32 and up).
uint64_t avatar_hair_fit_word;
#define FIT_ROW(w) ((uint32_t)(w) & 0xffu)
#define FIT_FACE(w) ((uint32_t)((w) >> 8) & 0xffu)
#define FIT_CROSS(w) (((w) & AVATAR_HAIR_FIT_CROSS) != 0)

// When the creator has closed (creator_ui() reads 0), forgets what it showed: avatar_hair_fit_word (w) goes to 0, so the bind
// site skips its hook from then on, and avatar_hair_tick publishes the next creator's hairstyle afresh. A word published
// meanwhile by a reopened creator is kept. 1 when the creator is closed.
static int fit_word_close(uint64_t w) {
    if (creator_ui()) return 0;
    if (w && __atomic_compare_exchange_n(&avatar_hair_fit_word, &w, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        __atomic_store_n(&fit_closed, 1, __ATOMIC_RELEASE);
    return 1;
}
#define RIG_SEEN 32
static struct { uint64_t rig; uint32_t print; } rig_seen[RIG_SEEN];   // skeletons already read, by address and fingerprint
static unsigned rig_seen_next;

// Reads the skeleton at rig, of n bones (RIG_MIN_BONES < n <= RIG_MAX_BONES), into r. 0 when it has no head joint.
static int rig_read(uint64_t rig, int n, Rig *r) {
    r->n = n;
    r->head = -1;
    uint32_t parents = LD32(rig + 0x50), names = LD32(rig + 0x60), locals = LD32(rig + 0x70);
    uint8_t done[RIG_MAX_BONES] = {0};
    for (int pass = 0, left = 1; pass < n && left; pass++) {   // parents first, whatever the file's order
        left = 0;
        for (int i = 0; i < n; i++) {
            if (done[i]) continue;
            int p = (int16_t)LD16(rig + parents + 2 * (uint64_t)i);
            if (p >= n || (p >= 0 && !done[p])) { left = 1; continue; }
            uint64_t l = rig + locals + 48 * (uint64_t)i;
            double x = ldf(l + 16), y = ldf(l + 20), z = ldf(l + 24), w = ldf(l + 28), s[3] = {ldf(l + 32), ldf(l + 36), ldf(l + 40)};
            M4 m = {{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), ldf(l)},
                     {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), ldf(l + 4)},
                     {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), ldf(l + 8)}, {0, 0, 0, 1}}};
            for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) m.m[a][b] *= s[b];
            r->world[i] = p < 0 ? m : m4_mul(r->world[p], m);
            done[i] = 1;
        }
    }
    uint32_t head = name_hash(HEAD_JOINT);
    for (int i = 0; i < n; i++) {
        char nm[NAME_CHARS + 1];
        r->name[i] = read_name(rig + LD32(rig + names + 16 * (uint64_t)i), nm);
        if (r->name[i] == head) r->head = i;
    }
    return r->head >= 0;
}

// A skeleton file's fingerprint: its bone count and every bone's local height (one load per bone), so a file loaded at the
// address of an earlier one is read again.
static uint32_t rig_print(uint64_t rig, int n) {
    uint32_t h = 2166136261u ^ (uint32_t)n, locals = LD32(rig + 0x70);
    for (int i = 0; i < n; i++) h = (h ^ LD32(rig + locals + 48 * (uint64_t)i + 4)) * 16777619u;
    return h;
}

static int rig_same(const Rig *a, const Rig *b) {
    return a->n == b->n && !memcmp(a->world, b->world, (size_t)a->n * sizeof(M4)) && !memcmp(a->name, b->name, (size_t)a->n * sizeof(uint32_t));
}

// The game poses the creator's bodies on the preset screen, before the creator's UI object exists, and not again while the
// creator is up, so the copies are taken there. Once both are kept and a creator that was up has closed, the hook returns
// at once: the skeleton files do not change. Before that it clears the creator's hairstyle word at the close. Keeping a
// copy changes nothing in the game.
void avatar_hair_pose(uint64_t wrap, uint64_t chr) {
    if (!fit_on()) return;
    uint64_t w = __atomic_load_n(&avatar_hair_fit_word, __ATOMIC_ACQUIRE);
    if (w) fit_word_close(w);
    if (__atomic_load_n(&creator_was_up, __ATOMIC_ACQUIRE) && __atomic_load_n(&kept[0], __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&kept[1], __ATOMIC_ACQUIRE) && !creator_ui())
        return;
    uint64_t skin = LD64(wrap), data = skin ? LD64(skin + 0x40) : 0;
    if (!data || LD32(data) != MODEL_MAGIC) return;
    uint64_t sub = LD64(chr + 0x28), cand[3] = {LD64(chr + 0x300), LD64(chr + 0x2f8), sub ? LD64(sub + 8) : 0}, rig = 0;
    for (int k = 0; k < 3 && !rig; k++)
        if (cand[k] && LD16(cand[k]) == RIG_MAGIC) rig = cand[k];
    if (!rig) return;
    // every bone of a skin passes here: a skeleton is read once per tick and thread
    static __thread struct { uint64_t rig, tick; } seen[4];
    uint64_t tick = frame_step_ticks();
    for (int k = 0; k < 4; k++)
        if (seen[k].rig == rig && seen[k].tick == tick) return;
    static __thread unsigned next;
    unsigned slot = next++ % 4;
    seen[slot].rig = rig, seen[slot].tick = tick;
    int n = (int)LD32(rig + 0x58);
    if (n <= RIG_MIN_BONES || n > RIG_MAX_BONES) return;
    uint32_t print = rig_print(rig, n);
    plat_mutex_lock(&fit_lock);
    for (int k = 0; k < RIG_SEEN; k++)
        if (rig_seen[k].rig == rig && rig_seen[k].print == print) {
            plat_mutex_unlock(&fit_lock);
            return;
        }
    rig_seen[rig_seen_next % RIG_SEEN].rig = rig, rig_seen[rig_seen_next % RIG_SEEN].print = print;
    rig_seen_next++;
    plat_mutex_unlock(&fit_lock);
    // The read, the copy and the log run outside the lock; the lock covers only the swap of kept, which the palette
    // builder's threads read under it.
    Rig *r = malloc(sizeof *r);
    if (!r) return;
    double y = 0;
    int g = -1;
    if (rig_read(rig, n, r)) {
        y = r->world[r->head].m[1][3];
        for (int k = 0; k < 2; k++)
            if (y > head_height[k][0] && y < head_height[k][1]) g = k;   // a NaN height is no gender's
    }
    Rig *old = NULL;
    if (g >= 0) {
        plat_mutex_lock(&fit_lock);
        if (kept[g] && rig_same(kept[g], r)) {
            g = -1;
        } else {
            old = kept[g];
            __atomic_store_n(&kept[g], r, __ATOMIC_RELEASE);
            kept_gen++;
            __atomic_store_n(&creator_was_up, 0, __ATOMIC_RELEASE);
            r = NULL;
        }
        plat_mutex_unlock(&fit_lock);
    }
    free(old);
    free(r);
    if (g >= 0) rt_log("avatar hair: %s skeleton kept (%d bones, head joint at %.3f m)", g ? "female" : "male", n, y);
}

// ---- the hairstyle on show

// The hairstyle on show: the one under the grid's cursor while the grid has the focus (the creator previews it), else the
// worn one.
static uint32_t shown_row(uint64_t ui, uint32_t face) {
    uint64_t grid = LD64(ui + CREATOR_UI_GRID);
    if (grid && LD16(ui + CREATOR_UI_TAB) == CREATOR_TAB_HAIR && LD32(ui + CREATOR_UI_CATEGORY) == 0 && LD32(ui + CREATOR_UI_FOCUS) == 1) {
        uint64_t b = LD64(grid + GRID_ITEMS), e = LD64(grid + GRID_ITEMS + 8);
        uint32_t i = LD32(grid + GRID_CURSOR);
        if (b && e > b && i < (e - b) / ITEM_BYTES) return LD32(b + ITEM_BYTES * (uint64_t)i + 4);
    }
    return worn(ui, face);
}

void avatar_hair_tick(uint64_t ui) {
    static uint32_t face_was = ~0u, row_was = ~0u, gen;
    static int cross;
    __atomic_store_n(&creator_was_up, 1, __ATOMIC_RELEASE);
    // the game's own lists and no kept row: the game shows its hairstyles as it does without these hooks, and the fit (all that reads avatar_hair_fit_word)
    // has nothing to do; anything that also changes a face's own hairstyles has to come before this
    if (!all_rows && !kept_row) return;
    if (__atomic_exchange_n(&fit_closed, 0, __ATOMIC_ACQ_REL)) face_was = row_was = ~0u, cross = 0;
    uint32_t face = LD32(ui + CREATOR_UI_FACE), row = face < FACES ? shown_row(ui, face) : 0;
    if (face == face_was && row == row_was) return;
    if (face != face_was) cross = 0;
    if (face < FACES && row_gender(row) == !face_gender(face)) cross = 1;
    face_was = face, row_was = row, gen++;
    __atomic_store_n(&avatar_hair_fit_word, (uint64_t)gen << 32 | (cross ? AVATAR_HAIR_FIT_CROSS : 0u) | (uint64_t)(face & 0xffu) << 8 | (row & 0xffu),
                     __ATOMIC_RELEASE);
}

// ---- the decision per bone
//
// Kept per bone element, checked against everything it depends on: the element, its skin and table, the file's matrix
// (the game reuses a model's addresses for the next model), the hairstyle on show and the kept skeletons.
typedef struct { uint64_t elem, skin, tbl, word; uint32_t rig_gen; uint8_t replace; float orig[16], fix[16]; } BoneFit;
#define BONE_CACHE 4096
static BoneFit bone_fit[BONE_CACHE];

// What a skin's bone table says, once per skin: a hair (DJ_hair bones and no FC_face bone; a hair with bangs lists a few
// other FC_ bones), cut for the other gender (the hairstyle on show is, or its head joint or most of its hair bones sit
// FAR_MIN to FAR_MAX off the wearer's), and its head joint's element (0 for none).
typedef struct { int hair, cross; uint64_t head; } SkinFacts;

// A bone table's fingerprint: every bone's name offset and bind translation, to the table's end as skin_facts reads it.
static uint32_t table_print(uint64_t tbl) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < HAIR_MAX_BONES; k++) {
        uint64_t el = tbl + BONE_BYTES * (uint64_t)k;
        uint32_t off = LD32(el);
        if (!off || off > BONE_NAME_MAX) break;
        h = (h ^ off) * 16777619u;
        for (int q = 12; q < 15; q++) h = (h ^ LD32(el + BONE_BIND + 4u * (unsigned)q)) * 16777619u;
    }
    return h;
}

static SkinFacts skin_facts(uint64_t tbl, const Rig *wr, int row_cross) {
    SkinFacts f = {0, 0, 0};
    int face = 0, matched = 0, far_n = 0, head_far = 0;
    uint32_t head = name_hash(HEAD_JOINT);
    for (int k = 0; k < HAIR_MAX_BONES; k++) {
        uint64_t el = tbl + BONE_BYTES * (uint64_t)k;
        uint32_t off = LD32(el);
        if (!off || off > BONE_NAME_MAX) break;
        char nm[NAME_CHARS + 1];
        uint32_t h = read_name(tbl + off, nm);
        int is_head = h == head, strand = !strncmp(nm, HAIR_BONE, strlen(HAIR_BONE));
        f.hair |= strand;
        face |= !strncmp(nm, FACE_BONE, strlen(FACE_BONE));
        if (is_head) f.head = el;
        if (!is_head && !strand) continue;
        for (int i = 0; i < wr->n; i++) {
            if (wr->name[i] != h) continue;
            double d = fabs(m4_inv(m4_from_mem(el + BONE_BIND)).m[1][3] - wr->world[i].m[1][3]);
            matched++;
            if (d > FAR_MIN && d < FAR_MAX) far_n++, head_far |= is_head;
            break;
        }
    }
    f.hair &= !face;
    // One far bone is not enough: a long ponytail's own tail bones can sit further off in a hair made for this head.
    f.cross = f.hair && (row_cross || head_far || (matched && 2 * far_n > matched));
    return f;
}

// The fitted inverse bind of one bone of a hair cut for the other gender, from the file's (og). 0 when it is left alone.
static int fit_bone(uint64_t tbl, uint64_t elem, uint64_t head_el, const Rig *wr, int female, uint32_t row, M4 og, M4 *out) {
    char nm[NAME_CHARS + 1];
    uint32_t h = read_name(tbl + LD32(elem), nm);
    M4 fx = og;
    int w = -1;
    for (int i = 0; i < wr->n && w < 0; i++)
        if (wr->name[i] == h) w = i;
    if (w >= 0) fx = m4_inv(wr->world[w]);
    else if (head_el) {   // the wearer's head joint = d * the hair's head joint; the bone moves with it
        M4 d = m4_mul(wr->world[wr->head], m4_from_mem(head_el + BONE_BIND));
        fx = m4_mul(og, m4_inv(d));
    } else return 0;
    int cap = h == name_hash(HEAD_JOINT), strand = !strncmp(nm, HAIR_BONE, strlen(HAIR_BONE)), tuned = 0;
    if (cap || strand) {
        double hj[3] = {wr->world[wr->head].m[0][3], wr->world[wr->head].m[1][3], wr->world[wr->head].m[2][3]};
        const FitTune *t = female ? NULL : cap ? &tune_cap : nm[strlen(HAIR_BONE)] == 'S' ? &tune_side : NULL;
        if (t) fx = m4_mul(fx, m4_about(t->scale, 0.0, hj, 0.0, t->up, t->forward)), tuned = 1;
        for (size_t i = 0; female && i < sizeof male_on_female / sizeof *male_on_female; i++)
            if (male_on_female[i].row == row) {
                const HairFit *v = &male_on_female[i];
                double hc[3] = {hj[0], hj[1] + HEAD_CENTER_UP, hj[2]};
                fx = m4_mul(fx, m4_about(1.0 + v->scale, v->tilt, hc, v->x, v->y, v->z)), tuned = 1;
            }
    }
    double dev = 0;
    for (int a = 0; a < 3; a++) for (int b = 0; b < 4; b++) dev = fmax(dev, fabs(fx.m[a][b] - og.m[a][b]));
    if (!(dev > FIT_MIN_CHANGE || tuned) || dev >= FIT_MAX_CHANGE) return 0;
    *out = fx;
    return 1;
}

// One bone of a skin through the fit: the decision kept per bone (bone_fit) for the word w it was made under, a wearer
// of gender female, the hairstyle row (for the single hairstyles' fits) and row_cross (the hairstyle is known to be cut
// for the other gender). 1 when the bone takes the fitted bind, in m.
static int fit_one_bone(__uint128_t m[4], uint64_t skin, uint64_t elem, uint64_t w, int female, uint32_t row, int row_cross) {
    float now[16];
    memcpy(now, m, sizeof now);
    uint64_t tbl = LD64(skin + SKIN_BONES);
    BoneFit *e = &bone_fit[(elem / 8) % BONE_CACHE];
    plat_mutex_lock(&fit_lock);
    const Rig *wr = kept[female];
    if (!wr || !tbl) {
        plat_mutex_unlock(&fit_lock);
        return 0;
    }
    if (e->elem != elem || e->skin != skin || e->tbl != tbl || e->word != w || e->rig_gen != kept_gen || memcmp(e->orig, now, sizeof now)) {
        e->elem = elem, e->skin = skin, e->tbl = tbl, e->word = w, e->rig_gen = kept_gen, e->replace = 0;
        memcpy(e->orig, now, sizeof now);
        // the bones of one skin come one after another: its facts are worked out once, and again for another model loaded
        // at the same addresses (its bone table's print differs)
        static __thread struct { uint64_t skin, tbl, word; uint32_t rig_gen, print; SkinFacts f; } last;
        uint32_t print = table_print(tbl);
        if (last.skin != skin || last.tbl != tbl || last.word != w || last.rig_gen != kept_gen || last.print != print) {
            last.skin = skin, last.tbl = tbl, last.word = w, last.rig_gen = kept_gen, last.print = print;
            last.f = skin_facts(tbl, wr, row_cross);
        }
        M4 fx;
        if (last.f.cross && fit_bone(tbl, elem, last.f.head, wr, female, row, m4_from_floats(now), &fx)) {
            for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) e->fix[4 * j + i] = (float)fx.m[i][j];
            e->replace = 1;
        }
    }
    int replace = e->replace;
    if (replace) memcpy(m, e->fix, sizeof e->fix);
    plat_mutex_unlock(&fit_lock);
    return replace;
}

// ---- the field: the player's own avatar
//
// The game builds the player's avatar in the field from its avatar record, which the game data object keeps
// GD_PLAYER_RECORD bytes in (docs/character-creator-beards.md, "The field"). The record names the base face and the worn
// hairstyle by rows of RSC_PcList, the table of head and hair model files, so the gender of each is the range its row
// is in. While the worn hairstyle is the other gender's, the hair of the player's own model is fitted as the creator
// fits it; every other model, and the player's while it wears a hairstyle of its own gender, keeps the game's bind.
//
// Which model is the player's: the model controller's facial-hair loop (avatar_hair_field_ctl, the game's thread) asks
// runtime/player_model.c about an avatar controller that may be the record's wearer, and the answer is kept in a short list of
// controllers. A cutscene builds a copy of the avatar that has no holder record (not known to player_model.c), and the
// equipment screen a preview of the player or of a party member; they are kept as copies, and their hair is fitted when it
// is a file met on the player's model (own_hair). A copy is kept as the player's model once player_model.c knows it: the
// present asks again about the kept copies (avatar_hair_present). The palette builder (another thread) then decides
// once per skin whether one of these models holds it, so a bone costs a lookup, and only the first bone of a new skin
// reads the controllers.
#define RECORD_HAIR 0x46        // u16: the worn hairstyle's row of RSC_PcList (ITM_AvatarHairList's ResourceID)
// A controller holds its model's parts as CTL_PARTS 16-byte entries from CTL_PART; a part points to its unit at PART_UNIT,
// which holds the skin the palette builder serves at UNIT_SKIN. A part is 0x180 bytes and the parts of the models of a
// scene stand side by side, so what follows a part is another part, often another model's: only the part itself is read.
#define CTL_PART 0x190
#define CTL_PARTS 7
#define PART_UNIT 0xb0
#define UNIT_SKIN 0x3e0
#define FIELD_CTLS 8            // controllers kept; a place is taken back from a gone controller first (avatar_hair_field_ctl)
#define SKIN_SETS 256           // skins whose answer is kept: SKIN_WAYS per set of the address's hash, the least recently served replaced
#define SKIN_WAYS 4
// A hair skin that no kept controller held is asked again, SKIN_RECHECK ticks after it was first met and then after gaps
// that double (30, 60, 120, ... 3840 ticks after it was first met), the last gap cut short so that the last ask falls on
// the SKIN_GIVE_UP tick: the palette builder serves a skin before the game puts it in its part, after a map jump by
// several seconds. After that ask, and for skins that are no hair, the answer stands until the kept controllers change.
#define SKIN_RECHECK 30
#define SKIN_GIVE_UP 7200

// The base faces and the creator's hairstyles as rows of RSC_PcList, by gender: the faces are rows 58 to 64 (male) and
// 65 to 71 (female); the creator's hairstyles (ITM_AvatarHairList's ResourceID) 72 to 207 and 360 to 365 (male), 212 to
// 347 and 366 to 375 (female). The story characters' hairs (rows 20 to 56) are no gender's here.
static const RowRun male_res[] = {{72, 207}, {360, 365}};
static const RowRun female_res[] = {{212, 347}, {366, 375}};
static int hair_res_gender(uint32_t res) {
    if (in_runs(male_res, sizeof male_res / sizeof *male_res, res)) return 0;
    if (in_runs(female_res, sizeof female_res / sizeof *female_res, res)) return 1;
    return -1;
}
static int face_res_gender(uint32_t res) { return res >= 58 && res <= 64 ? 0 : res >= 65 && res <= 71 ? 1 : -1; }

// female: the wearer's gender (the record's face). avatar: the controller's avatar flags, to see that it still is that model.
// kept, due: for a copy, the tick it was kept at and the age at which the present asks about it next (COPY_DONE: never)
typedef struct { uint64_t ctl; uint64_t seq; int female, copy; uint32_t avatar; uint64_t kept, due; } FieldCtl;
#define COPY_DONE UINT64_MAX
static PlatMutex field_lock = PLAT_MUTEX_INIT;
static FieldCtl field_ctls[FIELD_CTLS];   // under field_lock
static uint64_t field_seq;                // under field_lock
// What the palette builder reads without the lock: 0 while the player's record wears no hairstyle of the other gender or
// no controller is kept, else a generation bumped at every change of field_ctls; and the worn hairstyle's row.
uint32_t avatar_hair_field_gen;
static uint32_t field_res;
static uint32_t field_ticket;   // under field_lock: the last generation handed out; it only goes up, so no generation comes twice
static uint32_t copies_kept;    // how many kept controllers are copies (written under field_lock, read without it by avatar_hair_present)
static uint32_t places_kept;    // how many of the FIELD_CTLS places are taken (same locking)

// answer: SKIN_*; first, at, used: ticks (first met, last decided, last served). used is stamped on a hit under the shared
// lock (atomically) and is what the table evicts by.
typedef struct { uint64_t skin, tbl, first, at, used; uint32_t gen, rig_gen; int8_t answer; } SkinOwner;   // rig_gen: kept_gen
enum { SKIN_NO_HAIR = -2, SKIN_OTHERS = -1, SKIN_MALE = 0, SKIN_FEMALE = 1 };
static SkinOwner skin_owner[SKIN_SETS][SKIN_WAYS];   // under fit_lock (shared to read; used is atomic)
// The files of the player's own hair, as the prints of the bone tables (table_print) of the hair skins found on the
// player's model, each with the hairstyle's row the record named then. A copy of the avatar wears the same files, so its
// hair is told from any other model's by them. The oldest is replaced.
#define OWN_HAIRS 8
static struct { uint32_t res, print; } own_hair[OWN_HAIRS];   // under fit_lock
static unsigned own_hairs;

// XCX_HAIR_TRACE: what the field's hooks did, logged every 600 ticks (one thread at a time logs: the counts are a guide).
static struct { uint32_t binds, field_binds, ctls, questions, misses, decisions, reads, players, fitted; } tr;
static int trace_on(void) {
    static int v = -1;
    if (!TEST_HOOKS_ON()) return 0;
    if (v < 0) v = test_key_set("XCX_HAIR_TRACE");
    return v;
}
static void tr_count(uint32_t *c, uint32_t n) { __atomic_fetch_add(c, n, __ATOMIC_RELAXED); }

static void field_bump(void) {   // under field_lock: a new generation, never 0 and never one handed out before
    uint32_t g = ++field_ticket;
    if (!g) g = ++field_ticket;
    __atomic_store_n(&avatar_hair_field_gen, g, __ATOMIC_RELEASE);
}

static void field_count_copies(void) {   // under field_lock, after any change of field_ctls (copies_kept and places_kept)
    uint32_t n = 0, taken = 0;
    for (int i = 0; i < FIELD_CTLS; i++) n += field_ctls[i].ctl && field_ctls[i].copy, taken += field_ctls[i].ctl != 0;
    __atomic_store_n(&copies_kept, n, __ATOMIC_RELAXED);
    __atomic_store_n(&places_kept, taken, __ATOMIC_RELAXED);
}

// Forgets every controller and switches the field's fit off (generation 0): the record's hairstyle changed, so the decisions
// per skin are made again. The next generation is a new one, so an answer kept before the clear cannot match it.
static void field_clear(void) {
    plat_mutex_lock(&field_lock);
    memset(field_ctls, 0, sizeof field_ctls);
    __atomic_store_n(&avatar_hair_field_gen, 0, __ATOMIC_RELEASE);
    field_count_copies();
    plat_mutex_unlock(&field_lock);
}

// The gender of the hairstyle the player's record wears while it is the other gender's than the record's face, else -1.
// The record is read at most once every FIELD_READ_GAP ticks; the game's thread only.
static int field_cross_gender(void) {
    static uint64_t read_at;   // frame_step_ticks() + 1 of the last read, 0 before any
    static int cross = -1;
    static uint32_t res_was;
    uint64_t now = frame_step_ticks();
    if (read_at && now + 1 - read_at < FIELD_READ_GAP) return cross;
    read_at = now + 1;
    uint64_t gd = LD64(MAIN_BASE + GAME_DATA);
    uint32_t face = gd ? LD16(gd + GD_PLAYER_RECORD + RECORD_FACE) : 0, res = gd ? LD16(gd + GD_PLAYER_RECORD + RECORD_HAIR) : 0;
    int hg = hair_res_gender(res), fg = face_res_gender(face), was = cross;
    cross = hg >= 0 && fg >= 0 && hg != fg ? hg : -1;
    if (cross != was || res != res_was) {
        if (trace_on() || cross >= 0)
            rt_log("avatar hair: the player's record wears hair %u (%s) on face %u (%s)%s", res, hg < 0 ? "no creator hairstyle" : hg ? "female" : "male",
                   face, fg < 0 ? "no base face" : fg ? "female" : "male", cross >= 0 ? ": the field fits it" : "");
        if (res != res_was || cross < 0) field_clear();
        res_was = res;
        __atomic_store_n(&field_res, cross >= 0 ? res : 0, __ATOMIC_RELAXED);
    }
    return cross;
}

// Whether the controller ctl still reads with the avatar flags avatar: its pages are mapped and its flags say so. The game frees
// the player's model at every map jump and builds a new one, and a freed controller's pages unmap or its flags change.
static int ctl_alive(uint64_t ctl, uint32_t avatar) {
    uint32_t flags;
    return mem_alias_read(ctl + CTL_FLAGS, &flags, sizeof flags) && (flags & AVATAR_MASK) == avatar;
}

// The skin of the controller's part k, 0 for none.
static uint64_t part_skin(uint64_t ctl, int k) {
    uint64_t part, unit, skin;
    if (!mem_alias_read(ctl + CTL_PART + 0x10u * (unsigned)k, &part, sizeof part) || !part || (part & 7)) return 0;
    if (!mem_alias_read(part + PART_UNIT, &unit, sizeof unit) || !unit || (unit & 7)) return 0;
    return mem_alias_read(unit + UNIT_SKIN, &skin, sizeof skin) ? skin : 0;
}

// How many skins the controller ctl holds in its parts: -1 when it is not alive.
static int ctl_skins(uint64_t ctl, uint32_t avatar) {
    int skins = 0;
    if (!ctl_alive(ctl, avatar)) return -1;
    for (int k = 0; k < CTL_PARTS; k++) skins += part_skin(ctl, k) != 0;
    return skins;
}

// Gives the place of the kept controller ctl back (a new generation, so what was decided for its skins is decided again).
static void field_forget(uint64_t ctl) {
    plat_mutex_lock(&field_lock);
    for (int i = 0; i < FIELD_CTLS; i++)
        if (field_ctls[i].ctl == ctl) {
            rt_log("avatar hair: the %s %#llx is gone, its place is free", field_ctls[i].copy ? "copy" : "model", (unsigned long long)ctl);
            memset(&field_ctls[i], 0, sizeof field_ctls[i]);
            field_bump();
        }
    field_count_copies();
    plat_mutex_unlock(&field_lock);
}

static void field_trace(void);

// Asks again about the kept copies from the present, at most every FIELD_READ_GAP ticks: a model whose holder record is
// not written yet is a copy for a while, and its own facial-hair loop runs only a few times per model load, so no loop
// may be left to ask. A yes makes it the player's model. Each question is a look (player_model.c), and a cutscene's
// copy is never found, so a copy is asked on a skin's schedule: SKIN_RECHECK ticks after it was kept, then after gaps
// that double, the last on the SKIN_GIVE_UP tick, and no more after that. While no copy is kept (the usual case) this
// is one load. Called from the present (boot.c rt_frame_presented), never from the palette builder's thread;
// player_model_is_players is safe on any thread.
void avatar_hair_present(void) {
    if (trace_on()) field_trace();
    static uint64_t asked_at;   // frame_step_ticks() + 1 of the last round of questions, 0 before any (the present's thread only)
    if (!__atomic_load_n(&copies_kept, __ATOMIC_RELAXED)) return;
    uint64_t now = frame_step_ticks();
    if (asked_at && now + 1 - asked_at < FIELD_READ_GAP) return;
    asked_at = now + 1;
    if (!fit_on()) return;
    struct { uint64_t ctl; uint32_t avatar; int ask; } copies[FIELD_CTLS];
    int n = 0;
    plat_mutex_lock(&field_lock);
    for (int i = 0; i < FIELD_CTLS; i++)
        if (field_ctls[i].ctl && field_ctls[i].copy) {
            int ask = field_ctls[i].due != COPY_DONE && now - field_ctls[i].kept >= field_ctls[i].due;
            if (ask)   // the next ask: the gap doubles, and the last one falls on the give-up tick
                field_ctls[i].due = field_ctls[i].due >= SKIN_GIVE_UP ? COPY_DONE
                                  : field_ctls[i].due * 2 < SKIN_GIVE_UP ? field_ctls[i].due * 2 : SKIN_GIVE_UP;
            copies[n].ctl = field_ctls[i].ctl, copies[n].avatar = field_ctls[i].avatar, copies[n++].ask = ask;
        }
    plat_mutex_unlock(&field_lock);
    for (int k = 0; k < n; k++) {
        if (!ctl_alive(copies[k].ctl, copies[k].avatar)) {   // a copy the game freed: no question makes it the player's model
            field_forget(copies[k].ctl);
            continue;
        }
        if (!copies[k].ask) continue;
        if (trace_on()) tr_count(&tr.questions, 1);
        if (player_model_is_players(copies[k].ctl) != PLAYER_MODEL_YES) {
            if (trace_on()) rt_log("avatar hair: the copy %#llx is still not known as the player's", (unsigned long long)copies[k].ctl);
            continue;
        }
        plat_mutex_lock(&field_lock);
        for (int i = 0; i < FIELD_CTLS; i++)
            if (field_ctls[i].ctl == copies[k].ctl && field_ctls[i].copy) {
                field_ctls[i].copy = 0;
                field_ctls[i].seq = ++field_seq;
                field_bump();
                if (trace_on()) rt_log("avatar hair: controller %#llx is the player's model after all", (unsigned long long)copies[k].ctl);
            }
        field_count_copies();
        plat_mutex_unlock(&field_lock);
    }
}

// What a kept controller held when the places were last looked at: its skin count (ctl_skins), PROBE_NONE for a controller
// not looked at.
enum { PROBE_NONE = -2 };
typedef struct { uint64_t ctl; int skins; } Probe;

// Looks at every kept controller but skip, outside the lock (the reads go to game memory): it is done only when every place is
// taken and another controller wants one. Returns how many it looked at.
static int field_probe(Probe pr[FIELD_CTLS], uint64_t skip) {
    struct { uint64_t ctl; uint32_t avatar; } at[FIELD_CTLS];
    int n = 0;
    plat_mutex_lock(&field_lock);
    for (int i = 0; i < FIELD_CTLS; i++)
        if (field_ctls[i].ctl && field_ctls[i].ctl != skip) at[n].ctl = field_ctls[i].ctl, at[n++].avatar = field_ctls[i].avatar;
    plat_mutex_unlock(&field_lock);
    for (int i = 0; i < n; i++) pr[i] = (Probe){at[i].ctl, ctl_skins(at[i].ctl, at[i].avatar)};
    return n;
}

static int probe_skins(const Probe *pr, int n, uint64_t ctl) {
    for (int i = 0; i < n; i++)
        if (pr[i].ctl == ctl) return pr[i].skins;
    return PROBE_NONE;
}

// The place a new controller takes, under field_lock: a free one, else the one whose loss costs least: a controller seen to
// hold no skin (nothing to fit now), then the oldest copy, then the oldest controller. The player's own model is not long
// lived (the game builds it again at every map jump), so no place is kept for it by age, but a copy is a model whose holder
// record is not written yet and may be the player's, and a controller that holds hair is worth more than one that holds none.
static int field_victim(const Probe *pr, int n) {
    int at = -1, at_rank = 0;
    for (int i = 0; i < FIELD_CTLS; i++) {
        if (!field_ctls[i].ctl) return i;
        int rank = probe_skins(pr, n, field_ctls[i].ctl) == 0 ? 0 : field_ctls[i].copy ? 1 : 2;
        if (at < 0 || rank < at_rank || (rank == at_rank && field_ctls[i].seq < field_ctls[at].seq)) at = i, at_rank = rank;
    }
    return at;
}

void avatar_hair_field_ctl(uint64_t ctl) {
    // Not gated on the creator: the creator's own fit runs while it is up, and field_ibind leaves the field's fit off for as
    // long (creator_ui), so a model the game rebuilds in that window (a creator opened from the field) is kept here and
    // fitted as soon as the creator has closed, without waiting for another loop.
    if (!ctl || !fit_on()) return;
    int hg = field_cross_gender();
    if (hg < 0) return;
    if (trace_on()) tr_count(&tr.ctls, 1);
    // The player's controller reads AVATAR_MALE with a female body too, so the flags do not give the wearer's gender: it is
    // the record's face's, the one the hair is not. AVATAR_FEMALE is asked about only while the wearer is female.
    uint32_t avatar = LD32(ctl + CTL_FLAGS) & AVATAR_MASK;
    int g = !hg, ask = avatar == AVATAR_MALE || (avatar == AVATAR_FEMALE && g);
    int answer = ask ? player_model_is_players(ctl) : PLAYER_MODEL_NO;
    if (trace_on() && ask) tr_count(&tr.questions, 1);
    // With every place taken, what the places hold decides which one this controller gets (the game frees the player's model
    // at every map jump and nothing else clears a place, so most of the eight are gone controllers after a few jumps).
    Probe pr[FIELD_CTLS];
    int np = answer != PLAYER_MODEL_NO && __atomic_load_n(&places_kept, __ATOMIC_RELAXED) >= FIELD_CTLS ? field_probe(pr, ctl) : 0;
    plat_mutex_lock(&field_lock);
    int at = -1;
    for (int i = 0; i < FIELD_CTLS; i++)
        if (field_ctls[i].ctl == ctl) at = i;
    int copy = answer != PLAYER_MODEL_YES;   // of the answers that keep it: not known, or the equipment screen's preview
    if (answer == PLAYER_MODEL_NO) {
        // A kept controller that is no longer the player's avatar (the game built another model at its address) is dropped.
        if (at >= 0) {
            memset(&field_ctls[at], 0, sizeof field_ctls[at]);
            field_bump();
        }
    } else if (at < 0 || field_ctls[at].female != g || field_ctls[at].avatar != avatar || field_ctls[at].copy != copy) {
        if (at < 0) {
            int gone = 0, taken = 0;
            for (int i = 0; i < FIELD_CTLS; i++) {
                if (!field_ctls[i].ctl) continue;
                taken++;
                if (trace_on() && np)
                    rt_log("avatar hair: place %d: %#llx seq %llu %s, %d skins held", i, (unsigned long long)field_ctls[i].ctl,
                           (unsigned long long)field_ctls[i].seq, field_ctls[i].copy ? "copy" : "model", probe_skins(pr, np, field_ctls[i].ctl));
                if (probe_skins(pr, np, field_ctls[i].ctl) == -1) {   // the game freed it: its place is free again
                    memset(&field_ctls[i], 0, sizeof field_ctls[i]);
                    gone++;
                }
            }
            if (gone) rt_log("avatar hair: %d of the %d kept controllers are gone, their places are free", gone, taken);
            at = field_victim(pr, np);
            if (field_ctls[at].ctl)   // every place is still taken
                rt_log("avatar hair: %d controllers are kept, the %s %#llx is dropped for %#llx", FIELD_CTLS, field_ctls[at].copy ? "copy" : "model",
                       (unsigned long long)field_ctls[at].ctl, (unsigned long long)ctl);
        }
        field_ctls[at] = (FieldCtl){ctl, ++field_seq, g, copy, avatar, frame_step_ticks(), SKIN_RECHECK};
        field_bump();
        if (trace_on())
            rt_log("avatar hair: controller %#llx (%s) kept as the player's %s", (unsigned long long)ctl, g ? "female" : "male", copy ? "copy" : "model");
    }
    field_count_copies();
    plat_mutex_unlock(&field_lock);
}

// Whether the controller ctl, its avatar flags still avatar, holds skin. Every read goes through mem_alias_read, which
// holds the memory lock and reads only mapped pages: the controller may have been freed, and the palette builder's thread
// must not read a page the game is unmapping.
static int ctl_holds(uint64_t ctl, uint32_t avatar, uint64_t skin) {
    if (trace_on()) tr_count(&tr.reads, 1);
    if (!ctl_alive(ctl, avatar)) return 0;
    for (int k = 0; k < CTL_PARTS; k++)
        if (part_skin(ctl, k) == skin) return 1;
    return 0;
}

// A bone table of a hair: DJ_hair bones and no FC_face bone (skin_facts' test, without a wearer).
static int table_is_hair(uint64_t tbl) {
    int hair = 0;
    for (int k = 0; k < HAIR_MAX_BONES; k++) {
        uint64_t el = tbl + BONE_BYTES * (uint64_t)k;
        uint32_t off = LD32(el);
        if (!off || off > BONE_NAME_MAX) break;
        char nm[NAME_CHARS + 1];
        read_name(tbl + off, nm);
        if (!strncmp(nm, FACE_BONE, strlen(FACE_BONE))) return 0;
        hair |= !strncmp(nm, HAIR_BONE, strlen(HAIR_BONE));
    }
    return hair;
}

// Under fit_lock: whether a hair with this bone table print was found on the player's model wearing the hairstyle res.
static int own_hair_known(uint32_t res, uint32_t print) {
    for (int i = 0; i < OWN_HAIRS; i++)
        if (own_hair[i].res == res && own_hair[i].print == print) return res != 0;
    return 0;
}

// Which kept controller's model the skin (bone table tbl) belongs to: SKIN_MALE or SKIN_FEMALE (the wearer's gender) for
// a hair of the other gender on the player's model or on a copy of it, SKIN_OTHERS for another hair, SKIN_NO_HAIR.
//
// The model's clothes list the skeleton's hair bones too, so a skin counts as such a hair only when its bones sit where
// the other gender's do (skin_facts without a hairstyle word), and only for the model whose own part holds it: a companion
// beside the player may be an avatar of the other gender, whose hair and clothes look the same to skin_facts. A copy is a
// model player_model.c does not know (a cutscene's copy of the avatar, or another avatar whose holder was not found) or
// the equipment screen's preview. Its hair is the player's when it is a file found on the player's model (own_hair); else
// it is SKIN_OTHERS, which is asked again.
static int skin_decide(uint64_t skin, uint64_t tbl) {
    if (!table_is_hair(tbl)) return SKIN_NO_HAIR;
    FieldCtl ctls[FIELD_CTLS];
    plat_mutex_lock(&field_lock);
    memcpy(ctls, field_ctls, sizeof ctls);
    plat_mutex_unlock(&field_lock);
    int g = -1;
    for (int i = 0; i < FIELD_CTLS && g < 0; i++)
        if (ctls[i].ctl) g = ctls[i].female;   // every kept controller has the record's gender
    // the skeleton is read under fit_lock: avatar_hair_pose frees the one it replaces under the same lock
    plat_mutex_lock(&fit_lock);
    const Rig *wr = g >= 0 ? kept[g] : NULL;
    int cross = wr && skin_facts(tbl, wr, 0).cross;
    plat_mutex_unlock(&fit_lock);
    if (!cross) return SKIN_NO_HAIR;
    if (trace_on()) tr_count(&tr.decisions, 1);
    uint32_t res = __atomic_load_n(&field_res, __ATOMIC_RELAXED), print = table_print(tbl);
    for (int i = 0; i < FIELD_CTLS; i++)
        if (ctls[i].ctl && ctls[i].copy && ctl_holds(ctls[i].ctl, ctls[i].avatar, skin)) {
            plat_mutex_lock(&fit_lock);
            int own = own_hair_known(res, print);
            plat_mutex_unlock(&fit_lock);
            if (trace_on()) rt_log("avatar hair: skin %#llx is the hair of a copy, %s", (unsigned long long)skin, own ? "the player's" : "not known as the player's");
            return own ? g : SKIN_OTHERS;
        }
    int held = 0;
    for (int i = 0; i < FIELD_CTLS && !held; i++)   // the copies were looked at above
        held = ctls[i].ctl && !ctls[i].copy && ctl_holds(ctls[i].ctl, ctls[i].avatar, skin);
    if (!held) return SKIN_OTHERS;
    plat_mutex_lock(&fit_lock);
    if (!own_hair_known(res, print)) {
        own_hair[own_hairs % OWN_HAIRS].res = res;
        own_hair[own_hairs++ % OWN_HAIRS].print = print;
    }
    plat_mutex_unlock(&fit_lock);
    if (trace_on()) {
        tr_count(&tr.players, 1);
        rt_log("avatar hair: skin %#llx is the hair of the player's model", (unsigned long long)skin);
    }
    return g;
}

// The answer for the skin, kept per skin for the generation gen of the kept controllers.
static int skin_players(uint64_t skin, uint64_t tbl, uint32_t gen) {
    SkinOwner *set = skin_owner[(uint32_t)((skin >> 4) * 0x9e3779b1u) >> 24];   // 8 bits of the hash: SKIN_SETS sets
    uint64_t now = frame_step_ticks();
    int answer = SKIN_OTHERS, hit = 0;
    plat_mutex_lock_shared(&fit_lock);
    // The answer depends on the wearer's skeleton too (SKIN_NO_HAIR while none is kept, or when its head sits where the hair's
    // does), and avatar_hair_pose swaps it in a session that never opens the creator: an answer is kept for one kept_gen.
    uint32_t rig_gen = kept_gen;   // every bone of every skinned model comes here: the threads read side by side
    for (int i = 0; i < SKIN_WAYS && !hit; i++) {
        SkinOwner *o = &set[i];
        uint64_t age = o->at - o->first, gap = age > SKIN_RECHECK ? age : SKIN_RECHECK;
        if (age < SKIN_GIVE_UP && gap > SKIN_GIVE_UP - age) gap = SKIN_GIVE_UP - age;   // the last ask falls on the give-up tick
        hit = o->skin == skin && o->tbl == tbl && o->gen == gen && o->rig_gen == rig_gen &&
              (o->answer != SKIN_OTHERS || age >= SKIN_GIVE_UP || now - o->at < gap);
        answer = o->answer;
        if (hit && __atomic_load_n(&o->used, __ATOMIC_RELAXED) != now) __atomic_store_n(&o->used, now, __ATOMIC_RELAXED);
    }
    plat_mutex_unlock_shared(&fit_lock);
    if (hit) return answer;
    if (trace_on()) tr_count(&tr.misses, 1);
    answer = skin_decide(skin, tbl);   // outside the lock: it reads the controllers
    plat_mutex_lock(&fit_lock);
    int at = 0;
    for (int i = 0; i < SKIN_WAYS; i++) {
        if (set[i].skin == skin) {
            at = i;
            break;
        }
        if (set[i].used < set[at].used) at = i;
    }
    uint64_t first = set[at].skin == skin && set[at].tbl == tbl && set[at].gen == gen && set[at].rig_gen == rig_gen ? set[at].first : now;
    set[at] = (SkinOwner){skin, tbl, first, now, now, gen, rig_gen, (int8_t)answer};   // the kept_gen from before the decision: a swap meanwhile makes it stale
    plat_mutex_unlock(&fit_lock);
    return answer;
}

static void field_trace(void) {
    static uint64_t since;
    uint64_t now = frame_step_ticks(), s = __atomic_load_n(&since, __ATOMIC_RELAXED);
    if (now - s < 600 || !__atomic_compare_exchange_n(&since, &s, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    rt_log("avatar hair: in the last %llu ticks: %u bind calls with a fit on, %u in the field fit, %u facial-hair loops asked about, %u player-model "
           "questions, %u skin lookups that missed, %u skin decisions (%u controller reads), %u hair skins of the player's, %u bones fitted",
           (unsigned long long)(now - s), __atomic_exchange_n(&tr.binds, 0, __ATOMIC_RELAXED),
           __atomic_exchange_n(&tr.field_binds, 0, __ATOMIC_RELAXED), __atomic_exchange_n(&tr.ctls, 0, __ATOMIC_RELAXED),
           __atomic_exchange_n(&tr.questions, 0, __ATOMIC_RELAXED), __atomic_exchange_n(&tr.misses, 0, __ATOMIC_RELAXED),
           __atomic_exchange_n(&tr.decisions, 0, __ATOMIC_RELAXED),
           __atomic_exchange_n(&tr.reads, 0, __ATOMIC_RELAXED), __atomic_exchange_n(&tr.players, 0, __ATOMIC_RELAXED),
           __atomic_exchange_n(&tr.fitted, 0, __ATOMIC_RELAXED));
    PlayerModelCounts m = player_model_counts();   // what the holder search did in the same ticks
    rt_log("avatar hair: player model: %u questions, %u looks (%u us, %u pages), %u clashes, %u answered not known without a look, "
           "%u holder records kept (%u the player's), the farthest %u KiB from its controller",
           m.questions, m.looks, m.look_us, m.pages, m.clashes, m.unknowns, m.holders, m.players, m.far_kib);
}

// A bone of a skin in the field while the player's record wears a hairstyle of the other gender (gen: avatar_hair_field_gen).
static void field_ibind(__uint128_t m[4], uint64_t skin, uint64_t elem, uint32_t gen) {
    if (creator_ui()) return;
    uint64_t tbl = LD64(skin + SKIN_BONES);
    if (!tbl) return;
    int female = skin_players(skin, tbl, gen);
    if (female < 0) return;
    uint32_t res = __atomic_load_n(&field_res, __ATOMIC_RELAXED), row = 0;
    for (size_t i = 0; female && i < sizeof male_on_female / sizeof *male_on_female; i++)
        if (male_on_female[i].res == res) row = male_on_female[i].row;
    if (trace_on()) tr_count(&tr.field_binds, 1);
    // the field's words have bit 17 set, so a bone fitted in the creator is decided again here
    int fitted = fit_one_bone(m, skin, elem, (uint64_t)gen << 32 | 1u << 17 | 1u << 16 | (uint64_t)female << 8 | row, female, row, 0);
    if (trace_on()) tr_count(&tr.fitted, (uint32_t)fitted);
}

void avatar_hair_ibind(__uint128_t m[4], uint64_t skin, uint64_t elem) {
    if (trace_on()) tr_count(&tr.binds, 1);
    uint64_t w = __atomic_load_n(&avatar_hair_fit_word, __ATOMIC_ACQUIRE);
    if (FIT_CROSS(w) && !fit_word_close(w)) {   // the creator shows a hairstyle of the other gender for this face
        if (!fit_on()) return;
        uint32_t face = FIT_FACE(w), row = FIT_ROW(w);
        int female = face_gender(face);
        fit_one_bone(m, skin, elem, w, female, row, row_gender(row) == !female);
        return;
    }
    uint32_t gen = __atomic_load_n(&avatar_hair_field_gen, __ATOMIC_ACQUIRE);
    if (gen) field_ibind(m, skin, elem, gen);
}

// ---- the record loader: the feature, and the worn hairstyle with the feature off

// Three of the game's getters, called at the record loader's entry with every register kept and the callee's frames well below
// the caller's: a hairstyle row's ResourceID and its face (AvtChrID; x0 = the row handle for both), and the base face of the word UI_BASE holds (by value),
// which the loader itself asks to set the face it then finds the worn hairstyle for.
#define HAIR_RESOURCE_ID (MAIN_BASE + 0x5466b4)
#define HAIR_FACE (MAIN_BASE + 0x54674c)
#define BASE_FACE (MAIN_BASE + 0x5464a0)
#define UI_BASE 0x7cc
static uint32_t ask_game(Cpu *c, uint64_t getter, uint64_t arg) {
    uint64_t x[32], keep_sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    _Static_assert(sizeof x <= sizeof c->x && sizeof v == sizeof c->v, "the register file");
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    c->sp = (keep_sp - 0x400) & ~15ull;
    uint32_t got = (uint32_t)rt_call(c, getter, 1, arg);
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = keep_sp;
    c->nzcv = nzcv;
    return got;
}

static uint32_t resource_id(Cpu *c, uint32_t row) {
    static uint16_t known[TABLE_ROWS + 1];   // the table does not change while the game runs
    if (!known[row]) known[row] = (uint16_t)ask_game(c, HAIR_RESOURCE_ID, (uint64_t)(uintptr_t)&row);
    return known[row];
}

// The face whose list the game puts a row on, asked of its table (a mod may have changed it) with nothing kept, since the
// hook at the reader's entry answers for the kept row.
static uint32_t face_in_table(Cpu *c, uint32_t row) {
    uint32_t was = kept_row;
    kept_row = 0;
    uint32_t face = (uint16_t)ask_game(c, HAIR_FACE, (uint64_t)(uintptr_t)&row);
    kept_row = was;
    return face;
}

// The list builder main+0x7799b0 keeps the rows of the face it was last asked for, and builds them again only for another
// face. Its face word is set to no face when a face's rows change, so it builds them again.
#define UI_BUILT_FACE 0xbe0

// The feature is off: keeps the hairstyle a record wears on its face's list when the game's own list lacks it.
static void keep_worn(Cpu *c, uint64_t ui, uint64_t record) {
    uint32_t face = ask_game(c, BASE_FACE, LD32(ui + UI_BASE)), res = LD16(record + RECORD_HAIR);
    if (face >= FACES || !res || (kept_row && kept_face == face && resource_id(c, kept_row) == res)) return;
    uint32_t row = 0;
    for (uint32_t r = 1; r <= TABLE_ROWS; r++) {
        if (row_gender(r) < 0 || resource_id(c, r) != res) continue;
        if (face_in_table(c, r) == face) return;   // the game lists it
        if (!row) row = r;
    }
    if (!row) return;
    kept_row = row, kept_face = face;
    ST32(ui + UI_BUILT_FACE, ~0u);
    rt_log("avatar hair: face %u keeps the worn hairstyle, row %u, on its list", face, row);
}

// A creator opened: what the last one showed is forgotten, also when nothing noticed that it had closed.
static void creator_opened(void) {
    __atomic_store_n(&avatar_hair_fit_word, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&fit_closed, 1, __ATOMIC_RELEASE);
}

void avatar_hair_loaded(Cpu *c) {
    static uint64_t opened_ui;
    uint64_t ui = c->x[0];
    worn_known = 0;
    if (!ui) return;
    // the constructor's call: a new creator, also when its object is at the last one's address
    if (c->x[30] == AVATAR_HAIR_CREATOR_OPENS || ui != opened_ui) {
        opened_ui = ui;
        all_rows = mod_state_feature(AVATAR_HAIR_FEATURE, NULL, 0);
        kept_row = 0, kept_face = FACES;
        creator_opened();
    }
    if (!all_rows && c->x[1]) keep_worn(c, ui, c->x[1]);
}
