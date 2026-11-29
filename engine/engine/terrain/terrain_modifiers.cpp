#include "terrain_modifiers.h"

#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <limits>
#include <string>

namespace unravel
{

namespace
{
template<typename T>
auto hash_request_value(uint64_t seed, const T& value) -> uint64_t
{
    return XXH3_64bits_withSeed(&value, sizeof(T), seed);
}

auto hash_request_text(uint64_t seed, const std::string& text) -> uint64_t
{
    return XXH3_64bits_withSeed(text.data(), text.size(), seed);
}

/// The id an entity is ordered by when two modifiers have the same Order: its uuid, as text.
auto get_entity_order_id(entt::registry& registry, entt::entity entity) -> std::string
{
    if(const auto* id = registry.try_get<id_component>(entity))
    {
        return hpp::to_string(id->id);
    }
    return {};
}

/// One modifier of a request while it is gathered: its place in the order, its work, and the hash of its settings.
struct gathered_modifier
{
    float order = 0.0f;
    std::string order_id;
    std::shared_ptr<terrain_modifier_op> op;
    uint64_t signature = 0;
};

/// The absolute path of the image @p key names; empty for none.
auto resolve_image_path(const std::string& key) -> fs::path
{
    return key.empty() ? fs::path() : fs::resolve_protocol(key);
}

/// A modifier's work and the hash of its settings.
struct made_modifier
{
    std::shared_ptr<terrain_modifier_op> op;
    uint64_t signature = 0;
};

/// A hash of what a modifier of @p kind reads: its image's key and file (or the image pinned for it in @p images), its
/// area and its @p values.
auto hash_modifier_inputs(const char* kind,
                          const std::string& key,
                          const fs::path& path,
                          const terrain_area& area,
                          const void* values,
                          size_t value_bytes,
                          const terrain_image_cache* images) -> uint64_t;

/**
 * @brief Adds the enabled modifiers of type Component that shape @p terrain (find_modifier_terrain) to @p modifiers: each one's area is the
 * rectangle of its size centred on its entity, in the terrain's local space, and @p make makes its work from it and
 * the entity's world position.
 */
template<typename Component, typename Make>
void gather_modifiers(entt::registry& registry,
                      entt::entity terrain,
                      const math::vec3& origin,
                      std::vector<gathered_modifier>& modifiers,
                      Make make)
{
    registry.view<transform_component, Component>().each(
        [&](auto entity, auto&& transform, auto&& component)
        {
            if(!component.modifier.enabled)
            {
                return;
            }
            const math::vec3 position = transform.get_position_global();
            if(find_modifier_terrain(registry, entity) != terrain)
            {
                return;
            }
            const math::vec2 centre(position.x - origin.x, position.z - origin.z);
            const math::vec2 half = math::max(component.size, math::vec2(0.0f)) * 0.5f;
            terrain_area area;
            area.min = centre - half;
            area.max = centre + half;
            made_modifier made = make(component, area, position);
            gathered_modifier gathered;
            gathered.order = component.modifier.order;
            gathered.order_id = get_entity_order_id(registry, entity);
            gathered.op = std::move(made.op);
            gathered.signature = made.signature;
            modifiers.push_back(std::move(gathered));
        });
}

/// A hash of the size and time of the file at @p path: a file written again changes it. An image pinned in @p images
/// hashes its key instead.
auto hash_file_stamp(uint64_t seed, const fs::path& path, const terrain_image_cache* images) -> uint64_t
{
    if(images != nullptr)
    {
        if(const auto pinned = images->find_pinned(path))
        {
            return hash_request_value(seed, pinned->key);
        }
    }
    fs::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    const auto stamp = ec ? 0 : time.time_since_epoch().count();
    const uintmax_t size = ec ? 0 : fs::file_size(path, ec);
    return hash_request_value(hash_request_value(seed, stamp), size);
}

auto hash_modifier_inputs(const char* kind,
                          const std::string& key,
                          const fs::path& path,
                          const terrain_area& area,
                          const void* values,
                          size_t value_bytes,
                          const terrain_image_cache* images) -> uint64_t
{
    uint64_t signature = XXH3_64bits(kind, std::char_traits<char>::length(kind));
    signature = hash_request_text(signature, key);
    if(!path.empty())
    {
        signature = hash_file_stamp(signature, path, images);
    }
    const float corners[4] = {area.min.x, area.min.y, area.max.x, area.max.y};
    signature = XXH3_64bits_withSeed(corners, sizeof(corners), signature);
    return XXH3_64bits_withSeed(values, value_bytes, signature);
}
} // namespace

auto find_terrain_under(entt::registry& registry, const math::vec3& position) -> entt::entity
{
    entt::entity best = entt::null;
    float best_area = std::numeric_limits<float>::max();
    std::string best_id;
    registry.view<terrain_component>().each(
        [&](auto entity, auto&& terrain)
        {
            const math::bbox bounds = terrain.get_world_bounds();
            const bool holds = position.x >= bounds.min.x && position.x <= bounds.max.x && position.z >= bounds.min.z &&
                               position.z <= bounds.max.z;
            if(!holds)
            {
                return;
            }
            const float area = (bounds.max.x - bounds.min.x) * (bounds.max.z - bounds.min.z);
            const std::string id = get_entity_order_id(registry, entity);
            if(area < best_area || (area == best_area && id < best_id))
            {
                best = entity;
                best_area = area;
                best_id = id;
            }
        });
    return best;
}

auto find_modifier_terrain(entt::registry& registry, entt::entity modifier) -> entt::entity
{
    const auto* transform = registry.try_get<transform_component>(modifier);
    if(transform == nullptr)
    {
        return entt::null;
    }
    for(auto parent = transform->get_parent(); parent; parent = parent.get<transform_component>().get_parent())
    {
        if(parent.all_of<terrain_component>())
        {
            return parent.entity();
        }
    }
    return find_terrain_under(registry, transform->get_position_global());
}

auto make_terrain_bake_request(entt::registry& registry, entt::entity terrain, const terrain_image_cache* images) -> terrain_bake_request
{
    terrain_bake_request request;
    const auto* component = registry.try_get<terrain_component>(terrain);
    if(component == nullptr)
    {
        return request;
    }
    const terrain_layout& layout = component->get_layout();
    const math::vec3 origin = component->get_origin();
    request.input.layout = layout;

    std::vector<gathered_modifier> modifiers;
    gather_modifiers<terrain_heightmap_component>(registry,
                                                  terrain,
                                                  origin,
                                                  modifiers,
                                                  [images](const terrain_heightmap_component& heightmap, const terrain_area& area, const math::vec3& /*position*/)
                                                  {
                                                      const std::string key = heightmap.heightmap.id();
                                                      const fs::path path = resolve_image_path(key);
                                                      made_modifier made;
                                                      terrain_heightmap_settings settings;
                                                      settings.height_offset = heightmap.height_offset;
                                                      settings.height_scale = heightmap.height_scale;
                                                      settings.blend = heightmap.blend;
                                                      settings.falloff = heightmap.falloff;
                                                      made.op = std::make_shared<terrain_heightmap_op>(path, area, settings);
                                                      const float values[4] = {heightmap.height_offset,
                                                                               heightmap.height_scale,
                                                                               float(heightmap.blend),
                                                                               heightmap.falloff};
                                                      made.signature = hash_modifier_inputs("heightmap", key, path, area, values, sizeof(values), images);
                                                      return made;
                                                  });
    gather_modifiers<terrain_paint_component>(registry,
                                              terrain,
                                              origin,
                                              modifiers,
                                              [images](const terrain_paint_component& paint, const terrain_area& area, const math::vec3& /*position*/)
                                              {
                                                  const std::string key = paint.weight_map.id();
                                                  const fs::path path = resolve_image_path(key);
                                                  terrain_paint_settings settings;
                                                  settings.layer = paint.layer;
                                                  settings.strength = paint.strength;
                                                  settings.falloff = paint.falloff;
                                                  made_modifier made;
                                                  made.op = std::make_shared<terrain_paint_op>(path, area, settings);
                                                  const float values[3] = {float(paint.layer), paint.strength, paint.falloff};
                                                  made.signature = hash_modifier_inputs("paint", key, path, area, values, sizeof(values), images);
                                                  return made;
                                              });
    gather_modifiers<terrain_flatten_component>(registry,
                                                terrain,
                                                origin,
                                                modifiers,
                                                [&](const terrain_flatten_component& flatten, const terrain_area& area, const math::vec3& position)
                                                {
                                                    // The entity's height, as the terrain's local heights have it.
                                                    const float height = position.y - origin.y;
                                                    const terrain_height_blend blend = flatten.mode == terrain_flatten_mode::raise   ? terrain_height_blend::max
                                                                                       : flatten.mode == terrain_flatten_mode::lower ? terrain_height_blend::min
                                                                                                                                     : terrain_height_blend::replace;
                                                    made_modifier made;
                                                    made.op = std::make_shared<terrain_flatten_op>(area, height, blend, flatten.falloff);
                                                    const float values[3] = {height, float(flatten.mode), flatten.falloff};
                                                    made.signature = hash_modifier_inputs("flatten", {}, {}, area, values, sizeof(values), images);
                                                    return made;
                                                });
    gather_modifiers<terrain_noise_component>(registry,
                                              terrain,
                                              origin,
                                              modifiers,
                                              [images](const terrain_noise_component& noise, const terrain_area& area, const math::vec3& /*position*/)
                                              {
                                                  made_modifier made;
                                                  made.op = std::make_shared<terrain_noise_op>(area, noise.noise);
                                                  // Whole numbers keep their own bits: a float holds every seed exactly
                                                  // only up to 2^24.
                                                  struct noise_values
                                                  {
                                                      float amplitude;
                                                      float wavelength;
                                                      float falloff;
                                                      uint32_t octaves;
                                                      uint32_t seed;
                                                  };
                                                  const noise_values values{noise.noise.amplitude,
                                                                            noise.noise.wavelength,
                                                                            noise.noise.falloff,
                                                                            noise.noise.octaves,
                                                                            noise.noise.seed};
                                                  made.signature = hash_modifier_inputs("noise", {}, {}, area, &values, sizeof(values), images);
                                                  return made;
                                              });
    gather_modifiers<terrain_hole_component>(registry,
                                             terrain,
                                             origin,
                                             modifiers,
                                             [images](const terrain_hole_component& hole, const terrain_area& area, const math::vec3& /*position*/)
                                             {
                                                 const std::string key = hole.mask.id();
                                                 const fs::path path = resolve_image_path(key);
                                                 made_modifier made;
                                                 made.op = std::make_shared<terrain_hole_op>(path, area);
                                                 made.signature = hash_modifier_inputs("hole", key, path, area, nullptr, 0, images);
                                                 return made;
                                             });

    std::stable_sort(modifiers.begin(),
                     modifiers.end(),
                     [](const gathered_modifier& a, const gathered_modifier& b)
                     {
                         return a.order != b.order ? a.order < b.order : a.order_id < b.order_id;
                     });

    uint64_t signature = XXH3_64bits("terrain_request", 15);
    const float layout_values[4] = {layout.sample_spacing, layout.height_min, layout.height_max, 0.0f};
    signature = XXH3_64bits_withSeed(layout_values, sizeof(layout_values), signature);
    const uint32_t layout_counts[3] = {layout.tile_quads, layout.tiles_x, layout.tiles_z};
    signature = XXH3_64bits_withSeed(layout_counts, sizeof(layout_counts), signature);
    for(auto& modifier : modifiers)
    {
        signature = hash_request_value(signature, modifier.signature);
        request.input.modifiers.push_back(std::move(modifier.op));
    }
    request.signature = signature;
    return request;
}

} // namespace unravel
