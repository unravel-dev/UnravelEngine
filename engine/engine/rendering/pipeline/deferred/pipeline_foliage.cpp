#include "pipeline_internal.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_query.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/rendering/material_graph/graph_material.h>

#include <hpp/optional.hpp>
#include <math/matrix_scale.hpp>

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

/// The point foliage shadows measure their plants' distances from: the centre of the FOLIAGE_SHADOW_CAMERA_STEP cell
/// the camera @p camera is in, the cell a caster's key holds. A cached shadow and one drawn this frame then split, fade
/// and sway their plants alike.
auto get_foliage_shadow_eye(const math::vec3& camera) -> math::vec3
{
    return (math::floor(camera / FOLIAGE_SHADOW_CAMERA_STEP) + 0.5f) * FOLIAGE_SHADOW_CAMERA_STEP;
}

/// The larger focal scale of @p cam's projection: what turns a sphere's radius and distance into its screen size.
auto get_foliage_focal(const camera& cam) -> float
{
    return get_foliage_projection_focal(cam.get_projection().get_matrix());
}

/// What @p culling_cam picks plants with: its eye and focal scale, and @p frustum where the picking also culls.
auto make_foliage_select_view(const camera& culling_cam, const math::frustum* frustum) -> foliage_select_view
{
    return {culling_cam.get_position(), get_foliage_focal(culling_cam), frustum};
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
    // The scales the draw thins and reaches by: the component's times the project's; and how far from the camera the
    // plants move in their shadows (the still band leaves those to the moving one).
    const float settings[3] = {draw.input.density, draw.input.distance_scale, draw.wind.shadow_distance};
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
        // Not the sway margin: still plants cast the same shadow whatever margin chose them (a wider one only tests more
        // of them), and the swaying band's key holds what moves it (make_foliage_swaying_key). The offset's margin
        // reaches plants into a face, and the type's wind distance and how it moves in its shadows decide the plants the
        // still band leaves to the swaying one.
        const float type_settings[10] = {select.lods.cull_screen_size,
                                         select.lods.fade_width,
                                         select.max_distance,
                                         select.shadow_distance,
                                         select.casts_shadows ? 1.0f : 0.0f,
                                         select.lods.thinning_screen_size,
                                         select.lods.thinning_keep,
                                         select.offset_margin,
                                         type.wind.z,
                                         type.wind.w};
        key = foliage_mix_key(key, type_settings, sizeof(type_settings));
    }
    const float step[3] = {std::floor(camera.x / FOLIAGE_SHADOW_CAMERA_STEP),
                           std::floor(camera.y / FOLIAGE_SHADOW_CAMERA_STEP),
                           std::floor(camera.z / FOLIAGE_SHADOW_CAMERA_STEP)};
    key = foliage_mix_key(key, step, sizeof(step));
    key = foliage_mix_key(key, &focal, sizeof(focal));
    return foliage_mix_key(key, &lod_bias, sizeof(lod_bias));
}

/// The key of @p draw's swaying shadow band, from its component's @p key: what moves its plants, the wind while it
/// blows (its clock, strength, gusts and their travel), the materials' time while one animates a type's shadows
/// (@p is_animated), the stamps of the bodies that bend its plants, and how each type answers the wind and the bodies
/// and where its mesh bends from. A paused game holds the clocks, and the shadow still follows an edit of the Wind or
/// of a type.
auto make_foliage_swaying_key(uint64_t key, const foliage_view_draw& draw, bool is_animated) -> uint64_t
{
    // Still air moves no plant, whatever its Wind's clock does: the band stays cached while the bodies rest.
    if(draw.wind.is_blowing)
    {
        const auto& field = draw.wind.values;
        const float wind[9] = {field[0].x,
                               field[0].y,
                               field[0].z,
                               field[0].w,
                               field[1].x,
                               field[1].y,
                               field[1].z,
                               field[2].x,
                               field[2].y};
        key = foliage_mix_key(key, wind, sizeof(wind));
    }
    if(is_animated)
    {
        const float time = get_material_graph_time();
        key = foliage_mix_key(key, &time, sizeof(time));
    }
    key = foliage_mix_key(key, &draw.interaction.key, sizeof(draw.interaction.key));
    for(const auto& type : draw.types)
    {
        const math::vec4 answer[4] = {math::vec4(type.wind.x, type.wind.y, type.sway.x, type.sway.y),
                                      type.branches,
                                      type.shape,
                                      math::vec4(type.sway.z, 0.0f, 0.0f, 0.0f)};
        key = foliage_mix_key(key, answer, sizeof(answer));
    }
    return key;
}

/// Whether a plant @p draw draws moves from one frame to the next: the wind blows on a type that sways, or a World
/// Position Offset animates one.
auto has_moving_foliage(const foliage_view_draw& draw) -> bool
{
    for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
    {
        if(draw.input.types[t].is_drawn && draw.types[t].moves(draw.wind.is_blowing, draw.wind.values[1].z))
        {
            return true;
        }
    }
    return false;
}

/// The stamps of the bodies that bend the plants of @p scn: the main scene's (foliage_system::get_interaction); none
/// for another scene, such as a preview's, whose plants no body of the game reaches.
auto get_foliage_scene_interaction(const scene& scn) -> const foliage_interaction*
{
    auto& ctx = engine::context();
    return &scn == &ctx.get_cached<ecs>().get_scene() ? &ctx.get_cached<foliage_system>().get_interaction() : nullptr;
}

