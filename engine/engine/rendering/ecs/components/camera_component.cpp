#include "camera_component.h"

#include <engine/rendering/render_texture.h>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{
/// A share kept within 0 to 1; not-a-number is 0.
auto clamp_share(float share) -> float
{
    return share >= 0.0f ? std::min(share, 1.0f) : 0.0f;
}

/// The pixel nearest a share @p share of @p extent pixels, within them.
auto share_to_pixel(float share, std::uint32_t extent) -> std::uint32_t
{
    const float pixel = std::round(clamp_share(share) * float(extent));
    return std::min(static_cast<std::uint32_t>(pixel), extent);
}
} // namespace

auto viewport_rect::to_pixels(const usize32_t& screen_size) const -> urect32_t
{
    // Each edge is rounded on its own, so neighbours share an edge; an end is never before its start.
    const float left = clamp_share(x);
    const float top = clamp_share(y);
    return urect32_t(share_to_pixel(left, screen_size.width),
                     share_to_pixel(top, screen_size.height),
                     share_to_pixel(left + clamp_share(width), screen_size.width),
                     share_to_pixel(top + clamp_share(height), screen_size.height));
}

camera_component::camera_component()
{
    pipeline_camera_.get_camera().set_viewport_size({640, 480});
}

void camera_component::update(const math::transform& t)
{
    // Previous-frame matrices are recorded at the render site (camera::record_current_matrices).
    pipeline_camera_.get_camera().look_along(t.get_position(), t.z_unit_axis(), t.y_unit_axis());
    // Per-view resource lifetime: every render_view access stamps the entry, so any
    // target the pipeline stopped touching (a feature turned off, a debug path gone
    // idle) ages out here on its own -- no per-feature release code required.
    release_unused_targets();
}

void camera_component::release_unused_targets()
{
    // A camera with a Target touches its targets only when it renders: its histories and its output wait between
    // renders, as long as Render Every says, and with Render Every 0 until the next render asked for.
    if(!has_target())
    {
        rview_.release_unused(gfx::get_render_frame());
        return;
    }
    if(render_every_ == 0)
    {
        return;
    }
    const auto renders_apart = static_cast<std::uint32_t>(render_every_) * 2;
    rview_.release_unused(gfx::get_render_frame(), std::max(gfx::render_view::default_max_idle_frames, renders_apart));
}

void camera_component::release_resources()
{
    rview_ = {};
}


void camera_component::set_viewport_size(const usize32_t& size)
{
    pipeline_camera_.get_camera().set_viewport_size(size);
}

auto camera_component::get_viewport_size() const -> const usize32_t&
{
    return pipeline_camera_.get_camera().get_viewport_size();
}

auto camera_component::get_ortho_size() const -> float
{
    return pipeline_camera_.get_camera().get_ortho_size();
}

void camera_component::set_ortho_size(float size)
{
    pipeline_camera_.get_camera().set_orthographic_size(size);
}

auto camera_component::get_ppu() const -> float
{
    return pipeline_camera_.get_camera().get_ppu();
}

auto camera_component::get_render_view() -> gfx::render_view&
{
    return rview_;
}

auto camera_component::get_render_view() const -> const gfx::render_view&
{
    return rview_;
}

auto camera_component::get_storage() -> camera_storage&
{
    return storage_;
}

auto camera_component::get_pipeline_data() -> pipeline_camera&
{
    return pipeline_camera_;
}

auto camera_component::get_pipeline_data() const -> const pipeline_camera&
{
    return pipeline_camera_;
}

void camera_component::set_fov(float fov_degrees)
{
    pipeline_camera_.get_camera().set_fov(fov_degrees);
}

void camera_component::set_near_clip(float distance)
{
    pipeline_camera_.get_camera().set_near_clip(distance);
}

void camera_component::set_far_clip(float distance)
{
    pipeline_camera_.get_camera().set_far_clip(distance);
}

void camera_component::set_projection_mode(projection_mode mode)
{
    pipeline_camera_.get_camera().set_projection_mode(mode);
}

auto camera_component::get_fov() const -> float
{
    return pipeline_camera_.get_camera().get_fov();
}
auto camera_component::get_near_clip() const -> float
{
    return pipeline_camera_.get_camera().get_near_clip();
}
auto camera_component::get_far_clip() const -> float
{
    return pipeline_camera_.get_camera().get_far_clip();
}

