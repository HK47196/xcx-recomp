"""Build a Linux FSR 3.1 library from AMD's open FidelityFX SDK source.

AMD ships FSR 3.1 for Vulkan only inside its Windows DLL (amd_fidelityfx_upscaler_vk.dll, which the Windows build
loads through amd_fidelityfx_loader_vk.dll). On Linux there is no AMD library, but the SDK's open part holds the whole
FSR 3.1 upscaler: the C API front end (Kits/FidelityFX/api), the Vulkan backend (backend/vk), the FSR 3.1 provider
and its HLSL shaders (upscalers/fsr3). This script turns that into libffx_fsr3_vk.so, which exports the same
five functions as AMD's DLL (ffxCreateContext, ffxDestroyContext, ffxConfigure, ffxQuery, ffxDispatch), so a caller
uses it as it does AMD's.

What the open source lacks, and where it comes from here:
- The shader permutation headers (SPIR-V plus binding reflection per permutation) that AMD's closed shader tool makes:
  compile_shaders compiles every permutation of the ten FSR 3.1 passes and write_permutation_header writes headers in
  the layout ffx_fsr3upscaler_shaderblobs.cpp includes. glslangValidator is the one compiler, so a build does not
  depend on what else is on PATH, and it makes fp32 modules only: its HLSL front end rejects the SDK's 16-bit types.
  The 16-bit tables, which FSR picks where the GPU has shaderFloat16, point at the fp32 modules. That costs nothing
  measurable: with dxc's 16-bit modules a dispatch took 0.806 ms against 0.800 ms (medians, 3840x2160 output at
  Quality, RX 9070, RADV), with the same errors in tests/fsr3_lib_check.c. Of the passes the game runs only accumulate
  differs there, in 16-bit integer pixel coordinates.
- The provider list and the driver-provider class: tools/fsr3lib/provider_list.cpp, ffx_provider_external.h.
- Microsoft C runtime names: tools/fsr3lib/compat.h, force-included. miniz.h (never called): tools/fsr3lib/miniz.h.

The SDK is read, never changed: sources are copied under <out>/src, check_sources compares them with the pinned SDK
(SDK_COMMIT), and patch_sources edits the copies. <out> ends up with the library, AMD's license.md and BUILD-INFO.txt.

    python tools/fsr3lib/build.py --sdk <FidelityFX-SDK checkout> --out build/fsr3lib
        [--cxx clang++] [--target x86_64-linux-gnu --sysroot <dir> --fuse-ld lld] [--vulkan-include <dir>]
        [--jobs N]

Needs: clang++ (C++20) and glslangValidator (package glslang; glslang-tools on Debian and Ubuntu). spirv-val, when on
PATH, checks every module.
Check the result with tests/fsr3_lib_check.c.
"""

import argparse
import concurrent.futures
import hashlib
import itertools
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
from installer.fsr4up import tree_sha256  # noqa: E402

# The one SDK this builds from: tag v2.4.0 of https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK at this commit,
# and the tree_sha256 of the files copy_sources takes out of it. The hash holds for a clone and for GitHub's zip of the
# tag alike. To move to another SDK, change both, the version in docs/building.md and the row in THIRD_PARTY_NOTICES.md.
SDK_TAG = 'v2.4.0'
SDK_COMMIT = '7539ae8b6568ad29ed78a753404351daf3b5cca7'
SDK_TREE_SHA256 = 'acf0dc3b3ef8fbfb1b8c5224d23f0402b74b72cc4d543ec46e647e521a490179'
LIB_NAME = 'libffx_fsr3_vk.so'
EXPORTS = ('ffxConfigure', 'ffxCreateContext', 'ffxDestroyContext', 'ffxDispatch', 'ffxQuery')

# The ten FSR 3.1 passes (upscalers/fsr3/internal/shaders/ffx_fsr3upscaler_<pass>_pass.hlsl).
PASSES = ('accumulate', 'autogen_reactive', 'debug_view', 'luma_instability', 'luma_pyramid', 'prepare_inputs',
          'prepare_reactivity', 'rcas', 'shading_change', 'shading_change_pyramid')

# Permutation key bits, in the order ffx_fsr3upscaler_shaderblobs.cpp POPULATE_PERMUTATION_KEY fills them. Each is
# also the shader-side macro set to 0 or 1.
OPTIONS = ('FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE', 'FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT',
           'FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS',
           'FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS', 'FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH',
           'FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING')