/// Whether a type of @p draw moves in its shadows near the camera other than by the wind (apply_foliage_wind's
/// FOLIAGE_SHADOW_MOVES: a small type that casts, which a material animates or bodies bend); with @p by_material, one a
/// material animates alone.
auto is_any_type_moving_in_shadows(const foliage_view_draw& draw, bool by_material) -> bool
{
    for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
    {
        const auto& type = draw.types[t];
        if(draw.input.types[t].is_drawn && type.wind.w == FOLIAGE_SHADOW_MOVES &&
           (!by_material || type.has_animated_shadow))
        {
            return true;
        }
    }
    return false;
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
    // The plants of every face of the light drawn this frame, at the first of them; the two bands of a windy draw choose
    // once, again only for a face the first choice left out.
    const auto& chooser = selector != nullptr ? *selector : *this;
    const uint32_t frame = gfx::get_render_frame();
    const bool is_same_light = chooser.selected_light == own.light && chooser.selected_frame == frame;
    const auto wanted = uint8_t(own.drawn_faces | (1u << own.face));
    if(!is_same_light || (wanted & ~chooser.selected_faces) != 0)
    {
        chooser.selected_faces = uint8_t(wanted | (is_same_light ? chooser.selected_faces : 0u));
        chooser.selected_light = own.light;
        chooser.selected_frame = frame;
        chooser.select_faces(own, chooser.selected_faces);
    }
    return draw->gpu_cull.is_used ? submit_gpu_face(own) : submit_cpu_face(own);
}

