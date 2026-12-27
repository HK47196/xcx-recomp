// Collectopedia pictures for mods (docs/collectopedia-pictures.md): the game's sheet of the collectibles' pictures,
// grown with the mods' cells when the game opens it.
//
// ui/image/icon_collectionitem_img.wilay holds the collectibles' 80x80 pictures, one cell each. The Collectopedia's
// grid shows cell row - 1 for a row of ITM_CollectList, so a mod collectible's picture goes in cell row - 1. The item
// info window (the Collectopedia's detail pane, the item box) shows cell index - 1 of the picture table row
// (common.bdat, hash A8F92B3C) the item row's UI2 names; for a mod collectible with a picture here its reads answer
// row itself (region_collect_pane_ui2 / region_collect_pane_index, hooked by recomp/regions.py), so a mod never
// touches that table.
//
// A mod ships each picture as a BC7 DDS file of one cell with its mips, outside its RomFS (the game never reads it):
//   <mod>/collectopedia/items/<collectible name>.dds  (80x80, the row's name in its mod.json)
// Nothing is encoded here: the sheet's own blocks are kept as they are and the mods' blocks put beside them. The core
// (collect_sheet_parse / _dds / _grow) knows nothing of this sheet in particular: any sheet of whole-block BC7 cells.
//
// A sheet (.wilay): a LAHD header, the texture data at the next 4 KB page, then one 4 KB page that is all zero but for
// the 40-byte LBIM footer at its end (data size, alignment, width, height, depth, view, format, mips, version, 'LBIM').
// A small sheet has no page for the footer: it is the last 40 bytes of the data's own last page. A grown sheet always
// gets the page.
// Header word 9 (0x24) is the start of the texture section, right after the cell records; in it +0x1c is the distance
// from the section to the texture data and +0x20 the bytes from the texture data to the file's end: both must follow a
// grown header, or the game drops the texture without a word. The cell table at 0x1e8 is (count, 0, columns, rows, 1/columns, 1/rows, 0x2c) and a
// 0x1c-byte record per cell follows from 0x214 (1, 1, uv width, uv height, u0, v0, u16 w, h) with a half-texel inset.
#include "collect_sheets.h"
#include "nvn_tex.h"
#ifndef COLLECT_SHEETS_CORE_ONLY
#include "tex.h"
#else   // the core alone (tests/collect_sheets_check.c) without the Vulkan headers tex.h brings: its two copies
int nvn_deswizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src_storage, void *dst_linear,
                  size_t dst_pitch);
int nvn_swizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src_linear, size_t src_pitch,
                void *dst_storage);
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE 0x1000u
#define CELL_TABLE 0x1e8u
#define RECORDS 0x214u
#define REC 0x1cu
#define SECTION 0x28u
#define FMT_BC7 77
#define MAX_SIDE 16384u   // the tallest texture grown here
#define MAX_WIDTH 4096u   // the widest sheet taken (the game's are far narrower)

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static float rdf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static void wrf(uint8_t *p, float v) { memcpy(p, &v, 4); }

static nvn_texdesc desc_of(uint32_t w, uint32_t h, uint32_t mips) {
    nvn_texdesc t;
    memset(&t, 0, sizeof t);
    t.target = 1;
    t.format = FMT_BC7;
    t.width = w;
    t.height = h;
    t.depth = 1;
    t.levels = mips;
    return t;
}

uint32_t collect_sheet_whole_mips(const CollectSheetInfo *s) {
    uint32_t m = 0;
    while (m < s->mips && !(s->cw % (4u << m)) && !(s->ch % (4u << m))) m++;
    return m;
}

