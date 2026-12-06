#include "debug_draw_renderer.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/font.h>

#include <graphics/debugdraw.h>
#include <graphics/render_pass.h>

#include <bx/math.h>
#include <hpp/optional.hpp>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{
/// The view's height in pixels per label line: labels keep their size on screen at any capture size.
constexpr float DEBUG_LABEL_VIEW_LINES = 40.0f;
constexpr std::uint32_t DEBUG_LABEL_MIN_PIXELS = 14;
constexpr std::uint32_t DEBUG_LABEL_MAX_PIXELS = 64;
/// The plate behind label text, so it reads over any background. An outline does not fit at label sizes: the glyphs'
/// distance field has about a pixel of room around each glyph there, and a wider outline fills the glyph's quad.
const math::color DEBUG_LABEL_BACKGROUND{0.0f, 0.0f, 0.0f, 0.55f};
/// An arrow's head: its share of the arrow's length, and its radius per length of the head.
constexpr float DEBUG_ARROW_HEAD_SHARE = 0.2f;
constexpr float DEBUG_ARROW_HEAD_RADIUS = 0.35f;

auto debug_draw_to_bx(const math::vec3& v) -> bx::Vec3
{
    return {v.x, v.y, v.z};
}

void debug_draw_line(DebugDrawEncoder& dd, const math::vec3& from, const math::vec3& to)
{
    dd.moveTo(from.x, from.y, from.z);
    dd.lineTo(to.x, to.y, to.z);
}

void debug_draw_arrow(DebugDrawEncoder& dd, const debug_shape& shape)
{
    const math::vec3 delta = shape.b - shape.a;
    const float length = math::length(delta);
    if(length <= 0.0f)
    {
        return;
    }
    const math::vec3 dir = delta / length;
    const float head = length * DEBUG_ARROW_HEAD_SHARE;
    const math::vec3 head_base = shape.b - dir * head;
    debug_draw_line(dd, shape.a, head_base);
    dd.drawCone(debug_draw_to_bx(head_base), debug_draw_to_bx(shape.b), head * DEBUG_ARROW_HEAD_RADIUS);
}

void debug_draw_wire_box(DebugDrawEncoder& dd, const debug_shape& shape)
{
    // The unit cube (-1..1) scaled to half the size, turned and moved into place.
    math::transform box;
    box.set_position(shape.a);
    box.set_rotation(shape.rotation);
    box.set_scale(shape.b * 0.5f);
    bx::Obb obb;
    std::copy_n(static_cast<const float*>(box), 16, obb.mtx);
    dd.draw(obb);
}

void debug_draw_wire_sphere(DebugDrawEncoder& dd, const debug_shape& shape)
{
    // Three great circles, one around each axis.
    dd.drawCircle(Axis::X, shape.a.x, shape.a.y, shape.a.z, shape.radius, 0.0f);
    dd.drawCircle(Axis::Y, shape.a.x, shape.a.y, shape.a.z, shape.radius, 0.0f);
    dd.drawCircle(Axis::Z, shape.a.x, shape.a.y, shape.a.z, shape.radius, 0.0f);
}

void debug_draw_wire_capsule(DebugDrawEncoder& dd, const debug_shape& shape)
{
    if(math::distance(shape.a, shape.b) <= 0.0f)
    {
        debug_draw_wire_sphere(dd, shape);
        return;
    }
    dd.drawCapsule(debug_draw_to_bx(shape.a), debug_draw_to_bx(shape.b), shape.radius);
}

void debug_draw_circle(DebugDrawEncoder& dd, const debug_shape& shape)
{
    const float normal_length = math::length(shape.b);
    const math::vec3 normal = normal_length > 0.0f ? shape.b / normal_length : math::vec3{0.0f, 1.0f, 0.0f};
    dd.drawCircle(debug_draw_to_bx(normal), debug_draw_to_bx(shape.a), shape.radius, 0.0f);
}

