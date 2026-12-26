// Mod rules (mod_rules.h): a mod's "logic" compiled at load and run on the mod events.
//
// Why it is safe to run on the game's threads: a rule is a fixed list of comparisons and actions with no loop, so an
// event costs at most MOD_RULES_MAX rules of MOD_RULE_CONDS + MOD_RULE_ACTS steps per mod, whatever the mod says. The
// work under the lock is that, plus at most one mod state read per flag the rules name and one write per kept value that
// changed (a short lock in mod_state.c each); actions on the game go to the action queue (mod_events.c), and once the
// queue refuses one, that mod's queued actions stop for the rest of the event. Everything a
// rule reads is the event's copy, its own values or the mod state, so the same events give the same results on every PC,
// chance included: a roll is a hash of the save's seed and the rule, never a clock. The rules listen only to the event
// kinds a loaded mod's rules name (and save.loaded), so with no rules the game watch behind the events stays idle.
//
// Answers (what the game asks mods, mod_rules.h) are added up and published under the same lock whenever one may have
// changed: after an event, when a mod comes or goes, when a save's values are in place. A hook only reads the sum.
#include "mod_rules.h"
#include "host.h"
#include "mod_events.h"
#include "mod_ids.h"
#include "mod_state.h"
#include "mod_status.h"
#include "mod_text.h"
#include "ov.h"
#include "platform/platform.h"
#include "romfs_mods.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A value's or text's name: the mod id rule's letters, a letter first, at most 47 bytes; never "event." first, which a
// rule reads as an event's field.
static int name_ok(const char *s, size_t n) {
    if (!n || n >= 48 || s[0] < 'a' || s[0] > 'z' || (n >= 6 && !memcmp(s, "event.", 6))) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '_' || s[i] == '.'))
            return 0;
    return 1;
}

// ---- Questions
static const struct { const char *name; uint32_t most; } questions[MOD_QUESTIONS] = {
    [MOD_Q_CHEST_BONUS] = {"chest-bonus", 30},   // runtime/chest_roll.c: points on each chest rank's chance
};
static _Atomic uint32_t answer_now[MOD_QUESTIONS];

static int question_of(const char *s, size_t n) {
    for (int q = 0; q < MOD_QUESTIONS; q++)
        if (strlen(questions[q].name) == n && !memcmp(questions[q].name, s, n)) return q;
    return -1;
}
int mod_question(const char *name) { return name ? question_of(name, strlen(name)) : -1; }
uint32_t mod_answer(int q) {
    return q >= 0 && q < MOD_QUESTIONS ? atomic_load_explicit(&answer_now[q], memory_order_relaxed) : 0;
}

// ---- The compiled form
enum { O_LIT, O_VAL, O_EV, O_FLAG };
typedef struct { uint8_t k; uint32_t v; } Opnd;
enum { C_NZ, C_EQ, C_NE, C_LT, C_LE, C_GT, C_GE, C_CHANCE };
typedef struct { uint8_t op, neg; Opnd a, b; } Cond;
enum { A_SET, A_ADD, A_SUB, A_FLAG, A_GIVE, A_TOAST };
typedef struct { uint8_t verb, has_x; uint16_t target; Opnd x, y, z; } Act;
typedef struct {
    uint32_t on;   // a bit per event kind
    uint8_t nc, nd, ne;
    Cond c[MOD_RULE_CONDS];
    Act d[MOD_RULE_ACTS], e[MOD_RULE_ACTS];
} Rule;
enum { LANGS = 10, TEXT_MAX = MOD_ACT_TEXT };
typedef struct { char key[48]; int n; char lang[LANGS][12]; char text[LANGS][TEXT_MAX]; } Text;
typedef struct { char name[48], key[56]; uint32_t max; uint8_t keep; } ValDef;   // key: "logic/<name>" in the mod state
typedef struct { char name[48]; int n; uint32_t from[MOD_RULES_TABLE_ROWS], to[MOD_RULES_TABLE_ROWS]; } Table;
typedef struct { int8_t given, val, table; } Ans;   // table: -1 none

typedef struct {
    char owner[64];   // its mod.json's "id" (runtime/mod_state.c, mod_id_ok: up to 63 bytes)
    ValDef vals[MOD_RULES_VALUES];
    uint32_t cur[MOD_RULES_VALUES];
    int nvals;
    Table tables[MOD_RULES_TABLES];
    int ntables;
    Ans ans[MOD_QUESTIONS];
    int nans;
    Text texts[MOD_RULES_TEXTS];
    int ntexts;
    char flags[MOD_RULES_FLAGS][96];   // the flag names its rules use
    int nflags;
    Rule rules[MOD_RULES_MAX];
    int nrules;
    uint8_t chance;         // a rule rolls a chance: the save's seed is read (and made once)
    uint8_t started;        // its values are the ones of the save the game holds (start_values)
    uint32_t started_loads; // mod_state_save_loads() when it started: another save's values once that moves
    uint32_t on;            // the event kinds its rules run on
    uint64_t hash;          // of its "logic" text: loaded again unchanged, it keeps its state
    size_t len;
    uint32_t seed, evals;   // chance: the save's seed, and the events this logic has run on since the load
    // during one event: each flag read once, each kept value written once at the end
    uint32_t flag_now[MOD_RULES_FLAGS], flag_read, dirty;
    uint8_t refused;   // the action queue refused one: its queued actions stop until the next event
} Logic;
_Static_assert(MOD_RULES_FLAGS <= 32 && MOD_RULES_VALUES <= 32, "a bit per flag and per value");
_Static_assert(MOD_RULES_MODS >= ROMFS_MODS_MAX, "every enabled mod may carry rules");

static PlatMutex rlock = PLAT_MUTEX_INIT;
static Logic *logics[MOD_RULES_MODS];
static int nlogics;
// The scripts' answers, under rlock. off: its mod was on as a game-file mod and is switched off now.
static struct { char owner[64]; int question; uint32_t value; int off; } scripted[MOD_RULES_SCRIPT_ANSWERS];
static int nscripted;
// under rlock: the ids that have been on as game-file mods since the start, and whether they are now
static struct { char id[64]; int on; } data_mods[4 * ROMFS_MODS_MAX];
static int ndata_mods;
static atomic_uint mods_generation;   // mod_rules_mods_generation
static atomic_uint listening;   // the event kinds the rules listen to: added as logics need them, never taken back

// ---- Event fields: each event's fields by name, at the index of mod_events.h's a[]
static int field_of(uint32_t kind, const char *f, size_t n) {
    const char *name;
    for (int i = 0; (name = mod_event_field(kind, i)); i++)
        if (strlen(name) == n && !memcmp(name, f, n)) return i;
    return -1;
}

