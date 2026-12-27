// FSR 4 and FSR 3: AMD FSR Upscaling 4 (XCX_UPSCALER = fsr4) and 3.1 (XCX_UPSCALER = fsr3) on the game's scene, the
// two FidelityFX API backends of vk_upscale.c (struct VkUpscaler in vk_upscale.h); where they run in XCX's frame, the
// jitter and the motion vectors are vk_upscale.c's, as for DLSS. They share everything here but the version they ask
// the library for, the device extensions (FSR 4's alone) and, on Linux, the library.
//
// The library is loaded at run time from the executable's folder, or from the path XCX_FFX_LIB names (tests):
// - Windows, both: amd_fidelityfx_loader_vk.dll, AMD's signed loader from the FidelityFX SDK 2.4.0
//   (Kits/FidelityFX/signedbin), which loads amd_fidelityfx_upscaler_vk.dll from the same folder. That DLL holds
//   FSR 4 and FSR 3.1.
// - Linux, FSR 4: amd_fidelityfx_upscaler_vk.so, fsr4up-vk's native build of AMD's FSR 4 shaders and networks
//   (https://github.com/auz466/fsr4up-vk).
// - Linux, FSR 3: libffx_fsr3_vk.so, a build of the FidelityFX SDK's open FSR 3.1 source.
// All export AMD's FidelityFX C API (ffxCreateContext, ffxDestroyContext, ffxConfigure, ffxQuery, ffxDispatch). No SDK
// header is compiled in: ffx_decls.h declares the few descriptors and constants used, which tests/fsr4_lib_check.c
// checks against AMD's headers.
//
// FSR 4 runs only on AMD GPUs its networks support (FP8 on RDNA 4, INT8 on RDNA 3 and 2). The library lists it among
// its upscaler versions only for such a device: init asks with the device. FSR 3.1 runs on most graphics cards. Where
// the library or the version the setting names is missing, the backend reports itself unavailable and the game keeps
// its FXAA: upscaler = fsr4 does not take FSR 3.1 instead. By the SDK's source (backend/vk/ffx_vk.cpp,
// findMemoryTypeIndex), AMD's DLL may be unable to create an FSR 3.1 context on a GPU whose device-local memory is all
// host-visible (some integrated ones): the first evaluation then fails, to the same end. The Linux library is built
// with that lifted.
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "cfg.h"
#include "ffx_decls.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_exec.h"
#include "vk_upscale.h"

// ---- device features. The library reads what the GPU supports (vkGetPhysicalDeviceFeatures2), not what the device
// enabled, and picks its network by that: every feature a network may use is enabled where the GPU has it. The core
// ones (shaderFloat16, shaderInt8, shaderInt16, storageBuffer16BitAccess, vulkanMemoryModel, variablePointers,
// shaderIntegerDotProduct, subgroupSizeControl, computeFullSubgroups, the storage image formats) are already on:
// vk_device.c enables every Vulkan 1.0-1.3 feature the GPU reports. These are the extensions' (fsr4up-vk's README
// "Requirements"; AMD's sample device, FidelityFX SDK Kits/Cauldron2/framework/render/vk/device_vk.cpp).
#ifndef VK_EXT_shader_float8
#define VK_EXT_SHADER_FLOAT8_EXTENSION_NAME "VK_EXT_shader_float8"
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT ((VkStructureType)1000567000)
typedef struct {
    VkStructureType sType;
    void *pNext;
    VkBool32 shaderFloat8, shaderFloat8CooperativeMatrix;
} VkPhysicalDeviceShaderFloat8FeaturesEXT;
#endif
#ifndef VK_KHR_compute_shader_derivatives
#define VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME "VK_KHR_compute_shader_derivatives"
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR ((VkStructureType)1000201000)
typedef struct {
    VkStructureType sType;
    void *pNext;
    VkBool32 computeDerivativeGroupQuads, computeDerivativeGroupLinear;
} VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR;
#endif

static struct {
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR coop;       // the FP8 network's matrix multiplies (RDNA 4), WMMA
    VkPhysicalDeviceShaderFloat8FeaturesEXT f8;              // the FP8 network (RDNA 4)
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR deriv;   // the INT8 networks' prepass (quad operations)
} F;

// the extensions above, and VK_EXT_physical_device_drm, through which fsr4up-vk tells the GPU family (its INT8 choice)
static const char *const k_exts[] = {VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME,
                                     VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME,
                                     VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME};