void debug_draw_axes(DebugDrawEncoder& dd, const debug_shape& shape)
{
    // Each axis in its own colour: x red, y green, z blue.
    const math::vec3 axes[3] = {shape.rotation * math::vec3{1.0f, 0.0f, 0.0f},
                                shape.rotation * math::vec3{0.0f, 1.0f, 0.0f},
                                shape.rotation * math::vec3{0.0f, 0.0f, 1.0f}};
    const math::color colors[3] = {math::color(0.9f, 0.2f, 0.2f, 1.0f),
                                   math::color(0.3f, 0.85f, 0.2f, 1.0f),
                                   math::color(0.2f, 0.45f, 1.0f, 1.0f)};
    for(int i = 0; i < 3; ++i)
    {
        dd.setColor(colors[i]);
        debug_draw_line(dd, shape.a, shape.a + axes[i] * shape.radius);
    }
}

void debug_draw_shape(DebugDrawEncoder& dd, const debug_shape& shape)
{
    switch(shape.kind)
    {
        case debug_shape_kind::line:
            debug_draw_line(dd, shape.a, shape.b);
            break;
        case debug_shape_kind::arrow:
            debug_draw_arrow(dd, shape);
            break;
        case debug_shape_kind::wire_box:
            debug_draw_wire_box(dd, shape);
            break;
        case debug_shape_kind::wire_sphere:
            debug_draw_wire_sphere(dd, shape);
            break;
        case debug_shape_kind::wire_capsule:
            debug_draw_wire_capsule(dd, shape);
            break;
        case debug_shape_kind::circle:
            debug_draw_circle(dd, shape);
            break;
        case debug_shape_kind::axes:
            debug_draw_axes(dd, shape);
            break;
        case debug_shape_kind::label:
            break;
    }
}

auto debug_label_pixel_size(const usize32_t& size) -> std::uint32_t
{
    const auto pixels = std::uint32_t(std::lround(float(size.height) / DEBUG_LABEL_VIEW_LINES));
    return std::clamp(pixels, DEBUG_LABEL_MIN_PIXELS, DEBUG_LABEL_MAX_PIXELS);
}

/**
 * Where @p world lands in the view's target, in its pixels from the top left. The target can have another size than
 * the camera's viewport (a render scale, a preset's pixels), so the point is scaled from one to the other.
 */
auto debug_label_target_point(const camera& cam, const math::vec3& world, const usize32_t& target_size)
    -> hpp::optional<math::vec2>
{
    const auto& viewport_size = cam.get_viewport_size();
    if(viewport_size.width == 0 || viewport_size.height == 0)
    {
        return hpp::nullopt;
    }
    const auto point = cam.world_to_viewport(world);
    return math::vec2{point.x * float(target_size.width) / float(viewport_size.width),
                      point.y * float(target_size.height) / float(viewport_size.height)};
}
} // namespace

debug_draw_renderer::debug_draw_renderer() = default;

debug_draw_renderer::~debug_draw_renderer()
{
    release();
}

void debug_draw_renderer::release()
{
    label_text_.reset();
    label_fonts_.clear();
    label_font_source_.reset();
}

void debug_draw_renderer::draw(const debug_draw_list& list,
                               const scene* scn,
                               const camera& cam,
                               const gfx::render_view& rview)
{
    APP_SCOPE_PERF("Rendering/Debug Draw");

    // The colour with the scene's depth, as the editor's gizmos draw; a view without one draws every shape on top.
    const auto& with_depth = rview.fbo_find("OBUFFER_DEPTH");
    const auto& color_only = rview.fbo_find("OBUFFER");
    const auto& target = with_depth ? with_depth : color_only;
    if(!target)
    {
        return;
    }

    // Both passes run in every frame the view draws debug shapes, empty or not: GPU times are reported by view id,
    // and passes that come and go would shift the views after them.
    draw_shapes(list, scn, cam, *target, with_depth != nullptr);
    draw_labels(list, scn, cam, *target);
}

void debug_draw_renderer::draw_shapes(const debug_draw_list& list,
                                      const scene* scn,
                                      const camera& cam,
                                      const gfx::frame_buffer& target,
                                      bool has_depth)
{
    gfx::render_pass pass("Debug Draw Pass");
    pass.bind(&target);
    // Drawn over the finished image, after temporal AA: a jittered projection would shake every line.
    pass.set_view_proj(cam.get_view(), cam.get_projection_unjittered());

    gfx::dd_raii dd(pass.id);
    for(const auto& shape : list.get_shapes())
    {
        if(shape.owner_scene != scn || shape.kind == debug_shape_kind::label)
        {
            continue;
        }
        DebugDrawEncoderScopePush scope(dd.encoder);
        // The shapes never write depth: overlays drawn after them test against the scene's own.
        dd.encoder.setState(shape.depth_test && has_depth, false, true);
        dd.encoder.setWireframe(true);
        dd.encoder.setColor(shape.color);
        debug_draw_shape(dd.encoder, shape);
    }
}

