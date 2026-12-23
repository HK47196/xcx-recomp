// Inline scalar exponential-smoother (EMA) helpers for high-FPS code patches (recomp/patches.py @c: calls).
// Inline C written for the project's Clang toolchain (uses __asm__, __builtin_clz, __atomic_load_n, and
// always_inline), with no <math.h> / libm calls, no errno/TLS access, and no Cpu * parameter: Clang inlines every
// call directly into the lifted function body (zero external calls, keeping recomp/vlocals.py active and keeping
// Linux lifted chunks self-contained inside .text.lifted for asynchronous preemption).
//
// Accuracy & host FP contract:
// - Unit-scale passthroughs (scale == 1.0f) return exact input bits (0 ULP, preserving signed zero and NaN).
// - Out-of-range inputs follow each helper's documented boundary policy.
// - On the interior domain (0, 1), double-precision range-reduced Taylor/Horner evaluation targets < 1.0 real ULP
//   error (within 1 float32 step of correctly rounded, verified against a 90-digit Decimal oracle in round-to-nearest
//   mode).
// - Coefficient bit decoding uses integer operations behind an empty asm barrier (matching runtime/simd_fp.h) so
//   positive subnormal coefficients still participate in exponentiation even when MXCSR.DAZ is set (guest
//   FPCR.FZ = 1; unlike the previous Hermite patches). Positive scale values must be normal float32 values for
//   the accuracy guarantee under FPCR.FZ = 1. Final float32 conversion uses the thread's MXCSR (FTZ follows
//   FPCR.FZ; directed guest rounding modes are not emulated).
#pragma once
#include <stdint.h>
#include <string.h>

#define RT_PM_SI static inline __attribute__((always_inline))
#define RT_PM_LN2 0.693147180559945309417232121458176568
#define RT_PM_LOG2E 1.442695040888963407359924681001892137

typedef struct {
    float a;
    float b;
} RtPairF32;

