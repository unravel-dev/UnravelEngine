#include "path_tracer_mesh.h"

#include <engine/assets/impl/asset_writer.h>
#include <engine/meta/core/math/vector.hpp>
#include <engine/rendering/mesh.h>

#include <bgfx/bgfx.h>
#include <filesystem/file_fingerprint.h>
#include <hpp/optional.hpp>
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
SAVE(pt_submesh)
{
    try_save(ar, ser20::make_nvp("first_triangle", obj.first_triangle));
    try_save(ar, ser20::make_nvp("tree", obj.tree));
}

LOAD(pt_submesh)
{
    try_load(ar, ser20::make_nvp("first_triangle", obj.first_triangle));
    try_load(ar, ser20::make_nvp("tree", obj.tree));
}

SAVE(pt_mesh)
{
    try_save(ar, ser20::make_nvp("vertices", obj.vertices));
    try_save(ar, ser20::make_nvp("indices", obj.indices));
    try_save(ar, ser20::make_nvp("submeshes", obj.submeshes));
}

LOAD(pt_mesh)
{
    try_load(ar, ser20::make_nvp("vertices", obj.vertices));
    try_load(ar, ser20::make_nvp("indices", obj.indices));
    try_load(ar, ser20::make_nvp("submeshes", obj.submeshes));
}

