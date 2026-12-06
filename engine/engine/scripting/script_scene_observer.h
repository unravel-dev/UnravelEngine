#pragma once

#include <entt/core/fwd.hpp>
#include <entt/entity/fwd.hpp>

namespace unravel
{

/**
 * @brief Told what script code reaches in its scene while a host records it (scene_change_recorder, which the
 *        editor runs around a script command for its undo step).
 *
 * The bindings report each entity and component before they read or write it, and hand an entity they are asked to
 * destroy to the observer. While no observer is installed a report costs one pointer check.
 */
class script_scene_observer
{
public:
    virtual ~script_scene_observer() = default;

    /// A binding is about to read or write the component of @p entity whose entt::type_hash is @p component_type.
    virtual void on_component_reached(entt::handle entity, entt::id_type component_type) = 0;

    /// A binding is about to reach @p entity itself: add or remove a component, set its parent, reach its scripts, or
    /// read it as a reference.
    virtual void on_entity_reached(entt::handle entity) = 0;

    /**
     * @brief Script code destroys @p entity with its children.
     * @return Whether the observer destroyed it; false leaves the destroy to the binding.
     */
    virtual auto destroy_entity(entt::handle entity) -> bool = 0;
};

/// The observer the bindings report to, or null while nothing records. A scene_change_recorder sets it while it runs.
inline auto get_script_scene_observer() -> script_scene_observer*&
{
    static script_scene_observer* observer{};
    return observer;
}

} // namespace unravel
