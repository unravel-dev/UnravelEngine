#include "foliage_gi_canopy.h"

#include <engine/assets/asset_manager.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_renderer.h>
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
constexpr uint8_t SPLAT_STORE_STAGE = 0;
constexpr uint8_t SPLAT_CHUNKS_STAGE = 1;
constexpr uint8_t SPLAT_TYPES_STAGE = 2;
constexpr uint8_t SPLAT_SUMS_STAGE = 3;
constexpr uint8_t SPLAT_HIDDEN_STAGE = 4;
constexpr uint8_t RESOLVE_SUMS_STAGE = 0;
constexpr uint8_t RESOLVE_VOLUME_STAGE = 1;
/// Threads a group of the resolve along x and y, and along z (256 in all, WebGPU's most).
constexpr uint32_t RESOLVE_GROUP = 8;
constexpr uint32_t RESOLVE_GROUP_Z = 4;

using canopy_type_row = std::array<float, FOLIAGE_GI_CANOPY_TYPE_UINTS>;
using canopy_chunks = std::vector<std::vector<foliage_cull_chunk>>;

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

/// How far from where it stands the canopy of a plant of scale 1 reaches (plan_foliage_gi_canopy), 0 outside GI.
auto get_canopy_reach(const foliage_gi_canopy_shape& shape) -> float
{
    return shape.extinction > 0.0f ? math::length(math::abs(shape.centre) + shape.radii) : 0.0f;
}

/// The reaches of @p source's types, by type index.
auto get_canopy_reaches(const foliage_gi_canopy_source& source) -> std::vector<float>
{
    std::vector<float> reaches;
    reaches.reserve(source.shapes.size());
    for(const auto& shape : source.shapes)
    {
        reaches.push_back(get_canopy_reach(shape));
    }
    return reaches;
}

/// @p source's hidden ids, ascending for the splat's search; one 0 for none, a table holds at least one entry.
auto get_sorted_hidden(const foliage_gi_canopy_source& source) -> std::vector<uint32_t>
{
    std::vector<uint32_t> ids;
    if(source.hidden != nullptr)
    {
        ids.assign(source.hidden->begin(), source.hidden->end());
        std::sort(ids.begin(), ids.end());
    }
    return ids;
}

/// A hash of @p id that spreads every bit, so a sum of them tells sets of ids apart.
auto mix_id(uint32_t id) -> uint64_t
{
    uint64_t value = uint64_t(id) + 0x9e3779b97f4a7c15ull;
    value = (value ^ (value >> 30u)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27u)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31u);
}

/// Hashes a source's place in its GPU store, its world and its types' canopies into @p key: what its splat reads
/// besides its plants.
void hash_splat_inputs(std::size_t& key, const foliage_gi_canopy_source& source)
{
    utils::hash_combine(key, source.gpu->get_instance_base());
    for(int column = 0; column < 4; ++column)
    {
        for(int row = 0; row < 4; ++row)
        {
            utils::hash_combine(key, source.world[column][row]);
        }
    }
    for(const auto& shape : source.shapes)
    {
        for(const float value : make_canopy_type_row(shape))
        {
            utils::hash_combine(key, value);
        }
    }
}

/// The box's corner across (x and z) for an eye at @p eye, whatever its height, @p held kept while the eye stays near.
auto get_canopy_column(const math::vec3& eye, const hpp::optional<math::vec3>& held) -> math::vec2
{
    const math::vec3 corner = get_foliage_gi_canopy_box_min(eye, 1.0f, 0.0f, held);
    return math::vec2(corner.x, corner.z);
}

/// What the plan of @p sources around the column at @p column is made from: the column and, for each source, its
/// plants, its place in the GPU store, its world and its types' canopies; 0 for no source.
auto make_plan_key(const std::vector<foliage_gi_canopy_source>& sources, const math::vec2& column) -> uint64_t
{
    if(sources.empty())
    {
        return 0;
    }
    std::size_t key = 0;
    utils::hash_combine(key, column.x);
    utils::hash_combine(key, column.y);
    for(const auto& source : sources)
    {
        utils::hash_combine(key, source.store->get_revision());
        hash_splat_inputs(key, source);
    }
    return key != 0 ? uint64_t(key) : 1u;
}

