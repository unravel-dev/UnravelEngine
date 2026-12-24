#include "audit_document_scan.h"

#include <deploy/files.h>
#include <editor/assets/asset_actions.h>
#include <editor/editing/prefab_bake.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/navigation/nav_cook.h>
#include <editor/navigation/nav_editing.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/missing_asset_recorder.h>
#include <engine/audio/ecs/components/audio_source_component.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_scatter.h>
#include <engine/rendering/ecs/components/wind_component.h>
#include <engine/rendering/render_texture.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/meta/animation/animation_controller.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/physics/ecs/components/joint_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/shape_fit.h>
#include <engine/rendering/ecs/components/assao_component.h>
#include <engine/rendering/ecs/components/bloom_component.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/decal_component.h>
#include <engine/rendering/ecs/components/fxaa_component.h>
#include <engine/rendering/ecs/components/gi_component.h>
#include <engine/rendering/ecs/components/gtao_component.h>
#include <engine/rendering/ecs/components/line_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/particle_emitter_component.h>
#include <engine/rendering/ecs/components/post_process_material_component.h>
#include <engine/rendering/ecs/components/ssil_component.h>
#include <engine/rendering/ecs/components/ssr_component.h>
#include <engine/rendering/ecs/components/volume_component.h>
#include <engine/rendering/ecs/components/taa_component.h>
#include <engine/rendering/ecs/components/trail_component.h>
#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/video/ecs/components/video_player_component.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/rendering/material_graph/material_graph_texture_use.h>
#include <reflection/reflection.h>
#include <ser20/external/simdjson/simdjson.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace unravel
{
namespace
{

/// The deepest entity path the scan follows: deeper hierarchies are cut short.
constexpr int AUDIT_MAX_ENTITY_DEPTH = 64;

/// Entities by their uid's text: the path of each, as names from its root.
using audit_entity_paths = std::unordered_map<std::string, std::string>;

auto audit_entity_name(entt::handle entity) -> std::string
{
    const auto* tag = entity.try_get<tag_component>();
    return tag != nullptr && !tag->name.empty() ? tag->name : std::string("(unnamed)");
}

auto make_audit_entity_path(entt::handle entity) -> std::string
{
    std::vector<std::string> names;
    for(int depth = 0; entity && depth < AUDIT_MAX_ENTITY_DEPTH; ++depth)
    {
        names.push_back(audit_entity_name(entity));
        const auto* transform = entity.try_get<transform_component>();
        entity = transform != nullptr ? transform->get_parent() : entt::handle{};
    }
    std::reverse(names.begin(), names.end());
    std::string path;
    for(const auto& name : names)
    {
        path += path.empty() ? name : "/" + name;
    }
    return path;
}

auto audit_entity_uid(entt::handle entity) -> std::string
{
    const auto* id = entity.try_get<id_component>();
    return id != nullptr ? hpp::to_string(id->id) : std::string{};
}

auto collect_entity_paths(entt::registry& registry) -> audit_entity_paths
{
    audit_entity_paths paths;
    for(const auto entity : registry.view<id_component>())
    {
        const entt::handle handle(registry, entity);
        paths.emplace(audit_entity_uid(handle), make_audit_entity_path(handle));
    }
    return paths;
}

/// "unravel::audio_clip" -> "audio clip".
auto make_asset_type_label(const std::string& type_name) -> std::string
{
    const auto separator = type_name.rfind("::");
    auto label = separator == std::string::npos ? type_name : type_name.substr(separator + 2);
    std::replace(label.begin(), label.end(), '_', ' ');
    return label;
}

auto read_document_text(const std::string& key, std::string& text) -> bool
{
    std::ifstream stream(fs::resolve_protocol(key), std::ios::binary);
    if(!stream.good())
    {
        return false;
    }
    text = fs::read_stream_str(stream);
    return true;
}

/// Finds, for each uid, the entity of the document whose components hold it: an entity is an object with a "uid"
/// text and a "components" object.
class audit_uid_locator
{
public:
    explicit audit_uid_locator(const std::vector<std::string>& uids)
        : wanted_(uids.begin(), uids.end())
    {
    }

    void walk(const simdjson::dom::element& element, const std::string& entity)
    {
        switch(element.type())
        {
            case simdjson::dom::element_type::OBJECT:
                walk_object(element.get_object().value_unsafe(), entity);
                break;
            case simdjson::dom::element_type::ARRAY:
                for(const auto child : element.get_array().value_unsafe())
                {
                    walk(child, entity);
                }
                break;
            case simdjson::dom::element_type::STRING:
                note(std::string(element.get_string().value_unsafe()), entity);
                break;
            default:
                break;
        }
    }

    auto get_found() const -> const std::unordered_map<std::string, std::string>&
    {
        return found_;
    }

private:
    void walk_object(const simdjson::dom::object& object, const std::string& entity)
    {
        std::string_view uid;
        simdjson::dom::object components;
        const bool is_entity =
            object["uid"].get(uid) == simdjson::SUCCESS && object["components"].get(components) == simdjson::SUCCESS;
        if(is_entity)
        {
            walk(components, std::string(uid));
            return;
        }
        for(const auto field : object)
        {
            walk(field.value, entity);
        }
    }

    void note(std::string text, const std::string& entity)
    {
        text = string_utils::to_lower(text);
        if(wanted_.count(text) > 0 && found_.count(text) == 0)
        {
            found_.emplace(std::move(text), entity);
        }
    }

    std::unordered_set<std::string> wanted_;
    std::unordered_map<std::string, std::string> found_;
};

/**
 * @brief Adds the references a load recorded as missing that the document's own text holds: one a nested prefab
 * holds belongs to that prefab, which is checked as a document of its own.
 */
void add_missing(const std::string& document,
                 const std::vector<missing_asset_recorder::entry>& missing,
                 const audit_entity_paths& paths,
                 audit::document_scan& out)
{
    if(missing.empty())
    {
        return;
    }
    std::string text;
    if(!read_document_text(document, text))
    {
        return;
    }
    const auto lowered = string_utils::to_lower(text);
    std::vector<std::string> uids;
    for(const auto& entry : missing)
    {
        uids.push_back(string_utils::to_lower(hpp::to_string(entry.uid)));
    }
    audit_uid_locator locator(uids);
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if(parser.parse(text).get(root) == simdjson::SUCCESS)
    {
        locator.walk(root, {});
    }
    for(std::size_t index = 0; index < missing.size(); ++index)
    {
        const auto& uid = uids[index];
        if(lowered.find(uid) == std::string::npos)
        {
            continue;
        }
        audit::missing_reference reference;
        reference.document = document;
        reference.uid = missing[index].uid;
        reference.asset_type = make_asset_type_label(missing[index].type);
        const auto found = locator.get_found().find(uid);
        if(found != locator.get_found().end() && !found->second.empty())
        {
            reference.entity_id = found->second;
            const auto path = paths.find(found->second);
            reference.entity = path != paths.end() ? path->second : found->second;
        }
        out.missing.push_back(std::move(reference));
    }
}

/// Adds to @p out the problem @p find_problem names for each @p Component of @p registry, at its entity.
template<typename Component, typename Find>
void add_entity_problems(entt::registry& registry,
                         const std::string& document,
                         const Find& find_problem,
                         std::vector<audit::entity_problem>& out)
{
    for(const auto entity : registry.view<Component>())
    {
        const entt::handle handle(registry, entity);
        const auto problem = find_problem(handle.get<Component>());
        if(!problem.empty())
        {
            out.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), std::string(problem)});
        }
    }
}

