#include "foliage_gi_canopy.h"

#include <engine/assets/asset_manager.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/rendering/shader_buffer.h>

#include <graphics/graphics.h>
#include <graphics/render_pass.h>

#include <base/hash.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace unravel
{

namespace
{
/// The stages cs_foliage_gi_canopy.eshader binds at: the splat's, then the resolve's.
constexpr uint8_t GI_CANOPY_SPLAT_STORE_STAGE = 0;
constexpr uint8_t GI_CANOPY_SPLAT_CHUNKS_STAGE = 1;
constexpr uint8_t GI_CANOPY_SPLAT_TYPES_STAGE = 2;
constexpr uint8_t GI_CANOPY_SPLAT_SUMS_STAGE = 3;
constexpr uint8_t GI_CANOPY_SPLAT_HIDDEN_STAGE = 4;
constexpr uint8_t GI_CANOPY_RESOLVE_SUMS_STAGE = 0;
constexpr uint8_t GI_CANOPY_RESOLVE_VOLUME_STAGE = 1;
/// Threads a group of the resolve along x and y, and along z (256 in all, WebGPU's most).
constexpr uint32_t GI_CANOPY_RESOLVE_GROUP = 8;
constexpr uint32_t GI_CANOPY_RESOLVE_GROUP_Z = 4;

using canopy_type_row = std::array<float, FOLIAGE_GI_CANOPY_TYPE_UINTS>;

/// The voxels of mip @p mip along each axis.
auto get_canopy_mip_size(uint32_t mip) -> math::uvec3
{
    return math::max(math::uvec3(FOLIAGE_GI_CANOPY_SIZE_X, FOLIAGE_GI_CANOPY_SIZE_Y, FOLIAGE_GI_CANOPY_SIZE_Z) >> math::uvec3(mip), math::uvec3(1u));
}

/// Where mip @p mip's voxels start among the sums: after every finer mip's.
auto get_canopy_mip_offset(uint32_t mip) -> uint32_t
{
    uint32_t offset = 0;
    for(uint32_t finer = 0; finer < mip; ++finer)
    {
        const math::uvec3 size = get_canopy_mip_size(finer);
        offset += size.x * size.y * size.z;
    }
    return offset;
}

/// The box's size in metres.
auto get_canopy_box_size() -> math::vec3
{
    return math::vec3(float(FOLIAGE_GI_CANOPY_SIZE_X), float(FOLIAGE_GI_CANOPY_SIZE_Y), float(FOLIAGE_GI_CANOPY_SIZE_Z)) *
           FOLIAGE_GI_CANOPY_VOXEL;
}

/// The row cs_foliage_gi_canopy.eshader reads of a type of @p shape: its centre, extinction, radii and one unused.
auto make_canopy_type_row(const foliage_gi_canopy_shape& shape) -> canopy_type_row
{
    return {shape.centre.x, shape.centre.y, shape.centre.z, shape.extinction, shape.radii.x, shape.radii.y, shape.radii.z, 0.0f};
}

/// The rows of @p source's types, by type index.
auto make_canopy_type_rows(const foliage_gi_canopy_source& source) -> std::vector<canopy_type_row>
{
    std::vector<canopy_type_row> rows;
    rows.reserve(source.shapes.size());
    for(const auto& shape : source.shapes)
    {
        rows.push_back(make_canopy_type_row(shape));
    }
    return rows;
}

/// How far from where it stands the canopy of a plant of scale 1 reaches (plan_foliage_reaching_box), 0 outside GI.
auto get_canopy_reach(const foliage_gi_canopy_shape& shape) -> float
{
    return shape.extinction > 0.0f ? math::length(math::abs(shape.centre) + shape.radii) : 0.0f;
}

/// What @p source brings to a plan: its types' reaches and the hash of their rows.
auto make_canopy_area_types(const foliage_gi_canopy_source& source) -> foliage_area_types
{
    foliage_area_types types;
    types.reaches.reserve(source.shapes.size());
    std::size_t hash = 0;
    for(const auto& shape : source.shapes)
    {
        types.reaches.push_back(get_canopy_reach(shape));
        for(const float value : make_canopy_type_row(shape))
        {
            utils::hash_combine(hash, value);
        }
    }
    types.hash = uint64_t(hash);
    return types;
}

} // namespace

auto get_foliage_gi_canopy_shape(const math::bbox& canopy, float leaf_area, float height) -> foliage_gi_canopy_shape
{
    const bool is_in_gi = canopy.is_populated() && std::isfinite(leaf_area) && leaf_area > 0.0f && height >= FOLIAGE_GI_MIN_HEIGHT;
    if(!is_in_gi)
    {
        return {};
    }
    const math::vec3 radii = canopy.get_extents();
    // The inscribed ellipsoid's volume, 4/3 pi a b c.
    const float volume = 4.0f / 3.0f * math::pi<float>() * radii.x * radii.y * radii.z;
    if(!(volume > 1e-6f))
    {
        return {};
    }
    const float leaf_density = FOLIAGE_GI_CARD_COVERAGE * leaf_area / volume;
    return {canopy.get_center(), radii, FOLIAGE_GI_LEAF_PROJECTION * leaf_density};
}

auto get_foliage_gi_canopy_shape(const mesh& mesh) -> foliage_gi_canopy_shape
{
    const auto& detail = mesh.get_detail_bounds();
    const float height = detail.is_populated() ? detail.max.y - detail.min.y : 0.0f;
    return get_foliage_gi_canopy_shape(mesh.get_canopy_bounds(), mesh.get_canopy_leaf_area(), height);
}

auto get_foliage_gi_canopy_box_min(const math::vec3& eye, float canopy_low, float canopy_high, const hpp::optional<math::vec3>& held)
    -> math::vec3
{
    return get_foliage_area_box_min(eye, get_canopy_box_size(), FOLIAGE_GI_CANOPY_SNAP, canopy_low, canopy_high, held);
}

auto make_foliage_gi_canopy_source(const foliage_view_draw& draw) -> hpp::optional<foliage_gi_canopy_source>
{
    // Looked through before anything is kept: a scene of grass alone makes no source.
    const auto enters_gi = [](const foliage_type_draw& type)
    {
        return type.mesh_ptr && get_foliage_gi_canopy_shape(*type.mesh_ptr).extinction > 0.0f;
    };
    if(std::none_of(draw.types.begin(), draw.types.end(), enters_gi))
    {
        return hpp::nullopt;
    }
    auto area = make_foliage_area_source(draw);
    if(!area)
    {
        return hpp::nullopt;
    }
    foliage_gi_canopy_source source;
    source.area = *area;
    source.shapes.reserve(draw.types.size());
    for(const auto& type : draw.types)
    {
        source.shapes.push_back(type.mesh_ptr ? get_foliage_gi_canopy_shape(*type.mesh_ptr) : foliage_gi_canopy_shape{});
    }
    return source;
}

void foliage_gi_canopy_builder::programs::cache_uniforms()
{
    cache_uniform(nullptr, u_foliage_gi_canopy_grid, "u_foliage_gi_canopy_grid", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_gi_canopy_box, "u_foliage_gi_canopy_box", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_gi_canopy_world, "u_foliage_gi_canopy_world", bgfx::UniformType::Mat4);
    cache_uniform(nullptr, u_foliage_gi_canopy_params, "u_foliage_gi_canopy_params", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_gi_canopy_hidden, "u_foliage_gi_canopy_hidden", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_foliage_gi_canopy_mip, "u_foliage_gi_canopy_mip", bgfx::UniformType::Vec4);
}

foliage_gi_canopy_builder::foliage_gi_canopy_builder() = default;

foliage_gi_canopy_builder::~foliage_gi_canopy_builder()
{
    release();
}

auto foliage_gi_canopy_builder::init(rtti::context& ctx) -> bool
{
    const auto& support = get_render_feature_support();
    is_supported_ = support.is_available(render_feature::global_illumination) && support.is_available(render_feature::vertex_storage_buffers);
    if(!is_supported_)
    {
        return true;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    const auto shader = am.get_asset<gfx::shader>("engine:/data/shaders/foliage/cs_foliage_gi_canopy.eshader");
    programs_.splat = std::make_unique<gpu_program>(shader);
    programs_.resolve = std::make_unique<gpu_program>(shader, "resolve");
    clear_.init(ctx);
    return true;
}

void foliage_gi_canopy_builder::release()
{
    programs_.splat.reset();
    programs_.resolve.reset();
    clear_.release();
    is_supported_ = false;
}

auto foliage_gi_canopy_builder::can_build() const -> bool
{
    return is_supported_ && begin_program(programs_.splat) && begin_program(programs_.resolve) && clear_.begin();
}

void foliage_gi_canopy_builder::update(foliage_gi_canopy_volume& volume, const std::vector<foliage_gi_canopy_source>& sources, const math::vec3& eye)
{
    // Until the kernels load it holds nothing, and plans nothing.
    if(sources.empty() || !can_build())
    {
        volume = {};
        return;
    }
    std::vector<foliage_area_source> areas;
    std::vector<foliage_area_types> types;
    areas.reserve(sources.size());
    types.reserve(sources.size());
    for(const auto& source : sources)
    {
        areas.push_back(source.area);
        types.push_back(make_canopy_area_types(source));
    }
    const math::vec3 size = get_canopy_box_size();
    const math::vec3 across = get_foliage_gi_canopy_box_min(eye, 1.0f, 0.0f, volume.box_min_);
    {
        APP_SCOPE_PERF("Rendering/Foliage/GI Canopy Plan");
        volume.plan_.update(areas, types, math::vec2(across.x, across.z), math::vec2(size.x, size.z));
    }
    const auto& plan = volume.plan_;
    const math::vec3 box_min = get_foliage_gi_canopy_box_min(eye, plan.get_low(), plan.get_high(), volume.box_min_);
    volume.box_min_ = box_min;
    const uint64_t key = make_foliage_area_build_key(plan, areas, box_min.y, get_kernels_revision());
    if(key == volume.key_)
    {
        return;
    }
    volume.key_ = key;
    if(key == 0)
    {
        // No canopy reaches the column: the volume and its memory go until one does.
        volume.canopy_ = {};
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/GI Canopy");
    build(volume, sources, box_min);
}

auto foliage_gi_canopy_builder::get_kernels_revision() const -> uint64_t
{
    return (uint64_t(programs_.splat->get_revision()) << 32u) | uint64_t(programs_.resolve->get_revision());
}

void foliage_gi_canopy_builder::build(foliage_gi_canopy_volume& volume, const std::vector<foliage_gi_canopy_source>& sources, const math::vec3& box_min)
{
    const auto& plan = volume.plan_;
    auto& canopy = volume.canopy_;
    if(!canopy.volume)
    {
        // A full mip chain, every mip of which the resolve writes.
        canopy.volume = std::make_shared<gfx::texture>(uint16_t(FOLIAGE_GI_CANOPY_SIZE_X),
                                                       uint16_t(FOLIAGE_GI_CANOPY_SIZE_Y),
                                                       uint16_t(FOLIAGE_GI_CANOPY_SIZE_Z),
                                                       true,
                                                       bgfx::TextureFormat::R16,
                                                       BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_UVW_CLAMP);
    }
    // The sums last this build alone: bgfx destroys a buffer once the frame that uses it has rendered.
    const auto sums = bgfx::createDynamicIndexBuffer(get_canopy_mip_offset(FOLIAGE_GI_CANOPY_MIPS), BGFX_BUFFER_COMPUTE_READ_WRITE | BGFX_BUFFER_INDEX32);
    {
        gfx::render_pass pass("Foliage/GI Canopy Splat");
        // The finest mip's sums: the coarser mips' are written whole by the resolve.
        clear_.dispatch(pass.id, sums, 0, get_canopy_mip_offset(1));
        for(size_t index = 0; index < sources.size(); ++index)
        {
            const auto& chunks = plan.get_chunks(index);
            if(!chunks.empty())
            {
                dispatch_splat(pass.id, sources[index], chunks, sums, box_min);
            }
        }
        programs_.splat->end();
    }
    dispatch_resolve(volume, sums);
    bgfx::destroy(sums);
    canopy.box_min = box_min;
    canopy.box_size = get_canopy_box_size();
    canopy.voxel = FOLIAGE_GI_CANOPY_VOXEL;
    canopy.max_lod = float(FOLIAGE_GI_CANOPY_MIPS - 1);
    canopy.max_extinction = FOLIAGE_GI_MAX_EXTINCTION;
    canopy.canopy_low = plan.get_low();
    canopy.canopy_high = plan.get_high();
    canopy.revision = volume.key_;
}

void foliage_gi_canopy_builder::dispatch_splat(bgfx::ViewId view,
                                               const foliage_gi_canopy_source& source,
                                               const std::vector<foliage_cull_chunk>& chunks,
                                               bgfx::DynamicIndexBufferHandle sums,
                                               const math::vec3& box_min)
{
    const auto types = make_canopy_type_rows(source);
    const auto& area = source.area;
    const auto hidden = get_foliage_area_sorted_hidden(area);
    // The tables last this build alone, as the sums do.
    const auto chunk_table = gpu_resource::make_uint_table(chunks);
    const auto type_table = gpu_resource::make_uint_table(types);
    const auto hidden_table = gpu_resource::make_uint_table(hidden);
    area.gpu->get_buffer().bind_compute(GI_CANOPY_SPLAT_STORE_STAGE, bgfx::Access::Read);
    bgfx::setBuffer(GI_CANOPY_SPLAT_CHUNKS_STAGE, chunk_table, bgfx::Access::Read);
    bgfx::setBuffer(GI_CANOPY_SPLAT_TYPES_STAGE, type_table, bgfx::Access::Read);
    bgfx::setBuffer(GI_CANOPY_SPLAT_SUMS_STAGE, sums, bgfx::Access::ReadWrite);
    bgfx::setBuffer(GI_CANOPY_SPLAT_HIDDEN_STAGE, hidden_table, bgfx::Access::Read);
    gfx::set_uniform(programs_.u_foliage_gi_canopy_grid,
                     math::vec4(float(FOLIAGE_GI_CANOPY_SIZE_X), float(FOLIAGE_GI_CANOPY_SIZE_Y), float(FOLIAGE_GI_CANOPY_SIZE_Z), FOLIAGE_GI_CANOPY_VOXEL));
    gfx::set_uniform(programs_.u_foliage_gi_canopy_box, math::vec4(box_min, 0.0f));
    gfx::set_uniform(programs_.u_foliage_gi_canopy_world, area.world);
    gfx::set_uniform(programs_.u_foliage_gi_canopy_params,
                     math::vec4(float(area.gpu->get_instance_base()), float(types.size()), float(chunks.size()), area.density));
    gfx::set_uniform(programs_.u_foliage_gi_canopy_hidden, math::vec4(float(hidden.size()), 0.0f, 0.0f, 0.0f));
    // A group a chunk, folded into rows.
    dispatch_folded_groups(view, programs_.splat->native_handle(), uint32_t(chunks.size()));
    bgfx::destroy(chunk_table);
    bgfx::destroy(type_table);
    bgfx::destroy(hidden_table);
}

void foliage_gi_canopy_builder::dispatch_resolve(foliage_gi_canopy_volume& volume, bgfx::DynamicIndexBufferHandle sums)
{
    const math::vec4 grid(float(FOLIAGE_GI_CANOPY_SIZE_X), float(FOLIAGE_GI_CANOPY_SIZE_Y), float(FOLIAGE_GI_CANOPY_SIZE_Z), FOLIAGE_GI_CANOPY_VOXEL);
    gfx::render_pass pass("Foliage/GI Canopy Resolve");
    // Finest first: each mip reads the one before it.
    for(uint32_t mip = 0; mip < FOLIAGE_GI_CANOPY_MIPS; ++mip)
    {
        const math::uvec3 size = get_canopy_mip_size(mip);
        const uint32_t finer_offset = mip > 0 ? get_canopy_mip_offset(mip - 1) : 0u;
        bgfx::setBuffer(GI_CANOPY_RESOLVE_SUMS_STAGE, sums, bgfx::Access::ReadWrite);
        bgfx::setImage(GI_CANOPY_RESOLVE_VOLUME_STAGE, volume.canopy_.volume->native_handle(), uint8_t(mip), bgfx::Access::Write, bgfx::TextureFormat::R16);
        gfx::set_uniform(programs_.u_foliage_gi_canopy_grid, grid);
        gfx::set_uniform(programs_.u_foliage_gi_canopy_mip,
                         math::vec4(float(mip), float(get_canopy_mip_offset(mip)), float(finer_offset), 1.0f / FOLIAGE_GI_MAX_EXTINCTION));
        gfx::dispatch(pass.id,
                      programs_.resolve->native_handle(),
                      compute_group_count(size.x, GI_CANOPY_RESOLVE_GROUP),
                      compute_group_count(size.y, GI_CANOPY_RESOLVE_GROUP),
                      compute_group_count(size.z, GI_CANOPY_RESOLVE_GROUP_Z));
    }
    programs_.resolve->end();
}

} // namespace unravel
