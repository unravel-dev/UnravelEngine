#include "video_system.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/rendering/render_texture.h>
#include <engine/video/ecs/components/video_player_component.h>
#include <graphics/render_pass.h>
#include <logging/logging.h>

namespace unravel
{

namespace
{

/// A player that is added, or whose entity becomes active, in play starts as play does.
void begin_video_player(entt::registry& r, entt::entity e)
{
    auto* player = r.try_get<video_player_component>(e);
    if(player && r.all_of<active_component>(e))
    {
        player->on_play_begin();
    }
}

/// A player that is removed, or whose entity goes inactive, in play closes its decoder.
void end_video_player(entt::registry& r, entt::entity e)
{
    if(auto* player = r.try_get<video_player_component>(e))
    {
        player->stop();
    }
}

void connect_video_player_hooks(entt::registry& registry)
{
    registry.on_construct<video_player_component>().connect<&begin_video_player>();
    registry.on_construct<active_component>().connect<&begin_video_player>();
    registry.on_destroy<video_player_component>().connect<&end_video_player>();
    registry.on_destroy<active_component>().connect<&end_video_player>();
}

void disconnect_video_player_hooks(entt::registry& registry)
{
    registry.on_construct<video_player_component>().disconnect<&begin_video_player>();
    registry.on_construct<active_component>().disconnect<&begin_video_player>();
    registry.on_destroy<video_player_component>().disconnect<&end_video_player>();
    registry.on_destroy<active_component>().disconnect<&end_video_player>();
}

} // namespace

auto video_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ev = ctx.get_cached<events>();
    ev.on_frame_before_render.connect(sentinel_, this, &video_system::on_frame_before_render);
    ev.on_play_begin.connect(sentinel_, 10, this, &video_system::on_play_begin);
    ev.on_play_end.connect(sentinel_, -10, this, &video_system::on_play_end);

    blit_pass_ = std::make_unique<blit_pass>();
    return blit_pass_->init(ctx);
}

auto video_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    sentinel_.reset();
    written_targets_.clear();
    blit_pass_.reset();
    return true;
}

void video_system::on_play_begin(rtti::context& ctx)
{
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    connect_video_player_hooks(registry);
    registry.view<video_player_component, active_component>().each(
        [](auto /*e*/, auto&& player, auto&& /*active*/)
        {
            player.on_play_begin();
        });
}

void video_system::on_play_end(rtti::context& ctx)
{
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    registry.view<video_player_component>().each(
        [](auto /*e*/, auto&& player)
        {
            player.stop();
        });
    disconnect_video_player_hooks(registry);
    clear_targets();
}

void video_system::on_frame_before_render(rtti::context& ctx, const frame_times& times)
{
    if(!ctx.get_cached<play_mode>().is_simulation_running())
    {
        return;
    }
    APP_SCOPE_PERF("Video/System Update");
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    registry.view<video_player_component, active_component>().each(
        [&](auto /*e*/, auto&& player, auto&& /*active*/)
        {
            player.update(times);
            copy_to_target(player);
        });
}

void video_system::copy_to_target(const video_player_component& player)
{
    const auto video = player.get_video_texture();
    if(!video)
    {
        return;
    }
    const auto& target_handle = player.get_target();
    const auto target = get_loaded_render_texture(target_handle);
    if(!target)
    {
        return;
    }
    auto& written = written_targets_[target_handle.uid()];
    // The old frame buffer is kept until compared, so a new one cannot take its address.
    const auto written_frame_buffer = written.frame_buffer;
    const auto output = acquire_frame_buffer(written.frame_buffer, {target});
    const auto picture_version = player.get_video_picture_version();
    // A picture is copied once: again only into a Target that is a new texture or holds another picture.
    if(output == written_frame_buffer && written.picture_version == picture_version)
    {
        return;
    }
    written.picture_version = picture_version;
    // The decoder writes display values; a Final target's sRGB writes encode them back, a Scene Light one keeps light.
    blit_pass_->run(rview_, {.input = video, .output = output, .decode_srgb = true});
}

void video_system::clear_targets()
{
    for(const auto& [uid, written] : written_targets_)
    {
        gfx::render_pass pass("Video/Clear Target");
        pass.bind(written.frame_buffer.get());
        pass.clear(BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    }
    written_targets_.clear();
}

} // namespace unravel
