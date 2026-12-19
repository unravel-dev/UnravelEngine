#pragma once
#include <engine/video/ecs/components/video_player_component.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(video_player_component);
LOAD_EXTERN(video_player_component);
REFLECT_EXTERN(video_player_component);

} // namespace unravel