# The key bit that selects the Lanczos LUT for history reprojection (FSR 3.1 sets it on GPUs whose subgroups run 32 to
# 64 wide, all of AMD's: ffx_fsr3upscaler.cpp createPipelineStates useLut) is compiled as the reference Lanczos instead.
# In this build the LUT path blurs the picture badly: tests/fsr3_lib_check.c's still stripes keep 55 % of their
# amplitude (mean error 0.040 against 0.013 with the reference) and the game's scene loses most of its detail (RX 9070,
# RADV). It is the path itself, not a tool or driver: dxc's shaders give the same error, and so does SwiftShader
# (0.039). The LUT itself is right: reading it with Load, the point sampler, or the linear sampler at texel centres
# gives 0.017; only the linear sampler's interpolation between texels, which the shader's SampleLevel(s_LinearClamp,
# ...) does, goes wrong, in R16_SNORM and R32_FLOAT alike, for a reason not found. The reference costs a few ALU
# instructions per tap and is what AMD's code runs everywhere else.
LUT_OPTION = OPTIONS[0]

# Descriptor binding numbers. The Vulkan backend (backend/vk/ffx_vk.cpp, CreatePipelineVK) puts every resource of a
# pass in one descriptor set at the binding the reflection names, and its static samplers at 320 + sampler index
# (SAMPLER_BINDING_SHIFT). HLSL registers t, u and b each count from 0, so they are moved apart.
SHIFT_T, SHIFT_U, SHIFT_B, SHIFT_S = 0, 100, 200, 320

# Variant suffixes of the permutation tables: (wave64, 16-bit). The Vulkan backend reports shader model 5.1
# (ffx_vk.cpp, GetDeviceCapabilitiesVK), so FSR 3.1 never picks a wave64 table there; those tables alias the wave32 ones.
VARIANTS = ((False, False), (True, False), (False, True), (True, True))

SOURCES = ('api/internal/ffx_api.cpp', 'api/internal/ffx_assert.cpp', 'api/internal/ffx_message.cpp',
           'api/internal/ffx_object_management.cpp', 'api/internal/ffx_query_fallback.cpp',
           'backend/vk/ffx_vk.cpp', 'backend/vk/ffx_backends_vk.cpp',
           'upscalers/fsr3/internal/ffx_fsr3upscaler.cpp', 'upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.cpp',
           'upscalers/fsr3/internal/ffx_provider_fsr3upscale.cpp')


def variant_suffix(wave64, half):
    return ('_wave64' if wave64 else '') + ('_16bit' if half else '')


# ---------------------------------------------------------------------------------------------------------------------
# Sources

def copy_sources(sdk, src):
    """Copies the SDK parts the library needs (Kits/FidelityFX/{api,backend/vk,upscalers}) into src."""
    kit = sdk / 'Kits' / 'FidelityFX'
    if src.exists():
        shutil.rmtree(src)
    for part in ('api', 'backend/vk', 'upscalers'):
        shutil.copytree(kit / part, src / part)
    # upscalers/fsr3/include/gpu/fsr3/ffx_fsr3_resources.h includes this one frame-generation header.
    fi = 'framegeneration/fsr3/include/gpu/frameinterpolation/ffx_frameinterpolation_resources.h'
    (src / fi).parent.mkdir(parents=True)
    shutil.copy2(kit / fi, src / fi)
    shutil.copy2(kit / 'docs' / 'license.md', src / 'license.md')


def check_sources(sdk, src):
    """Ends the build unless the files copy_sources took are those of the pinned SDK."""
    found = tree_sha256(src)
    if found != SDK_TREE_SHA256:
        sys.exit(f'{sdk}: not the FidelityFX SDK {SDK_TAG} (commit {SDK_COMMIT}), or its files were changed:\n'
                 f'  tree hash {found}\n  expected  {SDK_TREE_SHA256}')


def replace_once(path, old, new):
    text = path.read_text(encoding='utf-8')
    if text.count(old) != 1:
        sys.exit(f'{path}: expected one "{old}", found {text.count(old)}: SDK version changed?')
    path.write_text(text.replace(old, new), encoding='utf-8')