/// Plans each of @p sources into @p chunks: the chunks of its cells whose canopies reach the column at @p column at any
/// height. Answers the world box those cells' canopies can fill, and writes what the chunks hold into @p content.
auto plan_canopy_column(const std::vector<foliage_gi_canopy_source>& sources, const math::vec2& column, canopy_chunks& chunks, uint64_t& content)
    -> math::bbox
{
    // Taller than any world: the column's every height.
    constexpr float any_height = 1.0e7f;
    const math::vec3 size = get_canopy_box_size();
    const math::bbox box(math::vec3(column.x, -any_height, column.y), math::vec3(column.x + size.x, any_height, column.y + size.z));
    chunks.assign(sources.size(), {});
    std::size_t hash = 0;
    utils::hash_combine(hash, column.x);
    utils::hash_combine(hash, column.y);
    math::bbox reached;
    for(size_t index = 0; index < sources.size(); ++index)
    {
        const auto& source = sources[index];
        const auto cells =
            plan_foliage_gi_canopy(*source.store, *source.cells, source.cell_first, source.world, box, get_canopy_reaches(source), chunks[index]);
        if(chunks[index].empty())
        {
            continue;
        }
        utils::hash_combine(hash, index);
        utils::hash_combine(hash, cells.hash);
        hash_splat_inputs(hash, source);
        reached.add_point(cells.filled.min);
        reached.add_point(cells.filled.max);
    }
    content = hash != 0 ? uint64_t(hash) : 1u;
    return reached;
}

/// Whether @p chunks holds a chunk of any source.
auto has_chunks(const canopy_chunks& chunks) -> bool
{
    return std::any_of(chunks.begin(), chunks.end(), [](const std::vector<foliage_cull_chunk>& source) { return !source.empty(); });
}

/// A table the splat reads, made for one build from @p data (one 0 when it is empty: a binding needs an entry).
template<typename T>
auto make_splat_table(const std::vector<T>& data) -> bgfx::IndexBufferHandle
{
    static constexpr uint32_t none = 0;
    const void* bytes = data.empty() ? static_cast<const void*>(&none) : static_cast<const void*>(data.data());
    const auto size = data.empty() ? uint32_t(sizeof(none)) : uint32_t(data.size() * sizeof(T));
    return bgfx::createIndexBuffer(bgfx::copy(bytes, size), BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_INDEX32);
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
    const math::vec3 size = get_canopy_box_size();
    const auto snap_down = [](float value)
    {
        return std::floor(value / FOLIAGE_GI_CANOPY_SNAP) * FOLIAGE_GI_CANOPY_SNAP;
    };
    const auto snap_up = [](float value)
    {
        return std::ceil(value / FOLIAGE_GI_CANOPY_SNAP) * FOLIAGE_GI_CANOPY_SNAP;
    };
    // The corner an eye at @p wanted chooses: @p kept while @p wanted is within half a step past its band, else its own.
    const auto follow = [&](float wanted, hpp::optional<float> kept)
    {
        const bool is_near = kept && wanted - *kept >= -0.5f * FOLIAGE_GI_CANOPY_SNAP && wanted - *kept < 1.5f * FOLIAGE_GI_CANOPY_SNAP;
        return is_near ? *kept : snap_down(wanted);
    };
    const math::vec3 wanted = eye - 0.5f * size;
    const auto kept = [&](int axis) -> hpp::optional<float>
    {
        return held ? hpp::optional<float>((*held)[axis]) : hpp::nullopt;
    };
    float low = follow(wanted.y, kept(1));
    if(canopy_low <= canopy_high)
    {
        // The lowest corner whose box holds the lowest canopy, and the highest whose box holds the highest.
        const float lowest = snap_down(canopy_low);
        const float highest = snap_up(canopy_high - size.y);
        // Every canopy when they fit in the box's height, else the box around the eye within them.
        low = highest <= lowest ? lowest : std::clamp(low, lowest, highest);
    }
    return math::vec3(follow(wanted.x, kept(0)), low, follow(wanted.z, kept(2)));
}