int collect_sheet_parse(const uint8_t *d, size_t n, CollectSheetInfo *s) {
    memset(s, 0, sizeof *s);
    if (n < 2 * PAGE || memcmp(d, "LAHD", 4) || memcmp(d + n - 4, "LBIM", 4)) return -1;
    const uint8_t *f = d + n - 40;
    s->size = rd32(f);
    s->align = rd32(f + 4);
    s->w = rd32(f + 8);
    s->h = rd32(f + 12);
    s->fmt = rd32(f + 24);
    s->mips = rd32(f + 28);
    if (!s->size || s->size % PAGE || (uint64_t)s->size + PAGE > n || s->fmt != FMT_BC7 || !s->mips ||
        s->mips > 16 || !s->align || (s->align & (s->align - 1)) || s->align > 16 * PAGE || !s->w || !s->h ||
        s->w > MAX_WIDTH || s->h > MAX_SIDE)
        return -1;
    s->sec = rd32(d + 0x24);
    if (s->sec < RECORDS || (uint64_t)s->sec + SECTION > n) return -1;
    // The bytes from the texture data to the file's end: the data and a page for the footer, or, in a small file whose
    // last data page has room for the footer, the data alone.
    uint32_t span = rd32(d + s->sec + 0x20), footer = span == s->size ? 40 : 0;
    if ((!footer && span != s->size + PAGE) || span > n) return -1;
    s->base = (uint32_t)(n - span);
    if ((uint64_t)s->sec + SECTION > s->base || rd32(d + s->sec + 0x1c) != s->base - s->sec) return -1;
    s->count = rd32(d + CELL_TABLE);
    s->cols = rd32(d + CELL_TABLE + 8);
    s->rows = rd32(d + CELL_TABLE + 12);
    if (!s->cols || !s->rows || s->w % s->cols || s->h % s->rows || s->count > s->cols * s->rows ||
        RECORDS + (uint64_t)s->count * REC > s->sec)
        return -1;
    s->cw = s->w / s->cols;
    s->ch = s->h / s->rows;
    if (s->cw % 4 || s->ch % 4) return -1;   // cells on whole blocks
    // the texture its footer describes must fit the data it gives: the copies below read all of it
    nvn_texdesc t = desc_of(s->w, s->h, s->mips);
    nvn_texlayout L;
    nvn_tex_layout(&t, &L);
    if (!L.size || L.size > s->size - footer) return -1;
    return 0;
}

int collect_sheet_dds(const uint8_t *d, size_t n, uint32_t w, uint32_t h, const uint8_t **mip, uint32_t *nmips) {
    if (n < 128 || memcmp(d, "DDS ", 4)) return -1;
    if (rd32(d + 12) != h || rd32(d + 16) != w) return -2;
    uint32_t mips = rd32(d + 28), off = 128;
    if (!mips) mips = 1;
    if (!memcmp(d + 84, "DX10", 4)) {
        if (n < 148) return -1;
        uint32_t g = rd32(d + 128);
        if (g != 98 && g != 99) return -3;   // DXGI_FORMAT_BC7_UNORM(_SRGB)
        off = 148;
    } else if (memcmp(d + 84, "BC7U", 4)) {
        return -3;
    }
    uint32_t k = 0;
    for (; k < mips && k < 16; k++) {
        uint32_t mw = w >> k ? w >> k : 1, mh = h >> k ? h >> k : 1;
        size_t sz = (size_t)((mw + 3) / 4) * ((mh + 3) / 4) * 16;
        if (off + sz > n) break;
        mip[k] = d + off;
        off += (uint32_t)sz;
    }
    *nmips = k;
    return k ? 0 : -1;
}

int collect_banner_plan(const uint32_t *region, const int *has_banner, int n, int *cell) {
    int next = (int)COLLECT_GAME_BANNERS, any = 0;
    for (int i = 0; i < n; i++) {
        cell[i] = region[i] >= 24 && has_banner[i] ? next++ : -1;
        any |= region[i] >= 24;
    }
    for (int i = 0; i < n; i++)
        if (region[i] >= 24 && cell[i] < 0) cell[i] = next;
    return any ? next : -1;
}

// A plain cell (a dark slate block, BC7): the banner of a mod region without one of its own.
const uint8_t collect_sheet_plain[16] = {0x20, 0x8f, 0xc7, 0x64, 0xa2, 0xd1, 0xfc, 0xff,
                                         0xaf, 0xaa, 0xaa, 0xaa, 0x56, 0x55, 0x55, 0x55};

