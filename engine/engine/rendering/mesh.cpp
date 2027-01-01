#include "mesh.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/gi/gi_scene.h>
#include <engine/rendering/gi/mesh_sdf_source.h>
#include "camera.h"
#include "generator/generator.hpp"
#include "lod_shape_error.h"
#include "glm/gtc/epsilon.hpp"

#include <graphics/index_buffer.h>
#include <graphics/vertex_buffer.h>
#include <logging/logging.h>
#include <memory/checked_delete.h>
#include <meshoptimizer/src/meshoptimizer.h>


#include <engine/engine.h>
#include <engine/assets/asset_manager.h>
#include <bx/string.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <unordered_map>

namespace unravel
{

namespace
{
//-----------------------------------------------------------------------------
// Local Module Level Namespaces.
//-----------------------------------------------------------------------------

/// The upper sheet of a create_plane plane: the generator plane turned about X to face up (+Y).
auto make_plane_upward_sheet(float width, float height, uint32_t width_segments, uint32_t height_segments)
{
    using namespace generator;
    const plane_mesh_t plane({width * 0.5f, height * 0.5f}, {width_segments, height_segments});
    return rotate_mesh(plane, math::quat(math::vec3(math::radians(-90.0f), 0.f, 0.0f)));
}

auto hf_height_at(hpp::span<const float> heights, uint32_t vx, int32_t sx, int32_t sz, int32_t ix, int32_t iz) -> double
{
    ix = std::clamp(ix, 0, sx);
    iz = std::clamp(iz, 0, sz);
    const size_t idx = static_cast<size_t>(iz) * vx + static_cast<size_t>(ix);
    return static_cast<double>(heights[idx]);
}

auto hf_dh_dt0(hpp::span<const float> heights, uint32_t vx, int32_t sx, int32_t sz, int32_t ix, int32_t iz) -> double
{
    if(sx < 1)
    {
        return 0.0;
    }
    if(ix <= 0)
    {
        return static_cast<double>(sx) * (hf_height_at(heights, vx, sx, sz, 1, iz) - hf_height_at(heights, vx, sx, sz, 0, iz));
    }
    if(ix >= sx)
    {
        return static_cast<double>(sx) *
               (hf_height_at(heights, vx, sx, sz, sx, iz) - hf_height_at(heights, vx, sx, sz, sx - 1, iz));
    }
    return static_cast<double>(sx) * 0.5 *
           (hf_height_at(heights, vx, sx, sz, ix + 1, iz) - hf_height_at(heights, vx, sx, sz, ix - 1, iz));
}

auto hf_dh_dt1(hpp::span<const float> heights, uint32_t vx, int32_t sx, int32_t sz, int32_t ix, int32_t iz) -> double
{
    if(sz < 1)
    {
        return 0.0;
    }
    if(iz <= 0)
    {
        return static_cast<double>(sz) * (hf_height_at(heights, vx, sx, sz, ix, 1) - hf_height_at(heights, vx, sx, sz, ix, 0));
    }
    if(iz >= sz)
    {
        return static_cast<double>(sz) *
               (hf_height_at(heights, vx, sx, sz, ix, sz) - hf_height_at(heights, vx, sx, sz, ix, sz - 1));
    }
    return static_cast<double>(sz) * 0.5 *
           (hf_height_at(heights, vx, sx, sz, ix, iz + 1) - hf_height_at(heights, vx, sx, sz, ix, iz - 1));
}

void create_mesh(const bgfx::VertexLayout& format,
                 const generator::any_mesh& mesh,
                 mesh::preparation_data& data,
                 math::bbox& bbox)
{
    // Determine the correct offset to any relevant elements in the vertex
    bool has_position = format.has(bgfx::Attrib::Position);
    bool has_texcoord0 = format.has(bgfx::Attrib::TexCoord0);
    bool has_normals = format.has(bgfx::Attrib::Normal);
    bool has_tangents = format.has(bgfx::Attrib::Tangent);
    bool has_bitangents = format.has(bgfx::Attrib::Bitangent);
    bool has_texcoord1 = format.has(bgfx::Attrib::TexCoord1);
    bool has_color0 = format.has(bgfx::Attrib::Color0);
    uint16_t vertex_stride = format.getStride();
    // A shape has no vertex colours (white) and one UV set, which its second set copies.
    const float white_bytes[4] = {255.0f, 255.0f, 255.0f, 255.0f};

    auto triangle_count = generator::count(mesh.triangles());
    auto vertex_count = generator::count(mesh.vertices());
    data.triangle_count = uint32_t(triangle_count);
    data.vertex_count = uint32_t(vertex_count);

    // Allocate enough space for the new vertex and triangle data
    data.vertex_data.resize(data.vertex_count * vertex_stride);
    data.vertex_flags.resize(data.vertex_count);
    data.triangle_data.resize(data.triangle_count);
    mesh::submesh submesh;
    submesh.data_group_id = 0;
    submesh.face_count = data.triangle_count;
    submesh.face_start = 0;
    submesh.vertex_count = data.vertex_count;
    submesh.vertex_start = 0;

    uint8_t* current_vertex_ptr = data.vertex_data.data();
    size_t i = 0;
    for(const auto& v : mesh.vertices())
    {
        math::vec3 position = v.position;
        math::vec4 normal = math::vec4(v.normal, 0.0f);
        math::vec2 texcoords0 = v.tex_coord;
        // Store vertex components
        if(has_position)
            bgfx::vertexPack(math::value_ptr(position),
                             false,
                             bgfx::Attrib::Position,
                             format,
                             current_vertex_ptr,
                             uint32_t(i));
        if(has_normals)
            bgfx::vertexPack(math::value_ptr(normal),
                             true,
                             bgfx::Attrib::Normal,
                             format,
                             current_vertex_ptr,
                             uint32_t(i));
        if(has_texcoord0)
            bgfx::vertexPack(math::value_ptr(texcoords0),
                             true,
                             bgfx::Attrib::TexCoord0,
                             format,
                             current_vertex_ptr,
                             uint32_t(i));
        if(has_texcoord1)
            bgfx::vertexPack(math::value_ptr(texcoords0),
                             true,
                             bgfx::Attrib::TexCoord1,
                             format,
                             current_vertex_ptr,
                             uint32_t(i));
        if(has_color0)
            bgfx::vertexPack(white_bytes, false, bgfx::Attrib::Color0, format, current_vertex_ptr, uint32_t(i));

        bbox.add_point(position);
        i++;
    }

    size_t tri_idx = 0;
    for(const auto& triangle : mesh.triangles())
    {
        const auto& indices = triangle.vertices;
        auto& tri = data.triangle_data[tri_idx];
        tri.indices[0] = uint32_t(indices[0]);
        tri.indices[1] = uint32_t(indices[1]);
        tri.indices[2] = uint32_t(indices[2]);

        tri_idx++;
    }

    // We need to generate binormals / tangents?
    data.compute_binormals = has_bitangents;
    data.compute_tangents = has_tangents;
    submesh.bbox = bbox;
    data.submeshes.emplace_back(submesh);

}

/// The submesh indices of a data group, empty for a group without any.
auto find_group_submesh_indices(const mesh::submesh_array_map_t& indices_by_group, uint32_t data_group_id)
    -> const mesh::submesh_array_indices_t&
{
    static const mesh::submesh_array_indices_t empty;
    const auto it = indices_by_group.find(data_group_id);
    return it != indices_by_group.end() ? it->second : empty;
}
} // namespace

mesh::mesh() : hardware_vb_(std::make_shared<gfx::vertex_buffer>()), hardware_ib_(std::make_shared<gfx::index_buffer>())
{
}

mesh::~mesh()
{
    dispose();
}

void mesh::dispose()
{
    // Iterate through the different submeshes in the mesh and clean up
    for(auto submesh : mesh_submeshes_)
    {
        // Just perform a standard 'disconnect' in the
        // regular unload case.
        checked_delete(submesh);
    }

    mesh_submeshes_.clear();
    // submesh_lookup_.clear();
    data_groups_.clear();

    // Release bone palettes and skin data (if any)
    bone_palettes_.clear();
    skin_bind_data_.clear();

    // Clean up preparation data.
    if(preparation_data_.owns_source)
    {
        checked_array_delete(preparation_data_.vertex_source);
    }
    preparation_data_.vertex_source = nullptr;
    preparation_data_.source_format = {};
    preparation_data_.owns_source = false;
    preparation_data_.vertex_data.clear();
    preparation_data_.vertex_flags.clear();
    preparation_data_.vertex_records.clear();
    preparation_data_.triangle_data.clear();

    // Release mesh data memory. A hardware buffer bgfx has not created yet keeps its own reference.
    system_vb_backing_.reset();
    system_ib_backing_.reset();
    gi_source_geometry_.reset();

    // The vertex channels and morph targets of a previous load: a primitive built in this mesh has none of them.
    has_vertex_colors_ = false;
    uv_set_count_ = 1;
    morph_targets_.reset();
    morph_curve_targets_.clear();

    // Clean up LOD data
    for(auto& lod : lods_)
    {
        // Clean up submeshes
        for(auto* submesh : lod.submeshes_)
        {
            checked_delete(submesh);
        }
        lod.submeshes_.clear();
        // Clean up index buffer
        lod.system_ib_backing_.reset();
        lod.system_ib_ = nullptr;
        lod.hardware_ib_.reset();
    }
    lods_.clear();
    lod_count_ = 1;
    lod_unseen_sizes_ = {};

    triangle_data_.clear();

    // Release resources
    hardware_vb_.reset();
    hardware_ib_.reset();

    // Clear variables
    preparation_data_.vertex_source = nullptr;
    preparation_data_.owns_source = false;
    preparation_data_.source_format = {};
    preparation_data_.triangle_count = 0;
    preparation_data_.vertex_count = 0;
    preparation_data_.compute_normals = false;
    preparation_data_.compute_binormals = false;
    preparation_data_.compute_tangents = false;
    prepare_status_ = mesh_status::not_prepared;
    face_count_ = 0;
    vertex_count_ = 0;
    system_vb_ = nullptr;
    vertex_format_ = {};
    system_ib_ = nullptr;
    force_tangent_generation_ = false;
    force_normal_generation_ = false;
    force_barycentric_generation_ = true;

    // Reset structures
    bbox_.reset();
    detail_bbox_.reset();
    canopy_bbox_.reset();
    canopy_normals_ = 0.0f;
    canopy_leaf_area_ = 0.0f;
    min_cluster_triangles_ = DEFAULT_MIN_CLUSTER_TRIANGLES;
    trunk_bbox_ = {};
    hull_points_.clear();
}

namespace
{
/// Zeroed storage for @p count indices, and the indices in it.
auto allocate_indices(size_t count, gfx::eviction::backing_buffer& backing) -> uint32_t*
{
    backing = std::make_shared<std::vector<uint8_t>>(count * sizeof(uint32_t));
    return reinterpret_cast<uint32_t*>(backing->data());
}

/// A byte count as text in binary units (KiB, MiB, ...), as the texture info reports memory.
auto format_memory(uint64_t bytes) -> std::string
{
    constexpr int32_t fraction_digits = 2;
    return bx::toHuman<32>(bytes, bx::Units::KibiByte, fraction_digits).getCPtr();
}

/// The memory one field level holds: its brick indirection and its surface bricks.
auto get_field_memory(const mesh_sdf& field) -> uint64_t
{
    return uint64_t(field.indirection.size()) * sizeof(uint32_t) + uint64_t(field.brick_voxels.size());
}
} // namespace

auto mesh::get_info() const -> info
{
    info result{
        .vertices = vertex_count_,
        .triangles = face_count_,
        .submeshes = uint32_t(mesh_submeshes_.size()),
        .data_groups = uint32_t(data_groups_.size()),
        .lods = {}
    };
    // Every LOD keeps its own 32-bit index list beside the base one.
    constexpr uint64_t index_bytes_per_face = 3u * sizeof(uint32_t);
    uint64_t index_bytes = uint64_t(face_count_) * index_bytes_per_face;
    // Add simplified LODs
    for(size_t i = 0; i < lods_.size(); ++i)
    {
        const auto& lod = lods_[i];
        result.lods.push_back(info::lod_info{
            .triangles = lod.face_count_,
            .percent = (static_cast<float>(lod.face_count_) / static_cast<float>(face_count_)) * 100.0f,
        });
        index_bytes += uint64_t(lod.face_count_) * index_bytes_per_face;
    }
    result.vertex_memory = format_memory(uint64_t(vertex_count_) * vertex_format_.getStride());
    result.index_memory = format_memory(index_bytes);
    result.vertex_colors = has_vertex_colors_;
    result.uv_sets = uv_set_count_;
    if(morph_targets_)
    {
        result.morph_targets = uint32_t(morph_targets_->targets.size());
        result.morphed_vertices = uint32_t(morph_targets_->morphed_vertices.size());
    }
    return result;
}
auto mesh::prepare_mesh(const bgfx::VertexLayout& format) -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    // If we are already in the process of preparing, this is a no-op.
    if(prepare_status_ == mesh_status::preparing)
    {
        return false;
    }

    if((prepare_status_ != mesh_status::preparing))
    {
        // Clear out anything which is currently loaded in the mesh.
        dispose();

    } // End if not rolling back or no need to roll back

    // We are in the process of preparing the mesh
    prepare_status_ = mesh_status::preparing;
    vertex_format_ = format;

    return true;
}

auto mesh::set_vertex_source(byte_array_t&& source, uint32_t vertex_count, const bgfx::VertexLayout& source_format)
    -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    // We can only do this if we are in the process of preparing the mesh
    if(prepare_status_ != mesh_status::preparing)
    {
        APPLOG_ERROR("Attempting to set a mesh vertex source without first calling "
                     "'prepareMesh' is not allowed.\n");
        return false;

    } // End if not preparing

    // Clear any existing source information.
    if(preparation_data_.owns_source)
    {
        checked_array_delete(preparation_data_.vertex_source);
    }
    preparation_data_.vertex_source = nullptr;
    preparation_data_.source_format = {};
    preparation_data_.owns_source = false;
    preparation_data_.vertex_records.clear();

    // Validate requirements
    if(vertex_count == 0)
    {
        return false;
    }

    // If source format matches the format we're using to prepare
    // then just store the pointer for this vertex source. Otherwise
    // we need to allocate a temporary buffer and convert the data.
    preparation_data_.source_format = source_format;
    if(source_format.m_hash == vertex_format_.m_hash)
    {
        preparation_data_.vertex_source = reinterpret_cast<uint8_t*>(source.data());

    } // End if matching
    else
    {
        preparation_data_.vertex_source = new uint8_t[vertex_count * vertex_format_.getStride()];
        preparation_data_.owns_source = true;
        bgfx::vertexConvert(vertex_format_,
                            preparation_data_.vertex_source,
                            source_format,
                            reinterpret_cast<uint8_t*>(source.data()),
                            vertex_count);
    } // End if !matching

    // Some data needs computing? These variables are essentially 'toggles'
    // that are set largely so that we can early out if it was NEVER necessary
    // to generate these components (i.e. not one single vertex needed it).
    if(!source_format.has(bgfx::Attrib::Normal) && vertex_format_.has(bgfx::Attrib::Normal))
    {
        preparation_data_.compute_normals = true;
    }
    if(!source_format.has(bgfx::Attrib::Bitangent) && vertex_format_.has(bgfx::Attrib::Bitangent))
    {
        preparation_data_.compute_binormals = true;
    }
    if(!source_format.has(bgfx::Attrib::Tangent) && vertex_format_.has(bgfx::Attrib::Tangent))
    {
        preparation_data_.compute_tangents = true;
    }

    math::vec4 normal{};
    math::vec4 tangent{};
    math::vec4 bitangent{};
    bgfx::vertexUnpack(math::value_ptr(normal), bgfx::Attrib::Normal, vertex_format_, preparation_data_.vertex_source, 0);
    bgfx::vertexUnpack(math::value_ptr(tangent), bgfx::Attrib::Tangent, vertex_format_, preparation_data_.vertex_source, 0);
    bgfx::vertexUnpack(math::value_ptr(bitangent), bgfx::Attrib::Bitangent, vertex_format_, preparation_data_.vertex_source, 0);
    if(math::epsilonEqual(math::length(normal), 0.0f, math::epsilon<float>()))
    {
        preparation_data_.compute_normals = true;
    }
    if(math::epsilonEqual(math::length(tangent), 0.0f, math::epsilon<float>()))
    {
        preparation_data_.compute_tangents = true;
    }
    if(math::epsilonEqual(math::length(bitangent), 0.0f, math::epsilon<float>()))
    {
        preparation_data_.compute_binormals = true;
    }

    preparation_data_.vertex_data = std::move(source);
    preparation_data_.vertex_count = vertex_count;
    // Success!
    return true;
}

auto mesh::set_bounding_box(const math::bbox& box) -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    bbox_ = box;
    return true;
}

auto mesh::set_submeshes(const std::vector<submesh>& submeshes) -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    // We can only do this if we are in the process of preparing the mesh
    if(prepare_status_ != mesh_status::preparing)
    {
        APPLOG_ERROR("Attempting to add primitives to a mesh without first calling "
                     "'prepareMesh' is not allowed.\n");
        return false;

    } // End if not preparing

    preparation_data_.submeshes = submeshes;

    return true;
}

auto mesh::set_primitives(triangle_array_t&& triangles) -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    // We can only do this if we are in the process of preparing the mesh
    if(prepare_status_ != mesh_status::preparing)
    {
        APPLOG_ERROR("Attempting to add primitives to a mesh without first calling "
                     "'prepareMesh' is not allowed.\n");
        return false;

    } // End if not preparing

    preparation_data_.triangle_count = triangles.size();
    preparation_data_.triangle_data = std::move(triangles);


    // Success!
    return true;
}

auto mesh::bind_armature(std::unique_ptr<armature_node>& root) -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    root_ = std::move(root);
    return true;
}

auto mesh::load_mesh(load_data&& data, bool hardware_copy) -> bool
{
    if(data.vertex_data.empty())
    {
        // A model compiled without meshes (an animation-only file, or Import Meshes off) has nothing to prepare.
        if(!data.submeshes.empty())
        {
            APPLOG_ERROR("Vertex data is empty");
        }
        return false;
    }
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    // Skin data that was not baked at compile time is baked here, the same way.
    if(data.skin_data.has_bones() && !data.skin_is_prepared && !apply_skin_to_load_data(data))
    {
        return false;
    }

    default_material_uids_ = std::move(data.default_material_uids);
    humanoid_overrides_ = std::move(data.humanoid_overrides);
    submesh_sdfs_ = std::move(data.submesh_sdfs);
    submesh_sdf_coarse_mips_ = std::move(data.submesh_sdf_coarse_mips);
    // Shared, so the card library hands a placement the compiled set itself.
    submesh_cards_.clear();
    submesh_cards_.reserve(data.submesh_cards.size());
    for(auto& cards : data.submesh_cards)
    {
        submesh_cards_.push_back(std::make_shared<const gi_mesh_cards>(std::move(cards)));
    }
    are_cards_disabled_ = data.are_cards_disabled;
    cards_lod_index_ = data.cards_lod_index;
    const bool has_skin_data = data.skin_data.has_bones();
    auto bone_palette_bones = std::move(data.bone_palette_bones);

    bool result = true;
    result &= prepare_mesh(data.vertex_format);
    // After prepare_mesh, whose dispose clears them from a previous load.
    has_vertex_colors_ = data.has_vertex_colors;
    uv_set_count_ = data.uv_set_count;
    if(!data.morph_targets.empty())
    {
        morph_targets_ = std::make_shared<const morph_target_data>(std::move(data.morph_targets));
        morph_curve_targets_ = make_morph_curve_targets(*morph_targets_);
    }
    if(data.gi_source_geometry.is_valid())
    {
        gi_source_geometry_ = std::make_shared<const sdf_source_geometry>(std::move(data.gi_source_geometry));
    }
    result &= set_bounding_box(data.bbox);
    detail_bbox_ = data.detail_bbox;
    canopy_bbox_ = data.canopy_bbox;
    canopy_normals_ = data.canopy_normals;
    canopy_leaf_area_ = data.canopy_leaf_area;
    min_cluster_triangles_ = data.min_cluster_triangles;
    trunk_bbox_ = data.trunk_bbox;
    hull_points_ = std::move(data.hull_points);
    result &= set_vertex_source(std::move(data.vertex_data), data.vertex_count, data.vertex_format);
    result &= set_primitives(std::move(data.triangle_data));
    result &= set_submeshes(data.submeshes);
    if(has_skin_data)
    {
        skin_bind_data_.clear();
        skin_bind_data_ = data.skin_data;
    }
    result &= bind_armature(data.root_node);
    result &= end_prepare(hardware_copy);

    // The palettes were baked with the skin: one per submesh.
    if(result && has_skin_data)
    {
        bone_palettes_.clear();
        const uint32_t palette_size = gfx::get_max_blend_transforms();
        bone_palettes_.reserve(data.submeshes.size());
        for(size_t palette_id = 0; palette_id < data.submeshes.size(); ++palette_id)
        {
            bone_palette palette(palette_size);
            palette.set_data_group(data.submeshes[palette_id].data_group_id);
            if(palette_id < bone_palette_bones.size())
            {
                palette.assign_bones(bone_palette_bones[palette_id]);
            }
            bone_palettes_.push_back(std::move(palette));
        }
    }

    // Restore LODs from load_data if they exist
    if(result)
    {
        result &= restore_lods_from_load_data(data);
    }

    return result;
}