def patch_sources(src):
    """The edits the copied SDK source needs on Linux."""
    # The driver-provider class must be complete before the inline GetProvider overloads that use it.
    replace_once(src / 'api/internal/ffx_provider.h',
                 'ffxProvider* GetProvider(ffxStructType_t descType, uint64_t overrideId, void* device, '
                 'std::optional<ffxProviderExternal>& extProviderSlot);',
                 '#include "ffx_provider_external.h"\n\nffxProvider* GetProvider(ffxStructType_t descType, '
                 'uint64_t overrideId, void* device, std::optional<ffxProviderExternal>& extProviderSlot);')
    # The opaque FfxFsr3UpscalerContext is sized for Windows, where wchar_t (in the backend's resource names) is two
    # bytes; with glibc's four-byte wchar_t the private context outgrows it. The context lives inside the library
    # (the provider allocates it), so enlarging it changes no interface.
    replace_once(src / 'upscalers/fsr3/include/ffx_fsr3upscaler.h',
                 '#define FFX_FSR3UPSCALER_CONTEXT_SIZE (FFX_SDK_DEFAULT_CONTEXT_SIZE)',
                 '#define FFX_FSR3UPSCALER_CONTEXT_SIZE (2 * FFX_SDK_DEFAULT_CONTEXT_SIZE)')
    # findMemoryTypeIndex skips host-visible types when it wants device-local memory, to leave a discrete GPU's small
    # mappable heap alone, and then has nothing where every device-local type is host-visible: context creation fails.
    # That is so with SwiftShader and, as read in Mesa's source (intel/vulkan/i915/anv_device.c, not tried on one), on
    # Intel's integrated GPUs without LLC under the i915 kernel driver. Only there, take the first such type.
    vk = src / 'backend/vk/ffx_vk.cpp'
    replace_once(vk, '    uint32_t bestCandidate = UINT32_MAX;\n',
                 '    uint32_t bestCandidate = UINT32_MAX, hostVisibleLocal = UINT32_MAX;\n')
    replace_once(vk, '                continue;\n\n            bestCandidate = i;\n',
                 '            {\n                if (hostVisibleLocal == UINT32_MAX)\n'
                 '                    hostVisibleLocal = i;\n                continue;\n            }\n\n'
                 '            bestCandidate = i;\n')
    replace_once(vk, '    return bestCandidate;\n}\n',
                 '    if (bestCandidate == UINT32_MAX && hostVisibleLocal != UINT32_MAX)\n    {\n'
                 '        bestCandidate = hostVisibleLocal;\n'
                 '        outProperties = memProperties.memoryTypes[bestCandidate].propertyFlags;\n    }\n'
                 '    return bestCandidate;\n}\n')
    # ffxPrintMessage drops every message outside Windows and Xbox, so a caller's message callback would never hear of
    # an error. Here it gets them, at the debug level it asked for, as on Windows.
    replace_once(src / 'api/internal/ffx_message.cpp',
                 '#if defined(_GAMING_XBOX) || defined(_WINDOWS)\n    uint32_t msgTypeToDebugLevel',
                 '#if defined(FFX_GCC)\n    if (s_messageCallback && s_debugLevel >= type + 1u)\n'
                 '        s_messageCallback(type, message);\n'
                 '#elif defined(_GAMING_XBOX) || defined(_WINDOWS)\n    uint32_t msgTypeToDebugLevel')
    # MSVC's ui64 literal suffix.
    replace_once(src / 'upscalers/fsr3/internal/ffx_provider_fsr3upscale.cpp', "0xF5A5'CA1Eui64", "0xF5A5'CA1Eull")


# ---------------------------------------------------------------------------------------------------------------------
# Storage image formats
#
# Vulkan wants the format a shader declares for a storage image to be that of the view bound to it; a different one
# leaves the image undefined. HLSL names only the element type, from which glslang (and dxc) would infer one too wide:
# float2 gives Rg32f where FSR's motion vectors are RG16F. Leaving the format out (Unknown) is valid but needs
# shaderStorageImageReadWithoutFormat for the images FSR also reads, which many GPUs lack: Mesa's Intel driver offers it
# from Gfx12.5 on (read in intel/vulkan/anv_physical_device.c, get_features). So each image is declared with the format
# FSR creates it with, taken from its resource descriptions.

# FfxApiSurfaceFormat name -> (glslang's HLSL attribute, SPIR-V image format)
FORMATS = {'R32G32B32A32_FLOAT': ('rgba32f', 1), 'R16G16B16A16_FLOAT': ('rgba16f', 2), 'R32_FLOAT': ('r32f', 3),
           'R8G8B8A8_UNORM': ('rgba8', 4), 'R16G16_FLOAT': ('rg16f', 7), 'R16_FLOAT': ('r16f', 9),
           'R8_UNORM': ('r8', 15), 'R32_UINT': ('r32ui', 33)}
# Images the caller passes, in a format only it knows. FSR only writes them, so they stay Unknown
# (shaderStorageImageWriteWithoutFormat). The game passes the first; the others belong to reactive mask generation.
CALLER_IMAGES = {'rw_upscaled_output', 'rw_output_autoreactive', 'rw_output_autocomposition',
                 'rw_output_prev_color_pre_alpha', 'rw_output_prev_color_post_alpha'}
# UAV identifiers that stand for an image described under another one, with the code that says so
# (ffx_fsr3upscaler.cpp, fsr3upscalerDispatch)
UAV = 'context->uavResources[FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_'
SAME_IMAGE = {
    'FARTHEST_DEPTH': ('INTERMEDIATE_FP16x1', f'{UAV}FARTHEST_DEPTH] = {UAV}INTERMEDIATE_FP16x1];'),
    'LUMA_INSTABILITY': ('INTERMEDIATE_FP16x1', f'{UAV}LUMA_INSTABILITY] = {UAV}INTERMEDIATE_FP16x1];'),
    'CURRENT_LUMA': ('LUMA', f'{UAV}CURRENT_LUMA] = context->uavResources[currentLumaUavResourceIndex];'),
    **{f'SPD_MIPS_LEVEL_{i}': ('SPD_MIPS', f'currentResource = {UAV}SPD_MIPS];') for i in range(6)}}


