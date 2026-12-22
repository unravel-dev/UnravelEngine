#pragma once
#include <engine/engine_export.h>

#include "triangle_detail.h"
#include "world_triangle_rows.h"

#include <engine/layers/layer_mask.h>
#include <engine/rendering/material.h>

#include <bgfx/bgfx.h>
#include <context/context.hpp>
#include <graphics/eviction.h>
#include <threadpp/thread_pool.h>

#include <atomic>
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
 * Each LOD of each submesh is traced on its own, through its own tree. The first time a model shows a mesh, the thread pool
 * opens the file beside its compiled mesh that keeps them (load_or_build_traced_mesh), or builds them and writes that file
 * for the next time. Each placement of a submesh is an instance in the top tree, built again when an instance moves, comes or
 * goes. Skinned submeshes and models whose mesh is not loaded are left out.
 *
 * Rays meet each submesh at full detail while all of them fit (get_device_triangle_budget). Past that every submesh keeps its
 * coarsest LOD and the room left goes where the error shows most from the view (choose_triangle_detail). Submeshes are left
 * out only when not even the coarsest LODs fit. A mesh without LODs, and a model whose LODs are meshes of their own, has one
 * detail. What is chosen is read on the thread pool, then replaces the buffers; when only the view asked for it, the scene is
 * traced as it was meanwhile.
 *
 * The owner updates it before anything traces and, while it is ready, binds it for each dispatch that does.
 */
class ENGINE_EXPORT world_triangles
{
public:
    /// What the submeshes gave up to fit.
    struct detail_loss
    {
        /// Submeshes traced at a coarser LOD, and submeshes left out, of all rays could meet.
        uint32_t simplified_submeshes = 0;
        uint32_t left_out_submeshes = 0;
        uint32_t submeshes = 0;
        /// What every submesh would take at full detail, and what they take.
        triangle_bytes full;
        triangle_bytes traced;

        auto has_any() const -> bool
        {
            return simplified_submeshes > 0 || left_out_submeshes > 0;
        }
    };

    world_triangles() = default;
    ~world_triangles();
    world_triangles(const world_triangles&) = delete;
    auto operator=(const world_triangles&) -> world_triangles& = delete;

    /**
     * @brief Brings the buffers up to date with the models of @p scn on the layers of @p render_mask: opens the meshes it has
     *        not opened, reads what is to be traced, and uploads what changed. Main thread, once a frame before anything
     *        traces.
     * @param view_position Where the rays start from: when not all fits, the detail goes where it shows most from there.
     */
    void update(rtti::context& ctx, scene& scn, const layer_mask& render_mask, const math::vec3& view_position);

    /// Whether the buffers and the materials are those of the scene of the last update; not while meshes are still
    /// being opened or read, nor while the geometry's buffers make room for new ones.
    auto is_ready() const -> bool;

    /// Meshes still being opened: read from their files, or built.
    auto get_building_meshes() const -> uint32_t;

    /// Whether the scene waits for its geometry to be read.
    auto is_reading() const -> bool;

    /// Instances the top tree holds.
    auto get_instance_count() const -> uint32_t;

    /// What the submeshes gave up to fit; nothing while all of them are traced at full detail.
    auto get_detail_loss() const -> const detail_loss&;

    /// Changes whenever update uploads something new: an image traced at another revision shows another scene.
    auto get_revision() const -> uint64_t;

    /// Binds the trees at @p first_stage, the vertices and the instances at the two stages after it
    /// (RT_WORLD_TREES_STAGE), for the next dispatch or draw.
    void bind(uint8_t first_stage) const;

    /// The material of each material slot an instance names, in slot order.
    auto get_materials() const -> const std::vector<material::sptr>&;

private:
    /// The LOD a submesh is traced at, and where the buffers hold it.
    struct submesh_place
    {
        /// Of its traced_submesh's LODs, or triangle_lod_left_out.
        uint32_t lod = triangle_lod_left_out;
        uint32_t tree_row = 0;
        uint32_t vertex_slot = 0;
    };

