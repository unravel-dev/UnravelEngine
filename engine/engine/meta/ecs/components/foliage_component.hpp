#pragma once

#include <engine/foliage/ecs/components/foliage_component.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(foliage_placement_rule);
LOAD_EXTERN(foliage_placement_rule);
REFLECT_EXTERN(foliage_placement_rule);

REFLECT_EXTERN(foliage_placement_mode);

SAVE_EXTERN(foliage_component);
LOAD_EXTERN(foliage_component);
REFLECT_EXTERN(foliage_component);
} // namespace unravel
