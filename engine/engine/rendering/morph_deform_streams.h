#pragma once

#include <engine/rendering/morph_targets.h>

#include <graphics/graphics.h>
#include <hpp/span.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{
class mesh;

/// Where the two deform streams of a model lie: a page of its mesh's streams (morph_mesh_streams) and a place in it.
struct morph_stream_slot
{
    uint32_t page{0};
    uint32_t slot{0};
};

/**
 * @brief The deform streams of all the models that morph one mesh, and what the compute shaders read to write them.
 *
 * The streams lie side by side in pages, a buffer each, so one dispatch writes those of every model in a page. A page
 * takes the models that come together, and as many as there are already, up to MAX_PAGE_BYTES: a single face takes room
 * for itself alone, a crowd few pages. Streams the CPU writes take a page for each model, since bgfx uploads the whole of
 * a new one.
 */
class morph_mesh_streams
{
public:
    /// The most a page takes, unless one model needs more.
    static constexpr uint32_t MAX_PAGE_BYTES = 16u * 1024u * 1024u;
    static constexpr uint32_t STREAMS_PER_MODEL = 2;

    /// The streams of @p deformed, whose targets are @p targets; null when no stream can stand in for its vertices.
    /// @param is_written_by_compute The compute shaders write them (morph_deform_dispatcher), not write_on_cpu.
    static auto create(const std::shared_ptr<mesh>& deformed,
                       const std::shared_ptr<const morph_target_data>& targets,
                       bool is_written_by_compute) -> std::unique_ptr<morph_mesh_streams>;
    ~morph_mesh_streams();
    morph_mesh_streams(const morph_mesh_streams&) = delete;
    auto operator=(const morph_mesh_streams&) -> morph_mesh_streams& = delete;

    /// Whether the streams deform @p other with @p other_targets.
    auto is_of(const mesh* other, const morph_target_data* other_targets) const -> bool
    {
        return mesh_.get() == other && targets_.get() == other_targets;
    }
    auto get_mesh() const -> mesh&
    {
        return *mesh_;
    }
    auto get_targets() const -> const morph_target_data&
    {
        return *targets_;
    }
    auto is_written_by_compute() const -> bool
    {
        return is_written_by_compute_;
    }
    /// No model has streams.
    auto is_empty() const -> bool
    {
        return model_count_ == 0;
    }

    /// Says that one more model will acquire streams before this frame's are written: a new page has room for them all.
    void expect_model()
    {
        ++expected_count_;
    }
    /// Streams for one more model.
    auto acquire() -> morph_stream_slot;
    /// Takes the streams of a model back, for the next one. A page without any goes.
    void release(const morph_stream_slot& at);

    /// Stream @p stream of the model at @p at.
    auto get_stream(const morph_stream_slot& at, uint32_t stream) const -> morph_stream
    {
        return {pages_[at.page].buffer, (at.slot * STREAMS_PER_MODEL + stream) * vertex_count_};
    }
    auto get_page(uint32_t page) const -> bgfx::DynamicVertexBufferHandle
    {
        return pages_[page].buffer;
    }
    /// The streams a page has room for.
    auto get_page_stream_count(uint32_t page) const -> uint32_t
    {
        return pages_[page].capacity * STREAMS_PER_MODEL;
    }
    /// Whether the streams of @p page do not hold the rest vertices yet, which those no target moves are read from. The
    /// caller copies them into all of the page's streams: the next call says no.
    auto take_needs_rest(uint32_t page) -> bool;

    /// The table of the mesh's deltas (morph_deform_plan::make_delta_table). Compute only.
    auto get_delta_table() const -> bgfx::IndexBufferHandle
    {
        return delta_table_;
    }

    /// Writes the shape of @p weights into a stream the compute shaders do not write.
    void write_on_cpu(const morph_stream_slot& at, uint32_t stream, hpp::span<const float> weights);

    /// What the draws of the model at @p at bind to draw stream @p current and, as last frame's shape, @p previous.
    auto make_binding(const morph_stream_slot& at, uint32_t current, uint32_t previous) const -> morph_deform_binding;

private:
    struct page
    {
        /// Invalid while the page has no models; its place is then taken by the next new one.
        bgfx::DynamicVertexBufferHandle buffer = BGFX_INVALID_HANDLE;
        uint32_t capacity{0};
        std::vector<uint32_t> free_slots;
        bool needs_rest{false};
    };

    morph_mesh_streams() = default;
    auto add_page() -> uint32_t;
    auto pick_page_capacity() const -> uint32_t;

    /// Kept alive while a stream deforms it: draws compare it to the mesh they draw.
    std::shared_ptr<mesh> mesh_;
    std::shared_ptr<const morph_target_data> targets_;
    uint32_t vertex_count_{0};
    bool is_written_by_compute_{false};
    uint32_t model_count_{0};
    uint32_t expected_count_{0};
    std::vector<page> pages_;
    /// The layouts a draw binds the mesh's own vertices and the previous stream with (morph_deform_binding).
    bgfx::VertexLayoutHandle rest_layout_ = BGFX_INVALID_HANDLE;
    bgfx::VertexLayoutHandle previous_layout_ = BGFX_INVALID_HANDLE;
    bgfx::IndexBufferHandle delta_table_ = BGFX_INVALID_HANDLE;
    /// CPU: the vertices a stream is uploaded from, at rest where no target moves them, and the sums of the deltas.
    std::vector<uint8_t> staging_;
    std::vector<float> sums_;
};

} // namespace unravel