uint8_t *collect_sheet_grow(const uint8_t *src, size_t n, uint32_t cells, const CollectSheetPic *pics, int npics,
                            size_t *out_n) {
    CollectSheetInfo s;
    if (collect_sheet_parse(src, n, &s)) return NULL;
    if (cells < s.count) cells = s.count;
    uint32_t new_rows = (cells + s.cols - 1) / s.cols;
    if (new_rows < s.rows) new_rows = s.rows;
    uint32_t nh = new_rows * s.ch;
    if (nh > MAX_SIDE) return NULL;
    nvn_texdesc od = desc_of(s.w, s.h, s.mips), nd = desc_of(s.w, nh, s.mips);
    nvn_texlayout L;
    nvn_tex_layout(&nd, &L);
    uint64_t total = (L.size + s.align - 1) / s.align * s.align;
    uint64_t head_end = (uint64_t)RECORDS + (uint64_t)cells * REC + SECTION;
    uint64_t base = (head_end + PAGE - 1) / PAGE * PAGE;
    size_t on = (size_t)(base + total + PAGE);
    uint8_t *o = calloc(1, on);
    size_t lcap = (size_t)((s.w + 3) / 4) * 16 * ((nh + 3) / 4);
    uint8_t *lin = malloc(lcap);
    if (!o || !lin) {
        free(o);
        free(lin);
        return NULL;
    }
    uint32_t whole = collect_sheet_whole_mips(&s);
    const uint8_t *otex = src + s.base;
    uint8_t *ntex = o + base;
    for (uint32_t m = 0; m < s.mips; m++) {
        uint32_t mw = s.w >> m ? s.w >> m : 1, rb = (mw + 3) / 4 * 16, bw = rb / 16;
        uint32_t onh = s.h >> m ? s.h >> m : 1, nnh = nh >> m ? nh >> m : 1;
        uint32_t orows = (onh + 3) / 4, brows = (nnh + 3) / 4;
        // the game's rows of blocks as they are, the new rows empty
        if (nvn_deswizzle(&od, m, 0, otex, lin, rb)) goto fail;
        memset(lin + (size_t)rb * orows, 0, (size_t)rb * (brows - orows));
        // a cell covers whole 4x4 blocks down to the mip where its side leaves the block grid (80-pixel cells: 10
        // pixels at mip 3); there a picture's blocks would cover part of the cells beside it, so from that mip on the
        // new cells stay empty
        for (int i = 0; m < whole && i < npics; i++) {
            const CollectSheetPic *p = &pics[i];
            if (!p->solid && m >= p->nmips) continue;
            uint32_t c = p->cell, cx = (c % s.cols) * s.cw, cy = (c / s.cols) * s.ch;
            uint32_t bx = (cx >> m) / 4, by = (cy >> m) / 4;
            uint32_t pmw = s.cw >> m ? s.cw >> m : 1, pmh = s.ch >> m ? s.ch >> m : 1;
            uint32_t pw = (pmw + 3) / 4, ph = (pmh + 3) / 4;
            for (uint32_t y = 0; y < ph && by + y < brows; y++) {
                if (bx >= bw) break;
                uint32_t k = pw < bw - bx ? pw : bw - bx;
                uint8_t *row = lin + (size_t)(by + y) * rb + (size_t)bx * 16;
                if (!p->solid) memcpy(row, p->mip[m] + (size_t)y * pw * 16, (size_t)k * 16);
                else for (uint32_t x = 0; x < k; x++) memcpy(row + (size_t)x * 16, collect_sheet_plain, 16);   // plain
            }
        }
        if (nvn_swizzle(&nd, m, 0, lin, rb, ntex)) goto fail;
    }
    free(lin);

    // the header: the game's as it was up to the records, the records for the new height, the texture section moved
    memcpy(o, src, RECORDS);
    double W = s.w, H = nh;
    int per_cell = fabs((double)rdf(src + RECORDS + 8) - (double)(s.cw - 1) / W) < 1e-6;
    for (uint32_t k = 0; k < cells; k++) {
        uint8_t *r = o + RECORDS + (size_t)k * REC;
        uint32_t rr = k / s.cols, cc = k % s.cols;
        wrf(r, 1.0f);
        wrf(r + 4, 1.0f);
        wrf(r + 8, (float)(per_cell ? (s.cw - 1) / W : (1 - 1 / W) / s.cols));
        wrf(r + 12, (float)(per_cell ? (s.ch - 1) / H : (1 - 1 / H) / new_rows));
        wrf(r + 16, (float)((cc * s.cw + 0.5) / W));
        wrf(r + 20, (float)((rr * s.ch + 0.5) / H));
        uint16_t wh[2] = {(uint16_t)s.cw, (uint16_t)s.ch};
        memcpy(r + 24, wh, 4);
    }
    uint32_t nsec = (uint32_t)(RECORDS + (uint64_t)cells * REC);
    memcpy(o + nsec, src + s.sec, SECTION);
    wr32(o + 0x24, nsec);
    wr32(o + CELL_TABLE, cells);
    wr32(o + CELL_TABLE + 12, new_rows);
    wrf(o + CELL_TABLE + 16, (float)(1.0 / s.cols));
    wrf(o + CELL_TABLE + 20, (float)(1.0 / new_rows));
    wr32(o + nsec + 0x1c, (uint32_t)(base - nsec));
    wr32(o + nsec + 0x20, (uint32_t)(total + PAGE));
    memcpy(o + on - 40, src + n - 40, 40);
    wr32(o + on - 40, (uint32_t)total);
    wr32(o + on - 40 + 12, nh);
    *out_n = on;
    return o;
fail:
    free(lin);
    free(o);
    return NULL;
}

