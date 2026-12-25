// runtime/water.c without the game: small fragment shaders of the three forms it knows (a lake's with a cube map, New LA's
// without the scale k, the open sea's with a flat sky picture) are written here as SPIR-V and rewritten. Checked: which
// ones it takes and which it leaves alone; the added binding, support block members and image samples; that the game's own
// words stay as they are; and water_fields. With a folder as argument each rewritten module is written there, for
// spirv-val (water_test.py). Prints "ok" and exits 0.
#include "water.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void rt_log(const char *fmt, ...) { (void)fmt; }

#define FAIL(...) do { printf(__VA_ARGS__); printf("\n"); return 1; } while (0)

enum { LAKE, NEW_LA, SEA, KINDS };
enum { NO_DEPTH = 1, NO_MIRROR = 2, BIG_BLOCK = 4, ARRAYS = 8 };   // what a shader lacks, or has too much of
enum { DEPTH_BINDING = 4, SCENE_BINDING = 5 };

static uint32_t W[4096], N, next_id;
static void op(uint32_t o, int n, ...) {
    va_list ap;
    va_start(ap, n);
    W[N++] = (uint32_t)(n + 1) << 16 | o;
    for (int i = 0; i < n; i++) W[N++] = va_arg(ap, uint32_t);
    va_end(ap);
}
static uint32_t id(void) { return next_id++; }
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static uint32_t t_f, t_v4, glsl;
static uint32_t ld(uint32_t v) { uint32_t r = id(); op(61, 3, t_f, r, v); return r; }
static uint32_t mul(uint32_t a, uint32_t b) { uint32_t r = id(); op(133, 4, t_f, r, a, b); return r; }
static uint32_t neg(uint32_t a) { uint32_t r = id(); op(127, 3, t_f, r, a); return r; }
static uint32_t fma3(uint32_t a, uint32_t b, uint32_t c) { uint32_t r = id(); op(12, 7, t_f, r, glsl, 50u, a, b, c); return r; }
static uint32_t ext1(uint32_t f, uint32_t a) { uint32_t r = id(); op(12, 5, t_f, r, glsl, f, a); return r; }
static uint32_t part(uint32_t v4, uint32_t c) { uint32_t r = id(); op(81, 4, t_f, r, v4, c); return r; }
static void st(uint32_t v, uint32_t x) { op(62, 2, v, x); }