/// Reports @p emitter when its Ambient Light is Global Illumination, the scene lights its Material @p graph (named
/// @p material) and that material leaves the Global Illumination no place in a particle draw.
void add_gi_ambient_misfit(entt::handle handle,
                           const particle_emitter_component& emitter,
                           const graph_material& graph,
                           const std::string& material,
                           const std::string& document,
                           audit::document_scan& out)
{
    const bool asks = emitter.get_ambient_light() == ps_soa::particle_ambient::global_illumination &&
                      emitter.get_lighting() != ps_soa::particle_lighting::unlit &&
                      graph.get_shading_model() != material_shading_model::unlit;
    if(!asks)
    {
        return;
    }
    std::string message = audit::make_gi_ambient_message(material,
                                                         std::uint32_t(graph.get_textures().size()),
                                                         (graph.get_scene_textures() & material_scene_texture_color) != 0,
                                                         MATERIAL_GRAPH_MAX_PARTICLE_GI_TEXTURES);
    if(!message.empty())
    {
        out.gi_ambient_misfits.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), std::move(message)});
    }
}

/// The emitters whose sprites, trails and ribbons cannot draw the Material they name: one that is no Surface material
/// with Particle Use, and the ones whose Material cannot take the Ambient Light they ask for. A material that does
/// not load is a missing reference, reported as one.
void add_emitter_material_problems(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<particle_emitter_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& emitter = handle.get<particle_emitter_component>();
        const auto& named = emitter.get_render_material();
        if(emitter.get_render_mode() == ps_soa::render_mode::mesh || named.uid().is_nil())
        {
            continue;
        }
        // Waits for the load: the scan reads what its documents name.
        const auto loaded = named.get();
        if(!loaded || asset_handle<material>::is_empty(loaded))
        {
            continue;
        }
        const auto* graph = loaded->safe_cast<graph_material>();
        if(graph == nullptr || !graph->is_particle_use())
        {
            out.emitter_materials.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), named.id()});
            continue;
        }
        add_gi_ambient_misfit(handle, emitter, *graph, named.id(), document, out);
    }
}

/// What an emitter whose Collide With is Scene Surfaces asks for that a contact with one does not give. The rows the
/// Inspector hides for such an emitter (its Decal, Send Collision Events) are off with it and are not counted.
auto get_scene_contact_needs(const particle_emitter_component& emitter) -> audit::scene_contact_needs
{
    const auto fires_on = [&](ps_soa::particle_event_type trigger)
    {
        const auto& sub_emitters = emitter.get_sub_emitters();
        return std::any_of(sub_emitters.begin(),
                           sub_emitters.end(),
                           [trigger](const particle_sub_emitter& sub)
                           {
                               return sub.trigger == trigger;
                           });
    };
    audit::scene_contact_needs needs;
    needs.draws_meshes = emitter.get_render_mode() == ps_soa::render_mode::mesh;
    needs.fires_on_collision = fires_on(ps_soa::particle_event_type::collision);
    needs.fires_on_death = fires_on(ps_soa::particle_event_type::death);
    needs.sends_death_events = emitter.get_send_death_events();
    needs.lights_scene = emitter.get_light_count() > 0;
    return needs;
}

