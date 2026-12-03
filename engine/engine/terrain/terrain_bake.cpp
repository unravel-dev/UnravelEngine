#include "terrain_bake.h"
#include "terrain_gi.h"
#include "terrain_layers.h"

#include <concurrency/parallel.h>
#include <filesystem/pack.h>
#include <graphics/utils/bgfx_utils.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <bimg/bimg.h>
#include <bx/allocator.h>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace unravel
{

namespace
{
/// The samples a tile's field reaches past its edge on each side: enough for its height atlas's filtered levels and
/// their borders, and for its node bounds, to read the same samples a neighbouring tile does.
auto get_field_apron(const terrain_layout& layout) -> uint32_t
{
    return 2u << (layout.get_atlas_level_count() - 1);
}

/// Hashes @p value into @p seed.
template<typename T>
auto hash_bake_value(uint64_t seed, const T& value) -> uint64_t
{
    return XXH3_64bits_withSeed(&value, sizeof(T), seed);
}

/// The field of tile (@p tile_x, @p tile_z) with its apron, shaped by every modifier: samples past the terrain's edge
/// repeat the edge.
auto evaluate_tile_field(const terrain_bake_input& input, uint32_t tile_x, uint32_t tile_z) -> terrain_field
{
    const terrain_layout& layout = input.layout;
    const int32_t apron = int32_t(get_field_apron(layout));
    const int32_t quads = int32_t(layout.tile_quads);

    // The part of the apron'd rectangle inside the terrain is evaluated; the rest repeats its edge.
    const int32_t want_x0 = int32_t(tile_x) * quads - apron;
    const int32_t want_z0 = int32_t(tile_z) * quads - apron;
    const int32_t want_x1 = int32_t(tile_x + 1) * quads + apron;
    const int32_t want_z1 = int32_t(tile_z + 1) * quads + apron;
    const int32_t last_x = int32_t(layout.get_samples_x()) - 1;
    const int32_t last_z = int32_t(layout.get_samples_z()) - 1;

    terrain_field inside;
    inside.origin_x = std::max(want_x0, 0);
    inside.origin_z = std::max(want_z0, 0);
    inside.width = uint32_t(std::min(want_x1, last_x) - inside.origin_x + 1);
    inside.height = uint32_t(std::min(want_z1, last_z) - inside.origin_z + 1);
    inside.sample_spacing = layout.sample_spacing;
    inside.heights.assign(size_t(inside.width) * inside.height, 0.0f);
    inside.holes.assign(size_t(inside.width - 1) * (inside.height - 1), 0);
    for(const auto& modifier : input.modifiers)
    {
        if(modifier)
        {
            modifier->apply(inside);
        }
    }

    terrain_field field;
    field.origin_x = want_x0;
    field.origin_z = want_z0;
    field.width = uint32_t(want_x1 - want_x0 + 1);
    field.height = uint32_t(want_z1 - want_z0 + 1);
    field.sample_spacing = layout.sample_spacing;
    field.heights.resize(size_t(field.width) * field.height);
    field.holes.assign(size_t(field.width - 1) * (field.height - 1), 0);
    field.layer_weights.resize(inside.layer_weights.size());
    for(size_t layer = 0; layer < inside.layer_weights.size(); ++layer)
    {
        if(!inside.layer_weights[layer].empty())
        {
            field.layer_weights[layer].resize(field.heights.size());
        }
    }
    for(uint32_t z = 0; z < field.height; ++z)
    {
        const int32_t source_z = std::clamp(want_z0 + int32_t(z), inside.origin_z, inside.origin_z + int32_t(inside.height) - 1);
        for(uint32_t x = 0; x < field.width; ++x)
        {
            const int32_t source_x = std::clamp(want_x0 + int32_t(x), inside.origin_x, inside.origin_x + int32_t(inside.width) - 1);
            const size_t source = size_t(source_z - inside.origin_z) * inside.width + size_t(source_x - inside.origin_x);
            const size_t target = size_t(z) * field.width + x;
            field.heights[target] = inside.heights[source];
            for(size_t layer = 0; layer < inside.layer_weights.size(); ++layer)
            {
                if(!inside.layer_weights[layer].empty())
                {
                    field.layer_weights[layer][target] = inside.layer_weights[layer][source];
                }
            }
        }
    }
    // Holes exist only inside the terrain.
    for(uint32_t z = 0; z + 1 < inside.height; ++z)
    {
        for(uint32_t x = 0; x + 1 < inside.width; ++x)
        {
            const uint8_t hole = inside.holes[size_t(z) * (inside.width - 1) + x];
            if(hole != 0)
            {
                const uint32_t fx = uint32_t(inside.origin_x - want_x0) + x;
                const uint32_t fz = uint32_t(inside.origin_z - want_z0) + z;
                field.holes[size_t(fz) * (field.width - 1) + fx] = hole;
            }
        }
    }
    return field;
}

/// A level of a field's heights: level 0 the field itself, each next one a 1-2-1 tent filter of every second sample
/// of the one before. Sample (x, z) of level L is the terrain's level-L sample (origin_x + x, origin_z + z).
struct field_level
{
    int32_t origin_x = 0;
    int32_t origin_z = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> heights;

    auto at(int32_t x, int32_t z) const -> float
    {
        const int32_t cx = std::clamp(x, 0, int32_t(width) - 1);
        const int32_t cz = std::clamp(z, 0, int32_t(height) - 1);
        return heights[size_t(cz) * width + size_t(cx)];
    }
};

/// The next level of @p level: samples at even terrain indices, each a tent over its three-by-three neighbourhood.
/// The terrain's samples past its edge repeat the edge (@p last_x, @p last_z: the level's last terrain index).
auto make_next_level(const field_level& level, int32_t last_x, int32_t last_z) -> field_level
{
    // The next level holds every even terrain index of this one that has both neighbours in it.
    const auto first_even = [](int32_t origin)
    {
        return (origin + 1 + ((origin + 1) & 1)) / 2;
    };
    field_level next;
    next.origin_x = first_even(level.origin_x);
    next.origin_z = first_even(level.origin_z);
    const int32_t end_x = (level.origin_x + int32_t(level.width) - 2) / 2;
    const int32_t end_z = (level.origin_z + int32_t(level.height) - 2) / 2;
    next.width = uint32_t(std::max(end_x - next.origin_x + 1, 1));
    next.height = uint32_t(std::max(end_z - next.origin_z + 1, 1));
    next.heights.resize(size_t(next.width) * next.height);
    static constexpr float weights[3] = {0.25f, 0.5f, 0.25f};
    for(uint32_t z = 0; z < next.height; ++z)
    {
        const int32_t center_z = (next.origin_z + int32_t(z)) * 2;
        for(uint32_t x = 0; x < next.width; ++x)
        {
            const int32_t center_x = (next.origin_x + int32_t(x)) * 2;
            float sum = 0.0f;
            for(int32_t dz = -1; dz <= 1; ++dz)
            {
                // A sample past the terrain's edge is the edge's.
                const int32_t tz = std::clamp(center_z + dz, 0, last_z);
                for(int32_t dx = -1; dx <= 1; ++dx)
                {
                    const int32_t tx = std::clamp(center_x + dx, 0, last_x);
                    sum += weights[dx + 1] * weights[dz + 1] * level.at(tx - level.origin_x, tz - level.origin_z);
                }
            }
            next.heights[size_t(z) * next.width + x] = sum;
        }
    }
    return next;
}

/// The tile's atlas level @p level from @p source, its border included: terrain level-L indices from the tile's first
/// minus one to its last plus one, clamped to the terrain.
void write_atlas_level(const terrain_layout& layout,
                       const field_level& source,
                       uint32_t level,
                       uint32_t tile_x,
                       uint32_t tile_z,
                       std::vector<uint16_t>& atlas)
{
    const uint32_t samples = layout.get_atlas_level_samples(level);
    const int32_t first_x = int32_t(tile_x * (samples - 1)) - 1;
    const int32_t first_z = int32_t(tile_z * (samples - 1)) - 1;
    const int32_t last_x = int32_t((layout.get_samples_x() - 1) >> level);
    const int32_t last_z = int32_t((layout.get_samples_z() - 1) >> level);
    const math::uvec2 origin = layout.get_atlas_level_origin(level);
    const uint32_t width = layout.get_atlas_width();
    for(uint32_t z = 0; z < samples + 2; ++z)
    {
        const int32_t tz = std::clamp(first_z + int32_t(z), 0, last_z);
        for(uint32_t x = 0; x < samples + 2; ++x)
        {
            const int32_t tx = std::clamp(first_x + int32_t(x), 0, last_x);
            const float height = source.at(tx - source.origin_x, tz - source.origin_z);
            atlas[size_t(origin.y + z) * width + origin.x + x] = layout.encode_height(height);
        }
    }
}

/// The least and greatest stored height of each node of the tile, every node level, each node's samples widened by a
/// sixteenth of its size: what a filtered level of its patch can reach past its edge.
auto compute_node_bounds(const terrain_layout& layout, const field_level& level0, uint32_t tile_x, uint32_t tile_z)
    -> std::vector<uint16_t>
{
    std::vector<uint16_t> bounds(size_t(layout.get_node_count()) * 2);
    const int32_t last_x = int32_t(layout.get_samples_x()) - 1;
    const int32_t last_z = int32_t(layout.get_samples_z()) - 1;
    for(uint32_t node_level = 0; node_level < layout.get_node_level_count(); ++node_level)
    {
        const uint32_t node_quads = terrain_layout::MIN_PATCH_QUADS << node_level;
        const int32_t margin = int32_t(node_quads / terrain_layout::MIN_PATCH_QUADS);
        const uint32_t per_edge = layout.get_nodes_per_edge(node_level);
        const uint32_t offset = layout.get_node_level_offset(node_level);
        for(uint32_t nz = 0; nz < per_edge; ++nz)
        {
            for(uint32_t nx = 0; nx < per_edge; ++nx)
            {
                const int32_t x0 = std::max(int32_t(tile_x * layout.tile_quads + nx * node_quads) - margin, 0);
                const int32_t z0 = std::max(int32_t(tile_z * layout.tile_quads + nz * node_quads) - margin, 0);
                const int32_t x1 = std::min(int32_t(tile_x * layout.tile_quads + (nx + 1) * node_quads) + margin, last_x);
                const int32_t z1 = std::min(int32_t(tile_z * layout.tile_quads + (nz + 1) * node_quads) + margin, last_z);
                float low = std::numeric_limits<float>::max();
                float high = std::numeric_limits<float>::lowest();
                for(int32_t z = z0; z <= z1; ++z)
                {
                    for(int32_t x = x0; x <= x1; ++x)
                    {
                        const float height = level0.at(x - level0.origin_x, z - level0.origin_z);
                        low = std::min(low, height);
                        high = std::max(high, height);
                    }
                }
                const size_t node = offset + nz * per_edge + nx;
                bounds[node * 2] = layout.encode_height(low);
                bounds[node * 2 + 1] = layout.encode_height(high);
            }
        }
    }
    return bounds;
}

/// A tile's atlas level @p level as heights in metres: its samples from the tile's first, row by row, its border left
/// out.
auto read_atlas_level(const terrain_layout& layout, const std::vector<uint16_t>& atlas, uint32_t level) -> std::vector<float>
{
    const uint32_t samples = layout.get_atlas_level_samples(level);
    const math::uvec2 origin = layout.get_atlas_level_origin(level);
    const uint32_t width = layout.get_atlas_width();
    std::vector<float> heights(size_t(samples) * samples);
    for(uint32_t z = 0; z < samples; ++z)
    {
        for(uint32_t x = 0; x < samples; ++x)
        {
            heights[size_t(z) * samples + x] = layout.decode_height(atlas[size_t(origin.y + 1 + z) * width + origin.x + 1 + x]);
        }
    }
    return heights;
}

/// The height of a level's surface (its @p heights, read_atlas_level, @p samples along an edge) as a patch draws it, at
/// the tile's level-0 sample (@p x, @p z), its samples 2^@p level apart: each quad split along its diagonal from
/// (1, 0) to (0, 1) (terrain_renderer's patch mesh).
auto read_level_surface(const std::vector<float>& heights, uint32_t samples, uint32_t level, uint32_t x, uint32_t z) -> float
{
    const uint32_t scale = 1u << level;
    const uint32_t last = samples - 2;
    const uint32_t cell_x = std::min(x / scale, last);
    const uint32_t cell_z = std::min(z / scale, last);
    const float fx = float(x - cell_x * scale) / float(scale);
    const float fz = float(z - cell_z * scale) / float(scale);
    const auto at = [&](uint32_t ix, uint32_t iz)
    {
        return heights[size_t(iz) * samples + ix];
    };
    const float h00 = at(cell_x, cell_z);
    const float h10 = at(cell_x + 1, cell_z);
    const float h01 = at(cell_x, cell_z + 1);
    const float h11 = at(cell_x + 1, cell_z + 1);
    if(fx + fz <= 1.0f)
    {
        return h00 + (h10 - h00) * fx + (h01 - h00) * fz;
    }
    return h11 + (h01 - h11) * (1.0f - fx) + (h10 - h11) * (1.0f - fz);
}

/**
 * @brief How far each node's surface at each atlas level from 1 lies from its level-0 surface at most, in height steps
 * rounded up (terrain_tile::node_errors). Every level's triangles are unions of level 0's (their diagonals run the same
 * way through level-0 samples), so the difference is linear on each level-0 triangle and greatest at a level-0 sample:
 * the samples of a node, its edges included, give its error exactly.
 */
auto compute_node_errors(const terrain_layout& layout, const std::vector<uint16_t>& atlas) -> std::vector<uint16_t>
{
    std::vector<uint16_t> errors(layout.get_node_error_count(), 0);
    const float step = layout.get_height_step();
    const auto to_steps = [step](float error)
    {
        return uint16_t(std::min(std::ceil(error / step), float(terrain_layout::HEIGHT_STEPS)));
    };
    const uint32_t blocks = layout.get_nodes_per_edge(0);
    const uint32_t block_quads = terrain_layout::MIN_PATCH_QUADS;
    const uint32_t samples0 = layout.get_atlas_level_samples(0);
    const std::vector<float> level0 = read_atlas_level(layout, atlas, 0);
    for(uint32_t level = 1; level < layout.get_atlas_level_count(); ++level)
    {
        const uint32_t samples = layout.get_atlas_level_samples(level);
        const std::vector<float> heights = read_atlas_level(layout, atlas, level);
        // The smallest nodes from their samples, each larger one from the four it holds.
        for(uint32_t bz = 0; bz < blocks; ++bz)
        {
            for(uint32_t bx = 0; bx < blocks; ++bx)
            {
                float error = 0.0f;
                for(uint32_t z = bz * block_quads; z <= (bz + 1) * block_quads; ++z)
                {
                    for(uint32_t x = bx * block_quads; x <= (bx + 1) * block_quads; ++x)
                    {
                        const float drawn = read_level_surface(heights, samples, level, x, z);
                        error = std::max(error, std::abs(drawn - level0[size_t(z) * samples0 + x]));
                    }
                }
                errors[layout.get_node_error_index(bz * blocks + bx, level)] = to_steps(error);
            }
        }
        for(uint32_t node_level = 1; node_level < layout.get_node_level_count(); ++node_level)
        {
            const uint32_t per_edge = layout.get_nodes_per_edge(node_level);
            const uint32_t below = layout.get_node_level_offset(node_level - 1);
            const uint32_t below_edge = layout.get_nodes_per_edge(node_level - 1);
            const uint32_t offset = layout.get_node_level_offset(node_level);
            for(uint32_t nz = 0; nz < per_edge; ++nz)
            {
                for(uint32_t nx = 0; nx < per_edge; ++nx)
                {
                    uint16_t error = 0;
                    for(uint32_t child = 0; child < 4; ++child)
                    {
                        const uint32_t cx = nx * 2 + (child & 1u);
                        const uint32_t cz = nz * 2 + (child >> 1u);
                        error = std::max(error, errors[layout.get_node_error_index(below + cz * below_edge + cx, level)]);
                    }
                    errors[layout.get_node_error_index(offset + nz * per_edge + nx, level)] = error;
                }
            }
        }
    }
    return errors;
}

/// The tile's hole bits from the field: empty when it has none.
auto collect_tile_holes(const terrain_layout& layout, const terrain_field& field, uint32_t tile_x, uint32_t tile_z)
    -> std::vector<uint8_t>
{
    const uint32_t quads = layout.tile_quads;
    std::vector<uint8_t> bits((size_t(quads) * quads + 7) / 8, 0);
    bool any = false;
    const uint32_t field_x0 = uint32_t(int32_t(tile_x * quads) - field.origin_x);
    const uint32_t field_z0 = uint32_t(int32_t(tile_z * quads) - field.origin_z);
    for(uint32_t z = 0; z < quads; ++z)
    {
        for(uint32_t x = 0; x < quads; ++x)
        {
            if(field.holes[size_t(field_z0 + z) * (field.width - 1) + field_x0 + x] != 0)
            {
                const size_t bit = size_t(z) * quads + x;
                bits[bit / 8] |= uint8_t(1u << (bit % 8));
                any = true;
            }
        }
    }
    if(!any)
    {
        bits.clear();
    }
    return bits;
}

/// The control map of tile (@p tile_x, @p tile_z): at each sample the two layers @p field weighs most and the second's
/// share of the two. Empty when nothing is painted on the tile.
auto collect_tile_control(const terrain_layout& layout, const terrain_field& field, uint32_t tile_x, uint32_t tile_z)
    -> std::vector<uint32_t>
{
    const bool is_painted = std::any_of(field.layer_weights.begin(),
                                        field.layer_weights.end(),
                                        [](const std::vector<float>& weights)
                                        {
                                            return !weights.empty();
                                        });
    if(!is_painted)
    {
        return {};
    }
    const uint32_t samples = layout.tile_quads + 1;
    const uint32_t field_x0 = uint32_t(int32_t(tile_x * layout.tile_quads) - field.origin_x);
    const uint32_t field_z0 = uint32_t(int32_t(tile_z * layout.tile_quads) - field.origin_z);
    const uint32_t layer_count = uint32_t(std::max<size_t>(field.layer_weights.size(), 1));
    std::vector<uint32_t> control(size_t(samples) * samples, 0u);
    bool any = false;
    for(uint32_t z = 0; z < samples; ++z)
    {
        for(uint32_t x = 0; x < samples; ++x)
        {
            uint32_t first = 0;
            uint32_t second = 0;
            float first_weight = -1.0f;
            float second_weight = -1.0f;
            for(uint32_t layer = 0; layer < layer_count; ++layer)
            {
                const float weight = field.get_weight(layer, field_x0 + x, field_z0 + z);
                if(weight > first_weight)
                {
                    second = first;
                    second_weight = first_weight;
                    first = layer;
                    first_weight = weight;
                }
                else if(weight > second_weight)
                {
                    second = layer;
                    second_weight = weight;
                }
            }
            const float total = std::max(first_weight + std::max(second_weight, 0.0f), 1.0e-6f);
            const auto blend = uint32_t(std::lround(std::clamp(std::max(second_weight, 0.0f) / total, 0.0f, 1.0f) * 255.0f));
            const uint32_t value = make_terrain_control(first, blend > 0 ? second : first, blend);
            control[size_t(z) * samples + x] = value;
            any = any || value != 0;
        }
    }
    if(!any)
    {
        control.clear();
    }
    return control;
}

/// Bakes tile (@p tile_x, @p tile_z).
auto bake_tile(const terrain_bake_input& input, uint32_t tile_x, uint32_t tile_z) -> terrain_tile
{
    const terrain_layout& layout = input.layout;
    const terrain_field field = evaluate_tile_field(input, tile_x, tile_z);

    terrain_tile tile;
    tile.atlas.assign(size_t(layout.get_atlas_width()) * layout.get_atlas_height(), 0);

    field_level level;
    level.origin_x = field.origin_x;
    level.origin_z = field.origin_z;
    level.width = field.width;
    level.height = field.height;
    level.heights = field.heights;
    const field_level level0 = level;
    for(uint32_t index = 0; index < layout.get_atlas_level_count(); ++index)
    {
        if(index > 0)
        {
            level = make_next_level(level,
                                    int32_t((layout.get_samples_x() - 1) >> (index - 1)),
                                    int32_t((layout.get_samples_z() - 1) >> (index - 1)));
        }
        write_atlas_level(layout, level, index, tile_x, tile_z, tile.atlas);
    }
    tile.node_bounds = compute_node_bounds(layout, level0, tile_x, tile_z);
    tile.node_errors = compute_node_errors(layout, tile.atlas);
    tile.holes = collect_tile_holes(layout, field, tile_x, tile_z);
    tile.control = collect_tile_control(layout, field, tile_x, tile_z);
    tile.gi = bake_terrain_tile_gi(layout, tile, tile_x, tile_z);
    if(input.cook_box3d)
    {
        tile.box3d_height_field = cook_box3d_height_field(layout, tile);
    }
    return tile;
}

/// One allocator for decoding images: bimg takes one for its scratch memory.
auto get_image_allocator() -> bx::AllocatorI*
{
    static bx::DefaultAllocator allocator;
    return &allocator;
}
} // namespace

void terrain_field::paint(uint32_t layer, uint32_t x, uint32_t z, float amount)
{
    amount = std::clamp(amount, 0.0f, 1.0f);
    if(amount <= 0.0f || layer >= MAX_TERRAIN_LAYERS)
    {
        return;
    }
    const size_t index = size_t(z) * width + x;
    for(auto& weights : layer_weights)
    {
        if(!weights.empty())
        {
            weights[index] *= 1.0f - amount;
        }
    }
    if(layer == 0)
    {
        return;
    }
    if(layer_weights.size() <= layer)
    {
        layer_weights.resize(layer + 1);
    }
    auto& weights = layer_weights[layer];
    if(weights.empty())
    {
        weights.assign(size_t(width) * height, 0.0f);
    }
    weights[index] += amount;
}

auto terrain_field::get_weight(uint32_t layer, uint32_t x, uint32_t z) const -> float
{
    const size_t index = size_t(z) * width + x;
    if(layer != 0)
    {
        return layer < layer_weights.size() && !layer_weights[layer].empty() ? layer_weights[layer][index] : 0.0f;
    }
    float others = 0.0f;
    for(const auto& weights : layer_weights)
    {
        others += weights.empty() ? 0.0f : weights[index];
    }
    return std::max(0.0f, 1.0f - others);
}

auto terrain_field::get_samples_in(const terrain_area& area) const -> sample_range
{
    sample_range range;
    if(area.is_empty() || width == 0 || height == 0)
    {
        return range;
    }
    const auto first = [&](float metres, int32_t origin, uint32_t count) -> uint32_t
    {
        const double index = std::ceil(double(metres) / double(sample_spacing)) - double(origin);
        return uint32_t(std::clamp<double>(index, 0.0, double(count)));
    };
    const auto end = [&](float metres, int32_t origin, uint32_t count) -> uint32_t
    {
        const double index = std::floor(double(metres) / double(sample_spacing)) - double(origin) + 1.0;
        return uint32_t(std::clamp<double>(index, 0.0, double(count)));
    };
    range.x0 = first(area.min.x, origin_x, width);
    range.x1 = end(area.max.x, origin_x, width);
    range.z0 = first(area.min.y, origin_z, height);
    range.z1 = end(area.max.y, origin_z, height);
    return range;
}

auto terrain_image::sample(const math::vec2& uv) const -> float
{
    if(!is_valid())
    {
        return 0.0f;
    }
    // Row 0 is the far edge.
    const float fx = std::clamp(uv.x, 0.0f, 1.0f) * float(width - 1);
    const float fy = (1.0f - std::clamp(uv.y, 0.0f, 1.0f)) * float(height - 1);
    const uint32_t x0 = std::min(uint32_t(fx), width - 1);
    const uint32_t y0 = std::min(uint32_t(fy), height - 1);
    const uint32_t x1 = std::min(x0 + 1, width - 1);
    const uint32_t y1 = std::min(y0 + 1, height - 1);
    const float tx = fx - float(x0);
    const float ty = fy - float(y0);
    const float top = values[size_t(y0) * width + x0] * (1.0f - tx) + values[size_t(y0) * width + x1] * tx;
    const float bottom = values[size_t(y1) * width + x0] * (1.0f - tx) + values[size_t(y1) * width + x1] * tx;
    return top * (1.0f - ty) + bottom * ty;
}

auto load_terrain_image(const fs::path& path) -> std::shared_ptr<const terrain_image>
{
    const auto file = fs::read_readable_file(path);
    if(!file.is_found() || file.size == 0)
    {
        return nullptr;
    }
    bimg::ImageContainer* container =
        bimg::imageParse(get_image_allocator(), file.data, uint32_t(file.size), bimg::TextureFormat::Count, nullptr);
    if(container == nullptr)
    {
        APPLOG_WARNING("The image {0} could not be read as a terrain heightmap.", path.generic_string());
        return nullptr;
    }
    auto image = std::make_shared<terrain_image>();
    image->width = container->m_width;
    image->height = container->m_height;
    std::vector<float> rgba(size_t(image->width) * image->height * 4);
    bimg::imageDecodeToRgba32f(get_image_allocator(),
                               rgba.data(),
                               container->m_data,
                               image->width,
                               image->height,
                               1,
                               image->width * 16,
                               container->m_format);
    // A float image (an EXR sculpt layer) keeps its values as they are; the others read 0 to 1.
    const bool is_float = bimg::isFloat(container->m_format);
    bimg::imageFree(container);
    image->values.resize(size_t(image->width) * image->height);
    for(size_t i = 0; i < image->values.size(); ++i)
    {
        const float value = rgba[i * 4];
        image->values[i] = std::isfinite(value) ? (is_float ? value : std::clamp(value, 0.0f, 1.0f)) : 0.0f;
    }
    image->key = compute_terrain_image_key(*image);
    return image;
}

auto compute_terrain_image_key(const terrain_image& image) -> uint64_t
{
    const uint64_t key = XXH3_64bits(image.values.data(), image.values.size() * sizeof(float));
    return hash_bake_value(key, image.width);
}

void terrain_image_cache::pin(const fs::path& path, std::shared_ptr<const terrain_image> image)
{
    std::lock_guard<std::mutex> lock(mutex_);
    pinned_[path.generic_string()] = std::move(image);
}

void terrain_image_cache::unpin(const fs::path& path)
{
    std::lock_guard<std::mutex> lock(mutex_);
    pinned_.erase(path.generic_string());
}

auto terrain_image_cache::find_pinned(const fs::path& path) const -> std::shared_ptr<const terrain_image>
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = pinned_.find(path.generic_string());
    return found != pinned_.end() ? found->second : nullptr;
}

