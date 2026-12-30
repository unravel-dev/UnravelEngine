#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/rendering/pipeline/passes/blit_pass.h>
#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>
#include <uuid/generate_uuid.h>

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
 * a new picture into its Target, so this frame's cameras, materials and UI show it; a paused player's Target keeps its
 * picture without a copy. When play ends it closes the decoders and clears every Target a player wrote in play, those
 * of players gone since included: edit mode keeps no picture of the game.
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

    /// Copies @p player's picture into its Target, when it has both and the Target does not hold that picture yet.
    void copy_to_target(const video_player_component& player);
    /// Clears every Target written in this play to transparent black and lets go of their frame buffers.
    void clear_targets();

    /// Copies the decoders' pictures into the Targets, decoding their display values to light. Made at init and let go
    /// at deinit, while the renderer runs.
    std::unique_ptr<blit_pass> blit_pass_;
    /// The view the copies run in: they always name their output, so it holds nothing.
    gfx::render_view rview_;
    /// A Target written in this play.
    struct written_target
    {
        /// The frame buffer over the Target's texture.
        gfx::frame_buffer::ptr frame_buffer;
        /// The number of the picture last copied in (video_stream::get_picture_version).
        std::uint64_t picture_version{};
    };
    /// Each Target written in this play, by the Target's asset uid.
    std::unordered_map<hpp::uuid, written_target> written_targets_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
