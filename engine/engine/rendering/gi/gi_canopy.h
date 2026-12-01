#pragma once

#include <graphics/texture.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/**
 * @brief The canopy GI rays pass through (gi/gi_canopy.sh): the extinction of plants' leaves in a box around a camera,
 * a texel each, which foliage fills (foliage_gi_canopy_volume). Light carried along a ray keeps exp(-integral of the
 * extinction) of itself, so a forest's floor is not lit as open ground is.
 */
struct gi_canopy
{
    /// The extinction over @ref max_extinction, linear between texel centres (R16), each mip the mean of the finer;
    /// null for none.
    gfx::texture::ptr volume;
    /// The box's minimum corner in world space, and its size.
    math::vec3 box_min{0.0f};
    math::vec3 box_size{1.0f};
    /// The edge of a texel of the finest mip in metres, and the coarsest mip a ray samples.
    float voxel = 1.0f;
    float max_lod = 0.0f;
    /// The lowest and highest the canopies reach in world space: a ray samples only its stretch between them.
    float canopy_low = 0.0f;
    float canopy_high = 0.0f;
    /// The extinction per metre a texel of 1 stands for.
    float max_extinction = 0.0f;
    /// Changes whenever the volume's content does: 0 for none.
    uint64_t revision = 0;
};

} // namespace unravel
