// Multithreaded concurrency test for runtime/vk_pipeline.c on offscreen Mesa Lavapipe.
// Exercises vk_pipeline_graphics_async(), pipe_worker pool, lock-free acquire loads of info->pipeline,
// vk_pipeline_compute(), concurrent vk_pipeline_stats() / vk_pipeline_save(), and vk_pipeline_shutdown().
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "cfg.h"
#include "gfx.h"
#include "host.h"
#include "platform/platform.h"
#include "tex.h"
#include "vk.h"

void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_mods_shutdown(void) {}
_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

uint64_t perf_begin(void) { return 0; }
void perf_end(int kind, uint64_t t0) { (void)kind, (void)t0; }
void perf_count(int kind) { (void)kind; }

static char g_cache_path[1024];
const char *cfg_get(const char *name) {
    if (!strcmp(name, "XCX_PIPELINE_CACHE")) return g_cache_path;
    if (!strcmp(name, "XCX_DESC_TEMPLATE")) return "0";
    if (!strcmp(name, "XCX_PIPE_PREBUILD")) return "0";
    return NULL;
}
const char *cfg_value(const char *name) {
    if (!strcmp(name, "XCX_PIPE_WAIT")) return "workers";
    const char *v = cfg_get(name);
    return v ? v : "";
}
int cfg_bool(const char *name) { (void)name; return 0; }

VkCaps vk_caps = {.float64 = 1, .sg_size = 32, .gpl = 0};
static VkCtx g_ctx;
VkCtx *vk_ctx(void) { return &g_ctx; }
int vk_init(void) { return g_ctx.device != VK_NULL_HANDLE; }

// Tiny synthetic GfxShader stand-in holding valid SPIR-V 1.3 modules.
struct GfxShader {
    int stage;
    uint8_t key[32];
    const uint32_t *spirv;
    uint64_t words;
    uint32_t out_mask;
    GfxShaderIo out[32];
    uint32_t local[3];
};

// Minimal valid SPIR-V 1.3 VS: gl_Position = vec4(0, 0, 0, 1);
static const uint32_t g_vs_spv[] = {
    0x07230203, 0x00010300, 0, 12, 0,
    (2u << 16) | 17, 1,                                         // OpCapability Shader
    (3u << 16) | 14, 0, 1,                                      // OpMemoryModel Logical GLSL450
    (6u << 16) | 15, 0, 4, 0x6e69616d, 0, 10,                   // OpEntryPoint Vertex %4 "main" %10
    (4u << 16) | 71, 10, 11, 0,                                 // OpDecorate %10 BuiltIn Position
    (2u << 16) | 19, 1,                                         // %1 = OpTypeVoid
    (3u << 16) | 33, 2, 1,                                      // %2 = OpTypeFunction %1
    (3u << 16) | 22, 5, 32,                                     // %5 = OpTypeFloat 32
    (4u << 16) | 23, 6, 5, 4,                                   // %6 = OpTypeVector %5 4
    (4u << 16) | 32, 7, 3, 6,                                   // %7 = OpTypePointer Output %6
    (4u << 16) | 43, 5, 8, 0x00000000,                          // %8 = 0.0f
    (4u << 16) | 43, 5, 9, 0x3f800000,                          // %9 = 1.0f
    (4u << 16) | 59, 7, 10, 3,                                  // %10 = OpVariable Output
    (7u << 16) | 44, 6, 11, 8, 8, 8, 9,                         // %11 = vec4(0,0,0,1)
    (5u << 16) | 54, 1, 4, 0, 2,                                // %4 = OpFunction
    (2u << 16) | 248, 3,                                        // OpLabel %3
    (3u << 16) | 62, 10, 11,                                    // OpStore %10 %11
    (1u << 16) | 253,                                           // OpReturn
    (1u << 16) | 56,                                            // OpFunctionEnd
};