def storage_formats(src):
    """{shader variable: FORMATS key} of every storage image FSR creates, from its binding table (variable to resource
    identifier) and its resource descriptions (identifier to format). Anything not understood ends the build."""
    path = src / 'upscalers/fsr3/internal/ffx_fsr3upscaler.cpp'
    text = path.read_text(encoding='utf-8')
    described = {}
    for fmt, ident in re.findall(r'FFX_API_SURFACE_FORMAT_(\w+)(?:(?!FFX_API_SURFACE_FORMAT_).)*?L"FSR3UPSCALER_\w+",'
                                 r'\s*FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_(\w+)', text, re.S):
        # an image swapped each frame is described twice, as <name>_1 and <name>_2
        if described.setdefault(re.sub(r'_[12]$', '', ident), fmt) != fmt:
            sys.exit(f'{path}: {ident} is described with two formats: SDK version changed?')
    table = re.search(r'uavTextureBindingTable\[\] =\s*\{(.*?)\n\};', text, re.S)
    bound = re.findall(r'\{FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_(\w+),\s*L"(\w+)"\}', table.group(1)) if table else []
    formats = {}
    for ident, name in bound:
        if name in CALLER_IMAGES:
            continue
        if ident in SAME_IMAGE:
            ident, code = SAME_IMAGE[ident]
            if code not in text:
                sys.exit(f'{path}: "{code}" not found: SDK version changed?')
        if described.get(ident) not in FORMATS:
            sys.exit(f'{path}: no known format for {name} ({ident}: {described.get(ident)}): SDK version changed?')
        formats[name] = described[ident]
    return formats


def declare_formats(src, formats):
    """Writes the formats into the shaders' storage image declarations. A declaration without one ends the build."""
    path = src / 'upscalers/fsr3/include/gpu/fsr3upscaler/ffx_fsr3upscaler_callbacks_hlsl.h'

    def declare(m):
        name = m.group(2)
        if name in CALLER_IMAGES:
            return m.group(0)
        if name not in formats:
            sys.exit(f'{path}: storage image {name} has no format: SDK version changed?')
        return f'[[spv::format_{FORMATS[formats[name]][0]}]] {m.group(0)}'
    text, n = re.subn(r'^((?:globallycoherent\s+)?RWTexture2D<[^>]*>\s+)(\w+)', declare, path.read_text(encoding='utf-8'),
                      flags=re.M)
    if not n:
        sys.exit(f'{path}: no storage images found: SDK version changed?')
    path.write_text(text, encoding='utf-8')


def sdk_version(src):
    text = (src / 'upscalers/fsr3/include/ffx_fsr3upscaler.h').read_text(encoding='utf-8')
    parts = [re.search(rf'#define FFX_FSR3UPSCALER_VERSION_{p}\s+\((\d+)\)', text).group(1)
             for p in ('MAJOR', 'MINOR', 'PATCH')]
    return '.'.join(parts)


# ---------------------------------------------------------------------------------------------------------------------
# Shader compilers

def tool_version(cmd):
    out = subprocess.run(cmd, capture_output=True, text=True)
    return (out.stdout + out.stderr).strip().splitlines()[0] if (out.stdout + out.stderr).strip() else '?'


class Glslang:
    def __init__(self, exe):
        self.exe = exe
        self.version = tool_version([exe, '--version'])

    def command(self, hlsl, spv, defines, includes):
        cmd = [self.exe, '-D', '-V', '-S', 'comp', '-e', 'CS', '--target-env', 'vulkan1.2', '--hlsl-iomap',
               '--stb', 'comp', str(SHIFT_T), '--suavb', 'comp', str(SHIFT_U),
               '--scb', 'comp', str(SHIFT_B), '--ssb', 'comp', str(SHIFT_S)]
        cmd += [f'-D{k}={v}' for k, v in defines.items()]
        cmd += [f'-I{i}' for i in includes]
        return cmd + ['-o', str(spv), str(hlsl)]


def find_compiler():
    exe = shutil.which('glslangValidator')
    if not exe:
        sys.exit('glslangValidator not found on PATH (package glslang, or glslang-tools on Debian and Ubuntu)')
    return Glslang(exe)


# ---------------------------------------------------------------------------------------------------------------------
# SPIR-V reflection

OP_NAME, OP_ENTRY_POINT, OP_CONSTANT = 5, 15, 43
OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_STRUCT, OP_TYPE_POINTER = \
    25, 26, 28, 29, 30, 32
