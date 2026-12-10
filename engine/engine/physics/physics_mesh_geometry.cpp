#include "physics_mesh_geometry.h"

#include <engine/physics/backend/box3d/box3d_hull.h>
#include <engine/rendering/mesh.h>

#include <graphics/graphics.h>
#include <math/transform.hpp>

#include <algorithm>
#include <memory>

namespace unravel
{
namespace
{
/// Triangles sampled when deciding the winding of a collision mesh from its normals.
constexpr uint32_t mesh_winding_sample_triangles = 256;

/**
 * @brief Decides the triangle winding of a submesh from its vertex normals.
 *
 * A one-sided reader (a physics mesh, the walkable slope of a navigation mesh) needs the outward side. The geometric
 * normal of a sampled triangle is compared against the authored vertex normals; a mirroring node transform flips the
 * answer.
 */
auto detect_mesh_clockwise_winding(const bgfx::VertexLayout& layout,
                                   const uint8_t* vertex_data,
                                   const uint32_t* index_data,
                                   uint32_t vertex_count,
                                   uint32_t face_begin,
                                   uint32_t face_end,
                                   bool mirrored) -> bool
{
    if(!layout.has(bgfx::Attrib::Normal))
    {
        return mirrored;
    }

    int clockwise_votes = 0;
    int counter_clockwise_votes = 0;
    const uint32_t face_count = face_end - face_begin;
    const uint32_t stride = std::max(1u, face_count / mesh_winding_sample_triangles);
    for(uint32_t f = face_begin; f < face_end; f += stride)
    {
        const uint32_t i0 = index_data[f * 3 + 0];
        const uint32_t i1 = index_data[f * 3 + 1];
        const uint32_t i2 = index_data[f * 3 + 2];
        if(i0 >= vertex_count || i1 >= vertex_count || i2 >= vertex_count)
        {
            continue;
        }

        float p0[4];
        float p1[4];
        float p2[4];
        bgfx::vertexUnpack(p0, bgfx::Attrib::Position, layout, vertex_data, i0);
        bgfx::vertexUnpack(p1, bgfx::Attrib::Position, layout, vertex_data, i1);
        bgfx::vertexUnpack(p2, bgfx::Attrib::Position, layout, vertex_data, i2);

        float n0[4];
        float n1[4];
        float n2[4];
        bgfx::vertexUnpack(n0, bgfx::Attrib::Normal, layout, vertex_data, i0);
        bgfx::vertexUnpack(n1, bgfx::Attrib::Normal, layout, vertex_data, i1);
        bgfx::vertexUnpack(n2, bgfx::Attrib::Normal, layout, vertex_data, i2);

        const math::vec3 v0{p0[0], p0[1], p0[2]};
        const math::vec3 v1{p1[0], p1[1], p1[2]};
        const math::vec3 v2{p2[0], p2[1], p2[2]};
        const math::vec3 geometric = math::cross(v1 - v0, v2 - v0);
        const math::vec3 authored{n0[0] + n1[0] + n2[0], n0[1] + n1[1] + n2[1], n0[2] + n1[2] + n2[2]};
        const float agreement = math::dot(geometric, authored);
        if(agreement < 0.0f)
        {
            ++clockwise_votes;
        }
        else if(agreement > 0.0f)
        {
            ++counter_clockwise_votes;
        }
    }

    const bool clockwise = clockwise_votes > counter_clockwise_votes;
    return mirrored ? !clockwise : clockwise;
}
} // namespace

void for_each_physics_mesh_geometry(mesh& mesh_ref,
                                    const math::vec3& center,
                                    const std::function<void(physics_mesh_geometry&)>& visitor)
{
    const uint8_t* vertex_data = mesh_ref.get_system_vb();
    const uint32_t* index_data = mesh_ref.get_system_ib();
    const uint32_t vertex_count = mesh_ref.get_vertex_count();
    const uint32_t face_count = mesh_ref.get_face_count();
    const auto& layout = mesh_ref.get_vertex_format();

    if(!vertex_data || !index_data || vertex_count == 0 || face_count == 0)
    {
        return;
    }
    if(layout.getOffset(bgfx::Attrib::Position) == UINT16_MAX)
    {
        return;
    }

    const auto& submeshes = mesh_ref.get_submeshes();
    const auto node_transforms = mesh_ref.get_submesh_node_transforms();

    std::vector<int32_t> remap;
    physics_mesh_geometry geometry;

    for(size_t s = 0; s < submeshes.size(); ++s)
    {
        const auto* submesh = submeshes[s];
        if(!submesh || submesh->face_start < 0 || submesh->face_count == 0)
        {
            continue;
        }
        const auto face_begin = static_cast<uint32_t>(submesh->face_start);
        if(face_begin >= face_count)
        {
            continue;
        }
        const uint32_t face_end = std::min(face_begin + submesh->face_count, face_count);

        math::transform node;
        if(s < node_transforms.size())
        {
            node = node_transforms[s];
        }
        const math::vec3 node_scale = node.get_scale();
        const bool mirrored = (node_scale.x * node_scale.y * node_scale.z) < 0.0f;

        remap.assign(vertex_count, -1);
        geometry.points.clear();
        geometry.indices.clear();
        geometry.indices.reserve(static_cast<size_t>(face_end - face_begin) * 3);

        for(uint32_t f = face_begin; f < face_end; ++f)
        {
            for(uint32_t k = 0; k < 3; ++k)
            {
                const uint32_t global_index = index_data[f * 3 + k];
                if(global_index >= vertex_count)
                {
                    geometry.indices.push_back(0);
                    continue;
                }
                int32_t local_index = remap[global_index];
                if(local_index < 0)
                {
                    float position[4];
                    bgfx::vertexUnpack(position, bgfx::Attrib::Position, layout, vertex_data, global_index);
                    const math::vec3 local{position[0], position[1], position[2]};
                    local_index = static_cast<int32_t>(geometry.points.size());
                    geometry.points.push_back(node.transform_coord(local) + center);
                    remap[global_index] = local_index;
                }
                geometry.indices.push_back(local_index);
            }
        }

        if(geometry.points.size() < 3 || geometry.indices.size() < 3)
        {
            continue;
        }

        geometry.clockwise = detect_mesh_clockwise_winding(layout,
                                                           vertex_data,
                                                           index_data,
                                                           vertex_count,
                                                           face_begin,
                                                           face_end,
                                                           mirrored);
        visitor(geometry);
    }
}

auto make_physics_hull(const std::vector<math::vec3>& points) -> physics_hull
{
    physics_hull hull;
    if(points.size() < 4)
    {
        return hull;
    }
    std::vector<b3Vec3> corners;
    corners.reserve(points.size());
    for(const auto& point : points)
    {
        corners.push_back(b3Vec3{point.x, point.y, point.z});
    }
    const std::unique_ptr<b3HullData, void (*)(b3HullData*)> made(
        box3d::create_hull_within_limits(corners.data(), int(corners.size())),
        &b3DestroyHull);
    if(!made)
    {
        return hull;
    }
    const b3Vec3* made_points = b3GetHullPoints(made.get());
    const b3HullHalfEdge* edges = b3GetHullEdges(made.get());
    const b3HullFace* faces = b3GetHullFaces(made.get());
    if(made_points == nullptr || edges == nullptr || faces == nullptr)
    {
        return hull;
    }
    for(int32_t i = 0; i < made->vertexCount; ++i)
    {
        hull.points.emplace_back(made_points[i].x, made_points[i].y, made_points[i].z);
    }
    for(int32_t f = 0; f < made->faceCount; ++f)
    {
        // A face is the loop of half-edges that starts at its own and follows each edge's next.
        const uint8_t first = faces[f].edge;
        uint8_t edge = first;
        uint8_t size = 0;
        do
        {
            hull.face_corners.push_back(edges[edge].origin);
            ++size;
            edge = edges[edge].next;
        } while(edge != first && size < made->edgeCount);
        hull.face_sizes.push_back(size);
    }
    return hull;
}

void for_each_physics_mesh_hull(mesh& mesh_ref,
                                const math::vec3& center,
                                const std::function<void(const physics_hull&)>& visitor)
{
    for_each_physics_mesh_geometry(mesh_ref,
                                   center,
                                   [&](physics_mesh_geometry& geometry)
                                   {
                                       const auto hull = make_physics_hull(geometry.points);
                                       if(!hull.empty())
                                       {
                                           visitor(hull);
                                       }
                                   });
}

} // namespace unravel
