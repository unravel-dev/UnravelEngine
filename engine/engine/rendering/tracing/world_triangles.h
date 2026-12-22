#pragma once
#include <engine/engine_export.h>

#include "world_triangle_rows.h"

#include <engine/layers/layer_mask.h>
#include <engine/rendering/material.h>

#include <bgfx/bgfx.h>
#include <context/context.hpp>
#include <threadpp/thread_pool.h>

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{
struct scene;
class mesh;
class model;
class model_component;

/**
 * @brief The scene's own triangles as rays meet them: RT_BACKEND_TRIANGLES of the tracing library
 *        (tracing/rt_world_triangles.sh). A two-level tree over every model, in three GPU buffers.
 *
 * Each submesh of a mesh has a tree of its own. The first time a model shows the mesh, the thread pool reads its trees
 * from the file beside its compiled mesh (load_or_build_traced_mesh), or builds them and writes that file for the next
 * time; the buffers take the scene up again once every mesh it shows has its trees. Each placement of a submesh is an
 * instance in the top tree, built again when an instance moves, comes or goes. Skinned submeshes and models whose mesh is
 * not loaded are left out.
 *
 * Rays meet each mesh at full detail while all of them fit (get_device_triangle_budget). Past that, meshes give way to
 * those that show larger from the view (choose_triangle_lods): they are traced at a coarser LOD of their own, or left out
 * whole. A mesh without LODs, and a model whose LODs are meshes of their own, has one detail.
 *
 * The owner updates it before anything traces and, while it is ready, binds it for each dispatch that does.
 */
class ENGINE_EXPORT world_triangles
{
public:
    /// What the meshes gave up to fit.
    struct detail_loss
    {
        /// Meshes traced at a coarser LOD, and meshes left out.
        uint32_t simplified_meshes = 0;
        uint32_t left_out_meshes = 0;
        /// What every mesh would take at full detail, and what they take.
        triangle_bytes full;
        triangle_bytes traced;

        auto has_any() const -> bool
        {
            return simplified_meshes > 0 || left_out_meshes > 0;
        }
    };

    world_triangles() = default;
    ~world_triangles();
    world_triangles(const world_triangles&) = delete;
    auto operator=(const world_triangles&) -> world_triangles& = delete;

    /**
     * @brief Brings the buffers up to date with the models of @p scn on the layers of @p render_mask: starts the trees
     *        of meshes it has not built, takes the ones built since, and uploads what changed. Main thread, once a
     *        frame before anything traces.
     * @param view_position Where the rays start from: the meshes that show larger from there keep their detail when not
     *        all fit.
     */
    void update(rtti::context& ctx, scene& scn, const layer_mask& render_mask, const math::vec3& view_position);

    /// Whether the buffers and the materials are those of the scene of the last update; not while trees it needs are still
    /// being built, nor while the geometry's buffers make room for new ones.
    auto is_ready() const -> bool;

    /// Meshes whose trees are still being built.
    auto get_building_meshes() const -> uint32_t;

    /// Instances the top tree holds.
    auto get_instance_count() const -> uint32_t;

    /// What the meshes gave up to fit; nothing while all of them are traced at full detail.
    auto get_detail_loss() const -> const detail_loss&;

    /// Changes whenever update uploads something new: an image traced at another revision shows another scene.
    auto get_revision() const -> uint64_t;

    /// Binds the trees at @p first_stage, the vertices and the instances at the two stages after it
    /// (RT_WORLD_TREES_STAGE), for the next dispatch or draw.
    void bind(uint8_t first_stage) const;

    /// The material of each material slot an instance names, in slot order.
    auto get_materials() const -> const std::vector<material::sptr>&;

private:
    struct mesh_lod
    {
        /// Valid while it is built.
        tpp::shared_future<std::shared_ptr<const traced_mesh>> job;
        std::shared_ptr<const traced_mesh> built;
    };

    /// A mesh the scene shows.
    struct mesh_entry
    {
        /// Kept alive while it is built and traced.
        std::shared_ptr<mesh> source;
        /// Its compiled file, which its trees are kept beside; empty without one.
        fs::path compiled_file;
        /// Its LODs, the most detailed first; the others are built once the scene does not fit at full detail.
        std::vector<mesh_lod> lods;
        /// The LOD the buffers hold, or triangle_lod_left_out.
        uint32_t traced_lod = triangle_lod_left_out;
        /// Its place in the layout.
        size_t place = 0;
        /// Counts up in the order the meshes came, so what is chosen for them never depends on where they lie in memory.
        uint64_t arrival = 0;
        bool is_used = false;
    };

    /// A submesh of a mesh, drawn with a material somewhere in the scene.
    struct placed_submesh
    {
        const mesh_entry* source = nullptr;
        uint32_t submesh = 0;
        uint32_t material_slot = 0;
        math::mat4 world{1.0f};
    };

    /// What rays need to know of a material slot's material.
    struct material_traits
    {
        triangle_sides sides = triangle_sides::front;
        triangle_mask mask = triangle_mask::shadow_caster;
        material_blend_mode blend = material_blend_mode::opaque;
        bool decides = false;
    };

    static void start_build(tpp::thread_pool& pool, mesh_entry& entry, uint32_t lod);
    static auto is_building(const mesh_entry& entry) -> bool;
    static auto get_material_traits(const material* mat) -> material_traits;
    void take_built_meshes();
    void collect_submeshes(rtti::context& ctx, scene& scn, const layer_mask& render_mask);
    auto find_or_add_mesh(tpp::thread_pool& pool, const asset_handle<mesh>& handle) -> mesh_entry*;
    void place_submeshes(const mesh_entry& entry, const model& mdl, const model_component& component, const math::mat4& world);
    void drop_unused_meshes();
    void follow_view(const math::vec3& view_position);
    auto needs_fitting(const triangle_budget& budget) const -> bool;
    auto has_needed_trees(tpp::thread_pool& pool, const triangle_budget& budget) -> bool;
    auto choose_lods(const triangle_budget& budget) -> bool;
    auto make_demands(const std::vector<mesh_entry*>& entries) const -> std::vector<triangle_demand>;
    auto get_full_bytes() const -> triangle_bytes;
    auto get_meshes_by_arrival() -> std::vector<mesh_entry*>;
    auto has_geometry() const -> bool;
    void release_buffers();
    void upload_geometry();
    auto hash_instances() const -> std::size_t;
    auto make_instances() const -> std::vector<triangle_instance>;
    void upload_instances();
    auto get_material_slot(const material::sptr& mat) -> uint32_t;

    std::unordered_map<const mesh*, mesh_entry> meshes_;
    uint64_t arrivals_ = 0;
    std::vector<placed_submesh> submeshes_;
    std::vector<material::sptr> materials_;
    std::vector<material_traits> material_traits_;
    std::unordered_map<const material*, uint32_t> material_slots_;

    /// Meshes, or the trees of their LODs, came or went since the LODs were chosen.
    bool is_fitting_due_ = true;
    /// The bytes the triangles could take when the LODs were chosen.
    uint64_t fitted_bytes_ = 0;
    detail_loss detail_loss_;
    /// The view of the last update and the updates it has held still for.
    math::vec3 view_position_{0.0f};
    uint32_t still_updates_ = 0;

    /// What the instances' buffer holds (hash_instances), to upload only a change.
    std::size_t instance_hash_ = 0;
    uint32_t instance_count_ = 0;
    uint64_t revision_ = 0;

    /// The first render frame that may make the geometry's buffers: the memory of those released before is free then.
    uint32_t upload_frame_ = 0;
    triangle_layout layout_;
    bgfx::VertexBufferHandle tree_buffer_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle vertex_buffer_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle instance_buffer_{bgfx::kInvalidHandle};
};

} // namespace unravel
