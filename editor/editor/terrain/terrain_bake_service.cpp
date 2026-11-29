#include "terrain_bake_service.h"

#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/physics/physics_types.h>
#include <engine/play_mode.h>
#include <engine/profiler/profiler.h>
#include <engine/settings/settings.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/ecs/systems/terrain_system.h>
#include <engine/terrain/terrain_modifiers.h>
#include <engine/threading/threader.h>

#include <concurrency/parallel.h>
#include <logging/logging.h>

#include <algorithm>

namespace unravel
{

namespace
{
/// How long a terrain holds still before its bake is written: a drag writes one file, not one a frame.
constexpr std::chrono::milliseconds WRITE_DELAY{1000};
/// How often the terrains' requests are compared with their last bakes: each comparison reads the file times of the
/// images their modifiers sample.
constexpr std::chrono::milliseconds CHECK_INTERVAL{100};
/// The files written for a terrain this session that stay: the current one and the one before, for an undo.
constexpr size_t KEPT_FILES = 2;

/// Whether the project's physics is Box3D, whose height fields a bake cooks.
auto uses_box3d(rtti::context& ctx) -> bool
{
    if(!ctx.has<settings>())
    {
        return true;
    }
    return resolve_physics_backend(ctx.get<settings>().physics.backend) == physics_backend_type::box3d;
}

/// The bake of @p input: only the tiles its change from @p previous reaches baked again, every tile without one.
auto bake_changes(const terrain_bake_input& input,
                  const std::shared_ptr<const terrain_bake_request>& previous,
                  const std::shared_ptr<const terrain_data>& previous_data) -> std::shared_ptr<terrain_data>
{
    if(!previous || !previous_data)
    {
        return bake_terrain(input);
    }
    const auto changed = find_changed_terrain_areas(previous->input, input);
    if(!changed)
    {
        return bake_terrain(input);
    }
    return rebake_terrain(input, previous_data, *changed);
}

/// Whether @p scn is still one of the scenes.
auto is_live_scene(const scene* scn) -> bool
{
    const auto& scenes = scene::get_all_scenes();
    return std::find(scenes.begin(), scenes.end(), scn) != scenes.end();
}
} // namespace

terrain_bake_service::terrain_bake_service() = default;
terrain_bake_service::~terrain_bake_service() = default;

auto terrain_bake_service::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    // Before the scene systems, which attach the published bakes to their terrains.
    ev.on_frame_update.connect(sentinel_, frame_update_priority::editing, this, &terrain_bake_service::on_frame_update);
    return true;
}

auto terrain_bake_service::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    // Running bakes hand their results to a queue nobody reads any more; they hold nothing of the scenes.
    states_.clear();
    return true;
}

auto terrain_bake_service::is_busy() const -> bool
{
    return std::any_of(states_.begin(),
                       states_.end(),
                       [](const auto& entry)
                       {
                           return entry.second.in_flight;
                       });
}

void terrain_bake_service::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    (void)times;
    take_finished(ctx);
    // Edits made while playing are dropped at play end: the bakes of the scene as it was stay.
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if(now - checked_ >= CHECK_INTERVAL)
    {
        checked_ = now;
        const bool cook_box3d = uses_box3d(ctx);
        bool is_complete = true;
        for(auto* scn : scene::get_all_scenes())
        {
            if(scn != nullptr && scn->registry && !scn->registry->storage<terrain_component>().empty())
            {
                is_complete = request_bakes(ctx, *scn, cook_box3d) && is_complete;
            }
        }
        if(is_complete)
        {
            ++check_count_;
        }
    }
    write_settled(now);
    // A terrain gone from its scene leaves its state.
    for(auto it = states_.begin(); it != states_.end();)
    {
        const auto& [scn, entity] = it->first;
        const bool is_gone = !is_live_scene(scn) || !scn->registry->valid(entity) || !scn->registry->all_of<terrain_component>(entity);
        if(is_gone && !it->second.in_flight)
        {
            it = states_.erase(it);
            continue;
        }
        ++it;
    }
}