OP_TYPE_ACCEL = 5341
OP_VARIABLE, OP_DECORATE, OP_MEMBER_DECORATE = 59, 71, 72
DEC_BLOCK, DEC_BUFFER_BLOCK, DEC_NON_WRITABLE, DEC_BINDING, DEC_SET = 2, 3, 24, 33, 34
SC_UNIFORM_CONSTANT, SC_UNIFORM, SC_STORAGE_BUFFER = 0, 2, 12
DIM_BUFFER = 5


def spirv_string(words):
    raw = b''.join(struct.pack('<I', w) for w in words)
    return raw.split(b'\0', 1)[0].decode('utf-8')


def reflect(spv):
    """Returns (entry point name, {kind: [(name, binding, count, set)]}) for the resources the entry point uses.

    kind is one of cb, srv_tex, uav_tex, srv_buf, uav_buf, sampler, rtas, the groups of AMD's FfxShaderBlob."""
    words = struct.unpack(f'<{len(spv) // 4}I', spv)
    if words[0] != 0x07230203:
        raise ValueError('not SPIR-V')
    names, decos, member_nonwritable, member_count = {}, {}, {}, {}
    types, pointers, variables, constants = {}, {}, {}, {}
    entry, interface = None, None
    i = 5
    while i < len(words):
        op, n = words[i] & 0xffff, words[i] >> 16
        a = words[i + 1:i + n]
        if op == OP_NAME:
            names[a[0]] = spirv_string(a[1:])
        elif op == OP_ENTRY_POINT:
            name_words = a[2:]
            s = spirv_string(name_words)
            used = (len(s) + 4) // 4
            entry, interface = s, set(name_words[used:])
        elif op == OP_DECORATE:
            decos.setdefault(a[0], {})[a[1]] = a[2] if len(a) > 2 else True
        elif op == OP_MEMBER_DECORATE and a[2] == DEC_NON_WRITABLE:
            member_nonwritable[a[0]] = member_nonwritable.get(a[0], 0) + 1
        elif op == OP_CONSTANT:
            constants[a[1]] = a[2]
        elif op == OP_TYPE_IMAGE:
            types[a[0]] = ('image', a[2], a[6])          # dim, sampled
        elif op == OP_TYPE_SAMPLER:
            types[a[0]] = ('sampler',)
        elif op == OP_TYPE_ACCEL:
            types[a[0]] = ('rtas',)
        elif op == OP_TYPE_ARRAY:
            types[a[0]] = ('array', a[1], a[2])          # element, length id
        elif op == OP_TYPE_RUNTIME_ARRAY:
            types[a[0]] = ('rarray', a[1])
        elif op == OP_TYPE_STRUCT:
            types[a[0]] = ('struct',)
            member_count[a[0]] = len(a) - 1
        elif op == OP_TYPE_POINTER:
            pointers[a[0]] = (a[1], a[2])                # storage class, pointee
        elif op == OP_VARIABLE:
            variables[a[1]] = (a[0], a[2])               # pointer type, storage class
        i += n
    if entry is None:
        raise ValueError('no entry point')

    out = {k: [] for k in ('cb', 'srv_tex', 'uav_tex', 'srv_buf', 'uav_buf', 'sampler', 'rtas')}
    for var, (ptr, storage) in variables.items():
        if var not in interface or storage not in (SC_UNIFORM_CONSTANT, SC_UNIFORM, SC_STORAGE_BUFFER):
            continue
        d = decos.get(var, {})
        if DEC_BINDING not in d:
            continue
        t = pointers[ptr][1]
        count = 1
        while types.get(t, ('',))[0] in ('array', 'rarray'):
            if types[t][0] == 'array':
                count *= constants[types[t][2]]
            else:
                count = 0xffffffff
            t = types[t][1]
        kind = types.get(t, ('',))
        name = names.get(var, '')
        if kind[0] == 'image':
            buf = kind[1] == DIM_BUFFER
            uav = kind[2] == 2
            group = ('uav_' if uav else 'srv_') + ('buf' if buf else 'tex')
        elif kind[0] == 'sampler':
            group = 'sampler'
        elif kind[0] == 'rtas':
            group = 'rtas'
        elif kind[0] == 'struct':
            td = decos.get(t, {})
            if storage == SC_UNIFORM and DEC_BLOCK in td:
                group = 'cb'
                if not name:
                    name = names.get(t, '')
            else:
                readonly = member_nonwritable.get(t, 0) >= member_count.get(t, 1)
                group = 'srv_buf' if readonly else 'uav_buf'
        else:
            continue
        if name.startswith('type.'):
            name = name[5:]
        out[group].append((name, d[DEC_BINDING], count, d.get(DEC_SET, 0)))
    for v in out.values():
        v.sort(key=lambda r: (r[3], r[1]))
    return entry, out


# ---------------------------------------------------------------------------------------------------------------------
# Permutations

OP_CAPABILITY, CAP_WRITE_WITHOUT_FORMAT = 17, 56


