#include "traced_mesh.h"

#include <engine/assets/impl/asset_writer.h>
#include <engine/meta/core/math/vector.hpp>
#include <engine/rendering/mesh.h>

#include <bgfx/bgfx.h>
#include <filesystem/file_fingerprint.h>
#include <filesystem/pack.h>
#include <logging/logging.h>
#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/string.hpp>
#include <serialization/types/vector.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace raytracing
{

SAVE(gpu_tree)
{
    try_save(ar, ser20::make_nvp("node_bounds", serialization::packed(obj.node_bounds)));
    try_save(ar, ser20::make_nvp("node_children", obj.node_children));
    try_save(ar, ser20::make_nvp("block_corners", serialization::packed(obj.block_corners)));
    try_save(ar, ser20::make_nvp("block_triangles", obj.block_triangles));
}

LOAD(gpu_tree)
{
    try_load(ar, ser20::make_nvp("node_bounds", serialization::packed(obj.node_bounds)));
    try_load(ar, ser20::make_nvp("node_children", obj.node_children));
    try_load(ar, ser20::make_nvp("block_corners", serialization::packed(obj.block_corners)));
    try_load(ar, ser20::make_nvp("block_triangles", obj.block_triangles));
}

} // namespace raytracing

namespace unravel
{
SAVE(traced_submesh)
{
    try_save(ar, ser20::make_nvp("first_triangle", obj.first_triangle));
    try_save(ar, ser20::make_nvp("tree", obj.tree));
}

LOAD(traced_submesh)
{
    try_load(ar, ser20::make_nvp("first_triangle", obj.first_triangle));
    try_load(ar, ser20::make_nvp("tree", obj.tree));
}

SAVE(traced_mesh)
{
    try_save(ar, ser20::make_nvp("vertices", obj.vertices));
    try_save(ar, ser20::make_nvp("indices", obj.indices));
    try_save(ar, ser20::make_nvp("submeshes", obj.submeshes));
}

LOAD(traced_mesh)
{
    try_load(ar, ser20::make_nvp("vertices", obj.vertices));
    try_load(ar, ser20::make_nvp("indices", obj.indices));
    try_load(ar, ser20::make_nvp("submeshes", obj.submeshes));
}

namespace
{

/// What one vertex attribute of a mesh unpacks to, or @p fallback when its layout has no such attribute.
struct traced_attribute_reader
{
    const bgfx::VertexLayout& layout;
    const uint8_t* vertices;

