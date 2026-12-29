#include "gizmos_renderer.h"
#include <editor/events.h>

#include <array>

#include <graphics/render_pass.h>

#include <engine/events.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/dynamic_geometry/dynamic_geometry_draw.h>
#include <engine/rendering/gpu_program.h>

#include <engine/physics/ecs/systems/physics_system.h>

#include <editor/navigation/nav_agent_overlay.h>
#include <editor/navigation/nav_overlay.h>
#include <editor/navigation/nav_probe.h>

#include "gizmos/gizmos.h"

#include <engine/audio/ecs/components/audio_source_component.h>

#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/reflection_probe_component.h>
#include <engine/rendering/ecs/components/text_component.h>
#include <engine/rendering/ecs/components/particle_emitter_component.h>
#include <engine/rendering/ecs/components/decal_component.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>

namespace unravel
{
namespace
{
/// The outline of the camera the Scene view is culled for (orange, ABGR).
constexpr uint32_t CULLING_CAMERA_COLOR = 0xff00a5ff;
} // namespace


void gizmos_renderer::draw_grid(const camera& cam,
                                const gfx::frame_buffer::ptr& output,
                                const gfx::texture::ptr& scene_depth,
                                const view_grid& grid)
{
    if(!output || !scene_depth)
    {
        return;
    }
    // Drawn with the unjittered camera so the lines hold still under TAA. The depth test
    // runs in the shader against the jittered scene depth (fs_grid.eshader), and the translucent
    // grid writes no depth, so it never occludes the gizmos drawn after it.
    gfx::render_pass pass("Gizmos/Grid Pass");
    pass.bind(output.get());
    // Offsets from the camera (camera::set_pass_view_proj); the shader adds the origin back for the lines.
    cam.set_pass_view_proj(pass, cam.get_projection_unjittered());
    if(!grid_program_.program->begin())
    {
        return;
    }
    const float grid_height = 0.0f;
    const float depth_test = grid.depth_aware ? 1.0f : 0.0f;
    const auto depth_size = scene_depth->get_size();
    gfx::set_uniform(grid_program_.u_params, math::vec4(grid_height, depth_test, cam.get_far_clip(), grid.opacity));
    gfx::set_uniform(grid_program_.u_depth_size,
                     math::vec4(float(depth_size.width), float(depth_size.height), 0.0f, 0.0f));
    gfx::set_uniform(grid_program_.u_depth_view_proj, cam.get_view_projection_relative().get_matrix());
    gfx::set_texture(grid_program_.s_depth,
                     0,
                     scene_depth,
                     BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT);
    auto topology = gfx::clip_quad(1.0f);
    bgfx::setState(topology | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_BLEND_ALPHA);
    bgfx::submit(pass.id, grid_program_.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    grid_program_.program->end();
}

void gizmos_renderer::on_frame_render(rtti::context& ctx,
                                      scene& scn,
                                      entt::handle camera_entity,
                                      const camera& culling_camera,
                                      dd_2d_raii& dd_2d)
{
    if(!camera_entity)
        return;

    auto& em = ctx.get_cached<editing_manager>();
    auto& camera_comp = camera_entity.get<camera_component>();
    const auto& rview = camera_comp.get_render_view();
    const auto& camera = camera_comp.get_camera();
    const auto& view = camera.get_view();
    // Unjittered: the overlay is not resolved by TAA, so a jittered projection shakes every gizmo and icon by the
    // frame's subpixel offset.
    const auto& proj = camera.get_projection_unjittered();
    const auto& obuffer = rview.fbo_get("OBUFFER_DEPTH");
    auto size = obuffer->get_size();

    if(em.grid_data.is_shown)
    {
        // The scene's depth at the output's size: DEPTH itself, or its copy when the scene renders at another size.
        draw_grid(camera, rview.fbo_get("OBUFFER"), obuffer->get_texture(1), em.grid_data);
    }

    if(&culling_camera != &camera)
    {
        // Always outlined: without it, what the camera does not see looks missing from the scene.
        gfx::render_pass pass("Gizmos/Culling Camera");
        pass.bind(obuffer.get());
        pass.set_view_proj(view, proj);
        gfx::dd_raii dd(pass.id);
        draw_camera_view(culling_camera, CULLING_CAMERA_COLOR, dd);
    }

    // Those two have toggles of their own; everything after them goes with the master switch.
    if(!em.show_gizmos)
    {
        return;
    }

    bool selection_mask_drawn = false;

    if(em.gizmos.show_selection_outline)
    {
        // Pass 1: Selection mask
        resize_selection_mask_rt(size.width, size.height);
        selection_mask_drawn = draw_selection_mask_pass(ctx, camera, culling_camera, selection_mask_);
    }

    {
        // Pass 2: Gizmos
        gfx::render_pass pass("Gizmos/Pass");
        pass.bind(obuffer.get());
        pass.set_view_proj(view, proj);

        gfx::dd_raii dd(pass.id);

        if(em.gizmos.show_component_gizmos)
        {
            ctx.get_cached<physics_system>().draw_system_gizmos(ctx, camera, dd);
        }

        if(em.gizmos.show_navigation)
        {
            ctx.get_cached<nav_overlay>().draw(ctx, camera, dd);
        }
        if(em.gizmos.show_nav_agents)
        {
            draw_nav_agents(ctx, camera, dd);
        }
        ctx.get_cached<nav_probe>().draw(ctx, camera, dd);

        draw_selection_gizmos(ctx, camera, dd, dd_2d);
    
        if(selection_mask_drawn)
        {
            draw_outline_pass(selection_mask_, obuffer, dd);
        }
    
        draw_icon_gizmos(ctx, scn, camera, dd);
    }

    if(em.gizmos.show_selection_wireframe)
    {
        // Pass 3: Vertex-pulling wireframe overlay for selected entities.
        // Runs after gizmos so it renders on top of them.
        draw_selection_wireframe_pass(ctx, camera, culling_camera, obuffer);
    }
    
}

auto gizmos_renderer::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();

    {
        auto vs = am.get_asset<gfx::shader>("editor:/data/shaders/vs_wf_wireframe.eshader");
        auto fs = am.get_asset<gfx::shader>("editor:/data/shaders/fs_wf_wireframe.eshader");
        wireframe_program_.cache_uniforms();
        wireframe_program_.program = std::make_unique<gpu_program>(vs, fs);
        wireframe_program_skinned_.cache_uniforms();
        wireframe_program_skinned_.program = std::make_unique<gpu_program>(vs, "skinned", fs);
    }

    {
        auto vs = am.get_asset<gfx::shader>("editor:/data/shaders/vs_grid.eshader");
        auto fs = am.get_asset<gfx::shader>("editor:/data/shaders/fs_grid.eshader");
        grid_program_.cache_uniforms();
        grid_program_.program = std::make_unique<gpu_program>(vs, fs);
    }

    {
        auto vs = am.get_asset<gfx::shader>("editor:/data/shaders/vs_outline_mask.eshader");
        auto fs = am.get_asset<gfx::shader>("editor:/data/shaders/fs_outline_mask.eshader");
        outline_mask_program_.cache_uniforms();
        outline_mask_program_.program = std::make_unique<gpu_program>(vs, fs);
        outline_mask_program_skinned_.cache_uniforms();
        outline_mask_program_skinned_.program = std::make_unique<gpu_program>(vs, "skinned", fs);
        moved_vertex_programs_.init(am.get_asset<gfx::shader>("engine:/data/shaders/deferred_geom/vs_deferred_geom.eshader"));
        outline_mask_fragment_shader_ = fs;
    }

    {
        auto vs = am.get_asset<gfx::shader>("editor:/data/shaders/vs_clip_quad.eshader");
        auto fs = am.get_asset<gfx::shader>("editor:/data/shaders/fs_outline_detect.eshader");
        outline_program_.cache_uniforms();
        outline_program_.program = std::make_unique<gpu_program>(vs, fs);
    }

    return true;
}

void gizmos_renderer::draw_selection_gizmos(rtti::context& ctx, const camera& camera, gfx::dd_raii& dd, dd_2d_raii& dd_2d)
{
    auto& em = ctx.get_cached<editing_manager>();

    for(auto& s : em.get_selections())
    {
        draw_gizmo_var(ctx, s, camera, dd, dd_2d);
    }
}

auto gizmos_renderer::draw_dynamic_renderer_mask(entt::handle entity, const camera& camera, bgfx::ViewId view) -> bool
{
    const math::bbox box = get_dynamic_renderer_bounds(entity);
    if(!box.is_populated() || !camera.test_aabb(box))
    {
        return false;
    }
    const math::vec3 origin = camera.get_position();
    auto& program = outline_mask_program_.program;
    const math::mat4 world = get_dynamic_geometry_world(origin);
    bool is_drawn = false;
    draw_dynamic_renderers(entity,
                           camera,
                           origin,
                           {},
                           mask_geometry_,
                           [&](const dynamic_geometry& geometry, const std::shared_ptr<material>& drawn)
                           {
                               program->begin();
                               gfx::set_world_transform(math::value_ptr(world));
                               if(bind_dynamic_geometry(geometry))
                               {
                                   // A material that moves its vertices is outlined where it draws them.
                                   auto* moved = drawn ? moved_vertex_programs_.begin_moved_vertices(
                                                             *drawn,
                                                             graph_material_programs::get_position_only_variant(false),
                                                             outline_mask_fragment_shader_,
                                                             origin)
                                                       : nullptr;
                                   // Both sides: a strip is a sheet.
                                   bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                                   bgfx::submit(view, moved != nullptr ? moved->native_handle() : program->native_handle(), 0, BGFX_DISCARD_ALL);
                                   is_drawn = true;
                               }
                               program->end();
                           });
    return is_drawn;
}

auto gizmos_renderer::draw_selection_mask_pass(rtti::context& ctx,
                                               const camera& camera,
                                               const unravel::camera& culling_camera,
                                               const gfx::frame_buffer::ptr& selection_mask) -> bool
{
    auto& em = ctx.get_cached<editing_manager>();
    const auto& proj = camera.get_projection();
    moved_vertex_programs_.release_unused();

    gfx::render_pass pass("Gizmos/Selection Mask Pass");
    pass.bind(selection_mask.get());
    camera.set_pass_view_proj(pass, proj);

    bgfx::setViewClear(pass.id,
                       BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH,
                       0x00000000, // clear R8 to zero
                       gfx::camera_far_depth,
                       0);

    bool any_drawn = false;
    for(auto& obj : em.get_selections())
    {
        if(obj.type() == entt::resolve<entt::handle>())
        {
            auto e = obj.cast<entt::handle>();
            if(!e.valid())
            {
                continue;
            }
            auto transform_comp = e.try_get<transform_component>();

            if(!transform_comp)
            {
                continue;
            }
            const auto& world_transform = transform_comp->get_transform_global();

            any_drawn |= draw_dynamic_renderer_mask(e, camera, pass.id);

            if(auto model_comp = e.try_get<model_component>())
            {
                auto& model = model_comp->get_drawn_model();
                if(!model.is_valid())
                {
                    continue;
                }

                auto& current_lod_data = model_comp->get_lod_data_for_camera(culling_camera, gfx::get_render_frame());

                auto lod = model.get_lod(current_lod_data.current_lod_index);
                if(!lod)
                {
                    continue;
                }

                // Test against the pose-aware world AABB (tracks node/bone animation),
                // never the bind-pose mesh bounds.
                if(!camera.get_frustum().test_aabb(model_comp->get_world_bounds()))
                {
                    continue;
                }

                const auto& submesh_transforms = model_comp->get_submesh_transforms();
                const auto& skinning_transforms = model_comp->get_skinning_transforms();

                model::submit_callbacks callbacks;
                callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
                {
                    auto& prog =
                        submit_params.skinned ? outline_mask_program_skinned_.program : outline_mask_program_.program;
                    prog->begin();
                };
                callbacks.setup_params_per_instance = [&](const model::submit_callbacks::params& submit_params)
                {
                    auto& prog =
                        submit_params.skinned ? outline_mask_program_skinned_.program : outline_mask_program_.program;
                };
                callbacks.setup_params_per_submesh =
                    [&](const model::submit_callbacks::params& submit_params, const material& mat)
                {
                    auto& prog =
                        submit_params.skinned ? outline_mask_program_skinned_.program : outline_mask_program_.program;
                    auto* moved = moved_vertex_programs_.begin_moved_vertices(mat,
                                                                              graph_material_programs::get_position_only_variant(submit_params.skinned),
                                                                              outline_mask_fragment_shader_,
                                                                              camera.get_position());
                    bgfx::submit(pass.id,
                                 moved != nullptr ? moved->native_handle() : prog->native_handle(),
                                 0,
                                 submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL);
                };
                callbacks.setup_end = [&](const model::submit_callbacks::params& submit_params)
                {
                    auto& prog =
                        submit_params.skinned ? outline_mask_program_skinned_.program : outline_mask_program_.program;
                    prog->end();
                };

                model.submit(world_transform,
                             submesh_transforms,
                             skinning_transforms,
                             current_lod_data.current_lod_index,
                             callbacks,
                             nullptr,
                             nullptr,
                             model_comp->get_submit_extras());

                any_drawn = true;
            }
        }
    }

    return any_drawn;
}

void gizmos_renderer::draw_selection_wireframe_pass(rtti::context& ctx,
                                                    const camera& camera,
                                                    const unravel::camera& culling_camera,
                                                    const gfx::frame_buffer::ptr& obuffer)
{
    const bool non_skinned_ready = wireframe_program_.program && wireframe_program_.program->is_valid();
    const bool skinned_ready = wireframe_program_skinned_.program && wireframe_program_skinned_.program->is_valid();
    if(!non_skinned_ready && !skinned_ready)
    {
        return;
    }

    auto& em = ctx.get_cached<editing_manager>();
    const auto& proj = camera.get_projection();

    gfx::render_pass pass("Gizmos/Selection Wireframe Pass");
    pass.bind(obuffer.get());
    // Offsets from the camera, as the scene's depth was drawn (camera::set_pass_view_proj).
    camera.set_pass_view_proj(pass, proj);

    // Overlay renders on top of the color buffer using alpha blending. Depth
    // test is enabled so parts of the mesh occluded by the scene are hidden.
    const uint64_t state = 0
        | BGFX_STATE_WRITE_RGB
        | BGFX_STATE_WRITE_A
        | gfx::depth_test_nearer_or_equal
        | BGFX_STATE_MSAA
        | BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA);

