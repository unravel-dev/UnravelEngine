#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/video/ecs/components/video_player_component.h>

namespace unravel
{
namespace
{

auto internal_m2n_video_player_get_clip(entt::entity id) -> hpp::uuid
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->get_clip().uid();
    }
    return {};
}

void internal_m2n_video_player_set_clip(entt::entity id, const hpp::uuid& clip)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_clip(engine::context().get_cached<asset_manager>().try_get_asset<video_clip>(clip));
    }
}

auto internal_m2n_video_player_get_target(entt::entity id) -> hpp::uuid
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->get_target().uid();
    }
    return {};
}

void internal_m2n_video_player_set_target(entt::entity id, const hpp::uuid& texture)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_target(engine::context().get_cached<asset_manager>().try_get_asset<gfx::texture>(texture));
    }
}

auto internal_m2n_video_player_get_auto_play(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->get_autoplay();
    }
    return false;
}

void internal_m2n_video_player_set_auto_play(entt::entity id, bool on)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_autoplay(on);
    }
}

auto internal_m2n_video_player_get_loop(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->is_looping();
    }
    return false;
}

void internal_m2n_video_player_set_loop(entt::entity id, bool on)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_loop(on);
    }
}

auto internal_m2n_video_player_get_speed(entt::entity id) -> float
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->get_speed();
    }
    return 0.0f;
}

void internal_m2n_video_player_set_speed(entt::entity id, float speed)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_speed(speed);
    }
}

auto internal_m2n_video_player_get_audio_source(entt::entity id) -> entt::entity
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return to_script_entity(comp->get_audio_source());
    }
    return entt::entity(0);
}

void internal_m2n_video_player_set_audio_source(entt::entity id, entt::entity value)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_audio_source(get_entity_from_id(value));
    }
}

auto internal_m2n_video_player_get_time(entt::entity id) -> double
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->get_time();
    }
    return 0.0;
}

void internal_m2n_video_player_set_time(entt::entity id, double seconds)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->set_time(seconds);
    }
}

auto internal_m2n_video_player_is_playing(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        return comp->is_playing();
    }
    return false;
}

void internal_m2n_video_player_play(entt::entity id)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->play();
    }
}

void internal_m2n_video_player_pause(entt::entity id)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->pause();
    }
}

void internal_m2n_video_player_stop(entt::entity id)
{
    if(auto comp = safe_get_component<video_player_component>(id))
    {
        comp->stop();
    }
}

} // namespace

void register_video_player_component_script_bindings()
{
    APPLOG_TRACE("{}", __func__);

    auto reg = dotnet::internal_call_registry("Unravel.Core.VideoPlayerComponent");
    reg.add_internal_call("internal_m2n_video_player_get_clip", script_internal_call(internal_m2n_video_player_get_clip));
    reg.add_internal_call("internal_m2n_video_player_set_clip", script_internal_call(internal_m2n_video_player_set_clip));
    reg.add_internal_call("internal_m2n_video_player_get_target",
                          script_internal_call(internal_m2n_video_player_get_target));
    reg.add_internal_call("internal_m2n_video_player_set_target",
                          script_internal_call(internal_m2n_video_player_set_target));
    reg.add_internal_call("internal_m2n_video_player_get_auto_play",
                          script_internal_call(internal_m2n_video_player_get_auto_play));
    reg.add_internal_call("internal_m2n_video_player_set_auto_play",
                          script_internal_call(internal_m2n_video_player_set_auto_play));
    reg.add_internal_call("internal_m2n_video_player_get_loop", script_internal_call(internal_m2n_video_player_get_loop));
    reg.add_internal_call("internal_m2n_video_player_set_loop", script_internal_call(internal_m2n_video_player_set_loop));
    reg.add_internal_call("internal_m2n_video_player_get_speed",
                          script_internal_call(internal_m2n_video_player_get_speed));
    reg.add_internal_call("internal_m2n_video_player_set_speed",
                          script_internal_call(internal_m2n_video_player_set_speed));
    reg.add_internal_call("internal_m2n_video_player_get_audio_source",
                          script_internal_call(internal_m2n_video_player_get_audio_source));
    reg.add_internal_call("internal_m2n_video_player_set_audio_source",
                          script_internal_call(internal_m2n_video_player_set_audio_source));
    reg.add_internal_call("internal_m2n_video_player_get_time", script_internal_call(internal_m2n_video_player_get_time));
    reg.add_internal_call("internal_m2n_video_player_set_time", script_internal_call(internal_m2n_video_player_set_time));
    reg.add_internal_call("internal_m2n_video_player_is_playing",
                          script_internal_call(internal_m2n_video_player_is_playing));
    reg.add_internal_call("internal_m2n_video_player_play", script_internal_call(internal_m2n_video_player_play));
    reg.add_internal_call("internal_m2n_video_player_pause", script_internal_call(internal_m2n_video_player_pause));
    reg.add_internal_call("internal_m2n_video_player_stop", script_internal_call(internal_m2n_video_player_stop));
}

} // namespace unravel
