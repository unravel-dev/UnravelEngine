#include "reflection_probe_component.h"
#include "graphics/render_pass.h"
#include <graphics/device_caps.h>

namespace unravel
{

auto reflection_probe_component::get_bounds() const -> math::bbox
{
    if(probe_.type == probe_type::sphere)
    {
        auto sphere = math::bsphere(math::vec3(0.0f, 0.0f, 0.0f), probe_.sphere_data.range);
        math::bbox result;
        result.from_sphere(sphere.position, sphere.radius);
        return result;
    }
    else if(probe_.type == probe_type::box)
    {
        math::bbox result;
        // The fade past the box is in its own units (box_probe.sh): the transition distance at most.
        result.min = -(probe_.box_data.extents + probe_.box_data.transition_distance);
        result.max = probe_.box_data.extents + probe_.box_data.transition_distance;
        return result;
    }

    return {};
}

auto reflection_probe_component::compute_projected_sphere_rect(irect32_t& rect,
                                                               const math::vec3& position,
                                                               const math::vec3& scale,
                                                               const math::vec3& view_origin,
                                                               const math::transform& view,
                                                               const math::transform& proj) const -> int
{
    if(probe_.type == probe_type::sphere)
    {
        return math::compute_projected_sphere_rect(rect.left,
                                                   rect.right,
                                                   rect.top,
                                                   rect.bottom,
                                                   position,
                                                   probe_.get_sphere_radius(scale),
                                                   view_origin,
                                                   view,
                                                   proj);
    }
    else if(probe_.type == probe_type::box)
    {
        return math::compute_projected_sphere_rect(rect.left,
                                                   rect.right,
                                                   rect.top,
                                                   rect.bottom,
                                                   position,
                                                   probe_.get_box_influence_radius(scale),
                                                   view_origin,
                                                   view,
                                                   proj);
    }
    else
    {
        return 1;
    }
}

auto reflection_probe_component::get_render_view(size_t idx) -> gfx::render_view&
{
    return face_rviews_[idx];
}

auto reflection_probe_component::acquire_capture_cube() -> const gfx::texture::ptr&
{
    // The probe's own view runs for a bake cycle: the cube is its one transient entry, and
    // release_capture_cube() ends the run.
    const uint16_t size = probe_resolution_to_size(resolution_);
    return rview_.tex_acquire_transient("CUBEMAP",
                                        {.size = {size, size},
                                         .format = bgfx::TextureFormat::RGBA16F,
                                         .flags = BGFX_TEXTURE_COMPUTE_WRITE | BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_RT,
                                         .has_mips = true,
                                         .kind = gfx::texture_kind::tex_cube});
}

void reflection_probe_component::release_capture_cube()
{
    rview_.end_run();
}

auto reflection_probe_component::faces_have_mips() -> bool
{
    return gfx::get_device_caps().can_generate_mips(bgfx::TextureFormat::RGBA16F);
}

auto reflection_probe_component::get_cubemap_prefiltered() -> const  gfx::texture::ptr&
{
    // Product of the bake, not auto-collected: it goes unaccessed for as long as the
    // probe is frustum-culled, and already_generated() would not know to rebuild it.
    const uint16_t size = probe_resolution_to_size(resolution_);
    return rview_.tex_acquire("CUBEMAP_PREFILTERED",
                              {.size = {size, size},
                               .format = bgfx::TextureFormat::RGBA16F,
                               .flags = BGFX_TEXTURE_COMPUTE_WRITE | BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_RT,
                               .has_mips = true,
                               .kind = gfx::texture_kind::tex_cube},
                              [this](const gfx::texture::ptr&)
                               {
                                   has_capture_ = false;
                               },
                              false);
}

auto reflection_probe_component::acquire_face_target(size_t face) -> gfx::frame_buffer::ptr
{
    auto& rview = face_rviews_[face];
    const uint16_t size = probe_resolution_to_size(resolution_);
    const bool has_mips = faces_have_mips();
    const auto& tex = rview.tex_acquire_transient("CUBEMAP_FACE",
                                                  {.size = {size, size},
                                                   .format = bgfx::TextureFormat::RGBA16F,
                                                   .flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_RT | BGFX_TEXTURE_COMPUTE_WRITE,
                                                   .has_mips = has_mips});
    gfx::fbo_attachment attachment;
    attachment.texture = tex;
    attachment.generate_mips = has_mips;
    return rview.fbo_acquire_transient("CUBEMAP_FACE", std::vector<gfx::fbo_attachment>{attachment});
}

void reflection_probe_component::update(float dt)
{
    settle_view_use();
    if(is_set_aside_)
    {
        // As a disabled probe: a bake asked for meanwhile (play starting, a script) does not wait on it.
        drop_pending_bake();
        return;
    }

    // Dormant path: no active bake. Drive the realtime refresh timer and let idle targets age out.
    if(!has_pending_bake_)
    {
        if(update_mode_ == probe_update_mode::realtime)
        {
            time_since_last_refresh_ += dt;
            if(time_since_last_refresh_ >= update_interval_)
            {
                // Realtime refreshes start a new bake; keep time-slicing (first_generation_ stays false).
                has_pending_bake_ = true;
                time_since_last_refresh_ = 0.0f;
            }

        }
        // The face views keep what a face's capture carries to its next one (the clouds'
        // history); nothing touches it between bakes, so it ages out here. The product
        // cubemap in rview_ opts out of collection at its creation site, so purging the
        // view is safe.
        for(auto& face_rview : face_rviews_)
        {
            face_rview.release_unused(gfx::get_render_frame());
        }
        rview_.release_unused(gfx::get_render_frame());
        return;
    }

    // Active bake path: check whether all six faces have been emitted this cycle.
    bool fully_generated = true;
    for(auto& frame : generated_frame_)
    {
        fully_generated &= frame != uint64_t(-1);
    }

    if(fully_generated)
    {
        // Bake cycle finished. Reset per-frame tracking and go dormant; on_demand/once probes stay
        // quiet until someone calls mark_dirty() again, realtime probes will reschedule themselves.
        restart_bake();
        first_generation_ = false;
        has_pending_bake_ = false;
        time_since_last_refresh_ = 0.0f;
    }

    generated_faces_count_ = 0;
}

void reflection_probe_component::release_resources()
{
    face_rviews_ = {};
    rview_ = {};
    has_capture_ = false;
    // The faces captured by a cycle in progress went with the views: the cycle starts over.
    restart_bake();
}

auto reflection_probe_component::get_probe() const -> const reflection_probe&
{
    return probe_;
}

void reflection_probe_component::set_probe(const reflection_probe& probe)
{
    if(probe == probe_)
    {
        return;
    }

    touch();

    probe_ = probe;

    // Edits to the probe data trigger an automatic rebuild, except for "on_demand" probes which
    // are fully manual: the owner must call mark_dirty() explicitly (e.g. from script or from a
    // Bake button). Switching INTO on_demand leaves the existing bake alone.
    if(update_mode_ != probe_update_mode::on_demand)
    {
        mark_dirty();
    }
}

void reflection_probe_component::set_update_mode(probe_update_mode mode)
{
    if(update_mode_ == mode)
    {
        return;
    }

    touch();

    const auto previous = update_mode_;
    update_mode_ = mode;
    time_since_last_refresh_ = 0.0f;

    // Transitioning out of on_demand means the probe should start honoring its schedule immediately,
    // so kick off a bake. Transitioning into on_demand stops future automatic bakes but leaves the
    // current cubemap intact.
    if(previous == probe_update_mode::on_demand && mode != probe_update_mode::on_demand)
    {
        mark_dirty();
    }
}

auto reflection_probe_component::already_generated() const -> bool
{
    // Short-circuit: probes with no outstanding bake are entirely "already generated" as far as
    // the pipeline is concerned - they do not need any per-face rendering this frame.
    if(!has_pending_bake_)
    {
        return true;
    }

    bool generated = true;
    for(size_t i = 0; i < generated_frame_.size(); ++i)
    {
        generated &= already_generated(i);
    }
    return generated;
}

auto reflection_probe_component::already_generated(size_t face) const -> bool
{
    if(!has_pending_bake_)
    {
        return true;
    }

    // Time-slice: once we've emitted the probe's per-frame slice, treat remaining faces as done-for-now.
    // first_generation_ waives the slice so the initial bake finishes as soon as the frame's face budget
    // (reflection_probe_system::get_face_budget) allows.
    if(!first_generation_)
    {
        if(faces_per_frame_ > 0 && generated_faces_count_ >= faces_per_frame_)
        {
            return true;
        }
    }

    return generated_frame_[face] != uint64_t(-1);
}
void reflection_probe_component::set_generation_frame(size_t face, uint64_t frame)
{
    generated_frame_[face] = frame;
    generated_faces_count_++;
}

void reflection_probe_component::drop_generated_face(size_t face)
{
    generated_frame_[face] = uint64_t(-1);
}

void reflection_probe_component::mark_dirty(bool force_full_first_frame)
{
    // Reset per-face tracking so the pipeline starts a new bake cycle.
    restart_bake();
    has_pending_bake_ = true;
    time_since_last_refresh_ = 0.0f;

    if(force_full_first_frame)
    {
        // first_generation_ semantics: when true, the probe's own per-frame slice is not enforced, so the
        // pipeline renders its faces as fast as the frame's face budget allows. Good for manual "Bake now".
        first_generation_ = true;
    }
}

void reflection_probe_component::note_view_use(bool is_used)
{
    if(is_used)
    {
        is_used_by_view_ = true;
    }
    else
    {
        is_left_out_by_view_ = true;
    }
}

auto reflection_probe_component::is_set_aside() const -> bool
{
    return is_set_aside_;
}

void reflection_probe_component::settle_view_use()
{
    // A frame in which no view drew the probe's scene keeps the state the probe had.
    if(!is_left_out_by_view_ && !is_used_by_view_)
    {
        return;
    }
    const bool was_set_aside = is_set_aside_;
    is_set_aside_ = is_left_out_by_view_ && !is_used_by_view_;
    is_left_out_by_view_ = false;
    is_used_by_view_ = false;

    if(is_set_aside_ && !was_set_aside)
    {
        // As a disabled probe: its cubemaps go.
        release_resources();
    }
    else if(!is_set_aside_ && was_set_aside)
    {
        // Used again: it needs a capture, as a probe that comes back active does.
        mark_dirty(true);
    }
}

void reflection_probe_component::restart_bake()
{
    for(auto& frame : generated_frame_)
    {
        frame = uint64_t(-1);
    }
    generated_faces_count_ = 0;
    bake_offset_.reset();
}

void reflection_probe_component::drop_pending_bake()
{
    restart_bake();
    has_pending_bake_ = false;
    release_capture_cube();
}

auto reflection_probe_component::is_whole_bake() const -> bool
{
    return has_pending_bake_ && first_generation_;
}

auto reflection_probe_component::is_dirty() const -> bool
{
    return has_pending_bake_;
}

auto reflection_probe_component::is_bake_complete() const -> bool
{
    if(!has_pending_bake_)
    {
        return true;
    }

    for(const auto frame : generated_frame_)
    {
        if(frame == uint64_t(-1))
        {
            return false;
        }
    }

    return true;
}

auto reflection_probe_component::has_capture() const -> bool
{
    return has_capture_;
}

auto reflection_probe_component::hold_bake_offset(const math::transform& transform) -> const math::vec3&
{
    if(!bake_offset_)
    {
        bake_offset_ = probe_.get_world_capture_offset(transform);
    }
    return *bake_offset_;
}

void reflection_probe_component::mark_capture_ready()
{
    has_capture_ = true;
    captured_offset_ = bake_offset_.value_or(math::vec3(0.0f));
}

auto reflection_probe_component::get_captured_offset() const -> const math::vec3&
{
    return captured_offset_;
}

void reflection_probe_component::set_resolution(probe_resolution resolution)
{
    if(resolution_ == resolution)
    {
        return;
    }

    touch();
    resolution_ = resolution;
    release_resources();

    if(update_mode_ != probe_update_mode::on_demand)
    {
        mark_dirty();
    }
}

void reflection_probe_component::set_capture_sky(bool capture)
{
    if(capture_sky_ == capture)
    {
        return;
    }

    touch();
    capture_sky_ = capture;

    if(update_mode_ != probe_update_mode::on_demand)
    {
        mark_dirty();
    }
}

void reflection_probe_component::set_capture_shadows(bool capture)
{
    if(capture_shadows_ == capture)
    {
        return;
    }

    touch();
    capture_shadows_ = capture;

    if(update_mode_ != probe_update_mode::on_demand)
    {
        mark_dirty();
    }
}
} // namespace unravel
