#include "foliage_renderer.h"

#include <engine/foliage/foliage_gpu_store.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <graphics/graphics.h>
#include <graphics/texture.h>

#include <logging/logging.h>

#include <algorithm>
#include <cstring>

namespace unravel
{

void foliage_draw_uniforms::create()
{
    if(u_foliage_params)
    {
        return;
    }
    uniforms_cache cache;
    cache.cache_uniform(nullptr, u_foliage_params, "u_foliage_params", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_foliage_world, "u_foliage_world", bgfx::UniformType::Mat4);
    cache.cache_uniform(nullptr, u_foliage_node, "u_foliage_node", bgfx::UniformType::Mat4);
    // The texture storage's sampler (shader_buffer); a storage buffer needs none, and the name costs nothing there.
    cache.cache_uniform(nullptr, s_foliage_instances, "s_foliage_instances", bgfx::UniformType::Sampler);
}

void foliage_draw_uniforms::submit(uint32_t instance_base, const math::mat4& world, const math::mat4& node) const
{
    gfx::set_uniform(u_foliage_params, math::vec4(float(instance_base), 0.0f, 0.0f, 0.0f));
    gfx::set_uniform(u_foliage_world, world);
    gfx::set_uniform(u_foliage_node, node);
}

void foliage_impostor_resources::create()
{
    if(u_impostor_params)
    {
        return;
    }
    uniforms_cache cache;
    cache.cache_uniform(nullptr, u_impostor_params, "u_impostor_params", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_impostor_center, "u_impostor_center", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, s_impostor_color, "s_impostor_color", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_impostor_normal, "s_impostor_normal", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_impostor_subsurface, "s_impostor_subsurface", bgfx::UniformType::Sampler);
    // The quad's corners in [-1, 1] (vs_foliage_impostor.eshader faces it toward the eye).
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    const float corners[4][3] = {{-1.0f, -1.0f, 0.0f}, {1.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {-1.0f, 1.0f, 0.0f}};
    const uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
    quad_vertices = std::make_shared<gfx::vertex_buffer>(bgfx::copy(corners, sizeof(corners)), layout);
    quad_indices = std::make_shared<gfx::index_buffer>(bgfx::copy(indices, sizeof(indices)));
}

void foliage_impostor_resources::bind(const foliage_type_draw& type) const
{
    const auto& bounds = type.mesh_ptr->get_bounds();
    const auto layout = get_foliage_impostor_layout(*type.type);
    gfx::set_uniform(u_impostor_params,
                     math::vec4(float(layout.frames), layout.upper_half ? 1.0f : 0.0f, math::length(bounds.get_extents()), 0.0f));
    gfx::set_uniform(u_impostor_center, math::vec4(bounds.get_center(), 0.0f));
    gfx::set_texture(s_impostor_color, 0, type.impostor_color);
    gfx::set_texture(s_impostor_normal, 1, type.impostor_normal);
    gfx::set_texture(s_impostor_subsurface, 2, type.impostor_subsurface);
    bgfx::setVertexBuffer(0, quad_vertices->native_handle());
    bgfx::setIndexBuffer(quad_indices->native_handle());
}

void for_each_foliage_submesh(const foliage_type_draw& type,
                              uint32_t lod,
                              const std::function<void(const material&, const void* submesh, uint32_t submesh_index, const math::mat4& node)>& draw)
{
    if(!type.mesh_ptr)
    {
        return;
    }
    const auto& mesh_ref = *type.mesh_ptr;
    const math::mat4 identity(1.0f);
    for(uint32_t slot = 0; slot < uint32_t(type.materials.size()); ++slot)
    {
        const auto& mat = type.materials[slot];
        if(!mat)
        {
            continue;
        }
        for(const size_t index : mesh_ref.get_non_skinned_submeshes_indices(slot, lod))
        {
            const auto* submesh = mesh_ref.get_submesh(uint32_t(index), lod);
            if(submesh == nullptr)
            {
                continue;
            }
            const math::mat4* node = &identity;
            if(type.node_transforms != nullptr && lod < type.node_transforms->size() && index < (*type.node_transforms)[lod].size())
            {
                node = &(*type.node_transforms)[lod][index];
            }
            draw(*mat, submesh, uint32_t(index), *node);
        }
    }
}

namespace
{
/// Says once that a frame's instance buffers held no room for all of a selection's plants.
void report_dropped_foliage(uint32_t wanted, uint32_t room)
{
    static bool is_reported = false;
    if(!is_reported)
    {
        is_reported = true;
        APPLOG_WARNING("A frame had room for {} of {} plants: the rest were left out. Lower the Foliage components' "
                       "Density Scale or Distance Scale, or raise the frame's transient memory.",
                       room,
                       wanted);
    }
}
} // namespace

auto alloc_foliage_instances(const foliage_selection& selection, bgfx::InstanceDataBuffer& instances) -> uint32_t
{
    instances = {};
    const auto wanted = uint32_t(selection.records.size());
    if(wanted == 0)
    {
        return 0;
    }
    const uint16_t stride = uint16_t(sizeof(foliage_gpu_record));
    const uint32_t room = std::min(bgfx::getAvailInstanceDataBuffer(wanted, stride), wanted);
    if(room < wanted)
    {
        report_dropped_foliage(wanted, room);
    }
    if(room == 0)
    {
        return 0;
    }
    bgfx::allocInstanceDataBuffer(&instances, room, stride);
    if(instances.data == nullptr || instances.num == 0)
    {
        instances = {};
        return 0;
    }
    const uint32_t copied = std::min(room, instances.num);
    std::memcpy(instances.data, selection.records.data(), size_t(copied) * sizeof(foliage_gpu_record));
    return copied;
}

auto submit_foliage_buckets(const foliage_view_draw& draw,
                            const foliage_draw_uniforms& uniforms,
                            const bgfx::InstanceDataBuffer& instances,
                            int face,
                            const foliage_bucket_submit& how,
                            uint32_t* draw_count) -> uint32_t
{
    if(draw.gpu == nullptr || !draw.gpu->is_ready() || instances.data == nullptr)
    {
        return 0;
    }
    uint32_t drawn = 0;
    const uint32_t base = draw.gpu->get_instance_base();
    for(const auto& bucket : draw.selection.buckets)
    {
        // A frame with too little room holds a prefix of the records: buckets past it are cut to it.
        if((face >= 0 && bucket.face != uint8_t(face)) || bucket.type >= draw.types.size() || bucket.first >= instances.num)
        {
            continue;
        }
        const uint32_t count = std::min(bucket.count, instances.num - bucket.first);
        const auto& type = draw.types[bucket.type];
        if(!type.mesh_ptr)
        {
            continue;
        }
        if(bucket.lod == type.impostor_lod)
        {
            if(how.impostor == nullptr || !how.submit_impostor)
            {
                continue;
            }
            // The impostor is the plant's whole mesh: no submesh node.
            uniforms.submit(base, draw.world, math::mat4(1.0f));
            draw.gpu->get_buffer().bind(FOLIAGE_STORE_STAGE);
            how.impostor->bind(type);
            bgfx::setInstanceDataBuffer(&instances, bucket.first, count);
            if(how.submit_impostor(type, nullptr))
            {
                drawn += count;
                if(draw_count != nullptr)
                {
                    ++(*draw_count);
                }
            }
            else
            {
                bgfx::discard();
            }
            continue;
        }
        auto& mesh_ref = *type.mesh_ptr;
        for_each_foliage_submesh(type,
                                 bucket.lod,
                                 [&](const material& mat, const void* submesh, uint32_t /*submesh_index*/, const math::mat4& node)
                                 {
                                     uniforms.submit(base, draw.world, node);
                                     draw.gpu->get_buffer().bind(FOLIAGE_STORE_STAGE);
                                     mesh_ref.bind_render_buffers_for_submesh(static_cast<const mesh::submesh*>(submesh), bucket.lod);
                                     bgfx::setInstanceDataBuffer(&instances, bucket.first, count);
                                     if(how.submit(mat, nullptr))
                                     {
                                         drawn += count;
                                         if(draw_count != nullptr)
                                         {
                                             ++(*draw_count);
                                         }
                                     }
                                     else
                                     {
                                         bgfx::discard();
                                     }
                                 });
    }
    return drawn;
}

void make_foliage_gpu_draws(foliage_view_draw& draw)
{
    auto& cull = draw.gpu_cull;
    cull.draws.clear();
    cull.table.clear();
    const auto type_count = uint32_t(draw.types.size());
    for(uint32_t key = 0; key < uint32_t(cull.plan.runs.size()) && type_count > 0; ++key)
    {
        const auto run = cull.plan.get_run(key);
        const auto parts = split_foliage_run_key(key, type_count);
        const auto& type = draw.types[parts.type];
        if(run.size == 0 || !type.mesh_ptr)
        {
            continue;
        }
        foliage_gpu_draw entry;
        entry.type = uint16_t(parts.type);
        entry.lod = uint8_t(parts.lod);
        entry.face = uint8_t(parts.face);
        entry.run = run;
        if(entry.lod == type.impostor_lod)
        {
            // The impostor quad: two triangles of a static index buffer of its own.
            constexpr uint32_t quad_indices = 6;
            cull.draws.push_back(entry);
            cull.table.push_back({key, quad_indices, 0u, 0u});
            continue;
        }
        for_each_foliage_submesh(type,
                                 entry.lod,
                                 [&](const material& mat, const void* submesh, uint32_t /*submesh_index*/, const math::mat4& node)
                                 {
                                     const auto* part = static_cast<const mesh::submesh*>(submesh);
                                     // A surface of the translucency pass is not drawn as a plant.
                                     const bool is_drawn = is_material_drawn_in(mat, model_material_pass::deferred, nullptr);
                                     if(!is_drawn || part->face_start < 0 || part->face_count == 0)
                                     {
                                         return;
                                     }
                                     auto submesh_draw = entry;
                                     submesh_draw.submesh = submesh;
                                     submesh_draw.mat = &mat;
                                     submesh_draw.node = node;
                                     cull.draws.push_back(submesh_draw);
                                     cull.table.push_back({key, part->face_count * 3u, uint32_t(part->face_start) * 3u, 0u});
                                 });
    }
}

void submit_foliage_draw(bgfx::ViewId view, bgfx::ProgramHandle program, const foliage_indirect_call* call)
{
    if(call == nullptr)
    {
        bgfx::submit(view, program, 0, BGFX_DISCARD_ALL);
        return;
    }
    gfx::submit_indirect(view, program, call->args, call->draw, 1, 0, BGFX_DISCARD_ALL);
}

auto submit_foliage_gpu_draws(const foliage_view_draw& draw, const foliage_draw_uniforms& uniforms, int face, const foliage_bucket_submit& how)
    -> uint32_t
{
    const auto* buffers = draw.gpu_cull.buffers;
    if(draw.gpu == nullptr || !draw.gpu->is_ready() || buffers == nullptr)
    {
        return 0;
    }
    uint32_t submitted = 0;
    const uint32_t base = draw.gpu->get_instance_base();
    const auto& draws = draw.gpu_cull.draws;
    for(uint32_t index = 0; index < uint32_t(draws.size()); ++index)
    {
        const auto& entry = draws[index];
        if((face >= 0 && entry.face != uint8_t(face)) || entry.type >= draw.types.size())
        {
            continue;
        }
        const auto& type = draw.types[entry.type];
        const bool is_impostor = entry.submesh == nullptr;
        if(!type.mesh_ptr || (is_impostor && (how.impostor == nullptr || !how.submit_impostor)) || (!is_impostor && entry.mat == nullptr))
        {
            continue;
        }
        foliage_indirect_call call;
        call.records = buffers->records;
        call.args = buffers->args;
        call.run = entry.run;
        call.draw = index;
        uniforms.submit(base, draw.world, entry.node);
        draw.gpu->get_buffer().bind(FOLIAGE_STORE_STAGE);
        if(is_impostor)
        {
            how.impostor->bind(type);
        }
        else
        {
            type.mesh_ptr->bind_render_buffers_for_submesh(static_cast<const mesh::submesh*>(entry.submesh), entry.lod);
        }
        bgfx::setInstanceDataBuffer(call.records, call.run.first, call.run.size);
        const bool is_submitted = is_impostor ? how.submit_impostor(type, &call) : how.submit(*entry.mat, &call);
        if(is_submitted)
        {
            ++submitted;
        }
        else
        {
            bgfx::discard();
        }
    }
    return submitted;
}

auto get_foliage_world_bounds(const foliage_select_input& input) -> math::bbox
{
    math::bbox bounds;
    if(input.store == nullptr || input.cells == nullptr || input.cells->size() != input.store->get_cells().size())
    {
        return bounds;
    }
    const auto& cells = input.store->get_cells();
    for(size_t c = 0; c < cells.size(); ++c)
    {
        const auto& cell = cells[c];
        if(cell.instances.empty())
        {
            continue;
        }
        float reach = 0.0f;
        for(const auto& entry : (*input.cells)[c].types)
        {
            if(entry.type < input.types.size())
            {
                const auto& type = input.types[entry.type];
                reach = std::max(reach, (type.radius + math::length(type.center)) * entry.max_scale);
            }
        }
        const math::vec3 low = cell.box_min - math::vec3(reach);
        const math::vec3 high = cell.box_min + cell.box_size + math::vec3(reach);
        for(int corner = 0; corner < 8; ++corner)
        {
            const math::vec3 local((corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y, (corner & 4) ? high.z : low.z);
            bounds.add_point(math::vec3(input.world * math::vec4(local, 1.0f)));
        }
    }
    return bounds;
}

} // namespace unravel