auto mesh::create_plane(const bgfx::VertexLayout& format,
                        float width,
                        float height,
                        uint32_t width_segments,
                        uint32_t height_segments,
                        bool hardware_copy,
                        primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    auto upward = make_plane_upward_sheet(width, height, width_segments, height_segments);
    // The lower sheet is the upper one wound the other way: the same triangles and texture coordinates at each
    // point, so a mask or a texture lines up on both sides, as on a thin sheet seen from behind.
    auto mesh = merge_mesh(upward, flip_mesh(upward));

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    gi_source_geometry_ = std::make_shared<const sdf_source_geometry>(
        create_plane_gi_geometry(width, height, width_segments, height_segments));
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_plane_gi_geometry(float width, float height, uint32_t width_segments, uint32_t height_segments)
    -> sdf_source_geometry
{
    const generator::any_mesh upward(make_plane_upward_sheet(width, height, width_segments, height_segments));
    sdf_source_geometry geometry;
    for(const auto& v : upward.vertices())
    {
        const math::vec3 position = v.position;
        geometry.positions.push_back(position);
        geometry.bounds.add_point(position);
    }
    for(const auto& triangle : upward.triangles())
    {
        geometry.indices.push_back(uint32_t(triangle.vertices[0]));
        geometry.indices.push_back(uint32_t(triangle.vertices[1]));
        geometry.indices.push_back(uint32_t(triangle.vertices[2]));
    }
    return geometry;
}

auto mesh::create_heightfield(const bgfx::VertexLayout& format,
                              hpp::span<const float> heights,
                              uint32_t segments_x,
                              uint32_t segments_z,
                              float half_extent_x,
                              float half_extent_z,
                              float height_scale,
                              bool hardware_copy,
                              primitive_sdf sdf) -> bool
{
    const uint32_t sx = segments_x;
    const uint32_t sz = segments_z;
    if(sx < 1u || sz < 1u)
    {
        return false;
    }
    const uint32_t vx = sx + 1u;
    if(heights.size() < static_cast<size_t>(vx) * static_cast<size_t>(sz + 1u))
    {
        return false;
    }

    prepare_mesh(format);

    const double hx = static_cast<double>(half_extent_x);
    const double hz = static_cast<double>(half_extent_z);
    const double hs = static_cast<double>(height_scale);
    const int32_t isx = static_cast<int32_t>(sx);
    const int32_t isz = static_cast<int32_t>(sz);

    auto eval = [heights, vx, sx, sz, hx, hz, hs, isx, isz](const gml::dvec2& t) -> generator::mesh_vertex_t
    {
        const double fx = t[0] * static_cast<double>(sx);
        const double fz = t[1] * static_cast<double>(sz);
        int32_t ix = static_cast<int32_t>(std::lround(fx));
        int32_t iz = static_cast<int32_t>(std::lround(fz));
        ix = std::clamp(ix, 0, isx);
        iz = std::clamp(iz, 0, isz);

        generator::mesh_vertex_t v{};
        v.position[0] = (t[0] - 0.5) * 2.0 * hx;
        v.position[1] = hs * hf_height_at(heights, vx, isx, isz, ix, iz);
        v.position[2] = (t[1] - 0.5) * 2.0 * hz;
        v.tex_coord[0] = t[0];
        v.tex_coord[1] = t[1];

        const gml::dvec3 dr_dt0{2.0 * hx, hs * hf_dh_dt0(heights, vx, isx, isz, ix, iz), 0.0};
        const gml::dvec3 dr_dt1{0.0, hs * hf_dh_dt1(heights, vx, isx, isz, ix, iz), 2.0 * hz};
        v.normal = -gml::normalize(gml::cross(dr_dt1, dr_dt0));

        return v;
    };

    generator::parametric_mesh_t hf_mesh(eval, gml::ivec2{static_cast<int>(sx), static_cast<int>(sz)});
    math::quat rot(math::vec3(math::radians(-180.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(hf_mesh, rot);
    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_cube(const bgfx::VertexLayout& format,
                       float width,
                       float height,
                       float depth,
                       uint32_t width_segments,
                       uint32_t height_segments,
                       uint32_t depth_segments,
                       bool hardware_copy,
                       primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    box_mesh_t box({width * 0.5f, height * 0.5f, depth * 0.5f}, {width_segments, height_segments, depth_segments});
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(box, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}


auto mesh::create_rounded_cube(const bgfx::VertexLayout& format,
    float width,
    float height,
    float depth,
    uint32_t width_segments,
    uint32_t height_segments,
    uint32_t depth_segments,
    bool hardware_copy,
    primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    rounded_box_mesh_t rounded_box(0.05, {width * 0.5f, height * 0.5f, depth * 0.5f}, 4, {width_segments, height_segments, depth_segments});
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(rounded_box, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_sphere(const bgfx::VertexLayout& format,
                         float radius,
                         uint32_t stacks,
                         uint32_t slices,
                         bool hardware_copy,
                         primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    sphere_mesh_t sphere(radius, static_cast<int>(slices), static_cast<int>(stacks));
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(sphere, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_cylinder(const bgfx::VertexLayout& format,
                           float radius,
                           float height,
                           uint32_t stacks,
                           uint32_t slices,
                           bool hardware_copy,
                           primitive_sdf sdf) -> bool
{
    // Clear out old data.
    dispose();

    // We are in the process of preparing.
    prepare_status_ = mesh_status::preparing;
    vertex_format_ = format;

    using namespace generator;
    capped_cylinder_mesh_t cylinder(radius, height * 0.5, static_cast<int>(slices), static_cast<int>(stacks));
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(cylinder, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_capsule(const bgfx::VertexLayout& format,
                          float radius,
                          float height,
                          uint32_t stacks,
                          uint32_t slices,
                          bool hardware_copy,
                          primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    capsule_mesh_t capsule(radius, height * 0.5, static_cast<int>(slices), static_cast<int>(stacks));
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(capsule, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_cone(const bgfx::VertexLayout& format,
                       float radius,
                       float height,
                       uint32_t stacks,
                       uint32_t slices,
                       bool hardware_copy,
                       primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    capped_cone_mesh_t cone(radius, height * 0.5, static_cast<int>(slices), static_cast<int>(stacks));
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(cone, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_torus(const bgfx::VertexLayout& format,
                        float outer_radius,
                        float inner_radius,
                        uint32_t bands,
                        uint32_t sides,
                        bool hardware_copy,
                        primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    torus_mesh_t torus(inner_radius, outer_radius, static_cast<int>(sides), static_cast<int>(bands));
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(torus, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_teapot(const bgfx::VertexLayout& format,
                         bool hardware_copy,
                         primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    teapot_mesh_t teapot;
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(teapot, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_icosahedron(const bgfx::VertexLayout& format,
                              bool hardware_copy,
                              primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    icosahedron_mesh_t icosahedron;
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(icosahedron, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_dodecahedron(const bgfx::VertexLayout& format,
                               bool hardware_copy,
                               primitive_sdf sdf) -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    dodecahedron_mesh_t dodecahedron;
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(dodecahedron, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

auto mesh::create_icosphere(const bgfx::VertexLayout& format,
                            int tesselation_level,
                            bool hardware_copy,
                            primitive_sdf sdf)
    -> bool
{
    // We are in the process of preparing.
    prepare_mesh(format);

    using namespace generator;
    ico_sphere_mesh_t icosphere(1, tesselation_level + 1);
    math::quat rot(math::vec3(math::radians(-90.0f), 0.f, 0.0f));
    auto mesh = rotate_mesh(icosphere, rot);

    create_mesh(vertex_format_, mesh, preparation_data_, bbox_);
    // Finish up
    return end_prepare_primitive(hardware_copy, sdf);
}

void mesh::check_for_degenerates()
{
    // Scan the preparation data for degenerate triangles.
    uint16_t position_offset = vertex_format_.getOffset(bgfx::Attrib::Position);
    // uint16_t vertex_stride = _vertex_format.getStride();
    uint8_t* src_vertices_ptr = preparation_data_.vertex_data.data() + position_offset;

    if(preparation_data_.check_for_degenerates)
    {
        for(uint32_t i = 0; i < preparation_data_.triangle_count; ++i)
        {
            triangle& tri = preparation_data_.triangle_data[i];
            math::vec3 v1;
            float vf1[4];
            bgfx::vertexUnpack(vf1, bgfx::Attrib::Position, vertex_format_, src_vertices_ptr, tri.indices[0]);
            math::vec3 v2;
            float vf2[4];
            bgfx::vertexUnpack(vf2, bgfx::Attrib::Position, vertex_format_, src_vertices_ptr, tri.indices[1]);
            math::vec3 v3;
            float vf3[4];
            bgfx::vertexUnpack(vf3, bgfx::Attrib::Position, vertex_format_, src_vertices_ptr, tri.indices[2]);
            std::memcpy(&v1[0], vf1, 3 * sizeof(float));
            std::memcpy(&v2[0], vf2, 3 * sizeof(float));
            std::memcpy(&v3[0], vf3, 3 * sizeof(float));

            math::vec3 c = math::cross(v2 - v1, v3 - v1);
            if(math::length2(c) < (4.0f * 0.000001f * 0.000001f))
            {
                tri.flags |= triangle_flags::degenerate;
            }

        } // Next triangle
    }
}

auto mesh::end_prepare(bool hardware_copy, bool build_buffers, bool weld, bool optimize) -> bool
{
    // APPLOG_TRACE_PERF(std::chrono::milliseconds);

    // Were we previously preparing?
    if(prepare_status_ != mesh_status::preparing)
    {
        APPLOG_ERROR("Attempting to call 'end_prepare' on a mesh without first "
                     "calling 'prepare_mesh' is not "
                     "allowed.\n");
        return false;

    } // End if previously preparing

    // Check for degenerates
    check_for_degenerates();

    // Process the vertex data in order to generate any additional components that
    // may be necessary
    // (i.e. Normal, Binormal and Tangent)
    if(!generate_vertex_components(weld))
    {
        return false;
    }

    // Copy the vertex data into the system memory vertex buffer and dispose of the temporary data.
    vertex_count_ = preparation_data_.vertex_count;
    system_vb_backing_ =
        gfx::eviction::make_backing(preparation_data_.vertex_data.data(), vertex_count_ * vertex_format_.getStride());
    system_vb_ = system_vb_backing_->data();
    preparation_data_.vertex_data.clear();
    preparation_data_.vertex_flags.clear();
    preparation_data_.vertex_count = 0;

    // Index data has been updated and potentially needs to be serialized.
    if(build_buffers)
    {
        build_vb(hardware_copy);
    }

    // Allocate the memory for our system memory index buffer
    face_count_ = preparation_data_.triangle_count;
    system_ib_ = allocate_indices(size_t(face_count_) * 3, system_ib_backing_);

    // Finally perform the final sort of the mesh data in order
    // to build the index buffer and submesh tables
    if(!sort_mesh_data())
    {
        return false;
    }

    // Hardware versions of the final buffer were required?
    if(build_buffers)
    {
        build_ib(hardware_copy);
    }

    if(preparation_data_.owns_source)
    {
        checked_array_delete(preparation_data_.vertex_source);
    }
    preparation_data_.vertex_source = nullptr;

    // The mesh is now prepared
    prepare_status_ = mesh_status::prepared;
    update_same_submeshes();
    hardware_mesh_ = hardware_copy;
    optimize_mesh_ = optimize;

    // Success!
    return true;
}

void mesh::build_vb(bool hardware_copy)
{
    // A video memory copy of the mesh was requested?
    if(hardware_copy)
    {
        // Compute-read flag so the vertex buffer can be bound as a raw read-only
        // buffer (BUFFER_RAW_RO) inside shaders (e.g. vertex pulling).
        const uint16_t vb_flags = BGFX_BUFFER_COMPUTE_READ;

        // No copy: the buffer shares the mesh's vertices until bgfx's render thread has read them.
        hardware_vb_ = std::make_shared<gfx::vertex_buffer>(system_vb_backing_, vertex_format_, vb_flags);

    } // End if video memory vertex buffer required
}

void mesh::build_ib(bool hardware_copy)
{
    // Hardware versions of the final buffer were required?
    if(hardware_copy)
    {
        // Compute-read flag so the (32-bit) index buffer can be bound as a raw
        // read-only buffer (BUFFER_RAW_RO) inside shaders (e.g. vertex pulling).
        const uint16_t ib_flags = BGFX_BUFFER_INDEX32 | BGFX_BUFFER_COMPUTE_READ;

        // Allocate hardware buffer if required (i.e. it does not already exist). It shares the mesh's indices, as
        // the vertex buffer shares its vertices.
        if(!hardware_ib_)
        {
            hardware_ib_ = std::make_shared<gfx::index_buffer>(system_ib_backing_, ib_flags);
        } // End if not allocated
        else
        {
            auto ib = std::static_pointer_cast<gfx::index_buffer>(hardware_ib_);
            if(!ib->is_valid())
            {
                hardware_ib_ = std::make_shared<gfx::index_buffer>(system_ib_backing_, ib_flags);
            }
        }

    } // End if hardware buffer required
}

auto mesh::generate_adjacency(std::vector<uint32_t>& adjacency) -> bool
{
    std::map<adjacent_edge_key, uint32_t> edge_tree;
    std::map<adjacent_edge_key, uint32_t>::iterator it_edge;

    // What is the status of the mesh?
    if(prepare_status_ != mesh_status::prepared)
    {
        // Validate requirements
        if(preparation_data_.triangle_count == 0)
        {
            return false;
        }

        // Retrieve useful data offset information.
        uint16_t position_offset = vertex_format_.getOffset(bgfx::Attrib::Position);
        uint16_t vertex_stride = vertex_format_.getStride();

        // Insert all edges into the edge tree
        uint8_t* src_vertices_ptr = preparation_data_.vertex_data.data() + position_offset;
        for(uint32_t i = 0; i < preparation_data_.triangle_count; ++i)
        {
            adjacent_edge_key edge;

            // Degenerate triangles cannot participate.
            const triangle& tri = preparation_data_.triangle_data[i];
            if(tri.flags & triangle_flags::degenerate)
                continue;

            // Retrieve positions of each referenced vertex.
            const math::vec3* v1 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[0] * vertex_stride));
            const math::vec3* v2 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[1] * vertex_stride));
            const math::vec3* v3 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[2] * vertex_stride));

            // edge 1
            edge.vertex1 = v1;
            edge.vertex2 = v2;
            edge_tree[edge] = i;

            // edge 2
            edge.vertex1 = v2;
            edge.vertex2 = v3;
            edge_tree[edge] = i;

            // edge 3
            edge.vertex1 = v3;
            edge.vertex2 = v1;
            edge_tree[edge] = i;

        } // Next Face

        // Size the output array.
        adjacency.resize(preparation_data_.triangle_count * 3, 0xFFFFFFFF);

        // Now, find any adjacent edges for each triangle edge
        for(uint32_t i = 0; i < preparation_data_.triangle_count; ++i)
        {
            adjacent_edge_key edge;

            // Degenerate triangles cannot participate.
            const triangle& tri = preparation_data_.triangle_data[i];
            if(tri.flags & triangle_flags::degenerate)
            {
                continue;
            }

            // Retrieve positions of each referenced vertex.
            const math::vec3* v1 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[0] * vertex_stride));
            const math::vec3* v2 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[1] * vertex_stride));
            const math::vec3* v3 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[2] * vertex_stride));

            // Note: Notice below that the order of the edge vertices
            //       is swapped. This is because we want to find the
            //       matching ADJACENT edge, rather than simply finding
            //       the same edge that we're currently processing.

            // edge 1
            edge.vertex2 = v1;
            edge.vertex1 = v2;

            // Find the matching adjacent edge
            it_edge = edge_tree.find(edge);
            if(it_edge != edge_tree.end())
            {
                adjacency[(i * 3)] = it_edge->second;
            }

            // edge 2
            edge.vertex2 = v2;
            edge.vertex1 = v3;

            // Find the matching adjacent edge
            it_edge = edge_tree.find(edge);
            if(it_edge != edge_tree.end())
            {
                adjacency[(i * 3) + 1] = it_edge->second;
            }

            // edge 3
            edge.vertex2 = v3;
            edge.vertex1 = v1;

            // Find the matching adjacent edge
            it_edge = edge_tree.find(edge);
            if(it_edge != edge_tree.end())
            {
                adjacency[(i * 3) + 2] = it_edge->second;
            }

        } // Next Face

    } // End if not prepared
    else
    {
        // Validate requirements
        if(face_count_ == 0)
        {
            return false;
        }

        // Retrieve useful data offset information.
        uint16_t position_offset = vertex_format_.getOffset(bgfx::Attrib::Position);
        uint16_t vertex_stride = vertex_format_.getStride();

        // Insert all edges into the edge tree
        uint8_t* src_vertices_ptr = system_vb_ + position_offset;
        uint32_t* src_indices_ptr = system_ib_;
        for(uint32_t i = 0; i < face_count_; ++i, src_indices_ptr += 3)
        {
            adjacent_edge_key edge;

            // Retrieve positions of each referenced vertex.
            const auto* v1 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (src_indices_ptr[0] * vertex_stride));
            const auto* v2 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (src_indices_ptr[1] * vertex_stride));
            const auto* v3 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (src_indices_ptr[2] * vertex_stride));

            // edge 1
            edge.vertex1 = v1;
            edge.vertex2 = v2;
            edge_tree[edge] = i;

            // edge 2
            edge.vertex1 = v2;
            edge.vertex2 = v3;
            edge_tree[edge] = i;

            // edge 3
            edge.vertex1 = v3;
            edge.vertex2 = v1;
            edge_tree[edge] = i;

        } // Next Face

        // Size the output array.
        adjacency.resize(face_count_ * 3, 0xFFFFFFFF);

        // Now, find any adjacent edges for each triangle edge
        src_indices_ptr = system_ib_;
        for(uint32_t i = 0; i < face_count_; ++i, src_indices_ptr += 3)
        {
            adjacent_edge_key edge;

            // Retrieve positions of each referenced vertex.
            const math::vec3* v1 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (src_indices_ptr[0] * vertex_stride));
            const math::vec3* v2 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (src_indices_ptr[1] * vertex_stride));
            const math::vec3* v3 =
                reinterpret_cast<const math::vec3*>(src_vertices_ptr + (src_indices_ptr[2] * vertex_stride));

            // Note: Notice below that the order of the edge vertices
            //       is swapped. This is because we want to find the
            //       matching ADJACENT edge, rather than simply finding
            //       the same edge that we're currently processing.

            // edge 1
            edge.vertex2 = v1;
            edge.vertex1 = v2;

            // Find the matching adjacent edge
            it_edge = edge_tree.find(edge);
            if(it_edge != edge_tree.end())
            {
                adjacency[(i * 3)] = it_edge->second;
            }

            // edge 2
            edge.vertex2 = v2;
            edge.vertex1 = v3;

            // Find the matching adjacent edge
            it_edge = edge_tree.find(edge);
            if(it_edge != edge_tree.end())
            {
                adjacency[(i * 3) + 1] = it_edge->second;
            }

            // edge 3
            edge.vertex2 = v3;
            edge.vertex1 = v1;

            // Find the matching adjacent edge
            it_edge = edge_tree.find(edge);
            if(it_edge != edge_tree.end())
            {
                adjacency[(i * 3) + 2] = it_edge->second;
            }

        } // Next Face

    } // End if prepared

    // Success!
    return true;
}

auto mesh::get_face_count() const -> uint32_t
{
    if(prepare_status_ == mesh_status::prepared)
    {
        return face_count_;
    }
    if(prepare_status_ == mesh_status::preparing)
    {
        return static_cast<uint32_t>(preparation_data_.triangle_data.size());
    }

    return 0;
}

auto mesh::get_vertex_count() const -> uint32_t
{
    if(prepare_status_ == mesh_status::prepared)
    {
        return vertex_count_;
    }
    if(prepare_status_ == mesh_status::preparing)
    {
        return preparation_data_.vertex_count;
    }

    return 0;
}

auto mesh::runtime_sdf_bake_settings() -> mesh_sdf_bake_settings
{
    mesh_sdf_bake_settings settings;
    // This bake runs synchronously while the mesh is being created, and primitive FACES are
    // exactly representable at any resolution (distance to a plane is linear under trilinear
    // interpolation). Resolution buys EDGES and CORNERS: the field rounds them by about one
    // voxel, and the voxel scales with the entity transform - a unit cube scaled to room size
    // at 32^3 rounded its corners by ~0.5 m, opening grazing-angle gaps that leaked direct sun
    // into sealed interiors through the GI's traced shadow rays (measured: the sealed-box
    // energy-injection hunt). 64^3 halves the rounding and bakes 12-triangle primitives in
    // negligible time. It is a starting point rather than the final size: the sizing refines
    // against the surface-brick budget from here, the same as an imported mesh.
    settings.resolution = 64;
    return settings;
}

auto mesh::generate_sdf(const mesh_sdf_bake_settings& settings) -> bool
{
    APP_SCOPE_PERF("GI/Bake/Runtime Mesh SDF");
    submesh_sdfs_.clear();
    submesh_sdf_coarse_mips_.clear();
    sdf_source_geometry geometry;
    if(gi_source_geometry_)
    {
        geometry = *gi_source_geometry_;
    }
    else if(!extract_sdf_source_geometry(system_vb_, vertex_count_, vertex_format_, system_ib_, face_count_, geometry))
    {
        return false;
    }
    // One field covering everything. This path serves procedurally created primitives, which are
    // a single submesh drawn at a single transform -- the per-submesh split exists for imported
    // models, whose submeshes carry differing node transforms. A chain like an imported mesh's: its
    // coarsest level stays resident for the long-range distance queries (surface_cache_system).
    std::vector<mesh_sdf> levels;
    if(!bake_mesh_sdf_mips(geometry, settings, levels) || levels.empty())
    {
        return false;
    }
    submesh_sdfs_.push_back(std::move(levels.front()));
    submesh_sdf_coarse_mips_.emplace_back(std::make_move_iterator(levels.begin() + 1),
                                          std::make_move_iterator(levels.end()));
    return true;
}

auto mesh::end_prepare_primitive(bool hardware_copy, primitive_sdf sdf) -> bool
{
    if(!end_prepare(hardware_copy))
    {
        return false;
    }
    // A mesh created in code never passes through the asset compiler, so a field it should have is baked here,
    // when the caller asks: the bake takes from milliseconds to seconds and must not run where nobody chose it.
    // Without a field the mesh is invisible to the surface cache: it neither occludes nor bounces indirect
    // light, which is easy to miss because it still renders perfectly normally.
    //
    // A failed bake is not a failed mesh -- degenerate or sub-voxel primitives simply do not
    // participate in global illumination.
    if(sdf == primitive_sdf::baked)
    {
        generate_sdf();
    }
    return true;
}

auto mesh::get_gi_source_geometry() const -> const sdf_source_geometry*
{
    return gi_source_geometry_.get();
}

auto mesh::get_sdf(uint32_t submesh_index, uint32_t mip_level) const -> const mesh_sdf&
{
    // A shared empty field for out-of-range requests, so callers can rely on a reference and
    // detect absence with mesh_sdf::is_valid rather than having to bounds check first.
    static const mesh_sdf empty_field;
    if(submesh_index >= submesh_sdfs_.size())
    {
        return empty_field;
    }
    if(mip_level == 0)
    {
        return submesh_sdfs_[submesh_index];
    }
    if(submesh_index >= submesh_sdf_coarse_mips_.size())
    {
        return submesh_sdfs_[submesh_index];
    }
    const auto& coarse = submesh_sdf_coarse_mips_[submesh_index];
    if(coarse.empty())
    {
        return submesh_sdfs_[submesh_index];
    }
    // Clamped rather than refused: a caller walking levels for one that fits should keep getting
    // the coarsest available, not fall off the end into an invalid field.
    const size_t index = math::min<size_t>(mip_level - 1, coarse.size() - 1);
    return coarse[index];
}

auto mesh::get_sdf_mip_count(uint32_t submesh_index) const -> uint32_t
{
    if(submesh_index >= submesh_sdfs_.size() || !submesh_sdfs_[submesh_index].is_sampleable())
    {
        return 0;
    }
    if(submesh_index >= submesh_sdf_coarse_mips_.size())
    {
        return 1;
    }
    return 1u + uint32_t(submesh_sdf_coarse_mips_[submesh_index].size());
}

auto mesh::get_sdf_count() const -> uint32_t
{
    return uint32_t(submesh_sdfs_.size());
}

auto mesh::get_gi_cards(uint32_t submesh_index) const -> std::shared_ptr<const gi_mesh_cards>
{
    return submesh_index < submesh_cards_.size() ? submesh_cards_[submesh_index] : nullptr;
}

auto mesh::are_gi_cards_disabled() const -> bool
{
    return are_cards_disabled_;
}

auto mesh::get_gi_cards_lod() const -> uint32_t
{
    return math::min<uint32_t>(cards_lod_index_, uint32_t(lods_.size()));
}

auto mesh::get_gi_info() const -> gi_info
{
    gi_info result;
    uint64_t field_bytes = 0;
    uint64_t finest_field_bytes = 0;
    for(uint32_t submesh = 0; submesh < uint32_t(submesh_sdfs_.size()); ++submesh)
    {
        const mesh_sdf& field = submesh_sdfs_[submesh];
        if(!field.is_sampleable())
        {
            continue;
        }
        result.min_voxel_size = result.fields == 0 ? field.voxel_size : math::min(result.min_voxel_size, field.voxel_size);
        result.max_voxel_size = math::max(result.max_voxel_size, field.voxel_size);
        ++result.fields;
        result.two_sided_fields += field.is_two_sided ? 1u : 0u;
        result.surface_bricks += field.get_surface_brick_count();
        finest_field_bytes += get_field_memory(field);
        field_bytes += get_field_memory(field);
        if(submesh < submesh_sdf_coarse_mips_.size())
        {
            for(const mesh_sdf& level : submesh_sdf_coarse_mips_[submesh])
            {
                field_bytes += get_field_memory(level);
            }
        }
    }
    for(const auto& cards : submesh_cards_)
    {
        const uint32_t count = cards ? uint32_t(cards->cards.size()) : 0u;
        result.card_sets += count > 0 ? 1u : 0u;
        result.cards += count;
        result.max_cards_per_submesh = math::max(result.max_cards_per_submesh, count);
    }
    result.field_memory = format_memory(field_bytes);
    result.finest_field_memory = format_memory(finest_field_bytes);
    result.card_source = are_cards_disabled_ ? "Disabled" : submesh_cards_.empty() ? "Built at runtime" : "Compiled";
    result.card_memory = format_memory(uint64_t(result.cards) * sizeof(gi_card));
    result.card_table_memory =
        format_memory(uint64_t(result.cards) * gi_scene::card_stride * sizeof(math::vec4));
    return result;
}

auto mesh::get_system_vb() -> uint8_t*
{
    return system_vb_;
}

auto mesh::get_system_ib() -> uint32_t*
{
    return system_ib_;
}

auto mesh::get_system_ib(uint32_t lod_index) const -> const uint32_t*
{
    if(lod_index == 0)
    {
        return system_ib_;
    }
    return lod_index <= lods_.size() ? lods_[lod_index - 1].system_ib_ : nullptr;
}

auto mesh::get_vertex_format() const -> const bgfx::VertexLayout&
{
    return vertex_format_;
}

auto mesh::get_hardware_vb() const -> std::shared_ptr<gfx::vertex_buffer>
{
    return std::static_pointer_cast<gfx::vertex_buffer>(hardware_vb_);
}

auto mesh::get_hardware_ib(uint32_t lod_index) const -> std::shared_ptr<gfx::index_buffer>
{
    if(lod_index == 0 || lods_.empty())
    {
        return std::static_pointer_cast<gfx::index_buffer>(hardware_ib_);
    }

    if(lod_index <= lods_.size())
    {
        return std::static_pointer_cast<gfx::index_buffer>(lods_[lod_index - 1].hardware_ib_);
    }

    return std::static_pointer_cast<gfx::index_buffer>(hardware_ib_);
}

void mesh::drop_idle_indices(uint32_t idle_frames)
{
    for(uint32_t lod = 0; lod < get_lod_count(); ++lod)
    {
        gfx::eviction::drop_idle(get_hardware_ib(lod).get(), idle_frames);
    }
}

auto mesh::get_skin_bind_data() const -> const skin_bind_data&
{
    return skin_bind_data_;
}

auto mesh::get_bone_palettes() const -> const mesh::bone_palette_array_t&
{
    return bone_palettes_;
}

auto mesh::get_armature() const -> const std::unique_ptr<mesh::armature_node>&
{
    return root_;
}

namespace
{
void accumulate_submesh_node_transforms(const std::unique_ptr<mesh::armature_node>& node,
                                        const math::transform& parent_global,
                                        std::vector<math::transform>& out)
{
    if(!node)
    {
        return;
    }
    const math::transform global = parent_global * node->local_transform;
    for(auto submesh_index : node->submeshes)
    {
        if(submesh_index < out.size())
        {
            out[submesh_index] = global;
        }
    }
    for(const auto& child : node->children)
    {
        accumulate_submesh_node_transforms(child, global, out);
    }
}
} // namespace

auto mesh::get_submesh_node_transforms(uint32_t lod_index) const -> std::vector<math::transform>
{
    const size_t submesh_count = get_submeshes_count(lod_index);
    std::vector<math::transform> transforms(submesh_count);
    accumulate_submesh_node_transforms(root_, math::transform{}, transforms);
    return transforms;
}

auto mesh::find_lod_level(uint32_t lod_index) const -> const lod_level*
{
    return lod_index > 0 && lod_index <= lods_.size() ? &lods_[lod_index - 1] : nullptr;
}

auto mesh::get_submeshes(uint32_t lod_index) const -> const submesh_array_t&
{
    const auto* level = find_lod_level(lod_index);
    return level != nullptr ? level->submeshes_ : mesh_submeshes_;
}

auto mesh::get_submeshes_count(uint32_t lod_index) const -> size_t
{
    return get_submeshes(lod_index).size();
}

auto mesh::get_submesh(uint32_t submesh_index, uint32_t lod_index) const -> const submesh*
{
    const auto& submeshes = get_submeshes(lod_index);
    if(submesh_index < submeshes.size())
    {
        return submeshes[submesh_index];
    }
    return nullptr;
}

auto mesh::get_submesh_index(const submesh* s, uint32_t lod_index) const -> int
{
    const auto& submeshes = get_submeshes(lod_index);
    int index = -1;
    for(const auto& submesh : submeshes)
    {
        index++;
        if(submesh == s)
        {
            return index;
        }
    }

    return -1;
}

auto mesh::find_submesh_index_by_stable_id(uint32_t stable_id, uint32_t lod_index) const -> int
{
    if(stable_id == 0)
    {
        return -1;
    }

    const auto& submeshes = get_submeshes(lod_index);
    for(size_t i = 0; i < submeshes.size(); ++i)
    {
        if(submeshes[i] != nullptr && submeshes[i]->stable_id == stable_id)
        {
            return static_cast<int>(i);
        }
    }

    return -1;
}


auto mesh::get_lod_count() const -> uint32_t
{
    return lod_count_;
}

auto mesh::get_lod_unseen_sizes() const -> const lod_unseen_sizes&
{
    return lod_unseen_sizes_;
}

auto mesh::get_lod_face_count(uint32_t lod_index) const -> uint32_t
{
    if(lod_index == 0)
    {
        return face_count_;
    }

    if(lod_index > 0 && lod_index <= lods_.size())
    {
        return lods_[lod_index - 1].face_count_;
    }

    return 0;
}

auto mesh::get_lod_index_data(uint32_t lod_index, std::vector<uint32_t>& out_indices, float& out_error) const -> bool
{
    if(lod_index == 0)
    {
        // Base LOD - return original index buffer
        if(!system_ib_ || face_count_ == 0)
        {
            return false;
        }
        out_indices.resize(face_count_ * 3);
        std::memcpy(out_indices.data(), system_ib_, face_count_ * 3 * sizeof(uint32_t));
        out_error = 0.0f;
        return true;
    }

    if(lod_index > 0 && lod_index <= lods_.size())
    {
        const auto& lod = lods_[lod_index - 1];
        if(!lod.system_ib_ || lod.face_count_ == 0)
        {
            return false;
        }
        out_indices.resize(lod.face_count_ * 3);
        std::memcpy(out_indices.data(), lod.system_ib_, lod.face_count_ * 3 * sizeof(uint32_t));
        out_error = lod.simplification_error_;
        return true;
    }

    return false;
}

auto mesh::get_max_lod_count() -> uint32_t
{
    return 1 + get_max_generated_lod_count();
}

auto mesh::get_max_generated_lod_count() -> uint32_t
{
    return 5;
}

auto mesh::generate_default_lod_configs(const load_data& data, float target_error) -> std::vector<std::pair<size_t, float>>
{
    std::vector<std::pair<size_t, float>> lod_configs;
    
    auto max_lod_count = get_max_generated_lod_count();
    for(uint32_t i = 1; i <= max_lod_count; ++i)
    {
        // Only generate LODs for meshes with enough triangles
        size_t base_tri_count = data.triangle_count;
        lod_configs.push_back({base_tri_count / (1 << i), target_error * i});
    }
    
    return lod_configs;
}

namespace
{
/// Bone influences a vertex keeps: the blend weight and blend index attributes hold four.
constexpr size_t MAX_VERTEX_INFLUENCES = 4;
/// Bones the corners of one triangle reach at most.
constexpr size_t MAX_TRIANGLE_BONES = 3 * MAX_VERTEX_INFLUENCES;

/// Where a submesh went when its skin was baked: the first submesh it became and how many.
struct submesh_split
{
    uint32_t first_piece = 0;
    uint32_t piece_count = 1;
};

/// Faces of one submesh whose bones together fit one palette.
struct skin_piece
{
    std::vector<uint32_t> faces;
    /// The bones the faces reach, ascending once the submesh is split.
    std::vector<uint32_t> bones;
    /// Whether each bone of the skin is in bones.
    std::vector<bool> has_bone;
};

/// Whether every face range, every corner and the vertex data of @p data stay inside what it holds.
auto has_valid_topology(const mesh::load_data& data) -> bool
{
    const size_t face_count = data.triangle_data.size();
    const bool are_ranges_valid = std::all_of(data.submeshes.begin(),
                                              data.submeshes.end(),
                                              [&](const mesh::submesh& submesh)
                                              {
                                                  return submesh.face_count == 0 ||
                                                         (submesh.face_start >= 0 &&
                                                          size_t(submesh.face_start) + submesh.face_count <= face_count);
                                              });
    const bool are_corners_valid = std::all_of(data.triangle_data.begin(),
                                               data.triangle_data.end(),
                                               [&](const mesh::triangle& face)
                                               {
                                                   return std::all_of(face.indices.begin(),
                                                                      face.indices.end(),
                                                                      [&](uint32_t index)
                                                                      {
                                                                          return index < data.vertex_count;
                                                                      });
                                               });
    const bool is_vertex_data_complete =
        data.vertex_data.size() >= size_t(data.vertex_count) * data.vertex_format.getStride();
    return are_ranges_valid && are_corners_valid && is_vertex_data_complete && data.triangle_count <= face_count;
}

/// Drops all but the MAX_VERTEX_INFLUENCES strongest influences of @p vertex.
void keep_strongest_influences(skin_bind_data::vertex_data& vertex)
{
    std::vector<size_t> order(vertex.influences.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(),
                     order.end(),
                     [&](size_t left, size_t right)
                     {
                         return vertex.weights[left] > vertex.weights[right];
                     });
    order.resize(MAX_VERTEX_INFLUENCES);
    std::vector<int32_t> influences;
    std::vector<float> weights;
    for(size_t index : order)
    {
        influences.push_back(vertex.influences[index]);
        weights.push_back(vertex.weights[index]);
    }
    vertex.influences = std::move(influences);
    vertex.weights = std::move(weights);
}

/// Keeps the influences each vertex can hold and scales their weights to sum to one. The skinning shaders take the
/// weighted bone matrices as an affine transform, so a sum off one (byte-quantized source weights, dropped
/// influences) scales the vertex's world position about the origin: shading then sees it far from where it is drawn.
void normalize_vertex_influences(skin_bind_data::vertex_data_array_t& vertex_table)
{
    for(auto& vertex : vertex_table)
    {
        if(vertex.influences.size() > MAX_VERTEX_INFLUENCES)
        {
            keep_strongest_influences(vertex);
        }
        const float weight_sum = std::accumulate(vertex.weights.begin(), vertex.weights.end(), 0.0f);
        if(weight_sum <= 0.0f)
        {
            continue;
        }
        std::transform(vertex.weights.begin(),
                       vertex.weights.end(),
                       vertex.weights.begin(),
                       [weight_sum](float weight)
                       {
                           return weight / weight_sum;
                       });
    }
}

/// The distinct bones the corners of @p face are skinned by, as far as the vertices keep them.
void collect_face_bones(const mesh::triangle& face,
                        const skin_bind_data::vertex_data_array_t& vertex_table,
                        std::vector<uint32_t>& bones)
{
    bones.clear();
    for(uint32_t vertex_index : face.indices)
    {
        const auto& influences = vertex_table[vertex_index].influences;
        const size_t count = std::min(influences.size(), MAX_VERTEX_INFLUENCES);
        for(size_t i = 0; i < count; ++i)
        {
            const auto bone = static_cast<uint32_t>(influences[i]);
            if(std::find(bones.begin(), bones.end(), bone) == bones.end())
            {
                bones.push_back(bone);
            }
        }
    }
}

/// The piece with room for @p face_bones that shares the most of them, or a new piece when none has room.
auto find_piece_for(std::vector<skin_piece>& pieces,
                    const std::vector<uint32_t>& face_bones,
                    uint32_t palette_size,
                    size_t bone_count) -> skin_piece&
{
    skin_piece* best_piece = nullptr;
    size_t best_shared_count = 0;
    for(auto& piece : pieces)
    {
        const auto shared_count = size_t(std::count_if(face_bones.begin(),
                                                       face_bones.end(),
                                                       [&](uint32_t bone)
                                                       {
                                                           return piece.has_bone[bone];
                                                       }));
        const bool has_room = piece.bones.size() + (face_bones.size() - shared_count) <= palette_size;
        if(has_room && (best_piece == nullptr || shared_count > best_shared_count))
        {
            best_piece = &piece;
            best_shared_count = shared_count;
        }
    }
    if(best_piece != nullptr)
    {
        return *best_piece;
    }
    auto& piece = pieces.emplace_back();
    piece.has_bone.assign(bone_count, false);
    return piece;
}

void add_face_to_piece(skin_piece& piece, uint32_t face, const std::vector<uint32_t>& face_bones)
{
    piece.faces.push_back(face);
    for(uint32_t bone : face_bones)
    {
        if(!piece.has_bone[bone])
        {
            piece.has_bone[bone] = true;
            piece.bones.push_back(bone);
        }
    }
}

/// Groups the faces of @p submesh into pieces whose bones fit a palette of @p palette_size, keeping their order. A
/// submesh that fits gets one piece with every face; an empty one gets none.
auto split_into_pieces(const mesh::submesh& submesh,
                       const mesh::triangle_array_t& triangles,
                       const skin_bind_data::vertex_data_array_t& vertex_table,
                       size_t bone_count,
                       uint32_t palette_size) -> std::vector<skin_piece>
{
    std::vector<skin_piece> pieces;
    if(submesh.face_count == 0)
    {
        return pieces;
    }
    std::vector<uint32_t> face_bones;
    face_bones.reserve(MAX_TRIANGLE_BONES);
    const auto face_start = uint32_t(submesh.face_start);
    for(uint32_t face = face_start; face < face_start + submesh.face_count; ++face)
    {
        collect_face_bones(triangles[face], vertex_table, face_bones);
        add_face_to_piece(find_piece_for(pieces, face_bones, palette_size, bone_count), face, face_bones);
    }
    for(auto& piece : pieces)
    {
        std::sort(piece.bones.begin(), piece.bones.end());
    }
    return pieces;
}

/// Rewrites the faces of @p source over its own range, piece after piece, and returns a submesh per piece. The
/// pieces keep the source's bind-pose bounds, a conservative box for each.
auto emit_pieces(const mesh::submesh& source, const std::vector<skin_piece>& pieces, mesh::triangle_array_t& triangles)
    -> std::vector<mesh::submesh>
{
    const auto face_start = std::ptrdiff_t(source.face_start);
    const mesh::triangle_array_t source_faces(triangles.begin() + face_start,
                                              triangles.begin() + face_start + std::ptrdiff_t(source.face_count));
    std::vector<mesh::submesh> piece_submeshes;
    piece_submeshes.reserve(pieces.size());
    auto next_face = size_t(face_start);
    for(const auto& piece : pieces)
    {
        auto& piece_submesh = piece_submeshes.emplace_back(source);
        piece_submesh.face_start = int32_t(next_face);
        piece_submesh.face_count = uint32_t(piece.faces.size());
        piece_submesh.vertex_start = -1;
        piece_submesh.vertex_count = 0;
        for(uint32_t face : piece.faces)
        {
            triangles[next_face++] = source_faces[size_t(face) - size_t(face_start)];
        }
    }
    return piece_submeshes;
}

/// Points the armature nodes at the pieces their submeshes became; an index past the submeshes is dropped.
void remap_armature_submeshes(mesh::armature_node& node, const std::vector<submesh_split>& splits)
{
    std::vector<uint32_t> pieces;
    pieces.reserve(node.submeshes.size());
    for(uint32_t submesh_index : node.submeshes)
    {
        if(submesh_index >= splits.size())
        {
            continue;
        }
        const auto& split = splits[submesh_index];
        for(uint32_t piece = 0; piece < split.piece_count; ++piece)
        {
            pieces.push_back(split.first_piece + piece);
        }
    }
    node.submeshes = std::move(pieces);
    for(const auto& child : node.children)
    {
        if(child)
        {
            remap_armature_submeshes(*child, splits);
        }
    }
}

/// Keeps an array indexed by submesh in step with the splits: each piece after a submesh's first gets an empty
/// entry. An empty array, or one already out of step, stays as it is.
template<typename T>
void expand_per_submesh(std::vector<T>& entries, const std::vector<submesh_split>& splits)
{
    if(entries.size() != splits.size())
    {
        return;
    }
    std::vector<T> expanded;
    for(size_t i = 0; i < splits.size(); ++i)
    {
        expanded.push_back(std::move(entries[i]));
        expanded.resize(expanded.size() + splits[i].piece_count - 1);
    }
    entries = std::move(expanded);
}

/// Keeps what is stored per submesh in step with the pieces: armature nodes hold every piece of their submeshes,
/// arrays indexed by submesh get empty entries for the new pieces, and LODs built earlier are dropped (their index
/// lists cannot follow the new face order).
void keep_per_submesh_data_in_step(mesh::load_data& data, const std::vector<submesh_split>& splits)
{
    if(data.root_node)
    {
        remap_armature_submeshes(*data.root_node, splits);
    }
    expand_per_submesh(data.submesh_sdfs, splits);
    expand_per_submesh(data.submesh_sdf_coarse_mips, splits);
    expand_per_submesh(data.submesh_cards, splits);
    if(!data.lods.empty())
    {
        APPLOG_WARNING("The LODs of a mesh were built before its skin split submeshes, so they were dropped.");
        data.lods.clear();
    }
}

/// Widens @p submesh's vertex range over @p vertex_index.
void extend_vertex_range(mesh::submesh& submesh, uint32_t vertex_index)
{
    if(submesh.vertex_start == -1 || vertex_index < uint32_t(submesh.vertex_start))
    {
        submesh.vertex_start = int32_t(vertex_index);
    }
    if(vertex_index >= uint32_t(submesh.vertex_start) + submesh.vertex_count)
    {
        submesh.vertex_count = (vertex_index - uint32_t(submesh.vertex_start)) + 1;
    }
}

/// The vertex palette @p palette_id draws for @p vertex_index: the vertex itself when no palette or this one has it,
/// else the palette's copy of it, appended to @p vertex_table on first use and remembered in @p copies.
auto get_palette_vertex(skin_bind_data::vertex_data_array_t& vertex_table,
                        uint32_t vertex_index,
                        int32_t palette_id,
                        std::unordered_map<uint32_t, uint32_t>& copies) -> uint32_t
{
    auto& vertex = vertex_table[vertex_index];
    if(vertex.palette == -1)
    {
        vertex.palette = palette_id;
    }
    if(vertex.palette == palette_id)
    {
        return vertex_index;
    }
    const auto [copy_entry, is_new] = copies.try_emplace(vertex_index, uint32_t(vertex_table.size()));
    if(is_new)
    {
        skin_bind_data::vertex_data copy(vertex);
        copy.original_vertex = vertex_index;
        copy.palette = palette_id;
        vertex_table.push_back(std::move(copy));
    }
    return copy_entry->second;
}

/// Gives each vertex the palette of the first submesh drawing it. A later submesh with another palette draws a copy
/// of the vertex instead, and its faces are pointed at the copy.
void assign_vertex_palettes(mesh::load_data& data, skin_bind_data::vertex_data_array_t& vertex_table)
{
    std::unordered_map<uint32_t, uint32_t> copies;
    for(size_t palette_id = 0; palette_id < data.submeshes.size(); ++palette_id)
    {
        auto& submesh = data.submeshes[palette_id];
        if(submesh.face_count == 0)
        {
            continue;
        }
        copies.clear();
        const auto face_start = uint32_t(submesh.face_start);
        for(uint32_t face = face_start; face < face_start + submesh.face_count; ++face)
        {
            for(auto& vertex_index : data.triangle_data[face].indices)
            {
                vertex_index = get_palette_vertex(vertex_table, vertex_index, int32_t(palette_id), copies);
                extend_vertex_range(submesh, vertex_index);
            }
        }
    }
}

/// Adds blend weights and indices to the vertex format when it has none, fills the copied vertices and writes each
/// vertex's influences as weights and indices into its submesh's palette.
void encode_vertex_skin(mesh::load_data& data,
                        const skin_bind_data::vertex_data_array_t& vertex_table,
                        const std::vector<std::vector<uint32_t>>& palette_bones)
{
    std::vector<bone_palette> palettes;
    palettes.reserve(palette_bones.size());
    for(const auto& bones : palette_bones)
    {
        auto& palette = palettes.emplace_back(gfx::get_max_blend_transforms());
        palette.assign_bones(bones);
    }
    bgfx::VertexLayout new_format(data.vertex_format);
    const bgfx::VertexLayout original_format = data.vertex_format;
    const bool has_weights = new_format.has(bgfx::Attrib::Weight);
    const bool has_indices = new_format.has(bgfx::Attrib::Indices);
    if(!has_weights || !has_indices)
    {
        new_format.m_hash = 0;
        if(!has_weights)
        {
            new_format.add(bgfx::Attrib::Weight, 4, bgfx::AttribType::Float);
        }
        if(!has_indices)
        {
            new_format.add(bgfx::Attrib::Indices, 4, bgfx::AttribType::Float, false, true);
        }
        new_format.end();
        data.vertex_format = new_format;
    }
    const uint16_t vertex_stride = data.vertex_format.getStride();
    const uint32_t original_vertex_count = data.vertex_count;
    // Room for the copied vertices; a changed format converts the originals first.
    if(data.vertex_format.m_hash != original_format.m_hash)
    {
        const mesh::byte_array_t original_buffer(data.vertex_data);
        data.vertex_data.clear();
        data.vertex_data.resize(vertex_table.size() * vertex_stride);
        bgfx::vertexConvert(data.vertex_format,
                            data.vertex_data.data(),
                            original_format,
                            original_buffer.data(),
                            original_vertex_count);
    }
    else
    {
        data.vertex_data.resize(vertex_table.size() * vertex_stride);
    }
    uint8_t* vertices = data.vertex_data.data();
    for(size_t i = 0; i < vertex_table.size(); ++i)
    {
        const auto& vertex = vertex_table[i];
        if(vertex.palette < 0)
        {
            continue;
        }
        const auto& palette = palettes[size_t(vertex.palette)];
        if(i >= original_vertex_count)
        {
            std::memcpy(vertices + (i * vertex_stride), vertices + (vertex.original_vertex * vertex_stride), vertex_stride);
        }
        const size_t influence_count = std::min(vertex.influences.size(), MAX_VERTEX_INFLUENCES);
        if(influence_count == 0)
        {
            continue;
        }
        math::vec4 blend_weights(0.0f, 0.0f, 0.0f, 0.0f);
        math::vec4 blend_indices(0.0f, 0.0f, 0.0f, 0.0f);
        for(size_t j = 0; j < influence_count; ++j)
        {
            const auto component = static_cast<math::vec4::length_type>(j);
            blend_indices[component] =
                static_cast<float>(palette.translate_bone_to_palette(static_cast<uint32_t>(vertex.influences[j])));
            blend_weights[component] = vertex.weights[j];
        }
        bgfx::vertexPack(math::value_ptr(blend_weights), false, bgfx::Attrib::Weight, data.vertex_format, vertices, uint32_t(i));
        bgfx::vertexPack(math::value_ptr(blend_indices), false, bgfx::Attrib::Indices, data.vertex_format, vertices, uint32_t(i));
    }
    data.vertex_count = static_cast<uint32_t>(vertex_table.size());
}
} // namespace

auto mesh::apply_skin_to_load_data(load_data& data) -> bool
{
    if(!data.skin_data.has_bones())
    {
        return true;
    }
    if(!has_valid_topology(data))
    {
        APPLOG_ERROR("A skinned mesh has a submesh or a triangle that points past its data, so it was not skinned.");
        return false;
    }
    skin_bind_data::vertex_data_array_t vertex_table;
    data.skin_data.build_vertex_table(data.vertex_count, {}, vertex_table);
    normalize_vertex_influences(vertex_table);
    // Each submesh's palette is uploaded whole for its draw, so a submesh reaching more bones than one draw takes is
    // drawn in pieces whose bones fit.
    const uint32_t palette_size = gfx::get_max_blend_transforms();
    const size_t bone_count = data.skin_data.get_bones().size();
    std::vector<submesh> submeshes;
    std::vector<std::vector<uint32_t>> palette_bones;
    std::vector<submesh_split> splits;
    splits.reserve(data.submeshes.size());
    for(const auto& source : data.submeshes)
    {
        auto pieces = split_into_pieces(source, data.triangle_data, vertex_table, bone_count, palette_size);
        submesh_split split{uint32_t(submeshes.size()), 1};
        if(pieces.size() <= 1)
        {
            submeshes.push_back(source);
            palette_bones.push_back(pieces.empty() ? std::vector<uint32_t>{} : std::move(pieces.front().bones));
        }
        else
        {
            APPLOG_INFO("A skinned submesh reaches more bones than the {} one draw takes, so it is drawn in {} parts.",
                        palette_size,
                        pieces.size());
            split.piece_count = uint32_t(pieces.size());
            auto piece_submeshes = emit_pieces(source, pieces, data.triangle_data);
            submeshes.insert(submeshes.end(), piece_submeshes.begin(), piece_submeshes.end());
            for(auto& piece : pieces)
            {
                palette_bones.push_back(std::move(piece.bones));
            }
        }
        splits.push_back(split);
    }
    data.submeshes = std::move(submeshes);
    if(data.submeshes.size() != splits.size())
    {
        keep_per_submesh_data_in_step(data, splits);
    }
    const uint32_t unsplit_vertex_count = data.vertex_count;
    assign_vertex_palettes(data, vertex_table);
    encode_vertex_skin(data, vertex_table, palette_bones);
    // A vertex copied for another palette morphs as its original does.
    if(!data.morph_targets.empty() && vertex_table.size() > unsplit_vertex_count)
    {
        std::vector<std::pair<uint32_t, uint32_t>> copies;
        copies.reserve(vertex_table.size() - unsplit_vertex_count);
        for(size_t i = unsplit_vertex_count; i < vertex_table.size(); ++i)
        {
            copies.emplace_back(uint32_t(i), uint32_t(vertex_table[i].original_vertex));
        }
        add_morph_vertex_copies(data.morph_targets, copies);
    }
    // The palettes travel with the asset, so a load restores them without baking the skin again.
    data.skin_is_prepared = true;
    data.bone_palette_bones = std::move(palette_bones);
    return true;
}

namespace
{
/// A submesh with fewer separate pieces than this reduces by collapsing edges.
constexpr size_t LOD_CARD_MIN_PIECES = 16;
/// A submesh whose pieces average more triangles than this reduces by collapsing edges.
constexpr size_t LOD_CARD_MAX_PIECE_FACES = 32;
/// How many times longer a kept piece grows at most, to make up for the area of the pieces a level drops.
constexpr float LOD_CARD_MAX_GROWTH = 3.0f;
/// The share of a submesh's area that dropping pieces below a level's error may take. Past it the pieces stay: together
/// they make the submesh's shape, as the cards of a canopy do.
constexpr float LOD_MAX_PRUNED_AREA = 0.1f;
/// How far over its triangle budget a level may stay before it is simplified again across attribute seams.
constexpr float LOD_STALL_RATIO = 1.1f;
/// A submesh with at least this many vertices for each of its positions is split at nearly every vertex, as a scan
/// whose triangles carry UVs of their own is: only such a submesh is simplified again across its seams when it stalls.
constexpr float LOD_SEAM_SPLIT_RATIO = 1.5f;
/// A level is left out unless it has at least this share fewer faces than the level before it; the next, coarser one
/// may simplify further at its larger error.
constexpr float LOD_MIN_FACE_DROP = 0.02f;

/// What meshoptimizer reads of a mesh: its positions and the attributes that weigh in the error.
struct lod_simplify_source
{
    const float* positions = nullptr;
    size_t vertex_count = 0;
    size_t vertex_stride = 0;
    const float* attributes = nullptr;
    size_t attribute_stride = 0;
    const float* attribute_weights = nullptr;
    size_t attribute_count = 0;
};

/// A piece of a submesh that shares no vertex position with the rest of it: a leaf card, a needle, a twig.
struct lod_piece
{
    /// Corners of the piece's triangles, as vertex indices.
    std::vector<uint32_t> corners;
    /// Centre of the piece's area, which the piece grows about.
    math::vec3 centre{0.0f};
    /// Surface area of the piece.
    float area = 0.0f;
    /// The piece's first position, which seeds its rank so a piece keeps its place in every level.
    uint32_t first_position = 0;
    /// Order in which the levels keep pieces: higher stays longer.
    float keep_rank = 0.0f;
};

/// What the levels know of the mesh's area before they are built.
struct lod_area_context
{
    /// For each vertex, the first vertex at the same position.
    std::vector<uint32_t> position_remap;
    /// For each submesh, whether it has at least LOD_SEAM_SPLIT_RATIO vertices for each of its positions.
    std::vector<bool> split_submeshes;
    /// For each submesh, whether it is made of many small pieces, the way leaf cards and needles are, and keeps its
    /// area by dropping and growing them (Preserve Area).
    std::vector<bool> card_submeshes;
    /// For each submesh, the area of its faces at full detail.
    std::vector<float> submesh_areas;
    /// Scratch for joining positions into pieces, one entry per vertex.
    std::vector<uint32_t> piece_parents;
    /// Whether kept pieces may grow. Grown pieces are copies of their vertices, which morph targets and skins do not
    /// list.
    bool can_grow = true;
};

/// Copies of the vertices of grown pieces. They follow the mesh's own vertices, so their indices start at its count.
struct lod_vertex_copies
{
    const mesh::load_data* data = nullptr;
    std::vector<uint8_t> vertices;
    uint32_t count = 0;

    /// Takes back the copies made after the first @p kept, those of a level that is turned down.
    void keep_first(uint32_t kept)
    {
        vertices.resize(size_t(kept) * data->vertex_format.getStride());
        count = kept;
    }
};

auto read_lod_position(const mesh::load_data& data, const lod_vertex_copies& copies, uint32_t vertex) -> math::vec3
{
    const uint16_t stride = data.vertex_format.getStride();
    const uint16_t offset = data.vertex_format.getOffset(bgfx::Attrib::Position);
    const uint8_t* source = vertex < data.vertex_count
                                ? data.vertex_data.data() + size_t(vertex) * stride
                                : copies.vertices.data() + size_t(vertex - data.vertex_count) * stride;
    float position[3];
    std::memcpy(position, source + offset, sizeof(position));
    return {position[0], position[1], position[2]};
}

/// Simplifies a list of triangles with meshoptimizer and returns the corners left.
auto simplify_lod(const lod_simplify_source& source,
                  const std::vector<uint32_t>& corners,
                  size_t target_corner_count,
                  float target_error,
                  unsigned int options,
                  const unsigned char* locks,
                  float& out_error) -> std::vector<uint32_t>
{
    std::vector<uint32_t> result(corners.size());
    const size_t count = meshopt_simplifyWithAttributes(result.data(),
                                                        corners.data(),
                                                        corners.size(),
                                                        source.positions,
                                                        source.vertex_count,
                                                        source.vertex_stride,
                                                        source.attributes,
                                                        source.attribute_stride,
                                                        source.attribute_weights,
                                                        source.attribute_count,
                                                        locks,
                                                        target_corner_count,
                                                        target_error,
                                                        options,
                                                        &out_error);
    result.resize(count);
    return result;
}

auto find_lod_piece_root(std::vector<uint32_t>& parents, uint32_t position) -> uint32_t
{
    while(parents[position] != position)
    {
        parents[position] = parents[parents[position]];
        position = parents[position];
    }
    return position;
}

/// A number in (0, 1] that a position always draws.
auto get_lod_piece_draw(uint32_t position) -> float
{
    uint32_t x = position * 0x9E3779B9u;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return (float(x >> 8) + 1.0f) / 16777216.0f;
}

/// Ranks pieces in a weighted random order where a larger piece tends to stay longer, so a level keeps the pieces
/// that carry the shape and drops a spread of the rest.
void rank_lod_pieces(std::vector<lod_piece>& pieces)
{
    float total_area = 0.0f;
    for(const auto& piece : pieces)
    {
        total_area += piece.area;
    }
    const float mean_area = pieces.empty() ? 0.0f : total_area / float(pieces.size());
    for(auto& piece : pieces)
    {
        const float weight = mean_area > 0.0f ? std::max(piece.area / mean_area, 1e-6f) : 1.0f;
        piece.keep_rank = std::log(get_lod_piece_draw(piece.first_position)) / weight;
    }
    std::sort(pieces.begin(),
              pieces.end(),
              [](const lod_piece& a, const lod_piece& b)
              {
                  return a.keep_rank != b.keep_rank ? a.keep_rank > b.keep_rank : a.first_position < b.first_position;
              });
}

/// Splits triangles into the pieces that share no position, in the order the levels keep them.
auto find_lod_pieces(const mesh::load_data& data, const std::vector<uint32_t>& corners, lod_area_context& context)
    -> std::vector<lod_piece>
{
    const lod_vertex_copies no_copies{};
    auto& parents = context.piece_parents;
    const auto& remap = context.position_remap;
    for(const uint32_t corner : corners)
    {
        parents[remap[corner]] = remap[corner];
    }
    for(size_t i = 0; i + 2 < corners.size(); i += 3)
    {
        const uint32_t a = find_lod_piece_root(parents, remap[corners[i]]);
        const uint32_t b = find_lod_piece_root(parents, remap[corners[i + 1]]);
        parents[b] = a;
        const uint32_t c = find_lod_piece_root(parents, remap[corners[i + 2]]);
        parents[c] = a;
    }

    std::vector<lod_piece> pieces;
    std::unordered_map<uint32_t, size_t> piece_of_root;
    for(size_t i = 0; i + 2 < corners.size(); i += 3)
    {
        const uint32_t root = find_lod_piece_root(parents, remap[corners[i]]);
        const auto [it, is_new] = piece_of_root.emplace(root, pieces.size());
        if(is_new)
        {
            pieces.emplace_back();
            pieces.back().first_position = std::numeric_limits<uint32_t>::max();
        }
        auto& piece = pieces[it->second];
        const math::vec3 a = read_lod_position(data, no_copies, corners[i]);
        const math::vec3 b = read_lod_position(data, no_copies, corners[i + 1]);
        const math::vec3 c = read_lod_position(data, no_copies, corners[i + 2]);
        const float area = 0.5f * math::length(math::cross(b - a, c - a));
        piece.area += area;
        // Weighted by area, with a sliver of weight so a piece of degenerate triangles still has a centre.
        piece.centre += (a + b + c) * ((area + 1e-12f) / 3.0f);
        for(size_t k = 0; k < 3; ++k)
        {
            piece.corners.push_back(corners[i + k]);
            piece.first_position = std::min(piece.first_position, remap[corners[i + k]]);
        }
    }
    for(auto& piece : pieces)
    {
        const float faces = float(piece.corners.size() / 3);
        piece.centre /= piece.area + faces * 1e-12f;
    }
    rank_lod_pieces(pieces);
    return pieces;
}

auto get_lod_submesh_corners(const mesh::submesh& submesh, const std::vector<uint32_t>& base_indices)
    -> std::vector<uint32_t>
{
    const auto first = base_indices.begin() + ptrdiff_t(submesh.face_start) * 3;
    return std::vector<uint32_t>(first, first + ptrdiff_t(submesh.face_count) * 3);
}

/// Surface area of a list of triangles.
auto get_lod_area(const mesh::load_data& data, const lod_vertex_copies& copies, const std::vector<uint32_t>& corners)
    -> float
{
    float area = 0.0f;
    for(size_t i = 0; i + 2 < corners.size(); i += 3)
    {
        const math::vec3 a = read_lod_position(data, copies, corners[i]);
        const math::vec3 b = read_lod_position(data, copies, corners[i + 1]);
        const math::vec3 c = read_lod_position(data, copies, corners[i + 2]);
        area += 0.5f * math::length(math::cross(b - a, c - a));
    }
    return area;
}

/// Simplifies a submesh and drops its separate pieces smaller than the error, unless together they hold so much of
/// its area that dropping them would empty it: then they stay.
auto simplify_lod_pruned(const lod_simplify_source& source,
                         const mesh::load_data& data,
                         const std::vector<uint32_t>& corners,
                         size_t target_corner_count,
                         float target_error,
                         unsigned int options,
                         float full_area,
                         float& out_error) -> std::vector<uint32_t>
{
    auto pruned =
        simplify_lod(source, corners, target_corner_count, target_error, options | meshopt_SimplifyPrune, nullptr, out_error);
    const lod_vertex_copies no_copies{};
    if(get_lod_area(data, no_copies, pruned) >= full_area * (1.0f - LOD_MAX_PRUNED_AREA))
    {
        return pruned;
    }
    return simplify_lod(source, corners, target_corner_count, target_error, options, nullptr, out_error);
}

/// Whether a level kept well over its triangle budget.
auto is_lod_stalled(size_t corner_count, size_t target_corner_count) -> bool
{
    return float(corner_count) > float(target_corner_count) * LOD_STALL_RATIO;
}

/// Simplifies a submesh with simplify_lod_pruned. When a submesh split at nearly every vertex (@p may_cross_seams, a
/// scan) stalls well over its budget on the vertices its seams lock, the level is simplified again with collapses
/// across attribute seams allowed, which the error still weighs by the attributes they change, and the smaller of the
/// two is kept. Other submeshes keep their seams, so their UV islands keep their outlines.
auto simplify_lod_submesh(const lod_simplify_source& source,
                          const mesh::load_data& data,
                          const std::vector<uint32_t>& corners,
                          size_t target_corner_count,
                          float target_error,
                          unsigned int options,
                          float full_area,
                          bool may_cross_seams,
                          float& out_error) -> std::vector<uint32_t>
{
    auto kept = simplify_lod_pruned(source, data, corners, target_corner_count, target_error, options, full_area, out_error);
    if(!may_cross_seams || !is_lod_stalled(kept.size(), target_corner_count))
    {
        return kept;
    }
    float across_error = 0.0f;
    auto across = simplify_lod_pruned(source,
                                      data,
                                      corners,
                                      target_corner_count,
                                      target_error,
                                      options | meshopt_SimplifyPermissive,
                                      full_area,
                                      across_error);
    if(across.empty() || across.size() >= kept.size())
    {
        return kept;
    }
    out_error = across_error;
    return across;
}

/// For each submesh of @p data, whether it has at least LOD_SEAM_SPLIT_RATIO vertices for each position its triangles
/// reach, with @p position_remap giving each vertex's first vertex at its position.
auto find_split_lod_submeshes(const mesh::load_data& data,
                              const std::vector<uint32_t>& base_indices,
                              const std::vector<uint32_t>& position_remap) -> std::vector<bool>
{
    std::vector<bool> split(data.submeshes.size(), false);
    // The last submesh that counted each vertex and each position, so no list is cleared between submeshes.
    std::vector<uint32_t> vertex_seen(data.vertex_count, 0);
    std::vector<uint32_t> position_seen(data.vertex_count, 0);
    for(size_t s = 0; s < data.submeshes.size(); ++s)
    {
        const auto stamp = uint32_t(s + 1);
        size_t vertices = 0;
        size_t positions = 0;
        for(const uint32_t corner : get_lod_submesh_corners(data.submeshes[s], base_indices))
        {
            if(vertex_seen[corner] != stamp)
            {
                vertex_seen[corner] = stamp;
                ++vertices;
            }
            const uint32_t position = position_remap[corner];
            if(position_seen[position] != stamp)
            {
                position_seen[position] = stamp;
                ++positions;
            }
        }
        split[s] = positions > 0 && float(vertices) >= float(positions) * LOD_SEAM_SPLIT_RATIO;
    }
    return split;
}

auto is_lod_card_submesh(const mesh::submesh& submesh, const std::vector<lod_piece>& pieces) -> bool
{
    return pieces.size() >= LOD_CARD_MIN_PIECES && submesh.face_count <= pieces.size() * LOD_CARD_MAX_PIECE_FACES;
}

auto make_lod_area_context(const mesh::load_data& data,
                           const std::vector<uint32_t>& base_indices,
                           const lod_simplify_source& source,
                           const lod_options& options) -> lod_area_context
{
    lod_area_context context;
    const lod_vertex_copies no_copies{};
    for(const auto& submesh : data.submeshes)
    {
        context.submesh_areas.push_back(get_lod_area(data, no_copies, get_lod_submesh_corners(submesh, base_indices)));
    }
    context.position_remap.resize(data.vertex_count);
    meshopt_generatePositionRemap(context.position_remap.data(),
                                  source.positions,
                                  source.vertex_count,
                                  source.vertex_stride);
    context.split_submeshes = find_split_lod_submeshes(data, base_indices, context.position_remap);
    context.card_submeshes.assign(data.submeshes.size(), false);
    if(!options.preserve_area)
    {
        return context;
    }
    context.piece_parents.resize(data.vertex_count);
    context.can_grow = data.morph_targets.empty() && !data.skin_data.has_bones();
    for(size_t s = 0; s < data.submeshes.size(); ++s)
    {
        const auto& submesh = data.submeshes[s];
        const auto pieces = find_lod_pieces(data, get_lod_submesh_corners(submesh, base_indices), context);
        context.card_submeshes[s] = is_lod_card_submesh(submesh, pieces);
    }
    return context;
}

/// The ranked pieces a level keeps to hold its triangle budget, in rank order and at least the first: a piece larger
/// than what is left of the budget is passed over for the smaller ones after it.
auto choose_kept_lod_pieces(const std::vector<lod_piece>& pieces, size_t target_faces) -> std::vector<size_t>
{
    std::vector<size_t> kept;
    size_t faces = 0;
    for(size_t i = 0; i < pieces.size() && faces < target_faces; ++i)
    {
        const size_t piece_faces = pieces[i].corners.size() / 3;
        if(kept.empty() || faces + piece_faces <= target_faces)
        {
            kept.push_back(i);
            faces += piece_faces;
        }
    }
    return kept;
}

/// Index of a copy of @p vertex moved away from @p centre by @p growth, made once per level.
auto grow_lod_vertex(lod_vertex_copies& copies,
                     std::vector<uint32_t>& copy_of,
                     uint32_t vertex,
                     const math::vec3& centre,
                     float growth) -> uint32_t
{
    if(copy_of[vertex] != std::numeric_limits<uint32_t>::max())
    {
        return copy_of[vertex];
    }
    const auto& data = *copies.data;
    const uint16_t stride = data.vertex_format.getStride();
    const uint16_t offset = data.vertex_format.getOffset(bgfx::Attrib::Position);
    const size_t at = copies.vertices.size();
    copies.vertices.insert(copies.vertices.end(),
                           data.vertex_data.begin() + ptrdiff_t(vertex) * stride,
                           data.vertex_data.begin() + ptrdiff_t(vertex + 1) * stride);
    const math::vec3 grown = centre + (read_lod_position(data, copies, vertex) - centre) * growth;
    const float position[3] = {grown.x, grown.y, grown.z};
    std::memcpy(copies.vertices.data() + at + offset, position, sizeof(position));
    copy_of[vertex] = data.vertex_count + copies.count++;
    return copy_of[vertex];
}

/// One level of a submesh made of many small pieces. Each piece simplifies inside its outline, the level keeps the
/// ranked pieces its triangle budget holds and grows them about their centres to keep the submesh's area.
auto reduce_lod_cards(const lod_simplify_source& source,
                      const std::vector<uint32_t>& corners,
                      size_t target_faces,
                      float target_error,
                      unsigned int sparse,
                      size_t submesh_index,
                      lod_area_context& context,
                      lod_vertex_copies& copies,
                      float& out_error) -> std::vector<uint32_t>
{
    const auto& data = *copies.data;
    const auto simplified = simplify_lod(source,
                                         corners,
                                         target_faces * 3,
                                         target_error,
                                         meshopt_SimplifyLockBorder | sparse,
                                         nullptr,
                                         out_error);
    const auto pieces = find_lod_pieces(data, simplified, context);
    const auto kept = choose_kept_lod_pieces(pieces, target_faces);
    if(kept.size() < pieces.size())
    {
        // The simplifier knows nothing of the dropped pieces, nor of what the kept ones grow.
        out_error = std::numeric_limits<float>::infinity();
    }

    float kept_area = 0.0f;
    for(const size_t i : kept)
    {
        kept_area += pieces[i].area;
    }
    const float full_area = context.submesh_areas[submesh_index];
    const float growth = context.can_grow && kept_area > 0.0f
                             ? math::clamp(std::sqrt(full_area / kept_area), 1.0f, LOD_CARD_MAX_GROWTH)
                             : 1.0f;

    std::vector<uint32_t> result;
    std::vector<uint32_t> copy_of;
    if(growth > 1.001f)
    {
        copy_of.assign(data.vertex_count, std::numeric_limits<uint32_t>::max());
    }
    for(const size_t i : kept)
    {
        for(const uint32_t corner : pieces[i].corners)
        {
            result.push_back(copy_of.empty() ? corner
                                             : grow_lod_vertex(copies, copy_of, corner, pieces[i].centre, growth));
        }
    }
    return result;
}

/// Adds the grown copies to the mesh's vertices and bounds. The full-detail level keeps its own box (detail_bbox) where
/// they reach past it, and an empty one, meaning bbox, where they do not.
void append_lod_vertex_copies(mesh::load_data& data, const lod_vertex_copies& copies)
{
    // Load data made without its box bounds its own vertices, so the full-detail box is theirs.
    if(copies.count > 0 && !data.bbox.is_populated())
    {
        for(uint32_t v = 0; v < data.vertex_count; ++v)
        {
            data.bbox.add_point(read_lod_position(data, copies, v));
        }
    }
    const math::bbox detail = data.bbox;
    for(uint32_t i = 0; i < copies.count; ++i)
    {
        data.bbox.add_point(read_lod_position(data, copies, data.vertex_count + i));
    }
    data.detail_bbox = data.bbox != detail ? detail : math::bbox{};
    data.vertex_data.insert(data.vertex_data.end(), copies.vertices.begin(), copies.vertices.end());
    data.vertex_count += copies.count;
}

/// The vertex attributes the simplifier weighs beside the positions, interleaved one vertex after another.
struct lod_attributes
{
    std::vector<float> values;
    std::vector<float> weights;
    uint32_t component_count = 0;
};

/// A vertex attribute the simplifier weighs: its stream, how many of its components and how much each weighs.
struct lod_attribute_channel
{
    bgfx::Attrib::Enum attrib = bgfx::Attrib::Count;
    uint32_t components = 0;
    float weight = 0.0f;
};

/// How far its morph targets move each vertex of @p data, as a share of the farthest; empty without morph targets.
auto get_lod_morph_shares(const mesh::load_data& data) -> std::vector<float>
{
    if(data.morph_targets.empty())
    {
        return {};
    }
    auto shares = get_morph_vertex_displacements(data.morph_targets, data.vertex_count);
    const float farthest = shares.empty() ? 0.0f : *std::max_element(shares.begin(), shares.end());
    for(auto& share : shares)
    {
        share = farthest > 0.0f ? share / farthest : 0.0f;
    }
    return shares;
}

/**
 * @brief The attributes of @p data the simplifier weighs: normals, UVs and tangents, the colours and the second UV set
 * where the file had them, and how far morph targets move each vertex, so vertices that sit together at rest but part
 * in a target (closed lips, eyelids) stay apart in every level.
 */
auto pack_lod_attributes(const mesh::load_data& data) -> lod_attributes
{
    const auto& format = data.vertex_format;
    std::vector<lod_attribute_channel> channels;
    const auto add_channel = [&](bool is_weighed, bgfx::Attrib::Enum attrib, uint32_t components, float weight)
    {
        if(is_weighed && format.has(attrib))
        {
            channels.push_back({attrib, components, weight});
        }
    };
    add_channel(true, bgfx::Attrib::Normal, 3, 1.5f);
    add_channel(true, bgfx::Attrib::TexCoord0, 2, 1.0f);
    add_channel(true, bgfx::Attrib::Tangent, 3, 0.75f);
    // The colour and the second UV set count only where the file had them: white and a copy of the first set carry
    // no seam of their own.
    add_channel(data.has_vertex_colors, bgfx::Attrib::Color0, 4, 0.5f);
    add_channel(data.uv_set_count > 1, bgfx::Attrib::TexCoord1, 2, 1.0f);
    const auto morph_shares = get_lod_morph_shares(data);

    lod_attributes result;
    for(const auto& channel : channels)
    {
        result.weights.insert(result.weights.end(), channel.components, channel.weight);
    }
    if(!morph_shares.empty())
    {
        result.weights.push_back(1.0f);
    }
    result.component_count = uint32_t(result.weights.size());
    result.values.resize(size_t(data.vertex_count) * result.component_count);
    for(uint32_t vertex = 0; vertex < data.vertex_count && result.component_count > 0; ++vertex)
    {
        float* out = result.values.data() + size_t(vertex) * result.component_count;
        for(const auto& channel : channels)
        {
            float value[4];
            bgfx::vertexUnpack(value, channel.attrib, format, data.vertex_data.data(), vertex);
            std::copy_n(value, channel.components, out);
            out += channel.components;
        }
        if(!morph_shares.empty())
        {
            *out = morph_shares[vertex];
        }
    }
    return result;
}

/// What meshoptimizer reads of @p data: its positions, and @p attributes when it has any.
auto make_lod_simplify_source(const mesh::load_data& data, const lod_attributes& attributes) -> lod_simplify_source
{
    lod_simplify_source source;
    source.positions = reinterpret_cast<const float*>(data.vertex_data.data() + data.vertex_format.getOffset(bgfx::Attrib::Position));
    source.vertex_count = data.vertex_count;
    source.vertex_stride = data.vertex_format.getStride();
    if(attributes.component_count > 0)
    {
        source.attributes = attributes.values.data();
        source.attribute_stride = attributes.component_count * sizeof(float);
        source.attribute_weights = attributes.weights.data();
        source.attribute_count = attributes.component_count;
    }
    return source;
}

/// The corners of @p data's full-detail triangles, three a face.
auto get_lod_base_indices(const mesh::load_data& data) -> std::vector<uint32_t>
{
    std::vector<uint32_t> indices(size_t(data.triangle_count) * 3);
    for(uint32_t face = 0; face < data.triangle_count; ++face)
    {
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            indices[size_t(face) * 3 + corner] = data.triangle_data[face].indices[corner];
        }
    }
    return indices;
}

/// What every level of a mesh is built from.
struct lod_build_context
{
    const mesh::load_data& data;
    const std::vector<uint32_t>& base_indices;
    const lod_simplify_source& source;
    lod_area_context& areas;
    lod_vertex_copies& copies;
};

/**
 * @brief The corners of submesh @p index in a level of @p target_faces faces in all at @p target_error: its share of
 * the faces, as leaf cards dropped and grown under Preserve Area, else with its edges collapsed and the pieces below
 * the error dropped.
 */
auto simplify_lod_level_submesh(lod_build_context& build, size_t index, size_t target_faces, float target_error, float& out_error)
    -> std::vector<uint32_t>
{
    const auto& data = build.data;
    const auto& submesh = data.submeshes[index];
    const float share = float(submesh.face_count) / float(data.triangle_count);
    const size_t submesh_target = std::min(size_t(std::max(1.0f, float(target_faces) * share)), size_t(submesh.face_count));
    const auto corners = get_lod_submesh_corners(submesh, build.base_indices);
    // Open edges stay where they are, so pieces that meet other meshes keep meeting them.
    const unsigned int sparse = data.submeshes.size() > 1 ? meshopt_SimplifySparse : 0;
    if(build.areas.card_submeshes[index])
    {
        return reduce_lod_cards(build.source, corners, submesh_target, target_error, sparse, index, build.areas, build.copies, out_error);
    }
    return simplify_lod_submesh(build.source,
                                data,
                                corners,
                                submesh_target * 3,
                                target_error,
                                meshopt_SimplifyLockBorder | sparse,
                                build.areas.submesh_areas[index],
                                build.areas.split_submeshes[index],
                                out_error);
}

/// Adds @p corners to @p level as its next submesh: a copy of @p base with their faces, and with their bounds when
/// @p is_reduced (a submesh kept whole keeps its own).
void add_lod_level_submesh(mesh::lod_load_data& level,
                           const lod_build_context& build,
                           const mesh::submesh& base,
                           const std::vector<uint32_t>& corners,
                           bool is_reduced)
{
    mesh::submesh range = base;
    range.face_start = int32_t(level.face_count);
    range.face_count = uint32_t(corners.size() / 3);
    if(is_reduced)
    {
        math::bbox bounds{};
        for(const uint32_t corner : corners)
        {
            bounds.add_point(read_lod_position(build.data, build.copies, corner));
        }
        if(bounds.is_populated())
        {
            range.bbox = bounds;
        }
    }
    level.submeshes.push_back(range);
    level.index_data.insert(level.index_data.end(), corners.begin(), corners.end());
    level.face_count += range.face_count;
}

/// What turns the simplifier's error of @p submesh, a share of the longest side of its box, into a share of the diameter of
/// its bounding sphere.
auto get_lod_error_scale(const mesh::submesh& submesh) -> float
{
    const math::vec3 sides = submesh.bbox.is_populated() ? submesh.bbox.get_dimensions() : math::vec3(0.0f);
    const float diameter = math::length(sides);
    // A submesh without a box may be as long as its sphere is wide.
    return diameter > 0.0f ? std::max({sides.x, sides.y, sides.z}) / diameter : 1.0f;
}

/// One level of @p build's mesh at @p target_faces faces and @p target_error: each submesh simplified on its own, and
/// one that simplifies to nothing kept whole.
auto build_lod_level(lod_build_context& build, size_t target_faces, float target_error) -> mesh::lod_load_data
{
    mesh::lod_load_data level;
    for(size_t index = 0; index < build.data.submeshes.size(); ++index)
    {
        const auto& base = build.data.submeshes[index];
        if(base.face_count == 0)
        {
            add_lod_level_submesh(level, build, base, {}, false);
            continue;
        }
        float error = 0.0f;
        const auto corners = simplify_lod_level_submesh(build, index, target_faces, target_error, error);
        if(corners.size() < 3)
        {
            APPLOG_WARNING("Submesh {} could not be simplified at an error of {}, so it keeps its full detail in this LOD.",
                           index,
                           target_error);
            add_lod_level_submesh(level, build, base, get_lod_submesh_corners(base, build.base_indices), false);
            continue;
        }
        add_lod_level_submesh(level, build, base, corners, true);
        level.simplification_error = std::max(level.simplification_error, error * get_lod_error_scale(base));
    }
    return level;
}

/// Whether a level of @p faces is kept after one of @p previous_faces (the full mesh's for the first level).
auto is_lod_level_kept(uint32_t faces, uint32_t previous_faces) -> bool
{
    return float(faces) <= float(previous_faces) * (1.0f - LOD_MIN_FACE_DROP);
}
} // namespace

namespace
{
/// A vertex's tangent frame, unit vectors in its node's space; an axis the vertex does not carry (zero in the file, or
/// no attribute) is zero.
struct canopy_vertex_frame
{
    math::vec3 normal{0.0f};
    math::vec3 tangent{0.0f};
    math::vec3 bitangent{0.0f};
};

/// Each submesh's node in @p data's root space; identity for a submesh no node names.
auto get_canopy_submesh_nodes(const mesh::load_data& data) -> std::vector<math::mat4>
{
    std::vector<math::transform> transforms(data.submeshes.size());
    accumulate_submesh_node_transforms(data.root_node, math::transform{}, transforms);
    std::vector<math::mat4> nodes;
    nodes.reserve(transforms.size());
    for(const auto& transform : transforms)
    {
        nodes.push_back(transform.get_matrix());
    }
    return nodes;
}

/// The submeshes @p data's canopy is made of: its leaf cards (@p cards), or every submesh of a plant modelled without
/// separate cards (a shrub or a fern as one mass).
auto get_canopy_submeshes(const mesh::load_data& data, const std::vector<bool>& cards) -> std::vector<bool>
{
    const bool has_cards = std::any_of(cards.begin(), cards.end(), [](bool card) { return card; });
    return has_cards ? cards : std::vector<bool>(data.submeshes.size(), true);
}

/// Calls @p visit(corners, submesh) for each face of each submesh @p wanted(submesh) takes whose corners are all
/// vertices of @p data.
template<typename Wanted, typename Visit>
void for_each_submesh_face(const mesh::load_data& data, Wanted&& wanted, Visit&& visit)
{
    for(size_t s = 0; s < data.submeshes.size(); ++s)
    {
        const auto& submesh = data.submeshes[s];
        if(!wanted(s) || submesh.face_start < 0)
        {
            continue;
        }
        const uint32_t face_end = std::min(uint32_t(submesh.face_start) + submesh.face_count, data.triangle_count);
        for(uint32_t face = uint32_t(submesh.face_start); face < face_end; ++face)
        {
            const auto& corners = data.triangle_data[face].indices;
            const bool is_whole = std::all_of(corners.begin(), corners.end(), [&](uint32_t vertex) { return vertex < data.vertex_count; });
            if(is_whole)
            {
                visit(corners, s);
            }
        }
    }
}

/// Whether submesh @p submesh is one of the canopy's (@p canopy marks them).
auto is_canopy_submesh(const std::vector<bool>& canopy, size_t submesh) -> bool
{
    return submesh < canopy.size() && canopy[submesh];
}

/// For each vertex of @p data, the canopy submesh whose node places it (the first of the canopy's to reach it);
/// data.submeshes.size() for a vertex outside the canopy.
auto find_canopy_vertex_submeshes(const mesh::load_data& data, const std::vector<bool>& canopy) -> std::vector<size_t>
{
    std::vector<size_t> placed_by(data.vertex_count, data.submeshes.size());
    for_each_submesh_face(data,
                          [&](size_t submesh) { return is_canopy_submesh(canopy, submesh); },
                          [&](const auto& corners, size_t submesh)
                          {
                              for(const uint32_t vertex : corners)
                              {
                                  placed_by[vertex] = std::min(placed_by[vertex], submesh);
                              }
                          });
    return placed_by;
}

/// The vertices of the canopy that keep their normals: those a submesh outside it shares (the trunk and branches where
/// they meet the leaves), and those two of its submeshes place under different nodes (@p nodes), which one bend cannot
/// suit. @p placed_by is find_canopy_vertex_submeshes.
auto find_fixed_canopy_vertices(const mesh::load_data& data,
                                const std::vector<bool>& canopy,
                                const std::vector<math::mat4>& nodes,
                                const std::vector<size_t>& placed_by) -> std::vector<bool>
{
    std::vector<bool> fixed(data.vertex_count, false);
    for_each_submesh_face(data,
                          [](size_t) { return true; },
                          [&](const auto& corners, size_t submesh)
                          {
                              for(const uint32_t vertex : corners)
                              {
                                  const size_t first = placed_by[vertex];
                                  const bool is_outside = !is_canopy_submesh(canopy, submesh);
                                  fixed[vertex] = fixed[vertex] || is_outside || (first < nodes.size() && nodes[first] != nodes[submesh]);
                              }
                          });
    return fixed;
}

/// Where vertex @p vertex of @p data lies in its node's space.
auto read_canopy_position(const mesh::load_data& data, uint32_t vertex) -> math::vec3
{
    float value[4] = {};
    bgfx::vertexUnpack(value, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), vertex);
    return {value[0], value[1], value[2]};
}

/// The area of the faces of @p data's leaf cards (@p cards) in its root space (@p nodes), one side counted.
auto find_canopy_leaf_area(const mesh::load_data& data, const std::vector<bool>& cards, const std::vector<math::mat4>& nodes)
    -> float
{
    double area = 0.0;
    for_each_submesh_face(data,
                          [&](size_t submesh) { return submesh < cards.size() && cards[submesh] && submesh < nodes.size(); },
                          [&](const auto& corners, size_t submesh)
                          {
                              const auto& node = nodes[submesh];
                              const math::vec3 a(node * math::vec4(read_canopy_position(data, corners[0]), 1.0f));
                              const math::vec3 b(node * math::vec4(read_canopy_position(data, corners[1]), 1.0f));
                              const math::vec3 c(node * math::vec4(read_canopy_position(data, corners[2]), 1.0f));
                              area += 0.5 * double(math::length(math::cross(b - a, c - a)));
                          });
    return float(area);
}

/// The box the vertices of the canopy fill in @p data's root space (@p placed_by: find_canopy_vertex_submeshes).
auto find_canopy_bounds(const mesh::load_data& data, const std::vector<math::mat4>& nodes, const std::vector<size_t>& placed_by)
    -> math::bbox
{
    math::bbox bounds;
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        if(placed_by[vertex] < nodes.size())
        {
            bounds.add_point(math::vec3(nodes[placed_by[vertex]] * math::vec4(read_canopy_position(data, vertex), 1.0f)));
        }
    }
    return bounds;
}

/// The share of a plant's height above its foot where its trunk is measured: above the flare of its roots, below most
/// of its branches.
constexpr float TRUNK_BAND_LOW = 0.02f;
constexpr float TRUNK_BAND_HIGH = 0.2f;
/// The slices the band is measured in, each a share of the plant's height: the trunk is the narrowest of them, between
/// the whorls of branches that widen the others.
constexpr float TRUNK_SLICE = 0.02f;
/// The fewest points a slice is measured from.
constexpr size_t TRUNK_SLICE_POINTS = 6;
/// Which of the distances from the trunk's middle measured in a slice is its radius: most of the bark, past a stray
/// root or twig.
constexpr float TRUNK_RADIUS_RANK = 0.75f;
/// The least trunk radius, in metres.
constexpr float TRUNK_MIN_RADIUS = 0.02f;

/// A trunk measured in one slice: its middle across (x, z) and its radius.
struct trunk_slice
{
    math::vec2 middle{0.0f};
    float radius = 0.0f;
};

/// The middle of @p points across, and the distance from it that TRUNK_RADIUS_RANK of them keep.
auto measure_trunk_slice(const std::vector<math::vec2>& points) -> trunk_slice
{
    trunk_slice slice;
    for(const auto& point : points)
    {
        slice.middle += point;
    }
    slice.middle /= float(points.size());
    std::vector<float> distances;
    distances.reserve(points.size());
    for(const auto& point : points)
    {
        distances.push_back(math::length(point - slice.middle));
    }
    const auto rank = distances.begin() + std::ptrdiff_t(float(distances.size() - 1) * TRUNK_RADIUS_RANK);
    std::nth_element(distances.begin(), rank, distances.end());
    slice.radius = *rank;
    return slice;
}

/// The narrowest slice of @p points (root space) between TRUNK_BAND_LOW and TRUNK_BAND_HIGH of @p height above @p foot,
/// of those holding TRUNK_SLICE_POINTS points; else the points below TRUNK_BAND_HIGH measured as one, for a trunk with
/// few vertices.
auto measure_trunk(const std::vector<math::vec3>& points, float foot, float height) -> trunk_slice
{
    const auto slices = size_t(std::lround((TRUNK_BAND_HIGH - TRUNK_BAND_LOW) / TRUNK_SLICE));
    std::vector<std::vector<math::vec2>> sliced(slices);
    std::vector<math::vec2> low;
    for(const auto& point : points)
    {
        const float share = height > 0.0f ? (point.y - foot) / height : 0.0f;
        if(share <= TRUNK_BAND_HIGH)
        {
            low.emplace_back(point.x, point.z);
        }
        const float slice = std::floor((share - TRUNK_BAND_LOW) / TRUNK_SLICE);
        if(slice >= 0.0f && slice < float(slices))
        {
            sliced[size_t(slice)].emplace_back(point.x, point.z);
        }
    }
    trunk_slice narrowest;
    bool found = false;
    for(const auto& slice_points : sliced)
    {
        if(slice_points.size() < TRUNK_SLICE_POINTS)
        {
            continue;
        }
        const auto slice = measure_trunk_slice(slice_points);
        if(!found || slice.radius < narrowest.radius)
        {
            narrowest = slice;
            found = true;
        }
    }
    return found ? narrowest : measure_trunk_slice(low);
}

/**
 * @brief The box of a plant's trunk in @p data's root space: the vertices of the submeshes that are not its canopy
 * (all of them without leaf cards, @p canopy: get_canopy_submeshes), placed by @p nodes, measured in the narrowest thin
 * slice just above their foot (measure_trunk): their middle across, and the distance from it most of them keep. It
 * reaches from the foot up to half the plant's height, or up to the canopy's bottom @p canopy_bottom where the canopy
 * starts higher (a palm): the trunk goes on inside a canopy that starts low. The plant's top is the trunk's or the
 * canopy's @p canopy_top, the higher. Empty without vertices.
 */
auto find_trunk_bounds(const mesh::load_data& data,
                       const std::vector<bool>& canopy,
                       const std::vector<math::mat4>& nodes,
                       float canopy_bottom,
                       float canopy_top) -> math::bbox
{
    // With separate leaf cards the other submeshes are the trunk and branches; without, every submesh is.
    const bool has_separate_cards = std::any_of(canopy.begin(), canopy.end(), [](bool is_canopy) { return !is_canopy; });
    std::vector<bool> is_trunk(canopy.size());
    for(size_t index = 0; index < canopy.size(); ++index)
    {
        is_trunk[index] = has_separate_cards ? !canopy[index] : true;
    }
    const auto placed_by = find_canopy_vertex_submeshes(data, is_trunk);
    std::vector<math::vec3> points;
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        if(placed_by[vertex] < nodes.size())
        {
            points.push_back(math::vec3(nodes[placed_by[vertex]] * math::vec4(read_canopy_position(data, vertex), 1.0f)));
        }
    }
    if(points.empty())
    {
        return {};
    }
    float foot = std::numeric_limits<float>::max();
    float crown = std::numeric_limits<float>::lowest();
    for(const auto& point : points)
    {
        foot = std::min(foot, point.y);
        crown = std::max(crown, point.y);
    }
    const float height = std::max(canopy_top, crown) - foot;
    const auto measured = measure_trunk(points, foot, height);
    const math::vec2 middle = measured.middle;
    const float radius = std::max(measured.radius, TRUNK_MIN_RADIUS);
    const float top = std::max(canopy_bottom, foot + 0.5f * height);
    return math::bbox(math::vec3(middle.x - radius, foot, middle.y - radius), math::vec3(middle.x + radius, top, middle.y + radius));
}

/// The directions the hull points are measured in, spread evenly over the sphere.
constexpr uint32_t HULL_DIRECTIONS = 128;
/// The least thickness hull points enclose, as a share of their span: thinner points (a card, a flat slab of
/// vertices) make no hull.
constexpr float HULL_MIN_THICKNESS = 1.0e-3f;

/// Whether @p points enclose a volume: the farthest of them from the plane through three spread ones is off it by
/// HULL_MIN_THICKNESS of their span.
auto encloses_volume(const std::vector<math::vec3>& points) -> bool
{
    const auto farthest_from = [&](const auto& distance)
    {
        return *std::max_element(points.begin(),
                                 points.end(),
                                 [&](const math::vec3& a, const math::vec3& b) { return distance(a) < distance(b); });
    };
    const math::vec3 first = points.front();
    const math::vec3 second = farthest_from([&](const math::vec3& p) { return math::length(p - first); });
    const float span = math::length(second - first);
    const math::vec3 along = span > 0.0f ? (second - first) / span : math::vec3(0.0f);
    const math::vec3 third = farthest_from([&](const math::vec3& p) { return math::length(math::cross(p - first, along)); });
    const math::vec3 normal = math::cross(second - first, third - first);
    const float area = math::length(normal);
    if(!(span > 0.0f) || !(area > HULL_MIN_THICKNESS * span * span))
    {
        return false;
    }
    const math::vec3 unit = normal / area;
    const math::vec3 fourth = farthest_from([&](const math::vec3& p) { return std::abs(math::dot(p - first, unit)); });
    return std::abs(math::dot(fourth - first, unit)) > HULL_MIN_THICKNESS * span;
}

/**
 * @brief The vertices of @p data, placed by @p nodes (every submesh), that reach farthest in HULL_DIRECTIONS
 * directions spread over the sphere (a Fibonacci lattice), each once, in root space: the points a convex hull around
 * the mesh needs. Empty for fewer than four vertices, and for vertices that enclose no volume.
 */
auto find_hull_points(const mesh::load_data& data, const std::vector<math::mat4>& nodes) -> std::vector<math::vec3>
{
    const std::vector<bool> every_submesh(data.submeshes.size(), true);
    const auto placed_by = find_canopy_vertex_submeshes(data, every_submesh);
    std::vector<math::vec3> points;
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        if(placed_by[vertex] < nodes.size())
        {
            points.push_back(math::vec3(nodes[placed_by[vertex]] * math::vec4(read_canopy_position(data, vertex), 1.0f)));
        }
    }
    if(points.size() < 4)
    {
        return {};
    }
    const float golden_angle = math::pi<float>() * (3.0f - std::sqrt(5.0f));
    std::vector<size_t> farthest(HULL_DIRECTIONS, 0);
    for(uint32_t index = 0; index < HULL_DIRECTIONS; ++index)
    {
        const float y = 1.0f - 2.0f * (float(index) + 0.5f) / float(HULL_DIRECTIONS);
        const float across = std::sqrt(std::max(1.0f - y * y, 0.0f));
        const float turn = golden_angle * float(index);
        const math::vec3 direction(across * std::cos(turn), y, across * std::sin(turn));
        float reach = std::numeric_limits<float>::lowest();
        for(size_t point = 0; point < points.size(); ++point)
        {
            const float along = math::dot(points[point], direction);
            if(along > reach)
            {
                reach = along;
                farthest[index] = point;
            }
        }
    }
    std::sort(farthest.begin(), farthest.end());
    farthest.erase(std::unique(farthest.begin(), farthest.end()), farthest.end());
    std::vector<math::vec3> hull;
    hull.reserve(farthest.size());
    for(const size_t point : farthest)
    {
        hull.push_back(points[point]);
    }
    return hull.size() >= 4 && encloses_volume(hull) ? hull : std::vector<math::vec3>{};
}

/// Vertex @p vertex's tangent frame, each axis normalized, or zero where @p data has none for it.
auto read_canopy_frame(const mesh::load_data& data, uint32_t vertex) -> canopy_vertex_frame
{
    const auto read = [&](bgfx::Attrib::Enum attrib) -> math::vec3
    {
        if(!data.vertex_format.has(attrib))
        {
            return math::vec3(0.0f);
        }
        float value[4] = {};
        bgfx::vertexUnpack(value, attrib, data.vertex_format, data.vertex_data.data(), vertex);
        const math::vec3 axis(value[0], value[1], value[2]);
        const float length = math::length(axis);
        return length > 1e-6f ? axis / length : math::vec3(0.0f);
    };
    return {read(bgfx::Attrib::Normal), read(bgfx::Attrib::Tangent), read(bgfx::Attrib::Bitangent)};
}

/// Stores @p frame's axes as vertex @p vertex's; a zero axis is left as it is, so a tangent the file left out is still
/// worked out when the mesh loads.
void write_canopy_frame(mesh::load_data& data, uint32_t vertex, const canopy_vertex_frame& frame)
{
    const auto write = [&](bgfx::Attrib::Enum attrib, const math::vec3& axis)
    {
        if(data.vertex_format.has(attrib) && math::length(axis) > 0.0f)
        {
            const math::vec4 value(axis, 0.0f);
            bgfx::vertexPack(math::value_ptr(value), true, attrib, data.vertex_format, data.vertex_data.data(), vertex);
        }
    };
    write(bgfx::Attrib::Normal, frame.normal);
    write(bgfx::Attrib::Tangent, frame.tangent);
    write(bgfx::Attrib::Bitangent, frame.bitangent);
}

/// The normal of the ellipsoid inscribed in @p bounds (of inverse radii @p inverse_radii) at root point @p point, in
/// the space of the node @p node places vertices from: the gradient of the ellipsoid's equation, carried by the node's
/// transpose as normals are carried back. Zero at the middle, where it has no direction.
auto get_canopy_outward(const math::bbox& bounds, const math::vec3& inverse_radii, const math::vec3& point, const math::mat4& node)
    -> math::vec3
{
    const math::vec3 scaled = (point - bounds.get_center()) * inverse_radii;
    const math::vec3 gradient = scaled * inverse_radii;
    const math::vec3 local = math::transpose(math::mat3(node)) * gradient;
    const float length = math::length(local);
    return length > 1e-6f ? local / length : math::vec3(0.0f);
}

/// For each vertex of the canopy, the canopy's normal where it lies (get_canopy_outward) in its node's space; zero
/// outside the canopy.
auto find_canopy_outwards(const mesh::load_data& data,
                          const std::vector<math::mat4>& nodes,
                          const std::vector<size_t>& placed_by,
                          const math::bbox& bounds) -> std::vector<math::vec3>
{
    const math::vec3 inverse_radii = mesh::get_canopy_inverse_radii(bounds);
    std::vector<math::vec3> outwards(data.vertex_count, math::vec3(0.0f));
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        if(placed_by[vertex] < nodes.size())
        {
            const auto& node = nodes[placed_by[vertex]];
            const math::vec3 point(node * math::vec4(read_canopy_position(data, vertex), 1.0f));
            outwards[vertex] = get_canopy_outward(bounds, inverse_radii, point, node);
        }
    }
    return outwards;
}

/// The normal a vertex of normal @p normal bends to toward @p outward (unit vectors) by @p strength (above 0): the
/// canopy's normal projected on the line of the vertex's normal, mixed with the canopy's normal. A two-sided leaf has no
/// front, so its normal counts as a line: the projection turns it out of the canopy, as far as the two agree, and the
/// bend is continuous wherever a leaf turns edge-on to the canopy. The canopy's share never falls below @p strength, so
/// the two never cancel.
auto bend_canopy_normal(const math::vec3& normal, const math::vec3& outward, float strength) -> math::vec3
{
    return math::normalize(normal * (math::dot(normal, outward) * (1.0f - strength)) + outward * strength);
}

/// A unit vector square to @p axis (a unit vector), from the world axis least along it.
auto get_canopy_perpendicular(const math::vec3& axis) -> math::vec3
{
    const math::vec3 abs_axis = math::abs(axis);
    const math::vec3 helper = abs_axis.x <= abs_axis.y && abs_axis.x <= abs_axis.z ? math::vec3(1.0f, 0.0f, 0.0f)
                              : abs_axis.y <= abs_axis.z                          ? math::vec3(0.0f, 1.0f, 0.0f)
                                                                                  : math::vec3(0.0f, 0.0f, 1.0f);
    return math::normalize(math::cross(axis, helper));
}

/// @p frame with its normal bent toward @p outward by @p strength (bend_canopy_normal). The tangent is made square to
/// the new normal and the bitangent kept on its side, each only where the vertex has one.
auto bend_canopy_frame(const canopy_vertex_frame& frame, const math::vec3& outward, float strength) -> canopy_vertex_frame
{
    canopy_vertex_frame bent;
    bent.normal = bend_canopy_normal(frame.normal, outward, strength);
    if(math::length(frame.tangent) > 0.0f)
    {
        math::vec3 tangent = frame.tangent - bent.normal * math::dot(bent.normal, frame.tangent);
        if(!(math::length(tangent) > 1e-4f) && math::length(frame.bitangent) > 0.0f)
        {
            // The old tangent lies along the new normal: the bitangent gives the surface's other axis.
            tangent = math::cross(frame.bitangent, bent.normal);
        }
        bent.tangent = math::length(tangent) > 1e-4f ? math::normalize(tangent) : get_canopy_perpendicular(bent.normal);
    }
    if(math::length(bent.tangent) > 0.0f && math::length(frame.bitangent) > 0.0f)
    {
        const math::vec3 bitangent = math::cross(bent.normal, bent.tangent);
        bent.bitangent = math::dot(bitangent, frame.bitangent) < 0.0f ? -bitangent : bitangent;
    }
    else
    {
        bent.bitangent = frame.bitangent;
    }
    return bent;
}

/// Bends the normals of the canopy's vertices (@p placed_by: find_canopy_vertex_submeshes) toward the canopy @p bounds
/// by @p strength (bend_canopy_frame), but those that keep theirs (find_fixed_canopy_vertices) and those without a
/// normal, which the mesh works out when it loads. Returns how many it bent.
auto bend_canopy_normals(mesh::load_data& data,
                         const std::vector<bool>& canopy,
                         const std::vector<math::mat4>& nodes,
                         const std::vector<size_t>& placed_by,
                         const math::bbox& bounds,
                         float strength) -> uint32_t
{
    const auto fixed = find_fixed_canopy_vertices(data, canopy, nodes, placed_by);
    const auto outwards = find_canopy_outwards(data, nodes, placed_by, bounds);
    uint32_t bent = 0;
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        if(fixed[vertex] || !(math::length(outwards[vertex]) > 0.0f))
        {
            continue;
        }
        const auto frame = read_canopy_frame(data, vertex);
        if(math::length(frame.normal) > 0.0f)
        {
            write_canopy_frame(data, vertex, bend_canopy_frame(frame, outwards[vertex], strength));
            ++bent;
        }
    }
    return bent;
}
} // namespace

