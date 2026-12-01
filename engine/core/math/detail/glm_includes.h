#pragma once

#ifndef GLM_FORCE_LEFT_HANDED
#define GLM_FORCE_LEFT_HANDED
#endif
#ifndef GLM_ENABLE_EXPERIMENTAL
#define GLM_ENABLE_EXPERIMENTAL
#endif
#ifndef GLM_FORCE_INTRINSICS
#define GLM_FORCE_INTRINSICS
#endif
#ifndef GLM_FORCE_DEFAULT_ALIGNED_GENTYPES
#define GLM_FORCE_DEFAULT_ALIGNED_GENTYPES
#endif
#ifndef GLM_FORCE_SILENT_WARNINGS
#define GLM_FORCE_SILENT_WARNINGS
#endif

#include <glm/detail/qualifier.hpp>

#if GLM_ARCH & GLM_ARCH_NEON_BIT
namespace glm::detail
{
// glm's NEON arithmetic on aligned unsigned vectors (vaddq_u32, vmulq_u32 and the like) reads a three-component vector's
// storage as a uint32x4_t, as its int and float twins are stored, but glm leaves that storage out, so math on an aligned
// uvec3 does not compile on arm64. Here it is the four-lane vector, as for int and float: the same 16 bytes and
// alignment as glm's generic storage of three components. The math library's precompiled header brings this file
// first into every file that links it, ahead of any direct glm include.
template<>
struct storage<3, unsigned int, true> : public storage<4, unsigned int, true>
{
};
} // namespace glm::detail
#endif

#include <glm/ext.hpp> // glm::translate, glm::rotate, glm::scale, glm::perspective
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/random.hpp>
#include <glm/gtx/easing.hpp>
#include <glm/gtx/matrix_decompose.hpp>
