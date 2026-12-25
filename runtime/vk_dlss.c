// DLSS: NVIDIA DLSS on the game's scene (XCX_UPSCALER = dlss), the NGX backend of vk_upscale.c (struct VkUpscaler in
// vk_upscale.h). Ported from TotK Recomp's runtime/vk_dlaa.c, which this fork shares its Vulkan back end with; where it
// runs in XCX's frame, the jitter and the motion vectors are vk_upscale.c's.
//
// NGX is loaded at run time from the driver's NGX core: on Windows _nvngx.dll, found through
// HKLM\SOFTWARE\NVIDIA Corporation\Global\NGXCore; on Linux libnvidia-ngx.so.1, which the NVIDIA driver installs on the
// library path. NGX loads the DLSS model from the folder of the executable: nvngx_dlss.dll on Windows,
// libnvidia-ngx-dlss.so.<version> on Linux. No NVIDIA SDK code or header is compiled in: the few NGX types used are
// declared here from the SDK's documented ABI.
//
// The core's parameter object is a C++ class whose virtual functions are called through its vtable: the Set overloads
// in slots 0-7 and the Get overloads in 8-15. MSVC (the Windows core) lays out each group of overloads in reverse
// declaration order, the Itanium C++ ABI (the Linux core, built with GCC) in declaration order. vtable_ok checks the
// layout with a set-then-get round trip before anything relies on it.
#ifdef _WIN32
#include <windows.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_upscale.h"

typedef int NgxResult;   // NVSDK_NGX_Result: 1 success, 0xBAD00000 | n failures
#define NGX_OK(r) (((unsigned)(r) & 0xFFF00000u) != 0xBAD00000u)
#define NGX_VERSION_API 0x15
#define NGX_FEATURE_SUPERSAMPLING 1
#define NGX_PERFQ_DLAA 5   // NVSDK_NGX_PerfQuality_Value: 0 performance, 1 balanced, 2 quality, 3 ultra performance
typedef struct NgxParam NgxParam;
typedef struct NgxHandle NgxHandle;
typedef struct { void *slot[17]; } NgxParamVtbl;
struct NgxParam { const NgxParamVtbl *vt; };
typedef struct {   // NVSDK_NGX_ImageViewInfo_VK
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    unsigned width, height;
} NgxImageView;
typedef struct {   // NVSDK_NGX_Resource_VK
    union { NgxImageView img; struct { VkBuffer buffer; unsigned bytes; } buf; } r;
    int type;      // 0 image view, 1 buffer
    _Bool rw;
} NgxResourceVK;

typedef NgxResult (*PFN_Init)(unsigned long long app, const wchar_t *path, VkInstance, VkPhysicalDevice, VkDevice,
                              PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int version, const void *info);
typedef NgxResult (*PFN_ReqExt)(unsigned *ni, const char ***ie, unsigned *nd, const char ***de);
typedef NgxResult (*PFN_Params)(NgxParam **);
typedef NgxResult (*PFN_DestroyParams)(NgxParam *);
typedef NgxResult (*PFN_Create)(VkCommandBuffer, int feature, NgxParam *, NgxHandle **);
typedef NgxResult (*PFN_Evaluate)(VkCommandBuffer, const NgxHandle *, const NgxParam *, void *callback);
typedef NgxResult (*PFN_Release)(NgxHandle *);

static struct {
    void *core;   // the NGX core library (an HMODULE on Windows)
    PFN_Init init;
    PFN_ReqExt req_ext;
    PFN_Params caps, alloc_params;
    PFN_DestroyParams destroy_params;
    PFN_Create create;
    PFN_Evaluate evaluate;
    PFN_Release release;
    int tried, loaded, available;
    int foreign;   // the file that answered the core's load is not the one asked for
    NgxParam *params;   // the parameters of every feature creation and evaluation
} N;