auto mesh::can_bake_canopy(const load_data& data) -> bool
{
    // Bones and morph targets keep normals of their own.
    const bool has_data = data.vertex_count > 0 && data.triangle_count > 0 && data.triangle_data.size() >= data.triangle_count &&
                          data.vertex_data.size() >= size_t(data.vertex_count) * data.vertex_format.getStride();
    return has_data && data.morph_targets.empty() && !data.skin_data.has_bones() && data.vertex_format.has(bgfx::Attrib::Position);
}

void mesh::bake_canopy(load_data& data, const std::vector<bool>& cards, float normals)
{
    data.canopy_bbox = math::bbox{};
    data.canopy_normals = 0.0f;
    data.canopy_leaf_area = 0.0f;
    data.trunk_bbox = math::bbox{};
    data.hull_points.clear();
    if(!can_bake_canopy(data))
    {
        return;
    }
    const auto canopy = get_canopy_submeshes(data, cards);
    const auto nodes = get_canopy_submesh_nodes(data);
    const auto placed_by = find_canopy_vertex_submeshes(data, canopy);
    data.canopy_bbox = find_canopy_bounds(data, nodes, placed_by);
    data.canopy_leaf_area = find_canopy_leaf_area(data, cards, nodes);
    // A canopy of leaf cards starts where the trunk ends; without cards the whole mesh is the canopy.
    const bool has_cards = data.canopy_leaf_area > 0.0f;
    const float canopy_bottom = has_cards && data.canopy_bbox.is_populated() ? data.canopy_bbox.min.y : std::numeric_limits<float>::lowest();
    const float canopy_top = data.canopy_bbox.is_populated() ? data.canopy_bbox.max.y : std::numeric_limits<float>::lowest();
    data.trunk_bbox = find_trunk_bounds(data, canopy, nodes, canopy_bottom, canopy_top);
    data.hull_points = find_hull_points(data, nodes);
    const float strength = std::isfinite(normals) ? std::clamp(normals, 0.0f, 1.0f) : 0.0f;
    if(strength > 0.0f && data.canopy_bbox.is_populated() && bend_canopy_normals(data, canopy, nodes, placed_by, data.canopy_bbox, strength) > 0)
    {
        data.canopy_normals = strength;
    }
}