// Minimal valid SPIR-V 1.3 FS: layout(location=0) out vec4 c; c = vec4(1, 0, 0, 1);
static const uint32_t g_fs_spv[] = {
    0x07230203, 0x00010300, 0, 12, 0,
    (2u << 16) | 17, 1,
    (3u << 16) | 14, 0, 1,
    (6u << 16) | 15, 4, 4, 0x6e69616d, 0, 10,                   // OpEntryPoint Fragment %4 "main" %10
    (3u << 16) | 16, 4, 7,                                      // OpExecutionMode %4 OriginUpperLeft
    (4u << 16) | 71, 10, 30, 0,                                 // OpDecorate %10 Location 0
    (2u << 16) | 19, 1,
    (3u << 16) | 33, 2, 1,
    (3u << 16) | 22, 5, 32,
    (4u << 16) | 23, 6, 5, 4,
    (4u << 16) | 32, 7, 3, 6,
    (4u << 16) | 43, 5, 8, 0x00000000,
    (4u << 16) | 43, 5, 9, 0x3f800000,
    (4u << 16) | 59, 7, 10, 3,
    (7u << 16) | 44, 6, 11, 9, 8, 8, 9,
    (5u << 16) | 54, 1, 4, 0, 2,
    (2u << 16) | 248, 3,
    (3u << 16) | 62, 10, 11,
    (1u << 16) | 253,
    (1u << 16) | 56,
};

// Minimal valid SPIR-V 1.3 CS: local_size = (1,1,1), empty main().
static const uint32_t g_cs_spv[] = {
    0x07230203, 0x00010300, 0, 5, 0,
    (2u << 16) | 17, 1,
    (3u << 16) | 14, 0, 1,
    (5u << 16) | 15, 5, 4, 0x6e69616d, 0,                       // OpEntryPoint GLCompute %4 "main"
    (6u << 16) | 16, 4, 17, 1, 1, 1,                            // OpExecutionMode %4 LocalSize 1 1 1
    (2u << 16) | 19, 1,
    (3u << 16) | 33, 2, 1,
    (5u << 16) | 54, 1, 4, 0, 2,
    (2u << 16) | 248, 3,
    (1u << 16) | 253,
    (1u << 16) | 56,
};

static GfxShader g_vs = {.stage = GFX_STAGE_VS, .key = {1}, .spirv = g_vs_spv,
                         .words = sizeof g_vs_spv / 4};
static GfxShader g_fs = {.stage = GFX_STAGE_FS, .key = {2}, .spirv = g_fs_spv,
                         .words = sizeof g_fs_spv / 4, .out_mask = 1,
                         .out = {{.type = GFX_TYPE_FLOAT, .comps = 4}}};
static GfxShader g_fs2 = {.stage = GFX_STAGE_FS, .key = {3}, .spirv = g_fs_spv,
                          .words = sizeof g_fs_spv / 4, .out_mask = 1,
                          .out = {{.type = GFX_TYPE_FLOAT, .comps = 4}}};
static GfxShader g_cs = {.stage = GFX_STAGE_CS, .key = {4}, .spirv = g_cs_spv,
                         .words = sizeof g_cs_spv / 4, .local = {1, 1, 1}};

const uint8_t *gfx_shader_key(const GfxShader *s) { return s->key; }
const uint8_t *gfx_shader_input_id(const GfxShader *s) { return s->key; }
const uint32_t *gfx_shader_spirv(const GfxShader *s, uint64_t *words) { *words = s->words; return s->spirv; }
int gfx_shader_stage(const GfxShader *s) { return s->stage; }
int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **res) {
    (void)s, (void)kind;
    *res = NULL;
    return 0;
}
uint32_t gfx_shader_inputs(const GfxShader *s, GfxShaderIo io[32]) {
    (void)s;
    if (io) memset(io, 0, 32 * sizeof *io);
    return 0;
}
uint32_t gfx_shader_outputs(const GfxShader *s, GfxShaderIo io[32]) {
    if (io) memcpy(io, s->out, 32 * sizeof *io);
    return s->out_mask;
}
void gfx_shader_local_size(const GfxShader *s, uint32_t local[3]) { memcpy(local, s->local, sizeof s->local); }
void gfx_shader_record_flush(int force) { (void)force; }
void gfx_shader_record_at(const char *keys_path) { (void)keys_path; }
int tex_vk_format(int nvn_format, TexVkFormat *out) {
    memset(out, 0, sizeof *out);
    switch (nvn_format) {
    case NVN_FORMAT_RGBA8: out->vk = VK_FORMAT_R8G8B8A8_UNORM; break;
    case NVN_FORMAT_BGRA8: out->vk = VK_FORMAT_B8G8R8A8_UNORM; break;
    case NVN_FORMAT_RGBA16F: out->vk = VK_FORMAT_R16G16B16A16_SFLOAT; break;
    case NVN_FORMAT_RGBA8_SRGB: out->vk = VK_FORMAT_R8G8B8A8_SRGB; break;
    case NVN_FORMAT_DEPTH32F: out->vk = VK_FORMAT_D32_SFLOAT; out->depth = 1; break;
    default: return 0;
    }
    out->ideal = out->vk;
    return 1;
}
size_t gfx_shader_warm_list(GfxWarmEnt **out) { *out = NULL; return 0; }
const GfxShader *gfx_shader_load_private(const uint8_t iid[32], int *owned) { (void)iid; *owned = 0; return NULL; }
void gfx_shader_release_private(const GfxShader *s) { (void)s; }
void gfx_shader_prewarm(const uint8_t (*iids)[32], size_t n, const GfxShader **out, int threads, int procs) {
    (void)iids, (void)n, (void)out, (void)threads, (void)procs;
}
const GfxShader *gfx_shader_load_input(const uint8_t iid[32], int xlate) { (void)iid, (void)xlate; return NULL; }