auto terrain_image_cache::get(const fs::path& path) -> std::shared_ptr<const terrain_image>
{
    if(auto pinned = find_pinned(path))
    {
        return pinned;
    }
    fs::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    const uintmax_t size = ec ? 0 : fs::file_size(path, ec);
    if(ec)
    {
        return nullptr;
    }
    const std::string key = path.generic_string();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = entries_.find(key);
        if(found != entries_.end() && found->second.time == time && found->second.size == size)
        {
            return found->second.image;
        }
    }
    // Decoded outside the lock: two bakes reading one new image decode it twice, and neither waits on the other.
    auto image = load_terrain_image(path);
    std::lock_guard<std::mutex> lock(mutex_);
    entries_[key] = entry{time, size, image};
    return image;
}

auto blend_terrain_height(float before, float value, terrain_height_blend blend, float weight) -> float
{
    switch(blend)
    {
        case terrain_height_blend::add:
            return before + value * weight;
        case terrain_height_blend::max:
            return before + (std::max(before, value) - before) * weight;
        case terrain_height_blend::min:
            return before + (std::min(before, value) - before) * weight;
        case terrain_height_blend::replace:
            break;
    }
    return before + (value - before) * weight;
}

auto get_terrain_area_weight(const terrain_area& area, float falloff, const math::vec2& position) -> float
{
    if(falloff <= 0.0f)
    {
        return 1.0f;
    }
    const math::vec2 inside = math::min(position - area.min, area.max - position);
    const float t = std::clamp(std::min(inside.x, inside.y) / falloff, 0.0f, 1.0f);
    // Smooth at both ends, so a fade leaves no crease.
    return t * t * (3.0f - 2.0f * t);
}