static int has_ext(const VkExtensionProperties *have, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(have[i].extensionName, name)) return 1;
    return 0;
}

// The libraries: one file for both FSRs on Windows, one each on Linux. At most one is open (X.lib).
#ifdef _WIN32
enum { LIB_FSR4 = 0, LIB_FSR3 = 0, LIB_COUNT };
static const char *const k_lib[LIB_COUNT] = {"amd_fidelityfx_loader_vk.dll"};
#else
enum { LIB_FSR4, LIB_FSR3, LIB_COUNT };
static const char *const k_lib[LIB_COUNT] = {"amd_fidelityfx_upscaler_vk.so", "libffx_fsr3_vk.so"};
#endif
static int lib_open(int which);

// The library is loaded here, at device creation, as vk_dlss.c dlss_device_exts loads the NGX core: without it no
// extension is added and ffx_device_features links nothing, so upscaler = fsr4 without the library makes the same
// device as upscaler = fsr. A GPU with the library but without FSR 4 still gets them: which versions the library
// offers can only be asked of a device (ffx_init). FSR 3.1 needs none of them, so upscaler = fsr3 has no device hooks
// and loads its library in ffx_init.
static void ffx_device_exts(const VkExtensionProperties *have, uint32_t nhave, const char **ext, uint32_t *n,
                            uint32_t max) {
    if (!lib_open(LIB_FSR4)) return;
    for (size_t i = 0; i < sizeof k_exts / sizeof *k_exts; i++) {
        int listed = 0;
        for (uint32_t k = 0; k < *n; k++) listed |= !strcmp(ext[k], k_exts[i]);
        if (!listed && has_ext(have, nhave, k_exts[i]) && *n < max) ext[(*n)++] = k_exts[i];
    }
}

// The structs are static and a device may be made again (vk_shutdown, then vk_init): each starts cleared, so the last
// one linked never keeps a pNext into the previous device's chain, nor a feature of a GPU it was made for before.
static void ffx_device_features(const VkExtensionProperties *have, uint32_t nhave, void ***tail) {
    memset(&F, 0, sizeof F);
    if (!lib_open(LIB_FSR4)) return;   // (loaded or found missing by ffx_device_exts, just before on the same device)
#define LINK(s, name, stype) \
    if (has_ext(have, nhave, name)) { F.s.sType = stype; **tail = &F.s; *tail = &F.s.pNext; }
    LINK(coop, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR)
    LINK(f8, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT)
    LINK(deriv, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME,
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR)
#undef LINK
}

// ---- the library
static struct {
    void *lib;
    int which;             // the library open (LIB_*), with lib
    PfnCreate create;
    PfnDestroy destroy;
    PfnConfigure configure;
    PfnQuery query;
    PfnDispatch dispatch;
    FxVkDevice dev;
    uint64_t version_id;   // the FSR version every context is created with
    char version[64];
    int available, debug, use_mask;
} X;