auto mesh::find_card_submeshes(const load_data& data) -> std::vector<bool>
{
    const bool can_read = data.vertex_count > 0 && data.triangle_count > 0 && data.triangle_data.size() >= data.triangle_count &&
                          data.vertex_format.has(bgfx::Attrib::Position);
    if(!can_read)
    {
        return std::vector<bool>(data.submeshes.size(), false);
    }
    const auto base_indices = get_lod_base_indices(data);
    const auto source = make_lod_simplify_source(data, lod_attributes{});
    lod_options options;
    options.preserve_area = true;
    return make_lod_area_context(data, base_indices, source, options).card_submeshes;
}

auto mesh::generate_lods_for_load_data(load_data& data,
                                       const std::vector<std::pair<size_t, float>>& lod_configs,
                                       const lod_options& options) -> bool
{
    if(data.vertex_data.empty() || data.triangle_count == 0 || data.vertex_count == 0)
    {
        APPLOG_ERROR("Cannot generate LODs for empty mesh data\n");
        return false;
    }

    if(!data.vertex_format.has(bgfx::Attrib::Position))
    {
        APPLOG_ERROR("Mesh must have position data to generate LODs\n");
        return false;
    }

    if(data.submeshes.empty())
    {
        APPLOG_ERROR("Cannot generate LODs for mesh with no submeshes\n");
        return false;
    }

    const auto base_indices = get_lod_base_indices(data);
    const auto attributes = pack_lod_attributes(data);
    const auto source = make_lod_simplify_source(data, attributes);
    auto areas = make_lod_area_context(data, base_indices, source, options);
    lod_vertex_copies copies;
    copies.data = &data;
    lod_build_context build{data, base_indices, source, areas, copies};

    data.lods.clear();
    uint32_t previous_faces = data.triangle_count;
    for(const auto& [target_faces, target_error] : lod_configs)
    {
        const size_t clamped_faces = std::min(target_faces, size_t(data.triangle_count));
        if(clamped_faces < 1)
        {
            continue;
        }
        // The vertex copies of a level that is turned down go with it.
        const uint32_t copies_before = copies.count;
        auto level = build_lod_level(build, clamped_faces, target_error);
        if(level.face_count == 0)
        {
            APPLOG_WARNING("A LOD of {} triangles could not be generated (error: {}).", target_faces, target_error);
            copies.keep_first(copies_before);
            break;
        }
        if(!is_lod_level_kept(level.face_count, previous_faces))
        {
            copies.keep_first(copies_before);
            continue;
        }
        previous_faces = level.face_count;
        data.lods.push_back(std::move(level));
    }
    append_lod_vertex_copies(data, copies);
    measure_lod_shape_errors(data);

    APPLOG_INFO("Generated {} LOD levels\n", data.lods.size());
    return true;
}