void deferred::foliage_shadow_caster::select_faces(const shadow_own_draw& own, uint8_t drawn) const
{
    const foliage_shadow_faces faces{own.faces,
                                     own.face_count,
                                     own.nesting_faces,
                                     own.nesting_margins,
                                     get_foliage_shadow_lod_bias(),
                                     drawn};
    auto& cull = draw->gpu_cull;
    cull.is_used = false;
    cull.buffers = nullptr;
    if(owner->uses_gpu_foliage_cull(*draw) && faces.count <= FOLIAGE_CULL_MAX_FACES)
    {
        APP_SCOPE_PERF("Rendering/Foliage/Shadow Plan");
        {
            APP_SCOPE_PERF("Rendering/Foliage/Shadow Plan/Cells");
            plan_foliage_gpu_shadow_cull(draw->input, camera, faces, cull.plan);
        }
        {
            APP_SCOPE_PERF("Rendering/Foliage/Shadow Plan/Draws");
            make_foliage_gpu_draws(*draw, true);
        }
        // Into this face's view, before its draws: the light's other faces draw in views after it.
        APP_SCOPE_PERF("Rendering/Foliage/Shadow Plan/Dispatch");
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
    const auto& chooser = selector != nullptr ? *selector : *this;
    const uint32_t copied_records = chooser.copied_records;
    const auto& instances = chooser.instances;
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
    how.band = band;
    how.is_shadow = true;
    if(band == foliage_shadow_band::swaying)
    {
        // The swaying band casts the types that move in their shadows alone: swaying, or animated by their material.
        how.accepts = [](const foliage_type_draw& type)
        {
            return type.wind.w > 0.5f;
        };
    }
    // A caster of its own draws both faces, so a mirror changes nothing.
    how.submit = [target, complete](const material& mat, bool /*is_mirrored*/, const foliage_indirect_call* call)
    {
        // As the G-buffer: a surface of the translucency pass is not drawn as a plant, so it casts none.
        if(!is_material_drawn_in(mat, model_material_pass::deferred))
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
    // A shadow has no far form: the far impostor casts as the impostor does, as deep as its surface.
    how.submit_impostor = [owner = owner, target, complete](const foliage_type_draw& /*type*/, bool /*is_far*/, const foliage_indirect_call* call)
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
                                    const foliage_select_view& view,
                                    foliage_view_draw& draw) -> bool
{
    const auto& component = registry.get<foliage_component>(entity);
    auto& system = engine::context().get_cached<foliage_system>();
    // One view's draws and its shadows share the Around Camera ring of this pipeline's camera.
    return system.prepare(component, source, this, view.eye, view.focal, draw.world, draw.input, draw.types, draw.gpu) && draw.gpu != nullptr &&
           draw.gpu->is_ready();
}

namespace
{
/// The render view's data and texture of the occlusion pyramid its last frame left (foliage_occlusion).
constexpr const char* FOLIAGE_OCCLUSION_DATA = "FOLIAGE_OCCLUSION";
constexpr const char* FOLIAGE_OCCLUSION_TEXTURE = "FOLIAGE_OCCLUSION";

/// The render view's data holding its canopy volume (foliage_gi_canopy_volume).
constexpr const char* FOLIAGE_GI_CANOPY_DATA = "FOLIAGE_GI_CANOPY";
/// The render view's data holding its far canopy map (foliage_far_canopy_cache).
constexpr const char* FOLIAGE_FAR_CANOPY_DATA = "FOLIAGE_FAR_CANOPY";
/// The stages the far canopy's shell reads its map at (foliage/foliage_far_canopy.sh, FAR_CANOPY_*_STAGE).
constexpr uint8_t FAR_CANOPY_COLOR_STAGE = 0;
constexpr uint8_t FAR_CANOPY_PARAMS_STAGE = 1;
/// The shell's render state. Nearer or equal: where the plants have barely faded the shell rises only a little over the
/// terrain.
constexpr uint64_t FAR_CANOPY_SHELL_STATE = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | BGFX_STATE_MSAA |
                                            gfx::depth_test_nearer_or_equal | BGFX_STATE_CULL_CCW;

/// The views a camera run's occlusion test makes (deferred::foliage_occlusion_views).
constexpr bgfx::ViewId FOLIAGE_OCCLUSION_VIEW_COUNT = 4;

/// Whether @p draw is culled on the GPU this frame.
auto is_gpu_culled(const foliage_view_draw& draw) -> bool
{
    return draw.gpu_cull.is_used;
}

/// Whether @p draw's GPU cull was dispatched this frame.
auto has_gpu_cull_dispatch(const foliage_view_draw& draw) -> bool
{
    return draw.gpu_cull.is_used && draw.gpu_cull.buffers != nullptr;
}

/// Whether plants @p draw's GPU cull hid wait for a second pass.
auto has_second_pass(const foliage_view_draw& draw) -> bool
{
    return has_gpu_cull_dispatch(draw) && draw.gpu_cull.buffers->layout.has_second_pass;
}

/// What the GPU cull for @p culling_cam tests against: its frustum, the eye that picks the levels, and @p occlusion when
/// given.
auto make_foliage_camera_cull(const camera& culling_cam, bool counts_drawn, const foliage_occlusion* occlusion)
    -> foliage_gpu_culler::cull_view
{
    const foliage_shadow_faces faces{&culling_cam.get_frustum(), 1, nullptr, nullptr, 0};
    return {make_foliage_select_view(culling_cam, nullptr), faces, false, counts_drawn, occlusion};
}
} // namespace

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
        make_foliage_gpu_draws(draw, false);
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
    foliage_counts_drawn_ = false;
    foliage_occlusion_views_.reset();
    foliage_gi_canopy_sources_.clear();
    foliage_far_canopy_sources_.clear();
    // What no view drew for a while goes, also once no Foliage component is left to draw.
    engine::context().get_cached<foliage_system>().release_idle();
    auto& registry = *run.scn.registry;
    auto view = registry.view<foliage_component, active_component>();
    if(view.begin() == view.end())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Select");
    const foliage_select_view select_view = make_foliage_select_view(run.culling.cam, &run.culling.cam.get_frustum());
    const auto& foliage = engine::context().get_cached<foliage_system>();
    const auto wind = get_foliage_wind_field(registry, select_view.eye, foliage.get_shadow_wind_distance());
    const auto* bodies = get_foliage_scene_interaction(run.scn);
    const bool wants_canopy = wants_foliage_gi_canopy(run);
    const bool wants_far_canopy = wants_foliage_far_canopy(run);
    for(const auto entity : view)
    {
        if(!pipeline::is_on_rendered_layer(registry, entity, run.culling.layers))
        {
            continue;
        }
        const auto* bent_by = view.get<foliage_component>(entity).bodies_bend_plants ? bodies : nullptr;
        for(const auto source : get_foliage_sources(run))
        {
            auto& draw = acquire_foliage_draw(foliage_draws_, foliage_draw_count_);
            if(prepare_foliage_draw(registry, entity, source, select_view, draw))
            {
                // GI's canopy takes the component whatever the camera sees of it.
                auto canopy_source = wants_canopy ? make_foliage_gi_canopy_source(draw) : hpp::nullopt;
                if(canopy_source)
                {
                    foliage_gi_canopy_sources_.push_back(std::move(*canopy_source));
                }
                // So does the far canopy.
                auto far_canopy_source = wants_far_canopy ? make_foliage_far_canopy_source(draw) : hpp::nullopt;
                if(far_canopy_source)
                {
                    foliage_far_canopy_sources_.push_back(std::move(*far_canopy_source));
                }
                // Picked from the eye the shadows pick theirs from: a plant and its shadow bend alike.
                apply_foliage_interaction(draw, bent_by, get_foliage_shadow_eye(select_view.eye));
                apply_foliage_wind(draw, wind);
                apply_foliage_thinning(draw, select_view.focal);
                select_foliage_draw(draw, select_view);
            }
        }
    }
}

void deferred::submit_foliage(gfx::render_pass& pass, const run_context& run)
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
    // With the view's ground map, a surface whose shader reads it draws with its "foliage" variant once that is built;
    // until then, and without a map, with its default one.
    auto& ground_program = geom_program_foliage_ground_;
    const bool has_ground = foliage_ground_.is_ready;
    foliage_bucket_submit how;
    how.submit = [&](const material& mat, bool is_mirrored, const foliage_indirect_call* call)
    {
        // Surfaces of the translucency pass are not drawn as plants.
        if(!is_material_drawn_in(mat, model_material_pass::deferred))
        {
            return false;
        }
        const auto* graph = get_g_buffer_graph(mat);
        const uint8_t stage = graph != nullptr ? graph->get_foliage_ground_stage() : MATERIAL_NO_FOLIAGE_GROUND_STAGE;
        const bool reads_ground = has_ground && stage != MATERIAL_NO_FOLIAGE_GROUND_STAGE &&
                                  graph_material_programs_.begin(*graph, ground_program.vertex_variant, ground_program.graph_fragment_variant) != nullptr;
        const auto handle = submit_geometry_material(reads_ground ? ground_program : program, mat, is_mirrored);
        if(reads_ground)
        {
            foliage_uniforms_.bind_ground(foliage_ground_, stage);
        }
        submit_foliage_draw(pass.id, handle, call);
        return true;
    };
    how.impostor = &foliage_impostor_;
    how.submit_impostor = [&](const foliage_type_draw& type, bool is_far, const foliage_indirect_call* call)
    {
        return submit_foliage_impostor(pass, type, is_far, call);
    };
    foliage_counts_drawn_ =
        run.is_camera_run() && pipeline_stats::are_view_counts_requested() && foliage_gpu_counts_->pending == 0;
    const auto* occlusion = make_foliage_occlusion_views(run);
    // After the occlusion's views: binding a view submits an empty draw to it, which takes every uniform set before it
    // into that later view, and the plants would read the last camera another pass set.
    gfx::set_uniform(program.u_camera_wpos, run.render_cam.get_position());
    gfx::set_uniform(program.u_camera_clip_planes, pipeline::get_material_clip_planes(run.render_cam));
    const bgfx::ViewId revealed_view = foliage_occlusion_views_ ? foliage_occlusion_views_->draws : UINT16_MAX;
    const camera& culling_cam = run.culling.cam;
    auto cull = make_foliage_camera_cull(culling_cam, foliage_counts_drawn_, occlusion);
    cull.has_second_pass = revealed_view != UINT16_MAX;
    for(size_t index = 0; index < foliage_draw_count_; ++index)
    {
        auto& draw = *foliage_draws_[index];
        if(draw.gpu_cull.is_used)
        {
            // The cull runs in this pass's view, before its draws.
            draw.gpu_cull.buffers = foliage_culler_.dispatch(pass.id, draw, draw.gpu_cull.plan, draw.gpu_cull.table, cull);
            if(draw.gpu_cull.buffers != nullptr)
            {
                stats_.foliage_draws += submit_foliage_gpu_draws(draw, foliage_uniforms_, -1, how, revealed_view);
                continue;
            }
            // Kernels that could not run this frame leave the view to the CPU.
            draw.gpu_cull.is_used = false;
            select_foliage(draw.input, make_foliage_select_view(culling_cam, &culling_cam.get_frustum()), draw.selection, true);
        }
        submit_cpu_foliage(draw, how);
    }
    program.program->end();
}

