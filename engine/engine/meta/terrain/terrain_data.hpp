#pragma once

#include <engine/terrain/terrain_data.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(terrain_layout);
LOAD_EXTERN(terrain_layout);
REFLECT_EXTERN(terrain_layout);

SAVE_EXTERN(terrain_tile);
LOAD_EXTERN(terrain_tile);

SAVE_EXTERN(terrain_data);
LOAD_EXTERN(terrain_data);
} // namespace unravel