def settle_image_formats(spv, formats):
    """Checks that every storage image of the module has the format FSR creates it with, and sets that of the caller's
    images (CALLER_IMAGES) to Unknown, with the capability it takes: glslang has no attribute for Unknown."""
    words = list(struct.unpack(f'<{len(spv) // 4}I', spv))
    images, pointee, variables, names = {}, {}, [], {}
    i = 5
    while i < len(words):
        op, n = words[i] & 0xffff, words[i] >> 16
        a = words[i + 1:i + n]
        if op == OP_NAME:
            names[a[0]] = spirv_string(a[1:])
        elif op == OP_TYPE_IMAGE and a[6] == 2:   # (sampled operand 2: a storage image)
            images[a[0]] = i + 8                  # where its format is
        elif op == OP_TYPE_POINTER:
            pointee[a[0]] = a[2]
        elif op == OP_VARIABLE:
            variables.append((a[1], pointee.get(a[0])))
        i += n
    users = {}
    for var, image in variables:
        if image in images:
            users.setdefault(image, set()).add(names.get(var, '?'))
    unknown = False
    for image, vars_ in users.items():
        if vars_ <= CALLER_IMAGES:
            words[images[image]] = 0
            unknown = True
            continue
        for name in vars_:
            want = FORMATS[formats[name]][1] if name in formats else None
            if words[images[image]] != want:
                raise RuntimeError(f'storage image {name}: SPIR-V format {words[images[image]]}, expected {want}')
    if unknown:
        words[5:5] = [2 << 16 | OP_CAPABILITY, CAP_WRITE_WITHOUT_FORMAT]
    return struct.pack(f'<{len(words)}I', *words)


def compile_one(compiler, hlsl, defines, includes, formats, tmp):
    fd, spv = tempfile.mkstemp(suffix='.spv', dir=tmp)
    os.close(fd)
    spv = Path(spv)
    cmd = compiler.command(hlsl, spv, defines, includes)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f'{" ".join(cmd)}\n{r.stdout}{r.stderr}')
    spv.write_bytes(settle_image_formats(spv.read_bytes(), formats))
    val = shutil.which('spirv-val')
    if val:
        r = subprocess.run([val, '--target-env', 'vulkan1.2', str(spv)], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f'spirv-val rejects {hlsl.name} {defines}:\n{r.stdout}{r.stderr}')
    data = spv.read_bytes()
    spv.unlink()
    return data


def compile_shaders(compiler, src, gen, formats, jobs):
    """Compiles every pass x permutation key (fp32) and writes one header per table."""
    shaders = src / 'upscalers/fsr3/internal/shaders'
    includes = [src / 'api/internal/gpu', src / 'upscalers/fsr3/include/gpu']
    tmp = gen / 'tmp'
    tmp.mkdir(parents=True, exist_ok=True)
    work = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for p, key in itertools.product(PASSES, range(1 << len(OPTIONS))):
            defines = {'FFX_GPU': 1, 'FFX_HLSL': 1, 'FFX_HALF': 0, 'FFX_WAVE': 1}
            defines.update({opt: (key >> bit) & 1 for bit, opt in enumerate(OPTIONS)})
            defines[LUT_OPTION] = 0   # (see LUT_OPTION)
            hlsl = shaders / f'ffx_fsr3upscaler_{p}_pass.hlsl'
            work[(p, key)] = pool.submit(compile_one, compiler, hlsl, defines, includes, formats, tmp)
        results = {k: f.result() for k, f in work.items()}
    shutil.rmtree(tmp)

    stats = []
    for p in PASSES:
        for wave64, half in VARIANTS:
            base = f'ffx_fsr3upscaler_{p}_pass'
            path = gen / f'{base}{variant_suffix(wave64, half)}_permutations.h'
            if wave64 or half:
                write_alias_header(path, base, wave64, half)
                continue
            blobs = [results[(p, k)] for k in range(1 << len(OPTIONS))]
            stats.append(write_permutation_header(path, base, blobs, compiler))
    return stats


KEY_FIELDS = '\n'.join(f'        uint32_t {o} : 1;' for o in OPTIONS)


def key_block(base):
    return f'''#ifndef {base.upper()}_PERMUTATION_KEY
#define {base.upper()}_PERMUTATION_KEY
typedef union {base}_PermutationKey {{
    struct {{
{KEY_FIELDS}
    }};
    uint32_t index;
}} {base}_PermutationKey;
#endif
'''


