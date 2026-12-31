#pragma once

#include <bgfx/bgfx.h>
#include <math/math.h>

#include <cstdint>
#include <vector>

/**
 * @file mesh_triangles.h
 * @brief Reading the triangles of a mesh on the CPU.
 */

namespace unravel
{

/// The vertices @p indices use, in the order of their first use, and @p indices counted through them; one index at least.
auto take_used_vertices(std::vector<uint32_t>& indices) -> std::vector<uint32_t>;

/// The positions of @p vertices in @p vertex_data, which @p format lays out; zero where it has none.
auto read_vertex_positions(const bgfx::VertexLayout& format, const uint8_t* vertex_data, const std::vector<uint32_t>& vertices)
    -> std::vector<math::vec3>;

} // namespace unravel