#ifndef COLLECT_SHEETS_CORE_ONLY
#include "cpu.h"
#include "host.h"
#include "mod_ids.h"
#include "mod_state.h"
#include "platform/platform.h"
#include "regions.h"
#include "rom_archive.h"
#include "romfs_mods.h"
#include "fs.h"
#include <ctype.h>

#define ZONE_KEY "ui/image/icon_zone.wilay"
#define ITEM_KEY "ui/image/icon_collectionitem_img.wilay"
#define MAX_REGIONS 256              // regions of the mods' mod.json files looked at (a region id is a byte)
#define MAX_PICS 512                 // named collectibles looked at
#define MAX_SHEET_FILE (32u << 20)   // a sheet file read (the game's is a few MB)
#define MAX_DDS_FILE (64u << 10)     // a picture file read (80x80 BC7 with every mip: about 4.5 KB)
#define MAX_BANNER_FILE (256u << 10) // a banner file read (624x136 BC7 with every mip: about 113 KB)
#define LOG_EACH 8                   // lines per kind of trouble; the closing line counts them all

static PlatMutex lock = PLAT_MUTEX_INIT;

// A row name that can be a file name on every system: no path separators, no characters Windows refuses, no control
// characters, no trailing dot or space (Windows drops them), not a Windows device name (con, nul, com1 ... with or
// without an extension), not empty.
static int name_ok(const char *s) {
    size_t n = strlen(s), stem = strcspn(s, ".");
    if (!n || s[n - 1] == '.' || s[n - 1] == ' ') return 0;
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p < 0x20 || strchr("/\\:*?\"<>|", *p)) return 0;
    static const char *const devices[] = {"con", "prn", "aux", "nul"};
    for (size_t i = 0; i < sizeof devices / sizeof *devices; i++)
        if (stem == 3 && !strncasecmp(s, devices[i], 3)) return 0;
    if (stem == 4 && (!strncasecmp(s, "com", 3) || !strncasecmp(s, "lpt", 3)) && s[3] >= '1' && s[3] <= '9')
        return 0;
    return 1;
}