INFO_STRUCT = '''#ifndef FSR3LIB_PERMUTATION_INFO
#define FSR3LIB_PERMUTATION_INFO
typedef struct Fsr3libPermutationInfo {
    const uint8_t *blobData;
    uint32_t blobSize;
    const char *entryName;
    uint32_t numConstantBuffers, numSRVTextures, numUAVTextures, numSRVBuffers, numUAVBuffers, numSamplers,
        numRTAccelerationStructures;
    const char **constantBufferNames; const uint32_t *constantBufferBindings, *constantBufferCounts, *constantBufferSpaces;
    const char **srvTextureNames; const uint32_t *srvTextureBindings, *srvTextureCounts, *srvTextureSpaces;
    const char **uavTextureNames; const uint32_t *uavTextureBindings, *uavTextureCounts, *uavTextureSpaces;
    const char **srvBufferNames; const uint32_t *srvBufferBindings, *srvBufferCounts, *srvBufferSpaces;
    const char **uavBufferNames; const uint32_t *uavBufferBindings, *uavBufferCounts, *uavBufferSpaces;
    const char **samplerNames; const uint32_t *samplerBindings, *samplerCounts, *samplerSpaces;
    const char **rtAccelerationStructureNames; const uint32_t *rtAccelerationStructureBindings,
        *rtAccelerationStructureCounts, *rtAccelerationStructureSpaces;
} Fsr3libPermutationInfo;
#endif
'''

GROUPS = (('cb', 'constantBuffer'), ('srv_tex', 'srvTexture'), ('uav_tex', 'uavTexture'), ('srv_buf', 'srvBuffer'),
          ('uav_buf', 'uavBuffer'), ('sampler', 'sampler'), ('rtas', 'rtAccelerationStructure'))


def header_top(compiler):
    return (f'// Generated by tools/fsr3lib/build.py from AMD FidelityFX SDK shaders (MIT); do not edit.\n'
            f'// Compiler: {compiler.version}\n#pragma once\n#include <stdint.h>\n')


def write_permutation_header(path, base, blobs, compiler):
    table = f'g_{base}'
    unique, index = [], []
    seen = {}
    for blob in blobs:
        h = hashlib.sha256(blob).digest()
        if h not in seen:
            seen[h] = len(unique)
            unique.append(blob)
        index.append(seen[h])
    out = [header_top(compiler), key_block(base), INFO_STRUCT]
    infos = []
    for n, blob in enumerate(unique):
        entry, res = reflect(blob)
        words = struct.unpack(f'<{len(blob) // 4}I', blob)
        out.append(f'static const uint32_t {table}_spv{n}[] = {{')
        for i in range(0, len(words), 12):
            out.append('    ' + ', '.join(f'0x{w:08x}' for w in words[i:i + 12]) + ',')
        out.append('};')
        fields = [f'(const uint8_t *){table}_spv{n}', str(len(blob)), f'"{entry}"']
        fields += [str(len(res[g])) for g, _ in GROUPS]
        for g, _ in GROUPS:
            rows = res[g]
            if not rows:
                fields += ['0', '0', '0', '0']
                continue
            pre = f'{table}_{n}_{g}'
            out.append(f'static const char *{pre}_names[] = {{{", ".join(chr(34) + r[0] + chr(34) for r in rows)}}};')
            for col, j in (('bind', 1), ('count', 2), ('space', 3)):
                out.append(f'static const uint32_t {pre}_{col}[] = {{{", ".join(str(r[j]) for r in rows)}}};')
            fields += [f'{pre}_names', f'{pre}_bind', f'{pre}_count', f'{pre}_space']
        infos.append('    {' + ', '.join(fields) + '},')
    out.append(f'static const Fsr3libPermutationInfo {table}_PermutationInfo[] = {{')
    out += infos
    out.append('};')
    out.append(f'static const int32_t {table}_IndirectionTable[] = {{{", ".join(map(str, index))}}};')
    path.write_text('\n'.join(out) + '\n', encoding='utf-8')
    return len(unique)


def write_alias_header(path, base, wave64, half):
    """A table this build does not compile: wave64 (never used by the Vulkan backend) and 16-bit (see the top of this
    file) use the fp32 wave32 one."""
    target, me = f'g_{base}', f'g_{base}{variant_suffix(wave64, half)}'
    path.write_text(
        f'// Generated by tools/fsr3lib/build.py; do not edit. {me} uses {target}.\n#pragma once\n'
        f'#include "{base}_permutations.h"\n'
        f'#define {me}_PermutationInfo {target}_PermutationInfo\n'
        f'#define {me}_IndirectionTable {target}_IndirectionTable\n', encoding='utf-8')


# ---------------------------------------------------------------------------------------------------------------------
# C++ build