namespace
{
/// The screen size below which nobody sees that @p lod is not full detail (get_lod_unseen_sizes).
auto get_lod_unseen_size(const mesh::lod_load_data& lod) -> float
{
    // The simplifier's error tells of the normals and the texture coordinates too, but is a mean, which misses how far the
    // surface moved.
    return get_unseen_error_screen_size(
        std::max({lod.simplification_error, lod.shape_error, lod.common_shape_error * COMMON_SHAPE_ERROR_WEIGHT}));
}
} // namespace

auto mesh::restore_lods_from_load_data(const load_data& data) -> bool
{
    if(data.lods.empty())
    {
        return true; // No LODs to restore, not an error
    }

    // Clear any existing LODs
    for(auto& lod : lods_)
    {
        for(auto* submesh : lod.submeshes_)
        {
            checked_delete(submesh);
        }
        lod.submeshes_.clear();
        lod.system_ib_backing_.reset();
        lod.system_ib_ = nullptr;
        lod.hardware_ib_.reset();
    }
    lods_.clear();
    lod_count_ = 1;

    lod_unseen_sizes_ = {};

    // Restore each LOD level
    for(const auto& lod_data : data.lods)
    {
        // A level without indices has nothing to draw and no index buffer to bind.
        if(lod_data.index_data.empty() || lod_data.face_count == 0)
        {
            continue;
        }

        mesh::lod_level lod;
        lod.face_count_ = lod_data.face_count;
        lod.simplification_error_ = lod_data.simplification_error;

        // Copy index buffer, sized by the face count every reader of it uses.
        const size_t index_count = size_t(lod.face_count_) * 3;
        lod.system_ib_ = allocate_indices(index_count, lod.system_ib_backing_);
        std::memcpy(lod.system_ib_,
                    lod_data.index_data.data(),
                    std::min(index_count, lod_data.index_data.size()) * sizeof(uint32_t));

        // Copy submeshes and build cached indices maps
        for(size_t i = 0; i < lod_data.submeshes.size(); ++i)
        {
            const auto& submesh_data = lod_data.submeshes[i];
            auto* lod_submesh = new submesh(submesh_data);
            lod.submeshes_.push_back(lod_submesh);

            // Cache submesh indices by data group
            if(lod_submesh->skinned)
            {
                lod.skinned_submesh_indices_[lod_submesh->data_group_id].emplace_back(i);
            }
            else
            {
                lod.non_skinned_submesh_indices_[lod_submesh->data_group_id].emplace_back(i);
            }
        }

        // Build hardware buffer for this LOD if needed
        if(hardware_mesh_)
        {
            // Same compute-read flag as base LOD so any LOD can be used as a
            // read-only buffer inside shaders (e.g. vertex pulling). It shares the LOD's indices, as build_ib does.
            const uint16_t ib_flags = BGFX_BUFFER_INDEX32 | BGFX_BUFFER_COMPUTE_READ;
            lod.hardware_ib_ = std::make_shared<gfx::index_buffer>(lod.system_ib_backing_, ib_flags);
        }

        lods_.push_back(std::move(lod));
        lod_count_++;
        if(lods_.size() < lod_unseen_sizes_.size())
        {
            lod_unseen_sizes_[lods_.size()] = get_lod_unseen_size(lod_data);
        }
    }

    update_same_submeshes();
    return true;
}

