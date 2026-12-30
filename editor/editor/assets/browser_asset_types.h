#pragma once

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/audio/audio_clip.h>
#include <engine/ecs/prefab.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/physics_material.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/scripting/script.h>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>
#include <engine/video/video_clip.h>

#include <hpp/utility.hpp>

#include <utility>

namespace unravel
{

/// Calls @p visit with a tag of each asset type the Content Browser shows and selects as an asset; the type is
/// `typename std::decay_t<decltype(tag)>::type`.
template<typename Visitor>
void for_each_browser_asset_type(Visitor&& visit)
{
    hpp::for_each_type<gfx::texture,
                       gfx::shader,
                       scene_prefab,
                       material,
                       physics_material,
                       foliage_type,
                       foliage_store,
                       destructible,
                       ui_tree,
                       style_sheet,
                       audio_clip,
                       video_clip,
                       mesh,
                       prefab,
                       animation_clip,
                       animation_controller,
                       font,
                       script,
                       plugin_library>(std::forward<Visitor>(visit));
}

} // namespace unravel
