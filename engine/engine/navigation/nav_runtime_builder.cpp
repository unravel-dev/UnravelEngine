#include "nav_runtime_builder.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/navigation/ecs/components/nav_build_around_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <engine/navigation/nav_world.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{

namespace
{
/// Game seconds between reads of the colliders for Runtime Updates Geometry.
constexpr float runtime_geometry_interval = 0.5f;
/// An obstacle that moves less than this from where it settled, in metres, still stands still.
constexpr float runtime_still_tolerance = 0.01f;
/// The longest a game build waits for colliders whose meshes still load, in seconds of the clock.
constexpr float runtime_load_wait = 10.0f;
/// Game seconds between reads of the colliders for the tiles Nav Build Around entities want.
constexpr float runtime_around_interval = 0.25f;
/// The widest a Nav Build Around reaches, in metres: a larger radius builds the volume whole.
constexpr float runtime_around_max_radius = 4096.0f;

/// The area costs of @p frame: none when it gives none.
auto get_area_costs(const nav_runtime_frame& frame) -> const std::vector<float>&
{
    static const std::vector<float> none;
    return frame.area_costs != nullptr ? *frame.area_costs : none;
}

/// How far @p point is from the tile square at @p coord, across x and z: 0 inside it.
auto get_tile_square_distance(const math::vec2& point, const nav_tile_coord& coord, float tile_size) -> float
{
    const math::vec2 min(float(coord.x) * tile_size, float(coord.z) * tile_size);
    const math::vec2 max = min + math::vec2(tile_size);
    return math::distance(point, math::clamp(point, min, max));
}

/// Whether @p volume rebuilds in play: Runtime Updates on, and tiles to rebuild (a Bake In Game volume once built).
auto does_volume_rebuild(const nav_volume_info& volume, const std::set<uint64_t>& built_owners) -> bool
{
    return volume.runtime_updates != nav_runtime_updates::off &&
           (volume.bake == nav_bake::in_editor || built_owners.count(volume.owner) != 0);
}

/// Whether @p volume covers the tile at @p coord on tiles of @p tile_size metres, as get_nav_tiles_in counts them.
auto does_volume_cover(const nav_volume_info& volume, const nav_tile_coord& coord, float tile_size) -> bool
{
    if(!volume.bounds.is_populated() || !(tile_size > 0.0f))
    {
        return false;
    }
    const auto x0 = int32_t(std::floor(volume.bounds.min.x / tile_size));
    const auto z0 = int32_t(std::floor(volume.bounds.min.z / tile_size));
    const int32_t x1 = std::max(x0, int32_t(std::ceil(volume.bounds.max.x / tile_size)) - 1);
    const int32_t z1 = std::max(z0, int32_t(std::ceil(volume.bounds.max.z / tile_size)) - 1);
    return coord.x >= x0 && coord.x <= x1 && coord.z >= z0 && coord.z <= z1;
}

/// The middle of @p marks across x and z: the middle of their box.
auto get_marks_middle(const nav_obstacle_marks& marks) -> math::vec2
{
    if(!marks.bounds.is_populated())
    {
        return math::vec2(0.0f);
    }
    const math::vec3 middle = (marks.bounds.min + marks.bounds.max) * 0.5f;
    return math::vec2(middle.x, middle.z);
}

/// @p mark as something the crowd steers round, moving at @p velocity.
auto make_avoided_obstacle(const nav_area_mark& mark, const math::vec2& velocity) -> nav_crowd_obstacle
{
    nav_crowd_obstacle obstacle;
    obstacle.velocity = velocity;
    if(mark.shape == nav_area_mark::shape_kind::cylinder)
    {
        obstacle.middle = math::vec2(mark.base.x, mark.base.z);
        obstacle.radius = mark.radius;
        obstacle.min_y = mark.base.y;
        obstacle.max_y = mark.base.y + mark.height;
        return obstacle;
    }
    obstacle.outline = mark.footprint;
    obstacle.min_y = mark.min_y;
    obstacle.max_y = mark.max_y;
    math::vec2 sum(0.0f);
    for(const auto& point : mark.footprint)
    {
        sum += point;
    }
    obstacle.middle = mark.footprint.empty() ? sum : sum / float(mark.footprint.size());
    for(const auto& point : mark.footprint)
    {
        obstacle.radius = std::max(obstacle.radius, math::distance(point, obstacle.middle));
    }
    return obstacle;
}

/// @p marks as the area volumes a tile build reads, for every agent type.
void add_carved_marks(const nav_obstacle_marks& marks, std::vector<nav_area_volume>& out)
{
    for(const auto& mark : marks.marks)
    {
        nav_area_volume volume;
        volume.id = marks.id;
        volume.mark = mark;
        volume.bounds = marks.bounds;
        volume.agent_types = ~0u;
        volume.hash = hash_nav_area_mark(mark);
        out.push_back(std::move(volume));
    }
}

auto get_milliseconds_since(std::chrono::steady_clock::time_point start) -> float
{
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}
} // namespace

