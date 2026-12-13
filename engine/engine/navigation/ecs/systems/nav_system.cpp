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

#include <concurrency/concurrentqueue.h>
#include <concurrency/parallel.h>
#include <concurrency/threading_mode.h>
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
/// The longest one frame's commit point spends putting baked tiles in: a scene that streams in spreads its tiles.
constexpr std::chrono::microseconds NAV_BAKED_TILES_TIME{500};
/// Last of the steps when play begins: after the player has loaded the scene play starts with.
constexpr int NAV_PLAY_BEGIN_PRIORITY = -1000000;

/// Where the area of @p id is in @p areas, which are by id, or where it would go.
template<typename Areas>
auto find_nav_area_place(Areas& areas, const hpp::uuid& id)
{
    return std::lower_bound(areas.begin(),
                            areas.end(),
                            id,
                            [](const nav_area_volume& area, const hpp::uuid& key)
                            {
                                return area.id < key;
                            });
}
} // namespace

/// The files the background pool read, handed back to the main thread. Kept alive by every read in flight.
struct nav_system::load_queue
{
    moodycamel::ConcurrentQueue<std::pair<uint64_t, std::shared_ptr<const nav_data>>> done;
};

nav_system::nav_system()
    : loads_(std::make_shared<load_queue>())
{
}

nav_system::~nav_system() = default;

auto nav_system::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::navigation_sync, this, &nav_system::on_frame_update);
    ev.on_play_begin.connect(sentinel_, NAV_PLAY_BEGIN_PRIORITY, this, &nav_system::on_play_begin);
    return true;
}

auto nav_system::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    states_.clear();
    volumes_.clear();
    pending_.clear();
    loaded_.clear();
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
    bool unreadable = false;
    if(auto data = find_known(key, unreadable); data || unreadable)
    {
        return data;
    }
    return remember_read(key, load_nav_data(fs::resolve_protocol(get_nav_bake_path(key))));
}

auto nav_system::find_known(uint64_t key, bool& unreadable) -> std::shared_ptr<const nav_data>
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = known_.find(key);
    if(found != known_.end())
    {
        if(auto data = found->second.lock())
        {
            unreadable = false;
            return data;
        }
        known_.erase(found);
    }
    unreadable = unreadable_.count(key) != 0;
    return nullptr;
}

auto nav_system::remember_read(uint64_t key, std::shared_ptr<const nav_data> data) -> std::shared_ptr<const nav_data>
{
    if(data && data->key != key)
    {
        APPLOG_WARNING("The navigation file of bake {:016x} holds another bake and was ignored.", key);
        data.reset();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if(!data)
    {
        unreadable_.insert(key);
        return nullptr;
    }
    known_[key] = data;
    return data;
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
    pending_.clear();
}

auto nav_system::get_pending_tile_count() const -> size_t
{
    return pending_.size();
}

auto nav_system::get_loading_count() const -> size_t
{
    return loading_.size();
}

auto nav_system::take_data(uint64_t key, bool in_background) -> std::shared_ptr<const nav_data>
{
    const auto loaded = loaded_.find(key);
    if(loaded != loaded_.end())
    {
        auto data = std::move(loaded->second);
        loaded_.erase(loaded);
        return data;
    }
    if(!in_background || is_single_threaded())
    {
        return find(key);
    }
    bool unreadable = false;
    if(auto data = find_known(key, unreadable); data || unreadable)
    {
        return data;
    }
    if(loading_.insert(key).second)
    {
        // The path is resolved here: the protocols are the main thread's.
        poolstl::get_background_pool().submit_detach(
            [queue = loads_, key, path = fs::resolve_protocol(get_nav_bake_path(key))]()
            {
                std::shared_ptr<const nav_data> data = load_nav_data(path);
                queue->done.enqueue({key, std::move(data)});
            });
    }
    return nullptr;
}

void nav_system::take_loaded()
{
    std::pair<uint64_t, std::shared_ptr<const nav_data>> item;
    while(loads_->done.try_dequeue(item))
    {
        auto& [key, data] = item;
        loading_.erase(key);
        if(auto kept = remember_read(key, std::move(data)))
        {
            loaded_[key] = std::move(kept);
        }
    }
}

auto nav_system::apply_settings(rtti::context& ctx, nav_world& world) -> nav_sync_budget
{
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
    return budget;
}

void nav_system::on_play_begin(rtti::context& ctx)
{
    if(!ctx.has<nav_world>() || !ctx.has<ecs>())
    {
        return;
    }
    APP_SCOPE_PERF("Navigation/Play Begin");
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(!scn.registry)
    {
        return;
    }
    // The scenes play starts with get their baked tiles whole, read at once: the first frame's scripts start on the
    // mesh, as in edit mode, where it was there before play. The player begins play before its first frame.
    auto& world = ctx.get_cached<nav_world>();
    apply_settings(ctx, world);
    sync_volumes(*scn.registry, world, true);
}

void nav_system::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    if(!ctx.has<nav_world>() || !ctx.has<ecs>())
    {
        return;
    }
    APP_SCOPE_PERF("Navigation/Sync");
    auto& world = ctx.get_cached<nav_world>();
    const nav_sync_budget budget = apply_settings(ctx, world);
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(scn.registry)
    {
        const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
        // While the splash shows, the scene holds the splash and not the game: the areas play starts with are read
        // once the game runs.
        const bool is_game_running = is_playing && !ctx.get_cached<play_mode>().is_splash();
        // The end of play hands the volumes the game changed back to sync_volumes before it runs.
        if(!is_game_running)
        {
            end_runtime(world);
        }
        nav_volume_sync_options options;
        options.max_tiles = budget.max_tiles;
        options.max_time = NAV_BAKED_TILES_TIME;
        options.load_in_background = true;
        options.views = get_build_views(*scn.registry);
        sync_volumes(*scn.registry, world, is_playing, options);
        sync_area_overlays(*scn.registry, world, is_game_running);
        sync_links(*scn.registry, world);
        if(is_game_running)
        {
            update_runtime(*scn.registry, world, times.scaled.count(), std::move(options.views));
        }
    }
    world.sync(budget);
}

