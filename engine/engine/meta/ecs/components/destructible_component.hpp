#pragma once

#include <engine/physics/ecs/components/destructible_component.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
REFLECT_EXTERN(destructible_anchors);

SAVE_EXTERN(destructible_component);
LOAD_EXTERN(destructible_component);
REFLECT_EXTERN(destructible_component);
} // namespace unravel
