#include "nav_cook.h"
#include "nav_editing.h"

#include <editor/editing/prefab_bake.h>

#include <engine/assets/asset_dependency_graph.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/ecs/scene.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_volume_build.h>
#include <engine/settings/settings.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/ecs/systems/terrain_system.h>

#include <logging/logging.h>

namespace unravel
{

namespace
{
/// Gives each terrain of @p registry its bake, as the terrain system gives the terrains of an open scene: the volumes
/// read the terrains' heights from it.
void attach_terrain_bakes(rtti::context& ctx, entt::registry& registry)
{
    auto& terrains = ctx.get_cached<terrain_system>();
    for(const auto entity : registry.view<terrain_component>())
    {
        auto& terrain = registry.get<terrain_component>(entity);
        if(!terrain.get_data() && terrain.get_bake_key() != 0)
        {
            terrain.set_data(terrains.find(terrain.get_bake_key()));
        }
    }
}

/// Cooks the volumes of the scene @p id loaded into @p registry.
void cook_scene_navigation(rtti::context& ctx,
                           entt::registry& registry,
                           const std::string& id,
                           const fs::path& staging_root,
                           nav_cook_result& result)
{
    const auto planned = plan_document_nav_volumes(ctx, registry);
    auto& system = ctx.get_cached<nav_system>();
    for(const auto& [volume, plan, pending] : planned.volumes)
    {
        if(volume.bake != nav_bake::in_editor)
        {
            continue;
        }
        if(volume.bake_key == 0)
        {
            result.unbuilt.push_back(fmt::format("The volume {} in {} was never built, so the game has no navigation "
                                                 "there. Open the scene, let it build and save it.",
                                                 get_nav_volume_message_name(volume),
                                                 id));
            continue;
        }
        const fs::path relative = get_nav_bake_path(volume.bake_key).filename();
        const std::string shipped = ".navmesh/" + relative.generic_string();
        if(result.files.count(shipped) != 0)
        {
            continue;
        }
        std::shared_ptr<const nav_data> data;
        if(plan.key == volume.bake_key)
        {
            data = system.find(plan.key);
        }
        if(!data && pending > 0)
        {
            // What the scene builds now cannot be known: the saved build, made in the editor, is the best there is.
            data = system.find(volume.bake_key);
        }
        if(!data && pending > 0)
        {
            result.failed.push_back(fmt::format("The volume {} in {} has no saved build in the compiled cache and "
                                                "cannot be built for the deploy: {} entities it may read did not load "
                                                "their assets. Open the scene, let the volume build and save it.",
                                                get_nav_volume_message_name(volume),
                                                id,
                                                pending));
            continue;
        }
        if(!data)
        {
            std::vector<std::string> errors;
            auto built = build_nav_volume(plan, &errors);
            if(!built)
            {
                std::string text = fmt::format("The volume {} in {} failed to build.", get_nav_volume_message_name(volume), id);
                for(const auto& error : errors)
                {
                    text += " " + error;
                }
                result.failed.push_back(std::move(text));
                continue;
            }
            if(plan.key != volume.bake_key)
            {
                // The game looks for the file the saved key names: it holds the volume as the scene stands.
                built->key = volume.bake_key;
                result.rebuilt.push_back(fmt::format("The volume {} in {} was out of date and was built for the deploy. "
                                                     "Open the scene and save it to keep the build in the editor.",
                                                     get_nav_volume_message_name(volume),
                                                     id));
            }
            data = std::move(built);
        }
        if(!save_nav_data(staging_root / "app" / ".navmesh" / relative, *data))
        {
            result.failed.push_back(fmt::format("The navigation file of volume {} in {} could not be written.",
                                                get_nav_volume_message_name(volume),
                                                id));
            continue;
        }
        result.files.insert(shipped);
    }
}
} // namespace

auto get_nav_volume_message_name(const nav_volume_info& volume) -> std::string
{
    return volume.name.empty() ? std::string("a Nav Mesh Volume") : "\"" + volume.name + "\"";
}

auto plan_document_nav_volumes(rtti::context& ctx, entt::registry& registry) -> nav_document_volumes
{
    nav_document_volumes result;
    auto volumes = get_nav_volumes(registry);
    if(volumes.empty())
    {
        return result;
    }
    for(auto& volume : volumes)
    {
        volume.gather.wait_for_assets = true;
    }
    attach_terrain_bakes(ctx, registry);
    auto project = get_nav_project_settings(ctx);
    result.agent_types = std::move(project.agent_types);
    result.tile_size = project.tile_size;
    const auto area_costs = std::move(project.area_costs);
    std::vector<nav_volume_info> built;
    for(const auto& volume : volumes)
    {
        if(volume.bake == nav_bake::in_editor)
        {
            built.push_back(volume);
        }
    }
    nav_scene_sources sources;
    sources.gather(registry, built, result.tile_size);
    for(auto& volume : volumes)
    {
        nav_document_volume entry;
        if(volume.bake == nav_bake::in_editor)
        {
            entry.plan = plan_nav_volume(volume, sources, result.agent_types, result.tile_size, area_costs);
            // After the wait, a source left out could not load at all (a terrain without its bake): the whole
            // scene's count, since where such a source reaches is not known.
            entry.pending = sources.get_pending();
        }
        entry.info = std::move(volume);
        result.volumes.push_back(std::move(entry));
    }
    return result;
}

auto cook_project_navigation(rtti::context& ctx, const fs::path& staging_root, const deployment::left_out_assets& left_out)
    -> nav_cook_result
{
    nav_cook_result result;
    auto& am = ctx.get_cached<asset_manager>();
    scene scratch("navigation_cook");
    for(const auto& uid : asset_deps::collect_prefab_asset_uids(am))
    {
        const auto id = am.get_metadata(uid).location;
        const auto extension = fs::path(id).extension().generic_string();
        // The project's own scenes the deploy ships: a prefab's volume is placed where its scene puts the prefab.
        if(id.rfind("app:/", 0) != 0 || !ex::is_format<scene_prefab>(extension) || left_out.contains(id))
        {
            continue;
        }
        entt::handle root{};
        if(!load_prefab_document(am, scratch, id, false, root))
        {
            continue;
        }
        if(!scratch.registry->storage<nav_mesh_volume_component>().empty())
        {
            cook_scene_navigation(ctx, *scratch.registry, id, staging_root, result);
        }
    }
    scratch.unload();
    return result;
}

} // namespace unravel
