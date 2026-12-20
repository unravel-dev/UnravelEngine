#include "path_tracer_scene.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/threading/threader.h>

#include <base/hash.hpp>

#include <algorithm>

namespace unravel
{
namespace
{

/// The three rows of the 3x4 matrix @p m (column-major) maps points by.
void pt_append_rows(std::vector<math::vec4>& rows, const math::mat4& m)
{
    for(int row = 0; row < 3; ++row)
    {
        rows.emplace_back(m[0][row], m[1][row], m[2][row], m[3][row]);
    }
}

/**
 * @brief The sides of its triangles a path's rays hit a submesh drawn with @p mat from (the lights' shadow rays hit
 *        both): the ones the material's culling keeps, by the mesh's own winding, so a mirroring placement keeps its
 *        outside.
 */
auto pt_get_sides(const material::sptr& mat) -> uint32_t
{
    const cull_type cull = mat != nullptr ? mat->get_cull_type() : cull_type::counter_clockwise;
    switch(cull)
    {
        case cull_type::none:
            return pt_sides::both;
        case cull_type::clockwise:
            return pt_sides::back;
        case cull_type::counter_clockwise:
        default:
            return pt_sides::front;
    }
}

/// How a surface of @p graph blends over what is behind it (pt_blend).
auto pt_get_blend(const graph_material& graph) -> uint32_t
{
    switch(graph.get_blend_mode())
    {
        case material_blend_mode::translucent:
            return pt_blend::translucent;
        case material_blend_mode::premultiplied:
            return pt_blend::premultiplied;
        case material_blend_mode::additive:
            return pt_blend::additive;
        case material_blend_mode::modulate:
            return pt_blend::modulate;
        case material_blend_mode::opaque:
        case material_blend_mode::dithered:
        default:
            return pt_blend::opaque;
    }
}

} // namespace

auto pt_get_instance_flags(const material* mat) -> uint32_t
{
    const auto* graph = mat != nullptr ? mat->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr)
    {
        return 0;
    }
    uint32_t flags = pt_get_blend(*graph) << pt_instance_flags::blend_shift;
    if(!graph->casts_shadow())
    {
        flags |= pt_instance_flags::casts_no_shadow;
    }
    // The sky's shadow rays meet instances that cast no shadow, so those decide too.
    if(graph->uses_opacity_mask() || graph->is_forward() || graph->get_blend_mode() == material_blend_mode::dithered)
    {
        flags |= pt_instance_flags::shadow_decided;
    }
    return flags;
}

namespace
{

/// Where the trees of the mesh @p handle names are kept (asset_compiler::get_mesh_path_tracer_file): beside its compiled
/// file; none for a mesh without one.
auto pt_get_mesh_cache_file(const asset_handle<mesh>& handle) -> fs::path
{
    const std::string& key = handle.id();
    if(!fs::has_known_protocol(key))
    {
        return {};
    }
    const fs::path compiled = asset_reader::resolve_compiled_path(key);
    fs::error_code ec;
    if(!fs::exists(fs::make_extended_length_path_if_long(compiled), ec))
    {
        return {};
    }
    return asset_compiler::get_mesh_path_tracer_file(compiled.string());
}

/// A static buffer of @p rows for compute reads, never empty.
auto pt_create_row_buffer(std::vector<math::vec4> rows) -> bgfx::VertexBufferHandle
{
    if(rows.empty())
    {
        rows.emplace_back(0.0f);
    }
    return bgfx::createVertexBuffer(bgfx::copy(rows.data(), uint32_t(rows.size() * sizeof(math::vec4))),
                                    gpu_resource::get_vec4_layout(),
                                    BGFX_BUFFER_COMPUTE_READ);
}

/// A static buffer of @p words for compute reads, never empty.
auto pt_create_word_buffer(std::vector<uint32_t> words) -> bgfx::IndexBufferHandle
{
    if(words.empty())
    {
        words.push_back(0u);
    }
    return bgfx::createIndexBuffer(bgfx::copy(words.data(), uint32_t(words.size() * sizeof(uint32_t))),
                                   BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_INDEX32);
}

} // namespace

path_tracer_scene::~path_tracer_scene()
{
    clear();
}

void path_tracer_scene::update(rtti::context& ctx, scene& scn, const layer_mask& render_mask)
{
    take_built_meshes();
    collect_instances(ctx, scn, render_mask);
    drop_unused_meshes();
    if(is_geometry_dirty_)
    {
        upload_geometry();
    }
    upload_instances();
}