    for(const auto& obj : em.get_selections())
    {
        if(obj.type() != entt::resolve<entt::handle>())
        {
            continue;
        }

        auto e = obj.cast<entt::handle>();
        if(!e.valid())
        {
            continue;
        }

        auto* transform_comp = e.try_get<transform_component>();
        auto* model_comp = e.try_get<model_component>();
        if(!transform_comp || !model_comp)
        {
            continue;
        }

        auto& mdl = model_comp->get_drawn_model();
        if(!mdl.is_valid())
        {
            continue;
        }

        auto& lod_data = model_comp->get_lod_data_for_camera(culling_camera, gfx::get_render_frame());
        auto lod = mdl.get_lod(lod_data.current_lod_index);
        if(!lod)
        {
            continue;
        }

        const auto& mesh_ptr = lod.get();
        if(!mesh_ptr)
        {
            continue;
        }

        const auto& world_transform = transform_comp->get_transform_global();
        // Pose-aware world AABB - bind-pose mesh bounds don't track node/bone animation.
        if(!camera.get_frustum().test_aabb(model_comp->get_world_bounds()))
        {
            continue;
        }

        const auto& submesh_transforms = model_comp->get_submesh_transforms();
        const auto& skinning_transforms = model_comp->get_skinning_transforms();

        // Pack shader parameters. Layout:
        //   u_wf_params[0].xyz  = color rgb
        //   u_wf_params[0].w    = opacity
        //   u_wf_params[1].x    = thickness (pixels)
        //   u_wf_params[1].y    = stride of the positions buffer (stage 2) in floats
        //   u_wf_params[1].z    = position offset in the positions buffer in floats
        //   u_wf_params[1].w    = index buffer starting offset (in indices) - per submesh
        //   u_wf_params[2].x    = bone weight offset in floats  (skinned only)
        //   u_wf_params[2].y    = bone indices offset in floats (skinned only)
        //   u_wf_params[2].z    = stride of the mesh's vertex buffer (stage 0) in floats (skinned only)
        // A morphed model's positions come from its deform stream, so the wireframe follows its shape.
        std::array<math::vec4, 3> params;
        params[0] = em.gizmos.selection_wireframe_color;
        params[1] = math::vec4(em.gizmos.selection_wireframe_thickness, 0.0f, 0.0f, 0.0f);
        params[2] = math::vec4(0.0f, 0.0f, 0.0f, 0.0f);

        model::submit_vertex_pulling_callbacks callbacks;

        callbacks.setup_begin = [&](const model::submit_vertex_pulling_callbacks::params& info)
        {
            auto& prog = info.skinned ? wireframe_program_skinned_.program : wireframe_program_.program;
            if(prog)
            {
                prog->begin();
            }
        };

        callbacks.setup_params_per_instance = [&](const model::submit_vertex_pulling_callbacks::params& info)
        {
            params[1].y = static_cast<float>(info.position_stride_floats);
            params[1].z = static_cast<float>(info.position_offset_floats);
            if(info.skinned)
            {
                params[2].x = static_cast<float>(info.weight_offset_floats);
                params[2].y = static_cast<float>(info.indices_offset_floats);
                params[2].z = static_cast<float>(info.vertex_stride_floats);
            }
        };

        callbacks.setup_params_per_submesh = [&](const model::submit_vertex_pulling_callbacks::params& info)
        {
            auto& wf_prog = info.skinned ? wireframe_program_skinned_ : wireframe_program_;
            params[1].w = static_cast<float>(info.index_start);
            gfx::set_uniform(wf_prog.u_wf_params, params.data(), 3);

            // Six vertices per triangle edge; three edges per triangle.
            bgfx::setVertexCount(info.index_count * 6u);
            bgfx::setState(state | get_cull_state(cull_type::counter_clockwise, info.mirrored));
            bgfx::submit(pass.id, wf_prog.program->native_handle());
        };

        callbacks.setup_end = [&](const model::submit_vertex_pulling_callbacks::params& info)
        {
            auto& prog = info.skinned ? wireframe_program_skinned_.program : wireframe_program_.program;
            if(prog)
            {
                prog->end();
            }
        };

        mdl.submit_for_vertex_pulling(world_transform.get_matrix(),
                                      submesh_transforms,
                                      skinning_transforms,
                                      lod_data.current_lod_index,
                                      callbacks,
                                      nullptr,
                                      nullptr,
                                      model_comp->get_submit_extras());
    }
}

