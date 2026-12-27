// The layout of a player's own archive: see mod_layout.h. Names here have passed mod_zip_name: '/' between parts, no empty
// part, valid UTF-8, at most 1023 bytes and 128 parts.
#include "mod_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod_zip.h"

#define TITLE_ID "0100453019aa8000"
#define MAP_HEADER "map/ma9990.wismhd"
#define REGION_RASTER "zone/zone0001.atr"
#define PATCH_EXT ".xpatch"
#define PLACEMENT_EXT ".gimk"

// ---- names without case

// Lowercase of the letters of two bytes in UTF-8, as NTFS sees them alike: Latin, Greek, Cyrillic.
static unsigned lower2(unsigned c) {
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3AB && c != 0x3A2) || (c >= 0x410 && c <= 0x42F)) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if (c == 0x178) return 0xFF;
    if (c == 0x130 || c == 0x138 || c == 0x149) return c;
    if (c == 0x386) return 0x3AC;
    if (c >= 0x388 && c <= 0x38A) return c + 37;
    if (c == 0x38C) return 0x3CC;
    if (c == 0x38E || c == 0x38F) return c + 63;
    if (c == 0x4C0) return 0x4CF;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) || (c >= 0x4C1 && c <= 0x4CE)) return c & 1 ? c + 1 : c;
    if ((c >= 0x100 && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F)) return c | 1;
    return c;
}

// s lowercase, in place: its length and every '/' stay where they are.
static void lower(char *s) {
    for (unsigned char *p = (unsigned char *)s; *p; p++) {
        if (*p < 0x80) {
            if (*p >= 'A' && *p <= 'Z') *p += 32;
        } else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            unsigned c = lower2((*p & 0x1Fu) << 6 | (p[1] & 0x3F));
            p[0] = (unsigned char)(0xC0 | c >> 6), p[1] = (unsigned char)(0x80 | (c & 0x3F));
            p++;
        }
    }
}

static int ends(const char *s, const char *end) {
    size_t n = strlen(s), k = strlen(end);
    return n >= k && !strcmp(s + n - k, end);
}
static int starts(const char *s, const char *start) { return !strncmp(s, start, strlen(start)); }
static int slashes(const char *s) {
    int n = 0;
    for (; *s; s++) n += *s == '/';
    return n;
}
static const char *base_of(const char *s) {
    const char *slash = strrchr(s, '/');
    return slash ? slash + 1 : s;
}
// Whether one of the parts of low is exactly part.
static int has_part(const char *low, const char *part) {
    size_t n = strlen(part);
    for (const char *p = low; p; p = strchr(p, '/')) {
        if (*p == '/') p++;
        if (!strncmp(p, part, n) && (!p[n] || p[n] == '/')) return 1;
    }
    return 0;
}

// ---- kinds of files, by their path in the game, lowercase

static int is_table(const char *g) { return starts(g, "bdat/") && ends(g, ".json") && slashes(g) >= 2; }
static int is_placement(const char *g) {
    if (!starts(g, "gimmick/") || slashes(g) != 3) return 0;
    const char *part = strchr(g + 8, '/') + 1, *base = base_of(g);
    return starts(part, "arrangement_") && ends(base, ".json") && strlen(base) > 5;
}
static int is_piece(const char *g) { return starts(g, "map/ma9990.pieces/") && slashes(g) == 2; }
static int is_patch(const char *g) { return ends(g, PATCH_EXT) && strlen(g) > strlen(PATCH_EXT) && !ends(g, ".bdat" PATCH_EXT); }
static int is_paint(const char *g) {
    return starts(g, "zone/zone0001/") && slashes(g) == 2 && ends(g, ".json") && strlen(base_of(g)) > 5;
}
static int is_chart(const char *g) {
    return !strcmp(g, "zone/chart.json") ||
           (starts(g, "zone/chart/") && slashes(g) == 2 && ends(g, ".json") && strlen(base_of(g)) > 5);
}

// The file of the game a table or a placement file's records belong to: their folder with ext instead of '/'.
static void folder_file(const char *g, const char *ext, char out[1100]) {
    snprintf(out, 1100, "%.*s%s", (int)(strrchr(g, '/') - g), g, ext);
}