RT_PM_SI uint32_t rt_pm_f2u(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

RT_PM_SI float rt_pm_u2f(uint32_t u) {
    float x;
    memcpy(&x, &u, sizeof x);
    return x;
}

RT_PM_SI uint64_t rt_pm_d2u(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

RT_PM_SI double rt_pm_u2d(uint64_t u) {
    double x;
    memcpy(&x, &u, sizeof x);
    return x;
}

// Acquire load of a 4-byte aligned float32 slot in the host-owned patch page (matching runtime/frame_rate.c's
// memory_order_release updates to +0x4c).
RT_PM_SI float rt_patch_load_f32(uint64_t addr) {
    return rt_pm_u2f(__atomic_load_n((const uint32_t *)(uintptr_t)addr, __ATOMIC_ACQUIRE));
}

// Integer classification for x strictly in (0, 1), unaffected by MXCSR.DAZ on subnormal inputs.
RT_PM_SI int rt_pm_in_unit(float x) {
    uint32_t u = rt_pm_f2u(x);
    __asm__("" : "+r"(u));
    return u > 0u && u < 0x3F800000u;
}

// Exact bit-level conversion of a positive finite float32 (normal or subnormal) to double, unaffected by MXCSR.DAZ.
RT_PM_SI double rt_pm_f32_pos_to_d(float x) {
    uint32_t u = rt_pm_f2u(x);
    __asm__("" : "+r"(u));
    uint32_t exp = (u >> 23) & 0xFFu;
    uint32_t mant = u & 0x7FFFFFu;
    if (exp == 0u) {
        int sh = __builtin_clz(u) - 8;
        uint32_t norm = u << sh;
        return rt_pm_u2d(((uint64_t)(uint32_t)(1023 - 126 - sh) << 52) | ((uint64_t)(norm & 0x7FFFFFu) << 29));
    }
    return rt_pm_u2d(((uint64_t)(exp + (1023u - 127u)) << 52) | ((uint64_t)mant << 29));
}

// 2 * atanh(t) = 2*t * (1 + t^2/3 + ... + t^14/15) for |t| <= 0.1716 (2 * t^17 / 17 < 1.2e-14).
RT_PM_SI double rt_pm_log_series(double t) {
    double z = t * t;
    double p = 1.0 / 15.0;
    p = p * z + 1.0 / 13.0;
    p = p * z + 1.0 / 11.0;
    p = p * z + 1.0 / 9.0;
    p = p * z + 1.0 / 7.0;
    p = p * z + 1.0 / 5.0;
    p = p * z + 1.0 / 3.0;
    return 2.0 * t * (p * z + 1.0);
}

// exp(x) - 1 = x * (1 + x/2! + ... + x^11/12!) for |x| <= 0.35.
RT_PM_SI double rt_pm_expm1_small(double x) {
    double p = 1.0 / 479001600.0;        // 1/12!
    p = p * x + 1.0 / 39916800.0;        // 1/11!
    p = p * x + 1.0 / 3628800.0;         // 1/10!
    p = p * x + 1.0 / 362880.0;          // 1/9!
    p = p * x + 1.0 / 40320.0;           // 1/8!
    p = p * x + 1.0 / 5040.0;            // 1/7!
    p = p * x + 1.0 / 720.0;             // 1/6!
    p = p * x + 1.0 / 120.0;             // 1/5!
    p = p * x + 1.0 / 24.0;              // 1/4!
    p = p * x + 1.0 / 6.0;               // 1/3!
    p = p * x + 0.5;                     // 1/2!
    return x * (p * x + 1.0);
}

// Base-2 log of a float32 strictly in (0, 1). Integer bit decoding stays exact for subnormals when MXCSR.DAZ = 1.
RT_PM_SI double rt_pm_log2_f32_unit(float d) {
    uint32_t u = rt_pm_f2u(d);
    __asm__("" : "+r"(u));
    uint32_t exp = (u >> 23) & 0xFFu;
    uint32_t mant = u & 0x7FFFFFu;
    int e;
    if (exp == 0u) {
        int sh = __builtin_clz(u) - 8;
        uint32_t norm = u << sh;
        e = -126 - sh;
        mant = norm & 0x7FFFFFu;
    } else {
        e = (int)exp - 127;
    }
    double m;
    if (mant >= 0x3504F3u) {
        e += 1;
        m = rt_pm_u2d((1022ull << 52) | ((uint64_t)mant << 29));
    } else {
        m = rt_pm_u2d((1023ull << 52) | ((uint64_t)mant << 29));
    }
    return (double)e + rt_pm_log_series((m - 1.0) / (m + 1.0)) * RT_PM_LOG2E;
}

// 2^y for y <= 0.0. Always normal IEEE-754 double scaling; safe for extreme negative y, -inf, and FTZ/DAZ.
RT_PM_SI double rt_pm_exp2_neg(double y) {
    if (!(y > -151.0)) return 0.0;
    if (y >= 0.0) return 1.0;
    int k = (int)(y - 0.5);
    double r = y - (double)k;
    double p = 1.0 + rt_pm_expm1_small(r * RT_PM_LN2);
    return rt_pm_u2d((uint64_t)(k + 1023) << 52) * p;
}

// d^scale for d in (0, 1) and scale > 0 (or +inf).
RT_PM_SI float rt_pm_pow_unit(float d, float scale) {
    double y = (double)scale * rt_pm_log2_f32_unit(d);
    if (!(y == y)) return 0.0f;
    return (float)rt_pm_exp2_neg(y);
}

// Cancellation-safe 1 - (1 - g)^scale = -expm1(scale * log1p(-g)) for g in (0, 1) and scale > 0 (or +inf).
RT_PM_SI float rt_pm_gain_unit(float g, float scale) {
    double ln_1mg;
    if (g <= 0.25f) {
        double gd = rt_pm_f32_pos_to_d(g);
        ln_1mg = rt_pm_log_series(-gd / (2.0 - gd));
    } else {
        double om = 1.0 - (double)g;   // exact in double for float32 g in (0.25, 1)
        uint64_t db = rt_pm_d2u(om);
        int e = (int)((db >> 52) & 0x7FFu) - 1023;
        uint64_t frac = db & 0xFFFFFFFFFFFFFull;
        double m;
        if (frac >= 0x6A09E667F3BCDull) {   // sqrt(2) - 1
            e += 1;
            m = rt_pm_u2d((1022ull << 52) | frac);
        } else {
            m = rt_pm_u2d((1023ull << 52) | frac);
        }
        ln_1mg = (double)e * RT_PM_LN2 + rt_pm_log_series((m - 1.0) / (m + 1.0));
    }
    double x = (double)scale * ln_1mg;
    if (!(x == x)) return 0.0f;
    if (x <= -104.0) return 1.0f;
    if (x >= 0.0) return 0.0f;
    if (x >= -0.35) return (float)(-rt_pm_expm1_small(x));
    return (float)(1.0 - rt_pm_exp2_neg(x * RT_PM_LOG2E));
}

// Retention weight d^scale with exact passthrough at scale == 1.0f and outside (0, 1) (preserves negative
// extrapolation coefficients such as main+0x20cdd0, signed zero, values >= 1.0f, and NaN).
RT_PM_SI float rt_ema_keep(float d, float scale) {
    if (scale == 1.0f) return d;
    if (!rt_pm_in_unit(d)) return d;
    if (!(scale == scale)) return scale;
    if (scale <= 0.0f) return 1.0f;
    return rt_pm_pow_unit(d, scale);
}

// Retention weight d^(30 * dt) for sites with a precomputed float32 original weight w_orig = (d * dt) * 30.0f
// (main+0x2447f4). scale = dt * 30.0f is evaluated in float32 so dt = 1.0f/30.0f gives exact 1.0f and returns
// w_orig verbatim ahead of the dt <= 0 / d <= 0 -> 0.0f and d >= 1.0f -> 1.0f clamps.
RT_PM_SI float rt_ema_keep_dt30(float d, float dt, float w_orig) {
    float scale = dt * 30.0f;
    if (scale == 1.0f) return w_orig;
    if (!(dt > 0.0f)) return 0.0f;
    if (!rt_pm_in_unit(d)) return d >= 1.0f ? 1.0f : 0.0f;
    return rt_pm_pow_unit(d, scale);
}

// Target gain 1 - (1 - g)^scale with exact passthrough at scale == 1.0f and outside (0, 1) (preserves g <= 0,
// g >= 1 instant snaps, and NaN).
RT_PM_SI float rt_ema_gain(float g, float scale) {
    if (scale == 1.0f) return g;
    if (!rt_pm_in_unit(g)) return g;
    if (!(scale == scale)) return scale;
    if (scale <= 0.0f) return 0.0f;
    return rt_pm_gain_unit(g, scale);
}

// Retention-first exact-complement pair: a = keep = d^scale, b = gain = 1.0f - keep.
// Note: when keep rounds to 1.0f for d extremely close to 1, gain is 0.0f (matching exact float32 complement).
// On a NaN scale with d in (0, 1), preserve scale verbatim in both outputs.
RT_PM_SI RtPairF32 rt_ema_pair(float d, float scale) {
    float keep = rt_ema_keep(d, scale);
    float gain = (!(scale == scale) && rt_pm_in_unit(d)) ? scale : 1.0f - keep;
    RtPairF32 r = {keep, gain};
    return r;
}

#undef RT_PM_SI
#undef RT_PM_LN2
#undef RT_PM_LOG2E