void gizmos_renderer::draw_outline_pass(const gfx::frame_buffer::ptr& selection_mask,
                                        const gfx::frame_buffer::ptr& obuffer,
                                        gfx::dd_raii& dd)
{
    auto size = obuffer->get_size();

    outline_program_.program->begin();

    // Bind the selection mask (R8) to sampler slot 0
    gfx::set_texture(outline_program_.s_tex, 0, selection_mask);

    float thickness = 3.0f;
    // Compute inverse-pixel dims:
    float data[4] = {1.0f / float(size.width), 1.0f / float(size.height), thickness, 0.0f};
    gfx::set_uniform(outline_program_.u_data, data);

    // Outline color uniform:
    float outline_color[4] = {1.0f, 0.5f, 0.2f, 1.0f};
    gfx::set_uniform(outline_program_.u_outline_color, outline_color);

    // Draw a full-screen quad
    auto topology = gfx::clip_quad(0.0f);

    // Alpha-blend the outline over existing scene
    bgfx::setState(topology | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_BLEND_ALPHA);

    bgfx::submit(dd.view, outline_program_.program->native_handle());

    outline_program_.program->end();
}

auto shows_billboard(const decal_component& decal) -> bool
{
    return !decal.is_transient;
}

void gizmos_renderer::draw_icon_gizmos(rtti::context& ctx, scene& scn, const camera& camera, gfx::dd_raii& dd)
{
    auto& em = ctx.get_cached<editing_manager>();

    hpp::for_each_tuple_type<billboard_components>(
        [&](auto index)
        {
            using type_t = std::tuple_element_t<decltype(index)::value, billboard_components>;

            if(!em.billboard_data.is_shown<type_t>())
            {
                return;
            }

            scn.registry->view<type_t>().each(
                [&](auto e, auto&& comp)
                {
                    if(!shows_billboard(comp))
                    {
                        return;
                    }
                    auto entity = scn.create_handle(e);
                    entt::meta_any s = entity;
                    draw_gizmo_billboard_var(ctx, s, camera, dd);
                });
        });
}

auto gizmos_renderer::deinit(rtti::context& ctx) -> bool
{
    outline_mask_program_ = {};
    outline_mask_program_skinned_ = {};
    outline_program_ = {};
    wireframe_program_ = {};
    wireframe_program_skinned_ = {};
    grid_program_ = {};
    return true;
}
} // namespace unravel
