#pragma once

#include "audit_types.h"

#include <string>
#include <vector>

/// Every rule the audit checks, in one place: ids, titles, texts and thresholds.
namespace unravel::audit
{

/// Rule ids, as reports, configs and tools name them.
namespace rules
{
constexpr const char* MISSING_ASSET = "reference.missing_asset";
constexpr const char* UNREADABLE_DOCUMENT = "document.unreadable";
constexpr const char* INVALID_CONTROLLER = "animation.controller_invalid";
constexpr const char* CLIP_OVERRIDE_UNUSED = "animation.clip_override_unused";
constexpr const char* JOINT_PROBLEM = "physics.joint_problem";
constexpr const char* BODY_WITHOUT_SHAPE = "physics.body_without_shape";
constexpr const char* FEATURE_OFF = "scene.feature_off";
constexpr const char* SCENE_COLOR_OFF = "material.scene_color_off";
constexpr const char* EMITTER_MATERIAL = "particles.material_not_for_particles";
constexpr const char* LOCAL_SPACE_COLLISION = "particles.collision_in_local_space";
constexpr const char* TERRAIN_LAYER_READS = "terrain.layers_read_twice";
constexpr const char* COLLISION_CASTS = "particles.collision_casts_over_limit";
constexpr const char* SCENE_CONTACT_UNREPORTED = "particles.scene_contact_not_reported";
constexpr const char* SCENE_COLLISION_OFF = "particles.scene_collision_off";
constexpr const char* GI_AMBIENT_NOT_TAKEN = "particles.gi_ambient_not_taken";
constexpr const char* COLOR_NOT_SHOWN = "rendering.color_not_shown";
constexpr const char* STRIP_MATERIAL = "rendering.strip_material_not_surface";
constexpr const char* STEREO_SPATIAL = "audio.stereo_spatial";
constexpr const char* CAMERA_DEPTH_RANGE = "scene.camera_depth_range";
constexpr const char* CAMERA_TARGET_EVERY_FRAME = "scene.camera_target_every_frame";
constexpr const char* CAMERA_OVERLAY_EVERY_FRAME = "scene.camera_overlay_every_frame";
constexpr const char* CAMERA_TRANSPARENT_SCENE_LIGHT = "scene.camera_transparent_scene_light";
constexpr const char* SHADOW_LIGHTS_WITHOUT_DISTANCE = "scene.shadow_lights_without_distance";
constexpr const char* FAR_FROM_ORIGIN = "scene.far_from_origin";
constexpr const char* DEPLOY_PROBLEM = "deploy.problem";
constexpr const char* MISSING_SCENE = "content.missing_scene";
constexpr const char* EXCLUDED_BUT_USED = "content.excluded_but_used";
constexpr const char* ORPHAN_RULE = "content.orphan_rule";
constexpr const char* NAMED_FOLDER = "content.named_folder";
constexpr const char* BUILD_GREW = "deploy.build_grew";
constexpr const char* COMPILE_ERROR = "script.compile_error";
constexpr const char* COMPILE_WARNING = "script.compile_warning";
constexpr const char* NATIVE_LIBRARY_MISSING = "script.native_library_missing";
constexpr const char* TEXTURE_UNCOMPRESSED = "texture.uncompressed";
constexpr const char* TEXTURE_OVERSIZED = "texture.oversized";
constexpr const char* RENDER_TEXTURE_OVERSIZED = "texture.render_texture_oversized";
constexpr const char* TEXTURE_NO_MIPS = "texture.no_mips";
constexpr const char* NORMAL_MAP_GREEN_DOWN = "texture.normal_green_down";
constexpr const char* AUDIO_LARGE_DECODED = "audio.large_decoded";
constexpr const char* AUDIO_UNCOMPRESSED = "audio.uncompressed";
constexpr const char* VIDEO_NO_DECODER = "video.no_decoder";
constexpr const char* VIDEO_LIMITED_DECODE = "video.limited_decode";
constexpr const char* VIDEO_LARGE_PICTURE = "video.large_picture";
constexpr const char* VIDEO_LARGE_FILE = "video.large_file";
constexpr const char* VIDEO_SILENT_AUDIO_SOURCE = "video.audio_source_silent";
constexpr const char* MESH_NO_LODS = "mesh.no_lods";
constexpr const char* MESH_HEAVY_MORPHS = "mesh.heavy_morphs";
constexpr const char* MESH_MISSING_TEXTURE = "mesh.missing_texture";
constexpr const char* MESH_FOLIAGE_AREA = "mesh.foliage_preserve_area";
constexpr const char* DESTRUCTIBLE_MANY_PIECES = "destructible.many_pieces";
constexpr const char* DESTRUCTIBLE_OPEN_MESH = "destructible.open_mesh";
constexpr const char* FOLIAGE_DISTANCE_SCALE = "foliage.distance_scale";
constexpr const char* FOLIAGE_CULL_SIZE = "foliage.small_cull_size";
constexpr const char* FOLIAGE_IMPOSTOR_STALE = "foliage.impostor_not_baked";
constexpr const char* FOLIAGE_NO_FAR_IMPOSTOR = "foliage.impostor_no_far_form";
constexpr const char* FOLIAGE_FAR_CANOPY_NO_COLOUR = "foliage.far_canopy_no_colour";
constexpr const char* FOLIAGE_COLLISION_NO_SHAPE = "foliage.collision_no_shape";
constexpr const char* FOLIAGE_RULE_PLACES_NOTHING = "foliage.rule_places_nothing";
constexpr const char* FOLIAGE_GENERATED_STALE = "foliage.generated_out_of_date";
constexpr const char* FOLIAGE_CAMERA_RULES_COST = "foliage.camera_rules_cost";
constexpr const char* FOLIAGE_THINNING_EDGE = "foliage.thinning_edge";
constexpr const char* WIND_MORE_THAN_ONE = "wind.more_than_one";
constexpr const char* NAV_STALE = "navigation.stale";
constexpr const char* NAV_VOLUME_OVERLAP = "navigation.volume_overlap";
constexpr const char* NAV_MEMORY = "navigation.memory";
constexpr const char* NAV_AGENT_WITHOUT_MESH = "navigation.agent_without_mesh";
constexpr const char* NAV_RUNTIME_GEOMETRY = "navigation.runtime_geometry";
constexpr const char* TEXTURE_ALPHA_COVERAGE = "texture.alpha_coverage";
constexpr const char* TEXTURE_COLOR_READ_AS_DATA = "texture.color_read_as_data";
constexpr const char* DUPLICATE_FILES = "asset.duplicate_files";
constexpr const char* COSTLIER_THAN_START = "settings.costlier_than_start";
constexpr const char* TEXTURE_DEFAULT_UNCOMPRESSED = "settings.texture_default_uncompressed";
constexpr const char* AUDIO_DEFAULT_UNCOMPRESSED = "settings.audio_default_uncompressed";
constexpr const char* SMALL_MESHES_FROM_CLUSTERS = "settings.small_meshes_from_clusters";
constexpr const char* PHYSICS_RATE = "settings.physics_rate";
constexpr const char* PHYSICS_SLOW_MOTION = "settings.physics_slow_motion";
constexpr const char* AUDIO_VOICES = "settings.audio_voices";
constexpr const char* WEB_PHONES_RUN_PROFILE = "settings.web_phones_run_profile";
constexpr const char* CODE_FIND_ENTITY = "code.find_entity";
constexpr const char* CODE_CAST_ALL = "code.cast_all";
constexpr const char* CODE_LINQ = "code.linq";
constexpr const char* CODE_CLOSURE = "code.closure";
constexpr const char* CODE_BOXING = "code.boxing";
constexpr const char* CODE_STRING = "code.string";
constexpr const char* CODE_ARRAY = "code.array";
constexpr const char* CODE_OBJECT = "code.object";
constexpr const char* CODE_REFLECTION = "code.reflection";
constexpr const char* CODE_LOG = "code.log";
constexpr const char* CODE_EMPTY_UPDATE = "code.empty_update";
constexpr const char* CODE_ALLOCATING_CALL = "code.allocating_call";
constexpr const char* CODE_INSTANTIATE = "code.instantiate";
constexpr const char* CODE_ASSET_LOOKUP = "code.asset_lookup";
constexpr const char* CODE_INTERFACE_ENUMERATION = "code.interface_enumeration";
constexpr const char* CODE_LOCAL_TIME = "code.local_time";
constexpr const char* CODE_GC_COLLECT = "code.gc_collect";
constexpr const char* CODE_BLOCKING_WAIT = "code.blocking_wait";
constexpr const char* CODE_FILE_ACCESS = "code.file_access";
} // namespace rules

/// Threshold names.
namespace thresholds
{
constexpr const char* MIN_BYTES = "min_bytes";
constexpr const char* MAX_SIDE = "max_side";
constexpr const char* MAX_DECODED_BYTES = "max_decoded_bytes";
constexpr const char* TRIANGLES = "triangles";
constexpr const char* MORPH_BYTES = "morph_bytes";
constexpr const char* MORPHED_VERTICES = "morphed_vertices";
constexpr const char* MAX_PIECES = "max_pieces";
constexpr const char* MIN_FILE_BYTES = "min_file_bytes";
constexpr const char* MAX_FILE_BYTES = "max_file_bytes";
constexpr const char* MAX_RATE = "max_rate";
constexpr const char* FRAME_RATE = "frame_rate";
constexpr const char* MAX_VOICES = "max_voices";
constexpr const char* MIN_GROWTH_BYTES = "min_growth_bytes";
constexpr const char* MAX_FAR_TO_NEAR = "max_far_to_near";
constexpr const char* MAX_COORDINATE = "max_coordinate";
constexpr const char* MAX_DISTANCE_SCALE = "max_distance_scale";
constexpr const char* MIN_CULL_SIZE = "min_cull_size";
constexpr const char* MAX_CAMERA_PLANTS = "max_camera_plants";
constexpr const char* MAX_SHADOW_LIGHTS = "max_shadow_lights";
constexpr const char* MAX_NAV_MEMORY = "max_navigation_memory";
constexpr const char* MAX_NAV_GEOMETRY_TILES = "max_navigation_geometry_tiles";
} // namespace thresholds

/// Fix ids: what the editor can change to resolve an issue.
namespace fixes
{
/// Sets the texture's compression on the issue's platforms to Normal.
constexpr const char* COMPRESS_TEXTURE = "texture.compress";
/// Sets the texture's largest size on the issue's platforms to the rule's threshold.
constexpr const char* LIMIT_TEXTURE_SIZE = "texture.limit_size";
constexpr const char* GENERATE_MIPS = "texture.generate_mips";
/// Sets the normal map's Normal Y to Down, so it compiles turned over.
constexpr const char* SET_NORMAL_Y_DOWN = "texture.normal_y_down";
/// Sets the normal map's Normal Y to Up, so it compiles as it is.
constexpr const char* SET_NORMAL_Y_UP = "texture.normal_y_up";
/// Sets the clip's compression on the issue's platforms to Normal.
constexpr const char* COMPRESS_AUDIO = "audio.compress";
constexpr const char* FORCE_MONO = "audio.force_mono";
constexpr const char* GENERATE_LODS = "mesh.generate_lods";
/// Turns on Generate LODs and Preserve Area in the mesh's import settings.
constexpr const char* USE_PRESERVE_AREA = "mesh.use_preserve_area";
/// Turns on Keep Alpha Coverage in the texture's import settings.
constexpr const char* KEEP_ALPHA_COVERAGE = "texture.keep_alpha_coverage";
/// Sets the texture's Color Space to sRGB.
constexpr const char* SET_COLOR_SPACE_SRGB = "texture.color_space_srgb";
/// Queues the Foliage Type for an impostor bake.
constexpr const char* BAKE_IMPOSTOR = "foliage.bake_impostor";
/// Sets the setting in the issue's profile to the platform's starting value.
constexpr const char* USE_PLATFORM_START = "settings.use_platform_start";
/// Removes the content rule from the issue's profile.
constexpr const char* REMOVE_CONTENT_RULE = "content.remove_rule";
} // namespace fixes

/// Every rule, in the order the editor lists them.
auto get_rules() -> const std::vector<rule>&;

/// The rule with this id, or null.
auto find_rule(const std::string& id) -> const rule*;

/// What a fix does, in a short imperative phrase for a button ("Compress the texture"); empty for an unknown id.
auto get_fix_label(const std::string& fix_id) -> const char*;

} // namespace unravel::audit
