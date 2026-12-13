#include "nav_bake_service.h"
#include "nav_editing.h"

#include <editor/editing/editing_manager.h>
#include <editor/format/format_bytes.h>

#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/events.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_build_scheduler.h>
#include <engine/navigation/nav_world.h>
#include <engine/play_mode.h>
#include <engine/profiler/profiler.h>
#include <engine/settings/settings.h>

#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <engine/navigation/nav_hash.h>

#include <entt/entity/registry.hpp>

#include <algorithm>

namespace unravel
{

namespace
{
/// How long a volume holds still before its file is written: a drag writes one file, not one a check.
constexpr std::chrono::milliseconds NAV_WRITE_DELAY{1000};
/// How often the volumes are checked: their builds requested, their files made and their statuses read.
constexpr std::chrono::milliseconds NAV_CHECK_INTERVAL{100};
/// How often a check gathers what the volumes build from with no edit since the last gather: what changes the
/// scene outside an edit (an asset imported again, a script that runs in edit mode) is seen within this.
constexpr std::chrono::milliseconds NAV_QUIET_GATHER_INTERVAL{1000};
/// The files written for a volume this session that stay: the current one and the one before, for an undo.
constexpr size_t NAV_KEPT_FILES = 2;

/// What a volume's plan is made from besides the scene's sources: its own settings and the project's.
auto get_volume_signature(const nav_volume_info& volume, uint64_t sources_hash, uint64_t settings_hash) -> uint64_t
{
    uint64_t hash = mix_nav_value(sources_hash, settings_hash);
    hash = mix_nav_value(hash, volume.owner);
    hash = mix_nav_value(hash, volume.bounds.min);
    hash = mix_nav_value(hash, volume.bounds.max);
    hash = mix_nav_value(hash, volume.gather.geometry);
    hash = mix_nav_value(hash, volume.gather.include_layers.mask);
    hash = mix_nav_value(hash, volume.detail);
    hash = mix_nav_value(hash, volume.runtime_updates);
    hash = mix_nav_value(hash, volume.agent_types.bits);
    return hash;
}

auto get_settings_hash(const nav_project_settings& project) -> uint64_t
{
    const auto& agent_types = project.agent_types;
    uint64_t hash = mix_nav_value(0, project.tile_size);
    for(const float cost : project.area_costs)
    {
        hash = mix_nav_value(hash, cost);
    }
    for(const auto& type : agent_types)
    {
        hash = mix_nav_hash(hash, type.name.data(), type.name.size());
        hash = mix_nav_value(hash, type.radius);
        hash = mix_nav_value(hash, type.height);
        hash = mix_nav_value(hash, type.step_height);
        hash = mix_nav_value(hash, type.max_slope);
        hash = mix_nav_value(hash, type.generate_links);
        hash = mix_nav_value(hash, type.max_drop);
        hash = mix_nav_value(hash, type.max_jump);
    }
    return hash;
}

auto is_playing(rtti::context& ctx) -> bool
{
    return ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
}

} // namespace

auto describe_nav_volume_status(const nav_volume_status& status) -> std::string
{
    switch(status.state)
    {
        case nav_volume_state::building:
            return fmt::format("Building {} of {} tiles.", status.tiles_building, status.tiles);
        case nav_volume_state::stale:
            return fmt::format("Out of date: {} of {} tiles changed since the last build. Build makes it match the "
                               "scene.",
                               status.tiles - std::min(status.tiles, status.tiles_built),
                               status.tiles);
        case nav_volume_state::failed:
            return fmt::format("Failed: {} problems.", status.problems.size());
        case nav_volume_state::waiting:
            return fmt::format("Waiting for the assets of {} entit{} to load before it builds.",
                               status.waiting,
                               status.waiting == 1 ? "y" : "ies");
        case nav_volume_state::cleared:
            return "Cleared: it has no mesh until it is built.";
        case nav_volume_state::in_game:
            return fmt::format("Built in game: {} tiles, none built in the editor.", status.tiles);
        case nav_volume_state::empty:
            return "Empty: it covers no tile for any agent type.";
        case nav_volume_state::ready:
        default:
            return fmt::format("Ready: {} tiles, {} polygons, {}.",
                               status.tiles,
                               status.polygons,
                               format_bytes(uint64_t(status.mesh_bytes + status.graph_bytes + status.cache_bytes), 1));
    }
}

auto get_nav_volume_state_name(nav_volume_state state) -> const char*
{
    switch(state)
    {
        case nav_volume_state::ready:
            return "Ready";
        case nav_volume_state::building:
            return "Building";
        case nav_volume_state::stale:
            return "Out of Date";
        case nav_volume_state::failed:
            return "Failed";
        case nav_volume_state::waiting:
            return "Waiting";
        case nav_volume_state::cleared:
            return "Cleared";
        case nav_volume_state::in_game:
            return "Built in Game";
        case nav_volume_state::empty:
        default:
            return "Empty";
    }
}

nav_bake_service::nav_bake_service() = default;
nav_bake_service::~nav_bake_service() = default;

auto nav_bake_service::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    // Before the commit point, which puts in the tiles this frame's builds finish.
    ev.on_frame_update.connect(sentinel_, frame_update_priority::editing, this, &nav_bake_service::on_frame_update);
    ctx.get_cached<nav_world>().on_tile_built.connect(sentinel_, this, &nav_bake_service::on_tile_built);
    return true;
}