void debug_draw_renderer::draw_labels(const debug_draw_list& list,
                                      const scene* scn,
                                      const camera& cam,
                                      const gfx::frame_buffer& target)
{
    const auto size = target.get_size();
    gfx::render_pass pass("Debug Draw Labels");
    pass.bind(&target);
    float view[16];
    bx::mtxIdentity(view);
    float proj[16];
    // Pixels with the origin at the top left, as the glyphs are laid out.
    bx::mtxOrtho(proj, 0.0f, float(size.width), float(size.height), 0.0f, 0.0f, 100.0f, 0.0f, false);
    pass.set_view_proj(view, proj);

    const auto has_labels = std::any_of(list.get_shapes().begin(),
                                        list.get_shapes().end(),
                                        [scn](const debug_shape& shape)
                                        {
                                            return shape.owner_scene == scn && shape.kind == debug_shape_kind::label;
                                        });
    if(!has_labels || size.width == 0 || size.height == 0)
    {
        return;
    }
    const auto* label_font = get_label_font(debug_label_pixel_size(size));
    if(label_font == nullptr)
    {
        return;
    }

    if(!label_text_)
    {
        label_text_ = std::make_unique<text_buffer_builder>();
        label_text_->get_buffer(FONT_TYPE_DISTANCE_OUTLINE_DROP_SHADOW_IMAGE, gfx::buffer_type::Transient);
    }
    auto& manager = label_text_->manager;
    const auto buffer = label_text_->buffers.front().handle;
    manager.clear_text_buffer(buffer);
    manager.set_outline_width(buffer, 0.0f);
    manager.set_drop_shadow_color(buffer, math::color::transparent());
    manager.set_style(buffer, gfx::style_background);
    manager.set_background_color(buffer, DEBUG_LABEL_BACKGROUND);

    text_metrics measure;
    const float line_height = label_font->get_line_height();
    const float near_clip = cam.get_near_clip();
    for(const auto& shape : list.get_shapes())
    {
        if(shape.owner_scene != scn || shape.kind != debug_shape_kind::label || shape.text.empty())
        {
            continue;
        }
        // A point behind the camera projects mirrored.
        if(cam.world_to_view_depth(shape.a) <= near_clip)
        {
            continue;
        }
        const auto target_point = debug_label_target_point(cam, shape.a, size);
        if(!target_point)
        {
            continue;
        }
        const auto& point = *target_point;
        measure.metrics.clear_text();
        measure.metrics.append_text(label_font->handle, shape.text.c_str());
        const float width = measure.metrics.get_width();
        // Centred over the point, the text's bottom at the point.
        const float left = point.x - width * 0.5f;
        const float top = point.y - line_height;
        if(left > float(size.width) || left + width < 0.0f || top > float(size.height) || point.y < 0.0f)
        {
            continue;
        }
        manager.set_text_color(buffer, shape.color);
        manager.set_pen_origin(buffer, left, top);
        manager.set_pen_position(buffer, left, top);
        manager.append_text(buffer, label_font->handle, shape.text.c_str());
    }

    manager.submit_text_buffer(buffer, label_font->handle, pass.id);
}

auto debug_draw_renderer::get_label_font(std::uint32_t pixel_size) -> const scaled_font*
{
    auto source = font::default_regular().try_get();
    if(!source || !source->is_valid())
    {
        return nullptr;
    }
    if(source != label_font_source_)
    {
        label_fonts_.clear();
        label_font_source_ = source;
    }
    auto& scaled = label_fonts_[pixel_size];
    if(!scaled)
    {
        scaled = source->get_scaled_font(pixel_size);
    }
    return scaled->is_valid() ? scaled.get() : nullptr;
}

} // namespace unravel