/// The enabled Terrain Hole modifiers of @p registry (a document's entities).
void add_terrain_holes(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<terrain_hole_component>())
    {
        const entt::handle handle(registry, entity);
        if(handle.get<terrain_hole_component>().modifier.enabled)
        {
            out.terrain_holes.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), {}});
        }
    }
}

/// The Foliage components of @p registry (a document's entities) that draw their plants farther than their types ask.
void add_foliage_components(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<foliage_component>())
    {
        const entt::handle handle(registry, entity);
        const float scale = handle.get<foliage_component>().get_distance_scale();
        if(scale > 1.0f)
        {
            out.foliage_components.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), scale});
        }
    }
}

/// The placement rules of @p registry's Foliage components (a document's entities) that cannot place a plant.
void add_foliage_rule_problems(entt::registry& registry, const std::string& document, bool is_prefab, audit::document_scan& out)
{
    for(const auto entity : registry.view<foliage_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& component = handle.get<foliage_component>();
        const auto& rules = component.get_placement_rules();
        if(rules.empty())
        {
            continue;
        }
        const auto add = [&](std::string message)
        {
            out.foliage_rules.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), std::move(message)});
        };
        const auto* terrain = find_foliage_terrain(component);
        if(terrain == nullptr)
        {
            // A prefab placed under a scene's terrain has none of its own.
            if(!is_prefab)
            {
                add("The Foliage component has placement rules, and neither its entity nor a parent of it has a Terrain, "
                    "so they place nothing.");
            }
            continue;
        }
        const size_t layers = terrain->get_layers().size();
        for(size_t index = 0; index < rules.size(); ++index)
        {
            const auto& rule = rules[index];
            if(!rule.type)
            {
                add(fmt::format("Placement rule {} has no Foliage Type, so it places nothing.", index));
            }
            else if(!rule.every_layer && rule.layer >= layers)
            {
                add(fmt::format("Placement rule {} grows on layer {}, and the terrain has {} layers counted from 0, so it "
                                "places nothing.",
                                index,
                                rule.layer,
                                layers));
            }
        }
    }
}

/// The Foliage components of @p registry (a document's entities) whose generated plants are not what their Generated
/// rules grow now.
void add_foliage_generated_problems(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<foliage_component>())
    {
        const entt::handle handle(registry, entity);
        if(foliage_brush_service::get_generated_state(handle, true) == foliage_generated_state::stale)
        {
            out.foliage_generated.push_back({document,
                                             audit_entity_uid(handle),
                                             make_audit_entity_path(handle),
                                             "Its generated plants are out of date: Generate places them as its rules "
                                             "grow now."});
        }
    }
}

/// The names of the agent types in @p bits, joined for a sentence.
auto get_audit_agent_type_names(const std::vector<nav_agent_type>& agent_types, uint32_t bits) -> std::string
{
    std::string text;
    for(size_t i = 0; i < agent_types.size() && i < 32; ++i)
    {
        if((bits & (1u << i)) != 0)
        {
            text += (text.empty() ? "\"" : ", \"") + agent_types[i].name + "\"";
        }
    }
    return text;
}

/// The Nav Mesh Volumes of @p registry (a scene's entities) whose saved build is not what the scene builds now, that
/// cover tiles another volume covers, and the size of each saved build.
void add_nav_problems(rtti::context& ctx, entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    if(registry.storage<nav_mesh_volume_component>().empty())
    {
        return;
    }
    const auto planned = plan_document_nav_volumes(ctx, registry);
    auto& system = ctx.get_cached<nav_system>();
    std::vector<nav_volume_info> volumes;
    for(const auto& [volume, plan, pending] : planned.volumes)
    {
        volumes.push_back(volume);
        const entt::handle handle(registry, volume.entity);
        audit::nav_volume_use use{document, audit_entity_uid(handle), make_audit_entity_path(handle)};
        if(volume.runtime_updates == nav_runtime_updates::geometry)
        {
            use.geometry_tiles = plan.tiles.size();
        }
        if(volume.bake != nav_bake::ahead_of_time)
        {
            if(use.geometry_tiles != 0)
            {
                out.nav_volumes.push_back(std::move(use));
            }
            continue;
        }
        if(volume.bake_key == 0)
        {
            out.nav_stale.push_back({document,
                                     audit_entity_uid(handle),
                                     make_audit_entity_path(handle),
                                     "The volume was never built, so the game has no navigation where it stands."});
            if(use.geometry_tiles != 0)
            {
                out.nav_volumes.push_back(std::move(use));
            }
            continue;
        }
        // A plan that misses sources which did not load says nothing of the saved build.
        if(pending == 0 && plan.key != volume.bake_key)
        {
            out.nav_stale.push_back({document,
                                     audit_entity_uid(handle),
                                     make_audit_entity_path(handle),
                                     "The volume's saved build is not what the scene builds now: a deploy builds it again."});
        }
        if(const auto data = system.find(volume.bake_key))
        {
            for(const auto& agent_type : data->agent_types)
            {
                for(const auto& tile : agent_type.tiles)
                {
                    // The mesh with its graph: both stay in memory while the scene is loaded.
                    use.mesh_bytes += tile.data.size() + (tile.graph ? tile.graph->get_bytes() : 0);
                    use.cache_bytes += tile.voxel_cache ? tile.voxel_cache->size() : 0;
                }
            }
        }
        if(use.mesh_bytes + use.cache_bytes != 0 || use.geometry_tiles != 0)
        {
            out.nav_volumes.push_back(std::move(use));
        }
    }
    for(const auto& overlap : find_nav_volume_overlaps(volumes, planned.tile_size, planned.agent_types.size()))
    {
        const auto& first = volumes[overlap.first];
        const entt::handle handle(registry, volumes[overlap.second].entity);
        out.nav_overlaps.push_back({document,
                                    audit_entity_uid(handle),
                                    make_audit_entity_path(handle),
                                    fmt::format("The volume covers {} {} that the volume {} covers too, for {}.",
                                                overlap.tiles,
                                                overlap.tiles == 1 ? "tile" : "tiles",
                                                get_nav_volume_message_name(first),
                                                get_audit_agent_type_names(planned.agent_types, overlap.agent_types))});
    }
}