nav_runtime_builder::nav_runtime_builder() = default;
nav_runtime_builder::~nav_runtime_builder() = default;

void nav_runtime_builder::update(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame)
{
    if(frame.volumes == nullptr || frame.agent_types == nullptr)
    {
        return;
    }
    tile_size_ = frame.tile_size > 0.0f ? frame.tile_size : NAV_DEFAULT_TILE_SIZE;
    if(!is_active_)
    {
        start(registry, frame);
    }
    update_obstacles(registry, frame);
    update_volumes(registry, frame);
    update_blocking_areas(registry);
    update_links(registry);
    update_build_around(registry, world, frame);
    if(requested_game_build_ > started_game_build_)
    {
        start_game_build(registry, world, frame);
    }
    geometry_seconds_ += frame.dt;
    if(geometry_seconds_ >= runtime_geometry_interval)
    {
        geometry_seconds_ = 0.0f;
        check_geometry(registry, world, frame);
    }
    rebuild_dirty_tiles(world, frame);
    update_avoided_obstacles();
    update_stats();
}

void nav_runtime_builder::start(entt::registry& registry, const nav_runtime_frame& frame)
{
    is_active_ = true;
    start_areas_ = get_nav_area_volumes(registry);
    areas_ = start_areas_;
    start_links_ = get_nav_link_sources(registry);
    links_ = start_links_;
    link_places_ = get_link_places(links_);
    blocking_.clear();
    for(const auto& area : start_areas_)
    {
        if(area.mark.area == nav_area::not_walkable)
        {
            blocking_[area.id] = {area.hash, area.bounds};
        }
    }
    // The widest border any tile build reads past its square.
    border_ = 0.0f;
    for(const auto& type : *frame.agent_types)
    {
        for(const auto detail : {nav_detail::coarse, nav_detail::standard, nav_detail::fine})
        {
            const auto config = make_nav_build_config(type, detail, tile_size_);
            border_ = std::max(border_, float(config.border_cells) * config.cell_size);
        }
    }
    border_ = std::max(border_, 0.5f);
    geometry_seconds_ = runtime_geometry_interval;
    around_seconds_ = runtime_around_interval;
    stats_ = {};
}

void nav_runtime_builder::update_obstacles(entt::registry& registry, const nav_runtime_frame& frame)
{
    for(auto& [id, state] : obstacles_)
    {
        state.is_seen = false;
    }
    bool carved_changed = false;
    auto view = registry.view<nav_obstacle_component, transform_component, active_component>();
    for(const auto entity : view)
    {
        const entt::handle handle(registry, entity);
        const auto& component = handle.get<nav_obstacle_component>();
        nav_obstacle_marks marks = get_nav_obstacle_marks(handle);
        const bool is_new = obstacles_.count(marks.id) == 0;
        auto& state = obstacles_[marks.id];
        state.is_seen = true;
        state.carve_when_still = component.carve_when_still;
        state.still_time = std::max(component.still_time, 0.0f);
        state.velocity = !is_new && frame.dt > 0.0f ? (get_marks_middle(marks) - get_marks_middle(state.marks)) / frame.dt
                                                    : math::vec2(0.0f);
        const bool has_moved = is_new || !are_nav_obstacle_marks_near(marks, state.anchor, runtime_still_tolerance);
        if(has_moved)
        {
            state.anchor = marks;
            state.still_seconds = 0.0f;
        }
        else
        {
            state.still_seconds += frame.dt;
        }
        state.marks = std::move(marks);
        const bool wants_carve = state.carve_when_still && !has_moved && state.still_seconds >= state.still_time &&
                                 !state.anchor.marks.empty();
        if(state.is_carving && (!wants_carve || state.carved.hash != state.anchor.hash))
        {
            // It moved, or stopped wanting to be cut out: the tiles under where it stood are built without it.
            state.is_carving = false;
            state.tiles.clear();
            mark_dirty(state.carved.bounds, tile_size_);
            carved_changed = true;
        }
        if(!state.is_carving && wants_carve)
        {
            state.is_carving = true;
            state.carved = state.anchor;
            find_carved_tiles(state, frame);
            mark_dirty(state.carved.bounds, tile_size_);
            carved_changed = true;
        }
    }
    for(auto it = obstacles_.begin(); it != obstacles_.end();)
    {
        if(it->second.is_seen)
        {
            ++it;
            continue;
        }
        if(it->second.is_carving)
        {
            mark_dirty(it->second.carved.bounds, tile_size_);
            carved_changed = true;
        }
        it = obstacles_.erase(it);
    }
    if(carved_changed)
    {
        carved_.clear();
        for(const auto& [id, state] : obstacles_)
        {
            if(state.is_carving)
            {
                add_carved_marks(state.carved, carved_);
            }
        }
    }
}

