#pragma once

#include <engine/assets/asset_handle.h>
#include <engine/engine_export.h>
#include <graphics/texture.h>

#include <cstdint>
#include <memory>
#include <string>

namespace unravel
{

/// The image a camera writes into its render texture.
enum class render_texture_image : std::uint8_t
{
    /// The camera's finished picture: after exposure, tone mapping, its post-process materials and its anti-aliasing,
    /// what the screen would show.
    final_image,
    /// The light the camera sees, after its anti-aliasing and before exposure, bloom, tone mapping and post-process
    /// materials: linear light in a float format without alpha, for a material's emissive (a monitor, a mirror) that
    /// the camera looking at it exposes and tone maps once, with the rest of its scene.
    scene_light,
};

/// How readers filter a render texture between its pixels.
enum class render_texture_filter : std::uint8_t
{
    /// Blends neighbouring pixels.
    linear,
    /// Takes the nearest pixel: hard edges, for pixel art.
    point,
};

/**
 * @brief What a Render Texture asset (`.rtex`) holds: a texture a camera renders into, described by its size, the
 * image it holds and how it is filtered.
 *
 * It loads as an asset_handle<gfx::texture>, so materials, material instances, UI images and scripts take it as any
 * texture. Its pixels are never saved: a camera whose Target it is fills them.
 */
struct render_texture_desc
{
    /// The smallest side a render texture has.
    static constexpr std::uint32_t MIN_SIZE = 1;
    /// The size of a new render texture.
    static constexpr std::uint32_t DEFAULT_SIZE = 512;

    /// Width in pixels.
    std::uint32_t width{DEFAULT_SIZE};
    /// Height in pixels.
    std::uint32_t height{DEFAULT_SIZE};
    /// The image a camera writes into it.
    render_texture_image image{render_texture_image::final_image};
    /// How readers filter it.
    render_texture_filter filter{render_texture_filter::linear};

    auto operator==(const render_texture_desc& other) const -> bool = default;
};

/// Whether @p extension (ex::get_render_texture_format(), lower case) is the extension of a Render Texture asset.
ENGINE_EXPORT auto is_render_texture_extension(const std::string& extension) -> bool;

/// Whether the asset at @p key (a path or protocol key) is a Render Texture asset.
ENGINE_EXPORT auto is_render_texture_key(const std::string& key) -> bool;

/**
 * @brief The size @p desc renders at: its own, within 1 and the largest texture the device makes.
 */
ENGINE_EXPORT auto get_render_texture_size(const render_texture_desc& desc) -> usize32_t;

/**
 * @brief Makes the texture a camera renders into for @p desc, with no mips and clamped at its edges: for Final, RGBA8
 * with an sRGB view; for Scene Light, RG11B10F as the pipeline's light targets are, or RGBA16F on a device that cannot
 * render to it.
 *
 * A material reads either as light: Final decoded from sRGB as a colour texture tagged sRGB is, Scene Light as it is.
 * The UI and the editor encode what they read of an sRGB texture back to display values; Scene Light they show as it
 * is stored. The GPU writes it, so paging leaves it resident.
 * @return The texture, or null when the device could not make it.
 */
ENGINE_EXPORT auto make_render_texture(const render_texture_desc& desc) -> std::shared_ptr<gfx::texture>;

/**
 * @brief Whether @p tex is a texture a camera can render into: a 2D render target in a colour format, such as the
 * textures make_render_texture() makes.
 */
ENGINE_EXPORT auto is_render_texture(const gfx::texture& tex) -> bool;

/**
 * @brief The texture of @p handle once it has loaded and is a render texture: null while it loads, after a failed
 * load, for an image texture and for no texture at all. Starts the load of a handle that has not loaded.
 */
ENGINE_EXPORT auto get_loaded_render_texture(const asset_handle<gfx::texture>& handle) -> gfx::texture::ptr;

/**
 * @brief The image a camera writes into @p tex, a render texture: Scene Light into a float one, Final into any other.
 */
ENGINE_EXPORT auto get_render_texture_image(const gfx::texture& tex) -> render_texture_image;

/**
 * @brief Whether a read of @p tex returns linear light, which a display shows encoded: a texture with an sRGB view,
 * which the GPU decodes, or a Scene Light render texture. The UI and the editor encode such texels for display.
 */
ENGINE_EXPORT auto is_read_as_light(const gfx::texture& tex) -> bool;

/**
 * @brief Whether @p tex holds premultiplied alpha: a render texture, whose camera writes it so (a Transparent
 * background); where the alpha is 1, as every other camera writes it, straight and premultiplied are the same.
 */
ENGINE_EXPORT auto holds_premultiplied_alpha(const gfx::texture& tex) -> bool;

} // namespace unravel
