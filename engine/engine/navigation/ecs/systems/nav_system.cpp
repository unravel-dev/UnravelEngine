#include "nav_system.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/events.h>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/nav_world.h>
#include <engine/play_mode.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/settings/settings.h>

#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <set>

namespace unravel
{

namespace
{
/// The data published last that stay found while nothing else holds them: an undo a moment later finds its bake.
constexpr size_t RECENT_NAV_PUBLISHES = 4;
/// The most cameras and agents builds are ordered by.
constexpr size_t NAV_MAX_BUILD_VIEWS = 64;
} // namespace

nav_system::nav_system() = default;
nav_system::~nav_system() = default;

auto nav_system::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::navigation_sync, this, &nav_system::on_frame_update);
    return true;
}

auto nav_system::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    states_.clear();
    volumes_.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    known_.clear();
    recent_.clear();
    unreadable_.clear();
    return true;
}

void nav_system::publish(std::shared_ptr<const nav_data> data)
{
    if(!data || data->key == 0)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    known_[data->key] = data;
    unreadable_.erase(data->key);
    recent_.push_back(std::move(data));
    while(recent_.size() > RECENT_NAV_PUBLISHES)
    {
        recent_.pop_front();
    }
}

auto nav_system::find(uint64_t key) -> std::shared_ptr<const nav_data>
{
    if(key == 0)
    {
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = known_.find(key);
        if(found != known_.end())
        {
            if(auto data = found->second.lock())
            {
                return data;
            }
            known_.erase(found);
        }
        if(unreadable_.count(key) != 0)
        {
            return nullptr;
        }
    }
    std::shared_ptr<const nav_data> loaded = load_nav_data(fs::resolve_protocol(get_nav_bake_path(key)));
    if(loaded && loaded->key != key)
    {
        APPLOG_WARNING("The navigation file of bake {:016x} holds another bake and was ignored.", key);
        loaded.reset();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if(!loaded)
    {
        unreadable_.insert(key);
        return nullptr;
    }
    known_[key] = loaded;
    return loaded;
}

auto nav_system::find_applied(uint64_t owner) const -> std::shared_ptr<const nav_data>
{
    const auto found = states_.find(owner);
    return found != states_.end() ? found->second.data : nullptr;
}

auto nav_system::get_volumes() const -> const std::vector<nav_volume_info>&
{
    return volumes_;
}

auto nav_system::configure_world(nav_world& world, const std::vector<nav_agent_type>& agent_types, float tile_size) -> bool
{
    std::vector<nav_agent_type> types = agent_types;
    if(types.empty())
    {
        types.emplace_back();
    }
    const float size = tile_size > 0.0f ? tile_size : NAV_DEFAULT_TILE_SIZE;
    if(world.get_agent_types() == types && world.get_tile_size() == size)
    {
        return false;
    }
    world.configure(types, size);
    return true;
}

void nav_system::reset_volumes()
{
    states_.clear();
}

void nav_system::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    if(!ctx.has<nav_world>() || !ctx.has<ecs>())
    {
        return;
    }
    APP_SCOPE_PERF("Navigation/Sync");
    auto& world = ctx.get_cached<nav_world>();
    nav_sync_budget budget;
    if(ctx.has<settings>())
    {
        const auto& navigation = ctx.get<settings>().navigation;
        if(configure_world(world, navigation.agent_types, navigation.tile_size))
        {
            reset_volumes();
        }
        budget.build_time =
            std::chrono::microseconds(int64_t(std::clamp(navigation.single_thread_budget_ms, 0.1f, 16.0f) * 1000.0f));
        world.set_path_search_budget(navigation.path_search_budget);
        const bool costs_changed = area_costs_.size() != navigation.areas.size() ||
                                   !std::equal(area_costs_.begin(),
                                               area_costs_.end(),
                                               navigation.areas.begin(),
                                               [](float cost, const nav_area_type& area)
                                               {
                                                   return cost == area.cost;
                                               });
        if(costs_changed)
        {
            area_costs_.clear();
            for(const auto& area : navigation.areas)
            {
                area_costs_.push_back(area.cost);
            }
            world.set_area_costs(area_costs_);
        }
    }
    else if(world.get_agent_types().empty())
    {
        configure_world(world, {}, NAV_DEFAULT_TILE_SIZE);
    }
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(scn.registry)
    {
        const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
        // While the splash shows, the scene holds the splash and not the game: the areas play starts with are read
        // once the game runs.
        const bool is_game_running = is_playing && !ctx.get_cached<play_mode>().is_splash();
        // The end of play hands the volumes the game changed back to sync_volumes before it runs.
        if(!is_game_running && runtime_.is_active())
        {
            sync_runtime(*scn.registry, world, false, {}, world.get_tile_size(), 0.0f, {});
        }
        sync_volumes(*scn.registry, world, is_playing);
        sync_area_overlays(*scn.registry, world, is_game_running);
        sync_links(*scn.registry, world);
        if(is_game_running)
        {
            const auto& agent_types = world.get_agent_types();
            sync_runtime(*scn.registry,
                         world,
                         true,
                         agent_types,
                         world.get_tile_size(),
                         times.scaled.count(),
                         get_build_views(*scn.registry));
        }
    }
    world.sync(budget);
}