typedef void (*SetI)(NgxParam *, const char *, int);
typedef void (*SetU)(NgxParam *, const char *, unsigned);
typedef void (*SetF)(NgxParam *, const char *, float);
typedef void (*SetP)(NgxParam *, const char *, void *);
typedef NgxResult (*GetI)(const NgxParam *, const char *, int *);
typedef NgxResult (*GetU)(const NgxParam *, const char *, unsigned *);
typedef NgxResult (*GetF)(const NgxParam *, const char *, float *);
typedef NgxResult (*GetP)(const NgxParam *, const char *, void **);
// The SDK declares Set(u64), Set(float), Set(double), Set(u32), Set(int), Set(ID3D11Resource *), Set(ID3D12Resource *),
// Set(void *), then the Get overloads in the same order, then Reset.
#ifdef _WIN32
enum { S_P = 0, S_D12, S_D11, S_I, S_U32, S_D, S_F, S_U64, G_P, G_D12, G_D11, G_I, G_U32, G_D, G_F, G_U64 };
#else
enum { S_U64 = 0, S_F, S_D, S_U32, S_I, S_D11, S_D12, S_P, G_U64, G_F, G_D, G_U32, G_I, G_D11, G_D12, G_P };
#endif
static void p_seti(NgxParam *p, const char *n, int v) { ((SetI)p->vt->slot[S_I])(p, n, v); }
static void p_setu(NgxParam *p, const char *n, unsigned v) { ((SetU)p->vt->slot[S_U32])(p, n, v); }
static void p_setf(NgxParam *p, const char *n, float v) { ((SetF)p->vt->slot[S_F])(p, n, v); }
static void p_setp(NgxParam *p, const char *n, void *v) { ((SetP)p->vt->slot[S_P])(p, n, v); }
static int p_geti(const NgxParam *p, const char *n, int *v) { return NGX_OK(((GetI)p->vt->slot[G_I])(p, n, v)); }
static int p_getu(const NgxParam *p, const char *n, unsigned *v) { return NGX_OK(((GetU)p->vt->slot[G_U32])(p, n, v)); }
static int p_getf(const NgxParam *p, const char *n, float *v) { return NGX_OK(((GetF)p->vt->slot[G_F])(p, n, v)); }
static int p_getp(const NgxParam *p, const char *n, void **v) { return NGX_OK(((GetP)p->vt->slot[G_P])(p, n, v)); }

#ifdef _WIN32
#define DLSS_MODEL "nvngx_dlss.dll"
#else
#define DLSS_MODEL "libnvidia-ngx-dlss.so.<version>"
#endif

// vk_upscale.c calls the functions below only when upscaler = dlss at start (vk_upscale_started): NGX's device
// extensions can only be asked for at device creation, and loading the driver's NGX core on every NVIDIA machine would
// cost start time and change the device for everyone else. Chosen while the game runs, dlss applies after a restart.

// Whether got, the file the loader answered with, is another one than asked: the full path of the driver's core on
// Windows, on Linux a bare name the loader looks up. A program that hooks the load (OptiScaler's winmm.dll) answers
// with its own library.
static int other_file(const char *asked, const char *got) {
#ifdef _WIN32
    uint64_t a[4], b[4];   // the same file may be spelled two ways
    if (plat_file_identity(asked, a) && plat_file_identity(got, b)) return memcmp(a + 1, b + 1, 3 * sizeof *a) != 0;
    return _stricmp(asked, got) != 0;
#else
    const char *sep = plat_last_sep(got);
    return strcmp(sep ? sep + 1 : got, asked) != 0;
#endif
}

static int core_load(void) {
    if (N.tried) return N.loaded;
    N.tried = 1;
#ifdef _WIN32
    char dir[MAX_PATH] = {0}, path[MAX_PATH + 32];
    DWORD n = sizeof dir;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", "FullPath", RRF_RT_REG_SZ,
                     NULL, dir, &n) != ERROR_SUCCESS) {
        rt_log("dlss: the driver has no NGX core (registry NGXCore missing): DLSS off");
        return 0;
    }
    snprintf(path, sizeof path, "%s\\_nvngx.dll", dir);
    N.core = LoadLibraryA(path);
    if (!N.core) {
        rt_log("dlss: cannot load %s (error %lu): DLSS off", path, GetLastError());
        return 0;
    }
#define FN(f, name) N.f = (void *)GetProcAddress((HMODULE)N.core, name)
#else
    const char *path = "libnvidia-ngx.so.1";   // the dynamic loader finds it where the driver put it
    N.core = plat_lib_open(path);
    if (!N.core) {
        rt_log("dlss: cannot load %s (not an NVIDIA driver, or one without NGX): DLSS off", path);
        return 0;
    }
#define FN(f, name) N.f = plat_lib_sym(N.core, name)
#endif
    // the file the handle belongs to, which is not the one asked for when another program answered the load
    char got[PLAT_PATH_MAX];
    if (!plat_lib_path(N.core, got, sizeof got)) snprintf(got, sizeof got, "%s", path);
    N.foreign = other_file(path, got);
    if (N.foreign) rt_log("dlss: asked for the NGX core %s, but %s answered", path, got);
    FN(init, "NVSDK_NGX_VULKAN_Init_Ext2");
    FN(req_ext, "NVSDK_NGX_VULKAN_RequiredExtensions");
    FN(caps, "NVSDK_NGX_VULKAN_GetCapabilityParameters");
    FN(alloc_params, "NVSDK_NGX_VULKAN_AllocateParameters");
    FN(destroy_params, "NVSDK_NGX_VULKAN_DestroyParameters");
    FN(create, "NVSDK_NGX_VULKAN_CreateFeature");
    FN(evaluate, "NVSDK_NGX_VULKAN_EvaluateFeature");
    FN(release, "NVSDK_NGX_VULKAN_ReleaseFeature");