void path_tracer_scene::clear()
{
    meshes_.clear();
    instances_.clear();
    materials_.clear();
    material_slots_.clear();
    gpu_resource::destroy_handle(geometry_rows_);
    gpu_resource::destroy_handle(geometry_words_);
    gpu_resource::destroy_handle(instance_rows_);
    gpu_resource::destroy_handle(instance_words_);
    is_geometry_dirty_ = true;
    is_instance_upload_due_ = true;
    ++revision_;
}

auto path_tracer_scene::is_ready() const -> bool
{
    return bgfx::isValid(geometry_rows_) && bgfx::isValid(instance_rows_);
}

auto path_tracer_scene::get_building_meshes() const -> uint32_t
{
    return uint32_t(std::count_if(meshes_.begin(),
                                  meshes_.end(),
                                  [](const auto& entry)
                                  {
                                      return entry.second.built == nullptr;
                                  }));
}

auto path_tracer_scene::get_instance_count() const -> uint32_t
{
    return uint32_t(instances_.size());
}

auto path_tracer_scene::get_revision() const -> uint64_t
{
    return revision_;
}

void path_tracer_scene::bind(uint8_t first_stage) const
{
    bgfx::setBuffer(first_stage + 0, geometry_rows_, bgfx::Access::Read);
    bgfx::setBuffer(first_stage + 1, geometry_words_, bgfx::Access::Read);
    bgfx::setBuffer(first_stage + 2, instance_rows_, bgfx::Access::Read);
    bgfx::setBuffer(first_stage + 3, instance_words_, bgfx::Access::Read);
}

auto path_tracer_scene::get_materials() const -> const std::vector<material::sptr>&
{
    return materials_;
}

auto path_tracer_scene::is_building(const mesh_entry& entry) -> bool
{
    return entry.job.valid() && !entry.job.is_ready();
}

void path_tracer_scene::take_built_meshes()
{
    // The built meshes join once none builds: each take uploads the whole geometry again, and the view traces no
    // scene that misses some (path_tracer::is_preparing).
    const bool has_building = std::any_of(meshes_.begin(),
                                          meshes_.end(),
                                          [](const auto& item)
                                          {
                                              return is_building(item.second);
                                          });
    if(has_building)
    {
        return;
    }
    for(auto& [key, entry] : meshes_)
    {
        if(entry.built == nullptr && entry.job.valid() && entry.job.is_ready())
        {
            entry.built = entry.job.get();
            entry.job = {};
            is_geometry_dirty_ = true;
        }
    }
}

auto path_tracer_scene::get_material_slot(const material::sptr& mat) -> uint32_t
{
    const auto found = material_slots_.find(mat.get());
    if(found != material_slots_.end())
    {
        return found->second;
    }
    const uint32_t slot = uint32_t(materials_.size());
    materials_.push_back(mat);
    material_slots_.emplace(mat.get(), slot);
    return slot;
}

