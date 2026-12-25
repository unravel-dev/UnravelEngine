#include "audit_catalog.h"
#include "audit_facts.h"
#include "audit_rules.h"

#include <asset_compiler/asset_compiler.h>
#include <deploy/shader_cook.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/rendering/render_feature_support.h>
#include <graphics/graphics.h>
#include <hpp/uuid.hpp>
#include <logging/logging.h>

#include <cmath>
#include <limits>
#include <map>
#include <unordered_set>

namespace unravel
{
auto audit::is_feature_allowed(const feature_limits& limits, limited_feature feature) -> bool
{
    switch(feature)
    {
        case limited_feature::global_illumination:
            return limits.global_illumination;
        case limited_feature::screen_space_reflections:
            return limits.screen_space_reflections;
        case limited_feature::screen_space_indirect_lighting:
            return limits.screen_space_indirect_lighting;
        case limited_feature::ambient_occlusion:
            return limits.ambient_occlusion;
        case limited_feature::bloom:
            return limits.bloom;
        case limited_feature::decals:
        case limited_feature::collision_decals:
            return limits.decals;
        case limited_feature::post_process_materials:
            return limits.post_process_materials;
        case limited_feature::temporal_anti_aliasing:
            return limits.max_anti_aliasing == anti_aliasing_limit::temporal;
        case limited_feature::fxaa:
            return limits.max_anti_aliasing != anti_aliasing_limit::none;
    }
    return true;
}

auto audit::get_feature_setting_path(limited_feature feature) -> const char*
{
    switch(feature)
    {
        case limited_feature::global_illumination:
            return "graphics/limits/global_illumination";
        case limited_feature::screen_space_reflections:
            return "graphics/limits/screen_space_reflections";
        case limited_feature::screen_space_indirect_lighting:
            return "graphics/limits/screen_space_indirect_lighting";
        case limited_feature::ambient_occlusion:
            return "graphics/limits/ambient_occlusion";
        case limited_feature::bloom:
            return "graphics/limits/bloom";
        case limited_feature::decals:
        case limited_feature::collision_decals:
            return "graphics/limits/decals";
        case limited_feature::post_process_materials:
            return "graphics/limits/post_process_materials";
        case limited_feature::temporal_anti_aliasing:
        case limited_feature::fxaa:
            return "graphics/limits/max_anti_aliasing";
    }
    return "graphics/limits";
}

auto audit::get_feature_off_effect(limited_feature feature, bool is_plural, const char* limits_name) -> std::string
{
    // The verb agrees with the count of components the sentence starts with.
    const char* has = is_plural ? "have" : "has";
    switch(feature)
    {
        case limited_feature::global_illumination:
            return fmt::format("{} no effect, because {} > Global Illumination is off: scenes light with their probes and sky only",
                               has,
                               limits_name);
        case limited_feature::screen_space_reflections:
            return fmt::format("{} no effect, because {} > Screen Space Reflections is off", has, limits_name);
        case limited_feature::screen_space_indirect_lighting:
            return fmt::format("{} no effect, because {} > Screen Space Indirect Lighting is off", has, limits_name);
        case limited_feature::ambient_occlusion:
            return fmt::format("{} no effect, because {} > Ambient Occlusion is off", has, limits_name);
        case limited_feature::bloom:
            return fmt::format("{} no effect, because {} > Bloom is off", has, limits_name);
        case limited_feature::decals:
            return fmt::format("{} nothing, because {} > Decals is off", is_plural ? "draw" : "draws", limits_name);
        case limited_feature::collision_decals:
            return fmt::format("{} no decals where {} particles land, because {} > Decals is off",
                               is_plural ? "leave" : "leaves",
                               is_plural ? "their" : "its",
                               limits_name);
        case limited_feature::post_process_materials:
            return fmt::format("{} none of {} materials, because {} > Post Process Materials is off",
                               is_plural ? "run" : "runs",
                               is_plural ? "their" : "its",
                               limits_name);
        case limited_feature::temporal_anti_aliasing:
            return fmt::format("{} FXAA or no anti-aliasing instead, because {} > Max Anti-Aliasing is below Temporal",
                               is_plural ? "get" : "gets",
                               limits_name);
        case limited_feature::fxaa:
            return fmt::format("{} no effect, because {} > Max Anti-Aliasing is None", has, limits_name);
    }
    return fmt::format("{} no effect", has);
}
} // namespace unravel

