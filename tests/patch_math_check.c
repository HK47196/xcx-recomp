// Standalone verification harness for runtime/patch_math.h.
// Built and invoked by tests/patch_math_test.py with and without -DRT_VLOCALS=1 and with MXCSR FTZ|DAZ off and on.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "simd.h"
#include "patch_math.h"

static uint32_t f2u(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static float u2f(uint32_t u) {
    float x;
    memcpy(&x, &u, sizeof x);
    return x;
}

static int set_ftz_daz(int on) {
    unsigned cur = _mm_getcsr();
    unsigned want = (cur & ~0xE040u) | (on ? 0x8040u : 0u);
    _mm_setcsr(want);
    unsigned after = _mm_getcsr();
    if ((after & 0x8040u) != (on ? 0x8040u : 0u)) {
        fprintf(stderr, "FAIL MXCSR FTZ|DAZ mismatch: got 0x%x want on=%d\n", after, on);
        return 1;
    }
    return 0;
}

static int check_oracle(const char *path, int fz, long expected_count) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        fprintf(stderr, "cannot open oracle %s\n", path);
        return 1;
    }
    int fails = 0;
    long count = 0;
    char line[256];
    int max_step_keep = 0, max_step_gain = 0;
    unsigned worst_keep_d = 0, worst_keep_s = 0, worst_gain_d = 0, worst_gain_s = 0;

    while (fgets(line, sizeof line, fp)) {
        unsigned mode, du, su, lo_u, hi_u, cr_u;
        char extra;
        if (sscanf(line, "%u %x %x %x %x %x %c", &mode, &du, &su, &lo_u, &hi_u, &cr_u, &extra) != 6) {
            fprintf(stderr, "MALFORMED oracle line %ld: %s", count + 1, line);
            fclose(fp);
            return 1;
        }
        float d = u2f(du);
        float s = u2f(su);
        float out = mode == 0 ? rt_ema_keep(d, s) : rt_ema_gain(d, s);
        uint32_t ou = f2u(out);
        count++;

        // Unit-scale passthrough must return exact original bits even for subnormals under FZ=1.
        if (su == 0x3F800000u) {
            if (ou != du) {
                if (fails < 16)
                    fprintf(stderr, "UNIT PASSTHROUGH FAIL fz=%d mode=%u d=%08x got=%08x\n", fz, mode, du, ou);
                fails++;
            }
            continue;
        }

        if (fz) {
            // Strictly subnormal mathematical result: FTZ must flush to +0.
            if (hi_u < 0x00800000u) {
                if (ou != 0x00000000u) {
                    if (fails < 16)
                        fprintf(stderr, "FZ FLUSH FAIL mode=%u d=%08x s=%08x got=%08x [%08x,%08x]\n",
                                mode, du, su, ou, lo_u, hi_u);
                    fails++;
                }
                continue;
            }
            // Boundary straddling subnormal and MIN_NORMAL: allow +0 (flushed down) or hi_u (rounded up).
            if (lo_u < 0x00800000u) {
                if (ou != 0x00000000u && ou != hi_u) {
                    if (fails < 16)
                        fprintf(stderr, "FZ BOUNDARY FAIL mode=%u d=%08x s=%08x got=%08x [%08x,%08x]\n",
                                mode, du, su, ou, lo_u, hi_u);
                    fails++;
                }
                continue;
            }
        }

        // Strict < 1.0 real ULP: out must equal either the floor or ceiling float32 bracketing the exact real value.
        if (ou != lo_u && ou != hi_u) {
            if (fails < 16)
                fprintf(stderr, "ORACLE FAIL fz=%d mode=%u d=%08x s=%08x got=%08x cr=%08x [%08x,%08x]\n",
                        fz, mode, du, su, ou, cr_u, lo_u, hi_u);
            fails++;
        }
        int step = (int)(ou > cr_u ? ou - cr_u : cr_u - ou);
        if (mode == 0 && step > max_step_keep) {
            max_step_keep = step;
            worst_keep_d = du;
            worst_keep_s = su;
        }
        if (mode == 1 && step > max_step_gain) {
            max_step_gain = step;
            worst_gain_d = du;
            worst_gain_s = su;
        }
        if (step > 1) {
            if (fails < 16)
                fprintf(stderr, "STEP>1 FAIL fz=%d mode=%u d=%08x s=%08x got=%08x cr=%08x step=%d\n",
                        fz, mode, du, su, ou, cr_u, step);
            fails++;
        }
    }
    if (ferror(fp)) {
        fprintf(stderr, "read error on oracle %s\n", path);
        fclose(fp);
        return 1;
    }
    fclose(fp);
    if (count <= 0 || (expected_count > 0 && count != expected_count)) {
        fprintf(stderr, "ORACLE COUNT FAIL: read %ld expected %ld\n", count, expected_count);
        return 1;
    }
    printf("oracle fz=%d: %ld vectors, max_step keep=%d (d=%08x s=%08x) gain=%d (d=%08x s=%08x), fails=%d\n",
           fz, count, max_step_keep, worst_keep_d, worst_keep_s, max_step_gain, worst_gain_d, worst_gain_s, fails);
    return fails ? 1 : 0;
}

