// The subset of AMD's FidelityFX C API that runtime/vk_ffx.c and tests/fsr{3,4}_lib_check.c use, declared anew from the
// FidelityFX SDK 2.4.0 headers (api/include/ffx_api.h, ffx_api_types.h, api/include/vk/ffx_api_vk.h,
// upscalers/include/ffx_upscale.h), Copyright (C) 2026 Advanced Micro Devices, Inc., MIT (THIRD_PARTY_NOTICES.md).
//
// No SDK header is compiled into the game: AMD's ffx_api.h needs C++ attributes and __declspec, and a few structures
// are all the game needs. tests/fsr4_lib_check.c, built with -DFSR4_CHECK_SDK_HEADERS against the SDK, compares every
// structure (size and field offsets) and every constant here with AMD's; run it after an SDK update.
//
// Every descriptor starts with a header whose type names it; pNext chains the optional ones. The library's functions
// are loaded at run time (Pfn* below); a nonzero return is one of AMD's ffxReturnCode_t values.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include <vulkan/vulkan.h>

typedef struct FxHeader { uint64_t type; struct FxHeader *next; } FxHeader;
typedef void (*FxMessage)(uint32_t type, const wchar_t *message);   // type 0 error, 1 warning; UTF-16 on Windows
typedef struct { uint32_t width, height; } FxDim;
typedef struct { float x, y; } FxFloat2;
typedef struct { uint32_t type, format, width, height, depth, mipCount, flags, usage; } FxResourceDesc;
typedef struct { void *resource; FxResourceDesc desc; uint32_t state; } FxResource;   // resource: the VkImage
typedef struct { VkDevice device; VkPhysicalDevice phys; PFN_vkGetDeviceProcAddr gdpa; } FxVkDevice;   // VkDeviceContext
typedef struct { FxHeader header; FxVkDevice device; } FxCreateBackendVk;
typedef struct { FxHeader header; uint32_t flags; FxDim maxRenderSize, maxUpscaleSize; FxMessage message; } FxCreateUpscale;
typedef struct { FxHeader header; uint32_t version; } FxCreateUpscaleVersion;
typedef struct { FxHeader header; uint64_t versionId; } FxOverrideVersion;
typedef struct {
    FxHeader header;
    void *commandList;   // the VkCommandBuffer
    FxResource color, depth, motionVectors, exposure, reactive, transparencyAndComposition, output;
    FxFloat2 jitterOffset, motionVectorScale;
    FxDim renderSize, upscaleSize;
    bool enableSharpening;
    float sharpness, frameTimeDelta, preExposure;
    bool reset;
    float cameraNear, cameraFar, cameraFovAngleVertical, viewSpaceToMetersFactor;
    uint32_t flags;
} FxDispatchUpscale;   // 432 bytes
typedef struct {
    FxHeader header;
    uint64_t createDescType;
    void *device;   // FxVkDevice *: FSR 4 is listed only when the query names the device
    uint64_t *outputCount, *versionIds;
    const char **versionNames;
} FxQueryVersions;
typedef struct { FxHeader header; uint64_t versionId; const char *versionName; } FxQueryProviderVersion;
typedef struct {
    FxHeader header;
    uint32_t displayWidth, displayHeight, qualityMode;
    uint32_t *outRenderWidth, *outRenderHeight;
} FxQueryRenderSize;
typedef struct { FxHeader header; uint32_t renderWidth, displayWidth; int32_t *outPhaseCount; } FxQueryPhaseCount;
typedef struct { FxHeader header; int32_t index, phaseCount; float *outX, *outY; } FxQueryJitter;
typedef struct { FxHeader header; uint64_t effectId; FxMessage message; uint32_t debugLevel; } FxConfigureDebug;
_Static_assert(sizeof(FxResource) == 48 && sizeof(FxCreateUpscale) == 48 && sizeof(FxDispatchUpscale) == 432 &&
                   sizeof(FxQueryVersions) == 56 && sizeof(FxCreateBackendVk) == 40,
               "FidelityFX descriptor layouts (SDK 2.4.0)");

enum {
    FX_OK = 0,
    FX_QUERY_GET_VERSIONS = 4, FX_OVERRIDE_VERSION = 5, FX_QUERY_GET_PROVIDER_VERSION = 6, FX_CONFIGURE_GLOBALDEBUG = 7,
    // SDK 2.x's Vulkan backend descriptor; the SDK 1.x type 3 is accepted only by the FSR 3.1.4 provider
    FX_CREATE_BACKEND_VK = 0x01000003,
    FX_EFFECT_UPSCALE = 0x10000, FX_CREATE_UPSCALE = 0x10000, FX_DISPATCH_UPSCALE = 0x10001,
    FX_QUERY_RENDER_SIZE = 0x10003, FX_QUERY_PHASE_COUNT = 0x10004, FX_QUERY_JITTER = 0x10005,
    FX_CREATE_UPSCALE_VERSION = 0x1000b,
    FX_UPSCALER_VERSION = (4 << 22) | (1 << 12) | 2,   // FFX_UPSCALER_VERSION of SDK 2.4.0: the API we were built for
    FX_QUALITY_MODE_QUALITY = 1,
    // create flags
    FX_ENABLE_DEPTH_INFINITE = 1 << 4, FX_ENABLE_DEBUG_CHECKING = 1 << 7, FX_ENABLE_NON_LINEAR_COLORSPACE = 1 << 8,
    FX_DISPATCH_NON_LINEAR_COLOR_SRGB = 1 << 1,   // dispatch flag
    // surface formats (FfxApiSurfaceFormat)
    FX_FORMAT_RGBA16F = 4, FX_FORMAT_RGBA8_UNORM = 10, FX_FORMAT_R11G11B10F = 16, FX_FORMAT_RGB10A2_UNORM = 17,
    FX_FORMAT_RG16F = 18, FX_FORMAT_R8_UNORM = 25, FX_FORMAT_R32F = 28,
    FX_TEXTURE2D = 2, FX_USAGE_READ_ONLY = 0, FX_USAGE_UAV = 2, FX_USAGE_DEPTHTARGET = 4,
    FX_STATE_UNORDERED_ACCESS = 2,   // the library's name for VK_IMAGE_LAYOUT_GENERAL
    FX_STATE_COMPUTE_READ = 4,       // VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
    FX_DEBUG_ERRORS_WARNINGS = 2, FX_DEBUG_VERBOSE = 0xfffffff,
};

typedef uint32_t (*PfnCreate)(void **ctx, FxHeader *desc, const void *alloc);
typedef uint32_t (*PfnDestroy)(void **ctx, const void *alloc);
typedef uint32_t (*PfnConfigure)(void **ctx, const FxHeader *desc);
typedef uint32_t (*PfnQuery)(void **ctx, FxHeader *desc);
typedef uint32_t (*PfnDispatch)(void **ctx, const FxHeader *desc);
