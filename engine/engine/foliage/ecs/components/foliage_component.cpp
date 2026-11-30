#include "foliage_component.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// The fingerprint of @p rules: every field of every rule, in order.
auto get_placement_rules_key(const std::vector<foliage_placement_rule>& rules) -> uint64_t
{
    uint64_t key = 0x84222325cbf29ce4ull;
    for(const auto& rule : rules)
    {
        const auto uid = rule.type.uid().as_array();
        key = foliage_mix_key(key, uid.data(), uid.size());
        const float values[] = {rule.density, rule.slope.min, rule.slope.max, rule.height.min, rule.height.max, rule.cluster_size, rule.cluster_cover};
        key = foliage_mix_key(key, values, sizeof(values));
        const uint32_t words[] = {uint32_t(rule.mode), rule.layer, uint32_t(rule.every_layer), rule.seed, uint32_t(rule.outside_clusters)};
        key = foliage_mix_key(key, words, sizeof(words));
    }
    return key;
}
} // namespace

auto find_foliage_terrain(const foliage_component& component) -> const terrain_component*
{
    auto entity = component.get_owner();
    while(entity)
    {
        if(const auto* terrain = entity.try_get<terrain_component>())
        {
            return terrain;
        }
        const auto* transform = entity.try_get<transform_component>();
        entity = transform != nullptr ? entt::const_handle(transform->get_parent()) : entt::const_handle{};
    }
    return nullptr;
}

void foliage_component::set_placement_rules(const std::vector<foliage_placement_rule>& rules)
{
    placement_rules_.clear();
    placement_rules_.reserve(rules.size());
    for(const auto& rule : rules)
    {
        placement_rules_.push_back(sanitize_foliage_placement_rule(rule));
    }
    placement_key_ = get_placement_rules_key(placement_rules_);
}

auto foliage_component::has_placement_rules(foliage_placement_mode mode) const -> bool
{
    return std::any_of(placement_rules_.begin(),
                       placement_rules_.end(),
                       [mode](const foliage_placement_rule& rule)
                       {
                           return rule.mode == mode;
                       });
}

void foliage_component::set_types(const std::vector<asset_handle<foliage_type>>& types)
{
    types_ = types;
}

void foliage_component::set_store(const asset_handle<foliage_store>& store)
{
    store_ = store;
}

void foliage_component::set_density_scale(float scale)
{
    density_scale_ = std::isfinite(scale) ? std::clamp(scale, 0.0f, 1.0f) : 1.0f;
}

void foliage_component::set_distance_scale(float scale)
{
    distance_scale_ = std::isfinite(scale) ? std::clamp(scale, 0.01f, 100.0f) : 1.0f;
}

void foliage_component::hide_instance(uint32_t id)
{
    if(hidden_.insert(id).second)
    {
        ++overlay_revision_;
    }
}

void foliage_component::show_instance(uint32_t id)
{
    if(hidden_.erase(id) != 0)
    {
        ++overlay_revision_;
    }
}

} // namespace unravel
