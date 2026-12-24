"""Shared ThreadSanitizer (TSan) helpers for C/C++ concurrency tests on Linux.

Tests opt in when XCX_TEST_SANITIZER=tsan is set in the environment (or when a test runner passes explicit=True).
The helper keeps responsibilities narrow: compiler discovery, TSan compile/link flags, isolated build directories,
TSAN_OPTIONS + llvm-symbolizer setup, per-deadline scaling, and strict negative-test verification.
"""
import os
import shutil
import sys
from pathlib import Path

DEFAULT_TSAN_OPTIONS = 'halt_on_error=1:detect_deadlocks=1:second_deadlock_stack=1'


def enabled(explicit=False):
    if explicit:
        return True
    return os.environ.get('XCX_TEST_SANITIZER', '').strip().lower() == 'tsan'


def require_linux():
    if sys.platform != 'linux':
        raise RuntimeError('ThreadSanitizer tests are supported on Linux only')


def clang(env=None):
    e = env if env is not None else os.environ
    for cand in (e.get('XCX_CLANG', ''), e.get('CC', ''), 'clang'):
        if not cand:
            continue
        found = shutil.which(cand) or cand
        if found and Path(found).is_file():
            return found
    if os.name == 'nt' and Path('C:/msys64/ucrt64/bin/clang.exe').is_file():
        return 'C:/msys64/ucrt64/bin/clang.exe'
    return None


def clangxx(env=None):
    e = env if env is not None else os.environ
    for cand in (e.get('XCX_CLANGXX', ''), e.get('CXX', ''), 'clang++'):
        if not cand:
            continue
        found = shutil.which(cand) or cand
        if found and Path(found).is_file():
            return found
    if os.name == 'nt' and Path('C:/msys64/ucrt64/bin/clang++.exe').is_file():
        return 'C:/msys64/ucrt64/bin/clang++.exe'
    return None


def symbolizer_for(cc=None):
    if cc:
        beside = shutil.which('llvm-symbolizer', path=str(Path(cc).resolve().parent))
        if beside:
            return beside
    return shutil.which('llvm-symbolizer')


def compile_flags(tsan=None, opt='-O1'):
    on = enabled() if tsan is None else bool(tsan)
    if not on:
        return [opt] if opt else []
    require_linux()
    flags = ['-fsanitize=thread', '-fno-omit-frame-pointer', '-g']
    if opt:
        flags.insert(0, opt)
    return flags


def link_flags(tsan=None):
    on = enabled() if tsan is None else bool(tsan)
    if not on:
        return []
    require_linux()
    return ['-fsanitize=thread', '-pthread']


def build_dir(base, tsan=None):
    on = enabled() if tsan is None else bool(tsan)
    out = Path(base) / 'tsan' if on else Path(base)
    out.mkdir(parents=True, exist_ok=True)
    return out


def run_env(base_env=None, tsan=None, cc=None, extra_tsan_options=None, unset=()):
    on = enabled() if tsan is None else bool(tsan)
    env = dict(os.environ if base_env is None else base_env)
    for k in unset:
        env.pop(k, None)
    if not on:
        return env
    require_linux()
    parts = [DEFAULT_TSAN_OPTIONS]
    if env.get('TSAN_OPTIONS'):
        parts.append(env['TSAN_OPTIONS'])
    if extra_tsan_options:
        parts.append(extra_tsan_options)
    env['TSAN_OPTIONS'] = ':'.join(p for p in parts if p)
    if not env.get('TSAN_SYMBOLIZER_PATH'):
        sym = symbolizer_for(cc)
        if sym:
            env['TSAN_SYMBOLIZER_PATH'] = sym
    return env


def wrap_cmd(cmd, tsan=None):
    """Optional ASLR opt-out for local kernels whose mmap_rnd_bits breaks TSan startup (off by default)."""
    on = enabled() if tsan is None else bool(tsan)
    if on and os.environ.get('XCX_TSAN_NO_ASLR') == '1' and shutil.which('setarch'):
        return ['setarch', 'x86_64', '-R', *cmd]
    return list(cmd)


def scale_ms(ms, factor=5, tsan=None):
    on = enabled() if tsan is None else bool(tsan)
    return int(ms * factor) if on else int(ms)


def scale_s(sec, factor=4.0, tsan=None):
    on = enabled() if tsan is None else bool(tsan)
    return float(sec * factor) if on else float(sec)


