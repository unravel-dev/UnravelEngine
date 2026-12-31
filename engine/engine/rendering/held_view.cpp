#include "held_view.h"

#include <engine/rendering/camera.h>

namespace unravel
{
namespace
{

/// How much wider than the camera's lens a held view is, and how much farther it reaches, as shares.
constexpr float held_view_widening = 0.25f;

} // namespace

void held_view::update(const camera& cam, float margin)
{
    const math::frustum view = cam.get_frustum_unjittered();
    const math::mat4& projection = cam.get_projection().get_matrix();
    const math::vec4 lens(projection[0][0], projection[1][1], projection[2][2], projection[3][2]);
    if(frustum_ && lens_ == lens && frustum_->classify_vertices(view.points.data(), view.points.size()) == math::volume_query::inside)
    {
        return;
    }
    // Wider for a camera that turns, and moved out for one that walks. The inside of a plane is where its distance is negative.
    math::frustum held = cam.get_frustum_unjittered(math::vec2(held_view_widening));
    for(auto& plane : held.planes)
    {
        plane.data.w -= margin;
    }
    held.planes[math::volume_plane::far_plane].data.w -= held_view_widening * cam.get_far_clip();
    held.recompute_points();
    frustum_ = held;
    lens_ = lens;
}

void held_view::reset()
{
    frustum_.reset();
}

} // namespace unravel