static void shader(int kind, int without) {
    N = 5, next_id = 1;
    glsl = id();
    uint32_t t_void = id(), t_fn = id(), t_u = id(), t_v2 = id(), t_v3 = id(), t_bool = id(), main_ = id(), label = id();
    t_f = id(), t_v4 = id();
    uint32_t p_in4 = id(), p_in = id(), p_out4 = id(), p_out = id(), p_fn = id(), p_fn4 = id(), t_blk = id(), p_blk = id();
    uint32_t t_2d = id(), t_s2d = id(), p_s2d = id(), t_cube = id(), t_scube = id(), p_scube = id();
    uint32_t in = id(), out = id(), blk = id(), refl_tex = id(), depth = id(), scene = id();
    uint32_t c_u[4], c_m2 = id(), c_8160 = id(), c_32 = id(), c_small = id(), c_half = id(), c_one = id();
    for (int c = 0; c < 4; c++) c_u[c] = id();
    uint32_t p[3], v[3], n[3], inv = id(), dot = id(), k = id(), su = id(), sv = id(), dv = id(), rv = id(), cv = id();
    for (int c = 0; c < 3; c++) p[c] = id(), v[c] = id(), n[c] = id();

    op(17, 1, 1u);
    W[N++] = 6u << 16 | 11, W[N++] = glsl, memcpy(W + N, "GLSL.std.450\0\0\0", 16), N += 4;
    op(14, 2, 0u, 1u);
    W[N++] = 7u << 16 | 15, W[N++] = 4, W[N++] = main_, memcpy(W + N, "main\0\0\0", 8), N += 2;
    W[N++] = in, W[N++] = out;
    op(16, 2, main_, 7u);
    op(71, 3, in, 30u, 0u), op(71, 3, out, 30u, 0u);
    op(71, 2, t_blk, 2u), op(72, 4, t_blk, 0u, 35u, without & BIG_BLOCK ? WATER_SUPPORT_OFFSET : 0u);
    op(71, 3, blk, 33u, 0u), op(71, 3, blk, 34u, 0u);
    op(71, 3, refl_tex, 33u, 3u), op(71, 3, refl_tex, 34u, 0u);
    op(71, 3, depth, 33u, (uint32_t)DEPTH_BINDING), op(71, 3, depth, 34u, 0u);
    op(71, 3, scene, 33u, (uint32_t)SCENE_BINDING), op(71, 3, scene, 34u, 0u);
    op(19, 1, t_void), op(33, 2, t_fn, t_void), op(20, 1, t_bool), op(21, 3, t_u, 32u, 0u), op(22, 2, t_f, 32u);
    op(23, 3, t_v2, t_f, 2u), op(23, 3, t_v3, t_f, 3u), op(23, 3, t_v4, t_f, 4u);
    op(32, 3, p_in4, 1u, t_v4), op(32, 3, p_in, 1u, t_f), op(32, 3, p_out4, 3u, t_v4), op(32, 3, p_out, 3u, t_f);
    op(32, 3, p_fn, 7u, t_f), op(32, 3, p_fn4, 7u, t_v4);
    op(30, 2, t_blk, t_v4), op(32, 3, p_blk, 2u, t_blk);
    op(25, 8, t_2d, t_f, 1u, 0u, without & ARRAYS ? 1u : 0u, 0u, 1u, 0u), op(27, 2, t_s2d, t_2d), op(32, 3, p_s2d, 0u, t_s2d);
    op(25, 8, t_cube, t_f, 3u, 0u, 0u, 0u, 1u, 0u), op(27, 2, t_scube, t_cube), op(32, 3, p_scube, 0u, t_scube);
    for (uint32_t c = 0; c < 4; c++) op(43, 3, t_u, c_u[c], c);
    op(43, 3, t_f, c_m2, bits(without & NO_MIRROR ? -3 : -2)), op(43, 3, t_f, c_8160, bits(without & NO_DEPTH ? 8161 : 8160));
    op(43, 3, t_f, c_32, bits(31.875f)), op(43, 3, t_f, c_small, bits(0.124512f));
    op(43, 3, t_f, c_half, bits(0.5f)), op(43, 3, t_f, c_one, bits(1));
    op(59, 3, p_in4, in, 1u), op(59, 3, p_out4, out, 3u), op(59, 3, p_blk, blk, 2u);
    op(59, 3, kind == SEA ? p_s2d : p_scube, refl_tex, 0u), op(59, 3, p_s2d, depth, 0u), op(59, 3, p_s2d, scene, 0u);
    op(54, 4, t_void, main_, 0u, t_fn), op(248, 1, label);
    for (int c = 0; c < 3; c++) op(59, 3, p_fn, p[c], 7u), op(59, 3, p_fn, v[c], 7u), op(59, 3, p_fn, n[c], 7u);
    op(59, 3, p_fn, inv, 7u), op(59, 3, p_fn, dot, 7u), op(59, 3, p_fn, k, 7u), op(59, 3, p_fn, su, 7u), op(59, 3, p_fn, sv, 7u);
    op(59, 3, p_fn4, dv, 7u), op(59, 3, p_fn4, rv, 7u), op(59, 3, p_fn4, cv, 7u);

    for (uint32_t c = 0; c < 3; c++) {
        uint32_t ac = id();
        op(65, 4, p_in, ac, in, c_u[c]);
        st(p[c], ld(ac)), st(n[c], c == 1 ? c_one : c_small);
    }
    st(inv, ext1(32, fma3(ld(p[0]), ld(p[0]), fma3(ld(p[1]), ld(p[1]), mul(ld(p[2]), ld(p[2]))))));
    for (int c = 0; c < 3; c++) st(v[c], mul(ld(p[c]), ld(inv)));
    st(dot, fma3(ld(v[0]), ld(n[0]), fma3(ld(v[1]), ld(n[1]), mul(ld(v[2]), ld(n[2])))));
    st(k, c_half);
    uint32_t r[3], at, img, smp;
    for (int c = 0; c < 3; c++) r[c] = fma3(mul(ld(n[c]), ld(dot)), c_m2, ld(v[c]));
    at = id(), img = id(), smp = id();
    if (kind == SEA) op(80, 4, t_v2, at, r[0], r[1]);
    else op(80, 5, t_v3, at, r[0], r[1], r[2]);
    op(61, 3, kind == SEA ? t_s2d : t_scube, img, refl_tex), op(87, 4, t_v4, smp, img, at), st(rv, smp);
    st(su, c_half), st(sv, c_half), st(su, ld(p[0])), st(sv, ld(p[1]));   // the depth test's two choices
    at = id(), img = id(), smp = id();
    op(80, 4, t_v2, at, c_half, c_half), op(61, 3, t_s2d, img, depth), op(87, 4, t_v4, smp, img, at), st(dv, smp);
    uint32_t d = id();
    op(61, 3, t_v4, d, dv);
    uint32_t z = fma3(part(d, 2), c_8160, fma3(part(d, 1), c_32, mul(part(d, 0), c_small)));
    at = id(), img = id(), smp = id();
    op(80, 4, t_v2, at, ld(su), ld(sv)), op(61, 3, t_s2d, img, scene), op(87, 4, t_v4, smp, img, at), st(cv, smp);
    uint32_t refl = id(), refr = id(), rc[3], oc[3];
    op(61, 3, t_v4, refl, rv), op(61, 3, t_v4, refr, cv);
    for (uint32_t c = 0; c < 3; c++) rc[c] = mul(ext1(29, part(refl, c)), c_half);
    for (uint32_t c = 0; c < 3; c++) {
        oc[c] = kind == NEW_LA ? fma3(z, neg(part(refr, c)), rc[c]) : fma3(rc[c], ld(k), neg(part(refr, c)));
        uint32_t ac = id();
        op(65, 4, p_out, ac, out, c_u[c]), st(ac, oc[c]);
    }
    op(253, 0), op(56, 0);
    W[0] = 0x07230203, W[1] = 0x10300, W[2] = 0, W[3] = next_id, W[4] = 0;
}

