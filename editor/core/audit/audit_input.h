#pragma once

#include "audit_types.h"

#include <asset_compiler/normal_map_green.h>
#include <asset_compiler/texture_target.h>
#include <deploy/content.h>
#include <deploy/deploy_report.h>
#include <deploy/deploy_settings.h>
#include <engine/assets/asset_storage.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible_recipe.h>
#include <engine/rendering/feature_limits.h>
#include <engine/settings/settings.h>
#include <engine/video/video_clip.h>
#include <filesystem/filesystem.h>
#include <hpp/uuid.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/// What the audit's rules read: a snapshot of the project taken on the main thread, and what the run works out from
/// it on its own thread. Nothing in it refers to live editor state.
namespace unravel::audit
{

/// A compiled texture as its container's header describes it, and what a normal map's texels say.
struct texture_facts
{
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t mips{1};
    /// The format's name ("BC7", "RGBA8").
    std::string format;
    bool is_compressed{false};
    /// Bits a texel takes; for a block format, the average.
    std::uint32_t bits_per_pixel{};
    /// For a texture imported as a normal map: which way its green channel points as compiled, where its source's
    /// name or the compiled texels tell.
    asset_compiler::normal_green normal_green{asset_compiler::normal_green::unknown};
};

/// A compiled audio clip as it decodes.
struct audio_facts
{
    double seconds{};
    std::uint32_t sample_rate{};
    std::uint32_t channels{};
    /// The decoded sound's bytes: what the clip takes in memory while loaded.
    std::uint64_t decoded_bytes{};
};

/// A compiled mesh's counts.
struct mesh_facts
{
    std::uint32_t vertices{};
    std::uint32_t triangles{};
    std::uint32_t submeshes{};
    /// Generated LODs beside the full mesh.
    std::uint32_t lods{};
    /// Its morph targets, the vertices they move and the bytes their deltas take.
    std::uint32_t morph_targets{};
    std::uint32_t morphed_vertices{};
    std::uint64_t morph_bytes{};
    /// Submeshes made of many small separate pieces, as leaf cards are (mesh::find_card_submeshes): what Preserve
    /// Area changes.
    std::uint32_t card_submeshes{};
    /// The box the mesh is drawn in: where an impostor's frames are placed.
    math::bbox bounds{};
    /// How far its leaf cards' normals were bent toward its canopy (mesh::get_canopy_normals): what an impostor shows.
    float canopy_normals{};
    /// Its leaf cards' area (mesh::get_canopy_leaf_area): 0 for a mesh without cards, which no far canopy takes.
    float canopy_leaf_area{};
    /// Whether its compile found a trunk (mesh::get_trunk_bounds): what a Foliage Type with Trunk collision collides by.
    bool has_trunk{};
    /// The box of its full-detail level (mesh::get_detail_bounds): how tall a Foliage Type's plants stand.
    math::bbox detail_bounds{};
    /// Whether its compile found the points of its convex hull (mesh::get_hull_points): what a Foliage Type with Convex
    /// collision collides by.
    bool has_hull{};
    /// The textures its materials name that its compile did not find, as the model names them.
    std::vector<std::string> missing_textures;
};

/// A Render Texture's size, as its compiled file describes it.
struct render_texture_facts
{
    std::uint32_t width{};
    std::uint32_t height{};
};

/// A compiled Video Clip's description: what a decoder must take to play it.
struct video_facts
{
    video_codec codec{video_codec::h264};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t bit_depth{8};
    video_chroma chroma{video_chroma::yuv420};
};

/// A compiled destructible's pieces and what its cut found (destructible_report).
struct destructible_facts
{
    /// How its recipe lays the pieces out: which of the recipe's settings decide how many there are.
    fracture_pattern pattern{fracture_pattern::uniform};
    /// The pieces its compile cut.
    std::uint32_t pieces{};
    /// The model's edges with a face on one side only: its holes.
    std::uint32_t open_edges{};
    /// Cut outlines the compile could not close with a face.
    std::uint32_t open_cap_outlines{};
};

/// What the run read from an asset's compiled file.
struct asset_facts
{
    hpp::optional<texture_facts> texture;
    hpp::optional<render_texture_facts> render_texture;
    hpp::optional<audio_facts> audio;
    hpp::optional<mesh_facts> mesh;
    hpp::optional<video_facts> video;
    hpp::optional<destructible_facts> destructible;
};

/// A project asset as the asset database describes it.
struct asset_record
{
    /// "app:/data/textures/wall.png".
    std::string key;
    hpp::uuid uid{};
    /// The asset's file on disk.
    fs::path source_file;
    /// Its compiled files in the editor's cache; empty before its first compile.
    std::vector<fs::path> compiled_files;
    /// Bytes of its compiled files.
    std::uint64_t compiled_size{};
    /// A copy of its import settings; null for an asset type without any.
    std::shared_ptr<const asset_importer_meta> importer;
    /// Whether an import writes it as a by-product of another asset.
    bool is_generated{false};
    /// Filled by the run from the compiled file.
    asset_facts facts;
};

/// A settings profile with everything resolved.
struct profile_record
{
    std::string name;
    target_platform platform{target_platform::desktop};
    /// The key of the scene its game starts with; empty when none is chosen.
    std::string startup_scene;
    /// Its resolved settings as a document: the handles the content walk follows.
    std::string settings_document;
    /// The settings its builds run with: the project's, with the profile's overrides.
    settings resolved;
    /// The settings a new profile of its platform starts with, made from the project's settings now.
    settings start;
    deploy_settings deploy;
    /// What keeps it from deploying, as the Deploy window reports it.
    std::vector<std::string> deploy_problems;
    /// Filled by the run: what its deploy ships.
    deployment::content content;
    /// Filled by the run: its last finished deploy's report and the one before, when the cache keeps them.
    hpp::optional<deployment::deploy_report> last_deploy;
    hpp::optional<deployment::deploy_report> previous_deploy;
};

/// A rendering feature a profile's feature limits can turn off, as a component asks for it.
enum class limited_feature : std::uint8_t
{
    global_illumination,
    screen_space_reflections,
    screen_space_indirect_lighting,
    ambient_occlusion,
    bloom,
    decals,
    /// The decals a particle emitter's contacts leave: the Decals limit decides them too.
    collision_decals,
    post_process_materials,
    temporal_anti_aliasing,
    fxaa,
};

/// Whether `limits` let the feature work.
auto is_feature_allowed(const feature_limits& limits, limited_feature feature) -> bool;
/// The settings path of the limit that decides the feature ("graphics/limits/decals").
auto get_feature_setting_path(limited_feature feature) -> const char*;
/// What components of the feature do while the limit turns it off, and why, as the end of a sentence about them
/// ("draw nothing, because ... is off").
auto get_feature_off_effect(limited_feature feature, bool is_plural) -> std::string;

/// An asset reference that resolves to nothing.
struct missing_reference
{
    /// The document holding it.
    std::string document;
    /// The entity's uid in a scene or prefab; empty for a material, a controller, or a field outside entities.
    std::string entity_id;
    /// The entity's path, as names from its root.
    std::string entity;
    /// The kind of asset the field holds ("Texture", "Material").
    std::string asset_type;
    hpp::uuid uid{};
};

/// A problem of one entity of a document.
struct entity_problem
{
    std::string document;
    /// The entity's uid in the document.
    std::string entity_id;
    /// The entity's path, as names from its root.
    std::string entity;
    std::string message;
};

/// A terrain of one document whose layers read their textures twice where they are painted (Break Up Tiling, Far
/// Size).
struct terrain_layer_reads
{
    std::string document;
    /// The terrain entity's uid in the document.
    std::string entity_id;
    /// The terrain entity's path, as names from its root.
    std::string entity;
    /// The names of the layers that read twice, in the terrain's order.
    std::vector<std::string> layers;
};

/// A Line or a Trail of one document and the material it names, which does not draw what the component asks of it.
struct strip_material_problem
{
    std::string document;
    /// The entity's uid in the document.
    std::string entity_id;
    /// The entity's path, as names from its root.
    std::string entity;
    /// The component as the Inspector names it: "Line" or "Trail".
    std::string component;
    /// The key of the material.
    std::string material;
};

/// Entities of one document whose component asks for a feature that limits can turn off.
struct feature_use
{
    std::string document;
    /// The component's name as the inspector titles it.
    std::string component;
    limited_feature feature{limited_feature::decals};
    /// The entities' paths, in document order.
    std::vector<std::string> entities;
};

/// The particle emitters of one document that collide with physics colliders.
struct collider_emitter_use
{
    std::string document;
    /// The emitters' entity paths, in document order.
    std::vector<std::string> entities;
    /// The casts a second their particles need at the least.
    double casts_per_second{};
};

/// The particle emitters of one document whose particles collide with scene surfaces.
struct scene_surface_emitter_use
{
    std::string document;
    /// The emitters' entity paths, in document order.
    std::vector<std::string> entities;
};

/// What an emitter whose Collide With is Scene Surfaces also asks for. The game is told of no contact with a scene
/// surface, so none of it gets what it waits for.
struct scene_contact_needs
{
    /// Its particles are meshes, which the CPU places: they do not touch scene surfaces at all.
    bool draws_meshes{false};
    /// It has a sub-emitter that fires on Collision, and one that fires on Death.
    bool fires_on_collision{false};
    bool fires_on_death{false};
    bool sends_death_events{false};
    /// Its brightest particles light the scene (Light Count above 0).
    bool lights_scene{false};
};

/// What the audit says of such an emitter, as sentences; empty when it asks for none of those.
auto make_scene_contact_message(const scene_contact_needs& needs) -> std::string;

/// What the audit says of an emitter whose Ambient Light is Global Illumination and whose Material @p material
/// reads @p texture_count textures and, with @p reads_scene_color, the Scene Color; empty when the material leaves
/// the Global Illumination its place (@p max_textures textures at most and no Scene Color).
auto make_gi_ambient_message(const std::string& material, std::uint32_t texture_count, bool reads_scene_color, std::uint32_t max_textures)
    -> std::string;

/// An audio source of a scene or prefab and the clip it plays.
struct audio_source_use
{
    std::string document;
    std::string clip;
    bool is_spatial{false};
};

/// A perspective camera's clip range, as a scene or prefab stores it.
struct camera_depth_range
{
    std::string document;
    std::string entity_id;
    std::string entity_path;
    /// Metres.
    float near_clip{};
    float far_clip{};
};

/// A camera of a scene or prefab that renders beside the screen's main camera: into its Target, or over part of
/// another camera on the screen.
struct camera_use
{
    std::string document;
    std::string entity_id;
    std::string entity_path;
    /// Frames between its renders: 1 renders every frame, as every camera on the screen does; 0 only when a script
    /// asks.
    int render_every{1};
    /// Its Allowed Features, when its Limit Features is on.
    hpp::optional<feature_limits> limits;
    /// Whether it may render Global Illumination: its own component is on, or a post-process volume of its document
    /// holds one that is.
    bool global_illumination{};
    /// Whether it may render Screen Space Reflections, as for Global Illumination.
    bool screen_space_reflections{};
    /// Whether its Background is Transparent and its Target a Render Texture whose Image is Scene Light, which keeps
    /// no alpha.
    bool transparent_into_scene_light{};
};

/// The entity of a scene or prefab with the largest coordinate.
struct far_content
{
    std::string document;
    std::string entity_id;
    std::string entity_path;
    /// The entity's largest world coordinate, in meters from 0 (the one that sets its float precision).
    double coordinate{};
};

/// A document that cannot be read, and why.
struct document_problem
{
    std::string document;
    std::string message;
};

/// A Foliage Type: the mesh it draws and the settings that decide how far its plants are drawn.
struct foliage_type_use
{
    /// The Foliage Type's key.
    std::string type;
    /// The uid of the mesh it draws.
    hpp::uuid mesh{};
    /// The share of the screen's height below which its plants are not drawn.
    float cull_screen_size{0.01f};
    /// Metres past which its plants are not drawn; 0 for no limit.
    float max_distance{};
    /// The type as its compiled file holds it (a copy, not the editor's asset), for the rules that read its settings:
    /// whether its impostor shows what it draws (has_current_foliage_impostor). An atlas that is gone loads as an
    /// empty handle.
    std::shared_ptr<const foliage_type> definition;
};

/// A Foliage component that draws its plants farther than their types ask.
struct foliage_component_use
{
    std::string document;
    /// The entity's uid in the document.
    std::string entity_id;
    /// The entity's path, as names from its root.
    std::string entity;
    float distance_scale{1.0f};
};

/// A Foliage component of one document with Around Camera rules.
struct foliage_camera_rules_use
{
    std::string document;
    /// The entity's uid in the document.
    std::string entity_id;
    /// The entity's path, as names from its root.
    std::string entity;
    /// The most plants the rules grow around one camera at the project's foliage scales of 1: their densities over
    /// the disc of their reaches, each layer taken as covering all the ground, at the component's own scales.
    double plants{};
};

/// A Nav Mesh Volume with a saved build, and what that build holds.
struct nav_volume_use
{
    std::string document;
    /// The entity's uid in the document.
    std::string entity_id;
    /// The entity's path, as names from its root.
    std::string entity;
    std::size_t mesh_bytes{};
    std::size_t cache_bytes{};
    /// With Runtime Updates set to Geometry, the tiles whose colliders the game reads twice a second; 0 otherwise.
    std::size_t geometry_tiles{};
};

/// A texture something reads in the way the list that holds this says.
struct texture_use
{
    /// What reads it, as the start of a sentence ("The material app:/data/Bark.mat").
    std::string reader;
    hpp::uuid texture{};
};

/// What loading the project's scenes, prefabs, materials and controllers found. Taken on the main thread.
struct document_scan
{
    /// Whether the scan ran; the scene rules report nothing without it.
    bool ran{false};
    std::size_t documents{};
    std::vector<missing_reference> missing;
    std::vector<entity_problem> joints;
    /// The bodies nothing can collide with, with why (find_body_shape_problem).
    std::vector<entity_problem> bodies_without_shape;
    /// The Video Players whose Audio Source entity plays no sound, with why.
    std::vector<entity_problem> silent_video_audio;
    std::vector<feature_use> features;
    std::vector<audio_source_use> audio_sources;
    std::vector<camera_depth_range> cameras;
    /// The cameras with a Target.
    std::vector<camera_use> target_cameras;
    /// The cameras without a Target that draw over part of another camera.
    std::vector<camera_use> overlay_cameras;
    /// Each scene's and prefab's entity with the largest coordinate.
    std::vector<far_content> far_entities;
    std::vector<document_problem> unreadable;
    /// Each invalid controller's key and its problems.
    std::vector<std::pair<std::string, std::vector<std::string>>> controllers;
    /// Each Foliage Type, the mesh it draws and how far it draws its plants.
    std::vector<foliage_type_use> foliage_types;
    /// The Foliage components whose Distance Scale is above 1.
    std::vector<foliage_component_use> foliage_components;
    /// The Foliage components' placement rules that place nothing, with why.
    std::vector<entity_problem> foliage_rules;
    /// The Foliage components whose generated plants are not what their Generated rules grow now.
    std::vector<entity_problem> foliage_generated;
    /// The Foliage components with Around Camera rules, and the most plants those grow around one camera.
    std::vector<foliage_camera_rules_use> foliage_camera_rules;
    /// The scenes with more than one active Wind component: each but the first, with why.
    std::vector<entity_problem> winds;
    /// The Nav Mesh Volumes whose saved build is not what their scene builds now, or that were never built.
    std::vector<entity_problem> nav_stale;
    /// The Nav Mesh Volumes that cover tiles another volume of their scene covers, for an agent type both build for.
    std::vector<entity_problem> nav_overlaps;
    /// Per scene and agent type, the first Nav Agent that walks an agent type no volume of its scene builds, with how
    /// many do.
    std::vector<entity_problem> nav_agents_without_mesh;
    /// The Nav Mesh Volumes whose saved build is in the compiled cache, and its size.
    std::vector<nav_volume_use> nav_volumes;
    /// Each masked material's textures that decide which of its texels are solid.
    std::vector<texture_use> coverage_textures;
    /// The textures materials and their instances show as a color (find_material_graph_color_textures), and the Albedo of
    /// terrain layers.
    std::vector<texture_use> color_textures;
    /// The keys of the materials whose surface reads the lit scene behind it (Refraction, or Scene Texture's Scene
    /// Color), in document order.
    std::vector<std::string> scene_color_materials;
    /// The particle emitters whose sprites, trails and ribbons cannot draw their Material; each message is the
    /// material's key.
    std::vector<entity_problem> emitter_materials;
    /// The particle emitters that collide while they simulate in Local space, where nothing collides.
    std::vector<entity_problem> local_space_collisions;
    /// The enabled Terrain Hole modifiers, which Bullet's height fields cannot cut.
    std::vector<entity_problem> terrain_holes;
    /// The terrains whose layers read their textures twice.
    std::vector<terrain_layer_reads> terrain_layer_reads;
    /// Each scene's and prefab's particle emitters that collide with physics colliders.
    std::vector<collider_emitter_use> collider_emitters;
    /// Each scene's and prefab's particle emitters whose particles collide with scene surfaces.
    std::vector<scene_surface_emitter_use> scene_surface_emitters;
    /// The emitters whose Collide With is Scene Surfaces and that ask for what such a contact does not give; each
    /// message is the issue's (make_scene_contact_message).
    std::vector<entity_problem> unreported_scene_contacts;
    /// The emitters whose Ambient Light is Global Illumination and whose material cannot take it; each message is the
    /// issue's (make_gi_ambient_message).
    std::vector<entity_problem> gi_ambient_misfits;
    /// The lines and trails that set a colour their material has no Vertex Color read to show.
    std::vector<strip_material_problem> unshown_colors;
    /// The lines and trails whose material is no Surface material: they draw the engine's strip material.
    std::vector<strip_material_problem> unsuited_strip_materials;
};

/// A compiler message of the project's scripts.
struct script_message
{
    std::string file;
    std::uint32_t line{};
    std::string message;
    bool is_error{false};
};

/// Where the code analysis finds what it needs.
struct code_tool_paths
{
    /// The dotnet host the script compiler runs on.
    std::string dotnet;
    /// The analysis tool's assembly.
    fs::path tool;
    /// The project's compiled script library, with its .pdb beside it.
    fs::path assembly;
    /// Folders holding the assemblies it references: the engine's script library, the framework's reference set.
    std::vector<fs::path> reference_folders;
    /// The project's folder, to name script files by key.
    fs::path project_root;
};

/// One thing the code analysis found.
struct code_finding
{
    std::string rule;
    /// The script's key ("app:/data/scripts/player.cs"), or its path when it is outside the project.
    std::string file;
    std::uint32_t line{};
    /// "Player.OnUpdate".
    std::string method;
    /// What it calls or allocates ("Scene.FindEntityByName", "Int32[]").
    std::string target;
    /// More of the finding, when the rule has more: what an engine call allocates ("a new string"), the call a
    /// params array is passed to ("String.Format"), "by key" for an instantiation from an asset key.
    std::string detail;
    /// From the update method to `method`, each a "Type.Method".
    std::vector<std::string> path;
};

/// An update method the analysis starts from.
struct code_entry_point
{
    std::string method;
    std::string file;
    std::uint32_t line{};
    /// How many methods of the project's code it reaches.
    std::size_t reachable{};
};

/// What the code analysis found.
struct code_analysis
{
    bool ran{false};
    /// Why it did not run or failed, in a sentence.
    std::string error;
    std::size_t methods{};
    std::vector<code_finding> findings;
    std::vector<code_entry_point> entry_points;
};

/// Everything a run reads.
struct input
{
    fs::path project_root;
    std::string project_name;
    std::string engine_version;
    /// The project's settings, without a profile.
    settings project_settings;
    /// The asset databases the content walk reads.
    deployment::content_source source;
    /// The project's assets.
    std::vector<asset_record> assets;
    /// What the editor compiles the project's textures for: the compiled files' sizes and formats follow it.
    asset_compiler::texture_target editor_texture_target;
    std::vector<profile_record> profiles;
    /// The profile the editor deploys (the Deploy window's choice).
    std::string deploy_profile;
    /// Whether the project's scripts compiled, and the compiler's messages.
    bool scripts_compiled{true};
    std::vector<script_message> script_messages;
    document_scan scan;
    /// Empty `tool` skips the code analysis, with a note.
    code_tool_paths code_tool;
    /// Filled by the run.
    std::vector<deployment::content_reference> references;
    code_analysis code;
};

} // namespace unravel::audit
