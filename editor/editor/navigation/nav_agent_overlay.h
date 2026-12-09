#pragma once

#include <context/context.hpp>

#include <graphics/debugdraw.h>

#include <entt/entity/fwd.hpp>
#include <entt/entity/handle.hpp>

#include <cstdint>

namespace unravel
{
class camera;
enum class nav_agent_status : uint8_t;

/// The colour (ABGR) the Scene view draws an agent of @p status in.
auto get_nav_agent_status_abgr(nav_agent_status status) -> uint32_t;

/**
 * @brief Draws every agent of the crowd while the game plays, Nav Agents and group members alike: a ring of its radius
 * in its status's colour and a line of its velocity. Agents farther from @p cam than the crowd's detail distance draw
 * as a ring alone.
 */
void draw_nav_agents(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd);

/**
 * @brief Draws the selected Nav Agent: its size as a cylinder of its radius and its agent type's height, and while the
 * game plays its next corners, its velocity (white), the velocity it wants (cyan) and lines to the agents it steered
 * around.
 */
void draw_nav_agent(rtti::context& ctx, entt::handle entity, gfx::dd_raii& dd);

} // namespace unravel