static int count(const uint32_t *w, uint64_t n, uint32_t o) {
    int c = 0;
    for (uint64_t i = 5; i < n; i += w[i] >> 16) c += (w[i] & 0xffff) == o;
    return c;
}

static int rewrite(int kind, const char *dir) {
    static const char *const name[] = {"lake", "new-la", "sea"};
    static const int samples[] = {24 + 2, 24 + 2, 12 + 4};   // the march, the scene copy, the picture; the sea's sky map
    shader(kind, 0);
    uint32_t before[4096], *o = NULL;
    uint64_t n = 0;
    memcpy(before, W, sizeof before);
    int sea = -1, hist = water_spirv(W, N, &o, &n, &sea);
    if (memcmp(before, W, sizeof before)) FAIL("%s: the game's shader was changed", name[kind]);
    if (hist != SCENE_BINDING + 2) FAIL("%s: returned %d, expected %d", name[kind], hist, SCENE_BINDING + 2);
    if (dir) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s.spv", dir, name[kind]);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(o, 4, n, f) != n || fclose(f)) FAIL("%s: not written", path);
    }
    if (sea != (kind == 2)) FAIL("%s: sea is %d", name[kind], sea);
    if (o[3] <= W[3]) FAIL("%s: the id bound did not grow", name[kind]);
    if (count(o, n, 88) != samples[kind]) FAIL("%s: %d samples added, expected %d", name[kind], count(o, n, 88), samples[kind]);
    int members = 0, bound = 0;
    for (uint64_t i = 5; i < n; i += o[i] >> 16) {
        if (!(o[i] >> 16)) FAIL("%s: a broken instruction", name[kind]);
        if ((o[i] & 0xffff) == 72 && o[i + 3] == 35 && o[i + 4] >= WATER_SUPPORT_OFFSET) {
            if (o[i + 4] != WATER_SUPPORT_OFFSET + 16u * (uint32_t)members || o[i + 2] != 1u + (uint32_t)members)
                FAIL("%s: member %u at %u", name[kind], o[i + 2], o[i + 4]);
            members++;
        }
        if ((o[i] & 0xffff) == 71 && o[i + 2] == 33 && o[i + 3] == SCENE_BINDING + 1) bound++;
        if ((o[i] & 0xffff) == 30 && (o[i] >> 16) != 3 + WATER_VEC4S) FAIL("%s: the block has %u words", name[kind], o[i] >> 16);
    }
    if (members != WATER_VEC4S || bound != 1) FAIL("%s: %d members, %d new bindings", name[kind], members, bound);
    free(o);
    return 0;
}

