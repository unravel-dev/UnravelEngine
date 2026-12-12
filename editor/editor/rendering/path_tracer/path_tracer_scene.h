#pragma once

#include "path_tracer_mesh.h"

#include <engine/layers/layer_mask.h>
#include <engine/rendering/material.h>
#include <math/math.h>

#include <bgfx/bgfx.h>
#include <context/context.hpp>
#include <threadpp/thread_pool.h>

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{
struct scene;
class mesh;

/**
 * @brief Where the path tracer's scene data lies in its four buffers: the words of the header the instance words
 *        start with. Mirrored by PT_HEADER_* in path_tracer/pt_scene.sh.
 */
namespace pt_header
{
enum : uint32_t
{
    /// Instance words: the top tree's child words, four per node (its bounds start the instance rows).
    tlas_children = 0,
    /// Instance rows: the instances' matrices, six rows each (object to world, then world to object).
    instance_rows,
    /// Instance words: the instances' records, pt_instance_words each.
    instance_records,
    /// Geometry words: each geometry's record, pt_geometry_words each.
    geometry_records,
    /// Geometry words: the triangles, three vertex indices each.
    indices,
    /// Geometry words: the vertices, pt_vertex_words each.
    vertices,
    /// Geometry words: the blocks' triangles, four each (their nodes' child words start the geometry words).
    block_triangles,
    /// Geometry rows: the blocks' corners, nine rows each (their nodes' bounds start the geometry rows).
    block_corners,
    /// How many instances there are.
    instance_count,
    /// Words the header takes.
    words = 16,
};
} // namespace pt_header

/// Words of an instance record: its geometry, its material slot, its sides (pt_sides) and its flags (pt_instance_flags).
constexpr uint32_t pt_instance_words = 4;

/// What an instance's flags say of it. Mirrored by PT_INSTANCE_* in path_tracer/pt_scene.sh.
namespace pt_instance_flags
{
enum : uint32_t
{
    /// The lights' shadow rays pass it: its material casts no shadow in the raster either (a Dithered surface, a
    /// surface of the translucency pass that casts none). The sky's meet it, as the rays scattered toward the sky do.
    casts_no_shadow = 1u << 0,
    /// Its material decides at each hit whether it stops a shadow ray, as its shadow caster clips or dithers in the
    /// raster: by its Opacity Mask (a Discard node's included), a Dithered surface's alpha, or a see-through surface's
    /// Opacity.
    shadow_decided = 1u << 1,
    /// The first of the three bits that hold how its surface blends (pt_blend).
    blend_shift = 2,
};
} // namespace pt_instance_flags

/**
 * @brief How an instance's surface blends over what is behind it, by its material's Blend Mode: Opaque and Dithered
 *        surfaces cover it where they are not clipped, the translucency pass's blend. Mirrored by PT_BLEND_* in
 *        path_tracer/pt_scene.sh.
 */
namespace pt_blend
{
enum : uint32_t
{
    opaque = 0,
    translucent = 1,
    premultiplied = 2,
    additive = 3,
    modulate = 4,
};
} // namespace pt_blend

/// The flags (pt_instance_flags) of an instance drawn with @p mat; null draws the default surface.
auto pt_get_instance_flags(const material* mat) -> uint32_t;

/**
 * @brief Which sides of its triangles a path's rays hit an instance from, by its material's culling and the mesh's own
 *        winding; shadow rays hit both.
 *        Mirrored by PT_SIDES_* in path_tracer/pt_scene.sh.
 */
namespace pt_sides
{
enum : uint32_t
{
    /// Two-sided materials.
    both = 0,
    /// The side the triangle's corners wind clockwise around, in the mesh's own space: its front faces.
    front = 1,
    /// The other side, for materials that cull front faces.
    back = 2,
};
} // namespace pt_sides
/// Words of a geometry record: its first node, first block, first vertex and first triangle, then four unused.
constexpr uint32_t pt_geometry_words = 8;
/// Rows of an instance's matrices: object to world, then world to object, three rows of a 3x4 matrix each.
constexpr uint32_t pt_instance_rows = 6;

/**
 * @brief The scene as the path tracer traces it: a two-level tree over the first LOD of every model, in four GPU
 *        buffers.
 *
 * Each submesh of a mesh is a geometry with a tree of its own. The first time a model shows the mesh, the thread pool
 * reads its trees from the file beside its compiled mesh (load_or_build_pt_mesh), or builds them and writes that file
 * for the next time. Each placement of a submesh is an instance in the top tree, rebuilt when an instance moves, comes
 * or goes.
 * Skinned submeshes, models whose mesh is not loaded and meshes still building are left out until they can be traced.
 */
class path_tracer_scene
{
public:
    path_tracer_scene() = default;
    ~path_tracer_scene();
    path_tracer_scene(const path_tracer_scene&) = delete;
    auto operator=(const path_tracer_scene&) -> path_tracer_scene& = delete;

    /**
     * @brief Brings the buffers up to date with the models of @p scn on the layers of @p render_mask: starts the trees
     *        of meshes it has not built, takes the ones built since, and uploads what changed. Main thread, once a
     *        frame before anything traces.
     */
    void update(rtti::context& ctx, scene& scn, const layer_mask& render_mask);

    /// Releases the buffers and forgets every mesh.
    void clear();

    /// Whether the buffers hold a scene, even an empty one: bind() binds something then.
    auto is_ready() const -> bool;

    /// Meshes whose trees are still being built.
    auto get_building_meshes() const -> uint32_t;

    /// Instances the top tree holds.
    auto get_instance_count() const -> uint32_t;

    /// Changes whenever update uploads something new: an image traced at another revision shows another scene.
    auto get_revision() const -> uint64_t;

    /**
     * @brief Binds the geometry rows and words, then the instance rows and words, at @p first_stage and the three
     *        stages after it, for the next dispatch or draw.
     */
    void bind(uint8_t first_stage) const;

    /// The material of each material slot an instance record names, in slot order.
    auto get_materials() const -> const std::vector<material::sptr>&;

private:
    /// A mesh's trees, once built, and where its data lies in the geometry buffers.
    struct mesh_entry
    {
        /// Kept alive while it is built and traced.
        std::shared_ptr<mesh> source;
        tpp::shared_future<std::shared_ptr<const pt_mesh>> job;
        std::shared_ptr<const pt_mesh> built;
        /// The geometry record of its first submesh; one per submesh follows.
        uint32_t first_geometry = 0;
        bool is_used = false;
    };

    /// A placement of a submesh, as the top tree holds it.
    struct instance
    {
        const mesh_entry* source = nullptr;
        uint32_t submesh = 0;
        uint32_t material_slot = 0;
        /// pt_sides.
        uint32_t sides = pt_sides::both;
        /// pt_instance_flags.
        uint32_t flags = 0;
        math::mat4 world{1.0f};
        math::bbox bounds;
    };

    static auto is_building(const mesh_entry& entry) -> bool;
    void collect_instances(rtti::context& ctx, scene& scn, const layer_mask& render_mask);
    void take_built_meshes();
    void drop_unused_meshes();
    void upload_geometry();
    void upload_instances();
    auto get_material_slot(const material::sptr& mat) -> uint32_t;

    std::unordered_map<const mesh*, mesh_entry> meshes_;
    std::vector<instance> instances_;
    std::vector<material::sptr> materials_;
    std::unordered_map<const material*, uint32_t> material_slots_;
    /// The geometry buffers no longer hold what meshes_ has built.
    bool is_geometry_dirty_ = true;
    /// What the instance buffers hold (a hash of instances_), to upload only a change.
    std::size_t instance_hash_ = 0;
    /// The instance buffers no longer match the geometry buffers' layout, whatever the hash says.
    bool is_instance_upload_due_ = true;
    uint64_t revision_ = 0;

    bgfx::VertexBufferHandle geometry_rows_{bgfx::kInvalidHandle};
    bgfx::IndexBufferHandle geometry_words_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle instance_rows_{bgfx::kInvalidHandle};
    bgfx::IndexBufferHandle instance_words_{bgfx::kInvalidHandle};
    /// What the next instance upload writes into its header from the geometry upload.
    std::array<uint32_t, pt_header::words> geometry_header_{};
};

} // namespace unravel