#define N_VARIANTS 24
static VkPipeState g_variants[N_VARIANTS];
static volatile int32_t g_stop_save;
static uint64_t g_save_calls;
static volatile uint64_t g_active_saves;
static uint64_t g_direct_reads;
static uint64_t g_lockfree_reads;

static void init_variants(void) {
    static const int32_t fmts[4] = {NVN_FORMAT_RGBA8, NVN_FORMAT_BGRA8, NVN_FORMAT_RGBA16F, NVN_FORMAT_RGBA8_SRGB};
    static const uint8_t prims[3] = {NVN_DRAW_PRIMITIVE_POINTS, NVN_DRAW_PRIMITIVE_LINES,
                                     NVN_DRAW_PRIMITIVE_TRIANGLES};
    for (int i = 0; i < N_VARIANTS; i++) {
        vk_pipe_state_defaults(&g_variants[i]);
        g_variants[i].vs = &g_vs;
        g_variants[i].fs = (i & 1) ? &g_fs2 : &g_fs;
        g_variants[i].color_fmt[0] = fmts[i & 3];
        g_variants[i].prim = prims[(i / 4) % 3];
        g_variants[i].color.blend_en = (i & 8) ? 1 : 0;
        g_variants[i].depth_fmt = (i >= 12) ? NVN_FORMAT_DEPTH32F : 0;
        g_variants[i].ds.dt = (i >= 12) ? 1 : 0;
        g_variants[i].poly.cull = (i % 3);
    }
}

