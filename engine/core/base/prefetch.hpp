#pragma once

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

namespace utils
{

/// Asks the processor to bring the cache line of @p address closer, without waiting for it. Only a hint: any address is
/// allowed, null too, and nothing is read.
inline void prefetch(const void* address) noexcept
{
#if defined(__clang__) || defined(__GNUC__)
    __builtin_prefetch(address);
#elif defined(_M_X64) || defined(_M_IX86)
    _mm_prefetch(static_cast<const char*>(address), _MM_HINT_T0);
#elif defined(_M_ARM64)
    __prefetch(address);
#endif
}

} // namespace utils