auto make_foliage_gi_canopy_source(const foliage_view_draw& draw) -> hpp::optional<foliage_gi_canopy_source>
{
    // The splat reads the store as a buffer, which a device whose vertex shaders read no storage buffers keeps as a
    // texture.
    const bool is_readable = draw.gpu != nullptr && draw.gpu->is_ready() && draw.gpu->get_buffer().get_storage() == shader_buffer_storage::buffer;
    if(!is_readable || draw.input.store == nullptr || draw.input.cells == nullptr || !(draw.input.density > 0.0f))
    {
        return hpp::nullopt;
    }
    // Looked through before anything is kept: a scene of grass alone makes no source.
    const auto enters_gi = [](const foliage_type_draw& type)
    {
        return type.mesh_ptr && get_foliage_gi_canopy_shape(*type.mesh_ptr).extinction > 0.0f;
    };
    if(std::none_of(draw.types.begin(), draw.types.end(), enters_gi))
    {
        return hpp::nullopt;
    }
    foliage_gi_canopy_source source;
    source.store = draw.input.store;
    source.cells = draw.input.cells;
    source.cell_first = draw.input.cell_first;
    source.world = draw.input.world;
    source.gpu = draw.gpu;
    source.density = draw.input.density;
    source.hidden = draw.input.hidden;
    source.shapes.reserve(draw.types.size());
    for(const auto& type : draw.types)
    {
        source.shapes.push_back(type.mesh_ptr ? get_foliage_gi_canopy_shape(*type.mesh_ptr) : foliage_gi_canopy_shape{});
    }
    return source;
}

