// Water reflections (XCX_WATER_REFLECTIONS, the F1 menu's Graphics tab; docs/effects.md): lakes, rivers and the open sea
// mirror what is on screen. The game's own reflection is a small pre-made cube map of the area (lakes and rivers) or a
// flat picture of the sky (the open sea).
//
// Its water fragment shaders already have what screen-space reflections need: the pixel's view-space position (an input),
// its eye direction and rippled normal (Function floats), the opaque scene's packed linear depth (the one their own
// depth-against-the-scene test reads) and a copy of the opaque scene's color (their refraction). water_spirv makes a second
// version of such a shader, which vk_exec_draw.c draws in place of the game's while the row has its water on; Off never uses it. It
// builds a ray from the eye direction and the rippled normal eased halfway toward flat (fewer scattered rays), kept a
// little above the water so shore rays do not dive into the lake bed, and marches it in view space, in samples spaced
// evenly on screen between the pixel and the ray's vanishing point, at most DIST meters. Each sample is projected with
// the camera's projection (water_fields) and compared with the scene's depth: the first one behind the scene by less than
// its own depth span (SEA_SPAN, LAKE_SPAN) plus THICK is the hit, refined between the last two samples unless the one before
// was behind something nearer. With no hit, but the last
// sample on screen and the scene beyond it (sky or a far ridge), that sample's color counts as a hit at infinity.
// The cube map's decoded reflection refl_c (per channel, before the shader scales it by k and mixes it with the refraction
// by its fresnel) becomes mix(refl_c, screen color / k, fade). The fade falls to zero over the outer tenth of the screen
// and for rays turning toward the camera, so a lake's miss falls back to the cube map. The open sea's miss takes the sky
// from a map of it by direction that vk_water_hist.c keeps.
//
// The game has dozens of such shaders, with different bindings and ids but one formula, so the parts are found by structure
// (ssr_find). A shader without all of them stays the game's. The open sea's has the same formula with the flat picture in
// the cube map's place (ssr_find_dot finds its ray).
#include "water.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"

#define DIST 4000.0f       // meters a ray is followed
#define THICK 0.5f         // meters: how thick a thing on screen is taken to be, on top of the sample's own depth span
// That span, in depth steps of the ray. The sea's last step is so long that 1.5 of it reach back past the camera, and
// anything near would count as hit. A lake's stays short of it; there 1.0 leaves holes in what stands behind trees and creatures.
#define SEA_SPAN 1.0f
#define LAKE_SPAN 1.5f
#define FLAT 0.5f          // how far the rippled normal is eased toward the water's flat up
#define LAKE_SHARE 0.6f    // the screen's share of a lake's or river's reflection; the cube map holds the rest, such as spray
#define SEA_SHARE 1.0f     // the open sea's, and under New LA
// The sea mirrors mostly sky and only faint land, so 12 samples look like 24 there and save a third of the cost. A lake's
// reflected creatures and trees break up at 12.
#define SEA_STEPS 12
#define LAKE_STEPS 24
// The open sea scatters what it mirrors: a cliff as sharp as in a lake looks like oil on the water. Solid things keep this
// share of the reflection there, a little more within some tens of meters.
#define SEA_LAND 0.1f
#define SEA_LAND_NEAR 0.5f
#define SEA_ZENITH 0.4f    // the sky overhead against the map's color: steep rays see it darker
// How much of its own dark sea the game gives up to the mirrored sky: all at the horizon, SEA_DOWN straight down, falling
// with the power SEA_FALL between. Sky from the average brightness up to SEA_BRIGHT times it shows at any angle, up to SEA_GLINT.
#define SEA_DOWN 0.05f
#define SEA_FALL 12.0f
#define SEA_BRIGHT 1.8f
#define SEA_GLINT 0.85f

int water_fields(const float *f, float o[WATER_FLOATS]) {
    memset(o, 0, WATER_FLOATS * sizeof *o);
    if (!f || !(f[24] == 0 && f[25] == 0 && f[26] == -1.0f && f[27] == 0) || f[12] == 0 || f[17] == 0) return 0;
    if (f[94] == 0 || f[22] == 0) return 0;
    for (int c = 0; c < 3; c++) o[c] = f[c * 4 + 1], o[4 + c] = f[c * 4];   // the view's rotation times (0, 1, 0), (1, 0, 0)
    o[8] = f[12], o[9] = f[17], o[10] = f[14], o[11] = f[18];
    // The water's vertex shader writes the scene's packed depth as (clip z - c3[23].y) * c3[23].z = za * w + zb.
    o[12] = f[15], o[13] = f[19], o[14] = -f[22] * f[94], o[15] = (f[23] - f[93]) * f[94];
    for (int k = 0; k < 16; k++)
        if (!isfinite(o[k])) return 0;
    return 1;
}

// ---------------------------------------------------------------- SPIR-V

enum {
    OP_EXT_INST_IMPORT = 11, OP_EXT_INST = 12, OP_ENTRY_POINT = 15, OP_TYPE_BOOL = 20, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22,
    OP_TYPE_VECTOR = 23, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLED_IMAGE = 27, OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32,
    OP_CONSTANT = 43, OP_FUNCTION = 54, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62, OP_ACCESS_CHAIN = 65, OP_DECORATE = 71,
    OP_MEMBER_DECORATE = 72, OP_VECTOR_SHUFFLE = 79, OP_COMPOSITE_CONSTRUCT = 80, OP_COMPOSITE_EXTRACT = 81,
    OP_IMAGE_SAMPLE_IMPLICIT = 87, OP_IMAGE_SAMPLE_EXPLICIT = 88, OP_FNEGATE = 127, OP_FADD = 129, OP_FSUB = 131, OP_FMUL = 133,
    OP_FDIV = 136, OP_LOGICAL_OR = 166, OP_LOGICAL_AND = 167, OP_LOGICAL_NOT = 168, OP_SELECT = 169, OP_FORD_LT = 184,
    OP_FORD_GT = 186, OP_PHI = 245, OP_LABEL = 248,
    DEC_LOCATION = 30, DEC_BINDING = 33, DEC_SET = 34, DEC_OFFSET = 35, SC_INPUT = 1, SC_UNIFORM = 2, SC_OUTPUT = 3,
    SC_FUNCTION = 7, IMG_LOD = 2,
    GLSL_FABS = 4, GLSL_POW = 26, GLSL_EXP2 = 29, GLSL_ISQRT = 32, GLSL_FMIX = 46, GLSL_SMOOTHSTEP = 49, GLSL_FMA = 50,
    GLSL_NMIN = 79, GLSL_NMAX = 80
};

typedef struct { uint32_t *o; uint64_t n, cap; int bad; } Out;

