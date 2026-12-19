#include "render_texture.h"

#include <engine/assets/impl/asset_extensions.h>
#include <graphics/device_caps.h>
#include <graphics/format.h>

#include <bimg/bimg.h>
#include <filesystem/filesystem.h>
#include <string_utils/utils.h>

#include <algorithm>

namespace unravel
{

auto is_render_texture_extension(const std::string& extension) -> bool
{
    return extension == ex::get_render_texture_format();
}

auto is_render_texture_key(const std::string& key) -> bool
{
    return is_render_texture_extension(string_utils::to_lower(fs::path(key).extension().string()));
}

namespace
{
/// The format Scene Light is stored in: half the memory of RGBA16F, and no alpha for temporal AA's data to leave in it.
/// Every device the renderer starts on renders to RGBA16F.
auto get_scene_light_format() -> bgfx::TextureFormat::Enum
{
    const bool renders_packed = gfx::get_device_caps().can_render_to(bgfx::TextureFormat::RG11B10F);
    return renders_packed ? bgfx::TextureFormat::RG11B10F : bgfx::TextureFormat::RGBA16F;
}
} // namespace

auto get_render_texture_size(const render_texture_desc& desc) -> usize32_t
{
    // Before the device is known (a test without a renderer), the largest side bgfx's 16-bit sizes hold.
    const std::uint32_t device_max = gfx::get_device_caps().max_texture_size;
    const std::uint32_t max_size = device_max > 0 ? device_max : 0xFFFFu;
    const auto clamp_side = [max_size](std::uint32_t side)
    {
        return std::clamp(side, render_texture_desc::MIN_SIZE, max_size);
    };
    return {clamp_side(desc.width), clamp_side(desc.height)};
}

auto make_render_texture(const render_texture_desc& desc) -> std::shared_ptr<gfx::texture>
{
    const std::uint64_t filter =
        desc.filter == render_texture_filter::point ? BGFX_SAMPLER_POINT : std::uint64_t(BGFX_SAMPLER_NONE);
    const bool is_scene_light = desc.image == render_texture_image::scene_light;
    const gfx::texture_desc texture_desc{
        .size = get_render_texture_size(desc),
        .format = is_scene_light ? get_scene_light_format() : bgfx::TextureFormat::RGBA8,
        .flags = BGFX_TEXTURE_RT | (is_scene_light ? 0 : BGFX_TEXTURE_SRGB) | BGFX_SAMPLER_UVW_CLAMP | filter,
    };
    auto texture = std::make_shared<gfx::texture>(texture_desc);
    if(!texture->is_valid())
    {
        return nullptr;
    }
    return texture;
}

auto is_render_texture(const gfx::texture& tex) -> bool
{
    if(!tex.is_render_target() || tex.get_desc().kind != gfx::texture_kind::tex_2d || tex.info.numLayers > 1)
    {
        return false;
    }
    return !bimg::isDepth(static_cast<bimg::TextureFormat::Enum>(tex.info.format));
}

auto get_loaded_render_texture(const asset_handle<gfx::texture>& handle) -> gfx::texture::ptr
{
    if(!handle.is_valid())
    {
        return nullptr;
    }
    auto texture = handle.try_get();
    // Null while it loads; the empty texture when its load failed.
    if(!texture || asset_handle<gfx::texture>::is_empty(texture) || !is_render_texture(*texture))
    {
        return nullptr;
    }
    return texture;
}

auto get_render_texture_image(const gfx::texture& tex) -> render_texture_image
{
    const bool is_float = gfx::is_float_format(static_cast<bgfx::TextureFormat::Enum>(tex.info.format));
    return is_float ? render_texture_image::scene_light : render_texture_image::final_image;
}

auto is_read_as_light(const gfx::texture& tex) -> bool
{
    return tex.is_srgb() || (is_render_texture(tex) && get_render_texture_image(tex) == render_texture_image::scene_light);
}

auto holds_premultiplied_alpha(const gfx::texture& tex) -> bool
{
    return is_render_texture(tex);
}

} // namespace unravel