// ---- A small JSON reader over the text (no copies but texts)
typedef struct { const char *p, *end; int bad, depth; } J;
static void jws(J *j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t')) j->p++;
}
static int jlit(J *j, char ch) {
    jws(j);
    if (j->p < j->end && *j->p == ch) return j->p++, 1;
    return 0;
}
// A string's raw bytes between its quotes; escapes left in (esc says if there are any).
static int jstr(J *j, const char **s, size_t *n, int *esc) {
    if (!jlit(j, '"')) return 0;
    const char *b = j->p;
    int e = 0;
    while (j->p < j->end && *j->p != '"') {
        if (*j->p == '\\') e = 1, j->p++;
        if ((unsigned char)*j->p < 0x20) return j->bad = 1, 0;
        j->p++;
    }
    if (j->p >= j->end) return j->bad = 1, 0;
    *s = b, *n = (size_t)(j->p - b), j->p++;
    if (esc) *esc = e;
    return 1;
}
static int jnum(J *j, uint32_t *v) {
    jws(j);
    uint64_t x = 0;
    const char *b = j->p;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9' && x <= 0xffffffffull) x = x * 10 + (uint64_t)(*j->p++ - '0');
    if (j->p == b || x > 0xffffffffull || (j->p < j->end && (*j->p == '.' || *j->p == 'e' || *j->p == 'E'))) return 0;
    *v = (uint32_t)x;
    return 1;
}
static void jskip(J *j);
static void jskip_body(J *j, char close) {
    if (jlit(j, close)) return;
    do {
        if (close == '}') {
            const char *s; size_t n;
            if (!jstr(j, &s, &n, NULL) || !jlit(j, ':')) { j->bad = 1; return; }
        }
        jskip(j);
    } while (!j->bad && jlit(j, ','));
    if (!jlit(j, close)) j->bad = 1;
}
static void jskip(J *j) {
    jws(j);
    if (j->p >= j->end || j->depth > 32) { j->bad = 1; return; }
    const char ch = *j->p, *s; size_t n;
    j->depth++;
    if (ch == '"') jstr(j, &s, &n, NULL);
    else if (ch == '{') j->p++, jskip_body(j, '}');
    else if (ch == '[') j->p++, jskip_body(j, ']');
    else {   // a bare token (true, null, -1.5E+3): anything up to a delimiter, as runtime/mod_state.c's reader takes it
        const char *b = j->p;
        while (j->p < j->end && *j->p && !strchr(",}]: \t\r\n", *j->p)) j->p++;
        if (j->p == b) j->bad = 1;
    }
    j->depth--;
}
// The next member of an object: its key. *first is 1 before the first.
static int jmember(J *j, int *first, const char **k, size_t *kn) {
    if (jlit(j, '}')) return 0;
    if (!*first && !jlit(j, ',')) return j->bad = 1, 0;
    *first = 0;
    if (!jstr(j, k, kn, NULL) || !jlit(j, ':')) return j->bad = 1, 0;
    return 1;
}
static int jeq(const char *s, size_t n, const char *w) { return strlen(w) == n && !memcmp(s, w, n); }

// ---- Compiling
typedef struct {
    Logic *L;
    const ModManifest *man;   // its mod.json: the flags a rule may name (NULL: not checked)
    char *err;
    size_t cap;
    int failed;
    int rule, fail_rule;   // the rule being read (1 on, 0 outside the rules), and the one the first error is in
} Ctx;

#define FAIL(x, ...) do { if (!(x)->failed) snprintf((x)->err, (x)->cap, __VA_ARGS__), (x)->fail_rule = (x)->rule; \
                          (x)->failed = 1; } while (0)

static int val_index(const Logic *L, const char *s, size_t n) {
    for (int i = 0; i < L->nvals; i++)
        if (jeq(s, n, L->vals[i].name)) return i;
    return -1;
}
static void val_list(const Logic *L, char *out, size_t cap) {   // "kind, chain" for an error, "... and 12 more" when long
    enum { TAIL = 16 };   // room for " and 32 more"
    size_t o = 0;
    out[0] = 0;
    if (!L->nvals) { snprintf(out, cap, "none"); return; }
    for (int i = 0; i < L->nvals; i++) {
        if (o + strlen(L->vals[i].name) + 2 + TAIL > cap) { snprintf(out + o, cap - o, " and %d more", L->nvals - i); return; }
        o += (size_t)snprintf(out + o, cap - o, "%s%s", i ? ", " : "", L->vals[i].name);
    }
}

// A rule's text in tokens: words ([a-z0-9._:/-]+: a name, or a number in decimal or lower-case 0x hex) and comparison
// signs, spaces or not.
enum { TOKS = 6 };
typedef struct { const char *s; size_t n; int op; } Tok;
static int tokens(const char *s, size_t n, Tok *t, const char **bad) {
    int k = 0;
    for (size_t i = 0; i < n;) {
        const char c = s[i];
        if (c == ' ') { i++; continue; }
        if (k == TOKS) return *bad = s + i, -1;
        if (c == '=' || c == '!' || c == '<' || c == '>') {
            size_t m = i + 1 < n && s[i + 1] == '=' ? 2 : 1;
            if ((c == '=' || c == '!') && m == 1) return *bad = s + i, -1;   // = and ! alone are no sign
            t[k].s = s + i, t[k].n = m, t[k].op = 1, k++, i += m;
            continue;
        }
        const size_t b = i;
        while (i < n && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || (s[i] && strchr("._:/-", s[i]))))
            i++;
        if (i == b) return *bad = s + i, -1;
        t[k].s = s + b, t[k].n = i - b, t[k].op = 0, k++;
    }
    return k;
}

static int number(const Tok *t, uint32_t *v) {
    uint64_t x = 0;
    size_t i = 0;
    int hex = t->n > 2 && t->s[0] == '0' && t->s[1] == 'x';
    if (hex) i = 2;
    if (i >= t->n) return 0;
    for (; i < t->n; i++) {
        char c = t->s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return 0;
        x = x * (hex ? 16 : 10) + (uint64_t)d;
        if (x > 0xffffffffull) return 0;
    }
    *v = (uint32_t)x;
    return 1;
}

// A flag a rule names: its index in the logic's list, added on first use; it must be one its mod.json declares.
static int flag_index(Ctx *x, const char *s, size_t n, const char *where) {
    Logic *L = x->L;
    for (int i = 0; i < L->nflags; i++)
        if (jeq(s, n, L->flags[i])) return i;
    if (n >= sizeof L->flags[0]) { FAIL(x, "%s: a flag name is at most %d bytes", where, (int)sizeof L->flags[0] - 1); return -1; }
    if (L->nflags == MOD_RULES_FLAGS) { FAIL(x, "%s: more than %d flags", where, MOD_RULES_FLAGS); return -1; }
    int declared = !x->man;
    for (int i = 0; x->man && i < x->man->n && !declared; i++)
        declared = x->man->decls[i].kind == BDAT_ID_FLAG && jeq(s, n, x->man->decls[i].name);
    if (!declared) { FAIL(x, "%s: \"%.*s\" is no flag in this mod.json's \"flags\"", where, (int)n, s); return -1; }
    memcpy(L->flags[L->nflags], s, n);
    L->flags[L->nflags][n] = 0;
    return L->nflags++;
}

// An operand; where says what is being read for the error ("rule 3, if 1 \"...\"").
static int operand(Ctx *x, const Tok *t, uint32_t on, Opnd *o, const char *where) {
    if (t->op) { FAIL(x, "%s: \"%.*s\" where a number, value or event field goes", where, (int)t->n, t->s); return 0; }
    if (number(t, &o->v)) { o->k = O_LIT; return 1; }
    if (t->n > 6 && !memcmp(t->s, "event.", 6)) {
        int f = -1;
        for (uint32_t k = 1; k < MOD_EV_KINDS; k++) {
            if (!(on >> k & 1)) continue;
            const int g = field_of(k, t->s + 6, t->n - 6);
            if (g < 0 || (f >= 0 && g != f)) {
                FAIL(x, "%s: %s has no field \"%.*s\"", where, mod_event_name(k), (int)(t->n - 6), t->s + 6);
                return 0;
            }
            f = g;
        }
        o->k = O_EV, o->v = (uint32_t)f;
        return 1;
    }
    if (t->n > 5 && !memcmp(t->s, "flag:", 5)) {
        const int f = flag_index(x, t->s + 5, t->n - 5, where);
        if (f < 0) return 0;
        o->k = O_FLAG, o->v = (uint32_t)f;
        return 1;
    }
    const int v = val_index(x->L, t->s, t->n);
    if (v < 0) {
        char names[200];
        val_list(x->L, names, sizeof names);
        FAIL(x, "%s: \"%.*s\" is no value of this mod (values: %s)", where, (int)t->n, t->s, names);
        return 0;
    }
    o->k = O_VAL, o->v = (uint32_t)v;
    return 1;
}

