#include "terrain_component.h"

#include <engine/ecs/components/transform_component.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// The least distance the finest level reaches, in metres.
constexpr float MIN_DETAIL_DISTANCE = 1.0f;
} // namespace

void terrain_component::set_layout(const terrain_layout& layout)
{
    layout_ = layout.sanitized();
}

void terrain_component::set_layers(const std::vector<terrain_layer>& layers)
{
    layers_.assign(layers.begin(), layers.begin() + std::ptrdiff_t(std::min(layers.size(), MAX_TERRAIN_LAYERS)));
    for(auto& layer : layers_)
    {
        layer.size = std::isfinite(layer.size) ? std::max(layer.size, 0.01f) : 4.0f;
        layer.roughness = std::clamp(std::isfinite(layer.roughness) ? layer.roughness : 0.85f, 0.0f, 1.0f);
        layer.normal_strength = std::isfinite(layer.normal_strength) ? std::max(layer.normal_strength, 0.0f) : 1.0f;
        layer.rotation = std::isfinite(layer.rotation) ? std::remainder(layer.rotation, 360.0f) : 0.0f;
        layer.far_size = std::isfinite(layer.far_size) && layer.far_size > 0.0f ? std::max(layer.far_size, 0.01f) : 0.0f;
        layer.far_distance = std::isfinite(layer.far_distance) ? std::max(layer.far_distance, 1.0f) : 120.0f;
    }
}

void terrain_component::set_draw_settings(const terrain_draw_settings& settings)
{
    set_patch_quads(settings.patch_quads);
    set_detail_distance(settings.detail_distance);
}

void terrain_component::set_patch_quads(uint32_t quads)
{
    uint32_t snapped = terrain_layout::MIN_PATCH_QUADS;
    while(snapped < 64 && snapped * 2 <= quads)
    {
        snapped *= 2;
    }
    draw_settings_.patch_quads = snapped;
}

void terrain_component::set_detail_distance(float distance)
{
    draw_settings_.detail_distance = std::isfinite(distance) ? std::max(distance, MIN_DETAIL_DISTANCE) : 64.0f;
}

auto terrain_component::get_origin() const -> math::vec3
{
    const auto owner = get_owner();
    if(!owner || !owner.all_of<transform_component>())
    {
        return math::vec3(0.0f);
    }
    return owner.get<transform_component>().get_position_global();
}

auto terrain_component::get_terrain_to_world() const -> math::mat4
{
    return math::translate(math::mat4(1.0f), get_origin());
}

auto terrain_component::to_terrain_space(const math::vec3& position) const -> math::vec3
{
    return position - get_origin();
}

auto terrain_component::get_world_bounds() const -> math::bbox
{
    const terrain_layout& layout = data_ ? data_->layout : layout_;
    math::bbox bounds = layout.get_local_bounds();
    bounds += get_origin();
    return bounds;
}

auto terrain_component::sample_height(const math::vec3& position) const -> hpp::optional<float>
{
    if(!data_)
    {
        return hpp::nullopt;
    }
    const math::vec3 origin = get_origin();
    const auto height = data_->sample_height(math::vec2(position.x - origin.x, position.z - origin.z));
    if(!height)
    {
        return hpp::nullopt;
    }
    return *height + origin.y;
}

auto terrain_component::sample_layer(const math::vec3& position) const -> hpp::optional<uint32_t>
{
    if(!data_)
    {
        return hpp::nullopt;
    }
    const math::vec3 origin = get_origin();
    return data_->sample_layer(math::vec2(position.x - origin.x, position.z - origin.z));
}

auto terrain_component::get_layer_physics_material(uint32_t layer) const -> const asset_handle<physics_material>&
{
    // The handle says whether a material is set: get() hands out an empty one for none.
    const bool has_own = layer < layers_.size() && layers_[layer].physics;
    return has_own ? layers_[layer].physics : physics_material_;
}

auto terrain_component::get_layer_surfaces() const -> std::vector<physics_material>
{
    const bool any_own = std::any_of(layers_.begin(),
                                     layers_.end(),
                                     [](const terrain_layer& layer)
                                     {
                                         return layer.physics.is_valid();
                                     });
    if(!any_own)
    {
        return {};
    }
    std::vector<physics_material> surfaces;
    surfaces.reserve(layers_.size());
    for(uint32_t layer = 0; layer < uint32_t(layers_.size()); ++layer)
    {
        surfaces.push_back(*get_layer_physics_material(layer).get());
    }
    return surfaces;
}

auto terrain_component::sample_normal(const math::vec3& position) const -> math::vec3
{
    if(!data_)
    {
        return {0.0f, 1.0f, 0.0f};
    }
    const math::vec3 origin = get_origin();
    return data_->sample_normal(math::vec2(position.x - origin.x, position.z - origin.z));
}

} // namespace unravel
