#pragma once

#include <engine/rendering/mesh.h>

#include <cmath>
#include <cstdint>
#include <vector>

/// How an image lies on the triangles of a mesh, for the suites that check texture coordinates and tangents.
namespace unravel::test
{

/// The first three components of attribute @p attribute of vertex @p vertex of @p data.
inline auto read_vertex_vec3(const mesh::load_data& data, bgfx::Attrib::Enum attribute, std::uint32_t vertex) -> math::vec3
{
    float value[4] = {};
    bgfx::vertexUnpack(value, attribute, data.vertex_format, data.vertex_data.data(), vertex);
    return math::vec3(value[0], value[1], value[2]);
}

/// How an image lies on one triangle. v grows down the image, as it does for every texture the engine samples.
struct triangle_texture_frame
{
    /// The unit direction the surface runs in as u grows, across the image.
    math::vec3 right{};
    /// The unit direction the surface runs in as v grows, down the image.
    math::vec3 down{};
    /// The unit mean of the triangle's vertex normals.
    math::vec3 normal{};
    /// Zero when the triangle or its texture coordinates have no area: then the directions are zero too.
    float area = 0.0f;
};

/// The frame of each triangle of @p data, in the order of its triangles.
inline auto measure_triangle_texture_frames(const mesh::load_data& data) -> std::vector<triangle_texture_frame>
{
    std::vector<triangle_texture_frame> frames;
    frames.reserve(data.triangle_data.size());
    for(const auto& triangle : data.triangle_data)
    {
        const auto a = triangle.indices[0];
        const auto b = triangle.indices[1];
        const auto c = triangle.indices[2];
        const math::vec3 origin = read_vertex_vec3(data, bgfx::Attrib::Position, a);
        const math::vec3 origin_uv = read_vertex_vec3(data, bgfx::Attrib::TexCoord0, a);
        const math::vec3 p = read_vertex_vec3(data, bgfx::Attrib::Position, b) - origin;
        const math::vec3 q = read_vertex_vec3(data, bgfx::Attrib::Position, c) - origin;
        const math::vec3 s = read_vertex_vec3(data, bgfx::Attrib::TexCoord0, b) - origin_uv;
        const math::vec3 t = read_vertex_vec3(data, bgfx::Attrib::TexCoord0, c) - origin_uv;
        const float determinant = s.x * t.y - t.x * s.y;
        const float area = math::length(math::cross(p, q)) * 0.5f;
        auto& frame = frames.emplace_back();
        if(std::abs(determinant) < 1e-12f || area < 1e-12f)
        {
            continue;
        }
        frame.right = math::normalize((p * t.y - q * s.y) / determinant);
        frame.down = math::normalize((q * s.x - p * t.x) / determinant);
        frame.normal = math::normalize(read_vertex_vec3(data, bgfx::Attrib::Normal, a) +
                                       read_vertex_vec3(data, bgfx::Attrib::Normal, b) +
                                       read_vertex_vec3(data, bgfx::Attrib::Normal, c));
        frame.area = area;
    }
    return frames;
}

/// Whether @p frame shows an image unmirrored seen from the side its normal points to.
inline auto is_unmirrored(const triangle_texture_frame& frame) -> bool
{
    return math::dot(math::cross(frame.right, frame.down), frame.normal) > 0.0f;
}

} // namespace unravel::test