namespace unravel::audit::detail
{
namespace
{

/// How many entity paths an issue lists before it counts the rest.
constexpr std::size_t LISTED_ENTITIES = 10;
/// The frame rate a profile's collision cast limit is weighed at.
constexpr double CAST_LIMIT_FRAME_RATE = 60.0;

/// The document, or the entity of the document when there is one: its uid is the id, its path the label.
auto make_document_subject(const std::string& document, const std::string& entity_id, const std::string& entity_path)
    -> subject
{
    if(entity_id.empty())
    {
        return {subject_kind::asset, document, {}, {}, 0};
    }
    return {subject_kind::entity, document, entity_id, entity_path, 0};
}

void check_missing_references(rule_context& context, const document_scan& scan)
{
    for(const auto& missing : scan.missing)
    {
        const auto uid = hpp::to_string(missing.uid);
        auto item = context.make(rules::MISSING_ASSET,
                                 make_document_subject(missing.document, missing.entity_id, missing.entity),
                                 fmt::format("A {} field refers to the asset {}, which is not in the project.",
                                             missing.asset_type.empty() ? std::string("asset") : missing.asset_type,
                                             uid));
        item.discriminator = uid;
        context.add(std::move(item));
    }
}

void check_unreadable(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.unreadable)
    {
        context.add(context.make(rules::UNREADABLE_DOCUMENT,
                                 make_document_subject(problem.document, {}, {}),
                                 make_sentence(problem.message)));
    }
}

void check_controllers(rule_context& context, const document_scan& scan)
{
    for(const auto& [controller, problems] : scan.controllers)
    {
        if(problems.empty())
        {
            continue;
        }
        auto item = context.make(rules::INVALID_CONTROLLER,
                                 make_document_subject(controller, {}, {}),
                                 make_sentence(problems.front()));
        for(std::size_t index = 1; index < problems.size(); ++index)
        {
            item.details.push_back(make_sentence(problems[index]));
        }
        context.add(std::move(item));
    }
}

/// Whether @p asset's compiled mesh has a submesh of leaf cards, which Preserve Area keeps the area of.
auto has_card_submeshes(const asset_record& asset) -> bool
{
    return asset.facts.mesh && asset.facts.mesh->card_submeshes > 0;
}

/// The meshes of leaf cards Foliage Types draw without generated LODs that preserve their area: one issue per mesh,
/// naming each type that draws it. A mesh without such a submesh (a rock) is not changed by Preserve Area and is not
/// reported.
void check_foliage_meshes(rule_context& context, const document_scan& scan)
{
    std::map<std::string, std::vector<std::string>> types_by_mesh;
    for(const auto& use : scan.foliage_types)
    {
        types_by_mesh[hpp::to_string(use.mesh)].push_back(use.type);
    }
    for(const auto& asset : context.get_input().assets)
    {
        const auto* importer = asset.importer ? asset.importer->safe_cast<mesh_importer_meta>() : nullptr;
        const auto types = types_by_mesh.find(hpp::to_string(asset.uid));
        const bool preserves_area = importer != nullptr && importer->model.generate_lods && importer->model.lod_preserve_area;
        if(importer == nullptr || preserves_area || types == types_by_mesh.end())
        {
            continue;
        }
        if(!asset.facts.mesh)
        {
            context.count_unread();
            continue;
        }
        if(!has_card_submeshes(asset))
        {
            continue;
        }
        const char* gap = importer->model.generate_lods ? "without Preserve Area, so its lower levels keep every leaf card"
                                                        : "without LODs, so it draws every leaf card at every distance";
        auto item = context.make(rules::MESH_FOLIAGE_AREA,
                                 make_document_subject(asset.key, {}, {}),
                                 fmt::format("The Foliage Type {} draws this mesh {}.", types->second.front(), gap));
        for(std::size_t index = 1; index < types->second.size(); ++index)
        {
            item.details.push_back(fmt::format("The Foliage Type {} draws it too.", types->second[index]));
        }
        item.fix = fixes::USE_PRESERVE_AREA;
        context.add(std::move(item));
    }
}

/// What a rule finds wrong with the import settings of a texture something reads.
struct texture_use_problem
{
    const char* rule;
    const char* fix;
    /// Whether the settings of the texture of this key are wrong for what reads it.
    bool (*is_wrong)(const texture_importer_meta& importer, const std::string& key);
    /// What is said of the first reader and of each further one, after its name.
    const char* finding;
    const char* further_finding;
};

/// Reports @p problem once per texture of @p uses that has it, naming each reader.
void check_texture_uses(rule_context& context, const std::vector<texture_use>& uses, const texture_use_problem& problem)
{
    std::map<std::string, std::vector<std::string>> readers_by_texture;
    for(const auto& use : uses)
    {
        auto& readers = readers_by_texture[hpp::to_string(use.texture)];
        if(readers.empty() || readers.back() != use.reader)
        {
            readers.push_back(use.reader);
        }
    }
    for(const auto& asset : context.get_input().assets)
    {
        const auto* importer = asset.importer ? asset.importer->safe_cast<texture_importer_meta>() : nullptr;
        const auto readers = readers_by_texture.find(hpp::to_string(asset.uid));
        if(importer == nullptr || readers == readers_by_texture.end() || !problem.is_wrong(*importer, asset.key))
        {
            continue;
        }
        auto item = context.make(problem.rule,
                                 make_document_subject(asset.key, {}, {}),
                                 fmt::format("{} {}", readers->second.front(), problem.finding));
        for(std::size_t index = 1; index < readers->second.size(); ++index)
        {
            item.details.push_back(fmt::format("{} {}", readers->second[index], problem.further_finding));
        }
        item.fix = problem.fix;
        context.add(std::move(item));
    }
}

/// The textures shown as a color whose Color Space nobody chose.
void check_color_textures(rule_context& context, const document_scan& scan)
{
    check_texture_uses(context,
                       scan.color_textures,
                       {rules::TEXTURE_COLOR_READ_AS_DATA,
                        fixes::SET_COLOR_SPACE_SRGB,
                        &asset_compiler::is_color_space_undecided,
                        "shows this texture as a color, and its Color Space is Automatic, so it looks pale.",
                        "shows it as a color too."});
}

/// The textures masked materials clip by whose mips do not keep the alpha test's coverage.
void check_coverage_textures(rule_context& context, const document_scan& scan)
{
    const auto loses_coverage = [](const texture_importer_meta& importer, const std::string&)
    {
        return importer.generate_mipmaps && !importer.keep_alpha_coverage &&
               importer.type != texture_importer_meta::texture_type::normal_map;
    };
    check_texture_uses(context,
                       scan.coverage_textures,
                       {rules::TEXTURE_ALPHA_COVERAGE,
                        fixes::KEEP_ALPHA_COVERAGE,
                        loses_coverage,
                        "clips by this texture's alpha, and its mips do not keep the share of texels that pass, so the "
                        "surface thins out at a distance.",
                        "clips by it too."});
}

/// Whether @p type's impostor draws at all: its Impostor Screen Size is above its Cull Screen Size.
auto is_foliage_impostor_drawn(const foliage_type& type) -> bool
{
    return type.impostor_screen_size > type.cull_screen_size;
}

/// What the finding of a type drawing no far form says of it (FOLIAGE_NO_FAR_IMPOSTOR).
auto get_foliage_far_impostor_finding(const foliage_type& type) -> std::string
{
    if(!(type.far_impostor_screen_size > 0.0f))
    {
        return "The Foliage Type draws its impostor down to its cull size: its Far Impostor Screen Size is 0.";
    }
    return fmt::format("The Foliage Type draws its impostor down to its cull size: its Far Impostor Screen Size of {:g} is not "
                       "between its Cull Screen Size and its Impostor Screen Size, or its mesh's levels leave none for it.",
                       type.far_impostor_screen_size);
}

/// The Foliage Types with Impostor on whose bake is missing or shows what they drew before (another mesh or material,
/// other frame settings, or their mesh in other bounds), those with a current bake whose impostor draws no far form,
/// the mesh's levels counted as its full detail and the ones generated, and those with leaf cards and Far Canopy on
/// whose bake gave the far canopy no colour.
void check_foliage_impostors(rule_context& context, const document_scan& scan)
{
    std::map<std::string, const asset_record*> meshes;
    for(const auto& asset : context.get_input().assets)
    {
        meshes[hpp::to_string(asset.uid)] = &asset;
    }
    for(const auto& type : scan.foliage_types)
    {
        if(!type.definition || !type.definition->use_impostor)
        {
            continue;
        }
        const auto mesh = meshes.find(hpp::to_string(type.mesh));
        if(mesh == meshes.end() || !mesh->second->facts.mesh)
        {
            context.count_unread();
            continue;
        }
        const auto& mesh_facts = *mesh->second->facts.mesh;
        if(has_current_foliage_impostor(*type.definition, mesh_facts.bounds, mesh_facts.canopy_normals))
        {
            if(is_foliage_impostor_drawn(*type.definition) && !has_foliage_far_impostor(*type.definition, mesh_facts.lods + 1))
            {
                context.add(context.make(rules::FOLIAGE_NO_FAR_IMPOSTOR,
                                         make_document_subject(type.type, {}, {}),
                                         get_foliage_far_impostor_finding(*type.definition)));
            }
            const bool lacks_far_colour = type.definition->far_canopy && mesh_facts.canopy_leaf_area > 0.0f &&
                                          !(type.definition->impostor_far_colour.w > 0.0f);
            if(lacks_far_colour)
            {
                auto item = context.make(rules::FOLIAGE_FAR_CANOPY_NO_COLOUR,
                                         make_document_subject(type.type, {}, {}),
                                         "The Foliage Type has Far Canopy on, and its impostor's bake gave the far canopy no colour.");
                item.fix = fixes::BAKE_IMPOSTOR;
                context.add(std::move(item));
            }
            continue;
        }
        auto item = context.make(rules::FOLIAGE_IMPOSTOR_STALE,
                                 make_document_subject(type.type, {}, {}),
                                 "The Foliage Type has Impostor on, and its impostor is not baked from what it draws now.");
        item.fix = fixes::BAKE_IMPOSTOR;
        context.add(std::move(item));
    }
}

/// Why the plants of Foliage Type @p type collide with nothing though it asks them to, by its mesh's @p facts: it is
/// set to collide by a trunk or a hull the mesh's compile did not find, or its Auto Collision takes plants as tall as
/// trees by their Wind Bend or leaf cards and the mesh has no trunk; empty when they collide as asked. Auto's answer
/// for anything else depends on its materials, which the audit does not read, and picks only a shape the mesh has.
auto find_foliage_collision_finding(const foliage_type& type, const mesh_facts& facts) -> std::string
{
    if(type.collision == foliage_collision::trunk && !facts.has_trunk)
    {
        return "The Foliage Type collides by its trunk, and its mesh has none: its plants collide with nothing.";
    }
    if(type.collision == foliage_collision::convex && !facts.has_hull)
    {
        return "The Foliage Type collides by its convex hull, and its mesh's compile found no hull: its plants collide "
               "with nothing.";
    }
    const float height = get_foliage_type_height(type, facts.detail_bounds);
    const bool is_plant = type.wind_bend > 0.0f || facts.canopy_leaf_area > 0.0f;
    if(type.collision == foliage_collision::automatic && is_plant && height >= FOLIAGE_AUTO_TREE_HEIGHT &&
       !facts.has_trunk)
    {
        return fmt::format(
            "The Foliage Type's plants stand {:.1f} m tall, as tall as trees, and Auto Collision finds no "
            "trunk in its mesh: they collide with nothing.",
            height);
    }
    return {};
}

/// The Foliage Types whose plants collide with nothing though they ask to (find_foliage_collision_finding).
void check_foliage_collisions(rule_context& context, const document_scan& scan)
{
    std::map<std::string, const asset_record*> meshes;
    for(const auto& asset : context.get_input().assets)
    {
        meshes[hpp::to_string(asset.uid)] = &asset;
    }
    for(const auto& type : scan.foliage_types)
    {
        if(!type.definition || type.definition->collision == foliage_collision::none)
        {
            continue;
        }
        const auto mesh = meshes.find(hpp::to_string(type.mesh));
        if(mesh == meshes.end() || !mesh->second->facts.mesh)
        {
            // A type on Auto without a mesh asks for nothing yet.
            if(type.definition->collision != foliage_collision::automatic || !type.mesh.is_nil())
            {
                context.count_unread();
            }
            continue;
        }
        const auto finding = find_foliage_collision_finding(*type.definition, *mesh->second->facts.mesh);
        if(!finding.empty())
        {
            context.add(
                context.make(rules::FOLIAGE_COLLISION_NO_SHAPE, make_document_subject(type.type, {}, {}), finding));
        }
    }
}

/// @p value in hundredths, as a setting typed in shows it: a float 1.1 is 110, not 110.00000238.
auto get_hundredths(float value) -> double
{
    return std::round(double(value) * 1.0e4) / 100.0;
}

/// @p value in thousandths, as a setting typed in shows it: a float 0.01 is 10, not 9.9999998.
auto get_thousandths(float value) -> double
{
    return std::round(double(value) * 1.0e6) / 1000.0;
}

/// The Foliage components that draw their plants farther than the platforms of the profiles shipping them allow.
void check_foliage_distance_scales(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.foliage_components)
    {
        auto item = context.make(rules::FOLIAGE_DISTANCE_SCALE,
                                 make_document_subject(use.document, use.entity_id, use.entity),
                                 fmt::format("The Foliage component draws its plants {:g} times as far as their types ask.",
                                             use.distance_scale));
        item.discriminator = use.entity_id;
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit = context.get_threshold(rules::FOLIAGE_DISTANCE_SCALE, thresholds::MAX_DISTANCE_SCALE, profile.platform);
            if(limit > 0 && get_hundredths(use.distance_scale) > double(limit) && is_shipped_by(profile, use.document))
            {
                item.profiles.push_back(profile.name);
            }
        }
        if(!item.profiles.empty())
        {
            context.add(std::move(item));
        }
    }
}

