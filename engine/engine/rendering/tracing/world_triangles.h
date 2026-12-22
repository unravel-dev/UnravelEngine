#pragma once
#include <engine/engine_export.h>

#include "triangle_detail.h"
#include "triangle_pool.h"
#include "triangle_residency.h"
#include "world_triangle_rows.h"

#include <engine/layers/layer_mask.h>
#include <engine/rendering/material.h>

#include <bgfx/bgfx.h>
#include <context/context.hpp>
#include <concurrency/concurrentqueue.h>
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
 *        (tracing/rt_world_triangles.sh). A two-level tree over every model, in a pool of two buffers and one of instances.
 *
 * Each LOD of each submesh is traced on its own, through its own tree. The first time a model shows a mesh, the thread pool
 * opens the file beside its compiled mesh that keeps them (load_or_build_traced_mesh), or builds them and writes that file
 * for the next time. Each placement of a submesh is an instance in the top tree, built again when an instance moves, comes or
 * goes. Skinned submeshes and models whose mesh is not loaded are left out.
 *
 * Rays meet each submesh at full detail while all of them fit (get_device_triangle_budget). Past that every submesh keeps its
 * coarsest LOD and the room left goes where the error shows most from the view (choose_triangle_detail). Submeshes are left
 * out only when not even the coarsest LODs fit. A mesh without LODs, and a model whose LODs are meshes of their own, has one
 * detail.
 *
 * What is chosen and not in the pool yet is read on the thread pool and comes in a part a frame (triangle_residency). The
 * coarsest LODs come first and stay, so rays are traced through them until finer ones are there; a submesh keeps a finer LOD
 * until its next one is. When no gap of the pool is large enough for what comes, the GPU moves a part of what it holds.
 *
 * The owner updates it before anything traces and, while it is ready, binds it for each dispatch that does.
 */
class ENGINE_EXPORT world_triangles
{
public:
    /// How what is traced falls short of the scene at full detail.
    struct detail_loss
    {
        /// Submeshes traced at a coarser LOD, and submeshes left out, of all rays could meet.
        uint32_t simplified_submeshes = 0;
        uint32_t left_out_submeshes = 0;
        uint32_t submeshes = 0;
        /// What the pool would hold with every submesh at full detail, and what it holds (get_resident_bytes).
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
    /// being opened, nor while a submesh waits for its first LOD.
    auto is_ready() const -> bool;

    /// Meshes still being opened: read from their files, or built.
    auto get_building_meshes() const -> uint32_t;

    /// Whether the pool does not hold all that is to be traced yet: submeshes, or finer LODs of them.
    auto is_reading() const -> bool;

    /// Instances the top tree holds.
    auto get_instance_count() const -> uint32_t;

    /// What the traced submeshes lack: nothing while all of them are traced at full detail. When the scene fits, only until
    /// it is read (is_reading).
    auto get_detail_loss() const -> const detail_loss&;

    /// Changes whenever update uploads something new: an image traced at another revision shows another scene.
    auto get_revision() const -> uint64_t;

    /// Binds the trees at @p first_stage, the vertices and the instances at the two stages after it
    /// (RT_WORLD_TREES_STAGE), for the next dispatch or draw.
    void bind(uint8_t first_stage) const;

    /// The material of each material slot an instance names, in slot order.
    auto get_materials() const -> const std::vector<material::sptr>&;

private:
    /// A mesh the scene shows.
    struct mesh_entry
    {
        /// Kept alive while it is opened and traced.
        std::shared_ptr<mesh> source;
        /// Valid while it is opened.
        tpp::shared_future<std::shared_ptr<const traced_mesh>> job;
        /// What the pool holds of it, once it is open.
        std::shared_ptr<resident_mesh> resident;
        /// Counts up in the order the meshes came, so what is chosen for them never depends on where they lie in memory.
        uint64_t arrival = 0;
        /// Its first submesh's place among the demands of the last choice.
        size_t first_demand = 0;
        bool is_used = false;
    };

