#pragma once
#include <engine/engine_export.h>

#include "cluster_draw_buffers.h"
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

/// A mesh whose clusters are in the buffers of a cluster_store.
struct stored_clusters
{
    std::shared_ptr<const cluster_mesh> clusters;
    /// Where its chunks start in the buffer of all.
    uint32_t first_chunk = 0;
};

/**
 * @brief The clusters of the meshes that views draw from clusters, in buffers on the GPU, and the buffers they are drawn
 *        with. Every view shares both.
 *
 * The thread pool opens a mesh's clusters the first time a view asks for them (load_or_build_cluster_mesh). A game builds none
 * for a mesh it ships, only for one made while it runs: without the file of its deploy the mesh keeps its levels of detail.
 *
 * The buffers of all meshes are made anew when the last one that is being opened is there, or after a while with those that
 * are; until then they hold the ones before.
 */
class ENGINE_EXPORT cluster_store
{
public:
    cluster_store() = default;
    ~cluster_store();
    cluster_store(const cluster_store&) = delete;
    auto operator=(const cluster_store&) -> cluster_store& = delete;

    /// Takes the meshes opened since, lets go of what no view asks for any more and makes the buffers anew when that is due.
    /// Its owner calls it every frame, and every run before it asks for a mesh; the first call of a frame does it.
    void update();

    /**
     * @brief The clusters of @p shape, valid until the next update(); null while they are not in the buffers. Opens a mesh
     *        that is new on the thread pool.
     * @param get_handle Gives the asset handle of the mesh; called for a new one alone.
     */
    template<typename GetHandle>
    auto find_or_open(const mesh& shape, const GetHandle& get_handle) -> const stored_clusters*
    {
        // Draws of one mesh often follow one another.
        if(last_shape_ != &shape)
        {
            const auto found = meshes_.find(&shape);
            last_entry_ = found != meshes_.end() ? &found->second : add_mesh(shape, get_handle());
            last_shape_ = last_entry_ != nullptr ? &shape : nullptr;
            if(last_entry_ != nullptr)
            {
                last_entry_->last_used_frame = frame_;
            }
        }
        return last_entry_ != nullptr && last_entry_->is_uploaded ? &last_entry_->stored : nullptr;
    }

    /// Counts the clusters of @p shape as used this frame, by an image that was drawn from them and is kept. Nothing for a
    /// mesh it does not know.
    void keep(const mesh* shape);

    /// The clusters of @p shape, null while they are not in the buffers.
    auto find(const mesh& shape) const -> const stored_clusters*;

    /// Another number each time a mesh was added to the buffers: what draws from clusters may change then.
    auto get_added_serial() const -> uint64_t
    {
        return added_serial_;
    }

    /// The meshes whose clusters are being read or built.
    auto get_opening_meshes() const -> uint32_t;

    /// The buffers for phase @p phase of a run, which what another run wrote is still in. Valid until the next update().
    /// @param with_triangles The run uses cluster_draw_buffers::triangles.
    auto get_draw_buffers(size_t phase, bool with_triangles) -> cluster_draw_buffers&;

    /// Bind a buffer at @p stage for a compute shader to read: the cluster_record of every mesh, their chunks
    /// (cluster_mesh::chunks), groups and words.
    void bind_clusters(uint8_t stage) const;
    void bind_chunks(uint8_t stage) const;
    void bind_groups(uint8_t stage) const;
    void bind_words(uint8_t stage) const;

private:
    struct mesh_entry
    {
        /// Kept alive while it is opened and drawn.
        std::shared_ptr<mesh> source;
        /// Valid while it is opened.
        tpp::shared_future<std::shared_ptr<const cluster_mesh>> job;
        /// Null clusters while it is opened; its place is valid while is_uploaded.
        stored_clusters stored;
        bool is_uploaded = false;
        uint32_t last_used_frame = 0;
    };

    /// Starts opening the mesh @p handle names. Null when that is not @p shape: the mesh was loaded again meanwhile.
    auto add_mesh(const mesh& shape, const asset_handle<mesh>& handle) -> mesh_entry*;
    /// Lets go of the meshes and the draw buffers that no view used for a while.
    void release_unused();
    void mark_outdated();
    /// Whether the buffers are to be made anew now: they are outdated, and no mesh is being opened or they waited long enough.
    auto is_upload_due() const -> bool;
    void upload_meshes();
    void destroy_buffers();

    std::unordered_map<const mesh*, mesh_entry> meshes_;
    /// What find_or_open() was asked for last.
    const mesh* last_shape_ = nullptr;
    mesh_entry* last_entry_ = nullptr;
    /// The frame of the last update().
    uint32_t frame_ = UINT32_MAX;
    /// The buffers lack a mesh that is there, or hold much of meshes that are gone; since the frame outdated_since_.
    bool is_outdated_ = false;
    uint32_t outdated_since_ = 0;
    uint64_t added_serial_ = 0;
    /// The last upload had no room for some mesh.
    bool is_over_capacity_ = false;
    /// The bytes the buffers were made with, and those of them whose meshes are gone.
    uint64_t uploaded_bytes_ = 0;
    uint64_t unused_bytes_ = 0;
    /// Set when this goes: the jobs that have not begun give nothing then.
    std::shared_ptr<std::atomic<bool>> is_cancelled_ = std::make_shared<std::atomic<bool>>(false);
    bgfx::VertexBufferHandle clusters_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle chunks_{bgfx::kInvalidHandle};
    bgfx::VertexBufferHandle groups_{bgfx::kInvalidHandle};
    bgfx::IndexBufferHandle words_{bgfx::kInvalidHandle};
    /// By phase.
    std::vector<std::unique_ptr<cluster_draw_buffers>> draw_buffers_;
};

} // namespace unravel