    auto read(bgfx::Attrib::Enum attribute, uint32_t vertex, const math::vec4& fallback) const -> math::vec4
    {
        if(!layout.has(attribute))
        {
            return fallback;
        }
        float unpacked[4] = {fallback.x, fallback.y, fallback.z, fallback.w};
        bgfx::vertexUnpack(unpacked, attribute, layout, vertices, vertex);
        return {unpacked[0], unpacked[1], unpacked[2], unpacked[3]};
    }
};

/// A basis vector of unit length from what vertexUnpack gives for it: the mesh layout packs normals, tangents and
/// bitangents as signed integers (asInt), which unpack to -1..1.
auto to_traced_basis_vector(const math::vec4& unpacked) -> math::vec3
{
    const math::vec3 v(unpacked);
    const float length = math::length(v);
    return length > 0.0f ? v / length : math::vec3(0.0f, 0.0f, 1.0f);
}

/// The unit vector @p v encoded as encodeNormalOctahedron (shaderlib.sh) does, before its move to 0..1: two 16-bit
/// signed components in one word, which rt_decode_octahedral (tracing/rt_triangle_surface.sh) reads.
auto encode_octahedral(const math::vec3& v) -> uint32_t
{
    const float sum = std::abs(v.x) + std::abs(v.y) + std::abs(v.z);
    math::vec2 p = sum > 0.0f ? math::vec2(v.x, v.y) / sum : math::vec2(0.0f);
    if(v.z < 0.0f)
    {
        const math::vec2 side(p.x >= 0.0f ? 1.0f : -1.0f, p.y >= 0.0f ? 1.0f : -1.0f);
        p = (1.0f - math::abs(math::vec2(p.y, p.x))) * side;
    }
    return math::packSnorm2x16(p);
}

/// The vertices of @p source that @p indices use, in the order they are packed in, and @p indices counted through them.
auto take_used_vertices(const mesh& source, std::vector<uint32_t>& indices) -> std::vector<uint32_t>
{
    constexpr uint32_t not_taken = std::numeric_limits<uint32_t>::max();
    const uint32_t count = source.get_vertex_count();
    std::vector<uint32_t> places(count, not_taken);
    std::vector<uint32_t> taken;
    for(uint32_t& index : indices)
    {
        // An index past the vertices would read past the mesh.
        const uint32_t vertex = std::min(index, count - 1u);
        uint32_t& place = places[vertex];
        if(place == not_taken)
        {
            place = uint32_t(taken.size());
            taken.push_back(vertex);
        }
        index = place;
    }
    return taken;
}

/// Packs the vertices @p taken of @p source into @p out and returns their positions, which the trees are built over.
auto pack_traced_vertices(mesh& source, const std::vector<uint32_t>& taken, traced_mesh& out) -> std::vector<math::vec3>
{
    const traced_attribute_reader reader{source.get_vertex_format(), source.get_system_vb()};
    // A mesh without a normal, tangent or bitangent gets +z, +x or +y.
    const math::vec4 z_axis(0.0f, 0.0f, 1.0f, 0.0f);
    const math::vec4 x_axis(1.0f, 0.0f, 0.0f, 0.0f);
    const math::vec4 y_axis(0.0f, 1.0f, 0.0f, 0.0f);
    std::vector<math::vec3> positions(taken.size());
    out.vertices.resize(taken.size() * traced_vertex_words);
    for(size_t place = 0; place < taken.size(); ++place)
    {
        const uint32_t vertex = taken[place];
        positions[place] = math::vec3(reader.read(bgfx::Attrib::Position, vertex, math::vec4(0.0f)));
        const math::vec3 normal = to_traced_basis_vector(reader.read(bgfx::Attrib::Normal, vertex, z_axis));
        const math::vec3 tangent = to_traced_basis_vector(reader.read(bgfx::Attrib::Tangent, vertex, x_axis));
        const math::vec3 bitangent = to_traced_basis_vector(reader.read(bgfx::Attrib::Bitangent, vertex, y_axis));
        const math::vec4 uv0 = reader.read(bgfx::Attrib::TexCoord0, vertex, math::vec4(0.0f));
        const math::vec4 uv1 = reader.read(bgfx::Attrib::TexCoord1, vertex, uv0);
        const math::vec4 color = reader.read(bgfx::Attrib::Color0, vertex, math::vec4(1.0f));
        uint32_t* word = out.vertices.data() + place * traced_vertex_words;
        word[0] = math::floatBitsToUint(positions[place].x);
        word[1] = math::floatBitsToUint(positions[place].y);
        word[2] = math::floatBitsToUint(positions[place].z);
        word[3] = encode_octahedral(normal);
        word[4] = encode_octahedral(tangent);
        word[5] = encode_octahedral(bitangent);
        word[6] = math::floatBitsToUint(uv0.x);
        word[7] = math::floatBitsToUint(uv0.y);
        word[8] = math::floatBitsToUint(uv1.x);
        word[9] = math::floatBitsToUint(uv1.y);
        word[10] = math::packUnorm4x8(color);
        word[11] = 0;
    }
    return positions;
}

/// Whether rays meet @p submesh: they pass a skinned one, whose triangles move every frame.
auto is_traced(const mesh::submesh* submesh) -> bool
{
    return submesh != nullptr && !submesh->skinned && submesh->face_start >= 0;
}

/// Builds the tree of each submesh of LOD @p lod of @p source that is not skinned over @p positions, into @p out.
void build_traced_submesh_trees(mesh& source, uint32_t lod, const std::vector<math::vec3>& positions, traced_mesh& out)
{
    const uint32_t triangle_count = uint32_t(out.indices.size() / 3);
    std::vector<uint32_t> submesh_indices;
    const auto submesh_count = uint32_t(source.get_submeshes_count(lod));
    out.submeshes.resize(submesh_count);
    for(uint32_t index = 0; index < submesh_count; ++index)
    {
        const mesh::submesh* submesh = source.get_submesh(index, lod);
        traced_submesh& target = out.submeshes[index];
        if(!is_traced(submesh) || uint32_t(submesh->face_start) + submesh->face_count > triangle_count)
        {
            continue;
        }
        target.first_triangle = uint32_t(submesh->face_start);
        const auto first = out.indices.begin() + ptrdiff_t(target.first_triangle) * 3;
        submesh_indices.assign(first, first + ptrdiff_t(submesh->face_count) * 3);
        raytracing::triangle_scene scene;
        if(!scene.build(positions, submesh_indices, raytracing::backend::native) || !scene.export_gpu_tree(target.tree))
        {
            target.tree = {};
        }
    }
}

/// The version of what a trees file holds: a new one whenever build_traced_mesh builds something else from the same mesh
/// (the vertex packing, the tree layout, the tree builder), so files written before read as missing.
constexpr uint32_t traced_mesh_file_version = 3;

/**
 * @brief A fingerprint of what build_traced_mesh reads of @p source: its vertices and their layout, the triangles and
 *        submeshes of its LOD @p lod. A trees file holds the fingerprint of the mesh it was built from.
 */
auto get_traced_mesh_fingerprint(mesh& source, uint32_t lod) -> std::string
{
    const bgfx::VertexLayout& layout = source.get_vertex_format();
    const uint8_t* vertices = source.get_system_vb();
    const uint32_t* indices = source.get_system_ib(lod);
    const uint32_t face_count = source.get_lod_face_count(lod);
    std::vector<uint32_t> table = {lod, source.get_vertex_count(), face_count, layout.getStride(), layout.m_hash};
    for(uint32_t index = 0; index < uint32_t(source.get_submeshes_count(lod)); ++index)
    {
        const mesh::submesh* submesh = source.get_submesh(index, lod);
        table.push_back(submesh != nullptr ? uint32_t(submesh->face_start) : 0u);
        table.push_back(submesh != nullptr ? submesh->face_count : 0u);
        table.push_back(submesh != nullptr && submesh->skinned ? 1u : 0u);
    }
    const size_t vertex_bytes = vertices != nullptr ? size_t(source.get_vertex_count()) * layout.getStride() : 0;
    const size_t index_bytes = indices != nullptr ? size_t(face_count) * 3 * sizeof(uint32_t) : 0;
    const std::string parts[] = {fs::hash_bytes_fingerprint(vertices, vertex_bytes),
                                 fs::hash_bytes_fingerprint(indices, index_bytes)};
    return fs::combine_file_fingerprints(fs::hash_bytes_fingerprint(table.data(), table.size() * sizeof(uint32_t)),
                                         parts,
                                         std::size(parts));
}

} // namespace

auto get_traced_mesh_file(const std::string& compiled_mesh_path, uint32_t lod) -> std::string
{
    return compiled_mesh_path + (lod > 0 ? ".lod" + std::to_string(lod) : std::string()) + traced_mesh_extension;
}

auto read_traced_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<traced_mesh>
{
    const auto bytes = fs::read_readable_file(file);
    if(!bytes.is_found())
    {
        return {};
    }
    traced_mesh read;
    const bool is_loaded = serialization::read_binary(bytes.data,
                                                      bytes.size,
                                                      [&](ser20::iarchive_binary_t& ar)
                                                      {
                                                          uint32_t version = 0;
                                                          std::string stored_fingerprint;
                                                          try_load(ar, ser20::make_nvp("version", version));
                                                          try_load(ar, ser20::make_nvp("fingerprint", stored_fingerprint));
                                                          return version == traced_mesh_file_version &&
                                                                 stored_fingerprint == fingerprint &&
                                                                 try_load(ar, ser20::make_nvp("mesh", read));
                                                      });
    if(!is_loaded)
    {
        return {};
    }
    return read;
}

void write_traced_mesh_file(const fs::path& file, const std::string& fingerprint, const traced_mesh& built)
{
    fs::error_code ec;
    asset_writer::atomic_write_file(
        file,
        [&](const fs::path& temp)
        {
            std::ofstream stream(temp, std::ios::binary);
            const bool is_written = serialization::write_binary(stream,
                                                     [&](ser20::oarchive_binary_t& ar)
                                                     {
                                                         return try_save(ar, ser20::make_nvp("version", traced_mesh_file_version)) &&
                                                                try_save(ar, ser20::make_nvp("fingerprint", fingerprint)) &&
                                                                try_save(ar, ser20::make_nvp("mesh", built));
                                                     });
            if(!is_written)
            {
                throw std::runtime_error("The trees were not written whole.");
            }
        },
        ec);
    if(ec)
    {
        APPLOG_WARNING("The trees built over a mesh's triangles could not be saved in {0}, so they are built again the next time.",
                       file.generic_string());
    }
}

auto load_or_build_traced_mesh(mesh& source, uint32_t lod, const fs::path& file) -> traced_mesh
{
    if(file.empty())
    {
        return build_traced_mesh(source, lod);
    }
    const std::string fingerprint = get_traced_mesh_fingerprint(source, lod);
    if(auto kept = read_traced_mesh_file(file, fingerprint))
    {
        return std::move(*kept);
    }
    traced_mesh built = build_traced_mesh(source, lod);
    write_traced_mesh_file(file, fingerprint, built);
    return built;
}

auto build_traced_mesh(mesh& source, uint32_t lod) -> traced_mesh
{
    traced_mesh out;
    const uint32_t* indices = source.get_system_ib(lod);
    const auto& submeshes = source.get_submeshes(lod);
    if(indices == nullptr || source.get_system_vb() == nullptr || source.get_vertex_count() == 0)
    {
        return out;
    }
    if(std::none_of(submeshes.begin(), submeshes.end(), is_traced))
    {
        out.submeshes.resize(submeshes.size());
        return out;
    }
    out.indices.assign(indices, indices + size_t(source.get_lod_face_count(lod)) * 3);
    const std::vector<uint32_t> taken = take_used_vertices(source, out.indices);
    const std::vector<math::vec3> positions = pack_traced_vertices(source, taken, out);
    build_traced_submesh_trees(source, lod, positions, out);
    return out;
}

} // namespace unravel
