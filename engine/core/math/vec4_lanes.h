#pragma once

#include "detail/glm_includes.h"

#include <array>
#include <cstdint>
#include <cstring>

/**
 * @file vec4_lanes.h
 * @brief A math::vec4 as four lanes: what code that tests four things at once needs beyond arithmetic.
 */

namespace math
{
using namespace glm;

/**
 * @brief The lanes of @p values as plain floats. Indexing a SIMD vector by a lane only known at run time compiles to a
 *        branch per possible lane, and the lanes a query picks are unpredictable; one store makes every read a load.
 */
inline auto get_lanes(const vec4& values) -> std::array<float, 4>
{
    std::array<float, 4> lanes;
    std::memcpy(lanes.data(), &values, sizeof(lanes));
    return lanes;
}

/**
 * @brief One bit per lane, x lowest, set where @p a is at most @p b; clear where either is not a number.
 *
 * The same as gathering math::lessThanEqual, which compilers leave as four scalar compares: here it is one vector
 * compare and one gather of its lanes on x86 and on 64-bit ARM.
 */
inline auto get_less_equal_mask(const vec4& a, const vec4& b) -> uint32_t
{
#if GLM_ARCH & GLM_ARCH_SSE2_BIT
    return uint32_t(_mm_movemask_ps(_mm_cmple_ps(a.data, b.data)));
#elif(GLM_ARCH & GLM_ARCH_NEON_BIT) && (GLM_ARCH & GLM_ARCH_ARMV8_BIT)
    constexpr std::array<uint32_t, 4> lane_bits = {1u, 2u, 4u, 8u};
    return vaddvq_u32(vandq_u32(vcleq_f32(a.data, b.data), vld1q_u32(lane_bits.data())));
#else
    return uint32_t(a.x <= b.x) | (uint32_t(a.y <= b.y) << 1) | (uint32_t(a.z <= b.z) << 2) |
           (uint32_t(a.w <= b.w) << 3);
#endif
}

} // namespace math
