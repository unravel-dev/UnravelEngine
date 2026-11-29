#pragma once

#include <engine/terrain/ecs/components/terrain_component.h>
#include <reflection/reflection.h>
#include <serialization/serialization.h>

namespace unravel
{
SAVE_EXTERN(terrain_modifier_settings);
LOAD_EXTERN(terrain_modifier_settings);
REFLECT_EXTERN(terrain_modifier_settings);

REFLECT_EXTERN(terrain_height_blend);
REFLECT_EXTERN(terrain_flatten_mode);

SAVE_EXTERN(terrain_noise_settings);
LOAD_EXTERN(terrain_noise_settings);
REFLECT_EXTERN(terrain_noise_settings);

SAVE_EXTERN(terrain_layer);
LOAD_EXTERN(terrain_layer);
REFLECT_EXTERN(terrain_layer);

SAVE_EXTERN(terrain_component);
LOAD_EXTERN(terrain_component);
REFLECT_EXTERN(terrain_component);

SAVE_EXTERN(terrain_heightmap_component);
LOAD_EXTERN(terrain_heightmap_component);
REFLECT_EXTERN(terrain_heightmap_component);

SAVE_EXTERN(terrain_paint_component);
LOAD_EXTERN(terrain_paint_component);
REFLECT_EXTERN(terrain_paint_component);

SAVE_EXTERN(terrain_flatten_component);
LOAD_EXTERN(terrain_flatten_component);
REFLECT_EXTERN(terrain_flatten_component);

SAVE_EXTERN(terrain_noise_component);
LOAD_EXTERN(terrain_noise_component);
REFLECT_EXTERN(terrain_noise_component);

SAVE_EXTERN(terrain_hole_component);
LOAD_EXTERN(terrain_hole_component);
REFLECT_EXTERN(terrain_hole_component);
} // namespace unravel