static void draw_fn(void *arg) {
    int tid = (int)(intptr_t)arg;
    uint64_t direct_reads = 0, lockfree_reads = 0;
    const VkPipeInfo *infos[N_VARIANTS] = {0};

    // First pass: mix wait_ms=0 and wait_ms=50 to exercise async queue, skipping, and waiting.
    for (int i = 0; i < N_VARIANTS; i++) {
        int idx = (i + tid * 7) % N_VARIANTS;
        int pending = 0;
        const VkPipeInfo *info = NULL;
        VkPipeline p = vk_pipeline_graphics_async(&g_variants[idx], &info, &pending, (i & 1) ? 50 : 0);
        if (info) infos[idx] = info;
        if (p) direct_reads++;
    }
    // Wait for every variant to become ready and exercise lock-free acquire loads on info->pipeline.
    for (int i = 0; i < N_VARIANTS; i++) {
        int idx = (i + tid * 5) % N_VARIANTS;
        int ready = 0;
        for (int attempt = 0; attempt < 200; attempt++) {
            const VkPipeInfo *info = infos[idx];
            if (info && __atomic_load_n(&info->pipeline, __ATOMIC_ACQUIRE) != VK_NULL_HANDLE) {
                lockfree_reads++;
                ready = 1;
                break;
            }
            int pending = 0;
            VkPipeline p = vk_pipeline_graphics_async(&g_variants[idx], &info, &pending, 100);
            if (info) infos[idx] = info;
            if (p != VK_NULL_HANDLE) {
                direct_reads++;
                if (infos[idx] && __atomic_load_n(&infos[idx]->pipeline, __ATOMIC_ACQUIRE) != VK_NULL_HANDLE) {
                    lockfree_reads++;
                    ready = 1;
                    break;
                }
            }
            plat_sleep_ms(2);
        }
        if (!ready || !infos[idx] || __atomic_load_n(&infos[idx]->pipeline, __ATOMIC_ACQUIRE) == VK_NULL_HANDLE) {
            fprintf(stderr, "FAIL: tid=%d variant=%d did not become ready after 200 attempts (info=%p)\n",
                    tid, idx, (const void *)infos[idx]);
            exit(1);
        }
    }
    if (tid == 0) {
        // Ensure save_fn() executes vk_pipeline_save() at least once while pipelines are live and before shutdown.
        uint64_t deadline = plat_now_ns() + 2000000000ull;
        while (!__atomic_load_n(&g_active_saves, __ATOMIC_ACQUIRE) && plat_now_ns() < deadline)
            plat_sleep_ms(1);
    }
    // Repeated lock-free acquire reads across all variants + compute pipeline lookup.
    for (int r = 0; r < 64; r++) {
        for (int i = 0; i < N_VARIANTS; i++) {
            if (!infos[i] || __atomic_load_n(&infos[i]->pipeline, __ATOMIC_ACQUIRE) == VK_NULL_HANDLE) {
                fprintf(stderr, "FAIL: tid=%d variant=%d missing info or null pipeline during lock-free read\n",
                        tid, i);
                exit(1);
            }
            lockfree_reads++;
        }
    }
    if (tid == 0) {
        const VkPipeInfo *cinfo = NULL;
        if (vk_pipeline_compute(&g_cs, &cinfo) == VK_NULL_HANDLE) {
            fprintf(stderr, "FAIL: vk_pipeline_compute returned VK_NULL_HANDLE\n");
            exit(1);
        }
    }
    __atomic_fetch_add(&g_direct_reads, direct_reads, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_lockfree_reads, lockfree_reads, __ATOMIC_RELAXED);
}

static void save_fn(void *arg) {
    (void)arg;
    uint64_t saves = 0;
    while (!__atomic_load_n(&g_stop_save, __ATOMIC_ACQUIRE)) {
        VkPipeStats st;
        vk_pipeline_stats(&st);
        vk_pipeline_save();
        saves++;
        if (st.graphics > 0) __atomic_fetch_add(&g_active_saves, 1, __ATOMIC_RELEASE);
        plat_sleep_ms(1);
    }
    __atomic_fetch_add(&g_save_calls, saves, __ATOMIC_RELAXED);
}

static long file_size(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long sz = ftell(f);
    fclose(f);
    return sz;
}

