#pragma once

#include <context/context.hpp>
#include <deploy/keys.h>
#include <engine/navigation/nav_volume_build.h>
#include <entt/entity/fwd.hpp>
#include <filesystem/filesystem.h>

#include <set>
#include <string>
#include <vector>

namespace unravel
{

/// What cooking a project's navigation for a deploy made.
struct nav_cook_result
{
    /// The navigation files the deploy ships, relative to the compiled cache (".navmesh/<key>.nav").
    std::set<std::string> files;
    /// One sentence per volume that was out of date and was built for the deploy.
    std::vector<std::string> rebuilt;
    /// One sentence per volume never built: the game has no navigation where it stands.
    std::vector<std::string> unbuilt;
    /// One sentence per volume that failed to build.
    std::vector<std::string> failed;
};

/// A Nav Mesh Volume of a scene loaded off the frame, and what it builds as the scene stands.
struct nav_document_volume
{
    nav_volume_info info;
    /// Empty for a volume that builds in game.
    nav_volume_plan plan;
    /// The entities its gather left out because their assets did not load: the plan misses them.
    uint32_t pending = 0;
};

/// The Nav Mesh Volumes of a scene loaded off the frame, and what they build.
struct nav_document_volumes
{
    std::vector<nav_document_volume> volumes;
    std::vector<nav_agent_type> agent_types;
    float tile_size = NAV_DEFAULT_TILE_SIZE;
};

/**
 * @brief Plans the Nav Mesh Volumes of @p registry, a scene loaded off the frame, as the scene stands: the assets the
 * volumes read are waited for, and the terrains are given their bakes. Main thread.
 */
auto plan_document_nav_volumes(rtti::context& ctx, entt::registry& registry) -> nav_document_volumes;

/// The name a message gives a volume: its entity's name in quotes, or "a Nav Mesh Volume".
auto get_nav_volume_message_name(const nav_volume_info& volume) -> std::string;

/**
 * @brief Cooks the Nav Mesh Volumes of every scene of the project into @p staging_root/app/.navmesh, for a deploy.
 *
 * A volume's file is the one its saved bake key names: the editor's when it is in the compiled cache, else built now.
 * A volume whose scene changed since it was saved is built as the scene stands and shipped under the saved key, which
 * is the file the game looks for. A volume set to Bake In Game ships no file.
 * @param left_out The assets the deploy does not ship: their scenes are neither checked nor cooked.
 */
auto cook_project_navigation(rtti::context& ctx, const fs::path& staging_root, const deployment::left_out_assets& left_out)
    -> nav_cook_result;

} // namespace unravel