terrain_heightmap_op::terrain_heightmap_op(fs::path image_path, const terrain_area& area, const terrain_heightmap_settings& settings)
    : image_path_(std::move(image_path))
    , area_(area)
    , settings_(settings)
{
}

terrain_heightmap_op::terrain_heightmap_op(std::shared_ptr<const terrain_image> image,
                                           const terrain_area& area,
                                           const terrain_heightmap_settings& settings)
    : image_(std::move(image))
    , area_(area)
    , settings_(settings)
{
}

void terrain_heightmap_op::prepare(terrain_image_cache& images)
{
    if(!image_ && !image_path_.empty())
    {
        image_ = images.get(image_path_);
    }
}

auto terrain_heightmap_op::get_area() const -> terrain_area
{
    return area_;
}

void terrain_heightmap_op::apply(terrain_field& field) const
{
    if(!image_ || !image_->is_valid() || area_.is_empty())
    {
        return;
    }
    const auto range = field.get_samples_in(area_);
    const math::vec2 size = area_.max - area_.min;
    for(uint32_t z = range.z0; z < range.z1; ++z)
    {
        for(uint32_t x = range.x0; x < range.x1; ++x)
        {
            const math::vec2 position = field.get_position(x, z);
            const float value = settings_.height_offset + image_->sample((position - area_.min) / size) * settings_.height_scale;
            const float weight = get_terrain_area_weight(area_, settings_.falloff, position);
            field.at(x, z) = blend_terrain_height(field.at(x, z), value, settings_.blend, weight);
        }
    }
}