/// The Nav Agents of @p registry (a scene's entities) that walk an agent type no Nav Mesh Volume of the scene builds:
/// the first of each agent type, with how many there are.
void add_nav_agents_without_mesh(rtti::context& ctx,
                                 entt::registry& registry,
                                 const std::string& document,
                                 audit::document_scan& out)
{
    if(registry.storage<nav_agent_component>().empty())
    {
        return;
    }
    // Only an active volume builds.
    uint32_t built = 0;
    auto volumes = registry.view<nav_mesh_volume_component, active_component>();
    for(const auto entity : volumes)
    {
        built |= volumes.get<nav_mesh_volume_component>(entity).agent_types.bits;
    }
    const auto agent_types = get_nav_project_settings(ctx).agent_types;
    struct unbuilt
    {
        entt::entity first = entt::null;
        size_t count = 0;
    };
    std::map<uint32_t, unbuilt> by_type;
    for(const auto& [entity, agent] : registry.view<nav_agent_component>().each())
    {
        const uint32_t type = agent.agent_type.index;
        const bool is_built = type < 32 && (built & (1u << type)) != 0;
        if(is_built)
        {
            continue;
        }
        auto& entry = by_type[type];
        entry.first = entry.count == 0 ? entity : entry.first;
        ++entry.count;
    }
    for(const auto& [type, entry] : by_type)
    {
        const entt::handle handle(registry, entry.first);
        const std::string name = type < agent_types.size() ? "\"" + agent_types[type].name + "\""
                                                           : fmt::format("number {}", type);
        const std::string walkers =
            entry.count > 1 ? fmt::format("The agent and {} other Nav {} of the scene walk",
                                          entry.count - 1,
                                          entry.count == 2 ? "Agent" : "Agents")
                            : std::string("The agent walks");
        out.nav_agents_without_mesh.push_back(
            {document,
             audit_entity_uid(handle),
             make_audit_entity_path(handle),
             fmt::format("{} the agent type {}, which no Nav Mesh Volume of the scene builds.", walkers, name)});
    }
}

/// The Foliage components of @p registry (a document's entities) with Around Camera rules, and the most plants those
/// grow around one camera.
void add_foliage_camera_rules(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<foliage_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& component = handle.get<foliage_component>();
        if(!component.has_placement_rules(foliage_placement_mode::around_camera))
        {
            continue;
        }
        const auto& rules = component.get_placement_rules();
        const auto palette = make_foliage_scatter_palette(rules, foliage_placement_mode::around_camera);
        // The audit loads the rules' types, for their reach; the loads are held until the sources are made.
        std::vector<std::shared_ptr<foliage_type>> held;
        const auto resolve = [&held](const asset_handle<foliage_type>& type_handle) -> const foliage_type*
        {
            auto type = type_handle ? type_handle.get() : nullptr;
            if(!type || asset_handle<foliage_type>::is_empty(type))
            {
                return nullptr;
            }
            held.push_back(type);
            return type.get();
        };
        const auto sources = make_foliage_ring_sources(rules, resolve, palette, MAX_TERRAIN_LAYERS, component.get_distance_scale());
        double plants = 0.0;
        for(const auto& source : sources)
        {
            plants += double(source.density) * math::pi<double>() * double(source.reach) * double(source.reach);
        }
        plants *= double(std::clamp(component.get_density_scale(), 0.0f, 1.0f));
        out.foliage_camera_rules.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), plants});
    }
}

/// The active Wind components of @p registry (a document's entities) after the first, which do nothing.
void add_wind_problems(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    std::string first;
    for(const auto entity : registry.view<wind_component, active_component>())
    {
        const entt::handle handle(registry, entity);
        if(first.empty())
        {
            first = make_audit_entity_path(handle);
            continue;
        }
        out.winds.push_back({document,
                             audit_entity_uid(handle),
                             make_audit_entity_path(handle),
                             fmt::format("This Wind does nothing: the scene's Wind on {} blows.", first)});
    }
}

/// The terrains of @p registry (a document's entities) whose layers read their textures twice.
void add_terrain_layer_reads(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<terrain_component>())
    {
        const entt::handle handle(registry, entity);
        audit::terrain_layer_reads reads{document, audit_entity_uid(handle), make_audit_entity_path(handle), {}};
        for(const auto& layer : handle.get<terrain_component>().get_layers())
        {
            if(is_read_twice(layer))
            {
                reads.layers.push_back(layer.name);
            }
        }
        if(!reads.layers.empty())
        {
            out.terrain_layer_reads.push_back(std::move(reads));
        }
    }
}