auto deferred::wants_foliage_gi_canopy(const run_context& run) -> bool
{
    gi_settings gi;
    return run.is_camera_run() && resolve_gi_settings(run.params, gi);
}

void deferred::update_foliage_gi_canopy(const run_context& run)
{
    // A view without GI, or whose scene has no plant that enters it, keeps no volume.
    if(!wants_foliage_gi_canopy(run) || foliage_gi_canopy_sources_.empty())
    {
        run.rview.data().remove(FOLIAGE_GI_CANOPY_DATA);
        return;
    }
    auto& volume = run.rview.data().get_or_emplace<foliage_gi_canopy_volume>(FOLIAGE_GI_CANOPY_DATA);
    foliage_gi_canopy_.update(volume, foliage_gi_canopy_sources_, run.render_cam.get_position());
}

void deferred::far_canopy_shell::cache_uniforms()
{
    cache_uniform(nullptr, s_far_canopy_color, "s_far_canopy_color", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_far_canopy_params, "s_far_canopy_params", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, u_far_canopy_map, "u_far_canopy_map", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_far_canopy_view, "u_far_canopy_view", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_far_canopy_dither, "u_far_canopy_dither", bgfx::UniformType::Vec4);
}

auto deferred::wants_foliage_far_canopy(const run_context& run) const -> bool
{
    // Without a terrain the shell has nothing to lie on; one out of view keeps the map, for when it comes back.
    const bool has_terrain = !run.scn.registry->storage<terrain_component>().empty();
    return run.is_camera_run() && has_terrain && get_render_feature_support().is_available(render_feature::foliage_far_canopy);
}

void deferred::update_foliage_far_canopy(const run_context& run)
{
    // A view without a terrain, or whose scene has no plant in the far canopy, keeps no map.
    if(!wants_foliage_far_canopy(run) || foliage_far_canopy_sources_.empty())
    {
        run.rview.data().remove(FOLIAGE_FAR_CANOPY_DATA);
        return;
    }
    auto& cache = run.rview.data().get_or_emplace<foliage_far_canopy_cache>(FOLIAGE_FAR_CANOPY_DATA);
    // Around the camera whose plants it stands in for.
    foliage_far_canopy_.update(cache, foliage_far_canopy_sources_, run.culling.cam.get_position());
}

