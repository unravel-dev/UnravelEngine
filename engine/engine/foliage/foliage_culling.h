#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_cull_constants.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>

#include <math/math.h>

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

namespace unravel
{
struct foliage_interaction;

/// A type standing in a cell: its largest scale there, which bounds how far its plants reach past the cell's box and
/// how far away they are still drawn, its smallest, and how many of its plants the cell holds.
struct foliage_cell_type
{
    uint16_t type = 0;
    float max_scale = 0.0f;
    float min_scale = 0.0f;
    uint32_t count = 0;
};

/// What the culling needs of a cell beyond its box: the types standing in it.
struct foliage_cell_info
{
    /// foliage_store::get_cell_hash of the cell this was made from.
    uint64_t hash = 0;
    std::vector<foliage_cell_type> types;
};

/// The info of cell @p cell of @p store.
ENGINE_EXPORT auto make_foliage_cell_info(const foliage_store& store, size_t cell) -> foliage_cell_info;

/// The distance from @p point to the farthest corner of @p box.
inline auto get_foliage_farthest_from_box(const math::vec3& point, const math::bbox& box) -> float
{
    return math::length(math::max(math::abs(point - box.min), math::abs(point - box.max)));
}

/// A type as the culling sees it, prepared once a frame from its asset and mesh.
struct foliage_select_type
{
    /// Its mesh is loaded: plants of a type that is not are skipped.
    bool is_drawn = false;
    foliage_lod_table lods;
    /// The centre of the mesh's full-detail bounds (mesh::get_detail_bounds) and the length of their half extents: the
    /// sphere its size on screen is measured by.
    math::vec3 center{0.0f};
    float radius = 0.0f;
    /// Half the full-detail box across the ground (the larger of its x and z) and half its height: the plant a body
    /// reaches into (get_foliage_interaction_bend). Both 0 for a type filled without set_bounds.
    math::vec2 half_size{0.0f};
    /// The radius about center of the sphere that holds every level of the mesh (mesh::get_bounds): coarser levels
    /// that grow their pieces reach past the full-detail one, and the frustum and the cells test all of them.
    float cull_radius = 0.0f;
    /// Metres per unit of the plant's scale its vertices can swing past its sphere in the wind blowing now
    /// (get_foliage_sway_margin): the sphere it is culled by grows by as much.
    float sway_margin = 0.0f;
    /// Metres a World Position Offset of its materials can move its vertices past its sphere, whatever the plant's
    /// scale and the component's (their largest Max World Position Offset): the sphere it is culled by and the boxes
    /// that hold it grow by as much, in the world.
    float offset_margin = 0.0f;
    /// 0 to 1: how far bodies lay its plants over while they bend plants (get_foliage_type_interaction through
    /// foliage_type_draw::sway, apply_foliage_wind); 0 works out no bend for them.
    float interaction = 0.0f;
    float max_distance = 0.0f;
    bool casts_shadows = false;
    float shadow_distance = 0.0f;

    /// The radius about center of the sphere that holds every level: cull_radius, never less than radius (a type filled
    /// without set_bounds is culled by the sphere it is measured by).
    auto get_cull_radius() const -> float
    {
        return std::max(cull_radius, radius);
    }

    /// The half width and half height a body reaches into, the plant standing upright: half_size (the sphere it is
    /// measured by for a type filled without set_bounds), its width grown by center's offset off the plant's up axis, on
    /// which the plant's centre is placed.
    auto get_interaction_half_size() const -> math::vec2
    {
        const math::vec2 box = half_size.x > 0.0f ? half_size : math::vec2(radius);
        return math::vec2(box.x + std::sqrt(center.x * center.x + center.z * center.z), box.y);
    }

    /// Metres per unit of the plant's scale its vertices reach from its origin, at any level, standing still.
    auto get_reach() const -> float
    {
        return get_cull_radius() + math::length(center);
    }

    /// get_reach and how far the wind blowing now swings the vertices past it (sway_margin): what a cell's box and a
    /// caster's box grow by, as a plant's own sphere does.
    auto get_swaying_reach() const -> float
    {
        return get_reach() + std::max(sway_margin, 0.0f);
    }

