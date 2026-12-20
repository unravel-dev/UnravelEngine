#include "destructible_build.h"

#include <engine/physics/backend/box3d/box3d_hull.h>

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

/**
 * @brief Fills out's chunks: each one range of out's pieces, which @p order groups by chunk, and with more than one
 * chunk the Box3D hull around each chunk's piece hulls, its bytes into @p blob.
 */
void build_chunks(const result& cut,
                  const std::vector<std::uint32_t>& order,
                  std::vector<std::uint8_t>& blob,
                  destructible& out)
{
    std::uint32_t chunk_count = 0;
    for(const auto& item : cut.pieces)
    {
        chunk_count = std::max(chunk_count, item.chunk + 1);
    }
    out.chunks.assign(chunk_count, {});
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
        if(auto hull = make_hull(get_chunk_points(out, item)))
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

/// The pieces mesh: per material slot, every piece's vertices of that slot together, so a submesh's vertices are one
/// range. Each piece is a bone with an identity bind pose.
auto build_pieces_mesh(const result& cut,
                       const std::vector<std::uint32_t>& order,
                       std::uint32_t slot_count,
                       std::vector<hpp::uuid> default_material_uids) -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format = gfx::mesh_vertex::get_layout();
    const auto stride = data.vertex_format.getStride();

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

    data.vertex_count = std::uint32_t(vertices.size());
    data.vertex_data.assign(std::size_t(data.vertex_count) * stride, 0);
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
    data.triangle_count = std::uint32_t(data.triangle_data.size());
    data.material_count = slot_count;
    data.has_vertex_colors = true;
    data.uv_set_count = 2;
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
    std::vector<std::uint8_t> hull_blob;
    const auto piece_hulls = build_pieces(cut, order, hull_blob, out);
    build_bonds(cut, invert_order(order), out);
    build_chunks(cut, order, hull_blob, out);
    out.hull_bytes.assign(hull_blob.data(), hull_blob.size());
    build_compound(piece_hulls, out);
    if(!build_mesh(cut, source, order, default_material_uids, out))
    {
        error = "The pieces could not be prepared for drawing.";
        return false;
    }
    fill_report(cut, out);
    return true;
}

auto cut_destructible(mesh::load_data&& model, destructible& asset, std::string& error) -> bool
{
    auto default_material_uids = model.default_material_uids;
    source_mesh source;
    if(!read_source_mesh(std::move(model), source, error))
    {
        return false;
    }
    const auto cut = cut_mesh(source, asset.recipe);
    asset.report = {};
    asset.report.source_triangle_count = std::uint32_t(source.indices.size() / 3);
    // The faces the cut opened show the recipe's interior material, or the model's first one without it.
    default_material_uids.resize(source.material_count);
    const auto interior = asset.recipe.interior_material.uid();
    default_material_uids.push_back(interior.is_nil() ? default_material_uids.front() : interior);
    return build_destructible(cut, source, default_material_uids, asset, error);
}

} // namespace unravel::fracture
