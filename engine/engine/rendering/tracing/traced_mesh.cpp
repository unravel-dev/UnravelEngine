#include "traced_mesh.h"

#include <engine/assets/impl/asset_writer.h>
#include <engine/meta/core/math/bbox.hpp>
#include <engine/rendering/mesh.h>

#include <bgfx/bgfx.h>
#include <concurrency/parallel.h>
#include <filesystem/file_fingerprint.h>
#include <filesystem/pack.h>
#include <logging/logging.h>
#include <serialization/binary_archive.h>
#include <serialization/types/string.hpp>
#include <serialization/types/vector.hpp>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace unravel
{
SAVE(traced_extent)
{
    try_save(ar, ser20::make_nvp("tree_rows", obj.tree_rows));
    try_save(ar, ser20::make_nvp("first_block_row", obj.first_block_row));
    try_save(ar, ser20::make_nvp("vertex_slots", obj.vertex_slots));
    try_save(ar, ser20::make_nvp("first_vertex_slot", obj.first_vertex_slot));
}

LOAD(traced_extent)
{
    try_load(ar, ser20::make_nvp("tree_rows", obj.tree_rows));
    try_load(ar, ser20::make_nvp("first_block_row", obj.first_block_row));
    try_load(ar, ser20::make_nvp("vertex_slots", obj.vertex_slots));
    try_load(ar, ser20::make_nvp("first_vertex_slot", obj.first_vertex_slot));
}

SAVE(traced_lod)
{
    try_save(ar, ser20::make_nvp("error", obj.error));
    try_save(ar, ser20::make_nvp("triangle_count", obj.triangle_count));
    try_save(ar, ser20::make_nvp("extent", obj.extent));
}

LOAD(traced_lod)
{
    try_load(ar, ser20::make_nvp("error", obj.error));
    try_load(ar, ser20::make_nvp("triangle_count", obj.triangle_count));
    try_load(ar, ser20::make_nvp("extent", obj.extent));
}

SAVE(traced_submesh)
{
    try_save(ar, ser20::make_nvp("bounds", obj.bounds));
    try_save(ar, ser20::make_nvp("lods", obj.lods));
}

LOAD(traced_submesh)
{
    try_load(ar, ser20::make_nvp("bounds", obj.bounds));
    try_load(ar, ser20::make_nvp("lods", obj.lods));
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

/// The vertices @p indices use, in the order of their first use, and @p indices counted through them; one index at least.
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

auto read_positions(mesh& source, const std::vector<uint32_t>& vertices) -> std::vector<math::vec3>
{
    const traced_attribute_reader reader{source.get_vertex_format(), source.get_system_vb()};
    std::vector<math::vec3> positions;
    positions.reserve(vertices.size());
    for(const uint32_t vertex : vertices)
    {
        positions.emplace_back(reader.read(bgfx::Attrib::Position, vertex, math::vec4(0.0f)));
    }
    return positions;
}

/// The vertices @p taken of @p source, which lie at @p positions, in traced_vertex_words words each (make_traced_geometry).
/// A mesh without a second texture coordinate repeats its first, one without a colour is white, as the G-buffer's materials
/// read them.
auto pack_traced_vertices(mesh& source, const std::vector<uint32_t>& taken, const std::vector<math::vec3>& positions)
    -> std::vector<uint32_t>
{
    const traced_attribute_reader reader{source.get_vertex_format(), source.get_system_vb()};
    // A mesh without a normal, tangent or bitangent gets +z, +x or +y.
    const math::vec4 z_axis(0.0f, 0.0f, 1.0f, 0.0f);
    const math::vec4 x_axis(1.0f, 0.0f, 0.0f, 0.0f);
    const math::vec4 y_axis(0.0f, 1.0f, 0.0f, 0.0f);
    std::vector<uint32_t> packed(taken.size() * traced_vertex_words);
    for(size_t place = 0; place < taken.size(); ++place)
    {
        const uint32_t vertex = taken[place];
        const math::vec3 normal = to_traced_basis_vector(reader.read(bgfx::Attrib::Normal, vertex, z_axis));
        const math::vec3 tangent = to_traced_basis_vector(reader.read(bgfx::Attrib::Tangent, vertex, x_axis));
        const math::vec3 bitangent = to_traced_basis_vector(reader.read(bgfx::Attrib::Bitangent, vertex, y_axis));
        const math::vec4 uv0 = reader.read(bgfx::Attrib::TexCoord0, vertex, math::vec4(0.0f));
        const math::vec4 uv1 = reader.read(bgfx::Attrib::TexCoord1, vertex, uv0);
        const math::vec4 color = reader.read(bgfx::Attrib::Color0, vertex, math::vec4(1.0f));
        const math::vec3& position = positions[place];
        uint32_t* word = packed.data() + place * traced_vertex_words;
        word[0] = math::floatBitsToUint(position.x);
        word[1] = math::floatBitsToUint(position.y);
        word[2] = math::floatBitsToUint(position.z);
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
    return packed;
}

/// Whether rays meet @p submesh: they pass a skinned one, whose triangles move every frame.
auto is_traced(const mesh::submesh* submesh) -> bool
{
    return submesh != nullptr && !submesh->skinned && submesh->face_start >= 0 && submesh->face_count > 0;
}

/// The corners of LOD @p lod of submesh @p index of @p source, as its vertices; none when rays do not meet it or the mesh does
/// not hold it whole.
auto get_traced_corners(mesh& source, uint32_t index, uint32_t lod) -> std::vector<uint32_t>
{
    const mesh::submesh* submesh = source.get_submesh(index, lod);
    const uint32_t* indices = source.get_system_ib(lod);
    if(!is_traced(submesh) || indices == nullptr ||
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

/// How far from the triangles of @p tree the vertices of submesh @p index of @p source at full detail lie at most.
auto measure_error(mesh& source, uint32_t index, const raytracing::gpu_tree& tree) -> float
{
    std::vector<uint32_t> corners = get_traced_corners(source, index, 0);
    float farthest = 0.0f;
    if(!corners.empty())
    {
        for(const math::vec3& position : read_positions(source, take_used_vertices(corners)))
        {
            // A triangle nearer than the farthest so far ends the search: this position changes nothing.
            farthest = std::max(farthest, raytracing::get_distance(tree, position, farthest));
        }
    }
    return farthest;
}

/// A LOD of a submesh as it was built; without rows when rays do not meet it.
struct built_lod
{
    traced_geometry geometry;
    uint32_t triangle_count = 0;
    float error = 0.0f;
    math::bbox bounds;
};

auto build_lod(mesh& source, uint32_t index, uint32_t lod) -> built_lod
{
    built_lod built;
    std::vector<uint32_t> indices = get_traced_corners(source, index, lod);
    if(indices.empty())
    {
        return built;
    }
    const std::vector<uint32_t> taken = take_used_vertices(indices);
    const std::vector<math::vec3> positions = read_positions(source, taken);
    raytracing::triangle_scene scene;
    raytracing::gpu_tree tree;
    if(!scene.build(positions, indices, raytracing::backend::native) || !scene.export_gpu_tree(tree) || tree.node_children.empty())
    {
        return built;
    }
    built.geometry = make_traced_geometry(pack_traced_vertices(source, taken, positions), indices, tree);
    built.triangle_count = uint32_t(indices.size() / 3);
    built.error = lod > 0 ? measure_error(source, index, tree) : 0.0f;
    built.bounds = tree.get_bounds();
    return built;
}

/// Whether @p extent takes less in one buffer than @p before, and no more in the other.
auto is_smaller(const traced_extent& extent, const traced_extent& before) -> bool
{
    return extent.tree_rows <= before.tree_rows && extent.vertex_slots <= before.vertex_slots &&
           (extent.tree_rows < before.tree_rows || extent.vertex_slots < before.vertex_slots);
}

/// Adds @p built, the next coarser LOD of @p submesh, to it and its geometry to @p geometries, unless it saves nothing.
void add_lod(built_lod&& built, traced_submesh& submesh, std::vector<traced_geometry>& geometries)
{
    const bool is_first = submesh.lods.empty();
    if(built.geometry.trees.empty() || (!is_first && !is_smaller(built.geometry.extent, submesh.lods.back().extent)))
    {
        return;
    }
    traced_lod lod;
    lod.error = is_first ? built.error : std::max(built.error, submesh.lods.back().error);
    lod.triangle_count = built.triangle_count;
    lod.extent = built.geometry.extent;
    submesh.lods.push_back(lod);
    submesh.bounds.add_point(built.bounds.min);
    submesh.bounds.add_point(built.bounds.max);
    geometries.push_back(std::move(built.geometry));
}

/// Calls @p visit(submesh, lod) for every LOD of every submesh in the order they lie in a mesh's file: the coarsest of
/// each submesh, then the next finer ones.
template<typename Visit>
void for_each_lod_in_file(const traced_mesh& source, Visit&& visit)
{
    size_t most_lods = 0;
    for(const traced_submesh& submesh : source.submeshes)
    {
        most_lods = std::max(most_lods, submesh.lods.size());
    }
    for(size_t step = 1; step <= most_lods; ++step)
    {
        for(uint32_t index = 0; index < uint32_t(source.submeshes.size()); ++index)
        {
            const size_t lod_count = source.submeshes[index].lods.size();
            if(step <= lod_count)
            {
                visit(index, uint32_t(lod_count - step));
            }
        }
    }
}

/// Gives every LOD of @p mesh its place in a file whose rows start at @p first_offset, and returns where they end.
auto place_lods_in_file(traced_mesh& mesh, uint64_t first_offset) -> uint64_t
{
    uint64_t next_offset = first_offset;
    for_each_lod_in_file(mesh,
                         [&](uint32_t submesh, uint32_t lod)
                         {
                             traced_lod& placed = mesh.submeshes[submesh].lods[lod];
                             placed.file_offset = next_offset;
                             next_offset += placed.extent.get_bytes().get_total();
                         });
    return next_offset;
}

/// Whether the parts of every LOD of @p mesh lie within its room.
auto are_extents_valid(const traced_mesh& mesh) -> bool
{
    return std::all_of(mesh.submeshes.begin(),
                       mesh.submeshes.end(),
                       [](const traced_submesh& submesh)
                       {
                           return std::all_of(submesh.lods.begin(),
                                              submesh.lods.end(),
                                              [](const traced_lod& lod)
                                              {
                                                  return lod.extent.first_block_row <= lod.extent.tree_rows &&
                                                         lod.extent.first_vertex_slot <= lod.extent.vertex_slots;
                                              });
                       });
}

/// The version of what a mesh's file holds: a new one whenever build_traced_mesh builds something else from the same mesh
/// (the vertex packing, the tree layout, the tree builder), so files written before read as missing.
constexpr uint32_t traced_mesh_file_version = 4;
/**
 * @brief A fingerprint of what build_traced_mesh reads of @p source: its vertices and their layout, the triangles and
 *        submeshes of its LODs.
 */
auto get_traced_mesh_fingerprint(mesh& source) -> std::string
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

auto read_file_start(const fs::readable_file& file, traced_mesh_file_start& out) -> bool
{
    return file.read(0, reinterpret_cast<uint8_t*>(&out), sizeof(out));
}

/// Opens the file of @p source into @p out. False when it is gone, or another one is in its place.
auto open_file_of(const traced_mesh& source, fs::readable_file& out) -> bool
{
    traced_mesh_file_start start;
    return out.open(source.file) && read_file_start(out, start) && start.header_bytes == source.file_start.header_bytes &&
           start.header_hash == source.file_start.header_hash;
}

/// Reads the document at the start of @p file into @p out, whose LODs then lie where they do in the file. False when it is
/// another mesh's than @p fingerprint names, of another version, or the file is damaged.
auto read_traced_mesh_header(const fs::readable_file& file, const std::string& fingerprint, traced_mesh& out) -> bool
{
    traced_mesh_file_start start;
    if(!read_file_start(file, start) || start.header_bytes == 0 || start.header_bytes > file.size() - sizeof(start))
    {
        return false;
    }
    std::vector<uint8_t> header(static_cast<size_t>(start.header_bytes));
    if(!file.read(sizeof(start), header.data(), header.size()) || XXH3_64bits(header.data(), header.size()) != start.header_hash)
    {
        return false;
    }
    const bool is_read = serialization::read_binary(header.data(),
                                                    header.size(),
                                                    [&](ser20::iarchive_binary_t& ar)
                                                    {
                                                        uint32_t version = 0;
                                                        std::string stored_fingerprint;
                                                        try_load(ar, ser20::make_nvp("version", version));
                                                        try_load(ar, ser20::make_nvp("fingerprint", stored_fingerprint));
                                                        return version == traced_mesh_file_version &&
                                                               stored_fingerprint == fingerprint &&
                                                               try_load(ar, ser20::make_nvp("submeshes", out.submeshes));
                                                    });
    out.file_start = start;
    return is_read && are_extents_valid(out) && place_lods_in_file(out, sizeof(start) + start.header_bytes) == file.size();
}

void write_bytes(std::ostream& stream, const void* bytes, size_t count)
{
    stream.write(static_cast<const char*>(bytes), std::streamsize(count));
}

/// Writes @p built and its @p fingerprint into @p stream, as traced_mesh_file_start says.
auto write_traced_mesh(std::ostream& stream, const std::string& fingerprint, const traced_mesh& built) -> bool
{
    std::ostringstream header_stream(std::ios::binary);
    const bool is_header_written = serialization::write_binary(header_stream,
                                                               [&](ser20::oarchive_binary_t& ar)
                                                               {
                                                                   return try_save(ar, ser20::make_nvp("version", traced_mesh_file_version)) &&
                                                                          try_save(ar, ser20::make_nvp("fingerprint", fingerprint)) &&
                                                                          try_save(ar, ser20::make_nvp("submeshes", built.submeshes));
                                                               });
    if(!is_header_written)
    {
        return false;
    }
    const std::string header = header_stream.str();
    const traced_mesh_file_start start{header.size(), XXH3_64bits(header.data(), header.size())};
    write_bytes(stream, &start, sizeof(start));
    write_bytes(stream, header.data(), header.size());
    for_each_lod_in_file(built,
                         [&](uint32_t submesh, uint32_t lod)
                         {
                             const traced_geometry& geometry = built.geometries[submesh][lod];
                             write_bytes(stream, geometry.trees.data(), geometry.trees.size() * sizeof(triangle_row));
                             write_bytes(stream, geometry.vertices.data(), geometry.vertices.size() * sizeof(triangle_row));
                         });
    return stream.good();
}

} // namespace

auto get_traced_mesh_file(const std::string& compiled_mesh_path) -> std::string
{
    return compiled_mesh_path + traced_mesh_extension;
}

auto read_traced_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<traced_mesh>
{
    fs::readable_file opened;
    traced_mesh read;
    if(!opened.open(file) || !read_traced_mesh_header(opened, fingerprint, read))
    {
        return {};
    }
    read.file = file;
    return read;
}

auto write_traced_mesh_file(const fs::path& file, const std::string& fingerprint, const traced_mesh& built) -> bool
{
    assert(built.geometries.size() == built.submeshes.size());
    fs::error_code ec;
    asset_writer::atomic_write_file(
        file,
        [&](const fs::path& temp)
        {
            std::ofstream stream(temp, std::ios::binary);
            if(!write_traced_mesh(stream, fingerprint, built))
            {
                throw std::runtime_error("The triangles were not written whole.");
            }
        },
        ec);
    if(ec)
    {
        APPLOG_WARNING("The triangles of a mesh as rays meet them could not be saved in {0}, so they are built again the next "
                       "time.",
                       file.generic_string());
    }
    return !ec;
}

auto read_traced_geometry(const traced_mesh& source,
                          uint32_t submesh,
                          uint32_t lod,
                          hpp::span<triangle_row> trees,
                          hpp::span<triangle_row> vertices) -> bool
{
    if(source.file.empty())
    {
        const traced_geometry& geometry = source.geometries[submesh][lod];
        std::copy(geometry.trees.begin(), geometry.trees.end(), trees.begin());
        std::copy(geometry.vertices.begin(), geometry.vertices.end(), vertices.begin());
        return true;
    }
    const traced_lod& asked = source.submeshes[submesh].lods[lod];
    const triangle_bytes bytes = asked.extent.get_bytes();
    fs::readable_file file;
    return open_file_of(source, file) &&
           file.read(asked.file_offset, reinterpret_cast<uint8_t*>(trees.data()), size_t(bytes.trees)) &&
           file.read(asked.file_offset + bytes.trees, reinterpret_cast<uint8_t*>(vertices.data()), size_t(bytes.vertices));
}

void remove_damaged_file(const traced_mesh& source)
{
    fs::readable_file file;
    if(!open_file_of(source, file))
    {
        return;
    }
    file.close();
    fs::error_code ec;
    fs::remove(fs::make_extended_length_path_if_long(source.file), ec);
}

auto load_or_build_traced_mesh(mesh& source, const fs::path& file) -> traced_mesh
{
    if(file.empty())
    {
        return build_traced_mesh(source);
    }
    const std::string fingerprint = get_traced_mesh_fingerprint(source);
    if(auto kept = read_traced_mesh_file(file, fingerprint))
    {
        return std::move(*kept);
    }
    traced_mesh built = build_traced_mesh(source);
    if(write_traced_mesh_file(file, fingerprint, built))
    {
        if(auto written = read_traced_mesh_file(file, fingerprint))
        {
            return std::move(*written);
        }
    }
    return built;
}

auto build_traced_mesh(mesh& source) -> traced_mesh
{
    traced_mesh out;
    const auto submesh_count = uint32_t(source.get_submeshes_count(0));
    out.submeshes.resize(submesh_count);
    out.geometries.resize(submesh_count);
    if(source.get_system_vb() == nullptr || source.get_vertex_count() == 0)
    {
        return out;
    }
    // Every LOD of every submesh on its own: a mesh may be one large submesh. One is worth its own faces, and those of the
    // full detail it is measured against.
    const uint32_t lod_count = std::max(source.get_lod_count(), 1u);
    std::vector<built_lod> built(size_t(submesh_count) * lod_count);
    std::vector<uint64_t> costs(built.size(), 0u);
    for(size_t item = 0; item < built.size(); ++item)
    {
        const auto index = uint32_t(item / lod_count);
        const auto lod = uint32_t(item % lod_count);
        const mesh::submesh* full_detail = source.get_submesh(index, 0);
        const mesh::submesh* submesh = source.get_submesh(index, lod);
        costs[item] = (submesh != nullptr ? submesh->face_count : 0u) + (lod > 0 && full_detail != nullptr ? full_detail->face_count : 0u);
    }
    const poolstl::background_scope background;
    poolstl::for_each_costliest_first_par_if(true,
                                             costs,
                                             [&](std::size_t item)
                                             {
                                                 built[item] = build_lod(source, uint32_t(item / lod_count), uint32_t(item % lod_count));
                                             });
    for(size_t item = 0; item < built.size(); ++item)
    {
        const size_t index = item / lod_count;
        add_lod(std::move(built[item]), out.submeshes[index], out.geometries[index]);
    }
    return out;
}

} // namespace unravel
