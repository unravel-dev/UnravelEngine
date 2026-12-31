#include "occlusion_pyramid.h"

#include <engine/rendering/default_textures.h>

#include <array>

namespace unravel
{
namespace
{

/// The stage and the vectors of occlusion.sh.
constexpr uint8_t occlusion_pyramid_stage = 7;
constexpr uint16_t occlusion_vectors = 7;

} // namespace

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
