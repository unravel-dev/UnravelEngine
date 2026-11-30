#include "pipeline_internal.h"

#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/model.h>
#include <graphics/utils/bgfx_utils.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace unravel
{
namespace rendering
{

namespace
{
/// How far in front of a frame its camera sits, in radii of the bounds sphere: far enough that the near-camera dither
/// of the G-buffer shader never fires.
constexpr float IMPOSTOR_FAR_EYE_RADII = 1000.0f;

/// The three readbacks of one bake, gathered until the last lands.
struct impostor_bake_gather
{
    impostor_bake_result result;
    uint32_t landed = 0;
    std::function<void(impostor_bake_result&&)> on_done;
    /// The targets, held until the readbacks are copied.
    std::vector<gfx::texture::ptr> held;
};

/// The material @p request draws slot @p slot with: null for a slot it skips or a forward material, which no G-buffer
/// holds.
auto get_bake_material(const impostor_bake_request& request, uint32_t slot) -> const material*
{
    const auto* mat = slot < request.materials.size() ? request.materials[slot].get() : nullptr;
    return mat != nullptr && is_material_drawn_in(*mat, model_material_pass::deferred, nullptr) ? mat : nullptr;
}
} // namespace

auto get_impostor_frame_texels(uint32_t frames, uint32_t frame_size) -> uint32_t
{
    return std::min(std::max(frame_size, 1u), IMPOSTOR_MAX_ATLAS_SIZE / std::max(frames, 1u));
}

auto make_impostor_frame_view_proj(const math::vec3& center,
                                   float radius,
                                   const math::vec3& direction,
                                   const math::uvec2& frame,
                                   uint32_t frames) -> math::mat4
{
    const auto basis = get_foliage_impostor_basis(direction);
    // The frame's clip space: x along right, y along up, both over the radius; depth 0 at the sphere's front, 1 at its
    // back. The transform also places the frame in its tile of the atlas, the first row at the top.
    const float scale = 1.0f / float(frames);
    const float offset_x = (2.0f * float(frame.x) + 1.0f) * scale - 1.0f;
    const float offset_y = 1.0f - (2.0f * float(frame.y) + 1.0f) * scale;
    const math::vec3 row_x = basis.right / radius * scale;
    const math::vec3 row_y = basis.up / radius * scale;
    const math::vec3 row_z = basis.forward / (2.0f * radius);
    math::mat4 m(0.0f);
    for(int c = 0; c < 3; ++c)
    {
        m[c][0] = row_x[c];
        m[c][1] = row_y[c];
        m[c][2] = row_z[c];
    }
    m[3][0] = -math::dot(center, row_x) + offset_x;
    m[3][1] = -math::dot(center, row_y) + offset_y;
    m[3][2] = (radius - math::dot(center, basis.forward)) / (2.0f * radius);
    m[3][3] = 1.0f;
    return m;
}

auto deferred::is_impostor_bake_ready(const impostor_bake_request& request) -> bool
{
    auto& program = card_capture_program_;
    if(impostor_bake_program_)
    {
        impostor_bake_program_->set_wanted(true);
    }
    const bool has_programs = program.program && program.program->is_valid() && impostor_bake_program_ && impostor_bake_program_->is_valid();
    if(!request.mesh_ptr || !has_programs)
    {
        return false;
    }
    // Every graph material's capture program must build first, or the atlas would show the stand-in surface.
    for(uint32_t slot = 0; slot < uint32_t(request.materials.size()); ++slot)
    {
        const auto* mat = get_bake_material(request, slot);
        const auto* graph = mat != nullptr ? get_g_buffer_graph(*mat) : nullptr;
        if(graph == nullptr)
        {
            continue;
        }
        auto* graph_program = graph_material_programs_.begin(*graph, program.vertex_variant, program.graph_fragment_variant);
        if(graph_program == nullptr)
        {
            return false;
        }
        graph_program->end();
    }
    return true;
}

auto deferred::bake_impostor(const impostor_bake_request& request, std::function<void(impostor_bake_result&&)> on_done) -> bool
{
    if(!is_impostor_bake_ready(request))
    {
        return false;
    }
    const uint32_t frames = request.layout.frames;
    const uint32_t size = frames * get_impostor_frame_texels(frames, request.frame_size);
    if(size == 0)
    {
        return false;
    }
    const auto& bounds = request.mesh_ptr->get_bounds();
    const math::vec3 center = bounds.get_center();
    const float radius = std::max(math::length(bounds.get_extents()), 1e-4f);

    // The G-buffer program's four targets (EncodeGBuffer), and the depth: the base colour as sRGB bytes and the normal
    // in half floats as a view's G-buffer holds them; the light target, which the atlases leave out, in bytes.
    const auto make_target = [size](bgfx::TextureFormat::Enum format, uint64_t flags = 0)
    {
        return std::make_shared<gfx::texture>(uint16_t(size),
                                              uint16_t(size),
                                              false,
                                              1,
                                              format,
                                              BGFX_TEXTURE_RT | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP | flags);
    };
    std::vector<gfx::texture::ptr> capture = {make_target(bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_SRGB),
                                              make_target(bgfx::TextureFormat::RGBA16F),
                                              make_target(bgfx::TextureFormat::RGBA8),
                                              make_target(bgfx::TextureFormat::RGBA8),
                                              make_target(bgfx::TextureFormat::D32F)};
    std::vector<gfx::texture::ptr> atlases = {make_target(bgfx::TextureFormat::RGBA8),
                                              make_target(bgfx::TextureFormat::RGBA8),
                                              make_target(bgfx::TextureFormat::RGBA8)};
    for(const auto& target : capture)
    {
        if(!target->is_valid())
        {
            return false;
        }
    }
    auto capture_target = std::make_shared<gfx::frame_buffer>(capture);
    auto atlas_target = std::make_shared<gfx::frame_buffer>(atlases);

    // Every frame in one pass: each draw's transform places it in its tile, which holds the whole bounds sphere, so
    // nothing of a frame reaches its neighbours.
    auto& program = card_capture_program_;
    const math::vec2 clip_planes(radius, 3.0f * radius);
    const math::vec3 lod_params(0.0f, -1.0f, 1.0f);
    const math::mat4 identity(1.0f);
    gfx::render_pass capture_pass("Foliage/Impostor Capture");
    capture_pass.bind(capture_target.get());
    capture_pass.clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x00000000, 1.0f, 0);
    const uint32_t lod = 0;
    const uint32_t submesh_count = uint32_t(request.mesh_ptr->get_submeshes_count(lod));
    // Each submesh at its node, in the mesh's root space where its bounds are.
    std::vector<math::mat4> nodes;
    for(const auto& node : request.mesh_ptr->get_submesh_node_transforms(lod))
    {
        nodes.push_back(node.get_matrix());
    }
    for(uint32_t y = 0; y < frames; ++y)
    {
        for(uint32_t x = 0; x < frames; ++x)
        {
            const math::vec3 direction = get_foliage_impostor_frame_direction(request.layout, math::ivec2(int(x), int(y)));
            const math::mat4 view_proj = make_impostor_frame_view_proj(center, radius, direction, math::uvec2(x, y), frames);
            const math::vec3 eye = center + direction * (radius * IMPOSTOR_FAR_EYE_RADII);
            for(uint32_t s = 0; s < submesh_count; ++s)
            {
                const auto* submesh = request.mesh_ptr->get_submesh(s, lod);
                const auto* mat = submesh != nullptr ? get_bake_material(request, submesh->data_group_id) : nullptr;
                if(mat == nullptr)
                {
                    continue;
                }
                program.program->begin();
                gfx::set_uniform(program.u_card_capture_view_proj, view_proj);
                gfx::set_uniform(program.u_card_capture_clip, math::vec4(1.0f, 0.0f, 0.0f, 0.0f));
                gfx::set_uniform(program.u_camera_wpos, math::vec4(eye, 0.0f));
                gfx::set_uniform(program.u_camera_clip_planes, clip_planes);
                gfx::set_uniform(program.u_lod_params, lod_params);
                gfx::set_world_transform(s < nodes.size() ? &nodes[s] : &identity);
                request.mesh_ptr->bind_render_buffers_for_submesh(submesh, lod);
                const auto handle = submit_geometry_material(program, *mat);
                // Both faces, with standard depth: the frame's own projection, whatever the cameras use.
                const uint64_t state = (mat->get_render_states(true, true, true) & ~(BGFX_STATE_DEPTH_TEST_MASK | BGFX_STATE_CULL_MASK)) |
                                       BGFX_STATE_DEPTH_TEST_LESS;
                bgfx::setState(state);
                bgfx::submit(capture_pass.id, handle);
                program.program->end();
            }
        }
    }

    // The G-buffer into the impostor's atlases.
    gfx::render_pass convert_pass("Foliage/Impostor Atlases");
    convert_pass.bind(atlas_target.get());
    convert_pass.clear(BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    if(!impostor_bake_program_->begin())
    {
        return false;
    }
    gfx::set_texture(s_impostor_capture_color_, 0, capture[0]);
    gfx::set_texture(s_impostor_capture_normal_, 1, capture[1]);
    gfx::set_texture(s_impostor_capture_subsurface_, 2, capture[3]);
    gfx::set_texture(s_impostor_capture_depth_, 3, capture[4]);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::submit(convert_pass.id, impostor_bake_program_->native_handle());
    impostor_bake_program_->end();

    // Read the three atlases back; the last to land hands them on.
    auto gather = std::make_shared<impostor_bake_gather>();
    gather->result.size = size;
    gather->on_done = std::move(on_done);
    gather->held = capture;
    gather->held.insert(gather->held.end(), atlases.begin(), atlases.end());
    gfx::render_pass read_pass("Foliage/Impostor Readback");
    for(size_t i = 0; i < atlases.size(); ++i)
    {
        const bool is_read = readTexture(read_pass.id,
                                         atlases[i]->native_handle(),
                                         size,
                                         size,
                                         [gather, i](ReadbackImage&& image)
                                         {
                                             auto& out = i == 0 ? gather->result.color : i == 1 ? gather->result.normal : gather->result.subsurface;
                                             out = std::move(image.pixels);
                                             if(++gather->landed == 3)
                                             {
                                                 gather->held.clear();
                                                 if(gather->on_done)
                                                 {
                                                     gather->on_done(std::move(gather->result));
                                                 }
                                             }
                                         });
        if(!is_read)
        {
            return false;
        }
    }
    return true;
}

} // namespace rendering
} // namespace unravel