def compile_library(args, src, gen, objdir, out_lib):
    objdir.mkdir(parents=True, exist_ok=True)
    (gen / 'git_hash_branch.h').write_text('// ffx_fsr3upscaler.cpp includes this; nothing in it is used.\n'
                                           '#pragma once\n', encoding='utf-8')
    shutil.copy2(HERE / 'miniz.h', gen / 'miniz.h')
    shutil.copy2(HERE / 'ffx_provider_external.h', src / 'api/internal/ffx_provider_external.h')
    cxx = [args.cxx]
    if args.target:
        cxx.append(f'--target={args.target}')
    if args.sysroot:
        cxx.append(f'--sysroot={args.sysroot}')
    if args.fuse_ld:
        cxx.append(f'-fuse-ld={args.fuse_ld}')
    flags = ['-std=c++20', '-O2', '-fPIC', '-fvisibility=hidden', '-fvisibility-inlines-hidden', '-ffp-contract=off',
             '-w', '-DNDEBUG', '-DFFX_BACKEND_VK', '-DFFX_UPSCALER', '-DFFX_GCC', '-include', str(HERE / 'compat.h'),
             f'-I{gen}', f'-I{src / "api/include"}', f'-I{src / "api/internal"}', f'-I{src / "upscalers/include"}',
             f'-I{src / "upscalers/fsr3/include"}', f'-I{src / "backend/vk"}']
    if args.vulkan_include:
        flags.append(f'-I{args.vulkan_include}')
    units = [src / s for s in SOURCES] + [HERE / 'provider_list.cpp']
    objs = []

    def build(unit):
        obj = objdir / (unit.stem + '.o')
        r = subprocess.run(cxx + flags + ['-c', str(unit), '-o', str(obj)], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f'{unit}:\n{r.stderr}')
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        objs = list(pool.map(build, units))
    # Only the five API functions leave the library: the statically linked C++ runtime stays private, so it cannot
    # clash with the game's or another library's.
    version_script = objdir / 'exports.map'
    version_script.write_text('{ global: ' + ' '.join(f'{e};' for e in EXPORTS) + ' local: *; };\n',
                              encoding='utf-8')
    link = cxx + ['-shared', '-o', str(out_lib), *map(str, objs), '-static-libstdc++', '-static-libgcc',
                  f'-Wl,--version-script={version_script}', '-Wl,--exclude-libs,ALL',
                  '-Wl,--no-undefined', '-Wl,-z,defs', '-Wl,--gc-sections', '-Wl,-soname,' + LIB_NAME,
                  '-lvulkan', '-ldl', '-lm', '-lpthread']
    if args.vulkan_lib:
        link.insert(-4, f'-L{args.vulkan_lib}')
    r = subprocess.run(link, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'link failed:\n{r.stderr}')
    beside = Path(shutil.which(args.cxx) or args.cxx).parent / 'llvm-strip'
    strip = str(beside) if beside.exists() else shutil.which('llvm-strip') or shutil.which('strip')
    if strip:
        subprocess.run([strip, '--strip-unneeded', str(out_lib)], check=True)


def check_exports(lib):
    nm = shutil.which('llvm-nm') or shutil.which('nm')
    if not nm:
        return
    out = subprocess.run([nm, '-D', '--defined-only', str(lib)], capture_output=True, text=True, check=True).stdout
    names = sorted(line.split()[-1] for line in out.splitlines() if line.split()[1:2] in (['T'], ['W']))
    if tuple(names) != EXPORTS:
        sys.exit(f'{lib}: exports {names}, expected {list(EXPORTS)}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--sdk', type=Path, required=True, help=f'FidelityFX-SDK checkout or unpacked zip (tag {SDK_TAG})')
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--cxx', default='clang++')
    ap.add_argument('--target')
    ap.add_argument('--sysroot')
    ap.add_argument('--fuse-ld', help='linker for clang -fuse-ld (lld with a sysroot)')
    ap.add_argument('--vulkan-include', help='Vulkan headers when the sysroot has none or too old ones')
    ap.add_argument('--vulkan-lib', help='directory with libvulkan.so to link against')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()

    out = args.out.resolve()
    src, gen = out / 'src', out / 'gen'
    copy_sources(args.sdk.resolve(), src)
    check_sources(args.sdk, src)
    # AMD's MIT notice, beside the library so that it goes wherever the library does
    shutil.copyfile(src / 'license.md', out / 'license.md')
    patch_sources(src)
    formats = storage_formats(src)
    declare_formats(src, formats)
    version = sdk_version(src)
    if gen.exists():
        shutil.rmtree(gen)
    gen.mkdir(parents=True)
    compiler = find_compiler()
    print(f'fsr3lib: FSR {version}, shaders with {compiler.version}')
    stats = compile_shaders(compiler, src, gen, formats, args.jobs)
    print(f'fsr3lib: {sum(stats)} SPIR-V modules in {len(stats)} tables')
    lib = out / LIB_NAME
    compile_library(args, src, gen, out / 'obj', lib)
    check_exports(lib)
    (out / 'BUILD-INFO.txt').write_text(
        f'FSR {version} from the FidelityFX SDK {SDK_TAG}\nSDK commit: {SDK_COMMIT}\n'
        f'SDK files (tree_sha256): {SDK_TREE_SHA256}\nshader compiler: {compiler.version}\n', encoding='utf-8')
    print(f'fsr3lib: {lib} ({lib.stat().st_size} bytes)')


if __name__ == '__main__':
    main()
