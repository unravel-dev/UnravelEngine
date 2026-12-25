#include "script_component.h"
#include <engine/animation/animation_player.h>
#include <engine/animation/ecs/components/animation_component.h>
#include <engine/animation/ecs/components/animation_listeners.h>
#include <dotnetpp/dotnetpp.h>

#include <engine/ecs/components/transform_component.h>
#include <engine/physics/backend/contact_events.h>
#include <engine/physics/destruction/destructible_runtime.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <algorithm>
#include <iterator>
namespace unravel
{

namespace
{

auto to_managed_contact_point(const manifold_point& manifold, bool use_b = false) -> dotnetpp_backend::managed_interface::manifold_point
{
    using converter = dotnetpp_backend::managed_interface::converter;
    using managed_vector = dotnetpp_backend::managed_interface::vector3;
    dotnetpp_backend::managed_interface::manifold_point result;
    result.point = converter::convert<math::vec3, managed_vector>(use_b ? manifold.b : manifold.a);
    result.normal = converter::convert<math::vec3, managed_vector>(use_b ? manifold.normal_on_b : manifold.normal_on_a);
    result.distance = manifold.distance;
    result.impulse = manifold.impulse;
    result.speed = manifold.speed;
    return result;
}

auto to_managed_contact_points(const std::vector<manifold_point>& manifolds, bool use_b = false) -> std::vector<dotnetpp_backend::managed_interface::manifold_point>
{
    std::vector<dotnetpp_backend::managed_interface::manifold_point> result;
    result.reserve(manifolds.size());
    for(const auto& manifold : manifolds)
    {
        result.push_back(to_managed_contact_point(manifold, use_b));
    }
    return result;
}

auto engine_script_cache() -> const script_system::engine_script_cache&
{
    const auto& ctx = engine::context();
    return ctx.get_cached<script_system>().get_cache();
}

/// Gives @p owner the mark @p Mark, or takes it away.
template<typename Mark>
void set_mark(entt::handle owner, bool is_marked)
{
    if(is_marked)
    {
        owner.emplace_or_replace<Mark>();
    }
    else
    {
        owner.remove<Mark>();
    }
}

/// Calls @p visit with each mark an entity carries for its scripts, as its type, and the callbacks that ask for it.
template<typename Visit>
void each_script_mark(Visit&& visit)
{
    using script_hook = script_system::script_hook;
    visit(entt::type_identity<hears_collisions>{}, script_hook::collision_enter | script_hook::collision_exit);
    visit(entt::type_identity<hears_sensors>{}, script_hook::sensor_enter | script_hook::sensor_exit);
    visit(entt::type_identity<hears_animation_states>{},
          script_hook::animation_state_enter | script_hook::animation_state_exit);
    visit(entt::type_identity<takes_root_motion>{}, script_hook::root_motion);
}
} // namespace

void script_component::on_create_component(entt::registry& r, entt::entity e)
{
    entt::handle entity(r, e);

    auto& component = entity.get<script_component>();
    component.set_owner(entity);
}

void script_component::on_destroy_component(entt::registry& r, entt::entity e)
{
    // Only from storages there are: one made here would break the walk over all of them that destroys the component
    // (scene::clear_entity).
    each_script_mark(
        [&](auto mark, int)
        {
            if(auto* marked = r.storage(entt::type_hash<typename decltype(mark)::type>::value()))
            {
                marked->remove(e);
            }
        });
}

auto script_component::has_hook(int hooks) const -> bool
{
    const auto& scripts = engine::context().get_cached<script_system>();
    return std::any_of(script_components_.begin(),
                       script_components_.end(),
                       [&](const script_object& script)
                       {
                           return (scripts.get_script_hooks(script) & hooks) != 0;
                       });
}

void script_component::update_marks()
{
    const auto owner = get_owner();
    each_script_mark(
        [&](auto mark, int hooks)
        {
            set_mark<typename decltype(mark)::type>(owner, has_hook(hooks));
        });
}

template<typename F>
void script_component::each_overriding(int hook, F&& call)
{
    const auto& scripts = engine::context().get_cached<script_system>();
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     if((scripts.get_script_hooks(script) & hook) == 0)
                     {
                         return;
                     }
                     auto obj = script.pinned->get_object();
                     try
                     {
                         call(obj);
                     }
                     catch(const dotnet::exception& e)
                     {
                         script_system::log_script_exception(e, obj, get_owner());
                     }
                 });
}