namespace
{

/// What one vertex attribute of a mesh unpacks to, or @p fallback when its layout has no such attribute.
struct pt_attribute_reader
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
auto pt_to_basis_vector(const math::vec4& unpacked) -> math::vec3
{
    const math::vec3 v(unpacked);
    const float length = math::length(v);
    return length > 0.0f ? v / length : math::vec3(0.0f, 0.0f, 1.0f);
}

/// The unit vector @p v encoded as encodeNormalOctahedron (shaderlib.sh) does, before its move to 0..1: two 16-bit
/// signed components in one word, which pt_decode_octahedral (pt_common.sh) reads.
auto pt_encode_octahedral(const math::vec3& v) -> uint32_t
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

/// Packs @p source's vertices into @p out and returns their positions, which the trees are built over.
auto pt_pack_vertices(mesh& source, pt_mesh& out) -> std::vector<math::vec3>
{
    const uint8_t* vertices = source.get_system_vb();
    const uint32_t count = source.get_vertex_count();
    if(vertices == nullptr || count == 0)
    {
        return {};
    }
    const pt_attribute_reader reader{source.get_vertex_format(), vertices};
    // A mesh without a normal, tangent or bitangent gets +z, +x or +y.
    const math::vec4 z_axis(0.0f, 0.0f, 1.0f, 0.0f);
    const math::vec4 x_axis(1.0f, 0.0f, 0.0f, 0.0f);
    const math::vec4 y_axis(0.0f, 1.0f, 0.0f, 0.0f);
    std::vector<math::vec3> positions(count);
    out.vertices.resize(size_t(count) * pt_vertex_words);
    for(uint32_t vertex = 0; vertex < count; ++vertex)
    {
        positions[vertex] = math::vec3(reader.read(bgfx::Attrib::Position, vertex, math::vec4(0.0f)));
        const math::vec3 normal = pt_to_basis_vector(reader.read(bgfx::Attrib::Normal, vertex, z_axis));
        const math::vec3 tangent = pt_to_basis_vector(reader.read(bgfx::Attrib::Tangent, vertex, x_axis));
        const math::vec3 bitangent = pt_to_basis_vector(reader.read(bgfx::Attrib::Bitangent, vertex, y_axis));
        const math::vec4 uv0 = reader.read(bgfx::Attrib::TexCoord0, vertex, math::vec4(0.0f));
        const math::vec4 uv1 = reader.read(bgfx::Attrib::TexCoord1, vertex, uv0);
        const math::vec4 color = reader.read(bgfx::Attrib::Color0, vertex, math::vec4(1.0f));
        uint32_t* word = out.vertices.data() + size_t(vertex) * pt_vertex_words;
        word[0] = math::floatBitsToUint(positions[vertex].x);
        word[1] = math::floatBitsToUint(positions[vertex].y);
        word[2] = math::floatBitsToUint(positions[vertex].z);
        word[3] = pt_encode_octahedral(normal);
        word[4] = pt_encode_octahedral(tangent);
        word[5] = pt_encode_octahedral(bitangent);
        word[6] = math::floatBitsToUint(uv0.x);
        word[7] = math::floatBitsToUint(uv0.y);
        word[8] = math::floatBitsToUint(uv1.x);
        word[9] = math::floatBitsToUint(uv1.y);
        word[10] = math::packUnorm4x8(color);
    }
    return positions;
}

/// Builds the tree of each submesh of @p source that is not skinned over @p positions, into @p out.
void pt_build_submesh_trees(mesh& source, const std::vector<math::vec3>& positions, pt_mesh& out)
{
    const uint32_t triangle_count = uint32_t(out.indices.size() / 3);
    std::vector<uint32_t> submesh_indices;
    const auto submesh_count = uint32_t(source.get_submeshes_count(0));
    out.submeshes.resize(submesh_count);
    for(uint32_t index = 0; index < submesh_count; ++index)
    {
        const mesh::submesh* submesh = source.get_submesh(index, 0);
        pt_submesh& target = out.submeshes[index];
        if(submesh == nullptr || submesh->skinned || submesh->face_start < 0 ||
           uint32_t(submesh->face_start) + submesh->face_count > triangle_count)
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

/// The version of what a trees file holds: a new one whenever build_pt_mesh builds something else from the same mesh
/// (the vertex packing, the tree layout, the tree builder), so files written before read as missing.
constexpr uint32_t pt_mesh_file_version = 1;

/**
 * @brief A fingerprint of what build_pt_mesh reads of @p source: its vertices and their layout, its first LOD's
 *        triangles and submeshes. A trees file holds the fingerprint of the mesh it was built from.
 */
auto pt_get_mesh_fingerprint(mesh& source) -> std::string
{
    const bgfx::VertexLayout& layout = source.get_vertex_format();
    const uint8_t* vertices = source.get_system_vb();
    const uint32_t* indices = source.get_system_ib(0);
    std::vector<uint32_t> table = {source.get_vertex_count(), source.get_face_count(), layout.getStride(), layout.m_hash};
    for(uint32_t index = 0; index < uint32_t(source.get_submeshes_count(0)); ++index)
    {
        const mesh::submesh* submesh = source.get_submesh(index, 0);
        table.push_back(submesh != nullptr ? uint32_t(submesh->face_start) : 0u);
        table.push_back(submesh != nullptr ? submesh->face_count : 0u);
        table.push_back(submesh != nullptr && submesh->skinned ? 1u : 0u);
    }
    const size_t vertex_bytes = vertices != nullptr ? size_t(source.get_vertex_count()) * layout.getStride() : 0;
    const size_t index_bytes = indices != nullptr ? size_t(source.get_face_count()) * 3 * sizeof(uint32_t) : 0;
    const std::string parts[] = {fs::hash_bytes_fingerprint(vertices, vertex_bytes),
                                 fs::hash_bytes_fingerprint(indices, index_bytes)};
    return fs::combine_file_fingerprints(fs::hash_bytes_fingerprint(table.data(), table.size() * sizeof(uint32_t)),
                                         parts,
                                         std::size(parts));
}

/// The trees of the mesh whose fingerprint is @p fingerprint, from @p file; nothing when the file holds another mesh's,
/// another version's or is missing or damaged.
auto pt_read_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<pt_mesh>
{
    const auto bytes = fs::read_readable_file(file);
    if(!bytes.is_found())
    {
        return {};
    }
    pt_mesh read;
    const bool is_loaded = serialization::read_binary(bytes.data,
                                                      bytes.size,
                                                      [&](ser20::iarchive_binary_t& ar)
                                                      {
                                                          uint32_t version = 0;
                                                          std::string stored_fingerprint;
                                                          try_load(ar, ser20::make_nvp("version", version));
                                                          try_load(ar, ser20::make_nvp("fingerprint", stored_fingerprint));
                                                          return version == pt_mesh_file_version &&
                                                                 stored_fingerprint == fingerprint &&
                                                                 try_load(ar, ser20::make_nvp("mesh", read));
                                                      });
    if(!is_loaded)
    {
        return {};
    }
    return read;
}

/// Writes @p built, the trees of the mesh whose fingerprint is @p fingerprint, to @p file, whole or not at all.
void pt_write_mesh_file(const fs::path& file, const std::string& fingerprint, const pt_mesh& built)
{
    fs::error_code ec;
    bool is_written = false;
    asset_writer::atomic_write_file(
        file,
        [&](const fs::path& temp)
        {
            std::ofstream stream(temp, std::ios::binary);
            is_written = serialization::write_binary(stream,
                                                     [&](ser20::oarchive_binary_t& ar)
                                                     {
                                                         return try_save(ar, ser20::make_nvp("version", pt_mesh_file_version)) &&
                                                                try_save(ar, ser20::make_nvp("fingerprint", fingerprint)) &&
                                                                try_save(ar, ser20::make_nvp("mesh", built));
                                                     });
            if(!is_written)
            {
                throw std::runtime_error("The trees were not written whole.");
            }
        },
        ec);
    if(ec || !is_written)
    {
        APPLOG_WARNING("The path tracer could not keep the trees it built in {0}.", file.generic_string());
    }
}

} // namespace

auto load_or_build_pt_mesh(mesh& source, const fs::path& cache_file) -> pt_mesh
{
    if(cache_file.empty())
    {
        return build_pt_mesh(source);
    }
    const std::string fingerprint = pt_get_mesh_fingerprint(source);
    if(auto cached = pt_read_mesh_file(cache_file, fingerprint))
    {
        return std::move(*cached);
    }
    pt_mesh built = build_pt_mesh(source);
    pt_write_mesh_file(cache_file, fingerprint, built);
    return built;
}

auto build_pt_mesh(mesh& source) -> pt_mesh
{
    pt_mesh out;
    const std::vector<math::vec3> positions = pt_pack_vertices(source, out);
    const uint32_t* indices = source.get_system_ib(0);
    const uint32_t vertex_count = uint32_t(out.vertices.size() / pt_vertex_words);
    if(indices == nullptr || vertex_count == 0)
    {
        return out;
    }
    out.indices.assign(indices, indices + size_t(source.get_face_count()) * 3);
    // An index past the vertices would read another mesh's data on the GPU.
    for(uint32_t& index : out.indices)
    {
        index = std::min(index, vertex_count - 1u);
    }
    pt_build_submesh_trees(source, positions, out);
    return out;
}

} // namespace unravel
