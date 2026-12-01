#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_cull_constants.h>

#include <math/math.h>

#include <bgfx/bgfx.h>
#include <hpp/optional.hpp>

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace unravel
{

class foliage_gpu_store;
class foliage_store;
struct foliage_cell_info;
struct foliage_view_draw;

/**
 * @brief One Foliage component as a builder over an area of the scene reads its plants (the GI canopy volume, the far
 * canopy map), whatever a camera sees of it: its plants and their cells, where they stand, its GPU store, its density
 * and the plants hidden at run time. The pointers are the foliage system's for the frame it was made in
 * (collect_foliage), not for longer.
 */
struct foliage_area_source
{
    const foliage_store* store = nullptr;
    const std::vector<foliage_cell_info>* cells = nullptr;
    /// The GPU index of each cell's first plant; null counts them in order.
    const std::vector<uint32_t>* cell_first = nullptr;
    math::mat4 world{1.0f};
    const foliage_gpu_store* gpu = nullptr;
    /// foliage_component::get_density_scale: plants whose thinning rank is not below it are left out.
    float density = 1.0f;
    /// The ids hidden at run time (felled trees), or null.
    const std::unordered_set<uint32_t>* hidden = nullptr;
};

/// The source of the component @p draw was prepared from (foliage_system::prepare), or none while its plants are not
/// in a GPU store the kernels read as a buffer, or its density leaves none.
ENGINE_EXPORT auto make_foliage_area_source(const foliage_view_draw& draw) -> hpp::optional<foliage_area_source>;

/// What of @p source a build reads that can change from frame to frame without a new plan: its density and its hidden
/// plants, whatever their order.
ENGINE_EXPORT auto get_foliage_area_draw_key(const foliage_area_source& source) -> uint64_t;

/// @p source's hidden ids, ascending for a kernel's binary search.
ENGINE_EXPORT auto get_foliage_area_sorted_hidden(const foliage_area_source& source) -> std::vector<uint32_t>;

/// A table a builder's kernel reads (BUFFER_RO of uints), made from the @p size bytes at @p data for one build, one 0
/// when it is empty (a binding needs an entry); the caller destroys it after its dispatch, which bgfx defers until the
/// frame has rendered.
ENGINE_EXPORT auto make_foliage_area_table(const void* data, uint32_t size) -> bgfx::IndexBufferHandle;

/// make_foliage_area_table of @p data.
template<typename T>
auto make_foliage_area_table(const std::vector<T>& data) -> bgfx::IndexBufferHandle
{
    return make_foliage_area_table(data.data(), uint32_t(data.size() * sizeof(T)));
}

/**
 * @brief The minimum corner of a box of @p size that follows an eye at @p eye among plants whose canopies span heights
 * @p canopy_low to @p canopy_high (empty when low > high): centred on the eye across, and in height holding every
 * canopy when they fit, else centred on the eye within them; moved in steps of @p snap. The box @p held a builder has
 * stays on each axis while the eye is within half a step past the band of eyes that would choose it, so an eye swaying
 * across a step's edge does not move it every frame.
 */
ENGINE_EXPORT auto get_foliage_area_box_min(const math::vec3& eye,
                                            const math::vec3& size,
                                            float snap,
                                            float canopy_low,
                                            float canopy_high,
                                            const hpp::optional<math::vec3>& held) -> math::vec3;

/// What a source brings to a plan besides its plants: how far a plant of each type at scale 1 reaches from where it
/// stands (by type index, 0 for a type the builder leaves out), and a hash of the rows its kernel reads for its types.
struct foliage_area_types
{
    std::vector<float> reaches;
    uint64_t hash = 0;
};

/**
 * @class foliage_area_plan
 * @brief The plan of a builder's sources over the column of a square across (any height): each source's chunks of the
 * cells whose plants reach it, the heights their plants span and what the chunks hold. Planned again when a source's
 * plants, place, store layout or types change, or the square moves; a build is needed only when what it holds does.
 */
class ENGINE_EXPORT foliage_area_plan
{
public:
    /**
     * @brief Brings the plan up to date for @p sources (with their @p types, by source) over the square at @p corner
     * (x and z) of @p size: plans again only when what it was planned from changed. True when it planned again.
     */
    auto update(const std::vector<foliage_area_source>& sources,
                const std::vector<foliage_area_types>& types,
                const math::vec2& corner,
                const math::vec2& size) -> bool;

    /// Forgets the plan: the next update plans again.
    void reset();

    /// The chunks of source @p index's cells that reach the square, empty for none.
    auto get_chunks(size_t index) const -> const std::vector<foliage_cull_chunk>&;
    /// Whether any source has a chunk.
    auto has_chunks() const -> bool;
    /// The lowest and highest the planned plants reach in world space; low > high for none.
    auto get_low() const -> float
    {
        return low_;
    }
    auto get_high() const -> float
    {
        return high_;
    }
    /// What the chunks hold: their cells' content and places in the GPU stores, the sources' worlds and types' rows,
    /// and the square; 0 for nothing.
    auto get_content() const -> uint64_t
    {
        return content_;
    }

private:
    uint64_t key_ = 0;
    std::vector<std::vector<foliage_cull_chunk>> chunks_;
    float low_ = 1.0f;
    float high_ = 0.0f;
    uint64_t content_ = 0;
};

/**
 * @brief What a build of @p plan for @p sources holds: the plan's content, the box's height @p box_y, the sources'
 * draw keys (those with chunks) and @p kernels (the revisions of the programs that build, folded by the caller); 0
 * when the plan holds nothing.
 */
ENGINE_EXPORT auto make_foliage_area_build_key(const foliage_area_plan& plan,
                                               const std::vector<foliage_area_source>& sources,
                                               float box_y,
                                               uint64_t kernels) -> uint64_t;

} // namespace unravel
