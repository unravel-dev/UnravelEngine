#include "terrain_data.h"
#include "terrain_gi.h"
#include "terrain_renderer.h"

#include <engine/assets/impl/asset_writer.h>
#include <engine/meta/terrain/terrain_data.hpp>

#include <filesystem/pack.h>
#include <logging/logging.h>
#include <serialization/binary_archive.h>

#include <box3d/box3d.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>

namespace unravel
{

namespace
{
/// The sample of level 0 at (@p x, @p z) in a tile's atlas, past the level's border.
auto read_atlas_level0(const terrain_layout& layout, const std::vector<uint16_t>& atlas, uint32_t x, uint32_t z) -> uint16_t
{
    const uint32_t width = layout.get_atlas_width();
    return atlas[size_t(z + 1) * width + (x + 1)];
}

/// The stored height of the whole terrain's sample (@p x, @p z), clamped into the terrain.
auto get_clamped_sample(const terrain_data& data, int64_t x, int64_t z) -> uint16_t
{
    const int64_t last_x = int64_t(data.layout.get_samples_x()) - 1;
    const int64_t last_z = int64_t(data.layout.get_samples_z()) - 1;
    return data.get_sample(uint32_t(std::clamp<int64_t>(x, 0, last_x)), uint32_t(std::clamp<int64_t>(z, 0, last_z)));
}

/// The height of a cell's surface at (@p fx, @p fz) from its four corner heights (h00 at x0 z0, h10 at x1 z0, h01 at x0
/// z1, h11 at x1 z1), on the triangle there.
auto interpolate_cell(float fx, float fz, float h00, float h10, float h01, float h11) -> float
{
    if(fx + fz <= 1.0f)
    {
        return h00 + (h10 - h00) * fx + (h01 - h00) * fz;
    }
    return h11 + (h01 - h11) * (1.0f - fx) + (h10 - h11) * (1.0f - fz);
}

/// The unit normal of a cell's triangle at (@p fx, @p fz), with the cell @p spacing metres wide.
auto cell_normal(float fx, float fz, float h00, float h10, float h01, float h11, float spacing) -> math::vec3
{
    float dhdx = 0.0f;
    float dhdz = 0.0f;
    if(fx + fz <= 1.0f)
    {
        dhdx = (h10 - h00) / spacing;
        dhdz = (h01 - h00) / spacing;
    }
    else
    {
        dhdx = (h11 - h01) / spacing;
        dhdz = (h11 - h10) / spacing;
    }
    return math::normalize(math::vec3(-dhdx, 1.0f, -dhdz));
}
} // namespace

auto terrain_tile::get_height(const terrain_layout& layout, uint32_t x, uint32_t z) const -> uint16_t
{
    return read_atlas_level0(layout, atlas, x, z);
}

auto terrain_tile::get_node_error(const terrain_layout& layout, uint32_t node, uint32_t level) const -> float
{
    return level == 0 ? 0.0f : float(node_errors[layout.get_node_error_index(node, level)]) * layout.get_height_step();
}

auto terrain_tile::get_control(const terrain_layout& layout, uint32_t x, uint32_t z) const -> uint32_t
{
    const uint32_t samples = layout.tile_quads + 1;
    return control.empty() ? 0u : control[size_t(z) * samples + x];
}

auto terrain_tile::get_quad_layer(const terrain_layout& layout, uint32_t x, uint32_t z) const -> uint32_t
{
    if(control.empty())
    {
        return 0;
    }
    // Each corner gives its base layer what the overlay leaves it and its overlay the rest.
    std::array<std::pair<uint32_t, uint32_t>, 8> shares{};
    size_t count = 0;
    const auto add = [&](uint32_t layer, uint32_t share)
    {
        for(size_t i = 0; i < count; ++i)
        {
            if(shares[i].first == layer)
            {
                shares[i].second += share;
                return;
            }
        }
        shares[count++] = {layer, share};
    };
    for(uint32_t corner = 0; corner < 4; ++corner)
    {
        const auto control = decode_terrain_control(get_control(layout, x + (corner & 1u), z + (corner >> 1u)));
        add(control.base, 255u - control.blend);
        add(control.overlay, control.blend);
    }
    uint32_t best = 0;
    uint32_t best_share = 0;
    for(size_t i = 0; i < count; ++i)
    {
        // The lower layer where two share as much.
        const bool wins = shares[i].second > best_share || (shares[i].second == best_share && shares[i].first < best);
        if(wins)
        {
            best = shares[i].first;
            best_share = shares[i].second;
        }
    }
    return best;
}

auto terrain_tile::get_main_layer(const terrain_layout& layout) const -> uint32_t
{
    if(control.empty())
    {
        return 0;
    }
    std::array<uint32_t, 256> quads{};
    for(uint32_t z = 0; z < layout.tile_quads; ++z)
    {
        for(uint32_t x = 0; x < layout.tile_quads; ++x)
        {
            ++quads[get_quad_layer(layout, x, z)];
        }
    }
    return uint32_t(std::max_element(quads.begin(), quads.end()) - quads.begin());
}

auto terrain_tile::is_hole(const terrain_layout& layout, uint32_t x, uint32_t z) const -> bool
{
    if(holes.empty())
    {
        return false;
    }
    const size_t bit = size_t(z) * layout.tile_quads + x;
    return (holes[bit / 8] & (1u << (bit % 8))) != 0;
}

terrain_data::terrain_data() = default;
terrain_data::~terrain_data() = default;

void terrain_data::set_gpu_data(std::unique_ptr<terrain_gpu_data> gpu) const
{
    gpu_ = std::move(gpu);
}

auto terrain_data::is_complete() const -> bool
{
    if(!layout.is_valid() || tiles.size() != layout.get_tile_count())
    {
        return false;
    }
    const size_t atlas_size = size_t(layout.get_atlas_width()) * layout.get_atlas_height();
    const size_t bounds_size = size_t(layout.get_node_count()) * 2;
    const size_t errors_size = layout.get_node_error_count();
    const size_t hole_bytes = (size_t(layout.tile_quads) * layout.tile_quads + 7) / 8;
    const size_t control_size = size_t(layout.tile_quads + 1) * (layout.tile_quads + 1);
    return std::all_of(tiles.begin(),
                       tiles.end(),
                       [&](const terrain_tile& tile)
                       {
                           return tile.atlas.size() == atlas_size && tile.node_bounds.size() == bounds_size &&
                                  tile.node_errors.size() == errors_size &&
                                  (tile.holes.empty() || tile.holes.size() == hole_bytes) &&
                                  (tile.control.empty() || tile.control.size() == control_size);
                       });
}

auto terrain_data::has_holes() const -> bool
{
    return std::any_of(tiles.begin(),
                       tiles.end(),
                       [](const terrain_tile& tile)
                       {
                           return tile.has_holes();
                       });
}

auto terrain_data::get_sample(uint32_t x, uint32_t z) const -> uint16_t
{
    // A sample on a seam is in both tiles with the same number: either one answers.
    const uint32_t quads = layout.tile_quads;
    const uint32_t tile_x = std::min(x / quads, layout.tiles_x - 1);
    const uint32_t tile_z = std::min(z / quads, layout.tiles_z - 1);
    return get_tile(tile_x, tile_z).get_height(layout, x - tile_x * quads, z - tile_z * quads);
}

auto terrain_data::is_hole(uint32_t x, uint32_t z) const -> bool
{
    const uint32_t quads = layout.tile_quads;
    const uint32_t tile_x = x / quads;
    const uint32_t tile_z = z / quads;
    if(tile_x >= layout.tiles_x || tile_z >= layout.tiles_z)
    {
        return false;
    }
    return get_tile(tile_x, tile_z).is_hole(layout, x - tile_x * quads, z - tile_z * quads);
}

auto terrain_data::sample_height(const math::vec2& local) const -> hpp::optional<float>
{
    const math::vec2 size = layout.get_size();
    if(!(local.x >= 0.0f && local.y >= 0.0f && local.x <= size.x && local.y <= size.y) || tiles.empty())
    {
        return hpp::nullopt;
    }
    const float gx = local.x / layout.sample_spacing;
    const float gz = local.y / layout.sample_spacing;
    const uint32_t last_x = layout.get_samples_x() - 2;
    const uint32_t last_z = layout.get_samples_z() - 2;
    const uint32_t x = std::min(uint32_t(gx), last_x);
    const uint32_t z = std::min(uint32_t(gz), last_z);
    if(is_hole(x, z))
    {
        return hpp::nullopt;
    }
    const float fx = gx - float(x);
    const float fz = gz - float(z);
    const float h00 = layout.decode_height(get_sample(x, z));
    const float h10 = layout.decode_height(get_sample(x + 1, z));
    const float h01 = layout.decode_height(get_sample(x, z + 1));
    const float h11 = layout.decode_height(get_sample(x + 1, z + 1));
    return interpolate_cell(fx, fz, h00, h10, h01, h11);
}

auto terrain_data::sample_normal(const math::vec2& local) const -> math::vec3
{
    const math::vec2 size = layout.get_size();
    if(!(local.x >= 0.0f && local.y >= 0.0f && local.x <= size.x && local.y <= size.y) || tiles.empty())
    {
        return {0.0f, 1.0f, 0.0f};
    }
    const float gx = local.x / layout.sample_spacing;
    const float gz = local.y / layout.sample_spacing;
    const uint32_t x = std::min(uint32_t(gx), layout.get_samples_x() - 2);
    const uint32_t z = std::min(uint32_t(gz), layout.get_samples_z() - 2);
    const float fx = gx - float(x);
    const float fz = gz - float(z);
    const float h00 = layout.decode_height(get_clamped_sample(*this, x, z));
    const float h10 = layout.decode_height(get_clamped_sample(*this, int64_t(x) + 1, z));
    const float h01 = layout.decode_height(get_clamped_sample(*this, x, int64_t(z) + 1));
    const float h11 = layout.decode_height(get_clamped_sample(*this, int64_t(x) + 1, int64_t(z) + 1));
    return cell_normal(fx, fz, h00, h10, h01, h11, layout.sample_spacing);
}

auto terrain_data::sample_layer(const math::vec2& local) const -> hpp::optional<uint32_t>
{
    const math::vec2 size = layout.get_size();
    if(!(local.x >= 0.0f && local.y >= 0.0f && local.x <= size.x && local.y <= size.y) || tiles.empty())
    {
        return hpp::nullopt;
    }
    const uint32_t x = std::min(uint32_t(local.x / layout.sample_spacing), layout.get_samples_x() - 2);
    const uint32_t z = std::min(uint32_t(local.y / layout.sample_spacing), layout.get_samples_z() - 2);
    if(is_hole(x, z))
    {
        return hpp::nullopt;
    }
    const uint32_t quads = layout.tile_quads;
    const uint32_t tile_x = x / quads;
    const uint32_t tile_z = z / quads;
    return get_tile(tile_x, tile_z).get_quad_layer(layout, x - tile_x * quads, z - tile_z * quads);
}

auto terrain_data::get_control(uint32_t x, uint32_t z) const -> uint32_t
{
    // A sample on a seam is in both tiles with the same value: either one answers.
    const uint32_t quads = layout.tile_quads;
    const uint32_t tile_x = std::min(x / quads, layout.tiles_x - 1);
    const uint32_t tile_z = std::min(z / quads, layout.tiles_z - 1);
    return get_tile(tile_x, tile_z).get_control(layout, x - tile_x * quads, z - tile_z * quads);
}

auto terrain_data::sample_layer_weight(const math::vec2& local, uint32_t layer) const -> float
{
    const math::vec2 size = layout.get_size();
    if(!(local.x >= 0.0f && local.y >= 0.0f && local.x <= size.x && local.y <= size.y) || tiles.empty())
    {
        return 0.0f;
    }
    const float gx = local.x / layout.sample_spacing;
    const float gz = local.y / layout.sample_spacing;
    const uint32_t x = std::min(uint32_t(gx), layout.get_samples_x() - 2);
    const uint32_t z = std::min(uint32_t(gz), layout.get_samples_z() - 2);
    if(is_hole(x, z))
    {
        return 0.0f;
    }
    // A corner gives its base layer what the overlay leaves it, and its overlay the rest.
    const auto share = [&](uint32_t sample_x, uint32_t sample_z)
    {
        const auto control = decode_terrain_control(get_control(sample_x, sample_z));
        const float blend = float(control.blend) / 255.0f;
        return (control.base == layer ? 1.0f - blend : 0.0f) + (control.overlay == layer ? blend : 0.0f);
    };
    const float fx = gx - float(x);
    const float fz = gz - float(z);
    const float near_row = math::mix(share(x, z), share(x + 1, z), fx);
    const float far_row = math::mix(share(x, z + 1), share(x + 1, z + 1), fx);
    return std::clamp(math::mix(near_row, far_row, fz), 0.0f, 1.0f);
}

auto terrain_data::raycast(const math::vec3& origin, const math::vec3& direction, float max_distance) const
    -> hpp::optional<terrain_ray_hit>
{
    if(tiles.empty() || !(max_distance > 0.0f) || !std::isfinite(max_distance))
    {
        return hpp::nullopt;
    }
    const float spacing = layout.sample_spacing;
    // Clip the ray to the terrain's box: outside it there is nothing to hit.
    const math::bbox bounds = layout.get_local_bounds();
    float t_enter = 0.0f;
    float t_exit = max_distance;
    for(int axis = 0; axis < 3; ++axis)
    {
        const float o = origin[axis];
        const float d = direction[axis];
        if(std::abs(d) < 1.0e-12f)
        {
            if(o < bounds.min[axis] || o > bounds.max[axis])
            {
                return hpp::nullopt;
            }
            continue;
        }
        float t0 = (bounds.min[axis] - o) / d;
        float t1 = (bounds.max[axis] - o) / d;
        if(t0 > t1)
        {
            std::swap(t0, t1);
        }
        t_enter = std::max(t_enter, t0);
        t_exit = std::min(t_exit, t1);
    }
    if(t_enter > t_exit)
    {
        return hpp::nullopt;
    }

    // Walk the cells the ray crosses in x and z (a 2D grid walk) and test the two triangles of each.
    const math::vec3 start = origin + direction * t_enter;
    const int64_t cells_x = int64_t(layout.get_samples_x()) - 1;
    const int64_t cells_z = int64_t(layout.get_samples_z()) - 1;
    int64_t cell_x = std::clamp<int64_t>(int64_t(std::floor(start.x / spacing)), 0, cells_x - 1);
    int64_t cell_z = std::clamp<int64_t>(int64_t(std::floor(start.z / spacing)), 0, cells_z - 1);
    const int64_t step_x = direction.x > 0.0f ? 1 : -1;
    const int64_t step_z = direction.z > 0.0f ? 1 : -1;
    const float inv_x = std::abs(direction.x) > 1.0e-12f ? 1.0f / direction.x : 0.0f;
    const float inv_z = std::abs(direction.z) > 1.0e-12f ? 1.0f / direction.z : 0.0f;
    // The ray distance to the next cell boundary on each axis.
    const auto next_boundary = [&](int64_t cell, int64_t step, float o, float inv) -> float
    {
        if(inv == 0.0f)
        {
            return std::numeric_limits<float>::infinity();
        }
        const float boundary = float(step > 0 ? cell + 1 : cell) * spacing;
        return (boundary - o) * inv;
    };
    float t_next_x = next_boundary(cell_x, step_x, origin.x, inv_x);
    float t_next_z = next_boundary(cell_z, step_z, origin.z, inv_z);
    const float t_delta_x = inv_x != 0.0f ? spacing * std::abs(inv_x) : std::numeric_limits<float>::infinity();
    const float t_delta_z = inv_z != 0.0f ? spacing * std::abs(inv_z) : std::numeric_limits<float>::infinity();

    while(cell_x >= 0 && cell_z >= 0 && cell_x < cells_x && cell_z < cells_z)
    {
        if(!is_hole(uint32_t(cell_x), uint32_t(cell_z)))
        {
            const uint32_t x = uint32_t(cell_x);
            const uint32_t z = uint32_t(cell_z);
            const float x0 = float(x) * spacing;
            const float z0 = float(z) * spacing;
            const math::vec3 p00(x0, layout.decode_height(get_sample(x, z)), z0);
            const math::vec3 p10(x0 + spacing, layout.decode_height(get_sample(x + 1, z)), z0);
            const math::vec3 p01(x0, layout.decode_height(get_sample(x, z + 1)), z0 + spacing);
            const math::vec3 p11(x0 + spacing, layout.decode_height(get_sample(x + 1, z + 1)), z0 + spacing);
            const math::vec3 triangles[2][3] = {{p00, p01, p10}, {p11, p10, p01}};
            float best = std::numeric_limits<float>::infinity();
            math::vec3 best_normal{0.0f, 1.0f, 0.0f};
            for(const auto& triangle : triangles)
            {
                // Moeller-Trumbore, hit from either side.
                const math::vec3 edge1 = triangle[1] - triangle[0];
                const math::vec3 edge2 = triangle[2] - triangle[0];
                const math::vec3 p = math::cross(direction, edge2);
                const float det = math::dot(edge1, p);
                if(std::abs(det) < 1.0e-12f)
                {
                    continue;
                }
                const float inv_det = 1.0f / det;
                const math::vec3 s = origin - triangle[0];
                const float u = math::dot(s, p) * inv_det;
                if(u < 0.0f || u > 1.0f)
                {
                    continue;
                }
                const math::vec3 q = math::cross(s, edge1);
                const float v = math::dot(direction, q) * inv_det;
                if(v < 0.0f || u + v > 1.0f)
                {
                    continue;
                }
                const float t = math::dot(edge2, q) * inv_det;
                if(t >= t_enter && t <= t_exit && t < best)
                {
                    best = t;
                    math::vec3 normal = math::normalize(math::cross(edge1, edge2));
                    best_normal = normal.y < 0.0f ? -normal : normal;
                }
            }
            if(std::isfinite(best))
            {
                terrain_ray_hit hit;
                hit.distance = best;
                hit.position = origin + direction * best;
                hit.normal = best_normal;
                return hit;
            }
        }
        const float t_cell_exit = std::min(t_next_x, t_next_z);
        if(t_cell_exit > t_exit)
        {
            break;
        }
        if(t_next_x < t_next_z)
        {
            cell_x += step_x;
            t_next_x += t_delta_x;
        }
        else
        {
            cell_z += step_z;
            t_next_z += t_delta_z;
        }
    }
    return hpp::nullopt;
}

auto cook_box3d_height_field(const terrain_layout& layout, const terrain_tile& tile) -> std::vector<uint8_t>
{
    if(tile.atlas.empty())
    {
        return {};
    }
    const uint32_t samples = layout.tile_quads + 1;
    std::vector<float> metres(size_t(samples) * samples);
    for(uint32_t z = 0; z < samples; ++z)
    {
        for(uint32_t x = 0; x < samples; ++x)
        {
            metres[size_t(z) * samples + x] = layout.decode_height(tile.get_height(layout, x, z));
        }
    }
    // A cell's material is the layer painted most there, a hole's B3_HEIGHT_FIELD_HOLE; none at all when every cell is
    // the first layer.
    std::vector<uint8_t> materials;
    if(tile.has_holes() || !tile.control.empty())
    {
        materials.assign(size_t(layout.tile_quads) * layout.tile_quads, 0);
        for(uint32_t z = 0; z < layout.tile_quads; ++z)
        {
            for(uint32_t x = 0; x < layout.tile_quads; ++x)
            {
                const bool is_hole = tile.is_hole(layout, x, z);
                materials[size_t(z) * layout.tile_quads + x] =
                    is_hole ? uint8_t(B3_HEIGHT_FIELD_HOLE) : uint8_t(tile.get_quad_layer(layout, x, z));
            }
        }
    }
    b3HeightFieldDef def{};
    def.heights = metres.data();
    def.materialIndices = materials.empty() ? nullptr : materials.data();
    def.scale = b3Vec3{layout.sample_spacing, 1.0f, layout.sample_spacing};
    def.countX = int(samples);
    def.countZ = int(samples);
    // The whole terrain's range: every tile quantizes a height to the same number, so the seams match.
    def.globalMinimumHeight = layout.height_min;
    def.globalMaximumHeight = layout.height_max;
    def.clockwiseWinding = false;
    b3HeightFieldData* cooked = b3CreateHeightField(&def);
    if(cooked == nullptr)
    {
        return {};
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(cooked);
    std::vector<uint8_t> result(bytes, bytes + cooked->byteCount);
    b3DestroyHeightField(cooked);
    return result;
}

namespace
{
/// Whether @p tile carries what @p wanted names.
auto tile_has_contents(const terrain_tile& tile, const terrain_contents& wanted) -> bool
{
    const bool height_fields_match = tile.box3d_height_field.empty() != wanted.box3d_height_fields;
    const bool gi_matches = wanted.gi || tile.gi == nullptr;
    return height_fields_match && gi_matches;
}
} // namespace

auto match_terrain_contents(const std::shared_ptr<const terrain_data>& data, const terrain_contents& wanted)
    -> std::shared_ptr<const terrain_data>
{
    if(!data)
    {
        return nullptr;
    }
    const bool matches = std::all_of(data->tiles.begin(),
                                     data->tiles.end(),
                                     [&](const terrain_tile& tile)
                                     {
                                         return tile_has_contents(tile, wanted);
                                     });
    if(matches)
    {
        return data;
    }
    auto copy = std::make_shared<terrain_data>();
    copy->layout = data->layout;
    copy->key = data->key;
    copy->tiles = data->tiles;
    for(auto& tile : copy->tiles)
    {
        if(!wanted.box3d_height_fields)
        {
            tile.box3d_height_field.clear();
        }
        else if(tile.box3d_height_field.empty())
        {
            tile.box3d_height_field = cook_box3d_height_field(copy->layout, tile);
        }
        if(!wanted.gi)
        {
            tile.gi.reset();
        }
    }
    return copy;
}

auto save_terrain_data(const fs::path& path, const terrain_data& data) -> bool
{
    fs::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    bool saved = false;
    asset_writer::atomic_write_file(
        path,
        [&](const fs::path& temp)
        {
            std::ofstream stream(temp, std::ios::binary);
            saved = serialization::write_binary(stream,
                                                [&](ser20::oarchive_binary_t& ar)
                                                {
                                                    const uint32_t version = terrain_data::FORMAT_VERSION;
                                                    return try_save(ar, ser20::make_nvp("version", version)) &&
                                                           try_save(ar, ser20::make_nvp("terrain", data));
                                                });
        },
        ec);
    if(ec || !saved)
    {
        APPLOG_ERROR("The terrain data {0} could not be written.", path.generic_string());
        return false;
    }
    return true;
}

auto load_terrain_data(const fs::path& path) -> std::shared_ptr<terrain_data>
{
    const auto file = fs::read_readable_file(path);
    if(!file.is_found())
    {
        return nullptr;
    }
    auto data = std::make_shared<terrain_data>();
    uint32_t version = 0;
    const bool loaded = serialization::read_binary(file.data,
                                                   file.size,
                                                   [&](ser20::iarchive_binary_t& ar)
                                                   {
                                                       try_load(ar, ser20::make_nvp("version", version));
                                                       if(version != terrain_data::FORMAT_VERSION)
                                                       {
                                                           return false;
                                                       }
                                                       return try_load(ar, ser20::make_nvp("terrain", *data));
                                                   });
    if(!loaded || !data->is_complete())
    {
        return nullptr;
    }
    return data;
}

} // namespace unravel
