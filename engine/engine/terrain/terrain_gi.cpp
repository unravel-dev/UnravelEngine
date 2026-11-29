#include "terrain_gi.h"
#include "terrain_data.h"

#include <engine/rendering/mesh.h>
#include <graphics/vertex_decl.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// Quads along a tile's edge in its proxy grid, at most: what its cards are captured from.
constexpr uint32_t GI_PROXY_QUADS = 32;
/// Voxels along a tile's edge in its finest distance field.
constexpr uint32_t GI_FIELD_VOXELS = 64;

/// The heights of a tile in metres, read between its level-0 samples: the surface the field and the proxy follow.
struct tile_heights
{
    const terrain_layout& layout;
    const terrain_tile& tile;

    /// The height at tile-local @p x, @p z (metres), clamped to the tile.
    auto at(float x, float z) const -> float
    {
        const float last = float(layout.tile_quads);
        const float sx = std::clamp(x / layout.sample_spacing, 0.0f, last);
        const float sz = std::clamp(z / layout.sample_spacing, 0.0f, last);
        const auto x0 = std::min(uint32_t(sx), layout.tile_quads - 1);
        const auto z0 = std::min(uint32_t(sz), layout.tile_quads - 1);
        const float tx = sx - float(x0);
        const float tz = sz - float(z0);
        const float h00 = layout.decode_height(tile.get_height(layout, x0, z0));
        const float h10 = layout.decode_height(tile.get_height(layout, x0 + 1, z0));
        const float h01 = layout.decode_height(tile.get_height(layout, x0, z0 + 1));
        const float h11 = layout.decode_height(tile.get_height(layout, x0 + 1, z0 + 1));
        return (h00 + (h10 - h00) * tx) + ((h01 + (h11 - h01) * tx) - (h00 + (h10 - h00) * tx)) * tz;
    }
};

/**
 * The distance field of a tile with @p voxel metres a voxel, in the terrain's local space (@p corner is the tile's
 * first sample): every voxel's height above the surface measured along the slope's normal, which a heightfield gives
 * without searching triangles. Beside the tile it is the distance to the tile's edge and never solid: the ground there
 * is the neighbouring tile's, which its own field holds, and a solid beside the edge would stand over that ground where
 * it falls away.
 */
