#pragma once

#include "gizmos/gizmos.h"
#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <editor/editing/editing_manager.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/ecs.h>
#include <engine/rendering/dynamic_geometry/dynamic_geometry.h>
#include <engine/rendering/material_graph/graph_material_programs.h>

namespace unravel
{
class camera;
class gpu_program;
class gizmos_renderer
{
public:
    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Draws the gizmos over the image of @p camera_entity, which was culled for @p culling_camera: its levels of detail are
    /// the ones the image shows, and its view is outlined when it is another camera.
    void on_frame_render(rtti::context& ctx,
                         scene& scn,
                         entt::handle camera_entity,
                         const camera& culling_camera,
                         dd_2d_raii& dd_2d);

private:
    void draw_grid(const camera& cam,
                   const gfx::frame_buffer::ptr& output,
                   const gfx::texture::ptr& scene_depth,
                   const view_grid& grid);
    void draw_selection_gizmos(rtti::context& ctx, const camera& camera, gfx::dd_raii& dd, dd_2d_raii& dd_2d);
    void draw_icon_gizmos(rtti::context& ctx, scene& scn, const camera& camera, gfx::dd_raii& dd);
    auto draw_selection_mask_pass(rtti::context& ctx,
                                  const camera& cam,
                                  const camera& culling_camera,
                                  const gfx::frame_buffer::ptr& selection_mask) -> bool;
    /// Draws what the Line and the Trail of @p entity draw into the selection mask in @p view. False when it has
    /// neither in view.
    auto draw_dynamic_renderer_mask(entt::handle entity, const camera& camera, bgfx::ViewId view) -> bool;
    void draw_outline_pass(const gfx::frame_buffer::ptr& selection_mask, const gfx::frame_buffer::ptr& obuffer, gfx::dd_raii& dd);
    void draw_selection_wireframe_pass(rtti::context& ctx,
                                       const camera& cam,
                                       const camera& culling_camera,
                                       const gfx::frame_buffer::ptr& obuffer);
    ///
    struct wireframe_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_wf_params, "u_wf_params", bgfx::UniformType::Vec4, 3);
        }

        gfx::program::uniform_ptr u_wf_params;
        std::unique_ptr<gpu_program> program;

    } wireframe_program_, wireframe_program_skinned_;

    struct grid_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_depth, "s_depth", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_params, "u_params", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_depth_size, "u_depth_size", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_depth_view_proj, "u_depth_view_proj", bgfx::UniformType::Mat4);
        }

        gfx::program::uniform_ptr s_depth;
        gfx::program::uniform_ptr u_params;
        gfx::program::uniform_ptr u_depth_size;
        gfx::program::uniform_ptr u_depth_view_proj;

        std::unique_ptr<gpu_program> program;

    } grid_program_;

    struct flat_to_r_program : uniforms_cache
    {
        void cache_uniforms()
        {
        }
        std::unique_ptr<gpu_program> program;

    } outline_mask_program_, outline_mask_program_skinned_;

    /// The selection mask of graph materials whose World Position Offset moves their vertices: their own vertex shader
    /// with the mask's fragment shader, so the outline follows the moved surface.
    graph_material_programs moved_vertex_programs_;
    /// Scratch of draw_dynamic_renderer_mask: it keeps its memory between frames.
    dynamic_geometry mask_geometry_;
    asset_handle<gfx::shader> outline_mask_fragment_shader_;

    struct outline_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_tex, "s_tex", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_data, "u_data", bgfx::UniformType::Vec4);
            cache_uniform(program.get(), u_outline_color, "u_outline_color", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr s_tex;
        gfx::program::uniform_ptr u_data;
        gfx::program::uniform_ptr u_outline_color;

        std::unique_ptr<gpu_program> program;

    } outline_program_;

    void resize_selection_mask_rt(uint16_t width, uint16_t height)
    {
        if(selection_mask_ && selection_mask_->get_size().width == width &&
           selection_mask_->get_size().height == height)
        {
            return;
        }

        auto tex = std::make_shared<gfx::texture>(width,
                                                  height,
                                                  false, // no mip
                                                  1,     // single layer
                                                  bgfx::TextureFormat::R8,
                                                  BGFX_TEXTURE_RT);

        std::vector<gfx::texture::ptr> attachments{tex};
        selection_mask_ = std::make_shared<gfx::frame_buffer>(attachments);
    }

    gfx::frame_buffer::ptr selection_mask_;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};
} // namespace unravel
