// Included by AMD's api/internal/ffx_provider.h (tools/fsr3lib/build.py patch_sources inserts the include) when the
// FidelityFX SDK is built into the Linux FSR 3.1 library.
//
// AMD's open SDK source names a class ffxProviderExternal, the provider a graphics driver can offer through the
// loader (a newer FSR from AMD's Windows driver), but does not define it: the definition lives in AMD's closed build.
// A Linux library has no such driver hook, so this one is never valid and the API falls back to the providers built
// into the library (tools/fsr3lib/provider_list.cpp).
#pragma once

class ffxProviderExternal : public ffxProvider
{
public:
    ffxProviderExternal(void *device, uint64_t descType) : ffxProvider(0, 0, "")
    {
        (void)device;
        (void)descType;
    }

    bool Valid() const
    {
        return false;
    }

    virtual bool CanProvide(uint64_t) const override
    {
        return false;
    }

    virtual bool IsSupported(void *) const override
    {
        return false;
    }

    virtual ffxReturnCode_t CreateContext(ffxContext *, ffxCreateContextDescHeader *, Allocator &) override
    {
        return FFX_API_RETURN_NO_PROVIDER;
    }

    virtual ffxReturnCode_t DestroyContext(ffxContext *, Allocator &) override
    {
        return FFX_API_RETURN_NO_PROVIDER;
    }

    virtual ffxReturnCode_t Configure(ffxContext *, const ffxConfigureDescHeader *) const override
    {
        return FFX_API_RETURN_NO_PROVIDER;
    }

    virtual ffxReturnCode_t Query(ffxContext *, ffxQueryDescHeader *) const override
    {
        return FFX_API_RETURN_NO_PROVIDER;
    }

    virtual ffxReturnCode_t Dispatch(ffxContext *, const ffxDispatchDescHeader *) const override
    {
        return FFX_API_RETURN_NO_PROVIDER;
    }
};
