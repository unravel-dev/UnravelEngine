#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/rendering/pipeline/passes/blit_pass.h>
#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>
#include <uuid/uuid.h>

#include <memory>
#include <unordered_map>

namespace unravel
{
class video_player_component;

/**
 * @class video_system
 * @brief Plays the game scene's Video Players while the game runs.
 *
 * Each frame, after the scripts and before the cameras render, it advances every active player on game time and copies
 * its picture into its Target, so this frame's cameras, materials and UI show it. When play ends it closes the
 * decoders and clears every Target a player wrote in play, those of players gone since included: edit mode keeps no
 * picture of the game.
 */
class ENGINE_EXPORT video_system
{
public:
    /// Connects the frame and play events and makes the copy's programs.
    auto init(rtti::context& ctx) -> bool;
    /// Disconnects the events and lets go of the copy's programs.
    auto deinit(rtti::context& ctx) -> bool;

private:
    void on_frame_before_render(rtti::context& ctx, const frame_times& times);
    void on_play_begin(rtti::context& ctx);
    void on_play_end(rtti::context& ctx);

    /// Copies @p player's picture into its Target, when it has both.
    void copy_to_target(const video_player_component& player);
    /// Clears every Target written in this play to transparent black and lets go of their frame buffers.
    void clear_targets();

    /// Copies the decoders' pictures into the Targets, decoding their display values to light. Made at init and let go
    /// at deinit, while the renderer runs.
    std::unique_ptr<blit_pass> blit_pass_;
    /// The view the copies run in: they always name their output, so it holds nothing.
    gfx::render_view rview_;
    /// The frame buffer over each Target written in this play, by the Target's asset uid.
    std::unordered_map<hpp::uuid, gfx::frame_buffer::ptr> target_frame_buffers_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