static void put(Out *b, uint32_t op, int count, ...) {   // one instruction: op and count operand words
    if (b->n + 1 + (uint64_t)count > b->cap) { b->bad = 1; return; }
    b->o[b->n++] = (uint32_t)(count + 1) << 16 | op;
    va_list ap;
    va_start(ap, count);
    for (int i = 0; i < count; i++) b->o[b->n++] = va_arg(ap, uint32_t);
    va_end(ap);
}

// A binary float instruction; its result id. A function, so nested uses are sequenced: the operands' instructions are
// emitted (and their ids taken) before this one.
static uint32_t bin(Out *b, uint32_t *next, uint32_t op, uint32_t t, uint32_t x, uint32_t y) {
    uint32_t id = (*next)++;
    put(b, op, 4, t, id, x, y);
    return id;
}

static uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

typedef struct {
    Out *b;
    uint32_t *next, tf, tb, glsl;
    uint32_t cid[96];
    float cval[96];
    int nc, bad;
} Ssr;

static uint32_t S_k(Ssr *s, float v) {   // a float constant (emitted before the function later)
    for (int i = 0; i < s->nc; i++)
        if (fbits(s->cval[i]) == fbits(v)) return s->cid[i];
    if (s->nc == (int)(sizeof s->cid / sizeof *s->cid)) { s->bad = 1; return s->cid[0]; }
    s->cval[s->nc] = v, s->cid[s->nc] = (*s->next)++;
    return s->cid[s->nc++];
}
static uint32_t S_b(Ssr *s, uint32_t op, uint32_t x, uint32_t y) { return bin(s->b, s->next, op, s->tf, x, y); }
static uint32_t S_x(Ssr *s, uint32_t g, int argc, uint32_t x, uint32_t y, uint32_t z) {   // a GLSL.std.450 call
    uint32_t id = (*s->next)++;
    if (argc == 1) put(s->b, OP_EXT_INST, 5, s->tf, id, s->glsl, g, x);
    else if (argc == 2) put(s->b, OP_EXT_INST, 6, s->tf, id, s->glsl, g, x, y);
    else put(s->b, OP_EXT_INST, 7, s->tf, id, s->glsl, g, x, y, z);
    return id;
}
static uint32_t S_cmp(Ssr *s, uint32_t op, uint32_t x, uint32_t y) {   // a bool from two floats or two bools
    uint32_t id = (*s->next)++;
    put(s->b, op, 4, s->tb, id, x, y);
    return id;
}
static uint32_t S_not(Ssr *s, uint32_t x) {
    uint32_t id = (*s->next)++;
    put(s->b, OP_LOGICAL_NOT, 3, s->tb, id, x);
    return id;
}
static uint32_t S_sel(Ssr *s, uint32_t c, uint32_t x, uint32_t y) {
    uint32_t id = (*s->next)++;
    put(s->b, OP_SELECT, 5, s->tf, id, c, x, y);
    return id;
}
static uint32_t S_sat(Ssr *s, uint32_t x) {   // clamp to [0, 1]; NaN gives 0
    return S_x(s, GLSL_NMIN, 2, S_x(s, GLSL_NMAX, 2, x, S_k(s, 0), 0), S_k(s, 1), 0);
}

// ---------------------------------------------------------------- finding the parts

// What water_spirv needs of a water shader, found by structure. The color of a channel ends in
//   fma(refl_c, k, -refr_c), refl_c = exp2(decoded cube color) * tint (both products in either order)
// and the mirrored eye ray is fma(n_c * dot, -2, v_c) with v_c = input component * 1 / length. refl_c belongs to the
// channel of the output it reaches (the shaders compute the channels in any order). The water under New LA and its
// kind write it as fma(shade, -refr_c, refl_c) instead: no k (0 in SsrParts).
typedef struct {
    const uint32_t *w;
    uint64_t n;
    uint32_t bound, *nst, *head, *nxt, *wl;   // stores per variable: count, last position, chain by position; worklist
    uint64_t *at;                             // where each id is defined
    uint8_t *seen;
} Sg;
typedef struct {
    uint32_t v[3], n[3], k, rc[3], in_pos, depth, scene;   // variables, except rc (the products' ids)
    uint64_t first;                                        // the first product's position
} SsrParts;

static int sg_has_result(uint32_t op) {   // instructions laid out as type, result, operands
    return op == OP_EXT_INST || (op >= 41 && op <= 52) || op == OP_VARIABLE || op == OP_LOAD || op == OP_ACCESS_CHAIN ||
           (op >= 77 && op <= 98) || (op >= 100 && op <= 205) || op == OP_PHI;
}
static uint32_t sg_op(const Sg *g, uint32_t id) { return id < g->bound && g->at[id] ? g->w[g->at[id]] & 0xffff : 0; }
static uint32_t sg_a(const Sg *g, uint32_t id, int k) {   // the k-th operand after the result, 0 past the end
    if (id >= g->bound || !g->at[id]) return 0;
    uint64_t p = g->at[id];
    return (uint32_t)(k + 3) < g->w[p] >> 16 ? g->w[p + 3 + (uint64_t)k] : 0;
}
static int sg_glsl(const Sg *g, uint32_t id, uint32_t fn) { return sg_op(g, id) == OP_EXT_INST && sg_a(g, id, 1) == fn; }
static int sg_isf(const Sg *g, uint32_t id, float v) { return sg_op(g, id) == OP_CONSTANT && sg_a(g, id, 0) == fbits(v); }
static uint32_t sg_var(const Sg *g, uint32_t id, uint32_t sc) {   // the variable of storage class sc a load reads
    uint32_t v = sg_op(g, id) == OP_LOAD ? sg_a(g, id, 0) : 0;
    return v && sg_op(g, v) == OP_VARIABLE && sg_a(g, v, 0) == sc ? v : 0;
}
static uint32_t sg_stored(const Sg *g, uint32_t var) {   // the value of a variable stored once, else 0
    return var && g->nst[var] == 1 ? g->w[g->head[var] + 2] : 0;
}
static uint32_t sg_input(const Sg *g, uint32_t val, uint32_t *comp) {   // the input a load reads a component of
    uint32_t c = sg_op(g, val) == OP_LOAD ? sg_a(g, val, 0) : 0;
    if (!c || sg_op(g, c) != OP_ACCESS_CHAIN || (g->w[g->at[c]] >> 16) != 5) return 0;
    uint32_t base = sg_a(g, c, 0), k = sg_a(g, c, 1);
    if (sg_op(g, base) != OP_VARIABLE || sg_a(g, base, 0) != SC_INPUT || sg_op(g, k) != OP_CONSTANT) return 0;
    *comp = sg_a(g, k, 0);
    return base;
}
static uint32_t sg_sampled(const Sg *g, uint32_t id) {   // the texture variable a sample (or a swizzle of one) reads
    while (sg_op(g, id) == OP_VECTOR_SHUFFLE) id = sg_a(g, id, 0);
    uint32_t op = sg_op(g, id);
    return op == OP_IMAGE_SAMPLE_IMPLICIT || op == OP_IMAGE_SAMPLE_EXPLICIT ? sg_var(g, sg_a(g, id, 0), 0) : 0;
}