auto nav_bake_service::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    // A scene saved a moment before the editor closes names a file still waiting out its delay.
    for(auto& [owner, bake] : bakes_)
    {
        write_file(bake);
    }
    bakes_.clear();
    statuses_.clear();
    return true;
}

auto nav_bake_service::get_statuses() const -> const std::vector<nav_volume_status>&
{
    return statuses_;
}

auto nav_bake_service::is_busy() const -> bool
{
    return std::any_of(statuses_.begin(),
                       statuses_.end(),
                       [](const nav_volume_status& status)
                       {
                           return status.state == nav_volume_state::building || status.state == nav_volume_state::waiting;
                       });
}

auto nav_bake_service::is_settled(rtti::context& ctx) const -> bool
{
    // A file read in the background, and its tiles put in a few a frame, come after the volume's state says ready.
    const auto& system = ctx.get_cached<nav_system>();
    if(system.get_loading_count() != 0 || system.get_pending_tile_count() != 0)
    {
        return false;
    }
    return std::none_of(statuses_.begin(),
                        statuses_.end(),
                        [](const nav_volume_status& status)
                        {
                            return status.state == nav_volume_state::building ||
                                   status.state == nav_volume_state::waiting || status.state == nav_volume_state::stale;
                        });
}

void nav_bake_service::set_auto_rebuild(bool enabled)
{
    auto_rebuild_ = enabled;
    request_check();
}

auto nav_bake_service::build_all(rtti::context& ctx) -> size_t
{
    size_t requested = 0;
    for(auto& [owner, bake] : bakes_)
    {
        requested += build(ctx, owner);
    }
    // A volume made since the last check is built by the next one.
    wants_all_ = !is_playing(ctx);
    request_check();
    return requested;
}

auto nav_bake_service::build(rtti::context& ctx, uint64_t owner) -> size_t
{
    const auto found = bakes_.find(owner);
    if(found == bakes_.end() || is_playing(ctx))
    {
        return 0;
    }
    auto& bake = found->second;
    bake.held = false;
    bake.wanted = true;
    // A failed tile is tried again.
    bake.errors.clear();
    request_check();
    return request_tiles(ctx, bake);
}

void nav_bake_service::clear(rtti::context& ctx, uint64_t owner)
{
    const auto found = bakes_.find(owner);
    if(found == bakes_.end() || is_playing(ctx))
    {
        return;
    }
    auto& bake = found->second;
    ctx.get_cached<nav_world>().remove_owner(owner);
    bake.held = true;
    bake.wanted = false;
    bake.built.clear();
    bake.pending.clear();
    bake.errors.clear();
    bake.assembled_key = 0;
    bake.unwritten.reset();
    set_volume_key(ctx, bake, 0);
    ctx.get_cached<nav_system>().reset_volumes();
    request_check();
}

