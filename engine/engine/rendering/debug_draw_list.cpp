#include "debug_draw_list.h"

#include <logging/logging.h>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{
auto debug_draw_is_finite(const math::vec3& v) -> bool
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

auto debug_draw_is_finite(const math::quat& q) -> bool
{
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

/// Whether every value the shape's kind reads is a number.
auto debug_draw_has_finite_values(const debug_shape& shape) -> bool
{
    return debug_draw_is_finite(shape.a) && debug_draw_is_finite(shape.b) && debug_draw_is_finite(shape.rotation) &&
           std::isfinite(shape.radius);
}

/// Cuts @p text to at most @p max_bytes without splitting a UTF-8 character.
void debug_draw_cut_utf8(std::string& text, std::size_t max_bytes)
{
    if(text.size() <= max_bytes)
    {
        return;
    }
    std::size_t end = max_bytes;
    // A continuation byte (10xxxxxx) belongs to the character that starts before it.
    while(end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u)
    {
        --end;
    }
    text.resize(end);
}

auto debug_draw_has_duration(const debug_shape& shape) -> bool
{
    return shape.duration > 0.0f;
}

/// Removes the shapes @p pred picks and returns how many labels remain.
template<typename Pred>
auto debug_draw_remove_shapes(std::vector<debug_shape>& shapes, Pred pred) -> std::size_t
{
    shapes.erase(std::remove_if(shapes.begin(), shapes.end(), pred), shapes.end());
    return std::size_t(std::count_if(shapes.begin(),
                                     shapes.end(),
                                     [](const debug_shape& shape)
                                     {
                                         return shape.kind == debug_shape_kind::label;
                                     }));
}
} // namespace

auto to_string(debug_shape_kind kind) -> const char*
{
    switch(kind)
    {
        case debug_shape_kind::line:
            return "line";
        case debug_shape_kind::arrow:
            return "arrow";
        case debug_shape_kind::wire_box:
            return "wire_box";
        case debug_shape_kind::wire_sphere:
            return "wire_sphere";
        case debug_shape_kind::wire_capsule:
            return "wire_capsule";
        case debug_shape_kind::circle:
            return "circle";
        case debug_shape_kind::axes:
            return "axes";
        case debug_shape_kind::label:
            return "label";
    }
    return "line";
}

auto to_string(debug_draw_source source) -> const char*
{
    return source == debug_draw_source::gizmo ? "gizmo" : "game";
}

debug_draw_list::debug_draw_list()
{
    script_type_names_.emplace_back();
}

void debug_draw_list::set_enabled(bool enabled)
{
    enabled_ = enabled;
    if(!enabled_)
    {
        clear();
    }
}

auto debug_draw_list::is_enabled() const -> bool
{
    return enabled_;
}

auto debug_draw_list::add(debug_shape shape) -> bool
{
    if(!enabled_ || !debug_draw_has_finite_values(shape))
    {
        return false;
    }
    if(shapes_.size() >= MAX_SHAPES)
    {
        warn_cap(warned_shapes_,
                 "Gizmos hold 16384 shapes at once, and the shapes drawn past that are not drawn. Draw fewer shapes "
                 "or give them shorter durations.");
        return false;
    }
    const bool is_label = shape.kind == debug_shape_kind::label;
    if(is_label && label_count_ >= MAX_LABELS)
    {
        warn_cap(warned_labels_,
                 "Gizmos hold 512 labels at once, and the labels drawn past that are not drawn. Draw fewer labels "
                 "or give them shorter durations.");
        return false;
    }
    if(is_label)
    {
        debug_draw_cut_utf8(shape.text, MAX_LABEL_BYTES);
        ++label_count_;
    }
    else
    {
        shape.text.clear();
    }
    if(is_gizmo_pass_)
    {
        shape.source = debug_draw_source::gizmo;
        shape.owner_scene = gizmo_pass_scene_;
        shape.duration = 0.0f;
    }
    if(!std::isfinite(shape.duration) || shape.duration < 0.0f)
    {
        shape.duration = 0.0f;
    }
    shape.expiry = time_ + double(shape.duration);
    shapes_.emplace_back(std::move(shape));
    return true;
}

void debug_draw_list::begin_frame(bool scripts_update, double seconds)
{
    if(scripts_update)
    {
        drop_frame_shapes(debug_draw_source::game);
    }
    advance(seconds);
}

void debug_draw_list::end_play()
{
    clear(debug_draw_source::game);
    reset_cap_warnings();
}

void debug_draw_list::advance(double seconds)
{
    if(std::isfinite(seconds) && seconds > 0.0)
    {
        time_ += seconds;
    }
    const double now = time_;
    label_count_ = debug_draw_remove_shapes(shapes_,
                                            [now](const debug_shape& shape)
                                            {
                                                return debug_draw_has_duration(shape) && shape.expiry <= now;
                                            });
}

auto debug_draw_list::get_time() const -> double
{
    return time_;
}

void debug_draw_list::drop_frame_shapes(debug_draw_source source)
{
    label_count_ = debug_draw_remove_shapes(shapes_,
                                            [source](const debug_shape& shape)
                                            {
                                                return shape.source == source && !debug_draw_has_duration(shape);
                                            });
}

void debug_draw_list::clear(debug_draw_source source)
{
    label_count_ = debug_draw_remove_shapes(shapes_,
                                            [source](const debug_shape& shape)
                                            {
                                                return shape.source == source;
                                            });
}

void debug_draw_list::begin_gizmo_pass(const scene* scn)
{
    clear(debug_draw_source::gizmo);
    gizmo_pass_scene_ = scn;
    is_gizmo_pass_ = true;
}

void debug_draw_list::end_gizmo_pass()
{
    gizmo_pass_scene_ = nullptr;
    is_gizmo_pass_ = false;
}

void debug_draw_list::clear()
{
    shapes_.clear();
    label_count_ = 0;
}

void debug_draw_list::reset_cap_warnings()
{
    warned_shapes_ = false;
    warned_labels_ = false;
}

auto debug_draw_list::get_shapes() const -> const std::vector<debug_shape>&
{
    return shapes_;
}

auto debug_draw_list::has_shapes_of(const scene* scn) const -> bool
{
    return std::any_of(shapes_.begin(),
                       shapes_.end(),
                       [scn](const debug_shape& shape)
                       {
                           return shape.owner_scene == scn;
                       });
}

auto debug_draw_list::get_seconds_left(const debug_shape& shape) const -> double
{
    if(!debug_draw_has_duration(shape))
    {
        return -1.0;
    }
    return std::max(0.0, shape.expiry - time_);
}

auto debug_draw_list::intern_script_type(hpp::string_view name) -> std::uint32_t
{
    if(name.empty())
    {
        return 0;
    }
    std::string key(name.data(), name.size());
    auto it = script_type_ids_.find(key);
    if(it != script_type_ids_.end())
    {
        return it->second;
    }
    const auto id = std::uint32_t(script_type_names_.size());
    script_type_names_.push_back(key);
    script_type_ids_.emplace(std::move(key), id);
    return id;
}

auto debug_draw_list::get_script_type_name(std::uint32_t id) const -> const std::string&
{
    if(id >= script_type_names_.size())
    {
        return script_type_names_.front();
    }
    return script_type_names_[id];
}

void debug_draw_list::warn_cap(bool& warned, const char* message)
{
    if(warned)
    {
        return;
    }
    warned = true;
    APPLOG_WARNING("{}", message);
}

} // namespace unravel
