#pragma once

#include <engine/layers/layer_mask.h>

#include <cstdint>

namespace gfx
{
class render_view;
}

namespace unravel
{
class camera;

namespace rendering
{

/**
 * @brief What decides which objects a run draws, and at which level of detail: the camera they are culled for, the
 * layers and the depth that hides them.
 *
 * It is the drawing camera's own, or another one's, to look at what that camera culls from anywhere else. A step that
 * leaves something out, fades it by distance or picks its level reads this view, and so does all of a shadow map, which
 * the views that cull with one camera share; a step that places something in the image (matrices, sorting, billboards,
 * motion, screen effects) reads the drawing camera.
 *
 * Reflection probes are taken when this camera sees them, and light every view with the capture they hold.
 */
struct culling_view
{
    const camera& cam;
    /// The layers to draw (pipeline::is_on_rendered_layer).
    layer_mask layers;
    /// The view @ref cam renders into: the depth it last drew hides plants and clusters.
    const gfx::render_view& rview;
    /// How many render frames old that depth may be to hide them. The views of a frame render in turn, and a frame can be
    /// submitted between two of them; an older one was drawn by a camera that no longer renders.
    uint64_t max_depth_age = 2;
};

} // namespace rendering
} // namespace unravel