auto terrain_heightmap_op::get_settings_key() const -> uint64_t
{
    uint64_t key = XXH3_64bits("terrain_heightmap_op", 20);
    key = hash_bake_value(key, area_.min.x);
    key = hash_bake_value(key, area_.min.y);
    key = hash_bake_value(key, area_.max.x);
    key = hash_bake_value(key, area_.max.y);
    key = hash_bake_value(key, settings_.height_offset);
    key = hash_bake_value(key, settings_.height_scale);
    key = hash_bake_value(key, uint32_t(settings_.blend));
    key = hash_bake_value(key, settings_.falloff);
    return key;
}

auto terrain_heightmap_op::get_key() const -> uint64_t
{
    return hash_bake_value(get_settings_key(), image_ ? image_->key : 0u);
}

auto terrain_heightmap_op::get_image() const -> const terrain_image*
{
    return image_.get();
}

terrain_flatten_op::terrain_flatten_op(const terrain_area& area, float height, terrain_height_blend blend, float falloff)
    : area_(area)
    , height_(height)
    , blend_(blend)
    , falloff_(falloff)
{
}

auto terrain_flatten_op::get_area() const -> terrain_area
{
    return area_;
}

void terrain_flatten_op::apply(terrain_field& field) const
{
    const auto range = field.get_samples_in(area_);
    for(uint32_t z = range.z0; z < range.z1; ++z)
    {
        for(uint32_t x = range.x0; x < range.x1; ++x)
        {
            const float weight = get_terrain_area_weight(area_, falloff_, field.get_position(x, z));
            field.at(x, z) = blend_terrain_height(field.at(x, z), height_, blend_, weight);
        }
    }
}

