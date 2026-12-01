#include "foliage_area.h"

#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/rendering/shader_buffer.h>

#include <base/hash.hpp>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// A hash of @p id that spreads every bit, so a sum of them tells sets of ids apart.
auto mix_area_id(uint32_t id) -> uint64_t
{
    uint64_t value = uint64_t(id) + 0x9e3779b97f4a7c15ull;
    value = (value ^ (value >> 30u)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27u)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31u);
}

/// Hashes what a source's kernel reads besides its plants into @p key: its place in its GPU store (none without one),
/// its world and its types' rows and reaches.
void hash_area_inputs(std::size_t& key, const foliage_area_source& source, const foliage_area_types& types)
{
    utils::hash_combine(key, source.gpu != nullptr ? source.gpu->get_instance_base() : 0u);
    for(int column = 0; column < 4; ++column)
    {
        for(int row = 0; row < 4; ++row)
        {
            utils::hash_combine(key, source.world[column][row]);
        }
    }
    utils::hash_combine(key, types.hash);
    for(const float reach : types.reaches)
    {
        utils::hash_combine(key, reach);
    }
}

/// What a plan of @p sources over the square at @p corner is made from: the square and, for each source, its plants,
/// its place in the GPU store, its world and its types; 0 for no source.
auto make_area_plan_key(const std::vector<foliage_area_source>& sources, const std::vector<foliage_area_types>& types, const math::vec2& corner)
    -> uint64_t
{
    if(sources.empty())
    {
        return 0;
    }
    std::size_t key = 0;
    utils::hash_combine(key, corner.x);
    utils::hash_combine(key, corner.y);
    for(size_t index = 0; index < sources.size(); ++index)
    {
        utils::hash_combine(key, sources[index].store->get_revision());
        hash_area_inputs(key, sources[index], types[index]);
    }
    return key != 0 ? uint64_t(key) : 1u;
}
} // namespace

auto make_foliage_area_source(const foliage_view_draw& draw) -> hpp::optional<foliage_area_source>
{
    // The kernels read the store as a buffer, which a device whose vertex shaders read no storage buffers keeps as a
    // texture.
    const bool is_readable = draw.gpu != nullptr && draw.gpu->is_ready() && draw.gpu->get_buffer().get_storage() == shader_buffer_storage::buffer;
    if(!is_readable || draw.input.store == nullptr || draw.input.cells == nullptr || !(draw.input.density > 0.0f))
    {
        return hpp::nullopt;
    }
    foliage_area_source source;
    source.store = draw.input.store;
    source.cells = draw.input.cells;
    source.cell_first = draw.input.cell_first;
    source.world = draw.input.world;
    source.gpu = draw.gpu;
    source.density = draw.input.density;
    source.hidden = draw.input.hidden;
    return source;
}

auto get_foliage_area_draw_key(const foliage_area_source& source) -> uint64_t
{
    // The hidden ids in any order: a sum of their mixes.
    uint64_t hidden = 0;
    if(source.hidden != nullptr)
    {
        for(const uint32_t id : *source.hidden)
        {
            hidden += mix_area_id(id);
        }
    }
    std::size_t key = 0;
    utils::hash_combine(key, source.density);
    utils::hash_combine(key, hidden);
    return uint64_t(key);
}

auto get_foliage_area_sorted_hidden(const foliage_area_source& source) -> std::vector<uint32_t>
{
    std::vector<uint32_t> ids;
    if(source.hidden != nullptr)
    {
        ids.assign(source.hidden->begin(), source.hidden->end());
        std::sort(ids.begin(), ids.end());
    }
    return ids;
}

auto make_foliage_area_table(const void* data, uint32_t size) -> bgfx::IndexBufferHandle
{
    static constexpr uint32_t none = 0;
    const bool is_empty = data == nullptr || size == 0;
    return bgfx::createIndexBuffer(bgfx::copy(is_empty ? static_cast<const void*>(&none) : data, is_empty ? uint32_t(sizeof(none)) : size),
                                   BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_INDEX32);
}

auto get_foliage_area_box_min(const math::vec3& eye,
                              const math::vec3& size,
                              float snap,
                              float canopy_low,
                              float canopy_high,
                              const hpp::optional<math::vec3>& held) -> math::vec3
{
    const auto snap_down = [snap](float value)
    {
        return std::floor(value / snap) * snap;
    };
    const auto snap_up = [snap](float value)
    {
        return std::ceil(value / snap) * snap;
    };
    // The corner an eye at @p wanted chooses: @p kept while @p wanted is within half a step past its band, else its own.
    const auto follow = [&](float wanted, hpp::optional<float> kept)
    {
        const bool is_near = kept && wanted - *kept >= -0.5f * snap && wanted - *kept < 1.5f * snap;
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

auto foliage_area_plan::update(const std::vector<foliage_area_source>& sources,
                               const std::vector<foliage_area_types>& types,
                               const math::vec2& corner,
                               const math::vec2& size) -> bool
{
    const uint64_t key = types.size() == sources.size() ? make_area_plan_key(sources, types, corner) : 0u;
    if(key == key_)
    {
        return false;
    }
    key_ = key;
    chunks_.assign(sources.size(), {});
    // Taller than any world: the column's every height.
    constexpr float any_height = 1.0e7f;
    const math::bbox square(math::vec3(corner.x, -any_height, corner.y), math::vec3(corner.x + size.x, any_height, corner.y + size.y));
    std::size_t content = 0;
    utils::hash_combine(content, corner.x);
    utils::hash_combine(content, corner.y);
    math::bbox reached;
    for(size_t index = 0; index < sources.size() && key != 0; ++index)
    {
        const auto& source = sources[index];
        const auto cells = plan_foliage_reaching_box(*source.store, *source.cells, source.cell_first, source.world, square, types[index].reaches, chunks_[index]);
        if(chunks_[index].empty())
        {
            continue;
        }
        utils::hash_combine(content, index);
        utils::hash_combine(content, cells.hash);
        hash_area_inputs(content, source, types[index]);
        reached.add_point(cells.filled.min);
        reached.add_point(cells.filled.max);
    }
    content_ = has_chunks() ? (content != 0 ? uint64_t(content) : 1u) : 0u;
    low_ = reached.is_populated() ? reached.min.y : 1.0f;
    high_ = reached.is_populated() ? reached.max.y : 0.0f;
    return true;
}

void foliage_area_plan::reset()
{
    *this = {};
}

auto foliage_area_plan::get_chunks(size_t index) const -> const std::vector<foliage_cull_chunk>&
{
    static const std::vector<foliage_cull_chunk> none;
    return index < chunks_.size() ? chunks_[index] : none;
}

auto foliage_area_plan::has_chunks() const -> bool
{
    return std::any_of(chunks_.begin(), chunks_.end(), [](const std::vector<foliage_cull_chunk>& chunks) { return !chunks.empty(); });
}

auto make_foliage_area_build_key(const foliage_area_plan& plan, const std::vector<foliage_area_source>& sources, float box_y, uint64_t kernels)
    -> uint64_t
{
    if(!plan.has_chunks())
    {
        return 0;
    }
    std::size_t key = std::size_t(plan.get_content());
    utils::hash_combine(key, box_y);
    for(size_t index = 0; index < sources.size(); ++index)
    {
        if(!plan.get_chunks(index).empty())
        {
            utils::hash_combine(key, get_foliage_area_draw_key(sources[index]));
        }
    }
    utils::hash_combine(key, kernels);
    return key != 0 ? uint64_t(key) : 1u;
}

} // namespace unravel
