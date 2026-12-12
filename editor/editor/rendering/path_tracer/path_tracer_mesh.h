#pragma once

#include <filesystem/filesystem.h>
#include <math/math.h>
#include <raytracing/triangle_scene.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{
class mesh;

/// uint32 words per vertex of the path tracer's vertex data: PT_VERTEX_WORDS in path_tracer/pt_scene.sh.
constexpr uint32_t pt_vertex_words = 11;

/// One submesh of a mesh as the path tracer traces it.
struct pt_submesh
{
    /// The submesh's first triangle in the mesh's triangle list (pt_mesh::indices).
    uint32_t first_triangle = 0;
    /// Its tree over its triangles, which it numbers from first_triangle; no nodes for a submesh the path tracer
    /// does not trace (a skinned one, or one with no triangle a ray can hit).
    raytracing::gpu_tree tree;
};

/**
 * @brief A mesh's first LOD as the path tracer traces and shades it: its vertices packed for the GPU and a tree per
 *        submesh.
 */
struct pt_mesh
{
    /// pt_vertex_words words per vertex: the position (three floats); the normal, tangent and bitangent (octahedral,
    /// two 16-bit signed components each); the first and second texture coordinates (two floats each); the colour
    /// (RGBA8). A mesh without a second texture coordinate repeats its first, one without a colour is white, as the
    /// G-buffer's materials read them.
    std::vector<uint32_t> vertices;
    /// Three per triangle, into vertices.
    std::vector<uint32_t> indices;
    /// Every submesh of the first LOD, in the mesh's order.
    std::vector<pt_submesh> submeshes;
};

/**
 * @brief Packs @p source's first LOD for the path tracer and builds a tree per submesh that is not skinned.
 *
 * Slow: run it off the main thread, on a mesh no one changes or releases meanwhile (the caller holds it on the main
 * thread, which also releases it: a mesh frees GPU buffers).
 */
auto build_pt_mesh(mesh& source) -> pt_mesh;

/**
 * @brief @p source's first LOD for the path tracer: read from @p cache_file when the file holds it for the mesh's data
 *        as it is now, else built (build_pt_mesh) and written there, so the next time reads it. An empty @p cache_file
 *        builds without a file. Runs as build_pt_mesh does: off the main thread, on a mesh held meanwhile.
 */
auto load_or_build_pt_mesh(mesh& source, const fs::path& cache_file) -> pt_mesh;

} // namespace unravel
