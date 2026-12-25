// Headless check of a library that exports AMD's FidelityFX API (ffxCreateContext, ffxQuery, ffxDispatch,
// ffxConfigure, ffxDestroyContext) and offers FSR 3.1 upscaling, such as the Linux libffx_fsr3_vk.so that
// tools/fsr3lib/build.py builds from AMD's open SDK source.
//
// It creates a Vulkan device with only core features (what a Steam Deck or any Vulkan 1.3 GPU has), lists the
// upscaler versions the library offers, picks the "3.1" one, creates a Quality context and runs these sequences through
// it, each time comparing the read-back output with the scene sampled at display size:
//   1. a still camera: the same smooth image every frame, jittered by the library's own sequence; then the same over
//      stripes finer than two render pixels, which only a working accumulation of the jittered frames resolves (an
//      upscaler that blurs keeps half their contrast);
//   2. a panning camera: the image moves right by a fraction of a pixel per frame, with matching motion vectors
//      (current -> previous, in UV units, scaled to render pixels by motionVectorScale), a reactive mask of zero and
//      an exposure of 1;
//   3. the same pan over an image with stripes finer than two render pixels, once with the right motion vectors and
//      once with zero ones. FSR clamps history to the current frame's neighbourhood, so on a smooth image wrong
//      vectors cost almost nothing; fine detail only survives the pan when the history is reprojected right. The
//      check asks the right vectors for a clearly smaller error than zero ones.
//   4. the still stripes again, dimmed to 40 % in the last frame: FSR's shading-change pass has to drop the brighter
//      history at once (with its pyramid forced to zero the error is 0.24 instead of 0.03).
//   5. the still smooth image with sharpening on, which runs the RCAS pass and accumulate's variant for it.
// The contexts and dispatches carry the flags the game's runtime/vk_ffx.c (context_create, ffx_evaluate) passes, plus
// the library's own argument checks (FX_ENABLE_DEBUG_CHECKING), without which it reports nothing about a dispatch.
// Exit status 0 when every output is finite, the smooth ones close to the scene, the motion check holds and the library
// reported no error (its warnings are only printed); 1 when one of these fails; 2 when the check could not run, also
// for a device that lacks something the library needs.
//
//   clang -std=c2x -O1 tests/fsr3_lib_check.c -o build/fsr3_lib_check -lvulkan -ldl -lm
//   build/fsr3_lib_check /path/to/libffx_fsr3_vk.so [out.ppm]
//
// The FFX structures and constants are the game's own, runtime/ffx_decls.h; tests/fsr4_lib_check.c compares them with
// AMD's headers.
//
// The printed GPU times compare library builds: -DCHECK_W=3840 -DCHECK_H=2160 checks and times a larger picture.
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <vulkan/vulkan.h>

#include "../runtime/ffx_decls.h"

#ifndef CHECK_W
#define CHECK_W 1280
#define CHECK_H 720
#endif

#define CHECK_VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: VkResult %d\n", #x, r_); exit(2); } } while (0)
#define CHECK_FX(x) do { uint32_t r_ = (x); if (r_ != FX_OK) { fprintf(stderr, "%s: FFX return %u\n", #x, r_); exit(2); } } while (0)

static VkPhysicalDevice g_phys;
static VkDevice g_dev;
static VkPhysicalDeviceMemoryProperties g_mem;
static int g_errors, g_warnings;

