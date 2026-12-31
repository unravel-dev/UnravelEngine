#include "occlusion_pyramid.h"

#include <engine/rendering/default_textures.h>

#include <graphics/graphics.h>

namespace unravel
{
namespace
{

/// The stage and the vectors of occlusion.sh.
constexpr uint8_t occlusion_pyramid_stage = 7;
constexpr uint16_t occlusion_vectors = 7;

} // namespace

auto build_occlusion_pyramid(hiz_pass& pass,
                             gfx::render_view& rview,
                             const occlusion_source& source,
                             const gfx::texture::ptr& texture,
                             const std::array<bgfx::ViewId, 2>& views) -> occlusion_pyramid
{
    hiz_pass::run_params params;
    params.depth_buffer = source.depth;
    params.output_hiz = texture;
    params.holds = source.is_standard_depth ? hiz_pass::reduction::farthest_of_standard_depth : hiz_pass::reduction::farthest;
    params.views = views;
    if(!pass.run(rview, params))
    {
        return {};
    }
    occlusion_pyramid pyramid{.texture = texture, .view_proj = source.view_proj, .eye = source.eye, .frame = gfx::get_render_frame()};
    // The depths are reversed as they are read, and what is tested against them with this: z = w - z.
    for(int column = 0; source.is_standard_depth && column < 4; ++column)
    {
        pyramid.view_proj[column][2] = pyramid.view_proj[column][3] - pyramid.view_proj[column][2];
    }
    return pyramid;
}

void occlusion_uniforms::cache_uniforms()
{
    cache_uniform(nullptr, u_occlusion, "u_occlusion", bgfx::UniformType::Vec4, occlusion_vectors);
    cache_uniform(nullptr, s_occlusion_pyramid, "s_occlusion_pyramid", bgfx::UniformType::Sampler);
}

void occlusion_uniforms::bind(const occlusion_pyramid* pyramid, const math::vec3& origin) const
{
    // Without mips it hides nothing.
    std::array<math::vec4, occlusion_vectors> values{};
    if(pyramid != nullptr)
    {
        const math::mat4 rows = math::transpose(pyramid->view_proj);
        for(int i = 0; i < 4; ++i)
        {
            values[size_t(i)] = rows[i];
            values[4][i] = math::length(math::vec3(rows[i]));
        }
        const auto& info = pyramid->texture->info;
        values[5] = math::vec4(origin - pyramid->eye, 0.0f);
        values[6] = math::vec4(float(info.width), float(info.height), float(info.numMips), 0.0f);
    }
    gfx::set_texture(s_occlusion_pyramid,
                     occlusion_pyramid_stage,
                     pyramid != nullptr ? pyramid->texture : default_textures::get().black_texture());
    gfx::set_uniform(u_occlusion, values.data(), occlusion_vectors);
}

} // namespace unravel