static int in_game(const char *g, const ModLayoutGame *game) {
    char path[1100];
    if (game->has(g, 0, game->ctx)) return 1;
    if (is_table(g)) {
        folder_file(g, ".bdat", path);
        return game->has(path, 0, game->ctx);
    }
    if (is_placement(g)) {
        folder_file(g, PLACEMENT_EXT, path);
        return game->has(path, 0, game->ctx);
    }
    if (is_piece(g)) return game->has(MAP_HEADER, 0, game->ctx);
    if (is_patch(g)) {
        snprintf(path, sizeof path, "%.*s", (int)(strlen(g) - strlen(PATCH_EXT)), g);
        return game->has(path, 1, game->ctx);
    }
    return (is_paint(g) || is_chart(g)) && game->has(REGION_RASTER, 0, game->ctx);
}

// A file that is no part of a mod by its ending: a text, a picture, a film, another archive.
static int doc_like(const char *low) {
    static const char *const all[] = {".txt", ".md", ".pdf", ".rtf", ".doc", ".docx", ".htm", ".html", ".url", ".nfo", ".ini", ".json",
                                      ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".mp4", ".zip", ".rar", ".7z"};
    const char *base = base_of(low), *dot = strrchr(base, '.');
    for (size_t i = 0; dot && dot > base && i < sizeof all / sizeof *all; i++)
        if (!strcmp(dot, all[i])) return 1;
    return 0;
}
static int is_archive(const char *low) { return ends(low, ".zip") || ends(low, ".rar") || ends(low, ".7z"); }

static int left_out(const char *low) {
    return has_part(low, "exefs") ? MOD_LAYOUT_LEFT_EXEFS : doc_like(low) ? MOD_LAYOUT_LEFT_DOC : MOD_LAYOUT_LEFT_OUTSIDE;
}

// The path in the mod's own folder for rel, a path below the archive's folder of the mod, when the game reads it there
// (MOD_ROOT), in the game's spelling: 1, else 0.
static int root_path(const char *rel, char *out, size_t cap) {
    const char *slash = strchr(rel, '/');
    size_t n = slash ? (size_t)(slash - rel) : strlen(rel);
    char first[64], name[MOD_ROOT_NAME];
    if (n >= sizeof first) return 0;
    memcpy(first, rel, n);
    first[n] = 0;
    for (size_t i = 0; i < sizeof MOD_ROOT / sizeof *MOD_ROOT; i++) {
        int dir = MOD_ROOT[i][strlen(MOD_ROOT[i]) - 1] == '/';
        if (dir == (slash != NULL) && mod_root_name(MOD_ROOT[i], first, name))
            return snprintf(out, cap, "%s%s", name, slash ? slash : "") < (int)cap;
    }
    return 0;
}

// ---- the plan

typedef struct {
    const ModArchiveList *list;
    const ModLayoutGame *game;
    ModLayout *out;
    char *low;            // every name lowercase, at the offsets of list->names
    const char **path;    // for each entry: where in its name the path in the game starts, NULL when it is none
    char root[1024];      // the archive's folder read as the mod's own, when has_root
    int has_root;
} Plan;

static const char *low_of(const Plan *p, int i) { return p->low + (p->list->entry[i].name - p->list->names); }
static const char *low_at(const Plan *p, const char *in_name) { return p->low + (in_name - p->list->names); }

static int refuse(ModLayout *out, int error, const char *detail) {
    out->error = error;
    snprintf(out->detail, sizeof out->detail, "%s", detail ? detail : "");
    return 0;
}

