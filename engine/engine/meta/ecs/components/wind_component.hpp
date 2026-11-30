#pragma once
#include <engine/rendering/ecs/components/wind_component.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(wind_component);
LOAD_EXTERN(wind_component);
REFLECT_EXTERN(wind_component);
} // namespace unravel
