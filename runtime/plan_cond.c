// The test plan's conditions (plan_cond.h).
#include "plan_cond.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "battle_actors.h"
#include "dev_state.h"
#include "dev_warp.h"
#include "plan_log.h"

// A frame count in a plan line: digits only, 1 to 10000000 (about 46 hours at 60 fps)
int plan_count_ok(const char *w) {
    if (!*w || strlen(w) > 12) return 0;
    for (const char *c = w; *c; c++)
        if (!isdigit((unsigned char)*c)) return 0;
    long v = atol(w);
    return v >= 1 && v <= 10000000;
}

// The terms of a fight that are a name alone. The leader is the character the player drives, on foot or in a Skell.
enum { BATTLE, TARGET, PART, DIST, HP, FOE_HP, FOE_HP_LEFT, TP, DECOY, HITS, CLOCK, CURSOR, CHALLENGE, RING };
static const char *const kFightTerms[] = {
    [BATTLE] = "battle", [TARGET] = "target", [PART] = "part", [DIST] = "dist", [HP] = "hp", [FOE_HP] = "foehp",
    [FOE_HP_LEFT] = "foehpleft", [TP] = "tp", [DECOY] = "decoy", [HITS] = "hits", [CLOCK] = "clock", [CURSOR] = "cursor",
    [CHALLENGE] = "challenge", [RING] = "ring",
};
enum { DECOY_BUFF = 46, NO_LIMIT = 9999 };   // Decoy's BTL_BuffList row; the seconds left of a buff that does not run out

// Rounded up to a whole number, 0 at least. 0, and out untouched, for a NaN.
static int up(float v, uint32_t *out) {
    if (isnan(v)) return 0;
    *out = v > 0 ? v < 1e9f ? (uint32_t)ceilf(v) : 1000000000u : 0;
    return 1;
}

static int fight_value(int what, uint32_t *out) {
    if (what == CHALLENGE || what == RING) {
        BattleChallenge c;
        if (!battle_challenge(&c)) return 0;
        return what == CHALLENGE ? (*out = c.up != 0, 1) : c.closing && up(c.left, out);
    }
    const uint64_t leader = battle_actor_leader();
    uint64_t target;
    if (what == BATTLE) return battle_actor_fighting(leader, out);
    if (!battle_actor_target(leader, &target)) return 0;   // no leader either
    uint32_t n, max;
    float f;
    switch (what) {
    case TARGET: return target ? battle_actor_row(target, out) : (*out = 0, 1);
    case PART: return target ? battle_actor_aim(leader, out) : (*out = 0, 1);
    case DIST: return battle_actor_dist(leader, target, &f) && up(f, out);
    case HP:
    case FOE_HP: return battle_actor_hp(what == HP ? leader : target, &n, &max) &&
                        (*out = (uint32_t)(((uint64_t)n * 100 + max - 1) / max), 1);
    case FOE_HP_LEFT: return battle_actor_hp(target, out, &max);
    case TP: return battle_actor_tp(leader, out);
    case CURSOR: return battle_actor_cursor(leader, out);
    case HITS:
    case CLOCK: return battle_overdrive(&n, &f) && (what == HITS ? (*out = n, 1) : up(f, out));
    }
    return 0;
}

// A buff on the leader: the seconds left, rounded up (0 when it is not there, NO_LIMIT without a time limit), or for hits
// how many it still takes.
static int buff_value(uint32_t row, int hits, uint32_t *out) {
    BattleBuff b[BATTLE_BUFFS];
    const int n = battle_actor_buffs(battle_actor_leader(), b);
    if (n < 0) return 0;
    *out = 0;
    for (int i = 0; i < n; i++)
        if (b[i].row == row) return hits ? up(b[i].value, out) : b[i].left >= NO_LIMIT ? (*out = NO_LIMIT, 1) : up(b[i].left, out);
    return 1;
}

// The number after art: or buff:, 1 to 65535; where the text goes on, or NULL.
static const char *term_id(const char *s, uint32_t *id) {
    char *e;
    if (!isdigit((unsigned char)*s)) return NULL;
    const unsigned long v = strtoul(s, &e, 10);
    if (!v || v > 0xFFFF) return NULL;
    *id = (uint32_t)v;
    return e;
}

// The x,z of a near: term; where the text goes on, or NULL.
static const char *term_place(const char *s, float at[2]) {
    for (int i = 0; i < 2; i++) {
        const size_t plain = strspn(s, "-.0123456789");   // no space, inf, nan, 0x1 or 1e5
        char *e;
        at[i] = strtof(s, &e);
        if (!plain || e != s + plain || !(fabsf(at[i]) <= 100000) || (!i && *e != ',')) return NULL;
        s = e + !i;
    }
    return s;
}

