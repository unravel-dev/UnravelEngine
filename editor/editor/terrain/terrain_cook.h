#pragma once

#include <context/context.hpp>
#include <deploy/keys.h>
#include <engine/terrain/terrain_data.h>
#include <entt/entity/fwd.hpp>
#include <filesystem/filesystem.h>

#include <set>
#include <string>
#include <vector>

namespace unravel
{

/// What cooking a project's terrains for a deploy made.
struct terrain_cook_result
{
    /// The bake files the deploy ships, relative to the compiled cache (".terrain/<key>.tdata").
    std::set<std::string> files;
    /// One sentence per scene or prefab whose terrain is not saved as its modifiers bake now: the game would find no
    /// bake for its key. Empty when every terrain is up to date.
    std::vector<std::string> stale;
    /// Scenes and prefabs whose terrain could not be baked.
    std::vector<std::string> failed;
    /// One sentence per Foliage component of those scenes and prefabs whose generated plants are out of date
    /// (foliage_generated_state::stale): the deploy ships them as the last Generate placed them.
    std::vector<std::string> stale_foliage;
};

/**
 * @brief Bakes the terrain of every scene and prefab of the project into @p staging_root/app/.terrain, for a deploy: a
 * bake the editor already made is copied, others are made now. A terrain whose saved bake key differs from the bake
 * its modifiers make now (a scene not saved since, a heightmap image changed on disk) is reported, not shipped. The
 * Foliage components whose generated plants grow on those terrains are checked too (terrain_cook_result::stale_foliage).
 * @param contents What the shipped tiles carry: Box3D height fields when the game's physics is Box3D, GI data when its
 * profile lets scenes use global illumination.
 * @param left_out The assets the deploy does not ship: their scenes and prefabs are neither checked nor baked.
 */
auto cook_project_terrains(rtti::context& ctx,
                           const fs::path& staging_root,
                           const terrain_contents& contents,
                           const deployment::left_out_assets& left_out) -> terrain_cook_result;

/**
 * @brief Removes the terrain modifiers from @p registry, a scene or prefab cooked for a deploy: its terrains ship
 * baked, so the game needs neither the modifiers nor the images they read.
 * @return How many were removed.
 */
auto strip_terrain_modifiers(entt::registry& registry) -> size_t;

} // namespace unravel