static int condition(Ctx *x, const char *s, size_t n, uint32_t on, Cond *c, const char *where) {
    Tok t[TOKS];
    const char *bad = NULL;
    int k = tokens(s, n, t, &bad);
    memset(c, 0, sizeof *c);
    if (k < 0) { FAIL(x, "%s: can't read it at \"%.*s\"", where, (int)(s + n - bad), bad); return 0; }
    int i = 0;
    if (k > 0 && !t[0].op && jeq(t[0].s, t[0].n, "not")) c->neg = 1, i = 1;
    if (k - i == 2 && !t[i].op && jeq(t[i].s, t[i].n, "chance")) {
        if (!number(&t[i + 1], &c->a.v) || c->a.v > 100) { FAIL(x, "%s: chance takes a number from 0 to 100", where); return 0; }
        c->op = C_CHANCE;
        x->L->chance = 1;
        return 1;
    }
    if (k - i == 1) { c->op = C_NZ; return operand(x, &t[i], on, &c->a, where); }
    if (k - i != 3 || !t[i + 1].op) {
        FAIL(x, "%s: a condition is \"A == B\" (== != < <= > >=), one operand, \"not ...\" or \"chance N\"", where);
        return 0;
    }
    static const char *const ops[] = {"==", "!=", "<", "<=", ">", ">="};   // in the order of C_EQ ... C_GE
    for (int o = 0; o < (int)(sizeof ops / sizeof *ops); o++)
        if (jeq(t[i + 1].s, t[i + 1].n, ops[o])) c->op = (uint8_t)(C_EQ + o);
    if (c->op == C_NZ) { FAIL(x, "%s: \"%.*s\" is no comparison", where, (int)t[i + 1].n, t[i + 1].s); return 0; }
    return operand(x, &t[i], on, &c->a, where) && operand(x, &t[i + 2], on, &c->b, where);
}

static int text_index(const Logic *L, const char *s, size_t n) {
    for (int i = 0; i < L->ntexts; i++)
        if (jeq(s, n, L->texts[i].key)) return i;
    return -1;
}

// A number written in a give: checked now against what mod_action_item takes (an operand read at run time is checked
// when it runs).
static int give_range(Ctx *x, const Opnd *o, uint32_t lo, uint32_t hi, uint32_t not, const char *what, const char *where) {
    if (o->k != O_LIT || (o->v >= lo && o->v <= hi && o->v != not)) return 1;
    FAIL(x, "%s: the item %s %u is out of range (type 1-63 but 27, id 1-8191, count 1-99)", where, what, o->v);
    return 0;
}

static int action(Ctx *x, const char *s, size_t n, uint32_t on, Act *a, const char *where) {
    Tok t[TOKS];
    const char *bad = NULL;
    int k = tokens(s, n, t, &bad);
    memset(a, 0, sizeof *a);
    if (k < 0) { FAIL(x, "%s: can't read it at \"%.*s\"", where, (int)(s + n - bad), bad); return 0; }
    if (k < 2 || t[0].op) { FAIL(x, "%s: an action starts with set, add, sub, flag, give or toast", where); return 0; }
    if (jeq(t[0].s, t[0].n, "set") || jeq(t[0].s, t[0].n, "add") || jeq(t[0].s, t[0].n, "sub")) {
        a->verb = t[0].s[0] == 's' ? (t[0].s[1] == 'e' ? A_SET : A_SUB) : A_ADD;
        if (k != 3) { FAIL(x, "%s: \"%.*s <value> <number or operand>\"", where, (int)t[0].n, t[0].s); return 0; }
        const int v = val_index(x->L, t[1].s, t[1].n);
        if (v < 0) {
            char names[200];
            val_list(x->L, names, sizeof names);
            FAIL(x, "%s: \"%.*s\" is no value of this mod (values: %s)", where, (int)t[1].n, t[1].s, names);
            return 0;
        }
        a->target = (uint16_t)v, a->has_x = 1;
        return operand(x, &t[2], on, &a->x, where);
    }
    if (jeq(t[0].s, t[0].n, "flag")) {
        if (k != 3) { FAIL(x, "%s: \"flag <name> <number or operand>\"", where); return 0; }
        const int f = flag_index(x, t[1].s, t[1].n, where);
        if (f < 0) return 0;
        a->verb = A_FLAG, a->target = (uint16_t)f, a->has_x = 1;
        return operand(x, &t[2], on, &a->x, where);
    }
    if (jeq(t[0].s, t[0].n, "give")) {
        if (k != 4) { FAIL(x, "%s: \"give <item type> <item id> <count>\"", where); return 0; }
        a->verb = A_GIVE;
        return operand(x, &t[1], on, &a->x, where) && operand(x, &t[2], on, &a->y, where) && operand(x, &t[3], on, &a->z, where) &&
               give_range(x, &a->x, 1, 63, 27, "type", where) && give_range(x, &a->y, 1, 8191, 0, "id", where) &&
               give_range(x, &a->z, 1, 99, 0, "count", where);
    }
    if (jeq(t[0].s, t[0].n, "toast")) {
        if (k != 2 && k != 3) { FAIL(x, "%s: \"toast <text> [number or operand]\"", where); return 0; }
        const int i = text_index(x->L, t[1].s, t[1].n);
        if (i < 0) { FAIL(x, "%s: \"%.*s\" is no text of this mod (\"texts\")", where, (int)t[1].n, t[1].s); return 0; }
        a->verb = A_TOAST, a->target = (uint16_t)i, a->has_x = k == 3;
        return k == 2 || operand(x, &t[2], on, &a->x, where);
    }
    FAIL(x, "%s: \"%.*s\" is no action of this build (set, add, sub, flag, give, toast); a newer build's needs its capability in \"requires\"", where, (int)t[0].n, t[0].s);
    return 0;
}

static uint32_t events_of(Ctx *x, J *j, const char *where) {
    uint32_t on = 0;
    const char *s; size_t n;
    int list = jlit(j, '[');
    do {
        if (!jstr(j, &s, &n, NULL)) { FAIL(x, "%s: \"on\" names an event or a list of them", where); return 0; }
        char name[48];
        snprintf(name, sizeof name, "%.*s", (int)(n < sizeof name - 1 ? n : sizeof name - 1), s);
        const int k = mod_event_kind(name);
        if (!k) {
            char all[160];
            size_t o = 0;
            for (uint32_t e = 1; e < MOD_EV_KINDS && o < sizeof all; e++)
                o += (size_t)snprintf(all + o, sizeof all - o, "%s%s", e > 1 ? ", " : "", mod_event_name(e));
            FAIL(x, "%s: \"%s\" is no event of this build (%s); a newer build's needs its capability in \"requires\"", where, name, all);
            return 0;
        }
        on |= 1u << k;
    } while (list && jlit(j, ','));
    if (list && !jlit(j, ']')) { FAIL(x, "%s: \"on\" list not closed", where); return 0; }
    return on;
}

enum { QUOTE = 80 };   // the bytes of a condition or action quoted in an error
// A list of conditions or actions; which is "if", "do" or "else".
static int string_list(Ctx *x, J *j, const char *which, int rule, uint32_t on, Rule *r) {
    const char *s; size_t n;
    int count = 0, esc;
    if (!jlit(j, '[')) { FAIL(x, "rule %d: \"%s\" is a list of texts", rule, which); return 0; }
    if (jlit(j, ']')) return 1;
    do {
        if (!jstr(j, &s, &n, &esc)) { FAIL(x, "rule %d: \"%s\" is a list of texts", rule, which); return 0; }
        char where[200];
        snprintf(where, sizeof where, "rule %d, %s %d \"%.*s\"", rule, which, count + 1, (int)(n < QUOTE ? n : QUOTE), s);
        const int cap = which[0] == 'i' ? MOD_RULE_CONDS : MOD_RULE_ACTS;
        if (count == cap) { FAIL(x, "rule %d: more than %d in \"%s\"", rule, cap, which); return 0; }
        if (esc) { FAIL(x, "%s: no backslashes in a rule", where); return 0; }
        int ok = which[0] == 'i' ? condition(x, s, n, on, &r->c[count], where)
               : action(x, s, n, on, which[0] == 'd' ? &r->d[count] : &r->e[count], where);
        if (!ok) return 0;
        count++;
    } while (jlit(j, ','));
    if (!jlit(j, ']')) { FAIL(x, "rule %d: \"%s\" list not closed", rule, which); return 0; }
    if (which[0] == 'i') r->nc = (uint8_t)count;
    else if (which[0] == 'd') r->nd = (uint8_t)count;
    else r->ne = (uint8_t)count;
    return 1;
}