// until / press / skipif / again conditions. One term: flag:<bits>:<index><op><value> (a flag store value, dev_state.c
// dev_state_flag), event<op><value> (the game's event state, dev_state_event), log:<regex> (a line written to the
// log since the wait began, plan_log.cpp; until and press only) or one about a fight (kFightTerms, art:, buff:) or a place
// (near:); terms joined by '&' hold when all do, by '|' when any does, '&' binding tighter; a trailing
// /<n> asks for n frames in a row. With check set, only whether the text is one (the plan's parse);
// otherwise whether it holds now, a value that cannot be read counting as not holding.
static int plan_term(const char *t, int check) {
    uint32_t have = 0, bits = 0, index = 0;
    const char *p;
    if (!strncmp(t, "log:", 4)) return check ? plan_log_term_check(t) : plan_log_hit(t + 4);
    if (!strncmp(t, "flag:", 5)) {
        char *e;
        if (!isdigit((unsigned char)t[5])) return 0;
        bits = (uint32_t)strtoul(t + 5, &e, 10);
        if (*e != ':' || !(bits == 1 || bits == 2 || bits == 4 || bits == 8 || bits == 16 || bits == 32)) return 0;
        const char *d = e + 1;
        if (!isdigit((unsigned char)*d)) return 0;
        unsigned long long ix = strtoull(d, &e, 10);
        if (ix > 0xFFFFFFFFull) return 0;
        index = (uint32_t)ix;
        p = e;
        if (!check && !dev_state_flag(bits, index, &have)) return 0;
    } else if (!strncmp(t, "event", 5)) {
        p = t + 5;
        if (!check && !dev_state_event(&have)) return 0;
    } else if (!strncmp(t, "art:", 4)) {
        if (!(p = term_id(t + 4, &index))) return 0;
        if (!check && !battle_actor_art(battle_actor_leader(), index, &have)) return 0;
    } else if (!strncmp(t, "buff:", 5)) {
        if (!(p = term_id(t + 5, &index))) return 0;
        if (!check && !buff_value(index, 0, &have)) return 0;
    } else if (!strncmp(t, "near:", 5)) {
        float at[2], pos[3];
        if (!(p = term_place(t + 5, at))) return 0;
        if (!check && !dev_warp_player_pos(pos)) return 0;
        if (!check && !up(hypotf(pos[0] - at[0], pos[2] - at[1]), &have)) return 0;
    } else {
        const int names = (int)(sizeof kFightTerms / sizeof *kFightTerms), len = (int)strcspn(t, "=!<>");
        int what = 0;
        while (what < names && (strncmp(t, kFightTerms[what], (size_t)len) || kFightTerms[what][len])) what++;
        if (what == names) return 0;
        p = t + len;
        if (!check && !(what == DECOY ? buff_value(DECOY_BUFF, 1, &have) : fight_value(what, &have))) return 0;
    }
    static const char *const ops[] = {"==", "!=", ">=", "<=", "=", ">", "<"};   // two-character ones first
    int k = 0, n = 0;
    for (; k < 7; k++)
        if (!strncmp(p, ops[k], n = (int)strlen(ops[k]))) break;
    if (k == 7 || !isdigit((unsigned char)p[n])) return 0;   // a whole number: no sign, no space
    char *e;
    unsigned long long vv = strtoull(p + n, &e, 10);
    if (*e || vv > 0xFFFFFFFFull) return 0;
    uint32_t v = (uint32_t)vv;
    if (check) return !bits || dev_state_flag_ok(bits, index, v);   // the index and the value fit the width
    const char *op = ops[k];
    if (!strcmp(op, "=") || !strcmp(op, "==")) return have == v;
    if (!strcmp(op, "!=")) return have != v;
    if (!strcmp(op, ">=")) return have >= v;
    if (!strcmp(op, "<=")) return have <= v;
    if (!strcmp(op, ">")) return have > v;
    if (!strcmp(op, "<")) return have < v;
    return 0;
}

// Any of the terms, or groups of terms joined by '&', holds now (check: every term is well formed, and the /<n> too).
static int cond_read(const char *cond, int check) {
    char buf[160];
    if (snprintf(buf, sizeof buf, "%s", cond) >= (int)sizeof buf) return 0;
    char *slash = strrchr(buf, '/');
    if (slash) {
        if (check && !plan_count_ok(slash + 1)) return 0;
        *slash = 0;
    }
    if (check && (!*buf || plan_log_terms(buf) > PLAN_LOG_TERMS)) return 0;
    for (char *t = buf; t;) {   // groups joined by '|'
        char *bar = strchr(t, '|');
        if (bar) *bar = 0;
        int ok = 1;
        for (char *u = t; u;) {   // all asked, also after one that does not hold: a log: term's lines are read as they come
            char *amp = strchr(u, '&');
            if (amp) *amp = 0;
            ok = plan_term(u, check) && ok;
            u = amp ? amp + 1 : NULL;
        }
        if (check && !ok) return 0;
        if (!check && ok) return 1;
        t = bar ? bar + 1 : NULL;
    }
    return check;
}

int plan_cond_ok(const char *cond) { return cond_read(cond, 1); }
int plan_cond_now(const char *cond) { return cond_read(cond, 0); }

int plan_again(PlanLine (*line)(int i), int at, const char **why) {
    char cond[160] = "", label[64] = "";
    int times = 200, to = at - 1;
    const PlanLine me = line(at);
    sscanf(me.text, "%159s %63s %d", cond, label, &times);
    for (; to >= 0; to--) {
        const PlanLine l = line(to);
        if (l.op == PLAN_STEP) to = 0;   // a step is never done twice
        else if (l.op == PLAN_LABEL && !strcmp(l.text, label)) break;
    }
    *why = to < 0 ? "no such label above in this step" : !plan_cond_now(cond) ? "does not hold" : *me.went >= times ? "the limit" : NULL;
    if (*why) return -1;
    ++*me.went;
    for (int i = to + 1; i < at; i++)
        if (line(i).op == PLAN_AGAIN) *line(i).went = 0;
    return to + 1;
}