auto nav_bake_service::find_tile_source(uint32_t agent_type, const nav_tile_coord& coord, uint64_t owner) const
    -> hpp::optional<nav_tile_source>
{
    hpp::optional<nav_tile_source> found;
    for(const auto& [bake_owner, bake] : bakes_)
    {
        if(!bake.plan || (found && bake_owner != owner))
        {
            continue;
        }
        const auto& tiles = bake.plan->tiles;
        const auto tile = std::find_if(tiles.begin(),
                                       tiles.end(),
                                       [&](const nav_tile_plan& plan)
                                       {
                                           return plan.agent_type == agent_type && plan.coord == coord;
                                       });
        if(tile == tiles.end())
        {
            continue;
        }
        nav_tile_source source;
        source.entity = bake.entity;
        source.owner = bake_owner;
        source.plan = bake.plan;
        source.index = size_t(tile - tiles.begin());
        const auto error = bake.errors.find({agent_type, coord});
        source.error = error != bake.errors.end() ? error->second : std::string();
        found = std::move(source);
        if(bake_owner == owner)
        {
            break;
        }
    }
    return found;
}

void nav_bake_service::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    (void)times;
    // Edits made while playing are dropped at play end: the files of the scene as it was stay.
    if(is_playing(ctx))
    {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if(now - checked_ >= NAV_CHECK_INTERVAL)
    {
        checked_ = now;
        APP_SCOPE_PERF("Navigation/Bake Check");
        check(ctx, now);
        ++check_count_;
    }
    write_settled(now);
}

void nav_bake_service::on_tile_built(const nav_build_result& result)
{
    const auto found = bakes_.find(result.owner);
    if(found == bakes_.end())
    {
        return;
    }
    auto& bake = found->second;
    const tile_key key{result.agent_type, result.output.coord};
    const auto pending = bake.pending.find(key);
    if(pending != bake.pending.end() && pending->second == result.source_hash)
    {
        bake.pending.erase(pending);
    }
    const auto planned = bake.plan_hashes.find(key);
    if(planned == bake.plan_hashes.end() || planned->second != result.source_hash)
    {
        return;
    }
    if(!result.output.error.empty())
    {
        bake.errors[key] = result.output.error;
        return;
    }
    bake.errors.erase(key);
    bake.built[key] =
        nav_built_tile{result.source_hash, result.output.data, result.output.voxel_cache, result.output.graph};
}

auto nav_bake_service::is_gather_due(rtti::context& ctx,
                                     const std::vector<nav_volume_info>& volumes,
                                     std::chrono::steady_clock::time_point now) const -> bool
{
    if(wants_gather_ || wants_all_ || now - gathered_ >= NAV_QUIET_GATHER_INTERVAL ||
       ctx.get_cached<editing_manager>().get_edit_revision() != gathered_revision_)
    {
        return true;
    }
    // A volume not planned yet, or one whose sources still load, needs them each check.
    return std::any_of(volumes.begin(),
                       volumes.end(),
                       [&](const nav_volume_info& volume)
                       {
                           const auto found = bakes_.find(volume.owner);
                           return found == bakes_.end() || !found->second.plan || found->second.waiting > 0;
                       });
}