/// The images @p registry (a document's entities) shows as colors beside its material files: the Albedo of terrain layers,
/// and the textures a model's material instances put in the place of a color of the shared material.
void add_color_textures(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<terrain_component>())
    {
        const auto& layers = registry.get<terrain_component>(entity).get_layers();
        for(size_t index = 0; index < layers.size(); ++index)
        {
            const auto& layer = layers[index];
            if(layer.albedo)
            {
                const auto name = layer.name.empty() ? std::to_string(index) : layer.name;
                out.color_textures.push_back({fmt::format("The terrain layer {} in {}", name, document), layer.albedo.uid()});
            }
        }
    }
    for(const auto entity : registry.view<model_component>())
    {
        for(const auto& instance : registry.get<model_component>(entity).get_model().get_material_instances())
        {
            if(instance.get_graph_texture_overrides().empty())
            {
                continue;
            }
            // Waits for the load: the scan reads what its documents name.
            const auto shared = instance.get_shared_material().get();
            const auto* graph = shared ? shared->safe_cast<graph_material>() : nullptr;
            if(graph == nullptr)
            {
                continue;
            }
            const auto colors = find_material_graph_color_textures(graph->get_graph());
            for(const auto& entry : instance.get_graph_texture_overrides())
            {
                const auto* node = graph->find_texture(entry.name);
                const bool is_color = node != nullptr && std::find(colors.begin(), colors.end(), node->node_id) != colors.end();
                if(is_color && entry.texture)
                {
                    out.color_textures.push_back({fmt::format("The material instance of {} in {}",
                                                              make_audit_entity_path(entt::handle(registry, entity)),
                                                              document),
                                                  entry.texture.uid()});
                }
            }
        }
    }
}

/// The emitters whose collision cannot work, costs casts or runs on the graphics processor: the ones that collide
/// while they simulate in Local space, the ones that collide with physics colliders, with the casts their particles
/// need, and the ones that collide with scene surfaces, with what they ask for that such contacts do not give.
void add_emitter_collisions(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    audit::collider_emitter_use colliders;
    colliders.document = document;
    audit::scene_surface_emitter_use scene_surfaces;
    scene_surfaces.document = document;
    for(const auto entity : registry.view<particle_emitter_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& emitter = handle.get<particle_emitter_component>();
        if(emitter.get_collision() == ps_soa::collision_mode::none)
        {
            continue;
        }
        if(emitter.get_simulation_space() == ps_soa::simulation_space::local)
        {
            out.local_space_collisions.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), {}});
            continue;
        }
        if(emitter.get_collide_with() == ps_soa::collision_source::scene_surfaces)
        {
            // The ones whose particles collide there at all: a mesh emitter's do not, and is reported for that.
            if(ps_soa::collides_with_scene_surfaces(emitter.get_desc()))
            {
                scene_surfaces.entities.push_back(make_audit_entity_path(handle));
            }
            std::string unreported = audit::make_scene_contact_message(get_scene_contact_needs(emitter));
            if(!unreported.empty())
            {
                out.unreported_scene_contacts.push_back(
                    {document, audit_entity_uid(handle), make_audit_entity_path(handle), std::move(unreported)});
            }
            continue;
        }
        const float casts = ps_soa::estimate_collision_casts_per_second(emitter.get_desc(), emitter.get_max_particles());
        if(casts > 0.0f)
        {
            colliders.entities.push_back(make_audit_entity_path(handle));
            colliders.casts_per_second += double(casts);
        }
    }
    if(!colliders.entities.empty())
    {
        out.collider_emitters.push_back(std::move(colliders));
    }
    if(!scene_surfaces.entities.empty())
    {
        out.scene_surface_emitters.push_back(std::move(scene_surfaces));
    }
}

/// Whether the materials of a run show the vertex colour of what they draw, by material id.
using vertex_color_reads = std::unordered_map<std::string, bool>;

/// Whether @p graph reads the vertex colour anywhere: in its pixels, the functions it calls included, or in a node
/// that feeds its vertices, such as a mask of its World Position Offset.
auto reads_vertex_color(const material_graph& graph) -> bool
{
    const auto compiled = compile_material_graph(graph);
    if(compiled.reads_vertex_color)
    {
        return true;
    }
    for(size_t i = 0; i < graph.nodes.size() && i < compiled.nodes.size(); ++i)
    {
        if(compiled.nodes[i].is_used && graph.nodes[i].type == "vertex_color")
        {
            return true;
        }
    }
    return false;
}

/// Whether @p named shows the vertex colour of a Line or a Trail that names it. True where there is
/// nothing to report: none named, one that does not load, and one that is no Surface material, in whose place the
/// component draws the engine's own, which shows it.
auto shows_vertex_color(const asset_handle<material>& named, vertex_color_reads& known) -> bool
{
    if(named.uid().is_nil())
    {
        return true;
    }
    const auto found = known.find(named.id());
    if(found != known.end())
    {
        return found->second;
    }
    // Waits for the load: the scan reads what its documents name.
    const auto loaded = named.get();
    const auto* graph = loaded && !asset_handle<material>::is_empty(loaded) ? loaded->safe_cast<graph_material>() : nullptr;
    const bool draws = graph != nullptr && graph->get_domain() == material_domain::surface;
    const bool is_shown = !draws || reads_vertex_color(graph->get_graph());
    known.emplace(named.id(), is_shown);
    return is_shown;
}

