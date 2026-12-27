// The pictures of the facial hair styles in the creator's Mustache and Beard grids and category rows.
//
// The game's icons of the two come from two sheets of two 104x104 cells (ui/image/icon_avatarmake_m_moustache_img.wilay
// and ..._beard_img.wilay: the clean chin and one sample style). While the head mod with the styles the pictures were
// made from is installed (avatar_beard.c), the game gets each sheet grown with our pictures, one per face and style
// (collect_sheets.c collect_sheet_grow), and avatar_beard.c answers the cell lookup with the picture's cell. The game
// draws them like any of its icons. The pictures are BC7 blocks already (assets/creator-facial-hair/README.md), built
// into the program: nothing is encoded here. The grown sheets are written to <profile>/creator-layout/.
#include "avatar_beard_icons.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avatar_beard.h"
#include "collect_sheets.h"
#include "host.h"
#include "rom_archive.h"
#include "romfs_mods.h"
#include "sha256.h"
#include "platform/platform.h"

#define FACES 7          // male base faces
#define CELL 104u        // the sheets' cell size
#define GAME_CELLS 2u    // the game's own cells, kept in front of ours
#define BIG (26 * 26 * 16)   // bytes of a picture's 104x104 blocks, then of its 52x52 blocks
#define SMALL (13 * 13 * 16)
#define PICTURE (BIG + SMALL)

#pragma clang diagnostic ignored "-Wc23-extensions"   // the runtime builds as C17; clang has #embed in every mode
static const uint8_t mustache_pictures[] = {
#embed "../assets/creator-facial-hair/mustache.bc7"
};
static const uint8_t beard_pictures[] = {
#embed "../assets/creator-facial-hair/beard.bc7"
};
_Static_assert(sizeof mustache_pictures == FACES * (AVATAR_BEARD_MAX_MUSTACHES + 1) * PICTURE, "mustache.bc7: 5 pictures a face");
_Static_assert(sizeof beard_pictures == FACES * (AVATAR_BEARD_MAX_BEARDS + 1) * PICTURE, "beard.bc7: 9 pictures a face");

// The donor heads of the styles the pictures show, in the grids' order (tools/beard_mod.py DONORS_UPPER and
// DONORS_LOWER; tests/creator_facial_hair_icons_test.py checks they are the same).
static const char *const mustache_donors[AVATAR_BEARD_MAX_MUSTACHES] = {"fc121003", "fc131001", "fc131002", "fc131003"};
static const char *const beard_donors[AVATAR_BEARD_MAX_BEARDS] = {"fc121001", "fc121002", "fc121003", "fc131001",
                                                                  "fc131002", "fc131003", "fc181060", "fc181030"};

static const struct {
    const char *key;          // the game's sheet, as romfs_mods.c keys paths
    const uint8_t *pictures;
    uint32_t stride, count;   // pictures a face (style 0, "none", first) and in all
} sheets[2] = {
    {"ui/image/icon_avatarmake_m_moustache_img.wilay", mustache_pictures, AVATAR_BEARD_MAX_MUSTACHES + 1,
     sizeof mustache_pictures / PICTURE},
    {"ui/image/icon_avatarmake_m_beard_img.wilay", beard_pictures, AVATAR_BEARD_MAX_BEARDS + 1,
     sizeof beard_pictures / PICTURE},
};

int avatar_beard_icons_match(uint32_t mustaches, uint32_t beards, uint64_t styles) {
    if (mustaches > AVATAR_BEARD_MAX_MUSTACHES || beards > AVATAR_BEARD_MAX_BEARDS) return 0;
    // tools/beard_manifest.py styles_hash: the SHA-256 of the donor names joined with "\n", its first 8 bytes
    Sha256 s;
    uint8_t dg[32];
    sha256_init(&s);
    for (uint32_t i = 0; i < mustaches + beards; i++) {
        const char *name = i < mustaches ? mustache_donors[i] : beard_donors[i - mustaches];
        if (i) sha256_update(&s, "\n", 1);
        sha256_update(&s, name, strlen(name));
    }
    sha256_final(&s, dg);
    uint64_t ours = 0;
    for (int i = 0; i < 8; i++) ours = ours << 8 | dg[i];
    return styles == ours;
}

uint32_t avatar_beard_icons_cell(int beard, uint32_t face, uint32_t style) {
    return GAME_CELLS + face * sheets[beard].stride + style;
}

// ---- serving

static PlatMutex lock = PLAT_MUTEX_INIT;
static int state[2];          // atomic: 0 not made yet, 1 made (path, set before state), -1 can't be made this run
static char path[2][ROMFS_MOD_PATH_CAP];
static int served[2];         // atomic: the game's last lookup of the sheet got the grown one
static uint32_t served_gen[2];   // atomic: romfs_mods_generation() when served was last looked at

