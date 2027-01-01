/*
 * Validation suite for settings profiles: a named target (a platform, what it overrides of the project
 * settings and of the shared deploy settings) and the texture variants its deploys ship.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "settings profiles"
 *
 * This pins:
 *   - document paths: within / related, adding and removing paths, leaf paths, changed paths;
 *   - sparse overrides: only the overridden properties are stated, they apply over any base and the
 *     rest follows the base, reverting removes them, a document's unknown paths and the settings every
 *     profile shares (layers, input, the deploy location) are left out;
 *   - profile files: a new Android or Web profile's starting values (feature limits included), save / load
 *     round trip, rename, delete;
 *   - a project from before profiles: Desktop and Android made from its deploy.cfg, its releases and its
 *     patch release moved to Desktop, its deploy.cfg kept; the next load reads the profiles; an old
 *     deploy.cfg arriving beside profiles is reported and backed up, never overwriting an earlier backup;
 *   - a profile file that does not read: reported, overriding nothing, never written back, its overrides
 *     locked until it is mended; a file not edited stored again byte for byte, unknown entries included;
 *   - releases from before profiles adopted by Desktop whenever they turn up, with the release patched;
 *   - project profiles: a new project's Desktop, Android and Web with their starting values, deploying Desktop;
 *     create (copies too), names refused in any letter case, rename moving releases and
 *     the texture cache, the last profile kept, overrides of shared settings (the Game view resolutions
 *     included) refused with their dotted paths, an edit merged over overrides changed meanwhile, a revert
 *     of nothing writing nothing, caches of profiles that no longer exist deleted;
 *   - ASTC blocks: the block each quality takes keeps a texture's size, capped and non-square sizes included;
 *   - texture parameters: a platform's own quality, defaults, fallbacks, one family for uncompressed textures;
 *   - sRGB textures: a texture tagged sRGB never compiles to a format without an sRGB view (one and two
 *     channel formats), for any format family and uncompressed;
 *   - Keep Alpha Coverage: a texture of scattered alpha-tested needles keeps their share of passing texels in its
 *     lower mips, where plain mips average them away;
 *   - the engine's texture plan: the profile's formats with the defaults every project shares;
 *   - texture variants, compiled with texturec: ASTC, ETC2 and BC formats (blocks that keep a texture's size; a normal map
 *     takes two channels: BC5, EAC RG11, or ASTC with X in red and Y in alpha),
 *     a variant reused while current, compiled again in place when a setting changes (never a second
 *     file), stray and unneeded files swept, a texture the profile compiles as the editor does shipping the
 *     editor's file once it is current and a variant until then, left-out textures kept;
 *   - cooked shaders, compiled with shaderc: a web profile's WGSL with its manifest, reused while current,
 *     stray files swept and left-out shaders' files kept;
 *   - audio variants: a profile's audio default and a clip's own compression for its platform (another
 *     platform's not), a variant reused while current, compiled again in place, stray and unneeded files swept,
 *     left-out clips kept, a clip the profile compiles as the editor does shipping the editor's file once it is
 *     current; an OGG clip shipping the editor's file at any default, a WAV libvorbis refuses keeping its bytes,
 *     a clip that does not compile stopping the deploy, the parameters the watcher compares with recorded.
 * Everything lives in a temp folder and the tests' app protocol.
 */

#include "../tests.h"

#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/asset_manifest.h>
#include <asset_compiler/audio_compression.h>
#include <asset_compiler/mesh_defaults.h>
#include <asset_compiler/texture_target.h>
#include <asset_compiler/vorbis_encoder.h>
#include <audit/audit_catalog.h>
#include <audit/audit_config.h>
#include <audit/audit_rules.h>
#include <deploy/audio_variants.h>
#include <deploy/destructible_variants.h>
#include <deploy/foliage_variants.h>
#include <deploy/profile.h>
#include <deploy/profile_cache.h>
#include <deploy/project_profiles.h>
#include <deploy/releases.h>
#include <deploy/shader_cook.h>
#include <deploy/texture_variants.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/audio/audio_clip.h>
#include <engine/foliage/foliage_store.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <engine/meta/audio/audio_clip.hpp>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <engine/rendering/mesh.h>
#include <filesystem/filesystem.h>
#include <graphics/format.h>
#include <graphics/utils/bgfx_utils.h>
#include <serialization/document_paths.h>
#include <serialization/sparse_document.h>

#include <bimg/bimg.h>
#include <bimg/decode.h>
#include <bx/allocator.h>
#include <bx/file.h>
#include <bx/hash.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace unravel::test;