/// The Foliage Types that thin out with distance and take on none of the ground's colour: their last plants end in a
/// line against the terrain.
void check_foliage_thinning_edges(rule_context& context, const document_scan& scan)
{
    for(const auto& type : scan.foliage_types)
    {
        foliage_lod_table lods;
        if(!type.definition)
        {
            continue;
        }
        lods.prepare(*type.definition, 1);
        if(!(lods.thinning_screen_size > 0.0f) || type.definition->ground_blend > 0.0f)
        {
            continue;
        }
        context.add(context.make(rules::FOLIAGE_THINNING_EDGE,
                                 make_document_subject(type.type, {}, {}),
                                 "The Foliage Type thins out with distance, and its Ground Blend is 0."));
    }
}

/// The Foliage Types without a Max Distance that draw their plants smaller than the platforms of the profiles shipping
/// them allow.
void check_foliage_cull_sizes(rule_context& context, const document_scan& scan)
{
    for(const auto& type : scan.foliage_types)
    {
        if(type.max_distance > 0.0f)
        {
            continue;
        }
        auto item = context.make(rules::FOLIAGE_CULL_SIZE,
                                 make_document_subject(type.type, {}, {}),
                                 fmt::format("The Foliage Type has no Max Distance and draws its plants until they cover "
                                             "{:g} of the screen's height.",
                                             type.cull_screen_size));
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit = context.get_threshold(rules::FOLIAGE_CULL_SIZE, thresholds::MIN_CULL_SIZE, profile.platform);
            if(limit > 0 && get_thousandths(type.cull_screen_size) < double(limit) && is_shipped_by(profile, type.type))
            {
                item.profiles.push_back(profile.name);
            }
        }
        if(!item.profiles.empty())
        {
            context.add(std::move(item));
        }
    }
}