void nav_runtime_builder::update_volumes(entt::registry& registry, const nav_runtime_frame& frame)
{
    std::vector<uint64_t> owners;
    for(const auto& volume : *frame.volumes)
    {
        owners.push_back(volume.owner);
    }
    if(owners == volume_owners_)
    {
        return;
    }
    volume_owners_ = std::move(owners);
    // A volume that went (its scene unloaded) took its tiles with it: what was kept of them goes too.
    const std::set<uint64_t> present(volume_owners_.begin(), volume_owners_.end());
    for(auto it = tiles_.begin(); it != tiles_.end();)
    {
        const uint64_t owner = std::get<0>(it->first);
        if(present.count(owner) != 0)
        {
            ++it;
            continue;
        }
        if(game_pending_.erase(it->first) != 0 && game_pending_.empty() && done_game_build_ < started_game_build_)
        {
            done_game_build_ = started_game_build_;
            stats_.game_build_ms = get_milliseconds_since(game_build_started_);
        }
        it = tiles_.erase(it);
    }
    // A scene's areas and links are as it was baked with when it loads.
    for(auto& area : get_nav_area_volumes(registry))
    {
        const auto known = std::find_if(start_areas_.begin(),
                                        start_areas_.end(),
                                        [&](const nav_area_volume& other)
                                        {
                                            return other.id == area.id;
                                        });
        if(known == start_areas_.end())
        {
            start_areas_.insert(std::upper_bound(start_areas_.begin(),
                                                 start_areas_.end(),
                                                 area,
                                                 [](const nav_area_volume& lhs, const nav_area_volume& rhs)
                                                 {
                                                     return lhs.id < rhs.id;
                                                 }),
                                std::move(area));
        }
    }
    for(const auto& link : get_nav_link_sources(registry))
    {
        const bool known = std::any_of(start_links_.begin(),
                                       start_links_.end(),
                                       [&](const nav_link_source& other)
                                       {
                                           return other.id == link.id;
                                       });
        if(!known)
        {
            start_links_.push_back(link);
        }
    }
    // The obstacles cut out learn which tiles under them rebuild now.
    for(auto& [id, state] : obstacles_)
    {
        if(state.is_carving)
        {
            find_carved_tiles(state, frame);
            mark_dirty(state.carved.bounds, tile_size_);
        }
    }
}

void nav_runtime_builder::find_carved_tiles(obstacle_state& state, const nav_runtime_frame& frame) const
{
    state.tiles.clear();
    state.is_carvable = true;
    math::bbox reach = state.carved.bounds;
    reach.min -= math::vec3(border_);
    reach.max += math::vec3(border_);
    for(const auto& coord : get_nav_tiles_in(reach, tile_size_))
    {
        for(const auto& volume : *frame.volumes)
        {
            if(!does_volume_cover(volume, coord, tile_size_))
            {
                continue;
            }
            if(!does_volume_rebuild(volume, built_owners_))
            {
                state.is_carvable = false;
                continue;
            }
            for(uint32_t type = 0; type < uint32_t(frame.agent_types->size()) && type < 32; ++type)
            {
                if(volume.agent_types.has(type))
                {
                    state.tiles.emplace_back(volume.owner, type, coord);
                }
            }
        }
    }
}

void nav_runtime_builder::update_blocking_areas(entt::registry& registry)
{
    areas_ = get_nav_area_volumes(registry);
    std::map<hpp::uuid, std::pair<uint64_t, math::bbox>> blocking;
    for(const auto& area : areas_)
    {
        if(area.mark.area == nav_area::not_walkable)
        {
            blocking[area.id] = {area.hash, area.bounds};
        }
    }
    for(const auto& [id, old] : blocking_)
    {
        const auto now = blocking.find(id);
        if(now == blocking.end() || now->second.first != old.first)
        {
            mark_dirty(old.second, tile_size_);
        }
    }
    for(const auto& [id, now] : blocking)
    {
        const auto old = blocking_.find(id);
        if(old == blocking_.end() || old->second.first != now.first)
        {
            mark_dirty(now.second, tile_size_);
        }
    }
    blocking_ = std::move(blocking);
}

void nav_runtime_builder::update_links(entt::registry& registry)
{
    links_ = get_nav_link_sources(registry);
    auto places = get_link_places(links_);
    for(const auto& [id, old] : link_places_)
    {
        const auto now = places.find(id);
        if(now == places.end() || now->second.first != old.first)
        {
            mark_dirty(old.second, tile_size_);
        }
    }
    for(const auto& [id, now] : places)
    {
        const auto old = link_places_.find(id);
        if(old == link_places_.end() || old->second.first != now.first)
        {
            mark_dirty(now.second, tile_size_);
        }
    }
    link_places_ = std::move(places);
}

auto nav_runtime_builder::get_link_places(const std::vector<nav_link_source>& links) -> link_place_map
{
    link_place_map places;
    for(const auto& link : links)
    {
        const math::vec3 half(link.width * 0.5f, 0.0f, link.width * 0.5f);
        places[link.id] = {hash_nav_links({link}), math::bbox(link.start - half, link.start + half)};
    }
    return places;
}