namespace
{
namespace audit = unravel::audit;
namespace deployment = unravel::deployment;
using unravel::deploy_settings;
using unravel::settings;
using unravel::settings_profile;
using unravel::target_platform;
using unravel::texture_importer_meta;
using unravel::audio_importer_meta;
namespace ac = unravel::asset_compiler;

/// The folder under the tests' app protocol the texture sources are written to.
constexpr const char* TEXTURE_FOLDER = "data/profile_tests";
/// The test clips: a second of a tone, mono 16-bit.
constexpr std::uint32_t CLIP_SAMPLE_RATE = 22050;
constexpr std::uint32_t CLIP_FRAMES = 22050;
constexpr double CLIP_TONE_HZ = 440.0;
constexpr double CLIP_AMPLITUDE = 16000.0;
constexpr double CLIP_TWO_PI = 6.283185307179586;
/// Above the 200 kHz libvorbis encodes: a WAV at this rate keeps its own bytes.
constexpr std::uint32_t UNENCODABLE_SAMPLE_RATE = 384000;
/// libvorbis' quality for the OGG source the tests write.
constexpr float OGG_SOURCE_QUALITY = 0.4f;
/// The low quality max size the wall texture is capped to in the variants test.
constexpr std::uint32_t LOW_QUALITY_SIDE = 64;
/// A side ASTC 6x6 blocks divide.
constexpr std::uint32_t WALL_SIDE = 96;
/// The grayscale texture the sRGB tests compile.
constexpr std::uint32_t SRGB_TEXTURE_SIDE = 64;
/// A power of two, which ASTC 6x6 blocks do not divide.
constexpr std::uint32_t FLOOR_SIDE = 64;

auto get_temp_folder() -> fs::path
{
    return temp_path("unravel-tests-settings-profiles");
}

void write_text(const fs::path& file, const std::string& text)
{
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
}

auto read_text(const fs::path& file) -> std::string
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

auto is_present(const fs::path& path) -> bool
{
    fs::error_code ec;
    return fs::exists(path, ec);
}

auto count_files(const fs::path& folder) -> std::size_t
{
    std::size_t count = 0;
    fs::error_code ec;
    for(fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    {
        count += it->is_regular_file(ec) ? 1 : 0;
    }
    return count;
}

auto leaf_paths(const std::string& document) -> serialization::path_set
{
    serialization::path_set paths;
    serialization::get_leaf_paths(document, unravel::SETTINGS_DOCUMENT_ROOT, paths);
    return paths;
}

/// What a profile's settings override after `edit` changed the settings it resolves to.
template<typename Edit>
void edit_profile_settings(settings_profile& profile, const settings& base, Edit edit)
{
    auto resolved = deployment::resolve_settings(base, profile);
    const auto before = serialization::save_to_document(resolved, unravel::SETTINGS_DOCUMENT_ROOT);
    edit(resolved);
    serialization::path_set changed;
    serialization::get_changed_paths(before, serialization::save_to_document(resolved, unravel::SETTINGS_DOCUMENT_ROOT), unravel::SETTINGS_DOCUMENT_ROOT, changed);
    profile.settings.set_values(resolved, changed);
}

//-----------------------------------------------------------------------------
// document paths
//-----------------------------------------------------------------------------

void test_document_paths()
{
    std::printf("test_document_paths\n");
    check(serialization::is_path_within("a/b", "a") && serialization::is_path_within("a[0]", "a") &&
              serialization::is_path_within("a", "a") && !serialization::is_path_within("ab", "a") &&
              !serialization::is_path_within("a", "a/b"),
          "a path lies in its ancestors only, by whole names");
    serialization::path_set paths{"a/b", "c"};
    check(serialization::is_path_related("a", paths) && serialization::is_path_related("a/b/c", paths) &&
              !serialization::is_path_related("a/x", paths),
          "a path relates to the paths it holds or lies in");
    serialization::add_path(paths, "a");
    check(paths == serialization::path_set{"a", "c"}, "adding a path drops the ones it holds");
    serialization::add_path(paths, "a/z");
    check(paths == serialization::path_set{"a", "c"}, "a path inside a listed one adds nothing");
    serialization::remove_path(paths, "a/z");
    check(paths == serialization::path_set{"c"}, "removing a path inside one removes the one holding it");

    const std::string document = R"({"settings":{"a":{"b":1,"c":{"d":"x"}},"e":[1,2],"f":{}}})";
    check(leaf_paths(document) == serialization::path_set{"a/b", "a/c/d", "e", "f"},
          "leaf paths walk objects and stop at arrays, values and empty objects");
    serialization::path_set invalid;
    check(!serialization::get_leaf_paths("not json", "settings", invalid) && invalid.empty(), "a broken document has no paths");
    check(!serialization::get_leaf_paths(document, "other", invalid), "nor a document without the root");

    serialization::path_set changed;
    check(serialization::get_changed_paths(document, R"({"settings":{"a":{"b":2,"c":{"d":"x"}},"e":[1,3],"g":true}})", "settings", changed),
          "two documents compare");
    check(changed == serialization::path_set{"a/b", "e", "f", "g"},
          "changed values, arrays as a whole, and paths only one document has");
}

//-----------------------------------------------------------------------------
// sparse overrides
//-----------------------------------------------------------------------------

void test_sparse_overrides()
{
    std::printf("test_sparse_overrides\n");
    settings base;
    settings_profile profile;
    profile.name = "Phone";
    edit_profile_settings(profile,
                          base,
                          [](settings& s)
                          {
                              s.graphics.particles.spawn_scale = 0.5f;
                          });
    check(profile.settings.get_paths() == serialization::path_set{"graphics/particles/spawn_scale"},
          "only the edited property is overridden");
    check(leaf_paths(profile.settings.get_document()) == profile.settings.get_paths(), "and only it is stated");

    settings other_base;
    other_base.graphics.particles.spawn_scale = 0.9f;
    other_base.graphics.particles.sorting = false;
    other_base.physics.max_fixed_steps = 3;
    const auto resolved = deployment::resolve_settings(other_base, profile);
    check(resolved.graphics.particles.spawn_scale == 0.5f, "the override applies over any base");
    check(!resolved.graphics.particles.sorting && resolved.physics.max_fixed_steps == 3,
          "and the rest follows the base");
    check(resolved.build.profile == "Phone" && resolved.build.platform == target_platform::desktop, "the build names the profile");

    {
        settings_profile store;
        store.name = "Store";
        edit_profile_settings(store,
                              base,
                              [](settings& s)
                              {
                                  s.standalone.run_in_background = true;
                              });
        check(store.settings.get_paths() == serialization::path_set{"standalone/run_in_background"},
              "running in the background is a per-profile setting");
        check(!base.standalone.run_in_background && deployment::resolve_settings(base, store).standalone.run_in_background,
              "a minimized game is capped unless its profile runs it in the background");
    }

    edit_profile_settings(profile,
                          base,
                          [](settings& s)
                          {
                              s.standalone.startup_scene = {};
                              s.splash.logos.push_back({});
                          });
    check(profile.settings.is_overridden("graphics/particles/spawn_scale") && profile.settings.is_related("splash") &&
              profile.settings.is_overridden("splash/logos[0]"),
          "a list is overridden whole, with what was overridden before");
    check(deployment::resolve_settings(base, profile).splash.logos.size() == 1, "an overridden list replaces the base's");
    profile.settings.revert(deployment::resolve_settings(base, profile), "splash/logos[0]/duration_sec");
    check(!profile.settings.is_related("splash") && profile.settings.is_overridden("graphics/particles/spawn_scale"),
          "reverting inside a list reverts the list and nothing else");
    profile.settings.revert(deployment::resolve_settings(base, profile), "graphics");
    check(!profile.settings.is_related("graphics"), "reverting a group reverts what lies in it");

    {
        unravel::profile_overrides read;
        const std::string stated =
            R"({"settings":{"graphics":{"particles":{"sorting":false},"no_such":1},)"
            R"("layer":{"layers":{"value3":"X"}},"physics":{"backend":1,"max_fixed_steps":4}}})";
        const auto dropped = read.read(stated, base, &deployment::is_overridable_settings_path);
        check(read.get_paths() == serialization::path_set{"graphics/particles/sorting", "physics/max_fixed_steps"},
              "a document's known, per-profile paths are kept");
        check(dropped.size() == 3, "unknown paths and shared settings are left out and reported");
        settings applied;
        read.apply(applied);
        check(!applied.graphics.particles.sorting && applied.physics.max_fixed_steps == 4 &&
                  applied.layer.layers[3] == base.layer.layers[3],
              "only the kept overrides reach the settings");
        check(leaf_paths(read.get_document()) == read.get_paths(), "and the document is written again without the rest");
        check(!read.is_unreadable(), "a document that parses is readable");
        check(read.get_document_to_store() == stated, "an overrides document not edited is stored as it was read");
        check(read.read("{ broken", base, &deployment::is_overridable_settings_path).empty() && read.is_empty() &&
                  read.is_unreadable(),
              "a broken document overrides nothing and is marked unreadable");
    }
    check(deployment::is_overridable_settings_path("assets/audio/default_compression") &&
              deployment::is_overridable_settings_path("assets/texture/default_compression"),
          "the audio and texture defaults are per profile: a profile's deploys cook their own variants");
    check(!deployment::is_overridable_settings_path("assets/mesh/default_min_cluster_triangles"),
          "every profile shares the model defaults: deploys ship the models the editor compiled");

    {
        settings before;
        settings current = before;
        current.physics.max_fixed_steps = 9;
        settings edited = before;
        edited.graphics.particles.spawn_scale = 0.25f;
        const auto changed = serialization::apply_edit(before, edited, unravel::SETTINGS_DOCUMENT_ROOT, current);
        check(changed == serialization::path_set{"graphics/particles/spawn_scale"} && current.graphics.particles.spawn_scale == 0.25f &&
                  current.physics.max_fixed_steps == 9,
              "an edit carried over keeps what changed meanwhile");
    }

    deploy_settings deploy_base;
    unravel::profile_overrides deploy_overrides;
    const auto deploy_dropped = deploy_overrides.read(R"({"settings":{"deploy_location":"x","deploy_run_arguments":"--novsync"}})",
                                                      deploy_base,
                                                      &deployment::is_overridable_deploy_path);
    check(deploy_dropped == std::vector<std::string>{"deploy_location"} &&
              deploy_overrides.get_paths() == serialization::path_set{"deploy_run_arguments"},
          "a profile cannot move the deploy location");
}

//-----------------------------------------------------------------------------
// profile files
//-----------------------------------------------------------------------------

void test_profile_files(const fs::path& root)
{
    std::printf("test_profile_files\n");
    settings base;
    deploy_settings deploy_base;
    auto android = deployment::make_profile("Android", target_platform::android, base);
    check(android.settings.is_overridden("assets/texture/default_max_size") &&
              android.settings.is_overridden("global_illumination/surface_cache_atlas_size"),
          "a new Android profile starts with smaller textures and a smaller surface cache");
    check(android.settings.is_overridden("graphics/limits/global_illumination") &&
              android.settings.is_overridden("graphics/limits/max_anti_aliasing") &&
              android.settings.is_overridden("graphics/limits/volumetric_fog") &&
              android.settings.is_overridden("graphics/limits/subsurface") &&
              android.settings.is_overridden("graphics/limits/volumetric_clouds") &&
              android.settings.is_overridden("graphics/limits/detailed_indirect_lighting") &&
              android.settings.is_overridden("graphics/limits/full_precision_light_targets") &&
              android.settings.is_overridden("graphics/limits/max_bloom_mips") &&
              android.settings.is_overridden("graphics/limits/per_frame_exposure_metering") &&
              !android.settings.is_overridden("graphics/limits/max_shadow_cascades") &&
              !android.settings.is_overridden("graphics/render_scale"),
          "and with the effects a phone cannot afford limited, at the project's render scale");
    check(android.settings.is_overridden("graphics/material_quality") &&
              deployment::resolve_settings(base, android).graphics.material_quality == unravel::material_graph_quality::low,
          "and with the materials' Low quality");
    check(android.settings.is_overridden("graphics/reflection_probe_faces_per_frame") &&
              deployment::resolve_settings(base, android).graphics.reflection_probe_faces_per_frame <
                  base.graphics.reflection_probe_faces_per_frame,
          "and with fewer reflection probe faces a frame");
    check(deployment::make_profile("Desktop", target_platform::desktop, base).settings.is_empty(), "a new Desktop profile overrides nothing");
    check(base.graphics.material_quality == unravel::material_graph_quality::high, "so Desktop draws the materials' High quality");
    const auto web = deployment::make_profile("Web", target_platform::web, base);
    check(web.settings.is_overridden("graphics/limits/global_illumination") &&
              web.settings.is_overridden("graphics/material_quality") &&
              !web.settings.is_overridden("graphics/limits/ambient_occlusion") &&
              !web.settings.is_overridden("assets/texture/default_max_size"),
          "a new Web profile starts with global illumination off, which WebGPU cannot run, and the materials' Low "
          "quality, which browsers on phones run too, and nothing else");
    android.android.application_id = "com.test.game";
    android.android.texture_compression = unravel::deploy_texture_compression::etc2;
    edit_profile_settings(android,
                          base,
                          [](settings& s)
                          {
                              s.physics.fixed_timestep = 0.04f;
                          });
    auto desktop = deployment::make_profile("Desktop", target_platform::desktop, base);
    desktop.desktop.steam.app_id = 480;
    desktop.desktop.steam.depot_id = 481;
    desktop.desktop.steam.account = "builder";
    desktop.desktop.steam.branch = "beta";
    check(deployment::save_profile(root, android).is_ok() && deployment::save_profile(root, desktop).is_ok(), "profiles save");
    check(!is_present(deployment::get_profile_folder(root, "Desktop") / "settings.cfg"),
          "a profile that overrides nothing has no settings file");
    auto list = deployment::load_profiles(root, base, deploy_base);
    check(list.warnings.empty() && list.profiles.size() == 2, "and load: " + std::to_string(list.warnings.size()) + " warning(s)");
    const auto& loaded = list.profiles.front();
    check(loaded.name == "Android" && loaded.platform == target_platform::android && loaded.android.application_id == "com.test.game" &&
              loaded.android.texture_compression == unravel::deploy_texture_compression::etc2,
          "a profile's platform and Android settings round trip");
    const auto& loaded_steam = list.profiles.back().desktop.steam;
    check(list.profiles.back().name == "Desktop" && loaded_steam.app_id == 480 && loaded_steam.depot_id == 481 &&
              loaded_steam.account == "builder" && loaded_steam.branch == "beta",
          "a desktop profile's Steam settings round trip");
    check(loaded.settings.get_paths() == android.settings.get_paths() &&
              deployment::resolve_settings(base, loaded).physics.fixed_timestep == 0.04f,
          "and its overrides");
    write_text(deployment::get_profiles_folder(root) / "Broken" / "settings.cfg", "{}");
    list = deployment::load_profiles(root, base, deploy_base);
    check(list.profiles.size() == 2 && list.warnings.size() == 1, "a folder without profile.cfg is left out with a warning");
    check(deployment::rename_profile_files(root, "Android", "Phone").is_ok() && is_present(deployment::get_profile_folder(root, "Phone")) &&
              !is_present(deployment::get_profile_folder(root, "Android")),
          "a profile folder renames");
    check(!deployment::rename_profile_files(root, "Phone", "Desktop").is_ok(), "onto a name in use it does not");
    check(!deployment::rename_profile_files(root, "Phone", "a/b").is_ok(), "nor to a name that is no folder name");
    check(deployment::remove_profile_files(root, "Phone").is_ok() && !is_present(deployment::get_profile_folder(root, "Phone")),
          "a profile folder deletes");
}

//-----------------------------------------------------------------------------
// project profiles
//-----------------------------------------------------------------------------

void test_legacy_project(const fs::path& root)
{
    std::printf("test_legacy_project\n");
    write_text(root / "deploy" / "deploy.cfg",
               R"({"settings":{"deploy_target":1,"deploy_location":".deploy","deploy_patch_release":"1.0",)"
               R"("android_application_id":"com.old.game","android_version_code":7}})");
    for(const auto* protocol : deployment::PACKED_PROTOCOLS)
    {
        write_text(root / "releases" / "1.0" / protocol / ex::get_pack_file_name(), "pack");
    }
    settings base;
    deploy_settings deploy_base;
    unravel::load_from_file((root / "deploy" / "deploy.cfg").string(), deploy_base);
    check(deploy_base.deploy_patch_release == "1.0", "the shared settings read what is still theirs");
    deployment::project_profiles profiles;
    std::string deploy_profile;
    const auto warnings = profiles.load(root, base, deploy_base, deploy_profile);
    check(warnings.empty(), "a project from before profiles converts");
    check(profiles.get_names() == std::vector<std::string>{"Android", "Desktop"}, "into Desktop and Android");
    check(deploy_profile == "Android", "and deploys the profile of its old target");
    const auto* android = profiles.find("Android");
    check(android != nullptr && android->android.application_id == "com.old.game" && android->android.version_code == 7,
          "the Android fields move to the Android profile");
    check(deploy_base.deploy_patch_release.empty() &&
              profiles.resolve_deploy("Desktop", deploy_base)->deploy_patch_release == "1.0",
          "the patch release moves to Desktop, whose releases they were");
    check(deployment::list_releases(deployment::get_profile_releases_folder(root, "Desktop")) == std::vector<std::string>{"1.0"},
          "and so do the kept releases");
    check(is_present(root / "deploy" / "deploy.cfg.before-profiles"), "the old deploy settings are kept");
    deployment::project_profiles again;
    std::string again_profile = "Desktop";
    again.load(root, base, deploy_base, again_profile);
    check(again.get_names() == profiles.get_names() && again_profile == "Desktop", "the next load reads the profiles, no conversion");

    // A deploy.cfg from before profiles that arrives once the project has profiles (merged from elsewhere).
    write_text(root / "deploy" / "deploy.cfg", R"({"settings":{"deploy_target":1,"android_application_id":"com.other.game"}})");
    deployment::project_profiles merged;
    std::string merged_profile = "Desktop";
    const auto merged_warnings = merged.load(root, base, deploy_base, merged_profile);
    check(merged_warnings.size() == 1 && merged.find("Android")->android.application_id == "com.old.game",
          "settings from before profiles beside profiles are reported and not used");
    check(read_text(root / "deploy" / "deploy.cfg.before-profiles-2").find("com.other.game") != std::string::npos &&
              read_text(root / "deploy" / "deploy.cfg.before-profiles").find("com.old.game") != std::string::npos,
          "and kept in a backup of their own, the earlier backup untouched");

    // Releases kept before profiles that arrive once the project has profiles, with the release patched.
    for(const auto* protocol : deployment::PACKED_PROTOCOLS)
    {
        write_text(root / "releases" / "0.9" / protocol / ex::get_pack_file_name(), "old pack");
    }
    deploy_settings merged_deploy = deploy_base;
    merged_deploy.deploy_patch_release = "0.9";
    deployment::project_profiles adopted;
    std::string adopted_profile = "Desktop";
    adopted.load(root, base, merged_deploy, adopted_profile);
    check(deployment::list_releases(deployment::get_profile_releases_folder(root, "Desktop")) ==
              std::vector<std::string>{"0.9", "1.0"},
          "releases from before profiles become Desktop's whenever they turn up");
    check(merged_deploy.deploy_patch_release.empty() && adopted.resolve_deploy("Desktop", merged_deploy)->deploy_patch_release == "1.0",
          "and Desktop keeps the release it patches over the shared one from before profiles");
    check(adopted.revert_deploy("Desktop", merged_deploy, "deploy_patch_release").is_ok(), "Desktop stops patching");
    merged_deploy.deploy_patch_release = "0.9";
    adopted.load(root, base, merged_deploy, adopted_profile);
    check(merged_deploy.deploy_patch_release.empty() && adopted.resolve_deploy("Desktop", merged_deploy)->deploy_patch_release == "0.9",
          "a profile without a patch release of its own takes the shared one from before profiles");
}

void test_unreadable_profile(const fs::path& root)
{
    std::printf("test_unreadable_profile\n");
    settings base;
    deploy_settings deploy_base;
    {
        deployment::project_profiles profiles;
        std::string deploy_profile;
        profiles.load(root, base, deploy_base, deploy_profile);
        profiles.create("Android", target_platform::android, base);
    }
    const auto settings_file = deployment::get_profile_folder(root, "Android") / "settings.cfg";
    const std::string conflicted = "<<<<<<< ours\n{\"settings\":{}}\n>>>>>>> theirs\n";
    write_text(settings_file, conflicted);
    deployment::project_profiles profiles;
    std::string deploy_profile;
    const auto warnings = profiles.load(root, base, deploy_base, deploy_profile);
    const auto* android = profiles.find("Android");
    check(warnings.size() == 1 && android != nullptr && android->settings.is_unreadable() && android->settings.is_empty(),
          "a settings file that does not read is reported, and the profile overrides nothing");
    auto identity = android->android;
    identity.version_code = 5;
    check(profiles.set_android("Android", identity).is_ok() && read_text(settings_file) == conflicted,
          "saving the profile leaves that file as it is");

    // A file with entries this version does not know, from a newer editor, stays whole while it is not edited.
    const auto deploy_file = deployment::get_profile_folder(root, "Android") / "deploy.cfg";
    const std::string from_newer =
        R"({"settings":{"deploy_run_arguments":"--novsync","deploy_from_a_newer_editor":true}})";
    write_text(deploy_file, from_newer);
    profiles.load(root, base, deploy_base, deploy_profile);
    identity.version_code = 6;
    check(profiles.set_android("Android", identity).is_ok() && read_text(deploy_file) == from_newer,
          "saving a profile for another change keeps a file it did not edit byte for byte");
    auto edited = *profiles.resolve_settings("Android", base);
    edited.physics.max_fixed_steps = 2;
    check(!profiles.override_settings("Android", base, edited).is_ok() && read_text(settings_file) == conflicted,
          "and its overrides cannot change until it is mended");
}

void test_project_profiles(const fs::path& root)
{
    std::printf("test_project_profiles\n");
    settings base;
    deploy_settings deploy_base;
    deployment::project_profiles profiles;
    std::string deploy_profile;
    write_text(deployment::get_profile_cache_folder(root, "Gone") / "app" / "a.png.asset", "stale");
    profiles.load(root, base, deploy_base, deploy_profile);
    check(profiles.get_names() == std::vector<std::string>{"Android", "Desktop", "Web"}, "a new project gets a profile per platform");
    check(profiles.find("Android")->platform == target_platform::android && profiles.find("Desktop")->platform == target_platform::desktop &&
              profiles.find("Web")->platform == target_platform::web,
          "each for its platform");
    check(!profiles.resolve_settings("Web", base)->graphics.limits.global_illumination &&
              !profiles.find("Android")->settings.get_paths().empty() && profiles.find("Desktop")->settings.get_paths().empty(),
          "with its platform's starting values");
    check(deploy_profile == "Desktop", "and deploys Desktop first");
    check(!is_present(deployment::get_profile_cache_folder(root, "Gone")), "the cache of a profile that does not exist is deleted");
    check(profiles.create("Tablet", target_platform::android, base).is_ok(), "a profile is created");
    check(!profiles.create("android", target_platform::android, base).is_ok(), "a name in use is refused in any letter case");
    check(profiles.create("Android Low", target_platform::android, base, "Android").is_ok() &&
              profiles.find("Android Low")->settings.get_paths() == profiles.find("Android")->settings.get_paths(),
          "a copy starts with the profile's overrides");
    auto edited = *profiles.resolve_settings("Android", base);
    edited.physics.max_fixed_steps = 2;
    check(profiles.override_settings("Android", base, edited).is_ok() &&
              profiles.resolve_settings("Android", base)->physics.max_fixed_steps == 2,
          "an edit of a profile's settings becomes its override");
    {
        // An edit started before a tool changed another override keeps the tool's change.
        const auto before = *profiles.resolve_settings("Android", base);
        auto by_tool = before;
        by_tool.physics.max_fixed_steps = 6;
        profiles.override_settings("Android", base, by_tool);
        auto by_editor = before;
        by_editor.graphics.particles.spawn_scale = 0.3f;
        check(profiles.override_settings("Android", base, before, by_editor).is_ok() &&
                  profiles.resolve_settings("Android", base)->physics.max_fixed_steps == 6 &&
                  profiles.resolve_settings("Android", base)->graphics.particles.spawn_scale == 0.3f,
              "an edit stores what it changed over the profile's current overrides");
    }
    auto resolution_edit = *profiles.resolve_settings("Android", base);
    resolution_edit.resolution.set_current_resolution_index(3);
    check(!profiles.override_settings("Android", base, resolution_edit).is_ok(), "the Game view's resolutions are shared");
    const auto before_revert = profiles.get_revision();
    check(profiles.revert_settings("Android", base, "app/company").is_ok() && profiles.get_revision() == before_revert,
          "reverting what a profile does not override writes nothing");
    edited.layer.layers[5] = "Mine";
    const auto refused = profiles.override_settings("Android", base, edited);
    check(!refused.is_ok() && profiles.resolve_settings("Android", base)->layer.layers[5] != "Mine",
          "an edit of a setting every profile shares is refused, and nothing changes");
    check(refused.error.find("layer.layers") != std::string::npos, "the refusal names the shared setting as the tools do");
    auto deploy_edit = *profiles.resolve_deploy("Android", deploy_base);
    deploy_edit.deploy_location = "elsewhere";
    check(!profiles.override_deploy("Android", deploy_base, deploy_edit).is_ok(), "so is moving a profile's deploy location");
    deploy_edit.deploy_location = deploy_base.deploy_location;
    deploy_edit.deploy_run_arguments = "--gfx-stats";
    check(profiles.override_deploy("Android", deploy_base, deploy_edit).is_ok() &&
              profiles.resolve_deploy("Android", deploy_base)->deploy_run_arguments == "--gfx-stats" &&
              profiles.resolve_deploy("Desktop", deploy_base)->deploy_run_arguments.empty(),
          "a deploy setting can differ per profile");
    check(profiles.revert_deploy("Android", deploy_base, "deploy_run_arguments").is_ok() &&
              profiles.resolve_deploy("Android", deploy_base)->deploy_run_arguments.empty(),
          "and goes back to the shared one");
    const auto resolved = *profiles.resolve_deploy("Android", deploy_base);
    check(resolved.profile == "Android" && resolved.deploy_target == unravel::deploy_platform::android, "a profile deploys for its platform");

    write_text(deployment::get_profile_cache_folder(root, "Android") / "app" / "a.png.asset", "variant");
    write_text(deployment::get_profile_releases_folder(root, "Android") / "1.0" / "app" / "content.pak", "pack");
    const auto revision = profiles.get_revision();
    check(profiles.rename("Android", "Phone").is_ok() && profiles.find("Phone") != nullptr && profiles.find("Android") == nullptr,
          "a profile is renamed");
    check(profiles.get_revision() != revision, "and the change is counted");
    check(is_present(deployment::get_profile_cache_folder(root, "Phone") / "app" / "a.png.asset") &&
              is_present(deployment::get_profile_releases_folder(root, "Phone") / "1.0") &&
              !is_present(deployment::get_profile_cache_folder(root, "Android")),
          "its texture cache and releases move with it");
    check(profiles.rename("Phone", "phone").is_ok() && profiles.find("phone") != nullptr, "a change of letter case renames too");
    check(profiles.remove("phone").is_ok() && !is_present(deployment::get_profile_cache_folder(root, "phone")) &&
              !is_present(deployment::get_profile_releases_folder(root, "phone")),
          "a deleted profile takes its cache and releases");
    check(profiles.remove("Android Low").is_ok() && profiles.remove("Tablet").is_ok() && profiles.remove("Web").is_ok() &&
              !profiles.remove("Desktop").is_ok() && profiles.get_names().size() == 1,
          "the last profile stays");
}

//-----------------------------------------------------------------------------
// texture variants
//-----------------------------------------------------------------------------

void write_texture(const fs::path& file, std::uint32_t side)
{
    std::vector<std::uint8_t> texels;
    for(std::uint32_t i = 0; i < side * side; ++i)
    {
        const auto shade = static_cast<std::uint8_t>(i * 7);
        texels.insert(texels.end(), {shade, static_cast<std::uint8_t>(255 - shade), 64, 200});
    }
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    bx::FileWriter writer;
    bx::Error error;
    if(bx::open(&writer, bx::FilePath(file.string().c_str()), false, &error))
    {
        bimg::imageWritePng(&writer, side, side, side * 4, texels.data(), bimg::TextureFormat::RGBA8, false, &error);
        bx::close(&writer);
    }
}

void append_big_endian(std::vector<std::uint8_t>& out, std::uint32_t value)
{
    for(int shift = 24; shift >= 0; shift -= 8)
    {
        out.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

void append_png_chunk(std::vector<std::uint8_t>& out, const char* type, const std::vector<std::uint8_t>& data)
{
    append_big_endian(out, static_cast<std::uint32_t>(data.size()));
    bx::HashCrc32 crc;
    crc.begin();
    crc.add(type, 4);
    crc.add(data.data(), static_cast<std::int32_t>(data.size()));
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    append_big_endian(out, crc.end());
}

/// A grayscale PNG `side` texels wide: one channel, as texturec reads it. Written by hand, one stored deflate
/// block per row: bimg's PNG writer labels its single-channel images as RGBA.
void write_gray_texture(const fs::path& file, std::uint32_t side)
{
    std::vector<std::uint8_t> header;
    append_big_endian(header, side);
    append_big_endian(header, side);
    header.insert(header.end(), {8, 0, 0, 0, 0});
    std::vector<std::uint8_t> image_data = {0x78, 0x01};
    bx::HashAdler32 adler;
    adler.begin();
    const auto row_size = static_cast<std::uint16_t>(side + 1);
    for(std::uint32_t y = 0; y < side; ++y)
    {
        std::vector<std::uint8_t> row = {0};
        for(std::uint32_t x = 0; x < side; ++x)
        {
            row.push_back(static_cast<std::uint8_t>((x + y) * 2));
        }
        image_data.push_back(y + 1 == side ? 1 : 0);
        image_data.insert(image_data.end(),
                          {static_cast<std::uint8_t>(row_size), static_cast<std::uint8_t>(row_size >> 8),
                           static_cast<std::uint8_t>(~row_size), static_cast<std::uint8_t>(~row_size >> 8)});
        image_data.insert(image_data.end(), row.begin(), row.end());
        adler.add(row.data(), static_cast<std::int32_t>(row.size()));
    }
    append_big_endian(image_data, adler.end());
    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    append_png_chunk(png, "IHDR", header);
    append_png_chunk(png, "IDAT", image_data);
    append_png_chunk(png, "IEND", {});
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}

/// An RGBA PNG `side` texels wide whose alpha is solid on a scattered quarter of its texels and clear elsewhere, as
/// thin needles are: a quarter of its texels pass an alpha test at 0.5.
void write_needles_texture(const fs::path& file, std::uint32_t side)
{
    std::vector<std::uint8_t> header;
    append_big_endian(header, side);
    append_big_endian(header, side);
    header.insert(header.end(), {8, 6, 0, 0, 0});
    std::vector<std::uint8_t> image_data = {0x78, 0x01};
    bx::HashAdler32 adler;
    adler.begin();
    const auto row_size = static_cast<std::uint16_t>(side * 4 + 1);
    for(std::uint32_t y = 0; y < side; ++y)
    {
        std::vector<std::uint8_t> row = {0};
        for(std::uint32_t x = 0; x < side; ++x)
        {
            std::uint32_t scatter = (x * 2654435761u) ^ (y * 2246822519u);
            scatter ^= scatter >> 15;
            row.insert(row.end(), {60, 140, 40, static_cast<std::uint8_t>((scatter & 3u) == 0 ? 255 : 0)});
        }
        image_data.push_back(y + 1 == side ? 1 : 0);
        image_data.insert(image_data.end(),
                          {static_cast<std::uint8_t>(row_size), static_cast<std::uint8_t>(row_size >> 8),
                           static_cast<std::uint8_t>(~row_size), static_cast<std::uint8_t>(~row_size >> 8)});
        image_data.insert(image_data.end(), row.begin(), row.end());
        adler.add(row.data(), static_cast<std::int32_t>(row.size()));
    }
    append_big_endian(image_data, adler.end());
    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    append_png_chunk(png, "IHDR", header);
    append_png_chunk(png, "IDAT", image_data);
    append_png_chunk(png, "IEND", {});
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}

/// The share of texels of mip @p lod of an RGBA8 compiled texture whose alpha passes 0.5; -1 when it cannot be read.
auto read_alpha_coverage(const fs::path& file, std::uint8_t lod) -> float
{
    const auto bytes = read_text(file);
    bx::DefaultAllocator allocator;
    auto* image = bytes.empty() ? nullptr : bimg::imageParse(&allocator, bytes.data(), static_cast<std::uint32_t>(bytes.size()));
    if(image == nullptr)
    {
        return -1.0f;
    }
    float coverage = -1.0f;
    bimg::ImageMip mip;
    if(image->m_format == bimg::TextureFormat::RGBA8 && bimg::imageGetRawData(*image, 0, lod, image->m_data, image->m_size, mip))
    {
        std::uint32_t passing = 0;
        const std::uint32_t texels = mip.m_width * mip.m_height;
        for(std::uint32_t texel = 0; texel < texels; ++texel)
        {
            passing += mip.m_data[texel * 4 + 3] >= 128 ? 1u : 0u;
        }
        coverage = texels > 0 ? float(passing) / float(texels) : -1.0f;
    }
    bimg::imageFree(image);
    return coverage;
}

void test_alpha_coverage_mips(const fs::path& root)
{
    std::printf("test_alpha_coverage_mips\n");
    if(!use_tool("texturec"))
    {
        return;
    }
    fs::error_code ec;
    fs::create_directories(root, ec);
    const auto app_root = fs::resolve_protocol("app:/");
    const auto source = app_root / TEXTURE_FOLDER / "needles.png";
    const auto key = std::string("app:/") + TEXTURE_FOLDER + "/needles.png";
    write_needles_texture(source, SRGB_TEXTURE_SIDE);
    unravel::asset_meta meta;
    meta.uid = hpp::uuid::from_string("40000000-0000-4000-8000-000000000007").value();
    meta.type = ".png";
    auto importer = std::make_shared<texture_importer_meta>();
    importer->quality.compression = texture_importer_meta::compression_quality::none;
    meta.importer = importer;
    ac::texture_target uncompressed;
    // Mip 3 is 8 texels wide: each texel averages 64 texels, about a quarter of them solid, so its alpha is near a
    // quarter and every plain texel fails the test.
    constexpr std::uint8_t lod = 3;
    for(const bool keeps : {false, true})
    {
        importer->keep_alpha_coverage = keeps;
        unravel::save_to_file((app_root / TEXTURE_FOLDER / "needles.png.meta").string(), meta);
        const auto output = root / (keeps ? "needles_kept.png.asset" : "needles_plain.png.asset");
        const bool is_compiled = ac::compile_texture_for_target(key, output, uncompressed);
        const float full = read_alpha_coverage(output, 0);
        const float lower = read_alpha_coverage(output, lod);
        check_near(full, 0.25f, 0.03f, "a quarter of the full size's texels pass the alpha test");
        if(keeps)
        {
            // The mip's alphas sit close together, so its coverage moves in large steps around a quarter.
            check(is_compiled && lower > 0.1f && lower < 0.45f,
                  fmt::format("with Keep Alpha Coverage mip {} keeps about a quarter passing: {}", lod, lower).c_str());
        }
        else
        {
            check(is_compiled && lower < 0.05f,
                  fmt::format("without it mip {} averages the needles away: {}", lod, lower).c_str());
        }
    }
    fs::remove(source, ec);
    fs::remove(app_root / TEXTURE_FOLDER / "needles.png.meta", ec);
}

/// Whether a compiled texture's container is tagged sRGB.
auto is_texture_srgb(const fs::path& file) -> bool
{
    const auto bytes = read_text(file);
    if(bytes.empty())
    {
        return false;
    }
    bx::DefaultAllocator allocator;
    auto* image = bimg::imageParse(&allocator, bytes.data(), static_cast<std::uint32_t>(bytes.size()));
    if(image == nullptr)
    {
        return false;
    }
    const bool is_srgb = image->m_srgb;
    bimg::imageFree(image);
    return is_srgb;
}

/// The format and width of a compiled texture as the engine reads it; Count when it cannot be read.

auto read_texture_format(const fs::path& file, std::uint32_t& width) -> bimg::TextureFormat::Enum
{
    const auto bytes = read_text(file);
    bimg::ImageContainer image;
    if(!imageParseInfo(bytes.data(), static_cast<std::uint32_t>(bytes.size()), image))
    {
        return bimg::TextureFormat::Count;
    }
    width = image.m_width;
    return image.m_format;
}

void test_astc_blocks()
{
    std::printf("test_astc_blocks\n");
    using quality = texture_importer_meta::compression_quality;
    struct astc_case
    {
        std::uint32_t width;
        std::uint32_t height;
        std::uint32_t max_side;
        quality compression;
        bgfx::TextureFormat::Enum expected;
        const char* what;
    };
    const astc_case cases[] = {
        {96, 96, 0, quality::normal_quality, bgfx::TextureFormat::ASTC6x6, "6x6 where it divides the size"},
        {64, 64, 0, quality::normal_quality, bgfx::TextureFormat::ASTC4x4, "4x4 for a power of two at normal quality"},
        {96, 64, 0, quality::normal_quality, bgfx::TextureFormat::ASTC4x4, "a block must divide both sides"},
        {30, 30, 0, quality::normal_quality, bgfx::TextureFormat::ASTC6x6, "a small size 6x6 divides"},
        {25, 25, 0, quality::normal_quality, bgfx::TextureFormat::ASTC5x5, "5x5 before 4x4"},
        {31, 31, 0, quality::normal_quality, bgfx::TextureFormat::ASTC4x4, "4x4 when no block divides"},
        {1024, 1024, 512, quality::low_quality, bgfx::TextureFormat::ASTC8x8, "low quality 8x8 under a cap"},
        {3000, 2000, 1024, quality::normal_quality, bgfx::TextureFormat::ASTC4x4, "a capped size no block keeps"},
        {3072, 1536, 1536, quality::normal_quality, bgfx::TextureFormat::ASTC6x6, "a capped size 6x6 keeps"},
        {96, 96, 0, quality::high_quality, bgfx::TextureFormat::ASTC4x4, "high quality is always 4x4"},
    };
    for(const auto& entry : cases)
    {
        const auto actual = ac::select_astc_ldr_format(entry.width, entry.height, entry.max_side, entry.compression);
        check(actual == entry.expected,
              fmt::format("{} ({}x{}, cap {}: {})", entry.what, entry.width, entry.height, entry.max_side, bimg::getName(bimg::TextureFormat::Enum(actual))));
    }
}

void test_texture_parameters()
{
    std::printf("test_texture_parameters\n");
    texture_importer_meta importer;
    ac::texture_target desktop;
    desktop.defaults.default_max_size = texture_importer_meta::texture_size::size_4096;
    ac::texture_target android;
    android.platform = target_platform::android;
    android.family = ac::texture_compression_family::astc;
    android.defaults.default_max_size = texture_importer_meta::texture_size::size_1024;
    check(ac::resolve_texture_parameters(importer, desktop).max_size == texture_importer_meta::texture_size::size_4096 &&
              ac::resolve_texture_parameters(importer, android).max_size == texture_importer_meta::texture_size::size_1024,
          "Project Default takes the target's defaults");
    android.defaults.default_compression = texture_importer_meta::compression_quality::project_default;
    check(ac::resolve_texture_parameters(importer, android).compression == texture_importer_meta::compression_quality::normal_quality,
          "and falls back to normal quality");
    importer.platforms.android.is_overridden = true;
    importer.platforms.android.quality.max_size = texture_importer_meta::texture_size::size_256;
    check(ac::resolve_texture_parameters(importer, android).max_size == texture_importer_meta::texture_size::size_256 &&
              ac::resolve_texture_parameters(importer, desktop).max_size == texture_importer_meta::texture_size::size_4096,
          "a platform's own quality applies on that platform only");
    importer.platforms.android.is_overridden = false;
    check(ac::resolve_texture_parameters(importer, android).max_size == texture_importer_meta::texture_size::size_1024,
          "and not while it is not overridden");
    check(ac::to_string(ac::resolve_texture_parameters(importer, android)) != ac::to_string(ac::resolve_texture_parameters(importer, desktop)),
          "the parameters a manifest records tell targets apart");
    importer.quality.compression = texture_importer_meta::compression_quality::none;
    android.defaults.default_max_size = desktop.defaults.default_max_size;
    check(ac::resolve_texture_parameters(importer, android) == ac::resolve_texture_parameters(importer, desktop),
          "an uncompressed texture compiles the same for every format family");
}

void test_mesh_cluster_triangles()
{
    std::printf("test_mesh_cluster_triangles\n");
    using unravel::mesh;
    using unravel::mesh_importer_meta;
    using triangles = mesh_importer_meta::model_meta::cluster_triangles;
    mesh_importer_meta importer;
    settings::asset_settings::mesh_importer_settings defaults;
    check(importer.model.min_cluster_triangles == triangles::project_default &&
              ac::resolve_min_cluster_triangles(importer, defaults) == mesh::DEFAULT_MIN_CLUSTER_TRIANGLES,
          "a new model follows a new project's default, which is the engine's");
    check(ac::get_mesh_compile_parameters(mesh::DEFAULT_MIN_CLUSTER_TRIANGLES).empty(),
          "its manifest records nothing, as that of a model compiled before the setting");
    defaults.default_min_cluster_triangles = triangles::project_default;
    check(ac::resolve_min_cluster_triangles(importer, defaults) == mesh::DEFAULT_MIN_CLUSTER_TRIANGLES,
          "a project default of Project Default is the engine's too");
    defaults.default_min_cluster_triangles = triangles::triangles_0;
    check(ac::resolve_min_cluster_triangles(importer, defaults) == 0, "it follows a changed project default");
    importer.model.min_cluster_triangles = triangles::triangles_1024;
    check(ac::resolve_min_cluster_triangles(importer, defaults) == 1024, "a model's own setting wins");
    check(!ac::get_mesh_compile_parameters(0).empty() && ac::get_mesh_compile_parameters(0) != ac::get_mesh_compile_parameters(1024),
          "the parameters a manifest records tell the numbers apart");

    const std::string key = std::string("app:/") + TEXTURE_FOLDER + "/house.fbx";
    const fs::path source = fs::resolve_protocol(key);
    fs::error_code ec;
    fs::create_directories(source.parent_path(), ec);
    unravel::asset_meta meta;
    meta.importer = std::make_shared<mesh_importer_meta>(importer);
    unravel::save_to_file(source.string() + ".meta", meta);
    check(ac::read_mesh_importer(key).model.min_cluster_triangles == triangles::triangles_1024, "a model's .meta keeps the setting");

    const auto previous_defaults = ac::get_editor_mesh_defaults();
    ac::set_editor_mesh_defaults(defaults);
    check(ac::get_editor_mesh_compile_parameters(key) == ac::get_mesh_compile_parameters(1024), "the editor compiles the model with it");
    fs::remove(source.string() + ".meta", ec);
    check(ac::get_editor_mesh_compile_parameters(key) == ac::get_mesh_compile_parameters(0),
          "and with the project's default once the model names none");
    check(ac::get_editor_mesh_compile_parameters("engine:/data/meshes/cube.emesh").empty(),
          "the engine's models follow a new project's default");
    ac::set_editor_mesh_defaults(previous_defaults);
}

void test_srgb_textures(const fs::path& root)
{
    std::printf("test_srgb_textures\n");
    check(!ac::has_srgb_view(bgfx::TextureFormat::BC4) && !ac::has_srgb_view(bgfx::TextureFormat::EACRG11) &&
              !ac::has_srgb_view(bgfx::TextureFormat::R8) && ac::has_srgb_view(bgfx::TextureFormat::BC1) &&
              ac::has_srgb_view(bgfx::TextureFormat::ETC2A) && ac::has_srgb_view(bgfx::TextureFormat::ASTC6x6),
          "one and two channel formats have no sRGB view, color formats have one");
    check(ac::select_srgb_format(bgfx::TextureFormat::BC5, ac::texture_compression_family::bc) == bgfx::TextureFormat::BC1 &&
              ac::select_srgb_format(bgfx::TextureFormat::EACR11, ac::texture_compression_family::etc2) == bgfx::TextureFormat::ETC2 &&
              ac::select_srgb_format(bgfx::TextureFormat::RG8, ac::texture_compression_family::bc) == bgfx::TextureFormat::RGBA8 &&
              ac::select_srgb_format(bgfx::TextureFormat::BC3, ac::texture_compression_family::bc) == bgfx::TextureFormat::BC3,
          "an sRGB texture takes its family's color format, RGBA8 uncompressed, and keeps a format with a view");
    if(!use_tool("texturec"))
    {
        return;
    }
    fs::error_code ec;
    fs::create_directories(root, ec);
    const auto app_root = fs::resolve_protocol("app:/");
    const auto source = app_root / TEXTURE_FOLDER / "gray.png";
    const auto key = std::string("app:/") + TEXTURE_FOLDER + "/gray.png";
    write_gray_texture(source, SRGB_TEXTURE_SIDE);
    unravel::asset_meta meta;
    meta.uid = hpp::uuid::from_string("40000000-0000-4000-8000-000000000003").value();
    meta.type = ".png";
    auto importer = std::make_shared<texture_importer_meta>();
    importer->colorspace = texture_importer_meta::color_space::srgb;
    meta.importer = importer;
    unravel::save_to_file((app_root / TEXTURE_FOLDER / "gray.png.meta").string(), meta);
    struct family_case
    {
        ac::texture_compression_family family;
        target_platform platform;
    };
    for(const auto& item : {family_case{ac::texture_compression_family::bc, target_platform::desktop},
                            family_case{ac::texture_compression_family::etc2, target_platform::android},
                            family_case{ac::texture_compression_family::astc, target_platform::android}})
    {
        ac::texture_target target;
        target.platform = item.platform;
        target.family = item.family;
        target.defaults.default_compression = texture_importer_meta::compression_quality::normal_quality;
        const auto output = root / "gray.png.asset";
        std::uint32_t width = 0;
        const bool is_compiled = ac::compile_texture_for_target(key, output, target);
        const auto format = static_cast<bgfx::TextureFormat::Enum>(read_texture_format(output, width));
        const auto message = fmt::format("a grayscale texture tagged sRGB compiles for {} to a format with an sRGB view, "
                                         "tagged sRGB (compiled: {}, {})",
                                         ac::to_string(ac::texture_compile_parameters{item.family}),
                                         is_compiled ? bimg::getName(static_cast<bimg::TextureFormat::Enum>(format)) : "no",
                                         is_texture_srgb(output) ? "sRGB" : "linear");
        check(is_compiled && ac::has_srgb_view(format) && is_texture_srgb(output), message.c_str());
    }
    importer->quality.compression = texture_importer_meta::compression_quality::none;
    unravel::save_to_file((app_root / TEXTURE_FOLDER / "gray.png.meta").string(), meta);
    ac::texture_target uncompressed;
    const auto output = root / "gray_uncompressed.png.asset";
    std::uint32_t width = 0;
    check(ac::compile_texture_for_target(key, output, uncompressed) &&
              read_texture_format(output, width) == bimg::TextureFormat::RGBA8 && is_texture_srgb(output),
          "uncompressed, it is RGBA8 rather than R8");
    fs::remove(source, ec);
    fs::remove(app_root / TEXTURE_FOLDER / "gray.png.meta", ec);
}

/// A cook plan over the tests' app protocol for one profile.
struct cook_fixture
{
    fs::path project;
    std::vector<std::string> keys;
    unravel::asset_database::database_t database;
    deploy_settings params;
    settings runtime;
    ac::texture_target editor_target;

    auto make_plan(const deployment::left_out_assets& left_out = {}) const -> deployment::texture_cook_plan
    {
        return deployment::make_texture_cook_plan(project, params, runtime, "app", database, left_out, editor_target);
    }
};

void test_engine_texture_plan(const fs::path& root)
{
    std::printf("test_engine_texture_plan\n");
    deploy_settings params;
    params.profile = "Phone";
    params.deploy_target = target_platform::android;
    params.android.texture_compression = unravel::deploy_texture_compression::etc2;
    settings runtime;
    runtime.assets.texture.default_max_size = texture_importer_meta::texture_size::size_256;
    unravel::asset_database::database_t database;
    const std::array<const char*, 3> keys = {"engine:/data/textures/a.png", "engine:/data/textures/b.png",
                                             "engine:/data/shaders/fs_a.eshader"};
    for(std::size_t i = 0; i < keys.size(); ++i)
    {
        unravel::asset_database::meta entry;
        entry.location = keys[i];
        entry.meta.uid = hpp::uuid::from_string("60000000-0000-4000-8000-00000000000" + std::to_string(i + 1)).value();
        database.emplace(entry.meta.uid, entry);
    }
    const auto editor_target = ac::get_editor_texture_target_for(keys[0]);
    const auto plan = deployment::make_texture_cook_plan(root, params, runtime, "engine", database,
                                                         {fs::make_path_key(keys[1])}, editor_target);
    check(plan.target.platform == target_platform::android &&
              plan.target.family == ac::texture_compression_family::etc2,
          "the engine's textures cook to the profile's formats");
    check(plan.target.defaults == editor_target.defaults && !(plan.target.defaults == runtime.assets.texture),
          "with the defaults every project shares, not the profile's");
    check(plan.variants == deployment::get_profile_variants_folder(root, "Phone", "engine"), "into the profile's engine folder");
    check(plan.textures.shipped == std::vector<std::string>{keys[0]} && plan.textures.left_out == std::vector<std::string>{keys[1]},
          "its shipped and left out textures, and no other asset");
}

void test_normal_map_variants(rtti::context& ctx, const fs::path& root)
{
    std::printf("test_normal_map_variants\n");
    require_tool("texturec");
    cook_fixture fixture;
    fixture.project = root;
    const auto app_root = fs::resolve_protocol("app:/");
    fs::error_code ec;
    fs::remove_all(app_root / TEXTURE_FOLDER, ec);
    write_texture(app_root / TEXTURE_FOLDER / "bumps.png", FLOOR_SIDE);
    const auto key = std::string("app:/") + TEXTURE_FOLDER + "/bumps.png";
    fixture.keys.push_back(key);
    unravel::asset_database::meta entry;
    entry.location = key;
    entry.meta.uid = hpp::uuid::from_string("40000000-0000-4000-8000-000000000003").value();
    fixture.database.emplace(entry.meta.uid, entry);
    unravel::asset_meta meta;
    meta.uid = entry.meta.uid;
    meta.type = ".png";
    auto importer = std::make_shared<texture_importer_meta>();
    importer->type = texture_importer_meta::texture_type::normal_map;
    meta.importer = importer;
    unravel::save_to_file((app_root / TEXTURE_FOLDER / "bumps.png.meta").string(), meta);
    fixture.params.profile = "Phone";
    fixture.params.deploy_target = unravel::deploy_platform::android;
    fixture.runtime.assets.texture.default_compression = texture_importer_meta::compression_quality::normal_quality;
    fixture.editor_target.defaults = fixture.runtime.assets.texture;
    const auto bumps = deployment::get_profile_variants_folder(root, "Phone", "app") / "profile_tests" / "bumps.png.asset";
    struct family_case
    {
        unravel::deploy_texture_compression compression;
        bimg::TextureFormat::Enum format;
        gfx::normal_map_channels channels;
        const char* what;
    };
    const family_case cases[] = {
        {unravel::deploy_texture_compression::astc, bimg::TextureFormat::ASTC4x4, gfx::normal_map_channels::x_red_y_alpha,
         "ASTC: the block that keeps its size, read as X in red and Y in alpha"},
        {unravel::deploy_texture_compression::etc2, bimg::TextureFormat::EACRG11, gfx::normal_map_channels::xy,
         "ETC2: two-channel EAC RG11"},
        {unravel::deploy_texture_compression::bc, bimg::TextureFormat::BC5, gfx::normal_map_channels::xy, "BC: two-channel BC5"},
    };
    for(const auto& entry_case : cases)
    {
        fixture.params.android.texture_compression = entry_case.compression;
        const auto report = deployment::cook_texture_variants(fixture.make_plan());
        std::uint32_t width = 0;
        const auto format = read_texture_format(bumps, width);
        check(report.failed.empty() && format == entry_case.format &&
                  gfx::get_normal_map_channels(bgfx::TextureFormat::Enum(format), true) == entry_case.channels,
              std::string("a normal map compiles to two channels the runtime reads by its import settings. ") +
                  entry_case.what);
    }
    check(gfx::get_normal_map_channels(bgfx::TextureFormat::ASTC4x4, false) == gfx::normal_map_channels::xyz &&
              gfx::get_normal_map_channels(bgfx::TextureFormat::RGBA8, true) == gfx::normal_map_channels::xyz,
          "an ASTC texture not imported as a normal map, and an uncompressed normal map, read X, Y and Z");
    auto& am = ctx.get_cached<unravel::asset_manager>();
    am.add_asset_info_for_path(app_root / TEXTURE_FOLDER / "bumps.png", meta, true);
    check(am.is_normal_map_texture(key), "the asset index tells the texture loader a normal map is one");
    am.remove_asset_info_for_key(key);
    check(!am.is_normal_map_texture(key), "and an unknown texture is none");
}

void test_texture_variants(const fs::path& root)
{
    std::printf("test_texture_variants\n");
    require_tool("texturec");
    cook_fixture fixture;
    fixture.project = root;
    const auto app_root = fs::resolve_protocol("app:/");
    fs::error_code ec;
    fs::remove_all(app_root / TEXTURE_FOLDER, ec);
    // The editor's compiled files of the test textures, as the editor lays them out.
    const auto editor_compiled = fs::resolve_protocol(ex::get_compiled_directory("app")) / "profile_tests";
    const auto editor_wall = editor_compiled / "wall.png.asset";
    fs::remove_all(editor_compiled, ec);
    for(const auto* name : {"wall.png", "floor.png"})
    {
        write_texture(app_root / TEXTURE_FOLDER / name, fixture.keys.empty() ? WALL_SIDE : FLOOR_SIDE);
        const auto key = std::string("app:/") + TEXTURE_FOLDER + "/" + name;
        fixture.keys.push_back(key);
        unravel::asset_database::meta entry;
        entry.location = key;
        entry.meta.uid = hpp::uuid::from_string(fixture.keys.size() == 1 ? "40000000-0000-4000-8000-000000000001"
                                                                         : "40000000-0000-4000-8000-000000000002")
                             .value();
        fixture.database.emplace(entry.meta.uid, entry);
    }
    fixture.params.profile = "Phone";
    fixture.params.deploy_target = unravel::deploy_platform::android;
    fixture.runtime.assets.texture.default_max_size = texture_importer_meta::texture_size::size_1024;
    fixture.runtime.assets.texture.default_compression = texture_importer_meta::compression_quality::normal_quality;
    fixture.editor_target.defaults = fixture.runtime.assets.texture;
    const auto variants = deployment::get_profile_variants_folder(root, "Phone", "app");
    const auto wall = variants / "profile_tests" / "wall.png.asset";
    const auto floor = variants / "profile_tests" / "floor.png.asset";

    auto report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.failed.empty() && report.variants == 2 && report.compiled == 2, "an Android profile cooks a variant per texture");
    std::uint32_t width = 0;
    check(read_texture_format(wall, width) == bimg::TextureFormat::ASTC6x6 && width == WALL_SIDE,
          "normal quality is ASTC 6x6, at the source's size under the cap");
    check(read_texture_format(floor, width) == bimg::TextureFormat::ASTC4x4 && width == FLOOR_SIDE,
          "a texture 6x6 blocks do not divide takes 4x4 ones and keeps its size: texturec would resample it");
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 0 && report.variants == 2 && report.removed == 0, "a current variant is reused");

    fixture.runtime.assets.texture.default_compression = texture_importer_meta::compression_quality::high_quality;
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 2 && read_texture_format(wall, width) == bimg::TextureFormat::ASTC4x4,
          "a changed default compiles the variant again: high quality is ASTC 4x4");
    fixture.runtime.assets.texture.default_max_size = texture_importer_meta::texture_size::size_32;
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 2 && read_texture_format(wall, width) == bimg::TextureFormat::ASTC4x4 && width == 32,
          "a smaller default size compiles it again, smaller");
    check(count_files(variants) == 4, "in place: one variant and its manifest per texture, nothing left of the earlier ones");

