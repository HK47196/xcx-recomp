// Force-included (clang -include) into every C++ file of AMD's FidelityFX SDK that tools/fsr3lib/build.py compiles
// for Linux. The SDK's open source is written for MSVC; this header supplies the few Microsoft-only names it uses, so
// the SDK files themselves stay unchanged apart from the edits build.py's patch_sources makes.
#pragma once

#ifdef __cplusplus
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cwchar>
#include <locale>   // std::wstring_convert, which ffx_vk.cpp's non-Windows UTF-8 helpers use
#else
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#endif
#include <alloca.h>

// ffx_api.h marks its five entry points __declspec(dllexport). The library is built with -fvisibility=hidden, so
// "exported" means default visibility on ELF.
#define __declspec(x) __attribute__((visibility("default")))

// ffx_message.cpp uses FFX_UNUSED on Linux without including ffx_util.h, which defines it.
#ifndef FFX_UNUSED
#define FFX_UNUSED(x) ((void)(x))
#endif

#ifndef UNREFERENCED_PARAMETER
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#endif

#ifndef _countof
#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#endif

#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif

// The bounded string functions of the Microsoft C runtime, reduced to what the SDK relies on: copy at most the
// destination's room, always terminate, truncate silently (every SDK call passes _TRUNCATE or a size it trusts).
static inline int ffx_compat_strncpy_s(char *dst, size_t dst_size, const char *src, size_t count)
{
    if (!dst || dst_size == 0)
        return 22;
    if (!src) {
        dst[0] = 0;
        return 22;
    }
    size_t n = strlen(src);
    if (count != _TRUNCATE && count < n)
        n = count;
    if (n >= dst_size)
        n = dst_size - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
    return 0;
}
#define strncpy_s ffx_compat_strncpy_s

static inline int ffx_compat_strcpy_s(char *dst, size_t dst_size, const char *src)
{
    return ffx_compat_strncpy_s(dst, dst_size, src, _TRUNCATE);
}
#define strcpy_s ffx_compat_strcpy_s

static inline int ffx_compat_wcscpy_s(wchar_t *dst, size_t dst_size, const wchar_t *src)
{
    if (!dst || dst_size == 0)
        return 22;
    size_t n = src ? wcslen(src) : 0;
    if (n >= dst_size)
        n = dst_size - 1;
    if (n)
        wmemcpy(dst, src, n);
    dst[n] = 0;
    return 0;
}
#define wcscpy_s ffx_compat_wcscpy_s

// swprintf_s(buffer, count, format, ...) has the argument order of C's swprintf.
#define swprintf_s swprintf

#ifdef __cplusplus
// MSVC's sized overloads: strcpy_s(char (&)[N], src) and wcscpy_s(wchar_t (&)[N], src).
template <size_t N> static inline int ffx_compat_strcpy_s(char (&dst)[N], const char *src)
{
    return ffx_compat_strncpy_s(dst, N, src, _TRUNCATE);
}
template <size_t N> static inline int ffx_compat_wcscpy_s(wchar_t (&dst)[N], const wchar_t *src)
{
    return ffx_compat_wcscpy_s(dst, N, src);
}
#endif
