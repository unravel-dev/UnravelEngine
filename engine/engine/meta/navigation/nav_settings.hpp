#pragma once
#include <engine/navigation/nav_settings.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
REFLECT_EXTERN(nav_agent_type);
SAVE_EXTERN(nav_agent_type);
LOAD_EXTERN(nav_agent_type);

REFLECT_EXTERN(nav_area_type);
SAVE_EXTERN(nav_area_type);
LOAD_EXTERN(nav_area_type);

REFLECT_EXTERN(nav_agent_type_mask);
SAVE_EXTERN(nav_agent_type_mask);
LOAD_EXTERN(nav_agent_type_mask);

REFLECT_EXTERN(nav_area_ref);
SAVE_EXTERN(nav_area_ref);
LOAD_EXTERN(nav_area_ref);

REFLECT_EXTERN(nav_agent_type_ref);
SAVE_EXTERN(nav_agent_type_ref);
LOAD_EXTERN(nav_agent_type_ref);
} // namespace unravel
