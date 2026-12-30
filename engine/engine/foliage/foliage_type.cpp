#include "foliage_type.h"

#include <engine/rendering/lod_screen_sizes.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>
#include <hpp/uuid.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace unravel
{

namespace
{
/// The coarsest level whose screen size still holds @p screen_size, as the models choose (no hysteresis): level 0 for a
/// size above every limit.
auto foliage_find_base_lod(const std::vector<float>& sizes, float screen_size) -> int
{
    for(int lod = int(sizes.size()) - 1; lod >= 0; --lod)
    {
        if(sizes[size_t(lod)] >= screen_size)
        {
            return lod;
        }
    }
    return 0;
}
} // namespace

auto get_foliage_sink(float sink,
                      float base_radius,
                      float scale,
                      const math::vec3& ground,
                      const math::vec3& up,
                      const math::vec3& normal,
                      const foliage_ground_sampler& height_at) -> hpp::optional<float>
{
    static const float min_cosine = std::cos(math::radians(FOLIAGE_MAX_FIT_ANGLE));
    static const float max_tangent = std::tan(math::radians(FOLIAGE_MAX_FIT_ANGLE));
    const float size = std::isfinite(scale) ? scale : 1.0f;
    const float radius = std::isfinite(base_radius) ? std::max(base_radius, 0.0f) * size : 0.0f;
    const float depth = std::isfinite(sink) ? sink * size : 0.0f;
    // The base is a disc square to the up axis: across it a plane falls by the tangent of the angle between the axis
    // and the normal, measured along the axis.
    const float cosine = std::clamp(math::dot(up, normal), min_cosine, 1.0f);
    const float most = radius * max_tangent;
    const float slope_fall = std::min(radius * std::sqrt(std::max(1.0f - cosine * cosine, 0.0f)) / cosine, most);
    float fall = slope_fall;
    // How far the ground under the rim falls below the slope, read so far.
    float extra = 0.0f;
    if(radius > 0.0f && height_at)
    {
        // Ground that curves away under the base (a ridge, a knoll's shoulder) falls further: read it under the rim
        // of the base sunk so far. Sinking along a leaning axis also moves the rim downhill, over lower ground still,
        // so the base settles in rounds.
        const math::vec3 axis = math::normalize(up);
        const math::vec3 across = std::abs(axis.y) < 0.99f ? math::vec3(0.0f, 1.0f, 0.0f) : math::vec3(1.0f, 0.0f, 0.0f);
        const math::vec3 first = math::normalize(math::cross(axis, across));
        const math::vec3 second = math::cross(axis, first);
        const math::vec3 downhill = normal - axis * math::dot(normal, axis);
        const bool has_downhill = math::length2(downhill) > 1e-8f;
        const float rise = std::max(axis.y, min_cosine);
        bool settled = false;
        for(uint32_t round = 0; round < FOLIAGE_BASE_FIT_ROUNDS && !settled; ++round)
        {
            const math::vec3 base = ground - axis * fall;
            float above = 0.0f;
            const auto read_rim = [&](const math::vec3& direction)
            {
                const math::vec3 rim = base + direction * radius;
                const auto height = height_at(math::vec2(rim.x, rim.z));
                if(height && std::isfinite(*height))
                {
                    above = std::max(above, (rim.y - *height) / rise);
                }
            };
            // Straight downhill first, where the ground falls furthest, then evenly round the rim.
            if(has_downhill)
            {
                read_rim(math::normalize(downhill));
            }
            for(uint32_t sample = 0; sample < FOLIAGE_BASE_RIM_SAMPLES; ++sample)
            {
                const float angle = float(sample) * math::two_pi<float>() / float(FOLIAGE_BASE_RIM_SAMPLES);
                read_rim(first * std::cos(angle) + second * std::sin(angle));
            }
            extra += above;
            if(extra > FOLIAGE_MAX_BASE_UNEVENNESS * radius)
            {
                return hpp::nullopt;
            }
            fall = std::min(slope_fall + extra, most);
            settled = above <= FOLIAGE_BASE_FIT_TOLERANCE * radius || fall >= most;
        }
        // A base still above the ground after the last round does not settle there.
        if(!settled)
        {
            return hpp::nullopt;
        }
    }
    return depth + fall;
}

void foliage_lod_table::prepare(const foliage_type& type, uint32_t lod_count, bool with_impostor, const lod_unseen_sizes& unseen_sizes)
{
    // The impostor takes the last level a draw can name, and its far form the one after it where one is left.
    lod_count = std::clamp(lod_count, 1u, with_impostor ? FOLIAGE_MAX_LODS - 1u : FOLIAGE_MAX_LODS);
    screen_sizes = resolve_lod_screen_sizes(type.lod_screen_sizes, unseen_sizes, lod_count);
    cull_screen_size = std::isfinite(type.cull_screen_size) ? std::clamp(type.cull_screen_size, 0.0f, 1.0f) : 0.01f;
    fade_width = std::isfinite(type.fade_width) ? std::clamp(type.fade_width, 0.0f, 1.0f) : 0.0f;
    // Thinning runs down to the cull size, so it needs one. It is for ground cover: a type drawing an impostor far away
    // does not thin, as its impostor would neither widen nor take on the ground.
    const float thinning = std::isfinite(type.thinning_screen_size) ? type.thinning_screen_size : 0.0f;
    const bool thins = cull_screen_size > 0.0f && thinning > cull_screen_size && !type.use_impostor;
    thinning_screen_size = thins ? thinning : 0.0f;
    thinning_keep = thins && std::isfinite(type.thinning_keep) ? std::clamp(type.thinning_keep, FOLIAGE_MIN_THINNING_KEEP, 1.0f) : 1.0f;
    if(with_impostor)
    {
        // The impostor takes over below its own screen size: the finer levels that would draw only below it are left
        // out, so a mesh of many levels never draws its coarsest ones where the impostor already stands.
        const float size = std::isfinite(type.impostor_screen_size) ? std::max(type.impostor_screen_size, 0.0f) : 0.0f;
        uint32_t kept = 1;
        while(kept < lod_count && screen_sizes[kept] > size)
        {
            ++kept;
        }
        screen_sizes.resize(kept);
        lod_count = kept;
        impostor_lod = uint8_t(lod_count);
        screen_sizes.push_back(std::min(size, screen_sizes.back()));
        ++lod_count;
        // Its far form takes over below the Far Impostor Screen Size, while that is above the cull size.
        const float far_size = std::isfinite(type.far_impostor_screen_size) ? type.far_impostor_screen_size : 0.0f;
        if(far_size > cull_screen_size && far_size < screen_sizes.back() && lod_count < FOLIAGE_MAX_LODS)
        {
            far_impostor_lod = uint8_t(lod_count);
            screen_sizes.push_back(far_size);
            ++lod_count;
        }
        else
        {
            far_impostor_lod = uint8_t(lod_count);
        }
    }
    else
    {
        impostor_lod = uint8_t(lod_count);
        far_impostor_lod = uint8_t(lod_count);
    }
    this->lod_count = uint8_t(lod_count);
}

auto get_foliage_impostor_source(const foliage_type& type, const math::bbox& mesh_bounds, float mesh_canopy_normals) -> uint64_t
{
    uint64_t hash = XXH3_64bits("foliage_impostor", 16);
    const auto mix_bytes = [&hash](const void* data, size_t size)
    {
        hash = XXH3_64bits_withSeed(data, size, hash);
    };
    const auto mix_uid = [&mix_bytes](const hpp::uuid& uid)
    {
        const auto bytes = uid.as_array();
        mix_bytes(bytes.data(), bytes.size());
    };
    mix_uid(type.mesh_asset.uid());
    for(const auto& mat : type.materials)
    {
        mix_uid(mat.uid());
    }
    // The bounds to a tenth of a millimetre, so a reimport that moves or resizes the mesh asks for a new bake.
    const math::vec3 center = mesh_bounds.get_center();
    const math::vec3 extents = mesh_bounds.get_extents();
    const std::array<int32_t, 9> settings = {int32_t(type.impostor_frames),
                                             type.impostor_upper_half ? 1 : 0,
                                             int32_t(type.impostor_frame_size),
                                             int32_t(std::lround(center.x * 1e4f)),
                                             int32_t(std::lround(center.y * 1e4f)),
                                             int32_t(std::lround(center.z * 1e4f)),
                                             int32_t(std::lround(extents.x * 1e4f)),
                                             int32_t(std::lround(extents.y * 1e4f)),
                                             int32_t(std::lround(extents.z * 1e4f))};
    mix_bytes(settings.data(), sizeof(settings));
    // A mesh whose normals were not bent adds nothing: its fingerprint is that of its uid, materials, frames and bounds.
    if(mesh_canopy_normals > 0.0f)
    {
        const int32_t canopy_normals = int32_t(std::lround(mesh_canopy_normals * 1e4f));
        mix_bytes(&canopy_normals, sizeof(canopy_normals));
    }
    return hash;
}

auto has_current_foliage_impostor(const foliage_type& type, const math::bbox& mesh_bounds, float mesh_canopy_normals) -> bool
{
    return type.use_impostor && type.impostor_color && type.impostor_normal && type.impostor_subsurface &&
           type.impostor_source == get_foliage_impostor_source(type, mesh_bounds, mesh_canopy_normals);
}

auto has_foliage_far_impostor(const foliage_type& type, uint32_t mesh_lod_count) -> bool
{
    if(!type.use_impostor)
    {
        return false;
    }
    foliage_lod_table lods;
    lods.prepare(type, mesh_lod_count, true);
    return lods.far_impostor_lod < lods.lod_count;
}

auto get_foliage_slot_material(const foliage_type& type, const std::vector<asset_handle<material>>& imported, size_t slot)
    -> const asset_handle<material>&
{
    if(slot < type.materials.size() && type.materials[slot])
    {
        return type.materials[slot];
    }
    if(slot < imported.size() && imported[slot])
    {
        return imported[slot];
    }
    return model::default_material();
}

auto get_foliage_lod_unseen_sizes(const foliage_type& type,
                                  const mesh& mesh_ref,
                                  const std::vector<asset_handle<material>>& imported) -> lod_unseen_sizes
{
    const bool bends = type.wind_bend > 0.0f || type.wind_flutter > 0.0f || type.wind_branch > 0.0f ||
                       get_foliage_type_interaction(type, &mesh_ref) > 0.0f;
    const auto has_vertex_offsets = [&]()
    {
        bool is_moved = false;
        for(size_t slot = 0; slot < mesh_ref.get_data_groups_count() && !is_moved; ++slot)
        {
            const auto drawn = get_foliage_slot_material(type, imported, slot).try_get();
            const auto* graph = drawn ? drawn->safe_cast<graph_material>() : nullptr;
            is_moved = graph != nullptr && graph->uses_world_position_offset();
        }
        return is_moved;
    };
    const bool is_still = !bends && !(graph_material::has_vertex_offsets() && has_vertex_offsets());
    return is_still ? mesh_ref.get_lod_unseen_sizes() : lod_unseen_sizes{};
}

auto get_foliage_impostor_layout(const foliage_type& type) -> foliage_impostor_layout
{
    foliage_impostor_layout layout;
    layout.frames = std::clamp(type.impostor_frames, 2u, FOLIAGE_MAX_IMPOSTOR_FRAMES);
    layout.upper_half = type.impostor_upper_half;
    return layout;
}

auto foliage_lod_table::choose(float screen_size, float presence) const -> foliage_lod_choice
{
    foliage_lod_choice choice;
    if(!(screen_size >= cull_screen_size) || screen_sizes.empty() || !(presence > 0.0f))
    {
        return choice;
    }
    // Dithered out over fade_width above the cull size: 1 at its top, 0 at the cull size; and as thinning leaves the
    // plant out.
    const float cull_band = cull_screen_size * fade_width;
    const float fade = cull_band > 0.0f ? std::min((screen_size - cull_screen_size) / cull_band, 1.0f) : 1.0f;
    const float dither = std::min(fade, presence);
    const int base = foliage_find_base_lod(screen_sizes, screen_size);
    if(dither < 1.0f)
    {
        choice.draws[0] = {uint8_t(base), std::max(dither, FOLIAGE_MIN_FADE)};
        choice.count = 1;
        return choice;
    }
    // The boundary between levels j - 1 and j lies at screen_sizes[j]; within half the fade width either side of it the
    // finer level dithers into the coarser one.
    const float half_width = fade_width * 0.5f;
    for(int j = std::max(base, 1); j <= std::min(base + 1, int(screen_sizes.size()) - 1); ++j)
    {
        const float boundary = screen_sizes[size_t(j)];
        const float low = boundary * (1.0f - half_width);
        const float high = boundary * (1.0f + half_width);
        if(high > low && screen_size > low && screen_size < high)
        {
            const float finer = (screen_size - low) / (high - low);
            choice.draws[0] = {uint8_t(j - 1), std::max(finer, FOLIAGE_MIN_FADE)};
            choice.draws[1] = {uint8_t(j), -std::max(1.0f - finer, FOLIAGE_MIN_FADE)};
            choice.count = 2;
            return choice;
        }
    }
    choice.draws[0] = {uint8_t(base), 0.0f};
    choice.count = 1;
    return choice;
}

auto foliage_lod_table::find_base_lod(float screen_size) const -> int
{
    return foliage_find_base_lod(screen_sizes, screen_size);
}

auto foliage_lod_table::get_thinning_progress(float screen_size) const -> float
{
    if(!(thinning_screen_size > 0.0f) || !(screen_size < thinning_screen_size))
    {
        return 0.0f;
    }
    if(!(screen_size > cull_screen_size))
    {
        return 1.0f;
    }
    // A screen size falls as one over the distance: 1 / size runs from 1 / thinning size to 1 / cull size.
    return (thinning_screen_size - screen_size) * cull_screen_size / (screen_size * (thinning_screen_size - cull_screen_size));
}

auto foliage_lod_table::get_thinning_share(float screen_size) const -> float
{
    return 1.0f + (thinning_keep - 1.0f) * get_thinning_progress(screen_size);
}

auto foliage_lod_table::choose_single(float screen_size) const -> int
{
    if(!(screen_size >= cull_screen_size * (1.0f + fade_width * 0.5f)) || screen_sizes.empty())
    {
        return -1;
    }
    return foliage_find_base_lod(screen_sizes, screen_size);
}

auto get_foliage_plant_measures(const foliage_type& type, const mesh& mesh_ref) -> foliage_plant_measures
{
    foliage_plant_measures measures;
    measures.detail = mesh_ref.get_detail_bounds();
    measures.trunk = mesh_ref.get_trunk_bounds();
    measures.has_hull = mesh_ref.get_hull_points().size() >= 4;
    measures.leaf_area = mesh_ref.get_canopy_leaf_area();
    // The materials only tell what the Wind Bend and the leaf cards leave open: the slots the mesh draws.
    if(type.wind_bend > 0.0f || measures.leaf_area > 0.0f)
    {
        return measures;
    }
    const auto imported = mesh_ref.get_imported_materials();
    for(size_t slot = 0; slot < mesh_ref.get_data_groups_count() && !measures.has_foliage_material; ++slot)
    {
        const auto& handle = get_foliage_slot_material(type, imported, slot);
        const auto drawn = handle ? handle.try_get() : nullptr;
        const auto* graph = drawn ? drawn->safe_cast<graph_material>() : nullptr;
        measures.are_materials_loaded = measures.are_materials_loaded && (!handle || drawn != nullptr);
        measures.has_foliage_material =
            graph != nullptr && graph->get_shading_model() == material_shading_model::foliage;
    }
    return measures;
}

auto get_foliage_type_height(const foliage_type& type, const math::bbox& detail) -> float
{
    if(!detail.is_populated())
    {
        return 0.0f;
    }
    const float scale = 0.5f * (type.scale_range.x + type.scale_range.y);
    const float height = (detail.max.y - detail.min.y) * scale;
    return std::isfinite(height) ? std::max(height, 0.0f) : 0.0f;
}

auto has_foliage_narrow_trunk(const foliage_plant_measures& measures) -> bool
{
    if(!measures.trunk.is_populated() || !measures.detail.is_populated())
    {
        return false;
    }
    const auto& trunk = measures.trunk;
    const auto& detail = measures.detail;
    const float trunk_width = std::max(trunk.max.x - trunk.min.x, trunk.max.z - trunk.min.z);
    const float width = std::max(detail.max.x - detail.min.x, detail.max.z - detail.min.z);
    return trunk_width <= FOLIAGE_AUTO_TRUNK_SHARE * width;
}

auto is_foliage_type_plant(const foliage_type& type, const foliage_plant_measures& measures) -> bool
{
    return type.wind_bend > 0.0f || measures.leaf_area > 0.0f || measures.has_foliage_material;
}

auto get_foliage_type_interaction(const foliage_type& type, const mesh* mesh_ptr) -> float
{
    if(type.interaction_mode == foliage_interaction_mode::custom)
    {
        return std::isfinite(type.interaction_amount) ? std::clamp(type.interaction_amount, 0.0f, 1.0f) : 0.0f;
    }
    // Only a plant that leans in the wind lays over, by its height alone: its Wind Stiffness holds its stem upright as
    // the turn's own share (foliage_wind.sh). A mesh that failed to load measures nothing: it is no low plant.
    if(mesh_ptr == nullptr || !mesh_ptr->get_detail_bounds().is_populated() || !(type.wind_bend > 0.0f))
    {
        return 0.0f;
    }
    const float span = FOLIAGE_AUTO_TREE_HEIGHT - FOLIAGE_AUTO_FULL_BEND_HEIGHT;
    const float lower =
        (FOLIAGE_AUTO_TREE_HEIGHT - get_foliage_type_height(type, mesh_ptr->get_detail_bounds())) / span;
    return std::clamp(lower, 0.0f, 1.0f);
}

auto get_foliage_type_collision(const foliage_type& type, const foliage_plant_measures& measures) -> foliage_collision
{
    if(type.collision != foliage_collision::automatic)
    {
        return type.collision;
    }
    if(!measures.detail.is_populated())
    {
        return foliage_collision::none;
    }
    const float height = get_foliage_type_height(type, measures.detail);
    if(is_foliage_type_plant(type, measures))
    {
        const bool is_tree = height >= FOLIAGE_AUTO_TREE_HEIGHT && measures.trunk.is_populated();
        return is_tree ? foliage_collision::trunk : foliage_collision::none;
    }
    // A material still loading may make it a plant: it collides by its shape once that is known.
    if(!measures.are_materials_loaded)
    {
        return foliage_collision::none;
    }
    // A tree whose leaves are part of its mesh stands as tall on a narrow trunk: a hull would wall in its crown.
    if(height >= FOLIAGE_AUTO_TREE_HEIGHT && has_foliage_narrow_trunk(measures))
    {
        return foliage_collision::trunk;
    }
    return height >= FOLIAGE_AUTO_SOLID_HEIGHT && measures.has_hull ? foliage_collision::convex
                                                                    : foliage_collision::none;
}

auto get_foliage_type_collision(const foliage_type& type, const mesh* mesh_ptr) -> foliage_collision
{
    if(type.collision != foliage_collision::automatic)
    {
        return type.collision;
    }
    return mesh_ptr != nullptr ? get_foliage_type_collision(type, get_foliage_plant_measures(type, *mesh_ptr))
                               : foliage_collision::none;
}

} // namespace unravel
