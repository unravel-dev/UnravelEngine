#pragma once

#include <bgfx/bgfx.h>
#include <math/math.h>

#include <cstdint>
#include <functional>
#include <string>

namespace unravel
{
class material;
class gpu_program;

/**
 * @brief One shadow view a source that draws its own shadow draws into (shadow_geometry_source::submit_own_shadow).
 */
struct shadow_own_draw
{
    bgfx::ViewId view = 0;
    /// The render state and stencil the shadow map gives.
    uint64_t state = 0;
    uint32_t stencil = 0;
    /// The depth is stored linear, and as variance (VSM).
    bool linear = false;
    bool vsm = false;
    /// The light's face the view renders (a directional light's cascade), and every face's world frustum.
    uint8_t face = 0;
    uint8_t face_count = 0;
    const math::frustum* faces = nullptr;
    /// For a directional light's cascades, the part of each in which a caster held whole is left out of the farther ones
    /// (get_cascade_nesting). Null for faces that do not nest. Only for a source that says so (leaves_out_nested).
    const math::frustum* nesting_faces = nullptr;
    /// The light whose faces these are, the same for each of its faces in a frame.
    const void* light = nullptr;
    /// The faces the caster draws into this frame, a bit a face: a face whose cached map is kept draws nothing.
    uint8_t drawn_faces = 0xff;
    /**
     * @brief Begins the program a caster drawn with vs_deferred_geom's @p vertex_variant draws @p mat with in this
     * view: the material's own shadow caster when it clips or moves its shadow, else the pack-depth program of that
     * variant. Null while neither can draw yet.
     */
    std::function<gpu_program*(const material& mat, const std::string& vertex_variant)> begin_program;
};

/**
 * @class shadow_geometry_source
 * @brief Geometry that casts a shadow without a model or a mesh: the Lines and Trails one material draws, a tile of
 * a terrain, a Foliage component's plants.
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

    /// Whether submit_own_shadow leaves out parts of the source by shadow_own_draw::nesting_faces: a cached cascade is then
    /// drawn again when they move.
    [[nodiscard]] virtual auto leaves_out_nested() const -> bool
    {
        return false;
    }

    /**
     * @brief Draws the shadow into @p draw's view with the source's own programs.
     * @return Whether it drew: false while its programs are not ready, so the shadow map draws again.
     */
    [[nodiscard]] virtual auto submit_own_shadow(const shadow_own_draw& draw) const -> bool
    {
        (void)draw;
        return false;
    }
};

} // namespace unravel