// The banner cells (collect_banner_plan), worked out once a run, at the first ask (the Collectopedia's first open, on the
// game thread: one folder lookup and one file check per region a mod.json names), from the mods enabled then. The
// pages come from the tables the game read at start-up: a region mod switched on or off in between can leave a page
// with the plain banner until the next start. Under a lock of their own, so the
// page entry hook on the game thread never waits for a sheet being built (make holds the sheets' lock, then takes this
// one; nothing takes them the other way round).
static PlatMutex banner_lock = PLAT_MUTEX_INIT;
static struct {
    int ready, n, plain;              // plain: the plain cell (-1: no mod region)
    uint32_t region[MAX_REGIONS];
    int cell[MAX_REGIONS];
    char file[MAX_REGIONS][1100];     // the region's banner file ("" = none)
} banners;                            // under banner_lock

static void banners_plan(void) {
    if (banners.ready) return;
    banners.ready = 1;
    ModIdRegion *r = calloc(MAX_REGIONS, sizeof *r);
    int *has = calloc(MAX_REGIONS, sizeof *has);
    const char *root = romfs_mods_dir();
    // with the mod state off no mod region gets a page (runtime/collect_regions.c): no banner cells either
    int n = r && has && mod_state_on() && root ? mod_ids_regions(r, MAX_REGIONS) : 0, bad_name = 0;
    if (n == MAX_REGIONS)
        rt_log("collectopedia: the mods name %d regions or more; any past those gets the plain banner", n);
    for (int i = 0; i < n; i++) {
        char folder[65], *f = banners.file[i];
        banners.region[i] = r[i].number;
        f[0] = 0;
        if (r[i].number < 24 || !mod_ids_folder(r[i].mod, folder, sizeof folder)) {
        } else if (!name_ok(r[i].name)) {
            if (bad_name++ < LOG_EACH)
                rt_log("collectopedia: %s: region \"%s\": the name can't be a file name; the plain banner", r[i].mod,
                       r[i].name);
        } else if (snprintf(f, sizeof banners.file[0], "%s/%s/collectopedia/regions/%s.dds", root, folder, r[i].name) >=
                       (int)sizeof banners.file[0] ||
                   plat_fs_kind(f) != PLAT_FS_FILE) {
            f[0] = 0;
        }
        has[i] = f[0] != 0;
    }
    banners.n = n;
    banners.plain = collect_banner_plan(banners.region, has, n, banners.cell);
    free(r);
    free(has);
}

int collect_sheets_banner_cell(uint32_t region) {
    plat_mutex_lock(&banner_lock);
    banners_plan();
    int cell = banners.plain;
    for (int i = 0; i < banners.n; i++)
        if (banners.region[i] == region) {   // a mod region: plan cell 5 + i or the plain one, never -1
            cell = banners.cell[i];
            break;
        }
    plat_mutex_unlock(&banner_lock);
    return cell;
}

// The game's copy: in its archive, else a loose RomFS file.
static uint8_t *game_copy(const char *key, size_t *n) {
    uint8_t *d = rom_archive_file(key, n);
    if (d || !romfs_mount_name()) return d;
    char path[1200];
    uint64_t h = 0;
    int64_t size = 0;
    snprintf(path, sizeof path, "%s:/%s", romfs_mount_name(), key);
    if (romfs_open(&h, path, FS_OPEN_READ)) return NULL;
    if (!romfs_size(&size, h) && size > 0 && size < (int64_t)MAX_SHEET_FILE && (d = malloc((size_t)size))) {
        uint64_t got = 0;
        if (romfs_read(&got, h, 0, d, (uint64_t)size) || got != (uint64_t)size) {
            free(d);
            d = NULL;
        } else {
            *n = (size_t)size;
        }
    }
    romfs_close(h);
    return d;
}

// The collectible rows whose picture the grown sheet holds (bit per row; set once, when the sheet is made).
#define ICON_ROWS 0x8000
static uint8_t icon_rows[ICON_ROWS / 8];

int collect_sheets_has_icon(uint32_t row) {
    return row < ICON_ROWS && __atomic_load_n(&icon_rows[row >> 3], __ATOMIC_RELAXED) >> (row & 7) & 1;
}

// Each sheet (0: the banners, 1: the collectibles' pictures) is made once a run, when the game first opens it, from the
// mods enabled then (and the banner plan above): the game reads its tables (ITM_CollectList among them) at start-up,
// and a sheet made again for another set of mods would not match its rows. 1 = a file to serve at path, -1 = nothing to serve.
static struct { int state; char path[1100]; } made[2];   // under lock

