#pragma once

#include <engine/navigation/nav_data.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(nav_data_tile);
LOAD_EXTERN(nav_data_tile);

SAVE_EXTERN(nav_data_agent_type);
LOAD_EXTERN(nav_data_agent_type);

SAVE_EXTERN(nav_data);
LOAD_EXTERN(nav_data);
} // namespace unravel
