#include "foliage_renderer.h"

#include <engine/foliage/foliage_query.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/rendering/wind.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <graphics/graphics.h>
#include <graphics/texture.h>

#include <logging/logging.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace unravel
{

void foliage_draw_uniforms::create()
{
    if(u_foliage_params)
    {
        return;
    }
    uniforms_cache cache;
    cache.cache_uniform(nullptr, u_foliage_params, "u_foliage_params", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_foliage_world, "u_foliage_world", bgfx::UniformType::Mat4);
    cache.cache_uniform(nullptr, u_foliage_node, "u_foliage_node", bgfx::UniformType::Mat4);
    cache.cache_uniform(nullptr, u_foliage_wind, "u_foliage_wind", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_foliage_shape, "u_foliage_shape", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_foliage_sway, "u_foliage_sway", bgfx::UniformType::Vec4, 2);
    cache.cache_uniform(nullptr, u_wind_field, "u_wind_field", bgfx::UniformType::Vec4, 4);
    cache.cache_uniform(nullptr, u_foliage_thinning, "u_foliage_thinning", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_foliage_canopy, "u_foliage_canopy", bgfx::UniformType::Vec4, 2);
    cache.cache_uniform(nullptr, u_foliage_ground, "u_foliage_ground", bgfx::UniformType::Vec4, 2);
    // The texture storage's sampler (shader_buffer); a storage buffer needs none, and the name costs nothing there.
    cache.cache_uniform(nullptr, s_foliage_instances, "s_foliage_instances", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_foliage_ground, "s_foliage_ground", bgfx::UniformType::Sampler);
}

void foliage_draw_uniforms::submit(uint32_t instance_base,
                                   const math::mat4& world,
                                   const math::mat4& node,
                                   const foliage_type_draw* type,
                                   const foliage_wind_field& field,
                                   foliage_shadow_band band) const
{
    gfx::set_uniform(u_foliage_params,
                     math::vec4(float(instance_base), float(band), field.shadow_distance, type != nullptr ? type->base_light : 0.0f));
    gfx::set_uniform(u_foliage_world, world);
    gfx::set_uniform(u_foliage_node, node);
    gfx::set_uniform(u_foliage_wind, type != nullptr ? type->wind : math::vec4(0.0f));
    gfx::set_uniform(u_foliage_shape, type != nullptr ? type->shape : math::vec4(0.0f, 1.0f, 1.0f, 0.0f));
    const std::array<math::vec4, 2> sway = type != nullptr ? std::array<math::vec4, 2>{type->sway, type->branches}
                                                           : std::array<math::vec4, 2>{};
    gfx::set_uniform(u_foliage_sway, sway.data(), 2);
    gfx::set_uniform(u_wind_field, &field.values[0], 4);
    gfx::set_uniform(u_foliage_thinning, type != nullptr ? type->thinning : math::vec4(0.0f));
    const std::array<math::vec4, 2> no_canopy{};
    gfx::set_uniform(u_foliage_canopy, type != nullptr ? type->canopy.data() : no_canopy.data(), 2);
}

void foliage_draw_uniforms::bind_ground(const foliage_ground_map& map, uint8_t stage) const
{
    gfx::set_uniform(u_foliage_ground, &map.rows[0], 2);
    gfx::set_texture(s_foliage_ground, stage, map.texture);
}

auto get_foliage_type_thinning(const foliage_select_type& type, const foliage_type& asset, float focal, float world_scale, float distance_scale)
    -> math::vec4
{
    const auto& lods = type.lods;
    const float radius = type.radius * world_scale;
    if(!(lods.thinning_screen_size > 0.0f) || !(radius > 0.0f) || !(focal > 0.0f) || !(distance_scale > 0.0f))
    {
        return math::vec4(0.0f);
    }
    // A plant of scale s at distance d covers focal * radius * s * distance scale / d of the view's height: its
    // progress, (1 / size - 1 / thinning size) / (1 / cull size - 1 / thinning size), is x * d / s - y.
    const float span = 1.0f / lods.cull_screen_size - 1.0f / lods.thinning_screen_size;
    const float x = 1.0f / (focal * radius * distance_scale * span);
    const float y = 1.0f / (lods.thinning_screen_size * span);
    const float blend = std::isfinite(asset.ground_blend) ? std::clamp(asset.ground_blend, 0.0f, 1.0f) : 0.0f;
    return {x, y, lods.thinning_keep, blend};
}

void apply_foliage_thinning(foliage_view_draw& draw, float focal)
{
    const float world_scale = get_foliage_world_max_scale(draw.world);
    for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
    {
        auto& type = draw.types[t];
        type.thinning = type.type ? get_foliage_type_thinning(draw.input.types[t], *type.type, focal, world_scale, draw.input.distance_scale)
                             : math::vec4(0.0f);
    }
}

auto get_foliage_type_wind(const foliage_type& type) -> math::vec4
{
    const float bend = std::isfinite(type.wind_bend) ? std::clamp(type.wind_bend, 0.0f, 2.0f) : 0.0f;
    const float flutter = std::isfinite(type.wind_flutter) ? std::clamp(type.wind_flutter, 0.0f, 1.0f) : 0.0f;
    const float reach = type.wind_distance > 0.0f && std::isfinite(type.wind_distance) ? type.wind_distance : 1.0e9f;
    return {bend, flutter, reach, 0.0f};
}

auto get_foliage_type_sway(const foliage_type& type, const math::vec4& branches, const mesh* mesh_ptr) -> math::vec4
{
    const float stiffness = std::isfinite(type.wind_stiffness) ? std::clamp(type.wind_stiffness, 0.0f, 0.95f) : 0.0f;
    // Branches that reach no farther than the trunk move nothing, and cost nothing.
    const bool can_sway = branches.w > 0.0f;
    const float branch = can_sway && std::isfinite(type.wind_branch) ? std::clamp(type.wind_branch, 0.0f, 1.0f) : 0.0f;
    return {stiffness, branch, get_foliage_type_interaction(type, mesh_ptr), 0.0f};
}

auto get_foliage_type_branches(const mesh& mesh_ref) -> math::vec4
{
    const auto& detail = mesh_ref.get_detail_bounds();
    if(!detail.is_populated())
    {
        return math::vec4(0.0f);
    }
    // A plant without separate leaf cards, or with a trunk as wide as it is tall, sways out from where it stands (the
    // mesh's origin, which the lean swings about too), smoothly.
    const auto trunk = get_foliage_impostor_trunk(mesh_ref);
    const bool has_trunk = trunk.axis.z > 0.0f;
    const math::vec2 axis = has_trunk ? math::vec2(trunk.axis.x, trunk.axis.y) : math::vec2(0.0f);
    const float radius = has_trunk ? trunk.axis.z : 0.0f;
    // As far as the box reaches along x or z from the axis: a round crown's edge, not its box's corner.
    const math::vec2 reach = math::max(math::abs(math::vec2(detail.min.x, detail.min.z) - axis),
                                       math::abs(math::vec2(detail.max.x, detail.max.z) - axis));
    const float span = std::max(reach.x, reach.y) - radius;
    return {axis.x, axis.y, radius, span > 1e-3f ? 1.0f / span : 0.0f};
}

auto get_foliage_type_base_light(const foliage_type& type) -> float
{
    if(type.use_impostor || !std::isfinite(type.base_shade))
    {
        return 0.0f;
    }
    return std::log2(1.0f - std::clamp(type.base_shade, 0.0f, FOLIAGE_MAX_BASE_SHADE));
}

auto get_foliage_type_canopy(const foliage_type& type, const math::bbox& canopy) -> std::array<math::vec4, 2>
{
    const float occlusion =
        std::isfinite(type.canopy_occlusion) ? std::clamp(type.canopy_occlusion, 0.0f, FOLIAGE_MAX_CANOPY_OCCLUSION) : 0.0f;
    if(!(occlusion > 0.0f) || !canopy.is_populated())
    {
        return {};
    }
    return {math::vec4(canopy.get_center(), std::log2(1.0f - occlusion)), math::vec4(mesh::get_canopy_inverse_radii(canopy), 0.0f)};
}

auto get_foliage_sway_margin(const foliage_type_draw& type, const foliage_wind_field& field, float reach, bool is_bent)
    -> float
{
    // Bodies turn a plant about its base, swaying as it stands, by at most FOLIAGE_INTERACTION_TURN times its
    // Interaction, and a turn keeps a vertex's distance from the base: it moves the vertex no farther than the chord of
    // that turn of the distance (foliage_wind.sh).
    const float turn_chord = is_bent ? 2.0f * std::sin(0.5f * FOLIAGE_INTERACTION_TURN * type.sway.z) : 0.0f;
    if(!field.is_blowing || !type.sways(field.values[1].z))
    {
        return turn_chord * reach;
    }
    // The strongest gust: the strength raised by the gust strength (foliage_wind.sh's wind).
    const float wind = field.values[0].z * (1.0f + field.values[1].x);
    // A flutter and a branch's push run across or along the wind and half as far along the plant's up axis, which
    // leans on a slope (foliage_wind.sh); a branch swings by its length out from the trunk, at most the span.
    const float flutter = 1.5f * 0.04f * type.wind.y * field.values[1].z;
    const float swing = type.wind.x * wind + flutter * wind;
    const float span = type.branches.w > 0.0f ? 1.0f / type.branches.w : 0.0f;
    const float branch = 1.5f * FOLIAGE_BRANCH_SWING * type.sway.y * wind * span;
    return std::min(swing, 2.0f) * reach + branch + turn_chord * (reach + branch);
}

void apply_foliage_wind(foliage_view_draw& draw, const foliage_wind_field& field)
{
    draw.wind = field;
    const float world_scale = get_foliage_world_max_scale(draw.world);
    const float plant_scale = draw.input.store != nullptr ? std::max(draw.input.store->get_max_scale(), 1.0f) : 1.0f;
    for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
    {
        auto& type = draw.types[t];
        auto& select = draw.input.types[t];
        // Every level's vertices swing, the ones coarser levels grow included (the boxes grow by the margin,
        // get_swaying_reach). Whether a plant that casts moves in its shadow goes by how far it reaches as drawn up
        // close, its offset included: small plants do, trees do not.
        const bool can_bend = type.sway.z > 0.0f;
        const bool is_bent = draw.interaction.is_active() && can_bend;
        select.sway_margin = get_foliage_sway_margin(type, field, select.get_reach(), is_bent);
        // While bodies bend the draw's plants, its cull works out the bend of each plant of a type they lay over.
        select.interaction = is_bent ? type.sway.z : 0.0f;
        const float reach = (select.radius + math::length(select.center)) * plant_scale * world_scale + select.offset_margin;
        const bool moves_in_shadow = select.casts_shadows && reach <= FOLIAGE_SHADOW_SWAY_MAX_REACH;
        const bool moves = type.has_animated_shadow || (draw.is_bending && can_bend);
        type.wind.w = !moves_in_shadow            ? FOLIAGE_SHADOW_STILL
                      : moves                     ? FOLIAGE_SHADOW_MOVES
                      : select.sway_margin > 0.0f ? FOLIAGE_SHADOW_SWAYS
                                                  : FOLIAGE_SHADOW_STILL;
    }
}

auto get_foliage_type_shape(const math::bbox& bounds) -> math::vec4
{
    // A vertex's height share runs from the mesh's lowest point to its highest, wherever its origin is; the sphere a
    // plant is measured by rises to the bounds' centre.
    const float height = std::max(bounds.max.y - bounds.min.y, 0.001f);
    return {bounds.min.y, 1.0f / height, height, bounds.get_center().y};
}

auto get_foliage_wind_field(entt::registry& registry, const math::vec3& eye, float shadow_distance) -> foliage_wind_field
{
    const auto wind = find_scene_wind(registry);
    foliage_wind_field field;
    field.values[0] = math::vec4(wind.direction.x, wind.direction.y, wind.speed / 10.0f, wind.time);
    field.values[1] = math::vec4(wind.gust_strength, 1.0f / wind.gust_size, wind.turbulence, wind.previous_time);
    field.values[2] = math::vec4(wind.gust_offset, wind.previous_gust_offset);
    field.values[3] = math::vec4(eye, 0.0f);
    field.is_blowing = wind.is_blowing();
    field.shadow_distance = std::isfinite(shadow_distance) ? std::max(shadow_distance, 0.0f) : 0.0f;
    return field;
}

void apply_foliage_interaction(foliage_view_draw& draw, const foliage_interaction* all, const math::vec3& eye)
{
    draw.interaction.clear();
    if(all != nullptr && all->is_active())
    {
        select_foliage_interaction(*all, get_foliage_world_bounds(draw.input), eye, draw.interaction);
    }
    draw.input.interaction = draw.interaction.is_active() ? &draw.interaction : nullptr;
    draw.is_bending = all != nullptr && all->is_bending;
}

void apply_foliage_shadow_interaction(foliage_view_draw& draw,
                                      const foliage_interaction* all,
                                      const math::vec3& eye,
                                      float shadow_distance)
{
    draw.interaction.clear();
    if(all != nullptr && all->is_active() && shadow_distance > 0.0f)
    {
        // The plants that move in their shadows stand within the distance and reach at most
        // FOLIAGE_SHADOW_SWAY_MAX_REACH from their base.
        const math::vec3 reach(shadow_distance + FOLIAGE_SHADOW_SWAY_MAX_REACH);
        const auto plants = get_foliage_world_bounds(draw.input);
        const math::vec3 low = math::max(plants.min, eye - reach);
        const math::vec3 high = math::min(plants.max, eye + reach);
        if(plants.is_populated() && low.x <= high.x && low.y <= high.y && low.z <= high.z)
        {
            // The stamps the view's draw picks (apply_foliage_interaction), those near the camera: a plant and its
            // shadow bend alike.
            const math::bbox shadow_area(low, high);
            select_foliage_interaction(*all, plants, eye, draw.interaction, &shadow_area);
        }
    }
    draw.input.interaction = draw.interaction.is_active() ? &draw.interaction : nullptr;
    draw.is_bending = all != nullptr && all->is_bending && shadow_distance > 0.0f;
}

void unbend_foliage_still_shadows(foliage_view_draw& draw)
{
    for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
    {
        if(draw.types[t].wind.w != FOLIAGE_SHADOW_MOVES)
        {
            draw.input.types[t].interaction = 0.0f;
        }
    }
}

void foliage_impostor_resources::create()
{
    if(u_impostor_params)
    {
        return;
    }
    uniforms_cache cache;
    cache.cache_uniform(nullptr, u_impostor_params, "u_impostor_params", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_impostor_center, "u_impostor_center", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_impostor_trunk, "u_impostor_trunk", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_foliage_canopy, "u_foliage_canopy", bgfx::UniformType::Vec4, 2);
    cache.cache_uniform(nullptr, s_impostor_color, "s_impostor_color", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_impostor_normal, "s_impostor_normal", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_impostor_subsurface, "s_impostor_subsurface", bgfx::UniformType::Sampler);
    // The quads' corners in [-1, 1], the impostor's then the trunk's (vs_foliage_impostor.eshader faces them toward the
    // eye).
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    const float corners[8][3] = {{-1.0f, -1.0f, 0.0f},
                                 {1.0f, -1.0f, 0.0f},
                                 {1.0f, 1.0f, 0.0f},
                                 {-1.0f, 1.0f, 0.0f},
                                 {-1.0f, -1.0f, 1.0f},
                                 {1.0f, -1.0f, 1.0f},
                                 {1.0f, 1.0f, 1.0f},
                                 {-1.0f, 1.0f, 1.0f}};
    const uint16_t indices[FOLIAGE_IMPOSTOR_INDICES] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    quad_vertices = std::make_shared<gfx::vertex_buffer>(bgfx::copy(corners, sizeof(corners)), layout);
    quad_indices = std::make_shared<gfx::index_buffer>(bgfx::copy(indices, sizeof(indices)));
}

auto get_foliage_impostor_trunk(const mesh& mesh_ref) -> foliage_impostor_trunk
{
    foliage_impostor_trunk trunk;
    const auto& box = mesh_ref.get_trunk_bounds();
    const auto& canopy = mesh_ref.get_canopy_bounds();
    if(!box.is_populated() || !canopy.is_populated() || !(mesh_ref.get_canopy_leaf_area() > 0.0f))
    {
        return trunk;
    }
    // Up the trunk's box: half the plant's height inside a crown that starts lower, where the atlas's mips lose its
    // sparse lower branches with the trunk, or up to a high crown.
    const float radius = box.get_extents().x;
    const float top = box.max.y;
    if(!(top > box.min.y + 2.0f * radius))
    {
        return trunk;
    }
    const math::vec3 middle = box.get_center();
    trunk.axis = math::vec4(middle.x, middle.z, radius, box.min.y);
    trunk.top = top;
    return trunk;
}

auto get_foliage_impostor_indices(const foliage_type_draw& type, bool is_shadow) -> uint32_t
{
    const bool draws_trunk = !is_shadow && type.mesh_ptr && get_foliage_impostor_trunk(*type.mesh_ptr).axis.z > 0.0f;
    return draws_trunk ? FOLIAGE_IMPOSTOR_INDICES : FOLIAGE_IMPOSTOR_QUAD_INDICES;
}

void foliage_impostor_resources::bind(const foliage_type_draw& type, bool is_shadow) const
{
    const auto& bounds = type.mesh_ptr->get_bounds();
    const auto layout = get_foliage_impostor_layout(*type.type);
    const auto trunk = get_foliage_impostor_trunk(*type.mesh_ptr);
    gfx::set_uniform(u_impostor_params,
                     math::vec4(float(layout.frames),
                                layout.upper_half ? 1.0f : 0.0f,
                                math::length(bounds.get_extents()),
                                type.is_foliage_shaded ? 1.0f : 0.0f));
    gfx::set_uniform(u_impostor_center, math::vec4(bounds.get_center(), trunk.top));
    gfx::set_uniform(u_impostor_trunk, trunk.axis);
    gfx::set_uniform(u_foliage_canopy, type.canopy.data(), 2);
    gfx::set_texture(s_impostor_color, 0, type.impostor_color);
    gfx::set_texture(s_impostor_normal, 1, type.impostor_normal);
    gfx::set_texture(s_impostor_subsurface, 2, type.impostor_subsurface);
    bgfx::setVertexBuffer(0, quad_vertices->native_handle());
    bgfx::setIndexBuffer(quad_indices->native_handle(), 0, get_foliage_impostor_indices(type, is_shadow));
}

void for_each_foliage_submesh(const foliage_type_draw& type,
                              uint32_t lod,
                              const std::function<void(const material&, const void* submesh, uint32_t submesh_index, const math::mat4& node)>& draw)
{
    if(!type.mesh_ptr)
    {
        return;
    }
    const auto& mesh_ref = *type.mesh_ptr;
    const math::mat4 identity(1.0f);
    for(uint32_t slot = 0; slot < uint32_t(type.materials.size()); ++slot)
    {
        const auto& mat = type.materials[slot];
        if(!mat)
        {
            continue;
        }
        for(const size_t index : mesh_ref.get_non_skinned_submeshes_indices(slot, lod))
        {
            const auto* submesh = mesh_ref.get_submesh(uint32_t(index), lod);
            if(submesh == nullptr)
            {
                continue;
            }
            const math::mat4* node = &identity;
            if(type.node_transforms != nullptr && lod < type.node_transforms->size() && index < (*type.node_transforms)[lod].size())
            {
                node = &(*type.node_transforms)[lod][index];
            }
            draw(*mat, submesh, uint32_t(index), *node);
        }
    }
}

namespace
{
/// Says once that a frame's instance buffers held no room for all of a selection's plants.
void report_dropped_foliage(uint32_t wanted, uint32_t room)
{
    static bool is_reported = false;
    if(!is_reported)
    {
        is_reported = true;
        APPLOG_WARNING("A frame had room for {} of {} plants: the rest were left out. Lower the Foliage components' "
                       "Density Scale or Distance Scale, or raise the frame's transient memory.",
                       room,
                       wanted);
    }
}
} // namespace

auto alloc_foliage_instances(const foliage_selection& selection, bgfx::InstanceDataBuffer& instances) -> uint32_t
{
    instances = {};
    const auto wanted = uint32_t(selection.records.size());
    if(wanted == 0)
    {
        return 0;
    }
    const uint16_t stride = uint16_t(sizeof(foliage_gpu_record));
    const uint32_t room = std::min(bgfx::getAvailInstanceDataBuffer(wanted, stride), wanted);
    if(room < wanted)
    {
        report_dropped_foliage(wanted, room);
    }
    if(room == 0)
    {
        return 0;
    }
    bgfx::allocInstanceDataBuffer(&instances, room, stride);
    if(instances.data == nullptr || instances.num == 0)
    {
        instances = {};
        return 0;
    }
    const uint32_t copied = std::min(room, instances.num);
    std::memcpy(instances.data, selection.records.data(), size_t(copied) * sizeof(foliage_gpu_record));
    return copied;
}

auto submit_foliage_buckets(const foliage_view_draw& draw,
                            const foliage_draw_uniforms& uniforms,
                            const bgfx::InstanceDataBuffer& instances,
                            int face,
                            const foliage_bucket_submit& how,
                            uint32_t* draw_count) -> uint32_t
{
    if(draw.gpu == nullptr || !draw.gpu->is_ready() || instances.data == nullptr)
    {
        return 0;
    }
    uint32_t drawn = 0;
    const uint32_t base = draw.gpu->get_instance_base();
    for(const auto& bucket : draw.selection.buckets)
    {
        // A frame with too little room holds a prefix of the records: buckets past it are cut to it.
        if((face >= 0 && bucket.face != uint8_t(face)) || bucket.type >= draw.types.size() || bucket.first >= instances.num)
        {
            continue;
        }
        const uint32_t count = std::min(bucket.count, instances.num - bucket.first);
        const auto& type = draw.types[bucket.type];
        if(!type.mesh_ptr || (how.accepts && !how.accepts(type)) || bucket.lod > how.max_lod)
        {
            continue;
        }
        if(type.is_impostor_lod(bucket.lod))
        {
            if(how.impostor == nullptr || !how.submit_impostor || how.band == foliage_shadow_band::swaying)
            {
                continue;
            }
            // The impostor is the plant's whole mesh: no submesh node, and it stands still.
            uniforms.submit(base, draw.world, math::mat4(1.0f), nullptr, draw.wind, how.band);
            draw.gpu->get_buffer().bind(FOLIAGE_STORE_STAGE);
            how.impostor->bind(type, how.is_shadow);
            bgfx::setInstanceDataBuffer(&instances, bucket.first, count);
            if(how.submit_impostor(type, bucket.lod == type.far_impostor_lod, nullptr))
            {
                drawn += count;
                if(draw_count != nullptr)
                {
                    ++(*draw_count);
                }
            }
            else
            {
                bgfx::discard();
            }
            continue;
        }
        auto& mesh_ref = *type.mesh_ptr;
        for_each_foliage_submesh(type,
                                 bucket.lod,
                                 [&](const material& mat, const void* submesh, uint32_t /*submesh_index*/, const math::mat4& node)
                                 {
                                     uniforms.submit(base, draw.world, node, &type, draw.wind, how.band);
                                     draw.gpu->get_buffer().bind(FOLIAGE_STORE_STAGE);
                                     mesh_ref.bind_render_buffers_for_submesh(static_cast<const mesh::submesh*>(submesh), bucket.lod);
                                     bgfx::setInstanceDataBuffer(&instances, bucket.first, count);
                                     if(how.submit(mat, nullptr))
                                     {
                                         drawn += count;
                                         if(draw_count != nullptr)
                                         {
                                             ++(*draw_count);
                                         }
                                     }
                                     else
                                     {
                                         bgfx::discard();
                                     }
                                 });
    }
    return drawn;
}

void make_foliage_gpu_draws(foliage_view_draw& draw, bool is_shadow)
{
    auto& cull = draw.gpu_cull;
    cull.draws.clear();
    cull.table.clear();
    const auto type_count = uint32_t(draw.types.size());
    for(uint32_t key = 0; key < uint32_t(cull.plan.runs.size()) && type_count > 0; ++key)
    {
        const auto run = cull.plan.get_run(key);
        const auto parts = split_foliage_run_key(key, type_count);
        const auto& type = draw.types[parts.type];
        if(run.size == 0 || !type.mesh_ptr)
        {
            continue;
        }
        foliage_gpu_draw entry;
        entry.type = uint16_t(parts.type);
        entry.lod = uint8_t(parts.lod);
        entry.face = uint8_t(parts.face);
        entry.run = run;
        if(type.is_impostor_lod(entry.lod))
        {
            // The impostor's quads, of a static index buffer of their own.
            cull.draws.push_back(entry);
            cull.table.push_back({key, get_foliage_impostor_indices(type, is_shadow), 0u, 0u});
            continue;
        }
        for_each_foliage_submesh(type,
                                 entry.lod,
                                 [&](const material& mat, const void* submesh, uint32_t /*submesh_index*/, const math::mat4& node)
                                 {
                                     const auto* part = static_cast<const mesh::submesh*>(submesh);
                                     // A surface of the translucency pass is not drawn as a plant.
                                     const bool is_drawn = is_material_drawn_in(mat, model_material_pass::deferred, nullptr);
                                     if(!is_drawn || part->face_start < 0 || part->face_count == 0)
                                     {
                                         return;
                                     }
                                     auto submesh_draw = entry;
                                     submesh_draw.submesh = submesh;
                                     submesh_draw.mat = &mat;
                                     submesh_draw.node = node;
                                     cull.draws.push_back(submesh_draw);
                                     cull.table.push_back({key, part->face_count * 3u, uint32_t(part->face_start) * 3u, 0u});
                                 });
    }
}

void submit_foliage_draw(bgfx::ViewId view, bgfx::ProgramHandle program, const foliage_indirect_call* call)
{
    if(call == nullptr)
    {
        bgfx::submit(view, program, 0, BGFX_DISCARD_ALL);
        return;
    }
    if(call->revealed_view == UINT16_MAX)
    {
        gfx::submit_indirect(view, program, call->args, call->draw, 1, 0, BGFX_DISCARD_ALL);
        return;
    }
    // The twin keeps this draw's bindings, state and uniform range (bgfx keeps them for the next submit until a discard
    // of its state), which are what costs to set up: only its instances and its argument differ. The uniforms set once
    // for the first draw's view (camera position, clip planes) hold in the twin's too: the views between set none.
    gfx::submit_indirect(view, program, call->args, call->draw, 1, 0, BGFX_DISCARD_NONE);
    bgfx::setInstanceDataBuffer(call->records, call->revealed_first, call->run.size);
    gfx::submit_indirect(call->revealed_view, program, call->args, call->revealed_draw, 1, 0, BGFX_DISCARD_ALL);
}

auto submit_foliage_gpu_draws(const foliage_view_draw& draw,
                              const foliage_draw_uniforms& uniforms,
                              int face,
                              const foliage_bucket_submit& how,
                              bgfx::ViewId revealed_view) -> uint32_t
{
    const auto* buffers = draw.gpu_cull.buffers;
    if(draw.gpu == nullptr || !draw.gpu->is_ready() || buffers == nullptr)
    {
        return 0;
    }
    const auto& layout = buffers->layout;
    const bool has_twins = layout.has_occlusion && revealed_view != UINT16_MAX;
    uint32_t submitted = 0;
    const uint32_t base = draw.gpu->get_instance_base();
    const auto& draws = draw.gpu_cull.draws;
    for(uint32_t index = 0; index < uint32_t(draws.size()); ++index)
    {
        const auto& entry = draws[index];
        if((face >= 0 && entry.face != uint8_t(face)) || entry.type >= draw.types.size())
        {
            continue;
        }
        const auto& type = draw.types[entry.type];
        const bool is_impostor = entry.submesh == nullptr;
        const bool skips_impostor = how.impostor == nullptr || !how.submit_impostor || how.band == foliage_shadow_band::swaying;
        if(!type.mesh_ptr || (how.accepts && !how.accepts(type)) || entry.lod > how.max_lod || (is_impostor && skips_impostor) ||
           (!is_impostor && entry.mat == nullptr))
        {
            continue;
        }
        foliage_indirect_call call;
        call.records = buffers->records;
        call.args = buffers->args;
        call.run = entry.run;
        call.draw = index;
        if(has_twins)
        {
            // The second pass's records and arguments lie after the first's.
            call.revealed_view = revealed_view;
            call.revealed_first = layout.get_revealed_record_base() + entry.run.first;
            call.revealed_draw = layout.get_revealed_draw_base() + index;
        }
        uniforms.submit(base, draw.world, entry.node, is_impostor ? nullptr : &type, draw.wind, how.band);
        draw.gpu->get_buffer().bind(FOLIAGE_STORE_STAGE);
        if(is_impostor)
        {
            how.impostor->bind(type, how.is_shadow);
        }
        else
        {
            type.mesh_ptr->bind_render_buffers_for_submesh(static_cast<const mesh::submesh*>(entry.submesh), entry.lod);
        }
        bgfx::setInstanceDataBuffer(call.records, call.run.first, call.run.size);
        const bool is_submitted =
            is_impostor ? how.submit_impostor(type, entry.lod == type.far_impostor_lod, &call) : how.submit(*entry.mat, &call);
        if(is_submitted)
        {
            submitted += has_twins ? 2 : 1;
        }
        else
        {
            bgfx::discard();
        }
    }
    return submitted;
}

/// Calls @p visit(world box, offset margin) for each cell of @p input that holds plants: the box of its plants with
/// their reach (not their swing), and how far a World Position Offset of its types moves a vertex in the world.
template<typename Visit>
void visit_foliage_cell_world_bounds(const foliage_select_input& input, const Visit& visit)
{
    if(input.store == nullptr || input.cells == nullptr || input.cells->size() != input.store->get_cells().size())
    {
        return;
    }
    const auto& cells = input.store->get_cells();
    for(size_t c = 0; c < cells.size(); ++c)
    {
        const auto& cell = cells[c];
        if(cell.instances.empty())
        {
            continue;
        }
        float reach = 0.0f;
        float offset = 0.0f;
        for(const auto& entry : (*input.cells)[c].types)
        {
            if(entry.type < input.types.size())
            {
                const auto& type = input.types[entry.type];
                reach = std::max(reach, type.get_reach() * entry.max_scale * type.lods.get_max_thinning_widening());
                offset = std::max(offset, type.offset_margin);
            }
        }
        const math::vec3 low = cell.box_min - math::vec3(reach);
        const math::vec3 high = cell.box_min + cell.box_size + math::vec3(reach);
        math::bbox box;
        for(int corner = 0; corner < 8; ++corner)
        {
            const math::vec3 local((corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y, (corner & 4) ? high.z : low.z);
            box.add_point(math::vec3(input.world * math::vec4(local, 1.0f)));
        }
        visit(box, offset);
    }
}

auto get_foliage_world_bounds(const foliage_select_input& input) -> math::bbox
{
    math::bbox bounds;
    float offset = 0.0f;
    visit_foliage_cell_world_bounds(input,
                                    [&](const math::bbox& box, float cell_offset)
                                    {
                                        bounds.add_point(box.min);
                                        bounds.add_point(box.max);
                                        offset = std::max(offset, cell_offset);
                                    });
    // A World Position Offset moves the vertices in metres, in the world.
    if(bounds.is_populated())
    {
        bounds.min -= math::vec3(offset);
        bounds.max += math::vec3(offset);
    }
    return bounds;
}

void append_foliage_cell_world_bounds(const foliage_select_input& input,
                                      const math::frustum* frustum,
                                      std::vector<math::bbox>& boxes)
{
    visit_foliage_cell_world_bounds(input,
                                    [&](math::bbox box, float offset)
                                    {
                                        box.min -= math::vec3(offset);
                                        box.max += math::vec3(offset);
                                        if(frustum == nullptr || frustum->test_aabb(box))
                                        {
                                            boxes.push_back(box);
                                        }
                                    });
}

} // namespace unravel