typedef struct { char file[1100]; uint32_t cell; int solid; } Want;

// What the sheet gets: up to cap into w; how many (0: the game's sheet as it is). *cells = the cells the sheet needs
// for them. The banners' sheet gets each mod banner and, with any mod region, the plain cell (solid).
static int wants(int sheet, Want *w, int cap, uint32_t *cells) {
    int n = 0, nr = 0, missing = 0, bad_name = 0;
    *cells = 0;
    if (sheet == 0) {
        plat_mutex_lock(&banner_lock);
        banners_plan();
        for (int i = 0; i < banners.n && n < cap; i++) {
            if (!banners.file[i][0]) continue;
            snprintf(w[n].file, sizeof w[n].file, "%s", banners.file[i]);
            w[n].cell = (uint32_t)banners.cell[i];
            w[n++].solid = 0;
        }
        if (banners.plain >= 0 && n < cap) {
            w[n].file[0] = 0;
            w[n].cell = (uint32_t)banners.plain;
            w[n++].solid = 1;
        }
        plat_mutex_unlock(&banner_lock);
        for (int i = 0; i < n; i++)
            if (w[i].cell + 1 > *cells) *cells = w[i].cell + 1;
        return n;
    }
    ModCollectRow *rows = calloc(MAX_PICS, sizeof *rows);
    const char *root = romfs_mods_dir();
    if (rows && root) nr = mod_collect_rows(rows, MAX_PICS);
    int total = nr ? mod_collect_rows(NULL, 0) : 0;
    if (total > nr)
        rt_log("collectopedia: %d named mod collectibles; the pictures of all but %d are left out", total, nr);
    char first_missing[1100] = "";
    for (int i = 0; i < nr && n < cap; i++) {
        char folder[65];   // a mod's folder may differ from its mod.json id
        if (!rows[i].row || !mod_ids_folder(rows[i].owner, folder, sizeof folder)) continue;
        if (!name_ok(rows[i].name)) {
            if (bad_name++ < LOG_EACH)
                rt_log("collectopedia: %s: collectible \"%s\": the name can't be a file name; no picture",
                       rows[i].owner, rows[i].name);
            continue;
        }
        char *f = w[n].file;
        if (snprintf(f, sizeof w[n].file, "%s/%s/collectopedia/items/%s.dds", root, folder, rows[i].name) >=
            (int)sizeof w[n].file) {
            continue;   // a path past fs_host's room could not be opened either
        }
        if (plat_fs_kind(f) != PLAT_FS_FILE) {
            if (!missing++) snprintf(first_missing, sizeof first_missing, "%s", f);
            continue;
        }
        w[n].cell = rows[i].row - 1;
        w[n].solid = 0;
        if (w[n].cell + 1 > *cells) *cells = w[n].cell + 1;
        n++;
    }
    if (missing)
        rt_log("collectopedia: %d named mod collectible(s) have no picture file (the first: %s)", missing,
               first_missing);
    if (bad_name) rt_log("collectopedia: %d collectible name(s) can't be file names; they have no picture", bad_name);
    free(rows);
    return n;
}

static const char *refusal(int r) {
    return r == -2 ? "not the cell's size" : r == -3 ? "not BC7" : r == -4 ? "its cell is past the sheet's room"
           : r == -5 ? "too large for a picture" : "not a DDS file it can read";
}