/// The Foliage components whose Around Camera rules can grow more plants around one camera than the platforms of the
/// profiles shipping them allow, at each profile's foliage scales.
void check_foliage_camera_rules(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.foliage_camera_rules)
    {
        auto item = context.make(rules::FOLIAGE_CAMERA_RULES_COST, make_document_subject(use.document, use.entity_id, use.entity), {});
        item.discriminator = use.entity_id;
        double most = 0.0;
        for(const auto& profile : context.get_input().profiles)
        {
            const auto& scales = profile.resolved.graphics.foliage;
            // The plants of a disc grow with the square of its reach.
            const double plants = use.plants * double(scales.density_scale) * double(scales.distance_scale) * double(scales.distance_scale);
            const auto limit = context.get_threshold(rules::FOLIAGE_CAMERA_RULES_COST, thresholds::MAX_CAMERA_PLANTS, profile.platform);
            if(limit > 0 && plants > double(limit) * 1000.0 && is_shipped_by(profile, use.document))
            {
                item.profiles.push_back(profile.name);
                most = std::max(most, plants);
            }
        }
        if(!item.profiles.empty())
        {
            item.message = fmt::format("The Foliage component's Around Camera rules can grow up to {:.0f} thousand plants around each "
                                       "view's camera.",
                                       most / 1000.0);
            context.add(std::move(item));
        }
    }
}

/// The Wind components that do nothing: a scene's active ones after the first.
void check_winds(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.winds)
    {
        auto item = context.make(rules::WIND_MORE_THAN_ONE, make_document_subject(problem.document, problem.entity_id, problem.entity), make_sentence(problem.message));
        item.discriminator = problem.entity_id;
        context.add(std::move(item));
    }
}

/// The Foliage components' placement rules that cannot place a plant.
void check_foliage_rules(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.foliage_rules)
    {
        auto item = context.make(rules::FOLIAGE_RULE_PLACES_NOTHING,
                                 make_document_subject(problem.document, problem.entity_id, problem.entity),
                                 make_sentence(problem.message));
        item.discriminator = problem.entity_id + problem.message;
        context.add(std::move(item));
    }
}

/// The Nav Mesh Volumes whose saved build is not what their scene builds now.
void check_nav_stale(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.nav_stale)
    {
        auto item = context.make(rules::NAV_STALE,
                                 make_document_subject(problem.document, problem.entity_id, problem.entity),
                                 make_sentence(problem.message));
        item.discriminator = problem.entity_id;
        context.add(std::move(item));
    }
}

/// The Nav Mesh Volumes that cover tiles another volume of their scene covers.
void check_nav_overlaps(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.nav_overlaps)
    {
        auto item = context.make(rules::NAV_VOLUME_OVERLAP,
                                 make_document_subject(problem.document, problem.entity_id, problem.entity),
                                 make_sentence(problem.message));
        item.discriminator = problem.entity_id + problem.message;
        context.add(std::move(item));
    }
}

/// The Nav Agents that walk an agent type no Nav Mesh Volume of their scene builds.
void check_nav_agents_without_mesh(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.nav_agents_without_mesh)
    {
        auto item = context.make(rules::NAV_AGENT_WITHOUT_MESH,
                                 make_document_subject(problem.document, problem.entity_id, problem.entity),
                                 make_sentence(problem.message));
        item.discriminator = problem.entity_id;
        context.add(std::move(item));
    }
}