    fixture.params.android.texture_compression = unravel::deploy_texture_compression::etc2;
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 2 && read_texture_format(wall, width) == bimg::TextureFormat::ETC2A && count_files(variants) == 4,
          "ETC2 compiles in place too: ETC2A for a texture with alpha");
    fixture.params.android.texture_compression = unravel::deploy_texture_compression::bc;
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 2 && read_texture_format(wall, width) == bimg::TextureFormat::BC3 && count_files(variants) == 4,
          "BC compiles the desktop's formats in place: BC3 for a texture with alpha");
    fixture.params.android.texture_compression = unravel::deploy_texture_compression::etc2;
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 2 && read_texture_format(wall, width) == bimg::TextureFormat::ETC2A, "and back to ETC2, in place");

    write_text(variants / "profile_tests" / "stray.png.asset", "stray");
    write_text(variants / "elsewhere" / "old.png.asset.manifest", "stray");
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 0 && report.removed == 2 && count_files(variants) == 4 && !is_present(variants / "elsewhere"),
          "files nothing needs are swept, with their folders");

    unravel::asset_meta meta;
    meta.uid = hpp::uuid::from_string("40000000-0000-4000-8000-000000000001").value();
    meta.type = ".png";
    auto importer = std::make_shared<texture_importer_meta>();
    importer->platforms.android.is_overridden = true;
    importer->platforms.android.quality.max_size = texture_importer_meta::texture_size::size_64;
    importer->platforms.android.quality.compression = texture_importer_meta::compression_quality::low_quality;
    meta.importer = importer;
    unravel::save_to_file((app_root / TEXTURE_FOLDER / "wall.png.meta").string(), meta);
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.compiled == 1, "a texture's own quality for the platform compiles its variant again");
    fixture.params.android.texture_compression = unravel::deploy_texture_compression::astc;
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(read_texture_format(wall, width) == bimg::TextureFormat::ASTC8x8 && width == LOW_QUALITY_SIDE,
          "low quality is ASTC 8x8, at the texture's own max size");

    report = deployment::cook_texture_variants(fixture.make_plan({fs::make_path_key(fixture.keys[1])}));
    check(report.variants == 1 && is_present(variants / "profile_tests" / "floor.png.asset"),
          "a left-out texture is not cooked, and its variant is kept for a deploy that ships it");
    fixture.database.erase(hpp::uuid::from_string("40000000-0000-4000-8000-000000000002").value());
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.removed == 2 && !is_present(variants / "profile_tests" / "floor.png.asset"),
          "the variant of a texture the project no longer has is deleted");

    // A desktop profile with the editor's defaults ships the editor's own files, once they are current.
    fixture.params.profile = "Desktop";
    fixture.params.deploy_target = unravel::deploy_platform::desktop;
    fixture.runtime.assets.texture = fixture.editor_target.defaults;
    const auto desktop_variants = deployment::get_profile_variants_folder(root, "Desktop", "app");
    write_text(desktop_variants / "profile_tests" / "wall.png.asset", "left from other settings");
    auto outdated_target = fixture.editor_target;
    outdated_target.defaults.default_max_size = texture_importer_meta::texture_size::size_32;
    check(ac::compile_texture_for_target(fixture.keys[0], editor_wall, outdated_target), "the editor's file compiles");
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.variants == 1 && report.compiled == 1 && read_texture_format(desktop_variants / "profile_tests" / "wall.png.asset", width) != bimg::TextureFormat::Count,
          "a profile that compiles like the editor gets a variant while the editor's file is compiled with other defaults");
    check(ac::compile_texture_for_target(fixture.keys[0], editor_wall, fixture.editor_target), "the editor's file compiles again");
    report = deployment::cook_texture_variants(fixture.make_plan());
    check(report.variants == 0 && report.compiled == 0 && count_files(desktop_variants) == 0,
          "and ships the editor's current file, its variant deleted");
    fs::remove_all(app_root / TEXTURE_FOLDER, ec);
    fs::remove_all(editor_compiled, ec);
}