/// Whether a Line or a Trail draws @p named: none named, one that does not load, or a Surface material. Any other
/// leaves the component drawing the engine's strip material.
auto draws_on_strips(const asset_handle<material>& named) -> bool
{
    if(named.uid().is_nil())
    {
        return true;
    }
    // Waits for the load: the scan reads what its documents name.
    const auto loaded = named.get();
    if(!loaded || asset_handle<material>::is_empty(loaded))
    {
        return true;
    }
    const auto* graph = loaded->safe_cast<graph_material>();
    return graph != nullptr && graph->get_domain() == material_domain::surface;
}

/// Whether @p strip colours anything: a key of its Color Over Length that is not opaque white.
auto colors_its_length(const strip_style& strip) -> bool
{
    const auto& points = strip.color_over_length.get_points();
    return std::any_of(points.begin(),
                       points.end(),
                       [](const auto& point)
                       {
                           return point.element.value != math::vec4(1.0f);
                       });
}

/// The lines and trails whose material is no Surface material, and the ones whose colour is set and whose material
/// has no Vertex Color read to show it.
void add_strip_material_problems(entt::registry& registry, const std::string& document, vertex_color_reads& known, audit::document_scan& out)
{
    const auto report = [&](entt::entity entity, const dynamic_renderer& renderer, const char* component, const strip_style& strip)
    {
        const auto& named = renderer.get_material();
        const bool is_unsuited = !draws_on_strips(named);
        const bool hides_color = !is_unsuited && colors_its_length(strip) && !shows_vertex_color(named, known);
        if(!is_unsuited && !hides_color)
        {
            return;
        }
        const entt::handle handle(registry, entity);
        auto& problems = is_unsuited ? out.unsuited_strip_materials : out.unshown_colors;
        problems.push_back({document, audit_entity_uid(handle), make_audit_entity_path(handle), component, named.id()});
    };
    for(const auto entity : registry.view<line_component>())
    {
        const auto& line = registry.get<line_component>(entity);
        report(entity, line, "Line", line.strip);
    }
    for(const auto entity : registry.view<trail_component>())
    {
        const auto& trail = registry.get<trail_component>(entity);
        report(entity, trail, "Trail", trail.strip);
    }
}

template<typename Component>
void add_feature_use(entt::registry& registry, const std::string& document, audit::limited_feature feature, audit::document_scan& out)
{
    audit::feature_use use;
    use.document = document;
    use.feature = feature;
    use.component = get_pretty_name(entt::resolve<Component>());
    for(const auto entity : registry.view<Component>())
    {
        use.entities.push_back(make_audit_entity_path(entt::handle(registry, entity)));
    }
    if(!use.entities.empty())
    {
        std::sort(use.entities.begin(), use.entities.end());
        out.features.push_back(std::move(use));
    }
}

/// The emitters whose contacts leave decals, which the Decals limit turns off with the Decal components.
void add_collision_decal_use(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    audit::feature_use use;
    use.document = document;
    use.feature = audit::limited_feature::collision_decals;
    use.component = get_pretty_name(entt::resolve<particle_emitter_component>());
    for(const auto entity : registry.view<particle_emitter_component>())
    {
        const auto& emitter = registry.get<particle_emitter_component>(entity);
        // A contact with a scene surface leaves no decal (add_emitter_collisions reports that).
        const bool has_contacts = emitter.get_collision() != ps_soa::collision_mode::none &&
                                  emitter.get_collide_with() != ps_soa::collision_source::scene_surfaces;
        if(has_contacts && emitter.get_collision_decal().enabled)
        {
            use.entities.push_back(make_audit_entity_path(entt::handle(registry, entity)));
        }
    }
    if(!use.entities.empty())
    {
        std::sort(use.entities.begin(), use.entities.end());
        out.features.push_back(std::move(use));
    }
}

void add_feature_uses(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    using feature = audit::limited_feature;
    add_feature_use<gi_component>(registry, document, feature::global_illumination, out);
    add_feature_use<ssr_component>(registry, document, feature::screen_space_reflections, out);
    add_feature_use<ssil_component>(registry, document, feature::screen_space_indirect_lighting, out);
    add_feature_use<gtao_component>(registry, document, feature::ambient_occlusion, out);
    add_feature_use<assao_component>(registry, document, feature::ambient_occlusion, out);
    add_feature_use<bloom_component>(registry, document, feature::bloom, out);
    add_feature_use<decal_component>(registry, document, feature::decals, out);
    add_collision_decal_use(registry, document, out);
    add_feature_use<post_process_material_component>(registry, document, feature::post_process_materials, out);
    add_feature_use<taa_component>(registry, document, feature::temporal_anti_aliasing, out);
    add_feature_use<fxaa_component>(registry, document, feature::fxaa, out);
}

void add_audio_sources(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<audio_source_component>())
    {
        const auto& source = registry.get<audio_source_component>(entity);
        const auto& clip = source.get_clip();
        if(clip)
        {
            out.audio_sources.push_back({document, clip.id(), source.is_spatial()});
        }
    }
}

void add_camera_depth_ranges(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    for(const auto entity : registry.view<camera_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& component = handle.get<camera_component>();
        // An orthographic camera's depth is linear: its precision does not depend on the near clip.
        if(component.get_camera().get_projection_mode() != projection_mode::perspective)
        {
            continue;
        }
        out.cameras.push_back({document,
                               audit_entity_uid(handle),
                               make_audit_entity_path(handle),
                               component.get_near_clip(),
                               component.get_far_clip()});
    }
}