void deferred::submit_foliage_far_canopy(gfx::render_pass& pass, const run_context& run)
{
    const auto* cache = find_foliage_far_canopy(run.rview);
    if(cache == nullptr || !cache->get_map().color)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Far Canopy Shell");
    const auto& map = cache->get_map();
    const auto& cover = cache->get_cover();
    // The shell shows where the plants have faded out: seen from the camera they fade for.
    const math::vec3 eye = run.culling.cam.get_position();
    const float focal = get_foliage_focal(run.culling.cam);
    const auto& shell = far_canopy_shell_;
    // Golden-ratio steps of the dither's noise, frame by frame.
    const float dither = std::fmod(float(gfx::get_render_frame() % 1024u) * 0.618034f, 1.0f);
    const auto set_values = [&]()
    {
        gfx::set_texture(shell.s_far_canopy_color, FAR_CANOPY_COLOR_STAGE, map.color);
        gfx::set_texture(shell.s_far_canopy_params, FAR_CANOPY_PARAMS_STAGE, map.params);
        gfx::set_uniform(shell.u_far_canopy_map, math::vec4(map.corner, 1.0f / map.size, float(FOLIAGE_FAR_CANOPY_SIZE)));
        gfx::set_uniform(shell.u_far_canopy_view, math::vec4(eye, focal));
        gfx::set_uniform(shell.u_far_canopy_dither, math::vec4(dither, 0.0f, 0.0f, 0.0f));
    };
    for(size_t index = 0; index < terrain_draw_count_; ++index)
    {
        const auto& draw = terrain_draws_[index];
        // Only the patches over planned plants that have started to fade.
        const auto include = [&](const terrain_patch& patch)
        {
            return can_show_foliage_far_canopy(cover, terrain_renderer::get_patch_bounds(draw, patch), eye, focal);
        };
        terrain_renderer_.submit_far_canopy(pass.id, draw, shell.fragment, FAR_CANOPY_SHELL_STATE, set_values, include);
    }
}

auto deferred::find_foliage_far_canopy(const gfx::render_view& rview) -> const foliage_far_canopy_cache*
{
    return rview.data().try_get<foliage_far_canopy_cache>(FOLIAGE_FAR_CANOPY_DATA);
}

auto deferred::find_foliage_gi_canopy(const gfx::render_view& rview) -> gi_canopy
{
    const auto* volume = rview.data().try_get<foliage_gi_canopy_volume>(FOLIAGE_GI_CANOPY_DATA);
    return volume != nullptr ? volume->get_canopy() : gi_canopy{};
}

auto deferred::find_foliage_occlusion(const gfx::render_view& rview) -> const foliage_occlusion*
{
    const auto* occlusion = rview.data().try_get<foliage_occlusion>(FOLIAGE_OCCLUSION_DATA);
    return occlusion != nullptr && occlusion->pyramid ? occlusion : nullptr;
}

auto deferred::any_foliage_draw(bool (*predicate)(const foliage_view_draw&)) const -> bool
{
    return std::any_of(foliage_draws_.begin(),
                       foliage_draws_.begin() + std::ptrdiff_t(foliage_draw_count_),
                       [predicate](const std::unique_ptr<foliage_view_draw>& draw)
                       {
                           return predicate(*draw);
                       });
}

auto deferred::can_test_foliage_occlusion(const run_context& run) const -> bool
{
    // The views must follow the G-buffer view's in one frame: ids running out between them would flush it.
    const bool has_view_ids = gfx::render_pass::get_passes_left() >= FOLIAGE_OCCLUSION_VIEW_COUNT;
    return run.is_camera_run() && has_view_ids && any_foliage_draw(&is_gpu_culled) && foliage_culler_.can_test_occlusion();
}

auto deferred::make_foliage_occlusion_views(const run_context& run) -> const foliage_occlusion*
{
    foliage_occlusion_views_.reset();
    if(!can_test_foliage_occlusion(run))
    {
        return nullptr;
    }
    const auto* occlusion = find_foliage_occlusion(run.culling.rview);
    if(!run.culls_for_render_camera())
    {
        const bool is_current =
            occlusion != nullptr && gfx::get_render_frame() - occlusion->frame <= run.culling.max_depth_age;
        return is_current ? occlusion : nullptr;
    }
    foliage_occlusion_views views;
    views.pyramid_generate = gfx::render_pass("Hi-Z/Farthest Generate").id;
    views.pyramid_downsample = gfx::render_pass("Hi-Z/Farthest Downsample").id;
    if(occlusion != nullptr)
    {
        views.cull = gfx::render_pass("Foliage/Revealed Cull").id;
        // The second pass draws as the G-buffer view does.
        gfx::render_pass draws("Foliage/Revealed");
        run.render_cam.set_pass_view_proj(draws, run.render_cam.get_projection());
        draws.bind(run.rview.fbo_get(run.params.limits.subsurface ? "GBUFFER" : "GBUFFER_NO_SUBSURFACE").get());
        views.draws = draws.id;
    }
    foliage_occlusion_views_ = views;
    return occlusion;
}