/// A mono 16-bit WAV of a tone.
void write_wav(const fs::path& file, std::uint32_t sample_rate = CLIP_SAMPLE_RATE)
{
    const auto append_u16 = [](std::string& out, std::uint16_t value)
    {
        out.push_back(char(value & 0xFF));
        out.push_back(char(value >> 8));
    };
    const auto append_u32 = [&](std::string& out, std::uint32_t value)
    {
        append_u16(out, std::uint16_t(value & 0xFFFF));
        append_u16(out, std::uint16_t(value >> 16));
    };
    const std::uint32_t data_size = CLIP_FRAMES * 2;
    std::string bytes = "RIFF";
    append_u32(bytes, 36 + data_size);
    bytes += "WAVEfmt ";
    append_u32(bytes, 16);
    append_u16(bytes, 1);
    append_u16(bytes, 1);
    append_u32(bytes, sample_rate);
    append_u32(bytes, sample_rate * 2);
    append_u16(bytes, 2);
    append_u16(bytes, 16);
    bytes += "data";
    append_u32(bytes, data_size);
    for(std::uint32_t frame = 0; frame < CLIP_FRAMES; ++frame)
    {
        append_u16(bytes, std::uint16_t(std::int16_t(CLIP_AMPLITUDE * std::sin(CLIP_TWO_PI * CLIP_TONE_HZ * frame / sample_rate))));
    }
    write_text(file, bytes);
}