static int check_bit(const char *label, uint32_t got, uint32_t want) {
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %08x want %08x\n", label, got, want);
        return 1;
    }
    return 0;
}

static int check_edges(int fz) {
    int fails = 0;
    const uint32_t nan_payload = 0x7fc12345u;
    const uint32_t neg_zero = 0x80000000u;
    const uint32_t pos_zero = 0x00000000u;
    const uint32_t pos_inf = 0x7f800000u;
    const uint32_t neg_inf = 0xff800000u;

    // 0-ULP passthrough at scale == 1.0f (including subnormals under FZ=1)
    uint32_t pass_vals[] = {
        pos_zero, neg_zero, 0x00000001u, 0x007fffffu, 0x3dcccccd, 0x3f000000u, 0x3f666666u,
        0x3f800000u, 0x3fc00000u, 0xbf000000u, 0xbf800000u, pos_inf, neg_inf, nan_payload,
    };
    for (size_t i = 0; i < sizeof(pass_vals) / sizeof(pass_vals[0]); i++) {
        uint32_t u = pass_vals[i];
        fails += check_bit("keep s=1", f2u(rt_ema_keep(u2f(u), 1.0f)), u);
        fails += check_bit("gain s=1", f2u(rt_ema_gain(u2f(u), 1.0f)), u);
        RtPairF32 pr = rt_ema_pair(u2f(u), 1.0f);
        fails += check_bit("pair.a s=1", f2u(pr.a), u);
        if (u != nan_payload)
            fails += check_bit("pair.b s=1", f2u(pr.b), f2u(1.0f - u2f(u)));
    }

    // Out-of-range d/g preservation (negative extrapolation, <= 0, >= 1, NaN)
    uint32_t oor_vals[] = {pos_zero, neg_zero, 0xbf000000u, 0xbf800000u, 0x3f800000u, 0x3fc00000u, pos_inf, neg_inf, nan_payload};
    float scales[] = {0.25f, 0.5f, 2.0f, 0.0f, -1.0f, u2f(pos_inf), u2f(neg_inf), u2f(nan_payload)};
    for (size_t i = 0; i < sizeof(oor_vals) / sizeof(oor_vals[0]); i++) {
        uint32_t u = oor_vals[i];
        for (size_t j = 0; j < sizeof(scales) / sizeof(scales[0]); j++) {
            fails += check_bit("keep oor", f2u(rt_ema_keep(u2f(u), scales[j])), u);
            fails += check_bit("gain oor", f2u(rt_ema_gain(u2f(u), scales[j])), u);
            RtPairF32 pr = rt_ema_pair(u2f(u), scales[j]);
            fails += check_bit("pair.a oor", f2u(pr.a), u);
        }
    }

    // Scale edge cases inside (0, 1)
    fails += check_bit("keep s=0", f2u(rt_ema_keep(0.5f, 0.0f)), 0x3f800000u);
    fails += check_bit("keep s=-2", f2u(rt_ema_keep(0.5f, -2.0f)), 0x3f800000u);
    fails += check_bit("keep s=+inf", f2u(rt_ema_keep(0.5f, u2f(pos_inf))), pos_zero);
    fails += check_bit("keep s=-inf", f2u(rt_ema_keep(0.5f, u2f(neg_inf))), 0x3f800000u);
    fails += check_bit("keep s=nan", f2u(rt_ema_keep(0.5f, u2f(nan_payload))), nan_payload);

    fails += check_bit("gain s=0", f2u(rt_ema_gain(0.5f, 0.0f)), pos_zero);
    fails += check_bit("gain s=-2", f2u(rt_ema_gain(0.5f, -2.0f)), pos_zero);
    fails += check_bit("gain s=+inf", f2u(rt_ema_gain(0.5f, u2f(pos_inf))), 0x3f800000u);
    fails += check_bit("gain s=-inf", f2u(rt_ema_gain(0.5f, u2f(neg_inf))), pos_zero);
    fails += check_bit("gain s=nan", f2u(rt_ema_gain(0.5f, u2f(nan_payload))), nan_payload);

    // rt_ema_keep_dt30: unit-scale precedence over clamps + subnormal/extreme edges
    float dt30 = 1.0f / 30.0f;
    float d_cases[] = {0.0f, -0.5f, 0.1f, 0.3f, 0.9f, 1.0f, 1.5f, u2f(nan_payload), u2f(pos_inf), u2f(neg_inf)};
    for (size_t i = 0; i < sizeof(d_cases) / sizeof(d_cases[0]); i++) {
        float w_orig = (d_cases[i] * dt30) * 30.0f;
        fails += check_bit("keep_dt30 30fps w_orig", f2u(rt_ema_keep_dt30(d_cases[i], dt30, w_orig)), f2u(w_orig));
    }
    fails += check_bit("keep_dt30 custom w_orig", f2u(rt_ema_keep_dt30(0.0f, dt30, u2f(0x3dccccce))), 0x3dccccce);
    fails += check_bit("keep_dt30 dt=0", f2u(rt_ema_keep_dt30(0.9f, 0.0f, 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 dt=-0.0", f2u(rt_ema_keep_dt30(0.9f, u2f(neg_zero), 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 dt=-0.1", f2u(rt_ema_keep_dt30(0.9f, -0.1f, 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 dt=nan", f2u(rt_ema_keep_dt30(0.9f, u2f(nan_payload), 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 d=0", f2u(rt_ema_keep_dt30(0.0f, 1.0f / 60.0f, 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 d=-0.5", f2u(rt_ema_keep_dt30(-0.5f, 1.0f / 60.0f, 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 d=nan", f2u(rt_ema_keep_dt30(u2f(nan_payload), 1.0f / 60.0f, 0.5f)), pos_zero);
    fails += check_bit("keep_dt30 d=1.0", f2u(rt_ema_keep_dt30(1.0f, 1.0f / 60.0f, 0.5f)), 0x3f800000u);
    fails += check_bit("keep_dt30 d=1.5", f2u(rt_ema_keep_dt30(1.5f, 1.0f / 60.0f, 0.5f)), 0x3f800000u);
    fails += check_bit("keep_dt30 d=+inf", f2u(rt_ema_keep_dt30(u2f(pos_inf), 1.0f / 60.0f, 0.5f)), 0x3f800000u);
    fails += check_bit("keep_dt30 dt=+inf", f2u(rt_ema_keep_dt30(0.5f, u2f(pos_inf), 0.5f)), pos_zero);
    // Large finite dt where dt * 30.0f overflows to +inf -> 0.0f
    fails += check_bit("keep_dt30 dt=1e38", f2u(rt_ema_keep_dt30(0.5f, 1e38f, 0.5f)), pos_zero);
    // Positive subnormal d = 0x007fffff at 60 fps recovers normal ~sqrt(0x007fffff) = 0x1fffffff even under FZ=1
    fails += check_bit("keep_dt30 subnormal d 60fps",
                       f2u(rt_ema_keep_dt30(u2f(0x007fffffu), 1.0f / 60.0f, 0.0f)), 0x1fffffffu);
    // Extreme hitch dt >= 1.0 stays bounded in (0, 1) and never negative
    float h = rt_ema_keep_dt30(0.9f, 2.0f, 0.0f);
    if (!(h > 0.0f && h < 1.0f)) {
        fprintf(stderr, "FAIL keep_dt30 hitch: %g\n", h);
        fails++;
    }

    // rt_ema_pair exact complement + boundary cases
    RtPairF32 p = rt_ema_pair(0.9f, 0.25f);
    if (f2u(p.b) != f2u(1.0f - p.a) || f2u(p.a) != f2u(rt_ema_keep(0.9f, 0.25f))) {
        fprintf(stderr, "FAIL pair complement\n");
        fails++;
    }
    RtPairF32 p_near1 = rt_ema_pair(0.99999994f, 1.0f / 12.0f);
    fails += check_bit("pair near1.a", f2u(p_near1.a), 0x3f800000u);
    fails += check_bit("pair near1.b", f2u(p_near1.b), pos_zero);
    RtPairF32 p_nan = rt_ema_pair(0.5f, u2f(nan_payload));
    fails += check_bit("pair nan.a", f2u(p_nan.a), nan_payload);
    fails += check_bit("pair nan.b", f2u(p_nan.b), nan_payload);
    RtPairF32 p_s0 = rt_ema_pair(0.5f, 0.0f);
    fails += check_bit("pair s=0.a", f2u(p_s0.a), 0x3f800000u);
    fails += check_bit("pair s=0.b", f2u(p_s0.b), pos_zero);
    RtPairF32 p_sneg = rt_ema_pair(0.5f, -1.0f);
    fails += check_bit("pair s=-1.a", f2u(p_sneg.a), 0x3f800000u);
    fails += check_bit("pair s=-1.b", f2u(p_sneg.b), pos_zero);
    RtPairF32 p_sinf = rt_ema_pair(0.5f, u2f(pos_inf));
    fails += check_bit("pair s=+inf.a", f2u(p_sinf.a), pos_zero);
    fails += check_bit("pair s=+inf.b", f2u(p_sinf.b), 0x3f800000u);
    RtPairF32 p_dneg = rt_ema_pair(-0.5f, 0.25f);
    fails += check_bit("pair d=-0.5.a", f2u(p_dneg.a), f2u(-0.5f));
    fails += check_bit("pair d=-0.5.b", f2u(p_dneg.b), f2u(1.5f));
    RtPairF32 p_d0 = rt_ema_pair(0.0f, 0.25f);
    fails += check_bit("pair d=0.a", f2u(p_d0.a), pos_zero);
    fails += check_bit("pair d=0.b", f2u(p_d0.b), 0x3f800000u);
    RtPairF32 p_d1 = rt_ema_pair(1.0f, 0.25f);
    fails += check_bit("pair d=1.a", f2u(p_d1.a), 0x3f800000u);
    fails += check_bit("pair d=1.b", f2u(p_d1.b), pos_zero);
    RtPairF32 p_dnan = rt_ema_pair(u2f(nan_payload), 0.25f);
    fails += check_bit("pair d=nan.a", f2u(p_dnan.a), nan_payload);
    if (p_dnan.b == p_dnan.b) {
        fprintf(stderr, "FAIL pair d=nan.b not NaN: %08x\n", f2u(p_dnan.b));
        fails++;
    }

    // Monotonicity & multi-step convergence across all rates (including non-multiples 73, 144, 165)
    float prev = 0.0f;
    for (int i = 1; i < 64; i++) {
        float d = (float)i / 64.0f;
        float k = rt_ema_keep(d, 0.25f);
        float g = rt_ema_gain(d, 0.25f);
        if (!(k > prev && k > d && k < 1.0f)) {
            fprintf(stderr, "FAIL keep monotonic d=%g k=%g prev=%g\n", d, k, prev);
            fails++;
        }
        if (!(g > 0.0f && g < d)) {
            fprintf(stderr, "FAIL gain bounds d=%g g=%g\n", d, g);
            fails++;
        }
        prev = k;
    }
    int fps_list[] = {60, 73, 90, 120, 144, 165, 240, 360};
    const double target_1s = 1.0 / 1073741824.0;   // exact 0.5^30 after 1 second
    for (size_t i = 0; i < sizeof(fps_list) / sizeof(fps_list[0]); i++) {
        int fps = fps_list[i];
        float s = 30.0f / (float)fps;
        float k = rt_ema_keep(0.5f, s);
        double acc = 1.0;
        for (int step = 0; step < fps; step++) acc *= (double)k;
        double rel = (acc > target_1s ? acc - target_1s : target_1s - acc) / target_1s;
        if (rel > 1e-4) {
            fprintf(stderr, "FAIL convergence fps=%d acc=%.12g target=%.12g rel=%g\n", fps, acc, target_1s, rel);
            fails++;
        }
    }

    // FP_SETS state isolation check (both RT_VLOCALS and plain c->v modes; verifies bits 32..127 cleared)
    Cpu c_raw;
    memset(&c_raw, 0, sizeof c_raw);
    Cpu *const c = rt_cpu_rebase(&c_raw);
    c->nzcv = 0xA0000000ull;
    c->fpsr = 0x0000001Full;
    u128 canary = ((u128)0xDEADBEEFCAFEBABEull << 64) | 0x1122334400000000ull;
    c->v[2] = canary | f2u(0.5f);
    c->v[3] = canary | f2u(0.25f);
    c->v[4] = canary | f2u(0.75f);
    c->v[5] = canary | 0x1234u;
    uint32_t slot = f2u(0.25f);
#ifdef RT_VLOCALS
    const unsigned VMASK = (1u << 2) | (1u << 3) | (1u << 4);
    u128 vr[32];
    unsigned vd_ = 0, *const vdp = &vd_;
    char *vb_ = (char *)c->v + 128;
    __asm__("" : "+r"(vb_));
    VSYNC_IN(2); VSYNC_IN(3); VSYNC_IN(4);
#endif
    FP_SETS(2, rt_ema_keep(VSF32(2), rt_patch_load_f32((uint64_t)(uintptr_t)&slot)));
    { RtPairF32 _r = rt_ema_pair(VSF32(3), rt_patch_load_f32((uint64_t)(uintptr_t)&slot)); FP_SETS(3, _r.a); FP_SETS(4, _r.b); }
#ifdef RT_VLOCALS
    VSYNC_OUT_D(2); VSYNC_OUT_D(3); VSYNC_OUT_D(4);
#endif
    if ((c->v[2] >> 32) != 0 || (c->v[3] >> 32) != 0 || (c->v[4] >> 32) != 0) {
        fprintf(stderr, "FAIL FP_SETS did not clear upper 96 bits\n");
        fails++;
    }
    if (c->v[5] != (canary | 0x1234u) || c->nzcv != 0xA0000000ull || c->fpsr != 0x0000001Full) {
        fprintf(stderr, "FAIL unrelated state modified\n");
        fails++;
    }
    if (f2u(u2f((uint32_t)c->v[2])) != f2u(rt_ema_keep(0.5f, 0.25f))) {
        fprintf(stderr, "FAIL keep state mismatch\n");
        fails++;
    }
    if (f2u(u2f((uint32_t)c->v[3])) != f2u(rt_ema_keep(0.25f, 0.25f)) ||
        f2u(u2f((uint32_t)c->v[4])) != f2u(1.0f - rt_ema_keep(0.25f, 0.25f))) {
        fprintf(stderr, "FAIL pair state mismatch\n");
        fails++;
    }
    // Pair aliasing where destination register IS the scale register (sK = s3, scale = s3)
    c->v[2] = canary | f2u(0.75f);
    c->v[3] = canary | f2u(0.25f);
    c->v[4] = canary | f2u(0.5f);
#ifdef RT_VLOCALS
    VSYNC_IN(2); VSYNC_IN(3); VSYNC_IN(4);
#endif
    { RtPairF32 _r = rt_ema_pair(VSF32(2), VSF32(3)); FP_SETS(3, _r.a); FP_SETS(4, _r.b); }
#ifdef RT_VLOCALS
    VSYNC_OUT_D(3); VSYNC_OUT_D(4);
#endif
    if ((c->v[3] >> 32) != 0 || (c->v[4] >> 32) != 0) {
        fprintf(stderr, "FAIL pair scale-alias did not clear upper 96 bits\n");
        fails++;
    }
    if (f2u(u2f((uint32_t)c->v[3])) != f2u(rt_ema_keep(0.75f, 0.25f)) ||
        f2u(u2f((uint32_t)c->v[4])) != f2u(1.0f - rt_ema_keep(0.75f, 0.25f))) {
        fprintf(stderr, "FAIL pair scale-alias mismatch\n");
        fails++;
    }

    printf("edges fz=%d: fails=%d\n", fz, fails);
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <0|1 ftz_daz> <oracle_file> <expected_count>\n", argv[0]);
        return 2;
    }
    int fz = atoi(argv[1]);
    long expected = strtol(argv[3], NULL, 10);
    if (set_ftz_daz(fz)) return 1;
    int rc = check_oracle(argv[2], fz, expected);
    rc |= check_edges(fz);
    return rc;
}
