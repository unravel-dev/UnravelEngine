#pragma once

#include "pre_exposure.h"
#include "sky_radiance.h"

#include <engine/layers/layer_mask.h>

#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>

namespace unravel
{
struct scene;
class camera;

namespace rendering
{

/// A camera run's lit scene as pipeline::run_params::replace_lit_image is handed it.
struct lit_image
{
    /// The lit scene after temporal AA: HDR, scaled by @ref pre_exposure.
    const gfx::frame_buffer::ptr& color;
    scene& scn;
    const camera& cam;
    gfx::render_view& rview;
    /// The layers the run draws (pipeline::is_on_rendered_layer).
    layer_mask render_mask;
    /// The exposure the lit scene is scaled by (pipeline::get_pre_exposure).
    pre_exposure_state pre_exposure;
    /// The sky the run's environment light comes from.
    const sky_radiance& sky;
};

} // namespace rendering
} // namespace unravel