void path_tracer_scene::collect_instances(rtti::context& ctx, scene& scn, const layer_mask& render_mask)
{
    for(auto& [key, entry] : meshes_)
    {
        entry.is_used = false;
    }
    instances_.clear();
    materials_.clear();
    material_slots_.clear();
    auto& pool = *ctx.get_cached<threader>().pool;
    scn.registry->view<transform_component, model_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& model_comp, auto&& active)
        {
            if(!model_comp.is_enabled() || !rendering::pipeline::is_on_rendered_layer(*scn.registry, e, render_mask))
            {
                return;
            }
            const model& mdl = model_comp.get_drawn_model();
            const auto& mesh_handle = mdl.get_lod(0);
            if(!mesh_handle.is_ready())
            {
                return;
            }
            std::shared_ptr<mesh> source = mesh_handle.get();
            if(source == nullptr)
            {
                return;
            }
            auto [found, is_new] = meshes_.try_emplace(source.get());
            mesh_entry& entry = found->second;
            entry.is_used = true;
            if(is_new)
            {
                // The job reads the mesh; the continuation, on this thread, holds it until the job ends and lets it
                // go here, whenever the entry goes: a mesh frees GPU buffers when its last holder releases it.
                entry.source = source;
                mesh* built_mesh = source.get();
                entry.job = pool.schedule("Path Tracer Mesh Trees",
                                          [built_mesh, cache_file = pt_get_mesh_cache_file(mesh_handle)]()
                                          {
                                              return std::make_shared<const pt_mesh>(load_or_build_pt_mesh(*built_mesh, cache_file));
                                          })
                                .then(tpp::this_thread::get_id(),
                                      [source](auto built)
                                      {
                                          return built.get();
                                      })
                                .share();
            }
            if(entry.built == nullptr)
            {
                return;
            }
            const math::mat4& world = transform_comp.get_transform_global().get_matrix();
            const auto& pose = model_comp.get_submesh_transforms();
            for(uint32_t submesh = 0; submesh < uint32_t(entry.built->submeshes.size()); ++submesh)
            {
                const mesh::submesh* info = source->get_submesh(submesh, 0);
                if(info == nullptr || entry.built->submeshes[submesh].tree.node_children.empty())
                {
                    continue;
                }
                const material::sptr mat = mdl.find_loaded_render_material(info->data_group_id);
                const uint32_t slot = get_material_slot(mat);
                const uint32_t sides = pt_get_sides(mat);
                const uint32_t flags = pt_get_instance_flags(mat.get());
                pose.for_each_placement(submesh,
                                        world,
                                        [&](const math::mat4& placement)
                                        {
                                            instance item;
                                            item.source = &entry;
                                            item.submesh = submesh;
                                            item.material_slot = slot;
                                            item.sides = sides;
                                            item.flags = flags;
                                            item.world = placement;
                                            item.bounds = math::bbox::mul(info->bbox, placement);
                                            instances_.push_back(item);
                                        });
            }
        });
}

void path_tracer_scene::drop_unused_meshes()
{
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        if(it->second.is_used)
        {
            ++it;
            continue;
        }
        is_geometry_dirty_ = is_geometry_dirty_ || it->second.built != nullptr;
        it = meshes_.erase(it);
    }
}

void path_tracer_scene::upload_geometry()
{
    is_geometry_dirty_ = false;
    // Two passes: the sizes of each region first, then the regions, so each mesh's words land at their final place.
    uint32_t node_count = 0;
    uint32_t block_count = 0;
    uint32_t geometry_count = 0;
    uint32_t triangle_count = 0;
    uint32_t vertex_count = 0;
    for(auto& [key, entry] : meshes_)
    {
        if(entry.built == nullptr)
        {
            continue;
        }
        entry.first_geometry = geometry_count;
        geometry_count += uint32_t(entry.built->submeshes.size());
        triangle_count += uint32_t(entry.built->indices.size() / 3);
        vertex_count += uint32_t(entry.built->vertices.size() / pt_vertex_words);
        for(const pt_submesh& submesh : entry.built->submeshes)
        {
            node_count += uint32_t(submesh.tree.node_children.size() / raytracing::gpu_tree::lanes);
            block_count += uint32_t(submesh.tree.block_triangles.size() / raytracing::gpu_tree::lanes);
        }
    }
    auto& header = geometry_header_;
    header[pt_header::block_triangles] = node_count * raytracing::gpu_tree::lanes;
    header[pt_header::geometry_records] = header[pt_header::block_triangles] + block_count * raytracing::gpu_tree::lanes;
    header[pt_header::indices] = header[pt_header::geometry_records] + geometry_count * pt_geometry_words;
    header[pt_header::vertices] = header[pt_header::indices] + triangle_count * 3;
    header[pt_header::block_corners] = node_count * raytracing::gpu_tree::bounds_rows;

    std::vector<math::vec4> rows(size_t(header[pt_header::block_corners]) + size_t(block_count) * raytracing::gpu_tree::corner_rows);
    std::vector<uint32_t> words(size_t(header[pt_header::vertices]) + size_t(vertex_count) * pt_vertex_words);
    uint32_t node_base = 0;
    uint32_t block_base = 0;
    uint32_t triangle_base = 0;
    uint32_t vertex_base = 0;
    for(auto& [key, entry] : meshes_)
    {
        if(entry.built == nullptr)
        {
            continue;
        }
        const pt_mesh& built = *entry.built;
        for(uint32_t index = 0; index < uint32_t(built.submeshes.size()); ++index)
        {
            const raytracing::gpu_tree& tree = built.submeshes[index].tree;
            uint32_t* record = words.data() + header[pt_header::geometry_records] + (entry.first_geometry + index) * pt_geometry_words;
            record[0] = node_base;
            record[1] = block_base;
            record[2] = vertex_base;
            record[3] = triangle_base + built.submeshes[index].first_triangle;
            std::copy(tree.node_bounds.begin(), tree.node_bounds.end(), rows.begin() + ptrdiff_t(node_base) * raytracing::gpu_tree::bounds_rows);
            std::copy(tree.node_children.begin(), tree.node_children.end(), words.begin() + ptrdiff_t(node_base) * raytracing::gpu_tree::lanes);
            std::copy(tree.block_corners.begin(),
                      tree.block_corners.end(),
                      rows.begin() + header[pt_header::block_corners] + ptrdiff_t(block_base) * raytracing::gpu_tree::corner_rows);
            std::copy(tree.block_triangles.begin(),
                      tree.block_triangles.end(),
                      words.begin() + header[pt_header::block_triangles] + ptrdiff_t(block_base) * raytracing::gpu_tree::lanes);
            node_base += uint32_t(tree.node_children.size() / raytracing::gpu_tree::lanes);
            block_base += uint32_t(tree.block_triangles.size() / raytracing::gpu_tree::lanes);
        }
        std::copy(built.indices.begin(), built.indices.end(), words.begin() + header[pt_header::indices] + ptrdiff_t(triangle_base) * 3);
        std::copy(built.vertices.begin(),
                  built.vertices.end(),
                  words.begin() + header[pt_header::vertices] + ptrdiff_t(vertex_base) * pt_vertex_words);
        triangle_base += uint32_t(built.indices.size() / 3);
        vertex_base += uint32_t(built.vertices.size() / pt_vertex_words);
    }
    gpu_resource::destroy_handle(geometry_rows_);
    gpu_resource::destroy_handle(geometry_words_);
    geometry_rows_ = pt_create_row_buffer(std::move(rows));
    geometry_words_ = pt_create_word_buffer(std::move(words));
    // The instances' geometry indices and the header moved with the records: the instance buffers go up again.
    is_instance_upload_due_ = true;
    ++revision_;
}