void nav_bake_service::check(rtti::context& ctx, std::chrono::steady_clock::time_point now)
{
    auto& world = ctx.get_cached<nav_world>();
    auto& system = ctx.get_cached<nav_system>();
    const auto project = get_nav_project_settings(ctx);
    // The world takes the project's settings before anything is requested: a change of them drops every build.
    if(nav_system::configure_world(world, project.agent_types, project.tile_size))
    {
        system.reset_volumes();
        for(auto& [owner, bake] : bakes_)
        {
            bake.pending.clear();
        }
        wants_gather_ = true;
    }
    auto& scn = ctx.get_cached<ecs>().get_scene();
    std::vector<nav_volume_info> volumes;
    if(scn.registry)
    {
        volumes = get_nav_volumes(*scn.registry);
    }
    // A volume gone from the scene leaves its bake; the nav system takes its tiles out. A volume set to bake in game
    // takes its editor tiles out with its bake: the editor shows none for it.
    for(auto it = bakes_.begin(); it != bakes_.end();)
    {
        const auto volume = std::find_if(volumes.begin(),
                                         volumes.end(),
                                         [&](const nav_volume_info& item)
                                         {
                                             return item.owner == it->first;
                                         });
        if(volume != volumes.end() && volume->bake == nav_bake::ahead_of_time)
        {
            ++it;
            continue;
        }
        if(volume != volumes.end())
        {
            world.get_scheduler().cancel_owner(it->first);
            world.remove_owner(it->first);
        }
        // The scene may have been saved naming the file the bake was waiting to write.
        write_file(it->second);
        it = bakes_.erase(it);
    }
    // With nothing left to save, the keys the volumes hold are the saved scene's: their files stay.
    const bool is_saved = !ctx.get_cached<editing_manager>().has_unsaved_changes();
    const auto built_here = get_nav_volumes_baked(volumes, nav_bake::ahead_of_time);
    if(!built_here.empty())
    {
        // Between gathers the plans stand: only an edit, a load or the quiet interval changes what they come from.
        const bool is_gathering = is_gather_due(ctx, built_here, now);
        nav_scene_sources sources;
        if(is_gathering)
        {
            sources.gather(*scn.registry, built_here, project.tile_size);
            gathered_ = now;
            gathered_revision_ = ctx.get_cached<editing_manager>().get_edit_revision();
            wants_gather_ = false;
        }
        const uint64_t settings_hash = get_settings_hash(project);
        // Builds lost to a scheduler that went idle are requested again.
        const bool is_scheduler_idle = world.get_scheduler().is_idle();
        for(const auto& volume : built_here)
        {
            const bool is_new = bakes_.count(volume.owner) == 0;
            auto& bake = bakes_[volume.owner];
            if(is_new || is_saved)
            {
                bake.saved_key = volume.bake_key;
            }
            // A key the volume got from elsewhere (the scene opened again) ends a clear: that mesh is back.
            if(bake.held && volume.bake_key != 0)
            {
                bake.held = false;
            }
            if(wants_all_)
            {
                bake.held = false;
                bake.wanted = true;
                bake.errors.clear();
            }
            bake.info = volume;
            bake.entity = volume.entity;
            if(is_scheduler_idle)
            {
                bake.pending.clear();
            }
            if(is_gathering)
            {
                bake.waiting = sources.get_pending(volume);
                const uint64_t signature = get_volume_signature(volume, sources.get_hash(), settings_hash);
                if(signature != bake.signature || !bake.plan)
                {
                    bake.signature = signature;
                    auto plan = std::make_shared<nav_volume_plan>(
                        plan_nav_volume(volume, sources, project.agent_types, project.tile_size, project.area_costs));
                    take_plan(ctx, bake, std::move(plan));
                }
            }
            const bool may_build = bake.waiting == 0 && !bake.held && (auto_rebuild_ || bake.wanted);
            if(may_build && bake.errors.empty())
            {
                request_tiles(ctx, bake);
            }
            assemble(ctx, bake);
        }
    }
    wants_all_ = false;
    update_statuses(ctx, volumes);
}

