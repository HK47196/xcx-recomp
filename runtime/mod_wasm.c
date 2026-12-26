// The logic of WebAssembly mods (mod_wasm.h), as an engine of the mod runtime (mod_engine.h).
#include "mod_wasm.h"
#include "mod_data_pages.h"
#include "mod_engine.h"
#include "mod_state.h"
#include "platform/platform.h"
#include "wasm_kit.h"
#include "wasm_lib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { START_STEPS = 1000000 };   // of a module's own start code

typedef struct {
    char id[65], sha[65];
    void *lib;
    const WasmModApi *api;
    ModEngineAsk ask;
    void *mod;
    int8_t handler[MOD_ON_ALL];   // its place in api->handlers, -1 none
    const char *refused;          // why the runtime said no in this call
    int early;                    // it was told that the game has not started
    int nsets;
    uint32_t pages, set[MOD_FIELD_MAX];
    char set_name[MOD_FIELD_MAX][65];
} Script;
static Script *scripts[MOD_LIMIT];

// ---- Settings: the page of the mod's mod.json. On or off: 1 or 0; a choice: its place in the list, from 0
static int settings_changed(void *script) {
    static ModView page;
    Script *s = script;
    const uint32_t version = mod_data_pages_version();   // before the read it stands for
    if (version == s->pages) return 0;
    s->pages = version;
    if (mod_data_page(s->id, &page) != 1) return 0;
    int n = 0, changed = 0;
    for (; n < page.field_count && n < MOD_FIELD_MAX; n++) {
        const ModField *f = &page.fields[n];
        const uint32_t v = (uint32_t)(f->next_start ? f->start_value : f->value);
        changed |= n >= s->nsets || strcmp(s->set_name[n], f->id) || s->set[n] != v;
        snprintf(s->set_name[n], sizeof s->set_name[n], "%s", f->id);
        s->set[n] = v;
    }
    changed |= n != s->nsets;
    s->nsets = n;
    return changed;
}

// ---- What the module asks for
static int answer(void *script, const WasmModAsk *k, uint32_t *out) {
    Script *s = script;
    if (k->what == WASM_ASK_SETTING) {
        for (int i = 0; i < s->nsets; i++)
            if (strlen(s->set_name[i]) == k->len && !memcmp(s->set_name[i], k->text, k->len)) return *out = s->set[i], 1;
    }   // one the page does not have: the runtime says so
    // The mods start before the game has registered what it can do (rt_boot): until then every mod that requires something counts as left
    // out (mod_game_let_in), which each .wasm mod does. The log says so once here, instead of a refusal without a reason.
    const int game = k->what == WASM_ASK_FLAG || k->what == WASM_ASK_VALUE || k->what == WASM_ASK_SET_FLAG || k->what == WASM_ASK_GIVE || k->what == WASM_ASK_TOAST;
    if (game && !mod_capabilities_ready()) {
        static const char line[] = "asks for flags, values or actions before the game has started: 0 (wait for an event)";
        uint32_t none;
        if (!s->early++) s->ask(s->mod, &(WasmModAsk){.what = WASM_ASK_LOG, .text = line, .len = sizeof line - 1}, &none);
        return *out = 0, 1;
    }
    s->refused = s->ask(s->mod, k, out);
    return !s->refused;
}

static int stopped(const Script *s, int code, int steps, char *why, size_t cap) {
    static const char *const traps[] = {[1] = "read or wrote outside its memory", [2] = "divided to a number that does not fit", [3] = "divided by zero",
                                        [4] = "turned a number into one that does not fit", [5] = "stopped itself (unreachable)",
                                        [6] = "called a function that is not there", [10] = "called itself too deep"};
    const char *t = code > 0 && code < (int)(sizeof traps / sizeof *traps) ? traps[code] : NULL;
    if (code == WASM_MOD_OUT_OF_STEPS) snprintf(why, cap, "step limit exceeded: %d %s", steps, steps == START_STEPS ? "at its start" : "an event");
    else if (code == WASM_MOD_REFUSED) snprintf(why, cap, "%s", s->refused ? s->refused : "refused");
    else if (code == WASM_MOD_BAD_POINTER) snprintf(why, cap, "gave the game an address outside its memory");
    else if (code == WASM_MOD_NO_MEMORY) snprintf(why, cap, "had no memory left on this PC");
    else if (code == WASM_MOD_NO_STACK) snprintf(why, cap, "was called with too little stack left");
    else if (t) snprintf(why, cap, "%s", t);
    else snprintf(why, cap, "stopped (%d)", code);
    return 0;
}