static void sg_push(Sg *g, uint32_t *nw, uint32_t id) {
    if (id < g->bound && !g->seen[id]) g->seen[id] = 1, g->wl[(*nw)++] = id;
}
// Marks in g->seen every id the value root is computed from, through Function variables and texture reads.
static void sg_ancestors(Sg *g, uint32_t root) {
    uint32_t nw = 0;
    memset(g->seen, 0, g->bound);
    sg_push(g, &nw, root);
    while (nw) {
        uint32_t id = g->wl[--nw], op = sg_op(g, id);
        if (!op) continue;
        const uint32_t *i = g->w + g->at[id];
        uint32_t len = i[0] >> 16;
        if (op == OP_VARIABLE) {
            for (uint32_t s = g->head[id]; s; s = g->nxt[s]) sg_push(g, &nw, g->w[s + 2]);
        } else if (op == OP_EXT_INST) {
            for (uint32_t k = 5; k < len; k++) sg_push(g, &nw, i[k]);
        } else if (op == OP_LOAD || op == OP_COMPOSITE_EXTRACT) {
            sg_push(g, &nw, i[3]);
        } else if (op == OP_VECTOR_SHUFFLE || op == OP_IMAGE_SAMPLE_IMPLICIT || op == OP_IMAGE_SAMPLE_EXPLICIT) {
            sg_push(g, &nw, i[3]), sg_push(g, &nw, i[4]);
        } else if (op == OP_COMPOSITE_CONSTRUCT || (op >= 109 && op <= 191)) {   // conversions, arithmetic, logic
            for (uint32_t k = 3; k < len; k++) sg_push(g, &nw, i[k]);
        }
    }
}

static int sg_mirrored(const Sg *g) {   // the ids marked by sg_ancestors hold a mirrored ray, fma(_, -2, _)
    for (uint32_t i = 0; i < g->bound; i++)
        if (g->seen[i] && sg_glsl(g, i, GLSL_FMA) && sg_isf(g, sg_a(g, i, 3), -2)) return 1;
    return 0;
}
static uint32_t sg_unit(const Sg *g, uint32_t var, uint32_t *comp) {   // var = input component * 1 / length: the input
    uint32_t s = sg_stored(g, var);
    if (!s || sg_op(g, s) != OP_FMUL) return 0;
    for (int o = 0; o < 2; o++) {
        uint32_t l = sg_stored(g, sg_var(g, sg_a(g, s, 1 - o), SC_FUNCTION));
        uint32_t in = sg_input(g, sg_stored(g, sg_var(g, sg_a(g, s, o), SC_FUNCTION)), comp);
        if (in && sg_glsl(g, l, GLSL_ISQRT)) return in;
    }
    return 0;
}
// The open sea's shader has no cube map: its reflection is a flat picture of the sky, looked up with the mirrored ray in
// world space, of which only x and y are computed. The view-space eye ray and normal are the factors of the fresnel's
// dot product fma(v, n, fma(v, n, v * n)), the only one of three Function pairs with a normalized input. Its n.z is
// abs(z) + -0: the z behind it is taken.
static int ssr_find_dot(Sg *g, SsrParts *r) {
    const uint32_t *w = g->w;
    int matches = 0;
    for (uint64_t i = 5; i < g->n; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != OP_EXT_INST || (w[i] >> 16) != 8 || w[i + 4] != GLSL_FMA) continue;
        uint32_t in2 = w[i + 7], m = sg_a(g, in2, 4);
        if (!sg_glsl(g, in2, GLSL_FMA) || sg_op(g, m) != OP_FMUL) continue;
        const uint32_t pair[3][2] = {{w[i + 5], w[i + 6]}, {sg_a(g, in2, 2), sg_a(g, in2, 3)}, {sg_a(g, m, 0), sg_a(g, m, 1)}};
        uint32_t v[3] = {0}, nv[3] = {0}, pos = 0;
        int ok = 1;
        for (int q = 0; q < 3 && ok; q++) {
            uint32_t a = sg_var(g, pair[q][0], SC_FUNCTION), b = sg_var(g, pair[q][1], SC_FUNCTION), c = 9;
            uint32_t in = a && b ? sg_unit(g, a, &c) : 0;
            if (!in && a && b) {
                uint32_t t = a;
                in = sg_unit(g, b, &c), a = b, b = t;
            }
            ok = in && c < 3 && !v[c] && (!pos || pos == in);
            if (!ok) break;
            pos = in, v[c] = a;
            uint32_t z = sg_stored(g, b);
            if (sg_op(g, z) == OP_FADD) {
                uint32_t ab = sg_glsl(g, sg_a(g, z, 0), GLSL_FABS) ? sg_a(g, z, 0) : sg_a(g, z, 1);
                uint32_t under = sg_glsl(g, ab, GLSL_FABS) ? sg_var(g, sg_a(g, ab, 2), SC_FUNCTION) : 0;
                if (under) b = under;
            }
            nv[c] = b;
        }
        if (!ok) continue;
        if (matches && (memcmp(v, r->v, sizeof v) || memcmp(nv, r->n, sizeof nv))) return 0;
        memcpy(r->v, v, sizeof v), memcpy(r->n, nv, sizeof nv);
        r->in_pos = pos, matches++;
    }
    return matches > 0;
}

