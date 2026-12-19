#include "inspector_video_player.h"
#include "inspectors.h"

#include <engine/video/video_stream.h>
#include <graphics/device_caps.h>

namespace unravel
{
namespace
{
constexpr const char* VIDEO_PLAYER_CLIP_ROW = "clip";
constexpr const char* VIDEO_PLAYER_TARGET_ROW = "target";
constexpr const char* VIDEO_PLAYER_AUDIO_ROW = "audio_source";

/// The Target's picker offers Render Textures, and a Target that holds another texture says so at its row.
void add_video_target_notes(const video_player_component& data, row_notes& notes)
{
    add_render_texture_row_notes(
        notes,
        VIDEO_PLAYER_TARGET_ROW,
        data.get_target().id(),
        {.fits = "The video is copied into it.",
         .unfit = "An image texture: a video is copied only into a Render Texture.",
         .image_warning = "This texture is an image, not a Render Texture, so the video shows nowhere. Pick a Render "
                          "Texture, or make one with Create > Render Texture in the Content Browser."});
}

/// A loaded Clip this device does not decode says why at its row.
void add_video_clip_notes(const video_player_component& data, row_notes& notes)
{
    const auto clip = data.get_clip().try_get();
    if(!clip || asset_handle<video_clip>::is_empty(clip))
    {
        return;
    }
    const auto problem = get_video_decode_problem(*clip, gfx::get_device_caps());
    if(problem.empty())
    {
        return;
    }
    row_note note;
    note.text = problem + " The player shows no picture here.";
    notes.add(VIDEO_PLAYER_CLIP_ROW, std::move(note));
}
/// An Audio Source entity that plays no sound says why at its row.
void add_video_audio_notes(const video_player_component& data, row_notes& notes)
{
    const auto problem = find_video_audio_problem(data.get_audio_source());
    if(problem.empty())
    {
        return;
    }
    row_note note;
    note.text = std::string(problem);
    notes.add(VIDEO_PLAYER_AUDIO_ROW, std::move(note));
}
} // namespace

auto inspector_video_player_component::inspect(rtti::context& ctx,
                                               entt::meta_any& var,
                                               const meta_any_proxy& var_proxy,
                                               const var_info& info,
                                               const entt::meta_custom& custom) -> inspect_result
{
    const auto& data = var.cast<video_player_component&>();
    row_notes notes(var.base().data());
    add_video_clip_notes(data, notes);
    add_video_target_notes(data, notes);
    add_video_audio_notes(data, notes);
    notes.draw_summary(var.type());
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

} // namespace unravel