/// Whether @p camera may render the pass of @p Component: a camera that no post-process volume reaches takes its own
/// component, and one that a volume reaches takes the volume's. Where the volumes reach is not known here, so any
/// volume of the document that holds the component switched on counts.
template<typename Component>
auto may_render_pass_of(entt::handle camera) -> bool
{
    if(const auto* own = camera.try_get<Component>(); own != nullptr && own->enabled)
    {
        return true;
    }
    auto& registry = *camera.registry();
    const auto volumes = registry.view<volume_component, Component>();
    return std::any_of(volumes.begin(),
                       volumes.end(),
                       [&](entt::entity volume)
                       {
                           return registry.get<Component>(volume).enabled;
                       });
}

/// The audit's record of @p camera, an entity of @p document: where it is, its own Allowed Features when its Limit
/// Features is on, and whether it may render Global Illumination and Screen Space Reflections.
auto make_camera_use(entt::handle camera, const std::string& document) -> audit::camera_use
{
    const auto& component = camera.get<camera_component>();
    audit::camera_use use{document, audit_entity_uid(camera), make_audit_entity_path(camera)};
    if(component.get_limits_features())
    {
        use.limits = component.get_feature_limits();
    }
    use.global_illumination = may_render_pass_of<gi_component>(camera);
    use.screen_space_reflections = may_render_pass_of<ssr_component>(camera);
    return use;
}

void add_target_cameras(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    // Only an active camera renders.
    for(const auto entity : registry.view<camera_component, active_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& component = handle.get<camera_component>();
        if(!component.has_target())
        {
            continue;
        }
        auto use = make_camera_use(handle, document);
        use.render_every = component.get_render_every();
        if(component.get_background() == camera_background::transparent)
        {
            const auto desc = asset_actions::read_render_texture(component.get_target().id());
            use.transparent_into_scene_light = desc && desc->image == render_texture_image::scene_light;
        }
        out.target_cameras.push_back(std::move(use));
    }
}

/// The screen a document's cameras are laid out on. A camera's rect is in shares of the screen, so its size only
/// rounds their edges.
const usize32_t AUDIT_SCREEN_SIZE{1920, 1080};

/// The cameras without a Target that draw over part of a camera drawn before them, as the screen lays them out.
void add_overlay_cameras(scene& scn, const std::string& document, audit::document_scan& out)
{
    const auto layout = make_screen_layout(scn, AUDIT_SCREEN_SIZE);
    layout.for_each(
        [&](const placed_camera& placed)
        {
            if(layout.is_over_another(placed))
            {
                out.overlay_cameras.push_back(make_camera_use(placed.entity, document));
            }
        });
}

/// The document's entity with the largest coordinate: float precision follows the size of each coordinate, not the
/// distance.
void add_far_content(entt::registry& registry, const std::string& document, audit::document_scan& out)
{
    audit::far_content farthest{document};
    for(const auto entity : registry.view<transform_component>())
    {
        const entt::handle handle(registry, entity);
        const auto& position = handle.get<transform_component>().get_position_global();
        const double coordinate =
            std::max({std::abs(double(position.x)), std::abs(double(position.y)), std::abs(double(position.z))});
        if(coordinate > farthest.coordinate)
        {
            farthest.entity_id = audit_entity_uid(handle);
            farthest.entity_path = make_audit_entity_path(handle);
            farthest.coordinate = coordinate;
        }
    }
    if(farthest.coordinate > 0.0)
    {
        out.far_entities.push_back(std::move(farthest));
    }
}

auto get_compiled_file(const std::string& key, const fs::path& project_root) -> fs::path
{
    const auto files = deployment::get_compiled_paths(key, project_root);
    return files.empty() ? fs::path{} : files.front();
}

} // namespace

void audit_document_scanner::scan(rtti::context& ctx,
                                  const audit_document& document,
                                  const fs::path& project_root,
                                  audit::document_scan& out)
{
    ++out.documents;
    switch(document.type)
    {
        case audit_document::kind::scene:
        case audit_document::kind::prefab:
            scan_entities(ctx, document, out);
            break;
        case audit_document::kind::material:
            scan_material(document, project_root, out);
            break;
        case audit_document::kind::controller:
            scan_controller(document, project_root, out);
            break;
        case audit_document::kind::foliage_type:
            scan_foliage_type(document, project_root, out);
            break;
    }
}

void audit_document_scanner::begin_run()
{
    shown_vertex_colors_.clear();
}