void nav_bake_service::take_plan(rtti::context& ctx, volume_bake& bake, std::shared_ptr<const nav_volume_plan> plan)
{
    auto& world = ctx.get_cached<nav_world>();
    auto& system = ctx.get_cached<nav_system>();
    bake.plan_hashes.clear();
    for(const auto& tile : plan->tiles)
    {
        bake.plan_hashes[{tile.agent_type, tile.coord}] = tile.hash;
    }
    // Its file may be there already: made earlier this session, or kept in the compiled cache.
    const auto file = system.find(plan->key);
    const auto applied = system.find_applied(bake.info.owner);
    for(const auto& data : {applied, file})
    {
        if(!data || data->tile_size != plan->tile_size)
        {
            continue;
        }
        for(const auto& agent : data->agent_types)
        {
            const auto planned = std::find_if(plan->agents.begin(),
                                              plan->agents.end(),
                                              [&](const nav_plan_agent& item)
                                              {
                                                  return item.name == agent.name && item.config_hash == agent.config_hash;
                                              });
            if(planned == plan->agents.end())
            {
                continue;
            }
            for(const auto& tile : agent.tiles)
            {
                const tile_key key{planned->index, nav_tile_coord{tile.x, tile.z}};
                const auto hash = bake.plan_hashes.find(key);
                if(hash == bake.plan_hashes.end() || hash->second != tile.source_hash)
                {
                    continue;
                }
                bake.built[key] = nav_built_tile{tile.source_hash, tile.data, tile.voxel_cache, tile.graph};
            }
        }
    }
    // What the old plan built and the new one does not have goes; a build of it still running is dropped too.
    bool is_dropping_builds = false;
    for(auto it = bake.built.begin(); it != bake.built.end();)
    {
        const auto hash = bake.plan_hashes.find(it->first);
        it = hash == bake.plan_hashes.end() || hash->second != it->second.hash ? bake.built.erase(it) : std::next(it);
    }
    for(const auto& [key, hash] : bake.pending)
    {
        is_dropping_builds = is_dropping_builds || bake.plan_hashes.count(key) == 0;
    }
    for(auto it = bake.errors.begin(); it != bake.errors.end();)
    {
        it = bake.plan_hashes.count(it->first) == 0 ? bake.errors.erase(it) : std::next(it);
    }
    if(is_dropping_builds)
    {
        world.get_scheduler().cancel_owner(bake.info.owner);
        bake.pending.clear();
    }
    const auto is_planned = [&](uint32_t type, const nav_tile_coord& coord)
    {
        return bake.plan_hashes.count({type, coord}) != 0;
    };
    for(const auto& [type, coord] : world.find_owner_tiles_gone(bake.info.owner, is_planned))
    {
        world.remove_tile(type, coord, bake.info.owner);
    }
    // A change after a failure is tried again.
    bake.errors.clear();
    bake.plan = std::move(plan);
}

auto nav_bake_service::request_tiles(rtti::context& ctx, volume_bake& bake) -> size_t
{
    if(!bake.plan)
    {
        return 0;
    }
    auto& world = ctx.get_cached<nav_world>();
    auto& scheduler = world.get_scheduler();
    size_t requested = 0;
    for(const auto& tile : bake.plan->tiles)
    {
        const tile_key key{tile.agent_type, tile.coord};
        const auto built = bake.built.find(key);
        if(built != bake.built.end() && built->second.hash == tile.hash)
        {
            continue;
        }
        const auto pending = bake.pending.find(key);
        if(pending != bake.pending.end() && pending->second == tile.hash)
        {
            continue;
        }
        if(tile.input.sources.empty() && pending == bake.pending.end())
        {
            // Nothing to build: the tile is empty, and so is its place in the world.
            bake.built[key] = nav_built_tile{tile.hash, {}, nullptr};
            world.remove_tile(tile.agent_type, tile.coord, bake.info.owner);
            continue;
        }
        if(bake.pending.empty())
        {
            bake.build_started = std::chrono::steady_clock::now();
        }
        scheduler.request({tile.agent_type, bake.info.owner, tile.hash, tile.input});
        bake.pending[key] = tile.hash;
        ++requested;
    }
    return requested;
}