#undef FN
    if (!N.init || !N.req_ext || !N.caps || !N.alloc_params || !N.create || !N.evaluate || !N.release) {
        rt_log("dlss: the NGX core %s lacks Vulkan entry points: DLSS off", got);
        return 0;
    }
    N.loaded = 1;
    rt_log("dlss: NGX core %s", got);
    return 1;
}

static int listed(const char *const *list, uint32_t n, const char *s) {
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(list[i], s)) return 1;
    return 0;
}

static void dlss_instance_exts(const char **ext, uint32_t *n, uint32_t max) {
    unsigned ni = 0, nd = 0;
    const char **ie = NULL, **de = NULL;
    if (!core_load() || !NGX_OK(N.req_ext(&ni, &ie, &nd, &de))) return;
    for (unsigned i = 0; i < ni; i++)
        if (!listed(ext, *n, ie[i]) && *n < max) ext[(*n)++] = ie[i];
}

static void dlss_device_exts(const VkExtensionProperties *have, uint32_t nhave, const char **ext, uint32_t *n,
                             uint32_t max) {
    unsigned ni = 0, nd = 0;
    const char **ie = NULL, **de = NULL;
    if (!core_load() || !NGX_OK(N.req_ext(&ni, &ie, &nd, &de))) return;
    for (unsigned i = 0; i < nd; i++) {
        int ok = 0;
        for (uint32_t k = 0; k < nhave && !ok; k++) ok = !strcmp(have[k].extensionName, de[i]);
        if (!ok) rt_log("dlss: the device lacks %s, which NGX asks for", de[i]);
        else if (!listed(ext, *n, de[i]) && *n < max) ext[(*n)++] = de[i];
    }
}

static int vtable_ok(void) {
    NgxParam *p = NULL;
    if (!NGX_OK(N.alloc_params(&p)) || !p) return 0;
    int i = 0;
    unsigned u = 0;
    float f = 0;
    void *v = NULL;
    p_seti(p, "XCX.Test.I", -12345);
    p_setu(p, "XCX.Test.U", 4000000000u);
    p_setf(p, "XCX.Test.F", 1.25f);
    p_setp(p, "XCX.Test.P", (void *)p);
    int ok = p_geti(p, "XCX.Test.I", &i) && i == -12345 && p_getu(p, "XCX.Test.U", &u) && u == 4000000000u &&
             p_getf(p, "XCX.Test.F", &f) && f == 1.25f && p_getp(p, "XCX.Test.P", &v) && v == (void *)p;
    if (N.destroy_params) N.destroy_params(p);
    if (!ok) rt_log("dlss: NGX parameter layout check failed (i=%d u=%u f=%g p=%p): DLSS off", i, u, f, v);
    return ok;
}

#ifndef _WIN32
// UTF-8 to UTF-32 wchar_t, without the C library's locale (the runtime never sets one, so mbstowcs would stop at the
// first non-ASCII byte). Returns 0 on malformed input or when out has no room.
static int utf8_to_wide(const char *in, wchar_t *out, size_t cap) {
    const unsigned char *u = (const unsigned char *)in;
    size_t n = 0;
    while (*u) {
        unsigned c = *u++, more = c < 0x80 ? 0 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 4;
        if (more == 4) return 0;
        if (more) c &= 0x3F >> more;
        for (unsigned k = 0; k < more; k++, u++) {
            if ((*u & 0xC0) != 0x80) return 0;
            c = c << 6 | (*u & 0x3F);
        }
        if (n + 1 >= cap) return 0;
        out[n++] = (wchar_t)c;
    }
    out[n] = 0;
    return 1;
}
#endif