void nav_system::sync_links(entt::registry& registry, nav_world& world)
{
    for(const auto entity : registry.view<nav_link_component>())
    {
        const auto& link = registry.get<nav_link_component>(entity);
        world.set_link_enabled(get_nav_link_id(entt::const_handle(registry, entity)), link.enabled);
    }
}

auto nav_system::get_build_views(entt::registry& registry) -> std::vector<math::vec3>
{
    std::vector<math::vec3> views;
    auto cameras = registry.view<camera_component, transform_component, active_component>();
    for(const auto entity : cameras)
    {
        views.push_back(cameras.get<transform_component>(entity).get_position_global());
    }
    // The agents too, a few of them: the tiles under the action land first.
    auto agents = registry.view<nav_agent_component, transform_component, active_component>();
    for(const auto entity : agents)
    {
        if(views.size() >= NAV_MAX_BUILD_VIEWS)
        {
            break;
        }
        views.push_back(agents.get<transform_component>(entity).get_position_global());
    }
    return views;
}

void nav_system::sync_runtime(entt::registry& registry,
                              nav_world& world,
                              bool is_game_running,
                              const std::vector<nav_agent_type>& agent_types,
                              float tile_size,
                              float dt,
                              std::vector<math::vec3> views)
{
    if(runtime_world_ != &world)
    {
        runtime_world_ = &world;
        world.on_tile_built.connect(sentinel_, &runtime_, &nav_runtime_builder::on_tile_built);
    }
    if(!is_game_running)
    {
        if(!runtime_.is_active())
        {
            return;
        }
        // Play-time tiles go; the baked ones go back in at the next sync_volumes.
        for(const uint64_t owner : runtime_.end(world))
        {
            const auto found = states_.find(owner);
            if(found != states_.end())
            {
                world.remove_owner(owner);
                found->second = {};
            }
        }
        return;
    }
    nav_runtime_frame frame;
    frame.volumes = &volumes_;
    frame.agent_types = &agent_types;
    frame.tile_size = tile_size;
    frame.dt = dt;
    frame.views = std::move(views);
    APP_SCOPE_PERF("Navigation/Runtime Updates");
    runtime_.update(registry, world, frame);
}

auto nav_system::get_runtime() -> nav_runtime_builder&
{
    return runtime_;
}

auto nav_system::get_runtime() const -> const nav_runtime_builder&
{
    return runtime_;
}

void nav_system::sync_area_overlays(entt::registry& registry, nav_world& world, bool is_game_running)
{
    if(!is_game_running)
    {
        if(was_playing_)
        {
            for(const auto& [owner, hash] : overlaid_areas_)
            {
                world.remove_cost_overlay(owner);
            }
            overlaid_areas_.clear();
            play_start_areas_.clear();
            was_playing_ = false;
        }
        return;
    }
    const bool is_play_start = !was_playing_;
    was_playing_ = true;
    std::unordered_set<uint64_t> present;
    for(const auto entity : registry.view<nav_area_component, transform_component>())
    {
        const entt::const_handle handle(registry, entity);
        if(handle.get<nav_area_component>().mode != nav_area_mode::mark_volume || !handle.all_of<active_component>())
        {
            continue;
        }
        const auto area = get_nav_area_volume(handle);
        const uint64_t owner = get_nav_volume_owner(area.id);
        present.insert(owner);
        if(is_play_start)
        {
            play_start_areas_[owner] = area.hash;
            continue;
        }
        const auto baked = play_start_areas_.find(owner);
        if(baked != play_start_areas_.end() && baked->second == area.hash)
        {
            // Back where play found it: the baked tiles mark it.
            if(overlaid_areas_.erase(owner) != 0)
            {
                world.remove_cost_overlay(owner);
            }
            continue;
        }
        const auto overlaid = overlaid_areas_.find(owner);
        if(overlaid == overlaid_areas_.end() || overlaid->second != area.hash)
        {
            world.set_cost_overlay(owner, area.mark, area.agent_types);
            overlaid_areas_[owner] = area.hash;
        }
    }
    for(auto it = overlaid_areas_.begin(); it != overlaid_areas_.end();)
    {
        if(present.count(it->first) != 0)
        {
            ++it;
            continue;
        }
        world.remove_cost_overlay(it->first);
        it = overlaid_areas_.erase(it);
    }
}

