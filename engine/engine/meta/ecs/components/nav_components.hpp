#pragma once

#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_build_around_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
REFLECT_EXTERN(nav_geometry);
REFLECT_EXTERN(nav_bake);
REFLECT_EXTERN(nav_runtime_updates);
REFLECT_EXTERN(nav_detail);
REFLECT_EXTERN(nav_area_mode);
REFLECT_EXTERN(nav_area_shape);
REFLECT_EXTERN(nav_moved_by);
REFLECT_EXTERN(nav_agent_priority);
REFLECT_EXTERN(nav_obstacle_shape);
REFLECT_EXTERN(nav_link_traversal);

SAVE_EXTERN(nav_mesh_volume_component);
LOAD_EXTERN(nav_mesh_volume_component);
REFLECT_EXTERN(nav_mesh_volume_component);

SAVE_EXTERN(nav_area_component);
LOAD_EXTERN(nav_area_component);
REFLECT_EXTERN(nav_area_component);

SAVE_EXTERN(nav_obstacle_component);
LOAD_EXTERN(nav_obstacle_component);
REFLECT_EXTERN(nav_obstacle_component);

SAVE_EXTERN(nav_link_component);
LOAD_EXTERN(nav_link_component);
REFLECT_EXTERN(nav_link_component);

SAVE_EXTERN(nav_build_around_component);
LOAD_EXTERN(nav_build_around_component);
REFLECT_EXTERN(nav_build_around_component);

SAVE_EXTERN(nav_agent_component);
LOAD_EXTERN(nav_agent_component);
REFLECT_EXTERN(nav_agent_component);
} // namespace unravel
