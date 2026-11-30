#include "pipeline_internal.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/rendering/material_graph/graph_material.h>

#include <hpp/optional.hpp>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace rendering
{

namespace
{
/// Metres the camera moves before a foliage caster's key changes: the levels and fade-outs its shadow draws follow the
/// camera, and a step this small changes none of them visibly.
constexpr float FOLIAGE_SHADOW_CAMERA_STEP = 2.0f;

/// The larger focal scale of @p cam's projection: what turns a sphere's radius and distance into its screen size.
auto get_foliage_focal(const camera& cam) -> float
{
    const auto& projection = cam.get_projection().get_matrix();
    return std::max(std::abs(projection[0][0]), std::abs(projection[1][1]));
}

/// The render state an impostor quad draws with in a view whose surfaces draw with @p state: both its faces.
auto get_foliage_impostor_state(uint64_t state) -> uint64_t
{
    return state & ~BGFX_STATE_CULL_MASK;
}

/// The list entry @p index of @p draws, made when the list is that short.
auto acquire_foliage_draw(std::vector<std::unique_ptr<foliage_view_draw>>& draws, size_t index) -> foliage_view_draw&
{
    while(draws.size() <= index)
    {
        draws.push_back(std::make_unique<foliage_view_draw>());
    }
    return *draws[index];
}

/// What a component's shadow draws, as a key: its cells, place, overlay and settings, its types, meshes and materials,
/// where the camera stands to a step, and what sizes the plants on screen (the camera's focal scale) and how much
/// coarser a shadow draws them (the shadow LOD bias).
auto make_foliage_shadow_key(const foliage_component& component,
                             const foliage_view_draw& draw,
                             const math::vec3& camera,
                             float focal,
                             uint8_t lod_bias) -> uint64_t
{
    uint64_t key = 0x9e3779b97f4a7c15ull;
    for(const auto& info : draw.gpu->get_cell_infos())
    {
        key = foliage_mix_key(key, &info.hash, sizeof(info.hash));
    }
    key = foliage_mix_key(key, math::value_ptr(draw.world), sizeof(float) * 16);
    // The scales the draw thins and reaches by: the component's times the project's.
    const float settings[2] = {draw.input.density, draw.input.distance_scale};
    key = foliage_mix_key(key, settings, sizeof(settings));
    const uint64_t overlay = component.get_overlay_revision();
    key = foliage_mix_key(key, &overlay, sizeof(overlay));
    for(size_t t = 0; t < draw.types.size(); ++t)
    {
        const auto& type = draw.types[t];
        const auto& select = draw.input.types[t];
        const void* pointers[2] = {type.type.get(), type.mesh_ptr.get()};
        key = foliage_mix_key(key, pointers, sizeof(pointers));
        for(const auto& mat : type.materials)
        {
            const void* pointer = mat.get();
            key = foliage_mix_key(key, &pointer, sizeof(pointer));
        }
        if(!select.lods.screen_sizes.empty())
        {
            key = foliage_mix_key(key, select.lods.screen_sizes.data(), select.lods.screen_sizes.size() * sizeof(float));
        }
        const float type_settings[5] = {select.lods.cull_screen_size, select.lods.fade_width, select.max_distance, select.shadow_distance,
                                        select.casts_shadows ? 1.0f : 0.0f};
        key = foliage_mix_key(key, type_settings, sizeof(type_settings));
    }
    const float step[3] = {std::floor(camera.x / FOLIAGE_SHADOW_CAMERA_STEP),
                           std::floor(camera.y / FOLIAGE_SHADOW_CAMERA_STEP),
                           std::floor(camera.z / FOLIAGE_SHADOW_CAMERA_STEP)};
    key = foliage_mix_key(key, step, sizeof(step));
    key = foliage_mix_key(key, &focal, sizeof(focal));
    return foliage_mix_key(key, &lod_bias, sizeof(lod_bias));
}

/// The shadow LOD bias a foliage shadow draws with: levels coarser than the camera's, as models' shadows do.
auto get_foliage_shadow_lod_bias() -> uint8_t
{
    return uint8_t(std::clamp(pipeline::get_shadow_lod_bias(), 0.0f, 7.0f));
}
} // namespace

auto deferred::foliage_shadow_caster::bind_shadow_geometry() const -> bool
{
    // The caster draws through submit_own_shadow.
    return false;
}

auto deferred::foliage_shadow_caster::get_shadow_material() const -> const material&
{
    return *shadow_material;
}

auto deferred::foliage_shadow_caster::get_shadow_key() const -> uint64_t
{
    return key;
}

auto deferred::foliage_shadow_caster::draws_own_shadow() const -> bool
{
    return true;
}

auto deferred::foliage_shadow_caster::submit_own_shadow(const shadow_own_draw& own) const -> bool
{
    if(draw == nullptr || draw->gpu == nullptr)
    {
        return false;
    }
    // Every face of a light at once, at the first of its faces that draws this frame.
    const uint32_t frame = gfx::get_render_frame();
    if(selected_light != own.light || selected_frame != frame)
    {
        selected_light = own.light;
        selected_frame = frame;
        select_light(own);
    }
    return draw->gpu_cull.is_used ? submit_gpu_face(own) : submit_cpu_face(own);
}

void deferred::foliage_shadow_caster::select_light(const shadow_own_draw& own) const
{
    const foliage_shadow_faces faces{own.faces, own.face_count, own.nested, get_foliage_shadow_lod_bias()};
    auto& cull = draw->gpu_cull;
    cull.is_used = false;
    cull.buffers = nullptr;
    if(owner->uses_gpu_foliage_cull(*draw) && faces.count <= FOLIAGE_CULL_MAX_FACES)
    {
        APP_SCOPE_PERF("Rendering/Foliage/Shadow Plan");
        plan_foliage_gpu_shadow_cull(draw->input, camera, faces, cull.plan);
        make_foliage_gpu_draws(*draw);
        // Into this face's view, before its draws: the light's other faces draw in views after it.
        cull.buffers = owner->foliage_culler_.dispatch(own.view, *draw, cull.plan, cull.table, {camera, faces, true, false});
        // Kernels that could not run leave the light to the CPU.
        cull.is_used = cull.buffers != nullptr || cull.draws.empty();
    }
    if(!cull.is_used)
    {
        APP_SCOPE_PERF("Rendering/Foliage/Shadow Select");
        select_foliage_shadows(draw->input, camera, faces, draw->selection, true);
        copied_records = alloc_foliage_instances(draw->selection, instances);
    }
}

auto deferred::foliage_shadow_caster::submit_gpu_face(const shadow_own_draw& own) const -> bool
{
    if(draw->gpu_cull.buffers == nullptr)
    {
        // The light casts no plant.
        return true;
    }
    bool is_complete = true;
    const auto how = make_shadow_submit(own, is_complete);
    owner->stats_.foliage_draws += submit_foliage_gpu_draws(*draw, owner->foliage_uniforms_, own.face, how);
    return is_complete;
}

auto deferred::foliage_shadow_caster::submit_cpu_face(const shadow_own_draw& own) const -> bool
{
    if(draw->selection.records.empty())
    {
        return true;
    }
    if(copied_records == 0)
    {
        // The frame's transient memory is full: the map draws again next frame.
        return false;
    }
    // A frame with room for part of the plants draws that part, and the map draws again next frame: the records go
    // face by face, so whole cascades of the part left out would otherwise stay empty in the cached map.
    bool is_complete = copied_records == draw->selection.records.size();
    uint32_t draws = 0;
    const auto how = make_shadow_submit(own, is_complete);
    owner->stats_.drawn_submeshes_for_shadows += submit_foliage_buckets(*draw, owner->foliage_uniforms_, instances, own.face, how, &draws);
    owner->stats_.foliage_draws += draws;
    return is_complete;
}

auto deferred::foliage_shadow_caster::make_shadow_submit(const shadow_own_draw& own, bool& is_complete) const -> foliage_bucket_submit
{
    const shadow_own_draw* target = &own;
    bool* complete = &is_complete;
    foliage_bucket_submit how;
    how.submit = [target, complete](const material& mat, const foliage_indirect_call* call)
    {
        // As the G-buffer: a surface of the translucency pass is not drawn as a plant, so it casts none.
        if(!is_material_drawn_in(mat, model_material_pass::deferred, nullptr))
        {
            return false;
        }
        auto* program = target->begin_program(mat, "foliage");
        if(program == nullptr)
        {
            *complete = false;
            return false;
        }
        bgfx::setStencil(target->stencil);
        bgfx::setState(target->state);
        submit_foliage_draw(target->view, program->native_handle(), call);
        program->end();
        return true;
    };
    how.impostor = &owner->foliage_impostor_;
    how.submit_impostor = [owner = owner, target, complete](const foliage_type_draw& /*type*/, const foliage_indirect_call* call)
    {
        auto& program = owner->foliage_impostor_shadow_programs_[target->linear ? 1 : 0][target->vsm ? 1 : 0];
        if(!program || !program->begin())
        {
            *complete = false;
            return false;
        }
        bgfx::setStencil(target->stencil);
        bgfx::setState(get_foliage_impostor_state(target->state));
        submit_foliage_draw(target->view, program->native_handle(), call);
        program->end();
        return true;
    };
    return how;
}

auto deferred::prepare_foliage_draw(entt::registry& registry,
                                    entt::entity entity,
                                    foliage_draw_source source,
                                    const math::vec3& eye,
                                    foliage_view_draw& draw) -> bool
{
    const auto& component = registry.get<foliage_component>(entity);
    auto& system = engine::context().get_cached<foliage_system>();
    // One view's draws and its shadows share the Around Camera ring of this pipeline's camera.
    return system.prepare(component, source, this, eye, draw.world, draw.input, draw.types, draw.gpu) && draw.gpu != nullptr &&
           draw.gpu->is_ready();
}

auto deferred::get_foliage_sources(const run_context& run) -> hpp::span<const foliage_draw_source>
{
    static constexpr foliage_draw_source all[] = {foliage_draw_source::store, foliage_draw_source::around_camera};
    return hpp::span<const foliage_draw_source>(all, run.is_camera_run() ? 2 : 1);
}

void deferred::select_foliage_draw(foliage_view_draw& draw, const foliage_select_view& select_view)
{
    draw.gpu_cull.buffers = nullptr;
    draw.gpu_cull.is_used = uses_gpu_foliage_cull(draw);
    if(draw.gpu_cull.is_used)
    {
        draw.selection.clear();
        plan_foliage_gpu_cull(draw.input, select_view, draw.gpu_cull.plan);
        make_foliage_gpu_draws(draw);
        stats_.visible_foliage_cells += draw.gpu_cull.plan.visible_cells;
        if(!draw.gpu_cull.draws.empty())
        {
            ++foliage_draw_count_;
        }
        return;
    }
    select_foliage(draw.input, select_view, draw.selection, true);
    stats_.visible_foliage_cells += draw.selection.visible_cells;
    if(!draw.selection.records.empty())
    {
        ++foliage_draw_count_;
    }
}

void deferred::collect_foliage(const run_context& run)
{
    foliage_draw_count_ = 0;
    // What no view drew for a while goes, also once no Foliage component is left to draw.
    engine::context().get_cached<foliage_system>().release_idle();
    auto& registry = *run.scn.registry;
    auto view = registry.view<foliage_component, active_component>();
    if(view.begin() == view.end())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Select");
    foliage_select_view select_view;
    select_view.eye = run.cam.get_position();
    select_view.focal = get_foliage_focal(run.cam);
    select_view.frustum = &run.cam.get_frustum();
    for(const auto entity : view)
    {
        if(!pipeline::is_on_rendered_layer(registry, entity, run.render_mask))
        {
            continue;
        }
        for(const auto source : get_foliage_sources(run))
        {
            auto& draw = acquire_foliage_draw(foliage_draws_, foliage_draw_count_);
            if(prepare_foliage_draw(registry, entity, source, select_view.eye, draw))
            {
                select_foliage_draw(draw, select_view);
            }
        }
    }
}

void deferred::submit_foliage(gfx::render_pass& pass, const camera& camera)
{
    if(foliage_draw_count_ == 0)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Submit");
    geom_program& program = geom_program_foliage_;
    if(!program.program)
    {
        return;
    }
    program.program->begin();
    gfx::set_uniform(program.u_camera_wpos, camera.get_position());
    gfx::set_uniform(program.u_camera_clip_planes, pipeline::get_material_clip_planes(camera));
    foliage_bucket_submit how;
    how.submit = [&](const material& mat, const foliage_indirect_call* call)
    {
        // Surfaces of the translucency pass are not drawn as plants.
        if(!is_material_drawn_in(mat, model_material_pass::deferred, nullptr))
        {
            return false;
        }
        const auto handle = submit_geometry_material(program, mat);
        submit_foliage_draw(pass.id, handle, call);
        return true;
    };
    how.impostor = &foliage_impostor_;
    how.submit_impostor = [&](const foliage_type_draw& type, const foliage_indirect_call* call)
    {
        return submit_foliage_impostor(pass, type, call);
    };
    const bool counts_drawn = are_foliage_gpu_counts_requested() && foliage_gpu_counts_->pending == 0;
    bool is_any_on_gpu = false;
    for(size_t index = 0; index < foliage_draw_count_; ++index)
    {
        auto& draw = *foliage_draws_[index];
        if(draw.gpu_cull.is_used)
        {
            // The cull runs in this pass's view, before its draws.
            const foliage_shadow_faces faces{&camera.get_frustum(), 1, false, 0};
            const foliage_select_view eye{camera.get_position(), get_foliage_focal(camera), nullptr};
            draw.gpu_cull.buffers = foliage_culler_.dispatch(pass.id, draw, draw.gpu_cull.plan, draw.gpu_cull.table, {eye, faces, false, counts_drawn});
            if(draw.gpu_cull.buffers != nullptr)
            {
                is_any_on_gpu = true;
                stats_.foliage_draws += submit_foliage_gpu_draws(draw, foliage_uniforms_, -1, how);
                continue;
            }
            // Kernels that could not run this frame leave the view to the CPU.
            draw.gpu_cull.is_used = false;
            const foliage_select_view select_view{camera.get_position(), get_foliage_focal(camera), &camera.get_frustum()};
            select_foliage(draw.input, select_view, draw.selection, true);
        }
        submit_cpu_foliage(draw, how);
    }
    if(is_any_on_gpu)
    {
        // The plants the GPU drew come back a few frames later, and only while the statistics are shown.
        stats_.drawn_foliage_instances += foliage_gpu_counts_->last;
        if(counts_drawn)
        {
            read_back_gpu_foliage_counts();
        }
    }
    program.program->end();
}

void deferred::submit_cpu_foliage(const foliage_view_draw& draw, const foliage_bucket_submit& how)
{
    bgfx::InstanceDataBuffer instances;
    if(alloc_foliage_instances(draw.selection, instances) == 0)
    {
        return;
    }
    uint32_t draws = 0;
    stats_.drawn_foliage_instances += submit_foliage_buckets(draw, foliage_uniforms_, instances, -1, how, &draws);
    stats_.foliage_draws += draws;
}

void deferred::read_back_gpu_foliage_counts()
{
    auto& sample = *foliage_gpu_counts_;
    sample.total = 0;
    sample.pending = 0;
    hpp::optional<gfx::render_pass> read_pass;
    for(size_t index = 0; index < foliage_draw_count_; ++index)
    {
        const auto& cull = foliage_draws_[index]->gpu_cull;
        if(!cull.is_used || cull.buffers == nullptr)
        {
            continue;
        }
        if(!read_pass)
        {
            // A view after the G-buffer's, where the counts are final.
            read_pass.emplace("Foliage/Cull Readback");
        }
        const bool is_read = foliage_gpu_culler::read_drawn(read_pass->id,
                                                            *cull.buffers,
                                                            [counts = foliage_gpu_counts_](uint32_t drawn)
                                                            {
                                                                counts->total += drawn;
                                                                if(counts->pending > 0 && --counts->pending == 0)
                                                                {
                                                                    counts->last = counts->total;
                                                                }
                                                            });
        if(is_read)
        {
            ++sample.pending;
        }
    }
}

auto deferred::uses_gpu_foliage_cull(const foliage_view_draw& draw) const -> bool
{
    return foliage_culler_.can_cull() && can_cull_foliage_on_gpu(draw.input);
}

auto deferred::submit_foliage_impostor(gfx::render_pass& pass, const foliage_type_draw& type, const foliage_indirect_call* call) -> bool
{
    if(!foliage_impostor_program_ || !foliage_impostor_program_->begin())
    {
        return false;
    }
    // The surfaces' own G-buffer state, both faces: the quad turns toward the eye.
    const auto& surface = type.materials.empty() || !type.materials.front() ? model::default_material().get() : type.materials.front();
    const uint64_t state = surface ? surface->get_render_states(true, true, true) : BGFX_STATE_DEFAULT;
    bgfx::setState(get_foliage_impostor_state(state));
    submit_foliage_draw(pass.id, foliage_impostor_program_->native_handle(), call);
    foliage_impostor_program_->end();
    return true;
}

void deferred::gather_foliage_shadow_casters(const run_context& run)
{
    for(size_t i = 0; i < foliage_shadow_caster_count_; ++i)
    {
        auto& caster = *foliage_shadow_casters_[i];
        caster.shadow_material.reset();
        caster.draw = nullptr;
        caster.selected_light = nullptr;
    }
    foliage_shadow_caster_count_ = 0;
    auto& registry = *run.scn.registry;
    if(!run.runs_shadow_step())
    {
        return;
    }
    auto view = registry.view<foliage_component, active_component>();
    if(view.begin() == view.end())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Shadow Casters");
    const math::vec3 camera_position = run.cam.get_position();
    const float focal = get_foliage_focal(run.cam);
    for(const auto entity : view)
    {
        const auto& component = view.get<foliage_component>(entity);
        if(!component.casts_shadows || !pipeline::is_on_rendered_layer(registry, entity, run.render_mask))
        {
            continue;
        }
        for(const auto source : get_foliage_sources(run))
        {
            auto& draw = acquire_foliage_draw(foliage_shadow_draws_, foliage_shadow_caster_count_);
            if(prepare_foliage_draw(registry, entity, source, camera_position, draw))
            {
                add_foliage_shadow_caster(component, draw, camera_position, focal);
            }
        }
    }
}

void deferred::add_foliage_shadow_caster(const foliage_component& component, foliage_view_draw& draw, const math::vec3& camera_position, float focal)
{
    std::shared_ptr<material> shadow_material;
    bool casts = false;
    for(size_t t = 0; t < draw.types.size(); ++t)
    {
        casts = casts || (draw.input.types[t].is_drawn && draw.input.types[t].casts_shadows);
        for(const auto& mat : draw.types[t].materials)
        {
            if(!shadow_material && mat)
            {
                shadow_material = mat;
            }
        }
    }
    if(!casts || !shadow_material)
    {
        return;
    }
    const math::bbox bounds = get_foliage_world_bounds(draw.input);
    if(!bounds.is_populated())
    {
        return;
    }
    if(foliage_shadow_caster_count_ == foliage_shadow_casters_.size())
    {
        foliage_shadow_casters_.push_back(std::make_unique<foliage_shadow_caster>());
    }
    auto& caster = *foliage_shadow_casters_[foliage_shadow_caster_count_++];
    caster.owner = this;
    caster.draw = &draw;
    caster.camera.eye = camera_position;
    caster.camera.focal = focal;
    caster.camera.frustum = nullptr;
    caster.shadow_material = shadow_material;
    caster.key = make_foliage_shadow_key(component, draw, camera_position, focal, get_foliage_shadow_lod_bias());
    caster.selected_light = nullptr;
    shadow::shadow_visibility_data entry;
    entry.world_bounds = bounds;
    entry.geometry = &caster;
    instance_source_casters_.push_back(entry);
}

} // namespace rendering
} // namespace unravel
