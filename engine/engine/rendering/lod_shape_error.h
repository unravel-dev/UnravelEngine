#pragma once

#include <engine/rendering/mesh.h>

namespace unravel
{

/**
 * @brief Measures how far the levels of detail of @p data lie from its full detail (mesh::lod_load_data::shape_error and
 * common_shape_error).
 *
 * Distances are taken both ways, so a piece a level drops counts and so does a gap it closes: from every vertex of full
 * detail to the level, and from the vertices, the edge middles and the centers of the level's triangles to full detail.
 * They are taken at rest, so the levels of a mesh with bones or morph targets get infinite ones: not known.
 *
 * Runs on every thread of poolstl::get_current_pool().
 */
void measure_lod_shape_errors(mesh::load_data& data);

} // namespace unravel