auto camera_component::get_projection_mode() const -> projection_mode
{
    return pipeline_camera_.get_camera().get_projection_mode();
}

auto camera_component::get_camera() -> camera&
{
    return pipeline_camera_.get_camera();
}

auto camera_component::get_camera() const -> const camera&
{
    return pipeline_camera_.get_camera();
}

void camera_component::set_camera(const camera& cam)
{
    pipeline_camera_.get_camera() = cam;
}

auto camera_component::get_render_include_mask() const -> layer_mask
{
    return render_include_mask_;
}

void camera_component::set_render_include_mask(layer_mask mask)
{
    render_include_mask_ = mask;
}

auto camera_component::get_render_exclude_mask() const -> layer_mask
{
    return render_exclude_mask_;
}

void camera_component::set_render_exclude_mask(layer_mask mask)
{
    render_exclude_mask_ = mask;
}

auto camera_component::get_render_mask() const -> layer_mask
{
    return layer_mask{render_include_mask_.mask & ~render_exclude_mask_.mask};
}

auto camera_component::get_target() const -> const asset_handle<gfx::texture>&
{
    return target_;
}

void camera_component::set_target(const asset_handle<gfx::texture>& target)
{
    target_ = target;
}

auto camera_component::has_target() const -> bool
{
    return target_.is_valid();
}

auto camera_component::get_target_texture() const -> gfx::texture::ptr
{
    if(!has_target())
    {
        return nullptr;
    }
    auto texture = target_.try_get();
    // Null while it loads; the empty texture when its load failed.
    if(!texture || asset_handle<gfx::texture>::is_empty(texture) || !is_render_texture(*texture))
    {
        return nullptr;
    }
    return texture;
}

auto camera_component::get_output_texture() const -> gfx::texture::ptr
{
    if(auto texture = get_target_texture())
    {
        return texture;
    }
    const auto& output = rview_.fbo_find("OBUFFER");
    return output && output->get_attachment_count() > 0 ? output->get_texture(0) : nullptr;
}

auto camera_component::get_viewport_rect() const -> const viewport_rect&
{
    return viewport_rect_;
}

void camera_component::set_viewport_rect(const viewport_rect& rect)
{
    viewport_rect_ = {clamp_share(rect.x), clamp_share(rect.y), clamp_share(rect.width), clamp_share(rect.height)};
}

auto camera_component::get_screen_rect(const usize32_t& screen_size) const -> urect32_t
{
    return viewport_rect_.to_pixels(screen_size);
}

auto camera_component::get_order() const -> int
{
    return order_;
}

void camera_component::set_order(int order)
{
    order_ = order;
}

auto camera_component::get_background() const -> camera_background
{
    return background_;
}

void camera_component::set_background(camera_background background)
{
    background_ = background;
}

auto camera_component::get_background_color() const -> const math::color&
{
    return background_color_;
}

void camera_component::set_background_color(const math::color& color)
{
    background_color_ = color;
}

auto camera_component::get_render_every() const -> int
{
    return render_every_;
}

void camera_component::set_render_every(int frames)
{
    render_every_ = std::clamp(frames, 0, MAX_RENDER_EVERY);
}

void camera_component::request_render()
{
    render_requested_ = true;
}

auto camera_component::get_limits_features() const -> bool
{
    return limits_features_;
}

void camera_component::set_limits_features(bool limits)
{
    limits_features_ = limits;
}

auto camera_component::get_feature_limits() const -> const feature_limits&
{
    return feature_limits_;
}

void camera_component::set_feature_limits(const feature_limits& limits)
{
    feature_limits_ = limits;
}

auto camera_component::is_target_render_due(std::uint32_t frame) const -> bool
{
    if(last_target_frame_ == frame)
    {
        return false;
    }
    const auto texture = get_target_texture();
    if(!texture)
    {
        return false;
    }
    // A texture the camera has not rendered into (the first, a reload, another asset) holds none of its images.
    if(rendered_texture_.lock() != texture || render_requested_)
    {
        return true;
    }
    return render_every_ > 0 && frame - *last_target_frame_ >= static_cast<std::uint32_t>(render_every_);
}

void camera_component::mark_target_rendered(std::uint32_t frame)
{
    last_target_frame_ = frame;
    rendered_texture_ = get_target_texture();
    render_requested_ = false;
}
} // namespace unravel