auto make_tile_field(const tile_heights& heights, const math::vec3& corner, float voxel, float low, float high) -> mesh_sdf
{
    const float size = heights.layout.get_tile_size();
    mesh_sdf field;
    field.voxel_size = voxel;
    field.surface_bounds = math::bbox(corner + math::vec3(0.0f, low, 0.0f), corner + math::vec3(size, high, size));
    const float padding = mesh_sdf::encode_range * voxel;
    const math::vec3 extent = field.surface_bounds.max - field.surface_bounds.min + math::vec3(2.0f * padding);
    const float brick_extent = voxel * float(mesh_sdf::brick_size);
    field.brick_dim = math::uvec3(uint32_t(std::ceil(extent.x / brick_extent)),
                                  std::max(1u, uint32_t(std::ceil(extent.y / brick_extent))),
                                  uint32_t(std::ceil(extent.z / brick_extent)));
    field.grid_dim = field.brick_dim * mesh_sdf::brick_size;
    const math::vec3 minimum = field.surface_bounds.min - math::vec3(padding);
    field.bounds = math::bbox(minimum, minimum + math::vec3(field.grid_dim) * voxel);

    // The height and slope of every voxel column, the border columns included (index + 1).
    const uint32_t columns_x = field.grid_dim.x + 2;
    const uint32_t columns_z = field.grid_dim.z + 2;
    std::vector<float> column_height(size_t(columns_x) * columns_z);
    std::vector<float> column_slope(column_height.size());
    std::vector<float> column_offset(column_height.size());
    const float step = heights.layout.sample_spacing;
    for(uint32_t cz = 0; cz < columns_z; ++cz)
    {
        for(uint32_t cx = 0; cx < columns_x; ++cx)
        {
            const float x = minimum.x + (float(cx) - 0.5f) * voxel - corner.x;
            const float z = minimum.z + (float(cz) - 0.5f) * voxel - corner.z;
            const float qx = std::clamp(x, 0.0f, size);
            const float qz = std::clamp(z, 0.0f, size);
            const float h = heights.at(qx, qz);
            const float gx = (heights.at(qx + step, qz) - heights.at(qx - step, qz)) / (2.0f * step);
            const float gz = (heights.at(qx, qz + step) - heights.at(qx, qz - step)) / (2.0f * step);
            const size_t index = size_t(cz) * columns_x + cx;
            column_height[index] = h;
            column_slope[index] = 1.0f / std::sqrt(1.0f + gx * gx + gz * gz);
            column_offset[index] = std::sqrt((x - qx) * (x - qx) + (z - qz) * (z - qz));
        }
    }
    // The distance in voxels at voxel (x, y, z) of the grid, -1 to grid_dim on each axis.
    const auto distance_at = [&](int x, int y, int z)
    {
        const size_t column = size_t(z + 1) * columns_x + size_t(x + 1);
        const float position_y = minimum.y + (float(y) + 0.5f) * voxel;
        const float vertical = (position_y - column_height[column]) * column_slope[column];
        const float sideways = column_offset[column];
        const float distance = sideways > 0.0f ? std::sqrt(sideways * sideways + vertical * vertical) : vertical;
        return distance / voxel;
    };

    const uint32_t brick_count = field.brick_dim.x * field.brick_dim.y * field.brick_dim.z;
    field.indirection.resize(brick_count);
    const int brick = int(mesh_sdf::brick_size);
    const int stride = int(mesh_sdf::brick_stride);
    std::vector<uint8_t> voxels(mesh_sdf::brick_voxel_count);
    uint32_t stored = 0;
    for(uint32_t bz = 0; bz < field.brick_dim.z; ++bz)
    {
        for(uint32_t by = 0; by < field.brick_dim.y; ++by)
        {
            for(uint32_t bx = 0; bx < field.brick_dim.x; ++bx)
            {
                float nearest = std::numeric_limits<float>::max();
                bool has_inside = false;
                bool has_outside = false;
                for(int lz = 0; lz < stride; ++lz)
                {
                    for(int ly = 0; ly < stride; ++ly)
                    {
                        for(int lx = 0; lx < stride; ++lx)
                        {
                            const int gx = int(bx) * brick + lx - 1;
                            const int gy = int(by) * brick + ly - 1;
                            const int gz = int(bz) * brick + lz - 1;
                            const float distance = distance_at(gx, gy, gz);
                            voxels[size_t(lx + ly * stride + lz * stride * stride)] = encode_sdf_distance(distance);
                            const bool is_interior = lx > 0 && ly > 0 && lz > 0 && lx <= brick && ly <= brick && lz <= brick;
                            if(is_interior)
                            {
                                nearest = std::min(nearest, std::abs(distance));
                                has_inside = has_inside || distance < 0.0f;
                                has_outside = has_outside || distance >= 0.0f;
                            }
                        }
                    }
                }
                const uint32_t index = bx + by * field.brick_dim.x + bz * field.brick_dim.x * field.brick_dim.y;
                if(nearest < mesh_sdf::encode_range || (has_inside && has_outside))
                {
                    field.indirection[index] = make_sdf_surface_entry(stored++);
                    field.brick_voxels.insert(field.brick_voxels.end(), voxels.begin(), voxels.end());
                    continue;
                }
                // A conservative distance for the whole brick: the nearest voxel centre's less the reach to a corner.
                const auto empty = uint32_t(std::max(0.0f, std::floor(nearest - 1.0f)));
                field.indirection[index] = make_sdf_empty_entry(empty, has_inside);
            }
        }
    }
    return field;
}
} // namespace