auto terrain_flatten_op::get_key() const -> uint64_t
{
    uint64_t key = XXH3_64bits("terrain_flatten_op", 18);
    key = hash_bake_value(key, area_.min.x);
    key = hash_bake_value(key, area_.min.y);
    key = hash_bake_value(key, area_.max.x);
    key = hash_bake_value(key, area_.max.y);
    key = hash_bake_value(key, height_);
    key = hash_bake_value(key, uint32_t(blend_));
    key = hash_bake_value(key, falloff_);
    return key;
}

namespace
{
/// A number from 0 to 1 for lattice point (@p x, @p z) of noise @p seed: the same on every platform.
auto hash_noise_lattice(int32_t x, int32_t z, uint32_t seed) -> float
{
    uint32_t h = (uint32_t(x) * 0x8da6b343u) ^ (uint32_t(z) * 0xd8163841u) ^ (seed * 0xcb1ab31fu);
    h ^= h >> 13u;
    h *= 0x5bd1e995u;
    h ^= h >> 15u;
    return float(h & 0xffffffu) / float(0x1000000u);
}

/// Value noise at @p p, -1 to 1, smooth between lattice points.
auto sample_value_noise(const math::vec2& p, uint32_t seed) -> float
{
    const float fx = std::floor(p.x);
    const float fz = std::floor(p.y);
    const auto x = int32_t(fx);
    const auto z = int32_t(fz);
    const float tx = p.x - fx;
    const float tz = p.y - fz;
    const float sx = tx * tx * (3.0f - 2.0f * tx);
    const float sz = tz * tz * (3.0f - 2.0f * tz);
    const float a = hash_noise_lattice(x, z, seed);
    const float b = hash_noise_lattice(x + 1, z, seed);
    const float c = hash_noise_lattice(x, z + 1, seed);
    const float d = hash_noise_lattice(x + 1, z + 1, seed);
    const float near_row = a + (b - a) * sx;
    const float far_row = c + (d - c) * sx;
    return (near_row + (far_row - near_row) * sz) * 2.0f - 1.0f;
}
} // namespace

