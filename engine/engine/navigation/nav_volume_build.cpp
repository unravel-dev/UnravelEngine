#include "nav_volume_build.h"

#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/nav_links.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>

#include <concurrency/parallel.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <iterator>
#include <cmath>

namespace unravel
{

namespace
{
auto mix_volume_hash(uint64_t seed, const void* data, size_t size) -> uint64_t
{
    return XXH3_64bits_withSeed(data, size, seed);
}

template<typename T>
auto mix_volume_value(uint64_t seed, const T& value) -> uint64_t
{
    return mix_volume_hash(seed, &value, sizeof(value));
}

auto mix_volume_text(uint64_t seed, const std::string& text) -> uint64_t
{
    return mix_volume_hash(mix_volume_value(seed, uint64_t(text.size())), text.data(), text.size());
}

/// The id of @p entity, or a number made from its handle for an entity without one.
auto get_volume_uuid(entt::const_handle entity) -> hpp::uuid
{
    if(const auto* id = entity.try_get<id_component>(); id != nullptr && !id->id.is_nil())
    {
        return id->id;
    }
    std::array<uint8_t, 16> bytes{};
    const auto value = uint32_t(entt::to_integral(entity.entity()));
    for(size_t i = 0; i < sizeof(value); ++i)
    {
        bytes[i] = uint8_t(value >> (8u * i));
    }
    return hpp::uuid(bytes);
}

/// Whether @p lhs and @p rhs share any point.
auto boxes_meet(const math::bbox& lhs, const math::bbox& rhs) -> bool
{
    return lhs.min.x <= rhs.max.x && rhs.min.x <= lhs.max.x && lhs.min.y <= rhs.max.y && rhs.min.y <= lhs.max.y &&
           lhs.min.z <= rhs.max.z && rhs.min.z <= lhs.max.z;
}

auto is_same_gather(const nav_gather_settings& lhs, const nav_gather_settings& rhs) -> bool
{
    return lhs.geometry == rhs.geometry && lhs.include_layers.mask == rhs.include_layers.mask;
}

} // namespace

auto hash_nav_area_mark(const nav_area_mark& mark) -> uint64_t
{
    uint64_t hash = mix_volume_value(0, mark.shape);
    hash = mix_volume_value(hash, mark.area);
    hash = mix_volume_value(hash, uint64_t(mark.footprint.size()));
    if(!mark.footprint.empty())
    {
        hash = mix_volume_hash(hash, mark.footprint.data(), mark.footprint.size() * sizeof(math::vec2));
    }
    hash = mix_volume_value(hash, mark.min_y);
    hash = mix_volume_value(hash, mark.max_y);
    hash = mix_volume_hash(hash, &mark.base[0], sizeof(float) * 3);
    hash = mix_volume_value(hash, mark.radius);
    return mix_volume_value(hash, mark.height);
}

auto hash_nav_area_marks(const std::vector<nav_area_mark>& marks) -> uint64_t
{
    uint64_t hash = mix_volume_value(0, uint64_t(marks.size()));
    for(const auto& mark : marks)
    {
        hash = mix_volume_value(hash, hash_nav_area_mark(mark));
    }
    return hash;
}

void add_nav_area_marks(const std::vector<nav_area_volume>& areas,
                        uint32_t agent_type,
                        const math::bbox& reach,
                        std::vector<nav_area_mark>& out)
{
    const uint32_t bit = agent_type < 32 ? 1u << agent_type : 0u;
    for(const auto& area : areas)
    {
        if((area.agent_types & bit) != 0 && boxes_meet(area.bounds, reach))
        {
            out.push_back(area.mark);
        }
    }
}

auto get_nav_area_volume(entt::const_handle entity) -> nav_area_volume
{
    const auto& area = entity.get<nav_area_component>();
    const auto& transform = entity.get<transform_component>();
    const math::vec3 center = math::vec3(transform.get_position_global());
    const math::vec3 scale = math::abs(transform.get_scale_global());
    const math::vec3 size = math::abs(area.size) * scale;
    nav_area_volume volume;
    volume.id = get_volume_uuid(entity);
    volume.agent_types = area.agent_types.bits;
    if(area.shape == nav_area_shape::cylinder)
    {
        volume.mark.shape = nav_area_mark::shape_kind::cylinder;
        volume.mark.base = center - math::vec3(0.0f, size.y * 0.5f, 0.0f);
        volume.mark.radius = size.x * 0.5f;
        volume.mark.height = size.y;
        volume.mark.area = area.area.index;
        volume.bounds = math::bbox(volume.mark.base - math::vec3(volume.mark.radius, 0.0f, volume.mark.radius),
                                   volume.mark.base + math::vec3(volume.mark.radius, size.y, volume.mark.radius));
    }
    else
    {
        // The box turns with the entity about the vertical alone: the mark is a footprint between two heights.
        const math::vec3 axis = transform.get_rotation_global() * math::vec3(1.0f, 0.0f, 0.0f);
        const float yaw = std::atan2(-axis.z, axis.x);
        volume.mark = nav_area_mark::make_box(center, size * 0.5f, yaw, area.area.index);
        math::bbox bounds;
        for(const auto& corner : volume.mark.footprint)
        {
            bounds.add_point(math::vec3(corner.x, volume.mark.min_y, corner.y));
            bounds.add_point(math::vec3(corner.x, volume.mark.max_y, corner.y));
        }
        volume.bounds = bounds;
    }
    volume.hash = mix_volume_value(hash_nav_area_mark(volume.mark), volume.agent_types);
    return volume;
}

auto get_nav_area_volumes(const entt::registry& registry) -> std::vector<nav_area_volume>
{
    std::vector<nav_area_volume> areas;
    for(const auto entity : registry.view<nav_area_component, transform_component>())
    {
        const entt::const_handle handle(registry, entity);
        const auto& area = handle.get<nav_area_component>();
        if(area.mode == nav_area_mode::mark_volume && handle.all_of<active_component>())
        {
            areas.push_back(get_nav_area_volume(handle));
        }
    }
    std::sort(areas.begin(),
              areas.end(),
              [](const nav_area_volume& lhs, const nav_area_volume& rhs)
              {
                  return lhs.id < rhs.id;
              });
    return areas;
}

auto get_nav_link_id(entt::const_handle entity) -> uint32_t
{
    return get_nav_link_id(get_volume_uuid(entity));
}

auto get_nav_link_source(entt::const_handle entity) -> nav_link_source
{
    const auto& link = entity.get<nav_link_component>();
    const math::mat4 world = entity.get<transform_component>().get_transform_global().get_matrix();
    nav_link_source source;
    source.start = math::vec3(world * math::vec4(link.start, 1.0f));
    source.end = math::vec3(world * math::vec4(link.end, 1.0f));
    source.width = std::max(link.width, 0.0f);
    source.two_way = link.two_way;
    source.area = link.area.index;
    source.traversal = link.traversal;
    source.id = get_nav_link_id(entity);
    return source;
}

auto get_nav_link_sources(const entt::registry& registry) -> std::vector<nav_link_source>
{
    std::vector<std::pair<hpp::uuid, nav_link_source>> found;
    for(const auto entity : registry.view<nav_link_component, transform_component, active_component>())
    {
        const entt::const_handle handle(registry, entity);
        found.emplace_back(get_volume_uuid(handle), get_nav_link_source(handle));
    }
    std::sort(found.begin(),
              found.end(),
              [](const auto& lhs, const auto& rhs)
              {
                  return lhs.first < rhs.first;
              });
    std::vector<nav_link_source> links;
    links.reserve(found.size());
    for(auto& item : found)
    {
        links.push_back(item.second);
    }
    return links;
}

auto hash_nav_links(const std::vector<nav_link_source>& links) -> uint64_t
{
    uint64_t hash = mix_volume_value(0, uint64_t(links.size()));
    for(const auto& link : links)
    {
        const float numbers[] = {link.start.x, link.start.y, link.start.z, link.end.x, link.end.y, link.end.z, link.width};
        hash = mix_volume_hash(hash, numbers, sizeof(numbers));
        hash = mix_volume_value(hash, link.two_way);
        hash = mix_volume_value(hash, link.area);
        hash = mix_volume_value(hash, uint8_t(link.traversal));
        hash = mix_volume_value(hash, link.id);
    }
    return hash;
}

void add_nav_links(const std::vector<nav_link_source>& links, const math::bbox& square, std::vector<nav_link_source>& out)
{
    for(const auto& link : links)
    {
        // The start's reach across x and z: a point, or the edge a wide link starts along.
        const float half = link.width * 0.5f;
        const bool meets = link.start.x + half >= square.min.x && link.start.x - half < square.max.x &&
                           link.start.z + half >= square.min.z && link.start.z - half < square.max.z;
        if(meets)
        {
            out.push_back(link);
        }
    }
}

auto get_nav_volume_owner(const hpp::uuid& id) -> uint64_t
{
    const auto bytes = id.as_array();
    const uint64_t owner = XXH3_64bits(bytes.data(), bytes.size());
    return owner != 0 ? owner : 1;
}

auto get_nav_volume_info(entt::const_handle volume) -> nav_volume_info
{
    const auto& component = volume.get<nav_mesh_volume_component>();
    nav_volume_info info;
    info.id = get_volume_uuid(volume);
    info.owner = get_nav_volume_owner(info.id);
    info.entity = volume.entity();
    if(const auto* tag = volume.try_get<tag_component>())
    {
        info.name = tag->name;
    }
    info.bounds = component.get_world_bounds(volume.get<transform_component>());
    info.gather.geometry = component.geometry;
    info.gather.include_layers = component.include_layers;
    info.detail = component.detail;
    info.bake = component.bake;
    info.runtime_updates = component.runtime_updates;
    info.agent_types = component.agent_types;
    info.bake_key = component.get_bake_key();
    return info;
}

auto get_nav_volumes(const entt::registry& registry) -> std::vector<nav_volume_info>
{
    std::vector<nav_volume_info> volumes;
    for(const auto entity : registry.view<nav_mesh_volume_component>())
    {
        const entt::const_handle handle(registry, entity);
        if(handle.all_of<active_component, transform_component>())
        {
            volumes.push_back(get_nav_volume_info(handle));
        }
    }
    std::sort(volumes.begin(),
              volumes.end(),
              [](const nav_volume_info& lhs, const nav_volume_info& rhs)
              {
                  return lhs.id < rhs.id;
              });
    return volumes;
}

auto get_nav_volume_tiles(const nav_volume_info& volume, float tile_size) -> std::vector<nav_tile_coord>
{
    if(!volume.bounds.is_populated())
    {
        return {};
    }
    return get_nav_tiles_in(volume.bounds, tile_size);
}

auto find_nav_volume_overlaps(const std::vector<nav_volume_info>& volumes, float tile_size, size_t agent_type_count)
    -> std::vector<nav_volume_overlap>
{
    const uint32_t known = agent_type_count >= 32 ? ~0u : (1u << agent_type_count) - 1u;
    std::vector<std::vector<nav_tile_coord>> tiles(volumes.size());
    for(size_t i = 0; i < volumes.size(); ++i)
    {
        tiles[i] = get_nav_volume_tiles(volumes[i], tile_size);
        std::sort(tiles[i].begin(), tiles[i].end());
    }
    std::vector<nav_volume_overlap> overlaps;
    std::vector<nav_tile_coord> shared;
    for(size_t i = 0; i < volumes.size(); ++i)
    {
        for(size_t j = i + 1; j < volumes.size(); ++j)
        {
            const uint32_t agent_types = volumes[i].agent_types.bits & volumes[j].agent_types.bits & known;
            if(agent_types == 0)
            {
                continue;
            }
            shared.clear();
            std::set_intersection(tiles[i].begin(), tiles[i].end(), tiles[j].begin(), tiles[j].end(), std::back_inserter(shared));
            if(!shared.empty())
            {
                overlaps.push_back({i, j, shared.size(), agent_types});
            }
        }
    }
    return overlaps;
}

auto fit_nav_volume(entt::registry& registry, const nav_gather_settings& gather, float tile_size, float headroom)
    -> nav_volume_fit
{
    nav_volume_fit fit;
    nav_source_index index(tile_size);
    gather_registry_nav_sources(registry, gather, index);
    const math::bbox reach = index.get_total_bounds();
    if(!reach.is_populated() || tile_size <= 0.0f)
    {
        return fit;
    }
    int32_t x0 = int32_t(std::floor(reach.min.x / tile_size));
    int32_t z0 = int32_t(std::floor(reach.min.z / tile_size));
    int32_t x1 = int32_t(std::ceil(reach.max.x / tile_size));
    int32_t z1 = int32_t(std::ceil(reach.max.z / tile_size));
    x1 = std::max(x1, x0 + 1);
    z1 = std::max(z1, z0 + 1);
    const auto clamp_span = [&](int32_t& first, int32_t& last)
    {
        if(last - first <= NAV_FIT_MAX_TILES_ACROSS)
        {
            return;
        }
        const int32_t middle = (first + last) / 2;
        first = middle - NAV_FIT_MAX_TILES_ACROSS / 2;
        last = first + NAV_FIT_MAX_TILES_ACROSS;
        fit.is_clamped = true;
    };
    clamp_span(x0, x1);
    clamp_span(z0, z1);
    constexpr float inset = 0.01f;
    fit.bounds = math::bbox(math::vec3(float(x0) * tile_size + inset, reach.min.y - 0.5f, float(z0) * tile_size + inset),
                            math::vec3(float(x1) * tile_size - inset, reach.max.y + headroom, float(z1) * tile_size - inset));
    fit.tiles_x = x1 - x0;
    fit.tiles_z = z1 - z0;
    return fit;
}

void nav_scene_sources::gather(entt::registry& registry, const std::vector<nav_volume_info>& volumes, float tile_size)
{
    indexes_.clear();
    area_volumes_.clear();
    pending_ = 0;
    tile_size_ = tile_size;
    uint64_t hash = mix_volume_value(0, tile_size);
    for(const auto& volume : volumes)
    {
        const bool is_known = std::any_of(indexes_.begin(),
                                          indexes_.end(),
                                          [&](const gathered& item)
                                          {
                                              return is_same_gather(item.settings, volume.gather);
                                          });
        if(is_known)
        {
            continue;
        }
        gathered item;
        item.settings = volume.gather;
        item.index = std::make_unique<nav_source_index>(tile_size);
        pending_ += gather_registry_nav_sources(registry, volume.gather, *item.index, &item.pending_at);
        hash = mix_volume_value(hash, item.settings.geometry);
        hash = mix_volume_value(hash, item.settings.include_layers.mask);
        hash = mix_volume_value(hash, item.index->get_hash());
        indexes_.push_back(std::move(item));
    }
    area_volumes_ = get_nav_area_volumes(registry);
    for(const auto& area : area_volumes_)
    {
        const auto id = area.id.as_array();
        hash = mix_volume_hash(hash, id.data(), id.size());
        hash = mix_volume_value(hash, area.hash);
    }
    links_ = get_nav_link_sources(registry);
    hash = mix_volume_value(hash, hash_nav_links(links_));
    hash_ = mix_volume_value(hash, pending_);
}

auto nav_scene_sources::find_index(const nav_gather_settings& settings) const -> const nav_source_index*
{
    for(const auto& item : indexes_)
    {
        if(is_same_gather(item.settings, settings))
        {
            return item.index.get();
        }
    }
    return nullptr;
}

auto nav_scene_sources::get_area_volumes() const -> const std::vector<nav_area_volume>&
{
    return area_volumes_;
}

auto nav_scene_sources::get_links() const -> const std::vector<nav_link_source>&
{
    return links_;
}

auto nav_scene_sources::get_pending() const -> uint32_t
{
    return pending_;
}

auto nav_scene_sources::get_pending(const nav_volume_info& volume) const -> uint32_t
{
    const math::vec3 margin(tile_size_);
    uint32_t count = 0;
    for(const auto& item : indexes_)
    {
        if(!is_same_gather(item.settings, volume.gather))
        {
            continue;
        }
        for(const auto& position : item.pending_at)
        {
            count += volume.bounds.contains_point(position, margin) ? 1 : 0;
        }
    }
    return count;
}

auto nav_scene_sources::get_pending(const nav_volume_info& volume, const math::bbox& region) const -> uint32_t
{
    const math::vec3 margin(tile_size_);
    uint32_t count = 0;
    for(const auto& item : indexes_)
    {
        if(!is_same_gather(item.settings, volume.gather))
        {
            continue;
        }
        for(const auto& position : item.pending_at)
        {
            count += region.contains_point(position, margin) ? 1 : 0;
        }
    }
    return count;
}

auto nav_scene_sources::get_hash() const -> uint64_t
{
    return hash_;
}

auto hash_nav_tile_input(const nav_tile_input& input) -> uint64_t
{
    uint64_t hash = mix_volume_value(0, hash_nav_build_config(input.config));
    hash = mix_volume_value(hash, input.coord.x);
    hash = mix_volume_value(hash, input.coord.z);
    hash = mix_volume_value(hash, input.min_y);
    hash = mix_volume_value(hash, input.max_y);
    hash = mix_volume_value(hash, input.keep_voxel_cache);
    hash = mix_volume_value(hash, hash_nav_sources(input.sources));
    hash = mix_volume_value(hash, uint64_t(input.marks.size()));
    for(const auto& mark : input.marks)
    {
        hash = mix_volume_value(hash, hash_nav_area_mark(mark));
    }
    if(!input.links.empty())
    {
        hash = mix_volume_value(hash, hash_nav_links(input.links));
    }
    hash = mix_volume_value(hash, uint64_t(input.area_costs.size()));
    for(const float cost : input.area_costs)
    {
        hash = mix_volume_value(hash, cost);
    }
    return hash;
}

auto plan_nav_volume(const nav_volume_info& volume,
                     const nav_scene_sources& sources,
                     const std::vector<nav_agent_type>& agent_types,
                     float tile_size,
                     const std::vector<float>& area_costs,
                     const std::vector<nav_tile_coord>* only) -> nav_volume_plan
{
    nav_volume_plan plan;
    plan.owner = volume.owner;
    plan.tile_size = tile_size;
    const auto coords = only != nullptr ? *only : get_nav_volume_tiles(volume, tile_size);
    const auto* index = sources.find_index(volume.gather);
    // The file is the volume's own: two volumes alike in all else never share one.
    uint64_t key = mix_volume_value(0, volume.owner);
    key = mix_volume_value(key, nav_data::FORMAT_VERSION);
    key = mix_volume_value(key, get_nav_detour_version());
    key = mix_volume_value(key, tile_size);
    for(uint32_t type = 0; type < uint32_t(agent_types.size()) && type < 32; ++type)
    {
        if(!volume.agent_types.has(type))
        {
            continue;
        }
        const auto config = make_nav_build_config(agent_types[type], volume.detail, tile_size);
        nav_plan_agent agent;
        agent.index = type;
        agent.name = agent_types[type].name;
        agent.config_hash = hash_nav_build_config(config);
        key = mix_volume_text(key, agent.name);
        key = mix_volume_value(key, agent.config_hash);
        plan.agents.push_back(agent);
        for(const auto& coord : coords)
        {
            nav_tile_plan tile;
            tile.agent_type = type;
            tile.coord = coord;
            tile.input.config = config;
            tile.input.coord = coord;
            tile.input.min_y = volume.bounds.min.y;
            tile.input.max_y = volume.bounds.max.y;
            tile.input.keep_voxel_cache = volume.runtime_updates != nav_runtime_updates::off;
            tile.input.area_costs = area_costs;
            const math::bbox reach = config.get_tile_bounds(coord, volume.bounds.min.y, volume.bounds.max.y);
            if(index != nullptr)
            {
                tile.input.sources = select_nav_sources_for(index->query(reach), type);
            }
            add_nav_area_marks(sources.get_area_volumes(), type, reach, tile.input.marks);
            add_nav_links(sources.get_links(),
                          config.get_tile_square(coord, volume.bounds.min.y, volume.bounds.max.y),
                          tile.input.links);
            tile.hash = hash_nav_tile_input(tile.input);
            key = mix_volume_value(key, type);
            key = mix_volume_value(key, coord.x);
            key = mix_volume_value(key, coord.z);
            key = mix_volume_value(key, tile.hash);
            plan.tiles.push_back(std::move(tile));
        }
    }
    plan.key = key != 0 ? key : 1;
    return plan;
}

auto assemble_nav_data(const nav_volume_plan& plan, const nav_built_tiles& built) -> std::shared_ptr<nav_data>
{
    auto data = std::make_shared<nav_data>();
    data->key = plan.key;
    data->detour_version = get_nav_detour_version();
    data->tile_size = plan.tile_size;
    for(const auto& agent : plan.agents)
    {
        nav_data_agent_type type;
        type.name = agent.name;
        type.config_hash = agent.config_hash;
        for(const auto& tile : plan.tiles)
        {
            if(tile.agent_type != agent.index)
            {
                continue;
            }
            const auto found = built.find({tile.agent_type, tile.coord});
            if(found == built.end() || found->second.hash != tile.hash)
            {
                return nullptr;
            }
            nav_data_tile saved;
            saved.x = tile.coord.x;
            saved.z = tile.coord.z;
            saved.source_hash = tile.hash;
            saved.data = found->second.data;
            if(found->second.voxel_cache)
            {
                saved.voxel_cache = *found->second.voxel_cache;
            }
            saved.graph = found->second.graph;
            type.tiles.push_back(std::move(saved));
        }
        data->agent_types.push_back(std::move(type));
    }
    return data;
}

auto build_nav_volume(const nav_volume_plan& plan, std::vector<std::string>* errors) -> std::shared_ptr<nav_data>
{
    std::vector<nav_tile_output> outputs(plan.tiles.size());
    std::vector<size_t> costs(plan.tiles.size());
    for(size_t i = 0; i < plan.tiles.size(); ++i)
    {
        costs[i] = plan.tiles[i].input.sources.size();
    }
    // Builds hold their threads for milliseconds each: they run on the background pool, below the frame's work.
    const poolstl::background_scope background;
    poolstl::for_each_costliest_first_par_if(true,
                                             costs,
                                             [&](size_t i)
                                             {
                                                 const auto& tile = plan.tiles[i];
                                                 if(!tile.input.sources.empty())
                                                 {
                                                     outputs[i] = build_nav_tile(tile.input);
                                                 }
                                             });
    nav_built_tiles built;
    bool failed = false;
    for(size_t i = 0; i < plan.tiles.size(); ++i)
    {
        const auto& tile = plan.tiles[i];
        auto& output = outputs[i];
        if(!output.error.empty())
        {
            failed = true;
            if(errors != nullptr)
            {
                const auto agent = std::find_if(plan.agents.begin(),
                                                plan.agents.end(),
                                                [&](const nav_plan_agent& item)
                                                {
                                                    return item.index == tile.agent_type;
                                                });
                errors->push_back(fmt::format("Tile ({}, {}) of agent type {} was not built. {}",
                                              tile.coord.x,
                                              tile.coord.z,
                                              agent != plan.agents.end() ? agent->name : std::string("?"),
                                              output.error));
            }
            continue;
        }
        built[{tile.agent_type, tile.coord}] = nav_built_tile{tile.hash,
                                                                std::move(output.data),
                                                                std::move(output.voxel_cache),
                                                                std::move(output.graph)};
    }
    if(failed)
    {
        return nullptr;
    }
    return assemble_nav_data(plan, built);
}

} // namespace unravel