/// The codec of a compiled clip ("ogg", "wav"); empty when it does not read.
auto read_clip_codec(const fs::path& file) -> std::string
{
    unravel::encoded_sound clip;
    return unravel::load_from_file_bin(file.string(), clip) ? clip.codec : std::string{};
}

void save_audio_importer(const fs::path& file, const char* uid, const audio_importer_meta& importer)
{
    unravel::asset_meta meta;
    meta.uid = hpp::uuid::from_string(uid).value();
    meta.type = ".wav";
    meta.importer = std::make_shared<audio_importer_meta>(importer);
    unravel::save_to_file(file.string() + ".meta", meta);
}

/// An audio cook plan over the tests' app protocol for one profile.
struct audio_cook_fixture
{
    fs::path project;
    std::vector<std::string> keys;
    unravel::asset_database::database_t database;
    deploy_settings params;
    settings runtime;
    settings::asset_settings::audio_importer_settings editor_defaults;

    auto make_plan(const deployment::left_out_assets& left_out = {}) const -> deployment::audio_cook_plan
    {
        return deployment::make_audio_cook_plan(project, params, runtime, database, left_out, editor_defaults);
    }
};

void test_audio_variants(const fs::path& root)
{
    std::printf("test_audio_variants\n");
    using quality = audio_importer_meta::compression_quality;
    constexpr std::array<const char*, 2> uids = {"50000000-0000-4000-8000-000000000001", "50000000-0000-4000-8000-000000000002"};
    audio_cook_fixture fixture;
    fixture.project = root;
    const auto app_root = fs::resolve_protocol("app:/");
    fs::error_code ec;
    fs::remove_all(app_root / TEXTURE_FOLDER, ec);
    const auto editor_compiled = fs::resolve_protocol(ex::get_compiled_directory("app")) / "profile_tests";
    fs::remove_all(editor_compiled, ec);
    for(const auto* name : {"music.wav", "jingle.wav"})
    {
        write_wav(app_root / TEXTURE_FOLDER / name);
        const auto key = std::string("app:/") + TEXTURE_FOLDER + "/" + name;
        unravel::asset_database::meta entry;
        entry.location = key;
        entry.meta.uid = hpp::uuid::from_string(uids[fixture.keys.size()]).value();
        fixture.database.emplace(entry.meta.uid, entry);
        fixture.keys.push_back(key);
    }
    const auto music_source = app_root / TEXTURE_FOLDER / "music.wav";
    fixture.params.profile = "Web";
    fixture.params.deploy_target = target_platform::web;
    fixture.runtime.assets.audio.default_compression = quality::low_quality;
    fixture.editor_defaults.default_compression = quality::normal_quality;
    const auto variants = deployment::get_profile_audio_folder(root, "Web", "app");
    const auto music = variants / "profile_tests" / "music.wav.asset";
    const auto jingle = variants / "profile_tests" / "jingle.wav.asset";

    auto report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.failed.empty() && report.variants == 2 && report.compiled == 2,
          "a profile whose audio default is not the editor's cooks a variant per clip");
    check(ac::is_audio_compiled_with(fixture.keys[0], music, quality::low_quality) && read_clip_codec(music) == "ogg",
          "at the profile's default, as Vorbis");
    check(!is_present(fs::path(music_source).concat(".meta")), "cooking reads a clip's settings without writing them");
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.compiled == 0 && report.variants == 2 && report.removed == 0, "a current variant is reused");

    fixture.runtime.assets.audio.default_compression = quality::none;
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.compiled == 2 && read_clip_codec(music) == "wav" && count_files(variants) == 4,
          "a changed default compiles the variants again in place: None keeps the WAV");

    audio_importer_meta own;
    own.platforms.web.is_overridden = true;
    own.platforms.web.compression = quality::high_quality;
    own.platforms.android.is_overridden = true;
    own.platforms.android.compression = quality::low_quality;
    save_audio_importer(music_source, uids[0], own);
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.compiled == 1 && ac::is_audio_compiled_with(fixture.keys[0], music, quality::high_quality),
          "a clip's own compression for the profile's platform compiles its variant again, and another platform's "
          "is not used");

    write_text(variants / "profile_tests" / "stray.wav.asset", "stray");
    write_text(variants / "elsewhere" / "old.wav.asset.manifest", "stray");
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.compiled == 0 && report.removed == 2 && count_files(variants) == 4 && !is_present(variants / "elsewhere"),
          "files nothing needs are swept, with their folders");

    report = deployment::cook_audio_variants(fixture.make_plan({fs::make_path_key(fixture.keys[1])}));
    check(report.variants == 1 && is_present(jingle), "a left-out clip is not cooked, and its variant is kept for a deploy that ships it");
    fixture.database.erase(hpp::uuid::from_string(uids[1]).value());
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.removed == 2 && !is_present(jingle), "the variant of a clip the project no longer has is deleted");

    // A desktop profile with the editor's default ships the editor's own file, once it is current.
    fixture.params.profile = "Desktop";
    fixture.params.deploy_target = target_platform::desktop;
    fixture.runtime.assets.audio = fixture.editor_defaults;
    const auto desktop_variants = deployment::get_profile_audio_folder(root, "Desktop", "app");
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.variants == 1 && report.compiled == 1,
          "a profile that compiles like the editor gets a variant while the editor's file is missing");
    check(ac::compile_audio_clip(fixture.keys[0], editor_compiled / "music.wav.asset", ac::read_audio_importer(fixture.keys[0]),
                                 quality::normal_quality),
          "the editor's file compiles");
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.variants == 0 && report.compiled == 0 && count_files(desktop_variants) == 0,
          "and ships the editor's current file, its variant deleted");
    fs::remove_all(app_root / TEXTURE_FOLDER, ec);
    fs::remove_all(editor_compiled, ec);
}

