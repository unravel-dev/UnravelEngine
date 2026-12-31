#include "gpu_count_readback.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>

#include <graphics/device_caps.h>
#include <graphics/graphics.h>
#include <graphics/utils/bgfx_utils.h>

#include <mutex>
#include <utility>

namespace unravel
{
namespace
{
/// The stages of cs_copy_counts.eshader.
constexpr uint8_t COPY_COUNTS_COUNTERS_STAGE = 0;
constexpr uint8_t COPY_COUNTS_IMAGE_STAGE = 1;

/// The triangles counted by render frame: the frame being added to, and the one before.
struct frame_triangles
{
    std::mutex mutex;
    uint32_t frame = 0;
    uint32_t total = 0;
    uint32_t previous_total = 0;
};

auto get_frame_triangles() -> frame_triangles&
{
    static frame_triangles triangles;
    return triangles;
}

/// The count in texel @p texel of @p image, a byte a channel.
auto read_count(const ReadbackImage& image, size_t texel) -> uint32_t
{
    const uint8_t* bytes = image.pixels.data() + 4 * texel;
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8u) | (uint32_t(bytes[2]) << 16u) | (uint32_t(bytes[3]) << 24u);
}
} // namespace

void gpu_count_readback::copy_program::cache_uniforms()
{
    cache_uniform(program.get(), u_copy_counts, "u_copy_counts", bgfx::UniformType::Vec4);
}

void gpu_count_readback::init(rtti::context& ctx)
{
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    program_.cache_uniforms();
    program_.program =
        std::make_unique<gpu_program>(ctx.get_cached<asset_manager>().get_asset<gfx::shader>("engine:/data/shaders/cs_copy_counts.eshader"));
}

void gpu_count_readback::release()
{
    program_.program.reset();
    program_.u_copy_counts.reset();
}

auto gpu_count_readback::begin() const -> bool
{
    return begin_program(program_.program) && gfx::get_device_caps().can_write_image(bgfx::TextureFormat::RGBA8);
}

auto gpu_count_readback::make_image() -> bgfx::TextureHandle
{
    return bgfx::createTexture2D(2, 1, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_POINT);
}

void gpu_count_readback::copy(uint16_t view_id, bgfx::DynamicIndexBufferHandle counters, uint32_t first, bgfx::TextureHandle image) const
{
    bgfx::setBuffer(COPY_COUNTS_COUNTERS_STAGE, counters, bgfx::Access::Read);
    bgfx::setImage(COPY_COUNTS_IMAGE_STAGE, image, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
    gfx::set_uniform(program_.u_copy_counts, math::vec4(float(first), 0.0f, 0.0f, 0.0f));
    gfx::dispatch(view_id, program_.program->native_handle(), 1, 1, 1);
    program_.program->end();
}

auto gpu_count_readback::read(uint16_t view_id, bgfx::TextureHandle image, std::function<void(uint32_t, uint32_t)> on_landed) -> bool
{
    constexpr size_t image_bytes = 8;
    return bgfx::isValid(image) && readTexture(view_id,
                                               image,
                                               2,
                                               1,
                                               [on_landed = std::move(on_landed)](ReadbackImage&& read)
                                               {
                                                   if(read.pixels.size() >= image_bytes && on_landed)
                                                   {
                                                       on_landed(read_count(read, 0), read_count(read, 1));
                                                   }
                                               });
}

void add_gpu_counted_triangles(uint32_t triangles)
{
    auto& counts = get_frame_triangles();
    const uint32_t frame = gfx::get_render_frame();
    std::lock_guard<std::mutex> lock(counts.mutex);
    if(counts.frame != frame)
    {
        // The frame added to before is complete: this frame's previous one when no frame without views came between.
        counts.previous_total = counts.frame + 1 == frame ? counts.total : 0;
        counts.frame = frame;
        counts.total = 0;
    }
    counts.total += triangles;
}

auto get_gpu_counted_triangles() -> uint32_t
{
    auto& counts = get_frame_triangles();
    const uint32_t frame = gfx::get_render_frame();
    std::lock_guard<std::mutex> lock(counts.mutex);
    if(counts.frame == frame)
    {
        return counts.previous_total;
    }
    // Nothing was added this frame yet: the last frame's total, unless no view added any then.
    return counts.frame + 1 == frame ? counts.total : 0;
}

} // namespace unravel