terrain_noise_op::terrain_noise_op(const terrain_area& area, const terrain_noise_settings& settings)
    : area_(area)
    , settings_(settings)
{
}

auto terrain_noise_op::get_area() const -> terrain_area
{
    return area_;
}

auto terrain_noise_op::sample(const terrain_noise_settings& settings, const math::vec2& position) -> float
{
    const uint32_t octaves = std::clamp(settings.octaves, 1u, 8u);
    const math::vec2 base = position / std::max(settings.wavelength, 0.01f);
    float sum = 0.0f;
    float scale = 1.0f;
    float frequency = 1.0f;
    float total = 0.0f;
    for(uint32_t octave = 0; octave < octaves; ++octave)
    {
        sum += sample_value_noise(base * frequency, settings.seed + octave * 7919u) * scale;
        total += scale;
        scale *= 0.5f;
        frequency *= 2.0f;
    }
    return sum / total;
}

void terrain_noise_op::apply(terrain_field& field) const
{
    const auto range = field.get_samples_in(area_);
    for(uint32_t z = range.z0; z < range.z1; ++z)
    {
        for(uint32_t x = range.x0; x < range.x1; ++x)
        {
            const math::vec2 position = field.get_position(x, z);
            const float weight = get_terrain_area_weight(area_, settings_.falloff, position);
            field.at(x, z) += sample(settings_, position) * settings_.amplitude * weight;
        }
    }
}