/// An OGG file of the tone write_wav writes.
void write_ogg(const fs::path& wav, const fs::path& file)
{
    write_wav(wav);
    unravel::encoded_sound source;
    source.codec = "wav";
    std::ifstream stream(wav, std::ios::binary);
    source.bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    audio::sound_data decoded;
    std::string error;
    std::vector<std::uint8_t> encoded;
    check(unravel::decode_sound(source, decoded, error) && ac::encode_vorbis(decoded, OGG_SOURCE_QUALITY, encoded, error),
          "the OGG source encodes: " + error);
    write_text(file, std::string(encoded.begin(), encoded.end()));
}

/// Clips that are no lossless source, that do not compile, or that libvorbis refuses.
void test_audio_cook_other_sources(const fs::path& root)
{
    std::printf("test_audio_cook_other_sources\n");
    using quality = audio_importer_meta::compression_quality;
    audio_cook_fixture fixture;
    fixture.project = root;
    const auto app_root = fs::resolve_protocol("app:/");
    const auto folder = app_root / TEXTURE_FOLDER;
    const auto editor_compiled = fs::resolve_protocol(ex::get_compiled_directory("app")) / "profile_tests";
    fs::error_code ec;
    fs::remove_all(folder, ec);
    fs::remove_all(editor_compiled, ec);
    const std::string theme = std::string("app:/") + TEXTURE_FOLDER + "/theme.ogg";
    write_ogg(root / "source.wav", folder / "theme.ogg");
    unravel::asset_database::meta entry;
    entry.location = theme;
    entry.meta.uid = hpp::uuid::from_string("50000000-0000-4000-8000-000000000003").value();
    fixture.database.emplace(entry.meta.uid, entry);
    fixture.params.profile = "Web";
    fixture.params.deploy_target = target_platform::web;
    fixture.runtime.assets.audio.default_compression = quality::low_quality;
    fixture.editor_defaults.default_compression = quality::normal_quality;
    const auto theme_compiled = editor_compiled / "theme.ogg.asset";
    check(ac::compile_audio_clip(theme, theme_compiled, ac::read_audio_importer(theme), quality::normal_quality) &&
              read_clip_codec(theme_compiled) == "ogg",
          "an OGG clip compiles to its own bytes");
    auto report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.failed.empty() && report.variants == 0 && report.compiled == 0,
          "a profile whose audio default is not the editor's ships the OGG clip's own compiled file");
    fixture.runtime.assets.audio.default_compression = quality::high_quality;
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.variants == 0 && report.compiled == 0, "whatever its default");

    const auto previous_defaults = ac::get_editor_audio_defaults();
    ac::set_editor_audio_defaults(fixture.editor_defaults);
    const auto importer = ac::read_audio_importer(theme);
    check(ac::compile_audio_clip(theme, theme_compiled, importer, ac::resolve_editor_audio_compression(theme, importer)) &&
              ac::is_compiled_with_parameters(theme_compiled, ac::get_editor_audio_compile_parameters(theme)),
          "a clip compiled as the editor compiles it records the parameters the watcher compares with");
    ac::set_editor_audio_defaults(previous_defaults);

    const std::string loud = std::string("app:/") + TEXTURE_FOLDER + "/loud.wav";
    write_wav(folder / "loud.wav", UNENCODABLE_SAMPLE_RATE);
    const auto loud_compiled = editor_compiled / "loud.wav.asset";
    check(ac::compile_audio_clip(loud, loud_compiled, ac::read_audio_importer(loud), quality::normal_quality) &&
              read_clip_codec(loud_compiled) == "wav",
          "a WAV libvorbis cannot encode (384 kHz) compiles to its own bytes, with a warning");

    const std::string broken = std::string("app:/") + TEXTURE_FOLDER + "/broken.wav";
    write_text(folder / "broken.wav", "not a sound");
    entry.location = broken;
    entry.meta.uid = hpp::uuid::from_string("50000000-0000-4000-8000-000000000004").value();
    fixture.database.emplace(entry.meta.uid, entry);
    report = deployment::cook_audio_variants(fixture.make_plan());
    check(report.failed == std::vector<std::string>{broken}, "a clip that does not decode is reported as failed");
    bool has_thrown = false;
    try
    {
        deployment::cook_audio(fixture.make_plan());
    }
    catch(const std::exception& error)
    {
        has_thrown = std::string(error.what()).find("broken.wav") != std::string::npos;
    }
    check(has_thrown, "and the deploy step stops on it, naming it");
    fs::remove_all(folder, ec);
    fs::remove_all(editor_compiled, ec);
}