auto nav_runtime_builder::get_tile_links(const math::bbox& square) const -> std::vector<nav_link_source>
{
    std::vector<nav_link_source> links;
    add_nav_links(links_, square, links);
    return links;
}

auto nav_runtime_builder::get_extras_hash(const nav_tile_input& input) -> uint64_t
{
    const uint64_t marks = hash_nav_area_marks(input.marks);
    const uint64_t links = hash_nav_links(input.links);
    return marks ^ (links + 0x9e3779b97f4a7c15ull + (marks << 6u) + (marks >> 2u));
}

void nav_runtime_builder::mark_dirty(const math::bbox& bounds, float tile_size)
{
    if(!bounds.is_populated())
    {
        return;
    }
    math::bbox reach = bounds;
    reach.min -= math::vec3(border_);
    reach.max += math::vec3(border_);
    for(const auto& coord : get_nav_tiles_in(reach, tile_size))
    {
        dirty_.insert(coord);
    }
}

auto nav_runtime_builder::get_tile_marks(uint32_t agent_type, const math::bbox& reach) const -> std::vector<nav_area_mark>
{
    std::vector<nav_area_mark> marks;
    add_nav_area_marks(areas_, agent_type, reach, marks);
    add_nav_area_marks(carved_, agent_type, reach, marks);
    return marks;
}

auto nav_runtime_builder::find_or_take_record(nav_world& world, const tile_key& key, uint64_t start_hash) -> tile_record*
{
    const auto found = tiles_.find(key);
    if(found != tiles_.end())
    {
        return &found->second;
    }
    // The tile as play found it: built with the areas play started with, and no obstacle.
    tile_record record;
    const auto& [owner, agent_type, coord] = key;
    const auto* tile = world.find_tile(agent_type, coord);
    if(tile != nullptr && tile->owner == owner)
    {
        record.voxel_cache = tile->voxel_cache;
        record.lacks_cache = !tile->voxel_cache;
    }
    record.marks_hash = start_hash;
    return &tiles_.emplace(key, std::move(record)).first->second;
}

void nav_runtime_builder::rebuild_dirty_tiles(nav_world& world, const nav_runtime_frame& frame)
{
    if(dirty_.empty())
    {
        return;
    }
    std::vector<tile_request> requests;
    std::set<nav_tile_coord> still_dirty;
    for(const auto& coord : dirty_)
    {
        for(const auto& volume : *frame.volumes)
        {
            if(!does_volume_rebuild(volume, built_owners_) || !does_volume_cover(volume, coord, tile_size_))
            {
                continue;
            }
            for(uint32_t type = 0; type < uint32_t(frame.agent_types->size()) && type < 32; ++type)
            {
                if(!volume.agent_types.has(type))
                {
                    continue;
                }
                const auto config = make_nav_build_config((*frame.agent_types)[type], volume.detail, tile_size_);
                const math::bbox reach = config.get_tile_bounds(coord, volume.bounds.min.y, volume.bounds.max.y);
                const math::bbox square = config.get_tile_square(coord, volume.bounds.min.y, volume.bounds.max.y);
                nav_tile_input start_input;
                add_nav_area_marks(start_areas_, type, reach, start_input.marks);
                add_nav_links(start_links_, square, start_input.links);
                const tile_key key{volume.owner, type, coord};
                tile_record* record = find_or_take_record(world, key, get_extras_hash(start_input));
                if(record->is_pending && record->is_from_sources)
                {
                    // Its cache is being made again from the colliders: marks wait for it.
                    still_dirty.insert(coord);
                    continue;
                }
                if(!record->voxel_cache)
                {
                    continue;
                }
                tile_request request;
                request.input.marks = get_tile_marks(type, reach);
                request.input.links = get_tile_links(square);
                const uint64_t marks_hash = get_extras_hash(request.input);
                if(marks_hash == record->marks_hash)
                {
                    continue;
                }
                request.key = key;
                request.input.config = config;
                request.input.coord = coord;
                request.input.min_y = volume.bounds.min.y;
                request.input.max_y = volume.bounds.max.y;
                request.input.voxel_cache = record->voxel_cache;
                request.input.keep_voxel_cache = true;
                request.input.area_costs = get_area_costs(frame);
                request.source_hash = hash_nav_tile_input(request.input);
                record->marks_hash = marks_hash;
                record->requested_hash = request.source_hash;
                record->is_pending = true;
                record->is_from_sources = false;
                requests.push_back(std::move(request));
            }
        }
    }
    dirty_ = std::move(still_dirty);
    send_requests(world, requests, frame);
}

