#pragma once

#include <engine/rendering/feature_limits.h>

#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
// The project's limits (Project Settings, a profile) and a camera's own (camera_component) are one type, reflected and
// saved here for both.

REFLECT_EXTERN(anti_aliasing_limit);
REFLECT_EXTERN(shadow_filtering_limit);
SAVE_EXTERN(feature_limits);
LOAD_EXTERN(feature_limits);
REFLECT_EXTERN(feature_limits);

} // namespace unravel