static int by_text(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

// The files below the last folder named romfs, without a leading "mod/". 1 when there are any, 0 when none, -1 refused.
static int from_romfs(Plan *p) {
    const ModArchiveList *l = p->list;
    char low_root[1024] = "";
    int any = 0, roots = 0, loader = 0;
    for (int i = 0; i < l->n; i++) {
        if (l->entry[i].dir) continue;
        const char *name = l->entry[i].name, *low = low_of(p, i), *at = NULL;
        for (const char *q = low; q; q = strchr(q, '/')) {
            if (*q == '/') q++;
            if (!strncmp(q, "romfs", 5) && (!q[5] || q[5] == '/')) at = q;
        }
        if (!at) {
            p->out->what[i] = (uint8_t)left_out(low);
            continue;
        }
        for (const char *q = low; q < at; q = strchr(q, '/') + 1) {
            size_t n = strcspn(q, "/");
            if (n == 16 && strspn(q, "0123456789abcdef") >= 16 && memcmp(q, TITLE_ID, 16)) {
                char title[17];
                snprintf(title, sizeof title, "%.16s", name + (q - low));
                return refuse(p->out, MOD_LAYOUT_OTHER_GAME, title), -1;
            }
        }
        size_t root = at > low ? (size_t)(at - low) - 1 : 0;
        if (!roots) {
            roots = 1;
            snprintf(p->root, sizeof p->root, "%.*s", (int)root, name);
            snprintf(low_root, sizeof low_root, "%.*s", (int)root, low);
        } else if (strlen(low_root) != root || memcmp(low_root, low, root)) {
            roots = 2;
        }
        p->out->what[i] = MOD_LAYOUT_SKIP;
        if (!at[5]) continue;
        const char *rest = at + 6;
        if (starts(rest, "mod/")) rest += 4, loader = 1;
        p->path[i] = name + (rest - low);
        any = 1;
    }
    p->has_root = roots == 1;
    p->out->how = loader ? MOD_LAYOUT_LOADER : MOD_LAYOUT_ROMFS;
    return any;
}

// Whether a file of an archive without the game's files may stay out of the mod in folder root (lowercase): a text or a
// picture in it or in a folder above it.
static int beside_data(const char *low, const char *root) {
    static const char *const all[] = {".txt", ".md", ".pdf", ".rtf", ".html", ".htm", ".url", ".png", ".jpg", ".jpeg", ".webp"};
    const char *base = base_of(low);
    size_t n = base > low ? (size_t)(base - low) - 1 : 0;
    if (n && (strncmp(root, low, n) || (root[n] && root[n] != '/'))) return 0;
    if (!strcmp(base, "license")) return 1;
    const char *dot = strrchr(base, '.');
    for (size_t i = 0; dot && dot > base && i < sizeof all / sizeof *all; i++)
        if (!strcmp(dot, all[i])) return 1;
    return 0;
}

// The path of entry i in the mod's own folder, into to; 0 when it is none.
static int in_root(const Plan *p, int i, const char *low_root, char *to, size_t cap) {
    size_t n = strlen(low_root);
    if (n && (strncmp(low_of(p, i), low_root, n) || low_of(p, i)[n] != '/')) return 0;
    return root_path(p->list->entry[i].name + (n ? n + 1 : 0), to, cap);
}

// One mod.json, and nothing but what the game reads beside it and texts and pictures: a mod without game files.
static int from_data(Plan *p) {
    const ModArchiveList *l = p->list;
    int manifests = 0;
    for (int i = 0; i < l->n; i++) {
        if (l->entry[i].dir || strcmp(base_of(low_of(p, i)), "mod.json")) continue;
        manifests++;
        const char *name = l->entry[i].name, *base = base_of(name);
        snprintf(p->root, sizeof p->root, "%.*s", base > name ? (int)(base - name) - 1 : 0, name);
    }
    if (manifests != 1) return 0;
    char low_root[1024], to[1100];
    snprintf(low_root, sizeof low_root, "%s", p->root);
    lower(low_root);
    for (int i = 0; i < l->n; i++)
        if (!l->entry[i].dir && !in_root(p, i, low_root, to, sizeof to) && !beside_data(low_of(p, i), low_root)) return 0;
    for (int i = 0; i < l->n; i++) p->out->what[i] = l->entry[i].dir ? MOD_LAYOUT_DIR : MOD_LAYOUT_LEFT_DOC;
    p->has_root = 1;
    p->out->how = MOD_LAYOUT_DATA;
    return 1;
}

typedef struct { const char *name; int len, depth, files; } Top;   // a folder: the first len bytes of name
static int top_cmp(const char *a, int an, const char *b, int bn) {
    int c = memcmp(a, b, (size_t)(an < bn ? an : bn));
    return c ? c : an - bn;
}
static int by_name(const void *a, const void *b) {
    const Top *x = a, *y = b;
    return top_cmp(x->name, x->len, y->name, y->len);
}
static int by_depth(const void *a, const void *b) {
    const Top *x = a, *y = b;
    return x->depth != y->depth ? x->depth - y->depth : by_name(a, b);
}

// The folder with the most files of the game below it, into out->top. 1; 0 when no folder has any; -1 refused.
static int find_top(Plan *p) {
    const ModArchiveList *l = p->list;
    Top *tops = NULL;
    int n = 0, cap = 0;
    for (int i = 0; i < l->n; i++) {
        if (l->entry[i].dir) continue;
        const char *name = l->entry[i].name, *low = low_of(p, i);
        int depth = 0;
        for (const char *rest = low; rest; depth++) {   // the parts before rest as the top, rest as the path in the game
            const char *slash = strchr(rest, '/');
            int no = (!slash && doc_like(rest)) || (starts(rest, "exefs") && (!rest[5] || rest[5] == '/'));
            if (!no && in_game(rest, p->game)) {
                if (n == cap) {
                    Top *more = realloc(tops, (size_t)(cap = cap ? cap * 2 : 256) * sizeof *tops);
                    if (!more) return free(tops), refuse(p->out, MOD_LAYOUT_NO_MEMORY, ""), -1;
                    tops = more;
                }
                tops[n++] = (Top){name, rest > low ? (int)(rest - low) - 1 : 0, depth, 1};
            }
            rest = slash ? slash + 1 : NULL;
        }
    }
    if (!n) return free(tops), 0;
    // one entry a folder with its files, then only those with the most, sorted by name
    qsort(tops, (size_t)n, sizeof *tops, by_name);
    int k = 0, high = 0;
    for (int i = 0; i < n; i++) {
        if (k && !by_name(&tops[k - 1], &tops[i])) tops[k - 1].files++;
        else tops[k++] = tops[i];
    }
    for (int i = 0; i < k; i++) high = tops[i].files > high ? tops[i].files : high;
    for (int i = n = 0; i < k; i++)
        if (tops[i].files == high) tops[n++] = tops[i];
    // rivals: those not below another of them
    Top *rivals = malloc((size_t)n * sizeof *rivals);
    if (!rivals) return free(tops), refuse(p->out, MOD_LAYOUT_NO_MEMORY, ""), -1;
    int nr = 0;
    for (int i = 0; i < n; i++) {
        int below = 0;
        for (int len = tops[i].len; len > 0 && !below;) {
            do len--;
            while (len > 0 && tops[i].name[len] != '/');
            Top above = {tops[i].name, len, 0, 0};
            below = bsearch(&above, tops, (size_t)n, sizeof *tops, by_name) != NULL;
        }
        if (!below) rivals[nr++] = tops[i];
    }
    qsort(rivals, (size_t)nr, sizeof *rivals, by_depth);
    int result = 1;
    if (nr == 1) {
        snprintf(p->out->top, sizeof p->out->top, "%.*s", rivals[0].len, rivals[0].name);
    } else {
        p->out->choices = calloc((size_t)nr, sizeof *p->out->choices);
        for (int i = 0; p->out->choices && i < nr; i++) {
            char *c = p->out->choices[i] = malloc((size_t)rivals[i].len + 1);
            if (!c) break;
            memcpy(c, rivals[i].name, (size_t)rivals[i].len);
            c[rivals[i].len] = 0;
            p->out->nchoices++;
        }
        refuse(p->out, p->out->nchoices == nr ? MOD_LAYOUT_SEVERAL : MOD_LAYOUT_NO_MEMORY, "");
        result = -1;
    }
    free(rivals);
    free(tops);
    return result;
}

// Everything below out->top is the game's, but texts at its first level and exefs.
static void take_top(Plan *p) {
    const ModArchiveList *l = p->list;
    size_t n = strlen(p->out->top);
    for (int i = 0; i < l->n; i++) {
        if (l->entry[i].dir) continue;
        const char *name = l->entry[i].name, *low = low_of(p, i);
        if (n && (strncmp(name, p->out->top, n) || name[n] != '/')) {
            p->out->what[i] = (uint8_t)left_out(low);
            continue;
        }
        const char *rest = low + (n ? n + 1 : 0);
        if (!strchr(rest, '/') && doc_like(rest)) p->out->what[i] = MOD_LAYOUT_LEFT_DOC;
        else if (starts(rest, "exefs") && (!rest[5] || rest[5] == '/')) p->out->what[i] = MOD_LAYOUT_LEFT_EXEFS;
        else p->path[i] = name + (rest - low);
    }
    p->out->how = MOD_LAYOUT_MATCHED;
    p->has_root = 1;
    snprintf(p->root, sizeof p->root, "%s", p->out->top);
}

// What kind of file each path in the game is. targets: the placement files the archive has records for.
static int name_kinds(Plan *p) {
    const ModArchiveList *l = p->list;
    Top *targets = NULL;   // their folders, which are the placement files' paths without PLACEMENT_EXT
    int n = 0, cap = 0, ok = 1;
    for (int i = 0; i < l->n; i++)
        if (p->path[i] && is_placement(low_at(p, p->path[i]))) cap++;
    if (cap) ok = (targets = malloc((size_t)cap * sizeof *targets)) != NULL;
    for (int i = 0; ok && cap && i < l->n; i++) {
        if (!p->path[i] || !is_placement(low_at(p, p->path[i]))) continue;
        const char *g = low_at(p, p->path[i]);
        targets[n++] = (Top){g, (int)(strrchr(g, '/') - g), 0, 0};
    }
    if (n) qsort(targets, (size_t)n, sizeof *targets, by_name);
    for (int i = 0; ok && i < l->n; i++) {
        if (!p->path[i]) continue;
        const char *g = low_at(p, p->path[i]);
        int here = in_game(g, p->game), what = here ? MOD_LAYOUT_GAME : MOD_LAYOUT_NEW;
        p->out->matched += here;
        if (is_table(g)) what = MOD_LAYOUT_TABLE;
        else if (is_placement(g)) what = MOD_LAYOUT_PLACEMENT;
        else if (is_piece(g)) what = MOD_LAYOUT_PIECE;
        else if (is_paint(g)) what = MOD_LAYOUT_PAINT;
        else if (is_chart(g)) what = MOD_LAYOUT_CHART;
        else if (is_patch(g) && here) {
            // the game puts such a file together from the records and leaves the patch unused
            Top key = {g, (int)(strlen(g) - strlen(PLACEMENT_EXT PATCH_EXT)), 0, 0};
            int unused = n && ends(g, PLACEMENT_EXT PATCH_EXT) && bsearch(&key, targets, (size_t)n, sizeof *targets, by_name);
            what = unused ? MOD_LAYOUT_NEW : MOD_LAYOUT_PATCH;
        }
        p->out->what[i] = (uint8_t)what;
    }
    free(targets);
    return ok ? 1 : refuse(p->out, MOD_LAYOUT_NO_MEMORY, "");
}

// The picks: the mod's own files where the archive's folder of the mod is known, then the game's.
static int make_picks(Plan *p) {
    const ModArchiveList *l = p->list;
    ModLayout *o = p->out;
    char low_root[1024], to[1100];
    snprintf(low_root, sizeof low_root, "%s", p->root);
    lower(low_root);
    size_t bytes = 0, at = 0;
    for (int i = 0; i < l->n; i++) bytes += strlen(l->entry[i].name) + 8;
    o->text = malloc(bytes + 1);
    o->picks = malloc((size_t)(l->n ? l->n : 1) * sizeof *o->picks);
    if (!o->text || !o->picks) return refuse(o, MOD_LAYOUT_NO_MEMORY, "");
    for (int i = 0; i < l->n; i++) {
        if (l->entry[i].dir) continue;
        if (p->has_root && in_root(p, i, low_root, to, sizeof to)) o->what[i] = MOD_LAYOUT_ROOT;
        else if (p->path[i]) snprintf(to, sizeof to, "romfs/%s", p->path[i]);
        else continue;
        size_t n = strlen(to) + 1;
        o->picks[o->npicks++] = (ModArchivePick){i, memcpy(o->text + at, to, n)};
        at += n;
    }
    for (int i = 0; i < l->n; i++) o->count[o->what[i]]++;
    return 1;
}

// No path twice in any case, and no file where another needs a folder.
static int check_picks(ModLayout *o) {
    size_t bytes = 1;
    for (int i = 0; i < o->npicks; i++) bytes += strlen(o->picks[i].target) + 1;
    char *low = malloc(bytes), *at = low;
    const char **all = malloc((size_t)(o->npicks + 1) * sizeof *all);
    int ok = low && all;
    for (int i = 0; ok && i < o->npicks; i++) {
        size_t n = strlen(o->picks[i].target) + 1;
        all[i] = memcpy(at, o->picks[i].target, n);
        lower(at);
        at += n;
    }
    if (!ok) refuse(o, MOD_LAYOUT_NO_MEMORY, "");
    if (ok) qsort(all, (size_t)o->npicks, sizeof *all, by_text);
    for (int i = 1; ok && i < o->npicks; i++)
        if (!strcmp(all[i - 1], all[i])) ok = refuse(o, MOD_LAYOUT_TWICE, all[i]);
    for (int i = 0; ok && i < o->npicks; i++) {
        char path[1100];
        const char *key = path;
        snprintf(path, sizeof path, "%s", all[i]);
        for (char *slash; ok && (slash = strrchr(path, '/'));) {
            *slash = 0;
            if (bsearch(&key, all, (size_t)o->npicks, sizeof *all, by_text)) ok = refuse(o, MOD_LAYOUT_CLASH, path);
        }
    }
    free(low);
    free(all);
    return ok;
}

// Why an archive has nothing for the game: because it only wraps another one, or really nothing.
static int nothing(Plan *p) {
    int inner = -1;
    for (int i = 0; i < p->list->n; i++) {
        if (p->list->entry[i].dir) continue;
        const char *low = low_of(p, i);
        if (is_archive(low)) inner = i;
        else if (!doc_like(low)) return refuse(p->out, MOD_LAYOUT_NO_FILES, "");
    }
    return inner < 0 ? refuse(p->out, MOD_LAYOUT_NO_FILES, "") : refuse(p->out, MOD_LAYOUT_INNER, p->list->entry[inner].name);
}

static int plan(Plan *p, const char *top) {
    const ModArchiveList *l = p->list;
    ModLayout *o = p->out;
    int files = 0;
    const char **names = malloc((size_t)(l->n ? l->n : 1) * sizeof *names);   // the same entry twice
    if (!names) return refuse(o, MOD_LAYOUT_NO_MEMORY, "");
    for (int i = 0; i < l->n; i++) {
        names[i] = l->entry[i].name;
        files += !l->entry[i].dir;
    }
    qsort(names, (size_t)l->n, sizeof *names, by_text);
    const char *twice = NULL;
    for (int i = 1; i < l->n && !twice; i++)
        if (!strcmp(names[i - 1], names[i])) twice = names[i];
    free(names);
    if (twice) return refuse(o, MOD_LAYOUT_TWICE, twice);
    if (!files) return refuse(o, MOD_LAYOUT_EMPTY, "");
    int found = 0;
    if (top) {
        snprintf(o->top, sizeof o->top, "%s", top);
        found = strlen(top) < sizeof o->top;
        if (found) take_top(p);
    } else if (!(found = from_romfs(p))) {
        p->has_root = 0, p->root[0] = 0;
        if (from_data(p)) found = 1;
        else if ((found = find_top(p)) > 0) take_top(p);
    }
    if (found < 0) return 0;
    if (!found) return nothing(p);
    if (!name_kinds(p)) return 0;
    if (o->how == MOD_LAYOUT_MATCHED && !o->matched) return nothing(p);   // top was none of the choices
    if (!make_picks(p)) return 0;
    int game_files = 0;
    for (int k = MOD_LAYOUT_GAME; k < MOD_LAYOUT_KINDS; k++) game_files += o->count[k];
    if (!game_files && o->how != MOD_LAYOUT_DATA) return nothing(p);
    return check_picks(o);
}

int mod_layout_plan(const ModArchiveList *list, const ModLayoutGame *game, const char *top, ModLayout *out) {
    memset(out, 0, sizeof *out);
    // The list's names in one block, as mod_archive_list leaves them: a copy in lowercase answers at the same offsets.
    size_t bytes = 0;
    for (int i = 0; i < list->n; i++) bytes += strlen(list->entry[i].name) + 1;
    Plan *p = calloc(1, sizeof *p);
    out->what = calloc((size_t)list->n + 1, 1);
    if (!p || !out->what || !(p->low = malloc(bytes + 1)) || !(p->path = calloc((size_t)list->n + 1, sizeof *p->path))) {
        if (p) free(p->low);
        free(p);
        return refuse(out, MOD_LAYOUT_NO_MEMORY, "");
    }
    p->list = list, p->game = game, p->out = out;
    if (bytes) memcpy(p->low, list->names, bytes);
    for (int i = 0; i < list->n; i++) lower(p->low + (list->entry[i].name - list->names));
    int ok = plan(p, top);
    free(p->low);
    free(p->path);
    free(p);
    return ok;
}

void mod_layout_free(ModLayout *p) {
    for (int i = 0; i < p->nchoices; i++) free(p->choices[i]);
    free(p->choices);
    free(p->what);
    free(p->picks);
    free(p->text);
    memset(p, 0, sizeof *p);
}

int mod_layout_needs_look(const ModLayout *p) {
    int more = p->count[MOD_LAYOUT_LEFT_OUTSIDE];
    for (int k = MOD_LAYOUT_TABLE; k < MOD_LAYOUT_KINDS; k++) more += p->count[k];
    return p->how == MOD_LAYOUT_MATCHED || more != 0;
}
