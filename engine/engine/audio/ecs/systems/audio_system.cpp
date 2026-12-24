#include "audio_system.h"
#include <engine/events.h>

#include <engine/audio/ecs/components/audio_listener_component.h>
#include <engine/audio/ecs/components/audio_source_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>
#include <engine/settings/settings.h>
#include <audiopp/logger.h>
#include <logging/logging.h>

#include <utility>

namespace unravel
{

namespace
{

constexpr const char* BACKEND_OPTION = "audio-backend";

/// The backend the command line asks for, or the build's default when it asks for none or one this build lacks.
auto get_requested_backend(const cmd_line::parser& parser) -> audio::backend_type
{
    const auto fallback = audio::get_default_backend();
    std::string name;
    if(!parser.try_get(BACKEND_OPTION, name) || name.empty())
    {
        return fallback;
    }
    audio::backend_type requested = fallback;
    if(!audio::find_backend(name, requested) || !audio::is_backend_available(requested))
    {
        APPLOG_WARNING("This build has no audio backend called {}. Using {}.", name, audio::get_backend_name(fallback));
        return fallback;
    }
    return requested;
}

void on_create_component(entt::registry& r, entt::entity e)
{
    auto& comp = r.get<audio_source_component>(e);

    if(r.all_of<active_component>(e))
    {
        comp.on_play_begin();
    }
}
void on_destroy_component(entt::registry& r, entt::entity e)
{
    auto& comp = r.get<audio_source_component>(e);
    comp.on_play_end();
}

void on_create_active_component(entt::registry& r, entt::entity e)
{
    if(auto comp = r.try_get<audio_source_component>(e))
    {
        comp->on_play_begin();
    }
}
void on_destroy_active_component(entt::registry& r, entt::entity e)
{
    if(auto comp = r.try_get<audio_source_component>(e))
    {
        comp->on_play_end();
    }
}

} // namespace

audio_system::audio_system(cmd_line::parser& parser)
{
    parser.set_optional<std::string>("", BACKEND_OPTION, "", "Select the audio backend: openal or miniaudio.");
}

auto audio_system::init(rtti::context& ctx, const cmd_line::parser& parser) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::scene_systems, this, &audio_system::on_frame_update);
    ev.on_frame_update.connect(sentinel_, frame_update_priority::audio, this, &audio_system::on_frame_update_audio);

    ev.on_play_begin.connect(sentinel_, 10, this, &audio_system::on_play_begin);
    ev.on_play_end.connect(sentinel_, -10, this, &audio_system::on_play_end);
    ev.on_pause.connect(sentinel_, 10, this, &audio_system::on_pause);
    ev.on_resume.connect(sentinel_, -10, this, &audio_system::on_resume);
    ev.on_app_enter_background.connect(sentinel_, this, &audio_system::on_app_enter_background);
    ev.on_app_enter_foreground.connect(sentinel_, this, &audio_system::on_app_enter_foreground);

    audio::set_info_logger(
        [](const std::string& s)
        {
            APPLOG_TRACE(s);
        });
    audio::set_error_logger(
        [](const std::string& s)
        {
            APPLOG_ERROR(s);
        });

    audio::set_trace_logger(
        [](const std::string& s)
        {
            APPLOG_TRACE(s);
        });

    audio::device_config config;
    config.backend = get_requested_backend(parser);
    audio::device::print_devices(config.backend);
    device_ = std::make_unique<audio::device>(config);
    APPLOG_INFO("Audio plays through {} on {}.", audio::get_backend_name(config.backend), device_->get_device_id());

    return true;
}

auto audio_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    voices_.stop_all();
    return true;
}

void audio_system::set_master_volume(float volume)
{
    master_volume_ = clamp_audio_gain(volume);
    refresh_voice_gains();
}

auto audio_system::get_master_volume() const -> float
{
    return master_volume_;
}

void audio_system::set_bus_volume(audio_bus bus, float volume)
{
    const auto index = static_cast<std::uint8_t>(bus);
    if(index >= audio_bus_count)
    {
        return;
    }
    bus_fades_[index].is_active = false;
    apply_bus_volume(bus, volume);
}

void audio_system::apply_bus_volume(audio_bus bus, float volume)
{
    bus_volumes_[static_cast<std::uint8_t>(bus)] = clamp_audio_gain(volume);
    refresh_voice_gains();
}

void audio_system::fade_bus_volume(audio_bus bus, float target, float seconds)
{
    const auto index = static_cast<std::uint8_t>(bus);
    if(index >= audio_bus_count)
    {
        return;
    }
    bus_fades_[index].start(bus_volumes_[index], clamp_audio_gain(target), seconds, false);
}

void audio_system::refresh_voice_gains()
{
    audio_voice_pool::bus_gains gains{};
    for(std::size_t i = 0; i < audio_bus_count; ++i)
    {
        gains[i] = get_effective_bus_gain(static_cast<audio_bus>(i));
    }
    voices_.set_bus_gains(gains);
}

auto audio_system::play_one_shot(const asset_handle<audio_clip>& clip, const audio_voice_params& params) -> uint64_t
{
    auto sound = clip.get();
    if(!sound)
    {
        return 0;
    }
    return voices_.play(sound, clip.uid(), params);
}

auto audio_system::get_voices() -> audio_voice_pool&
{
    return voices_;
}

auto audio_system::get_bus_volume(audio_bus bus) const -> float
{
    const auto index = static_cast<std::uint8_t>(bus);
    if(index >= audio_bus_count)
    {
        return 0.0f;
    }
    return bus_volumes_[index];
}

