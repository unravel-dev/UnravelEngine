#pragma once

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/morph_deform_plan.h>
#include <engine/rendering/morph_deform_streams.h>

#include <context/context.hpp>
#include <entt/container/dense_map.hpp>
#include <hpp/span.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

/**
 * @brief Writes deform streams with the morph compute shaders: takes the models of a frame and submits one dispatch for
 *        all those of a page of streams (morph_deform_plan).
 */
class morph_deform_dispatcher
{
public:
    /// Loads the programs; false when they cannot run.
    auto init(rtti::context& ctx) -> bool;
    /// Releases the programs and the buffer.
    void release();

    /// Readies the programs, for the models added until the next dispatch(); also picks up a shader that was reloaded.
    void begin();

    /// Adds a model, whose shape of @p weights goes into stream @p stream of the ones it has at @p at in @p streams.
    /// @return False while the programs are not ready, or the mesh has no vertices on the GPU to read.
    auto add_model(morph_mesh_streams& streams, const morph_stream_slot& at, uint32_t stream, hpp::span<const float> weights)
        -> bool;

    /// Writes the streams of the models added, in view @p view.
    void dispatch(uint16_t view);

private:
    struct compute_programs : uniforms_cache
    {
        void cache_uniforms();
        gfx::program::uniform_ptr u_morph_step;
        std::unique_ptr<gpu_program> rest;
        std::unique_ptr<gpu_program> deform;
    };
    /// A page of streams to write, by the batch of the plan that holds its models.
    struct written_page
    {
        const morph_mesh_streams* streams{};
        uint32_t page{0};
        /// It is new: all its streams take the rest vertices first.
        bool needs_rest{false};
    };

    /// The batch of the plan for the models of page @p page of @p streams.
    auto find_or_add_batch(morph_mesh_streams& streams, uint32_t page) -> uint32_t;
    /// Places the batches in the buffer of the models and uploads those.
    void upload_models();
    void fill_with_rest(uint16_t view, const written_page& filled);
    void write_shapes(uint16_t view, const written_page& written, const morph_deform_plan::batch& models);

    compute_programs programs_;
    bool is_ready_{false};
    morph_deform_plan plan_;
    std::vector<written_page> pages_;
    /// The batch of each page, by the index of its buffer's handle.
    entt::dense_map<uint16_t, uint32_t> page_batches_;
    /// The models of all the plans of a render frame, one plan's after another: bgfx makes every update of a frame before
    /// its first dispatch.
    bgfx::DynamicIndexBufferHandle models_ = BGFX_INVALID_HANDLE;
    /// Both in blocks (morph_deform_plan::BLOCK_UINTS).
    uint32_t block_capacity_{0};
    uint32_t used_blocks_{0};
    uint32_t models_frame_{0};
};

} // namespace unravel
