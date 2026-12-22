#pragma once
#include <engine/engine_export.h>

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>
#include <raytracing/triangle_scene.h>

#include <cstdint>
#include <string>
#include <vector>

namespace unravel
{
class mesh;

/// uint32 words per vertex of a traced mesh: three rows of four (RT_VERTEX_ROWS in tracing/rt_world_triangles.sh).
constexpr uint32_t traced_vertex_words = 12;

/// The extension of the files that keep the trees over a mesh's triangles (get_traced_mesh_file).
constexpr const char* traced_mesh_extension = ".path_trace";

/// One submesh of a mesh as rays meet it.
struct traced_submesh
{
    /// The submesh's first triangle in the mesh's triangle list (traced_mesh::indices).
    uint32_t first_triangle = 0;
    /// Its tree over its triangles, which it numbers from first_triangle; no nodes for a submesh rays do not meet (a
    /// skinned one, or one with no triangle a ray can hit).
    raytracing::gpu_tree tree;
};

/**
 * @brief One LOD of a mesh as rays meet and shade it: its vertices packed for the GPU and a tree per submesh.
 */
struct traced_mesh
{
    /// traced_vertex_words words per vertex: the position (three floats) and the normal; the tangent, the bitangent and
    /// the first texture coordinate (two floats); the second one, the colour (RGBA8) and a word unused. The normal, the
    /// tangent and the bitangent are octahedral, two 16-bit signed components each. A mesh without a second texture
    /// coordinate repeats its first, one without a colour is white, as the G-buffer's materials read them.
    std::vector<uint32_t> vertices;
    /// Three per triangle, into vertices.
    std::vector<uint32_t> indices;
    /// Every submesh of the LOD, in the mesh's order, which is the same in each LOD.
    std::vector<traced_submesh> submeshes;
};

/// The file beside the compiled mesh at @p compiled_mesh_path that keeps the trees built over its LOD @p lod
/// (load_or_build_traced_mesh).
ENGINE_EXPORT auto get_traced_mesh_file(const std::string& compiled_mesh_path, uint32_t lod) -> std::string;

/**
 * @brief Packs LOD @p lod of @p source for rays, with the vertices its triangles use, and builds a tree per submesh that is
 *        not skinned. Of a mesh whose every submesh is skinned it packs nothing.
 *
 * Slow: run it off the main thread, on a mesh no one changes or releases meanwhile (the caller holds it on the main
 * thread, which also releases it: a mesh frees GPU buffers).
 */
ENGINE_EXPORT auto build_traced_mesh(mesh& source, uint32_t lod) -> traced_mesh;

/**
 * @brief LOD @p lod of @p source for rays: read from @p file when it holds it for the mesh's data as it is now, else built
 *        (build_traced_mesh) and written there, so the next time reads it. An empty @p file builds without one. Runs as
 *        build_traced_mesh does: off the main thread, on a mesh held meanwhile.
 */
ENGINE_EXPORT auto load_or_build_traced_mesh(mesh& source, uint32_t lod, const fs::path& file) -> traced_mesh;

/// The trees of the mesh whose fingerprint is @p fingerprint, from @p file; nothing when the file holds another mesh's,
/// another version's or is missing or damaged.
ENGINE_EXPORT auto read_traced_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<traced_mesh>;

/// Writes @p built, the trees of the mesh whose fingerprint is @p fingerprint, to @p file, whole or not at all.
ENGINE_EXPORT void write_traced_mesh_file(const fs::path& file, const std::string& fingerprint, const traced_mesh& built);

} // namespace unravel