    /// A mesh the scene shows.
    struct mesh_entry
    {
        /// Kept alive while it is opened and traced.
        std::shared_ptr<mesh> source;
        /// Valid while it is opened.
        tpp::shared_future<std::shared_ptr<const traced_mesh>> job;
        std::shared_ptr<const traced_mesh> traced;
        /// Per submesh: where the buffers hold it, and where they will once what was chosen last is read.
        std::vector<submesh_place> places;
        std::vector<submesh_place> chosen_places;
        /// Counts up in the order the meshes came, so what is chosen for them never depends on where they lie in memory.
        uint64_t arrival = 0;
        /// Its first submesh's place among the demands of the last choice.
        size_t first_demand = 0;
        bool is_used = false;
    };

    /// A submesh on its way into the buffers.
    struct geometry_read
    {
        std::shared_ptr<const traced_mesh> source;
        uint32_t submesh = 0;
        submesh_place place;
    };

    /// The rows of both buffers, as bytes.
    struct geometry_rows
    {
        gfx::eviction::backing_buffer trees;
        gfx::eviction::backing_buffer vertices;
        /// The meshes whose files no longer gave what they were opened with.
        std::vector<std::shared_ptr<const traced_mesh>> damaged;
    };

    /// A submesh of a mesh, drawn with a material somewhere in the scene.
    struct placed_submesh
    {
        mesh_entry* source = nullptr;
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

    static auto get_material_traits(const material* mat) -> material_traits;
    static auto read_geometry(const std::vector<geometry_read>& reads,
                              const triangle_bytes& bytes,
                              const std::atomic<bool>& is_cancelled) -> geometry_rows;
    static void open_mesh(tpp::thread_pool& pool, mesh_entry& entry, const fs::path& compiled_file);
    void take_opened_meshes();
    void collect_submeshes(rtti::context& ctx, scene& scn, const layer_mask& render_mask);
    auto find_or_add_mesh(tpp::thread_pool& pool, const asset_handle<mesh>& handle) -> mesh_entry*;
    void place_submeshes(mesh_entry& entry, const model& mdl, const model_component& component, const math::mat4& world);
    void drop_unused_meshes();
    void follow_view(const math::vec3& view_position);
    auto needs_choice(const triangle_budget& budget) const -> bool;
    auto may_show_better() const -> bool;
    auto choose_detail(const triangle_budget& budget, bool is_needed) -> bool;
    auto make_demands(const std::vector<mesh_entry*>& entries) const -> std::vector<detail_demand>;
    void take_choice(const std::vector<mesh_entry*>& entries, const std::vector<uint32_t>& lods);
    auto get_full_bytes() const -> triangle_bytes;
    auto get_meshes_by_arrival() -> std::vector<mesh_entry*>;
    auto has_geometry() const -> bool;
    void release_buffers();
    void start_reading(tpp::thread_pool& pool);
    void cancel_reading();
    auto follow_reading(tpp::thread_pool& pool) -> bool;
    void upload_geometry();
    void reopen_damaged_meshes(const geometry_rows& rows);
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

    /// Meshes came or went since the LODs were chosen.
    bool is_choice_due_ = true;
    /// The bytes the triangles could take when the LODs were chosen.
    uint64_t chosen_bytes_ = 0;
    /// What was chosen: a hash of the LOD of every submesh.
    std::size_t choice_hash_ = 0;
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
    /// What was chosen while it is read, until the buffers hold it.
    tpp::shared_future<geometry_rows> reading_;
    /// Tells the job behind reading_ that no one waits for it.
    std::shared_ptr<std::atomic<bool>> is_reading_cancelled_;
    bgfx::VertexBufferHandle tree_buffer_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle vertex_buffer_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle instance_buffer_{bgfx::kInvalidHandle};
};

} // namespace unravel