    /// Sets center, radius, half_size and cull_radius from the mesh's full-detail box @p detail and the box of every level
    /// @p every_level (mesh::get_detail_bounds, mesh::get_bounds).
    void set_bounds(const math::bbox& detail, const math::bbox& every_level)
    {
        center = detail.get_center();
        const math::vec3 extents = detail.get_extents();
        radius = math::length(extents);
        half_size = math::vec2(std::max(extents.x, extents.z), extents.y);
        cull_radius = get_foliage_farthest_from_box(center, every_level);
    }
};

/// One component's plants as the culling reads them.
struct foliage_select_input
{
    const foliage_store* store = nullptr;
    /// make_foliage_cell_info of every cell of the store, in its order.
    const std::vector<foliage_cell_info>* cells = nullptr;
    /// Component space to world.
    math::mat4 world{1.0f};
    /// The palette, by type index.
    std::vector<foliage_select_type> types;
    /// foliage_component::get_density_scale: plants whose thinning rank is not below it are left out.
    float density = 1.0f;
    /// foliage_component::get_distance_scale.
    float distance_scale = 1.0f;
    /// Ids hidden at run time; null for none.
    const std::unordered_set<uint32_t>* hidden = nullptr;
    /// The index of each cell's first instance in the GPU store; null counts the instances of the cells in order.
    const std::vector<uint32_t>* cell_first = nullptr;
    /// How the bodies bend the plants this frame (foliage_interactors); null, or one without stamps, bends none.
    const foliage_interaction* interaction = nullptr;
};

/// The half width and half height a body reaches into of a plant whose upright ones are @p half_size, standing with an
/// up axis whose height is @p upright (1 upright, 0 on its side): a wide plant tilted on a slope lifts its far side
/// above its upright top (cs_foliage_cull's foliage_interaction_half_size).
inline auto get_foliage_interaction_half_size(const math::vec2& half_size, float upright) -> math::vec2
{
    const float cosine = std::clamp(std::abs(upright), 0.0f, 1.0f);
    const float sine = std::sqrt(1.0f - cosine * cosine);
    return math::vec2(half_size.x, cosine * half_size.y + sine * half_size.x);
}

/// The larger focal scale of @p projection (max of |P[0][0]| and |P[1][1]|): what turns a sphere's radius and distance
/// into its screen size (foliage_select_view::focal).
inline auto get_foliage_projection_focal(const math::mat4& projection) -> float
{
    return std::max(std::abs(projection[0][0]), std::abs(projection[1][1]));
}

/// The camera a selection is made for.
struct foliage_select_view
{
    /// World position of the eye.
    math::vec3 eye{0.0f};
    /// The larger of the projection's |P[0][0]| and |P[1][1]|.
    float focal = 1.0f;
    /// The view's world frustum; null tests no frustum.
    const math::frustum* frustum = nullptr;
};

/// The light's faces a shadow selection draws into: their world frustums, nested as a directional light's cascades
/// are (a plant wholly inside a nearer cascade less its edge band is left out of the farther ones, as the receivers
/// read the smallest that holds them inside that band).
struct foliage_shadow_faces
{
    const math::frustum* frustums = nullptr;
    uint8_t count = 0;
    /// Each face less the band at its edges, for faces that nest; null for faces that do not.
    const math::frustum* nesting = nullptr;
    /// How far that band reaches in from each side of each face, in metres, for the GPU cull; null for none.
    const float* nesting_margins = nullptr;
    /// Levels coarser than the camera's view that a shadow draws, as models' shadows do (the shadow LOD bias).
    uint8_t lod_bias = 0;
    /// The faces to choose plants for, a bit a face: a cached map's faces need none. A cell wholly inside a nearer face
    /// still leaves the farther ones, drawn or not; a plant is tested against the drawn faces alone.
    uint8_t drawn = 0xff;
};

/// What a FOLIAGE vertex shader reads of a drawn plant (i_data0): its index in the GPU store, its dither and how far
/// bodies bend it (pack_foliage_interaction_bend; 0 for none), 16 bytes (bgfx's smallest instance stride). The index
/// travels as two 16-bit halves (x low, z high): a float holds whole numbers exactly only up to 2^24, and a store's
/// indices, its slack included, go past that.
struct foliage_gpu_record
{
    float index_low = 0.0f;
    float param = 0.0f;
    float index_high = 0.0f;
    float bend = 0.0f;
};
static_assert(sizeof(foliage_gpu_record) == 16, "an instance of bgfx's instance data buffers is 16 bytes or more");

/// The record of the plant at @p index of the GPU store, drawn with dither @p param and bent by the packed @p bend.
inline auto make_foliage_gpu_record(uint32_t index, float param, float bend = 0.0f) -> foliage_gpu_record
{
    foliage_gpu_record record;
    record.index_low = float(index & 0xFFFFu);
    record.param = param;
    record.index_high = float(index >> 16u);
    record.bend = bend;
    return record;
}

/// The GPU store index @p record names (foliage_instance.sh reads it the same way).
inline auto get_foliage_record_index(const foliage_gpu_record& record) -> uint32_t
{
    return uint32_t(record.index_low) + (uint32_t(record.index_high) << 16u);
}

/// A run of records drawn together: one type at one level (and, for shadows, one face of the light).
struct foliage_bucket
{
    uint16_t type = 0;
    uint8_t lod = 0;
    uint8_t face = 0;
    uint32_t first = 0;
    uint32_t count = 0;
};

/**
 * @class foliage_selection
 * @brief The plants a view draws, records grouped into buckets, with the scratch lists the selection reuses frame to
 * frame.
 */
class ENGINE_EXPORT foliage_selection
{
public:
    std::vector<foliage_gpu_record> records;
    std::vector<foliage_bucket> buckets;
    /// Cells that passed the cell tests.
    uint32_t visible_cells = 0;
    /// Plants tested one by one: the plants of the visible cells.
    uint32_t tested_instances = 0;