void path_tracer_scene::upload_instances()
{
    std::size_t hash = instances_.size();
    for(const instance& item : instances_)
    {
        utils::hash_combine(hash, item.source->first_geometry + item.submesh);
        utils::hash_combine(hash, item.material_slot);
        utils::hash_combine(hash, item.sides);
        utils::hash_combine(hash, item.flags);
        for(int column = 0; column < 4; ++column)
        {
            for(int row = 0; row < 4; ++row)
            {
                utils::hash_combine(hash, item.world[column][row]);
            }
        }
    }
    if(hash == instance_hash_ && !is_instance_upload_due_)
    {
        return;
    }
    instance_hash_ = hash;
    is_instance_upload_due_ = false;

    std::vector<math::bbox> bounds;
    bounds.reserve(instances_.size());
    for(const instance& item : instances_)
    {
        bounds.push_back(item.bounds);
    }
    raytracing::gpu_tree tree = raytracing::build_gpu_box_tree(bounds);

    std::array<uint32_t, pt_header::words> header = geometry_header_;
    header[pt_header::tlas_children] = pt_header::words;
    header[pt_header::instance_records] = header[pt_header::tlas_children] + uint32_t(tree.node_children.size());
    header[pt_header::instance_rows] = uint32_t(tree.node_bounds.size());
    header[pt_header::instance_count] = uint32_t(instances_.size());

    std::vector<uint32_t> words(header.begin(), header.end());
    words.insert(words.end(), tree.node_children.begin(), tree.node_children.end());
    std::vector<math::vec4> rows = std::move(tree.node_bounds);
    words.reserve(words.size() + instances_.size() * pt_instance_words);
    rows.reserve(rows.size() + instances_.size() * pt_instance_rows);
    for(const instance& item : instances_)
    {
        const std::array<uint32_t, pt_instance_words> record = {item.source->first_geometry + item.submesh,
                                                                item.material_slot,
                                                                item.sides,
                                                                item.flags};
        words.insert(words.end(), record.begin(), record.end());
        pt_append_rows(rows, item.world);
        pt_append_rows(rows, math::mat4(glm::inverse(glm::dmat4(item.world))));
    }
    gpu_resource::destroy_handle(instance_rows_);
    gpu_resource::destroy_handle(instance_words_);
    instance_rows_ = pt_create_row_buffer(std::move(rows));
    instance_words_ = pt_create_word_buffer(std::move(words));
    ++revision_;
}

} // namespace unravel