def assert_tsan_report(result, expected_kind, expected_symbol=None):
    """Assert that a negative-control child failed with a real TSan diagnostic, never a startup/mapping abort."""
    combined = (result.stdout or '') + (result.stderr or '')
    if 'FATAL: ThreadSanitizer' in combined:
        raise AssertionError(f'TSan startup/runtime fatal error instead of {expected_kind!r}:\n{combined}')
    if result.returncode == 0:
        raise AssertionError(f'expected TSan {expected_kind!r} failure, but process exited 0:\n{combined}')
    header = f'WARNING: ThreadSanitizer: {expected_kind}'
    if header not in combined:
        raise AssertionError(f'missing {header!r} in output (exit {result.returncode}):\n{combined}')
    if expected_symbol and expected_symbol not in combined:
        raise AssertionError(f'missing expected frame/location {expected_symbol!r} in TSan report:\n{combined}')


VMA_STUB_HEADER = '''\
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>
typedef struct VmaAllocator_T *VmaAllocator;
typedef struct VmaAllocation_T *VmaAllocation;
typedef struct VmaPool_T *VmaPool;
typedef enum VmaMemoryUsage {
    VMA_MEMORY_USAGE_UNKNOWN = 0,
    VMA_MEMORY_USAGE_GPU_ONLY = 1,
    VMA_MEMORY_USAGE_CPU_ONLY = 2,
    VMA_MEMORY_USAGE_CPU_TO_GPU = 3,
    VMA_MEMORY_USAGE_GPU_TO_CPU = 4,
    VMA_MEMORY_USAGE_AUTO = 7,
    VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE = 8,
    VMA_MEMORY_USAGE_AUTO_PREFER_HOST = 9,
} VmaMemoryUsage;
typedef enum VmaAllocationCreateFlagBits {
    VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT = 0x00000001,
    VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT = 0x00000002,
    VMA_ALLOCATION_CREATE_MAPPED_BIT = 0x00000004,
    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT = 0x00000400,
    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT = 0x00000800,
    VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT = 0x00001000,
    VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT = 0x00000100,
} VmaAllocationCreateFlagBits;
typedef uint32_t VmaAllocationCreateFlags;
typedef struct VmaAllocationCreateInfo {
    VmaAllocationCreateFlags flags;
    VmaMemoryUsage usage;
    VkMemoryPropertyFlags requiredFlags;
    VkMemoryPropertyFlags preferredFlags;
    uint32_t memoryTypeBits;
    VmaPool pool;
    void *pUserData;
    float priority;
} VmaAllocationCreateInfo;
typedef struct VmaAllocationInfo {
    uint32_t memoryType;
    VkDeviceMemory deviceMemory;
    VkDeviceSize offset;
    VkDeviceSize size;
    void *pMappedData;
    void *pUserData;
    const char *pName;
} VmaAllocationInfo;
typedef struct VmaStatistics {
    uint32_t blockCount;
    uint32_t allocationCount;
    VkDeviceSize blockBytes;
    VkDeviceSize allocationBytes;
} VmaStatistics;
typedef struct VmaBudget {
    VmaStatistics statistics;
    VkDeviceSize usage;
    VkDeviceSize budget;
} VmaBudget;
typedef void (VKAPI_PTR *PFN_vmaAllocateDeviceMemoryFunction)(
    VmaAllocator allocator, uint32_t memoryType, VkDeviceMemory memory, VkDeviceSize size, void *pUserData);
typedef void (VKAPI_PTR *PFN_vmaFreeDeviceMemoryFunction)(
    VmaAllocator allocator, uint32_t memoryType, VkDeviceMemory memory, VkDeviceSize size, void *pUserData);
typedef struct VmaDeviceMemoryCallbacks {
    PFN_vmaAllocateDeviceMemoryFunction pfnAllocate;
    PFN_vmaFreeDeviceMemoryFunction pfnFree;
    void *pUserData;
} VmaDeviceMemoryCallbacks;
VkResult vmaCreateBuffer(VmaAllocator, const VkBufferCreateInfo *, const VmaAllocationCreateInfo *,
                         VkBuffer *, VmaAllocation *, VmaAllocationInfo *);
void vmaDestroyBuffer(VmaAllocator, VkBuffer, VmaAllocation);
VkResult vmaCreateImage(VmaAllocator, const VkImageCreateInfo *, const VmaAllocationCreateInfo *,
                        VkImage *, VmaAllocation *, VmaAllocationInfo *);
void vmaDestroyImage(VmaAllocator, VkImage, VmaAllocation);
VkResult vmaAllocateMemory(VmaAllocator, const VkMemoryRequirements *, const VmaAllocationCreateInfo *,
                           VmaAllocation *, VmaAllocationInfo *);
void vmaFreeMemory(VmaAllocator, VmaAllocation);
void vmaGetAllocationInfo(VmaAllocator, VmaAllocation, VmaAllocationInfo *);
VkResult vmaBindImageMemory2(VmaAllocator, VmaAllocation, VkDeviceSize, VkImage, const void *);
VkResult vmaFlushAllocation(VmaAllocator, VmaAllocation, VkDeviceSize, VkDeviceSize);
VkResult vmaInvalidateAllocation(VmaAllocator, VmaAllocation, VkDeviceSize, VkDeviceSize);
typedef struct VmaPoolCreateInfo {
    uint32_t memoryTypeIndex;
    uint32_t flags;
    VkDeviceSize blockSize;
    size_t minBlockCount;
    size_t maxBlockCount;
    float priority;
    VkDeviceSize minAllocationAlignment;
    void *pMemoryAllocateNext;
} VmaPoolCreateInfo;
VkResult vmaBindBufferMemory(VmaAllocator, VmaAllocation, VkBuffer);
VkResult vmaFindMemoryTypeIndexForBufferInfo(VmaAllocator, const VkBufferCreateInfo *, const VmaAllocationCreateInfo *,
                                             uint32_t *);
VkResult vmaCreatePool(VmaAllocator, const VmaPoolCreateInfo *, VmaPool *);
void vmaDestroyPool(VmaAllocator, VmaPool);
void vmaGetHeapBudgets(VmaAllocator, VmaBudget *);
'''