// 1 when every part was found; *why says what was missing. cube: 1 for the cube texture variables; loc: Location + 1.
static int ssr_find(Sg *g, const uint8_t *cube, const uint32_t *loc, SsrParts *r, const char **why) {
    const uint32_t *w = g->w;
    uint32_t cand[16][2], nc = 0, cubes = 0, any = 0;
    memset(r, 0, sizeof *r);
    for (uint32_t i = 0; i < g->bound; i++) cubes += cube[i];
    for (uint64_t i = 5; i < g->n; i += w[i] >> 16) {   // fma(refl_c, k, -refr_c), fma(shade, -refr_c, refl_c)
        if ((w[i] & 0xffff) != OP_EXT_INST || (w[i] >> 16) != 8 || w[i + 4] != GLSL_FMA) continue;
        uint32_t y = w[i + 7];
        if (cubes && nc < 16 && sg_op(g, y) == OP_FMUL &&
            (sg_op(g, w[i + 5]) == OP_FNEGATE || sg_op(g, w[i + 6]) == OP_FNEGATE) &&
            (sg_glsl(g, sg_a(g, y, 0), GLSL_EXP2) || sg_glsl(g, sg_a(g, y, 1), GLSL_EXP2))) {
            int refl = 0;
            sg_ancestors(g, y);
            for (uint32_t c = 0; c < g->bound && !refl; c++) refl = cube[c] && g->seen[c];
            if (refl) cand[nc][0] = y, cand[nc++][1] = 0;
        }
        if (sg_op(g, y) != OP_FNEGATE) continue;
        for (int o = 0; o < 2 && nc < 16; o++) {
            uint32_t x = w[i + 5 + o], k = sg_var(g, w[i + 6 - o], SC_FUNCTION);
            if (!k || sg_op(g, x) != OP_FMUL ||
                (!sg_glsl(g, sg_a(g, x, 0), GLSL_EXP2) && !sg_glsl(g, sg_a(g, x, 1), GLSL_EXP2)))
                continue;
            sg_ancestors(g, x);
            int refl = !cubes && sg_mirrored(g);
            for (uint32_t c = 0; c < g->bound && !refl; c++) refl = cube[c] && g->seen[c];
            if (refl) cand[nc][0] = x, cand[nc++][1] = k;
        }
    }
    *why = cubes ? "the reflection's products" : "no cube map";
    if (!nc) return 0;
    *why = "the reflection's products";
    for (uint64_t i = 5; i < g->n; i += w[i] >> 16) {   // the color output's components
        uint32_t c = (w[i] & 0xffff) == OP_STORE ? w[i + 1] : 0;
        uint32_t out = sg_op(g, c) == OP_ACCESS_CHAIN ? sg_a(g, c, 0) : 0;
        if (sg_op(g, out) != OP_VARIABLE || sg_a(g, out, 0) != SC_OUTPUT || loc[out] != 1 ||
            sg_op(g, sg_a(g, c, 1)) != OP_CONSTANT)
            continue;
        uint32_t ch = sg_a(g, sg_a(g, c, 1), 0);
        if (ch > 2) continue;
        sg_ancestors(g, w[i + 2]);
        for (uint32_t q = 0; q < nc; q++)
            if (g->seen[cand[q][0]]) {
                if ((r->rc[ch] && r->rc[ch] != cand[q][0]) || (any && r->k != cand[q][1])) return 0;
                r->rc[ch] = cand[q][0], r->k = cand[q][1], any = 1;
            }
    }
    if (!r->rc[0] || !r->rc[1] || !r->rc[2] || r->rc[0] == r->rc[1] || r->rc[0] == r->rc[2] || r->rc[1] == r->rc[2])
        return 0;
    uint64_t last = 0;
    r->first = ~0ull;
    for (int c = 0; c < 3; c++) {
        uint64_t p = g->at[r->rc[c]];
        if (p < r->first) r->first = p;
        if (p > last) last = p;
    }
    *why = "one block for the products";
    for (uint64_t i = r->first; i < last; i += w[i] >> 16)
        if ((w[i] & 0xffff) == OP_LABEL) return 0;
    *why = "the mirrored eye ray";
    uint32_t pq[3][2] = {{0}};
    if (!cubes && !ssr_find_dot(g, r)) return 0;
    for (uint64_t i = 5; i < g->n && cubes; i += w[i] >> 16) {   // fma(n_c * dot, -2, v_c); the first per channel
        if ((w[i] & 0xffff) != OP_EXT_INST || (w[i] >> 16) != 8 || w[i + 4] != GLSL_FMA || !sg_isf(g, w[i + 6], -2) ||
            sg_op(g, w[i + 5]) != OP_FMUL)
            continue;
        uint32_t v = sg_var(g, w[i + 7], SC_FUNCTION), s = sg_stored(g, v);
        if (!s || sg_op(g, s) != OP_FMUL) continue;
        for (int o = 0; o < 2; o++) {
            uint32_t c = 9, in = sg_input(g, sg_stored(g, sg_var(g, sg_a(g, s, o), SC_FUNCTION)), &c);
            if (!in || c > 2 || r->v[c] || (r->in_pos && r->in_pos != in)) continue;
            r->in_pos = in, r->v[c] = v;
            for (int q = 0; q < 2; q++) pq[c][q] = sg_var(g, sg_a(g, w[i + 5], q), SC_FUNCTION);
        }
    }
    if (!r->v[0] || !r->v[1] || !r->v[2]) return 0;
    for (int o = 0; o < 2 && cubes; o++) {   // the factor all three share is the dot product, the other one the normal
        uint32_t d = pq[0][o];
        if (!d || (d != pq[1][0] && d != pq[1][1]) || (d != pq[2][0] && d != pq[2][1])) continue;
        for (int c = 0; c < 3; c++) r->n[c] = pq[c][0] == d ? pq[c][1] : pq[c][0];
    }
    *why = "values known before the products";
    for (int c = 0; c < 7; c++) {
        uint32_t v = c < 3 ? r->v[c] : c < 6 ? r->n[c - 3] : r->k;
        if (c == 6 && !v) continue;
        if (!v || g->nst[v] != 1 || g->head[v] >= r->first) return 0;
    }
    *why = "the scene's depth and color";
    for (uint64_t i = 5; i < g->n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OP_EXT_INST && (w[i] >> 16) == 8 && w[i + 4] == GLSL_FMA && sg_isf(g, w[i + 6], 8160) &&
            sg_op(g, w[i + 5]) == OP_COMPOSITE_EXTRACT &&
            (r->k || sg_glsl(g, w[i + 7], GLSL_FMA))) {   // the depth's unpacking: b * 8160 + ... (the shaders without k
                                                          // read a second one in steps, behind a test: not that one)
            uint32_t t = sg_sampled(g, sg_stored(g, sg_var(g, sg_a(g, w[i + 5], 0), SC_FUNCTION)));
            if (t && r->depth && r->depth != t) return 0;
            if (t) r->depth = t;
        } else if (op == OP_IMAGE_SAMPLE_IMPLICIT || op == OP_IMAGE_SAMPLE_EXPLICIT) {
            uint32_t c = w[i + 4], t = sg_sampled(g, w[i + 2]);   // coordinates the depth test picks: the scene copy
            while (sg_op(g, c) == OP_SELECT) c = sg_a(g, c, 2);
            if (sg_op(g, c) != OP_COMPOSITE_CONSTRUCT) continue;
            for (int o = 0; o < 2; o++) {
                uint32_t v = sg_var(g, sg_a(g, c, o), SC_FUNCTION);
                if (!v || g->nst[v] < 2) continue;
                if (!t || (r->scene && r->scene != t)) return 0;
                r->scene = t;
            }
        }
    }
    return r->depth && r->scene && r->depth != r->scene;
}

// ---------------------------------------------------------------- the rewrite