static void on_message(uint32_t type, const wchar_t *message) {
    fprintf(stderr, "ffx %s: %ls\n", type ? "warning" : "error", message);
    if (type) g_warnings++; else g_errors++;
}

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mem.memoryTypeCount; i++)
        if ((bits & 1u << i) && (g_mem.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no memory type\n"); exit(2);
}

typedef struct { VkImage image; VkDeviceMemory memory; VkImageCreateInfo info; VkImageAspectFlags aspect; } Image;

static Image make_image(VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
    Image im = {.info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED},
        .aspect = format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT};
    CHECK_VK(vkCreateImage(g_dev, &im.info, NULL, &im.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_dev, im.image, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
        .memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    CHECK_VK(vkAllocateMemory(g_dev, &ai, NULL, &im.memory));
    CHECK_VK(vkBindImageMemory(g_dev, im.image, im.memory, 0));
    return im;
}

// The FFX description of an image, as AMD's ffxApiGetImageResourceDescriptionVK (ffx_api_vk.h) builds it.
static FxResource fx_image(const Image *im, uint32_t format, uint32_t state) {
    uint32_t usage = (im->info.usage & VK_IMAGE_USAGE_STORAGE_BIT) ? FX_USAGE_UAV : 0;
    if (im->info.format == VK_FORMAT_D32_SFLOAT) usage |= FX_USAGE_DEPTHTARGET;
    return (FxResource){im->image, {FX_TEXTURE2D, format, im->info.extent.width, im->info.extent.height, 1, 1, 0, usage}, state};
}

static void barrier(VkCommandBuffer cb, const Image *im, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->image,
        .subresourceRange = {im->aspect, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// The test image, a smooth function of the normalized position: red and green ramps, blue a few sine periods.
// It wraps in u (period 1), so a panning camera never runs out of picture; red is a ramp of the wrapped coordinate
// kept away from the seam by a sine. With detail, blue is instead vertical stripes 6 display pixels (4 render pixels
// at Quality) wide.
static void scene(float u, float v, bool detail, float rgb[3]) {
    const float w = u - floorf(u);
    rgb[0] = 0.5f + 0.35f * sinf(6.2831853f * w);
    rgb[1] = v;
    rgb[2] = detail ? 0.5f + 0.3f * sinf(6.2831853f * w * (CHECK_W / 6.0f))
                    : 0.5f + 0.3f * sinf(6.2831853f * (3.0f * w + 2.0f * v));
}

typedef struct {
    const char *name;
    float pan;       // image motion per frame, display UV units, to the right
    bool detail;     // fine stripes (see scene)
    float mv;        // factor on the true motion vectors: 1 right, 0 none
    float dim;       // factor on the picture's brightness in the last frame
    float sharpness; // of the sharpening pass, 0: off
    float bound;     // the mean absolute error allowed against the scene; 0: compared only by the motion check
    bool finite;     // a camera with a far plane, as the game has until it knows its scene camera; else an infinite one
} Sequence;

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <libffx_fsr3_vk.so> [out.ppm]\n", argv[0]); return 2; }
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    PfnCreate fxCreate = (PfnCreate)dlsym(lib, "ffxCreateContext");
    PfnDestroy fxDestroy = (PfnDestroy)dlsym(lib, "ffxDestroyContext");
    PfnConfigure fxConfigure = (PfnConfigure)dlsym(lib, "ffxConfigure");
    PfnQuery fxQuery = (PfnQuery)dlsym(lib, "ffxQuery");
    PfnDispatch fxDispatch = (PfnDispatch)dlsym(lib, "ffxDispatch");
    if (!fxCreate || !fxDestroy || !fxConfigure || !fxQuery || !fxDispatch) { fprintf(stderr, "missing FFX entry points\n"); return 2; }

    // ---- instance and the first discrete GPU (else the first one)
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "fsr3_lib_check", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    CHECK_VK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t np = 8;
    VkPhysicalDevice pds[8];
    CHECK_VK(vkEnumeratePhysicalDevices(inst, &np, pds));
    g_phys = pds[0];
    for (uint32_t i = 0; i < np; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pds[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { g_phys = pds[i]; break; }
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(g_phys, &props);
    vkGetPhysicalDeviceMemoryProperties(g_phys, &g_mem);
    printf("device: %s\n", props.deviceName);

    // ---- every core feature the device supports (as the game's runtime/vk_device.c create_device does), no extension
    VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features v12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
    VkPhysicalDeviceVulkan11Features v11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v11};
    vkGetPhysicalDeviceFeatures2(g_phys, &features);
    // (FSR 3.1's backend picks its 16-bit shaders where shaderFloat16 is supported, ffx_vk.cpp GetDeviceCapabilitiesVK)
    const VkPhysicalDeviceFeatures *core = &features.features;
    printf("features: shaderFloat16 %d shaderStorageImageWriteWithoutFormat %d shaderStorageImageExtendedFormats %d\n",
           v12.shaderFloat16, core->shaderStorageImageWriteWithoutFormat, core->shaderStorageImageExtendedFormats);
    // (what the library's storage images need: tools/fsr3lib/build.py, "Storage image formats")
    if (!core->shaderStorageImageWriteWithoutFormat || !core->shaderStorageImageExtendedFormats) {
        fprintf(stderr, "this device cannot run the library: it lacks a storage image feature above\n");
        return 2;
    }

    // (the two pyramid passes use quad operations in compute shaders)
    VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 props2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg};
    vkGetPhysicalDeviceProperties2(g_phys, &props2);
    const bool quad = (sg.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) && (sg.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT);
    printf("subgroups: size %u, quad operations in compute %d\n", sg.subgroupSize, quad);
    if (!quad) {
        fprintf(stderr, "this device cannot run the library: it lacks subgroup quad operations in compute shaders\n");
        return 2;
    }

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &nq, NULL);
    VkQueueFamilyProperties qf[16];
    nq = nq > 16 ? 16 : nq;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &nq, qf);
    uint32_t family = 0;
    while (family < nq && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    CHECK_VK(vkCreateDevice(g_phys, &dci, NULL, &g_dev));
    VkQueue queue;
    vkGetDeviceQueue(g_dev, family, 0, &queue);

    // ---- the library: versions on offer, the 3.1 one picked, render size
    FxConfigureDebug dbg = {{FX_CONFIGURE_GLOBALDEBUG}, 0, on_message, FX_DEBUG_ERRORS_WARNINGS};
    fxConfigure(NULL, &dbg.header);
    FxVkDevice vkdev = {g_dev, g_phys, vkGetDeviceProcAddr};
    uint64_t count = 8, ids[8];
    const char *names[8];
    FxQueryVersions qv = {{FX_QUERY_GET_VERSIONS}, FX_CREATE_UPSCALE, &vkdev, &count, ids, names};
    CHECK_FX(fxQuery(NULL, &qv.header));
    printf("upscaler versions: %llu\n", (unsigned long long)count);
    uint64_t fsr3 = 0;
    for (uint64_t i = 0; i < count && i < 8; i++) {
        printf("  %#llx %s\n", (unsigned long long)ids[i], names[i]);
        if (!fsr3 && !strncmp(names[i], "3.1", 3)) fsr3 = ids[i];
    }
    if (!fsr3) { fprintf(stderr, "the library offers no FSR 3.1 on this device\n"); return 1; }

    FxCreateBackendVk backend = {{FX_CREATE_BACKEND_VK}, vkdev};
    const uint32_t DW = CHECK_W, DH = CHECK_H;
    uint32_t RW = 0, RH = 0;
    FxQueryRenderSize qr = {{FX_QUERY_RENDER_SIZE, &backend.header}, DW, DH, FX_QUALITY_MODE_QUALITY, &RW, &RH};
    CHECK_FX(fxQuery(NULL, &qr.header));
    int32_t phases = 0;
    FxQueryPhaseCount qp = {{FX_QUERY_PHASE_COUNT, &backend.header}, RW, DW, &phases};
    CHECK_FX(fxQuery(NULL, &qp.header));
    printf("Quality: render %ux%u -> display %ux%u, %d jitter phases\n", RW, RH, DW, DH, phases);

    // ---- images: colour (uploaded per frame), depth 0.5, motion vectors (uploaded per frame), reactive 0, exposure 1,
    // output at display size
    const VkImageUsageFlags in_usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Image color = make_image(VK_FORMAT_R16G16B16A16_SFLOAT, RW, RH, in_usage);
    Image depth = make_image(VK_FORMAT_D32_SFLOAT, RW, RH, in_usage);
    Image motion = make_image(VK_FORMAT_R16G16_SFLOAT, RW, RH, in_usage);
    Image reactive = make_image(VK_FORMAT_R8_UNORM, RW, RH, in_usage);
    Image exposure = make_image(VK_FORMAT_R32_SFLOAT, 1, 1, in_usage);
    Image output = make_image(VK_FORMAT_R16G16B16A16_SFLOAT, DW, DH,
                              VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Image *images[] = {&color, &depth, &motion, &reactive, &exposure, &output};

    // staging: colour upload | motion upload, and the output readback over the same memory
    const VkDeviceSize color_bytes = (VkDeviceSize)RW * RH * 8, motion_bytes = (VkDeviceSize)RW * RH * 4;
    VkDeviceSize staging_size = color_bytes + motion_bytes;
    if (staging_size < (VkDeviceSize)DW * DH * 8) staging_size = (VkDeviceSize)DW * DH * 8;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = staging_size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer staging;
    CHECK_VK(vkCreateBuffer(g_dev, &bci, NULL, &staging));
    VkMemoryRequirements breq;
    vkGetBufferMemoryRequirements(g_dev, staging, &breq);
    VkMemoryAllocateInfo bai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = breq.size,
        .memoryTypeIndex = memory_type(breq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory staging_mem;
    CHECK_VK(vkAllocateMemory(g_dev, &bai, NULL, &staging_mem));
    CHECK_VK(vkBindBufferMemory(g_dev, staging, staging_mem, 0));
    uint8_t *host;
    CHECK_VK(vkMapMemory(g_dev, staging_mem, 0, VK_WHOLE_SIZE, 0, (void **)&host));

    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = family};
    VkCommandPool pool;
    CHECK_VK(vkCreateCommandPool(g_dev, &cpci, NULL, &pool));
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    CHECK_VK(vkAllocateCommandBuffers(g_dev, &cbai, &cb));
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK_VK(vkCreateFence(g_dev, &fci, NULL, &fence));
    VkQueryPoolCreateInfo qpci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2};
    VkQueryPool stamps;
    CHECK_VK(vkCreateQueryPool(g_dev, &qpci, NULL, &stamps));
    const VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    const VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
#define RUN(...) do { CHECK_VK(vkBeginCommandBuffer(cb, &begin)); __VA_ARGS__; CHECK_VK(vkEndCommandBuffer(cb)); \
        CHECK_VK(vkQueueSubmit(queue, 1, &submit, fence)); CHECK_VK(vkWaitForFences(g_dev, 1, &fence, VK_TRUE, UINT64_MAX)); \
        CHECK_VK(vkResetFences(g_dev, 1, &fence)); } while (0)

    const VkImageLayout DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RO = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    RUN({
        for (int i = 0; i < 5; i++) barrier(cb, images[i], VK_IMAGE_LAYOUT_UNDEFINED, DST);
        barrier(cb, &output, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        VkClearDepthStencilValue half = {0.5f, 0};
        VkImageSubresourceRange dr = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}, cr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cb, depth.image, DST, &half, 1, &dr);
        VkClearColorValue zero = {{0}}, one = {{1, 1, 1, 1}};
        vkCmdClearColorImage(cb, reactive.image, DST, &zero, 1, &cr);
        vkCmdClearColorImage(cb, exposure.image, DST, &one, 1, &cr);
        vkCmdClearColorImage(cb, output.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &cr);
        barrier(cb, &depth, DST, RO);
        barrier(cb, &reactive, DST, RO);
        barrier(cb, &exposure, DST, RO);
        barrier(cb, &color, DST, RO);
        barrier(cb, &motion, DST, RO);
    });

    const float PAN = 0.37f / DW;
    const Sequence seqs[] = {{"still", 0, false, 1, 1, 0, 0.01f, .finite = true}, {"still, stripes", 0, true, 1, 1, 0, 0.025f},
                             {"pan", PAN, false, 1, 1, 0, 0.01f}, {"pan, stripes", PAN, true, 1, 1, 0, 0.05f},
                             {"pan, stripes, zero motion vectors", PAN, true, 0, 1, 0, 0},
                             {"still, stripes, dimmed", 0, true, 1, 0.4f, 0, 0.05f},
                             {"still, sharpened", 0, false, 1, 1, 0.5f, 0.01f}};
    const int FRAMES = 32;
    bool ok = true;
    double err[sizeof seqs / sizeof seqs[0]] = {0};
    for (size_t s = 0; s < sizeof seqs / sizeof seqs[0]; s++) {
        const Sequence *q = &seqs[s];
        FxOverrideVersion ov = {{FX_OVERRIDE_VERSION}, fsr3};
        FxCreateUpscaleVersion uv = {{FX_CREATE_UPSCALE_VERSION, &ov.header}, FX_UPSCALER_VERSION};
        backend.header.next = &uv.header;
        const uint32_t flags = FX_ENABLE_NON_LINEAR_COLORSPACE | FX_ENABLE_DEBUG_CHECKING |
                               (q->finite ? 0 : FX_ENABLE_DEPTH_INFINITE);
        FxCreateUpscale cu = {{FX_CREATE_UPSCALE, &backend.header}, flags, {RW, RH}, {DW, DH}, on_message};
        void *ctx = NULL;
        CHECK_FX(fxCreate(&ctx, &cu.header, NULL));
        backend.header.next = NULL;
        if (s == 0) {
            FxQueryProviderVersion pv = {{FX_QUERY_GET_PROVIDER_VERSION}};
            CHECK_FX(fxQuery(&ctx, &pv.header));
            printf("provider: %#llx %s\n", (unsigned long long)pv.versionId, pv.versionName ? pv.versionName : "(none)");
        }

        double fastest = 1e9;   // ms of GPU time: the fastest dispatch, the figure clock changes disturb least
        for (int f = 0; f < FRAMES; f++) {
            float jx = 0, jy = 0;
            FxQueryJitter qj = {{FX_QUERY_JITTER}, f % phases, phases, &jx, &jy};
            CHECK_FX(fxQuery(&ctx, &qj.header));
            // colour: the scene at frame f, render pixel p showing the scene at p + 0.5 - jitter (FSR's convention)
            const float shift = q->pan * f;
            _Float16 *c16 = (_Float16 *)host, *m16 = (_Float16 *)(host + color_bytes);
            for (uint32_t y = 0; y < RH; y++)
                for (uint32_t x = 0; x < RW; x++) {
                    float c[3];
                    scene((x + 0.5f - jx) / RW - shift, (y + 0.5f - jy) / RH, q->detail, c);
                    if (f == FRAMES - 1) c[0] *= q->dim, c[1] *= q->dim, c[2] *= q->dim;
                    _Float16 *p = c16 + ((size_t)y * RW + x) * 4;
                    p[0] = (_Float16)c[0], p[1] = (_Float16)c[1], p[2] = (_Float16)c[2], p[3] = (_Float16)1;
                    // motion: where this point of the image was last frame, minus where it is, in UV
                    m16[((size_t)y * RW + x) * 2] = (_Float16)(-q->pan * q->mv);
                    m16[((size_t)y * RW + x) * 2 + 1] = (_Float16)0;
                }
            FxDispatchUpscale d = {{FX_DISPATCH_UPSCALE}, cb,
                fx_image(&color, FX_FORMAT_RGBA16F, FX_STATE_COMPUTE_READ), fx_image(&depth, FX_FORMAT_R32F, FX_STATE_COMPUTE_READ),
                fx_image(&motion, FX_FORMAT_RG16F, FX_STATE_COMPUTE_READ), fx_image(&exposure, FX_FORMAT_R32F, FX_STATE_COMPUTE_READ),
                fx_image(&reactive, FX_FORMAT_R8_UNORM, FX_STATE_COMPUTE_READ), {0},
                fx_image(&output, FX_FORMAT_RGBA16F, FX_STATE_UNORDERED_ACCESS),
                {jx, jy}, {(float)RW, (float)RH}, {RW, RH}, {DW, DH},
                q->sharpness > 0, q->sharpness, 16.6f, 1.0f, f == 0, 0.1f, q->finite ? 1000.0f : 1e7f, 1.0f, 1.0f,
                FX_DISPATCH_NON_LINEAR_COLOR_SRGB};
            RUN({
                barrier(cb, &color, RO, DST);
                barrier(cb, &motion, RO, DST);
                VkBufferImageCopy bc = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {RW, RH, 1}};
                vkCmdCopyBufferToImage(cb, staging, color.image, DST, 1, &bc);
                VkBufferImageCopy bm = {.bufferOffset = color_bytes, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                    .imageExtent = {RW, RH, 1}};
                vkCmdCopyBufferToImage(cb, staging, motion.image, DST, 1, &bm);
                barrier(cb, &color, DST, RO);
                barrier(cb, &motion, DST, RO);
                vkCmdResetQueryPool(cb, stamps, 0, 2);
                vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, stamps, 0);
                CHECK_FX(fxDispatch(&ctx, &d.header));
                vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, stamps, 1);
            });
            uint64_t t[2];
            CHECK_VK(vkGetQueryPoolResults(g_dev, stamps, 0, 2, sizeof t, t, sizeof t[0],
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
            const double ms = (double)(t[1] - t[0]) * props.limits.timestampPeriod * 1e-6;
            if (ms < fastest) fastest = ms;
        }

        // ---- readback and comparison with the scene of the last frame sampled at display size
        RUN({
            barrier(cb, &output, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy bic = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {DW, DH, 1}};
            vkCmdCopyImageToBuffer(cb, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1, &bic);
            barrier(cb, &output, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        });
        const float shift = q->pan * (FRAMES - 1);
        const _Float16 *out = (const _Float16 *)host;
        double sum_err = 0, max_err = 0;
        size_t bad = 0;
        for (uint32_t y = 0; y < DH; y++)
            for (uint32_t x = 0; x < DW; x++) {
                float want[3];
                scene((x + 0.5f) / DW - shift, (y + 0.5f) / DH, q->detail, want);
                for (int c = 0; c < 3; c++) {
                    want[c] *= q->dim;
                    float v = (float)out[((size_t)y * DW + x) * 4 + c];
                    if (!isfinite(v)) { bad++; continue; }
                    double e = fabs(v - want[c]);
                    sum_err += e;
                    if (e > max_err) max_err = e;
                }
            }
        const double mean_err = sum_err / (3.0 * DW * DH);
        err[s] = mean_err;
        const bool pass = bad == 0 && (!q->bound || (mean_err < q->bound && (q->detail || max_err < 0.15)));
        printf("%s: mean abs error %.5f, max %.4f, non-finite %zu, GPU %.3f ms: %s\n", q->name, mean_err, max_err, bad,
               fastest, pass ? "ok" : "BAD");
        ok &= pass;
        if (argc > 2 && s == 3) {
            FILE *fp = fopen(argv[2], "wb");
            if (fp) {
                fprintf(fp, "P6 %u %u 255\n", DW, DH);
                for (size_t i = 0; i < (size_t)DW * DH; i++)
                    for (int c = 0; c < 3; c++) {
                        float v = (float)out[i * 4 + c];
                        fputc(v <= 0 || !isfinite(v) ? 0 : v >= 1 ? 255 : (int)(v * 255 + 0.5f), fp);
                    }
                fclose(fp);
            }
        }
        CHECK_VK(vkDeviceWaitIdle(g_dev));
        CHECK_FX(fxDestroy(&ctx, NULL));
    }

    vkDestroyQueryPool(g_dev, stamps, NULL);
    vkDestroyFence(g_dev, fence, NULL);
    vkDestroyCommandPool(g_dev, pool, NULL);
    vkUnmapMemory(g_dev, staging_mem);
    vkDestroyBuffer(g_dev, staging, NULL);
    vkFreeMemory(g_dev, staging_mem, NULL);
    for (int i = 0; i < 6; i++) vkDestroyImage(g_dev, images[i]->image, NULL), vkFreeMemory(g_dev, images[i]->memory, NULL);
    vkDestroyDevice(g_dev, NULL);
    vkDestroyInstance(inst, NULL);
    // the motion check: reprojecting with the right vectors keeps the stripes, zero vectors lose them
    const bool motion_ok = err[3] < 0.85 * err[4];
    printf("motion vectors: error with right ones %.5f, with zero ones %.5f (ratio %.2f, want < 0.85): %s\n", err[3], err[4],
           err[3] / err[4], motion_ok ? "ok" : "BAD");
    ok &= motion_ok;
    printf("library messages: %d errors, %d warnings: %s\n", g_errors, g_warnings, g_errors ? "BAD" : "ok");
    ok &= !g_errors;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