static void make(int sheet, const char *key) {
    made[sheet].state = -1;
    const RtConfig *cfg = rt_config();
    if (!cfg || !cfg->profile) return;
    uint64_t t0 = plat_now_ns();
    Want *w = calloc(MAX_PICS, sizeof *w);
    CollectSheetPic *pics = calloc(MAX_PICS, sizeof *pics);
    uint8_t **files = calloc(MAX_PICS, sizeof *files);
    uint8_t *d = NULL, *o = NULL;
    uint32_t cells = 0;
    int nw = w && pics && files ? wants(sheet, w, MAX_PICS, &cells) : 0, np = 0;
    if (!nw) goto done;
    // a mod's own copy of the sheet is built on when it has the game's layout; else the game's copy
    char src[1100];
    size_t n = 0;
    CollectSheetInfo s;
    if (romfs_mod_file(key, src, sizeof src)) {
        int64_t sz = plat_file_size(src);
        uint64_t n64 = 0;
        d = sz > 0 && sz <= (int64_t)MAX_SHEET_FILE ? plat_file_read(src, &n64) : NULL;
        n = (size_t)n64;
        if (!d || collect_sheet_parse(d, n, &s)) {
            rt_log("collectopedia: %s: a mod's copy isn't a picture sheet this can grow; the game's copy is used", key);
            free(d);
            d = NULL;
        }
    }
    if (!d) d = game_copy(key, &n);
    if (!d || collect_sheet_parse(d, n, &s)) {
        rt_log("collectopedia: %s: the sheet can't be read; the mods' pictures are left out", key);
        goto done;
    }
    uint32_t max_cells = MAX_SIDE / s.ch * s.cols;
    if (cells > max_cells) cells = max_cells;
    uint32_t used = collect_sheet_whole_mips(&s);   // the mips a picture fills (collect_sheet_grow)
    int left = 0, short_mips = 0;
    for (int i = 0; i < nw; i++) {
        CollectSheetPic *p = &pics[np];
        memset(p, 0, sizeof *p);
        p->cell = w[i].cell;
        if (w[i].solid) {
            p->solid = 1;
            if (p->cell < max_cells) files[np++] = NULL;
            continue;
        }
        int64_t fsz = plat_file_size(w[i].file);
        uint64_t fn = 0;
        uint8_t *f = NULL;
        int r = p->cell >= max_cells ? -4 : fsz > (int64_t)(sheet ? MAX_DDS_FILE : MAX_BANNER_FILE) ? -5 : -1;
        if (r == -1 && (f = plat_file_read(w[i].file, &fn)))
            r = collect_sheet_dds(f, (size_t)fn, s.cw, s.ch, p->mip, &p->nmips);
        if (r) {
            int plain = sheet == 0 && p->cell < max_cells;   // a banner left out: the plain one, not an empty cell
            if (left++ < LOG_EACH)
                rt_log("collectopedia: %s: left out: %s%s", w[i].file, refusal(r),
                       plain ? "; the plain banner instead" : "");
            free(f);
            if (plain) {
                memset(p, 0, sizeof *p);
                p->cell = w[i].cell;
                p->solid = 1;
                files[np++] = NULL;
            }
            continue;
        }
        if (p->nmips < used && short_mips++ < LOG_EACH)
            rt_log("collectopedia: %s: %u of the %u mips a cell uses; the smaller sizes stay blank", w[i].file,
                   p->nmips, used);
        files[np++] = f;
    }
    size_t on = 0;
    o = np ? collect_sheet_grow(d, n, cells, pics, np, &on) : NULL;
    if (!o) {
        rt_log("collectopedia: %s: %s; the game's sheet is used (%d picture(s) left out)", key,
               np ? "the sheet can't be grown" : "no mod picture could be used", left);
        goto done;
    }
    char dir[1100], file[1100];
    const char *base = strrchr(key, '/');
    int ok = snprintf(dir, sizeof dir, "%s/collect-sheets", cfg->profile) < (int)sizeof dir &&
             snprintf(file, sizeof file, "%s/%s", dir, base + 1) < (int)sizeof file;
    if (ok) {
        plat_file_mkdir_p(dir);
        ok = plat_file_write_atomic(file, o, on);
    }
    if (!ok) {
        rt_log("collectopedia: %s: the grown sheet can't be written under %s", key, cfg->profile);
        goto done;
    }
    memcpy(made[sheet].path, file, sizeof file);
    made[sheet].state = 1;
    for (int i = 0; sheet == 1 && i < np; i++)   // the rows the item info window's picture now finds in the sheet
        if (pics[i].cell + 1 < ICON_ROWS)
            __atomic_fetch_or(&icon_rows[(pics[i].cell + 1) >> 3], (uint8_t)(1u << ((pics[i].cell + 1) & 7)),
                              __ATOMIC_RELAXED);
    rt_log("collectopedia: %s: %d mod picture(s), %d left out, %d short of mips, %u cells (%.2f ms)", key, np, left,
           short_mips, cells < s.count ? s.count : cells, (double)(plat_now_ns() - t0) / 1e6);
done:
    for (int i = 0; files && i < np; i++) free(files[i]);
    free(o);
    free(d);
    free(files);
    free(pics);
    free(w);
}

