#pragma once

#include <bgfx/bgfx.h>

#include <cstdint>

namespace unravel
{
class material;

/**
 * @class shadow_geometry_source
 * @brief Geometry that casts a shadow without a model or a mesh: the Lines and Trails one material draws, a tile of
 * a terrain.
 *
 * The shadow generator culls it by the world box of its caster entry and draws it once into each shadow view it
 * reaches: with the material's own shadow program when the material clips or moves its shadow, or, for a source that
 * draws its own shadow (draws_own_shadow), through submit_own_shadow.
 */
class shadow_geometry_source
{
public:
    virtual ~shadow_geometry_source() = default;

    /// Sets the geometry's buffers and world transform on the next draw. False, setting nothing, when it has
    /// nothing to draw this frame.
    [[nodiscard]] virtual auto bind_shadow_geometry() const -> bool = 0;

    /// The material whose mask clips the shadow. The geometry casts from both of its sides.
    [[nodiscard]] virtual auto get_shadow_material() const -> const material& = 0;

    /// What the shadow draws, as a key: a cached shadow map is reused while it does not change.
    [[nodiscard]] virtual auto get_shadow_key() const -> uint64_t = 0;

    /// Whether the source draws its shadow with its own programs (submit_own_shadow), as a terrain's vertices come
    /// from its heights, rather than through bind_shadow_geometry and the material's programs.
    [[nodiscard]] virtual auto draws_own_shadow() const -> bool
    {
        return false;
    }

    /**
     * @brief Draws the shadow into @p view with the source's own programs, under the render @p state and @p stencil
     * the shadow map gives, its depth stored linear when @p linear is set and as variance (VSM) when @p vsm is.
     * @return Whether it drew: false while its programs are not ready, so the shadow map draws again.
     */
    [[nodiscard]] virtual auto submit_own_shadow(bgfx::ViewId view, uint64_t state, uint32_t stencil, bool linear, bool vsm) const
        -> bool
    {
        (void)view;
        (void)state;
        (void)stencil;
        (void)linear;
        (void)vsm;
        return false;
    }
};

} // namespace unravel
