#include "held_view.h"

#include <engine/rendering/camera.h>

namespace unravel
{
namespace
{

/// How much wider than the camera's lens a held view is, and how much farther it reaches, as shares.
constexpr float held_view_widening = 0.25f;

/// The scale and depth terms of @p cam's projection, which no jitter changes.
auto get_lens(const camera& cam) -> math::vec4
{
    const math::mat4& projection = cam.get_projection().get_matrix();
    return {projection[0][0], projection[1][1], projection[2][2], projection[3][2]};
}

} // namespace

auto held_view::serves(const camera& cam) const -> bool
{
    if(!frustum_ || lens_ != get_lens(cam))
    {
        return false;
    }
    const math::frustum view = cam.get_frustum_unjittered();
    return frustum_->classify_vertices(view.points.data(), view.points.size()) == math::volume_query::inside;
}

void held_view::hold(const camera& cam, float margin)
{
    // Wider for a camera that turns, and moved out for one that walks. The inside of a plane is where its distance is negative.
    math::frustum held = cam.get_frustum_unjittered(math::vec2(held_view_widening));
    for(auto& plane : held.planes)
    {
        plane.data.w -= margin;
    }
    held.planes[math::volume_plane::far_plane].data.w -= held_view_widening * cam.get_far_clip();
    held.recompute_points();
    frustum_ = held;
    lens_ = get_lens(cam);
}

void held_view::reset()
{
    frustum_.reset();
}

} // namespace unravel