void script_component::create()
{
    process_pending_creates();
}
void script_component::start()
{
    process_pending_starts();

    process_pending_deletions();
}

void script_component::destroy()
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     if(script.pinned)
                     {
                         auto obj = script.pinned->get_object();
                         remove_script_component(obj);
                     }
                 });

    process_pending_deletions();
}

void script_component::enable()
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     auto obj = script.pinned->get_object();
                     enable(script, true);
                 });
}

void script_component::disable()
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     auto obj = script.pinned->get_object();
                     disable(script, true);
                 });
}

void script_component::on_sensor_enter(entt::handle other, const std::vector<manifold_point>& manifolds)
{
    constexpr int hook = script_system::script_hook::sensor_enter;
    if(!has_hook(hook))
    {
        return;
    }
    const auto managed_manifolds = to_managed_contact_points(manifolds, true);
    each_overriding(hook,
                    [&](const dotnet::object& obj)
                    {
                        on_sensor_enter(obj, other, managed_manifolds);
                    });
}

void script_component::on_sensor_exit(entt::handle other,
                                      const std::vector<manifold_point>& manifolds,
                                      contact_end_reason reason)
{
    constexpr int hook = script_system::script_hook::sensor_exit;
    if(!has_hook(hook))
    {
        return;
    }
    const auto managed_manifolds = to_managed_contact_points(manifolds, true);
    each_overriding(hook,
                    [&](const dotnet::object& obj)
                    {
                        on_sensor_exit(obj, other, managed_manifolds, reason);
                    });
}

void script_component::on_collision_enter(entt::handle b, const std::vector<manifold_point>& manifolds, bool use_b)
{
    constexpr int hook = script_system::script_hook::collision_enter;
    if(!has_hook(hook))
    {
        return;
    }
    const auto managed_manifolds = to_managed_contact_points(manifolds, use_b);
    each_overriding(hook,
                    [&](const dotnet::object& obj)
                    {
                        on_collision_enter(obj, b, managed_manifolds);
                    });
}

void script_component::on_collision_exit(entt::handle b,
                                         const std::vector<manifold_point>& manifolds,
                                         bool use_b,
                                         contact_end_reason reason)
{
    constexpr int hook = script_system::script_hook::collision_exit;
    if(!has_hook(hook))
    {
        return;
    }
    const auto managed_manifolds = to_managed_contact_points(manifolds, use_b);
    each_overriding(hook,
                    [&](const dotnet::object& obj)
                    {
                        on_collision_exit(obj, b, managed_manifolds, reason);
                    });
}

void script_component::on_joint_break(entt::handle joint,
                                      entt::handle body_a,
                                      entt::handle body_b,
                                      float force,
                                      float torque)
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     auto obj = script.pinned->get_object();
                     try
                     {
                         auto method = dotnet::make_method_invoker<void(entt::entity, entt::entity, entt::entity, float, float)>(
                             engine_script_cache().on_joint_break_method,
                             false);
                         // Entity.Invalid (id 0) stands for no body and for a destroyed one, as everywhere in C#.
                         method(obj,
                                joint.entity(),
                                to_script_entity(body_a),
                                to_script_entity(body_b),
                                force,
                                torque);
                     }
                     catch(const dotnet::exception& e)
                     {
                         script_system::log_script_exception(e, obj, get_owner());
                     }
                 });
}