int collect_sheets_file(const char *path, char *out, size_t cap) {
    if (!path) return 0;
    const char *p = strchr(path, ':');
    p = p ? p + 1 : path;
    while (*p == '/' || *p == '\\') p++;
    char key[64];
    size_t kn = strlen(p);
    if (kn >= sizeof key) return 0;
    for (size_t i = 0; i <= kn; i++) key[i] = p[i] == '\\' ? '/' : (char)tolower((unsigned char)p[i]);
    int sheet = !strcmp(key, ZONE_KEY) ? 0 : !strcmp(key, ITEM_KEY) ? 1 : -1;
    if (sheet < 0) return 0;
    plat_mutex_lock(&lock);
    if (!made[sheet].state) make(sheet, key);
    int ok = made[sheet].state > 0 && (!out || snprintf(out, cap, "%s", made[sheet].path) < (int)cap);
    plat_mutex_unlock(&lock);
    return ok;
}
int collect_sheets_claims(const char *key) {
    return (!strcmp(key, ZONE_KEY) || !strcmp(key, ITEM_KEY)) && collect_sheets_file(key, NULL, 0);
}

// ---- The item info window's picture (the Collectopedia's detail pane, the item box). Four places read the item row's
// UI2 (a row of the picture table) and then that row's index, and show cell index - 1. A mod collectible whose picture
// the grown sheet holds has it in cell row - 1, where the Collectopedia's grid looks: its UI2 read answers a marker
// (PANE_MARK | row), and the index read that follows answers row without asking the table. Any other item, and every
// item while no mod picture is in the sheet, gets what the table says.
#define MAIN_BASE 0x7000000000ull
#define TABLE_OF (MAIN_BASE + 0x3dd6e0)      // w0 = a table's name hash -> x0 = the table
#define COLLECT_LIST_HASH 0xF18610CAu        // ITM_CollectList
#define PANE_MARK 0x8000u                    // above every row number the game's picture table has

void region_collect_pane_ui2(Cpu *c, uint64_t table, uint64_t row) {
    uint32_t r = (uint32_t)row;
    if (r <= MOD_COLLECT_GAME_ROWS || r >= PANE_MARK || !table || !collect_sheets_has_icon(r)) return;
    // Is it the collectibles' table? Asked each time (only for a row with a mod picture): the game may load its tables
    // again (at the title), so an address kept from before could be another table's. The getter's own call is done:
    // x0 (its answer) and the other registers are put back after this call.
    uint64_t x[31], sp = c->sp;
    memcpy(x, c->x, sizeof x);
    c->sp = (sp - 0x40) & ~15ull;
    rt_call(c, TABLE_OF, 1, (uint64_t)COLLECT_LIST_HASH);
    uint64_t t = c->x[0];
    memcpy(c->x, x, sizeof x);
    c->sp = sp;
    if (table == t) c->x[0] = PANE_MARK | r;
}

// A marker from region_collect_pane_ui2 (the picture table's rows stay far below PANE_MARK); any other value, a large
// UI2 of an item with no mod picture among them, goes to the table as the game would send it.
int region_collect_pane_index(Cpu *c) {
    uint32_t v = (uint32_t)c->x[2] & 0xffff;
    if (v <= PANE_MARK + MOD_COLLECT_GAME_ROWS || !collect_sheets_has_icon(v - PANE_MARK)) return 0;
    c->x[0] = v - PANE_MARK;   // index = row: the cell is row - 1
    return 1;
}
#endif