// A log line under the setting's name, as vk_upscale.c's: "fsr4: ...".
static void ffx_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ffx_log(const char *fmt, ...) {
    char s[PLAT_PATH_MAX + 256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    rt_log("%s: %s", vk_upscale_started(), s);
}

// The library's messages (errors and warnings; XCX_FFX_DEBUG=1: everything, and its input checks) into the log.
static void on_message(uint32_t type, const wchar_t *msg) {
    char s[512];
    size_t n = 0;
    for (; msg && msg[n] && n + 1 < sizeof s; n++) s[n] = msg[n] < 0x80 ? (char)msg[n] : '?';
    s[n] = 0;
    ffx_log("library %s: %s", type == 0 ? "error" : "warning", s);
}

// The message callback and level (above) for the library (ctx NULL) or a context; a refusal is logged, not fatal.
static void debug_configure(void **ctx) {
    FxConfigureDebug dbg = {{FX_CONFIGURE_GLOBALDEBUG}, FX_EFFECT_UPSCALE, on_message,
                            X.debug ? FX_DEBUG_VERBOSE : FX_DEBUG_ERRORS_WARNINGS};
    uint32_t r = X.configure(ctx, &dbg.header);
    if (r != FX_OK) ffx_log("the library refused the debug settings%s (%u)", ctx ? " of a context" : "", r);
}

static int lib_absent;   // the library file could not be loaded
static int lib_load(int which) {
    char path[PLAT_PATH_MAX];
    const char *over = cfg_get("XCX_FFX_LIB");
    if (over && *over) snprintf(path, sizeof path, "%s", over);
    else {
        char *cut = plat_exe_path(path, sizeof path) ? plat_last_sep(path) : NULL;
        if (!cut) {
            ffx_log("cannot name the executable's folder");
            return 0;
        }
        snprintf(cut + 1, sizeof path - (size_t)(cut + 1 - path), "%s", k_lib[which]);
    }
    X.lib = plat_lib_open(path);
    lib_absent = !X.lib;
    if (!X.lib) {
        ffx_log("cannot load %s (%s belongs next to the game)", path, k_lib[which]);
        return 0;
    }
    X.create = (PfnCreate)plat_lib_sym(X.lib, "ffxCreateContext");
    X.destroy = (PfnDestroy)plat_lib_sym(X.lib, "ffxDestroyContext");
    X.configure = (PfnConfigure)plat_lib_sym(X.lib, "ffxConfigure");
    X.query = (PfnQuery)plat_lib_sym(X.lib, "ffxQuery");
    X.dispatch = (PfnDispatch)plat_lib_sym(X.lib, "ffxDispatch");
    if (!X.create || !X.destroy || !X.configure || !X.query || !X.dispatch) {
        ffx_log("%s lacks the FidelityFX entry points", path);
        plat_lib_close(X.lib);
        X.lib = NULL;
        return 0;
    }
    X.which = which;
    ffx_log("library %s", path);
    return 1;
}

// A GPU whose version is not there does not keep the library loaded for the run, nor the debug callback it was given.
static void lib_unload(void) {
    plat_lib_close(X.lib);
    X.lib = NULL;
}

// Makes the library named the open one: 1 when it is. It is loaded once and kept across vk_shutdown and vk_init. One
// that is missing or lacks an entry point is not looked for again, and then the library open stays open; one ffx_init
// closed (none of its versions run on that GPU) is loaded again at the next device creation, which may be on another
// GPU. No context is alive when another library is opened: only device creation and ffx_init call this.
static int lib_open(int which) {
    static int missing[LIB_COUNT];
    if (X.lib && X.which == which) return 1;
    if (missing[which]) return 0;
    if (X.lib) lib_unload();
    missing[which] = !lib_load(which);
    return X.lib != NULL;
}

// "4.1.2" or "4.1.2 *" (a newer one the AMD driver offers) or "4.1.2 (fsr4up-vk)": major.minor.patch packed for order
static uint32_t version_key(const char *name) {
    unsigned a = 0, b = 0, c = 0;
    if (!name || sscanf(name, "%u.%u.%u", &a, &b, &c) < 1) return 0;
    return a << 20 | (b & 0x3ff) << 10 | (c & 0x3ff);
}

// The version the contexts are made with, from those the open library offers this device: with want 4 the highest 4.x
// (the driver's own newer one when it offers it, marked " *"), with want 3 the highest 3.1 or later 3.x.
// 1 when there is one.
static int pick_version(int want) {
    // The library's own messages (the version query's): AMD's API layer takes the global debug descriptor without a
    // context (FidelityFX SDK, api/internal/ffx_api.cpp, ffxConfigure). Each context gets it again once made
    // (context_create), as AMD's sample does (Samples/Upscalers/FidelityFX_FSR/vk/fsrapirendermodule.cpp,
    // SetGlobalDebugCheckerMode): a provider keeps its own callback and level (upscalers/fsr3/internal/
    // ffx_provider_fsr3upscale.cpp, Configure).
    debug_configure(NULL);
    uint64_t count = 16, ids[16] = {0};
    const char *names[16] = {0};
    FxQueryVersions q = {{FX_QUERY_GET_VERSIONS}, FX_CREATE_UPSCALE, &X.dev, &count, ids, names};
    uint32_t r = X.query(NULL, &q.header);
    if (r != FX_OK) {
        ffx_log("the library lists no upscaler versions (%u)", r);
        return 0;
    }
    char list[256] = "";
    uint32_t best = 0;
    for (uint64_t i = 0; i < count && i < 16; i++) {
        size_t l = strlen(list);
        snprintf(list + l, sizeof list - l, "%s%s", i ? ", " : "", names[i] ? names[i] : "?");
        uint32_t k = version_key(names[i]);
        int runs = want == 4 ? k >> 20 == 4 : k >> 20 == 3 && (k >> 10 & 0x3ff) >= 1;
        if (runs && k > best) {
            best = k, X.version_id = ids[i];
            snprintf(X.version, sizeof X.version, "%s", names[i]);   // (names may be overwritten by later queries)
        }
    }
    if (!best) {
        ffx_log("the library offers %s on this GPU, no %s", count ? list : "nothing",
                want == 4 ? "FSR 4 (it needs an AMD Radeon RX 9000, 7000 or 6000)" : "FSR 3.1");
        return 0;
    }
    // FSR 3.1's shaders need two features for their storage images: shaderStorageImageWriteWithoutFormat, without which
    // vk_device.c accepts no GPU, and shaderStorageImageExtendedFormats, which it enables where the GPU has it but does
    // not require. That holds for the Linux library and for AMD's DLL of the FidelityFX SDK 2.4.0: none of the DLL's
    // SPIR-V modules declares the StorageImageReadWithoutFormat capability, so that feature is not asked for.
    VkPhysicalDeviceFeatures pf;
    vkGetPhysicalDeviceFeatures(X.dev.phys, &pf);
    if (want == 3 && !pf.shaderStorageImageExtendedFormats) {
        ffx_log("this GPU cannot run FSR %s (no shaderStorageImageExtendedFormats)", X.version);
        return 0;
    }
    // Its two pyramid passes also use quad operations in compute shaders, which Vulkan leaves to the GPU.
    VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 pp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
    vkGetPhysicalDeviceProperties2(X.dev.phys, &pp);
    if (want == 3 && !((sg.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) &&
                          (sg.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT))) {
        ffx_log("this GPU cannot run FSR %s (no subgroup quad operations in compute shaders)", X.version);
        return 0;
    }
    if (want == 4)
        ffx_log("FSR %s available (the library offers %s; cooperative matrix %d, float8 %d/%d, derivatives %d)",
                X.version, list, (int)F.coop.cooperativeMatrix, (int)F.f8.shaderFloat8,
                (int)F.f8.shaderFloat8CooperativeMatrix, (int)F.deriv.computeDerivativeGroupLinear);
    else ffx_log("FSR %s available (the library offers %s)", X.version, list);
    return 1;
}

// want: 4 for FSR 4, whose library ffx_device_exts loaded at device creation, 3 for FSR 3.1, whose library loads here.
static void ffx_init(int want) {
    X.available = 0;
    const VkCtx *c = vk_ctx();
    X.dev = (FxVkDevice){c->device, c->phys, vkGetDeviceProcAddr};
    X.debug = rt_knob("FFX_DEBUG", "0");
    X.use_mask = rt_knob("FFX_MASK", "0");
    if (!lib_open(want == 4 ? LIB_FSR4 : LIB_FSR3) || !pick_version(want)) {
        if (X.lib) lib_unload();
        ffx_log("%s off: the game keeps its FXAA", want == 4 ? "FSR 4" : "FSR 3");
        return;
    }
    X.available = 1;
}

static void ffx_init_fsr4(void) { ffx_init(4); }
static void ffx_init_fsr3(void) { ffx_init(3); }

static int ffx_available(void) { return X.available; }

static UiTextId ffx_why_off(void) { return lib_absent ? UI_MENU_UPSCALER_OFF_LIBRARY : UI_MENU_UPSCALER_OFF_LOG; }

// AMD's mode names and per-dimension ratios (1.0 Native AA, 1.5 Quality, 1.7 Balanced, 2.0 Performance, 3.0 Ultra
// Performance), with the same cut-offs vk_dlss.c's perf_quality uses for the menu's render scales (100, 67, 58, 50).
static const char *ffx_mode(uint32_t w, uint32_t ow) {
    if (w >= ow) return "Native AA";
    double k = (double)w / ow;
    return k >= 0.66 ? "Quality" : k >= 0.57 ? "Balanced" : k >= 0.49 ? "Performance" : "Ultra Performance";
}

// ---- features: one FSR context per scene and output size (vk_upscale.c keeps the last three sizes: the scene and
// the menu's model view), and the copies its inputs need.
//
// The library makes its own image views of the images it is handed, always from mip level 0 and layer 0. AMD's Vulkan
// backend takes the view's format and aspect from the resource description (FidelityFX SDK, backend/vk/ffx_vk.cpp,
// RegisterResourceVK, getImageAspect, getVkFormatFromSurfaceFormatAndUsage): a D32 depth-aspect view only when the usage
// carries DEPTHTARGET, otherwise R32_SFLOAT with the colour aspect. fsr4up-vk makes the R32_SFLOAT colour view whatever
// the usage. So the depth goes in as an R32_SFLOAT colour image described as R32_FLOAT, usage read-only: the one image
// valid for both (fsr4up-vk's harness handed AMD's own upscaler DLL the same). Usually mv_pass exports an R32_SFLOAT
// colour depth copy directly (in->depth_r32); when it could not run (or for a level/layer mismatch), depth is lazily
// copied through a staging buffer (an image-to-image copy between a depth and a colour format needs VK_KHR_maintenance8).
// The light target is copied too when it is not level 0 and layer 0 of its image.
typedef struct {
    void *ctx;   // made at the first evaluation, and again when the far plane turns infinite or finite (context_far)
    int infinite, remade;   // remade: how often context_far made this context again
    uint64_t sent[3];   // the timeline values of the submissions that held the context's last three dispatches
    uint32_t w, h, ow, oh;
    VkImage depth, color, exposure;
    VmaAllocation depth_mem, color_mem, exposure_mem;
    VkFormat color_format;
    VkBuffer zbuf;
    VmaAllocation zbuf_mem;
} Feat;

static int make_image_at(uint32_t w, uint32_t h, VkFormat fmt, VkImage *img, VmaAllocation *mem) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    return vmaCreateImage(vk_ctx()->vma, &ii, &ai, img, mem, NULL) == VK_SUCCESS;
}