static int rules_list(Ctx *x, J *j) {
    if (!jlit(j, '[')) { FAIL(x, "\"rules\" is a list"); return 0; }
    if (jlit(j, ']')) return 1;
    do {
        if (x->L->nrules == MOD_RULES_MAX) { FAIL(x, "more than %d rules", MOD_RULES_MAX); return 0; }
        const int idx = x->L->nrules + 1;
        x->rule = idx;
        Rule *r = &x->L->rules[x->L->nrules];
        memset(r, 0, sizeof *r);
        if (!jlit(j, '{')) { FAIL(x, "rule %d is not an object", idx); return 0; }
        // "on" first, wherever it is: the fields the other parts read depend on it
        const char *start = j->p, *k; size_t kn;
        int first = 1;
        while (jmember(j, &first, &k, &kn)) {
            char where[32];
            snprintf(where, sizeof where, "rule %d", idx);
            if (jeq(k, kn, "on")) r->on = events_of(x, j, where);
            else jskip(j);
            if (x->failed) return 0;
        }
        if (j->bad) { FAIL(x, "rule %d is not readable as JSON", idx); return 0; }
        if (!r->on) { FAIL(x, "rule %d: no \"on\"", idx); return 0; }
        const char *after = j->p;
        j->p = start, first = 1;
        while (jmember(j, &first, &k, &kn)) {
            if (jeq(k, kn, "if")) string_list(x, j, "if", idx, r->on, r);
            else if (jeq(k, kn, "do")) string_list(x, j, "do", idx, r->on, r);
            else if (jeq(k, kn, "else")) string_list(x, j, "else", idx, r->on, r);
            else if (jeq(k, kn, "on")) jskip(j);
            else { FAIL(x, "rule %d: \"%.*s\" is not a part of a rule (on, if, do, else)", idx, (int)kn, k); return 0; }
            if (x->failed) return 0;
        }
        j->p = after;
        if (!r->nd && !r->ne) { FAIL(x, "rule %d does nothing (no \"do\" or \"else\")", idx); return 0; }
        x->L->on |= r->on;
        x->L->nrules++;
        x->rule = 0;
    } while (jlit(j, ','));
    if (!jlit(j, ']')) { FAIL(x, "\"rules\" list not closed"); return 0; }
    return 1;
}

static int values_obj(Ctx *x, J *j) {
    const char *k, *s; size_t kn, n;
    int first = 1;
    if (!jlit(j, '{')) { FAIL(x, "\"values\" is an object of names"); return 0; }
    while (jmember(j, &first, &k, &kn)) {
        if (!name_ok(k, kn)) {
            FAIL(x, "value \"%.*s\": a name is a lower case letter, then lower case letters, digits, '-', '_' and '.' (47 bytes"
                    " at most)", (int)kn, k);
            return 0;
        }
        if (val_index(x->L, k, kn) >= 0) { FAIL(x, "value \"%.*s\" twice", (int)kn, k); return 0; }
        if (x->L->nvals == MOD_RULES_VALUES) { FAIL(x, "more than %d values", MOD_RULES_VALUES); return 0; }
        ValDef *v = &x->L->vals[x->L->nvals];
        memset(v, 0, sizeof *v);
        memcpy(v->name, k, kn);
        snprintf(v->key, sizeof v->key, "logic/%s", v->name);
        v->max = UINT32_MAX;
        int f2 = 1;
        const char *k2; size_t kn2;
        if (!jlit(j, '{')) { FAIL(x, "value \"%s\" is an object ({} for none)", v->name); return 0; }
        while (jmember(j, &f2, &k2, &kn2)) {
            if (jeq(k2, kn2, "keep")) {
                if (!jstr(j, &s, &n, NULL) || (!jeq(s, n, "save") && !jeq(s, n, "load"))) {
                    FAIL(x, "value \"%s\": \"keep\" is \"save\" (or \"load\", the default)", v->name);
                    return 0;
                }
                v->keep = jeq(s, n, "save");
            } else if (jeq(k2, kn2, "max")) {
                if (!jnum(j, &v->max)) {
                    FAIL(x, "value \"%s\": \"max\" is a whole number from 0 to 4294967295 in plain digits", v->name);
                    return 0;
                }
            } else { FAIL(x, "value \"%s\": \"%.*s\" is not a part of a value (keep, max)", v->name, (int)kn2, k2); return 0; }
        }
        if (j->bad) return 0;
        x->L->nvals++;
    }
    return !j->bad;
}

// A text in each language: 1 to TEXT_MAX - 1 bytes of UTF-8 with no control character, counting each {n} as the 10
// digits the largest number takes, so a toast's text is never cut.
static int texts_obj(Ctx *x, J *j) {
    enum { N_GROWS = 10 - 3 };   // "{n}" filled with 4294967295
    const char *k, *s; size_t kn, n;
    int first = 1, esc;
    if (!jlit(j, '{')) { FAIL(x, "\"texts\" is an object of names"); return 0; }
    while (jmember(j, &first, &k, &kn)) {
        if (!name_ok(k, kn)) { FAIL(x, "text \"%.*s\": not a name", (int)kn, k); return 0; }
        if (text_index(x->L, k, kn) >= 0) { FAIL(x, "text \"%.*s\" twice", (int)kn, k); return 0; }
        if (x->L->ntexts == MOD_RULES_TEXTS) { FAIL(x, "more than %d texts", MOD_RULES_TEXTS); return 0; }
        Text *t = &x->L->texts[x->L->ntexts];
        memset(t, 0, sizeof *t);
        memcpy(t->key, k, kn);
        int f2 = 1;
        const char *k2; size_t kn2;
        if (!jlit(j, '{')) { FAIL(x, "text \"%s\" is an object of languages ({\"en\": \"...\"})", t->key); return 0; }
        while (jmember(j, &f2, &k2, &kn2)) {
            if (t->n == LANGS) { FAIL(x, "text \"%s\": more than %d languages", t->key, LANGS); return 0; }
            if (!kn2 || kn2 >= sizeof t->lang[0]) {
                FAIL(x, "text \"%s\": a language code is 1 to %d bytes", t->key, (int)sizeof t->lang[0] - 1);
                return 0;
            }
            for (int l = 0; l < t->n; l++)
                if (jeq(k2, kn2, t->lang[l])) { FAIL(x, "text \"%s\": %s twice", t->key, t->lang[l]); return 0; }
            if (!jstr(j, &s, &n, &esc)) { FAIL(x, "text \"%s\", %.*s: a string", t->key, (int)kn2, k2); return 0; }
            char *o = t->text[t->n];
            size_t w = 0, grows = 0;
            for (size_t i = 0; i < n && w < TEXT_MAX; i++) {
                if (s[i] == '\\') {
                    i++;   // jstr saw to it that a character follows
                    if (s[i] != '"' && s[i] != '\\') { FAIL(x, "text \"%s\": only \\\" and \\\\ are escapes here", t->key); return 0; }
                }
                if (w == TEXT_MAX - 1) { w = TEXT_MAX; break; }   // too long
                o[w++] = s[i];
            }
            if (w < TEXT_MAX) o[w] = 0;
            for (const char *p = o; w < TEXT_MAX && (p = strstr(p, "{n}")); p += 3) grows += N_GROWS;
            if (!w || w + grows > TEXT_MAX - 1) {
                FAIL(x, "text \"%s\", %.*s: 1 to %d bytes, each {n} counted as 10", t->key, (int)kn2, k2, TEXT_MAX - 1);
                return 0;
            }
            if (!mod_text_valid(o, w)) { FAIL(x, "text \"%s\", %.*s: not UTF-8, or a control character", t->key, (int)kn2, k2); return 0; }
            memcpy(t->lang[t->n], k2, kn2);
            t->n++;
        }
        if (j->bad) return 0;
        if (!t->n) { FAIL(x, "text \"%s\" has no language", t->key); return 0; }
        x->L->ntexts++;
    }
    return !j->bad;
}

