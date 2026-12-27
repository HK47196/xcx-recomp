// Old names of a mod's settings (runtime/mod_was.h).
#include "mod_was.h"
#include "folder_json.h"
#include "platform/platform.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char from[65]; int to; } Value;
typedef struct {
    char key[65];
    int field, option;            // option: -1 for a setting's old name, else key is that option's
    int age;                      // 1: the newest
    int count;
    Value values[MOD_WAS_VALUES];
} Name;
struct ModWas { Name *n; int count, room; };

typedef struct {
    ModWas *w;
    const ModView *page;
    ModWasNote note;
    void *ctx;
    char where[160];
    int skips;
    unsigned seen[MOD_FIELD_MAX];   // listed in "was" already: bit 0 the setting, bit 1 + n its option n
} Reader;
_Static_assert(MOD_ENUM_MAX < 32, "Reader.seen has a bit for each option");

static void skipped(Reader *r, const char *why) {
    if (r->note && r->skips < MOD_WAS_NOTES) r->note(r->ctx, r->where, why);
    if (r->note && r->skips == MOD_WAS_NOTES) r->note(r->ctx, "was", "more entries are skipped, not listed here");
    r->skips += r->skips <= MOD_WAS_NOTES;
}
static int id_ok(const char *s) {
    if (s[0] < 'a' || s[0] > 'z' || strlen(s) > 64) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '-' || *s == '.')) return 0;
    return 1;
}
static int option_of(const ModField *f, const char *id) {
    for (int i = 0; i < f->option_count; i++)
        if (!strcmp(f->options[i].id, id)) return i;
    return -1;
}
static int field_of(const ModView *page, const char *id) {
    for (int i = 0; i < page->field_count; i++)
        if (!strcmp(page->fields[i].id, id)) return i;
    return -1;
}
static int whole(const char *s, long long *out) {
    char *end;
    if (*s != '-' && (*s < '0' || *s > '9')) return 0;
    errno = 0;
    *out = strtoll(s, &end, 10);
    return !errno && end != s && !*end;
}
// What a player's file or "values" calls a value, as the field has it: true, 5, an option's id.
static int value_of(const ModField *f, const char *s, int *out) {
    long long n;
    if (f->type == MOD_ENUM) return (*out = option_of(f, s)) >= 0;
    if (f->type == MOD_BOOL) return *out = !strcmp(s, "true"), *out || !strcmp(s, "false");
    if (!whole(s, &n) || n < f->minimum || n > f->maximum) return 0;
    return *out = (int)n, 1;
}