static int make_image(Feat *f, VkFormat fmt, VkImage *img, VmaAllocation *mem) {
    return make_image_at(f->w, f->h, fmt, img, mem);
}

static void to_general(VkCommandBuffer cb, VkImage img) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                               .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                           .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &di);
}

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void ffx_release(void *p) {
    Feat *f = p;
    const VkCtx *c = vk_ctx();
    if (f->ctx) X.destroy(&f->ctx, NULL);   // the library does not wait for the GPU: vk_upscale.c idled the device
    if (f->depth) vmaDestroyImage(c->vma, f->depth, f->depth_mem);
    if (f->color) vmaDestroyImage(c->vma, f->color, f->color_mem);
    if (f->exposure) vmaDestroyImage(c->vma, f->exposure, f->exposure_mem);
    if (f->zbuf) vmaDestroyBuffer(c->vma, f->zbuf, f->zbuf_mem);
    free(f);
}

static int ffx_create(VkCommandBuffer cb, const VkUpscaleSize *s, void **feat) {
    Feat *f = calloc(1, sizeof *f);
    *feat = f;
    if (!f) return vk_upscale_fail("feature allocation", 0), 0;
    f->w = s->w, f->h = s->h, f->ow = s->ow, f->oh = s->oh;
    if (!make_image_at(1, 1, VK_FORMAT_R32_SFLOAT, &f->exposure, &f->exposure_mem)) {
        *feat = NULL;
        ffx_release(f);
        return vk_upscale_fail("exposure image creation", 0), 0;
    }
    // The exposure the scene was tonemapped with: 1, a 1x1 R32F image. Without one and without auto exposure the
    // library's input check (FX_ENABLE_DEBUG_CHECKING, XCX_FFX_DEBUG=1) fails every dispatch ("exposure resource is
    // null and auto exposure flag is unset"); without the check it takes 1 itself, so the picture is the same.
    to_general(cb, f->exposure);
    VkClearColorValue one = {{1.0f, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, f->exposure, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &all);
    barrier(cb);
    ffx_log("feature at %ux%u -> %ux%u, %s (scene format %d, depth format %d)", s->w, s->h, s->ow, s->oh,
            ffx_mode(s->w, s->ow), (int)s->color_format, (int)s->depth_format);
    return 1;
}

static int context_create(Feat *f, int infinite) {
    FxOverrideVersion ov = {{FX_OVERRIDE_VERSION}, X.version_id};
    FxCreateBackendVk be = {{FX_CREATE_BACKEND_VK, &ov.header}, X.dev};
    FxCreateUpscaleVersion ver = {{FX_CREATE_UPSCALE_VERSION, &be.header}, FX_UPSCALER_VERSION};
    // The scene comes tonemapped and gamma encoded (not linear, not HDR): no auto exposure; exposure 1 (Feat.exposure)
    // and pre-exposure 1 at each dispatch. The depth is not inverted (near 0, far 1).
    uint32_t flags = FX_ENABLE_NON_LINEAR_COLORSPACE | (infinite ? FX_ENABLE_DEPTH_INFINITE : 0) |
                     (X.debug ? FX_ENABLE_DEBUG_CHECKING : 0);
    FxCreateUpscale cu = {{FX_CREATE_UPSCALE, &ver.header}, flags, {f->w, f->h}, {f->ow, f->oh}, on_message};
    uint32_t r = X.create(&f->ctx, &cu.header, NULL);
    if (r != FX_OK || !f->ctx) return f->ctx = NULL, vk_upscale_fail("FSR context creation", (int)r), 0;
    f->infinite = infinite;
    debug_configure(&f->ctx);
    FxQueryProviderVersion pv = {{FX_QUERY_GET_PROVIDER_VERSION}};
    X.query(&f->ctx, &pv.header);
    ffx_log("context %s at %ux%u -> %ux%u (%s%s)", pv.versionName ? pv.versionName : "?", f->w, f->h, f->ow,
            f->oh, ffx_mode(f->w, f->ow), infinite ? ", infinite far plane" : "");
    return 1;
}

// The light target's format as the library names it; 0 for one this backend does not hand it (FSR goes off).
static uint32_t color_format(VkFormat f) {
    switch (f) {
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return FX_FORMAT_R11G11B10F;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return FX_FORMAT_RGBA16F;
    case VK_FORMAT_R8G8B8A8_UNORM: return FX_FORMAT_RGBA8_UNORM;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return FX_FORMAT_RGB10A2_UNORM;
    default: return 0;
    }
}

static FxResource res(VkImage img, uint32_t format, uint32_t w, uint32_t h, uint32_t usage) {
    return (FxResource){img, {FX_TEXTURE2D, format, w, h, 1, 1, 0, usage}, FX_STATE_UNORDERED_ACCESS};
}

// FFX's infinite-depth flag is fixed at context creation. The first evaluation may come without the scene camera (no
// far plane known: the context is made finite), and the projection may change later, so a frame with the camera whose
// far plane disagrees with the context's makes the context again. The library destroys a context at once, without a
// wait for the GPU, so the device is idled first; the new context starts without history. A projection that flips at
// every frame would idle the device at every frame: after 8 recreations the context is kept as it is. The count is per
// context, so the scene's recreations do not use up the menu's model view's.
static int context_far(Feat *f, int infinite) {
    if (!f->ctx || infinite == f->infinite) return 1;
    if (f->remade >= 8) {
        if (f->remade == 8)   // logged once; the count stops at 9
            ffx_log("the projection's far plane changed again (now %s): the context is kept from here on",
                    infinite ? "infinite" : "finite");
        f->remade = 9;
        return 1;
    }
    f->remade++;
    ffx_log("the projection's far plane is %s now: context made again", infinite ? "infinite" : "finite");
    const VkCtx *c = vk_ctx();
    vk_queue_lock();
    vkDeviceWaitIdle(c->device);
    vk_queue_unlock();
    X.destroy(&f->ctx, NULL);
    f->ctx = NULL;
    memset(f->sent, 0, sizeof f->sent);
    return context_create(f, infinite);
}

// AMD's Windows library destroys the image views of a context's dispatch three dispatches later, when it records the
// new one, without asking the GPU. The present (gfx_present.c, present_image) keeps the GPU within two frames, which
// covers that, but not while the window is minimized: then it skips its wait and nothing bounds the GPU's lag
// (vk_sync.c, claim_slot, adds command buffers on demand). So before a dispatch, the submission that held the
// context's dispatch three back must be done on the GPU. In a normal frame it is long done and this costs one query.
// The wait is on the timeline itself, not vk_sync_fence_wait, whose completion thread may need locks the replay holds.
// 0 when that submission is not done after 5 s: dispatching then would let the library destroy views the GPU may still
// read, so ffx_evaluate turns FSR off instead.
static int bound_in_flight(Feat *f) {
    uint64_t now = vk_exec_recording_fence(), *old = &f->sent[0];
    if (*old && *old < now) {
        const VkCtx *c = vk_ctx();
        VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                                  .pSemaphores = &c->timeline, .pValues = old};
        if (vkWaitSemaphores(c->device, &wi, 5000000000ull) != VK_SUCCESS) {
            ffx_log("the dispatch three back (value %llu) is not done after 5 s", (unsigned long long)*old);
            return 0;
        }
    }
    f->sent[0] = f->sent[1], f->sent[1] = f->sent[2], f->sent[2] = now;
    return 1;
}