static int tables_obj(Ctx *x, J *j) {
    const char *k; size_t kn;
    int first = 1;
    if (!jlit(j, '{')) { FAIL(x, "\"tables\" is an object of names"); return 0; }
    while (jmember(j, &first, &k, &kn)) {
        if (!name_ok(k, kn)) { FAIL(x, "table \"%.*s\": not a name", (int)kn, k); return 0; }
        for (int i = 0; i < x->L->ntables; i++)
            if (jeq(k, kn, x->L->tables[i].name)) { FAIL(x, "table \"%.*s\" twice", (int)kn, k); return 0; }
        if (x->L->ntables == MOD_RULES_TABLES) { FAIL(x, "more than %d tables", MOD_RULES_TABLES); return 0; }
        Table *t = &x->L->tables[x->L->ntables];
        memset(t, 0, sizeof *t);
        memcpy(t->name, k, kn);
        if (!jlit(j, '[')) { FAIL(x, "table \"%s\" is a list of [from, answer] rows", t->name); return 0; }
        do {
            if (t->n == MOD_RULES_TABLE_ROWS) { FAIL(x, "table \"%s\": more than %d rows", t->name, MOD_RULES_TABLE_ROWS); return 0; }
            if (!jlit(j, '[') || !jnum(j, &t->from[t->n]) || !jlit(j, ',') || !jnum(j, &t->to[t->n]) || !jlit(j, ']')) {
                FAIL(x, "table \"%s\", row %d: [from, answer], two whole numbers", t->name, t->n + 1);
                return 0;
            }
            if (t->n ? t->from[t->n] <= t->from[t->n - 1] : t->from[0] != 0) {
                FAIL(x, "table \"%s\", row %d: the first row starts at 0 and each row's \"from\" is higher than the last",
                     t->name, t->n + 1);
                return 0;
            }
            t->n++;
        } while (jlit(j, ','));
        if (!jlit(j, ']')) { FAIL(x, "table \"%s\" not closed", t->name); return 0; }
        x->L->ntables++;
    }
    return !j->bad;
}

static int answers_obj(Ctx *x, J *j) {
    const char *k, *s; size_t kn, n;
    int first = 1;
    if (!jlit(j, '{')) { FAIL(x, "\"answers\" is an object of names"); return 0; }
    while (jmember(j, &first, &k, &kn)) {
        const int q = question_of(k, kn);
        if (q < 0) {
            FAIL(x, "answer \"%.*s\": the game asks no such question in this build; a newer build's needs its capability in"
                    " \"requires\"", (int)kn, k);
            return 0;
        }
        if (x->L->ans[q].given) { FAIL(x, "answer \"%.*s\" twice", (int)kn, k); return 0; }
        int val = -1, table = -1, f2 = 1;
        const char *k2; size_t kn2;
        if (!jlit(j, '{')) { FAIL(x, "answer \"%.*s\" is an object ({\"from\": value})", (int)kn, k); return 0; }
        while (jmember(j, &f2, &k2, &kn2)) {
            const int from = jeq(k2, kn2, "from");
            if (!from && !jeq(k2, kn2, "through")) {
                FAIL(x, "answer \"%.*s\": \"%.*s\" is not a part of an answer (from, through)", (int)kn, k, (int)kn2, k2);
                return 0;
            }
            if (!jstr(j, &s, &n, NULL)) {
                FAIL(x, "answer \"%.*s\": \"%.*s\" names a %s", (int)kn, k, (int)kn2, k2, from ? "value" : "table");
                return 0;
            }
            int *found = from ? &val : &table;
            *found = from ? val_index(x->L, s, n) : -1;
            for (int i = 0; !from && i < x->L->ntables; i++)
                if (jeq(s, n, x->L->tables[i].name)) *found = i;
            if (*found < 0) {
                FAIL(x, "answer \"%.*s\": \"%.*s\" is no %s of this mod", (int)kn, k, (int)n, s, from ? "value" : "table");
                return 0;
            }
        }
        if (j->bad) return 0;
        if (val < 0) { FAIL(x, "answer \"%.*s\" has no \"from\"", (int)kn, k); return 0; }
        x->L->ans[q] = (Ans){.given = 1, .val = (int8_t)val, .table = (int8_t)table};
        x->L->nans++;
    }
    return !j->bad;
}

// The parts in the order they depend on each other: values, tables and texts before what names them. A pass that
// can't step over another pass's part stops there: that part's own pass says what is wrong with it.
static int compile(Ctx *x, const char *json, size_t n) {
    static const struct { const char *name; int (*reader)(Ctx *, J *); } parts[] = {
        {"values", values_obj}, {"tables", tables_obj}, {"texts", texts_obj}, {"answers", answers_obj}, {"rules", rules_list}};
    enum { PASSES = sizeof parts / sizeof *parts };
    for (int pass = 0; pass < PASSES; pass++) {
        J j = {json, json + n, 0, 0};
        const char *k; size_t kn;
        int first = 1;
        if (!jlit(&j, '{')) { FAIL(x, "\"logic\" is an object"); return 0; }
        while (jmember(&j, &first, &k, &kn)) {
            if (!jeq(k, kn, parts[pass].name)) {
                int known = 0;
                for (int i = 0; i < PASSES; i++) known |= jeq(k, kn, parts[i].name);
                if (!known) { FAIL(x, "\"%.*s\" is not a part of \"logic\" (values, tables, texts, answers, rules)", (int)kn, k); return 0; }
                jskip(&j);
                if (j.bad) break;
                continue;
            }
            const int ok = parts[pass].reader(x, &j);
            if (!ok || x->failed) { FAIL(x, "\"%s\" is not readable as JSON", parts[pass].name); return 0; }
        }
        if (j.bad && pass == PASSES - 1) { FAIL(x, "\"logic\" is not readable as JSON"); return 0; }

    }
    return 1;
}