auto deferred::keep_foliage_occlusion(const run_context& run) -> const foliage_occlusion*
{
    const auto& gbuffer = run.rview.fbo_find("GBUFFER");
    if(!foliage_occlusion_views_ || !gbuffer)
    {
        run.rview.data().remove(FOLIAGE_OCCLUSION_DATA);
        return nullptr;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Occlusion Pyramid");
    const auto& pyramid = run.rview.tex_acquire(FOLIAGE_OCCLUSION_TEXTURE, get_farthest_depth_desc(run.render_size));
    const std::array<bgfx::ViewId, 2> views{foliage_occlusion_views_->pyramid_generate,
                                            foliage_occlusion_views_->pyramid_downsample};
    if(!build_farthest_depth(run.rview, gbuffer->get_texture(4), pyramid, views))
    {
        run.rview.data().remove(FOLIAGE_OCCLUSION_DATA);
        return nullptr;
    }
    auto& occlusion = run.rview.data().get_or_emplace<foliage_occlusion>(FOLIAGE_OCCLUSION_DATA);
    occlusion.pyramid = pyramid;
    occlusion.view_proj = run.render_cam.get_view_projection_relative().get_matrix();
    occlusion.eye = run.render_cam.get_position();
    occlusion.frame = gfx::get_render_frame();
    return &occlusion;
}

void deferred::hold_culling_depth(gfx::render_view& from, gfx::render_view& to) const
{
    const auto* occlusion = find_foliage_occlusion(from);
    if(occlusion == nullptr)
    {
        return;
    }
    to.data().get_or_emplace<foliage_occlusion>(FOLIAGE_OCCLUSION_DATA) = *occlusion;
    from.data().remove(FOLIAGE_OCCLUSION_DATA);
    from.tex_remove(FOLIAGE_OCCLUSION_TEXTURE);
}

void deferred::finish_foliage_g_buffer(const run_context& run)
{
    if(run.is_camera_run())
    {
        const auto* occlusion = keep_foliage_occlusion(run);
        dispatch_foliage_second_pass(run, occlusion);
        foliage_occlusion_views_.reset();
        // The camera's views alone count what they drew: a reflection probe's capture is no view of the statistics.
        count_gpu_foliage();
    }
}

void deferred::dispatch_foliage_second_pass(const run_context& run, const foliage_occlusion* occlusion)
{
    if(!foliage_occlusion_views_ || foliage_occlusion_views_->cull == UINT16_MAX)
    {
        return;
    }
    // The twins the first pass submitted draw what this leaves them, in the view after it.
    gfx::render_pass pass(foliage_occlusion_views_->cull, "Foliage/Revealed Cull");
    const auto cull = make_foliage_camera_cull(run.culling.cam, foliage_counts_drawn_, nullptr);
    for(size_t index = 0; index < foliage_draw_count_; ++index)
    {
        const auto& draw = *foliage_draws_[index];
        if(has_second_pass(draw))
        {
            foliage_culler_.dispatch_revealed(pass.id, *draw.gpu_cull.buffers, draw, draw.gpu_cull.plan, cull, occlusion);
        }
    }
}

void deferred::count_gpu_foliage()
{
    if(!any_foliage_draw(&has_gpu_cull_dispatch))
    {
        return;
    }
    // What the GPU drew comes back a few frames later, and only while the statistics are shown.
    stats_.drawn_foliage_instances += foliage_gpu_counts_->last.plants;
    stats_.drawn_foliage_gpu_triangles += foliage_gpu_counts_->last.triangles;
    add_foliage_gpu_triangles(foliage_gpu_counts_->last.triangles);
    if(foliage_counts_drawn_)
    {
        read_back_gpu_foliage_counts();
    }
}

auto deferred::get_foliage_ground_reach(const camera& culling_cam) const -> float
{
    const float focal = get_foliage_focal(culling_cam);
    float reach = 0.0f;
    for(size_t index = 0; index < foliage_draw_count_; ++index)
    {
        const auto& draw = *foliage_draws_[index];
        if(draw.input.store == nullptr)
        {
            continue;
        }
        const float world_scale = get_foliage_world_max_scale(draw.world);
        const float plant_scale = std::max(draw.input.store->get_max_scale(), 1.0f);
        for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
        {
            const auto& select = draw.input.types[t];
            if(!(draw.types[t].thinning.w > 0.0f) || !select.is_drawn || !(select.lods.cull_screen_size > 0.0f))
            {
                continue;
            }
            // As far as its largest plants stay above the cull size, and within its Max Distance.
            float distance = focal * select.radius * world_scale * plant_scale * draw.input.distance_scale / select.lods.cull_screen_size;
            if(select.max_distance > 0.0f)
            {
                distance = std::min(distance, select.max_distance * draw.input.distance_scale);
            }
            reach = std::max(reach, distance);
        }
    }
    return reach;
}

void deferred::submit_foliage_velocity(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position)
{
    auto& program = velocity_program_foliage_;
    const bool any_moves = std::any_of(foliage_draws_.begin(),
                                       foliage_draws_.begin() + std::ptrdiff_t(foliage_draw_count_),
                                       [](const std::unique_ptr<foliage_view_draw>& draw)
                                       {
                                           return has_moving_foliage(*draw);
                                       });
    if(!any_moves)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Foliage/Velocity");
    // The materials that move no vertices draw with this program; without it they keep the camera's motion, and the
    // materials with an offset still draw with their own.
    gpu_program* still_program = program.program && program.program->is_valid() ? program.program.get() : nullptr;
    if(still_program != nullptr)
    {
        still_program->begin();
    }
    gfx::set_uniform(program.u_prev_view_proj, prev_vp.get_matrix());
    foliage_bucket_submit how;
    const foliage_wind_field* wind = nullptr;
    bool type_sways = false;
    // The moving types alone: the others hold still and keep the camera's motion the velocity buffer already holds.
    how.accepts = [&wind, &type_sways](const foliage_type_draw& type)
    {
        type_sways = wind->is_blowing && type.sways(wind->values[1].z);
        return type_sways || type.has_animated_offset;
    };
    how.max_lod = FOLIAGE_VELOCITY_MAX_LOD;
    how.submit = [&](const material& mat, bool is_mirrored, const foliage_indirect_call* call)
    {
        // As the G-buffer: a surface of the translucency pass is not a plant.
        if(!is_material_drawn_in(mat, model_material_pass::deferred))
        {
            return false;
        }
        // Of a type the wind does not sway, only a material whose offset animates moves: the others hold still.
        const auto* graph = mat.safe_cast<graph_material>();
        const bool has_offset = graph != nullptr && graph->uses_world_position_offset();
        if(!type_sways && !(has_offset && graph->is_world_position_offset_animated()))
        {
            return false;
        }
        // A material moving its own vertices (World Position Offset) draws with its own vertex shader, the offset at
        // both frames' times; one whose shader has no such variant yet keeps the camera's motion.
        auto* offset_program = has_offset ? begin_offset_velocity_program(mat, "foliage", camera_position) : nullptr;
        auto* draw_program = has_offset ? offset_program : still_program;
        if(draw_program == nullptr)
        {
            return false;
        }
        // The material's cull (two-sided leaves), an EQUAL test against the G-buffer's depth: texels the G-buffer's
        // alpha test or dither left out hold another surface's depth and keep its motion.
        const uint64_t cull_state = mat.get_cull_state(is_mirrored);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | cull_state);
        submit_foliage_draw(pass.id, draw_program->native_handle(), call);
        return true;
    };
    uint32_t drawn = 0;
    for(uint32_t index = 0; index < foliage_draw_count_; ++index)
    {
        const auto& draw = *foliage_draws_[index];
        if(!has_moving_foliage(draw))
        {
            continue;
        }
        wind = &draw.wind;
        if(draw.gpu_cull.is_used)
        {
            // The second pass's twins into this same view.
            drawn += submit_foliage_gpu_draws(draw, foliage_uniforms_, -1, how, pass.id);
            continue;
        }
        // The instances the G-buffer drew the CPU selection with this frame.
        if(draw.instances_frame == gfx::get_render_frame() && draw.instances.data != nullptr)
        {
            drawn += submit_foliage_buckets(draw, foliage_uniforms_, draw.instances, -1, how, nullptr);
        }
    }
    if(drawn > 0)
    {
        // The buffer holds object motion this frame (the GI reflections' temporal gate reads it).
        velocity_movers_frame_ = gfx::get_render_frame();
    }
    if(still_program != nullptr)
    {
        still_program->end();
    }
}

