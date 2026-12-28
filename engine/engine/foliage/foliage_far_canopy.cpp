#include "foliage_far_canopy.h"

#include <engine/assets/asset_manager.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_query.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/rendering/render_feature_support.h>

#include <graphics/graphics.h>
#include <graphics/render_pass.h>

#include <base/hash.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace unravel
{

namespace
{
/// The stages cs_foliage_far_canopy.eshader binds at: the splat's, then the resolve's.
constexpr uint8_t FAR_CANOPY_SPLAT_STORE_STAGE = 0;
constexpr uint8_t FAR_CANOPY_SPLAT_CHUNKS_STAGE = 1;
constexpr uint8_t FAR_CANOPY_SPLAT_TYPES_STAGE = 2;
constexpr uint8_t FAR_CANOPY_SPLAT_SUMS_STAGE = 3;
constexpr uint8_t FAR_CANOPY_SPLAT_HIDDEN_STAGE = 4;
constexpr uint8_t FAR_CANOPY_RESOLVE_SUMS_STAGE = 0;
constexpr uint8_t FAR_CANOPY_RESOLVE_COLOR_STAGE = 1;
constexpr uint8_t FAR_CANOPY_RESOLVE_PARAMS_STAGE = 2;
/// Threads a group of the resolve along x and y.
constexpr uint32_t FAR_CANOPY_RESOLVE_GROUP = 16;

using far_canopy_type_row = std::array<float, FOLIAGE_FAR_CANOPY_TYPE_UINTS>;

/// The map's edge in metres.
constexpr float FAR_CANOPY_EXTENT = float(FOLIAGE_FAR_CANOPY_SIZE) * FOLIAGE_FAR_CANOPY_TEXEL;

/// The row cs_foliage_far_canopy.eshader reads of @p type.
auto make_far_canopy_type_row(const foliage_far_canopy_type& type) -> far_canopy_type_row
{
    return {type.colour.r, type.colour.g, type.colour.b, type.crown_radius, type.crown_top, type.reach, type.max_distance, type.fade_width};
}

/// What @p source brings to a plan: its types' reaches (their crowns' radius; 0 for a type left out) and the hash of
/// their rows, its distance scale and its world's scale.
auto make_far_canopy_area_types(const foliage_far_canopy_source& source) -> foliage_area_types
{
    foliage_area_types types;
    types.reaches.reserve(source.types.size());
    std::size_t hash = 0;
    utils::hash_combine(hash, source.distance_scale);
    for(const auto& type : source.types)
    {
        types.reaches.push_back(type.crown_radius);
        for(const float value : make_far_canopy_type_row(type))
        {
            utils::hash_combine(hash, value);
        }
    }
    types.hash = uint64_t(hash);
    return types;
}

/// How a component's world @p world scales its plants: x across (a crown's width, the mean of its x and z axes), y up
/// (a crown's top), z its largest axis, by which the culling measures a plant (get_foliage_world_max_scale).
auto get_far_canopy_world_scales(const math::mat4& world) -> math::vec3
{
    const math::mat3 axes(world);
    const float across = std::sqrt(math::length(axes[0]) * math::length(axes[2]));
    return math::vec3(across, math::length(axes[1]), get_foliage_world_max_scale(world));
}

/// The world box of the local box @p min to @p max under @p world.
auto transform_far_canopy_box(const math::mat4& world, const math::vec3& min, const math::vec3& max) -> math::bbox
{
    const math::vec3 centre = math::vec3(world * math::vec4(0.5f * (min + max), 1.0f));
    const math::mat3 axes(world);
    const math::mat3 spread(math::abs(axes[0]), math::abs(axes[1]), math::abs(axes[2]));
    const math::vec3 extent = spread * (0.5f * (max - min));
    return math::bbox(centre - extent, centre + extent);
}

/// The cover's cells @p cover's world box @p bounds overlaps, as first and last cell along x and z; empty when none.
auto get_far_canopy_cover_cells(const foliage_far_canopy_cover& cover, const math::bbox& bounds) -> math::ivec4
{
    const float cell = cover.size / float(FOLIAGE_FAR_CANOPY_COVER);
    const auto last = int(FOLIAGE_FAR_CANOPY_COVER) - 1;
    const auto first_x = int(std::floor((bounds.min.x - cover.corner.x) / cell));
    const auto first_z = int(std::floor((bounds.min.z - cover.corner.y) / cell));
    const auto last_x = int(std::floor((bounds.max.x - cover.corner.x) / cell));
    const auto last_z = int(std::floor((bounds.max.z - cover.corner.y) / cell));
    return math::ivec4(std::max(first_x, 0), std::max(first_z, 0), std::min(last_x, last), std::min(last_z, last));
}

} // namespace

auto make_foliage_far_canopy_type(const foliage_type& type, const foliage_select_type& select, const math::bbox& crown)
    -> foliage_far_canopy_type
{
    const bool joins = type.use_impostor && type.far_canopy && type.impostor_far_colour.w > 0.0f && select.is_drawn &&
                       select.lods.cull_screen_size > 0.0f && select.radius > 0.0f;
    if(!joins || !crown.is_populated())
    {
        return {};
    }
    const math::vec3 extents = crown.get_extents();
    foliage_far_canopy_type canopy_type;
    canopy_type.colour = math::vec3(type.impostor_far_colour);
    canopy_type.crown_radius = std::sqrt(std::max(extents.x * extents.z, 0.0f));
    canopy_type.crown_top = std::max(crown.max.y, 0.0f);
    canopy_type.reach = select.radius / select.lods.cull_screen_size;
    canopy_type.max_distance = std::max(select.max_distance, 0.0f);
    canopy_type.fade_width = std::max(select.lods.fade_width, 0.0f);
    return canopy_type;
}

auto get_foliage_far_canopy_crown(const mesh& mesh) -> math::bbox
{
    return mesh.get_canopy_leaf_area() > 0.0f ? mesh.get_canopy_bounds() : math::bbox{};
}

auto make_foliage_far_canopy_cover(const std::vector<foliage_far_canopy_source>& sources,
                                   const foliage_area_plan& plan,
                                   const math::vec2& corner,
                                   float size) -> foliage_far_canopy_cover
{
    constexpr float none = std::numeric_limits<float>::infinity();
    foliage_far_canopy_cover cover;
    cover.corner = corner;
    cover.size = size;
    cover.start.assign(size_t(FOLIAGE_FAR_CANOPY_COVER) * FOLIAGE_FAR_CANOPY_COVER, none);
    cover.cap.assign(cover.start.size(), none);
    for(size_t index = 0; index < sources.size(); ++index)
    {
        if(plan.get_chunks(index).empty())
        {
            continue;
        }
        const auto& source = sources[index];
        const auto& cells = source.area.store->get_cells();
        const auto& infos = *source.area.cells;
        const math::vec3 scales = get_far_canopy_world_scales(source.area.world);
        const float reach_scale = scales.z * source.distance_scale;
        const float across_scale = scales.x;
        for(size_t c = 0; c < cells.size() && c < infos.size(); ++c)
        {
            // The least fade start and max distance of the cell's plants in the far canopy.
            float start = none;
            float cap = none;
            float crown = 0.0f;
            for(const auto& entry : infos[c].types)
            {
                if(entry.type >= source.types.size() || !(source.types[entry.type].crown_radius > 0.0f))
                {
                    continue;
                }
                const auto& type = source.types[entry.type];
                start = std::min(start, type.reach * entry.min_scale * reach_scale / (1.0f + type.fade_width));
                cap = type.max_distance > 0.0f ? std::min(cap, type.max_distance * source.distance_scale) : cap;
                crown = std::max(crown, type.crown_radius * entry.max_scale);
            }
            if(start == none)
            {
                continue;
            }
            // Grown by its crowns as wide as the splat draws them, then by two texels: a crown narrower than a texel
            // lands in its root's, and the shell filters the texels next to it.
            const auto& cell = cells[c];
            auto bounds = transform_far_canopy_box(source.area.world, cell.box_min, cell.box_min + cell.box_size);
            const float margin = crown * across_scale + 2.0f * FOLIAGE_FAR_CANOPY_TEXEL;
            bounds.min -= math::vec3(margin);
            bounds.max += math::vec3(margin);
            const math::ivec4 range = get_far_canopy_cover_cells(cover, bounds);
            for(int z = range.y; z <= range.w; ++z)
            {
                for(int x = range.x; x <= range.z; ++x)
                {
                    const size_t at = size_t(z) * FOLIAGE_FAR_CANOPY_COVER + size_t(x);
                    cover.start[at] = std::min(cover.start[at], start);
                    cover.cap[at] = std::min(cover.cap[at], cap);
                }
            }
        }
    }
    return cover;
}


auto get_foliage_far_canopy_weight(float reach, float start, float max_distance, float focal, float distance) -> float
{
    if(!(reach > 0.0f))
    {
        return 0.0f;
    }
    if(max_distance > 0.0f && distance >= max_distance)
    {
        return 1.0f;
    }
    // The plant's screen size over its cull size is its cull distance over its distance; it fades over the band from
    // one to the reach over the start.
    const float over_cull = focal * reach / std::max(distance, 1e-3f);
    const float band = std::max(reach / std::max(start, 1e-3f) - 1.0f, 1e-3f);
    return 1.0f - std::clamp((over_cull - 1.0f) / band, 0.0f, 1.0f);
}

auto can_show_foliage_far_canopy(const foliage_far_canopy_cover& cover, const math::bbox& bounds, const math::vec3& eye, float focal) -> bool
{
    if(cover.start.size() != size_t(FOLIAGE_FAR_CANOPY_COVER) * FOLIAGE_FAR_CANOPY_COVER || !(cover.size > 0.0f))
    {
        return false;
    }
    const float farthest = get_foliage_farthest_from_box(eye, bounds);
    const math::ivec4 range = get_far_canopy_cover_cells(cover, bounds);
    for(int z = range.y; z <= range.w; ++z)
    {
        for(int x = range.x; x <= range.z; ++x)
        {
            const size_t at = size_t(z) * FOLIAGE_FAR_CANOPY_COVER + size_t(x);
            if(farthest >= std::min(focal * cover.start[at], cover.cap[at]))
            {
                return true;
            }
        }
    }
    return false;
}

auto make_foliage_far_canopy_source(const foliage_view_draw& draw) -> hpp::optional<foliage_far_canopy_source>
{
    const size_t count = std::min(draw.types.size(), draw.input.types.size());
    std::vector<foliage_far_canopy_type> types;
    bool joins = false;
    for(size_t index = 0; index < count; ++index)
    {
        // A type whose impostor's bake is not current draws no impostor (foliage_system), and its colour is not current.
        const auto& type = draw.types[index];
        const bool is_ready = type.type != nullptr && type.mesh_ptr != nullptr && type.impostor_color != nullptr;
        types.push_back(is_ready ? make_foliage_far_canopy_type(*type.type, draw.input.types[index], get_foliage_far_canopy_crown(*type.mesh_ptr))
                                 : foliage_far_canopy_type{});
        joins = joins || types.back().crown_radius > 0.0f;
    }
    auto area = joins ? make_foliage_area_source(draw) : hpp::nullopt;
    if(!area)
    {
        return hpp::nullopt;
    }
    foliage_far_canopy_source source;
    source.area = *area;
    source.types = std::move(types);
    source.distance_scale = draw.input.distance_scale;
    return source;
}

void foliage_far_canopy_builder::programs::cache_uniforms()
{
    cache_uniform(nullptr, u_foliage_far_canopy_grid, "u_foliage_far_canopy_grid", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_far_canopy_box, "u_foliage_far_canopy_box", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_far_canopy_world, "u_foliage_far_canopy_world", bgfx::UniformType::Mat4);
    cache_uniform(nullptr, u_foliage_far_canopy_params, "u_foliage_far_canopy_params", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_far_canopy_source, "u_foliage_far_canopy_source", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_far_canopy_scale, "u_foliage_far_canopy_scale", bgfx::UniformType::Vec4);
}

foliage_far_canopy_builder::foliage_far_canopy_builder() = default;

foliage_far_canopy_builder::~foliage_far_canopy_builder()
{
    release();
}

auto foliage_far_canopy_builder::init(rtti::context& ctx) -> bool
{
    is_supported_ = get_render_feature_support().is_available(render_feature::foliage_far_canopy);
    if(!is_supported_)
    {
        return true;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    const auto shader = am.get_asset<gfx::shader>("engine:/data/shaders/foliage/cs_foliage_far_canopy.eshader");
    programs_.splat = std::make_unique<gpu_program>(shader);
    programs_.resolve = std::make_unique<gpu_program>(shader, "resolve");
    clear_.init(ctx);
    return true;
}

void foliage_far_canopy_builder::release()
{
    programs_.splat.reset();
    programs_.resolve.reset();
    clear_.release();
    is_supported_ = false;
}

auto foliage_far_canopy_builder::can_build() const -> bool
{
    return is_supported_ && begin_program(programs_.splat) && begin_program(programs_.resolve) && clear_.begin();
}

auto foliage_far_canopy_builder::get_kernels_revision() const -> uint64_t
{
    return (uint64_t(programs_.splat->get_revision()) << 32u) | uint64_t(programs_.resolve->get_revision());
}

void foliage_far_canopy_builder::update(foliage_far_canopy_cache& cache, const std::vector<foliage_far_canopy_source>& sources, const math::vec3& eye)
{
    // Until the kernels load it holds nothing, and plans nothing.
    if(sources.empty() || !can_build())
    {
        cache = {};
        return;
    }
    std::vector<foliage_area_source> areas;
    std::vector<foliage_area_types> types;
    areas.reserve(sources.size());
    types.reserve(sources.size());
    for(const auto& source : sources)
    {
        areas.push_back(source.area);
        types.push_back(make_far_canopy_area_types(source));
    }
    // A square across: its height is the column's every height.
    const math::vec3 size(FAR_CANOPY_EXTENT, 1.0f, FAR_CANOPY_EXTENT);
    const math::vec3 box_min = get_foliage_area_box_min(eye, size, FOLIAGE_FAR_CANOPY_SNAP, 1.0f, 0.0f, cache.box_min_);
    cache.box_min_ = box_min;
    const math::vec2 corner(box_min.x, box_min.z);
    bool is_planned = false;
    {
        APP_SCOPE_PERF("Rendering/Foliage/Far Canopy Plan");
        is_planned = cache.plan_.update(areas, types, corner, math::vec2(size.x, size.z));
    }
    if(is_planned)
    {
        cache.cover_ = make_foliage_far_canopy_cover(sources, cache.plan_, corner, size.x);
    }
    const uint64_t key = make_foliage_area_build_key(cache.plan_, areas, 0.0f, get_kernels_revision());
    if(key == cache.key_)
    {
        return;
    }
    cache.key_ = key;
    if(key == 0)
    {
        // No crown reaches the square: the map and its memory go until one does.
        cache.map_ = {};
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Far Canopy");
    build(cache, sources, corner);
}

void foliage_far_canopy_builder::build(foliage_far_canopy_cache& cache, const std::vector<foliage_far_canopy_source>& sources, const math::vec2& corner)
{
    auto& map = cache.map_;
    if(!map.color)
    {
        const uint64_t flags = BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_UVW_CLAMP;
        map.color = std::make_shared<gfx::texture>(uint16_t(FOLIAGE_FAR_CANOPY_SIZE), uint16_t(FOLIAGE_FAR_CANOPY_SIZE), false, 1, bgfx::TextureFormat::RGBA16F, flags);
        map.params = std::make_shared<gfx::texture>(uint16_t(FOLIAGE_FAR_CANOPY_SIZE), uint16_t(FOLIAGE_FAR_CANOPY_SIZE), false, 1, bgfx::TextureFormat::RGBA16F, flags);
    }
    // The sums last this build alone: bgfx destroys a buffer once the frame that uses it has rendered.
    const uint32_t sum_count = FOLIAGE_FAR_CANOPY_SIZE * FOLIAGE_FAR_CANOPY_SIZE * FOLIAGE_FAR_CANOPY_SUMS;
    const auto sums = bgfx::createDynamicIndexBuffer(sum_count, BGFX_BUFFER_COMPUTE_READ_WRITE | BGFX_BUFFER_INDEX32);
    {
        gfx::render_pass pass("Foliage/Far Canopy Splat");
        clear_.dispatch(pass.id, sums, 0, sum_count);
        for(size_t index = 0; index < sources.size(); ++index)
        {
            const auto& chunks = cache.plan_.get_chunks(index);
            if(!chunks.empty())
            {
                dispatch_splat(pass.id, sources[index], chunks, sums, corner);
            }
        }
        programs_.splat->end();
    }
    dispatch_resolve(map, sums);
    bgfx::destroy(sums);
    map.corner = corner;
    map.size = FAR_CANOPY_EXTENT;
}

void foliage_far_canopy_builder::dispatch_splat(bgfx::ViewId view,
                                                const foliage_far_canopy_source& source,
                                                const std::vector<foliage_cull_chunk>& chunks,
                                                bgfx::DynamicIndexBufferHandle sums,
                                                const math::vec2& corner)
{
    const auto& area = source.area;
    std::vector<far_canopy_type_row> rows;
    rows.reserve(source.types.size());
    for(const auto& type : source.types)
    {
        rows.push_back(make_far_canopy_type_row(type));
    }
    const auto hidden = get_foliage_area_sorted_hidden(area);
    // The tables last this build alone, as the sums do.
    const auto chunk_table = gpu_resource::make_uint_table(chunks);
    const auto type_table = gpu_resource::make_uint_table(rows);
    const auto hidden_table = gpu_resource::make_uint_table(hidden);
    area.gpu->get_buffer().bind_compute(FAR_CANOPY_SPLAT_STORE_STAGE, bgfx::Access::Read);
    bgfx::setBuffer(FAR_CANOPY_SPLAT_CHUNKS_STAGE, chunk_table, bgfx::Access::Read);
    bgfx::setBuffer(FAR_CANOPY_SPLAT_TYPES_STAGE, type_table, bgfx::Access::Read);
    bgfx::setBuffer(FAR_CANOPY_SPLAT_SUMS_STAGE, sums, bgfx::Access::ReadWrite);
    bgfx::setBuffer(FAR_CANOPY_SPLAT_HIDDEN_STAGE, hidden_table, bgfx::Access::Read);
    gfx::set_uniform(programs_.u_foliage_far_canopy_grid,
                     math::vec4(float(FOLIAGE_FAR_CANOPY_SIZE), FOLIAGE_FAR_CANOPY_TEXEL, 1.0f / (FOLIAGE_FAR_CANOPY_TEXEL * FOLIAGE_FAR_CANOPY_TEXEL), 0.0f));
    gfx::set_uniform(programs_.u_foliage_far_canopy_box, math::vec4(corner, 0.0f, 0.0f));
    gfx::set_uniform(programs_.u_foliage_far_canopy_world, area.world);
    gfx::set_uniform(programs_.u_foliage_far_canopy_params,
                     math::vec4(float(area.gpu->get_instance_base()), float(rows.size()), float(chunks.size()), area.density));
    gfx::set_uniform(programs_.u_foliage_far_canopy_source, math::vec4(float(hidden.size()), source.distance_scale, 0.0f, 0.0f));
    gfx::set_uniform(programs_.u_foliage_far_canopy_scale, math::vec4(get_far_canopy_world_scales(area.world), 0.0f));
    // A group a chunk, folded into rows.
    dispatch_folded_groups(view, programs_.splat->native_handle(), uint32_t(chunks.size()));
    bgfx::destroy(chunk_table);
    bgfx::destroy(type_table);
    bgfx::destroy(hidden_table);
}

void foliage_far_canopy_builder::dispatch_resolve(const foliage_far_canopy_map& map, bgfx::DynamicIndexBufferHandle sums)
{
    gfx::render_pass pass("Foliage/Far Canopy Resolve");
    bgfx::setBuffer(FAR_CANOPY_RESOLVE_SUMS_STAGE, sums, bgfx::Access::Read);
    bgfx::setImage(FAR_CANOPY_RESOLVE_COLOR_STAGE, map.color->native_handle(), 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
    bgfx::setImage(FAR_CANOPY_RESOLVE_PARAMS_STAGE, map.params->native_handle(), 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA16F);
    gfx::set_uniform(programs_.u_foliage_far_canopy_grid,
                     math::vec4(float(FOLIAGE_FAR_CANOPY_SIZE), FOLIAGE_FAR_CANOPY_TEXEL, 1.0f / (FOLIAGE_FAR_CANOPY_TEXEL * FOLIAGE_FAR_CANOPY_TEXEL), 0.0f));
    const uint32_t groups = compute_group_count(FOLIAGE_FAR_CANOPY_SIZE, FAR_CANOPY_RESOLVE_GROUP);
    gfx::dispatch(pass.id, programs_.resolve->native_handle(), groups, groups, 1);
    programs_.resolve->end();
}

} // namespace unravel
