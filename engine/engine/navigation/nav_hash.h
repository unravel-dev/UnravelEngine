#pragma once

// xxhash is compiled into each file that uses it.
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include <filesystem/xxhash.h>

#include <cstddef>
#include <cstdint>

namespace unravel
{
// Each file has its own copies, as it has its own of xxhash.
namespace
{

/// Mixes @p size bytes at @p data into @p seed: the content hashes of navigation's plans, sources and bakes.
inline auto mix_nav_hash(uint64_t seed, const void* data, size_t size) -> uint64_t
{
    return XXH3_64bits_withSeed(data, size, seed);
}

/// Mixes the bytes of @p value into @p seed.
template<typename T>
auto mix_nav_value(uint64_t seed, const T& value) -> uint64_t
{
    return mix_nav_hash(seed, &value, sizeof(value));
}

/// Mixes @p size, then the @p size bytes at @p text, into @p seed: texts of different lengths never run together.
inline auto mix_nav_text(uint64_t seed, const char* text, size_t size) -> uint64_t
{
    return mix_nav_hash(mix_nav_value(seed, uint64_t(size)), text, size);
}

} // namespace
} // namespace unravel