auto mesh::get_skinned_submeshes_count(uint32_t lod_index) const -> size_t
{
    const auto& submeshes = get_submeshes(lod_index);
    size_t count = 0;
    for(const auto* submesh : submeshes)
    {
        if(submesh && submesh->skinned)
        {
            count++;
        }
    }
    return count;
}

auto mesh::get_skinned_submeshes_indices(uint32_t data_group_id, uint32_t lod_index) const -> const submesh_array_indices_t&
{
    const auto* level = find_lod_level(lod_index);
    return find_group_submesh_indices(level != nullptr ? level->skinned_submesh_indices_ : skinned_submesh_indices_,
                                      data_group_id);
}

auto mesh::get_non_skinned_submeshes_count(uint32_t lod_index) const -> size_t
{
    const auto& submeshes = get_submeshes(lod_index);
    size_t count = 0;
    for(const auto* submesh : submeshes)
    {
        if(submesh && !submesh->skinned)
        {
            count++;
        }
    }
    return count;
}

auto mesh::get_non_skinned_submeshes_indices(uint32_t data_group_id, uint32_t lod_index) const -> const submesh_array_indices_t&
{
    const auto* level = find_lod_level(lod_index);
    return find_group_submesh_indices(level != nullptr ? level->non_skinned_submesh_indices_ : non_skinned_submesh_indices_,
                                      data_group_id);
}

auto mesh::find_sole_submesh_group() const -> hpp::optional<uint32_t>
{
    if(mesh_submeshes_.size() != 1 || mesh_submeshes_.front()->skinned || !has_same_submeshes())
    {
        return hpp::nullopt;
    }
    return mesh_submeshes_.front()->data_group_id;
}