// The next value as text: a string's, or a number, true or false as written.
static int scalar(FolderJson *j, char *out, size_t cap) {
    const char first = folder_json_peek(j), *at = j->p;
    if (first == '"') return folder_json_string(j, out, cap) && out[0];
    folder_json_skip(j);
    const size_t n = (size_t)(j->p - at);
    out[0] = 0;
    if (j->bad || !n || n >= cap || *at == '{' || *at == '[' || *at == 'n') return 0;
    memcpy(out, at, n);
    out[n] = 0;
    return 1;
}
static void read_values(Reader *r, FolderJson *j, Name *n) {
    char from[65], to[65];
    if (!folder_json_opens(j, '{')) { skipped(r, "\"values\" is not an object"); return; }
    while (folder_json_member(j, from, sizeof from)) {
        const int got = scalar(j, to, sizeof to);
        int v = 0, twice = 0;
        if (j->bad) return;
        for (int i = 0; i < n->count; i++) twice |= !strcmp(n->values[i].from, from);
        if (n->count == MOD_WAS_VALUES) skipped(r, "\"values\" holds 16 at most; the rest is left out");
        else if (!from[0] || twice) skipped(r, "\"values\" has an old value that is empty, too long or there twice");
        else if (!got || !value_of(&r->page->fields[n->field], to, &v))
            skipped(r, "\"values\" has a new value the setting doesn't have");
        else {
            snprintf(n->values[n->count].from, sizeof n->values[0].from, "%s", from);
            n->values[n->count++].to = v;
        }
    }
}
// One entry of a list of old names: a name, or for a setting {"key": ..., "values": ...}.
static void read_name(Reader *r, FolderJson *j, int field, int option, int age) {
    Name n;
    memset(&n, 0, sizeof n);
    n.field = field, n.option = option, n.age = age;
    if (option < 0 && folder_json_peek(j) == '{') {
        char key[16];
        for (folder_json_open(j, '{'); folder_json_member(j, key, sizeof key);) {
            if (!strcmp(key, "key")) folder_json_string(j, n.key, sizeof n.key);
            else if (!strcmp(key, "values")) read_values(r, j, &n);
            else folder_json_skip(j);
        }
    } else folder_json_string(j, n.key, sizeof n.key);
    if (j->bad) return;
    if (age > MOD_WAS_NAMES) {
        if (age == MOD_WAS_NAMES + 1) skipped(r, "8 old names at most; the rest is left out");
        return;
    }
    if (!id_ok(n.key)) { skipped(r, "an old name is not an id"); return; }
    const int used = option < 0 ? field_of(r->page, n.key) : option_of(&r->page->fields[field], n.key);
    if (used >= 0 && !(option < 0 && used == field)) {
        skipped(r, option < 0 ? "an old name is still a setting of the page" : "an old name is still an option of the setting");
        return;
    }
    ModWas *w = r->w;
    for (int i = 0; i < w->count; i++) {
        const Name *o = &w->n[i];
        // two settings may come from one old setting; an old option can only have become one
        if (o->field != field || strcmp(o->key, n.key) || (o->option < 0) != (option < 0)) continue;
        skipped(r, "an old name is there twice");
        return;
    }
    if (w->count == w->room) {
        Name *more = realloc(w->n, (size_t)(w->room + 8) * sizeof *more);
        if (!more) return;
        w->n = more, w->room += 8;
    }
    w->n[w->count++] = n;
}
static void read_settings(Reader *r, FolderJson *j) {
    char key[140];
    while (folder_json_member(j, key, sizeof key)) {
        snprintf(r->where, sizeof r->where, "was.settings.%s", key);
        // "<setting>", else "<setting>.<option>": ids of a version 1 page may have a dot of their own
        int field = field_of(r->page, key), option = -1;
        for (char *dot = strchr(key, '.'); field < 0 && dot; dot = strchr(dot + 1, '.')) {
            *dot = 0;
            const int f = field_of(r->page, key);
            if (f >= 0 && (option = option_of(&r->page->fields[f], dot + 1)) >= 0) field = f;
            *dot = '.';
        }
        if (field < 0) {
            skipped(r, "the page has no such setting or option");
            folder_json_skip(j);
        } else if (r->seen[field] & 1u << (option + 1)) {
            skipped(r, "there twice; the first counts");
            folder_json_skip(j);
        } else if (!folder_json_opens(j, '[')) skipped(r, "not a list of old names");
        else
            for (int age = 1; folder_json_item(j); age++) read_name(r, j, field, option, age);
        if (field >= 0) r->seen[field] |= 1u << (option + 1);
    }
}
// Whether the text has "was" anywhere, read or not.
static int names_was(const char *p, size_t n) {
    for (const char *end = p + n; (p = memchr(p, '"', (size_t)(end - p))); p++)
        if (end - p >= 5 && !memcmp(p, "\"was\"", 5)) return 1;
    return 0;
}
ModWas *mod_was_parse(const char *json, size_t n, const ModView *page, ModWasNote note, void *ctx) {
    Reader r = {.w = calloc(1, sizeof(ModWas)), .page = page, .note = note, .ctx = ctx, .where = "was"};
    if (!r.w) return NULL;
    FolderJson j = folder_json(json, n);
    char key[16];
    int seen = 0;
    for (folder_json_open(&j, '{'); folder_json_member(&j, key, sizeof key);) {
        if (strcmp(key, "was")) { folder_json_skip(&j); continue; }
        snprintf(r.where, sizeof r.where, "was");
        if (seen++) { skipped(&r, "there twice; the first counts"); folder_json_skip(&j); continue; }
        if (!folder_json_opens(&j, '{')) { skipped(&r, "not an object"); continue; }
        while (folder_json_member(&j, key, sizeof key)) {
            snprintf(r.where, sizeof r.where, "was.%s", key);
            if (strcmp(key, "settings")) { skipped(&r, "unknown key"); folder_json_skip(&j); }
            else if (folder_json_opens(&j, '{')) read_settings(&r, &j);
            else skipped(&r, "not an object");
        }
    }
    if (!folder_json_end(&j)) {
        // said whatever else was: it costs every name
        if (note && (seen || names_was(json, n))) note(ctx, "was", "mod.json can't be read to its end; no old name is used");
        r.w->count = 0;
    }
    if (r.w->count) return r.w;
    mod_was_free(r.w);
    return NULL;
}
void mod_was_free(ModWas *w) {
    if (w) free(w->n);
    free(w);
}

