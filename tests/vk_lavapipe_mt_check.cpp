// Tier 2 offscreen Mesa Lavapipe + real TSan-instrumented VMA (runtime/vk_vma.cpp) concurrency harness.
// Explicitly selects a CPU/Lavapipe physical device (asserting its identity), builds a Vulkan 1.3 offscreen device
// with timeline semaphores, creates one VmaAllocator, and exercises concurrent multi-threaded vmaCreateBuffer /
// vmaDestroyBuffer / vmaGetHeapBudgets alongside a real Vulkan timeline semaphore submit/wait thread.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
#include <vulkan/vulkan.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#include "vk_mem_alloc.h"
#pragma clang diagnostic pop

#define CHECK_VK(expr)                                                                                                  \
    do {                                                                                                                \
        VkResult r_ = (expr);                                                                                           \
        if (r_ != VK_SUCCESS) {                                                                                         \
            std::fprintf(stderr, "FAIL: %s returned VkResult %d\n", #expr, (int)r_);                                    \
            std::exit(1);                                                                                               \
        }                                                                                                               \
    } while (0)

int main() {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "vk_lavapipe_mt_check";
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = vkCreateInstance(&ici, nullptr, &inst);
    if (r != VK_SUCCESS) {
        std::fprintf(stderr, "SKIP: vkCreateInstance unavailable (%d)\n", (int)r);
        return 77;
    }

    uint32_t np = 0;
    r = vkEnumeratePhysicalDevices(inst, &np, nullptr);
    if (r != VK_SUCCESS || np == 0) {
        std::fprintf(stderr, "SKIP: no Vulkan physical devices available (%d)\n", (int)r);
        vkDestroyInstance(inst, nullptr);
        return 77;
    }
    std::vector<VkPhysicalDevice> pds(np);
    CHECK_VK(vkEnumeratePhysicalDevices(inst, &np, pds.data()));

    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties chosen{};
    for (VkPhysicalDevice pd : pds) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(pd, &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ||
            std::strstr(props.deviceName, "llvmpipe") != nullptr) {
            phys = pd;
            chosen = props;
            break;
        }
    }
    if (phys == VK_NULL_HANDLE) {
        std::fprintf(stderr, "SKIP: Lavapipe/llvmpipe CPU Vulkan device not found\n");
        vkDestroyInstance(inst, nullptr);
        return 77;
    }

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr);
    std::vector<VkQueueFamilyProperties> qf(nq);
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf.data());
    uint32_t family = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            family = i;
            break;
        }
    }
    if (family == UINT32_MAX) {
        std::fprintf(stderr, "FAIL: no graphics queue family on %s\n", chosen.deviceName);
        return 1;
    }

    VkPhysicalDeviceVulkan12Features v12{};
    v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    v12.timelineSemaphore = VK_TRUE;

    VkPhysicalDeviceVulkan13Features v13{};
    v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    v13.pNext = &v12;
    v13.synchronization2 = VK_TRUE;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &v13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    CHECK_VK(vkCreateDevice(phys, &dci, nullptr, &dev));
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, family, 0, &queue);

    // Real VMA allocator (instrumented via runtime/vk_vma.cpp).
    VmaAllocatorCreateInfo aci{};
    aci.physicalDevice = phys;
    aci.device = dev;
    aci.instance = inst;
    aci.vulkanApiVersion = VK_API_VERSION_1_3;

    VmaAllocator vma = VK_NULL_HANDLE;
    CHECK_VK(vmaCreateAllocator(&aci, &vma));

    // Real timeline semaphore for concurrent submit + wait verification.
    VkSemaphoreTypeCreateInfo stci{};
    stci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    stci.initialValue = 0;

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sci.pNext = &stci;

    VkSemaphore timeline = VK_NULL_HANDLE;
    CHECK_VK(vkCreateSemaphore(dev, &sci, nullptr, &timeline));

    constexpr int kWorkers = 4;
    constexpr int kIters = 60;
    std::atomic<int> total_allocs{0};

    // Concurrent VMA allocations + heap budget reads across 4 threads.
    std::vector<std::thread> workers;
    workers.reserve(kWorkers);
    for (int t = 0; t < kWorkers; t++) {
        workers.emplace_back([&, t] {
            for (int i = 0; i < kIters; i++) {
                VkBufferCreateInfo bci{};
                bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
                bci.size = static_cast<VkDeviceSize>(4096u * (1u + ((i + t) & 7u)));
                bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

                VmaAllocationCreateInfo alloc_ci{};
                alloc_ci.usage = VMA_MEMORY_USAGE_AUTO;
                alloc_ci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                 VMA_ALLOCATION_CREATE_MAPPED_BIT;

                VkBuffer buf = VK_NULL_HANDLE;
                VmaAllocation alloc = VK_NULL_HANDLE;
                VmaAllocationInfo info{};
                CHECK_VK(vmaCreateBuffer(vma, &bci, &alloc_ci, &buf, &alloc, &info));
                if (!info.pMappedData) {
                    std::fprintf(stderr, "FAIL: mapped buffer returned null pMappedData\n");
                    std::exit(1);
                }
                std::memset(info.pMappedData, static_cast<int>((t * 31 + i) & 0xff), 256);
                CHECK_VK(vmaFlushAllocation(vma, alloc, 0, 256));
                if ((i & 7) == 0) {
                    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
                    vmaGetHeapBudgets(vma, budgets);
                }
                vmaDestroyBuffer(vma, buf, alloc);
                total_allocs.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    // Concurrent timeline semaphore waiter + submitter.
    constexpr uint64_t kSignals = 32;
    std::thread waiter([&] {
        for (uint64_t v = 1; v <= kSignals; v++) {
            VkSemaphoreWaitInfo wi{};
            wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
            wi.semaphoreCount = 1;
            wi.pSemaphores = &timeline;
            wi.pValues = &v;
            CHECK_VK(vkWaitSemaphores(dev, &wi, 10000000000ull));
        }
    });

    for (uint64_t v = 1; v <= kSignals; v++) {
        VkSemaphoreSubmitInfo sig{};
        sig.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        sig.semaphore = timeline;
        sig.value = v;
        sig.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

        VkSubmitInfo2 si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &sig;
        CHECK_VK(vkQueueSubmit2(queue, 1, &si, VK_NULL_HANDLE));
    }

    waiter.join();
    for (auto &w : workers) w.join();

    uint64_t final_val = 0;
    CHECK_VK(vkGetSemaphoreCounterValue(dev, timeline, &final_val));
    if (final_val != kSignals || total_allocs.load(std::memory_order_relaxed) != kWorkers * kIters) {
        std::fprintf(stderr, "FAIL: final timeline=%llu allocs=%d\n",
                     (unsigned long long)final_val, total_allocs.load());
        return 1;
    }

    vkDestroySemaphore(dev, timeline, nullptr);
    vmaDestroyAllocator(vma);
    vkDestroyDevice(dev, nullptr);
    vkDestroyInstance(inst, nullptr);
    std::printf("ok vk_lavapipe_mt device=\"%s\" allocs=%d signals=%llu\n",
                chosen.deviceName, total_allocs.load(), (unsigned long long)final_val);
    return 0;
}