auto mesh::has_same_submeshes() const -> bool
{
    return prepare_status_ == mesh_status::prepared && has_same_submeshes_;
}

void mesh::update_same_submeshes()
{
    has_same_submeshes_ = true;
    for(uint32_t lod_index = 1; lod_index < lod_count_; ++lod_index)
    {
        const auto& submeshes = get_submeshes(lod_index);
        has_same_submeshes_ = has_same_submeshes_ &&
                              std::equal(mesh_submeshes_.begin(),
                                         mesh_submeshes_.end(),
                                         submeshes.begin(),
                                         submeshes.end(),
                                         [](const submesh* base, const submesh* level)
                                         {
                                             return level->skinned == base->skinned && level->data_group_id == base->data_group_id;
                                         });
    }
    for(size_t index = 0; index < mesh_submeshes_.size(); ++index)
    {
        uint32_t dense_lods = 0;
        while(has_same_submeshes_ && dense_lods < lod_count_ &&
              get_submeshes(dense_lods)[index]->face_count >= min_cluster_triangles_)
        {
            ++dense_lods;
        }
        mesh_submeshes_[index]->dense_lods = uint8_t(std::min<uint32_t>(dense_lods, UINT8_MAX));
    }
}

auto mesh::get_bounds() const -> const math::bbox&
{
    return bbox_;
}

auto mesh::get_detail_bounds() const -> const math::bbox&
{
    return detail_bbox_.is_populated() ? detail_bbox_ : bbox_;
}

auto mesh::get_canopy_bounds() const -> const math::bbox&
{
    return canopy_bbox_;
}

auto mesh::get_canopy_normals() const -> float
{
    return canopy_normals_;
}

auto mesh::get_canopy_leaf_area() const -> float
{
    return canopy_leaf_area_;
}

auto mesh::get_trunk_bounds() const -> const math::bbox&
{
    return trunk_bbox_;
}

auto mesh::get_hull_points() const -> const std::vector<math::vec3>&
{
    return hull_points_;
}

auto mesh::get_canopy_inverse_radii(const math::bbox& canopy) -> math::vec3
{
    // The least radius as a share of the widest.
    constexpr float min_radius_share = 0.05f;
    const math::vec3 extents = canopy.get_extents();
    const float least = std::max(std::max(extents.x, std::max(extents.y, extents.z)) * min_radius_share, 1e-6f);
    return 1.0f / math::max(extents, math::vec3(least));
}

auto mesh::get_status() const -> mesh_status
{
    return prepare_status_;
}

auto mesh::get_data_groups_count() const -> size_t
{
    if(prepare_status_ == mesh_status::prepared)
    {
        return data_groups_.empty() ? 0 : size_t(data_groups_.rbegin()->first) + 1;
    }
    if(prepare_status_ == mesh_status::preparing)
    {
        uint32_t groups_count = 0;
        for(const auto& sub : preparation_data_.submeshes)
        {
            groups_count = std::max(groups_count, sub.data_group_id + 1);
        }
        return groups_count;
    }

    return 0;
}

auto mesh::get_default_material_uids() const -> const std::vector<hpp::uuid>&
{
    return default_material_uids_;
}

auto mesh::get_morph_targets() const -> const std::shared_ptr<const morph_target_data>&
{
    return morph_targets_;
}

auto mesh::get_morph_curve_targets() const -> const std::vector<morph_curve_target>&
{
    return morph_curve_targets_;
}

auto mesh::has_morph_targets() const -> bool
{
    return morph_targets_ != nullptr && !morph_targets_->empty();
}

auto mesh::get_humanoid_overrides() const -> const std::vector<humanoid_bone_override>&
{
    return humanoid_overrides_;
}


auto mesh::get_imported_materials() const -> std::vector<asset_handle<material>>
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    std::vector<asset_handle<material>> imported_materials;
    for(const auto& uid : default_material_uids_)
    {
        auto mat = am.get_asset<material>(uid);
        imported_materials.push_back(mat);
    }
    return imported_materials;
}


auto operator<(const mesh::adjacent_edge_key& key1, const mesh::adjacent_edge_key& key2) -> bool
{
    // Test vertex positions.
    if(math::epsilonNotEqual(key1.vertex1->x, key2.vertex1->x, math::epsilon<float>()))
    {
        return (key2.vertex1->x < key1.vertex1->x);
    }
    if(math::epsilonNotEqual(key1.vertex1->y, key2.vertex1->y, math::epsilon<float>()))
    {
        return (key2.vertex1->y < key1.vertex1->y);
    }
    if(math::epsilonNotEqual(key1.vertex1->z, key2.vertex1->z, math::epsilon<float>()))
    {
        return (key2.vertex1->z < key1.vertex1->z);
    }

    if(math::epsilonNotEqual(key1.vertex2->x, key2.vertex2->x, math::epsilon<float>()))
    {
        return (key2.vertex2->x < key1.vertex2->x);
    }
    if(math::epsilonNotEqual(key1.vertex2->y, key2.vertex2->y, math::epsilon<float>()))
    {
        return (key2.vertex2->y < key1.vertex2->y);
    }
    if(math::epsilonNotEqual(key1.vertex2->z, key2.vertex2->z, math::epsilon<float>()))
    {
        return (key2.vertex2->z < key1.vertex2->z);
    }

    // Exactly equal
    return false;
}

auto operator<(const mesh::mesh_submesh_key& key1, const mesh::mesh_submesh_key& key2) -> bool
{
    return key1.data_group_id < key2.data_group_id;
}

auto operator<(const mesh::weld_key& key1, const mesh::weld_key& key2) -> bool
{
    auto vertex_compare =
        [](const uint8_t* pVtx1, const uint8_t* pVtx2, const bgfx::VertexLayout& layout, float tolerance) -> int
    {
        float diff{};
        int ndifference{};

        for(uint16_t i = 0; i < bgfx::Attrib::Count; ++i)
        {
            if(!layout.has(static_cast<bgfx::Attrib::Enum>(i)))
            {
                continue; // Skip attributes not present in this layout.
            }

            // Get the offset for this attribute in the vertex data
            uint16_t offset = layout.getOffset(static_cast<bgfx::Attrib::Enum>(i));

            // Retrieve the vertex data pointers
            const uint8_t* p1 = pVtx1 + offset;
            const uint8_t* p2 = pVtx2 + offset;

            // Decode the attribute information
            uint8_t num_components{};
            bgfx::AttribType::Enum type{};
            bool normalized{}, as_int{};
            layout.decode(static_cast<bgfx::Attrib::Enum>(i), num_components, type, normalized, as_int);

            // Compare the attributes based on the type
            switch(type)
            {
                case bgfx::AttribType::Float:
                {
                    for(uint8_t j = 0; j < num_components; ++j)
                    {
                        diff = ((float*)p1)[j] - ((float*)p2)[j];
                        if(fabsf(diff) > tolerance)
                            return (diff < 0) ? -1 : 1;
                    }
                    break;
                }

                case bgfx::AttribType::Uint8:
                case bgfx::AttribType::Int16:
                {
                    if(as_int)
                    {
                        ndifference = memcmp(p1, p2, num_components * (type == bgfx::AttribType::Uint8 ? 1 : 2));
                        if(ndifference != 0)
                        {
                            return (ndifference < 0) ? -1 : 1;
                        }
                    }
                    else
                    {
                        for(uint8_t j = 0; j < num_components; ++j)
                        {
                            float f1{}, f2{};
                            if(type == bgfx::AttribType::Uint8)
                            {
                                f1 = normalized ? ((float)p1[j] / 255.0f) : (float)p1[j];
                                f2 = normalized ? ((float)p2[j] / 255.0f) : (float)p2[j];
                            }
                            else // Int16
                            {
                                f1 = normalized ? ((float)((int16_t*)p1)[j] / 32767.0f) : (float)((int16_t*)p1)[j];
                                f2 = normalized ? ((float)((int16_t*)p2)[j] / 32767.0f) : (float)((int16_t*)p2)[j];
                            }
                            diff = f1 - f2;
                            if(fabsf(diff) > tolerance)
                            {
                                return (diff < 0) ? -1 : 1;
                            }
                        }
                    }
                    break;
                }

                default:
                    // Handle other types if necessary.
                    break;
            }
        }

        // Both vertices are equal for the purposes of this test.
        return 0;
    };

    int ndifference = vertex_compare(key1.vertex, key2.vertex, key1.format, key1.tolerance);
    if(ndifference != 0)
    {
        return (ndifference < 0);
    }

    // Exactly equal
    return false;
}

auto operator<(const mesh::bone_combination_key& key1, const mesh::bone_combination_key& key2) -> bool
{
    // Data group id must match.
    if(key1.data_group_id != key2.data_group_id)
    {
        return key1.data_group_id < key2.data_group_id;
    }

    const mesh::face_influences* p1 = key1.influences;
    const mesh::face_influences* p2 = key2.influences;

    // The bone count must match.
    if(p1->bones.size() != p2->bones.size())
    {
        return p1->bones.size() < p2->bones.size();
    }

    // Compare the bone indices in each list
    auto it_bone1 = p1->bones.begin();
    auto it_bone2 = p2->bones.begin();
    for(; it_bone1 != p1->bones.end() && it_bone2 != p2->bones.end(); ++it_bone1, ++it_bone2)
    {
        if(it_bone1->first != it_bone2->first)
        {
            return it_bone1->first < it_bone2->first;
        }

    } // Next Bone

    // Exact match (for the purposes of combining influences)
    return false;
}

auto mesh::generate_vertex_components(bool weld) -> bool
{
    // Vertex normals were requested (and at least some were not yet provided?)
    if(force_normal_generation_ || preparation_data_.compute_normals)
    {
        // Generate the adjacency information for vertex normal computation
        std::vector<uint32_t> adjacency;
        if(!generate_adjacency(adjacency))
        {
            APPLOG_ERROR("Failed to generate adjacency buffer mesh containing {0} faces.\n",
                         preparation_data_.triangle_count);
            return false;

        } // End if failed to generate
        if(force_barycentric_generation_ || preparation_data_.compute_barycentric)
        {
            // Generate any vertex barycentric coords that have not been provided
            if(!generate_vertex_barycentrics(&adjacency.front()))
            {
                APPLOG_ERROR("Failed to generate vertex barycentric coords for mesh "
                             "containing {0} faces.\n",
                             preparation_data_.triangle_count);
                return false;

            } // End if failed to generate

        } // End if compute

        // Generate any vertex normals that have not been provided
        if(!generate_vertex_normals(&adjacency.front()))
        {
            APPLOG_ERROR("Failed to generate vertex normals for mesh containing {0} faces.\n",
                         preparation_data_.triangle_count);
            return false;

        } // End if failed to generate

    } // End if compute

    // Weld vertices at this point
    if(weld)
    {
        if(!weld_vertices())
        {
            APPLOG_ERROR("Failed to weld vertices for mesh containing {0} faces.\n", preparation_data_.triangle_count);
            return false;

        } // End if failed to weld

    } // End if optional weld

    // Binormals and / or tangents were requested (and at least some where not yet
    // provided?)
    if(force_tangent_generation_ || preparation_data_.compute_binormals || preparation_data_.compute_tangents)
    {
        // Requires normals
        if(vertex_format_.has(bgfx::Attrib::Normal))
        {
            // Generate any vertex tangents that have not been provided
            if(!generate_vertex_tangents())
            {
                APPLOG_ERROR("Failed to generate vertex tangents for mesh containing "
                             "{0} faces.\n",
                             preparation_data_.triangle_count);
                return false;

            } // End if failed to generate

        } // End if has normals

    } // End if compute

    // Success!
    return true;
}

auto mesh::generate_vertex_normals(uint32_t* adjacency_ptr, std::vector<uint32_t>* remap_array_ptr /* = nullptr */)
    -> bool
{
    uint32_t start_tri, previous_tri, current_tri;
    math::vec3 vec_edge1, vec_edge2, vec_normal;
    uint32_t i, j, k, index;

    // Get access to useful data offset information.
    uint16_t position_offset = vertex_format_.getOffset(bgfx::Attrib::Position);
    bool has_normals = vertex_format_.has(bgfx::Attrib::Normal);
    uint16_t vertex_stride = vertex_format_.getStride();

    // Final format requests vertex normals?
    if(!has_normals)
    {
        return true;
    }

    // Size the remap array accordingly and populate it with the default mapping.
    uint32_t original_vertex_count = preparation_data_.vertex_count;
    if(remap_array_ptr)
    {
        remap_array_ptr->resize(preparation_data_.vertex_count);
        for(i = 0; i < preparation_data_.vertex_count; ++i)
        {
            (*remap_array_ptr)[i] = i;
        }

    } // End if supplied

    // Pre-compute surface normals for each triangle
    uint8_t* src_vertices_ptr = preparation_data_.vertex_data.data();
    auto* normals_ptr = new math::vec3[preparation_data_.triangle_count];
    memset(normals_ptr, 0, preparation_data_.triangle_count * sizeof(math::vec3));
    for(i = 0; i < preparation_data_.triangle_count; ++i)
    {
        // Retrieve positions of each referenced vertex.
        const triangle& tri = preparation_data_.triangle_data[i];
        const auto* v1 =
            reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[0] * vertex_stride) + position_offset);
        const auto* v2 =
            reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[1] * vertex_stride) + position_offset);
        const auto* v3 =
            reinterpret_cast<const math::vec3*>(src_vertices_ptr + (tri.indices[2] * vertex_stride) + position_offset);

        // Compute the two edge vectors required for generating our normal
        // We normalize here to prevent problems when the triangles are very small.
        vec_edge1 = math::normalize(*v2 - *v1);
        vec_edge2 = math::normalize(*v3 - *v1);

        // Generate the normal
        vec_normal = math::cross(vec_edge1, vec_edge2);
        normals_ptr[i] = math::normalize(vec_normal);

    } // Next Face

    // Now compute the actual VERTEX normals using face adjacency information
    for(i = 0; i < preparation_data_.triangle_count; ++i)
    {
        triangle& tri = preparation_data_.triangle_data[i];
        if(tri.flags & triangle_flags::degenerate)
        {
            continue;
        }

        // Process each vertex in the face
        for(j = 0; j < 3; ++j)
        {
            // Retrieve the index for this vertex.
            index = tri.indices[j];

            // Skip this vertex if normal information was already provided.
            if(!force_normal_generation_ &&
               (preparation_data_.vertex_flags[index] & preparation_data::source_contains_normal))
            {
                continue;
            }

            // To generate vertex normals using the adjacency information we first
            // need to walk backwards
            // through the list to find the first triangle that references this vertex
            // (using entrance/exit
            // edge strategy).
            // Once we have the first triangle, step forwards and sum the normals of
            // each of the faces
            // for each triangle we touch. This is essentially a flood fill through
            // all of the triangles
            // that touch this vertex, without ever having to test the entire set for
            // shared vertices.
            // The initial backwards traversal prevents us from having to store (and
            // test) a 'visited' flag
            // for
            // every triangle in the buffer.

            // First walk backwards...
            start_tri = i;
            previous_tri = i;
            current_tri = adjacency_ptr[(i * 3) + ((j + 2) % 3)];
            for(;;)
            {
                // Stop walking if we reach the starting triangle again, or if there
                // is no connectivity out of this edge
                if(current_tri == start_tri || current_tri == 0xFFFFFFFF)
                {
                    break;
                }

                // Find the edge in the adjacency list that we came in through
                for(k = 0; k < 3; ++k)
                {
                    if(adjacency_ptr[(current_tri * 3) + k] == previous_tri)
                    {
                        break;
                    }

                } // Next item in adjacency list

                // If we found the edge we entered through, the exit edge will
                // be the edge counter-clockwise from this one when walking backwards
                if(k < 3)
                {
                    previous_tri = current_tri;
                    current_tri = adjacency_ptr[(current_tri * 3) + ((k + 2) % 3)];

                } // End if found entrance edge
                else
                {
                    break;

                } // End if failed to find entrance edge

            } // Next Test

            // We should now be at the starting triangle, we can start to walk
            // forwards
            // collecting the face normals. First find the exit edge so we can start
            // walking.
            if(current_tri != 0xFFFFFFFF)
            {
                for(k = 0; k < 3; ++k)
                {
                    if(adjacency_ptr[(current_tri * 3) + k] == previous_tri)
                    {
                        break;
                    }

                } // Next item in adjacency list
            }
            else
            {
                // Couldn't step back, so first triangle is the current triangle
                current_tri = i;
                k = j;
            }

            if(k < 3)
            {
                start_tri = current_tri;
                previous_tri = current_tri;
                current_tri = adjacency_ptr[(current_tri * 3) + k];
                vec_normal = normals_ptr[start_tri];
                for(;;)
                {
                    // Stop walking if we reach the starting triangle again, or if there
                    // is no connectivity out of this edge
                    if(current_tri == start_tri || current_tri == 0xFFFFFFFF)
                    {
                        break;
                    }

                    // Add this normal.
                    vec_normal += normals_ptr[current_tri];

                    // Find the edge in the adjacency list that we came in through
                    for(k = 0; k < 3; ++k)
                    {
                        if(adjacency_ptr[(current_tri * 3) + k] == previous_tri)
                        {
                            break;
                        }

                    } // Next item in adjacency list

                    // If we found the edge we came entered through, the exit edge will
                    // be the edge clockwise from this one when walking forwards
                    if(k < 3)
                    {
                        previous_tri = current_tri;
                        current_tri = adjacency_ptr[(current_tri * 3) + ((k + 1) % 3)];

                    } // End if found entrance edge
                    else
                    {
                        break;

                    } // End if failed to find entrance edge

                } // Next Test

            } // End if found entrance edge

            // Normalize the new vertex normal
            vec_normal = math::normalize(vec_normal);

            // If the normal we are about to store is significantly different from any
            // normal
            // already stored in this vertex (excepting the case where it is <0,0,0>),
            // we need
            // to split the vertex into two.
            float fn[4];
            bgfx::vertexUnpack(fn, bgfx::Attrib::Normal, vertex_format_, src_vertices_ptr, index);
            math::vec3 ref_normal;
            ref_normal[0] = fn[0];
            ref_normal[1] = fn[1];
            ref_normal[2] = fn[2];
            if(ref_normal.x == 0.0f && ref_normal.y == 0.0f && ref_normal.z == 0.0f)
            {
                bgfx::vertexPack(fn, true, bgfx::Attrib::Normal, vertex_format_, src_vertices_ptr, index);
            } // End if no normal stored here yet
            else
            {
                // Split and store in a new vertex if it is different (enough)
                if(math::abs(ref_normal.x - vec_normal.x) >= 1e-3f || math::abs(ref_normal.y - vec_normal.y) >= 1e-3f ||
                   math::abs(ref_normal.z - vec_normal.z) >= 1e-3f)
                {
                    // Make room for new vertex data.
                    preparation_data_.vertex_data.resize(preparation_data_.vertex_data.size() + vertex_stride);

                    // Ensure that we update the 'src_vertices_ptr' pointer (used
                    // throughout the
                    // loop). The internal buffer wrapped by the resized vertex data
                    // vector
                    // may have been re-allocated.
                    src_vertices_ptr = preparation_data_.vertex_data.data();

                    // Duplicate the vertex at the end of the buffer
                    std::memcpy(src_vertices_ptr + (preparation_data_.vertex_count * vertex_stride),
                                src_vertices_ptr + (index * vertex_stride),
                                vertex_stride);

                    // Duplicate any other remaining information.
                    preparation_data_.vertex_flags.push_back(preparation_data_.vertex_flags[index]);

                    // Record the split
                    if(remap_array_ptr)
                    {
                        (*remap_array_ptr)[index] = preparation_data_.vertex_count;
                    }

                    // Store the new normal and finally record the fact that we have
                    // added a new vertex.
                    index = preparation_data_.vertex_count++;
                    math::vec4 norm(vec_normal, 0.0f);
                    bgfx::vertexPack(math::value_ptr(norm),
                                     true,
                                     bgfx::Attrib::Normal,
                                     vertex_format_,
                                     src_vertices_ptr,
                                     index);

                    // Update the index
                    tri.indices[j] = index;

                } // End if normal is different

            } // End if normal already stored here

        } // Next Vertex

    } // Next Face

    // We're done with the surface normals
    checked_array_delete(normals_ptr);

    // If no new vertices were introduced, then it is not necessary
    // for the caller to remap anything.
    if(remap_array_ptr && original_vertex_count == preparation_data_.vertex_count)
    {
        remap_array_ptr->clear();
    }

    // Success!
    return true;
}

auto mesh::generate_vertex_barycentrics(uint32_t* adjacency) -> bool
{
    (void)adjacency;
    return true;
}