static void dlss_init(void) {
    if (!core_load()) return;
#ifdef _WIN32
    wchar_t wdir[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, wdir, MAX_PATH);
    while (len && wdir[len - 1] != L'\\') len--;
    wdir[len] = 0;
#else
    // The executable's folder, where NGX looks for libnvidia-ngx-dlss.so and writes its logs, as 32-bit code points.
    char dir[PLAT_PATH_MAX];
    wchar_t wdir[PLAT_PATH_MAX];
    char *cut = plat_exe_path(dir, sizeof dir) ? plat_last_sep(dir) : NULL;
    if (!cut || !utf8_to_wide((cut[1] = 0, dir), wdir, PLAT_PATH_MAX)) {
        rt_log("dlss: cannot name the executable's folder for NGX: DLSS off");
        return;
    }
#endif
    // 231313132: the application id NVIDIA's DLSS samples use for builds without an NVIDIA-issued id
    const VkCtx *c = vk_ctx();
    NgxResult r = N.init(231313132ull, wdir, c->instance, c->phys, c->device, vkGetInstanceProcAddr,
                         vkGetDeviceProcAddr, NGX_VERSION_API, NULL);
    if (!NGX_OK(r)) {
        rt_log("dlss: NGX init failed (%08x): DLSS off", (unsigned)r);
        return;
    }
    if (!vtable_ok()) return;
    NgxParam *caps = NULL;
    int avail = 0, driver = 0;
    if (NGX_OK(N.caps(&caps)) && caps) {
        p_geti(caps, "SuperSampling.Available", &avail);
        p_geti(caps, "SuperSampling.NeedsUpdatedDriver", &driver);
    }
    N.available = avail != 0;
    rt_log("dlss: NGX up; DLSS %s%s", avail ? "available" : "NOT available (is " DLSS_MODEL " next to the executable?)",
           driver ? "; the driver needs an update" : "");
}

static int dlss_available(void) { return N.available; }

// Why DLSS is not running: no core to load, another program's file in its place, else what the log says.
static UiTextId dlss_why_off(void) {
    if (!N.core) return UI_MENU_UPSCALER_OFF_NGX;
    return N.foreign ? UI_MENU_UPSCALER_OFF_FOREIGN : UI_MENU_UPSCALER_OFF_LOG;
}

// The model per mode, as NVIDIA recommends for DLSS 4.5 (310.x; NVSDK_NGX_DLSS_Hint_Render_Preset 11 K, 12 L, 13 M):
// K for DLAA, Quality and Balanced, M for Performance, L for Ultra Performance. XCX_DLSS_PRESET=<a..m> takes one model
// in every mode (read when a feature is created).
static int preset_value(void) {
    const char *v = cfg_get("XCX_DLSS_PRESET");
    int c = v && v[0] && !v[1] ? v[0] | 0x20 : 0;
    return c >= 'a' && c <= 'm' ? c - 'a' + 1 : 0;
}

static int perf_quality(uint32_t w, uint32_t ow) {
    if (w >= ow) return NGX_PERFQ_DLAA;
    double k = (double)w / ow;
    return k >= 0.66 ? 2 : k >= 0.57 ? 1 : k >= 0.49 ? 0 : 3;
}

// The overlay's Upscaler line (menu.cpp perf_upscaler, through vk_upscale.c vk_upscale_mode): the mode DLSS last ran
// in, named as NVIDIA names it. "DLAA" when the scene is drawn at the game resolution (render scale 100).
static const char *dlss_mode(uint32_t w, uint32_t ow) {
    switch (perf_quality(w, ow)) {
    case NGX_PERFQ_DLAA: return "DLAA";
    case 2: return "Quality";
    case 1: return "Balanced";
    case 0: return "Performance";
    default: return "Ultra Performance";
    }
}

static NgxResourceVK res_image(VkImageView v, VkImage img, VkFormat f, uint32_t w, uint32_t h, VkImageAspectFlags a,
                               int rw) {
    NgxResourceVK r;
    memset(&r, 0, sizeof r);
    r.r.img = (NgxImageView){v, img, {a, 0, 1, 0, 1}, f, w, h};
    r.type = 0;
    r.rw = rw;
    return r;
}