static int init_lavapipe(void) {
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = "vk_pipeline_mt_check",
                             .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (vkCreateInstance(&ici, NULL, &g_ctx.instance) != VK_SUCCESS) {
        fprintf(stderr, "SKIP: Lavapipe unavailable (vkCreateInstance failed)\n");
        return 77;
    }
    uint32_t np = 0;
    if (vkEnumeratePhysicalDevices(g_ctx.instance, &np, NULL) != VK_SUCCESS || !np) {
        fprintf(stderr, "SKIP: Lavapipe unavailable (no physical devices)\n");
        vkDestroyInstance(g_ctx.instance, NULL);
        return 77;
    }
    VkPhysicalDevice *pds = calloc(np, sizeof *pds);
    vkEnumeratePhysicalDevices(g_ctx.instance, &np, pds);
    for (uint32_t i = 0; i < np; i++) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(pds[i], &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || strstr(props.deviceName, "llvmpipe")) {
            g_ctx.phys = pds[i];
            g_ctx.props = props;
            break;
        }
    }
    free(pds);
    if (!g_ctx.phys) {
        fprintf(stderr, "SKIP: Lavapipe unavailable\n");
        vkDestroyInstance(g_ctx.instance, NULL);
        return 77;
    }
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_ctx.phys, &nq, NULL);
    VkQueueFamilyProperties *qf = calloc(nq, sizeof *qf);
    vkGetPhysicalDeviceQueueFamilyProperties(g_ctx.phys, &nq, qf);
    uint32_t fam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { fam = i; break; }
    }
    free(qf);
    if (fam == UINT32_MAX) {
        fprintf(stderr, "FAIL: no graphics queue family\n");
        return 1;
    }
    const char *exts[] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
    VkPhysicalDeviceVulkan13Features v13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .dynamicRendering = VK_TRUE,
                                            .synchronization2 = VK_TRUE};
    VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .pNext = &v13,
                                            .timelineSemaphore = VK_TRUE};
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = fam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .pNext = &v12,
                              .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = exts};
    if (vkCreateDevice(g_ctx.phys, &dci, NULL, &g_ctx.device) != VK_SUCCESS) {
        fprintf(stderr, "FAIL: vkCreateDevice failed on Lavapipe\n");
        return 1;
    }
    g_ctx.gfx_family = fam;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: vk_pipeline_mt_check <cache-path>\n");
        return 1;
    }
    snprintf(g_cache_path, sizeof g_cache_path, "%s", argv[1]);
    int rc = init_lavapipe();
    if (rc) return rc;

    init_variants();
    vk_pipeline_async_enable();

    PlatThread *sv = plat_thread_new(save_fn, NULL, "pipe_save");
    PlatThread *d0 = plat_thread_new(draw_fn, (void *)(intptr_t)0, "pipe_draw0");
    PlatThread *d1 = plat_thread_new(draw_fn, (void *)(intptr_t)1, "pipe_draw1");
    PlatThread *d2 = plat_thread_new(draw_fn, (void *)(intptr_t)2, "pipe_draw2");

    plat_thread_join(d0);
    plat_thread_join(d1);
    plat_thread_join(d2);
    __atomic_store_n(&g_stop_save, 1, __ATOMIC_RELEASE);
    plat_thread_join(sv);

    // Verify concurrent save_fn() wrote a non-empty pipeline cache BEFORE vk_pipeline_shutdown() saves synchronously.
    uint64_t active_saves = __atomic_load_n(&g_active_saves, __ATOMIC_ACQUIRE);
    long pre_shutdown_cache = file_size(g_cache_path);
    if (active_saves == 0 || pre_shutdown_cache <= 0) {
        fprintf(stderr, "FAIL: concurrent save did not write pipeline cache before shutdown (active_saves=%llu size=%ld)\n",
                (unsigned long long)active_saves, pre_shutdown_cache);
        vk_pipeline_shutdown();
        vkDestroyDevice(g_ctx.device, NULL);
        vkDestroyInstance(g_ctx.instance, NULL);
        return 1;
    }

    // Confirm every variant has a non-null pipeline after workers drain at shutdown.
    VkPipeStats st;
    vk_pipeline_stats(&st);
    vk_pipeline_shutdown();
    vkDestroyDevice(g_ctx.device, NULL);
    vkDestroyInstance(g_ctx.instance, NULL);

    uint64_t direct_reads = __atomic_load_n(&g_direct_reads, __ATOMIC_RELAXED);
    uint64_t lockfree_reads = __atomic_load_n(&g_lockfree_reads, __ATOMIC_RELAXED);
    uint64_t min_lockfree = (uint64_t)3 * 64 * N_VARIANTS;
    uint64_t saves = __atomic_load_n(&g_save_calls, __ATOMIC_RELAXED);
    if (st.graphics < N_VARIANTS || st.async_built == 0 || st.hits == 0 || st.compute < 1 || st.failures != 0 ||
        direct_reads == 0 || lockfree_reads < min_lockfree || saves == 0 || !plat_file_exists(g_cache_path)) {
        fprintf(stderr,
                "FAIL: graphics=%llu async_built=%llu hits=%llu compute=%llu failures=%llu direct=%llu lockfree=%llu saves=%llu active_saves=%llu cache=%ld\n",
                (unsigned long long)st.graphics, (unsigned long long)st.async_built, (unsigned long long)st.hits,
                (unsigned long long)st.compute, (unsigned long long)st.failures, (unsigned long long)direct_reads,
                (unsigned long long)lockfree_reads, (unsigned long long)saves, (unsigned long long)active_saves,
                pre_shutdown_cache);
        return 1;
    }
    printf("ok vk_pipeline_mt: graphics=%llu async_built=%llu hits=%llu compute=%llu direct=%llu lockfree=%llu saves=%llu active_saves=%llu cache=%ld\n",
           (unsigned long long)st.graphics, (unsigned long long)st.async_built, (unsigned long long)st.hits,
           (unsigned long long)st.compute, (unsigned long long)direct_reads, (unsigned long long)lockfree_reads,
           (unsigned long long)saves, (unsigned long long)active_saves, pre_shutdown_cache);
    return 0;
}