#define B(o, x, y) S_b(S, (o), (x), (y))
#define K(v) S_k(S, (v))
#define MUL(x, y) B(OP_FMUL, x, y)
#define ADD(x, y) B(OP_FADD, x, y)
#define SUB(x, y) B(OP_FSUB, x, y)
#define FMA(x, y, z) S_x(S, GLSL_FMA, 3, x, y, z)
#define MIX(x, y, z) S_x(S, GLSL_FMIX, 3, x, y, z)
#define STEP(x, y, z) S_x(S, GLSL_SMOOTHSTEP, 3, x, y, z)
#define MAX(x, y) S_x(S, GLSL_NMAX, 2, x, y, 0)
#define MIN(x, y) S_x(S, GLSL_NMIN, 2, x, y, 0)
#define ABS(x) S_x(S, GLSL_FABS, 1, x, 0, 0)
#define AND(x, y) S_cmp(S, OP_LOGICAL_AND, x, y)
#define GT(x, y) S_cmp(S, OP_FORD_GT, x, y)
#define LT(x, y) S_cmp(S, OP_FORD_LT, x, y)
#define DOT(a, b) FMA((a)[2], (b)[2], FMA((a)[1], (b)[1], MUL((a)[0], (b)[0])))

typedef struct {   // what the body needs of the module: types, variables and the ids it was given
    uint32_t t_v2, t_v4, p_in_f, p_uv4, sup, ci[3], cm[WATER_VEC4S];
    uint32_t t_depth, t_scene, hist;   // the sampled image types of the depth and the scene copy; the history texture
    int sea, steps;
    float share;
} Mod;

static uint32_t neg(Ssr *S, uint32_t x) {
    uint32_t id = (*S->next)++;
    put(S->b, OP_FNEGATE, 3, S->tf, id, x);
    return id;
}
static uint32_t load(Ssr *S, uint32_t type, uint32_t var) {
    uint32_t id = (*S->next)++;
    put(S->b, OP_LOAD, 3, type, id, var);
    return id;
}
// One texture read at (u, v) of a level, into n components.
static void texel(Ssr *S, const Mod *m, uint32_t type, uint32_t var, uint32_t u, uint32_t v, uint32_t lod, uint32_t *out, int n) {
    uint32_t img = load(S, type, var), uv = (*S->next)++, smp = (*S->next)++;
    put(S->b, OP_COMPOSITE_CONSTRUCT, 4, m->t_v2, uv, u, v);
    put(S->b, OP_IMAGE_SAMPLE_EXPLICIT, 6, m->t_v4, smp, img, uv, (uint32_t)IMG_LOD, lod);
    for (int c = 0; c < n; c++) out[c] = (*S->next)++, put(S->b, OP_COMPOSITE_EXTRACT, 4, S->tf, out[c], smp, (uint32_t)c);
}
// A view-space point on screen (0-1, y down), from P00 P11 P02 P12 and P03 P13; iw is 1 / its view depth.
static void on_screen(Ssr *S, const uint32_t pa[4], const uint32_t pb[4], const uint32_t q[3], uint32_t iw, uint32_t *u, uint32_t *v) {
    *u = FMA(MUL(ADD(FMA(pa[0], q[0], MUL(pa[2], q[2])), pb[0]), iw), K(0.5f), K(0.5f));
    *v = FMA(MUL(ADD(FMA(pa[1], q[1], MUL(pa[3], q[2])), pb[1]), iw), K(-0.5f), K(0.5f));
}
// A color read from a picture, made finite: one infinite or invalid pixel would spread through the mixes and the bloom.
static void clean(Ssr *S, uint32_t c[3]) {
    for (int k = 0; k < 3; k++) c[k] = MIN(MAX(c[k], K(0)), K(64000));
}
static uint32_t inside(Ssr *S, uint32_t u, uint32_t v) {
    uint32_t a = AND(GT(u, K(0)), LT(u, K(1)));
    return AND(a, AND(GT(v, K(0)), LT(v, K(1))));
}