void terrain_bake_service::take_finished(rtti::context& ctx)
{
    auto& terrains = ctx.get_cached<terrain_system>();
    finished_bake bake;
    while(finished_->try_dequeue(bake))
    {
        auto found = states_.find(bake.terrain);
        if(found == states_.end())
        {
            continue;
        }
        auto& state = found->second;
        if(bake.generation != state.generation)
        {
            continue;
        }
        state.in_flight = false;
        if(!bake.data)
        {
            continue;
        }
        state.last_request = bake.request;
        state.last_data = bake.data;
        terrains.publish(bake.data);
        APPLOG_TRACE("Terrain: bake {:016x} {}.", bake.data->key, bake.is_new ? "made" : "found");
        if(bake.is_new)
        {
            state.unwritten = bake.data;
            state.made = std::chrono::steady_clock::now();
        }
        const auto& [scn, entity] = bake.terrain;
        if(is_live_scene(scn) && scn->registry->valid(entity))
        {
            if(auto* terrain = scn->registry->try_get<terrain_component>(entity))
            {
                // Derived from the modifiers, not an edit of its own: it takes no undo step.
                terrain->set_bake_key(bake.data->key);
            }
        }
    }
}

auto terrain_bake_service::request_bakes(rtti::context& ctx, scene& scn, bool cook_box3d) -> bool
{
    auto& registry = *scn.registry;
    auto& threads = ctx.get_cached<threader>();
    bool is_complete = true;
    registry.view<terrain_component>().each(
        [&](auto entity, auto&& /*terrain*/)
        {
            const terrain_ref ref{&scn, entity};
            auto& state = states_[ref];
            if(state.in_flight)
            {
                is_complete = false;
                return;
            }
            auto request = std::make_shared<terrain_bake_request>(make_terrain_bake_request(registry, entity, images_.get()));
            request->input.cook_box3d = cook_box3d;
            if(request->signature == state.signature && state.generation != 0)
            {
                return;
            }
            state.signature = request->signature;
            state.in_flight = true;
            const uint64_t generation = ++state.generation;
            auto images = images_;
            auto finished = finished_;
            auto previous_request = state.last_request;
            auto previous_data = state.last_data;
            threads.pool->schedule(tpp::job_desc{"Bake Terrain", ""},
                                   [request, images, finished, ref, generation, previous_request, previous_data]()
                                   {
                                       APP_SCOPE_PERF("Terrain/Bake");
                                       const poolstl::background_scope background;
                                       prepare_terrain_bake_input(request->input, *images);
                                       const uint64_t key = compute_terrain_bake_key(request->input);
                                       finished_bake result;
                                       result.terrain = ref;
                                       result.generation = generation;
                                       result.request = request;
                                       result.data = engine::context().get_cached<terrain_system>().find(key);
                                       if(!result.data)
                                       {
                                           result.data = bake_changes(request->input, previous_request, previous_data);
                                           result.is_new = result.data != nullptr;
                                       }
                                       finished->enqueue(std::move(result));
                                   });
        });
    return is_complete;
}

void terrain_bake_service::write_settled(std::chrono::steady_clock::time_point now)
{
    for(auto& [ref, state] : states_)
    {
        if(!state.unwritten || state.in_flight || now - state.made < WRITE_DELAY)
        {
            continue;
        }
        const uint64_t key = state.unwritten->key;
        const fs::path path = fs::resolve_protocol(terrain_system::get_bake_path(key));
        if(save_terrain_data(path, *state.unwritten))
        {
            APPLOG_TRACE("Terrain: bake {:016x} written to {}.", key, path.generic_string());
            state.written.push_back(key);
            while(state.written.size() > KEPT_FILES)
            {
                fs::error_code ec;
                fs::remove(fs::resolve_protocol(terrain_system::get_bake_path(state.written.front())), ec);
                state.written.pop_front();
            }
        }
        state.unwritten.reset();
    }
}

} // namespace unravel
