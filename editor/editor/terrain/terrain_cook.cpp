#include "terrain_cook.h"

#include <editor/editing/prefab_bake.h>
#include <editor/foliage/foliage_brush.h>

#include <engine/assets/asset_dependency_graph.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/scene.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/ecs/systems/terrain_system.h>
#include <engine/terrain/terrain_modifiers.h>

#include <hpp/utility/for_each.hpp>
#include <logging/logging.h>

namespace unravel
{

namespace
{
/// The name a message gives an entity: its tag, or @p unnamed.
auto get_cooked_entity_name(entt::registry& registry, entt::entity entity, const char* unnamed) -> std::string
{
    if(const auto* tag = registry.try_get<tag_component>(entity); tag != nullptr && !tag->name.empty())
    {
        return "\"" + tag->name + "\"";
    }
    return unnamed;
}

/// The name a message gives a terrain: its entity's tag, or "a terrain".
auto get_terrain_name(entt::registry& registry, entt::entity entity) -> std::string
{
    return get_cooked_entity_name(registry, entity, "a terrain");
}

/// Adds a sentence to @p result for each Foliage component of @p registry (the document @p id) whose generated plants
/// are out of date.
void add_stale_foliage(entt::registry& registry, const std::string& id, terrain_cook_result& result)
{
    for(const auto entity : registry.view<foliage_component>())
    {
        if(foliage_brush_service::get_generated_state(entt::handle(registry, entity), true) == foliage_generated_state::stale)
        {
            result.stale_foliage.push_back(fmt::format("The generated plants of {} in {} are out of date, and ship as the "
                                                       "last Generate placed them. Press Generate on its Foliage "
                                                       "component and save.",
                                                       get_cooked_entity_name(registry, entity, "a Foliage component"),
                                                       id));
        }
    }
}

/// The editor's bake of @p input, whose key is @p key, else one made now and kept where the editor keeps its own: the
/// navigation cook, which runs after, reads the terrains there.
auto find_or_make_bake(terrain_system& terrains, const terrain_bake_input& input, uint64_t key)
    -> std::shared_ptr<const terrain_data>
{
    if(auto found = terrains.find(key))
    {
        return found;
    }
    const std::shared_ptr<const terrain_data> made = bake_terrain(input);
    if(made)
    {
        save_terrain_data(fs::resolve_protocol(terrain_system::get_bake_path(key)), *made);
        terrains.publish(made);
    }
    return made;
}
} // namespace

auto cook_project_terrains(rtti::context& ctx,
                           const fs::path& staging_root,
                           const terrain_contents& contents,
                           const deployment::left_out_assets& left_out) -> terrain_cook_result
{
    terrain_cook_result result;
    auto& am = ctx.get_cached<asset_manager>();
    auto& terrains = ctx.get_cached<terrain_system>();
    terrain_image_cache images;
    scene scratch("terrain_cook");
    for(const auto& uid : asset_deps::collect_prefab_asset_uids(am))
    {
        const auto id = am.get_metadata(uid).location;
        const auto extension = fs::path(id).extension().generic_string();
        const bool is_scene = ex::is_format<scene_prefab>(extension);
        const bool is_prefab = ex::is_format<prefab>(extension);
        // The project's own scenes and prefabs the deploy ships: the engine ships none with a terrain.
        if(id.rfind("app:/", 0) != 0 || (!is_scene && !is_prefab) || left_out.contains(id))
        {
            continue;
        }
        entt::handle root{};
        if(!load_prefab_document(am, scratch, id, is_prefab, root))
        {
            continue;
        }
        auto& registry = *scratch.registry;
        if(registry.storage<terrain_component>().empty())
        {
            continue;
        }
        add_stale_foliage(registry, id, result);
        registry.view<terrain_component>().each(
            [&](auto entity, auto&& terrain)
            {
                auto request = make_terrain_bake_request(registry, entity);
                prepare_terrain_bake_input(request.input, images);
                const uint64_t key = compute_terrain_bake_key(request.input);
                if(key != terrain.get_bake_key())
                {
                    result.stale.push_back(fmt::format("The terrain {} in {} changed since it was saved. Open it in the editor, "
                                                       "let the terrain bake and save it.",
                                                       get_terrain_name(registry, entity),
                                                       id));
                    return;
                }
                const fs::path relative = terrain_system::get_bake_path(key).filename();
                const std::string shipped = ".terrain/" + relative.generic_string();
                if(result.files.count(shipped) != 0)
                {
                    return;
                }
                const auto data = match_terrain_contents(find_or_make_bake(terrains, request.input, key), contents);
                if(!data || !save_terrain_data(staging_root / "app" / ".terrain" / relative, *data))
                {
                    result.failed.push_back(fmt::format("The terrain {} in {} could not be baked.", get_terrain_name(registry, entity), id));
                    return;
                }
                result.files.insert(shipped);
            });
    }
    scratch.unload();
    return result;
}

auto strip_terrain_modifiers(entt::registry& registry) -> size_t
{
    size_t removed = 0;
    hpp::for_each_tuple_type<terrain_modifier_components>(
        [&](auto index)
        {
            using modifier = std::tuple_element_t<decltype(index)::value, terrain_modifier_components>;
            auto& storage = registry.storage<modifier>();
            removed += storage.size();
            storage.clear();
        });
    return removed;
}

} // namespace unravel
