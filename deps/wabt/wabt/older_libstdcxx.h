// WABT uses std::bit_cast; the C++ library of the Linux release's sysroot (GCC 10) has all of C++20 it needs but that.
#pragma once
#include <bit>
#ifndef __cpp_lib_bit_cast
namespace std {
template <typename To, typename From>
constexpr To bit_cast(const From &from) noexcept { return __builtin_bit_cast(To, from); }
}
#endif