// The reflection of the pixel: its color in mixc (over k, as refl_c is before the shader multiplies it) and its weight.
static uint32_t body(Ssr *S, const Mod *m, const SsrParts *parts, uint32_t mixc[3]) {
    uint32_t f[WATER_VEC4S][4];   // the fields of water.h
    for (int k = 0; k < WATER_VEC4S; k++) {
        uint32_t fa = (*S->next)++;
        put(S->b, OP_ACCESS_CHAIN, 4, m->p_uv4, fa, m->sup, m->cm[k]);
        uint32_t v = load(S, m->t_v4, fa);
        for (int c = 0; c < 4; c++) f[k][c] = (*S->next)++, put(S->b, OP_COMPOSITE_EXTRACT, 4, S->tf, f[k][c], v, (uint32_t)c);
    }
    const uint32_t *up = f[0], *xa = f[1], *proj = f[2], *prest = f[3], za = f[3][2], zb = f[3][3], sky_lod = f[0][3];
    uint32_t p[3], vv[3], nd[3];
    for (int c = 0; c < 3; c++) {
        uint32_t ac = (*S->next)++;
        put(S->b, OP_ACCESS_CHAIN, 4, m->p_in_f, ac, parts->in_pos, m->ci[c]);
        p[c] = load(S, S->tf, ac), vv[c] = load(S, S->tf, parts->v[c]);
        nd[c] = FMA(K(1 - FLAT), SUB(load(S, S->tf, parts->n[c]), up[c]), up[c]);
    }
    uint32_t kk = parts->k ? load(S, S->tf, parts->k) : K(1);
    // The eye direction mirrored about the eased normal, lifted off the water.
    uint32_t inv = S_x(S, GLSL_ISQRT, 1, MAX(DOT(nd, nd), K(1e-6f)), 0, 0), r[3];
    for (int c = 0; c < 3; c++) nd[c] = MUL(nd[c], inv);
    uint32_t ndv = DOT(nd, vv);
    for (int c = 0; c < 3; c++) r[c] = FMA(MUL(K(-2), ndv), nd[c], vv[c]);
    uint32_t ru = DOT(r, up), lift = MAX(SUB(K(0.02f), ru), K(0));
    for (int c = 0; c < 3; c++) r[c] = FMA(lift, up[c], r[c]);
    inv = S_x(S, GLSL_ISQRT, 1, DOT(r, r), 0, 0);
    for (int c = 0; c < 3; c++) r[c] = MUL(r[c], inv);

    // The march. With ar the view depth gained per meter of ray and w0 the pixel's view depth, t = w0 / ar * u / (1 - u)
    // puts the samples u = 0.97 i / steps evenly between the pixel and the vanishing point.
    uint32_t ar = neg(S, r[2]), w0 = neg(S, p[2]);
    uint32_t scale = MIN(B(OP_FDIV, w0, MAX(ar, K(1e-3f))), K(DIST)), iza = B(OP_FDIV, K(1), za);
    uint32_t qp[3] = {p[0], p[1], p[2]}, qh[3] = {p[0], p[1], p[2]};   // the last sample, the hit
    uint32_t found = 0, dprev = K(-1), wprev = w0, lin = 0;
    for (int i = 1; i <= m->steps; i++) {
        float ui = 0.97f * (float)i / (float)m->steps;
        uint32_t t = MIN(MUL(scale, K(ui / (1 - ui))), K(DIST)), q[3], u, v, ch[3];
        for (int c = 0; c < 3; c++) q[c] = FMA(t, r[c], p[c]);
        uint32_t cw = neg(S, q[2]);
        on_screen(S, proj, prest, q, B(OP_FDIV, K(1), MAX(cw, K(0.05f))), &u, &v);
        texel(S, m, m->t_depth, parts->depth, u, v, K(0), ch, 3);
        uint32_t zs = FMA(ch[2], K(8160), FMA(ch[1], K(31.875f), MUL(ch[0], K(0.124512f))));
        uint32_t diff = SUB(cw, MUL(SUB(zs, zb), iza));   // view meters the ray is behind the scene
        uint32_t thick = FMA(ABS(SUB(cw, wprev)), K(m->sea ? SEA_SPAN : LAKE_SPAN), K(THICK));
        uint32_t in = AND(inside(S, u, v), GT(cw, K(0.3f)));
        uint32_t hit = AND(in, AND(GT(diff, K(0)), LT(diff, thick)));
        uint32_t fresh = found ? AND(hit, S_not(S, found)) : hit;
        uint32_t hq[3] = {q[0], q[1], q[2]};
        if (i > 1) {   // where the depth difference crossed zero between the last sample and this one
            uint32_t fx = S_sat(S, B(OP_FDIV, dprev, SUB(dprev, diff)));
            fx = S_sel(S, GT(dprev, K(0)), K(1), fx);   // the last sample was behind something nearer: this one
            for (int c = 0; c < 3; c++) hq[c] = MIX(qp[c], q[c], fx);
        }
        for (int c = 0; c < 3; c++) qh[c] = S_sel(S, fresh, hq[c], qh[c]), qp[c] = q[c];
        found = found ? S_cmp(S, OP_LOGICAL_OR, found, hit) : hit;
        dprev = diff, wprev = cw, lin = in;
    }
    uint32_t far = AND(S_not(S, found), AND(lin, S_not(S, GT(dprev, K(0)))));   // sky or a far ridge: a hit at infinity
    // Projected here, not mixed from the samples' places on screen: those do not move evenly along the ray.
    uint32_t xs[3], fu, fv, col[3];
    for (int c = 0; c < 3; c++) xs[c] = S_sel(S, found, qh[c], qp[c]);
    on_screen(S, proj, prest, xs, B(OP_FDIV, K(1), MAX(neg(S, xs[2]), K(0.05f))), &fu, &fv);
    texel(S, m, m->t_scene, parts->scene, fu, fv, K(0), col, 3);
    clean(S, col);

    // Last frame's finished picture (vk_water_hist.c) has what is drawn after the scene copy: clouds, falls, spray. The hit
    // goes into that picture's view and is projected; a sky pixel goes by its direction only. Hits at or under the water's
    // own level keep the scene copy: there the picture shows water, which would mirror itself.
    uint32_t tw = S_sel(S, found, K(1), K(0)), x[3], xu, xv, h[3];
    for (int c = 0; c < 3; c++) x[c] = FMA(f[4 + c][3], tw, DOT(f[4 + c], xs));
    uint32_t xw = neg(S, x[2]);
    on_screen(S, f[7], f[8], x, B(OP_FDIV, K(1), MAX(xw, K(0.05f))), &xu, &xv);
    uint32_t xin = AND(inside(S, xu, xv), GT(xw, K(0.05f))), over[3];
    for (int c = 0; c < 3; c++) over[c] = SUB(qh[c], p[c]);
    uint32_t hw = S_sel(S, found, STEP(K(0.1f), K(0.5f), DOT(over, up)), K(1));
    hw = S_sel(S, xin, MUL(f[1][3], hw), K(0));
    uint32_t hon = GT(hw, K(0));
    texel(S, m, m->t_scene, m->hist, xu, xv, K(0), h, 3);
    clean(S, h);
    for (int c = 0; c < 3; c++) col[c] = S_sel(S, hon, MIX(col[c], h[c], hw), col[c]);

    uint32_t edge = MUL(MUL(S_sat(S, MUL(fu, K(10))), S_sat(S, MUL(SUB(K(1), fu), K(10)))),
                        MUL(S_sat(S, MUL(fv, K(10))), S_sat(S, MUL(SUB(K(1), fv), K(10)))));
    uint32_t trust = S_sel(S, S_cmp(S, OP_LOGICAL_OR, found, far), MUL(edge, STEP(K(0), K(0.25f), ar)), K(0));
    uint32_t fade = MUL(trust, K(m->share));
    if (m->sea) {
        uint32_t land = MIX(K(SEA_LAND_NEAR), K(SEA_LAND), STEP(K(15.0f * 15.0f), K(120.0f * 120.0f), DOT(over, over)));
        uint32_t share = S_sel(S, found, land, K(1));
        // Sky for what the march could not give: rays that left the screen, and what the faint land leaves free. It comes
        // from the map of the sky by world direction (shaders/water_sky.comp), eased over time: sky read off the screen
        // flickers when cliffs slide across it, and the game's flat picture has two hard tones, which ripples turn into
        // blotches. Steep rays see the darker sky overhead.
        uint32_t wz[3], mc[4];   // the world's z axis in view space: x cross up
        for (int c = 0; c < 3; c++) {
            int c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            wz[c] = SUB(MUL(xa[c1], up[c2]), MUL(xa[c2], up[c1]));
        }
        uint32_t sc = B(OP_FDIV, K(0.45f), ADD(K(1), MAX(ru, K(0.02f))));
        texel(S, m, m->t_scene, m->hist, FMA(DOT(r, xa), sc, K(0.5f)), FMA(DOT(r, wz), sc, K(0.5f)), sky_lod, mc, 4);
        clean(S, mc);
        uint32_t known = S_sel(S, GT(sky_lod, K(0)), S_sat(S, mc[3]), K(0));
        uint32_t dim = MIX(K(1), K(SEA_ZENITH), STEP(K(0.2f), K(0.9f), ru));
        // The screen's own picture turns into the map's sky toward the screen's edge, where the map alone goes on. Its
        // share is of the fade below, so sky meets sky however much of the map is known; land does once the map is.
        uint32_t own = B(OP_FDIV, trust, MAX(MIX(trust, K(1), known), K(1e-3f)));
        uint32_t full[3];   // the same without dim, to tell how bright it is: only the map's share is dimmed
        for (int c = 0; c < 3; c++) {
            uint32_t from = col[c], solid = MUL(land, trust);
            for (int k = 0; k < 2; k++) {
                uint32_t sk = k ? MUL(mc[c], dim) : mc[c], lc = MIX(from, MIX(sk, from, solid), known);
                *(k ? &col[c] : &full[c]) = S_sel(S, found, lc, S_sel(S, far, MIX(sk, from, own), sk));
            }
        }
        // The sky goes on past the screen's edge and behind the camera, so its map needs no fade; while little is known of
        // the sky, less of it.
        fade = MUL(MIX(fade, K(m->share), known), MIX(share, K(1), known));
        // The game's own dark sea stays where one looks down into it, and the sky takes over toward the horizon, as on real
        // water. Up close only what is brighter than the sky's average (the map's corner) shines: the sun's glow, lit
        // clouds, the moon. All of a sunset in the sea would leave none of its blue.
        uint32_t avg[4], luma[2];
        texel(S, m, m->t_scene, m->hist, K(0), K(0), sky_lod, avg, 4);
        clean(S, avg);
        for (int k = 0; k < 2; k++) {
            const uint32_t *c = k ? avg : full;
            luma[k] = FMA(c[0], K(0.2126f), FMA(c[1], K(0.7152f), MUL(c[2], K(0.0722f))));
        }
        uint32_t level = SUB(K(1), S_sat(S, ABS(ndv)));
        uint32_t ang = MIX(K(SEA_DOWN), K(1), S_x(S, GLSL_POW, 2, MAX(level, K(1e-4f)), K(SEA_FALL), 0));
        uint32_t hi = STEP(K(1), K(SEA_BRIGHT), B(OP_FDIV, luma[0], MAX(luma[1], K(1e-4f))));
        hi = S_sel(S, AND(GT(sky_lod, K(0)), GT(avg[3], K(0))), MUL(hi, K(SEA_GLINT)), K(0));
        fade = MUL(fade, MAX(ang, hi));
    }
    for (int c = 0; c < 3; c++) mixc[c] = B(OP_FDIV, col[c], MAX(kk, K(1e-3f)));   // the scene copy is lit already
    return fade;
}