auto terrain_noise_op::get_key() const -> uint64_t
{
    uint64_t key = XXH3_64bits("terrain_noise_op", 16);
    key = hash_bake_value(key, area_.min.x);
    key = hash_bake_value(key, area_.min.y);
    key = hash_bake_value(key, area_.max.x);
    key = hash_bake_value(key, area_.max.y);
    key = hash_bake_value(key, settings_.amplitude);
    key = hash_bake_value(key, settings_.wavelength);
    key = hash_bake_value(key, settings_.octaves);
    key = hash_bake_value(key, settings_.seed);
    key = hash_bake_value(key, settings_.falloff);
    return key;
}

terrain_hole_op::terrain_hole_op(fs::path image_path, const terrain_area& area)
    : image_path_(std::move(image_path))
    , area_(area)
{
}

terrain_hole_op::terrain_hole_op(std::shared_ptr<const terrain_image> image, const terrain_area& area)
    : image_(std::move(image))
    , area_(area)
{
}

void terrain_hole_op::prepare(terrain_image_cache& images)
{
    if(!image_ && !image_path_.empty())
    {
        image_ = images.get(image_path_);
    }
}

auto terrain_hole_op::get_area() const -> terrain_area
{
    return area_;
}

void terrain_hole_op::apply(terrain_field& field) const
{
    // A mask that is named but unreadable cuts nothing rather than everything.
    const bool has_mask = image_ && image_->is_valid();
    if(area_.is_empty() || (!image_path_.empty() && !has_mask))
    {
        return;
    }
    const math::vec2 size = area_.max - area_.min;
    const float half = field.sample_spacing * 0.5f;
    for(uint32_t z = 0; z + 1 < field.height; ++z)
    {
        for(uint32_t x = 0; x + 1 < field.width; ++x)
        {
            const math::vec2 centre = field.get_position(x, z) + math::vec2(half);
            if(!area_.contains(centre))
            {
                continue;
            }
            if(has_mask && image_->sample((centre - area_.min) / size) < 0.5f)
            {
                continue;
            }
            field.holes[size_t(z) * (field.width - 1) + x] = 1;
        }
    }
}

auto terrain_hole_op::get_settings_key() const -> uint64_t
{
    uint64_t key = XXH3_64bits("terrain_hole_op", 15);
    key = hash_bake_value(key, area_.min.x);
    key = hash_bake_value(key, area_.min.y);
    key = hash_bake_value(key, area_.max.x);
    key = hash_bake_value(key, area_.max.y);
    return key;
}

auto terrain_hole_op::get_key() const -> uint64_t
{
    return hash_bake_value(get_settings_key(), image_ ? image_->key : 0u);
}

auto terrain_hole_op::get_image() const -> const terrain_image*
{
    return image_.get();
}

terrain_paint_op::terrain_paint_op(fs::path image_path, const terrain_area& area, const terrain_paint_settings& settings)
    : image_path_(std::move(image_path))
    , area_(area)
    , settings_(settings)
{
}

terrain_paint_op::terrain_paint_op(std::shared_ptr<const terrain_image> image, const terrain_area& area, const terrain_paint_settings& settings)
    : image_(std::move(image))
    , area_(area)
    , settings_(settings)
{
}

void terrain_paint_op::prepare(terrain_image_cache& images)
{
    if(!image_ && !image_path_.empty())
    {
        image_ = images.get(image_path_);
    }
}

auto terrain_paint_op::get_area() const -> terrain_area
{
    return area_;
}

void terrain_paint_op::apply(terrain_field& field) const
{
    // A paint whose image is named but unreadable paints nothing rather than everything.
    const bool has_image = image_ && image_->is_valid();
    if(area_.is_empty() || settings_.strength <= 0.0f || (!image_path_.empty() && !has_image))
    {
        return;
    }
    const auto range = field.get_samples_in(area_);
    const math::vec2 size = area_.max - area_.min;
    for(uint32_t z = range.z0; z < range.z1; ++z)
    {
        for(uint32_t x = range.x0; x < range.x1; ++x)
        {
            const math::vec2 position = field.get_position(x, z);
            float weight = settings_.strength * get_terrain_area_weight(area_, settings_.falloff, position);
            if(has_image)
            {
                weight *= image_->sample((position - area_.min) / size);
            }
            field.paint(settings_.layer, x, z, weight);
        }
    }
}

auto terrain_paint_op::get_settings_key() const -> uint64_t
{
    uint64_t key = XXH3_64bits("terrain_paint_op", 16);
    key = hash_bake_value(key, area_.min.x);
    key = hash_bake_value(key, area_.min.y);
    key = hash_bake_value(key, area_.max.x);
    key = hash_bake_value(key, area_.max.y);
    key = hash_bake_value(key, settings_.layer);
    key = hash_bake_value(key, settings_.strength);
    key = hash_bake_value(key, settings_.falloff);
    return key;
}

auto terrain_paint_op::get_key() const -> uint64_t
{
    return hash_bake_value(get_settings_key(), image_ ? image_->key : 0u);
}

auto terrain_paint_op::get_image() const -> const terrain_image*
{
    return image_.get();
}

void prepare_terrain_bake_input(terrain_bake_input& input, terrain_image_cache& images)
{
    for(const auto& modifier : input.modifiers)
    {
        if(modifier)
        {
            modifier->prepare(images);
        }
    }
}

auto compute_terrain_bake_key(const terrain_bake_input& input) -> uint64_t
{
    const terrain_layout& layout = input.layout;
    uint64_t key = XXH3_64bits("terrain", 7);
    key = hash_bake_value(key, terrain_data::FORMAT_VERSION);
    key = hash_bake_value(key, layout.sample_spacing);
    key = hash_bake_value(key, layout.tile_quads);
    key = hash_bake_value(key, layout.tiles_x);
    key = hash_bake_value(key, layout.tiles_z);
    key = hash_bake_value(key, layout.height_min);
    key = hash_bake_value(key, layout.height_max);
    for(const auto& modifier : input.modifiers)
    {
        key = hash_bake_value(key, modifier ? modifier->get_key() : 0u);
    }
    // Zero means "no bake" on a component.
    return key != 0 ? key : 1;
}