/// The Nav Mesh Volumes set to Geometry whose colliders the game reads over more tiles than a platform's limit.
void check_nav_runtime_geometry(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.nav_volumes)
    {
        if(use.geometry_tiles == 0)
        {
            continue;
        }
        auto item = context.make(rules::NAV_RUNTIME_GEOMETRY,
                                 make_document_subject(use.document, use.entity_id, use.entity),
                                 fmt::format("The volume reads the colliders of {} tiles twice a second while the game "
                                             "plays.",
                                             use.geometry_tiles));
        item.discriminator = use.entity_id;
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit =
                context.get_threshold(rules::NAV_RUNTIME_GEOMETRY, thresholds::MAX_NAV_GEOMETRY_TILES, profile.platform);
            if(limit > 0 && use.geometry_tiles > std::size_t(limit) && is_shipped_by(profile, use.document))
            {
                item.profiles.push_back(profile.name);
            }
        }
        if(!item.profiles.empty())
        {
            context.add(std::move(item));
        }
    }
}

/// The Nav Mesh Volumes whose build takes more memory than a platform's limit.
void check_nav_memory(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.nav_volumes)
    {
        const std::size_t total = use.mesh_bytes + use.cache_bytes;
        auto item = context.make(rules::NAV_MEMORY, make_document_subject(use.document, use.entity_id, use.entity), {});
        item.discriminator = use.entity_id;
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit = context.get_threshold(rules::NAV_MEMORY, thresholds::MAX_NAV_MEMORY, profile.platform);
            if(limit > 0 && total > std::size_t(limit) * 1024u * 1024u && is_shipped_by(profile, use.document))
            {
                item.profiles.push_back(profile.name);
            }
        }
        if(!item.profiles.empty())
        {
            const auto to_mib = [](std::size_t bytes)
            {
                return double(bytes) / (1024.0 * 1024.0);
            };
            item.message = fmt::format("The volume's navigation takes {:.1f} MiB: {:.1f} MiB of mesh and {:.1f} MiB of "
                                       "voxel cache.",
                                       to_mib(total),
                                       to_mib(use.mesh_bytes),
                                       to_mib(use.cache_bytes));
            context.add(std::move(item));
        }
    }
}

/// The Foliage components whose generated plants are not what their rules grow now.
void check_foliage_generated(rule_context& context, const document_scan& scan)
{
    for(const auto& problem : scan.foliage_generated)
    {
        auto item = context.make(rules::FOLIAGE_GENERATED_STALE,
                                 make_document_subject(problem.document, problem.entity_id, problem.entity),
                                 make_sentence(problem.message));
        item.discriminator = problem.entity_id;
        context.add(std::move(item));
    }
}

/// One issue of rule @p rule_id for each of @p problems, at its entity, with its message.
void report_entity_problems(rule_context& context, const char* rule_id, const std::vector<entity_problem>& problems)
{
    for(const auto& problem : problems)
    {
        context.add(context.make(rule_id,
                                 make_document_subject(problem.document, problem.entity_id, problem.entity),
                                 make_sentence(problem.message)));
    }
}

auto list_entities(const std::vector<std::string>& entities) -> std::vector<std::string>
{
    std::vector<std::string> lines;
    for(std::size_t index = 0; index < entities.size() && index < LISTED_ENTITIES; ++index)
    {
        lines.push_back("Entity " + entities[index]);
    }
    if(entities.size() > LISTED_ENTITIES)
    {
        lines.push_back(fmt::format("And {} more.", entities.size() - LISTED_ENTITIES));
    }
    return lines;
}

