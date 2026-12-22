#pragma once
#include <engine/engine_export.h>

#include "traced_geometry.h"

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>
#include <hpp/span.hpp>
#include <math/math.h>

#include <cstdint>
#include <string>
#include <vector>

namespace unravel
{
class mesh;

/// The extension of the file that keeps the triangles of a mesh as rays meet them (get_traced_mesh_file).
constexpr const char* traced_mesh_extension = ".path_trace";

/// One LOD of a submesh, as a mesh's list of them says it (traced_mesh).
struct traced_lod
{
    /// How far from this LOD's surface the submesh's vertices at full detail lie at most, in the submesh's own space; at
    /// least that of the LOD before it. 0 for the full detail.
    float error = 0.0f;
    uint32_t triangle_count = 0;
    traced_extent extent;
    /// Where its rows start in the mesh's file: the trees' buffer's, then the vertices' buffer's.
    uint64_t file_offset = 0;
};

struct traced_submesh
{
    /// Of all its LODs, in its own space.
    math::bbox bounds;
    /// The most detailed first; none for a submesh rays do not meet (a skinned one, or one with no triangle a ray can hit).
    /// A LOD of the mesh in which the submesh takes no less room than in the one before is not among them.
    std::vector<traced_lod> lods;
};

/// What a mesh's file starts with: the bytes of the binary document after it, which holds the version, the fingerprint and the
/// submeshes, and their hash. The rows of every LOD follow the document.
struct traced_mesh_file_start
{
    uint64_t header_bytes = 0;
    /// Tells one file from another that took its place.
    uint64_t header_hash = 0;
};

/**
 * @brief A mesh as rays meet it: what LODs each of its submeshes has, and their geometry, each LOD of each submesh whole in
 *        itself and read alone (read_traced_geometry).
 */
struct traced_mesh
{
    /// Every submesh, in the mesh's order.
    std::vector<traced_submesh> submeshes;
    /// The geometry of each submesh's LODs, for a mesh that was built and not read from its file; empty otherwise.
    std::vector<std::vector<traced_geometry>> geometries;
    /// The file the geometry is read from as it is asked for, and how it starts; empty for a mesh that keeps it.
    fs::path file;
    traced_mesh_file_start file_start;
};

/// The file beside the compiled mesh at @p compiled_mesh_path that keeps it as rays meet it (load_or_build_traced_mesh).
ENGINE_EXPORT auto get_traced_mesh_file(const std::string& compiled_mesh_path) -> std::string;

/**
 * @brief Packs every LOD of every submesh of @p source that is not skinned, with a tree of its own, and measures how far
 *        each LOD lies from the full detail. The geometry stays in memory.
 *
 * Slow: run it off the main thread, on a mesh no one changes or releases meanwhile (the caller holds it on the main
 * thread, which also releases it: a mesh frees GPU buffers). It spreads over the background pool.
 */
ENGINE_EXPORT auto build_traced_mesh(mesh& source) -> traced_mesh;

/**
 * @brief @p source for rays: from @p file when it holds it for the mesh's data as it is now, else built (build_traced_mesh)
 *        and written there first. With an empty @p file, or one that cannot be written, its geometry stays in memory. Runs as
 *        build_traced_mesh does: off the main thread, on a mesh held meanwhile.
 */
ENGINE_EXPORT auto load_or_build_traced_mesh(mesh& source, const fs::path& file) -> traced_mesh;

/// The mesh whose fingerprint is @p fingerprint, from @p file, which its geometry is read from later; nothing when the file
/// holds another mesh, another version or is missing or damaged.
ENGINE_EXPORT auto read_traced_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<traced_mesh>;

/// Writes @p built, the mesh whose fingerprint is @p fingerprint and whose geometry is in memory, to @p file, whole or not at
/// all.
/// The coarsest LOD of every submesh comes first in the file, then the next finer ones.
ENGINE_EXPORT auto write_traced_mesh_file(const fs::path& file, const std::string& fingerprint, const traced_mesh& built)
    -> bool;

/// Reads LOD @p lod of submesh @p submesh into the rows of both buffers, as many as its extent says. False when its file no
/// longer gives them, or is another one by now. From any thread; the file is open only meanwhile, so it can be replaced and
/// its folder moved.
ENGINE_EXPORT auto read_traced_geometry(const traced_mesh& source,
                                        uint32_t submesh,
                                        uint32_t lod,
                                        hpp::span<triangle_row> trees,
                                        hpp::span<triangle_row> vertices) -> bool;

/// Removes the file of @p source, which did not give its geometry, unless another one took its place: a mesh opened again is
/// then built, not read from it once more.
ENGINE_EXPORT void remove_damaged_file(const traced_mesh& source);

} // namespace unravel