    void clear();

    /// A record before grouping: its bucket key with it.
    struct scratch_record
    {
        uint32_t key = 0;
        uint32_t index = 0;
        float param = 0.0f;
        /// The plant's packed bend (foliage_gpu_record::bend).
        float bend = 0.0f;
    };
    /// One list a visible cell, written by that cell's job alone.
    std::vector<std::vector<scratch_record>> cell_records;
    /// The visible cells, and for shadows each one's face mask.
    std::vector<uint32_t> visible;
    std::vector<uint8_t> face_masks;
    /// For each visible cell, the stamps of the input's interaction that reach its plants
    /// (get_foliage_interaction_mask); empty without one.
    std::vector<uint32_t> interaction_masks;
    std::vector<uint32_t> key_counts;
};

/**
 * @brief The plants of @p input that @p view draws: cells against the frustum and the farthest any of their plants is
 * drawn, then each plant of a visible cell, in parallel jobs over the cells when @p parallel: thinning, the run-time
 * overlay, its distance, its level by its screen size with the dithered transitions and fade-out of
 * foliage_lod_table::choose, and its sphere against the frustum.
 */
ENGINE_EXPORT void select_foliage(const foliage_select_input& input, const foliage_select_view& view, foliage_selection& out, bool parallel);

/// How a view draws one plant: whether it does, and how much wider than its mesh across its own x and z (the widening
/// of its type's thinning, foliage_instance.sh; 1 for none).
struct foliage_plant_view
{
    bool is_drawn = false;
    float widening = 1.0f;
};

/**
 * @brief How a view whose eye is at world @p eye, under a projection of focal scale @p focal, draws @p plant of
 * @p input's store (component space), as select_foliage decides it, the frustum aside: drawn when its type is, the
 * plant not thinned at the input's density or hidden, within its type's Max Distance, and large enough on screen for a
 * level its thinning keeps. Reads neither the store nor its cells.
 */
ENGINE_EXPORT auto view_foliage_plant(const foliage_select_input& input, const foliage_placement& plant, const math::vec3& eye, float focal)
    -> foliage_plant_view;

/// The matrix that draws @p plant (component space) widened by @p widening across its own x and z, as
/// foliage_instance.sh does: get_foliage_placement_matrix's, its x and z columns scaled.
ENGINE_EXPORT auto get_foliage_widened_matrix(const foliage_placement& plant, float widening) -> math::mat4;

/**
 * @brief The farthest from the eye, in world metres, that a view under a projection of focal scale @p focal draws a
 * plant of @p input whose scale is at most @p max_scale (the store's largest): each drawn type's Max Distance, and the
 * distance at which its largest plant shrinks to its Cull Screen Size. Infinite for a type limited by neither.
 */
ENGINE_EXPORT auto get_foliage_draw_reach(const foliage_select_input& input, float max_scale, float focal) -> float;

/**
 * @brief The plants of @p input that cast a shadow into @p faces, each at the one level the camera @p view draws it
 * at (foliage_lod_table::choose_single) plus the faces' LOD bias, and within its type's shadow distance of the camera: one pass over the cells
 * for every face, a face mask per cell, then per plant, as select_foliage. Buckets carry their face.
 */
ENGINE_EXPORT void select_foliage_shadows(const foliage_select_input& input,
                                          const foliage_select_view& view,
                                          const foliage_shadow_faces& faces,
                                          foliage_selection& out,
                                          bool parallel);

/**
 * @brief What the GPU cull of one view reads (foliage/cs_foliage_cull.eshader, foliage_cull_constants.h), laid out on
 * the CPU from the visible cells: the chunks of plants to test, each type's numbers, and one run of records a key
 * (make_foliage_run_key) sized for every plant of the visible cells that could reach it, so the kernel's appends never
 * spill into another run and a draw's instances are one range.
 */
struct foliage_gpu_cull_plan
{
    std::vector<foliage_cull_chunk> chunks;
    /// A row a type of the palette, its lengths in the component's world.
    std::vector<foliage_cull_type_row> types;
    /// A run a key, back to back.
    std::vector<foliage_cull_run> runs;
    /// Records the runs hold together.
    uint32_t record_count = 0;
    /// Faces the plan is for: 1 for a camera.
    uint32_t face_count = 1;
    /// Cells that passed the cell tests.
    uint32_t visible_cells = 0;
    /// Plants of the visible cells: what the kernel tests.
    uint32_t tested_instances = 0;