// A plain 2D float texture (not an array, not multisampled): what the body's reads need of the depth and the scene copy.
static int plain_2d(const Sg *g, const uint32_t *pointee, uint32_t var) {
    uint32_t t = pointee[g->w[g->at[var] + 1]];
    if (sg_op(g, t) != OP_TYPE_SAMPLED_IMAGE) return 0;
    const uint32_t im = g->w[g->at[t] + 2], *i = g->w + (im < g->bound ? g->at[im] : 0);
    return sg_op(g, im) == OP_TYPE_IMAGE && i[0] >> 16 >= 9 && sg_op(g, i[2]) == OP_TYPE_FLOAT && i[3] == 1 && !i[5] && !i[6];
}

int water_spirv(const uint32_t *w, uint64_t n, uint32_t **out, uint64_t *out_n, int *sea) {
    int done = 0, unpack = 0;
    if (n < 5 || n > 1u << 24 || w[0] != 0x07230203) return 0;
    // All of them unpack the scene's depth, with a constant few other shaders have.
    for (uint64_t i = 5; i < n && !unpack; i++) unpack = w[i] == fbits(8160);
    uint32_t bound = w[3];
    if (!unpack || bound < 2 || bound > 1u << 22) return 0;
    uint64_t *at = calloc(bound, sizeof *at);
    uint32_t *loc = calloc(bound, sizeof *loc), *pointee = calloc(bound, sizeof *pointee), *code = NULL;
    uint8_t *flag = calloc(bound, 1), *cube = calloc(bound, 1);   // flag: bit 0 binding 0, 1 set 0
    Sg g = {.w = w, .n = n, .bound = bound, .at = at, .nst = calloc(bound, 4), .head = calloc(bound, 4),
            .nxt = calloc(n, 4), .wl = calloc(bound, 4), .seen = calloc(bound, 1)};
    if (!at || !loc || !pointee || !flag || !cube || !g.nst || !g.head || !g.nxt || !g.wl || !g.seen) goto done;
    uint32_t glsl = 0, t_uint = 0, t_float = 0, t_bool = 0, sup = 0, sup_t = 0;
    Mod m = {.sea = 1};   // no cube map: the open sea's kind of shader
    uint64_t func_at = 0, types_at = 0;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) goto done;
        const uint32_t *a = w + i + 1;
        switch (op) {
        case OP_EXT_INST_IMPORT:
            if (len >= 3 && (len - 2) * 4 >= 13 && !memcmp(a + 1, "GLSL.std.450", 13)) glsl = a[0];
            break;
        case OP_DECORATE:
            if (len >= 4 && a[0] < bound && a[1] == DEC_BINDING && a[2] == 0) flag[a[0]] |= 1;
            if (len >= 4 && a[0] < bound && a[1] == DEC_SET && a[2] == 0) flag[a[0]] |= 2;
            if (len >= 4 && a[0] < bound && a[1] == DEC_LOCATION) loc[a[0]] = a[2] + 1;
            break;
        case OP_TYPE_BOOL: if (len == 2 && !t_bool) t_bool = a[0]; break;
        case OP_TYPE_INT: if (len == 4 && a[1] == 32 && a[2] == 0 && !t_uint) t_uint = a[0]; break;
        case OP_TYPE_FLOAT: if (len == 3 && a[1] == 32 && !t_float) t_float = a[0]; break;
        case OP_TYPE_VECTOR:
            if (len == 4 && t_float && a[1] == t_float && a[2] == 2 && !m.t_v2) m.t_v2 = a[0];
            if (len == 4 && t_float && a[1] == t_float && a[2] == 4 && !m.t_v4) m.t_v4 = a[0];
            break;
        case OP_TYPE_POINTER:
            if (len == 4 && a[0] < bound) {
                pointee[a[0]] = a[2];
                if (a[1] == SC_INPUT && t_float && a[2] == t_float && !m.p_in_f) m.p_in_f = a[0];
                if (a[1] == SC_UNIFORM && m.t_v4 && a[2] == m.t_v4 && !m.p_uv4) m.p_uv4 = a[0];
            }
            break;
        case OP_VARIABLE:
            if (len >= 4 && a[0] < bound && a[1] < bound) {
                uint32_t t = pointee[a[0]];
                if (a[2] == SC_UNIFORM && (flag[a[1]] & 3) == 3 && t < bound && at[t] && !sup) sup = a[1], sup_t = t;
                if (a[2] == 0 && t < bound && at[t] && (w[at[t]] & 0xffff) == OP_TYPE_SAMPLED_IMAGE) {
                    uint32_t im = w[at[t] + 2];
                    if (im < bound && at[im] && (w[at[im]] & 0xffff) == OP_TYPE_IMAGE && w[at[im] + 3] == 3)
                        cube[a[1]] = 1, m.sea = 0;
                }
            }
            break;
        case OP_STORE:   // the chain runs from the last store back
            if (len >= 3 && a[0] < bound) g.nxt[i] = g.head[a[0]], g.head[a[0]] = (uint32_t)i, g.nst[a[0]]++;
            break;
        case OP_FUNCTION: if (!func_at) func_at = i; break;
        default: break;
        }
        if (op >= 19 && op <= 39 && len >= 2 && a[0] < bound) at[a[0]] = i;
        else if (sg_has_result(op) && len >= 3 && a[1] < bound) at[a[1]] = i;
        if (op >= 19 && op <= 39 && !types_at) types_at = i;
        i += len;
    }
    SsrParts parts;
    const char *why = "";
    if (!ssr_find(&g, cube, loc, &parts, &why)) {
        if (strcmp(why, "no cube map"))
            rt_log("water reflections: a shader that reads the scene's depth is not of this formula (%s): it stays the game's", why);
        goto done;
    }
    if (!glsl || !t_uint || !t_float || !m.t_v2 || !m.t_v4 || !t_bool || !m.p_in_f || !sup || !func_at || !types_at ||
        sg_op(&g, sup_t) != OP_TYPE_STRUCT || at[m.t_v4] > at[sup_t] || !plain_2d(&g, pointee, parts.depth) ||
        !plain_2d(&g, pointee, parts.scene)) {
        rt_log("water reflections: a water shader's types are not the expected ones: it stays the game's");
        goto done;
    }
    uint32_t members = (w[at[sup_t]] >> 16) - 2, hbind = 0, hset = 0, next = bound;
    for (uint64_t i = 5; i < types_at; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        // the support block must end before the water's fields
        if (op == OP_MEMBER_DECORATE && len >= 5 && w[i + 1] == sup_t && w[i + 3] == DEC_OFFSET && w[i + 4] >= WATER_SUPPORT_OFFSET) {
            rt_log("water reflections: a water shader's support block is too long: it stays the game's");
            goto done;
        }
        if (op != OP_DECORATE || len < 4) continue;   // the history texture: the next free binding, in the scene copy's set
        if (w[i + 2] == DEC_BINDING && w[i + 3] >= hbind) hbind = w[i + 3] + 1;
        if (w[i + 2] == DEC_SET && w[i + 1] == parts.scene) hset = w[i + 3];
    }
    int new_uv4 = !m.p_uv4;
    if (new_uv4) m.p_uv4 = next++;
    uint32_t p_tex = w[at[parts.scene] + 1];
    m.sup = sup, m.hist = next++, m.t_depth = pointee[w[at[parts.depth] + 1]], m.t_scene = pointee[p_tex];
    m.steps = m.sea ? SEA_STEPS : LAKE_STEPS, *sea = m.sea;
    m.share = m.sea || !parts.k ? SEA_SHARE : LAKE_SHARE;   // no k: the kind under New LA
    for (int k = 0; k < WATER_VEC4S; k++) m.cm[k] = next++;
    for (int c = 0; c < 3; c++) m.ci[c] = next++;

    // The body first (its constants go in front of the function), then the copy: member decorations, constants, the struct's
    // new members, the body before refl_c's first product, and each product renamed and mixed.
    Out bb = {.cap = 6000 + (uint64_t)m.steps * 500}, b = {0};
    bb.o = code = malloc(bb.cap * sizeof *code);
    if (!code) goto done;
    Ssr s = {.b = &bb, .next = &next, .tf = t_float, .tb = t_bool, .glsl = glsl}, *S = &s;
    uint32_t mixc[3], fade = body(S, &m, &parts, mixc), use = GT(fade, K(0)), one = K(1);
    b.cap = n + bb.n + 256 + 4 * (uint64_t)s.nc;
    b.o = malloc(b.cap * sizeof *b.o);
    if (!b.o) goto done;
    memcpy(b.o, w, 5 * sizeof *w);
    b.n = 5, b.bad = bb.bad || s.bad;
    for (uint64_t i = 5; i < n && !b.bad;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, extra = 0;
        if (i == types_at) {
            for (uint32_t k = 0; k < WATER_VEC4S; k++)
                put(&b, OP_MEMBER_DECORATE, 4, sup_t, members + k, (uint32_t)DEC_OFFSET, WATER_SUPPORT_OFFSET + 16u * k);
            put(&b, OP_DECORATE, 3, m.hist, (uint32_t)DEC_BINDING, hbind);
            put(&b, OP_DECORATE, 3, m.hist, (uint32_t)DEC_SET, hset);
        }
        if (i == func_at) {
            if (new_uv4) put(&b, OP_TYPE_POINTER, 3, m.p_uv4, (uint32_t)SC_UNIFORM, m.t_v4);
            put(&b, OP_VARIABLE, 3, p_tex, m.hist, 0u);
            for (uint32_t k = 0; k < WATER_VEC4S; k++) put(&b, OP_CONSTANT, 3, t_uint, m.cm[k], members + k);
            for (uint32_t c = 0; c < 3; c++) put(&b, OP_CONSTANT, 3, t_uint, m.ci[c], c);
            for (int k = 0; k < s.nc; k++) put(&b, OP_CONSTANT, 3, t_float, s.cid[k], fbits(s.cval[k]));
        }
        if (i == parts.first) {
            if (b.n + bb.n > b.cap) { b.bad = 1; break; }
            memcpy(b.o + b.n, code, bb.n * sizeof *code);
            b.n += bb.n;
        }
        int ch = -1;
        for (int c = 0; c < 3; c++)
            if (i == at[parts.rc[c]]) ch = c;
        if (ch >= 0) {
            // A select, not a bare mix: a NaN from a missed ray times a zero fade is still NaN. refl_c's own id stays on an
            // FMul (by 1): the shader decorates it NoContraction, which only arithmetic may carry.
            uint32_t old = next++, mx = next++, sl = next++;
            put(&b, OP_FMUL, 4, w[i + 1], old, w[i + 3], w[i + 4]);
            put(&b, OP_EXT_INST, 7, t_float, mx, glsl, (uint32_t)GLSL_FMIX, old, mixc[ch], fade);
            put(&b, OP_SELECT, 5, t_float, sl, use, mx, old);
            put(&b, OP_FMUL, 4, t_float, parts.rc[ch], sl, one);
            i += len;
            continue;
        }
        if (op == OP_ENTRY_POINT && w[1] >= 0x10400) extra = 1;   // from SPIR-V 1.4 on the interface lists every global
        else if (op == OP_TYPE_STRUCT && w[i + 1] == sup_t) extra = WATER_VEC4S;
        if (b.n + len + extra > b.cap) { b.bad = 1; break; }
        memcpy(b.o + b.n, w + i, len * sizeof *w);
        b.o[b.n] = (len + extra) << 16 | op;
        b.n += len;
        for (uint32_t k = 0; k < extra; k++) b.o[b.n++] = op == OP_ENTRY_POINT ? m.hist : m.t_v4;
        i += len;
    }
    if (b.bad) {
        rt_log("water reflections: a rewritten water shader overflowed: it stays the game's");
        free(b.o);
        goto done;
    }
    b.o[3] = next;
    *out = b.o, *out_n = b.n, done = (int)hbind + 1;
done:
    free(at), free(loc), free(pointee), free(flag), free(cube), free(code);
    free(g.nst), free(g.head), free(g.nxt), free(g.wl), free(g.seen);
    return done;
}
