#include "mesh_triangles.h"

#include <algorithm>
#include <array>
#include <limits>

namespace unravel
{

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

} // namespace unravel