void script_component::on_destructible_break(const destructible_break& record)
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     auto obj = script.pinned->get_object();
                     try
                     {
                         auto method = dotnet::make_method_invoker<
                             void(entt::entity, float, float, float, float, float, float, float, float, int32_t)>(
                             engine_script_cache().on_destructible_break_method,
                             false);
                         method(obj,
                                get_owner().entity(),
                                record.position.x,
                                record.position.y,
                                record.position.z,
                                record.velocity.x,
                                record.velocity.y,
                                record.velocity.z,
                                record.mass,
                                record.volume,
                                static_cast<int32_t>(record.piece_count));
                     }
                     catch(const dotnet::exception& e)
                     {
                         script_system::log_script_exception(e, obj, get_owner());
                     }
                 });
}

void script_component::enable(script_object& script_obj, bool check_order)
{
    if(script_obj.is_enabled() || script_obj.is_marked_for_destroy())
    {
        return;
    }

    script_obj.state->active = true;

    if(check_order)
    {
        if(!script_obj.is_create_called())
        {
            return;
        }
    }

    auto obj = script_obj.pinned->get_object();
    if(!obj.valid())
    {
        APPLOG_WARNING("Script component already destroyed");
        return;
    }

    try
    {
        auto method = dotnet::make_method_invoker<void()>(engine_script_cache().on_enable_method, false);
        method(obj);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::disable(script_object& script_obj, bool check_order)
{
    if(script_obj.is_disabled() || script_obj.is_marked_for_destroy())
    {
        return;
    }

    script_obj.state->active = 0;

    if(check_order)
    {
        if(!script_obj.is_create_called())
        {
            return;
        }
    }
    auto obj = script_obj.pinned->get_object();
    if(!obj.valid())
    {
        APPLOG_WARNING("Script component already destroyed");
        return;
    }
    try
    {
        auto method = dotnet::make_method_invoker<void()>(engine_script_cache().on_disable_method, false);
        method(obj);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::create(script_object& script_obj)
{
    if(script_obj.is_create_called())
    {
        return;
    }

    script_obj.state->create_called = true;
    auto obj = script_obj.pinned->get_object();
    if(!obj.valid())
    {
        APPLOG_WARNING("Script component already destroyed");
        return;
    }

    try
    {
        auto method = dotnet::make_method_invoker<void()>(engine_script_cache().on_create_method, false);
        method(obj);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}
void script_component::start(script_object& script_obj)
{
    if(script_obj.is_start_called())
    {
        return;
    }
    script_obj.state->start_called = true;
    auto obj = script_obj.pinned->get_object();
    if(!obj.valid())
    {
        APPLOG_WARNING("Script component already destroyed");
        return;
    }
    try
    {
        auto method = dotnet::make_method_invoker<void()>(engine_script_cache().on_start_method, false);
        method(obj);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::destroy(script_object& script_obj)
{
    auto obj = script_obj.pinned->get_object();
    if(!obj.valid())
    {
        APPLOG_WARNING("Script component already destroyed");
        return;
    }
    try
    {
        auto method = dotnet::make_method_invoker<void()>(engine_script_cache().on_destroy_method, false);
        method(obj);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::set_entity(const dotnet::object& obj, entt::handle e)
{
    if(!obj.valid())
    {
        return;
    }
    try
    {
        auto method =
            dotnet::make_method_invoker<void(entt::entity)>(engine_script_cache().set_entity_method, false);
        method(obj, to_script_entity(e));
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::on_sensor_enter(const dotnet::object& obj, entt::handle other, const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds)
{
    try
    {
        auto method = dotnet::make_method_invoker<void(
            entt::entity, const std::vector<dotnetpp_backend::managed_interface::manifold_point>&)>(
            engine_script_cache().on_sensor_enter_method, false);
        method(obj, other.entity(), manifolds);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::on_sensor_exit(const dotnet::object& obj,
                                      entt::handle other,
                                      const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds,
                                      contact_end_reason reason)
{
    try
    {
        auto method = dotnet::make_method_invoker<void(
            entt::entity, const std::vector<dotnetpp_backend::managed_interface::manifold_point>&, uint8_t)>(
            engine_script_cache().on_sensor_exit_method, false);
        method(obj, other.entity(), manifolds, static_cast<uint8_t>(reason));
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::on_animation_state(entt::handle animated, const animation_state_event& event)
{
    using script_hook = script_system::script_hook;
    using state_signature = void(entt::entity, int32_t, int32_t, const std::string&, const std::string&);
    each_overriding(event.is_enter ? script_hook::animation_state_enter : script_hook::animation_state_exit,
                    [&](const dotnet::object& obj)
                    {
                        auto method = dotnet::make_method_invoker<state_signature>(
                            engine_script_cache().on_animation_state_method,
                            false);
                        method(obj,
                               to_script_entity(animated),
                               int32_t(event.is_enter),
                               int32_t(event.layer),
                               event.state,
                               event.tag);
                    });
}

void script_component::on_root_motion(entt::handle animated, const root_motion_step& step)
{
    using converter = dotnetpp_backend::managed_interface::converter;
    using managed_vector = dotnetpp_backend::managed_interface::vector3;
    using managed_quaternion = dotnetpp_backend::managed_interface::quaternion;
    using motion_signature = void(entt::entity, managed_vector, managed_quaternion);
    each_overriding(script_system::script_hook::root_motion,
                    [&](const dotnet::object& obj)
                    {
                        auto method = dotnet::make_method_invoker<motion_signature>(
                            engine_script_cache().on_root_motion_method,
                            false);
                        method(obj,
                               to_script_entity(animated),
                               converter::convert<math::vec3, managed_vector>(step.move),
                               converter::convert<math::quat, managed_quaternion>(step.turn));
                    });
}

void script_component::on_animation_event(const animation_event_hit& hit)
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     auto obj = script.pinned->get_object();
                     on_animation_event(obj, hit);
                 });
}

void script_component::on_animation_event(const dotnet::object& obj, const animation_event_hit& hit)
{
    try
    {
        auto clip = hit.clip.get();
        const std::string clip_name = clip ? clip->name : std::string{};
        auto method = dotnet::make_method_invoker<void(const std::string&,
                                                       const std::string&,
                                                       float,
                                                       int32_t,
                                                       int32_t,
                                                       float,
                                                       const hpp::uuid&,
                                                       const std::string&)>(
            engine_script_cache().on_animation_event_method,
            false);
        method(obj,
               hit.event.name,
               hit.event.string_parameter,
               hit.event.float_parameter,
               int32_t(hit.event.int_parameter),
               int32_t(hit.layer),
               hit.weight,
               hit.clip.uid(),
               clip_name);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::on_particle_events(entt::entity emitter,
                                          const std::vector<dotnetpp_backend::managed_interface::particle_event>& events)
{
    send_particle_events(engine_script_cache().on_particle_events_method, emitter, events);
}

void script_component::on_particle_hits(entt::entity emitter,
                                        const std::vector<dotnetpp_backend::managed_interface::particle_event>& hits)
{
    send_particle_events(engine_script_cache().on_particle_hits_method, emitter, hits);
}

void script_component::send_particle_events(const dotnet::method& method,
                                            entt::entity emitter,
                                            const std::vector<dotnetpp_backend::managed_interface::particle_event>& events)
{
    safe_foreach(script_components_,
                 [&](auto& script)
                 {
                     auto obj = script.pinned->get_object();
                     try
                     {
                         auto invoke = dotnet::make_method_invoker<void(
                             entt::entity, const std::vector<dotnetpp_backend::managed_interface::particle_event>&)>(method, false);
                         invoke(obj, emitter, events);
                     }
                     catch(const dotnet::exception& e)
                     {
                         script_system::log_script_exception(e, obj, get_owner());
                     }
                 });
}

void script_component::on_collision_enter(const dotnet::object& obj,
                                          entt::handle other,
                                          const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds)
{
    try
    {
        auto method = dotnet::make_method_invoker<void(
            entt::entity, const std::vector<dotnetpp_backend::managed_interface::manifold_point>&)>(
            engine_script_cache().on_collision_enter_method, false);
        method(obj, other.entity(), manifolds);
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::on_collision_exit(const dotnet::object& obj,
                                         entt::handle other,
                                         const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds,
                                         contact_end_reason reason)
{
    try
    {
        auto method = dotnet::make_method_invoker<void(
            entt::entity, const std::vector<dotnetpp_backend::managed_interface::manifold_point>&, uint8_t)>(
            engine_script_cache().on_collision_exit_method, false);
        method(obj, other.entity(), manifolds, static_cast<uint8_t>(reason));
    }
    catch(const dotnet::exception& e)
    {
        script_system::log_script_exception(e, obj, get_owner());
    }
}

void script_component::process_pending_deletions()
{
    auto& ctx = engine::context();
    auto& play = ctx.get_cached<play_mode>();

    // Call destroy on marked script components before erasing
    if(play.is_simulation_running())
    {
        for(auto& script : script_components_)
        {
            if(script.is_marked_for_destroy())
            {
                destroy(script);
            }
        }
    }

    // Now erase the marked components
    size_t erased = std::erase_if(script_components_,
                                  [](const auto& rhs)
                                  {
                                      return rhs.is_marked_for_destroy();
                                  });

    erased += std::erase_if(native_components_,
                            [](const auto& rhs)
                            {
                                return rhs.is_marked_for_destroy();
                            });
    if(erased != 0)
    {
        update_marks();
    }
}

void script_component::process_pending_creates()
{
    while(!script_components_to_create_.empty())
    {
        auto comps = std::move(script_components_to_create_);
        script_components_to_create_.clear();

        for(auto& script : comps)
        {
            if(!script.is_marked_for_destroy())
            {
                create(script);
            }
        }
    }
}

void script_component::process_pending_starts()
{
    while(!script_components_to_start_.empty())
    {
        auto comps = std::move(script_components_to_start_);
        script_components_to_start_.clear();

        for(auto& script : comps)
        {
            if(!script.is_marked_for_destroy())
            {
                start(script);
            }
        }
    }
}

void script_component::process_pending_actions(script_object script_obj)
{
    process_pending_actions_create(script_obj);
}

void script_component::process_pending_actions_create(script_object script_obj)
{
    auto& ctx = engine::context();
    auto& sys = ctx.get_cached<script_system>();
    auto& play = ctx.get_cached<play_mode>();

    if(play.is_simulation_running() && sys.is_create_called())
    {
        process_pending_creates();

        if(get_owner().all_of<active_component>())
        {
            enable(script_obj, false);
        }
        else
        {
            disable(script_obj, false);
        }
    }
}


auto script_component::add_script_component(const dotnet::type& type) -> script_object
{
    auto obj = type.new_instance();
    return add_script_component(obj);
}

auto script_component::add_script_component(const dotnet::object& obj) -> script_object
{
    script_object script_obj(obj);
    return add_script_component(script_obj);
}

auto script_component::add_script_component(const script_object& script_obj, bool process_callbacks) -> script_object
{
    auto added = script_obj;
    if(added.slot.is_nil() || get_script_component_by_slot(added.slot).pinned)
    {
        added.slot = generate_uuid();
    }

    script_components_.emplace_back(added);
    script_components_to_create_.emplace_back(added);
    script_components_to_start_.emplace_back(added);

    auto obj = added.pinned->get_object();

    set_entity(obj, get_owner());
    update_marks();

    if(process_callbacks)
    {
        process_pending_actions(added);
    }

    return added;
}

auto script_component::insert_script_component(const script_object& script_obj, size_t index) -> script_object
{
    auto added = add_script_component(script_obj);
    const size_t last = script_components_.size() - 1;
    if(index < last)
    {
        const auto first = std::next(std::begin(script_components_), static_cast<std::ptrdiff_t>(index));
        std::rotate(first, std::next(std::begin(script_components_), static_cast<std::ptrdiff_t>(last)), std::end(script_components_));
    }
    return added;
}

void script_component::add_script_components(const script_components_t& comps)
{
    for(auto& comp : comps)
    {
        if(comp.pinned)
        {
            add_script_component(comp, false);
        }
    }
}

auto script_component::add_native_component(const dotnet::type& type) -> script_object
{
    auto obj = type.new_instance();
    auto& script_obj = native_components_.emplace_back(obj);

    set_entity(obj, get_owner());

    return script_obj;
}

auto script_component::get_script_components(const dotnet::type& type) -> std::vector<dotnet::object>
{
    std::vector<dotnet::object> result;
    for(const auto& component : script_components_)
    {
        auto obj = component.pinned->get_object();
        const auto& comp_type = obj.get_type();

        if(comp_type.equals(type) || comp_type.is_derived_from(type))
        {
            // Validate the object is still valid before adding
            if(!component.is_marked_for_destroy())
            {
                // Since the handle is pinned, the object pointer remains valid
                result.emplace_back(obj);
            }
        }
    }

    return result;
}

auto script_component::get_script_component(const dotnet::type& type) -> script_object
{
    auto it = std::find_if(std::begin(script_components_),
                           std::end(script_components_),
                           [&](const auto& component)
                           {
                                auto obj = component.pinned->get_object();
                                const auto& comp_type = obj.get_type();
                                return comp_type.equals(type) || comp_type.is_derived_from(type);
                           });

    if(it != std::end(script_components_))
    {
        return *it;
    }

    return {};
}

auto script_component::get_script_component_by_slot(const hpp::uuid& slot) const -> script_object
{
    auto it = std::find_if(std::begin(script_components_),
                           std::end(script_components_),
                           [&](const auto& component)
                           {
                               return component.slot == slot && !component.is_marked_for_destroy();
                           });

    if(it != std::end(script_components_))
    {
        return *it;
    }

    return {};
}

auto script_component::get_native_component(const dotnet::type& type) -> script_object
{
    auto it = std::find_if(std::begin(native_components_),
                           std::end(native_components_),
                           [&](const auto& component)
                           {
                                auto obj = component.pinned->get_object();
                                const auto& comp_type = obj.get_type();
                                return comp_type.equals(type) || comp_type.is_derived_from(type);
                           });

    if(it != std::end(native_components_))
    {
        return *it;
    }

    return {};
}

auto script_component::remove_script_component(const dotnet::object& obj) -> bool
{
    auto checker = [&](const auto& rhs)
    {
        return rhs.pinned->get_object().equals(obj);
    };
    std::erase_if(script_components_to_create_, checker);

    std::erase_if(script_components_to_start_, checker);

    auto it = std::find_if(std::begin(script_components_), std::end(script_components_), checker);

    if(it != std::end(script_components_))
    {
        auto& script_obj = *it;

        if(script_obj.state)
        {
            
            // already queued for destruction
            if(script_obj.state->marked_for_destroy)
            {
                APPLOG_WARNING("Script component already queued for destruction");
                return true;
            }
            set_entity(obj, {});
            
            script_obj.state->marked_for_destroy = true;
            return true;
        }
        return false;
    }

    return false;
}

auto script_component::remove_script_component(const dotnet::type& type) -> bool
{
    auto checker = [&](const auto& rhs)
    {
        return rhs.pinned->get_object().get_type().equals(type);
    };
    std::erase_if(script_components_to_create_, checker);

    std::erase_if(script_components_to_start_, checker);

    auto it = std::find_if(std::begin(script_components_), std::end(script_components_), checker);

    if(it != std::end(script_components_))
    {
        auto& script_obj = *it;

        if(script_obj.state)
        {
            // already queued for destruction
            if(script_obj.state->marked_for_destroy)
            {
                APPLOG_WARNING("Script component already queued for destruction");
                return true;
            }
            auto obj = script_obj.pinned->get_object();
            set_entity(obj, {});

            script_obj.state->marked_for_destroy = true;
            return true;
        }

        return false;
       
    }

    return false;
}

auto script_component::remove_native_component(const dotnet::object& obj) -> bool
{
    auto it = std::find_if(std::begin(native_components_),
                           std::end(native_components_),
                           [&](const auto& rhs)
                           {
                               return rhs.pinned->get_object().equals(obj);
                           });

    if(it != std::end(native_components_))
    {
        auto& script_obj = *it;

        set_entity(obj, {});

        script_obj.state->marked_for_destroy = true;
        return true;
    }

    return false;
}

auto script_component::remove_native_component(const dotnet::type& type) -> bool
{
    auto it = std::find_if(std::begin(native_components_),
                           std::end(native_components_),
                           [&](const auto& rhs)
                           {
                               return rhs.pinned->get_object().get_type().equals(type);
                           });

    if(it != std::end(native_components_))
    {
        auto& script_obj = *it;

        auto obj = script_obj.pinned->get_object();
        set_entity(obj, {});

        script_obj.state->marked_for_destroy = true;
        return true;
    }

    return false;
}

auto script_component::get_script_components() const -> const script_components_t&
{
    return script_components_;
}

auto script_component::has_script_components() const -> bool
{
    return !script_components_.empty();
}

auto script_component::has_script_components(const std::string& type_name) const -> bool
{
    return std::any_of(std::begin(script_components_), std::end(script_components_), [&](const auto& component)
    {
        return component.pinned->get_object().get_type().get_name() == type_name;
    });
}

auto find_script_receiver(entt::handle entity) -> entt::handle
{
    entt::handle receiver = entity;
    const auto has_scripts = [](entt::handle candidate)
    {
        const auto* scripts = candidate.try_get<script_component>();
        return scripts != nullptr && scripts->has_script_components();
    };
    while(receiver && !has_scripts(receiver))
    {
        const auto* transform = receiver.try_get<transform_component>();
        receiver = transform != nullptr ? transform->get_parent() : entt::handle{};
    }
    return receiver;
}

auto is_live_script(const script_component::script_object& script) -> bool
{
    return script.pinned && script.pinned->get_object().valid() && !script.is_marked_for_destroy();
}

auto identify_script(entt::const_handle entity, const hpp::uuid& slot) -> script_identity
{
    const auto named = find_script(entity, slot);
    if(!named.pinned)
    {
        return {};
    }
    script_identity identity{named.pinned->get_object().get_type().get_fullname()};
    for(const auto& script : entity.get<script_component>().get_script_components())
    {
        if(script.slot == slot)
        {
            break;
        }
        if(is_live_script(script) && script.pinned->get_object().get_type().get_fullname() == identity.type_name)
        {
            ++identity.place;
        }
    }
    return identity;
}

auto find_script(entt::const_handle entity, const hpp::uuid& slot) -> script_component::script_object
{
    const auto* scripts = entity ? entity.try_get<script_component>() : nullptr;
    return scripts != nullptr ? scripts->get_script_component_by_slot(slot) : script_component::script_object{};
}

auto find_script(entt::const_handle entity, const script_identity& identity) -> script_component::script_object
{
    const auto* scripts = entity && !identity.type_name.empty() ? entity.try_get<script_component>() : nullptr;
    if(scripts == nullptr)
    {
        return {};
    }
    size_t place = 0;
    for(const auto& script : scripts->get_script_components())
    {
        if(is_live_script(script) && script.pinned->get_object().get_type().get_fullname() == identity.type_name &&
           place++ == identity.place)
        {
            return script;
        }
    }
    return {};
}

auto find_script_index(const script_component& scripts, const hpp::uuid& slot) -> size_t
{
    const auto& comps = scripts.get_script_components();
    const auto it = std::find_if(comps.begin(),
                                 comps.end(),
                                 [&](const auto& script)
                                 {
                                     return script.slot == slot;
                                 });
    return static_cast<size_t>(std::distance(comps.begin(), it));
}

} // namespace unravel