// The sheet (0 Mustache, 1 Beard) a path names ("rom:/ui/..." or the archive's key), else -1.
static int sheet_of(const char *file) {
    if (!file) return -1;
    const char *p = strchr(file, ':');
    p = p ? p + 1 : file;
    while (*p == '/' || *p == '\\') p++;
    for (int i = 0; i < 2; i++) {
        const char *k = sheets[i].key;
        size_t j = 0;
        while (k[j] && (p[j] == '\\' ? '/' : (char)tolower((unsigned char)p[j])) == k[j]) j++;
        if (!k[j] && !p[j]) return i;
    }
    return -1;
}

// 1 made, 0 not yet (the RomFS isn't mounted: asked again at the next lookup), -1 not this run
static int make(int i) {
    const char *key = sheets[i].key;
    size_t gn = 0, n = 0;
    int lasting = 0;
    uint8_t *game = rom_archive_find(key, &gn, &lasting);
    if (!game) {
        if (lasting) rt_log("avatar beard: pictures off: the game's archive has no %s", key);
        return lasting ? -1 : 0;
    }
    CollectSheetInfo si;
    uint32_t count = sheets[i].count;
    CollectSheetPic *pics = calloc(count, sizeof *pics);
    uint8_t *grown = NULL;
    // our cells go after the game's two: another layout (another game version) is left alone
    if (pics && !collect_sheet_parse(game, gn, &si) && si.count == GAME_CELLS && si.cw == CELL && si.ch == CELL &&
        collect_sheet_whole_mips(&si) == 2) {
        for (uint32_t k = 0; k < count; k++) {
            const uint8_t *p = sheets[i].pictures + (size_t)k * PICTURE;
            pics[k] = (CollectSheetPic){.cell = GAME_CELLS + k, .mip = {p, p + BIG}, .nmips = 2};
        }
        grown = collect_sheet_grow(game, gn, GAME_CELLS + count, pics, (int)count, &n);
    }
    free(pics);
    free(game);
    if (!grown) {
        rt_log("avatar beard: pictures off: %s is not the sheet of two 104x104 cells expected", key);
        return -1;
    }
    const char *dir = rt_config()->profile, *name = strrchr(key, '/') + 1;
    char folder[ROMFS_MOD_PATH_CAP];
    if (!dir || snprintf(folder, sizeof folder, "%s/creator-layout", dir) >= (int)sizeof folder ||
        snprintf(path[i], sizeof path[i], "%s/%s", folder, name) >= (int)sizeof path[i]) {
        free(grown);
        rt_log("avatar beard: pictures off: no room for the profile path");
        return -1;
    }
    // the file a run before made: kept when it holds the same bytes, as creator_layout.c does
    uint64_t on = 0;
    uint8_t *had = plat_file_read(path[i], &on);
    int same = had && on == n && !memcmp(had, grown, n);
    free(had);
    int ok = same;
    if (!same) {
        plat_file_mkdir_p(folder);
        ok = plat_file_write_atomic(path[i], grown, n);
    }
    free(grown);
    if (!ok) {
        rt_log("avatar beard: pictures off: %s can't be written", path[i]);
        return -1;
    }
    rt_log("avatar beard: %u pictures in %s (%s)", count, path[i], same ? "checked" : "made");
    return 1;
}

int avatar_beard_icons_claims(const char *key) {
    int i = sheet_of(key);
    if (i < 0) return 0;
    uint32_t gen = romfs_mods_generation(), n[2];
    uint64_t styles;
    int ok = avatar_beard_installed(n, &styles);
    if (ok && !avatar_beard_icons_match(n[0], n[1], styles)) {
        static int said;
        if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
            rt_log("avatar beard: pictures off: they are not of the installed list of styles (%016llx)", (unsigned long long)styles);
        ok = 0;
    }
    if (ok) {
        plat_mutex_lock(&lock);
        if (!state[i]) __atomic_store_n(&state[i], make(i), __ATOMIC_RELEASE);
        ok = state[i] == 1;
        plat_mutex_unlock(&lock);
    }
    __atomic_store_n(&served_gen[i], gen, __ATOMIC_RELAXED);
    __atomic_store_n(&served[i], ok, __ATOMIC_RELEASE);
    return ok;
}

int avatar_beard_icons_file(const char *file, char *out, size_t cap) {
    int i = sheet_of(file);
    if (i < 0 || __atomic_load_n(&state[i], __ATOMIC_ACQUIRE) != 1) return 0;
    return !out || snprintf(out, cap, "%s", path[i]) < (int)cap;
}

void avatar_beard_icons_mod_opened(const char *file) {
    int i = sheet_of(file);
    if (i >= 0) __atomic_store_n(&served[i], 0, __ATOMIC_RELEASE);
}

int avatar_beard_icons_on(int beard) {
    if (!__atomic_load_n(&served[beard], __ATOMIC_ACQUIRE)) return 0;
    // A mod with the sheet itself is not asked about here (romfs_mods.c asks only for files no mod has), so after the
    // mods change, look once whether one took the file over.
    uint32_t gen = romfs_mods_generation();
    if (gen != __atomic_load_n(&served_gen[beard], __ATOMIC_RELAXED)) {
        if (romfs_mod_file(sheets[beard].key, NULL, 0)) __atomic_store_n(&served[beard], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&served_gen[beard], gen, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&served[beard], __ATOMIC_ACQUIRE);
}