// ---- Running
static uint64_t mix(uint64_t z) {   // splitmix64's finalizer
    z += 0x9e3779b97f4a7c15ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static uint32_t read_op(Logic *L, const Opnd *o, const ModEvent *e) {
    switch (o->k) {
    case O_LIT: return o->v;
    case O_VAL: return L->cur[o->v];
    case O_EV: return e->a[o->v];
    case O_FLAG:   // read once an event: a flag the rules set changes only at the frame's safe point anyway
        if (!(L->flag_read >> o->v & 1)) {
            L->flag_now[o->v] = 0;
            mod_state_flag_value(L->owner, L->flags[o->v], &L->flag_now[o->v]);
            L->flag_read |= 1u << o->v;
        }
        return L->flag_now[o->v];
    }
    return 0;
}

static int holds(Logic *L, const Cond *c, const ModEvent *e, int rule, int ci) {
    int r;
    const uint32_t a = c->op == C_CHANCE ? 0 : read_op(L, &c->a, e), b = c->op <= C_NZ ? 0 : read_op(L, &c->b, e);
    switch (c->op) {
    case C_NZ: r = a != 0; break;
    case C_EQ: r = a == b; break;
    case C_NE: r = a != b; break;
    case C_LT: r = a < b; break;
    case C_LE: r = a <= b; break;
    case C_GT: r = a > b; break;
    case C_GE: r = a >= b; break;
    default:   // chance: the save's seed, the rule and this logic's event count, never a clock
        r = mix((uint64_t)L->seed << 32 ^ (uint64_t)L->evals << 12 ^ (uint64_t)rule << 4 ^ (uint64_t)ci) % 100 < c->a.v;
    }
    return r ^ c->neg;
}

static const char *game_lang(void) {
    const char *c = ov_language();
    return c && *c ? c : "en";
}

// The text of a toast in the game's language: the same code, the code's language alone ("fr-CA" -> "fr"), English, or
// the first the mod gives; {n} filled with the number.
static void toast_text(const Text *t, int has_n, uint32_t n, char *out, size_t cap) {
    const char *lang = game_lang();
    int pick = -1;
    for (int i = 0; i < t->n && pick < 0; i++)
        if (!strcmp(t->lang[i], lang)) pick = i;
    const size_t base = strcspn(lang, "-");
    for (int i = 0; i < t->n && pick < 0; i++)
        if (strlen(t->lang[i]) == base && !memcmp(t->lang[i], lang, base)) pick = i;
    for (int i = 0; i < t->n && pick < 0; i++)
        if (!strcmp(t->lang[i], "en")) pick = i;
    const char *s = t->text[pick < 0 ? 0 : pick];
    size_t o = 0;
    for (; *s && o + 1 < cap; s++) {
        if (has_n && s[0] == '{' && s[1] == 'n' && s[2] == '}') {
            int w = snprintf(out + o, cap - o, "%u", n);
            o += w > 0 && (size_t)w < cap - o ? (size_t)w : 0;
            s += 2;
            continue;
        }
        out[o++] = *s;
    }
    out[o] = 0;
}

static void act(Logic *L, const Act *a, const ModEvent *e) {
    if (a->verb >= A_FLAG && L->refused) return;   // the queue refused one of this event's: the rest would be too
    const uint32_t x = a->has_x ? read_op(L, &a->x, e) : 0;
    switch (a->verb) {
    case A_SET: case A_ADD: case A_SUB: {
        uint32_t *v = &L->cur[a->target];
        const uint32_t max = L->vals[a->target].max;
        const uint64_t r = a->verb == A_SET ? x : a->verb == A_ADD ? (uint64_t)*v + x : (*v > x ? *v - x : 0);
        const uint32_t now = r > max ? max : (uint32_t)r;
        if (now != *v && L->vals[a->target].keep) L->dirty |= 1u << a->target;   // written once, after the event
        *v = now;
        break;
    }
    case A_FLAG: L->refused = !mod_action_flag(L->owner, L->flags[a->target], x); break;
    case A_GIVE: L->refused = !mod_action_item(L->owner, read_op(L, &a->x, e), read_op(L, &a->y, e), read_op(L, &a->z, e)); break;
    case A_TOAST: {
        char text[TEXT_MAX];
        toast_text(&L->texts[a->target], a->has_x, x, text, sizeof text);
        L->refused = !mod_action_toast(L->owner, text);
        break;
    }
    }
}

static void run(Logic *L, const ModEvent *e) {
    const uint32_t bit = 1u << e->kind;
    if (!(L->on & bit) || !L->started) return;
    L->evals++;   // the events this logic runs on alone: its rolls don't depend on other mods
    L->flag_read = 0, L->refused = 0;
    for (int i = 0; i < L->nrules; i++) {
        const Rule *r = &L->rules[i];
        if (!(r->on & bit)) continue;
        int all = 1;
        for (int c = 0; c < r->nc && all; c++) all = holds(L, &r->c[c], e, i, c);
        const Act *list = all ? r->d : r->e;
        const int n = all ? r->nd : r->ne;
        for (int a = 0; a < n; a++) act(L, &list[a], e);
    }
    for (uint32_t d = L->dirty; d; d &= d - 1) {   // the kept values that changed, to the save's mod state
        const int v = __builtin_ctz(d);
        mod_state_set_value(L->owner, L->vals[v].key, L->cur[v]);
    }
    L->dirty = 0;
}

// A load: unkept values to 0, kept ones from the save's mod state, and for a logic that rolls chances the save's seed
// (logic/_seed, made once per save and kept).
static void start_values(Logic *L) {
    L->started = 1, L->started_loads = mod_state_save_loads();
    for (int v = 0; v < L->nvals; v++) {
        L->cur[v] = 0;
        if (L->vals[v].keep && mod_state_value(L->owner, L->vals[v].key, &L->cur[v]) && L->cur[v] > L->vals[v].max)
            L->cur[v] = L->vals[v].max;
    }
    L->evals = 0;
    L->seed = 0;
    if (L->chance && (!mod_state_value(L->owner, "logic/_seed", &L->seed) || !L->seed)) {
        L->seed = (uint32_t)mix(kern_now_ns() ^ (uint64_t)(uintptr_t)L) | 1;   // a new save's: made once, then kept
        mod_state_set_value(L->owner, "logic/_seed", L->seed);
    }
}

// Starts a logic whose values are not yet the save's: once the save's state is in place and has its owner (a mod
// turned on while a save is up is read by the mod state a moment after the rules load it). Until then it counts nothing.
// A logic started for another save than the one now in place starts again: a defeat on the game thread can come
// between a load and the save.loaded that mod_events_update fires a frame later.
static void start_when_ready(Logic *L, uint32_t save_loads) {
    if (L->started && L->started_loads != save_loads) L->started = 0;
    if (!L->started && mod_state_owner_on(L->owner)) start_values(L);
}

// ---- Answers
static atomic_int answering;        // how many answers the rules give (a script's depends on no event and no save)
static uint32_t published_loads;    // under rlock: the save load the published answers are of
static int unsettled;               // under rlock: a mod answers once its values are this save's

static uint32_t answer_of(const Logic *L, const Ans *a) {
    const uint32_t v = L->cur[a->val];
    if (a->table < 0) return v;
    const Table *t = &L->tables[a->table];
    int r = 0;
    while (r + 1 < t->n && v >= t->from[r + 1]) r++;
    return t->to[r];
}

// Under rlock, whenever an answer may have changed: each question's sum, ready to be read.
static void publish(void) {
    const uint32_t save_loads = mod_state_save_loads();
    uint64_t sum[MOD_QUESTIONS] = {0};
    int n = 0, wait = 0;
    for (int m = 0; m < nlogics; m++) {
        const Logic *L = logics[m];
        if (!L->nans) continue;
        n += L->nans;
        if (!L->started || L->started_loads != save_loads) { wait = 1; continue; }   // the values are not this save's (yet)
        for (int q = 0; q < MOD_QUESTIONS; q++)
            if (L->ans[q].given) sum[q] += answer_of(L, &L->ans[q]);
    }
    for (int i = 0; i < nscripted; i++)
        if (!scripted[i].off) sum[scripted[i].question] += scripted[i].value;
    for (int q = 0; q < MOD_QUESTIONS; q++)
        atomic_store_explicit(&answer_now[q], sum[q] < questions[q].most ? (uint32_t)sum[q] : questions[q].most, memory_order_relaxed);
    published_loads = save_loads, unsettled = wait;
    atomic_store(&answering, n);
}

// Every present, while a mod answers: after a load the answers are the new save's as soon as its values are in place,
// whether or not an event the mod listens to comes.
static void answers_settle(void) {
    if (!atomic_load(&answering)) return;
    const uint32_t save_loads = mod_state_save_loads();
    plat_mutex_lock(&rlock);
    if (save_loads != published_loads || unsettled) {
        const int same_play = mod_state_same_play();
        for (int i = 0; same_play && i < nlogics; i++)
            if (logics[i]->nans) start_when_ready(logics[i], save_loads);
        if (same_play || save_loads != published_loads) publish();
    }
    plat_mutex_unlock(&rlock);
}

// Under rlock: 1 on as a game-file mod, 0 switched off since the start, -1 never on as one (a script alone).
static int data_mod(const char *owner) {
    for (int i = 0; i < ndata_mods; i++)
        if (!strcmp(data_mods[i].id, owner)) return data_mods[i].on;
    return -1;
}

int mod_rules_mod_off(const char *owner) {
    plat_mutex_lock(&rlock);
    const int off = data_mod(owner) == 0;
    plat_mutex_unlock(&rlock);
    return off;
}
uint32_t mod_rules_mods_generation(void) { return atomic_load(&mods_generation); }

void mod_rules_capabilities(int on) {
    for (int q = 0; q < MOD_QUESTIONS; q++) {
        char name[64];
        snprintf(name, sizeof name, "answer-%s", questions[q].name);
        mod_capability_set(name, on);
    }
}

int mod_rules_script_answer(const char *owner, const char *name, uint32_t value) {
    const int q = mod_question(name);
    if (q < 0) return -1;
    if (!owner || strlen(owner) >= sizeof scripted[0].owner) return 0;
    plat_mutex_lock(&rlock);
    int i = 0;
    while (i < nscripted && (scripted[i].question != q || strcmp(scripted[i].owner, owner))) i++;
    const int fresh = i == nscripted, ok = i < MOD_RULES_SCRIPT_ANSWERS && data_mod(owner) != 0;
    if (ok && fresh) {
        snprintf(scripted[i].owner, sizeof scripted[i].owner, "%s", owner);
        scripted[i].question = q, scripted[i].off = 0, nscripted++;
    }
    if (ok && (fresh || scripted[i].value != value)) scripted[i].value = value, publish();
    plat_mutex_unlock(&rlock);
    return ok;
}

void mod_rules_script_drop(const char *owner) {
    plat_mutex_lock(&rlock);
    const int had = nscripted;
    for (int i = 0; i < nscripted;)
        if (!strcmp(scripted[i].owner, owner)) scripted[i] = scripted[--nscripted];
        else i++;
    if (nscripted != had) publish();
    plat_mutex_unlock(&rlock);
}

// Under rlock, when the enabled mods change: a script runs on until the game restarts, but once its mod is switched off its
// answer is left out, as its events and actions are (mod_game_let_in), and counts again when the mod is back on. A script
// without game files (never in the list) answers on.
static void scripted_mods_changed(void) {
    for (int i = 0; i < nscripted; i++) {
        const int on = data_mod(scripted[i].owner);
        if (on >= 0) scripted[i].off = !on;
    }
}

static void data_mod_is_on(const char *id) {   // under rlock
    int i = 0;
    while (i < ndata_mods && strcmp(data_mods[i].id, id)) i++;
    if (i == (int)(sizeof data_mods / sizeof *data_mods))   // full: the place of one that is off (fewer than that are on)
        for (i = 0; i < ndata_mods - 1 && data_mods[i].on;) i++;
    if (i == ndata_mods) ndata_mods++;
    snprintf(data_mods[i].id, sizeof data_mods[i].id, "%s", id), data_mods[i].on = 1;
}

static void on_event(const ModEvent *e, void *user) {
    (void)user;
    // A load under way: the values are the last save's. A save time the game moved itself (a fast travel, a wipe) is no
    // load: the event that comes with it counts.
    if (!mod_state_same_play()) return;
    const uint32_t save_loads = mod_state_save_loads();
    plat_mutex_lock(&rlock);
    for (int m = 0; m < nlogics; m++) {
        start_when_ready(logics[m], save_loads);
        run(logics[m], e);
    }
    if (atomic_load(&answering)) publish();
    plat_mutex_unlock(&rlock);
}

// The kinds a logic's rules run on, and save.loaded (its values start there): listened to from the first logic that
// names one. Like a Lua mod's (runtime/mod_game.c, mod_game_want), a kind once listened to stays on until the next
// start, even after every logic that named it is gone.
static void listen_for(uint32_t on) {
    on |= 1u << MOD_EV_SAVE_LOADED;
    for (uint32_t k = 1; k < MOD_EV_KINDS; k++) {
        const unsigned bit = 1u << k;
        if (!(on & bit) || (atomic_fetch_or(&listening, bit) & bit)) continue;
        // the listeners are full: the next change of the enabled mods tries again for every logic loaded
        if (!mod_events_listen(k, on_event, NULL)) atomic_fetch_and(&listening, ~bit);
    }
}


// ---- Loading and dropping
static uint64_t text_hash(const char *s, size_t n) {   // FNV-1a
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 0x100000001b3ull;
    return h;
}

static int logic_of(const char *owner) {   // under rlock: the owner's logic's index, -1 none
    for (int i = 0; i < nlogics; i++)
        if (!strcmp(logics[i]->owner, owner)) return i;
    return -1;
}

static void drop_logic(const char *owner) {
    plat_mutex_lock(&rlock);
    const int i = logic_of(owner);
    if (i >= 0) free(logics[i]), logics[i] = logics[--nlogics], publish();
    plat_mutex_unlock(&rlock);
}

// Compiles one owner's "logic" object (json[0..n) is the object, braces included); a flag its rules name must be one
// man's "flags" declares (man NULL: not checked). 2 when it is the text the owner has loaded now (kept as it is, values
// and rolls included); 1 with the compiled logic in *out, for install; 0 with the reason in err ("rule 3, if 1 \"chain
// >> 0\": ...") and the rule it is in (0: none) in *rule.
static int compile_logic(const char *owner, const ModManifest *man, const char *json, size_t n, char *err, size_t cap,
                         int *rule, Logic **out) {
    *out = NULL;
    err[0] = 0;
    *rule = 0;
    if (!owner || !owner[0] || strlen(owner) >= sizeof ((Logic *)0)->owner) { snprintf(err, cap, "no owner"); return 0; }
    uint64_t h = text_hash(json, n);   // and the flags its mod.json declares: a change there is checked again
    for (int d = 0; man && d < man->n; d++)
        if (man->decls[d].kind == BDAT_ID_FLAG) h = mix(h ^ text_hash(man->decls[d].name, strlen(man->decls[d].name)));
    plat_mutex_lock(&rlock);
    const int i = logic_of(owner), same = i >= 0 && logics[i]->hash == h && logics[i]->len == n;
    plat_mutex_unlock(&rlock);
    if (same) return 2;
    Logic *L = calloc(1, sizeof *L);
    if (!L) { snprintf(err, cap, "out of memory"); return 0; }
    snprintf(L->owner, sizeof L->owner, "%s", owner);
    Ctx x = {.L = L, .man = man, .err = err, .cap = cap};
    if (!compile(&x, json, n)) {
        *rule = x.fail_rule;
        free(L);
        return 0;
    }
    L->hash = h, L->len = n;
    *out = L;
    return 1;
}

// Puts a compiled logic in place of what its owner had: 1, or 0 when MOD_RULES_MODS others have one (L is freed).
static int install(Logic *L) {
    const uint32_t save_loads = mod_state_save_loads();
    if (mod_state_same_play()) start_when_ready(L, save_loads);   // loaded with a save in place: its kept values now
    const uint32_t on = L->on;
    plat_mutex_lock(&rlock);
    const int i = logic_of(L->owner);
    int ok = 1;
    if (i >= 0) free(logics[i]), logics[i] = L;
    else if (nlogics < MOD_RULES_MODS) logics[nlogics++] = L;
    else ok = 0;
    publish();
    plat_mutex_unlock(&rlock);
    if (!ok) free(L);
    else listen_for(on);
    return ok;
}

// compile_logic and install in one (the tests'): what owner had goes when the text doesn't load.
static int load_logic(const char *owner, const ModManifest *man, const char *json, size_t n, char *err, size_t cap,
                      int *rule) {
    char spare[8];
    int r;
    Logic *L;
    if (!err || !cap) err = spare, cap = sizeof spare;
    const int got = compile_logic(owner, man, json, n, err, cap, rule ? rule : &r, &L);
    if (got == 1 && !install(L)) { snprintf(err, cap, "more than %d mods with rules", MOD_RULES_MODS); return 0; }
    if (!got && owner) drop_logic(owner);
    return got;
}

uint32_t mod_rules_value(const char *owner, const char *name, int *found) {
    uint32_t v = 0;
    int f = 0;
    plat_mutex_lock(&rlock);
    const int i = logic_of(owner);
    if (i >= 0) {
        const int k = val_index(logics[i], name, strlen(name));
        if (k >= 0) v = logics[i]->cur[k], f = 1;
    }
    plat_mutex_unlock(&rlock);
    if (found) *found = f;
    return v;
}

// The "logic" of a mod's mod.json (folder: its folder under the mods' folder; the last "logic" when there are two, as
// runtime/mod_state.c takes the last of a key). 1 with logic found, 0 without, -1 when the file has a "logic" but it,
// or what follows it, does not read as JSON. A file that breaks before any "logic" counts as one without: the mod state
// reads the same file and leaves the whole mod out with its own log line. The logic is an object, which
// runtime/mod_json.h's reader of top-level strings and numbers does not give, so this reads the file with the rules' own
// reader; like runtime/mod_state.c it reads the whole file (only when the enabled mods change) and steps over a UTF-8
// byte order mark.
static int read_logic(const char *folder, char **text, const char **logic, size_t *n) {
    char path[1300];
    if (snprintf(path, sizeof path, "%s/%s/mod.json", romfs_mods_dir(), folder) >= (int)sizeof path) return 0;
    uint64_t size = 0;
    *text = (char *)plat_file_read(path, &size);
    if (!*text) return 0;
    J j = {*text, *text + size, 0, 0};
    if (size >= 3 && !memcmp(*text, "\xEF\xBB\xBF", 3)) j.p += 3;
    const char *k; size_t kn;
    int first = 1, found = 0;
    if (!jlit(&j, '{')) return 0;
    while (jmember(&j, &first, &k, &kn)) {
        if (jeq(k, kn, "logic")) {
            jws(&j);
            *logic = j.p;
            jskip(&j);
            *n = (size_t)(j.p - *logic);
            found = 1;
        } else jskip(&j);
    }
    return !found ? 0 : j.bad ? -1 : 1;
}

// The mods whose logic was left out, and the rule the error is in (0: not in one rule), for the line under each one's
// row in the F1 Mods tab (mod_status.h). A line lasts one mod state, so they are set again whenever it changes.
static struct { char folder[65]; int rule; } left_out[ROMFS_MODS_MAX];
static int nleft_out;
static void left_out_lines(void) {
    for (int i = 0; i < nleft_out; i++) {
        const int32_t rule = left_out[i].rule;
        mod_status_set(left_out[i].folder, rule ? UI_MODS_STATUS_RULES_LEFT_OUT_RULE : UI_MODS_STATUS_RULES_LEFT_OUT,
                       &rule, rule ? 1 : 0);
    }
}

void mod_rules_update(void) {
    static uint32_t gen_seen = ~0u, switches_seen = ~0u, loads_seen = ~0u;
    const uint32_t gen = romfs_mods_generation(), sw = mod_state_switches(), loads = mod_state_loads();
    if (gen == gen_seen && sw == switches_seen) {
        if (loads != loads_seen) loads_seen = loads, left_out_lines();   // another save: its own lines
        answers_settle();
        return;
    }
    gen_seen = gen, switches_seen = sw, loads_seen = loads;
    for (int i = 0; i < nleft_out; i++) mod_status_clear(left_out[i].folder);   // read again below
    nleft_out = 0;
    static char folders[ROMFS_MODS_MAX][65];
    static struct { char id[64], *text, err[300]; const char *logic; size_t len; int has, got, rule; Logic *L; } mods[ROMFS_MODS_MAX];
    static ModManifest man;
    const int n = romfs_mods_enabled(folders, ROMFS_MODS_MAX);
    // 1. every mod's logic compiled, its owner the "id" the mod state gives its folder; an id an earlier mod in the list
    // has is that mod's (the mod state leaves this one's state out)
    for (int i = 0; i < n; i++) {
        mods[i].text = NULL, mods[i].logic = NULL, mods[i].len = 0, mods[i].got = 0, mods[i].rule = 0, mods[i].L = NULL;
        mods[i].err[0] = 0;
        mod_ids_id_of(folders[i], mods[i].id);
        mods[i].has = read_logic(folders[i], &mods[i].text, &mods[i].logic, &mods[i].len);
        if (!mods[i].has) continue;
        int k = 0;
        while (k < i && strcmp(mods[k].id, mods[i].id)) k++;
        if (mods[i].has < 0) snprintf(mods[i].err, sizeof mods[i].err, "its \"logic\" or what follows it is not readable as JSON");
        else if (!mods[i].id[0] || mod_manifest_look(folders[i], &man) != 1)
            snprintf(mods[i].err, sizeof mods[i].err, "its mod.json can't be used (the log says why)");
        else if (k < i)
            snprintf(mods[i].err, sizeof mods[i].err, "its id %s is the mod's in %s", mods[i].id, folders[k]), mod_manifest_free(&man);
        else {
            mods[i].got = compile_logic(mods[i].id, &man, mods[i].logic, mods[i].len, mods[i].err, sizeof mods[i].err,
                                        &mods[i].rule, &mods[i].L);
            mod_manifest_free(&man);
        }
    }
    // 2. a mod turned off, or whose logic is gone or broken, takes its rules with it before the others load (a swap at
    // the limit); one loaded again replaces its own in 3
    static char gone[MOD_RULES_MODS][64];
    int ngone = 0;
    plat_mutex_lock(&rlock);
    for (int i = 0; i < nlogics;) {
        int kept = 0;
        for (int k = 0; k < n && !kept; k++) kept = mods[k].got && !strcmp(mods[k].id, logics[i]->owner);
        if (kept) i++;
        else snprintf(gone[ngone++], sizeof gone[0], "%s", logics[i]->owner), free(logics[i]), logics[i] = logics[--nlogics];
    }
    for (int i = 0; i < ndata_mods; i++) data_mods[i].on = 0;
    for (int i = 0; i < n; i++)
        if (mods[i].id[0]) data_mod_is_on(mods[i].id);
    scripted_mods_changed();
    atomic_fetch_add(&mods_generation, 1);
    publish();
    uint32_t on = 0;   // the kept ones' kinds: listened to again in case the listeners were full before
    for (int i = 0; i < nlogics; i++) on |= logics[i]->on;
    plat_mutex_unlock(&rlock);
    for (int i = 0; i < ngone; i++) rt_log("mod rules: %s: off", gone[i]);
    if (on) listen_for(on);
    // 3. the new ones in place
    for (int i = 0; i < n; i++) {
        if (mods[i].got == 1 && !install(mods[i].L)) {
            snprintf(mods[i].err, sizeof mods[i].err, "more than %d mods with rules", MOD_RULES_MODS);
            mods[i].got = 0;
        }
        if (mods[i].got) rt_log("mod rules: %s: %s", mods[i].id, mods[i].got == 2 ? "unchanged, kept" : "loaded");
        else if (mods[i].has) {
            rt_log("mod rules: %s/mod.json: logic left out: %s", folders[i], mods[i].err);
            snprintf(left_out[nleft_out].folder, sizeof left_out[0].folder, "%s", folders[i]);
            left_out[nleft_out++].rule = mods[i].rule;
        }
        free(mods[i].text);
    }
    left_out_lines();
    if (mod_state_same_play()) {   // a mod turned on while a save is up: its kept values now, for host.value too
        const uint32_t save_loads = mod_state_save_loads();
        plat_mutex_lock(&rlock);
        for (int i = 0; i < nlogics; i++) start_when_ready(logics[i], save_loads);
        publish();
        plat_mutex_unlock(&rlock);
    }
}

