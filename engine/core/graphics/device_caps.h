#pragma once

#include <bgfx/bgfx.h>
#include <hpp/string_view.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gfx
{

/// The shape of a texture a shader writes or a pass renders to.
enum class texture_dimension : std::uint8_t
{
    two_d,
    three_d,
    cube,
};

/**
 * @brief What the running device lets the engine use: the backend capabilities its features depend on, taken
 * once after the backend starts.
 *
 * Features decide from this snapshot, never from bgfx::getCaps directly, so a simulated device
 * (@ref set_device_caps_mask) reaches every decision the real one would.
 */
struct device_caps
{
    bgfx::RendererType::Enum renderer{bgfx::RendererType::Noop};
    std::uint16_t vendor_id{};
    std::uint16_t device_id{};
    /// Compute shaders.
    bool has_compute{};
    /// Indirect draws (on Vulkan: multi-draw indirect and a first instance in the arguments).
    bool has_draw_indirect{};
    /// Indirect draws whose arguments start at an instance other than the first. OpenGL ES has none, and a WebGPU device
    /// has them as a feature it may lack.
    bool has_indirect_first_instance{};
    /// One call may take several indirect draws whose arguments a compute shader wrote in the same frame. Intel's Vulkan
    /// driver on Linux prepares such draws ahead with a shader of its own, which reads the arguments at the wrong time:
    /// draws go missing and the GPU can hang. It draws a single one from its arguments directly.
    bool has_reliable_multi_draw{};
    /// Indirect compute dispatches.
    bool has_dispatch_indirect{};
    /// Read-write images in formats other than the 32-bit single-channel ones.
    bool has_image_read_write{};
    /// A blend state per color attachment.
    bool has_blend_independent{};
    /// Storage buffer reads in vertex shaders. bgfx reports no limit; OpenGL ES 3.1 guarantees none.
    bool has_vertex_storage_buffers{};
    /// The index of the triangle in its draw (gl_PrimitiveID) in fragment shaders.
    bool has_primitive_id{};
    /// Blits of depth textures. bgfx's OpenGL ES blit without a copy-image extension (WebGL 2) copies through a
    /// color attachment, which a depth texture cannot be; bgfx does not report which blit a device has.
    bool has_depth_blit{};
    /// The GPU renders in tiles and stores and reloads the targets of every pass (a phone's). bgfx does not report it:
    /// an Android device is taken for one.
    bool renders_in_tiles{};
    /// The farthest the rasterizer moves the corner of a triangle, in pixels: a step of the grid it puts it on. bgfx does not
    /// report it: a phone, a Mac, or a browser that may run on one is taken for the coarsest grid there is.
    float max_corner_move{1.0f / 256.0f};
    /// The resources a compute dispatch binds: stages at or above it are not bound.
    std::uint8_t max_compute_bindings{};
    /// The bytes of the largest buffer a shader reads or writes through one binding, 0 without compute. On Direct3D a
    /// typed view (BUFFER_RO) ends at 2^27 elements besides, and Direct3D 11 makes one of every buffer.
    std::uint32_t max_storage_buffer_size{};
    /// The storage images one shader stage binds. bgfx reports no such limit (its WebGPU backend reports 16 compute
    /// bindings whatever the device allows), so a native device takes its compute bindings and a browser's comes from
    /// the page's WebGPU device.
    std::uint8_t max_storage_textures_per_stage{};
    std::uint32_t max_texture_size{};
    /// The layers a 2D texture array holds.
    std::uint32_t max_texture_layers{};
    std::uint8_t max_frame_buffer_attachments{};
    /// BGFX_CAPS_FORMAT_TEXTURE_* per texture format.
    std::array<std::uint32_t, bgfx::TextureFormat::Count> formats{};
    /// The GPU's video decoder is open (bgfx::Init::videoDecode on a backend that has one).
    bool has_video_decode{};
    /// BGFX_CAPS_VIDEO_CODEC_* per codec: the bit depths and chroma samplings the decoder takes. Zero for a codec it
    /// does not decode.
    std::array<std::uint32_t, bgfx::VideoCodec::Count> video_codecs{};
    /// Rendering features turned off by name whatever the device runs (device_caps_mask::dropped_features).
    std::vector<std::string> dropped_features;

    /// Whether @p format has every one of @p caps (BGFX_CAPS_FORMAT_TEXTURE_*).
    auto has_format_caps(bgfx::TextureFormat::Enum format, std::uint32_t caps) const -> bool;
    /// Whether a compute shader can write @p format as a storage image of @p dimension.
    auto can_write_image(bgfx::TextureFormat::Enum format, texture_dimension dimension = texture_dimension::two_d) const
        -> bool;
    /// Whether a compute shader can load @p format from a storage image of @p dimension.
    auto can_read_image(bgfx::TextureFormat::Enum format, texture_dimension dimension = texture_dimension::two_d) const
        -> bool;
    /// Whether a compute shader can read and write @p format through one image binding.
    auto can_read_write_image(bgfx::TextureFormat::Enum format) const -> bool;
    /// Whether a pass can render to @p format with @p samples per pixel.
    auto can_render_to(bgfx::TextureFormat::Enum format, std::uint8_t samples = 1) const -> bool;
    /// Whether the backend can build the mip chain of a @p format render target.
    auto can_generate_mips(bgfx::TextureFormat::Enum format) const -> bool;
    /// Whether shaders can sample @p format with linear filtering. Only 32-bit float formats can lack it: bgfx's
    /// WebGPU backend samples them unfiltered, OpenGL ES needs an extension bgfx does not report, and about a third of
    /// Android Vulkan GPUs cannot filter them.
    auto can_filter(bgfx::TextureFormat::Enum format) const -> bool;
    /// Whether the video decoder takes @p codec at @p bit_depth (8, 10 or 12) with @p chroma (0 for 4:2:0, 2 for
    /// 4:2:2, 4 for 4:4:4, as bgfx::isVideoCodecValid numbers them). The size and the reference pictures are checked
    /// when the decoder is created.
    auto can_decode_video(bgfx::VideoCodec::Enum codec, std::uint8_t bit_depth, std::uint8_t chroma) const -> bool;
};

/**
 * @brief What a simulated device lacks next to the real one (the --gfx-disable launch option).
 *
 * The backend keeps its real capabilities; the engine decides from the masked snapshot, so every fallback can
 * be exercised on a device that has everything.
 */
struct device_caps_mask
{
    bool drops_compute{};
    bool drops_draw_indirect{};
    /// Indirect draws go to the device one a call (device_caps::has_reliable_multi_draw).
    bool drops_multi_draw{};
    bool drops_dispatch_indirect{};
    bool drops_image_read_write{};
    bool drops_blend_independent{};
    /// Formats other than the 32-bit single-channel ones lose image reads (typed UAV loads).
    bool drops_typed_image_loads{};
    /// The storage formats Vulkan offers only with shaderStorageImageExtendedFormats lose image access.
    bool drops_extended_storage_formats{};
    bool drops_vertex_storage_buffers{};
    bool drops_depth_blit{};
    bool drops_video_decode{};
    /// The compute bindings of the simulated device; 0 keeps the real count.
    std::uint8_t max_compute_bindings{};
    /// BGFX_CAPS_FORMAT_TEXTURE_* removed from single formats.
    std::vector<std::pair<bgfx::TextureFormat::Enum, std::uint32_t>> dropped_format_caps;
    /// Rendering features turned off by name (feature:<key>, the key of the engine's render feature table, such as
    /// foliage_occlusion).
    std::vector<std::string> dropped_features;

    auto is_empty() const -> bool;
};

/**
 * @brief Reads a --gfx-disable value: comma-separated names among compute, draw_indirect, multi_draw, dispatch_indirect,
 * image_rw, blend_independent, typed_image_loads, extended_storage_formats, vertex_storage_buffers, depth_blit,
 * video_decode, bindings<count> (for example bindings8), format:<name>:<write|read|render|msaa|mips|all> (for example
 * format:rg11b10f:write) and feature:<key> (for example feature:foliage_occlusion), which turns one rendering feature
 * off.
 * @param unknown_names Receives each name that matched nothing. A feature's name is taken as given: the engine checks
 * it against its features.
 */
auto parse_device_caps_mask(hpp::string_view text, std::vector<std::string>& unknown_names) -> device_caps_mask;

/// The snapshot of @p caps, as @ref get_device_caps reports it for an unmasked device.
auto make_device_caps(const bgfx::Caps& caps) -> device_caps;

/// @p caps without what @p mask drops.
auto apply_device_caps_mask(device_caps caps, const device_caps_mask& mask) -> device_caps;

/// The mask the snapshot taken at @ref init applies. Set BEFORE init.
void set_device_caps_mask(const device_caps_mask& mask);
/// The BGFX_CAPS_VIDEO_CODEC_* bits a video of @p bit_depth (8, 10 or 12) and @p chroma (0 for 4:2:0, 2 for 4:2:2, 4
/// for 4:4:4) needs from a decoder; zero for a depth or a chroma no decoder names.
auto get_video_format_caps(std::uint8_t bit_depth, std::uint8_t chroma) -> std::uint32_t;

auto get_device_caps_mask() -> const device_caps_mask&;

/// Takes the snapshot of the running backend. Called by @ref init after the backend started.
void init_device_caps();

/// What the engine may use on this device, simulation included.
auto get_device_caps() -> const device_caps&;

/// What the device really offers, without the simulation mask.
auto get_real_device_caps() -> const device_caps&;

/**
 * @brief Whether a device with @p renderer can read and write @p format through one image binding. WebGPU and Metal
 * never do for some formats, rg11b10f among them, so shaders written for them declare another format there. Whether
 * one device does is device_caps::can_read_write_image.
 */
auto allows_read_write_format(bgfx::RendererType::Enum renderer, bgfx::TextureFormat::Enum format) -> bool;

/**
 * @brief Whether @p renderer needs compute to run the engine. OpenGL ES 3.0 (WebGL 2) has none: there every feature
 * that needs it turns off (render_feature_support) and the rest renders.
 */
auto is_compute_required(bgfx::RendererType::Enum renderer) -> bool;

/**
 * @brief The features the engine cannot render without, missing from @p caps: one sentence each, empty when
 * the device has them all.
 */
auto get_missing_minimum_requirements(const device_caps& caps) -> std::vector<std::string>;

/// The codec's name as a user reads it: "H.264", "H.265", "AV1", "VP9".
auto get_video_codec_name(bgfx::VideoCodec::Enum codec) -> const char*;

/// The GPU maker for a PCI vendor id, or "Unknown vendor".
auto get_vendor_name(std::uint16_t vendor_id) -> const char*;

/// One line naming the device and the capabilities its features depend on.
auto describe_device_caps(const device_caps& caps) -> std::string;

} // namespace gfx