    /// What the pool threads read, for the main thread to take.
    struct finished_reads
    {
        moodycamel::ConcurrentQueue<lod_rows> items;
        /// No one takes them any more.
        std::atomic<bool> is_cancelled{false};
    };

    using mesh_map = std::unordered_map<const mesh*, mesh_entry>;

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

    /// Of what the instances' buffer is made from.
    struct instance_hashes
    {
        /// The submeshes that are traced, where they stand and with which materials.
        std::size_t placements = 0;
        /// Where the pool holds them.
        std::size_t places = 0;
    };

    static auto get_material_traits(const material* mat) -> material_traits;
    static void read_lods(finished_reads& finished, const std::vector<lod_request>& requests);
    void open_mesh(tpp::thread_pool& pool, mesh_entry& entry, const fs::path& compiled_file);
    void take_opened_meshes();
    void collect_submeshes(rtti::context& ctx, scene& scn, const layer_mask& render_mask);
    auto find_or_add_mesh(tpp::thread_pool& pool, const asset_handle<mesh>& handle) -> mesh_entry*;
    void place_submeshes(mesh_entry& entry, const model& mdl, const model_component& component, const math::mat4& world);
    void drop_unused_meshes();
    auto forget_mesh(mesh_map::iterator mesh) -> mesh_map::iterator;
    void follow_view(const math::vec3& view_position);
    auto may_show_better() const -> bool;
    void update_choice();
    void choose_detail(bool is_needed);
    auto make_demands(const std::vector<mesh_entry*>& entries) const -> std::vector<detail_demand>;
    void take_choice(const std::vector<mesh_entry*>& entries, const std::vector<uint32_t>& lods);
    auto count_loss(uint32_t (resident_submesh::*get_lod)() const) const -> detail_loss;
    auto get_full_bytes() const -> triangle_bytes;
    auto get_meshes_by_arrival() -> std::vector<mesh_entry*>;
    void start_reading(tpp::thread_pool& pool);
    void take_read_lods();
    void reopen_damaged_mesh(const resident_mesh& damaged);
    auto is_waiting() const -> bool;
    auto hash_instances() const -> instance_hashes;
    auto make_instances() const -> std::vector<triangle_instance>;
    void place_instances(std::vector<triangle_row>& rows) const;
    void upload_instances();
    auto get_material_slot(const material::sptr& mat) -> uint32_t;

    mesh_map meshes_;
    /// The files that were found damaged, which one attempt is made to replace.
    std::vector<fs::path> damaged_files_;
    /// Those found damaged again: their meshes are kept in memory.
    std::vector<fs::path> unusable_files_;
    uint64_t arrivals_ = 0;
    std::vector<placed_submesh> submeshes_;
    std::vector<material::sptr> materials_;
    std::vector<material_traits> material_traits_;
    std::unordered_map<const material*, uint32_t> material_slots_;

    /// Meshes came or went since the LODs were chosen.
    bool is_choice_due_ = true;
    /// What the pool would hold with the whole scene at full detail.
    triangle_bytes full_bytes_;
    detail_loss detail_loss_;
    /// The submeshes the last choice simplified and left out, to say so once.
    detail_loss chosen_loss_;
    /// The view of the last update and the updates it has held still for.
    math::vec3 view_position_{0.0f};
    uint32_t still_updates_ = 0;

    /// What the instances' buffer holds, to upload only a change.
    std::vector<triangle_row> instance_rows_;
    instance_hashes instance_hashes_;
    uint32_t instance_count_ = 0;
    uint64_t revision_ = 0;

    triangle_pool pool_;
    triangle_residency residency_;
    std::shared_ptr<finished_reads> finished_reads_ = std::make_shared<finished_reads>();
    bgfx::VertexBufferHandle instance_buffer_{bgfx::kInvalidHandle};
};

} // namespace unravel