void nav_runtime_builder::start_game_build(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame)
{
    std::vector<nav_volume_info> volumes;
    for(const auto& volume : *frame.volumes)
    {
        if(volume.bake == nav_bake::in_game)
        {
            volumes.push_back(volume);
        }
    }
    nav_scene_sources sources;
    if(!volumes.empty())
    {
        sources.gather(registry, volumes, tile_size_);
    }
    // Colliders whose meshes still load would be missing from the tiles for good: the build waits for them, a while.
    const auto now = std::chrono::steady_clock::now();
    if(game_build_waits_from_ != requested_game_build_)
    {
        game_build_waits_from_ = requested_game_build_;
        game_build_asked_at_ = now;
    }
    const bool is_waiting = std::chrono::duration<float>(now - game_build_asked_at_).count() < runtime_load_wait;
    if(is_waiting && sources.get_pending() > 0)
    {
        return;
    }
    started_game_build_ = requested_game_build_;
    game_pending_.clear();
    game_build_started_ = game_build_asked_at_;
    stats_.game_build_tiles = 0;
    std::vector<tile_request> requests;
    for(const auto& volume : volumes)
    {
        built_owners_.insert(volume.owner);
        changed_owners_.insert(volume.owner);
        // Around Nav Build Around entities, the tiles they want; otherwise the whole volume.
        std::vector<nav_tile_coord> around;
        if(!around_.empty())
        {
            around = get_around_tiles(volume);
        }
        const auto plan = plan_nav_volume(volume,
                                          sources,
                                          *frame.agent_types,
                                          tile_size_,
                                          get_area_costs(frame),
                                          around_.empty() ? nullptr : &around);
        std::set<tile_key> planned;
        for(const auto& tile : plan.tiles)
        {
            planned.insert({volume.owner, tile.agent_type, tile.coord});
            add_tile_build(world, volume, tile, started_game_build_, requests);
        }
        // Tiles of an earlier build that this one no longer has go; around Nav Build Around entities, those still
        // within a Drop Radius stay.
        for(uint32_t type = 0; type < uint32_t(world.get_agent_types().size()); ++type)
        {
            std::vector<nav_tile_coord> gone;
            for(const auto& [coord, tile] : world.get_tiles(type))
            {
                const bool is_kept = !around_.empty() && !is_beyond_drop(coord);
                if(tile.owner == volume.owner && planned.count({volume.owner, type, coord}) == 0 && !is_kept)
                {
                    gone.push_back(coord);
                }
            }
            for(const auto& coord : gone)
            {
                drop_tile(world, {volume.owner, type, coord});
            }
        }
    }
    // Obstacles already cut out are now over tiles that rebuild.
    for(auto& [id, state] : obstacles_)
    {
        if(state.is_carving)
        {
            find_carved_tiles(state, frame);
        }
    }
    stats_.game_build_tiles = uint32_t(requests.size());
    if(game_pending_.empty())
    {
        done_game_build_ = started_game_build_;
        stats_.game_build_ms = get_milliseconds_since(game_build_started_);
    }
    send_requests(world, requests, frame);
}

void nav_runtime_builder::add_tile_build(nav_world& world,
                                         const nav_volume_info& volume,
                                         const nav_tile_plan& tile,
                                         uint32_t game_build,
                                         std::vector<tile_request>& requests)
{
    const tile_key key{volume.owner, tile.agent_type, tile.coord};
    tile_record record;
    record.sources_hash = hash_nav_sources(tile.input.sources);
    tile_request request;
    request.key = key;
    request.input = tile.input;
    const math::bbox reach = tile.input.config.get_tile_bounds(tile.coord, tile.input.min_y, tile.input.max_y);
    add_nav_area_marks(carved_, tile.agent_type, reach, request.input.marks);
    record.marks_hash = get_extras_hash(request.input);
    if(request.input.sources.empty())
    {
        // Nothing to build: the tile is empty, and so is its place in the world.
        world.get_scheduler().cancel_tile(tile.agent_type, volume.owner, tile.coord);
        world.remove_tile(tile.agent_type, tile.coord, volume.owner);
        tiles_[key] = std::move(record);
        return;
    }
    request.source_hash = hash_nav_tile_input(request.input);
    record.requested_hash = request.source_hash;
    record.requested_sources_hash = record.sources_hash;
    record.is_pending = true;
    record.is_from_sources = true;
    record.game_build = game_build;
    tiles_[key] = std::move(record);
    if(game_build != 0)
    {
        game_pending_.insert(key);
    }
    requests.push_back(std::move(request));
}

void nav_runtime_builder::drop_tile(nav_world& world, const tile_key& key)
{
    const auto& [owner, agent_type, coord] = key;
    world.get_scheduler().cancel_tile(agent_type, owner, coord);
    world.remove_tile(agent_type, coord, owner);
    tiles_.erase(key);
    if(game_pending_.erase(key) != 0 && game_pending_.empty() && done_game_build_ < started_game_build_)
    {
        done_game_build_ = started_game_build_;
        stats_.game_build_ms = get_milliseconds_since(game_build_started_);
    }
}

