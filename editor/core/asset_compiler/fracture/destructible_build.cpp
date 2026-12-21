#include "destructible_build.h"
#include "fracture_geometry.h"

#include <engine/physics/backend/box3d/box3d_hull.h>
#include <engine/rendering/gi/gi_mesh_cards.h>
#include <engine/rendering/gi/mesh_sdf_baker.h>
#include <engine/rendering/gi/mesh_sdf_source.h>

#include <concurrency/parallel.h>

#include <graphics/graphics.h>
#include <graphics/vertex_decl.h>
#include <math/transform.hpp>

#include <box3d/collision.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <memory>
#include <numeric>

namespace unravel::fracture
{
// Named, not anonymous: a unity build joins sources and their anonymous namespaces.
namespace destructible_build_detail
{

using hull_ptr = std::unique_ptr<b3HullData, void (*)(b3HullData*)>;

auto read_attribute(const bgfx::VertexLayout& layout,
                    bgfx::Attrib::Enum attribute,
                    const std::uint8_t* data,
                    std::uint32_t index,
                    const math::vec4& fallback) -> math::vec4
{
    if(!layout.has(attribute))
    {
        return fallback;
    }
    float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    bgfx::vertexUnpack(values, attribute, layout, data, index);
    return {values[0], values[1], values[2], values[3]};
}

auto safe_normalize(const math::vec3& value, const math::vec3& fallback) -> math::vec3
{
    const float length = math::length(value);
    return length > 1e-12f ? value / length : fallback;
}

/// The vertex @p index of the submesh read through @p node, which places it in the model's space.
auto read_vertex(const bgfx::VertexLayout& layout,
                 const std::uint8_t* data,
                 std::uint32_t index,
                 const math::mat4& node,
                 const math::mat3& normal_matrix) -> vertex
{
    vertex made;
    const auto position = read_attribute(layout, bgfx::Attrib::Position, data, index, math::vec4(0.0f));
    made.position = math::vec3(node * math::vec4(math::vec3(position), 1.0f));
    const auto normal = math::vec3(read_attribute(layout, bgfx::Attrib::Normal, data, index, math::vec4(0, 1, 0, 0)));
    made.normal = safe_normalize(normal_matrix * normal, math::vec3(0.0f, 1.0f, 0.0f));
    const auto tangent = math::vec3(read_attribute(layout, bgfx::Attrib::Tangent, data, index, math::vec4(1, 0, 0, 0)));
    const auto bitangent =
        math::vec3(read_attribute(layout, bgfx::Attrib::Bitangent, data, index, math::vec4(0, 0, 1, 0)));
    const auto placed_tangent = safe_normalize(math::mat3(node) * tangent, math::vec3(1.0f, 0.0f, 0.0f));
    const auto placed_bitangent = safe_normalize(math::mat3(node) * bitangent, math::vec3(0.0f, 0.0f, 1.0f));
    const float sign = math::dot(math::cross(made.normal, placed_tangent), placed_bitangent) < 0.0f ? -1.0f : 1.0f;
    made.tangent = math::vec4(placed_tangent, sign);
    const auto uv0 = read_attribute(layout, bgfx::Attrib::TexCoord0, data, index, math::vec4(0.0f));
    made.uv0 = math::vec2(uv0);
    made.uv1 = layout.has(bgfx::Attrib::TexCoord1)
                   ? math::vec2(read_attribute(layout, bgfx::Attrib::TexCoord1, data, index, math::vec4(0.0f)))
                   : made.uv0;
    made.color = read_attribute(layout, bgfx::Attrib::Color0, data, index, math::vec4(1.0f));
    return made;
}

/// Copies @p hull's bytes into @p blob on a 16-byte boundary: they start at @p offset and take @p size bytes.
void store_hull_bytes(const b3HullData& hull,
                      std::vector<std::uint8_t>& blob,
                      std::uint32_t& offset,
                      std::uint32_t& size)
{
    const std::size_t start = (blob.size() + 15u) & ~std::size_t(15u);
    blob.resize(start + std::size_t(hull.byteCount), 0);
    std::memcpy(blob.data() + start, &hull, std::size_t(hull.byteCount));
    offset = std::uint32_t(start);
    size = std::uint32_t(hull.byteCount);
}

/// Appends @p hull's corners to @p points: they start at @p first and number @p count.
void store_hull_points(const b3HullData& hull,
                       std::vector<math::vec3>& points,
                       std::uint32_t& first,
                       std::uint32_t& count)
{
    const auto* corners = b3GetHullPoints(&hull);
    first = std::uint32_t(points.size());
    count = std::uint32_t(hull.vertexCount);
    for(int i = 0; i < hull.vertexCount; ++i)
    {
        points.emplace_back(corners[i].x, corners[i].y, corners[i].z);
    }
}

auto make_hull(const std::vector<math::vec3>& points) -> hull_ptr
{
    if(points.size() < 4)
    {
        return {nullptr, &b3DestroyHull};
    }
    std::vector<b3Vec3> corners;
    corners.reserve(points.size());
    for(const auto& point : points)
    {
        corners.push_back(b3Vec3{point.x, point.y, point.z});
    }
    return {box3d::create_hull_within_limits(corners.data(), int(corners.size())), &b3DestroyHull};
}

/// How many chunks the pieces of @p cut make.
auto count_chunks(const result& cut) -> std::uint32_t
{
    std::uint32_t chunk_count = 0;
    for(const auto& item : cut.pieces)
    {
        chunk_count = std::max(chunk_count, item.chunk + 1);
    }
    return chunk_count;
}

/// A GI part while the compile splits them: its pieces of the cut, the longest side of the box around them at the cut
/// scale and which side that is, and once split its two halves.
struct gi_split_part
{
    std::vector<std::uint32_t> pieces;
    float extent{0.0f};
    int axis{0};
    /// The lower half; the upper one follows it. UINT32_MAX while the part is whole.
    std::uint32_t first_child{UINT32_MAX};
};

/// The GI part of @p pieces, in cut order, measured at @p scale.
auto make_split_part(const result& cut, std::vector<std::uint32_t> pieces, const math::vec3& scale) -> gi_split_part
{
    math::bbox bounds;
    for(const auto p : pieces)
    {
        bounds.add_point(cut.pieces[p].bounds_min);
        bounds.add_point(cut.pieces[p].bounds_max);
    }
    gi_split_part part;
    part.pieces = std::move(pieces);
    const math::vec3 size = bounds.get_dimensions() * scale;
    part.axis = largest_axis(size);
    part.extent = size[part.axis];
    return part;
}

/// The unsplit part of @p parts to split next: the widest that is wider than GI_PART_SIZE and holds more than one
/// piece; npos for none.
auto find_part_to_split(const std::vector<gi_split_part>& parts) -> std::size_t
{
    std::size_t widest = std::numeric_limits<std::size_t>::max();
    float widest_extent = GI_PART_SIZE;
    for(std::size_t i = 0; i < parts.size(); ++i)
    {
        const auto& part = parts[i];
        if(part.first_child == UINT32_MAX && part.pieces.size() > 1 && part.extent > widest_extent)
        {
            widest = i;
            widest_extent = part.extent;
        }
    }
    return widest;
}

/// Adds the halves of @p parts[index], split at the median of its pieces' centres along its longest side.
void split_gi_part(const result& cut, std::vector<gi_split_part>& parts, std::size_t index, const math::vec3& scale)
{
    auto pieces = parts[index].pieces;
    const int axis = parts[index].axis;
    const auto center = [&](std::uint32_t p)
    {
        return (cut.pieces[p].bounds_min[axis] + cut.pieces[p].bounds_max[axis]) * 0.5f;
    };
    std::sort(pieces.begin(),
              pieces.end(),
              [&](std::uint32_t a, std::uint32_t b)
              {
                  return center(a) < center(b) || (center(a) == center(b) && a < b);
              });
    const auto middle = pieces.begin() + std::ptrdiff_t(pieces.size() / 2);
    std::vector<std::uint32_t> lower(pieces.begin(), middle);
    std::vector<std::uint32_t> upper(middle, pieces.end());
    std::sort(lower.begin(), lower.end());
    std::sort(upper.begin(), upper.end());
    parts[index].first_child = std::uint32_t(parts.size());
    parts.push_back(make_split_part(cut, std::move(lower), scale));
    parts.push_back(make_split_part(cut, std::move(upper), scale));
}

/**
 * @brief The GI parts of @p cut as a tree: a part per chunk, in chunk order, split in halves at the median of its
 * pieces' centres along its longest side, the widest first, until every unsplit part is at most GI_PART_SIZE at
 * @p scale or one piece, or MAX_GI_PARTS are unsplit. A part's halves come after it, side by side.
 */
auto make_gi_parts(const result& cut, const math::vec3& scale) -> std::vector<gi_split_part>
{
    std::vector<std::vector<std::uint32_t>> chunk_pieces(count_chunks(cut));
    for(std::uint32_t p = 0; p < cut.pieces.size(); ++p)
    {
        chunk_pieces[cut.pieces[p].chunk].push_back(p);
    }
    std::vector<gi_split_part> parts;
    for(auto& pieces : chunk_pieces)
    {
        parts.push_back(make_split_part(cut, std::move(pieces), scale));
    }
    // Each split turns one unsplit part into two.
    for(std::size_t unsplit = parts.size(); unsplit < MAX_GI_PARTS; ++unsplit)
    {
        const std::size_t widest = find_part_to_split(parts);
        if(widest >= parts.size())
        {
            break;
        }
        split_gi_part(cut, parts, widest, scale);
    }
    return parts;
}

/// The order of the pieces grouped by chunk, keeping their order inside a chunk.
auto order_by_chunk(const result& cut) -> std::vector<std::uint32_t>
{
    std::vector<std::uint32_t> order(cut.pieces.size());
    std::iota(order.begin(), order.end(), std::uint32_t(0));
    std::stable_sort(order.begin(),
                     order.end(),
                     [&](std::uint32_t a, std::uint32_t b)
                     {
                         return cut.pieces[a].chunk < cut.pieces[b].chunk;
                     });
    return order;
}

/// Where each piece of the cut goes in the built asset: the inverse of @p order.
auto invert_order(const std::vector<std::uint32_t>& order) -> std::vector<std::uint32_t>
{
    std::vector<std::uint32_t> new_index(order.size());
    for(std::uint32_t p = 0; p < order.size(); ++p)
    {
        new_index[order[p]] = p;
    }
    return new_index;
}

/**
 * @brief Fills out's pieces from the cut's in @p order: mass, bounds and Box3D hull, the hull's bytes into @p blob and
 * its corners into out.hull_points, and the bounds of all pieces. A piece the cut could not close weighs what its hull
 * holds. Returns each piece's hull, null for a piece too flat for one.
 */
auto build_pieces(const result& cut,
                  const std::vector<std::uint32_t>& order,
                  std::vector<std::uint8_t>& blob,
                  destructible& out) -> std::vector<hull_ptr>
{
    out.pieces.assign(order.size(), {});
    out.hull_points.clear();
    std::vector<hull_ptr> hulls;
    hulls.reserve(order.size());
    math::vec3 low(std::numeric_limits<float>::max());
    math::vec3 high(-std::numeric_limits<float>::max());
    for(std::uint32_t p = 0; p < order.size(); ++p)
    {
        const auto& item = cut.pieces[order[p]];
        auto& made = out.pieces[p];
        made.center_of_mass = item.center_of_mass;
        made.volume = item.volume;
        made.bounds_min = item.bounds_min;
        made.bounds_max = item.bounds_max;
        auto hull = make_hull(item.hull_points);
        if(hull)
        {
            store_hull_bytes(*hull, blob, made.hull_offset, made.hull_size);
            store_hull_points(*hull, out.hull_points, made.first_hull_point, made.hull_point_count);
            if(!item.closed || item.volume <= 0.0f)
            {
                made.volume = hull->volume;
                made.center_of_mass = math::vec3(hull->center.x, hull->center.y, hull->center.z);
            }
        }
        low = math::min(low, made.bounds_min);
        high = math::max(high, made.bounds_max);
        hulls.push_back(std::move(hull));
    }
    out.bounds_min = low;
    out.bounds_max = high;
    return hulls;
}

/// Fills out's bonds from the cut's, their pieces renumbered by @p new_index, and each piece's list of its bonds.
void build_bonds(const result& cut, const std::vector<std::uint32_t>& new_index, destructible& out)
{
    out.bonds.clear();
    out.bonds.reserve(cut.bonds.size());
    for(const auto& item : cut.bonds)
    {
        destructible_bond made;
        made.a = new_index[item.a];
        made.b = new_index[item.b];
        made.area = item.area;
        made.centroid = item.centroid;
        made.normal = item.normal;
        if(made.a > made.b)
        {
            std::swap(made.a, made.b);
            made.normal = -made.normal;
        }
        out.bonds.push_back(made);
    }
    std::sort(out.bonds.begin(),
              out.bonds.end(),
              [](const destructible_bond& left, const destructible_bond& right)
              {
                  return std::tie(left.a, left.b) < std::tie(right.a, right.b);
              });

    std::vector<std::uint32_t> counts(out.pieces.size(), 0);
    for(const auto& item : out.bonds)
    {
        ++counts[item.a];
        ++counts[item.b];
    }
    std::uint32_t next = 0;
    for(std::size_t p = 0; p < out.pieces.size(); ++p)
    {
        out.pieces[p].first_bond = next;
        out.pieces[p].bond_count = 0;
        next += counts[p];
    }
    out.piece_bonds.assign(next, 0);
    for(std::uint32_t b = 0; b < out.bonds.size(); ++b)
    {
        for(const auto end : {out.bonds[b].a, out.bonds[b].b})
        {
            auto& piece = out.pieces[end];
            out.piece_bonds[piece.first_bond + piece.bond_count++] = b;
        }
    }
}

/// The corners of the hulls of chunk @p item's pieces.
auto get_chunk_points(const destructible& asset, const destructible_chunk& item) -> std::vector<math::vec3>
{
    std::vector<math::vec3> points;
    for(std::uint32_t p = item.first_piece; p < item.first_piece + item.piece_count; ++p)
    {
        const auto& piece = asset.pieces[p];
        const auto first = asset.hull_points.begin() + std::ptrdiff_t(piece.first_hull_point);
        points.insert(points.end(), first, first + std::ptrdiff_t(piece.hull_point_count));
    }
    return points;
}

/// The volume of chunk @p item's pieces.
auto get_chunk_volume(const destructible& asset, const destructible_chunk& item) -> float
{
    float volume = 0.0f;
    for(std::uint32_t p = item.first_piece; p < item.first_piece + item.piece_count; ++p)
    {
        volume += asset.pieces[p].volume;
    }
    return volume;
}

/// Whether @p hull is close enough to chunk @p item's pieces to collide in their place (MAX_CHUNK_HULL_GROWTH).
auto is_hull_close_to_chunk(const b3HullData& hull, const destructible& asset, const destructible_chunk& item) -> bool
{
    return hull.volume <= MAX_CHUNK_HULL_GROWTH * get_chunk_volume(asset, item);
}

/**
 * @brief Fills out's chunks: each one range of out's pieces, which @p order groups by chunk, and with more than one
 * chunk the Box3D hull around each chunk's piece hulls, its bytes into @p blob. A chunk whose hull is much larger than
 * its pieces gets none: its pieces collide on their own hulls.
 */
void build_chunks(const result& cut,
                  const std::vector<std::uint32_t>& order,
                  std::vector<std::uint8_t>& blob,
                  destructible& out)
{
    out.chunks.assign(count_chunks(cut), {});
    for(std::uint32_t p = 0; p < order.size(); ++p)
    {
        auto& item = out.chunks[cut.pieces[order[p]].chunk];
        if(item.piece_count == 0)
        {
            item.first_piece = p;
        }
        ++item.piece_count;
    }
    if(out.chunks.size() < 2)
    {
        return;
    }
    for(auto& item : out.chunks)
    {
        auto hull = make_hull(get_chunk_points(out, item));
        if(hull && is_hull_close_to_chunk(*hull, out, item))
        {
            store_hull_bytes(*hull, blob, item.hull_offset, item.hull_size);
        }
    }
}

/// Fills out's compound: the whole object's collision, every piece hull in one compound at the recipe's cut scale,
/// the scale the model is drawn at.
void build_compound(const std::vector<hull_ptr>& piece_hulls, destructible& out)
{
    std::vector<const b3HullData*> hulls;
    hulls.reserve(piece_hulls.size());
    for(const auto& hull : piece_hulls)
    {
        hulls.push_back(hull.get());
    }
    const math::vec3 scale = out.recipe.get_cut_scale();
    const auto compound = box3d::make_piece_compound_bytes(hulls.data(),
                                                           std::uint32_t(hulls.size()),
                                                           b3Vec3{scale.x, scale.y, scale.z});
    out.compound_bytes.assign(compound.data(), compound.size());
}

/// Packs @p vertices into @p data as the mesh vertex layout.
void pack_vertices(const std::vector<vertex>& vertices, mesh::load_data& data)
{
    data.vertex_format = gfx::mesh_vertex::get_layout();
    data.vertex_count = std::uint32_t(vertices.size());
    data.vertex_data.assign(std::size_t(data.vertex_count) * data.vertex_format.getStride(), 0);
    auto* bytes = data.vertex_data.data();
    for(std::uint32_t i = 0; i < data.vertex_count; ++i)
    {
        const auto& item = vertices[i];
        const float position[4] = {item.position.x, item.position.y, item.position.z, 1.0f};
        const float normal[4] = {item.normal.x, item.normal.y, item.normal.z, 0.0f};
        const auto bitangent_vector = math::cross(item.normal, math::vec3(item.tangent)) * item.tangent.w;
        const float tangent[4] = {item.tangent.x, item.tangent.y, item.tangent.z, 0.0f};
        const float bitangent[4] = {bitangent_vector.x, bitangent_vector.y, bitangent_vector.z, 0.0f};
        const float uv0[4] = {item.uv0.x, item.uv0.y, 0.0f, 0.0f};
        const float uv1[4] = {item.uv1.x, item.uv1.y, 0.0f, 0.0f};
        const float color[4] = {item.color.x, item.color.y, item.color.z, item.color.w};
        bgfx::vertexPack(position, false, bgfx::Attrib::Position, data.vertex_format, bytes, i);
        bgfx::vertexPack(normal, true, bgfx::Attrib::Normal, data.vertex_format, bytes, i);
        bgfx::vertexPack(tangent, true, bgfx::Attrib::Tangent, data.vertex_format, bytes, i);
        bgfx::vertexPack(bitangent, true, bgfx::Attrib::Bitangent, data.vertex_format, bytes, i);
        bgfx::vertexPack(uv0, false, bgfx::Attrib::TexCoord0, data.vertex_format, bytes, i);
        bgfx::vertexPack(color, false, bgfx::Attrib::Color0, data.vertex_format, bytes, i);
        bgfx::vertexPack(uv1, false, bgfx::Attrib::TexCoord1, data.vertex_format, bytes, i);
    }
    data.has_vertex_colors = true;
    data.uv_set_count = 2;
}

/// The pieces mesh: per material slot, every piece's vertices of that slot together, so a submesh's vertices are one
/// range. Each piece is a bone with an identity bind pose.
auto build_pieces_mesh(const result& cut,
                       const std::vector<std::uint32_t>& order,
                       std::uint32_t slot_count,
                       std::vector<hpp::uuid> default_material_uids) -> mesh::load_data
{
    mesh::load_data data;
    std::size_t total_vertices = 0;
    for(const auto& item : cut.pieces)
    {
        total_vertices += item.vertices.size();
    }
    std::vector<vertex> vertices;
    vertices.reserve(total_vertices);
    std::vector<std::uint32_t> vertex_piece;
    vertex_piece.reserve(total_vertices);

    std::vector<skin_bind_data::bone_influence> bones(order.size());
    for(std::size_t p = 0; p < order.size(); ++p)
    {
        bones[p].bone_id = "piece_" + std::to_string(p);
    }

    math::bbox all_bounds;
    std::vector<std::uint32_t> remap;
    for(std::uint32_t slot = 0; slot < slot_count; ++slot)
    {
        mesh::submesh submesh;
        submesh.data_group_id = slot;
        submesh.skinned = true;
        submesh.vertex_start = std::int32_t(vertices.size());
        submesh.face_start = std::int32_t(data.triangle_data.size());
        for(std::uint32_t p = 0; p < order.size(); ++p)
        {
            const auto& item = cut.pieces[order[p]];
            remap.assign(item.vertices.size(), UINT32_MAX);
            for(std::size_t t = 0; t < item.triangle_materials.size(); ++t)
            {
                if(item.triangle_materials[t] != slot)
                {
                    continue;
                }
                mesh::triangle triangle;
                triangle.data_group_id = slot;
                for(std::size_t k = 0; k < 3; ++k)
                {
                    const auto local = item.indices[t * 3 + k];
                    if(remap[local] == UINT32_MAX)
                    {
                        remap[local] = std::uint32_t(vertices.size());
                        vertices.push_back(item.vertices[local]);
                        vertex_piece.push_back(p);
                        bones[p].influences.push_back({remap[local], 1.0f});
                        bones[p].bounds.add_point(item.vertices[local].position);
                        submesh.bbox.add_point(item.vertices[local].position);
                        all_bounds.add_point(item.vertices[local].position);
                    }
                    triangle.indices[k] = remap[local];
                }
                data.triangle_data.push_back(triangle);
            }
        }
        submesh.vertex_count = std::uint32_t(vertices.size()) - std::uint32_t(submesh.vertex_start);
        submesh.face_count = std::uint32_t(data.triangle_data.size()) - std::uint32_t(submesh.face_start);
        if(submesh.face_count > 0)
        {
            data.submeshes.push_back(submesh);
        }
    }

    pack_vertices(vertices, data);
    data.triangle_count = std::uint32_t(data.triangle_data.size());
    data.material_count = slot_count;
    data.bbox = all_bounds;
    data.default_material_uids = std::move(default_material_uids);
    data.default_material_uids.resize(slot_count);
    for(auto& bone : bones)
    {
        data.skin_data.add_bone(bone);
    }
    return data;
}

/// Fills out's pieces mesh in @p order, with the slot after the model's for the faces the cut opened, and skins it
/// for drawing. False when it cannot be skinned.
auto build_mesh(const result& cut,
                const source_mesh& source,
                const std::vector<std::uint32_t>& order,
                const std::vector<hpp::uuid>& default_material_uids,
                destructible& out) -> bool
{
    out.interior_slot = source.material_count;
    out.pieces_mesh_data = build_pieces_mesh(cut, order, source.material_count + 1, default_material_uids);
    return mesh::apply_skin_to_load_data(out.pieces_mesh_data);
}

/// The GI parts mesh and the asset's GI parts as the compile lays them out, leaf after leaf, from @ref parts.
struct gi_layout
{
    const result& cut;
    const std::vector<gi_split_part>& parts;
    /// Where each piece of the cut went in the asset.
    const std::vector<std::uint32_t>& new_index;
    math::vec3 cut_scale{1.0f};
    std::uint32_t slot_count{1};
    mesh::load_data gi_mesh;
    std::vector<vertex> vertices;
    std::vector<destructible_gi_part> gi_parts;
    std::vector<std::uint32_t> gi_part_pieces;
};

/**
 * @brief Appends unsplit part @p i: its pieces, and their vertices and triangles stretched by the cut scale, after the
 * ones laid out before. Adds to @p areas how much of its surface each material slot covers.
 */
void append_gi_leaf(gi_layout& layout, std::uint32_t i, std::vector<float>& areas)
{
    auto& data = layout.gi_mesh;
    auto& submesh = data.submeshes[i];
    const auto& pieces = layout.parts[i].pieces;
    layout.gi_parts[i] = {std::uint32_t(layout.gi_part_pieces.size()), std::uint32_t(pieces.size())};
    submesh.vertex_start = std::int32_t(layout.vertices.size());
    submesh.face_start = std::int32_t(data.triangle_data.size());
    for(const auto p : pieces)
    {
        layout.gi_part_pieces.push_back(layout.new_index[p]);
        const auto& item = layout.cut.pieces[p];
        const auto first_vertex = std::uint32_t(layout.vertices.size());
        for(const auto& corner : item.vertices)
        {
            layout.vertices.push_back(scale_vertex(corner, layout.cut_scale));
            submesh.bbox.add_point(layout.vertices.back().position);
        }
        for(std::size_t t = 0; t < item.triangle_materials.size(); ++t)
        {
            mesh::triangle triangle;
            triangle.data_group_id = std::min(item.triangle_materials[t], layout.slot_count - 1);
            for(std::size_t k = 0; k < 3; ++k)
            {
                triangle.indices[k] = first_vertex + item.indices[t * 3 + k];
            }
            const auto& a = layout.vertices[triangle.indices[0]].position;
            const auto& b = layout.vertices[triangle.indices[1]].position;
            const auto& c = layout.vertices[triangle.indices[2]].position;
            areas[triangle.data_group_id] += math::length(math::cross(b - a, c - a));
            data.triangle_data.push_back(triangle);
        }
    }
    submesh.vertex_count = std::uint32_t(layout.vertices.size()) - std::uint32_t(submesh.vertex_start);
    submesh.face_count = std::uint32_t(data.triangle_data.size()) - std::uint32_t(submesh.face_start);
}

/**
 * @brief Lays out part @p i: an unsplit part's pieces and triangles, a split part's halves and the part as the span of
 * theirs, so no triangle is stored twice. Its submesh takes the material slot that covers most of it, which GI draws it
 * with. Returns how much of its surface each slot covers.
 */
auto lay_out_gi_part(gi_layout& layout, std::uint32_t i) -> std::vector<float>
{
    std::vector<float> areas(layout.slot_count, 0.0f);
    const std::uint32_t child = layout.parts[i].first_child;
    if(child == UINT32_MAX)
    {
        append_gi_leaf(layout, i, areas);
    }
    else
    {
        const auto lower_areas = lay_out_gi_part(layout, child);
        const auto upper_areas = lay_out_gi_part(layout, child + 1);
        for(std::size_t slot = 0; slot < areas.size(); ++slot)
        {
            areas[slot] = lower_areas[slot] + upper_areas[slot];
        }
        const auto& lower = layout.gi_mesh.submeshes[child];
        const auto& upper = layout.gi_mesh.submeshes[child + 1];
        auto& submesh = layout.gi_mesh.submeshes[i];
        submesh.vertex_start = lower.vertex_start;
        submesh.vertex_count = lower.vertex_count + upper.vertex_count;
        submesh.face_start = lower.face_start;
        submesh.face_count = lower.face_count + upper.face_count;
        submesh.bbox = lower.bbox;
        submesh.bbox.add_point(upper.bbox.min);
        submesh.bbox.add_point(upper.bbox.max);
        const auto& lower_part = layout.gi_parts[child];
        layout.gi_parts[i] = {lower_part.first, lower_part.count + layout.gi_parts[child + 1].count, child};
    }
    layout.gi_mesh.submeshes[i].data_group_id = std::uint32_t(std::max_element(areas.begin(), areas.end()) - areas.begin());
    return areas;
}

/// Lays out every part of @p layout, a tree per chunk, and finishes the GI parts mesh: one submesh without bones per
/// part, in the object's own space stretched by the cut scale.
void lay_out_gi_parts(gi_layout& layout, std::uint32_t chunk_count, const std::vector<hpp::uuid>& default_material_uids)
{
    auto& data = layout.gi_mesh;
    data.submeshes.resize(layout.parts.size());
    layout.gi_parts.resize(layout.parts.size());
    math::bbox all_bounds;
    // The first parts are the chunks', and every other part is a half of one of them.
    for(std::uint32_t root = 0; root < chunk_count; ++root)
    {
        lay_out_gi_part(layout, root);
        all_bounds.add_point(data.submeshes[root].bbox.min);
        all_bounds.add_point(data.submeshes[root].bbox.max);
    }
    pack_vertices(layout.vertices, data);
    data.triangle_count = std::uint32_t(data.triangle_data.size());
    data.material_count = layout.slot_count;
    data.bbox = all_bounds;
    data.default_material_uids = default_material_uids;
    data.default_material_uids.resize(layout.slot_count);
}

/// The voxel edge of a GI part bounded by @p bounds: GI_PART_RESOLUTION voxels along its longest side, finer where
/// that leaves its shortest fewer than GI_PART_THICKNESS_VOXELS, and never finer than @p finest.
auto get_gi_part_voxel_size(const math::bbox& bounds, float finest) -> float
{
    const math::vec3 size = bounds.get_dimensions();
    const float longest = std::max({size.x, size.y, size.z});
    const float shortest = std::min({size.x, size.y, size.z});
    return std::max(std::min(longest / GI_PART_RESOLUTION, shortest / GI_PART_THICKNESS_VOXELS), finest);
}

/**
 * @brief Bakes each submesh of @p data, a GI parts mesh at @p cut_scale, a distance field chain and cards, as a
 * model's submesh gets, at a resolution of the part's own size no finer than @p source's field. A part's cards are
 * two-sided when its slot's are (@p two_sided_slots). False when no part got a field.
 */
auto bake_gi_parts(mesh::load_data& data,
                   const source_mesh& source,
                   const math::vec3& cut_scale,
                   const std::vector<bool>& two_sided_slots) -> bool
{
    const auto count = data.submeshes.size();
    data.submesh_sdfs.assign(count, mesh_sdf{});
    data.submesh_sdf_coarse_mips.assign(count, std::vector<mesh_sdf>{});
    data.submesh_cards.assign(count, gi_mesh_cards{});
    data.cards_lod_index = 0;
    data.are_cards_disabled = source.gi_cards_disabled;
    // The model's field at the cut scale is coarsest along the axis stretched most.
    const float stretch = std::max({cut_scale.x, cut_scale.y, cut_scale.z});
    mesh_sdf_bake_settings settings;
    settings.two_sided = source.gi_two_sided;
    if(source.gi_two_sided_thickness > 0.0f)
    {
        settings.two_sided_thickness = source.gi_two_sided_thickness * stretch;
    }
    std::vector<mesh_sdf_bake_settings> part_settings(count, settings);
    std::vector<double> costs(count);
    for(std::size_t i = 0; i < count; ++i)
    {
        const auto& submesh = data.submeshes[i];
        part_settings[i].target_voxel_size = get_gi_part_voxel_size(submesh.bbox, source.gi_voxel_size * stretch);
        costs[i] = estimate_mesh_sdf_bake_cost(submesh.bbox, submesh.face_count, part_settings[i]);
    }
    // Each part bakes on one thread, the costliest first.
    poolstl::for_each_costliest_first_par_if(
        true,
        costs,
        [&](std::size_t i)
        {
            sdf_source_geometry geometry;
            std::vector<mesh_sdf> chain;
            if(!extract_sdf_source_geometry(data, data.submeshes[i], geometry) ||
               !bake_mesh_sdf_mips(geometry, part_settings[i], chain, mesh_sdf::mip_count, sdf_bake_threading::serial) ||
               chain.empty())
            {
                return;
            }
            data.submesh_sdfs[i] = std::move(chain.front());
            data.submesh_sdf_coarse_mips[i].assign(std::make_move_iterator(chain.begin() + 1),
                                                   std::make_move_iterator(chain.end()));
            if(source.gi_cards_disabled)
            {
                return;
            }
            auto& cards = data.submesh_cards[i];
            const bool two_sided = two_sided_slots[data.submeshes[i].data_group_id];
            cards.is_mostly_two_sided = two_sided;
            build_gi_mesh_cards(geometry, two_sided, GI_PART_MAX_CARDS, cards);
        });
    return std::any_of(data.submesh_sdfs.begin(),
                       data.submesh_sdfs.end(),
                       [](const mesh_sdf& field)
                       {
                           return field.is_sampleable();
                       });
}

/**
 * @brief Whether the cards of each of @p slot_count slots are two-sided: as the model's own cards of that slot, the
 * faces the cut opened as the model's first slot when they show its material (@p has_interior_material false), else
 * one-sided. A placement whose material has the other sidedness takes the other variant from the run-time card
 * library, as a model's does.
 */
auto get_two_sided_slots(const source_mesh& source, std::uint32_t slot_count, bool has_interior_material)
    -> std::vector<bool>
{
    std::vector<bool> two_sided(slot_count, false);
    for(std::uint32_t slot = 0; slot < slot_count && slot < source.gi_two_sided_slots.size(); ++slot)
    {
        two_sided[slot] = source.gi_two_sided_slots[slot];
    }
    if(!has_interior_material && slot_count > 1 && !source.gi_two_sided_slots.empty())
    {
        two_sided[slot_count - 1] = source.gi_two_sided_slots.front();
    }
    return two_sided;
}

/**
 * @brief Fills out's GI parts and their mesh, for a model with a distance field; none for one without. @p new_index
 * is where each piece of the cut went in out.
 */
void build_gi(const result& cut,
              const source_mesh& source,
              const std::vector<std::uint32_t>& new_index,
              const std::vector<hpp::uuid>& default_material_uids,
              destructible& out)
{
    out.gi_parts.clear();
    out.gi_part_pieces.clear();
    out.gi_mesh_data = {};
    if(!(source.gi_voxel_size > 0.0f))
    {
        return;
    }
    const math::vec3 cut_scale = out.recipe.get_cut_scale();
    const auto parts = make_gi_parts(cut, cut_scale);
    gi_layout layout{cut, parts, new_index, cut_scale, source.material_count + 1};
    lay_out_gi_parts(layout, count_chunks(cut), default_material_uids);
    const auto two_sided_slots =
        get_two_sided_slots(source, layout.slot_count, !out.recipe.interior_material.uid().is_nil());
    if(!bake_gi_parts(layout.gi_mesh, source, cut_scale, two_sided_slots))
    {
        return;
    }
    out.gi_mesh_data = std::move(layout.gi_mesh);
    out.gi_parts = std::move(layout.gi_parts);
    out.gi_part_pieces = std::move(layout.gi_part_pieces);
}

/**
 * @brief Gives @p out the voxel size of @p model's finest distance field in the object's own space (a submesh's field
 * is in its node's space), whether any field is a shell, and the sidedness of each slot's cards.
 */
void read_gi_field(const mesh& model, const std::vector<math::transform>& node_transforms, source_mesh& out)
{
    out.gi_cards_disabled = model.are_gi_cards_disabled();
    out.gi_two_sided_slots.assign(out.material_count, false);
    for(std::uint32_t s = 0; s < model.get_sdf_count(); ++s)
    {
        const auto* submesh = model.get_submesh(s);
        const auto cards = model.get_gi_cards(s);
        if(submesh != nullptr && cards && submesh->data_group_id < out.gi_two_sided_slots.size())
        {
            out.gi_two_sided_slots[submesh->data_group_id] = cards->is_mostly_two_sided;
        }
        const auto& field = model.get_sdf(s, 0);
        if(!field.is_sampleable())
        {
            continue;
        }
        const math::vec3 scale = s < node_transforms.size() ? math::abs(node_transforms[s].get_scale()) : math::vec3(1.0f);
        const float node_scale = std::max({scale.x, scale.y, scale.z, 1e-6f});
        const float voxel_size = field.voxel_size * node_scale;
        out.gi_voxel_size = out.gi_voxel_size > 0.0f ? std::min(out.gi_voxel_size, voxel_size) : voxel_size;
        if(field.is_two_sided)
        {
            out.gi_two_sided = true;
            out.gi_two_sided_thickness = std::max(out.gi_two_sided_thickness, field.two_sided_thickness * node_scale);
        }
    }
}

/// Fills out's report with what the cut found and the pieces' total volume, warning about pieces without a hull.
void fill_report(const result& cut, destructible& out)
{
    out.report.open_edge_count = cut.open_edge_count;
    out.report.open_cap_outlines = cut.open_cap_outlines;
    out.report.merged_piece_count = cut.merged_piece_count;
    out.report.total_volume = 0.0f;
    for(const auto& item : out.pieces)
    {
        out.report.total_volume += item.volume;
    }
    out.report.warnings = cut.warnings;
    const auto flat_pieces = std::count_if(out.pieces.begin(),
                                           out.pieces.end(),
                                           [](const destructible_piece& item)
                                           {
                                               return item.hull_size == 0;
                                           });
    if(flat_pieces > 0)
    {
        out.report.warnings.push_back(std::to_string(flat_pieces) +
                                      " pieces are too flat for a collision shape and pass through other bodies.");
    }
}

} // namespace destructible_build_detail

auto read_source_mesh(mesh::load_data&& data, source_mesh& out, std::string& error) -> bool
{
    using namespace destructible_build_detail;
    if(data.skin_data.has_bones())
    {
        error = "The model is skinned. Only models that do not bend can be cut into pieces.";
        return false;
    }
    const std::uint32_t declared_slots = std::max<std::uint32_t>(data.material_count, 1u);
    mesh model;
    if(data.vertex_data.empty() || !model.load_mesh(std::move(data), false))
    {
        error = "The model has no triangles to cut.";
        return false;
    }

    const std::uint8_t* vertex_data = model.get_system_vb();
    const std::uint32_t* index_data = model.get_system_ib();
    const std::uint32_t vertex_count = model.get_vertex_count();
    const std::uint32_t face_count = model.get_face_count();
    const auto& layout = model.get_vertex_format();
    if(vertex_data == nullptr || index_data == nullptr || face_count == 0)
    {
        error = "The model has no triangles to cut.";
        return false;
    }

    out = {};
    out.material_count = declared_slots;
    const auto& submeshes = model.get_submeshes();
    const auto node_transforms = model.get_submesh_node_transforms();
    std::vector<std::uint32_t> remap;
    for(std::size_t s = 0; s < submeshes.size(); ++s)
    {
        const auto* submesh = submeshes[s];
        if(submesh == nullptr || submesh->face_start < 0 || submesh->face_count == 0)
        {
            continue;
        }
        const auto face_begin = std::uint32_t(submesh->face_start);
        const auto face_end = std::min(face_begin + submesh->face_count, face_count);
        const math::mat4 node = s < node_transforms.size() ? math::mat4(node_transforms[s]) : math::mat4(1.0f);
        const math::mat3 normal_matrix = math::transpose(glm::inverse(math::mat3(node)));
        // A mirroring node turns its triangles the other way: they are turned back, so the whole mesh winds one way.
        const bool mirrored = math::determinant(math::mat3(node)) < 0.0f;
        remap.assign(vertex_count, UINT32_MAX);
        for(std::uint32_t f = face_begin; f < face_end; ++f)
        {
            std::uint32_t corners[3];
            bool valid = true;
            for(std::uint32_t k = 0; k < 3; ++k)
            {
                const std::uint32_t global = index_data[f * 3 + k];
                if(global >= vertex_count)
                {
                    valid = false;
                    break;
                }
                if(remap[global] == UINT32_MAX)
                {
                    remap[global] = std::uint32_t(out.vertices.size());
                    out.vertices.push_back(read_vertex(layout, vertex_data, global, node, normal_matrix));
                }
                corners[k] = remap[global];
            }
            if(!valid)
            {
                continue;
            }
            out.indices.push_back(corners[0]);
            out.indices.push_back(mirrored ? corners[2] : corners[1]);
            out.indices.push_back(mirrored ? corners[1] : corners[2]);
            out.triangle_materials.push_back(submesh->data_group_id);
            out.material_count = std::max(out.material_count, submesh->data_group_id + 1);
        }
    }
    if(out.indices.empty())
    {
        error = "The model has no triangles to cut.";
        return false;
    }
    read_gi_field(model, node_transforms, out);
    return true;
}

auto build_destructible(const result& cut,
                        const source_mesh& source,
                        const std::vector<hpp::uuid>& default_material_uids,
                        destructible& out,
                        std::string& error) -> bool
{
    using namespace destructible_build_detail;
    if(cut.pieces.empty())
    {
        error = cut.warnings.empty() ? "The cut made no pieces." : cut.warnings.front();
        return false;
    }
    const auto order = order_by_chunk(cut);
    const auto new_index = invert_order(order);
    std::vector<std::uint8_t> hull_blob;
    const auto piece_hulls = build_pieces(cut, order, hull_blob, out);
    build_bonds(cut, new_index, out);
    build_chunks(cut, order, hull_blob, out);
    out.hull_bytes.assign(hull_blob.data(), hull_blob.size());
    build_compound(piece_hulls, out);
    if(!build_mesh(cut, source, order, default_material_uids, out))
    {
        error = "The pieces could not be prepared for drawing.";
        return false;
    }
    build_gi(cut, source, new_index, default_material_uids, out);
    fill_report(cut, out);
    return true;
}

auto cut_destructible(mesh::load_data&& model, destructible& asset, std::string& error, std::uint32_t max_pieces)
    -> bool
{
    auto default_material_uids = model.default_material_uids;
    source_mesh source;
    if(!read_source_mesh(std::move(model), source, error))
    {
        return false;
    }
    const auto cut = cut_mesh_within(source, asset.recipe, max_pieces);
    asset.report = {};
    asset.report.source_triangle_count = std::uint32_t(source.indices.size() / 3);
    // The faces the cut opened show the recipe's interior material, or the model's first one without it.
    default_material_uids.resize(source.material_count);
    const auto interior = asset.recipe.interior_material.uid();
    default_material_uids.push_back(interior.is_nil() ? default_material_uids.front() : interior);
    return build_destructible(cut, source, default_material_uids, asset, error);
}

} // namespace unravel::fracture
