#include "render_pass.h"
#include "graphics/graphics.h"
#include <algorithm>
#include <bitset>
#include <limits>

namespace gfx
{
namespace
{
auto get_last_frame_counter() -> bgfx::ViewId&
{
    static bgfx::ViewId id = 0;
    return id;
}

auto get_counter() -> bgfx::ViewId&
{
    static bgfx::ViewId id = 0;
    return id;
}

/// Submits the frame part-way and starts handing out render pass ids from the first again.
void submit_frame_out_of_pass_ids()
{
    frame();
    get_counter() = 0;
}

auto generate_id() -> bgfx::ViewId
{
    const auto& limits = bgfx::getCaps()->limits;
    auto& counter = get_counter();
    if(counter >= limits.maxViews - 1)
    {
        gfx::log("warning", "The frame ran out of render pass ids and is submitted part-way.", __FILE__, __LINE__);
        submit_frame_out_of_pass_ids();
    }
    bgfx::ViewId idx = counter++;

    return idx;
}

/// A run is assumed to take at least this many render pass ids.
constexpr bgfx::ViewId MIN_RUN_PASSES_ESTIMATE = 512;

/// The most render pass ids one outermost run took this frame and the frame before.
struct recent_run_passes
{
    bgfx::ViewId this_frame{0};
    bgfx::ViewId last_frame{0};
};

auto get_recent_run_passes() -> recent_run_passes&
{
    static recent_run_passes passes;
    return passes;
}

/// Whether the frame has render pass ids left for a run as large as the recent ones. A bake that makes one
/// frame's runs large stops counting two frames after it.
auto has_pass_ids_for_run() -> bool
{
    const auto& recent = get_recent_run_passes();
    const bgfx::ViewId estimate = std::max({MIN_RUN_PASSES_ESTIMATE, recent.this_frame, recent.last_frame});
    return render_pass::get_passes_left() > estimate;
}

/// The render pass ids a run took, from the count and the frame when it started. A run split by running out of
/// ids took at least the ids left before the split plus those after it.
auto count_run_passes(bgfx::ViewId first_pass, uint32_t first_frame) -> bgfx::ViewId
{
    const bgfx::ViewId count = get_counter();
    if(get_render_frame() == first_frame && count >= first_pass)
    {
        return bgfx::ViewId(count - first_pass);
    }
    const bgfx::ViewId last = render_pass::get_max_pass_id();
    const bgfx::ViewId before_split = first_pass < last ? bgfx::ViewId(last - first_pass) : bgfx::ViewId(0);
    return bgfx::ViewId(std::min<uint32_t>(uint32_t(before_split) + count, last));
}

auto get_scopes() -> std::vector<std::string>&
{
    static std::vector<std::string> scopes;
    return scopes;
}
}
void render_pass::push_scope(const char* name)
{
    get_scopes().emplace_back(name);
}

void render_pass::pop_scope()
{
    get_scopes().pop_back();
}

render_pass::run_scope::run_scope() : outermost_(!is_recording_run())
{
    if(outermost_ && !has_pass_ids_for_run())
    {
        submit_frame_out_of_pass_ids();
    }
    first_pass_ = get_counter();
    first_frame_ = get_render_frame();
    begin_run_recording();
}

render_pass::run_scope::~run_scope()
{
    end_run_recording();
    if(!outermost_)
    {
        return;
    }
    auto& recent = get_recent_run_passes();
    recent.this_frame = std::max(recent.this_frame, count_run_passes(first_pass_, first_frame_));
}

render_pass::render_pass(const char* name) : render_pass(generate_id(), name)
{
}

render_pass::render_pass(bgfx::ViewId i, const char* name) : id(i)
{
    bgfx::resetView(id);
    // The reset drops the view's uniforms; without an origin of its own a view would read the last one another view
    // set.
    const float world_origin[3] = {0.0f, 0.0f, 0.0f};
    set_view_origin(id, world_origin);
    const float dither_origin[2] = {0.0f, 0.0f};
    set_view_dither_origin(id, dither_origin);

    const auto& scopes = get_scopes();
    if(scopes.empty())
    {
        bgfx::setViewName(id, name);
    }
    else
    {
        std::string scoped_name{};
        for(const auto& scope : scopes)
        {
            scoped_name.append(scope).append("/");
        }

        scoped_name.append(name);

        bgfx::setViewName(id, scoped_name.c_str());

    }
}

void render_pass::bind(const frame_buffer* fb) const
{
    bgfx::setViewMode(id, bgfx::ViewMode::Sequential);
    if(fb != nullptr)
    {
        const auto size = fb->get_size();
        const auto width = size.width;
        const auto height = size.height;
        bgfx::setViewFrameBuffer(id, fb->native_handle());
        bgfx::setViewRect(id, 0, 0, width, height);
        bgfx::setViewScissor(id, uint16_t(0), uint16_t(0), uint16_t(width), uint16_t(height));
    }
    else
    {
        bgfx::setViewFrameBuffer(id, frame_buffer::invalid_handle());
        bgfx::setViewRect(id, uint16_t(0), uint16_t(0), bgfx::BackbufferRatio::Equal);
        // View state outlives the frame: a scissor an earlier user of this view id set must not clip it.
        bgfx::setViewScissor(id);
    }
    touch();
}

void render_pass::touch() const
{
    bgfx::touch(id);
}

void render_pass::clear(uint16_t _flags,
                        uint32_t _rgba /*= 0x000000ff */,
                        float _depth /*= 1.0f */,
                        uint8_t _stencil /*= 0*/) const
{
    bgfx::setViewClear(id, _flags, _rgba, _depth, _stencil);
    touch();
}

void render_pass::clear() const
{
    clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL, 0x000000FF, 1.0f, 0);
}

void render_pass::set_view_proj(const float* v, const float* p)
{
    bgfx::setViewTransform(id, v, p);
}

void render_pass::set_view_proj(const float* v, const float* p, const float* origin)
{
    bgfx::setViewTransform(id, v, p);
    set_view_origin(id, origin);
}

void render_pass::set_view_scissor(uint16_t _x, uint16_t _y, uint16_t _width, uint16_t _height)
{
    bgfx::setViewScissor(id, _x, _y, _width, _height);
}

void render_pass::set_view_rect(uint16_t _x, uint16_t _y, uint16_t _width, uint16_t _height)
{
    bgfx::setViewRect(id, _x, _y, _width, _height);
}

void render_pass::reset()
{
    auto& count = get_counter();
    get_last_frame_counter() = count;
    count = 0;
    auto& recent = get_recent_run_passes();
    recent.last_frame = recent.this_frame;
    recent.this_frame = 0;
}

auto render_pass::get_max_pass_id() -> bgfx::ViewId
{
    const auto& limits = bgfx::getCaps()->limits;
    return limits.maxViews - 1;
}

auto render_pass::get_last_frame_max_pass_id() -> bgfx::ViewId
{
    return get_last_frame_counter();
}

auto render_pass::get_passes_left() -> bgfx::ViewId
{
    // generate_id flushes the frame once the counter reaches the last id, which the backbuffer keeps.
    const bgfx::ViewId last = get_max_pass_id();
    const bgfx::ViewId count = get_counter();
    return count < last ? bgfx::ViewId(last - count) : bgfx::ViewId(0);
}

auto render_pass::can_spare_passes(bgfx::ViewId count) -> bool
{
    return uint32_t(get_passes_left()) >= uint32_t(MIN_RUN_PASSES_ESTIMATE) + count;
}

auto render_pass::get_pass_count() -> bgfx::ViewId
{
    return get_counter();
}
} // namespace gfx