static int left_alone(int kind, int without) {
    uint32_t *o = NULL;
    uint64_t n = 0;
    int sea;
    shader(kind, without);
    if (water_spirv(W, N, &o, &n, &sea) || o) FAIL("form %d without %d: rewritten", kind, without);
    return 0;
}

static int fields(void) {
    float c[192] = {0}, o[WATER_FLOATS];
    // a camera turned about the vertical and pitched: view rows, then an OpenGL projection
    const float cy = cosf(0.7f), sy = sinf(0.7f), cp = cosf(-0.3f), sp = sinf(-0.3f);
    const float view[12] = {cy, 0, -sy, 10, sp * sy, cp, sp * cy, 20, cp * sy, -sp, cp * cy, 30};
    memcpy(c, view, sizeof view);
    c[12] = 1.2f, c[14] = 0.01f, c[17] = 2.1f, c[18] = -0.02f, c[22] = -1, c[23] = -0.2f, c[26] = -1;
    c[93] = 0.1f, c[94] = 0.5f;
    if (!water_fields(c, o)) FAIL("fields: a perspective camera was turned down");
    for (int k = 0; k < 3; k++)
        if (o[k] != view[4 * k + 1] || o[4 + k] != view[4 * k]) FAIL("fields: the world's axes");
    if (o[8] != 1.2f || o[9] != 2.1f || o[10] != 0.01f || o[11] != -0.02f) FAIL("fields: the projection");
    // the packed depth of a point 50 m away, as the game's vertex shader writes it, and back
    const float w = 50, packed = (c[22] * -w + c[23] - c[93]) * c[94];
    if (fabsf((packed - o[15]) / o[14] - w) > 1e-3f) FAIL("fields: the scene depth");
    for (int k = 16; k < WATER_FLOATS; k++) if (o[k]) FAIL("fields: field %d is not zero", k);
    if (water_fields(NULL, o)) FAIL("fields: no block");
    c[3] = c[7] = 0, c[14] = NAN;
    if (water_fields(c, o)) FAIL("fields: an invalid number was taken");
    c[14] = 0.01f, c[26] = 0, c[27] = 1;
    if (water_fields(c, o)) FAIL("fields: an orthographic camera was taken");
    return 0;
}

int main(int argc, char **argv) {
    for (int k = 0; k < KINDS; k++)
        if (rewrite(k, argc > 1 ? argv[1] : NULL) || left_alone(k, NO_DEPTH) || left_alone(k, NO_MIRROR) || left_alone(k, BIG_BLOCK) ||
            left_alone(k, ARRAYS))
            return 1;
    if (fields()) return 1;
    printf("ok\n");
    return 0;
}