void deferred::submit_cpu_foliage(const foliage_view_draw& draw, const foliage_bucket_submit& how)
{
    auto& instances = draw.instances;
    draw.instances_frame = gfx::get_render_frame();
    if(alloc_foliage_instances(draw.selection, instances) == 0)
    {
        instances = {};
        return;
    }
    uint32_t draws = 0;
    stats_.drawn_foliage_instances += submit_foliage_buckets(draw, foliage_uniforms_, instances, -1, how, &draws);
    stats_.foliage_draws += draws;
}

void deferred::read_back_gpu_foliage_counts()
{
    auto& sample = *foliage_gpu_counts_;
    sample.total = {};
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
                                                            [counts = foliage_gpu_counts_](const foliage_gpu_drawn& drawn)
                                                            {
                                                                counts->total.plants += drawn.plants;
                                                                counts->total.triangles += drawn.triangles;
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

auto deferred::submit_foliage_impostor(gfx::render_pass& pass, const foliage_type_draw& type, bool is_far, const foliage_indirect_call* call)
    -> bool
{
    // The far form draws as the full impostor while its program is not there (an older compiled cache).
    const bool has_far = is_far && foliage_far_impostor_program_ && foliage_far_impostor_program_->begin();
    auto& program = has_far ? foliage_far_impostor_program_ : foliage_impostor_program_;
    if(!has_far && (!program || !program->begin()))
    {
        return false;
    }
    // The surfaces' own G-buffer state, both faces: the quad turns toward the eye.
    const auto& surface = type.materials.empty() || !type.materials.front() ? model::default_material().get() : type.materials.front();
    const uint64_t state = surface ? surface->get_render_states(false) : BGFX_STATE_DEFAULT;
    bgfx::setState(get_foliage_impostor_state(state));
    submit_foliage_draw(pass.id, program->native_handle(), call);
    program->end();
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
    const foliage_select_view select_view = make_foliage_select_view(run.culling.cam, nullptr);
    // The shadows sway with the view's plants: the same wind, seen from the camera's cell (get_foliage_shadow_eye).
    const auto& foliage = engine::context().get_cached<foliage_system>();
    const math::vec3 shadow_eye = get_foliage_shadow_eye(select_view.eye);
    const auto wind = get_foliage_wind_field(registry, shadow_eye, foliage.get_shadow_wind_distance());
    const auto* bodies = get_foliage_scene_interaction(run.scn);
    for(const auto entity : view)
    {
        const auto& component = view.get<foliage_component>(entity);
        if(!component.casts_shadows || !pipeline::is_on_rendered_layer(registry, entity, run.culling.layers))
        {
            continue;
        }
        const auto* bent_by = component.bodies_bend_plants ? bodies : nullptr;
        for(const auto source : get_foliage_sources(run))
        {
            auto& draw = acquire_foliage_draw(foliage_shadow_draws_, foliage_shadow_caster_count_);
            if(prepare_foliage_draw(registry, entity, source, select_view, draw))
            {
                apply_foliage_shadow_interaction(draw, bent_by, shadow_eye, wind.shadow_distance);
                apply_foliage_wind(draw, wind);
                unbend_foliage_still_shadows(draw);
                // The plants a type keeps far away grow wider in their shadows too.
                apply_foliage_thinning(draw, select_view.focal);
                add_foliage_shadow_caster(component, draw, select_view);
            }
        }
    }
}

void deferred::add_foliage_shadow_caster(const foliage_component& component, foliage_view_draw& draw, const foliage_select_view& select_view)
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
    const uint64_t key = make_foliage_shadow_key(component, draw, select_view.eye, select_view.focal, get_foliage_shadow_lod_bias());
    // The casters choose, fade and widen their plants from the camera's cell, as the shadows' shaders do (the wind's
    // eye) and as the key changes: a cached shadow and one drawn this frame agree.
    const math::vec3 eye = get_foliage_shadow_eye(select_view.eye);
    const auto add_caster = [&](foliage_shadow_band band, uint64_t caster_key, const math::bbox& caster_bounds) -> foliage_shadow_caster&
    {
        // A band casts other plants, or casts them otherwise: its maps are its own.
        const auto band_value = uint32_t(band);
        caster_key = foliage_mix_key(caster_key, &band_value, sizeof(band_value));
        if(foliage_shadow_caster_count_ == foliage_shadow_casters_.size())
        {
            foliage_shadow_casters_.push_back(std::make_unique<foliage_shadow_caster>());
        }
        auto& caster = *foliage_shadow_casters_[foliage_shadow_caster_count_++];
        caster.owner = this;
        caster.draw = &draw;
        caster.band = band;
        caster.selector = nullptr;
        caster.camera.eye = eye;
        caster.camera.focal = select_view.focal;
        caster.camera.frustum = nullptr;
        caster.shadow_material = shadow_material;
        caster.key = caster_key;
        caster.selected_light = nullptr;
        shadow::shadow_visibility_data entry;
        entry.world_bounds = caster_bounds;
        entry.geometry = &caster;
        instance_source_casters_.push_back(entry);
        return caster;
    };
    // In still air, with no material animating a type's shadows and no body bending its plants, every plant casts as it
    // stands. While the wind blows, a material animates them or bodies bend them, the plants moving near the camera
    // cast a shadow of their own that changes as they move and reaches the nearest cascades alone; the rest cast a
    // still one that the far cascades keep cached. The swaying caster's box holds the crowns of the plants standing
    // within the distance.
    const bool is_animated = is_any_type_moving_in_shadows(draw, true);
    if(!draw.wind.is_blowing && !is_any_type_moving_in_shadows(draw, false))
    {
        add_caster(foliage_shadow_band::all, key, bounds);
        return;
    }
    float reach = 0.0f;
    float swing = 0.0f;
    float offset = 0.0f;
    for(size_t t = 0; t < draw.types.size() && t < draw.input.types.size(); ++t)
    {
        // The types that move in their shadows (apply_foliage_wind), as far as the wind swings them and their offset
        // moves them, drawn as wide as thinning draws them.
        const auto& type = draw.input.types[t];
        if(draw.types[t].wind.w > 0.5f)
        {
            const float widening = type.lods.get_max_thinning_widening();
            reach = std::max(reach, type.get_swaying_reach() * widening);
            swing = std::max(swing, std::max(type.sway_margin, 0.0f) * widening);
            offset = std::max(offset, type.offset_margin);
        }
    }
    const float plant_scale = std::max(draw.input.store->get_max_scale(), 1.0f) * math::get_largest_stretch(draw.world);
    const float stretch = draw.wind.shadow_distance + reach * plant_scale + offset;
    const math::vec3 outer(swing * plant_scale);
    const math::bbox swaying_bounds(math::max(bounds.min - outer, eye - math::vec3(stretch)),
                                    math::min(bounds.max + outer, eye + math::vec3(stretch)));
    const bool has_swaying_bounds = swaying_bounds.min.x <= swaying_bounds.max.x && swaying_bounds.min.y <= swaying_bounds.max.y &&
                                    swaying_bounds.min.z <= swaying_bounds.max.z;
    auto& still = add_caster(foliage_shadow_band::still, key, bounds);
    if(draw.wind.shadow_distance > 0.0f && reach > 0.0f && has_swaying_bounds)
    {
        auto& swaying = add_caster(foliage_shadow_band::swaying, make_foliage_swaying_key(key, draw, is_animated), swaying_bounds);
        swaying.selector = &still;
    }
}

} // namespace rendering
} // namespace unravel
