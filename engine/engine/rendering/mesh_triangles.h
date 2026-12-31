#pragma once

#include <engine/assets/asset_handle.h>

#include <bgfx/bgfx.h>
#include <filesystem/filesystem.h>
#include <math/math.h>
#include <threadpp/thread_pool.h>

#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

/**
 * @file mesh_triangles.h
 * @brief Reading the triangles of a mesh on the CPU, for the data kept beside it (traced_mesh, cluster_mesh).
 */

namespace unravel
{
class mesh;

/// What one vertex attribute of a mesh unpacks to, or @p fallback when its layout has no such attribute.
struct mesh_attribute_reader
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

inline auto get_triangle_area(const math::vec3& a, const math::vec3& b, const math::vec3& c) -> float
{
    return 0.5f * math::length(math::cross(b - a, c - a));
}

/// The corners of LOD @p lod of submesh @p index of @p source, as its vertices; none when the submesh is skinned, whose
/// triangles move every frame, or the mesh does not hold it whole.
auto get_submesh_corners(mesh& source, uint32_t index, uint32_t lod) -> std::vector<uint32_t>;

/// The vertices @p indices use, in the order of their first use, and @p indices counted through them; one index at least.
auto take_used_vertices(std::vector<uint32_t>& indices) -> std::vector<uint32_t>;

/// A fingerprint of the triangles of @p source: its vertices and their layout, the triangles and submeshes of its LODs.
auto get_mesh_triangles_fingerprint(mesh& source) -> std::string;

/**
 * @brief Runs @p open on @p pool for the data kept beside @p source: it takes the mesh and gives back the data.
 *
 * The job reads the mesh. The continuation, on this thread, holds the mesh until the job ends and lets it go here, whoever
 * else does before: a mesh frees GPU buffers when its last holder releases it.
 */
template<typename Open>
auto open_beside_mesh(tpp::thread_pool& pool, const char* job_name, const std::shared_ptr<mesh>& source, Open open)
{
    using opened_type = std::invoke_result_t<Open, mesh&>;
    return pool
        .schedule(job_name,
                  [opened_mesh = source.get(), open = std::move(open)]()
                  {
                      return std::make_shared<const opened_type>(open(*opened_mesh));
                  })
        .then(tpp::this_thread::get_id(),
              [source](auto opened)
              {
                  return opened.get();
              })
        .share();
}

/// The compiled file of the mesh @p handle names, on disk or in a mounted pack, which files made from the mesh lie beside;
/// empty for a mesh without one.
auto get_compiled_mesh_file(const asset_handle<mesh>& handle) -> fs::path;

/// The positions of @p vertices in @p vertex_data, which @p format lays out; zero where it has none.
auto read_vertex_positions(const bgfx::VertexLayout& format, const uint8_t* vertex_data, const std::vector<uint32_t>& vertices)
    -> std::vector<math::vec3>;

} // namespace unravel