auto bake_terrain_tile_gi(const terrain_layout& layout, const terrain_tile& tile, uint32_t tile_x, uint32_t tile_z)
    -> std::shared_ptr<const terrain_tile_gi>
{
    if(tile.atlas.empty())
    {
        return nullptr;
    }
    const tile_heights heights{layout, tile};
    const float size = layout.get_tile_size();
    const math::vec3 corner(float(tile_x) * size, 0.0f, float(tile_z) * size);
    auto gi = std::make_shared<terrain_tile_gi>();

    // The proxy grid, which also gives the height range the fields cover.
    const uint32_t quads = std::min(GI_PROXY_QUADS, layout.tile_quads);
    const uint32_t row = quads + 1;
    const float spacing = size / float(quads);
    float low = std::numeric_limits<float>::max();
    float high = std::numeric_limits<float>::lowest();
    gi->proxy.positions.reserve(size_t(row) * row);
    for(uint32_t z = 0; z < row; ++z)
    {
        for(uint32_t x = 0; x < row; ++x)
        {
            const float h = heights.at(float(x) * spacing, float(z) * spacing);
            low = std::min(low, h);
            high = std::max(high, h);
            gi->proxy.positions.push_back(corner + math::vec3(float(x) * spacing, h, float(z) * spacing));
        }
    }
    // The finer samples between the proxy's reach past its heights: the field covers every one of them.
    for(uint32_t z = 0; z <= layout.tile_quads; ++z)
    {
        for(uint32_t x = 0; x <= layout.tile_quads; ++x)
        {
            const float h = layout.decode_height(tile.get_height(layout, x, z));
            low = std::min(low, h);
            high = std::max(high, h);
        }
    }
    // Triangles split along the diagonal from (1, 0) to (0, 1), clockwise from above, as the terrain draws them.
    gi->proxy.indices.reserve(size_t(quads) * quads * 6);
    for(uint32_t z = 0; z < quads; ++z)
    {
        for(uint32_t x = 0; x < quads; ++x)
        {
            const uint32_t v00 = z * row + x;
            const uint32_t v10 = v00 + 1;
            const uint32_t v01 = v00 + row;
            const uint32_t v11 = v01 + 1;
            gi->proxy.indices.insert(gi->proxy.indices.end(), {v00, v01, v10, v11, v10, v01});
        }
    }
    gi->proxy.bounds = math::bbox(corner + math::vec3(0.0f, low, 0.0f), corner + math::vec3(size, high, size));

    const float voxel = size / float(GI_FIELD_VOXELS);
    for(uint32_t mip = 0; mip < mesh_sdf::mip_count; ++mip)
    {
        gi->fields.push_back(make_tile_field(heights, corner, voxel * float(1u << mip), low, high));
    }
    // One card looking down over the whole tile: from above a heightfield shows all of its surface, so the surfel
    // search a mesh's cards come from would find this one card.
    const float margin = voxel;
    gi->cards.bounds = math::bbox(gi->proxy.bounds.min - math::vec3(margin), gi->proxy.bounds.max + math::vec3(margin));
    gi_card top;
    top.origin = gi->cards.bounds.get_center();
    const math::vec3 half = gi->cards.bounds.get_extents();
    top.axis_x = math::vec3(1.0f, 0.0f, 0.0f);
    top.axis_y = math::vec3(0.0f, 0.0f, -1.0f);
    top.axis_z = math::vec3(0.0f, 1.0f, 0.0f);
    top.extent = math::vec3(half.x, half.z, half.y);
    top.direction = 3;
    gi->cards.cards.push_back(top);
    return gi;
}

