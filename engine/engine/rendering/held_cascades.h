#pragma once

#include <engine/engine_export.h>

#include "cascade_placement.h"
#include "held_view.h"

#include <math/math.h>

#include <array>
#include <cstdint>

namespace unravel
{
class camera;

namespace shadow
{

/// What a cascade is drawn for.
struct held_cascade
{
    cascade_crop crop;
    /// The part of the cascade before it that this one leaves to that, a box of light space from the origin: receivers of a caster
    /// that lies whole in it read that cascade. The first one leaves out nothing.
    math::bbox left_out;
    /// The view that its casters are to reach; none while the camera's own is used.
    held_view seen;
    /// Another number whenever one of these changed.
    std::uint64_t serial = 0;
};

/**
 * @brief The cascades of a directional light, each held as it was placed for as long as it serves the camera: its map stays the
 * same meanwhile, so it need not be drawn again.
 *
 * A cascade serves while receivers read the section of the view it is for (place_cascades) from its crop, while the view its
 * casters are to reach holds the camera's, and while what it leaves to the cascade before it lies in that one. One that no longer
 * does is placed anew, ahead of the camera, so it serves for longer. In a frame in which all of them serve, the one that will the
 * least longer is placed anew early: seldom are two drawn in one frame.
 */
class ENGINE_EXPORT held_cascades
{
public:
    /**
     * @brief Places those of the cascades anew that do not serve @p cam, which @p input is of. All of them when the light turned or
     *        anything of the input but where the camera is changed.
     * @param light_direction The way the light shines.
     * @param keeps_maps Whether a map is kept while its cascade is. The casters are then picked for a view wider than the camera's
     *        (held_view), unless the light turns.
     */
    void update(const cascade_placement_input& input, const math::vec3& light_direction, const camera& cam, bool keeps_maps);

    auto get_count() const -> std::uint32_t
    {
        return count_;
    }
    auto get(std::uint32_t index) const -> const held_cascade&
    {
        return cascades_[index];
    }

private:
    /// The cascades to place anew, a bit each, for a view that places them as in @p placed.
    auto find_due(const cascade_placement& placed, const camera& cam, bool holds_view) const -> std::uint32_t;
    /// Places cascade @p index as in @p placed, or ahead of that when it is held.
    void renew(std::uint32_t index, const cascade_crop& placed, const camera& cam, bool holds_view);

    std::array<held_cascade, max_cascade_count> cascades_;
    /// None are held while 0.
    std::uint32_t count_ = 0;
    /// What they were placed for last.
    cascade_placement_input input_;
    math::vec3 light_direction_{0.0f};
    /// The last serial given out.
    std::uint64_t serial_ = 0;
};

} // namespace shadow
} // namespace unravel