void audit_document_scanner::scan_entities(rtti::context& ctx, const audit_document& document, audit::document_scan& out)
{
    auto& am = ctx.get_cached<asset_manager>();
    const bool is_prefab = document.type == audit_document::kind::prefab;
    const auto problem = is_prefab ? find_document_problem(am.get_asset<prefab>(document.key))
                                   : find_document_problem(am.get_asset<scene_prefab>(document.key));
    if(!problem.empty())
    {
        out.unreadable.push_back({document.key, problem});
        return;
    }
    // A scene of its own for this document alone: it exists only during this call, so no frame, play start or
    // checkpoint ever sees it.
    scene scratch("project_audit");
    missing_asset_recorder recorder;
    entt::handle root;
    if(!load_prefab_document(am, scratch, document.key, is_prefab, root))
    {
        out.unreadable.push_back({document.key, "The document did not load; the log says why."});
        scratch.unload();
        return;
    }
    auto& registry = *scratch.registry;
    add_missing(document.key, recorder.get_missing(), collect_entity_paths(registry), out);
    add_entity_problems<joint_component>(registry, document.key, &find_joint_problem, out.joints);
    add_entity_problems<physics_component>(registry,
                                           document.key,
                                           [](physics_component& body)
                                           {
                                               return find_body_shape_problem(body.get_owner());
                                           },
                                           out.bodies_without_shape);
    add_entity_problems<video_player_component>(registry,
                                                document.key,
                                                [](const video_player_component& player)
                                                {
                                                    return find_video_audio_problem(player.get_audio_source());
                                                },
                                                out.silent_video_audio);
    add_emitter_material_problems(registry, document.key, out);
    add_emitter_collisions(registry, document.key, out);
    add_terrain_holes(registry, document.key, out);
    add_terrain_layer_reads(registry, document.key, out);
    add_color_textures(registry, document.key, out);
    add_foliage_components(registry, document.key, out);
    add_foliage_rule_problems(registry, document.key, is_prefab, out);
    add_foliage_generated_problems(registry, document.key, out);
    add_foliage_camera_rules(registry, document.key, out);
    add_wind_problems(registry, document.key, out);
    if(!is_prefab)
    {
        add_nav_problems(ctx, registry, document.key, out);
        add_nav_agents_without_mesh(ctx, registry, document.key, out);
    }
    add_strip_material_problems(registry, document.key, shown_vertex_colors_, out);
    add_feature_uses(registry, document.key, out);
    add_audio_sources(registry, document.key, out);
    add_camera_depth_ranges(registry, document.key, out);
    add_target_cameras(registry, document.key, out);
    add_overlay_cameras(scratch, document.key, out);
    add_far_content(registry, document.key, out);
    scratch.unload();
}

void audit_document_scanner::scan_material(const audit_document& document, const fs::path& project_root, audit::document_scan& out)
{
    const auto file = get_compiled_file(document.key, project_root);
    if(file.empty())
    {
        return;
    }
    missing_asset_recorder recorder;
    std::shared_ptr<material> loaded;
    try
    {
        load_from_file_bin(file.string(), loaded);
    }
    catch(const std::exception& e)
    {
        out.unreadable.push_back({document.key, std::string("The material did not load: ") + e.what()});
        return;
    }
    add_missing(document.key, recorder.get_missing(), {}, out);
    const auto* graph = loaded ? loaded->safe_cast<graph_material>() : nullptr;
    if(graph != nullptr && graph->is_forward() && (graph->get_scene_textures() & material_scene_texture_color) != 0)
    {
        out.scene_color_materials.push_back(document.key);
    }
    if(graph != nullptr)
    {
        const auto reader = "The material " + document.key;
        for(const auto& texture : graph->get_coverage_textures())
        {
            out.coverage_textures.push_back({reader, texture.uid()});
        }
        const auto color_textures = find_material_graph_color_textures(graph->get_graph());
        for(const auto& texture : graph->get_textures())
        {
            const bool is_color = std::find(color_textures.begin(), color_textures.end(), texture.node_id) != color_textures.end();
            if(is_color && texture.texture)
            {
                out.color_textures.push_back({reader, texture.texture.uid()});
            }
        }
    }
}

void audit_document_scanner::scan_controller(const audit_document& document,
                                             const fs::path& project_root,
                                             audit::document_scan& out)
{
    const auto file = get_compiled_file(document.key, project_root);
    if(file.empty())
    {
        return;
    }
    missing_asset_recorder recorder;
    auto controller = std::make_shared<animation_controller>();
    try
    {
        load_from_file_bin(file.string(), controller);
    }
    catch(const std::exception& e)
    {
        out.unreadable.push_back({document.key, std::string("The controller did not load: ") + e.what()});
        return;
    }
    add_missing(document.key, recorder.get_missing(), {}, out);
    if(!controller)
    {
        return;
    }
    auto problems = validate_animation_controller(*controller);
    if(!problems.empty())
    {
        out.controllers.emplace_back(document.key, std::move(problems));
    }
}

void audit_document_scanner::scan_foliage_type(const audit_document& document,
                                               const fs::path& project_root,
                                               audit::document_scan& out)
{
    const auto file = get_compiled_file(document.key, project_root);
    if(file.empty())
    {
        return;
    }
    missing_asset_recorder recorder;
    auto type = std::make_shared<foliage_type>();
    try
    {
        if(!load_from_file_bin(file.string(), type))
        {
            out.unreadable.push_back({document.key, "The Foliage Type did not load."});
            return;
        }
    }
    catch(const std::exception& e)
    {
        out.unreadable.push_back({document.key, std::string("The Foliage Type did not load: ") + e.what()});
        return;
    }
    add_missing(document.key, recorder.get_missing(), {}, out);
    audit::foliage_type_use use;
    use.type = document.key;
    use.mesh = type->mesh_asset ? type->mesh_asset.uid() : hpp::uuid{};
    use.cull_screen_size = type->cull_screen_size;
    use.max_distance = type->max_distance;
    use.definition = type;
    out.foliage_types.push_back(use);
}

} // namespace unravel