def write_vma_stub(work):
    p = Path(work) / 'vk_mem_alloc.h'
    p.write_text(VMA_STUB_HEADER, encoding='utf-8')
    return p


def find_vma_dir(root):
    """Locate a real vk_mem_alloc.h directory (env override, toolchain/vma, or standard Linux system include dirs)."""
    env_dir = os.environ.get('XCX_VMA_DIR')
    candidates = [Path(env_dir)] if env_dir else []
    root = Path(root).resolve()
    candidates += [
        root / 'toolchain' / 'release-work' / 'vma',
        root / 'toolchain' / 'vma',
        root.parent / 'toolchain' / 'vma',
        root.parent.parent / 'toolchain' / 'vma',
    ]
    if sys.platform == 'linux':
        candidates += [Path('/usr/include'), Path('/usr/include/vma'), Path('/usr/local/include')]
    for d in candidates:
        if (d / 'vk_mem_alloc.h').is_file():
            return d
    return None


def vma_include_flags(cc, env, root, vk_inc=()):
    """Return include flags for <vk_mem_alloc.h>, or None when unavailable.

    Checks explicit/worktree directories first, then probes the compiler's default C++ include search paths so
    distro-installed headers (such as /usr/include/vk_mem_alloc.h) work without injecting -I/usr/include.
    """
    import subprocess
    env_dir = os.environ.get('XCX_VMA_DIR')
    candidates = [Path(env_dir)] if env_dir else []
    root = Path(root).resolve()
    candidates += [
        root / 'toolchain' / 'release-work' / 'vma',
        root / 'toolchain' / 'vma',
        root.parent / 'toolchain' / 'vma',
        root.parent.parent / 'toolchain' / 'vma',
    ]
    for d in candidates:
        if (d / 'vk_mem_alloc.h').is_file():
            return [f'-I{d}']
    r = subprocess.run([cc, *vk_inc, '-E', '-x', 'c++', '-'], input='#include <vk_mem_alloc.h>\n',
                       text=True, capture_output=True, env=env)
    if r.returncode == 0:
        return []
    if "'vk_mem_alloc.h' file not found" not in r.stderr:
        r.check_returncode()
    if sys.platform == 'linux':
        for d in (Path('/usr/include/vma'), Path('/usr/local/include/vma')):
            if (d / 'vk_mem_alloc.h').is_file():
                return [f'-I{d}']
    return None


def vulkan_include_flags(cc, env, lang='c'):
    """Return include flags for <vulkan/vulkan.h>, or None when headers are unavailable."""
    import subprocess
    inc = os.environ.get('XCX_VULKAN_INCLUDE')
    flags = [f'-I{inc}'] if inc else []
    r = subprocess.run([cc, *flags, '-E', '-x', lang, '-'], input='#include <vulkan/vulkan.h>\n',
                       text=True, capture_output=True, env=env)
    if r.returncode != 0:
        if "'vulkan/vulkan.h' file not found" in r.stderr:
            return None
        r.check_returncode()
    return flags


def vulkan_link_flags(cc=None, env=None):
    """Return linker flags for libvulkan on Linux, falling back to libvulkan.so.1 when libvulkan-dev is absent."""
    import ctypes.util
    import subprocess
    if cc:
        r = subprocess.run([cc, '-x', 'c', '-', '-lvulkan', '-o', '/dev/null'],
                           input='int main(void){return 0;}\n', text=True, capture_output=True, env=env)
        if r.returncode == 0:
            return ['-lvulkan']
    soname = ctypes.util.find_library('vulkan')
    if soname:
        return [f'-l:{soname}']
    for p in ('/usr/lib/x86_64-linux-gnu/libvulkan.so.1', '/usr/lib/libvulkan.so.1', '/usr/lib64/libvulkan.so.1'):
        if Path(p).is_file():
            return [p]
    return ['-lvulkan']