// ---- The engine
static int start(void *script, char *why, size_t cap) {
    Script *s = script;
    s->api->host(answer, s);
    settings_changed(s);
    const int code = s->api->start(START_STEPS);
    return code ? stopped(s, code, START_STEPS, why, cap) : 1;
}

static int call(void *script, int on, const ModGameEvent *e, uint32_t seq, char *why, size_t cap) {
    static const char *const names[WASM_FIELDS] = {[WASM_FIELD_ROW] = "row", [WASM_FIELD_FAMILY] = "family", [WASM_FIELD_KIND] = "kind",
                                                   [WASM_FIELD_ZONE] = "zone", [WASM_FIELD_FROM] = "from"};
    Script *s = script;
    uint32_t fields[WASM_FIELDS] = {0};
    if (e) {
        fields[WASM_FIELD_SEQ] = seq, fields[WASM_FIELD_TIME] = (uint32_t)(e->fired_ns / 1000000u);
        for (int i = 0; i < e->n; i++)
            for (int k = 0; k < WASM_FIELDS; k++)
                if (names[k] && !strcmp(names[k], e->field[i])) fields[k] = e->value[i];
    }
    s->refused = NULL;
    const int code = s->api->call(s->handler[on], fields, MOD_WASM_STEPS);
    if (!code) return 1;
    return stopped(s, code, MOD_WASM_STEPS, why, cap);
}

static int hears(void *script, int on) { return ((const Script *)script)->handler[on] >= 0; }
static size_t memory(void *script) { return ((const Script *)script)->api->memory(); }

static void close_script(void *script) {
    Script *s = script;
    for (int i = 0; i < MOD_LIMIT; i++)
        if (scripts[i] == s) scripts[i] = NULL;
    s->api->end(), plat_lib_close(s->lib);
    free(s);
}

// "on_enemy_defeated" is the handler of "enemy.defeated". -1: of nothing this build knows.
static int handler_of(const char *name) {
    static const struct { const char *name; int on; } own[] = {{"init", MOD_ON_INIT}, {"on_started", MOD_ON_STARTED}, {"on_settings_changed", MOD_ON_SETTINGS}};
    char event[32];
    for (int i = 0; i < 3; i++)
        if (!strcmp(name, own[i].name)) return own[i].on;
    if (strncmp(name, "on_", 3) || snprintf(event, sizeof event, "%s", name + 3) >= (int)sizeof event) return -1;
    char *dot = strchr(event, '_');
    if (dot) *dot = '.';
    const int kind = mod_game_kind(event);
    return kind ? MOD_ON_GAME + kind : -1;
}

static void *open_script(const ModPackage *p, ModEngineAsk ask, void *mod, char *why, size_t cap) {
    Script *s = calloc(1, sizeof *s);
    const char *no = "out of memory";
    int at = 0;
    while (at < MOD_LIMIT && scripts[at]) at++;
    if (s && at < MOD_LIMIT) {
        snprintf(s->id, sizeof s->id, "%s", p->id);
        wasm_hash(p->source, p->source_size, s->sha);
        s->ask = ask, s->mod = mod, s->pages = ~0u;
        for (int i = 0; i < MOD_LIMIT; i++)   // the system loads one file once: the two would share one memory
            if (scripts[i] && !strcmp(scripts[i]->sha, s->sha)) {
                snprintf(why, cap, "its script is the same file as %s's", scripts[i]->id);
                free(s);
                return NULL;
            }
        s->lib = wasm_lib_open(s->sha, &s->api, &no);
    }
    if (!s || !s->lib) {
        snprintf(why, cap, "%s", no);
        free(s);
        return NULL;
    }
    memset(s->handler, -1, sizeof s->handler);
    for (int i = 0; s->api->handlers[i]; i++) {
        const int on = handler_of(s->api->handlers[i]);
        if (on >= 0) s->handler[on] = (int8_t)i;
    }
    return scripts[at] = s;
}

void mod_wasm_init(void) {
    static const ModEngine engine = {open_script, start, call, hears, settings_changed, memory, close_script};
    mod_runtime_engine(&engine);
}
