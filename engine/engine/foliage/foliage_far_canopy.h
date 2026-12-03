#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_area.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <context/context.hpp>
#include <graphics/texture.h>
#include <math/math.h>

#include <bgfx/bgfx.h>
#include <hpp/optional.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

class mesh;
struct foliage_select_type;
struct foliage_type;
struct foliage_view_draw;

/// The far canopy map: texels along each side, their edge in metres, and the step its square moves by.
constexpr uint32_t FOLIAGE_FAR_CANOPY_SIZE = 1024;
constexpr float FOLIAGE_FAR_CANOPY_TEXEL = 8.0f;
constexpr float FOLIAGE_FAR_CANOPY_SNAP = 256.0f;
/// Cells along each side of the far canopy's cover (foliage_far_canopy_cover).
constexpr uint32_t FOLIAGE_FAR_CANOPY_COVER = 64;

/**
 * @brief What the far canopy splat reads of a type (cs_foliage_far_canopy.eshader): its plant's colour from afar, its
 * crown's radius across and its top above the root at scale 1, its cull distance per unit of the view's focal at scale
 * 1 (the radius the culling measures over its Cull Screen Size), its Max Distance (0 for none) and its Fade Width. A
 * crown radius of 0 leaves the type out.
 */
struct foliage_far_canopy_type
{
    math::vec3 colour{0.0f};
    float crown_radius = 0.0f;
    float crown_top = 0.0f;
    float reach = 0.0f;
    float max_distance = 0.0f;
    float fade_width = 0.0f;
};

/**
 * @brief The far canopy's view of a type: @p type's Far Canopy and baked far colour, the box of its plant's crown at
 * scale 1 @p crown (get_foliage_far_canopy_crown) and the cull sizes @p select prepared. Out (a crown radius of 0)
 * unless it draws an impostor with Far Canopy on and a baked colour, and its plants have a cull size.
 */
ENGINE_EXPORT auto make_foliage_far_canopy_type(const foliage_type& type, const foliage_select_type& select, const math::bbox& crown)
    -> foliage_far_canopy_type;

/// The box of the crown of a plant of @p mesh at scale 1: its canopy's (mesh::get_canopy_bounds), empty for a mesh
/// without leaf cards (mesh::get_canopy_leaf_area), such as a rock's.
ENGINE_EXPORT auto get_foliage_far_canopy_crown(const mesh& mesh) -> math::bbox;

/**
 * @brief How much of the far canopy shows at @p distance where its plants vanish at @p reach and start to fade at
 * @p start (per unit of the view's focal: the means of a texel's plants by crown area) and are cut at @p max_distance
 * (0 for none), for a view of focal @p focal: 0 until they start to fade, 1 once they are gone or past the max
 * distance; for plants of one size, the exact complement of their own fade (foliage_lod_table::choose). The shell's
 * far_canopy_weight (foliage/foliage_far_canopy.sh) is the same.
 */
ENGINE_EXPORT auto get_foliage_far_canopy_weight(float reach, float start, float max_distance, float focal, float distance) -> float;

/// One Foliage component as the far canopy reads it (foliage_area_source), with its types by type index and its
/// distance scale (foliage_component::get_distance_scale).
struct foliage_far_canopy_source
{
    foliage_area_source area;
    std::vector<foliage_far_canopy_type> types;
    float distance_scale = 1.0f;
};

/// The source of the component @p draw was prepared from (make_foliage_area_source), or none when no type of it joins
/// the far canopy.
ENGINE_EXPORT auto make_foliage_far_canopy_source(const foliage_view_draw& draw) -> hpp::optional<foliage_far_canopy_source>;

/// What the shell reads (foliage/foliage_far_canopy.sh): the map's textures and the square they cover. No textures
/// for none.
struct foliage_far_canopy_map
{
    /// RGBA16F, each times the crowns' coverage: their linear colour, and the coverage.
    gfx::texture::ptr color;
    /// RGBA16F, each times the crowns' coverage: their top, mean cull reach, mean fade start, and an inverse of their
    /// greatest max distance (0 for none).
    gfx::texture::ptr params;
    /// The square's minimum corner in world x and z, and its edge in metres.
    math::vec2 corner{0.0f};
    float size = 0.0f;
};

/**
 * @brief Where in a far canopy map's square the shell can show, on a coarse grid of FOLIAGE_FAR_CANOPY_COVER cells a
 * side: per cell, the least reach per unit of the view's focal at which a plant there starts to fade, and the least
 * max distance of its plants (infinite for none of either). The shell draws only the terrain patches it can show on.
 */
struct foliage_far_canopy_cover
{
    std::vector<float> start;
    std::vector<float> cap;
    /// The square's minimum corner in world x and z, and its edge in metres.
    math::vec2 corner{0.0f};
    float size = 0.0f;
};