void nav_system::sync_links(entt::registry& registry, nav_world& world)
{
    link_entities_.clear();
    for(const auto entity : registry.view<nav_link_component>())
    {
        const auto& link = registry.get<nav_link_component>(entity);
        const uint32_t id = get_nav_link_id(entt::const_handle(registry, entity));
        world.set_link_enabled(id, link.enabled);
        link_entities_[id] = entity;
    }
}

auto nav_system::find_link_entity(uint32_t id) const -> entt::entity
{
    const auto found = link_entities_.find(id);
    return found != link_entities_.end() ? found->second : entt::null;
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

void nav_system::connect_runtime(nav_world& world)
{
    if(runtime_world_ != &world)
    {
        runtime_world_ = &world;
        world.on_tile_built.connect(sentinel_, &runtime_, &nav_runtime_builder::on_tile_built);
    }
}

void nav_system::update_runtime(entt::registry& registry, nav_world& world, float dt, std::vector<math::vec3> views)
{
    connect_runtime(world);
    nav_runtime_frame frame;
    frame.volumes = &volumes_;
    frame.agent_types = &world.get_agent_types();
    frame.tile_size = world.get_tile_size();
    frame.area_costs = &area_costs_;
    frame.areas = &play_areas_;
    frame.links = &play_links_;
    frame.baked_areas = &baked_areas_;
    frame.baked_links = &baked_links_;
    frame.dt = dt;
    frame.views = std::move(views);
    APP_SCOPE_PERF("Navigation/Runtime Updates");
    runtime_.update(registry, world, frame);
}

void nav_system::end_runtime(nav_world& world)
{
    connect_runtime(world);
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
            play_areas_.clear();
            play_links_.clear();
            baked_areas_.clear();
            baked_link_map_.clear();
            baked_links_.clear();
            overlay_volume_groups_.clear();
            was_playing_ = false;
        }
        return;
    }
    const bool is_play_start = !was_playing_;
    was_playing_ = true;
    gather_play_marks(registry, is_play_start);
    std::unordered_set<uint64_t> present;
    for(const auto& area : play_areas_)
    {
        const uint64_t owner = get_nav_volume_owner(area.id);
        present.insert(owner);
        const auto* baked = find_baked_area(area.id);
        if(baked != nullptr && baked->hash == area.hash)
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

void nav_system::gather_play_marks(entt::registry& registry, bool is_play_start)
{
    const auto loaded_groups = take_loaded_volume_groups(registry, is_play_start);
    play_areas_ = get_nav_area_volumes(registry);
    play_links_ = get_nav_link_sources(registry);
    if(is_play_start)
    {
        baked_areas_ = play_areas_;
        baked_link_map_.clear();
    }
    else if(loaded_groups.empty())
    {
        return;
    }
    const auto is_baked = [&](entt::entity entity)
    {
        return is_play_start || loaded_groups.count(find_scene_group(entt::handle(registry, entity))) != 0;
    };
    // A scene that loads in play brings its areas as its volumes were baked with them; one already an overlay stays
    // one.
    if(!is_play_start)
    {
        for(const auto entity : registry.view<nav_area_component, transform_component, active_component>())
        {
            const entt::const_handle handle(registry, entity);
            if(handle.get<nav_area_component>().mode != nav_area_mode::mark_volume || !is_baked(entity))
            {
                continue;
            }
            const auto id = get_nav_entity_uuid(handle);
            const auto place = find_nav_area_place(baked_areas_, id);
            const bool is_known = (place != baked_areas_.end() && place->id == id) ||
                                  overlaid_areas_.count(get_nav_volume_owner(id)) != 0;
            const auto now = find_nav_area_place(play_areas_, id);
            if(!is_known && now != play_areas_.end() && now->id == id)
            {
                baked_areas_.insert(place, *now);
            }
        }
    }
    // And its links.
    bool links_changed = is_play_start;
    for(const auto entity : registry.view<nav_link_component, transform_component, active_component>())
    {
        if(!is_baked(entity))
        {
            continue;
        }
        const entt::const_handle handle(registry, entity);
        const auto id = get_nav_entity_uuid(handle);
        if(baked_link_map_.count(id) == 0)
        {
            baked_link_map_.emplace(id, get_nav_link_source(handle));
            links_changed = true;
        }
    }
    if(links_changed)
    {
        baked_links_.clear();
        for(const auto& [id, link] : baked_link_map_)
        {
            baked_links_.push_back(link);
        }
    }
}

auto nav_system::find_baked_area(const hpp::uuid& id) const -> const nav_area_volume*
{
    const auto found = find_nav_area_place(baked_areas_, id);
    return found != baked_areas_.end() && found->id == id ? &*found : nullptr;
}

auto nav_system::take_loaded_volume_groups(entt::registry& registry, bool is_play_start)
    -> std::unordered_set<scene_group_id>
{
    std::unordered_set<scene_group_id> groups;
    for(const auto& volume : volumes_)
    {
        groups.insert(find_scene_group(entt::handle(registry, volume.entity)));
    }
    std::unordered_set<scene_group_id> loaded;
    if(!is_play_start)
    {
        for(const auto group : groups)
        {
            if(overlay_volume_groups_.count(group) == 0)
            {
                loaded.insert(group);
            }
        }
    }
    overlay_volume_groups_ = std::move(groups);
    return loaded;
}

void nav_system::sync_volumes(entt::registry& registry,
                              nav_world& world,
                              bool is_playing,
                              const nav_volume_sync_options& options)
{
    take_loaded();
    volumes_ = get_nav_volumes(registry);
    std::unordered_set<uint64_t> present;
    std::unordered_set<uint64_t> wanted_keys;
    for(const auto& volume : volumes_)
    {
        present.insert(volume.owner);
        auto& state = states_[volume.owner];
        if(is_playing && volume.bake == nav_bake::in_game)
        {
            // The game builds these when it asks: play starts without the tiles built ahead of time.
            if(!state.cleared_for_play)
            {
                world.remove_owner(volume.owner);
                drop_pending(volume.owner);
                state = {};
                state.cleared_for_play = true;
            }
            continue;
        }
        state.cleared_for_play = false;
        const uint64_t wanted = volume.bake == nav_bake::ahead_of_time ? volume.bake_key : 0;
        if(wanted == 0 && state.key != 0)
        {
            // The volume let go of its file (cleared, or set to bake in game): its tiles go with it.
            world.remove_owner(volume.owner);
            drop_pending(volume.owner);
            state = {};
            continue;
        }
        if(wanted == 0 || wanted == state.key)
        {
            continue;
        }
        wanted_keys.insert(wanted);
        auto data = take_data(wanted, options.load_in_background);
        if(!data)
        {
            continue;
        }
        apply(world, volume, data);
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
        drop_pending(it->first);
        it = states_.erase(it);
    }
    // A file read for a volume that went before it was taken.
    for(auto it = loaded_.begin(); it != loaded_.end();)
    {
        it = wanted_keys.count(it->first) != 0 ? std::next(it) : loaded_.erase(it);
    }
    put_pending(world, options);
}

void nav_system::drop_pending(uint64_t owner)
{
    pending_.erase(std::remove_if(pending_.begin(),
                                  pending_.end(),
                                  [&](const pending_tile& tile)
                                  {
                                      return tile.owner == owner;
                                  }),
                   pending_.end());
}

auto nav_system::is_pending_order_current(const std::vector<math::vec3>& views, float tile_size) const -> bool
{
    if(!is_pending_sorted_ || views.size() != pending_views_.size())
    {
        return false;
    }
    for(size_t i = 0; i < views.size(); ++i)
    {
        const math::vec3 moved = views[i] - pending_views_[i];
        if(math::length(math::vec2(moved.x, moved.z)) > tile_size * 0.25f)
        {
            return false;
        }
    }
    return true;
}

void nav_system::put_pending(nav_world& world, const nav_volume_sync_options& options)
{
    if(pending_.empty())
    {
        return;
    }
    const float tile_size = world.get_tile_size();
    if(!is_pending_order_current(options.views, tile_size))
    {
        for(auto& tile : pending_)
        {
            const auto& source = tile.data->agent_types[tile.data_agent].tiles[tile.data_tile];
            const math::vec2 middle((float(source.x) + 0.5f) * tile_size, (float(source.z) + 0.5f) * tile_size);
            tile.distance = options.views.empty() ? 0.0f : std::numeric_limits<float>::max();
            for(const auto& view : options.views)
            {
                tile.distance = std::min(tile.distance, math::distance(middle, math::vec2(view.x, view.z)));
            }
        }
        // The nearest last, so they come off the back; taking them off keeps the rest in order.
        std::stable_sort(pending_.begin(),
                         pending_.end(),
                         [](const pending_tile& lhs, const pending_tile& rhs)
                         {
                             return lhs.distance > rhs.distance;
                         });
        is_pending_sorted_ = true;
        pending_views_ = options.views;
    }
    const auto started = std::chrono::steady_clock::now();
    size_t put = 0;
    while(!pending_.empty() && put < options.max_tiles)
    {
        // In the budget's own unit: an unlimited budget in the clock's finer one would overflow.
        const auto spent = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
        if(put > 0 && spent >= options.max_time)
        {
            break;
        }
        const pending_tile tile = std::move(pending_.back());
        pending_.pop_back();
        const auto& source = tile.data->agent_types[tile.data_agent].tiles[tile.data_tile];
        const nav_tile_coord coord{source.x, source.z};
        world.set_tile(tile.agent_type,
                       coord,
                       tile.owner,
                       source.data,
                       source.source_hash,
                       source.voxel_cache,
                       source.graph);
        // While the game plays, the marks over the tile go in again: an obstacle that stood there before it came.
        runtime_.on_baked_tile_placed(tile.owner, tile.agent_type, coord);
        ++put;
    }
}

void nav_system::apply(nav_world& world, const nav_volume_info& volume, const std::shared_ptr<const nav_data>& data)
{
    drop_pending(volume.owner);
    if(data->tile_size != world.get_tile_size() || !data->is_current())
    {
        return;
    }
    const auto& world_types = world.get_agent_types();
    std::set<std::pair<uint32_t, nav_tile_coord>> kept;
    for(size_t agent_slot = 0; agent_slot < data->agent_types.size(); ++agent_slot)
    {
        const auto& agent = data->agent_types[agent_slot];
        const auto found = find_nav_agent_type(world_types, agent.name);
        if(!found)
        {
            continue;
        }
        const uint32_t index = *found;
        const auto config = make_nav_build_config(world_types[index], volume.detail, world.get_tile_size());
        if(!volume.agent_types.has(index) || hash_nav_build_config(config) != agent.config_hash)
        {
            continue;
        }
        for(size_t tile_slot = 0; tile_slot < agent.tiles.size(); ++tile_slot)
        {
            const auto& tile = agent.tiles[tile_slot];
            const nav_tile_coord coord{tile.x, tile.z};
            kept.insert({index, coord});
            const auto* existing = world.find_tile(index, coord);
            if(existing != nullptr && existing->owner == volume.owner && existing->source_hash == tile.source_hash)
            {
                continue;
            }
            pending_tile pending;
            pending.owner = volume.owner;
            pending.agent_type = index;
            pending.data_agent = agent_slot;
            pending.data_tile = tile_slot;
            pending.data = data;
            pending_.push_back(std::move(pending));
            is_pending_sorted_ = false;
        }
    }
    const auto is_kept = [&](uint32_t index, const nav_tile_coord& coord)
    {
        return kept.count({index, coord}) != 0;
    };
    for(const auto& [index, coord] : world.find_owner_tiles_gone(volume.owner, is_kept))
    {
        world.remove_tile(index, coord, volume.owner);
    }
    world.forget_refused(volume.owner, is_kept);
}

} // namespace unravel