// vk_upscale.c's conventions against the FidelityFX API's (SDK docs/techniques/super-resolution-ml.md and
// super-resolution-upscaler.md, FSR 3's shaders for the signs):
// - jitter: FSR reads the colour pixel p as the scene at p + 0.5 - jitter (ffx_fsr3upscaler_common.h), so its jitter
//   is how far the picture moved, in render pixels, x right and y down: the viewport offset vk_upscale.c applies.
// - motion: FSR takes the vector from this frame's pixel to its place last frame, scaled by motionVectorScale into
//   render pixels, without the jitter: vk_upscale.c's vectors as they are, scale 1.
// - depth: not inverted; the far plane's infinity at context creation (context_far), and 1e7 passed for FLT_MAX.
// - camera: near, far and the vertical field of view from the scene camera; FSR rejects near = far and a field of view
//   of 0, so a frame without the camera passes 0.1, 10000 and 60 degrees (its history is reset anyway).
// - the bias mask is not passed as FSR's reactive mask (XCX_FFX_MASK=1 passes it, a test): FSR 4 needs no reactive
//   mask, and the mask marks whole characters that move, where a reactive value of 1 drops FSR's history over them
//   and leaves them aliased; the mask is for DLSS's bias input, which only leans towards the current colour. To FSR 3.1
//   the reactive mask is optional, and the same holds.
// - exposure: an input FSR 3.1 requires without auto exposure (Feat.exposure, 1).
// - sharpening off: the window scaling's FSR 1 sharpens (XCX_SHARPNESS) after the upscaler.
static int ffx_evaluate(VkCommandBuffer cb, void *p, const VkUpscaleEval *in) {
    Feat *f = p;
    const VkUpscaleImage *c = &in->color, *z = &in->depth, *m = &in->motion, *o = &in->output;
    int infinite = in->cam_far == FLT_MAX;
    uint32_t cfmt = color_format(c->format);
    if (!cfmt) return vk_upscale_fail("FSR input (scene format not handled)", (int)c->format), 0;
    int known = in->cam_far > in->cam_near && in->cam_near > 0 && in->cam_fov_y > 0;
    if (!f->ctx && !context_create(f, infinite)) return 0;
    if (known && !context_far(f, infinite)) return 0;

    // Use the R32F colour depth written by mv_pass (dlss_mv.comp) when available; only fall back to a staging-buffer
    // copy if mv_pass could not run. The light target is copied only when it is not level 0, layer 0.
    VkImage depth_img = in->depth_r32.image;
    int copied = 0;
    if (!depth_img) {
        if (!f->depth) {
            VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                     .size = (VkDeviceSize)f->w * f->h * 4,
                                     .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
            VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
            if (!make_image(f, VK_FORMAT_R32_SFLOAT, &f->depth, &f->depth_mem))
                return vk_upscale_fail("depth copy creation", 0), 0;
            if (vmaCreateBuffer(vk_ctx()->vma, &bi, &ai, &f->zbuf, &f->zbuf_mem, NULL) != VK_SUCCESS) {
                vmaDestroyImage(vk_ctx()->vma, f->depth, f->depth_mem);
                f->depth = VK_NULL_HANDLE, f->depth_mem = NULL;
                return vk_upscale_fail("depth copy creation", 0), 0;
            }
            to_general(cb, f->depth);
        }
        VkBufferImageCopy zc = {.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, z->level, z->layer, 1},
                                .imageExtent = {f->w, f->h, 1}};
        vkCmdCopyImageToBuffer(cb, z->image, VK_IMAGE_LAYOUT_GENERAL, f->zbuf, 1, &zc);
        copied = 1;
    }
    VkImage color = c->image;
    if (c->level || c->layer) {
        if (f->color && f->color_format != c->format) {
            vk_defer_image(f->color, f->color_mem);   // frames in flight may still read it: freed once they are done
            f->color = VK_NULL_HANDLE;
        }
        if (!f->color) {
            if (!make_image(f, c->format, &f->color, &f->color_mem))
                return f->color = VK_NULL_HANDLE, vk_upscale_fail("colour copy creation", 0), 0;
            f->color_format = c->format;
            to_general(cb, f->color);
        }
        VkImageCopy cc = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, c->level, c->layer, 1},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {f->w, f->h, 1}};
        vkCmdCopyImage(cb, c->image, VK_IMAGE_LAYOUT_GENERAL, f->color, VK_IMAGE_LAYOUT_GENERAL, 1, &cc);
        color = f->color;
        copied = 1;
    }
    if (copied) barrier(cb);
    if (!depth_img) {
        VkBufferImageCopy zc = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                .imageExtent = {f->w, f->h, 1}};
        vkCmdCopyBufferToImage(cb, f->zbuf, f->depth, VK_IMAGE_LAYOUT_GENERAL, 1, &zc);
        barrier(cb);
        depth_img = f->depth;
    }

    FxDispatchUpscale d;
    memset(&d, 0, sizeof d);
    d.header.type = FX_DISPATCH_UPSCALE;
    d.commandList = cb;
    d.color = res(color, cfmt, f->w, f->h, FX_USAGE_READ_ONLY);
    d.depth = res(depth_img, FX_FORMAT_R32F, f->w, f->h, FX_USAGE_READ_ONLY);
    d.motionVectors = res(m->image, FX_FORMAT_RG16F, m->w, m->h, FX_USAGE_READ_ONLY);
    d.exposure = res(f->exposure, FX_FORMAT_R32F, 1, 1, FX_USAGE_READ_ONLY);
    if (X.use_mask && in->mask.image)
        d.reactive = res(in->mask.image, FX_FORMAT_R8_UNORM, in->mask.w, in->mask.h, FX_USAGE_READ_ONLY);
    d.output = res(o->image, FX_FORMAT_RGBA16F, o->w, o->h, FX_USAGE_UAV);
    d.jitterOffset = (FxFloat2){in->jitter[0], in->jitter[1]};
    d.motionVectorScale = (FxFloat2){1.0f, 1.0f};
    d.renderSize = (FxDim){f->w, f->h};
    d.upscaleSize = (FxDim){f->ow, f->oh};
    d.enableSharpening = false;
    d.frameTimeDelta = in->frame_ms;
    d.preExposure = 1.0f;
    d.reset = in->reset || !known;
    d.cameraNear = known ? in->cam_near : 0.1f;
    d.cameraFar = !known ? 10000.0f : in->cam_far == FLT_MAX ? 1e7f : in->cam_far;
    d.cameraFovAngleVertical = known ? in->cam_fov_y : 1.0471976f;
    d.viewSpaceToMetersFactor = 1.0f;
    d.flags = FX_DISPATCH_NON_LINEAR_COLOR_SRGB;
    if (!bound_in_flight(f)) return vk_upscale_fail("FSR in-flight wait", 0), 0;
    // The copies, barriers and clears above (and ffx_create's) went through the recorder's ring (vk_rec.h) when it owns
    // cb: all of them must be in cb before the library records into it from this thread.
    rec_drain();
    uint32_t r = X.dispatch(&f->ctx, &d.header);
    if (r != FX_OK) return vk_upscale_fail("FSR dispatch", (int)r), 0;
    return 1;
}

const VkUpscaler vk_upscaler_fsr4 = {
    .name = "fsr4",
    .title = "FSR 4",
    .instance_exts = NULL,
    .device_exts = ffx_device_exts,
    .device_features = ffx_device_features,
    .init = ffx_init_fsr4,
    .available = ffx_available,
    .why_off = ffx_why_off,
    .create = ffx_create,
    .release = ffx_release,
    .evaluate = ffx_evaluate,
    .mode = ffx_mode,
    .wants_r32_depth = 1,
};

const VkUpscaler vk_upscaler_fsr3 = {
    .name = "fsr3",
    .title = "FSR 3",
    .instance_exts = NULL,
    .device_exts = NULL,   // the core features vk_device.c enables are enough (pick_version checks the one it may lack)
    .device_features = NULL,
    .init = ffx_init_fsr3,
    .available = ffx_available,
    .why_off = ffx_why_off,
    .create = ffx_create,
    .release = ffx_release,
    .evaluate = ffx_evaluate,
    .mode = ffx_mode,
    .wants_r32_depth = 1,
};
