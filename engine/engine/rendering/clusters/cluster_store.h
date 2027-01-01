#pragma once
#include <engine/engine_export.h>

#include "cluster_draw_buffers.h"
#include "cluster_mesh.h"
#include "cluster_pool.h"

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

/// A mesh whose clusters are in the pool of a cluster_store.
struct stored_clusters
{
    std::shared_ptr<const cluster_mesh> clusters;
    /// Where its chunks start in the pool.
    uint32_t first_chunk = 0;
};

/**
 * @brief The clusters of the meshes that views draw from clusters, in a cluster_pool, and the buffers they are drawn with. Every
 *        view shares both.
 *
 * The thread pool opens a mesh's clusters the first time a view asks for them (load_or_build_cluster_mesh). A game builds none
 * for a mesh it ships, only for one made while it runs: without the file of its deploy the mesh keeps its levels of detail.
 *
 * A mesh comes into the pool as soon as there is a gap for it. Where there is none the pool is made anew, for all meshes: when the
 * last one that is being opened is there, or after a while with those that are.
 */
class ENGINE_EXPORT cluster_store
{
public:
    cluster_store() = default;
    ~cluster_store();
    cluster_store(const cluster_store&) = delete;
    auto operator=(const cluster_store&) -> cluster_store& = delete;

    /// Takes the meshes opened since and lets go of what no view asks for any more.
    /// Its owner calls it every frame, and every run before it asks for a mesh; the first call of a frame does it.
    void update();

    /**
     * @brief The clusters of @p shape, valid until the next update(); null while they are not in the pool. Opens a mesh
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
        return last_entry_ != nullptr && last_entry_->place ? &last_entry_->stored : nullptr;
    }

    /// Counts the clusters of @p shape as used this frame, by an image that was drawn from them and is kept. Nothing for a
    /// mesh it does not know.
    void keep(const mesh* shape);

    /// The clusters of @p shape, null while they are not in the pool.
    auto find(const mesh* shape) const -> const stored_clusters*;

    /// The meshes whose clusters are being read or built.
    auto get_opening_meshes() const -> uint32_t;

    /// The buffers for phase @p phase of a run, which what another run wrote is still in. Valid until the next update().
    auto get_draw_buffers(size_t phase) -> cluster_draw_buffers&;

    /// Binds @p array of the pool at @p stage for a shader to read.
    void bind(cluster_array array, uint8_t stage) const;

    /// Whether the draws find their vertices in the clusters' data, without an index buffer, where their meshes, materials and programs
    /// can (can_read_cluster_data). They draw the same; which is faster depends on the device. It holds for every store.
    static void set_draws_from_data(bool draws_from_data)
    {
        draws_from_data_ = draws_from_data;
    }
    static auto draws_from_data() -> bool
    {
        return draws_from_data_;
    }

private:
    struct mesh_entry
    {
        /// Kept alive while it is opened and drawn.
        std::shared_ptr<mesh> source;
        /// Valid while it is opened.
        tpp::shared_future<std::shared_ptr<const cluster_mesh>> job;
        /// Null clusters while it is opened; its first chunk is valid while it has a place.
        stored_clusters stored;
        /// Where it lies in the pool; none while it is not there.
        hpp::optional<cluster_entries> place;
        uint32_t last_used_frame = 0;

        /// Whether it is opened and draws from clusters: such a mesh belongs into the pool.
        auto has_clusters() const -> bool
        {
            return stored.clusters != nullptr && !stored.clusters->clusters.empty();
        }
    };

    /// Starts opening the mesh @p handle names. Null when that is not @p shape: the mesh was loaded again meanwhile.
    auto add_mesh(const mesh& shape, const asset_handle<mesh>& handle) -> mesh_entry*;
    /// Lets go of the meshes and the draw buffers that no view used for a while.
    void release_unused();
    /// Lets the meshes in the pool drop the indices that nothing reads (mesh::drop_idle_indices).
    void drop_idle_indices();
    /// Puts the meshes that are opened into the pool, which it makes anew when that is due.
    void place_meshes();
    /// Puts @p entry into a gap of the pool, if there is one.
    void place(mesh_entry& entry);
    /// Makes the pool anew with all meshes that are opened, with @p has_spare for some more.
    void remake_pool(bool has_spare);

    std::unordered_map<const mesh*, mesh_entry> meshes_;
    /// What find_or_open() was asked for last.
    const mesh* last_shape_ = nullptr;
    mesh_entry* last_entry_ = nullptr;
    /// The frame of the last update().
    uint32_t frame_ = UINT32_MAX;
    cluster_pool pool_;
    /// Since when a mesh that is opened waits for a pool with room for it; UINT32_MAX while none does.
    uint32_t waiting_since_ = UINT32_MAX;
    /// A mesh came or went since the pool was made anew: before that another one would hold no more.
    bool may_remake_ = false;
    /// Set when this goes: the jobs that have not begun give nothing then.
    std::shared_ptr<std::atomic<bool>> is_cancelled_ = std::make_shared<std::atomic<bool>>(false);
    /// By phase.
    std::vector<std::unique_ptr<cluster_draw_buffers>> draw_buffers_;
    static inline bool draws_from_data_ = false;
};

} // namespace unravel