/// The folder under the tests' app protocol the foliage test writes its stores to, and its compiled folder there.
constexpr const char* FOLIAGE_TEST_FOLDER = "data/foliage_profile_tests";
constexpr const char* FOLIAGE_TEST_COMPILED = "foliage_profile_tests";

/// Writes a store of a grid of @p side by @p side plants to @p file, the .finst source the foliage tools write.
void write_foliage_store(const fs::path& file, int side)
{
    std::vector<unravel::foliage_placement> plants;
    for(int x = 0; x < side; ++x)
    {
        for(int z = 0; z < side; ++z)
        {
            unravel::foliage_placement plant;
            plant.position = math::vec3(float(x) * 3.0f, 0.0f, float(z) * 3.0f);
            plants.push_back(plant);
        }
    }
    auto store = std::make_shared<unravel::foliage_store>();
    store->add(plants);
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    unravel::save_to_file(file.string(), store);
}

/// How many plants of the store in @p file have a thinning rank below @p density; -1 when it does not load.
auto count_foliage_below(const fs::path& file, float density) -> int
{
    auto store = std::make_shared<unravel::foliage_store>();
    if(!unravel::load_from_file_bin(file.string(), store))
    {
        return -1;
    }
    int count = 0;
    for(const auto& cell : store->get_cells())
    {
        for(const auto& instance : cell.instances)
        {
            count += unravel::foliage_thinning_rank(instance.id) < density ? 1 : 0;
        }
    }
    return count;
}

/// How many plants the store in @p file holds; -1 when it does not load.
auto count_foliage(const fs::path& file) -> int
{
    return count_foliage_below(file, 2.0f);
}

void test_foliage_variants(const fs::path& root)
{
    std::printf("test_foliage_variants\n");
    constexpr const char* uid = "60000000-0000-4000-8000-000000000001";
    const auto app_root = fs::resolve_protocol("app:/");
    const auto source = app_root / FOLIAGE_TEST_FOLDER / "meadow.finst";
    const auto key = std::string("app:/") + FOLIAGE_TEST_FOLDER + "/meadow.finst";
    const auto editor_compiled = fs::resolve_protocol(ex::get_compiled_directory("app")) / FOLIAGE_TEST_COMPILED;
    fs::error_code ec;
    fs::remove_all(app_root / FOLIAGE_TEST_FOLDER, ec);
    fs::remove_all(editor_compiled, ec);
    write_foliage_store(source, 20);
    unravel::asset_database::database_t database;
    unravel::asset_database::meta entry;
    entry.location = key;
    entry.meta.uid = hpp::uuid::from_string(uid).value();
    database.emplace(entry.meta.uid, entry);
    deploy_settings params;
    params.profile = "Android";
    params.deploy_target = target_platform::android;
    settings runtime;
    runtime.graphics.foliage.density_scale = 0.5f;
    const auto make_plan = [&](const deployment::left_out_assets& left_out = {})
    {
        return deployment::make_foliage_cook_plan(root, params, runtime, database, left_out);
    };
    const auto variants = deployment::get_profile_foliage_folder(root, "Android", "app");
    const auto variant = variants / FOLIAGE_TEST_COMPILED / "meadow.finst.asset";

    check(!deployment::make_foliage_cook_plan(root, params, runtime, {}, {}).has_work(),
          "a project without foliage and without foliage variants has no foliage cook");
    auto plan = make_plan();
    check(plan.density == 0.5f && plan.has_work(), "the plan takes the profile's foliage Density Scale");
    auto report = deployment::cook_foliage_variants(plan);
    check(report.failed.empty() && report.variants == 1 && report.compiled == 1, "a profile that draws fewer plants cooks a variant");
    const int kept = count_foliage_below(source, 0.5f);
    check(kept > 0 && kept < 400 && count_foliage(variant) == kept,
          "it holds exactly the plants whose rank is below the density: " + std::to_string(count_foliage(variant)) + " of 400");
    check(ac::is_foliage_instances_compiled(key, variant, 0.5f) && !ac::is_foliage_instances_compiled(key, variant),
          "its manifest names the density, so it never passes for the editor's file");
    report = deployment::cook_foliage_variants(make_plan());
    check(report.compiled == 0 && report.variants == 1 && report.removed == 0, "a current variant is reused");

    runtime.graphics.foliage.density_scale = 0.25f;
    report = deployment::cook_foliage_variants(make_plan());
    check(report.compiled == 1 && count_foliage(variant) == count_foliage_below(source, 0.25f) && count_files(variants) == 2,
          "a lower density compiles the variant again in place");
    write_foliage_store(source, 24);
    report = deployment::cook_foliage_variants(make_plan());
    check(report.compiled == 1 && count_foliage(variant) == count_foliage_below(source, 0.25f),
          "an edited store compiles its variant again");

    report = deployment::cook_foliage_variants(make_plan({fs::make_path_key(key)}));
    check(report.variants == 0 && report.removed == 0 && is_present(variant),
          "a left-out store is not cooked, and its variant is kept for a deploy that ships it");

    // A profile that draws every plant ships the editor's own file, once it is current.
    runtime.graphics.foliage.density_scale = 1.0f;
    params.profile = "Desktop";
    params.deploy_target = target_platform::desktop;
    const auto desktop_variants = deployment::get_profile_foliage_folder(root, "Desktop", "app");
    report = deployment::cook_foliage_variants(make_plan());
    check(report.variants == 1 && report.compiled == 1 &&
              count_foliage(desktop_variants / FOLIAGE_TEST_COMPILED / "meadow.finst.asset") == 576,
          "a profile that draws every plant gets a whole variant while the editor's file is missing");
    check(ac::compile_foliage_instances(key, editor_compiled / "meadow.finst.asset") &&
              count_foliage(editor_compiled / "meadow.finst.asset") == 576,
          "the editor's file compiles with every plant");
    report = deployment::cook_foliage_variants(make_plan());
    check(report.variants == 0 && report.compiled == 0 && count_files(desktop_variants) == 0,
          "and ships the editor's current file, its variant deleted");

    write_text(source, "not a store");
    params.profile = "Android";
    params.deploy_target = target_platform::android;
    runtime.graphics.foliage.density_scale = 0.5f;
    report = deployment::cook_foliage_variants(make_plan());
    check(report.failed.size() == 1 && report.failed.front() == key, "a store that does not load fails its cook");
    bool threw = false;
    try
    {
        deployment::cook_foliage(make_plan());
    }
    catch(const std::exception&)
    {
        threw = true;
    }
    check(threw, "and the deploy step with it");
    fs::remove_all(app_root / FOLIAGE_TEST_FOLDER, ec);
    fs::remove_all(editor_compiled, ec);
}

/// The folder under the tests' app protocol the destructible test writes its recipes to, and its compiled folder there.
constexpr const char* DESTRUCTIBLE_TEST_FOLDER = "data/destructible_profile_tests";
constexpr const char* DESTRUCTIBLE_TEST_COMPILED = "destructible_profile_tests";

/// Writes a recipe of @p pieces pieces without a model to @p file, as a .destructible file: its compile cuts nothing.
void write_destructible_recipe(const fs::path& file, std::uint32_t pieces)
{
    auto asset = std::make_shared<unravel::destructible>();
    asset->recipe.piece_count = pieces;
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    unravel::save_to_file(file.string(), asset);
}

/// Writes a compiled destructible of @p pieces pieces over @p file, leaving the manifest beside it as it was.
void write_compiled_pieces(const fs::path& file, std::size_t pieces)
{
    auto asset = std::make_shared<unravel::destructible>();
    asset->pieces.resize(pieces);
    unravel::save_to_file_bin(file.string(), asset);
}

/// The project audit's piece issues for a destructible at @p key the editor cut into 40 pieces, shipped by an Android
/// profile of @p root whose Max Destructible Pieces is @p limit, with a guideline of 10 pieces.
auto audit_destructible_pieces(const fs::path& root, const std::string& key, int limit) -> std::vector<audit::issue>
{
    audit::input in;
    in.project_root = root;
    audit::asset_record asset;
    asset.key = key;
    audit::destructible_facts facts;
    facts.pieces = 40;
    asset.facts.destructible = facts;
    in.assets = {asset};
    audit::profile_record profile;
    profile.name = "Android";
    profile.platform = target_platform::android;
    profile.deploy.deploy_target = target_platform::android;
    profile.deploy.profile = profile.name;
    profile.resolved.physics.max_destructible_pieces = limit;
    deployment::content_entry entry;
    entry.key = key;
    entry.is_used = true;
    entry.use = deployment::content_reason::scene;
    profile.content.entries.push_back(entry);
    profile.content.build_index();
    in.profiles = {profile};
    audit::config config;
    const auto* rule = audit::find_rule(audit::rules::DESTRUCTIBLE_MANY_PIECES);
    config.set_threshold(*rule, audit::thresholds::MAX_PIECES, target_platform::android, 10);
    std::vector<audit::issue> issues;
    audit::detail::rule_context context(in, config, issues);
    audit::detail::check_assets(context);
    return issues;
}