void nav_system::sync_volumes(entt::registry& registry, nav_world& world, bool is_playing)
{
    volumes_ = get_nav_volumes(registry);
    std::unordered_set<uint64_t> present;
    for(const auto& volume : volumes_)
    {
        present.insert(volume.owner);
        auto& state = states_[volume.owner];
        if(is_playing && volume.bake == nav_bake::in_game)
        {
            // The game builds these when it asks: play starts without the editor's tiles.
            if(!state.cleared_for_play)
            {
                world.remove_owner(volume.owner);
                state = {};
                state.cleared_for_play = true;
            }
            continue;
        }
        state.cleared_for_play = false;
        const uint64_t wanted = volume.bake == nav_bake::in_editor ? volume.bake_key : 0;
        if(wanted == 0 && state.key != 0)
        {
            // The volume let go of its file (cleared, or set to bake in game): its tiles go with it.
            world.remove_owner(volume.owner);
            state = {};
            continue;
        }
        if(wanted == 0 || wanted == state.key)
        {
            continue;
        }
        auto data = find(wanted);
        if(!data)
        {
            continue;
        }
        apply(world, volume, *data);
        state.key = wanted;
        state.data = std::move(data);
    }
    for(auto it = states_.begin(); it != states_.end();)
    {
        if(present.count(it->first) != 0)
        {
            ++it;
            continue;
        }
        world.remove_owner(it->first);
        it = states_.erase(it);
    }
}

void nav_system::apply(nav_world& world, const nav_volume_info& volume, const nav_data& data)
{
    if(data.tile_size != world.get_tile_size() || !data.is_current())
    {
        return;
    }
    const auto& world_types = world.get_agent_types();
    std::set<std::pair<uint32_t, nav_tile_coord>> kept;
    for(const auto& agent : data.agent_types)
    {
        const auto found = std::find_if(world_types.begin(),
                                        world_types.end(),
                                        [&](const nav_agent_type& type)
                                        {
                                            return type.name == agent.name;
                                        });
        if(found == world_types.end())
        {
            continue;
        }
        const auto index = uint32_t(found - world_types.begin());
        const auto config = make_nav_build_config(*found, volume.detail, world.get_tile_size());
        if(!volume.agent_types.has(index) || hash_nav_build_config(config) != agent.config_hash)
        {
            continue;
        }
        for(const auto& tile : agent.tiles)
        {
            const nav_tile_coord coord{tile.x, tile.z};
            kept.insert({index, coord});
            const auto* existing = world.find_tile(index, coord);
            if(existing != nullptr && existing->owner == volume.owner && existing->source_hash == tile.source_hash)
            {
                continue;
            }
            std::shared_ptr<const std::vector<uint8_t>> voxel_cache;
            if(!tile.voxel_cache.empty())
            {
                voxel_cache = std::make_shared<const std::vector<uint8_t>>(tile.voxel_cache);
            }
            world.set_tile(index, coord, volume.owner, tile.data, tile.source_hash, std::move(voxel_cache));
        }
    }
    for(uint32_t index = 0; index < uint32_t(world_types.size()); ++index)
    {
        std::vector<nav_tile_coord> gone;
        for(const auto& [coord, tile] : world.get_tiles(index))
        {
            if(tile.owner == volume.owner && kept.count({index, coord}) == 0)
            {
                gone.push_back(coord);
            }
        }
        for(const auto& coord : gone)
        {
            world.remove_tile(index, coord, volume.owner);
        }
    }
    world.forget_refused(volume.owner,
                         [&](uint32_t index, const nav_tile_coord& coord)
                         {
                             return kept.count({index, coord}) != 0;
                         });
}

} // namespace unravel