int mod_was_value(const ModWas *w, const ModView *page, int field, const char *key, const char *text, int *value, int *fits) {
    const ModField *f = &page->fields[field];
    const Name *name = NULL;
    *fits = 0;
    for (int i = 0; i < w->count && !name; i++)
        if (w->n[i].field == field && w->n[i].option < 0 && !strcmp(w->n[i].key, key)) name = &w->n[i];
    if (!name && strcmp(f->id, key)) return 0;
    const int age = name ? name->age : 1;
    if (!text[0] || !strchr("bie", text[0]) || text[1] != ':') return age;
    const char type = text[0], *plain = text + 2;
    if (type == 'b') {
        if (strcmp(plain, "0") && strcmp(plain, "1")) return age;
        plain = plain[0] == '1' ? "true" : "false";
    }
    for (int i = 0; name && i < name->count; i++)
        if (!strcmp(name->values[i].from, plain)) return *value = name->values[i].to, *fits = 1, age;
    if (type != (f->type == MOD_ENUM ? 'e' : f->type == MOD_BOOL ? 'b' : 'i')) return age;
    long long n;
    if (value_of(f, plain, value)) *fits = 1;
    else if (type == 'i' && name && whole(plain, &n)) *value = n < f->minimum ? f->minimum : f->maximum, *fits = 1;
    for (int i = 0; type == 'e' && !*fits && i < w->count; i++)
        if (w->n[i].field == field && w->n[i].option >= 0 && !strcmp(w->n[i].key, plain)) *value = w->n[i].option, *fits = 1;
    return age;
}
int mod_was_named(const ModWas *w, const char *key) {
    for (int i = 0; i < w->count; i++)
        if (w->n[i].option < 0 && !strcmp(w->n[i].key, key)) return 1;
    return 0;
}

// ---- the mods' files
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *romfs_mods_dir(void);
#define JSON_MAX (1024 * 1024)   // mod_page.c reads no bigger one

static void say(void *id, const char *where, const char *why) { rt_log("mods: %s/mod.json: %s: %s", (const char *)id, where, why); }
static ModWas *open_names(const ModView *page, int quiet) {
    char path[1300], id[65];
    int64_t size = 0, time = 0;
    uint64_t n = 0;
    const char *dir = romfs_mods_dir();
    if (!dir || snprintf(path, sizeof path, "%s/%s/mod.json", dir, page->id) >= (int)sizeof path) return NULL;
    if (!plat_file_stat(path, &size, &time) || size > JSON_MAX) return NULL;
    char *text = (char *)plat_file_read(path, &n);
    if (!text) return NULL;
    snprintf(id, sizeof id, "%s", page->id);
    ModWas *w = mod_was_parse(text, (size_t)n, page, quiet ? NULL : say, id);
    free(text);
    return w;
}
void mod_was_install(void) {
    static const ModSettingsNames names = {open_names, mod_was_value, mod_was_named, mod_was_free};
    mod_settings_names(&names);
}