static int dlss_create(VkCommandBuffer cb, const VkUpscaleSize *s, void **feat) {
    if (!N.params && !NGX_OK(N.alloc_params(&N.params))) return vk_upscale_fail("parameter allocation", 0), 0;
    NgxParam *p = N.params;
    uint32_t w = s->w, h = s->h, ow = s->ow, oh = s->oh;
    int preset = preset_value();
    p_setu(p, "CreationNodeMask", 1);
    p_setu(p, "VisibilityNodeMask", 1);
    p_setu(p, "Width", w);
    p_setu(p, "Height", h);
    p_setu(p, "OutWidth", ow);
    p_setu(p, "OutHeight", oh);
    p_seti(p, "PerfQualityValue", perf_quality(w, ow));
    // MVLowRes: motion vectors at the render size. Not IsHDR: DLSS reads the tonemapped, gamma-encoded picture.
    p_seti(p, "DLSS.Feature.Create.Flags", 1 << 1);
    p_seti(p, "DLSS.Enable.Output.Subrects", 0);
    int pk = preset ? preset : 11, pm = preset ? preset : 13, pl = preset ? preset : 12;
    p_setu(p, "DLSS.Hint.Render.Preset.DLAA", (unsigned)pk);
    p_setu(p, "DLSS.Hint.Render.Preset.UltraQuality", (unsigned)pk);
    p_setu(p, "DLSS.Hint.Render.Preset.Quality", (unsigned)pk);
    p_setu(p, "DLSS.Hint.Render.Preset.Balanced", (unsigned)pk);
    p_setu(p, "DLSS.Hint.Render.Preset.Performance", (unsigned)pm);
    p_setu(p, "DLSS.Hint.Render.Preset.UltraPerformance", (unsigned)pl);
    NgxHandle *f = NULL;
    NgxResult r = N.create(cb, NGX_FEATURE_SUPERSAMPLING, p, &f);
    *feat = f;
    if (!NGX_OK(r) || !f) return vk_upscale_fail("DLSS feature creation", r), 0;
    int q = perf_quality(w, ow), pr = q == 0 ? pm : q == 3 ? pl : pk;
    rt_log("dlss: feature created at %ux%u -> %ux%u, quality value %d, preset %c (scene format %d, depth format %d)",
           w, h, ow, oh, q, 'A' + pr - 1, (int)s->color_format, (int)s->depth_format);
    return 1;
}

static void dlss_release(void *feat) { N.release(feat); }

// vk_upscale.c's motion vectors (last frame's position minus this frame's, render pixels, without the jitter) and
// jitter (the viewport offset, render pixels, y down) are DLSS's default conventions: both go in as they are.
static int dlss_evaluate(VkCommandBuffer cb, void *feat, const VkUpscaleEval *in) {
    NgxParam *p = N.params;
    const VkUpscaleImage *c = &in->color, *o = &in->output, *z = &in->depth, *m = &in->motion, *b = &in->mask;
    NgxResourceVK rc = res_image(c->view, c->image, c->format, c->w, c->h, VK_IMAGE_ASPECT_COLOR_BIT, 0);
    NgxResourceVK ro = res_image(o->view, o->image, o->format, o->w, o->h, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    NgxResourceVK rz = res_image(z->view, z->image, z->format, z->w, z->h, VK_IMAGE_ASPECT_DEPTH_BIT, 0);
    NgxResourceVK rm = res_image(m->view, m->image, m->format, m->w, m->h, VK_IMAGE_ASPECT_COLOR_BIT, 0);
    p_setp(p, "Color", &rc);
    p_setp(p, "Output", &ro);
    p_setp(p, "Depth", &rz);
    p_setp(p, "MotionVectors", &rm);
    NgxResourceVK rb = res_image(b->view, b->image, b->format, b->w, b->h, VK_IMAGE_ASPECT_COLOR_BIT, 0);
    p_setp(p, "DLSS.Input.Bias.Current.Color.Mask", b->image ? &rb : NULL);
    p_setf(p, "Jitter.Offset.X", in->jitter[0]);
    p_setf(p, "Jitter.Offset.Y", in->jitter[1]);
    p_setf(p, "Sharpness", 0.0f);
    p_seti(p, "Reset", in->reset);
    p_setf(p, "MV.Scale.X", 1.0f);
    p_setf(p, "MV.Scale.Y", 1.0f);
    p_setu(p, "DLSS.Render.Subrect.Dimensions.Width", c->w);
    p_setu(p, "DLSS.Render.Subrect.Dimensions.Height", c->h);
    p_setf(p, "DLSS.Pre.Exposure", 1.0f);
    p_setf(p, "DLSS.Exposure.Scale", 1.0f);
    p_setf(p, "FrameTimeDeltaInMsec", in->frame_ms);
    NgxResult r = N.evaluate(cb, feat, p, NULL);
    if (!NGX_OK(r)) return vk_upscale_fail("DLSS evaluation", r), 0;
    return 1;
}

const VkUpscaler vk_upscaler_dlss = {
    .name = "dlss",
    .title = "DLSS",
    .instance_exts = dlss_instance_exts,
    .device_exts = dlss_device_exts,
    .device_features = NULL,   // NGX asks for extensions only
    .init = dlss_init,
    .available = dlss_available,
    .why_off = dlss_why_off,
    .create = dlss_create,
    .release = dlss_release,
    .evaluate = dlss_evaluate,
    .mode = dlss_mode,
};