/**
 * @brief The cover of a far canopy map over the square at @p corner of edge @p size for @p sources as @p plan planned
 * them: per cell, the least fade start of the plants of the planned sources' cells whose boxes, grown by their crowns
 * and two texels, overlap it, and the least max distance among them. Wider than the shell shows, never narrower.
 */
ENGINE_EXPORT auto make_foliage_far_canopy_cover(const std::vector<foliage_far_canopy_source>& sources,
                                                 const foliage_area_plan& plan,
                                                 const math::vec2& corner,
                                                 float size) -> foliage_far_canopy_cover;

/// Whether the far canopy can show anywhere in the world box @p bounds for an eye at @p eye in a view of focal
/// @p focal: some cell of @p cover the box overlaps holds a plant that has started to fade, or is past its max
/// distance, at the box's farthest point.
ENGINE_EXPORT auto can_show_foliage_far_canopy(const foliage_far_canopy_cover& cover, const math::bbox& bounds, const math::vec3& eye, float focal)
    -> bool;

/**
 * @class foliage_far_canopy_cache
 * @brief A camera's far canopy map (foliage_far_canopy_map) and its cover, which foliage_far_canopy_builder fills: one a
 * render view, kept between frames.
 */
class ENGINE_EXPORT foliage_far_canopy_cache
{
public:
    /// The map, or none while no plant of the view joins the far canopy.
    auto get_map() const -> const foliage_far_canopy_map&
    {
        return map_;
    }

    /// Where the map's shell can show, from the plan the map was built from.
    auto get_cover() const -> const foliage_far_canopy_cover&
    {
        return cover_;
    }

    /// What the map holds (make_foliage_area_build_key); 0 while it holds nothing.
    auto get_key() const -> uint64_t
    {
        return key_;
    }

private:
    friend class foliage_far_canopy_builder;

    foliage_far_canopy_map map_;
    foliage_far_canopy_cover cover_;
    /// What the map holds (make_foliage_area_build_key); 0 for nothing.
    uint64_t key_ = 0;
    foliage_area_plan plan_;
    /// The square last chosen, held while the eye stays near it (get_foliage_area_box_min).
    hpp::optional<math::vec3> box_min_;
};

/**
 * @class foliage_far_canopy_builder
 * @brief Fills a camera's foliage_far_canopy_cache from the scene's Foliage components with types in the far canopy
 * (foliage/cs_foliage_far_canopy.eshader): clears the sums, adds each plant's crown to the texels it covers, then
 * turns the sums into the map. Builds only when the square or the plants in it change, with buffers that last one
 * build. Runs where render_feature::foliage_far_canopy does.
 */
class ENGINE_EXPORT foliage_far_canopy_builder
{
public:
    /// A builder without kernels: init loads them.
    foliage_far_canopy_builder();
    /// Releases the kernels (release).
    ~foliage_far_canopy_builder();

    /// Loads the kernels where the far canopy runs; elsewhere it gets none and builds nothing.
    auto init(rtti::context& ctx) -> bool;
    /// Releases the kernels; the maps built keep their textures until they go.
    void release();

    /**
     * @brief Brings @p cache up to date for an eye at @p eye among @p sources: dispatches a build into views of its own
     * when its square or plants changed. A cache no crown reaches holds no map and costs nothing.
     */
    void update(foliage_far_canopy_cache& cache, const std::vector<foliage_far_canopy_source>& sources, const math::vec3& eye);

private:
    struct programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_foliage_far_canopy_grid;
        gfx::program::uniform_ptr u_foliage_far_canopy_box;
        gfx::program::uniform_ptr u_foliage_far_canopy_world;
        gfx::program::uniform_ptr u_foliage_far_canopy_params;
        gfx::program::uniform_ptr u_foliage_far_canopy_source;
        gfx::program::uniform_ptr u_foliage_far_canopy_scale;
        std::unique_ptr<gpu_program> splat;
        std::unique_ptr<gpu_program> resolve;
    };

    /// Whether the kernels can run this frame.
    auto can_build() const -> bool;
    /// The revisions of the kernels, folded: a kernel loaded again builds again.
    auto get_kernels_revision() const -> uint64_t;
    /// Builds @p cache's map from @p sources over the square at @p corner: the sums, the splat of every planned source,
    /// the resolve.
    void build(foliage_far_canopy_cache& cache, const std::vector<foliage_far_canopy_source>& sources, const math::vec2& corner);
    /// The splat of the planned chunks @p chunks of @p source into @p sums, the square's corner at @p corner.
    void dispatch_splat(bgfx::ViewId view,
                        const foliage_far_canopy_source& source,
                        const std::vector<foliage_cull_chunk>& chunks,
                        bgfx::DynamicIndexBufferHandle sums,
                        const math::vec2& corner);
    /// Turns @p sums into @p map's textures.
    void dispatch_resolve(const foliage_far_canopy_map& map, bgfx::DynamicIndexBufferHandle sums);

    programs programs_;
    buffer_clear clear_;
    bool is_supported_ = false;
};

} // namespace unravel
