// The provider list of the Linux FSR 3.1 library built by tools/fsr3lib/build.py.
//
// AMD's api/internal/ffx_provider.h declares GetProvider and GetProviderVersions without a provider list and defines
// inline overloads that take one; the list itself is in AMD's closed build. This library carries one provider, FSR 3.1
// upscaling (ffxProvider_FSR3Upscale, version name "3.1.6"), the open source of which is in the SDK.
#include "ffx_provider.h"
#include "ffx_provider_fsr3upscale.h"

static ffxProvider *const *providers()
{
    static ffxProvider *const list[] = {&ffxProvider_FSR3Upscale::GetInstance()};
    return list;
}

static std::span<ffxProvider *const> provider_span()
{
    return std::span<ffxProvider *const>(providers(), 1);
}

ffxProvider *GetProvider(ffxStructType_t descType, uint64_t overrideId, void *device,
                         std::optional<ffxProviderExternal> &extProviderSlot)
{
    return GetProvider(descType, overrideId, device, extProviderSlot, provider_span());
}

uint64_t GetProviderVersions(ffxStructType_t descType, void *device, uint64_t capacity, uint64_t *versionIds,
                             const char **versionNames, std::optional<ffxProviderExternal> &extProviderSlot)
{
    return GetProviderVersions(descType, device, capacity, versionIds, versionNames, extProviderSlot,
                               provider_span());
}
