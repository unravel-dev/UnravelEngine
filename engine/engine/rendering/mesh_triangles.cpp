#include "mesh_triangles.h"

#include <engine/assets/impl/asset_reader.h>
#include <engine/rendering/mesh.h>

#include <filesystem/file_fingerprint.h>

#include <algorithm>
#include <array>
#include <limits>

namespace unravel
{
namespace
{

/// Whether @p submesh has triangles that keep their shape: those of a skinned one move every frame.
auto is_rigid_submesh(const mesh::submesh* submesh) -> bool
{
    return submesh != nullptr && !submesh->skinned && submesh->face_start >= 0 && submesh->face_count > 0;
}

} // namespace

auto get_submesh_corners(mesh& source, uint32_t index, uint32_t lod) -> std::vector<uint32_t>
{
    const mesh::submesh* submesh = source.get_submesh(index, lod);
    const uint32_t* indices = source.get_system_ib(lod);
    if(!is_rigid_submesh(submesh) || indices == nullptr ||
       uint64_t(submesh->face_start) + submesh->face_count > source.get_lod_face_count(lod))
    {
        return {};
    }
    const uint32_t* first = indices + size_t(submesh->face_start) * 3;
    std::vector<uint32_t> corners(first, first + size_t(submesh->face_count) * 3);
    const uint32_t last_vertex = source.get_vertex_count() - 1u;
    for(uint32_t& vertex : corners)
    {
        // An index past the vertices would read past the mesh.
        vertex = std::min(vertex, last_vertex);
    }
    return corners;
}

auto take_used_vertices(std::vector<uint32_t>& indices) -> std::vector<uint32_t>
{
    constexpr uint32_t not_taken = std::numeric_limits<uint32_t>::max();
    const auto [lowest, highest] = std::minmax_element(indices.begin(), indices.end());
    const uint32_t first = *lowest;
    // A submesh's vertices lie together in its mesh, so this holds little more than them.
    std::vector<uint32_t> places(size_t(*highest - first) + 1, not_taken);
    std::vector<uint32_t> taken;
    for(uint32_t& index : indices)
    {
        uint32_t& place = places[index - first];
        if(place == not_taken)
        {
            place = uint32_t(taken.size());
            taken.push_back(index);
        }
        index = place;
    }
    return taken;
}

auto read_vertex_positions(const bgfx::VertexLayout& format, const uint8_t* vertex_data, const std::vector<uint32_t>& vertices)
    -> std::vector<math::vec3>
{
    std::vector<math::vec3> positions;
    positions.reserve(vertices.size());
    for(const uint32_t vertex : vertices)
    {
        std::array<float, 4> position{};
        bgfx::vertexUnpack(position.data(), bgfx::Attrib::Position, format, vertex_data, vertex);
        positions.emplace_back(position[0], position[1], position[2]);
    }
    return positions;
}

auto get_mesh_triangles_fingerprint(mesh& source) -> std::string
{
    const bgfx::VertexLayout& layout = source.get_vertex_format();
    const uint8_t* vertices = source.get_system_vb();
    const size_t vertex_bytes = vertices != nullptr ? size_t(source.get_vertex_count()) * layout.getStride() : 0;
    std::vector<std::string> parts = {fs::hash_bytes_fingerprint(vertices, vertex_bytes)};
    std::vector<uint32_t> table = {source.get_vertex_count(), layout.getStride(), layout.m_hash};
    for(uint32_t lod = 0; lod < std::max(source.get_lod_count(), 1u); ++lod)
    {
        const uint32_t* indices = source.get_system_ib(lod);
        const uint32_t face_count = source.get_lod_face_count(lod);
        parts.push_back(fs::hash_bytes_fingerprint(indices, indices != nullptr ? size_t(face_count) * 3 * sizeof(uint32_t) : 0));
        table.push_back(face_count);
        for(uint32_t index = 0; index < uint32_t(source.get_submeshes_count(lod)); ++index)
        {
            const mesh::submesh* submesh = source.get_submesh(index, lod);
            table.push_back(submesh != nullptr ? uint32_t(submesh->face_start) : 0u);
            table.push_back(submesh != nullptr ? submesh->face_count : 0u);
            table.push_back(submesh != nullptr && submesh->skinned ? 1u : 0u);
        }
    }
    return fs::combine_file_fingerprints(fs::hash_bytes_fingerprint(table.data(), table.size() * sizeof(uint32_t)),
                                         parts.data(),
                                         parts.size());
}

auto get_compiled_mesh_file(const asset_handle<mesh>& handle) -> fs::path
{
    const std::string& key = handle.id();
    if(!fs::has_known_protocol(key))
    {
        return {};
    }
    fs::path compiled = asset_reader::resolve_compiled_path(key);
    fs::error_code ec;
    if(!fs::exists(fs::make_extended_length_path_if_long(compiled), ec))
    {
        return {};
    }
    return compiled;
}

} // namespace unravel