void check_features(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.features)
    {
        for(const auto& profile : context.get_input().profiles)
        {
            if(is_feature_allowed(profile.resolved.graphics.limits, use.feature) || !is_shipped_by(profile, use.document))
            {
                continue;
            }
            auto item = context.make(rules::FEATURE_OFF,
                                     make_document_subject(use.document, {}, {}),
                                     fmt::format("{} {} {} {}.",
                                                 use.entities.size(),
                                                 use.component,
                                                 use.entities.size() == 1 ? "component" : "components",
                                                 get_feature_off_effect(use.feature, use.entities.size() != 1)));
            item.discriminator = use.component;
            item.details = list_entities(use.entities);
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

void check_emitter_materials(rule_context& context, const document_scan& scan)
{
    for(const auto& emitter : scan.emitter_materials)
    {
        context.add(context.make(rules::EMITTER_MATERIAL,
                                 make_document_subject(emitter.document, emitter.entity_id, emitter.entity),
                                 fmt::format("The Particle Emitter's Material {} cannot draw particles, so they draw the "
                                             "engine's plain particle material.",
                                             emitter.message)));
    }
}

void check_local_space_collisions(rule_context& context, const document_scan& scan)
{
    for(const auto& emitter : scan.local_space_collisions)
    {
        context.add(context.make(rules::LOCAL_SPACE_COLLISION,
                                 make_document_subject(emitter.document, emitter.entity_id, emitter.entity),
                                 "The Particle Emitter's Collision does nothing, because its particles simulate in Local "
                                 "space."));
    }
}

void check_terrain_layer_reads(rule_context& context, const document_scan& scan)
{
    for(const auto& terrain : scan.terrain_layer_reads)
    {
        if(terrain.layers.empty())
        {
            continue;
        }
        const bool is_one = terrain.layers.size() == 1;
        for(const auto& profile : context.get_input().profiles)
        {
            if(profile.resolved.graphics.material_quality != material_graph_quality::low || !is_shipped_by(profile, terrain.document))
            {
                continue;
            }
            auto item = context.make(rules::TERRAIN_LAYER_READS,
                                     make_document_subject(terrain.document, terrain.entity_id, terrain.entity),
                                     fmt::format("{} of the terrain's layers {} {} textures twice where {} painted, and the "
                                                 "profile's Material Quality is Low.",
                                                 terrain.layers.size(),
                                                 is_one ? "reads" : "read",
                                                 is_one ? "its" : "their",
                                                 is_one ? "it is" : "they are"));
            for(const auto& layer : terrain.layers)
            {
                item.details.push_back("Layer " + layer);
            }
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

void check_collision_casts(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.collider_emitters)
    {
        const auto casts_per_frame = std::uint64_t(std::ceil(use.casts_per_second / CAST_LIMIT_FRAME_RATE));
        for(const auto& profile : context.get_input().profiles)
        {
            const std::uint32_t limit = profile.resolved.graphics.particles.max_collision_casts;
            if(casts_per_frame <= limit || !is_shipped_by(profile, use.document))
            {
                continue;
            }
            const bool is_one = use.entities.size() == 1;
            auto item = context.make(rules::COLLISION_CASTS,
                                     make_document_subject(use.document, {}, {}),
                                     fmt::format("{} Particle {} with physics colliders {} about {} casts a frame at 60 "
                                                 "frames a second, and Graphics > Particles > Max Collision Casts allows "
                                                 "{}. Contacts past the limit come late.",
                                                 use.entities.size(),
                                                 is_one ? "Emitter that collides" : "Emitters that collide",
                                                 is_one ? "needs" : "need",
                                                 casts_per_frame,
                                                 limit));
            item.details = list_entities(use.entities);
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

/// Whether a profile's builds carry WebGL 2 shaders: WebGL 2 maps clip depth through -1..1, which keeps less precision
/// than the other backends (desktop OpenGL clips depth 0..1 where the driver has clip control).
auto ships_webgl2(const profile_record& profile) -> bool
{
    const auto renderers = deployment::get_shader_variants(profile.deploy);
    return renderers.count(gfx::get_renderer_filename_extension(bgfx::RendererType::OpenGLES)) != 0;
}

void check_unreported_scene_contacts(rule_context& context, const document_scan& scan)
{
    for(const auto& emitter : scan.unreported_scene_contacts)
    {
        context.add(context.make(rules::SCENE_CONTACT_UNREPORTED,
                                 make_document_subject(emitter.document, emitter.entity_id, emitter.entity),
                                 emitter.message));
    }
}

/// Why a profile's builds do not collide particles with scene surfaces and where that shows, as the end of the
/// issue's message from "and" on; empty when they collide.
auto get_scene_collision_gap(const profile_record& profile) -> std::string
{
    if(profile.resolved.graphics.particles.scene_collision == ps_soa::scene_collision::off)
    {
        return "and the profile's Graphics > Particles > Scene Collision is Off. In its builds the particles pass "
               "through every surface.";
    }
    if(ships_webgl2(profile))
    {
        return "and the profile's builds can run on WebGL 2, which has no compute shaders. Where a browser runs WebGL 2, "
               "the particles pass through every surface.";
    }
    return {};
}

void check_scene_collision_profiles(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.scene_surface_emitters)
    {
        for(const auto& profile : context.get_input().profiles)
        {
            const std::string gap = get_scene_collision_gap(profile);
            if(gap.empty() || !is_shipped_by(profile, use.document))
            {
                continue;
            }
            const bool is_one = use.entities.size() == 1;
            auto item = context.make(rules::SCENE_COLLISION_OFF,
                                     make_document_subject(use.document, {}, {}),
                                     fmt::format("{} Particle {} with Scene Surfaces, {}",
                                                 use.entities.size(),
                                                 is_one ? "Emitter collides" : "Emitters collide",
                                                 gap));
            item.details = list_entities(use.entities);
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

void check_gi_ambient_materials(rule_context& context, const document_scan& scan)
{
    for(const auto& emitter : scan.gi_ambient_misfits)
    {
        context.add(context.make(rules::GI_AMBIENT_NOT_TAKEN,
                                 make_document_subject(emitter.document, emitter.entity_id, emitter.entity),
                                 emitter.message));
    }
}

void check_unshown_colors(rule_context& context, const document_scan& scan)
{
    for(const auto& unshown : scan.unshown_colors)
    {
        context.add(context.make(rules::COLOR_NOT_SHOWN,
                                 make_document_subject(unshown.document, unshown.entity_id, unshown.entity),
                                 fmt::format("The {}'s Color Over Length changes nothing on screen, because its Material {} "
                                             "has no Vertex Color node.",
                                             unshown.component,
                                             unshown.material)));
    }
}

void check_strip_materials(rule_context& context, const document_scan& scan)
{
    for(const auto& unsuited : scan.unsuited_strip_materials)
    {
        context.add(context.make(rules::STRIP_MATERIAL,
                                 make_document_subject(unsuited.document, unsuited.entity_id, unsuited.entity),
                                 fmt::format("The {}'s Material {} is no Surface material, so the strip draws the engine's strip "
                                             "material.",
                                             unsuited.component,
                                             unsuited.material)));
    }
}

void check_scene_color_reads(rule_context& context, const document_scan& scan)
{
    for(const auto& key : scan.scene_color_materials)
    {
        for(const auto& profile : context.get_input().profiles)
        {
            if(profile.resolved.graphics.limits.translucent_scene_color || !is_shipped_by(profile, key))
            {
                continue;
            }
            auto item = context.make(rules::SCENE_COLOR_OFF,
                                     make_document_subject(key, {}, {}),
                                     "The material reads the lit scene behind it, and Graphics > Allowed Features > "
                                     "Translucency Scene Color is off: it refracts nothing and reads the scene as black.");
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

/// Clips that scripts name, which a script may play in any way.
auto find_script_named_assets(const input& in) -> std::unordered_set<std::string>
{
    std::unordered_set<std::string> named;
    for(const auto& reference : in.references)
    {
        if(ex::is_format<script>(fs::path(reference.from).extension().generic_string()))
        {
            named.insert(reference.to);
        }
    }
    return named;
}

/**
 * Reports @p camera, which renders every frame beside the screen's main camera, under @p rule_id for each profile that
 * ships its document and lets it render Global Illumination or Screen Space Reflections: the camera may render them,
 * and neither the profile's limits nor the camera's own turn them off. @p what says how it renders; the message adds
 * the passes.
 */
void report_camera_heavy_passes(rule_context& context,
                                const char* rule_id,
                                const camera_use& camera,
                                const char* what)
{
    for(const auto& profile : context.get_input().profiles)
    {
        if(!is_shipped_by(profile, camera.document))
        {
            continue;
        }
        // The camera's own Allowed Features only lower the profile's, as when it renders.
        const auto& profile_limits = profile.resolved.graphics.limits;
        const auto limits = camera.limits ? intersect_feature_limits(*camera.limits, profile_limits) : profile_limits;
        const bool has_gi = camera.global_illumination && is_feature_allowed(limits, limited_feature::global_illumination);
        const bool has_ssr = camera.screen_space_reflections && is_feature_allowed(limits, limited_feature::screen_space_reflections);
        if(!has_gi && !has_ssr)
        {
            continue;
        }
        const char* passes = has_gi && has_ssr ? "Global Illumination and Screen Space Reflections"
                             : has_gi          ? "Global Illumination"
                                               : "Screen Space Reflections";
        auto item = context.make(rule_id,
                                 make_document_subject(camera.document, camera.entity_id, camera.entity_path),
                                 fmt::format("{} every frame, with {}.", what, passes));
        item.discriminator = camera.entity_id;
        item.profiles.push_back(profile.name);
        context.add(std::move(item));
    }
}

/// The cameras with a Target that render every frame with Global Illumination or Screen Space Reflections.
void check_target_cameras(rule_context& context, const document_scan& scan)
{
    for(const auto& camera : scan.target_cameras)
    {
        if(camera.render_every == 1)
        {
            report_camera_heavy_passes(context,
                                       rules::CAMERA_TARGET_EVERY_FRAME,
                                       camera,
                                       "The camera renders into its Render Texture");
        }
    }
}

/// The cameras with a Transparent background whose Target is a Scene Light texture, which keeps no alpha.
void check_transparent_scene_light_cameras(rule_context& context, const document_scan& scan)
{
    for(const auto& camera : scan.target_cameras)
    {
        if(!camera.transparent_into_scene_light)
        {
            continue;
        }
        auto item = context.make(rules::CAMERA_TRANSPARENT_SCENE_LIGHT,
                                 make_document_subject(camera.document, camera.entity_id, camera.entity_path),
                                 "The camera's Background is Transparent, and its Render Texture keeps Scene Light, "
                                 "which has no alpha: the background shows black.");
        item.discriminator = camera.entity_id;
        context.add(std::move(item));
    }
}

/// The cameras on the screen that draw over part of another camera with Global Illumination or Screen Space
/// Reflections.
void check_overlay_cameras(rule_context& context, const document_scan& scan)
{
    for(const auto& camera : scan.overlay_cameras)
    {
        report_camera_heavy_passes(context, rules::CAMERA_OVERLAY_EVERY_FRAME, camera, "The camera draws over another camera");
    }
}

/// The scenes and prefabs with more lights that cast shadows at any distance than a profile's platform allows.
void check_shadow_lights_without_distance(rule_context& context, const document_scan& scan)
{
    for(const auto& use : scan.shadow_lights_without_distance)
    {
        auto item = context.make(rules::SHADOW_LIGHTS_WITHOUT_DISTANCE,
                                 make_document_subject(use.document, {}, {}),
                                 fmt::format("{} point and spot lights cast shadows and have no Max Draw Distance.",
                                             use.entities.size()));
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit = context.get_threshold(rules::SHADOW_LIGHTS_WITHOUT_DISTANCE,
                                                     thresholds::MAX_SHADOW_LIGHTS,
                                                     profile.platform);
            if(limit > 0 && use.entities.size() > std::size_t(limit) && is_shipped_by(profile, use.document))
            {
                item.profiles.push_back(profile.name);
            }
        }
        if(!item.profiles.empty())
        {
            item.details = list_entities(use.entities);
            context.add(std::move(item));
        }
    }
}

void check_camera_depth_ranges(rule_context& context, const document_scan& scan)
{
    for(const auto& range : scan.cameras)
    {
        if(range.near_clip <= 0.0f)
        {
            continue;
        }
        const double ratio = double(range.far_clip) / double(range.near_clip);
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit = context.get_threshold(rules::CAMERA_DEPTH_RANGE, thresholds::MAX_FAR_TO_NEAR, profile.platform);
            if(limit <= 0 || ratio <= double(limit) || !is_shipped_by(profile, range.document) || !ships_webgl2(profile))
            {
                continue;
            }
            auto item = context.make(rules::CAMERA_DEPTH_RANGE,
                                     make_document_subject(range.document, range.entity_id, range.entity_path),
                                     fmt::format("The camera's far clip of {:g} m is {:.0f} times its near clip of {:g} m. "
                                                 "On WebGL 2 distant surfaces can flicker through each other.",
                                                 range.far_clip,
                                                 ratio,
                                                 range.near_clip));
            item.discriminator = range.entity_id;
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

/// The step between neighbouring float values at @p coordinate meters, in millimeters.
auto get_float_step_mm(double coordinate) -> double
{
    const float value = float(coordinate);
    return double(std::nextafter(value, std::numeric_limits<float>::max()) - value) * 1000.0;
}

void check_far_content(rule_context& context, const document_scan& scan)
{
    for(const auto& content : scan.far_entities)
    {
        // One issue per entity: the precision is the engine's, the same for every profile shipping the document.
        auto item = context.make(rules::FAR_FROM_ORIGIN,
                                 make_document_subject(content.document, content.entity_id, content.entity_path),
                                 fmt::format("The entity is {:.1f} km from the world origin along an axis, where a "
                                             "float position moves in steps of {:.1f} mm.",
                                             content.coordinate / 1000.0,
                                             get_float_step_mm(content.coordinate)));
        item.discriminator = content.entity_id;
        for(const auto& profile : context.get_input().profiles)
        {
            const auto limit =
                context.get_threshold(rules::FAR_FROM_ORIGIN, thresholds::MAX_COORDINATE, profile.platform);
            if(limit > 0 && content.coordinate > double(limit) && is_shipped_by(profile, content.document))
            {
                item.profiles.push_back(profile.name);
            }
        }
        if(!item.profiles.empty())
        {
            context.add(std::move(item));
        }
    }
}

void check_stereo_spatial(rule_context& context, const document_scan& scan)
{
    const auto& in = context.get_input();
    std::map<std::string, std::pair<std::size_t, bool>> uses_by_clip;
    for(const auto& use : scan.audio_sources)
    {
        auto& entry = uses_by_clip[use.clip];
        entry.first++;
        entry.second = entry.second || !use.is_spatial;
    }
    const auto named_in_scripts = find_script_named_assets(in);
    for(const auto& asset : in.assets)
    {
        const auto found = uses_by_clip.find(asset.key);
        if(found == uses_by_clip.end() || found->second.second || named_in_scripts.count(asset.key) > 0)
        {
            continue;
        }
        if(!asset.facts.audio || asset.facts.audio->channels != 2)
        {
            continue;
        }
        auto item = context.make(rules::STEREO_SPATIAL,
                                 {subject_kind::asset, asset.key, {}, {}, 0},
                                 fmt::format("{} spatial audio source(s) play it and nothing else does: as mono it would "
                                             "take {} instead of {} decoded.",
                                             found->second.first,
                                             format_bytes(asset.facts.audio->decoded_bytes / 2),
                                             format_bytes(asset.facts.audio->decoded_bytes)));
        item.fix = fixes::FORCE_MONO;
        context.add(std::move(item));
    }
}

} // namespace

void check_scenes(rule_context& context)
{
    const auto& scan = context.get_input().scan;
    if(!scan.ran)
    {
        return;
    }
    check_missing_references(context, scan);
    check_unreadable(context, scan);
    check_controllers(context, scan);
    check_foliage_meshes(context, scan);
    check_coverage_textures(context, scan);
    check_color_textures(context, scan);
    check_foliage_impostors(context, scan);
    check_foliage_collisions(context, scan);
    check_foliage_distance_scales(context, scan);
    check_foliage_cull_sizes(context, scan);
    check_foliage_thinning_edges(context, scan);
    check_foliage_rules(context, scan);
    check_foliage_generated(context, scan);
    check_foliage_camera_rules(context, scan);
    check_nav_stale(context, scan);
    check_nav_overlaps(context, scan);
    check_nav_agents_without_mesh(context, scan);
    check_nav_memory(context, scan);
    check_nav_runtime_geometry(context, scan);
    check_winds(context, scan);
    report_entity_problems(context, rules::CLIP_OVERRIDE_UNUSED, scan.unused_clip_overrides);
    report_entity_problems(context, rules::JOINT_PROBLEM, scan.joints);
    report_entity_problems(context, rules::BODY_WITHOUT_SHAPE, scan.bodies_without_shape);
    report_entity_problems(context, rules::VIDEO_SILENT_AUDIO_SOURCE, scan.silent_video_audio);
check_features(context, scan);
    check_scene_color_reads(context, scan);
    check_emitter_materials(context, scan);
    check_local_space_collisions(context, scan);
    check_terrain_layer_reads(context, scan);
    check_collision_casts(context, scan);
    check_unreported_scene_contacts(context, scan);
    check_scene_collision_profiles(context, scan);
    check_gi_ambient_materials(context, scan);
    check_unshown_colors(context, scan);
    check_strip_materials(context, scan);
    check_stereo_spatial(context, scan);
    check_camera_depth_ranges(context, scan);
    check_target_cameras(context, scan);
    check_transparent_scene_light_cameras(context, scan);
    check_overlay_cameras(context, scan);
    check_shadow_lights_without_distance(context, scan);
    check_far_content(context, scan);
}

} // namespace unravel::audit::detail

namespace unravel::audit
{

auto make_scene_contact_message(const scene_contact_needs& needs) -> std::string
{
    if(needs.draws_meshes)
    {
        return "The Particle Emitter's Collide With is Scene Surfaces, and its particles are meshes, which do not touch "
               "scene surfaces. Its Collision does nothing.";
    }
    std::string losses;
    if(needs.fires_on_collision)
    {
        losses += " Its sub-emitter on Collision never fires.";
    }
    if(needs.fires_on_death)
    {
        losses += " Its sub-emitter on Death fires where the particle would be without its contacts.";
    }
    if(needs.sends_death_events)
    {
        losses += " Its death events give the place the particle would be without its contacts.";
    }
    if(needs.lights_scene)
    {
        losses += " Its particle lights follow the paths the particles would take without their contacts.";
    }
    if(losses.empty())
    {
        return {};
    }
    return "The Particle Emitter collides with Scene Surfaces, and the game is told of no such contact." + losses;
}

auto make_gi_ambient_message(const std::string& material, std::uint32_t texture_count, bool reads_scene_color, std::uint32_t max_textures)
    -> std::string
{
    const bool has_too_many = texture_count > max_textures;
    if(!has_too_many && !reads_scene_color)
    {
        return {};
    }
    std::string reads;
    if(has_too_many)
    {
        reads = fmt::format("{} textures", texture_count);
    }
    if(reads_scene_color)
    {
        reads += has_too_many ? " and the Scene Color" : "the Scene Color";
    }
    return fmt::format("The Particle Emitter's Ambient Light is Global Illumination, and its Material {} reads {}. A material "
                       "lit that way reads at most {} textures and no Scene Color, so these particles keep the sky's light.",
                       material,
                       reads,
                       max_textures);
}

} // namespace unravel::audit