auto make_terrain_gi_mesh(const terrain_data& data) -> std::shared_ptr<mesh>
{
    const terrain_layout& layout = data.layout;
    mesh::load_data load;
    load.vertex_format = gfx::mesh_vertex::get_layout();
    const auto& format = load.vertex_format;
    const float tile_size = layout.get_tile_size();
    for(uint32_t index = 0; index < uint32_t(data.tiles.size()); ++index)
    {
        const auto& gi = data.tiles[index].gi;
        if(!gi || gi->fields.empty())
        {
            return nullptr;
        }
        const auto& proxy = gi->proxy;
        const auto row = uint32_t(std::lround(std::sqrt(double(proxy.positions.size()))));
        mesh::submesh submesh;
        submesh.data_group_id = 0;
        submesh.vertex_start = load.vertex_count;
        submesh.vertex_count = uint32_t(proxy.positions.size());
        submesh.face_start = load.triangle_count;
        submesh.face_count = uint32_t(proxy.indices.size() / 3);
        submesh.bbox = proxy.bounds;
        const math::vec2 tile_corner(float(index % layout.tiles_x) * tile_size, float(index / layout.tiles_x) * tile_size);
        load.vertex_data.resize(size_t(load.vertex_count + submesh.vertex_count) * format.getStride());
        for(uint32_t v = 0; v < submesh.vertex_count; ++v)
        {
            const math::vec3& position = proxy.positions[v];
            // The normal from the neighbouring grid points.
            const uint32_t x = v % row;
            const uint32_t z = v / row;
            const auto& left = proxy.positions[z * row + (x > 0 ? x - 1 : x)];
            const auto& right = proxy.positions[z * row + std::min(x + 1, row - 1)];
            const auto& back = proxy.positions[(z > 0 ? z - 1 : z) * row + x];
            const auto& front = proxy.positions[std::min(z + 1, row - 1) * row + x];
            const math::vec3 normal = math::normalize(math::cross(front - back, right - left));
            const math::vec3 tangent = math::normalize(right - left);
            // Along +z, as the terrain's own (vs_terrain.eshader): the layers' normal maps read the same way on both.
            const math::vec3 bitangent = math::normalize(math::cross(tangent, normal));
            const float position_values[4] = {position.x, position.y, position.z, 1.0f};
            const float normal_values[4] = {normal.x, normal.y, normal.z, 0.0f};
            const float tangent_values[4] = {tangent.x, tangent.y, tangent.z, 0.0f};
            const float bitangent_values[4] = {bitangent.x, bitangent.y, bitangent.z, 0.0f};
            const float uv_values[4] = {position.x - tile_corner.x, position.z - tile_corner.y, 0.0f, 0.0f};
            const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            const uint32_t vertex = load.vertex_count + v;
            auto* vertices = load.vertex_data.data();
            bgfx::vertexPack(position_values, false, bgfx::Attrib::Position, format, vertices, vertex);
            bgfx::vertexPack(normal_values, true, bgfx::Attrib::Normal, format, vertices, vertex);
            bgfx::vertexPack(tangent_values, true, bgfx::Attrib::Tangent, format, vertices, vertex);
            bgfx::vertexPack(bitangent_values, true, bgfx::Attrib::Bitangent, format, vertices, vertex);
            bgfx::vertexPack(uv_values, false, bgfx::Attrib::TexCoord0, format, vertices, vertex);
            bgfx::vertexPack(white, false, bgfx::Attrib::Color0, format, vertices, vertex);
            bgfx::vertexPack(uv_values, false, bgfx::Attrib::TexCoord1, format, vertices, vertex);
        }
        for(size_t t = 0; t + 2 < proxy.indices.size(); t += 3)
        {
            mesh::triangle triangle;
            triangle.indices = {load.vertex_count + proxy.indices[t],
                                load.vertex_count + proxy.indices[t + 1],
                                load.vertex_count + proxy.indices[t + 2]};
            load.triangle_data.push_back(triangle);
        }
        load.vertex_count += submesh.vertex_count;
        load.triangle_count += submesh.face_count;
        load.submeshes.push_back(submesh);
        load.bbox.add_point(proxy.bounds.min);
        load.bbox.add_point(proxy.bounds.max);
        load.submesh_sdfs.push_back(gi->fields.front());
        load.submesh_sdf_coarse_mips.emplace_back(gi->fields.begin() + 1, gi->fields.end());
        load.submesh_cards.push_back(gi->cards);
    }
    if(load.submeshes.empty())
    {
        return nullptr;
    }
    load.material_count = 1;
    auto result = std::make_shared<mesh>();
    if(!result->load_mesh(std::move(load), true))
    {
        return nullptr;
    }
    return result;
}

} // namespace unravel
