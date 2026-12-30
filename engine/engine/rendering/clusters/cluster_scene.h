#pragma once
#include <engine/engine_export.h>

#include "cluster_mesh.h"

#include <engine/assets/asset_handle.h>

#include <bgfx/bgfx.h>
#include <threadpp/thread_pool.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{
class mesh;
class model;
struct submesh_pose_mat4;

/// A submesh in one place as the shaders read it, cluster_instance_rows rows.
struct cluster_instance
{
    /// The rows of the matrix to offsets from the view origin.
    math::vec4 world[3] = {};
    /// cluster_placement::scale.
    float scale = 1.0f;
    /// 1 when the matrix mirrors the submesh, whose triangles then wind the other way.
    uint32_t is_mirrored = 0;
    uint32_t unused[2] = {};
};
constexpr uint32_t cluster_instance_rows = sizeof(cluster_instance) / sizeof(cluster_row);
static_assert(sizeof(cluster_instance) == cluster_instance_rows * sizeof(cluster_row), "An instance takes whole rows.");

/// The most clusters a view draws: what cs_cluster_cull.eshader has room for.
constexpr uint32_t cluster_max_drawn = 1u << 18u;

/// The clusters of a chunk in one place, for a thread group to test: a row.
struct cluster_chunk_draw
{
    uint32_t instance = 0;
    uint32_t first_cluster = 0;
    uint32_t cluster_count = 0;
    uint32_t unused = 0;
};
static_assert(sizeof(cluster_chunk_draw) == sizeof(cluster_row), "A chunk takes one row.");

/**
 * @brief The clusters of the meshes a view draws, in buffers on the GPU, and the chunks of them it may see.
 *
 * The thread pool opens a mesh's clusters the first time a model shows it (load_or_build_cluster_mesh). The buffers of all
 * meshes are made anew when the last one that is being opened is there; until then the ones before are drawn.
 *
 * Each frame the owner calls begin_view(), add_model() for each model and end_view(), then binds the buffers.
 */
class ENGINE_EXPORT cluster_scene
{
public:
    cluster_scene() = default;
    ~cluster_scene();
    cluster_scene(const cluster_scene&) = delete;
    auto operator=(const cluster_scene&) -> cluster_scene& = delete;

    /// Starts the chunks of @p view over, which counts from @p origin.
    void begin_view(const cluster_view& view, const math::vec3& origin);
    /// Adds what the view may see of the first level of detail of @p mdl, whose submeshes @p pose places, or @p world.
    /// Surfaces of the translucency pass are left out. Opens the mesh on @p pool when it is new.
    void add_model(tpp::thread_pool& pool, const model& mdl, const submesh_pose_mat4& pose, const math::mat4& world);
    /// Uploads what the view may see. False when that is nothing.
    auto end_view() -> bool;

    /// The meshes whose clusters are being read or built.
    auto get_opening_meshes() const -> uint32_t;
    /// The chunks the view may see, and the clusters in them.
    auto get_chunk_count() const -> uint32_t;
    auto get_cluster_count() const -> uint32_t;

    /// Bind a buffer at @p stage for the shaders to read rows of: every mesh's clusters, their vertices and triangles, the
    /// instances of the view and its chunks.
    void bind_clusters(uint8_t stage) const;
    void bind_rows(uint8_t stage) const;
    void bind_instances(uint8_t stage) const;
    void bind_chunks(uint8_t stage) const;

private:
    struct mesh_entry
    {
        /// Kept alive while it is opened and drawn.
        std::shared_ptr<mesh> source;
        /// Valid while it is opened.
        tpp::shared_future<std::shared_ptr<const cluster_mesh>> job;
        std::shared_ptr<const cluster_mesh> clusters;
        /// Where its clusters start in the buffer of all; valid while is_uploaded.
        uint32_t first_cluster = 0;
        bool is_uploaded = false;
        uint32_t last_used_frame = 0;
    };

    /// A buffer of rows the CPU writes anew each frame.
    struct frame_rows
    {
        bgfx::DynamicVertexBufferHandle handle{bgfx::kInvalidHandle};
        uint32_t capacity = 0;

        void upload(const void* rows, uint32_t row_count);
    };

    auto find_or_add_mesh(tpp::thread_pool& pool, const asset_handle<mesh>& handle) -> mesh_entry*;
    void open_mesh(tpp::thread_pool& pool, mesh_entry& entry, const fs::path& compiled_file);
    void add_submesh(const mesh_entry& entry, hpp::span<const cluster_chunk> chunks, const math::mat4& world);
    void update_meshes();
    void upload_meshes();

    std::unordered_map<const mesh*, mesh_entry> meshes_;
    /// The buffers do not hold every mesh of meshes_ yet.
    bool is_outdated_ = false;
    /// The last upload had no room for some mesh.
    bool is_over_capacity_ = false;
    /// Set when this goes: the jobs that have not begun give nothing then.
    std::shared_ptr<std::atomic<bool>> is_cancelled_ = std::make_shared<std::atomic<bool>>(false);
    bgfx::VertexBufferHandle clusters_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle rows_{bgfx::kInvalidHandle};
    frame_rows instance_rows_;
    frame_rows chunk_rows_;

    cluster_view view_;
    math::vec3 origin_{0.0f};
    std::vector<cluster_instance> instances_;
    std::vector<cluster_chunk_draw> chunks_;
    uint32_t cluster_count_ = 0;
};

} // namespace unravel
