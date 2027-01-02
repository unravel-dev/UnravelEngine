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

/// The space of a directional light: offsets from the cascades' origin along the light's axes, z the way it shines.
struct cascade_light_space
{
    /// The way the light shines.
    math::vec3 direction{0.0f};
    math::mat4 view{1.0f};
    /// The cascades' origin along those axes, in double: grids that are fixed there are fixed to the world wherever the origin is.
    double origin[3] = {0.0, 0.0, 0.0};
};

/// What a cascade is drawn for.
struct held_cascade
{
    /// The light as it stood when the cascade was placed: the space of @ref crop and @ref left_out.
    cascade_light_space light;
    cascade_crop crop;
    /// The part of the cascade before it that this one leaves to that, a box of light space from the origin: receivers of a caster
    /// that lies whole in it read that cascade. The first one leaves out nothing.
    math::bbox left_out;
    /// The view that its casters are to reach; none while the camera's own is used.
    held_view seen;
    /// Another number whenever one of these changed, or the camera's view while none is held.
    std::uint64_t serial = 0;
};

/**
 * @brief The cascades of a directional light, each held as it was placed for as long as it serves the camera and the light: its map
 * stays the same meanwhile, so it need not be drawn again.
 *
 * A cascade serves while receivers read the section of the view it is for (place_cascades) from its crop, while the view its
 * casters are to reach holds the camera's, while what it leaves to the cascade before it lies in that one, and while the light
 * turned too little for the edges of its shadows to step by what shows. One that no longer does is placed anew, ahead of the camera,
 * so it serves for longer. In a frame in which all of them serve, the one that will the least longer is placed anew early: seldom
 * are two drawn in one frame.
 */
class ENGINE_EXPORT held_cascades
{
public:
    /**
     * @brief Places those of the cascades anew that do not serve @p cam and a light that shines along @p light_direction. All of them
     *        when @p settings or @p origin changed.
     * @param origin What the cascades take offsets from.
     * @param keeps_maps Whether a map is kept while its cascade is. Without that each follows the light's every turn, and else its
     *        casters are picked for a view wider than the camera's (held_view), unless the light turns too fast to keep it.
     */
    void update(const cascade_settings& settings,
                const math::vec3& origin,
                const math::vec3& light_direction,
                const camera& cam,
                bool keeps_maps);

    auto get_count() const -> std::uint32_t
    {
        return count_;
    }
    auto get(std::uint32_t index) const -> const held_cascade&
    {
        return cascades_[index];
    }

private:
    /// The cascades placed for a camera and the light as it stands.
    struct placed_cascades
    {
        cascade_light_space light;
        cascade_placement_input input;
        cascade_placement placement;
    };
    /// How a held cascade still fits.
    struct held_fit
    {
        /// It as it would be placed now, in the space of the light it is held for.
        cascade_crop placed;
        /// The share left of what it may be off, 1 where it is as it would be placed: negative where it no longer serves, and 0 where
        /// another would serve better.
        double left = -1.0;
        /// Whether its casters are to be picked for a wider view than the camera's.
        bool holds_view = false;
    };
    using held_fits = std::array<held_fit, max_cascade_count>;

    /// Notes how fast the light turns.
    void note_turn(const math::vec3& light_direction);
    auto make_input(const cascade_light_space& light, const camera& cam) const -> cascade_placement_input;
    /// How each cascade fits, where @p now has them as they would be placed.
    auto get_fits(const placed_cascades& now, const camera& cam, bool keeps_maps) const -> held_fits;
    /// Which of the @p count cascades to place anew, a bit each.
    static auto find_due(const held_fits& fits, std::uint32_t count) -> std::uint32_t;
    /// Whether what cascade @p index leaves to the one before it no longer lies in that one.
    auto is_left_out_due(std::uint32_t index) const -> bool;
    /// Places cascade @p index as in @p now, or ahead of that when it is held.
    void renew(std::uint32_t index, const placed_cascades& now, const held_fit& fit, const camera& cam);

    std::array<held_cascade, max_cascade_count> cascades_;
    /// None are held while 0.
    std::uint32_t count_ = 0;
    /// What they were placed for last.
    cascade_settings settings_;
    math::vec3 origin_{0.0f};
    math::vec3 light_direction_{0.0f};
    math::mat4 camera_view_proj_{1.0f};
    /// How far the light turns an update, in radians: 0 once it stands still.
    double turn_ = 0.0;
    /// The updates between its last two turns, and those since the last one.
    std::uint32_t turn_gap_ = 1;
    std::uint32_t still_updates_ = 0;
    /// The last serial given out.
    std::uint64_t serial_ = 0;
};

} // namespace shadow
} // namespace unravel