void nav_bake_service::assemble(rtti::context& ctx, volume_bake& bake)
{
    if(!bake.plan || !bake.pending.empty() || !bake.errors.empty() || bake.held)
    {
        return;
    }
    if(bake.assembled_key == bake.plan->key)
    {
        if(bake.info.bake_key != bake.plan->key)
        {
            set_volume_key(ctx, bake, bake.plan->key);
            bake.info.bake_key = bake.plan->key;
        }
        return;
    }
    auto& system = ctx.get_cached<nav_system>();
    std::shared_ptr<const nav_data> data = system.find(bake.plan->key);
    const bool is_new = data == nullptr;
    if(is_new)
    {
        data = assemble_nav_data(*bake.plan, bake.built);
        if(!data)
        {
            return;
        }
        system.publish(data);
        bake.unwritten = data;
        bake.made = std::chrono::steady_clock::now();
        bake.unwritten_path = fs::resolve_protocol(get_nav_bake_path(data->key));
        if(bake.build_started != std::chrono::steady_clock::time_point{})
        {
            bake.last_build_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bake.build_started).count();
            bake.build_started = {};
        }
    }
    bake.assembled_key = bake.plan->key;
    bake.wanted = false;
    set_volume_key(ctx, bake, bake.plan->key);
    bake.info.bake_key = bake.plan->key;
    APPLOG_TRACE("Navigation: volume {} {} {:016x}.", bake.info.name, is_new ? "built" : "found", bake.plan->key);
}

void nav_bake_service::write_settled(std::chrono::steady_clock::time_point now)
{
    for(auto& [owner, bake] : bakes_)
    {
        if(bake.unwritten && bake.pending.empty() && now - bake.made >= NAV_WRITE_DELAY)
        {
            write_file(bake);
        }
    }
}

void nav_bake_service::write_file(volume_bake& bake)
{
    if(!bake.unwritten)
    {
        return;
    }
    const uint64_t key = bake.unwritten->key;
    const fs::path& path = bake.unwritten_path;
    if(save_nav_data(path, *bake.unwritten))
    {
        APPLOG_TRACE("Navigation: file {:016x} written to {}.", key, path.generic_string());
        bake.written.push_back(key);
        while(bake.written.size() > NAV_KEPT_FILES)
        {
            // The file the saved scene names stays, so the scene opened again finds its mesh.
            if(bake.written.front() != bake.saved_key)
            {
                fs::error_code ec;
                fs::remove(path.parent_path() / get_nav_bake_path(bake.written.front()).filename(), ec);
            }
            bake.written.pop_front();
        }
    }
    else
    {
        APPLOG_WARNING("The navigation file of volume {} could not be written to {}.", bake.info.name, path.generic_string());
    }
    bake.unwritten.reset();
}

void nav_bake_service::set_volume_key(rtti::context& ctx, const volume_bake& bake, uint64_t key)
{
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(!scn.registry || !scn.registry->valid(bake.entity))
    {
        return;
    }
    auto* volume = scn.registry->try_get<nav_mesh_volume_component>(bake.entity);
    if(volume != nullptr && volume->get_bake_key() != key)
    {
        // Derived from the scene, not an edit of its own: it takes no undo step, but the saved scene must hear of it.
        volume->set_bake_key(key);
        ctx.get_cached<editing_manager>().mark_unsaved_changes();
    }
}

