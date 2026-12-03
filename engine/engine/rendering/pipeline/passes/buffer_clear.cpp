#include "buffer_clear.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>

#include <graphics/device_caps.h>
#include <graphics/graphics.h>
#include <logging/logging.h>

#include <limits>

namespace unravel
{
namespace
{
/// Threads per group of cs_clear_uints.eshader (NUM_THREADS(64, 1, 1)), one uint each.
constexpr uint32_t CLEAR_GROUP_SIZE = 64;
static_assert(CLEAR_GROUP_SIZE * MAX_DISPATCH_GROUPS_PER_AXIS == 65535u * 64u,
              "cs_clear_uints.eshader's CLEAR_ROW_THREADS is a row of the folded dispatch");
/// The cleared buffer's stage (cs_clear_uints.eshader).
constexpr uint8_t CLEAR_BUFFER_STAGE = 0;
} // namespace

void buffer_clear::clear_program::cache_uniforms()
{
    cache_uniform(program.get(), u_clear_uints, "u_clear_uints", bgfx::UniformType::Vec4);
}

auto buffer_clear::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    program_.cache_uniforms();
    auto shader = am.get_asset<gfx::shader>("engine:/data/shaders/cs_clear_uints.eshader");
    program_.program = std::make_unique<gpu_program>(shader);
    // Without compute (WebGL 2) nothing writes the counters it clears, and its shader stays empty on purpose.
    if(!is_ready() && gfx::get_device_caps().has_compute)
    {
        APPLOG_WARNING("The buffer clear program failed to load; GPU-written counters cannot start over.");
    }
    return is_ready();
}

void buffer_clear::release()
{
    program_.program.reset();
    program_.u_clear_uints.reset();
}

auto buffer_clear::is_ready() const -> bool
{
    return program_.program != nullptr && program_.program->is_valid();
}

auto buffer_clear::begin() const -> bool
{
    return begin_program(program_.program);
}

void buffer_clear::dispatch(uint16_t view_id, bgfx::DynamicIndexBufferHandle buffer, uint32_t first, uint32_t count) const
{
    // A range past the last uint an index holds would wrap around to the buffer's start, and one within a group of the
    // most uints would wrap the group count.
    constexpr uint32_t last_index = std::numeric_limits<uint32_t>::max();
    const bool is_range = bgfx::isValid(buffer) && count > 0u && count - 1u <= last_index - first &&
                          count <= last_index - (CLEAR_GROUP_SIZE - 1u);
    if(!is_range && bgfx::isValid(buffer) && count > 0u)
    {
        APPLOG_WARNING("A clear of {} uints from uint {} runs past the last index a buffer has, so nothing is cleared.",
                       count,
                       first);
    }
    if(!is_range || !begin_program(program_.program))
    {
        return;
    }
    bgfx::setBuffer(CLEAR_BUFFER_STAGE, buffer, bgfx::Access::Write);
    // u_clear_uints: the range's first uint and its length, each in 16-bit halves a float holds exactly; the shader
    // skips the threads past the range's end.
    const math::vec4 range(float(first & 0xFFFFu), float(first >> 16u), float(count & 0xFFFFu), float(count >> 16u));
    gfx::set_uniform(program_.u_clear_uints, range);
    // Folded into rows past one axis's groups: a large range (the far canopy's sums) needs more than 65535.
    dispatch_folded_groups(view_id, program_.program->native_handle(), compute_group_count(count, CLEAR_GROUP_SIZE));
    program_.program->end();
}

} // namespace unravel
