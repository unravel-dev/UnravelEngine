#include "script_bindings.h"
#include "script_glue_common.h"

#include "../script_interop.h"

#include <engine/rendering/debug_draw_list.h>
#include <engine/rendering/ecs/systems/rendering_system.h>

namespace unravel
{
namespace
{

/// The list scripts draw into, or null while it is off (the player): the calls then store nothing.
auto get_gizmos_draw_list() -> debug_draw_list*
{
    auto& list = engine::context().get_cached<rendering_system>().get_debug_draws();
    return list.is_enabled() ? &list : nullptr;
}

/// A shape of @p kind drawn by the running script (@p owner, @p script_type) into the scene scripts run on now.
auto make_gizmo_shape(debug_shape_kind kind,
                      const math::color& color,
                      float duration,
                      bool depth_test,
                      entt::entity owner,
                      uint32_t script_type) -> debug_shape
{
    debug_shape shape;
    shape.kind = kind;
    shape.color = color;
    shape.duration = duration;
    shape.depth_test = depth_test;
    // Entity id 0 is no entity in the glue (get_entity_from_id).
    shape.owner = owner == entt::entity(0) ? entt::entity(entt::null) : owner;
    shape.script_type = script_type;
    shape.owner_scene = &get_script_scene();
    return shape;
}

void internal_m2n_gizmos_draw(int kind,
                              const math::vec3& a,
                              const math::vec3& b,
                              const math::quat& rotation,
                              float radius,
                              const math::color& color,
                              float duration,
                              bool depth_test,
                              entt::entity owner,
                              uint32_t script_type)
{
    auto* list = get_gizmos_draw_list();
    // Labels and paths have calls of their own.
    if(list == nullptr || kind < int(debug_shape_kind::line) || kind > int(debug_shape_kind::axes))
    {
        return;
    }
    auto shape = make_gizmo_shape(debug_shape_kind(kind), color, duration, depth_test, owner, script_type);
    shape.a = a;
    shape.b = b;
    shape.rotation = rotation;
    shape.radius = radius;
    list->add(std::move(shape));
}

void internal_m2n_gizmos_draw_path(const std::vector<float>& points,
                                   const math::color& color,
                                   bool closed,
                                   float duration,
                                   bool depth_test,
                                   entt::entity owner,
                                   uint32_t script_type)
{
    auto* list = get_gizmos_draw_list();
    const size_t count = points.size() / 3;
    if(list == nullptr || count < 2)
    {
        return;
    }
    const auto point_at = [&points](size_t index)
    {
        return math::vec3{points[index * 3], points[index * 3 + 1], points[index * 3 + 2]};
    };
    // One line per segment; a closed path also joins its last point to its first.
    const size_t segments = closed && count > 2 ? count : count - 1;
    for(size_t i = 0; i < segments; ++i)
    {
        auto shape = make_gizmo_shape(debug_shape_kind::line, color, duration, depth_test, owner, script_type);
        shape.a = point_at(i);
        shape.b = point_at((i + 1) % count);
        if(!list->add(std::move(shape)) && list->get_shapes().size() >= debug_draw_list::MAX_SHAPES)
        {
            return;
        }
    }
}

void internal_m2n_gizmos_draw_label(const math::vec3& position,
                                    const std::string& text,
                                    const math::color& color,
                                    float duration,
                                    entt::entity owner,
                                    uint32_t script_type)
{
    auto* list = get_gizmos_draw_list();
    if(list == nullptr || text.empty())
    {
        return;
    }
    // Labels are drawn on top of everything.
    auto shape = make_gizmo_shape(debug_shape_kind::label, color, duration, false, owner, script_type);
    shape.a = position;
    shape.text = text;
    list->add(std::move(shape));
}

auto internal_m2n_gizmos_script_type(const std::string& type_name) -> uint32_t
{
    auto& list = engine::context().get_cached<rendering_system>().get_debug_draws();
    return list.intern_script_type(type_name);
}

} // namespace

void register_gizmos_script_bindings()
{
    APPLOG_TRACE("{}", __func__);

    auto reg = dotnet::internal_call_registry("Unravel.Core.Gizmos");
    reg.add_internal_call("internal_m2n_gizmos_draw", script_internal_call(internal_m2n_gizmos_draw));
    reg.add_internal_call("internal_m2n_gizmos_draw_path", script_internal_call(internal_m2n_gizmos_draw_path));
    reg.add_internal_call("internal_m2n_gizmos_draw_label", script_internal_call(internal_m2n_gizmos_draw_label));
    reg.add_internal_call("internal_m2n_gizmos_script_type", script_internal_call(internal_m2n_gizmos_script_type));
}

} // namespace unravel