auto audio_system::get_effective_bus_gain(audio_bus bus) const -> float
{
    return master_volume_ * get_bus_volume(bus);
}

void audio_system::on_play_begin(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ec = ctx.get_cached<ecs>();
    auto& scn = ec.get_scene();
    auto& registry = *scn.registry;

    registry.on_construct<audio_source_component>().connect<&on_create_component>();
    registry.on_destroy<audio_source_component>().connect<&on_destroy_component>();


    registry.on_construct<active_component>().connect<&on_create_active_component>();
    registry.on_destroy<active_component>().connect<&on_destroy_active_component>();


    registry.view<audio_source_component, active_component>().each(
        [&](auto e, auto&& comp, auto&& active)
        {
            comp.on_play_begin();
        });
}

void audio_system::on_play_end(rtti::context& ctx)
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ec = ctx.get_cached<ecs>();
    auto& scn = ec.get_scene();
    auto& registry = *scn.registry;

    registry.view<audio_source_component, active_component>().each(
        [&](auto e, auto&& comp, auto&& active)
        {
            comp.on_play_end();
        });

    // One-shots and their clip limits belong to the session that started them; bus volumes keep
    // whatever a fade reached.
    voices_.stop_all();
    for(auto& fade : bus_fades_)
    {
        fade.is_active = false;
    }

    registry.on_construct<active_component>().disconnect<&on_create_active_component>();
    registry.on_destroy<active_component>().disconnect<&on_destroy_active_component>();

    registry.on_construct<audio_source_component>().disconnect<&on_create_component>();
    registry.on_destroy<audio_source_component>().disconnect<&on_destroy_component>();
}

void audio_system::on_pause(rtti::context& /*ctx*/)
{
    // Component sources live in the pool too.
    voices_.pause_all();
}

void audio_system::on_resume(rtti::context& /*ctx*/)
{
    voices_.resume_all();
}

void audio_system::on_app_enter_background(rtti::context& /*ctx*/)
{
    // The device stops mixing, so every source keeps its position until the application returns.
    if(device_ && !device_->pause())
    {
        APPLOG_WARNING("The audio device cannot pause. The game stays audible in the background.");
    }
}

void audio_system::on_app_enter_foreground(rtti::context& /*ctx*/)
{
    if(device_)
    {
        was_device_paused_ = device_->is_paused();
        device_->resume();
    }
}

void audio_system::update_fades(rtti::context& ctx, float seconds)
{
    for(std::size_t i = 0; i < audio_bus_count; ++i)
    {
        if(bus_fades_[i].is_active)
        {
            apply_bus_volume(static_cast<audio_bus>(i), bus_fades_[i].advance(seconds));
        }
    }
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    registry.view<audio_source_component, active_component>().each(
        [&](auto e, auto&& comp, auto&& active)
        {
            comp.update_fade(seconds);
        });
}

auto audio_system::take_mixed_seconds() -> float
{
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<float> passed = now - std::exchange(last_mix_time_, now);
    const bool stood_still = std::exchange(was_device_paused_, false) || device_watch_.is_lost();
    return stood_still ? 0.0f : passed.count();
}

void audio_system::update_device_connection(float seconds)
{
    if(!device_)
    {
        return;
    }
    // A paused device belongs to an application in the background; it reconnects once that returns.
    const bool is_connected = device_->is_paused() || device_->is_connected();
    const auto action = device_watch_.update(is_connected, seconds);
    if(action.is_newly_lost)
    {
        APPLOG_WARNING("The audio device went away. Sound resumes once a device opens.");
    }
    if(device_watch_.is_lost())
    {
        voices_.release_unheard_voices();
    }
    if(action.should_reconnect && device_->reconnect())
    {
        APPLOG_INFO("Sound resumed on {}.", device_->get_device_id());
    }
}

void audio_system::on_frame_update(rtti::context& ctx, const frame_times& /*times*/)
{
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    registry.view<audio_source_component, active_component>().each(
        [&](auto e, auto&& comp, auto&& active)
        {
            comp.start_autoplay();
        });
}

void audio_system::on_frame_update_audio(rtti::context& ctx, const frame_times& times)
{
    APP_SCOPE_PERF("Audio/System Update");
    update_device_connection(times.real.count());
    apply_settings(ctx);
    update_positions(ctx, times);

    // Fades keep running while the game is slowed or stopped by Time.timeScale, and hold while
    // the simulation is paused.
    const float fade_seconds = times.unscaled.count();
    update_fades(ctx, fade_seconds);
    voices_.update(fade_seconds, take_mixed_seconds());
}

void audio_system::apply_settings(rtti::context& ctx)
{
    if(ctx.has<settings>())
    {
        voices_.set_max_voices(ctx.get<settings>().audio.max_voices);
    }
}

void audio_system::update_positions(rtti::context& ctx, const frame_times& times)
{
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;

    registry.view<transform_component, audio_listener_component, active_component>().each(
        [&](auto e, auto&& transform, auto&& comp, auto&& active)
        {
            comp.update(transform.get_transform_global(), times.scaled);
            voices_.set_listener_position(transform.get_position_global());
        });

    registry.view<transform_component, audio_source_component, active_component>().each(
        [&](auto e, auto&& transform, auto&& comp, auto&& active)
        {
            comp.set_position(transform.get_position_global());
        });
}

} // namespace unravel