void nav_bake_service::update_statuses(rtti::context& ctx, const std::vector<nav_volume_info>& volumes)
{
    auto& world = ctx.get_cached<nav_world>();
    const auto& agent_types = world.get_agent_types();
    struct world_usage
    {
        size_t polygons = 0;
        size_t mesh_bytes = 0;
        size_t graph_bytes = 0;
        size_t cache_bytes = 0;
    };
    std::unordered_map<uint64_t, world_usage> usage;
    for(uint32_t type = 0; type < uint32_t(agent_types.size()); ++type)
    {
        for(const auto& [coord, tile] : world.get_tiles(type))
        {
            auto& used = usage[tile.owner];
            used.polygons += get_nav_tile_polygon_count(tile.data);
            used.mesh_bytes += tile.data.size();
            used.graph_bytes += tile.graph ? tile.graph->get_bytes() : 0;
            used.cache_bytes += tile.voxel_cache ? tile.voxel_cache->size() : 0;
        }
    }
    const auto find_name = [&](uint64_t owner) -> std::string
    {
        const auto found = std::find_if(volumes.begin(),
                                        volumes.end(),
                                        [&](const nav_volume_info& volume)
                                        {
                                            return volume.owner == owner;
                                        });
        return found != volumes.end() ? found->name : std::string("another scene's volume");
    };

    statuses_.clear();
    for(const auto& volume : volumes)
    {
        nav_volume_status status;
        status.owner = volume.owner;
        status.name = volume.name;
        status.key = volume.bake_key;
        for(uint32_t type = 0; type < uint32_t(agent_types.size()); ++type)
        {
            if(volume.agent_types.has(type))
            {
                status.agent_types.push_back(agent_types[type].name);
            }
        }
        const auto used = usage.find(volume.owner);
        if(used != usage.end())
        {
            status.polygons = used->second.polygons;
            status.mesh_bytes = used->second.mesh_bytes;
            status.graph_bytes = used->second.graph_bytes;
            status.cache_bytes = used->second.cache_bytes;
        }
        status.entity = volume.entity;
        const auto found = bakes_.find(volume.owner);
        if(volume.bake == nav_bake::in_game || found == bakes_.end())
        {
            status.state = nav_volume_state::in_game;
            status.tiles = get_nav_volume_tiles(volume, world.get_tile_size()).size() * status.agent_types.size();
            statuses_.push_back(std::move(status));
            continue;
        }
        const auto& bake = found->second;
        status.key = bake.info.bake_key;
        status.tiles = bake.plan ? bake.plan->tiles.size() : 0;
        for(const auto& [key, hash] : bake.plan_hashes)
        {
            const auto built = bake.built.find(key);
            status.tiles_built += built != bake.built.end() && built->second.hash == hash ? 1 : 0;
        }
        status.tiles_building = bake.pending.size();
        status.last_build_ms = bake.last_build_ms;
        for(const auto& [key, error] : bake.errors)
        {
            status.problems.push_back(fmt::format("Tile ({}, {}) of agent type {} failed to build. {}",
                                                  key.second.x,
                                                  key.second.z,
                                                  key.first < agent_types.size() ? agent_types[key.first].name : std::string("?"),
                                                  error));
        }
        std::map<uint64_t, size_t> refused;
        for(const auto& conflict : world.get_conflicts())
        {
            if(conflict.refused == volume.owner)
            {
                ++refused[conflict.holder];
            }
        }
        for(const auto& [holder, count] : refused)
        {
            status.problems.push_back(fmt::format("{} of its tiles overlap {}, which keeps them: move the volumes apart.",
                                                  count,
                                                  find_name(holder)));
        }
        if(status.agent_types.empty())
        {
            status.problems.emplace_back("It builds for no agent type: pick at least one under Agent Types.");
        }
        const size_t cache_limit = size_t(64) << 20u;
        if(status.cache_bytes > cache_limit)
        {
            status.problems.push_back(fmt::format("Its voxel cache takes {}: set Runtime Updates to Off or Detail to "
                                                  "Coarse if nothing changes it in play.",
                                                  format_bytes(uint64_t(status.cache_bytes), 1)));
        }

        if(bake.held)
        {
            status.state = nav_volume_state::cleared;
        }
        else if(status.tiles == 0)
        {
            status.state = nav_volume_state::empty;
        }
        else if(!bake.errors.empty())
        {
            status.state = nav_volume_state::failed;
        }
        else if(bake.waiting > 0)
        {
            status.state = nav_volume_state::waiting;
            status.waiting = bake.waiting;
        }
        else if(!bake.pending.empty())
        {
            status.state = nav_volume_state::building;
        }
        else if(bake.plan && bake.assembled_key == bake.plan->key && bake.info.bake_key == bake.plan->key)
        {
            status.state = nav_volume_state::ready;
        }
        else
        {
            status.state = nav_volume_state::stale;
        }
        statuses_.push_back(std::move(status));
    }
}

} // namespace unravel