    /// Empties the plan for another view.
    void clear();

    /// The run of key @p key; an empty run past the keys.
    auto get_run(uint32_t key) const -> foliage_cull_run
    {
        return key < runs.size() ? runs[key] : foliage_cull_run{};
    }
};

/// Whether the GPU can cull @p input's plants: it has no plant hidden at run time (the overlay is tested on the CPU).
ENGINE_EXPORT auto can_cull_foliage_on_gpu(const foliage_select_input& input) -> bool;

/// The plan of the GPU cull of @p input's plants for camera @p view: the cells select_foliage keeps, and runs for the
/// levels each cell's plants can be drawn at from its distance.
ENGINE_EXPORT void plan_foliage_gpu_cull(const foliage_select_input& input, const foliage_select_view& view, foliage_gpu_cull_plan& out);

/// The plan of the GPU cull of @p input's shadow casters into @p faces (at most FOLIAGE_CULL_MAX_FACES): the cells and
/// face masks select_foliage_shadows keeps, and runs per face for the levels each cell's plants can cast at.
ENGINE_EXPORT void plan_foliage_gpu_shadow_cull(const foliage_select_input& input,
                                                const foliage_select_view& view,
                                                const foliage_shadow_faces& faces,
                                                foliage_gpu_cull_plan& out);

/// The cells plan_foliage_reaching_box planned: the world box their plants can fill (empty for none) and what they
/// hold, their content (foliage_cell_info::hash) and first GPU indices; 0 for none.
struct foliage_reaching_cells
{
    math::bbox filled;
    uint64_t hash = 0;
};

/**
 * @brief The chunks of the cells of @p store (their infos @p cells, first GPU indices @p cell_first or null to count
 * them in order, placed by @p world) whose plants can reach the world box @p box, into @p out: the cells holding a
 * type of reach @p reaches (by type index: how far a plant of scale 1 reaches from where it stands, in the component's
 * space; 0 for a type left out) grown by it at the cell's largest scale, which overlap the box.
 */
ENGINE_EXPORT auto plan_foliage_reaching_box(const foliage_store& store,
                                             const std::vector<foliage_cell_info>& cells,
                                             const std::vector<uint32_t>* cell_first,
                                             const math::mat4& world,
                                             const math::bbox& box,
                                             const std::vector<float>& reaches,
                                             std::vector<foliage_cull_chunk>& out) -> foliage_reaching_cells;

} // namespace unravel
