#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>
#include <engine/navigation/nav_crowd.h>
#include <engine/navigation/nav_settings.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// What moves a Nav Agent's entity: one writer, never two.
enum class nav_moved_by : uint8_t
{
    /// The agent places the entity on the mesh and turns it the way it walks.
    agent,
    /// The agent hands its velocity to the entity's character controller, which moves it with collisions and gravity;
    /// the agent follows where the controller went.
    character_controller,
    /// Nothing: a script (or root motion) moves the entity, reading the agent's desired velocity and next corner, and
    /// the agent follows where the entity went.
    script,
};

/**
 * @brief Walks its entity over the navigation mesh while the game plays: to a destination, after a target, around other
 * agents and along walls.
 *
 * Every Nav Agent is a member of one crowd with the members of script groups, so they all steer around each other.
 * In edit mode it only shows its size; the crowd steps only while the game runs, and play's end drops it.
 */
class ENGINE_EXPORT nav_agent_component : public component_crtp<nav_agent_component, owned_component>
{
public:
    /// The agent type whose mesh it walks.
    nav_agent_type_ref agent_type{};
    /// The space it keeps from other agents and from walls, in metres. The mesh keeps walls at the agent type's
    /// radius; a larger radius keeps the difference as the agent steers.
    float radius = 0.4f;
    /// The speed it walks at, in metres per second.
    float speed = 3.5f;
    /// How fast it speeds up and slows down, in metres per second per second.
    float acceleration = 20.0f;
    /// How fast the entity turns toward where it walks, in degrees per second.
    float turn_speed = 720.0f;
    /// How near its destination it stops, in metres.
    float stop_distance = 0.1f;
    nav_moved_by moved_by{nav_moved_by::agent};
    /// Whether it steers around other agents. They steer around it either way.
    bool avoidance = true;
    nav_agent_priority priority{nav_agent_priority::normal};
    /// Whether agents that bump into it push it aside.
    bool can_be_pushed = true;

    /// The crowd member it is while the game plays; not valid in edit mode. Runtime state, never saved.
    auto get_crowd_id() const -> nav_agent_id
    {
        return crowd_id_;
    }
    void set_crowd_id(nav_agent_id id)
    {
        crowd_id_ = id;
    }

private:
    nav_agent_id crowd_id_{};
};

} // namespace unravel
