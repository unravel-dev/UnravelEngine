#include "camera.h"
#include "base/basetypes.hpp"

#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <math/matrix_scale.hpp>

#include <algorithm>

namespace unravel
{
auto camera::get_zoom_factor() const -> float
{
    if(viewport_size_.height == 0)
    {
        return 0.0f;
    }

    return ortho_size_ / (float(viewport_size_.height) / 2.0f);
}

auto camera::get_ppu() const -> float
{
    return float(viewport_size_.height) / (2.0f * ortho_size_);
}

void camera::set_viewport_size(const usize32_t& viewport_size)
{
    viewport_size_ = viewport_size;
    // An empty viewport has no aspect: keep the last one instead of a NaN or infinite projection.
    if(viewport_size.width > 0 && viewport_size.height > 0)
    {
        set_aspect_ratio(float(viewport_size.width) / float(viewport_size.height));
    }
}

auto camera::get_viewport_size() const -> const usize32_t&
{
    return viewport_size_;
}

void camera::set_orthographic_size(float size)
{
    ortho_size_ = size;

    touch();
}

auto camera::get_projection_mode() const -> projection_mode
{
    return projection_mode_;
}

auto camera::get_fov() const -> float
{
    return fov_;
}

auto camera::get_near_clip() const -> float
{
    return near_clip_;
}

auto camera::get_far_clip() const -> float
{
    return far_clip_;
}

auto camera::get_ortho_size() const -> float
{
    return ortho_size_;
}

void camera::set_fov(float fov_degrees)
{
    // Skip if no-op
    if(math::equal(fov_degrees, fov_, math::epsilon<float>()))
    {
        return;
    }

    // Update projection matrix and view frustum
    fov_ = fov_degrees;

    touch();
}

void camera::set_projection_mode(projection_mode mode)
{
    // Bail if this is a no op.
    if(mode == projection_mode_)
    {
        return;
    }

    // Alter the projection mode.
    projection_mode_ = mode;

    touch();
}

void camera::set_near_clip(float distance)
{
    // Skip if this is a no-op
    if(math::equal(distance, near_clip_, math::epsilon<float>()))
    {
        return;
    }

    // Store value
    near_clip_ = distance;

    touch();

    // Make sure near clip is less than the far clip
    if(near_clip_ > far_clip_)
    {
        set_far_clip(near_clip_);
    }
}

void camera::set_far_clip(float distance)
{
    // Skip if this is a no-op
    if(math::equal(distance, far_clip_, math::epsilon<float>()))
    {
        return;
    }

    // Store value
    far_clip_ = distance;

    touch();

    // Make sure near clip is less than the far clip
    if(near_clip_ > far_clip_)
    {
        set_near_clip(far_clip_);
    }
}

auto camera::get_local_bounding_box() const -> math::bbox
{
    if(projection_mode_ == projection_mode::perspective)
    {
        float far_size = math::tan(math::radians<float>(fov_ * 0.5f)) * far_clip_;
        return math::bbox(-far_size * aspect_ratio_,
                          -far_size,
                          near_clip_,
                          far_size * aspect_ratio_,
                          far_size,
                          far_clip_);
    }

    float spread = far_clip_ - near_clip_;
    math::vec3 center = {0.0f, 0.0f, (far_clip_ + near_clip_) * 0.5f};
    float ortho_size = get_ortho_size();
    math::vec3 size = {ortho_size * 2.0f * aspect_ratio_, ortho_size * 2.0f, spread};
    return math::bbox(center - (size / 2.0f), center + (size / 2.0f));
}

void camera::set_aspect_ratio(float aspect, bool is_locked /* = false */)
{
    // Is this a no-op?
    if(math::equal(aspect, aspect_ratio_, math::epsilon<float>()))
    {
        aspect_locked_ = is_locked;
        return;

    } // End if aspect is the same

    // Update camera properties
    aspect_ratio_ = aspect;
    aspect_locked_ = is_locked;
    frustum_dirty_ = true;
    projection_dirty_ = true;
}

auto camera::get_aspect_ratio() const -> float
{
    return aspect_ratio_;
}

auto camera::is_frustum_locked() const -> bool
{
    return frustum_locked_;
}

void camera::lock_frustum(bool locked)
{
    frustum_locked_ = locked;
}

auto camera::get_projection() const -> const math::transform&
{
    // Only update matrix if something has changed
    if(get_projection_mode() == projection_mode::perspective)
    {
        if(projection_dirty_)
        {
            // Generate the updated perspective projection matrix
            float fov_radians = math::radians<float>(get_fov());
            // Reversed depth (gfx::camera_near_depth, gfx::camera_far_depth).
            math::mat4 projection = math::perspective_reversed_zo(fov_radians, aspect_ratio_, near_clip_, far_clip_);

            projection[2][0] += aa_data_.z;
            projection[2][1] += aa_data_.w;
            projection_ = projection;
            // Matrix has been updated
            projection_dirty_ = false;

        } // End if projection matrix needs updating

    } // End if perspective
    else if(get_projection_mode() == projection_mode::orthographic)
    {
        if(projection_dirty_)
        {
            // Generate the updated orthographic projection matrix
            const bool has_viewport = viewport_size_.width > 0 && viewport_size_.height > 0;
            // An empty viewport has no pixels to measure: the half size and the last aspect ratio make the same volume.
            float zoom = has_viewport ? get_zoom_factor() : 1.0f;
            const float half_width = has_viewport ? float(viewport_size_.width) / 2.0f : ortho_size_ * aspect_ratio_;
            const float half_height = has_viewport ? float(viewport_size_.height) / 2.0f : ortho_size_;
            const frect_t rect = {-half_width, half_height, half_width, -half_height};
            math::mat4 projection = math::ortho_reversed_zo(rect.left * zoom,
                                                            rect.right * zoom,
                                                            rect.bottom * zoom,
                                                            rect.top * zoom,
                                                            get_near_clip(),
                                                            get_far_clip());
            // w is 1 here, so the jitter's NDC offset is a translation: a shear would scale it with view depth.
            projection[3][0] += aa_data_.z;
            projection[3][1] += aa_data_.w;
            projection_ = projection;
            // Matrix has been updated
            projection_dirty_ = false;

        } // End if projection matrix needs updating

    } // End if orthographic

    // Return the projection matrix.
    return projection_;
}


auto camera::get_projection_unjittered() const -> math::transform
{
    // The jitter is additive in the terms get_projection puts it in, so subtracting it back out reconstructs the
    // pixel-center-aligned projection exactly.
    math::mat4 projection = get_projection().get_matrix();
    const int jitter_column = get_projection_mode() == projection_mode::orthographic ? 3 : 2;
    projection[jitter_column][0] -= aa_data_.z;
    projection[jitter_column][1] -= aa_data_.w;
    return math::transform(projection);
}

auto camera::get_frustum_unjittered(const math::vec2& widening) const -> math::frustum
{
    const math::vec3 narrowing(1.0f / (1.0f + widening.x), 1.0f / (1.0f + widening.y), 1.0f);
    const math::mat4 projection = math::scale(math::mat4(1.0f), narrowing) * get_projection_unjittered().get_matrix();
    return {get_view(), math::transform(projection)};
}

auto camera::get_view() const -> const math::transform&
{
    return view_;
}

auto camera::get_view_relative() const -> const math::transform&
{
    return view_relative_;
}

auto camera::get_view_inverse() const -> const math::transform&
{
    return view_inverse_;
}

auto camera::get_view_inverse_relative() const -> const math::transform&
{
    return view_inverse_relative_;
}

auto camera::get_view_projection() const -> math::transform
{
    return get_projection() * get_view();
}

auto camera::get_view_projection_unjittered() const -> math::transform
{
    return get_projection_unjittered() * get_view();
}

auto camera::get_prev_view() const -> const math::transform&
{
    return prev_matrices_valid_ ? prev_view_ : view_;
}

auto camera::get_prev_position() const -> const math::vec3&
{
    return prev_matrices_valid_ ? prev_position_ : position_;
}

auto camera::get_prev_projection() const -> const math::transform&
{
    return prev_matrices_valid_ ? prev_projection_ : get_projection();
}

auto camera::get_prev_projection_unjittered() const -> math::transform
{
    // By value: the never-recorded fallback is the CURRENT unjittered projection, which
    // is itself computed on demand (jitter subtracted) rather than stored.
    return prev_matrices_valid_ ? prev_projection_unjittered_ : get_projection_unjittered();
}

auto camera::get_prev_view_projection() const -> math::transform
{
    return get_prev_projection() * get_prev_view();
}

auto camera::get_prev_view_projection_unjittered() const -> math::transform
{
    // Never recorded: degrade to "previous == current" - zero motion, the same sane
    // frame-0 semantic the first recording establishes; temporal consumers then treat
    // the frame as fresh rather than reprojecting through default-constructed identity.
    if(!prev_matrices_valid_)
    {
        return get_view_projection_unjittered();
    }
    return prev_projection_unjittered_ * prev_view_;
}

auto camera::get_prev_view_projection_relative_unjittered() const -> math::transform
{
    if(!prev_matrices_valid_)
    {
        return get_projection_unjittered() * get_view_relative();
    }
    // The view is rigid (lookAt), so zeroing its translation column yields exactly the
    // rotation-only "camera at origin" form - the same matrix look_at builds for
    // view_relative_. Derived here so camera-relative consumers (clouds) share the ONE
    // recorded previous set instead of a second bookkeeping chain.
    math::mat4 prev_view_relative = prev_view_.get_matrix();
    prev_view_relative[3] = math::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    return prev_projection_unjittered_.get_matrix() * prev_view_relative;
}

auto camera::get_view_projection_relative() const -> math::transform
{
    return get_projection() * get_view_relative();
}

auto camera::get_inverse_view_projection_relative() const -> math::mat4
{
    return math::mat4(glm::inverse(glm::dmat4(get_view_projection_relative().get_matrix())));
}

auto camera::get_prev_inverse_view_projection_relative_unjittered() const -> math::mat4
{
    return math::mat4(glm::inverse(glm::dmat4(get_prev_view_projection_relative_unjittered().get_matrix())));
}

void camera::set_pass_view_proj(gfx::render_pass& pass, const math::transform& projection) const
{
    pass.set_view_proj(get_view_relative(), projection, math::value_ptr(position_));
}

auto camera::get_prev_view_projection_from_current_unjittered() const -> math::mat4
{
    const glm::dvec3 move = glm::dvec3(position_) - glm::dvec3(get_prev_position());
    return math::mat4(glm::dmat4(get_prev_view_projection_relative_unjittered().get_matrix()) *
                      glm::translate(glm::dmat4(1.0), move));
}


void camera::look_at(const math::vec3& eye, const math::vec3& at)
{
    look_at(eye, at, math::vec3(0.0f, 1.0f, 0.0f));
}

void camera::look_at(const math::vec3& eye, const math::vec3& at, const math::vec3& up)
{
    look_along(eye, at - eye, up);
}

void camera::look_along(const math::vec3& eye, const math::vec3& forward, const math::vec3& up)
{
    position_ = eye;
    view_relative_ = math::lookAt(math::vec3(0.0f, 0.0f, 0.0f), forward, up);
    view_inverse_relative_ = math::inverse(view_relative_);
    view_ = view_relative_.get_matrix() * math::transform::translation(-eye).get_matrix();
    view_inverse_ = math::inverse(view_);

    touch();
}

auto camera::get_position() const -> const math::vec3&
{
    return position_;
}

auto camera::x_unit_axis() const -> math::vec3
{
    return view_inverse_.x_unit_axis();
}
auto camera::y_unit_axis() const -> math::vec3
{
    return view_inverse_.y_unit_axis();
}

auto camera::z_unit_axis() const -> math::vec3
{
    return view_inverse_.z_unit_axis();
}

auto camera::get_frustum() const -> const math::frustum&
{
    // A locked frustum does not read the projection below, but the threads this call prepares the camera for do.
    get_projection();

    // Recalculate frustum if necessary
    if(frustum_dirty_ && !frustum_locked_)
    {
        frustum_.update(get_view(), get_projection());
        frustum_dirty_ = false;

        // Also build the frustum / volume that represents the space between the
        // camera position and its near plane. This frustum represents the
        // 'volume' that can end up clipping geometry.

        clipping_volume_ = frustum_;
        clipping_volume_.planes[math::volume_plane::far_plane].data.w =
            -clipping_volume_.planes[math::volume_plane::near_plane].data.w; // At near plane
        clipping_volume_.planes[math::volume_plane::near_plane].data.w =
            //-math::dot((math::vec3&)_clipping_volume.planes[math::volume_plane::near_plane],
            //		   get_position()); // At camera
            -math::plane::dot_coord(clipping_volume_.planes[math::volume_plane::near_plane], get_position());
        // The corner points also need adjusting in this case such that they sit
        // precisely on the new planes.
        clipping_volume_.points[math::volume_geometry_point::left_bottom_far] =
            clipping_volume_.points[math::volume_geometry_point::left_bottom_near];
        clipping_volume_.points[math::volume_geometry_point::left_top_far] =
            clipping_volume_.points[math::volume_geometry_point::left_top_near];
        clipping_volume_.points[math::volume_geometry_point::right_bottom_far] =
            clipping_volume_.points[math::volume_geometry_point::right_bottom_near];
        clipping_volume_.points[math::volume_geometry_point::right_top_far] =
            clipping_volume_.points[math::volume_geometry_point::right_top_near];
        clipping_volume_.points[math::volume_geometry_point::left_bottom_near] = clipping_volume_.position;
        clipping_volume_.points[math::volume_geometry_point::left_top_near] = clipping_volume_.position;
        clipping_volume_.points[math::volume_geometry_point::right_bottom_near] = clipping_volume_.position;
        clipping_volume_.points[math::volume_geometry_point::right_top_near] = clipping_volume_.position;

    } // End if recalc frustum

    // Return the frustum
    return frustum_;
}

auto camera::get_clipping_volume() const -> const math::frustum&
{
    // Recalculate frustum if necessary
    if(frustum_dirty_ && !frustum_locked_)
    {
        get_frustum();
    }

    // Return the clipping volume
    return clipping_volume_;
}

auto camera::classify_aabb(const math::bbox& bounds) const -> math::volume_query
{
    // Recompute the frustum as necessary.
    const math::frustum& f = get_frustum();

    // Request that frustum classifies
    return f.classify_aabb(bounds);
}

auto camera::test_aabb(const math::bbox& bounds) const -> bool
{
    // Recompute the frustum as necessary.
    const math::frustum& f = get_frustum();

    // Request that frustum classifies
    return f.test_aabb(bounds);
}

auto camera::classify_obb(const math::bbox& bounds, const math::transform& t) const -> math::volume_query
{
    // Recompute the frustum as necessary.
    const math::frustum& f = get_frustum();

    // Request that frustum classifies
    return f.classify_obb(bounds, t);
}

auto camera::test_obb(const math::bbox& bounds, const math::transform& t) const -> bool
{
    // Recompute the frustum as necessary.
    const math::frustum& f = get_frustum();

    // Request that frustum classifies
    return f.test_obb(bounds, t);
}

auto camera::test_billboard(float size, const math::transform& t) const -> bool
{
    // Recompute the frustum as necessary.
    const math::frustum& f = get_frustum();

    auto center = t.get_position();
    // 2) Build our test-sphere
    float radius = size * glm::root_two<float>();
    math::bsphere sphere{center, radius};

    return f.test_sphere(sphere);
}

auto camera::world_to_viewport(const math::vec3& pos) const -> math::vec3
{
    auto view_proj = get_view_projection_unjittered();

    // Transform the point into clip space
    math::vec4 clip = view_proj * math::vec4{pos.x, pos.y, pos.z, 1.0f};

    // Project!
    const float recip_w = 1.0f / clip.w;
    clip.x *= recip_w;
    clip.y *= recip_w;
    clip.z *= recip_w;

    // Pixels of the viewport, from its top left corner.
    math::vec3 point;
    point.x = ((clip.x * 0.5f) + 0.5f) * float(viewport_size_.width);
    point.y = ((clip.y * -0.5f) + 0.5f) * float(viewport_size_.height);
    point.z = clip.z;
    return point;
}

auto camera::world_to_view_depth(const math::vec3& pos) const -> float
{
    return get_view().transform_coord(pos).z;
}

auto camera::viewport_to_ray(const math::vec2& point, math::vec3& vec_ray_start, math::vec3& vec_ray_dir) const -> bool
{
    // No viewport yet (a host sizes the camera when it first shows it): there is no screen to cast from.
    if(viewport_size_.width == 0 || viewport_size_.height == 0)
    {
        return false;
    }

    // Ensure we have an up-to-date projection and view matrix
    math::transform mtx_proj = get_projection();
    math::transform mtx_view = get_view();
    math::transform mtx_inv_view = math::inverse(mtx_view);

    // Transform pick position from viewport to normalized device coordinates (NDC)
    float ndc_x = 2.0f * point.x / float(viewport_size_.width) - 1.0f;
    float ndc_y = 2.0f * point.y / float(viewport_size_.height) - 1.0f;

           // Ensure projection matrix values are valid
    if (math::abs(mtx_proj[0][0]) < math::epsilon<float>() || math::abs(mtx_proj[1][1]) < math::epsilon<float>())
    {
        return false;
    }

    math::vec3 cursor(ndc_x / mtx_proj[0][0], -ndc_y / mtx_proj[1][1], 1.0f);

    if (get_projection_mode() == projection_mode::orthographic)
    {
        vec_ray_start = mtx_inv_view.transform_coord(cursor);
        vec_ray_dir = math::normalize(mtx_inv_view[2]); // Z-axis direction
    }
    else
    {
        vec_ray_start = mtx_inv_view.get_position();
        vec_ray_dir = math::normalize(mtx_inv_view.transform_normal(cursor));
    }

    return true;
}

auto camera::viewport_to_world_at_depth(const math::vec2& point, float depth, math::vec3& position_out) const -> bool
{
    math::vec3 ray_start;
    math::vec3 ray_dir;
    if(!viewport_to_ray(point, ray_start, ray_dir))
    {
        return false;
    }
    // The ray starts at the eye (perspective) or on a plane in front of it (orthographic), and off
    // center it leans away from the view direction: walk it until the depth is reached.
    const float start_depth = world_to_view_depth(ray_start);
    const float depth_per_unit = get_view().transform_normal(ray_dir).z;
    if(math::abs(depth_per_unit) < math::epsilon<float>())
    {
        return false;
    }
    position_out = ray_start + ray_dir * ((depth - start_depth) / depth_per_unit);
    return true;
}

auto camera::viewport_to_world(const math::vec2& point, const math::plane& pl, math::vec3& world_pos, bool clip) const
    -> bool
{
    if(clip && ((point.x < 0.0f) || (point.x > float(viewport_size_.width)) || (point.y < 0.0f) ||
                (point.y > float(viewport_size_.height))))
    {
        return false;
    }

    math::vec3 pick_ray_dir;
    math::vec3 pick_ray_origin;
    // Convert the screen coordinates to a ray.
    if(!viewport_to_ray(point, pick_ray_origin, pick_ray_dir))
    {
        return false;
    }

    // Get the length of the 'adjacent' side of the virtual triangle formed
    // by the direction and normal.
    float proj_ray_length = math::plane::dot_normal(pl, pick_ray_dir);
    if(math::abs<float>(proj_ray_length) < math::epsilon<float>())
    {
        return false;
    }

    // Calculate distance to plane along its normal
    float distance = math::plane::dot_normal(pl, pick_ray_origin) + pl.data.w;

    // If both the "direction" and origin are on the same side of the plane
    // then we can't possibly intersect (perspective rule only)
    if(get_projection_mode() == projection_mode::perspective)
    {
        int distance_sign = (distance > 0) ? 1 : (distance < 0) ? -1 : 0;
        int length_sign = (proj_ray_length > 0) ? 1 : (proj_ray_length < 0) ? -1 : 0;
        if(distance_sign == length_sign)
        {
            return false;
        }

    } // End if perspective

    // Calculate the actual interval (Distance along the adjacent side / length of
    // adjacent side).
    distance /= -proj_ray_length;

    // Store the results
    world_pos = pick_ray_origin + (pick_ray_dir * distance);

    // Success!
    return true;
}

auto camera::project_to_quad(const math::vec2& viewport_point,
                          const math::transform& quad_transform,
                          uint32_t quad_width,
                          uint32_t quad_height,
                          math::vec2& pixel_out) const -> bool
{
    const math::vec3 quad_center = quad_transform.get_position();
    const math::vec3 quad_normal = quad_transform.z_unit_axis();
    const auto plane = math::plane::from_point_normal(quad_center, quad_normal);

    math::vec3 world_pos;
    if(!viewport_to_world(viewport_point, plane, world_pos, false))
    {
        pixel_out = math::vec2(-1.0f, -1.0f);
        return false;
    }

    const math::vec3 local = quad_transform.inverse_transform_coord(world_pos);
    if(local.x < -0.5f || local.x > 0.5f || local.y < -0.5f || local.y > 0.5f)
    {
        pixel_out = math::vec2(-1.0f, -1.0f);
        return false;
    }
    pixel_out.x = (local.x + 0.5f) * static_cast<float>(quad_width);
    pixel_out.y = (0.5f - local.y) * static_cast<float>(quad_height);
    return true;
}

auto camera::viewport_to_major_axis(const math::vec2& point,
                                    const math::vec3& origin,
                                    math::vec3& world_pos,
                                    math::vec3& major_axis) const -> bool
{
    return viewport_to_major_axis(point, origin, z_unit_axis(), world_pos, major_axis);
}

auto camera::viewport_to_major_axis(const math::vec2& point,
                                    const math::vec3& origin,
                                    const math::vec3& normal,
                                    math::vec3& world_pos,
                                    math::vec3& major_axis) const -> bool
{
    // First select the major axis plane based on the specified normal
    major_axis = math::vec3(1, 0, 0); // YZ

    // Get absolute normal vector
    float x = math::abs<float>(normal.x);
    float y = math::abs<float>(normal.y);
    float z = math::abs<float>(normal.z);

    // If all the components are effectively equal, select one plane
    if(math::abs<float>(x - y) < math::epsilon<float>() && math::abs<float>(x - z) < math::epsilon<float>())
    {
        major_axis = math::vec3(0, 0, 1); // XY

    } // End if components equal
    else
    {
        // Calculate which component of the normal is the major axis
        float norm = x;
        if(norm < y)
        {
            norm = y;
            major_axis = math::vec3(0, 1, 0);
        } // XZ
        if(norm < z)
        {
            norm = z;
            major_axis = math::vec3(0, 0, 1);
        } // XY

    } // End if perform compare

    // Generate the intersection plane based on this information
    // and pass through to the standard viewportToWorld method
    math::plane p = math::plane::from_point_normal(origin, major_axis);
    return viewport_to_world(point, p, world_pos, false);
}

void camera::set_aa_data(const usize32_t& viewport_size,
                         std::uint32_t temporal_frame_index,
                         std::uint32_t temporal_aa_samples,
                         float jitter_amplitude)
{
    if(temporal_aa_samples > 1)
    {
        float SampleX = 0.0f;
        float SampleY = 0.0f;
        math::taa_subpixel_offset_halton(temporal_frame_index % temporal_aa_samples, SampleX, SampleY);

        const float amp = std::clamp(jitter_amplitude, 0.0f, 1.5f);
        SampleX *= amp;
        SampleY *= amp;

        aa_data_ = math::vec4(float(temporal_frame_index & 0xFFFFu),
                              float(temporal_aa_samples),
                              SampleX,
                              SampleY);

        float width = static_cast<float>(viewport_size.width);
        float height = static_cast<float>(viewport_size.height);
        aa_data_.z *= (2.0f / width);
        aa_data_.w *= (2.0f / height);
    }
    else
    {
        aa_data_ = math::vec4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    projection_dirty_ = true;
    // Resolved here, on the thread that renders: pool threads read the projection through get_projection() during the
    // run, and the frustum may be clean or locked, so nothing else has to rebuild it before they start.
    get_projection();
}

void camera::record_current_matrices()
{
    // ONCE PER RENDER FRAME: a camera rendered more than once in a frame (a preview
    // inset, future multi-view) must not re-record, or the previous set collapses onto
    // the current one and every temporal consumer's reprojection silently degrades to
    // a jitter-only offset.
    const std::uint32_t render_frame = gfx::get_render_frame();
    if(prev_record_frame_ == render_frame)
    {
        return;
    }
    prev_record_frame_ = render_frame;

    // Matrices THIS frame renders with; the pipeline calls this after the camera has
    // been moved to the current transform AND the frame's jitter has been applied, so
    // both the jittered and unjittered pairs recorded here are the frame's final ones.
    const math::transform frame_view = get_view();
    const math::transform frame_proj = get_projection();
    const math::transform frame_proj_unjittered = get_projection_unjittered();

    // Promote the set recorded on the previous call: those are the matrices the
    // previous frame actually rendered with. Snapshotting get_view() directly here
    // would capture the CURRENT view (the camera already moved), which cancels the
    // view term in the reprojection and reduces it to a jitter-only offset.
    prev_view_ = prev_matrices_valid_ ? frame_view_ : frame_view;
    prev_position_ = prev_matrices_valid_ ? frame_position_ : position_;
    prev_projection_ = prev_matrices_valid_ ? frame_projection_ : frame_proj;
    prev_projection_unjittered_ =
        prev_matrices_valid_ ? frame_projection_unjittered_ : frame_proj_unjittered;

    frame_view_ = frame_view;
    frame_position_ = position_;
    frame_projection_ = frame_proj;
    frame_projection_unjittered_ = frame_proj_unjittered;
    prev_matrices_valid_ = true;
}

auto camera::get_aa_data() const -> const math::vec4&
{
    return aa_data_;
}

auto camera::is_jittered() const -> bool
{
    return aa_data_.y > 1.0f;
}

void camera::touch()
{
    // All modifications require projection matrix and
    // frustum to be updated.
    projection_dirty_ = true;
    frustum_dirty_ = true;
}

auto camera::get_face_camera(uint32_t face, const math::transform& transform) -> camera
{
    camera cam;
    cam.set_fov(90.0f);
    cam.set_aspect_ratio(1.0f, true);
    cam.set_near_clip(0.01f);
    cam.set_far_clip(256.0f);

    // The faces look along the world axes from the transform's position: a cubemap is looked up by world
    // direction, so the transform's rotation and scale do not turn them.
    math::vec3 X(1, 0, 0);
    math::vec3 Y(0, 1, 0);
    math::vec3 Z(0, 0, 1);
    math::transform t;
    // Generate the correct view matrix for the frustum

    switch(face)
    {
        case 0: // right
            t.set_rotation(-Z, +Y, +X);
            break;
        case 1: // left
            t.set_rotation(+Z, +Y, -X);
            break;
        case 2: // up
            t.set_rotation(+X, -Z, +Y);
            break;
        case 3: // down
            t.set_rotation(+X, +Z, -Y);
            break;
        case 4: // front
            t.set_rotation(+X, +Y, +Z);
            break;
        case 5: // back
            t.set_rotation(-X, +Y, -Z);
            break;
    }

    t.set_position(transform.get_position());

    // Set new transform
    cam.look_along(t.get_position(), t.z_unit_axis(), t.y_unit_axis());
    return cam;
}
} // namespace unravel