namespace
{
/**
 * The part of @p after's area where its image's values differ from @p before's, when the two differ only by them (the
 * same settings, area and image size); none otherwise. Empty when nothing differs.
 */
auto find_changed_image_area(const terrain_modifier_op& before, const terrain_modifier_op& after) -> hpp::optional<terrain_area>
{
    const auto* old_image = before.get_image();
    const auto* new_image = after.get_image();
    const terrain_area area = after.get_area();
    const terrain_area old_area = before.get_area();
    if(old_image == nullptr || new_image == nullptr || before.get_settings_key() != after.get_settings_key() ||
       old_image->width != new_image->width || old_image->height != new_image->height || !old_image->is_valid() ||
       !new_image->is_valid() || area.min != old_area.min || area.max != old_area.max || new_image->width < 2 ||
       new_image->height < 2)
    {
        return hpp::nullopt;
    }
    uint32_t x0 = new_image->width;
    uint32_t y0 = new_image->height;
    uint32_t x1 = 0;
    uint32_t y1 = 0;
    for(uint32_t y = 0; y < new_image->height; ++y)
    {
        const size_t row = size_t(y) * new_image->width;
        if(std::equal(old_image->values.begin() + std::ptrdiff_t(row),
                      old_image->values.begin() + std::ptrdiff_t(row + new_image->width),
                      new_image->values.begin() + std::ptrdiff_t(row)))
        {
            continue;
        }
        for(uint32_t x = 0; x < new_image->width; ++x)
        {
            if(old_image->values[row + x] != new_image->values[row + x])
            {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
        }
    }
    if(x0 > x1)
    {
        return terrain_area{};
    }
    // Pixel (x, y) sits at u = x / (width - 1), and row 0 at the far edge: the box a pixel more on every side, as the
    // image is read between pixels.
    const math::vec2 size = area.max - area.min;
    const float step_x = size.x / float(new_image->width - 1);
    const float step_z = size.y / float(new_image->height - 1);
    terrain_area changed;
    changed.min.x = area.min.x + float(x0) * step_x - step_x;
    changed.max.x = area.min.x + float(x1) * step_x + step_x;
    changed.min.y = area.max.y - float(y1) * step_z - step_z;
    changed.max.y = area.max.y - float(y0) * step_z + step_z;
    return changed;
}
} // namespace

auto find_changed_terrain_areas(const terrain_bake_input& previous, const terrain_bake_input& next)
    -> hpp::optional<std::vector<terrain_area>>
{
    if(previous.layout != next.layout || previous.cook_box3d != next.cook_box3d)
    {
        return hpp::nullopt;
    }
    std::vector<terrain_area> changed;
    const size_t count = std::max(previous.modifiers.size(), next.modifiers.size());
    for(size_t i = 0; i < count; ++i)
    {
        const auto* before = i < previous.modifiers.size() ? previous.modifiers[i].get() : nullptr;
        const auto* after = i < next.modifiers.size() ? next.modifiers[i].get() : nullptr;
        const uint64_t before_key = before ? before->get_key() : 0;
        const uint64_t after_key = after ? after->get_key() : 0;
        if(before_key == after_key)
        {
            continue;
        }
        // The same modifier with other image values (a brush stroke): only where the values differ.
        if(before != nullptr && after != nullptr)
        {
            if(const auto area = find_changed_image_area(*before, *after))
            {
                if(!area->is_empty())
                {
                    changed.push_back(*area);
                }
                continue;
            }
        }
        // What a modifier changed, it changed where it was and where it is.
        for(const auto* modifier : {before, after})
        {
            if(modifier != nullptr)
            {
                changed.push_back(modifier->get_area());
            }
        }
    }
    return changed;
}

auto bake_terrain(const terrain_bake_input& input, bool parallel) -> std::shared_ptr<terrain_data>
{
    return rebake_terrain(input, nullptr, {}, parallel);
}

auto rebake_terrain(const terrain_bake_input& input,
                    const std::shared_ptr<const terrain_data>& previous,
                    const std::vector<terrain_area>& changed,
                    bool parallel) -> std::shared_ptr<terrain_data>
{
    if(!input.layout.is_valid())
    {
        return nullptr;
    }
    auto data = std::make_shared<terrain_data>();
    data->layout = input.layout;
    data->key = compute_terrain_bake_key(input);
    data->tiles.resize(input.layout.get_tile_count());
    const bool reuses = previous && previous->layout == input.layout && previous->tiles.size() == data->tiles.size();
    // A change reaches a tile through the samples its field reads past its edge: the filtered levels and the bounds.
    const float reach = float(get_field_apron(input.layout) + 1) * input.layout.sample_spacing;
    const float tile_size = input.layout.get_tile_size();
    std::vector<uint32_t> indices;
    for(uint32_t index = 0; index < uint32_t(data->tiles.size()); ++index)
    {
        const float x0 = float(index % input.layout.tiles_x) * tile_size;
        const float z0 = float(index / input.layout.tiles_x) * tile_size;
        const bool is_touched = std::any_of(changed.begin(),
                                            changed.end(),
                                            [&](const terrain_area& area)
                                            {
                                                return area.min.x - reach <= x0 + tile_size && area.max.x + reach >= x0 &&
                                                       area.min.y - reach <= z0 + tile_size && area.max.y + reach >= z0;
                                            });
        if(reuses && !is_touched)
        {
            data->tiles[index] = previous->tiles[index];
        }
        else
        {
            indices.push_back(index);
        }
    }
    poolstl::for_each_par_if(parallel,
                             indices.begin(),
                             indices.end(),
                             [&](uint32_t index)
                             {
                                 const uint32_t tile_x = index % input.layout.tiles_x;
                                 const uint32_t tile_z = index / input.layout.tiles_x;
                                 data->tiles[index] = bake_tile(input, tile_x, tile_z);
                             });
    return data;
}

} // namespace unravel
