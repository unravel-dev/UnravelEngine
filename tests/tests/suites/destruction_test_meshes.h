#pragma once

#include <asset_compiler/fracture/fracture.h>

#include <math/math.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace unravel::test
{

/// Adds a box from @p low to @p high, its faces counter-clockwise about their outward normals.
inline void add_box(fracture::source_mesh& mesh, const math::vec3& low, const math::vec3& high, std::uint32_t material = 0)
{
    struct face
    {
        math::vec3 normal;
        std::array<math::vec3, 4> corners;
    };
    const std::array<face, 6> faces{
        face{{1, 0, 0}, {math::vec3(high.x, low.y, low.z), {high.x, high.y, low.z}, {high.x, high.y, high.z}, {high.x, low.y, high.z}}},
        face{{-1, 0, 0}, {math::vec3(low.x, low.y, high.z), {low.x, high.y, high.z}, {low.x, high.y, low.z}, {low.x, low.y, low.z}}},
        face{{0, 1, 0}, {math::vec3(low.x, high.y, low.z), {low.x, high.y, high.z}, {high.x, high.y, high.z}, {high.x, high.y, low.z}}},
        face{{0, -1, 0}, {math::vec3(low.x, low.y, high.z), {low.x, low.y, low.z}, {high.x, low.y, low.z}, {high.x, low.y, high.z}}},
        face{{0, 0, 1}, {math::vec3(high.x, low.y, high.z), {high.x, high.y, high.z}, {low.x, high.y, high.z}, {low.x, low.y, high.z}}},
        face{{0, 0, -1}, {math::vec3(low.x, low.y, low.z), {low.x, high.y, low.z}, {high.x, high.y, low.z}, {high.x, low.y, low.z}}},
    };
    for(const auto& item : faces)
    {
        const auto first = std::uint32_t(mesh.vertices.size());
        for(const auto& corner : item.corners)
        {
            fracture::vertex made;
            made.position = corner;
            made.normal = item.normal;
            mesh.vertices.push_back(made);
        }
        // Check the winding against the normal, so a typo in the corners above shows as a failed check.
        const auto geometric = math::cross(item.corners[1] - item.corners[0], item.corners[2] - item.corners[0]);
        const bool outward = math::dot(geometric, item.normal) > 0.0f;
        const std::array<std::uint32_t, 6> order = outward ? std::array<std::uint32_t, 6>{0, 1, 2, 0, 2, 3}
                                                           : std::array<std::uint32_t, 6>{0, 2, 1, 0, 3, 2};
        for(const auto index : order)
        {
            mesh.indices.push_back(first + index);
        }
        mesh.triangle_materials.push_back(material);
        mesh.triangle_materials.push_back(material);
    }
    mesh.material_count = std::max(mesh.material_count, material + 1);
}

inline auto make_box(const math::vec3& low, const math::vec3& high) -> fracture::source_mesh
{
    fracture::source_mesh mesh;
    add_box(mesh, low, high);
    return mesh;
}

} // namespace unravel::test
