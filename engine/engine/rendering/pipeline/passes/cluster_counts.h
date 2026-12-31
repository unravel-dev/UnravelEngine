#pragma once

#include <engine/rendering/clusters/cluster_stats.h>
#include <engine/rendering/pipeline/passes/gpu_count_readback.h>

#include <context/context.hpp>

#include <bgfx/bgfx.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace unravel
{
struct cluster_draw_buffers;

/**
 * @brief Brings back what the graphics card counted of the draws of a run: the clusters it drew and their triangles.
 *
 * One run is read at a time, and the counts of the last one hold until the next is there.
 */
class cluster_counts
{
public:
    cluster_counts() = default;
    ~cluster_counts();
    cluster_counts(const cluster_counts&) = delete;
    auto operator=(const cluster_counts&) -> cluster_counts& = delete;

    /// Loads the program.
    void init(rtti::context& ctx);
    /// Starts the counts of a run. It copies none unless @p is_wanted, nor while those of an earlier run are on their way.
    void begin_run(bool is_wanted);
    /// Copies the counts in @p buffers, in view @p view, after the dispatches that wrote them and before others do.
    void copy(bgfx::ViewId view, const cluster_draw_buffers& buffers);
    /// Reads what the run copied back, in view @p view, one after those of the copies.
    void read(bgfx::ViewId view);

    /// The drawn clusters and triangles of the last run that was read, and the triangles it lost.
    auto get_last() const -> const cluster_stats&
    {
        return sample_.get_last();
    }

private:
    struct copied_counts
    {
        bgfx::TextureHandle image{bgfx::kInvalidHandle};
        /// The triangles the index buffer of the draws has room for.
        uint32_t triangle_capacity = 0;
        /// Holds the error allowance (cluster_counter_coarsening) where there is one.
        bgfx::TextureHandle coarsening{bgfx::kInvalidHandle};
        bool may_coarsen = false;
    };

    gpu_count_readback readback_;
    gpu_count_sample<cluster_stats> sample_;
    bool is_copying_ = false;
    /// Kept across runs; the first copy_count_ are the run's.
    std::vector<copied_counts> copies_;
    size_t copy_count_ = 0;
};

} // namespace unravel