auto mesh::generate_vertex_tangents() -> bool
{
    math::vec3 *tangents = nullptr, *bitangents = nullptr;
    uint32_t i, i1, i2, i3, num_faces, num_verts;
    math::vec3 P, Q, T, B, cross_vec, normal_vec;

    // Get access to useful data offset information.
    uint16_t vertex_stride = vertex_format_.getStride();

    bool has_normals = vertex_format_.has(bgfx::Attrib::Normal);
    // This will fail if we don't already have normals however.
    if(!has_normals)
    {
        return false;
    }

    // Final format requests tangents?
    bool requires_tangents = vertex_format_.has(bgfx::Attrib::Tangent);
    bool requires_bitangents = vertex_format_.has(bgfx::Attrib::Bitangent);
    if(!force_tangent_generation_ && !requires_bitangents && !requires_tangents)
    {
        return true;
    }

    // Allocate storage space for the tangent and bitangent vectors
    // that we will effectively need to average for shared vertices.
    num_faces = preparation_data_.triangle_count;
    num_verts = preparation_data_.vertex_count;
    tangents = new math::vec3[num_verts];
    bitangents = new math::vec3[num_verts];
    memset(tangents, 0, sizeof(math::vec3) * num_verts);
    memset(bitangents, 0, sizeof(math::vec3) * num_verts);

    // Iterate through each triangle in the mesh
    uint8_t* src_vertices_ptr = preparation_data_.vertex_data.data();
    for(i = 0; i < num_faces; ++i)
    {
        triangle& tri = preparation_data_.triangle_data[i];

        // Compute the three indices for the triangle
        i1 = tri.indices[0];
        i2 = tri.indices[1];
        i3 = tri.indices[2];

        // Retrieve references to the positions of the three vertices in the
        // triangle.
        math::vec3 E;
        float fE[4];
        bgfx::vertexUnpack(fE, bgfx::Attrib::Position, vertex_format_, src_vertices_ptr, i1);
        math::vec3 F;
        float fF[4];
        bgfx::vertexUnpack(fF, bgfx::Attrib::Position, vertex_format_, src_vertices_ptr, i2);
        math::vec3 G;
        float fG[4];
        bgfx::vertexUnpack(fG, bgfx::Attrib::Position, vertex_format_, src_vertices_ptr, i3);
        std::memcpy(&E[0], fE, 3 * sizeof(float));
        std::memcpy(&F[0], fF, 3 * sizeof(float));
        std::memcpy(&G[0], fG, 3 * sizeof(float));

        // Retrieve references to the base texture coordinates of the three vertices
        // in the triangle.
        // TODO: Allow customization of which tex coordinates to generate from.
        math::vec2 Et;
        float fEt[4];
        bgfx::vertexUnpack(&fEt[0], bgfx::Attrib::TexCoord0, vertex_format_, src_vertices_ptr, i1);
        math::vec2 Ft;
        float fFt[4];
        bgfx::vertexUnpack(&fFt[0], bgfx::Attrib::TexCoord0, vertex_format_, src_vertices_ptr, i2);
        math::vec2 Gt;
        float fGt[4];
        bgfx::vertexUnpack(&fGt[0], bgfx::Attrib::TexCoord0, vertex_format_, src_vertices_ptr, i3);
        std::memcpy(&Et[0], fEt, 2 * sizeof(float));
        std::memcpy(&Ft[0], fFt, 2 * sizeof(float));
        std::memcpy(&Gt[0], fGt, 2 * sizeof(float));

        // Compute the known variables P & Q, where "P = F-E" and "Q = G-E"
        // based on our original discussion of the tangent vector
        // calculation.
        P = F - E;
        Q = G - E;

        // Also compute the know variables <s1,t1> and <s2,t2>. Recall that
        // these are the texture coordinate deltas similarly for "F-E"
        // and "G-E".
        float s1 = Ft.x - Et.x;
        float t1 = Ft.y - Et.y;
        float s2 = Gt.x - Et.x;
        float t2 = Gt.y - Et.y;

        // Next we can pre-compute part of the equation we developed
        // earlier: "1/(s1 * t2 - s2 * t1)". We do this in two separate
        // stages here in order to ensure that the texture coordinates
        // are not invalid.
        float r = (s1 * t2 - s2 * t1);
        if(math::abs(r) < math::epsilon<float>())
        {
            continue;
        }
        r = 1.0f / r;

        // All that's left for us to do now is to run the matrix
        // multiplication and multiply the result by the scalar portion
        // we precomputed earlier.
        T.x = r * (t2 * P.x - t1 * Q.x);
        T.y = r * (t2 * P.y - t1 * Q.y);
        T.z = r * (t2 * P.z - t1 * Q.z);
        B.x = r * (s1 * Q.x - s2 * P.x);
        B.y = r * (s1 * Q.y - s2 * P.y);
        B.z = r * (s1 * Q.z - s2 * P.z);

        // Add the tangent and bitangent vectors (summed average) to
        // any previous values computed for each vertex.
        tangents[i1] += T;
        tangents[i2] += T;
        tangents[i3] += T;
        bitangents[i1] += B;
        bitangents[i2] += B;
        bitangents[i3] += B;

    } // Next triangle

    // Generate final tangent vectors
    for(i = 0; i < num_verts; i++, src_vertices_ptr += vertex_stride)
    {
        // Skip if the original imported data already provided a bitangent /
        // tangent.
        bool has_bitangent = false;
        bool has_tangent = false;

        if(!preparation_data_.vertex_flags.empty())
        {
            has_bitangent = ((preparation_data_.vertex_flags[i] & preparation_data::source_contains_binormal) != 0);
            has_tangent = ((preparation_data_.vertex_flags[i] & preparation_data::source_contains_tangent) != 0);
        }
        if(!force_tangent_generation_ && has_bitangent && has_tangent)
        {
            continue;
        }

        // Retrieve the normal vector from the vertex and the computed
        // tangent vector.
        float normal[4];
        bgfx::vertexUnpack(normal, bgfx::Attrib::Normal, vertex_format_, src_vertices_ptr);
        std::memcpy(&normal_vec[0], normal, 3 * sizeof(float));

        T = tangents[i];

        // GramSchmidt orthogonalize
        T = T - (normal_vec * math::dot(normal_vec, T));
        
        // Check if the resulting tangent is too small (parallel to normal case)
        float length_sq = math::dot(T, T);
        if(length_sq < 1e-6f)
        {
            // Tangent was parallel to normal, generate a perpendicular vector
            // Find the axis that the normal is least aligned with
            math::vec3 axis;
            if(std::abs(normal_vec.x) < std::abs(normal_vec.y) && std::abs(normal_vec.x) < std::abs(normal_vec.z))
            {
                axis = math::vec3(1.0f, 0.0f, 0.0f);
            }
            else if(std::abs(normal_vec.y) < std::abs(normal_vec.z))
            {
                axis = math::vec3(0.0f, 1.0f, 0.0f);
            }
            else
            {
                axis = math::vec3(0.0f, 0.0f, 1.0f);
            }
            T = math::cross(normal_vec, axis);
        }
        
        T = math::normalize(T);

        // Store tangent if required
        if(force_tangent_generation_ || (!has_tangent && requires_tangents))
        {
            math::vec4 t(T, 1.0f);
            bgfx::vertexPack(math::value_ptr(t), true, bgfx::Attrib::Tangent, vertex_format_, src_vertices_ptr);
        }

        // Compute and store bitangent if required
        if(force_tangent_generation_ || (!has_bitangent && requires_bitangents))
        {
            // Calculate the new orthogonal bitangent
            B = math::cross(normal_vec, T);
            B = math::normalize(B);

            // Compute the "handedness" of the tangent and bitangent. This
            // ensures the inverted / mirrored texture coordinates still have
            // an accurate matrix.
            cross_vec = math::cross(normal_vec, T);
            if(math::dot(cross_vec, bitangents[i]) < 0.0f)
            {
                // Flip the bitangent
                B = -B;

            } // End if coordinates inverted

            // Store.
            math::vec4 b(B, 1.0f);
            bgfx::vertexPack(math::value_ptr(b), true, bgfx::Attrib::Bitangent, vertex_format_, src_vertices_ptr);

        } // End if requires bitangent

    } // Next vertex

    // Cleanup
    checked_array_delete(tangents);
    checked_array_delete(bitangents);

    // Return success
    return true;
}

auto mesh::weld_vertices(float tolerance, std::vector<uint32_t>* vertex_remap_ptr /* = nullptr */) -> bool
{
    weld_key key;
    std::map<weld_key, uint32_t> vertex_tree;
    std::map<weld_key, uint32_t>::const_iterator it_key;
    byte_array_t new_vertex_data, new_vertex_flags;
    uint32_t new_vertex_count = 0;

    // Allocate enough space to build the remap array for the existing vertices
    if(vertex_remap_ptr)
    {
        vertex_remap_ptr->resize(preparation_data_.vertex_count);
    }
    auto collapse_map = new uint32_t[preparation_data_.vertex_count];

    // Retrieve useful data offset information.
    uint16_t vertex_stride = vertex_format_.getStride();

    // For each vertex to be welded.
    for(uint32_t i = 0; i < preparation_data_.vertex_count; ++i)
    {
        // Build a new key structure for inserting
        key.vertex = (&preparation_data_.vertex_data[0]) + (i * vertex_stride);
        key.format = vertex_format_;
        key.tolerance = tolerance;

        // Does a vertex with matching details already exist in the tree.
        it_key = vertex_tree.find(key);
        if(it_key == vertex_tree.end())
        {
            // No matching vertex. Insert into the tree (value = NEW index of vertex).
            vertex_tree[key] = new_vertex_count;
            collapse_map[i] = new_vertex_count;
            if(vertex_remap_ptr)
            {
                (*vertex_remap_ptr)[i] = new_vertex_count;
            }

            // Store the vertex in the new buffer
            new_vertex_data.resize((new_vertex_count + 1) * vertex_stride);
            std::memcpy(&new_vertex_data[new_vertex_count * vertex_stride], key.vertex, vertex_stride);
            new_vertex_flags.push_back(preparation_data_.vertex_flags[i]);
            new_vertex_count++;

        } // End if no matching vertex
        else
        {
            // A vertex already existed at this location.
            // Just mark the 'collapsed' index for this vertex in the remap array.
            collapse_map[i] = it_key->second;
            if(vertex_remap_ptr)
            {
                (*vertex_remap_ptr)[i] = 0xFFFFFFFF;
            }

        } // End if vertex already existed

    } // Next Vertex

    // If nothing was welded, just bail
    if(preparation_data_.vertex_count == new_vertex_count)
    {
        checked_array_delete(collapse_map);

        if(vertex_remap_ptr)
        {
            vertex_remap_ptr->clear();
        }
        return true;

    } // End if nothing to do

    // Otherwise, replace the old preparation vertices and remap
    preparation_data_.vertex_data.clear();
    preparation_data_.vertex_data.resize(new_vertex_data.size());
    std::memcpy(preparation_data_.vertex_data.data(), new_vertex_data.data(), new_vertex_data.size());
    preparation_data_.vertex_flags.clear();
    preparation_data_.vertex_flags.resize(new_vertex_flags.size());
    std::memcpy(preparation_data_.vertex_flags.data(), new_vertex_flags.data(), new_vertex_flags.size());
    preparation_data_.vertex_count = new_vertex_count;

    // Now remap all the triangle indices
    for(uint32_t i = 0; i < preparation_data_.triangle_count; ++i)
    {
        triangle& tri = preparation_data_.triangle_data[i];
        tri.indices[0] = collapse_map[tri.indices[0]];
        tri.indices[1] = collapse_map[tri.indices[1]];
        tri.indices[2] = collapse_map[tri.indices[2]];

    } // Next triangle

    // Clean up
    checked_array_delete(collapse_map);

    // Success!
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// skin_bind_data Member Definitions
///////////////////////////////////////////////////////////////////////////////
void skin_bind_data::add_bone(const bone_influence& bone)
{
    bones_.push_back(bone);
}

void skin_bind_data::remove_empty_bones()
{
    for(size_t i = 0; i < bones_.size();)
    {
        if(bones_[i].influences.empty())
        {
            bones_.erase(bones_.begin() + static_cast<int>(i));

        } // End if empty
        else
        {
            ++i;
        }

    } // Next Bone
}

void skin_bind_data::clear_vertex_influences()
{
    for(auto& bone : bones_)
    {
        bone.influences.clear();
    }
}

void skin_bind_data::clear()
{
    bones_.clear();
}

void skin_bind_data::remap_vertices(const std::vector<uint32_t>& remap)
{
    // Iterate through all bone information and remap vertex indices.
    for(auto& bone : bones_)
    {
        vertex_influence_array_t new_influences;
        vertex_influence_array_t& influences = bone.influences;
        new_influences.reserve(influences.size());
        for(auto& influence : influences)
        {
            uint32_t new_index = remap[influence.vertex_index];
            if(new_index != 0xFFFFFFFF)
            {
                // Insert an influence at the new index
                new_influences.push_back(vertex_influence{new_index, influence.weight});

                // If the vertex was split into two, we want to retain an
                // influence to the original index too.
                if(new_index >= remap.size())
                {
                    new_influences.push_back(vertex_influence{influence.vertex_index, influence.weight});
                }

            } // End if !removed

        } // Next source influence
        bone.influences = new_influences;

    } // Next bone
}

void skin_bind_data::build_vertex_table(uint32_t vertex_count,
                                        const std::vector<uint32_t>& vertex_remap,
                                        vertex_data_array_t& table)
{
    uint32_t vertex{};

    // Initialize the vertex table with the required number of vertices.
    table.reserve(vertex_count);
    for(vertex = 0; vertex < vertex_count; ++vertex)
    {
        vertex_data data;
        data.palette = -1;
        data.original_vertex = vertex;
        table.push_back(data);

    } // Next Vertex

    // Iterate through all bone information and populate the above array. An influence on a vertex the table does
    // not hold (a malformed source) is skipped.
    for(size_t i = 0; i < bones_.size(); ++i)
    {
        vertex_influence_array_t& influences = bones_[i].influences;
        for(auto& influence : influences)
        {
            vertex = influence.vertex_index;
            // Vertex data has been remapped?
            if(!vertex_remap.empty())
            {
                vertex = vertex < vertex_remap.size() ? vertex_remap[vertex] : 0xFFFFFFFF;
            }
            if(vertex >= table.size())
            {
                continue;
            }
            auto& data = table[vertex];
            data.influences.push_back(static_cast<int32_t>(i));
            data.weights.push_back(influence.weight);

        } // Next Influence

    } // Next Bone
}

auto skin_bind_data::get_bones() const -> const std::vector<skin_bind_data::bone_influence>&
{
    return bones_;
}

auto skin_bind_data::get_bones() -> std::vector<skin_bind_data::bone_influence>&
{
    return bones_;
}

auto skin_bind_data::has_bones() const -> bool
{
    return !get_bones().empty();
}

auto skin_bind_data::find_bone_by_id(const std::string& name) const -> bone_query
{
    bone_query query{};
    auto it = std::find_if(std::begin(bones_),
                           std::end(bones_),
                           [name](const auto& bone)
                           {
                               return name == bone.bone_id;
                           });
    if(it != std::end(bones_))
    {
        query.bone = &(*it);
        query.index = std::distance(std::begin(bones_), it);
    }

    return query;
}

///////////////////////////////////////////////////////////////////////////////
// bone_palette Member Definitions
///////////////////////////////////////////////////////////////////////////////
//-----------------------------------------------------------------------------
//  Name : bone_palette() (Constructor)
/// <summary>
/// Class constructor.
/// </summary>
//-----------------------------------------------------------------------------
bone_palette::bone_palette(uint32_t palette_size)
    : data_group_id_(0)
    , maximum_size_(palette_size)
    , maximum_blend_index_(-1)
{
}

auto bone_palette::get_skinning_matrices(const std::vector<math::mat4>& node_transforms,
                                         const skin_bind_data& bind_data) const -> const std::vector<math::mat4>&
{
    const size_t bones_size = bones_.size();
    // Shared by every palette this thread evaluates: each entry is written below, so none keeps another model's bone.
    thread_local static std::vector<math::mat4> skinning_transforms;
    skinning_transforms.resize(bones_size);
    for(size_t i = 0; i < bones_size; ++i)
    {
        skinning_transforms[i] = get_skinning_matrix(i, node_transforms, bind_data);
    }
    return skinning_transforms;
}

auto bone_palette::get_skinning_matrix(size_t index,
                                       const std::vector<math::mat4>& node_transforms,
                                       const skin_bind_data& bind_data) const -> math::mat4
{
    const auto& bind_list = bind_data.get_bones();
    const auto bone = bones_[index];
    if(bone >= node_transforms.size() || bone >= bind_list.size())
    {
        return math::identity<math::mat4>();
    }
    return node_transforms[bone] * bind_list[bone].bind_pose_transform.get_matrix();
}

void bone_palette::assign_bones(const std::vector<uint32_t>& bones)
{
    bone_index_map_t::iterator it_bone;

    // Clear out prior data.
    bones_.clear();
    bones_lut_.clear();

    // Iterate through newly specified input bones and add any unique ones to the
    // palette.
    for(size_t i = 0; i < bones.size(); ++i)
    {
        it_bone = bones_lut_.find(bones[i]);
        if(it_bone == bones_lut_.end())
        {
            bones_lut_[bones[i]] = static_cast<uint32_t>(bones_.size());
            bones_.push_back(bones[i]);

        } // End if not already added

    } // Next Bone
}

auto bone_palette::translate_bone_to_palette(uint32_t bone_index) const -> uint32_t
{
    auto it_bone = bones_lut_.find(bone_index);
    if(it_bone == bones_lut_.end())
        return 0xFFFFFFFF;
    return it_bone->second;
}

auto bone_palette::get_data_group() const -> uint32_t
{
    return data_group_id_;
}

void bone_palette::set_data_group(uint32_t group)
{
    data_group_id_ = group;
}

auto bone_palette::get_maximum_blend_index() const -> int32_t
{
    return maximum_blend_index_;
}

void bone_palette::set_maximum_blend_index(int nIndex)
{
    maximum_blend_index_ = nIndex;
}

auto bone_palette::get_maximum_size() const -> uint32_t
{
    return maximum_size_;
}

auto bone_palette::get_bones() const -> const std::vector<uint32_t>&
{
    return bones_;
}

///////////////////////////////////////////////////////////////////////////////
// Global Operator Definitions
///////////////////////////////////////////////////////////////////////////////
auto mesh::sort_mesh_data() -> bool
{
    if(preparation_data_.compute_per_triangle_material_data)
    {
        // math::transform triangle indices, material and data group information
        // to the final triangle data arrays. We keep the latter two handy so
        // that we know precisely which material each triangle belongs to.
        triangle_data_.resize(face_count_);
    }
    uint32_t* dst_indices_ptr = system_ib_;
    for(uint32_t i = 0; i < face_count_; ++i)
    {
        // Copy indices.
        const triangle& tri_in = preparation_data_.triangle_data[i];
        *dst_indices_ptr++ = tri_in.indices[0];
        *dst_indices_ptr++ = tri_in.indices[1];
        *dst_indices_ptr++ = tri_in.indices[2];

        if(preparation_data_.compute_per_triangle_material_data)
        {
            // Copy triangle submesh information.
            mesh_submesh_key& tri_out = triangle_data_[i];
            tri_out.data_group_id = tri_in.data_group_id;
        }

    } // Next triangle

    preparation_data_.triangle_count = 0;
    preparation_data_.triangle_data.clear();

    // Clear out any old data EXCEPT the old submesh index
    // We'll need this in order to understand how to update
    // the material reference counting later on.
    data_groups_.clear();
    //  Destroy old submesh data.
    for(auto submesh : mesh_submeshes_)
    {
        checked_delete(submesh);
    }
    mesh_submeshes_.clear();

    skinned_submesh_indices_.clear();
    skinned_submesh_count_ = {};

    non_skinned_submesh_indices_.clear();
    non_skinned_submesh_count_ = {};

    for(size_t i = 0; i < preparation_data_.submeshes.size(); ++i)
    {
        const auto& s = preparation_data_.submeshes[i];
        auto* sub = new submesh(s);

        if(sub->skinned)
        {
            skinned_submesh_count_++;
            skinned_submesh_indices_[sub->data_group_id].emplace_back(i);
        }
        else
        {
            non_skinned_submesh_count_++;
            non_skinned_submesh_indices_[sub->data_group_id].emplace_back(i);
        }

        mesh_submeshes_.emplace_back(sub);
        data_groups_[sub->data_group_id].emplace_back(sub);
    }

    preparation_data_.submeshes.clear();

    return true;
}

void mesh::bind_render_buffers_for_submesh(const submesh* submesh,
                                           uint32_t lod_index,
                                           const morph_deform_binding* deform,
                                           bool previous_positions)
{
    bind_render_buffers_for_submesh(submesh, lod_index);
    if(deform == nullptr || !deform->deforms(this) || !hardware_mesh_)
    {
        return;
    }
    // The index buffer stays; the streams replace the mesh's single one. No attribute is in two streams: Vulkan and
    // OpenGL would read the last stream's, Direct3D the first's.
    auto vb = std::static_pointer_cast<gfx::vertex_buffer>(hardware_vb_);
    bgfx::setVertexBuffer(0, deform->current.buffer, deform->current.first_vertex, UINT32_MAX);
    bgfx::setVertexBuffer(1, vb->native_handle(), 0, UINT32_MAX, deform->rest_layout);
    if(previous_positions && bgfx::isValid(deform->previous_layout))
    {
        bgfx::setVertexBuffer(2, deform->previous.buffer, deform->previous.first_vertex, UINT32_MAX, deform->previous_layout);
    }
}

void mesh::bind_render_buffers_for_submesh(const submesh* submesh, uint32_t lod_index)
{
    // Select appropriate index buffer based on LOD
    uint32_t* ib_data = nullptr;
    std::shared_ptr<void> ib_hardware = nullptr;
    uint32_t lod_face_count = 0;

    if(lod_index == 0)
    {
        // Use base LOD (LOD 0)
        ib_data = system_ib_;
        ib_hardware = hardware_ib_;
        lod_face_count = face_count_;
    }
    else if(lod_index > 0 && lod_index <= lods_.size())
    {
        // Use simplified LOD
        const auto& lod = lods_[lod_index - 1];
        ib_data = lod.system_ib_;
        ib_hardware = lod.hardware_ib_;
        lod_face_count = lod.face_count_;
    }
    else
    {
        // Invalid LOD index, fall back to base
        ib_data = system_ib_;
        ib_hardware = hardware_ib_;
        lod_face_count = face_count_;
    }

    uint32_t index_start = submesh->face_start * 3;
    uint32_t index_count = submesh->face_count * 3;

    // Hardware or software rendering?
    if(hardware_mesh_)
    {
        // Render using hardware streams
        auto vb = std::static_pointer_cast<gfx::vertex_buffer>(hardware_vb_);
        auto ib = std::static_pointer_cast<gfx::index_buffer>(ib_hardware);

        bgfx::setVertexBuffer(0, vb->native_handle()); // submesh->vertex_start, submesh->vertex_count);
        bgfx::setIndexBuffer(ib->native_handle(), index_start, index_count);

    } // End if has hardware copy
    else
    {
        if(submesh->vertex_count == bgfx::getAvailTransientVertexBuffer(submesh->vertex_count, vertex_format_))
        {
            bgfx::TransientVertexBuffer vb;
            bgfx::allocTransientVertexBuffer(&vb, submesh->vertex_count, vertex_format_);
            std::memcpy(vb.data,
                        system_vb_ + submesh->vertex_start * vertex_format_.getStride(),
                        vb.size); // Adjust the pointer to start at the correct vertex
            bgfx::setVertexBuffer(0, &vb, 0, submesh->vertex_count);
        }

        if(index_count == bgfx::getAvailTransientIndexBuffer(index_count, true))
        {
            bgfx::TransientIndexBuffer ib;
            bgfx::allocTransientIndexBuffer(&ib, index_count, true);
            std::memcpy(ib.data,
                        ib_data + index_start,
                        index_count * sizeof(uint32_t)); // Adjust the pointer to start at the correct index
            bgfx::setIndexBuffer(&ib, 0, index_count);
        }

    } // End if software only copy
}

} // namespace unravel