auto nav_runtime_builder::get_around_tiles(const nav_volume_info& volume) const -> std::vector<nav_tile_coord>
{
    std::set<nav_tile_coord> coords;
    for(const auto& point : around_)
    {
        const float radius = point.build_radius;
        const auto x0 = int32_t(std::floor((point.position.x - radius) / tile_size_));
        const auto x1 = int32_t(std::floor((point.position.x + radius) / tile_size_));
        const auto z0 = int32_t(std::floor((point.position.y - radius) / tile_size_));
        const auto z1 = int32_t(std::floor((point.position.y + radius) / tile_size_));
        for(int32_t z = z0; z <= z1; ++z)
        {
            for(int32_t x = x0; x <= x1; ++x)
            {
                const nav_tile_coord coord{x, z};
                if(does_volume_cover(volume, coord, tile_size_) &&
                   get_tile_square_distance(point.position, coord, tile_size_) <= radius)
                {
                    coords.insert(coord);
                }
            }
        }
    }
    return {coords.begin(), coords.end()};
}

auto nav_runtime_builder::is_beyond_drop(const nav_tile_coord& coord) const -> bool
{
    return std::all_of(around_.begin(),
                       around_.end(),
                       [&](const around_point& point)
                       {
                           return get_tile_square_distance(point.position, coord, tile_size_) > point.drop_radius;
                       });
}

void nav_runtime_builder::update_build_around(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame)
{
    around_.clear();
    auto view = registry.view<nav_build_around_component, transform_component, active_component>();
    for(const auto entity : view)
    {
        const auto& component = view.get<nav_build_around_component>(entity);
        const math::vec3 position(view.get<transform_component>(entity).get_position_global());
        around_point point;
        point.position = math::vec2(position.x, position.z);
        point.build_radius = std::clamp(component.build_radius, 0.0f, runtime_around_max_radius);
        point.drop_radius = std::clamp(component.drop_radius, point.build_radius, runtime_around_max_radius);
        around_.push_back(point);
    }
    stats_.around_entities = uint32_t(around_.size());
    stats_.around_tiles = 0;
    if(around_.empty())
    {
        return;
    }
    std::vector<nav_volume_info> volumes;
    for(const auto& volume : *frame.volumes)
    {
        if(volume.bake == nav_bake::in_game)
        {
            volumes.push_back(volume);
        }
    }
    std::set<uint64_t> owners;
    for(const auto& volume : volumes)
    {
        owners.insert(volume.owner);
    }
    // Tiles past every Drop Radius go, every frame: dropping reads no colliders.
    std::vector<tile_key> dropped;
    for(const auto& [key, record] : tiles_)
    {
        if(owners.count(std::get<0>(key)) != 0 && is_beyond_drop(std::get<2>(key)))
        {
            dropped.push_back(key);
        }
    }
    for(const auto& key : dropped)
    {
        drop_tile(world, key);
        changed_owners_.insert(std::get<0>(key));
    }
    for(const auto& [key, record] : tiles_)
    {
        stats_.around_tiles += owners.count(std::get<0>(key)) != 0 ? 1u : 0u;
    }

    around_seconds_ += frame.dt;
    if(around_seconds_ < runtime_around_interval)
    {
        return;
    }
    // The tiles wanted that are not built, by volume.
    std::vector<std::pair<const nav_volume_info*, std::vector<nav_tile_coord>>> missing;
    for(const auto& volume : volumes)
    {
        std::vector<nav_tile_coord> coords;
        for(const auto& coord : get_around_tiles(volume))
        {
            for(uint32_t type = 0; type < uint32_t(frame.agent_types->size()) && type < 32; ++type)
            {
                if(volume.agent_types.has(type) && tiles_.count({volume.owner, type, coord}) == 0)
                {
                    coords.push_back(coord);
                    break;
                }
            }
        }
        if(!coords.empty())
        {
            missing.emplace_back(&volume, std::move(coords));
        }
    }
    if(missing.empty())
    {
        return;
    }
    around_seconds_ = 0.0f;
    const auto started = std::chrono::steady_clock::now();
    nav_scene_sources sources;
    sources.gather(registry, volumes, tile_size_);
    std::vector<tile_request> requests;
    for(auto& [volume, coords] : missing)
    {
        // A tile with a collider whose mesh still loads waits for it: built now, it would miss it for good.
        std::vector<nav_tile_coord> ready;
        for(const auto& coord : coords)
        {
            const math::bbox square(math::vec3(float(coord.x) * tile_size_, volume->bounds.min.y, float(coord.z) * tile_size_),
                                    math::vec3(float(coord.x + 1) * tile_size_, volume->bounds.max.y, float(coord.z + 1) * tile_size_));
            if(sources.get_pending(*volume, square) == 0)
            {
                ready.push_back(coord);
            }
        }
        if(ready.empty())
        {
            continue;
        }
        built_owners_.insert(volume->owner);
        changed_owners_.insert(volume->owner);
        const auto plan = plan_nav_volume(*volume, sources, *frame.agent_types, tile_size_, get_area_costs(frame), &ready);
        for(const auto& tile : plan.tiles)
        {
            if(tiles_.count({volume->owner, tile.agent_type, tile.coord}) == 0)
            {
                add_tile_build(world, *volume, tile, 0, requests);
            }
        }
    }
    // Obstacles cut out over the new tiles are in their marks already; they learn which tiles hold them.
    for(auto& [id, state] : obstacles_)
    {
        if(state.is_carving)
        {
            find_carved_tiles(state, frame);
        }
    }
    stats_.around_check_ms = get_milliseconds_since(started);
    send_requests(world, requests, frame);
}