void test_destructible_variants(const fs::path& root)
{
    std::printf("test_destructible_variants\n");
    constexpr const char* uid = "60000000-0000-4000-8000-000000000002";
    const auto app_root = fs::resolve_protocol("app:/");
    const auto source = app_root / DESTRUCTIBLE_TEST_FOLDER / "crate.destructible";
    const auto key = std::string("app:/") + DESTRUCTIBLE_TEST_FOLDER + "/crate.destructible";
    const auto editor_compiled = fs::resolve_protocol(ex::get_compiled_directory("app")) / DESTRUCTIBLE_TEST_COMPILED;
    const auto editor_file = editor_compiled / "crate.destructible.asset";
    fs::error_code ec;
    fs::remove_all(app_root / DESTRUCTIBLE_TEST_FOLDER, ec);
    fs::remove_all(editor_compiled, ec);
    write_destructible_recipe(source, 40);
    unravel::asset_database::database_t database;
    unravel::asset_database::meta entry;
    entry.location = key;
    entry.meta.uid = hpp::uuid::from_string(uid).value();
    database.emplace(entry.meta.uid, entry);
    deploy_settings params;
    params.profile = "Android";
    params.deploy_target = target_platform::android;
    settings runtime;
    runtime.physics.max_destructible_pieces = 300;
    const auto make_plan = [&](const deployment::left_out_assets& left_out = {})
    {
        return deployment::make_destructible_cook_plan(root, params, runtime, database, left_out);
    };
    const auto variants = deployment::get_profile_destructible_folder(root, "Android", "app");
    const auto variant = variants / DESTRUCTIBLE_TEST_COMPILED / "crate.destructible.asset";

    check(!deployment::make_destructible_cook_plan(root, params, runtime, {}, {}).has_work(),
          "a project without destructibles and without destructible variants has no destructible cook");
    // The editor's current file, cut into 40 pieces: the recipe has no model, so the pieces are written over it.
    require(ac::compile_destructible(key, editor_file) && ac::is_destructible_compiled(key, editor_file),
            "the editor's file compiles");
    write_compiled_pieces(editor_file, 40);
    std::uint32_t counted = 0;
    check(unravel::load_piece_count_from_file_bin(editor_file.string(), counted) && counted == 40,
          "the deploy reads the pieces of the editor's file from its first bytes");
    auto plan = make_plan();
    check(plan.max_pieces == 300 && plan.has_work(), "the plan takes the profile's Max Destructible Pieces");
    auto report = deployment::cook_destructible_variants(plan);
    check(report.failed.empty() && report.variants == 0 && report.compiled == 0,
          "a destructible within the profile's limit ships the editor's file");

    runtime.physics.max_destructible_pieces = 10;
    report = deployment::cook_destructible_variants(make_plan());
    check(report.failed.empty() && report.variants == 1 && report.compiled == 1 && is_present(variant),
          "one the editor cut into more pieces than the limit gets a variant");
    check(ac::is_destructible_compiled(key, variant, 10) && !ac::is_destructible_compiled(key, variant),
          "its manifest names the limit, so it never passes for the editor's file");
    report = deployment::cook_destructible_variants(make_plan());
    check(report.compiled == 0 && report.variants == 1 && report.removed == 0, "a current variant is reused");
    runtime.physics.max_destructible_pieces = 8;
    report = deployment::cook_destructible_variants(make_plan());
    check(report.compiled == 1 && ac::is_destructible_compiled(key, variant, 8) && count_files(variants) == 2,
          "a lower limit cuts the variant again in place");
    write_compiled_pieces(variant, 20);
    const auto issues = audit_destructible_pieces(root, key, 8);
    check(issues.size() == 1 && issues.front().message.find("cut into 20 pieces") != std::string::npos,
          "the project audit reads the pieces of the profile's current cut, which can stay above its limit");
    check(audit_destructible_pieces(root, key, 9).empty(),
          "without a current cut it counts on the limit the deploy cuts to");
    report = deployment::cook_destructible_variants(make_plan({fs::make_path_key(key)}));
    check(report.variants == 0 && report.removed == 0 && is_present(variant),
          "a left-out destructible is not cooked, and its variant is kept for a deploy that ships it");
    runtime.physics.max_destructible_pieces = 0;
    report = deployment::cook_destructible_variants(make_plan());
    check(report.variants == 0 && report.compiled == 0 && count_files(variants) == 0,
          "a profile without a limit ships the editor's file, its variant deleted");

    write_text(source, "not a destructible");
    runtime.physics.max_destructible_pieces = 10;
    report = deployment::cook_destructible_variants(make_plan());
    check(report.failed.size() == 1 && report.failed.front() == key, "a destructible that does not load fails its cook");
    fs::remove_all(app_root / DESTRUCTIBLE_TEST_FOLDER, ec);
    fs::remove_all(editor_compiled, ec);
}

void test_shader_cook(const fs::path& root)
{
    std::printf("test_shader_cook\n");
    require_tool("shaderc");
    deployment::shader_cook_protocol engine;
    engine.variants = deployment::get_profile_shaders_folder(root, "Web", "engine");
    engine.shaders.shipped = {"engine:/data/shaders/fs_blit.eshader"};
    engine.shaders.left_out = {"engine:/data/shaders/fs_left_out.eshader"};
    deployment::shader_cook_plan plan;
    plan.profile = "Web";
    plan.renderers = {".wgsl"};
    plan.protocols = {engine};
    const auto cooked = engine.variants / "shaders/fs_blit.eshader.asset.wgsl";
    const auto left_out = engine.variants / "shaders/fs_left_out.eshader.asset.wgsl";
    const auto stray = engine.variants / "shaders/fs_gone.eshader.asset.wgsl";
    write_text(left_out, "left out");
    write_text(stray, "stray");
    auto report = deployment::cook_shader_variants(plan);
    check(report.failed.empty() && report.variants == 1 && report.compiled == 1 && is_present(cooked) &&
              is_present(fs::path(cooked).concat(".manifest")),
          "a web profile cooks its shaders to WGSL, each with a manifest");
    check(report.removed == 1 && !is_present(stray) && is_present(left_out),
          "a file no shader needs is swept, a left-out shader's is kept");
    report = deployment::cook_shader_variants(plan);
    check(report.failed.empty() && report.compiled == 0 && report.variants == 1 && report.removed == 0, "a current cooked shader is reused");
}

void test_web_profile(const fs::path& root)
{
    std::printf("test_web_profile\n");
    settings base;
    deploy_settings deploy_base;
    auto web = deployment::make_profile("Web", target_platform::web, base);
    check(web.web.texture_compression == unravel::deploy_texture_compression::bc, "a web profile cooks BC textures by default");
    using compression = unravel::deploy_texture_compression;
    check(deployment::get_web_texture_sets(web.web) == std::vector<compression>{compression::bc, compression::astc},
          "and an ASTC set for the phones that read no BC");
    web.web.texture_compression = unravel::deploy_texture_compression::astc;
    check(deployment::get_web_texture_sets(web.web) == std::vector<compression>{compression::astc},
          "a phone format the same as the texture format ships one set");
    web.web.phone_texture_compression = unravel::deploy_texture_compression::etc2;
    check(web.web.lowers_settings_on_phones, "a web profile lowers its settings in the browsers of phones by default");
    web.web.lowers_settings_on_phones = false;
    check(web.web.graphics == unravel::web_graphics::webgpu && web.web.fallback_notice == unravel::web_fallback_notice::tell &&
              web.web.run_graphics == unravel::web_run_graphics::automatic,
          "a web profile renders with WebGPU only and, once WebGL 2 is allowed, tells the player when it stands in");
    web.web.graphics = unravel::web_graphics::webgpu_then_webgl2;
    web.web.fallback_notice = unravel::web_fallback_notice::ask;
    web.web.help_link = "https://example.com/webgpu";
    web.web.run_graphics = unravel::web_run_graphics::webgl2;
    check(deployment::save_profile(root, web).is_ok(), "a web profile saves");
    const auto list = deployment::load_profiles(root, base, deploy_base);
    check(list.warnings.empty() && list.profiles.size() == 1 && list.profiles.front().platform == target_platform::web &&
              list.profiles.front().settings.is_overridden("graphics/limits/global_illumination"),
          "and loads as a web profile with its starting values");
    check(list.profiles.size() == 1 && list.profiles.front().web.texture_compression == unravel::deploy_texture_compression::astc &&
              list.profiles.front().web.phone_texture_compression == unravel::deploy_texture_compression::etc2,
          "with its texture formats");
    check(list.profiles.size() == 1 && !list.profiles.front().web.lowers_settings_on_phones,
          "and whether it lowers its settings on phones");
    check(list.profiles.size() == 1 && list.profiles.front().web.graphics == unravel::web_graphics::webgpu_then_webgl2 &&
              list.profiles.front().web.fallback_notice == unravel::web_fallback_notice::ask &&
              list.profiles.front().web.help_link == "https://example.com/webgpu" &&
              list.profiles.front().web.run_graphics == unravel::web_run_graphics::webgl2,
          "and its graphics APIs with what the page does when WebGL 2 stands in");
    deploy_settings params;
    params.deploy_target = target_platform::web;
    params.web.texture_compression = unravel::deploy_texture_compression::astc;
    check(deployment::get_profile_texture_target(params, base).family == ac::texture_compression_family::astc &&
              deployment::get_profile_texture_target(params, base).platform == target_platform::web,
          "a web deploy cooks its textures to the profile's formats");
}

void test_phone_runtime_values()
{
    std::printf("test_phone_runtime_values\n");
    settings base;
    base.assets.texture.default_max_size = texture_importer_meta::texture_size::size_4096;
    base.graphics.material_quality = unravel::material_graph_quality::high;
    base.graphics.foliage.density_scale = 1.0f;
    base.graphics.foliage.distance_scale = 1.5f;
    auto phone = base;
    deployment::apply_phone_runtime_values(phone);
    const auto& limits = phone.graphics.limits;
    check(!limits.global_illumination && !limits.screen_space_reflections && !limits.screen_space_indirect_lighting &&
              !limits.ambient_occlusion && !limits.volumetric_fog && !limits.soft_shadows && !limits.contact_shadows &&
              !limits.subsurface && !limits.volumetric_clouds && !limits.detailed_indirect_lighting &&
              !limits.full_precision_light_targets && limits.max_anti_aliasing == unravel::anti_aliasing_limit::fxaa,
          "a phone's browser runs without the effects a new Android profile starts without");
    check(phone.graphics.foliage.density_scale < base.graphics.foliage.density_scale &&
              phone.graphics.foliage.distance_scale < 1.0f && phone.graphics.foliage.shadow_wind_distance == 0.0f,
          "with fewer plants drawn less far, their shadows still");
    check(phone.graphics.terrain.pixel_error > base.graphics.terrain.pixel_error, "and coarser distant terrain");
    const auto& phone_terrain = phone.graphics.terrain;
    const auto& base_terrain = base.graphics.terrain;
    check(phone_terrain.get_sun_shadow_resolution() < base_terrain.get_sun_shadow_resolution() &&
              phone_terrain.get_sun_shadow_passes_per_frame() < base_terrain.get_sun_shadow_passes_per_frame(),
          "with a smaller terrain sun shadow map built over a few frames");
    auto unshadowed = base;
    unshadowed.graphics.terrain.sun_shadows = settings::graphics_settings::terrain_settings::sun_shadow_size::off;
    deployment::apply_phone_runtime_values(unshadowed);
    check(unshadowed.graphics.terrain.get_sun_shadow_resolution() == 0, "and terrain sun shadows turned off stay off");
    check(phone.graphics.reflection_probe_faces_per_frame < base.graphics.reflection_probe_faces_per_frame &&
              phone.graphics.particles.force_half_resolution,
          "fewer reflection probe faces a frame and particles at half resolution");
    check(phone.assets.texture.default_max_size == base.assets.texture.default_max_size &&
              phone.graphics.material_quality == base.graphics.material_quality &&
              phone.physics.max_destructible_pieces == base.physics.max_destructible_pieces,
          "while the textures, the materials and the destructibles' pieces stay as the profile cooks them");
    auto android = deployment::resolve_settings(base, deployment::make_profile("Android", target_platform::android, base));
    android.assets = base.assets;
    android.graphics.material_quality = base.graphics.material_quality;
    android.physics.max_destructible_pieces = base.physics.max_destructible_pieces;
    android.build = phone.build;
    check(android == phone, "the same values a new Android profile starts with, but for what a deploy cooks");
    auto lower = base;
    lower.graphics.foliage.density_scale = 0.1f;
    lower.graphics.limits.max_bloom_mips = 2;
    lower.graphics.reflection_probe_faces_per_frame = 1;
    deployment::apply_phone_runtime_values(lower);
    check(lower.graphics.foliage.density_scale == 0.1f && lower.graphics.limits.max_bloom_mips == 2 &&
              lower.graphics.reflection_probe_faces_per_frame == 1,
          "and none it lowers is raised where the profile asks for less");
}

void run_settings_profiles_suite(rtti::context& ctx)
{
    const auto temp = get_temp_folder();
    fs::error_code ec;
    fs::remove_all(temp, ec);
    try
    {
        RUN_CASE(test_document_paths());
        RUN_CASE(test_phone_runtime_values());
        RUN_CASE(test_sparse_overrides());
        RUN_CASE(test_profile_files(temp / "files"));
        RUN_CASE(test_legacy_project(temp / "legacy"));
        RUN_CASE(test_project_profiles(temp / "project"));
        RUN_CASE(test_unreadable_profile(temp / "unreadable"));
        RUN_CASE(test_astc_blocks());
        RUN_CASE(test_texture_parameters());
        RUN_CASE(test_mesh_cluster_triangles());
        RUN_CASE(test_srgb_textures(temp / "srgb"));
        RUN_CASE(test_alpha_coverage_mips(temp / "alpha_coverage"));
        RUN_CASE(test_engine_texture_plan(temp / "engine_texture_plan"));
        RUN_CASE(test_texture_variants(temp / "variants"));
        RUN_CASE(test_normal_map_variants(ctx, temp / "normal_variants"));
        RUN_CASE(test_audio_variants(temp / "audio_variants"));
        RUN_CASE(test_audio_cook_other_sources(temp / "audio_sources"));
        RUN_CASE(test_foliage_variants(temp / "foliage_variants"));
        RUN_CASE(test_destructible_variants(temp / "destructible_variants"));
        RUN_CASE(test_shader_cook(temp / "shaders"));
        RUN_CASE(test_web_profile(temp / "web"));
    }
    catch(const std::exception& ex)
    {
        check(false, std::string("unexpected exception: ") + ex.what());
    }
    fs::remove_all(temp, ec);
}

} // namespace

REGISTER_TEST_SUITE("settings profiles", run_settings_profiles_suite, {.lane = ::unravel::suite_lane::tools})