auto get_foliage_gi_canopy_draw_key(const foliage_gi_canopy_source& source) -> uint64_t
{
    // The hidden ids in any order: a sum of their mixes.
    uint64_t hidden = 0;
    if(source.hidden != nullptr)
    {
        for(const uint32_t id : *source.hidden)
        {
            hidden += mix_id(id);
        }
    }
    std::size_t key = 0;
    utils::hash_combine(key, source.density);
    utils::hash_combine(key, hidden);
    return uint64_t(key);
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
    update_plan(volume, sources, eye);
    const auto& plan = volume.plan_;
    const math::vec3 box_min = get_foliage_gi_canopy_box_min(eye, plan.low, plan.high, volume.box_min_);
    volume.box_min_ = box_min;
    const uint64_t key = make_volume_key(volume, sources, box_min);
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

void foliage_gi_canopy_builder::update_plan(foliage_gi_canopy_volume& volume,
                                            const std::vector<foliage_gi_canopy_source>& sources,
                                            const math::vec3& eye) const
{
    auto& plan = volume.plan_;
    const math::vec2 column = get_canopy_column(eye, volume.box_min_);
    const uint64_t key = make_plan_key(sources, column);
    if(key == plan.key)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/GI Canopy Plan");
    plan.key = key;
    const math::bbox reached = plan_canopy_column(sources, column, plan.chunks, plan.content);
    plan.low = reached.is_populated() ? reached.min.y : 1.0f;
    plan.high = reached.is_populated() ? reached.max.y : 0.0f;
}

auto foliage_gi_canopy_builder::make_volume_key(const foliage_gi_canopy_volume& volume,
                                                const std::vector<foliage_gi_canopy_source>& sources,
                                                const math::vec3& box_min) const -> uint64_t
{
    const auto& plan = volume.plan_;
    if(!has_chunks(plan.chunks))
    {
        return 0;
    }
    std::size_t key = std::size_t(plan.content);
    utils::hash_combine(key, box_min.y);
    for(size_t index = 0; index < sources.size() && index < plan.chunks.size(); ++index)
    {
        if(!plan.chunks[index].empty())
        {
            utils::hash_combine(key, get_foliage_gi_canopy_draw_key(sources[index]));
        }
    }
    // A kernel loaded again builds again.
    utils::hash_combine(key, programs_.splat->get_revision());
    utils::hash_combine(key, programs_.resolve->get_revision());
    return key != 0 ? uint64_t(key) : 1u;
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
        for(size_t index = 0; index < sources.size() && index < plan.chunks.size(); ++index)
        {
            if(!plan.chunks[index].empty())
            {
                dispatch_splat(pass.id, sources[index], plan.chunks[index], sums, box_min);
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
    canopy.canopy_low = plan.low;
    canopy.canopy_high = plan.high;
    canopy.revision = volume.key_;
}

void foliage_gi_canopy_builder::dispatch_splat(bgfx::ViewId view,
                                               const foliage_gi_canopy_source& source,
                                               const std::vector<foliage_cull_chunk>& chunks,
                                               bgfx::DynamicIndexBufferHandle sums,
                                               const math::vec3& box_min)
{
    const auto types = make_canopy_type_rows(source);
    const auto hidden = get_sorted_hidden(source);
    // The tables last this build alone, as the sums do.
    const auto chunk_table = make_splat_table(chunks);
    const auto type_table = make_splat_table(types);
    const auto hidden_table = make_splat_table(hidden);
    source.gpu->get_buffer().bind_compute(SPLAT_STORE_STAGE, bgfx::Access::Read);
    bgfx::setBuffer(SPLAT_CHUNKS_STAGE, chunk_table, bgfx::Access::Read);
    bgfx::setBuffer(SPLAT_TYPES_STAGE, type_table, bgfx::Access::Read);
    bgfx::setBuffer(SPLAT_SUMS_STAGE, sums, bgfx::Access::ReadWrite);
    bgfx::setBuffer(SPLAT_HIDDEN_STAGE, hidden_table, bgfx::Access::Read);
    gfx::set_uniform(programs_.u_foliage_gi_canopy_grid,
                     math::vec4(float(FOLIAGE_GI_CANOPY_SIZE_X), float(FOLIAGE_GI_CANOPY_SIZE_Y), float(FOLIAGE_GI_CANOPY_SIZE_Z), FOLIAGE_GI_CANOPY_VOXEL));
    gfx::set_uniform(programs_.u_foliage_gi_canopy_box, math::vec4(box_min, 0.0f));
    gfx::set_uniform(programs_.u_foliage_gi_canopy_world, source.world);
    gfx::set_uniform(programs_.u_foliage_gi_canopy_params,
                     math::vec4(float(source.gpu->get_instance_base()), float(types.size()), float(chunks.size()), source.density));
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
        bgfx::setBuffer(RESOLVE_SUMS_STAGE, sums, bgfx::Access::ReadWrite);
        bgfx::setImage(RESOLVE_VOLUME_STAGE, volume.canopy_.volume->native_handle(), uint8_t(mip), bgfx::Access::Write, bgfx::TextureFormat::R16);
        gfx::set_uniform(programs_.u_foliage_gi_canopy_grid, grid);
        gfx::set_uniform(programs_.u_foliage_gi_canopy_mip,
                         math::vec4(float(mip), float(get_canopy_mip_offset(mip)), float(finer_offset), 1.0f / FOLIAGE_GI_MAX_EXTINCTION));
        gfx::dispatch(pass.id,
                      programs_.resolve->native_handle(),
                      compute_group_count(size.x, RESOLVE_GROUP),
                      compute_group_count(size.y, RESOLVE_GROUP),
                      compute_group_count(size.z, RESOLVE_GROUP_Z));
    }
    programs_.resolve->end();
}

} // namespace unravel