void nav_runtime_builder::check_geometry(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame)
{
    std::vector<nav_volume_info> volumes;
    for(const auto& volume : *frame.volumes)
    {
        if(volume.runtime_updates == nav_runtime_updates::geometry && does_volume_rebuild(volume, built_owners_))
        {
            volumes.push_back(volume);
        }
    }
    if(volumes.empty())
    {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    nav_scene_sources sources;
    sources.gather(registry, volumes, tile_size_);
    std::vector<tile_request> requests;
    for(const auto& volume : volumes)
    {
        if(sources.get_pending(volume) > 0)
        {
            // A collider's mesh still loads: the volume is read again at the next check.
            continue;
        }
        const auto plan = plan_nav_volume(volume, sources, *frame.agent_types, tile_size_, get_area_costs(frame));
        for(const auto& tile : plan.tiles)
        {
            const tile_key key{volume.owner, tile.agent_type, tile.coord};
            const uint64_t sources_hash = hash_nav_sources(tile.input.sources);
            auto found = tiles_.find(key);
            if(found == tiles_.end())
            {
                // The tile as play found it: its cache matches the colliders when it was built from what they are now.
                tile_record record;
                const auto* placed = world.find_tile(tile.agent_type, tile.coord);
                const bool is_placed = placed != nullptr && placed->owner == volume.owner;
                if(is_placed)
                {
                    record.voxel_cache = placed->voxel_cache;
                    record.lacks_cache = !placed->voxel_cache;
                }
                const bool is_current = is_placed ? placed->source_hash == tile.hash : tile.input.sources.empty();
                record.sources_hash = is_current ? sources_hash : 0;
                record.marks_hash = get_extras_hash(tile.input);
                found = tiles_.emplace(key, std::move(record)).first;
            }
            tile_record& record = found->second;
            const bool is_building_these = record.is_pending && record.is_from_sources &&
                                           record.requested_sources_hash == sources_hash;
            if(record.sources_hash == sources_hash || is_building_these)
            {
                continue;
            }
            tile_request request;
            request.key = key;
            request.input = tile.input;
            const math::bbox reach = tile.input.config.get_tile_bounds(tile.coord, tile.input.min_y, tile.input.max_y);
            add_nav_area_marks(carved_, tile.agent_type, reach, request.input.marks);
            request.input.keep_voxel_cache = true;
            record.marks_hash = get_extras_hash(request.input);
            if(request.input.sources.empty())
            {
                // Its colliders went: nothing is walkable there now.
                world.remove_tile(tile.agent_type, tile.coord, volume.owner);
                record.voxel_cache.reset();
                record.sources_hash = sources_hash;
                record.is_pending = false;
                changed_owners_.insert(volume.owner);
                continue;
            }
            request.source_hash = hash_nav_tile_input(request.input);
            record.requested_hash = request.source_hash;
            record.requested_sources_hash = sources_hash;
            record.is_pending = true;
            record.is_from_sources = true;
            requests.push_back(std::move(request));
        }
    }
    send_requests(world, requests, frame);
    stats_.geometry_check_ms = get_milliseconds_since(started);
}

void nav_runtime_builder::send_requests(nav_world& world, std::vector<tile_request>& requests, const nav_runtime_frame& frame)
{
    if(requests.empty())
    {
        return;
    }
    // Nearest a view first: the scheduler builds in the order asked.
    for(auto& request : requests)
    {
        const auto& coord = std::get<2>(request.key);
        const math::vec2 middle((float(coord.x) + 0.5f) * tile_size_, (float(coord.z) + 0.5f) * tile_size_);
        request.distance = frame.views.empty() ? 0.0f : std::numeric_limits<float>::max();
        for(const auto& view : frame.views)
        {
            request.distance = std::min(request.distance, math::distance(middle, math::vec2(view.x, view.z)));
        }
    }
    std::stable_sort(requests.begin(),
                     requests.end(),
                     [](const tile_request& lhs, const tile_request& rhs)
                     {
                         return lhs.distance < rhs.distance;
                     });
    auto& scheduler = world.get_scheduler();
    for(auto& request : requests)
    {
        const auto& [owner, agent_type, coord] = request.key;
        scheduler.request({agent_type, owner, request.source_hash, std::move(request.input)});
    }
}

void nav_runtime_builder::on_tile_built(const nav_build_result& result)
{
    if(!is_active_)
    {
        return;
    }
    const tile_key key{result.owner, result.agent_type, result.output.coord};
    const auto found = tiles_.find(key);
    if(found == tiles_.end())
    {
        return;
    }
    tile_record& record = found->second;
    if(!record.is_pending || result.source_hash != record.requested_hash)
    {
        return;
    }
    record.is_pending = false;
    if(record.is_from_sources)
    {
        record.voxel_cache = result.output.voxel_cache;
        record.lacks_cache = !result.output.voxel_cache && !result.output.data.empty();
        record.sources_hash = record.requested_sources_hash;
    }
    record.is_from_sources = false;
    ++stats_.rebuilt_tiles;
    stats_.last_rebuild_ms = result.output.stats.total_ms;
    changed_owners_.insert(result.owner);
    if(record.game_build != 0)
    {
        record.game_build = 0;
        if(game_pending_.erase(key) != 0 && game_pending_.empty())
        {
            done_game_build_ = started_game_build_;
            stats_.game_build_ms = get_milliseconds_since(game_build_started_);
        }
    }
}

void nav_runtime_builder::on_baked_tile_placed(uint64_t owner, uint32_t agent_type, const nav_tile_coord& coord)
{
    if(!is_active_)
    {
        return;
    }
    tiles_.erase({owner, agent_type, coord});
    dirty_.insert(coord);
}

void nav_runtime_builder::update_avoided_obstacles()
{
    avoided_.clear();
    for(const auto& [id, state] : obstacles_)
    {
        if(is_obstacle_carved(id))
        {
            continue;
        }
        for(const auto& mark : state.marks.marks)
        {
            avoided_.push_back(make_avoided_obstacle(mark, state.velocity));
        }
    }
}

void nav_runtime_builder::update_stats()
{
    stats_.obstacles = uint32_t(obstacles_.size());
    stats_.carved_obstacles = 0;
    for(const auto& [id, state] : obstacles_)
    {
        stats_.carved_obstacles += is_obstacle_carved(id) ? 1u : 0u;
    }
    stats_.avoided_obstacles = stats_.obstacles - stats_.carved_obstacles;
    stats_.pending_tiles = 0;
    for(const auto& [key, record] : tiles_)
    {
        stats_.pending_tiles += record.is_pending ? 1u : 0u;
    }
    stats_.is_game_build_running = done_game_build_ < started_game_build_;
    if(stats_.is_game_build_running)
    {
        stats_.game_build_ms = get_milliseconds_since(game_build_started_);
    }
}

auto nav_runtime_builder::end(nav_world& world) -> std::set<uint64_t>
{
    std::set<uint64_t> owners = changed_owners_;
    owners.insert(built_owners_.begin(), built_owners_.end());
    std::set<uint64_t> building;
    for(const auto& [key, record] : tiles_)
    {
        if(record.is_pending)
        {
            building.insert(std::get<0>(key));
        }
    }
    for(const uint64_t owner : building)
    {
        world.get_scheduler().cancel_owner(owner);
        owners.insert(owner);
    }
    is_active_ = false;
    volume_owners_.clear();
    start_areas_.clear();
    areas_.clear();
    start_links_.clear();
    links_.clear();
    link_places_.clear();
    blocking_.clear();
    obstacles_.clear();
    carved_.clear();
    tiles_.clear();
    dirty_.clear();
    changed_owners_.clear();
    built_owners_.clear();
    avoided_.clear();
    game_pending_.clear();
    around_.clear();
    around_seconds_ = 0.0f;
    // A build asked for and not finished counts as done: its play is over.
    done_game_build_ = requested_game_build_;
    started_game_build_ = requested_game_build_;
    stats_ = {};
    return owners;
}

auto nav_runtime_builder::is_active() const -> bool
{
    return is_active_;
}

auto nav_runtime_builder::request_game_build() -> uint32_t
{
    return ++requested_game_build_;
}

auto nav_runtime_builder::is_game_build_done(uint32_t id) const -> bool
{
    return id <= done_game_build_;
}

auto nav_runtime_builder::get_stats() const -> const nav_runtime_stats&
{
    return stats_;
}

auto nav_runtime_builder::get_avoided_obstacles() const -> const std::vector<nav_crowd_obstacle>&
{
    return avoided_;
}

auto nav_runtime_builder::is_obstacle_carved(const hpp::uuid& id) const -> bool
{
    const auto found = obstacles_.find(id);
    if(found == obstacles_.end())
    {
        return false;
    }
    const auto& state = found->second;
    if(!state.is_carving || !state.is_carvable || state.tiles.empty())
    {
        return false;
    }
    return std::all_of(state.tiles.begin(),
                       state.tiles.end(),
                       [&](const tile_key& key)
                       {
                           // A tile not looked at yet is about to be: it waits like a pending one.
                           const auto record = tiles_.find(key);
                           return record != tiles_.end() && !record->second.is_pending && !record->second.lacks_cache;
                       });
}

} // namespace unravel
