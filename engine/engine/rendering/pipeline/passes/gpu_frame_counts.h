#pragma once
#include <engine/engine_export.h>

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <hpp/optional.hpp>

#include <bgfx/bgfx.h>

#include <array>
#include <cstdint>
#include <memory>

namespace unravel
{
class shader_print;

/// What makes draws on the GPU that it alone counts, GPU_COUNT_SOURCE_* of gpu_counts/gpu_counts.sh.
enum class gpu_count_source : uint8_t
{
    /// What the camera drew from clusters.
    clusters,
    /// What the shadow maps rendered that frame did.
    shadow_clusters,
    /// The plants culled on the GPU that the camera drew.
    plants,
    count
};

/// The words of a source's counts, GPU_COUNT_* of gpu_counts/gpu_counts.sh.
constexpr uint32_t gpu_count_drawn = 0;
constexpr uint32_t gpu_count_triangles = 1;
constexpr uint32_t gpu_count_lost = 2;
constexpr uint32_t gpu_count_error = 3;
constexpr uint32_t gpu_count_words = 4;

/// What the GPU drew of one source.
struct gpu_source_counts
{
    /// The clusters or plants.
    uint32_t drawn = 0;
    uint32_t triangles = 0;
    /// The triangles that found no room in the index buffer: the submeshes they belong to are missing from the image.
    uint32_t lost_triangles = 0;
    /// How many times larger than asked for the allowed error is where it is largest: more than 1 where the triangles would
    /// have found no room.
    float error_raised = 1.0f;

    void add(const gpu_source_counts& other);
};

/// What the GPU counted of the draws it makes itself in one frame of a camera, which the CPU and the device's statistics know
/// nothing of.
struct ENGINE_EXPORT gpu_draw_counts
{
    std::array<gpu_source_counts, size_t(gpu_count_source::count)> sources;

    auto get(gpu_count_source source) const -> const gpu_source_counts&;
    /// The triangles of all sources.
    auto get_triangles() const -> uint32_t;
    void add(const gpu_draw_counts& other);
};

/**
 * @brief Sums on the GPU what it counted of its own draws in a camera's run.
 *
 * Each cull counts in buffers of its own, so a dispatch adds them to one small buffer (cs_add_counts.eshader), which another
 * prints over the image (cs_print_counts.eshader): the counts of this very frame, and the CPU never waits for them. It gets
 * them only when a tool asks (request_readback()), as a readback waits for the GPU on most backends, which stalls the frame. A
 * run nothing asks the counts of dispatches nothing.
 */
class gpu_frame_counts
{
public:
    /// The counts of one cull.
    struct cull_counts
    {
        /// Holds them from word @p first on, in the order of gpu_count_*.
        bgfx::DynamicIndexBufferHandle counters = BGFX_INVALID_HANDLE;
        uint32_t first = 0;
        /// Whether they are all there. Otherwise only what was drawn and its triangles are.
        bool has_all = false;
        /// The word of more triangles, which no draw has. Only with @ref has_all.
        uint32_t drawn_otherwise = 0;
        /// How many it chose from; 0 when that is not known.
        uint32_t tested = 0;
    };

    gpu_frame_counts() = default;
    ~gpu_frame_counts();
    gpu_frame_counts(const gpu_frame_counts&) = delete;
    auto operator=(const gpu_frame_counts&) -> gpu_frame_counts& = delete;

    /// Asks the next run to read its counts back, and forgets the last ones: get_last() has them a few frames after that run.
    void request_readback();
    /// Asks the next run to print its counts: what shows them asks for every run. @p device_triangles are those that the device's
    /// statistics count, for a sum with them; 0 leaves it out.
    void request_print(uint32_t device_triangles);

    /// Starts the counts of a camera's run over when they were asked for, in a view ahead of all that adds to them. The first run
    /// that counts loads the programs.
    void begin_run();
    /// Whether the run counts. Nothing else may be called when it does not.
    auto is_counting() const -> bool
    {
        return is_counting_;
    }

    /**
     * @brief Adds what one cull counted, after the last dispatch that writes its counters and before others do.
     * @param view The view of the dispatch.
     * @param source What it culled.
     * @param counted Where its counts are.
     */
    void add(bgfx::ViewId view, gpu_count_source source, const cull_counts& counted);

    /// Reads the run's counts back when it was asked to, after all that adds to them.
    void read_back();
    /// What the last request_readback() got, empty until it is there.
    auto get_last() const -> const hpp::optional<gpu_draw_counts>&;

    /// Prints the run's counts into @p text, at the top left of a view of @p view_size pixels, when it was asked to, after all
    /// that adds to them and ahead of the other printers, whose text goes below. A run that drew nothing on the GPU prints
    /// nothing.
    void print(shader_print& text, const usize32_t& view_size);

private:
    struct count_programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_add_counts;
        gfx::program::uniform_ptr u_print_row;
        gfx::program::uniform_ptr u_print_label;
        std::unique_ptr<gpu_program> add;
        std::unique_ptr<gpu_program> print;
    };

    /// What the CPU knows of a source in a run.
    struct run_source
    {
        bool is_added = false;
        uint32_t tested = 0;
    };

    void load_programs();
    /// Whether anything was added in the run: one that drew nothing on the GPU has nothing to print or to wait for.
    auto has_counts() const -> bool;

    count_programs programs_;
    buffer_clear clear_;
    std::array<run_source, size_t(gpu_count_source::count)> run_sources_;
    /// gpu_count_words for each source, made by the first run that counts.
    bgfx::DynamicIndexBufferHandle counts_{bgfx::kInvalidHandle};
    /// What a readback lands in, which may outlive the owner. Each request_readback() has its own.
    std::shared_ptr<hpp::optional<gpu_draw_counts>> last_ = std::make_shared<hpp::optional<gpu_draw_counts>>();
    bool is_readback_requested_ = false;
    bool is_print_requested_ = false;
    uint32_t requested_device_triangles_ = 0;
    /// What the run does: counts, and with them reads back, prints, or both.
    bool is_counting_ = false;
    bool reads_back_ = false;
    bool is_printing_ = false;
    uint32_t device_triangles_ = 0;
};

} // namespace unravel
