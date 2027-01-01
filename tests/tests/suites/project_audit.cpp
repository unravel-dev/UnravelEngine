/*
 * The project audit (editor/core/audit):
 *   - audit settings: written and read back alike, a newer version refused, ignores kept with their reasons, a
 *     threshold equal to the rule's own dropped from the file;
 *   - reports: written and read back alike, a newer version refused, CSV fields quoted, two reports compared;
 *   - asset rules: an uncompressed texture's size, a texture over the platform's side, a large decoded clip, a mesh
 *     without LODs, duplicate files, each only for the profiles that ship the asset and over their thresholds;
 *   - normal maps: a compiled map's green direction read from its texels or its source's name, and the issue and
 *     fix for one that points down;
 *   - settings rules: a phone or browser profile costlier than its platform's start, a high physics rate; one issue
 *     for profiles that find the same, profiles joined;
 *   - scene rules: missing references named by entity, components a profile's limits turn off;
 *   - a mesh a Foliage Type draws without Preserve Area, one issue naming every type that draws it;
 *   - destructibles: their pieces and what their cut found read from the compiled file, one cut into more pieces than
 *     the platform's guideline in its build (no more than the profile's Max Destructible Pieces), one whose model has
 *     holes, and the debris bodies and piece limit phones and browsers start with;
 *   - code rules: the analysis tool on a compiled script finds every rule's pattern on the update method's path, a
 *     cached lambda is no allocation, and findings of one method and target make one issue;
 *   - deploy reports: files listed with their categories, two reports compared.
 */

#include "../tests.h"
#include "normal_map_fixture.h"

#include <asset_compiler/normal_map_green.h>
#include <asset_compiler/texture_target.h>
#include <audit/audit_catalog.h>
#include <audit/audit_code.h>
#include <audit/audit_config.h>
#include <audit/audit_facts.h>
#include <engine/physics/physics_types.h>
#include <audit/audit_report_io.h>
#include <audit/audit_rules.h>
#include <audit/audit_run.h>
#include <audit/audit_settings_table.h>
#include <deploy/deploy_report.h>
#include <deploy/profile.h>
#include <dotnetpp/dotnet_jit.h>
#include <engine/assets/asset_manager.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <engine/meta/rendering/render_texture.hpp>
#include <engine/meta/video/video_clip.hpp>
#include <engine/scripting/ecs/systems/script_system.h>
#include <filesystem/filesystem.h>
#include <process/subprocess.hpp>
#include <uuid/generate_uuid.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace unravel::test;

namespace
{
namespace audit = unravel::audit;
namespace deployment = unravel::deployment;
using unravel::target_platform;

constexpr std::uint64_t MIB = 1024 * 1024;

auto count_rule(const std::vector<audit::issue>& issues, const std::string& rule) -> std::size_t
{
    return static_cast<std::size_t>(std::count_if(issues.begin(),
                                                  issues.end(),
                                                  [&rule](const audit::issue& item)
                                                  {
                                                      return item.rule == rule;
                                                  }));
}

auto find_rule_issue(const std::vector<audit::issue>& issues, const std::string& rule) -> const audit::issue*
{
    const auto found = std::find_if(issues.begin(),
                                    issues.end(),
                                    [&rule](const audit::issue& item)
                                    {
                                        return item.rule == rule;
                                    });
    return found != issues.end() ? &*found : nullptr;
}

auto contains(const std::string& text, const std::string& part) -> bool
{
    return text.find(part) != std::string::npos;
}

/// A profile that ships every asset the content lists, as used.
auto make_profile(const std::string& name, target_platform platform, const std::vector<std::string>& shipped)
    -> audit::profile_record
{
    audit::profile_record profile;
    profile.name = name;
    profile.platform = platform;
    profile.deploy.deploy_target = platform;
    profile.deploy.profile = name;
    profile.start = profile.resolved;
    for(const auto& key : shipped)
    {
        deployment::content_entry entry;
        entry.key = key;
        entry.is_used = true;
        entry.use = deployment::content_reason::scene;
        profile.content.entries.push_back(entry);
    }
    profile.content.build_index();
    return profile;
}

auto make_texture(const std::string& key, std::uint32_t side, bool is_compressed) -> audit::asset_record
{
    auto importer = std::make_shared<unravel::texture_importer_meta>();
    importer->quality.max_size = unravel::texture_importer_meta::texture_size::size_4096;
    importer->quality.compression = is_compressed ? unravel::texture_importer_meta::compression_quality::normal_quality
                                                  : unravel::texture_importer_meta::compression_quality::none;
    audit::asset_record asset;
    asset.key = key;
    asset.importer = importer;
    audit::texture_facts facts;
    facts.width = side;
    facts.height = side;
    facts.mips = 1;
    facts.format = is_compressed ? "BC7" : "RGBA8";
    facts.is_compressed = is_compressed;
    facts.bits_per_pixel = is_compressed ? 8 : 32;
    asset.facts.texture = facts;
    return asset;
}

/// Runs one family of rules over the input with default settings.
template<typename Check>
auto check_with(const audit::input& in, Check check, const audit::config& settings = {}) -> std::vector<audit::issue>
{
    std::vector<audit::issue> issues;
    audit::detail::rule_context context(in, settings, issues);
    check(context);
    return issues;
}

void test_config_round_trip()
{
    audit::config value;
    value.ignore("texture.uncompressed|asset:app:/data/a.png", "Pixel art: compression blurs it.");
    value.set_rule_enabled(audit::rules::CODE_OBJECT, false);
    const auto* oversized = audit::find_rule(audit::rules::TEXTURE_OVERSIZED);
    require(oversized != nullptr, "the catalog has the oversized texture rule");
    value.set_threshold(*oversized, audit::thresholds::MAX_SIDE, target_platform::android, 1024);

    audit::config read;
    std::string error;
    check(audit::read_config(audit::write_config(value), read, error), "a written config reads back: " + error);
    check(read == value, "the config reads back alike");
    check(read.find_ignore("texture.uncompressed|asset:app:/data/a.png") != nullptr &&
              read.find_ignore("texture.uncompressed|asset:app:/data/a.png")->reason == "Pixel art: compression blurs it.",
          "an ignore keeps its reason");
    check(!read.is_rule_enabled(audit::rules::CODE_OBJECT) && read.is_rule_enabled(audit::rules::CODE_LINQ),
          "a disabled rule stays disabled and the others run");
    check(read.get_threshold(*oversized, audit::thresholds::MAX_SIDE, target_platform::android) == 1024 &&
              read.get_threshold(*oversized, audit::thresholds::MAX_SIDE, target_platform::desktop) == 4096,
          "a threshold set for one platform leaves the others at the rule's own");

    read.set_threshold(*oversized, audit::thresholds::MAX_SIDE, target_platform::android, 2048);
    check(read.thresholds.empty(), "a threshold set back to the rule's own leaves the file");
    check(read.unignore("texture.uncompressed|asset:app:/data/a.png") && read.ignores.empty(), "an issue can stop being ignored");
    check(!read.unignore("missing"), "stopping to ignore an issue that is not ignored changes nothing");

    std::string newer = audit::write_config(value);
    const auto version = newer.find("\"version\": 1");
    require(version != std::string::npos, "the config names its version");
    newer.replace(version, std::string("\"version\": 1").size(), "\"version\": 99");
    audit::config refused;
    check(!audit::read_config(newer, refused, error) && contains(error, "newer engine"), "a newer config is refused");
}

auto make_sample_report() -> audit::report
{
    audit::report value;
    value.engine_version = "1.2.0-320";
    value.project = "Sample";
    value.finished_at = 1763460000;
    value.seconds = 2.5;
    value.profiles = {"Desktop", "Android"};
    audit::issue item;
    item.rule = audit::rules::MISSING_ASSET;
    item.level = audit::severity::error;
    item.areas = audit::area::correctness | audit::area::quality;
    item.where = {audit::subject_kind::entity, "app:/data/Main.spfb", "b90b71f4-1e48-394d-be48-957f76567566", "Root/Player", 0};
    item.discriminator = "uid";
    item.message = "A material field refers to the asset x, which is not in the project.";
    item.details = {"Android: a new string."};
    item.lines = {4, 9};
    item.call_path = {"A.OnUpdate", "A.Move"};
    item.profiles = {"Android"};
    item.fix = audit::fixes::COMPRESS_TEXTURE;
    item.is_ignored = true;
    item.ignore_reason = "Comma, \"quotes\" and a line\nbreak.";
    value.issues.push_back(item);
    audit::insight_table table{"textures", "Textures", "Every texture.", {"Texture", "Width"}, {}};
    audit::insight_cell number;
    number.text = "2048";
    number.number = 2048;
    number.is_number = true;
    table.rows.push_back({{"app:/data/a.png", 0, false, "app:/data/a.png"}, number});
    value.insights.push_back(table);
    value.notes = {"The script analysis was not asked for."};
    return value;
}

void test_report_round_trip()
{
    const auto value = make_sample_report();
    audit::report read;
    std::string error;
    require(audit::read_report(audit::write_report(value), read, error), "a written report reads back: " + error);
    require(read.issues.size() == 1 && read.insights.size() == 1, "the report keeps its issues and insights");
    const auto& item = read.issues.front();
    check(item.get_id() == value.issues.front().get_id(), "an issue keeps its id");
    check(item.level == audit::severity::error && item.areas == value.issues.front().areas, "an issue keeps its severity and areas");
    check(item.where == value.issues.front().where, "an issue keeps its subject, the entity's label included");
    check(item.details == value.issues.front().details && item.profiles == value.issues.front().profiles &&
              item.fix == value.issues.front().fix,
          "an issue keeps its details, profiles and fix");
    check(item.lines == value.issues.front().lines && item.call_path == value.issues.front().call_path,
          "an issue keeps its lines and its call path");
    check(item.is_ignored && item.ignore_reason == value.issues.front().ignore_reason, "an issue keeps its ignore");
    check(read.insights.front().rows.front()[1].is_number && read.insights.front().rows.front()[1].number == 2048,
          "an insight keeps its numbers");
    check(read.notes == value.notes && read.engine_version == "1.2.0-320", "a report keeps its notes and engine version");
    check(read.count(audit::severity::error) == 0, "an ignored issue leaves the counts");

    const auto csv = audit::write_issues_csv(value);
    check(contains(csv, "\"Comma, \"\"quotes\"\" and a line\nbreak.\""), "a CSV field with separators is quoted, its quotes doubled");
    check(csv.rfind("Severity,Rule,Title", 0) == 0, "the CSV starts with its header");
    check(contains(csv, ",\"4, 9\",") && contains(csv, "A.OnUpdate > A.Move"), "the CSV lists the lines and the call path");

    auto newer = value;
    newer.issues.front().where.key = "app:/data/Other.spfb";
    const auto change = audit::compare_reports(value, newer);
    check(change.added.size() == 1 && change.fixed.size() == 1, "a moved subject is a new issue and a fixed one");

    // A rule a run did not check (turned off, or its input not read) neither finds nor fixes anything.
    auto checked = value;
    checked.checked_rules = {audit::rules::MISSING_ASSET, audit::rules::DEPLOY_PROBLEM};
    audit::report read_checked;
    require(audit::read_report(audit::write_report(checked), read_checked, error), "a report with its checked rules reads back");
    check(read_checked.checked_rules == checked.checked_rules, "a report keeps the rules it checked");
    auto without_rule = checked;
    without_rule.issues.clear();
    without_rule.checked_rules = {audit::rules::DEPLOY_PROBLEM};
    check(audit::compare_reports(checked, without_rule).fixed.empty(),
          "an issue of a rule the newer run did not check is not counted as gone");
    check(audit::compare_reports(without_rule, checked).added.empty(),
          "an issue of a rule the older run did not check is not counted as new");
    without_rule.checked_rules = {audit::rules::MISSING_ASSET};
    check(audit::compare_reports(checked, without_rule).fixed.size() == 1, "an issue both runs checked counts as gone when it is gone");
}

void test_texture_facts_from_compiled_file()
{
    // A compiled KTX2 texture larger than the header read: its levels run past the first bytes, so the first parse
    // fails and the whole file is read. Neither attempt may assert.
    // The engine's compiled files sit beside its script library.
    const auto file = fs::resolve_protocol(unravel::script_system::get_lib_compiled_key("engine")).parent_path() / "logos" /
                      "made_with.png.asset";
    fs::error_code ec;
    if(!fs::exists(file, ec))
    {
        skip("the engine's compiled logo texture is not in this build's data");
    }
    audit::asset_record asset;
    asset.key = "engine:/data/logos/made_with.png";
    asset.importer = std::make_shared<unravel::texture_importer_meta>();
    asset.compiled_files = {file};
    const auto facts = audit::read_asset_facts(asset, nullptr);
    require(facts.texture.has_value(), "the compiled texture's facts are read");
    check(facts.texture->width > 0 && facts.texture->height > 0 && !facts.texture->format.empty(),
          "the texture's size and format come from its container");
}

void test_facts_without_import_settings(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder, ec);

    // A Render Texture and a Video Clip have no import settings: the run knows them by their keys.
    const auto screen_file = folder / "Screen.rtex.asset";
    unravel::render_texture_desc screen;
    screen.width = 640;
    screen.height = 360;
    unravel::save_to_file_bin(screen_file.string(), screen);
    audit::asset_record screen_asset;
    screen_asset.key = "app:/data/Screen.rtex";
    screen_asset.compiled_files = {screen_file};
    const auto screen_facts = audit::read_asset_facts(screen_asset, nullptr);
    check(screen_facts.render_texture && screen_facts.render_texture->width == 640 && screen_facts.render_texture->height == 360,
          "a Render Texture's size is read from its compiled file");

    // A clip whose table of pictures is far larger than the bytes the description is read from.
    const auto intro_file = folder / "Intro.mp4.asset";
    unravel::video_clip intro;
    intro.codec = unravel::video_codec::h265;
    intro.width = 3840;
    intro.height = 2160;
    intro.bit_depth = 10;
    intro.chroma = unravel::video_chroma::yuv444;
    intro.duration_us = 5000000;
    for(std::uint32_t index = 0; index < 16 * 1024; ++index)
    {
        intro.access_units.push_back({index, 1, std::int64_t(index), index == 0});
    }
    require(unravel::save_to_file_bin(intro_file.string(), intro), "the compiled clip is written");
    audit::asset_record intro_asset;
    intro_asset.key = "app:/data/Intro.mp4";
    intro_asset.compiled_files = {intro_file};
    const auto intro_facts = audit::read_asset_facts(intro_asset, nullptr);
    require(intro_facts.video.has_value(), "a Video Clip's description is read from its compiled file");
    check(intro_facts.video->codec == unravel::video_codec::h265 && intro_facts.video->width == 3840 &&
              intro_facts.video->height == 2160 && intro_facts.video->bit_depth == 10 &&
              intro_facts.video->chroma == unravel::video_chroma::yuv444,
          "the clip's codec, size, bit depth and chroma come from its first bytes");

    unravel::video_clip description;
    check(unravel::load_description_from_file_bin(intro_file.string(), description) && description.duration_us == 5000000 &&
              description.access_units.empty(),
          "a clip's description reads alone, without its units");
    check(!unravel::load_description_from_file_bin(screen_file.string(), description),
          "a compiled file of another kind is not read as a clip's description");
}

auto make_video_clip(const std::string& key, const audit::video_facts& facts, std::uint64_t compiled_size) -> audit::asset_record
{
    audit::asset_record asset;
    asset.key = key;
    asset.compiled_size = compiled_size;
    asset.facts.video = facts;
    return asset;
}

/// The issue of @p rule on @p key for @p profile among @p issues; null when there is none.
auto find_issue_for(const std::vector<audit::issue>& issues,
                    const std::string& rule,
                    const std::string& key,
                    const std::string& profile) -> const audit::issue*
{
    const auto found = std::find_if(issues.begin(),
                                    issues.end(),
                                    [&](const audit::issue& item)
                                    {
                                        return item.rule == rule && item.where.key == key &&
                                               std::find(item.profiles.begin(), item.profiles.end(), profile) !=
                                                   item.profiles.end();
                                    });
    return found == issues.end() ? nullptr : &*found;
}

/// Whether @p issues hold one of @p rule on @p key for @p profile.
auto has_issue_for(const std::vector<audit::issue>& issues, const std::string& rule, const std::string& key, const std::string& profile)
    -> bool
{
    return find_issue_for(issues, rule, key, profile) != nullptr;
}

auto make_library(const std::string& key, unravel::asset_compiler::library_kind kind) -> audit::asset_record
{
    audit::asset_record asset;
    asset.key = key;
    asset.facts.library = kind;
    return asset;
}

void test_native_library_rule()
{
    using unravel::asset_compiler::library_kind;
    const std::string solver = "app:/data/Plugins/Android/libsolver.so";
    audit::input in;
    in.scripts_compiled = true;
    in.assets = {make_library("app:/data/Plugins/solver.dll", library_kind::windows),
                 make_library("app:/data/Plugins/libsolver.so", library_kind::linux_desktop),
                 make_library("app:/data/Plugins/libsolver.dylib", library_kind::macos),
                 make_library(solver, library_kind::android),
                 make_library("app:/data/Plugins/Shared.dll", library_kind::dotnet),
                 make_library("app:/data/Editor/tool.dll", library_kind::windows)};
    in.profiles = {make_profile("Desktop", target_platform::desktop, {}),
                   make_profile("Android", target_platform::android, {}),
                   make_profile("Web", target_platform::web, {})};
    const auto complete = check_with(in, &audit::detail::check_scripts);
    check(count_rule(complete, audit::rules::NATIVE_LIBRARY_MISSING) == 1 &&
              has_issue_for(complete, audit::rules::NATIVE_LIBRARY_MISSING, solver, "Web"),
          "a native library with a file for each platform is missing in the browser alone, and .NET libraries and those of "
          "editor scripts are not looked at");
    in.assets.erase(in.assets.begin() + 3);
    const auto issues = check_with(in, &audit::detail::check_scripts);
    check(count_rule(issues, audit::rules::NATIVE_LIBRARY_MISSING) == 2 &&
              has_issue_for(issues, audit::rules::NATIVE_LIBRARY_MISSING, "app:/data/Plugins/libsolver.dylib", "Android"),
          "without its Android file it is reported for the Android profile");
}

void test_video_rules()
{
    using unravel::video_chroma;
    using unravel::video_codec;
    const std::string plain = "app:/data/Plain.mp4";
    const std::string deep = "app:/data/Deep.mp4";
    const std::string av1 = "app:/data/Av1.mp4";
    const std::string full = "app:/data/Full.mp4";
    const std::string big = "app:/data/Big.mp4";
    const std::string vp9 = "app:/data/Vp9.mp4";
    const std::string deep12 = "app:/data/Deep12.mp4";
    const std::string main10 = "app:/data/Main10.mp4";
    const std::string unshipped = "app:/data/Unshipped.mp4";
    audit::input in;
    in.assets = {make_video_clip(plain, {video_codec::h264, 1280, 720, 8, video_chroma::yuv420}, 20 * MIB),
                 make_video_clip(deep, {video_codec::h264, 1920, 1080, 10, video_chroma::yuv420}, 20 * MIB),
                 make_video_clip(av1, {video_codec::av1, 1920, 1080, 8, video_chroma::yuv420}, 20 * MIB),
                 make_video_clip(full, {video_codec::h265, 3840, 2160, 8, video_chroma::yuv444}, 20 * MIB),
                 make_video_clip(big, {video_codec::h264, 1920, 1080, 8, video_chroma::yuv420}, 200 * MIB),
                 make_video_clip(vp9, {video_codec::vp9, 1280, 720, 8, video_chroma::yuv420}, 20 * MIB),
                 make_video_clip(deep12, {video_codec::h265, 1280, 720, 12, video_chroma::yuv420}, 20 * MIB),
                 make_video_clip(main10, {video_codec::h265, 1280, 720, 10, video_chroma::yuv420}, 20 * MIB),
                 make_video_clip(unshipped, {video_codec::h264, 1920, 1080, 10, video_chroma::yuv420}, 900 * MIB)};
    const std::vector<std::string> shipped{plain, deep, av1, full, big, vp9, deep12, main10};
    auto opengl = make_profile("OpenGL", target_platform::desktop, shipped);
    opengl.resolved.build.renderers = {unravel::preferred_renderer::opengl};
    in.profiles = {make_profile("Desktop", target_platform::desktop, shipped),
                   make_profile("Android", target_platform::android, shipped),
                   make_profile("Web", target_platform::web, shipped),
                   opengl};
    const auto issues = check_with(in, &audit::detail::check_assets);

    check(has_issue_for(issues, audit::rules::VIDEO_NO_DECODER, plain, "OpenGL") &&
              !has_issue_for(issues, audit::rules::VIDEO_NO_DECODER, plain, "Web") &&
              !has_issue_for(issues, audit::rules::VIDEO_NO_DECODER, plain, "Desktop") &&
              !has_issue_for(issues, audit::rules::VIDEO_NO_DECODER, plain, "Android"),
          "a shipped clip is reported for a build on OpenGL alone, not where a decoder or the page's video element "
          "plays it");
    const auto* no_decoder = find_rule_issue(issues, audit::rules::VIDEO_NO_DECODER);
    check(no_decoder != nullptr && contains(no_decoder->message, "OpenGL"), "the message says which game decodes no video");

    check(has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, deep, "Desktop") &&
              has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, deep, "Android") &&
              has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, deep, "Web"),
          "10-bit H.264 is reported wherever a decoder runs and for the browser");
    check(has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, full, "Web") &&
              has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, vp9, "Web") &&
              !has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, vp9, "Desktop") &&
              !has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, plain, "Web"),
          "H.265 and VP9 are reported for the browser, which only some play, and 8-bit 4:2:0 H.264 is not");
    check(has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, av1, "Android") &&
              has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, av1, "Desktop"),
          "AV1 is reported wherever a decoder runs: only recent graphics processors decode it");
    const auto* full_desktop = find_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, full, "Desktop");
    check(has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, full, "Android") && full_desktop != nullptr,
          "4:4:4 H.265 is reported wherever a decoder runs: the graphics processors' decoders take 4:2:0 only");
    check(full_desktop != nullptr && contains(full_desktop->message, "4:4:4") &&
              contains(full_desktop->message, "no picture"),
          "the message names the chroma and says the players show no picture");
    check(has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, deep12, "Desktop") &&
              !has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, main10, "Desktop"),
          "12-bit pictures are reported wherever a decoder runs, 10-bit H.265 is not");
    check(!has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, plain, "Android") &&
              !has_issue_for(issues, audit::rules::VIDEO_LIMITED_DECODE, plain, "Desktop"),
          "8-bit 4:2:0 H.264 plays everywhere a decoder runs");

    check(has_issue_for(issues, audit::rules::VIDEO_LARGE_PICTURE, full, "Android") &&
              !has_issue_for(issues, audit::rules::VIDEO_LARGE_PICTURE, full, "Desktop") &&
              !has_issue_for(issues, audit::rules::VIDEO_LARGE_PICTURE, deep, "Android"),
          "4K pictures are over the phone's guideline, not the desktop's, and 1080p is under both");
    check(has_issue_for(issues, audit::rules::VIDEO_LARGE_FILE, big, "Android") &&
              !has_issue_for(issues, audit::rules::VIDEO_LARGE_FILE, big, "Desktop") &&
              !has_issue_for(issues, audit::rules::VIDEO_LARGE_FILE, plain, "Android"),
          "a 200 MB clip is over the phone's guideline, not the desktop's");
    const auto* large_file = find_rule_issue(issues, audit::rules::VIDEO_LARGE_FILE);
    check(large_file != nullptr && contains(large_file->message, "200.0 MB"), "the message gives the clip's size");
    const auto large_file_message = [&](const std::string& profile)
    {
        const auto* found = find_issue_for(issues, audit::rules::VIDEO_LARGE_FILE, big, profile);
        return found != nullptr ? found->message : std::string{};
    };
    check(contains(large_file_message("Android"), "download") && !contains(large_file_message("Android"), "memory") &&
              contains(large_file_message("Web"), "memory"),
          "a game streams a clip from its file, which weighs on the download; only a browser game keeps it in memory");

    const bool reports_unshipped = std::any_of(issues.begin(),
                                               issues.end(),
                                               [&](const audit::issue& item) { return item.where.key == unshipped; });
    check(!reports_unshipped, "a clip no profile ships is not reported");
    for(const auto* id : {audit::rules::VIDEO_NO_DECODER,
                          audit::rules::VIDEO_LIMITED_DECODE,
                          audit::rules::VIDEO_LARGE_PICTURE,
                          audit::rules::VIDEO_LARGE_FILE,
                          audit::rules::VIDEO_SILENT_AUDIO_SOURCE})
    {
        check(audit::find_rule(id) != nullptr, std::string("the catalog lists ") + id);
    }
}

void test_destructible_facts(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder, ec);
    // A destructible has no import settings: the run knows it by its key and reads its compiled file.
    const auto file = folder / "Crate.destructible.asset";
    auto compiled = std::make_shared<unravel::destructible>();
    compiled->recipe.pattern = unravel::fracture_pattern::radial;
    compiled->pieces.resize(40);
    compiled->report.open_edge_count = 12;
    compiled->report.open_cap_outlines = 3;
    unravel::save_to_file_bin(file.string(), compiled);
    audit::asset_record asset;
    asset.key = "app:/data/Crate.destructible";
    asset.compiled_files = {file};
    const auto facts = audit::read_asset_facts(asset, nullptr);
    require(facts.destructible.has_value(), "a destructible's facts are read from its compiled file");
    check_eq(std::size_t(facts.destructible->pieces), 40, "the pieces its compile cut are counted");
    check(facts.destructible->pattern == unravel::fracture_pattern::radial, "the recipe's pattern is read");
    check(facts.destructible->open_edges == 12 && facts.destructible->open_cap_outlines == 3,
          "what the cut found about the model's holes is read from its report");

    audit::asset_record uncompiled;
    uncompiled.key = "app:/data/Uncompiled.destructible";
    check(!audit::read_asset_facts(uncompiled, nullptr).destructible.has_value(), "a destructible not compiled yet has no facts");
}

auto make_destructible(const std::string& key, std::uint32_t pieces, unravel::fracture_pattern pattern) -> audit::asset_record
{
    audit::asset_record asset;
    asset.key = key;
    audit::destructible_facts facts;
    facts.pattern = pattern;
    facts.pieces = pieces;
    asset.facts.destructible = facts;
    return asset;
}

void test_destructible_piece_rule()
{
    using unravel::fracture_pattern;
    const std::string wall = "app:/data/Wall.destructible";
    const std::string crate = "app:/data/Crate.destructible";
    const std::string vase = "app:/data/Vase.destructible";
    const std::string unshipped = "app:/data/Unshipped.destructible";
    const std::string uncompiled = "app:/data/Uncompiled.destructible";
    audit::input in;
    in.assets = {make_destructible(wall, 2400, fracture_pattern::uniform),
                 make_destructible(crate, 500, fracture_pattern::bricks),
                 make_destructible(vase, 120, fracture_pattern::radial),
                 make_destructible(unshipped, 5000, fracture_pattern::uniform)};
    audit::asset_record not_compiled;
    not_compiled.key = uncompiled;
    in.assets.push_back(not_compiled);
    const std::vector<std::string> shipped{wall, crate, vase, uncompiled};
    in.profiles = {make_profile("Desktop", target_platform::desktop, shipped),
                   make_profile("Android", target_platform::android, shipped),
                   make_profile("Web", target_platform::web, shipped)};
    const audit::config defaults{};
    std::vector<audit::issue> issues;
    audit::detail::rule_context context(in, defaults, issues);
    audit::detail::check_assets(context);

    check(has_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, wall, "Desktop") &&
              has_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, wall, "Android") &&
              has_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, wall, "Web"),
          "2400 pieces are over every platform's guideline");
    check(has_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Android") &&
              has_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Web") &&
              !has_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Desktop"),
          "500 pieces are over the phone's and the browser's guideline, not the desktop's");
    check(count_rule(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES) == 5,
          "a destructible under every guideline, or one no profile ships, is not reported");
    const auto* wall_desktop = find_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, wall, "Desktop");
    require(wall_desktop != nullptr, "the wall is reported for the desktop");
    check(contains(wall_desktop->message, "cut into 2400 pieces") && contains(wall_desktop->message, "2000-piece guideline") &&
              contains(wall_desktop->message, "lower Pieces in its recipe."),
          "the message gives the pieces, the guideline and the recipe setting to lower: " + wall_desktop->message);
    check(wall_desktop->level == audit::severity::info, "many pieces is info");
    const auto* crate_phone = find_issue_for(issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Android");
    check(crate_phone != nullptr && contains(crate_phone->message, "300-piece guideline") &&
              contains(crate_phone->message, "make Brick Size larger in its recipe."),
          "a Bricks destructible names the brick size, which decides its pieces");
    check(count_rule(issues, audit::rules::DESTRUCTIBLE_OPEN_MESH) == 0, "destructibles of closed models report no holes");
    check_eq(context.get_unread_count(), 1, "a destructible not compiled yet is counted among the unread assets");

    const auto* rule = audit::find_rule(audit::rules::DESTRUCTIBLE_MANY_PIECES);
    require(rule != nullptr && rule->thresholds.size() == 1, "the catalog lists the piece rule with its threshold");
    check(rule->thresholds.front().values == std::array<std::int64_t, audit::PLATFORM_COUNT>{2000, 300, 300},
          "the guideline is 2000 pieces on desktop and 300 on phones and in browsers");
    audit::config raised;
    raised.set_threshold(*rule, audit::thresholds::MAX_PIECES, target_platform::android, 600);
    const auto raised_issues = check_with(in, &audit::detail::check_assets, raised);
    check(!has_issue_for(raised_issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Android") &&
              has_issue_for(raised_issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Web"),
          "a guideline the project raises for one platform reports by it there alone");

    // A profile's Max Destructible Pieces is what its deploy cuts every destructible into at most.
    in.profiles[1].resolved.physics.max_destructible_pieces = 300;
    in.profiles[2].resolved.physics.max_destructible_pieces = 400;
    const auto limited_issues = check_with(in, &audit::detail::check_assets);
    check(!has_issue_for(limited_issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, crate, "Android") &&
              !has_issue_for(limited_issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, wall, "Android"),
          "a phone profile whose deploy cuts no more than its guideline reports none");
    const auto* wall_web = find_issue_for(limited_issues, audit::rules::DESTRUCTIBLE_MANY_PIECES, wall, "Web");
    check(wall_web != nullptr && contains(wall_web->message, "cut into 400 pieces in this platform's build") &&
              contains(wall_web->message, "Max Destructible Pieces"),
          "a limit above the guideline reports the pieces its build has, and the limit to lower");
}

void test_destructible_open_mesh_rule()
{
    const std::string holed = "app:/data/Holed.destructible";
    const std::string nicked = "app:/data/Nicked.destructible";
    const std::string closed = "app:/data/Closed.destructible";
    auto holed_asset = make_destructible(holed, 24, unravel::fracture_pattern::uniform);
    holed_asset.facts.destructible->open_edges = 12;
    holed_asset.facts.destructible->open_cap_outlines = 3;
    auto nicked_asset = make_destructible(nicked, 24, unravel::fracture_pattern::uniform);
    nicked_asset.facts.destructible->open_edges = 1;
    audit::input in;
    in.assets = {holed_asset, nicked_asset, make_destructible(closed, 24, unravel::fracture_pattern::uniform)};
    // The holes are the model's, whatever ships it: a project without profiles reports them too.
    const auto issues = check_with(in, &audit::detail::check_assets);

    check(count_rule(issues, audit::rules::DESTRUCTIBLE_OPEN_MESH) == 2, "the two destructibles of open models are reported");
    const auto* found = find_rule_issue(issues, audit::rules::DESTRUCTIBLE_OPEN_MESH);
    require(found != nullptr && found->where.key == holed, "the first open model is reported on its destructible");
    check(contains(found->message, "Its model has 12 open edges") && contains(found->message, "Close the model's holes") &&
              contains(found->message, "pick another model."),
          "the message gives the open edges and what to do: " + found->message);
    check(found->details == std::vector<std::string>{"The cut left 3 outlines it could not close with a face."},
          "the outlines the cut could not close are a detail");
    check(found->level == audit::severity::warning && found->profiles.empty(), "a model with holes is a warning of no profile");
    const bool names_one_edge = std::any_of(issues.begin(),
                                            issues.end(),
                                            [&](const audit::issue& item)
                                            {
                                                return item.where.key == nicked && contains(item.message, "1 open edge,") &&
                                                       item.details.empty();
                                            });
    check(names_one_edge, "one open edge is named in the singular, without a detail when every outline closed");
    const bool reports_closed = std::any_of(issues.begin(),
                                            issues.end(),
                                            [&](const audit::issue& item) { return item.where.key == closed; });
    check(!reports_closed, "a destructible of a closed model is not reported");
}

void test_debris_bodies_setting()
{
    unravel::settings base;
    const auto start_for = [&base](const std::string& name, target_platform platform)
    {
        return deployment::resolve_settings(base, deployment::make_profile(name, platform, base));
    };
    auto desktop = make_profile("Desktop", target_platform::desktop, {});
    desktop.start = start_for("Desktop", target_platform::desktop);
    auto android = make_profile("Android", target_platform::android, {});
    android.start = start_for("Android", target_platform::android);
    auto web = make_profile("Web", target_platform::web, {});
    web.start = start_for("Web", target_platform::web);
    check(desktop.start.physics.max_debris_bodies == 256 && android.start.physics.max_debris_bodies == 64 &&
              web.start.physics.max_debris_bodies == 64,
          "a desktop profile starts with 256 debris bodies, a phone and a browser profile with 64");

    audit::input in;
    desktop.resolved = desktop.start;
    android.resolved = android.start;
    web.resolved = web.start;
    in.profiles = {desktop, android, web};
    const auto count_debris = [](const std::vector<audit::issue>& issues)
    {
        return static_cast<std::size_t>(std::count_if(issues.begin(),
                                                      issues.end(),
                                                      [](const audit::issue& item)
                                                      {
                                                          return item.rule == audit::rules::COSTLIER_THAN_START &&
                                                                 item.where.key == "physics/max_debris_bodies";
                                                      }));
    };
    check_eq(count_debris(check_with(in, &audit::detail::check_settings)), 0, "profiles at their start report no debris bodies");

    in.profiles[0].resolved.physics.max_debris_bodies = 1024;
    in.profiles[1].resolved.physics.max_debris_bodies = 256;
    in.profiles[2].resolved.physics.max_debris_bodies = 128;
    const auto issues = check_with(in, &audit::detail::check_settings);
    check_eq(count_debris(issues), 2, "a phone and a browser profile with more debris bodies than they start with are reported, a desktop is not");
    for(const auto& item : issues)
    {
        if(item.rule != audit::rules::COSTLIER_THAN_START || item.where.key != "physics/max_debris_bodies")
        {
            continue;
        }
        check(item.fix == audit::fixes::USE_PLATFORM_START, "the issue offers the platform's start");
        if(item.profiles == std::vector<std::string>{"Android"})
        {
            check(item.level == audit::severity::warning &&
                      contains(item.message, "Physics > Max Debris Bodies is 256, where a new profile of its platform starts with 64."),
                  "a phone's raised budget is a warning that gives both values: " + item.message);
        }
        else
        {
            check(item.profiles == std::vector<std::string>{"Web"} && item.level == audit::severity::info &&
                      contains(item.message, "is 128"),
                  "a browser's raised budget is info: " + item.message);
        }
    }

    const auto* setting = audit::find_performance_setting("physics/max_debris_bodies");
    require(setting != nullptr, "the settings table has the debris bodies");
    auto fixed = in.profiles[1].resolved;
    setting->copy(fixed, android.start);
    check(fixed.physics.max_debris_bodies == 64, "the fix copies the start's budget");

    auto lower = base;
    lower.physics.max_debris_bodies = 32;
    deployment::apply_phone_runtime_values(lower);
    check(lower.physics.max_debris_bodies == 32, "a phone's browser keeps a budget below the phone's start");
}

void test_destructible_pieces_setting()
{
    unravel::settings base;
    const auto start_for = [&base](const std::string& name, target_platform platform)
    {
        return deployment::resolve_settings(base, deployment::make_profile(name, platform, base));
    };
    auto android = make_profile("Android", target_platform::android, {});
    android.start = start_for("Android", target_platform::android);
    auto web = make_profile("Web", target_platform::web, {});
    web.start = start_for("Web", target_platform::web);
    check(start_for("Desktop", target_platform::desktop).physics.max_destructible_pieces == 0 &&
              android.start.physics.max_destructible_pieces == 300 && web.start.physics.max_destructible_pieces == 300,
          "a desktop profile keeps every recipe's pieces, a phone and a browser profile start at 300");
    auto kept = base;
    kept.physics.max_destructible_pieces = 120;
    check(deployment::resolve_settings(kept, deployment::make_profile("Android", target_platform::android, kept))
                  .physics.max_destructible_pieces == 120,
          "a project limit below the phone's is kept");

    audit::input in;
    android.resolved = android.start;
    android.resolved.physics.max_destructible_pieces = 0;
    web.resolved = web.start;
    in.profiles = {android, web};
    const auto issues = check_with(in, &audit::detail::check_settings);
    const auto found = std::find_if(issues.begin(),
                                    issues.end(),
                                    [](const audit::issue& item)
                                    {
                                        return item.rule == audit::rules::COSTLIER_THAN_START &&
                                               item.where.key == "physics/max_destructible_pieces";
                                    });
    require(found != issues.end(), "a phone profile without a piece limit is reported");
    check(found->profiles == std::vector<std::string>{"Android"} &&
              contains(found->message,
                       "Physics > Max Destructible Pieces is 0 (no limit), where a new profile of its platform starts "
                       "with 300."),
          "no limit costs more than any: " + found->message);
    check(std::count_if(issues.begin(),
                        issues.end(),
                        [](const audit::issue& item) { return item.where.key == "physics/max_destructible_pieces"; }) == 1,
          "a browser profile at its start is not reported");
}

void test_texture_rules()
{
    audit::input in;
    in.assets.push_back(make_texture("app:/data/big.png", 4096, false));
    in.assets.push_back(make_texture("app:/data/small.png", 128, false));
    in.assets.push_back(make_texture("app:/data/compressed.png", 4096, true));
    in.assets.push_back(make_texture("app:/data/unshipped.png", 4096, false));
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {"app:/data/big.png", "app:/data/small.png", "app:/data/compressed.png"}));
    in.profiles.push_back(make_profile("Android", target_platform::android, {"app:/data/big.png", "app:/data/small.png", "app:/data/compressed.png"}));
    in.editor_texture_target = {};
    const auto issues = check_with(in, &audit::detail::check_assets);

    std::size_t uncompressed = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::TEXTURE_UNCOMPRESSED)
        {
            ++uncompressed;
            check(item.where.key == "app:/data/big.png", "only the large uncompressed texture is reported: " + item.where.key);
            // 4096 x 4096 RGBA8 with its mipmaps is 85.3 MB.
            check(contains(item.message, "4096 x 4096 RGBA8 with mipmaps") && contains(item.message, "about 85.3 MB"),
                  "the message gives the size and the memory: " + item.message);
            check(item.fix == audit::fixes::COMPRESS_TEXTURE, "the issue offers compression");
        }
        check(item.where.key != "app:/data/unshipped.png", "a texture no profile ships is not judged");
    }
    check_eq(uncompressed, 2, "one uncompressed issue per shipping profile before merging");

    std::vector<std::string> oversized_profiles;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::TEXTURE_OVERSIZED)
        {
            oversized_profiles.insert(oversized_profiles.end(), item.profiles.begin(), item.profiles.end());
            check(contains(item.message, "2048-pixel guideline"), "the message names the platform's guideline: " + item.message);
        }
    }
    // Desktop's guideline is 4096, which a 4096 texture does not exceed; Android's is 2048.
    check(std::count(oversized_profiles.begin(), oversized_profiles.end(), "Android") == 2 &&
              std::count(oversized_profiles.begin(), oversized_profiles.end(), "Desktop") == 0,
          "a 4096 texture is over Android's guideline and within desktop's");

    audit::config settings;
    settings.set_threshold(*audit::find_rule(audit::rules::TEXTURE_OVERSIZED), audit::thresholds::MAX_SIDE, target_platform::android, 8192);
    const auto relaxed = check_with(in, &audit::detail::check_assets, settings);
    check(count_rule(relaxed, audit::rules::TEXTURE_OVERSIZED) == 0, "a project threshold changes what is reported");
    settings.set_rule_enabled(audit::rules::TEXTURE_UNCOMPRESSED, false);
    check(count_rule(check_with(in, &audit::detail::check_assets, settings), audit::rules::TEXTURE_UNCOMPRESSED) == 0,
          "a disabled rule reports nothing");
}

/// A texture imported as a normal map, with the green direction the run read from its compiled file.
auto make_normal_map(const std::string& key,
                     unravel::asset_compiler::normal_green green,
                     unravel::texture_importer_meta::normal_direction normal_y) -> audit::asset_record
{
    auto asset = make_texture(key, 1024, true);
    auto importer = std::make_shared<unravel::texture_importer_meta>();
    importer->type = unravel::texture_importer_meta::texture_type::normal_map;
    importer->normal_y = normal_y;
    asset.importer = importer;
    asset.facts.texture->normal_green = green;
    return asset;
}

void test_normal_map_green_rule()
{
    using unravel::asset_compiler::normal_green;
    using normal_direction = unravel::texture_importer_meta::normal_direction;
    audit::input in;
    in.assets.push_back(make_normal_map("app:/data/untold.png", normal_green::down, normal_direction::automatic));
    in.assets.push_back(make_normal_map("app:/data/turned_down.png", normal_green::down, normal_direction::down));
    in.assets.push_back(make_normal_map("app:/data/kept_down.png", normal_green::down, normal_direction::up));
    in.assets.push_back(make_normal_map("app:/data/up.png", normal_green::up, normal_direction::automatic));
    in.assets.push_back(make_normal_map("app:/data/flat.png", normal_green::unknown, normal_direction::automatic));
    // A color texture is not judged, whatever was read of it.
    in.assets.push_back(make_texture("app:/data/color.png", 1024, true));
    in.assets.back().facts.texture->normal_green = normal_green::down;
    const auto issues = check_with(in, &audit::detail::check_assets);

    check_eq(count_rule(issues, audit::rules::NORMAL_MAP_GREEN_DOWN), 3, "only normal maps that read green down once compiled are reported");
    for(const auto& item : issues)
    {
        if(item.rule != audit::rules::NORMAL_MAP_GREEN_DOWN)
        {
            continue;
        }
        if(item.where.key == "app:/data/untold.png")
        {
            check(item.fix == audit::fixes::SET_NORMAL_Y_DOWN && contains(item.message, "Auto could not tell"),
                  "a map Auto could not read offers Down: " + item.message);
        }
        else if(item.where.key == "app:/data/kept_down.png")
        {
            check(item.fix == audit::fixes::SET_NORMAL_Y_DOWN && contains(item.message, "set to Up"),
                  "a green-down map set to Up offers Down: " + item.message);
        }
        else
        {
            check(item.where.key == "app:/data/turned_down.png" && item.fix == audit::fixes::SET_NORMAL_Y_UP,
                  "a green-up map that Down turns over offers Up: " + item.where.key);
        }
    }
    check(std::string(audit::get_fix_label(audit::fixes::SET_NORMAL_Y_DOWN)) != audit::get_fix_label(audit::fixes::SET_NORMAL_Y_UP) &&
              audit::get_fix_label(audit::fixes::SET_NORMAL_Y_UP)[0] != '\0',
          "each of the two fixes has its own label");

    audit::config settings;
    settings.set_rule_enabled(audit::rules::NORMAL_MAP_GREEN_DOWN, false);
    check(count_rule(check_with(in, &audit::detail::check_assets, settings), audit::rules::NORMAL_MAP_GREEN_DOWN) == 0,
          "the rule can be turned off");
}

void test_normal_map_green_facts(const fs::path& folder)
{
    using unravel::asset_compiler::normal_green;
    using normal_direction = unravel::texture_importer_meta::normal_direction;
    require_tool("texturec");
    const std::string source_folder_key = "app:/data/audit_green";
    const fs::path source_folder = fs::resolve_protocol(source_folder_key);
    const fs::path source = source_folder / "bumps.png";
    fs::error_code ec;
    fs::remove_all(source_folder, ec);
    constexpr std::uint32_t SIDE = 512;
    require(write_rgba_png(source, make_surface_normal_map({.is_green_up = false}), SIDE, SIDE), "the green-down map is written");

    const auto write_settings = [&](normal_direction normal_y)
    {
        unravel::asset_meta meta;
        meta.uid = hpp::uuid::from_string("70000000-0000-4000-8000-000000000002").value();
        meta.type = ".png";
        auto importer = std::make_shared<unravel::texture_importer_meta>();
        importer->type = unravel::texture_importer_meta::texture_type::normal_map;
        importer->normal_y = normal_y;
        meta.importer = importer;
        unravel::save_to_file(source.string() + ".meta", meta);
        return importer;
    };
    const fs::path compiled = folder / "bumps.png.asset";
    const auto read_compiled = [&](normal_direction normal_y) -> hpp::optional<audit::texture_facts>
    {
        audit::asset_record asset;
        asset.key = source_folder_key + "/bumps.png";
        asset.source_file = source;
        asset.importer = write_settings(normal_y);
        asset.compiled_files = {compiled};
        if(!unravel::asset_compiler::compile_texture_for_target(asset.key, compiled, {}))
        {
            return hpp::nullopt;
        }
        return audit::read_asset_facts(asset, nullptr).texture;
    };

    const auto on_auto = read_compiled(normal_direction::automatic);
    require(on_auto.has_value(), "the normal map compiles and its facts are read");
    check(on_auto->normal_green == normal_green::up, "a green-down map on Auto compiles turned over and reads green up: " + on_auto->format);
    const auto on_up = read_compiled(normal_direction::up);
    require(on_up.has_value(), "the normal map compiles with Normal Y Up");
    check(on_up->normal_green == normal_green::down, "set to Up it compiles as it is and reads green down: " + on_up->format);
    const auto on_down = read_compiled(normal_direction::down);
    require(on_down.has_value(), "the normal map compiles with Normal Y Down");
    check(on_down->normal_green == normal_green::up, "set to Down it compiles turned over and reads green up: " + on_down->format);

    // A source whose name states the convention is not read: the compiled file here still holds green-up texels.
    audit::asset_record named;
    named.key = source_folder_key + "/wall_nor_gl.png";
    named.source_file = source_folder / "wall_nor_gl.png";
    auto named_settings = std::make_shared<unravel::texture_importer_meta>();
    named_settings->type = unravel::texture_importer_meta::texture_type::normal_map;
    named_settings->normal_y = normal_direction::down;
    named.importer = named_settings;
    named.compiled_files = {compiled};
    const auto named_facts = audit::read_asset_facts(named, nullptr).texture;
    check(named_facts.has_value() && named_facts->normal_green == normal_green::down,
          "a map named green up that Down turns over reads green down");
    named_settings->normal_y = normal_direction::automatic;
    const auto named_auto_facts = audit::read_asset_facts(named, nullptr).texture;
    check(named_auto_facts.has_value() && named_auto_facts->normal_green == normal_green::up,
          "and on Auto, which goes by its name, it reads green up");

    // A texture that is no normal map is not read at all.
    audit::asset_record color = named;
    color.importer = std::make_shared<unravel::texture_importer_meta>();
    const auto color_facts = audit::read_asset_facts(color, nullptr).texture;
    check(color_facts.has_value() && color_facts->normal_green == normal_green::unknown, "a color texture has no green direction");
    fs::remove_all(source_folder, ec);
}

void test_audio_and_mesh_rules()
{
    audit::input in;
    audit::asset_record clip;
    clip.key = "app:/data/music.ogg";
    clip.importer = std::make_shared<unravel::audio_importer_meta>();
    clip.facts.audio = audit::audio_facts{180.0, 44100, 2, 180ull * 44100 * 2 * 2};
    in.assets.push_back(clip);
    audit::asset_record model;
    model.key = "app:/data/statue.fbx";
    auto mesh_importer = std::make_shared<unravel::mesh_importer_meta>();
    mesh_importer->model.generate_lods = false;
    model.importer = mesh_importer;
    model.facts.mesh = audit::mesh_facts{30000, 50000, 2, 0};
    in.assets.push_back(model);
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {clip.key, model.key}));
    in.profiles.push_back(make_profile("Android", target_platform::android, {clip.key, model.key}));
    const auto issues = check_with(in, &audit::detail::check_assets);

    const auto* decoded = find_rule_issue(issues, audit::rules::AUDIO_LARGE_DECODED);
    require(decoded != nullptr, "a 3-minute stereo clip is large on Android");
    check(decoded->profiles == std::vector<std::string>{"Android"}, "desktop's larger guideline keeps it off desktop");
    check(contains(decoded->message, "30.3 MB") && contains(decoded->message, "stereo") && contains(decoded->message, "44100 Hz"),
          "the message gives the decoded size and the sound: " + decoded->message);
    check(decoded->fix == audit::fixes::FORCE_MONO, "a stereo clip offers Force To Mono");

    const auto* lods = find_rule_issue(issues, audit::rules::MESH_NO_LODS);
    require(lods != nullptr, "a 50000-triangle mesh without LODs is reported on Android");
    check(count_rule(issues, audit::rules::MESH_NO_LODS) == 1 && lods->profiles == std::vector<std::string>{"Android"},
          "desktop's 100000-triangle guideline keeps it off desktop");
    check(lods->fix == audit::fixes::GENERATE_LODS, "the mesh issue offers Generate LODs");
}

void test_missing_texture_rule()
{
    audit::input in;
    const auto make_model = [](const char* key, std::vector<std::string> missing)
    {
        audit::asset_record model;
        model.key = key;
        model.importer = std::make_shared<unravel::mesh_importer_meta>();
        model.facts.mesh = audit::mesh_facts{};
        model.facts.mesh->missing_textures = std::move(missing);
        return model;
    };
    in.assets = {make_model("app:/data/whole.fbx", {}),
                 make_model("app:/data/bare.fbx", {"C:/art/skin.png"}),
                 make_model("app:/data/house.fbx", {"C:/art/wall.png", "C:/art/roof.png"})};
    const auto issues = check_with(in, &audit::detail::check_assets);
    check_eq(count_rule(issues, audit::rules::MESH_MISSING_TEXTURE), 2, "a model whose textures were all found is not reported");
    for(const auto& item : issues)
    {
        if(item.rule != audit::rules::MESH_MISSING_TEXTURE)
        {
            continue;
        }
        const bool is_house = item.where.key == "app:/data/house.fbx";
        check(is_house ? contains(item.message, "2 textures") && item.details.size() == 2 : contains(item.message, "C:/art/skin.png"),
              "the issue names what is missing: " + item.message);
    }
}

void test_heavy_morph_rule()
{
    audit::input in;
    audit::asset_record face;
    face.key = "app:/data/face.glb";
    face.importer = std::make_shared<unravel::mesh_importer_meta>();
    audit::mesh_facts facts{20000, 30000, 1, 3};
    facts.morph_targets = 52;
    facts.morphed_vertices = 18000;
    facts.morph_bytes = 6ull * 1024 * 1024;
    face.facts.mesh = facts;
    in.assets.push_back(face);
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {face.key}));
    in.profiles.push_back(make_profile("Android", target_platform::android, {face.key}));
    in.profiles.push_back(make_profile("Web", target_platform::web, {face.key}));
    const auto issues = check_with(in, &audit::detail::check_assets);
    check(count_rule(issues, audit::rules::MESH_HEAVY_MORPHS) == 2, "6 MB of morph deltas are heavy on Android and the web only");
    const auto* heavy = find_rule_issue(issues, audit::rules::MESH_HEAVY_MORPHS);
    require(heavy != nullptr, "a heavy face is reported");
    check(contains(heavy->message, "52 morph targets") && contains(heavy->message, "6.0 MB"),
          "the message gives the targets and their size: " + heavy->message);

    audit::input light = in;
    light.assets[0].facts.mesh->morph_bytes = 1024 * 1024;
    const auto web_only = check_with(light, &audit::detail::check_assets);
    const auto* web = find_rule_issue(web_only, audit::rules::MESH_HEAVY_MORPHS);
    check(count_rule(web_only, audit::rules::MESH_HEAVY_MORPHS) == 1 && web != nullptr &&
              web->profiles == std::vector<std::string>{"Web"} && contains(web->message, "18000 vertices"),
          "a light face moving many vertices is reported on the web alone");
}

void test_duplicate_files(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const std::string bytes(128 * 1024, 'x');
    const auto write = [&](const char* name, const std::string& content)
    {
        std::ofstream(folder / name, std::ios::binary) << content;
    };
    write("a.png", bytes);
    write("b.png", bytes);
    write("c.png", std::string(bytes.size(), 'y'));
    write("tiny_a.png", "same");
    write("tiny_b.png", "same");
    audit::input in;
    for(const char* name : {"a.png", "b.png", "c.png", "tiny_a.png", "tiny_b.png"})
    {
        audit::asset_record asset;
        asset.key = std::string("app:/data/") + name;
        asset.source_file = folder / name;
        asset.importer = std::make_shared<unravel::texture_importer_meta>();
        in.assets.push_back(asset);
    }
    const auto issues = check_with(in, &audit::detail::check_assets);
    require(count_rule(issues, audit::rules::DUPLICATE_FILES) == 1, "one group of duplicates over the size threshold");
    const auto* duplicate = find_rule_issue(issues, audit::rules::DUPLICATE_FILES);
    check(duplicate->where.key == "app:/data/a.png" && duplicate->details == std::vector<std::string>{"The same file: app:/data/b.png."} &&
              contains(duplicate->message, "1 other file holds"),
          "the group is named by its first key and lists the others");
}

void test_web_phone_settings_rule()
{
    audit::input in;
    auto lowered = make_profile("Web", target_platform::web, {});
    auto everywhere = make_profile("Web Everywhere", target_platform::web, {});
    everywhere.deploy.web.lowers_settings_on_phones = false;
    auto android = make_profile("Android", target_platform::android, {});
    android.deploy.web.lowers_settings_on_phones = false;
    in.profiles = {lowered, everywhere, android};
    std::size_t reported = 0;
    for(const auto& item : check_with(in, &audit::detail::check_settings))
    {
        if(item.rule == audit::rules::WEB_PHONES_RUN_PROFILE)
        {
            ++reported;
            check(item.profiles == std::vector<std::string>{"Web Everywhere"} && item.level == audit::severity::info,
                  "a web profile whose phones run its own settings is info, on that profile");
        }
    }
    check_eq(reported, 1, "only the web profile that does not lower its settings on phones is reported");
}

/// The issues of a profile whose physics runs these fixed steps.
auto check_fixed_steps(float step_seconds, int max_steps) -> std::vector<audit::issue>
{
    auto profile = make_profile("Desktop", target_platform::desktop, {});
    profile.resolved.physics.fixed_timestep = step_seconds;
    profile.resolved.physics.max_fixed_steps = max_steps;
    audit::input in;
    in.profiles.push_back(profile);
    return check_with(in, &audit::detail::check_settings);
}

void test_physics_slow_motion_rule()
{
    const std::string rule = audit::rules::PHYSICS_SLOW_MOTION;
    const unravel::settings::physics_settings defaults;
    check(count_rule(check_fixed_steps(defaults.fixed_timestep, defaults.max_fixed_steps), rule) == 0,
          "the default fixed steps keep up at the guideline's frame rate");
    check(count_rule(check_fixed_steps(1.0f / 120.0f, 8), rule) == 0, "steps that keep up down to the guideline are fine");
    check(count_rule(check_fixed_steps(0.0f, 3), rule) == 0, "a step of no length is left to the settings");
    const auto few_steps = check_fixed_steps(0.02f, 3);
    const auto* reported = find_rule_issue(few_steps, rule);
    check(reported != nullptr && contains(reported->message, "is 3 with steps of 0.02 s: below 17 frames"),
          "3 steps of 0.02 s are reported with the frame rate they keep up to");
}

void test_audio_voices_rule()
{
    audit::input in;
    for(const auto platform : {target_platform::desktop, target_platform::android})
    {
        auto profile = make_profile(platform == target_platform::desktop ? "Desktop" : "Android", platform, {});
        in.profiles.push_back(profile);
    }
    const std::string rule = audit::rules::AUDIO_VOICES;
    check(count_rule(check_with(in, &audit::detail::check_settings), rule) == 0, "the default voice limit suits every platform");
    for(auto& profile : in.profiles)
    {
        profile.resolved.audio.max_voices = 128;
    }
    const auto issues = check_with(in, &audit::detail::check_settings);
    const auto* reported = find_rule_issue(issues, rule);
    check(count_rule(issues, rule) == 1 && reported->profiles == std::vector<std::string>{"Android"},
          "128 voices are reported for a phone and not for a desktop");
}

void test_small_meshes_from_clusters_rule()
{
    using triangles = unravel::mesh_importer_meta::model_meta::cluster_triangles;
    audit::input in;
    in.profiles = {make_profile("Desktop", target_platform::desktop, {})};
    auto& resolved = in.profiles.front().resolved;
    const auto is_reported = [&in]()
    {
        return has_issue_for(check_with(in, &audit::detail::check_settings),
                             audit::rules::SMALL_MESHES_FROM_CLUSTERS,
                             "assets/mesh/default_min_cluster_triangles",
                             "Desktop");
    };
    resolved.graphics.cluster_rendering = true;
    check(!is_reported(), "a new project's default is not reported");
    resolved.assets.mesh.default_min_cluster_triangles = triangles::triangles_0;
    check(is_reported(), "one that draws small meshes from clusters is");
    resolved.graphics.cluster_rendering = false;
    check(!is_reported(), "but not while the project draws nothing from clusters");
    resolved.graphics.cluster_rendering = true;
    resolved.assets.mesh.default_min_cluster_triangles = triangles::triangles_16384;
    check(!is_reported(), "nor one that draws fewer meshes from clusters");
}

void test_settings_rules()
{
    unravel::settings base;
    audit::input in;
    for(const char* name : {"Android", "Phone"})
    {
        auto profile = make_profile(name, target_platform::android, {});
        profile.start = deployment::resolve_settings(base, deployment::make_profile(name, target_platform::android, base));
        profile.resolved = profile.start;
        profile.resolved.graphics.limits.global_illumination = true;
        profile.resolved.physics.fixed_timestep = 0.004f;
        profile.resolved.graphics.eviction.keep_mip_tails = false;
        profile.resolved.graphics.eviction.max_upload_mb = profile.start.graphics.eviction.max_upload_mb * 8;
        profile.resolved.graphics.reflection_probe_faces_per_frame = profile.start.graphics.reflection_probe_faces_per_frame + 4;
        // A phone profile starts with half the plants, drawn to a little over half the distance.
        check(profile.start.graphics.foliage.density_scale == 0.5f && profile.start.graphics.foliage.distance_scale == 0.6f,
              "a phone profile starts with fewer plants drawn less far");
        check(profile.start.graphics.foliage.shadow_wind_distance == 0.0f, "a phone profile starts with still shadows");
        check(profile.start.graphics.terrain.pixel_error == 4.0f, "a phone profile starts with coarser distant terrain");
        check(profile.start.graphics.terrain.get_sun_shadow_resolution() == 1024 &&
                  profile.start.graphics.terrain.get_sun_shadow_passes_per_frame() == 2,
              "a phone profile starts with a smaller terrain sun shadow map built over a few frames");
        profile.resolved.graphics.foliage.density_scale = 1.0f;
        profile.resolved.graphics.terrain.pixel_error = 1.0f;
        profile.resolved.graphics.terrain.sun_shadows =
            unravel::settings::graphics_settings::terrain_settings::sun_shadow_size::size_2048;
        // The Android profile builds its maps in one frame too; the Phone profile keeps the start's budget.
        if(std::string(name) == "Android")
        {
            profile.resolved.graphics.terrain.sun_shadow_passes_per_frame = 8;
        }
        in.profiles.push_back(profile);
    }
    auto web = make_profile("Web", target_platform::web, {});
    web.start = deployment::resolve_settings(base, deployment::make_profile("Web", target_platform::web, base));
    web.resolved = web.start;
    web.resolved.graphics.material_quality = unravel::material_graph_quality::high;
    web.resolved.physics.fixed_timestep = 1.0f / 120.0f;
    // Without terrain sun shadows the pass budget builds nothing: neither is reported.
    using sun_shadow_size = unravel::settings::graphics_settings::terrain_settings::sun_shadow_size;
    web.resolved.graphics.terrain.sun_shadows = sun_shadow_size::off;
    web.resolved.graphics.terrain.sun_shadow_passes_per_frame = 8;
    in.profiles.push_back(web);
    const auto issues = check_with(in, &audit::detail::check_settings);

    std::size_t gi = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/limits/global_illumination")
        {
            ++gi;
            check(item.level == audit::severity::warning, "a phone profile's costlier setting is a warning");
            check(contains(item.message, "Global Illumination is on, where a new profile of its platform starts with off"),
                  "the message compares the value with the start: " + item.message);
            check(item.fix == audit::fixes::USE_PLATFORM_START, "the issue offers the starting value");
        }
        if(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/material_quality")
        {
            check(item.level == audit::severity::info && item.profiles == std::vector<std::string>{"Web"},
                  "a browser profile's costlier setting is info");
        }
    }
    check_eq(gi, 2, "each phone profile reports its GI");
    std::size_t paging = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::COSTLIER_THAN_START &&
           (item.where.key == "graphics/eviction/keep_mip_tails" || item.where.key == "graphics/eviction/max_upload_mb"))
        {
            ++paging;
        }
        check(!(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/eviction/reduce_textures_in_use"),
              "a paging setting left at its start is not reported");
    }
    check_eq(paging, 4, "each phone profile reports mip tails turned off and a raised upload limit");
    std::size_t probe_faces = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/reflection_probe_faces_per_frame")
        {
            ++probe_faces;
            check(item.level == audit::severity::warning && item.fix == audit::fixes::USE_PLATFORM_START,
                  "more probe faces a frame than a phone starts with is a warning that offers the start");
        }
    }
    check_eq(probe_faces, 2, "each phone profile reports its raised reflection probe faces");
    std::size_t foliage = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/foliage/density_scale")
        {
            ++foliage;
            check(item.fix == audit::fixes::USE_PLATFORM_START && contains(item.message, "1.00"),
                  "a phone profile drawing every plant reports it with the value: " + item.message);
        }
        check(!(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/foliage/distance_scale"),
              "a foliage distance left at its start is not reported");
    }
    check_eq(foliage, 2, "each phone profile reports its raised foliage density");
    std::size_t terrain_detail = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/terrain/pixel_error")
        {
            ++terrain_detail;
            check(item.fix == audit::fixes::USE_PLATFORM_START && contains(item.message, "1.0 px"),
                  "a phone profile drawing distant terrain finer reports it with the value: " + item.message);
        }
    }
    check_eq(terrain_detail, 2, "each phone profile reports its finer distant terrain");
    std::vector<std::string> sun_shadow_profiles;
    std::vector<std::string> sun_shadow_pass_profiles;
    for(const auto& item : issues)
    {
        if(item.rule != audit::rules::COSTLIER_THAN_START)
        {
            continue;
        }
        if(item.where.key == "graphics/terrain/sun_shadows")
        {
            sun_shadow_profiles.insert(sun_shadow_profiles.end(), item.profiles.begin(), item.profiles.end());
            check(item.fix == audit::fixes::USE_PLATFORM_START && contains(item.message, "Sun Shadows is 2048") &&
                      contains(item.message, "starts with 1024"),
                  "a phone profile with a larger terrain sun shadow map reports it with the values: " + item.message);
        }
        if(item.where.key == "graphics/terrain/sun_shadow_passes_per_frame")
        {
            sun_shadow_pass_profiles.insert(sun_shadow_pass_profiles.end(), item.profiles.begin(), item.profiles.end());
            check(item.fix == audit::fixes::USE_PLATFORM_START &&
                      contains(item.message, "Sun Shadow Passes Per Frame is 8") && contains(item.message, "starts with 2"),
                  "the phone profile building its maps in one frame reports it with the values: " + item.message);
        }
    }
    std::sort(sun_shadow_profiles.begin(), sun_shadow_profiles.end());
    check(sun_shadow_profiles == std::vector<std::string>{"Android", "Phone"},
          "each phone profile reports its larger terrain sun shadow map once, the browser's turned off none");
    check(sun_shadow_pass_profiles == std::vector<std::string>{"Android"},
          "a raised pass budget is reported, one left at its start or without a map is not");
    {
        // A project without terrain sun shadows: a phone profile that turns them on at its start's budget reports the
        // map alone.
        unravel::settings unshadowed = base;
        unshadowed.graphics.terrain.sun_shadows = sun_shadow_size::off;
        auto phone = make_profile("Shadowed Phone", target_platform::android, {});
        const auto made = deployment::make_profile("Shadowed Phone", target_platform::android, unshadowed);
        phone.start = deployment::resolve_settings(unshadowed, made);
        phone.resolved = phone.start;
        phone.resolved.graphics.terrain.sun_shadows = sun_shadow_size::size_1024;
        audit::input shadowed;
        shadowed.profiles.push_back(phone);
        std::vector<std::string> keys;
        for(const auto& item : check_with(shadowed, &audit::detail::check_settings))
        {
            if(item.rule == audit::rules::COSTLIER_THAN_START)
            {
                keys.push_back(item.where.key);
            }
        }
        check(phone.start.graphics.terrain.get_sun_shadow_resolution() == 0 &&
                  keys == std::vector<std::string>{"graphics/terrain/sun_shadows"},
              "a map turned on where the start has none is reported, its unchanged budget is not");
    }
    check(web.start.graphics.foliage.density_scale == 0.75f && web.start.graphics.foliage.distance_scale == 0.75f,
          "a browser profile starts with fewer plants drawn less far");
    check(web.start.graphics.foliage.shadow_wind_distance == 0.0f, "a browser profile starts with still shadows");
    check(web.start.graphics.terrain.pixel_error == 4.0f, "a browser profile starts with coarser distant terrain");
    check(web.start.graphics.terrain.get_sun_shadow_resolution() == 1024 &&
              web.start.graphics.terrain.get_sun_shadow_passes_per_frame() == 2,
          "a browser profile starts with a smaller terrain sun shadow map built over a few frames");
    std::size_t rates = 0;
    for(const auto& item : issues)
    {
        if(item.rule == audit::rules::PHYSICS_RATE)
        {
            ++rates;
            check(contains(item.message, "250 times a second"), "the rate is named: " + item.message);
        }
    }
    check_eq(rates, 2, "a 250 Hz rate is reported and a 120 Hz one is not");

    // Issues of one id merge in a run, their profiles joined.
    in.source = {};
    const auto report = audit::run_audit(in, {}, {});
    std::size_t merged = 0;
    for(const auto& item : report.issues)
    {
        if(item.rule == audit::rules::COSTLIER_THAN_START && item.where.key == "graphics/limits/global_illumination")
        {
            ++merged;
            check(item.profiles == std::vector<std::string>{"Android", "Phone"}, "the merged issue names both profiles");
        }
    }
    check_eq(merged, 1, "two profiles with the same finding make one issue");
    check(report.profiles.size() == 3, "the report names the profiles it judged");
}

void test_scene_rules()
{
    audit::input in;
    in.scan.ran = true;
    in.scan.missing.push_back({"app:/data/Main.spfb", "uid-1", "Root/Lamp", "material", unravel::generate_uuid()});
    audit::feature_use decals;
    decals.document = "app:/data/Main.spfb";
    decals.component = "Decal";
    decals.feature = audit::limited_feature::decals;
    decals.entities = {"Root/Crack", "Root/Stain"};
    in.scan.features.push_back(decals);
    auto desktop = make_profile("Desktop", target_platform::desktop, {"app:/data/Main.spfb"});
    auto android = make_profile("Android", target_platform::android, {"app:/data/Main.spfb"});
    android.resolved.graphics.limits.decals = false;
    in.profiles = {desktop, android};
    const auto issues = check_with(in, &audit::detail::check_scenes);

    const auto* missing = find_rule_issue(issues, audit::rules::MISSING_ASSET);
    require(missing != nullptr, "a missing reference is reported");
    check(missing->where.kind == audit::subject_kind::entity && missing->where.detail == "uid-1" &&
              missing->where.label == "Root/Lamp",
          "the issue names the entity by uid, labelled by its path");
    check(missing->level == audit::severity::error && contains(missing->message, "A material field"),
          "the missing reference is an error naming the field's type");
    const auto* feature = find_rule_issue(issues, audit::rules::FEATURE_OFF);
    require(feature != nullptr, "decals the Android profile turns off are reported");
    check(feature->profiles == std::vector<std::string>{"Android"} && count_rule(issues, audit::rules::FEATURE_OFF) == 1,
          "only the profile that turns decals off reports them");
    check(contains(feature->message, "draw nothing") && feature->details.size() == 2, "the issue says what happens and lists the entities");

    in.scan.silent_video_audio.push_back(
        {"app:/data/Main.spfb", "uid-screen", "Root/Screen", "This entity has no Audio Source, so the video plays without sound"});
    const auto video_issues = check_with(in, &audit::detail::check_scenes);
    const auto* silent = find_rule_issue(video_issues, audit::rules::VIDEO_SILENT_AUDIO_SOURCE);
    require(silent != nullptr, "a Video Player whose Audio Source plays no sound is reported");
    check(silent->where.detail == "uid-screen" && silent->level == audit::severity::warning &&
              contains(silent->message, "without sound."),
          "the issue names the player's entity and says why, as a sentence");
    in.scan.silent_video_audio.clear();

    in.scan.unused_clip_overrides.push_back({"app:/data/Main.spfb",
                                             "uid-guard",
                                             "Root/Guard",
                                             "The controller does not play Swim, so its override changes nothing."});
    const auto override_issues = check_with(in, &audit::detail::check_scenes);
    const auto* unused = find_rule_issue(override_issues, audit::rules::CLIP_OVERRIDE_UNUSED);
    require(unused != nullptr, "a Clip Override that changes nothing is reported");
    check(unused->where.detail == "uid-guard" && unused->level == audit::severity::warning &&
              contains(unused->message, "Swim"),
          "the issue names the animated entity and the clip");
    in.scan.unused_clip_overrides.clear();

    in.scan.bodies_without_shape.push_back(
        {"app:/data/Main.spfb", "uid-crate", "Root/Crate", "The body has no shape, so nothing collides with it"});
    const auto body_issues = check_with(in, &audit::detail::check_scenes);
    const auto* bare = find_rule_issue(body_issues, audit::rules::BODY_WITHOUT_SHAPE);
    require(bare != nullptr, "a body nothing collides with is reported");
    check(bare->where.detail == "uid-crate" && bare->level == audit::severity::warning && contains(bare->message, "no shape"),
          "the issue names the body's entity and what it lacks: " + bare->message);
    in.scan.bodies_without_shape.clear();

    in.scan.scene_color_materials = {"app:/data/Main.spfb"};
    in.profiles[1].resolved.graphics.limits.translucent_scene_color = false;
    const auto glass_issues = check_with(in, &audit::detail::check_scenes);
    const auto* glass = find_rule_issue(glass_issues, audit::rules::SCENE_COLOR_OFF);
    require(glass != nullptr, "a material reading the scene where the Android profile turns the copy off is reported");
    check(glass->profiles == std::vector<std::string>{"Android"} && count_rule(glass_issues, audit::rules::SCENE_COLOR_OFF) == 1 &&
              contains(glass->message, "refracts nothing"),
          "only the profile without the scene copy reports it, saying what happens");

    in.scan.emitter_materials.push_back({"app:/data/Main.spfb", "uid-fire", "Root/Fire", "app:/data/Materials/Rock.mat"});
    const auto emitter_issues = check_with(in, &audit::detail::check_scenes);
    const auto* emitter = find_rule_issue(emitter_issues, audit::rules::EMITTER_MATERIAL);
    require(emitter != nullptr, "an emitter whose material cannot draw particles is reported");
    check(emitter->where.detail == "uid-fire" && emitter->where.label == "Root/Fire" && emitter->level == audit::severity::warning &&
              contains(emitter->message, "app:/data/Materials/Rock.mat") && contains(emitter->message, "plain particle material"),
          "the issue names the entity and the material, and says what draws in its place");

    audit::feature_use splats;
    splats.document = "app:/data/Main.spfb";
    splats.component = "Particle Emitter";
    splats.feature = audit::limited_feature::collision_decals;
    splats.entities = {"Root/Paint"};
    in.scan.features.push_back(splats);
    const auto splat_issues = check_with(in, &audit::detail::check_scenes);
    bool reports_splats = false;
    for(const auto& item : splat_issues)
    {
        reports_splats = reports_splats ||
                         (item.rule == audit::rules::FEATURE_OFF && item.profiles == std::vector<std::string>{"Android"} &&
                          contains(item.message, "1 Particle Emitter component leaves no decals where its particles land"));
    }
    check(reports_splats, "an emitter whose contacts leave decals is reported where the profile turns decals off");

    using limited = audit::limited_feature;
    for(const auto item : {limited::global_illumination,
                           limited::screen_space_reflections,
                           limited::screen_space_indirect_lighting,
                           limited::ambient_occlusion,
                           limited::bloom,
                           limited::decals,
                           limited::collision_decals,
                           limited::post_process_materials,
                           limited::temporal_anti_aliasing,
                           limited::fxaa})
    {
        check(contains(audit::get_feature_off_effect(item, false), "because Graphics > Allowed Features > ") &&
                  contains(audit::get_feature_off_effect(item, true, "Camera > Allowed Features"),
                           "because Camera > Allowed Features > "),
              "what a feature's components do without it names the limits that turn it off");
    }

    // Terrain layers that read twice: only the profile at Low Material Quality reports them.
    in.scan.terrain_layer_reads.push_back({"app:/data/Main.spfb", "uid-valley", "Root/Valley", {"Meadow", "Cliff"}});
    in.profiles[0].resolved.graphics.material_quality = unravel::material_graph_quality::high;
    in.profiles[1].resolved.graphics.material_quality = unravel::material_graph_quality::low;
    const auto read_issues = check_with(in, &audit::detail::check_scenes);
    const auto* reads = find_rule_issue(read_issues, audit::rules::TERRAIN_LAYER_READS);
    require(reads != nullptr, "terrain layers that read twice are reported at Low Material Quality");
    check(count_rule(read_issues, audit::rules::TERRAIN_LAYER_READS) == 1 && reads->profiles == std::vector<std::string>{in.profiles[1].name} &&
              reads->where.detail == "uid-valley" && contains(reads->message, "2 of the terrain's layers read") &&
              reads->details == std::vector<std::string>{"Layer Meadow", "Layer Cliff"},
          "for the Low profile alone, naming the terrain and its layers");
    in.scan.terrain_layer_reads.clear();

    in.scan.local_space_collisions.push_back({"app:/data/Main.spfb", "uid-rain", "Root/Rain", {}});
    in.scan.collider_emitters.push_back({"app:/data/Main.spfb", {"Root/Sparks", "Root/Debris"}, 60.0 * 1500.0});
    in.profiles[0].resolved.graphics.particles.max_collision_casts = 2048;
    in.profiles[1].resolved.graphics.particles.max_collision_casts = 512;
    const auto collision_issues = check_with(in, &audit::detail::check_scenes);
    const auto* local_collision = find_rule_issue(collision_issues, audit::rules::LOCAL_SPACE_COLLISION);
    require(local_collision != nullptr, "an emitter that collides in Local space is reported");
    check(local_collision->where.detail == "uid-rain" && local_collision->level == audit::severity::warning &&
              contains(local_collision->message, "Collision does nothing") && contains(local_collision->message, "Local space"),
          "the issue names the entity and says why nothing collides");
    const auto* casts = find_rule_issue(collision_issues, audit::rules::COLLISION_CASTS);
    require(casts != nullptr, "emitters that need more casts than a profile allows are reported");
    check(count_rule(collision_issues, audit::rules::COLLISION_CASTS) == 1 && casts->profiles == std::vector<std::string>{"Android"} &&
              contains(casts->message, "2 Particle Emitters that collide with physics colliders need about 1500 casts a frame") &&
              contains(casts->message, "allows 512") && casts->details.size() == 2,
          "only the profile whose limit is lower reports it, with the casts, the limit and the emitters");

    // What an emitter on Scene Surfaces asks for that no such contact gives: every loss is named, a mesh emitter's
    // alone, and an emitter that asks for none of it is not reported.
    audit::scene_contact_needs hail_needs;
    check(audit::make_scene_contact_message(hail_needs).empty(), "an emitter that waits for nothing of its contacts is not reported");
    hail_needs.fires_on_death = true;
    hail_needs.lights_scene = true;
    const std::string hail_message = audit::make_scene_contact_message(hail_needs);
    check(contains(hail_message, "collides with Scene Surfaces") && contains(hail_message, "sub-emitter on Death fires where") &&
              contains(hail_message, "particle lights follow") && !contains(hail_message, "on Collision") &&
              !contains(hail_message, "death events"),
          "the message names each thing the emitter asks for, and nothing it does not");
    audit::scene_contact_needs every_need = hail_needs;
    every_need.fires_on_collision = true;
    every_need.sends_death_events = true;
    const std::string every_message = audit::make_scene_contact_message(every_need);
    check(contains(every_message, "on Collision never fires") && contains(every_message, "death events give") &&
              contains(every_message, "on Death fires where") && contains(every_message, "particle lights follow"),
          "an emitter that asks for all of it reads of all of it in one issue");
    audit::scene_contact_needs mesh_needs = every_need;
    mesh_needs.draws_meshes = true;
    const std::string mesh_message = audit::make_scene_contact_message(mesh_needs);
    check(contains(mesh_message, "meshes, which do not touch scene surfaces") && contains(mesh_message, "Collision does nothing") &&
              !contains(mesh_message, "sub-emitter"),
          "a mesh emitter reads that nothing collides, not of contacts it never has");
    in.scan.unreported_scene_contacts.push_back({"app:/data/Main.spfb", "uid-hail", "Root/Hail", hail_message});
    in.scan.scene_surface_emitters.push_back({"app:/data/Main.spfb", {"Root/Hail", "Root/Embers"}});
    in.profiles[1].resolved.graphics.particles.scene_collision = unravel::ps_soa::scene_collision::off;
    const auto scene_collision_issues = check_with(in, &audit::detail::check_scenes);
    const auto* unreported = find_rule_issue(scene_collision_issues, audit::rules::SCENE_CONTACT_UNREPORTED);
    require(unreported != nullptr, "an emitter that waits for contacts with scene surfaces is reported");
    check(unreported->where.detail == "uid-hail" && unreported->level == audit::severity::warning &&
              unreported->message == hail_message,
          "the issue names the entity and carries the message");
    const auto* collision_off = find_rule_issue(scene_collision_issues, audit::rules::SCENE_COLLISION_OFF);
    require(collision_off != nullptr, "emitters that collide with scene surfaces are reported where a profile turns that off");
    check(count_rule(scene_collision_issues, audit::rules::SCENE_COLLISION_OFF) == 1 &&
              collision_off->profiles == std::vector<std::string>{"Android"} &&
              collision_off->level == audit::severity::info &&
              contains(collision_off->message, "2 Particle Emitters collide with Scene Surfaces, and the profile's") &&
              contains(collision_off->message, "Scene Collision is Off. In its builds") && collision_off->details.size() == 2,
          "only the profile that turns it off reports it, with the emitters");
    in.profiles[1].resolved.graphics.particles.scene_collision = unravel::ps_soa::scene_collision::depth_buffer;

    // An emitter that asks for the Global Illumination's light with a material that leaves it no place: the message
    // names what the material reads, and a material that fits is not reported.
    const std::string smoke_material = "app:/data/Materials/Smoke.mat";
    check(audit::make_gi_ambient_message(smoke_material, 2, false, 2).empty() && audit::make_gi_ambient_message(smoke_material, 0, false, 2).empty(),
          "a material of two textures or fewer that reads no Scene Color is not reported");
    const std::string heavy_message = audit::make_gi_ambient_message(smoke_material, 3, false, 2);
    check(contains(heavy_message, "Material app:/data/Materials/Smoke.mat reads 3 textures.") &&
              contains(heavy_message, "at most 2 textures") && contains(heavy_message, "keep the sky's light"),
          "a material of three textures reads how many it has and how many fit");
    check(contains(audit::make_gi_ambient_message(smoke_material, 1, true, 2), "reads the Scene Color.") &&
              contains(audit::make_gi_ambient_message(smoke_material, 4, true, 2), "reads 4 textures and the Scene Color."),
          "a read of the Scene Color is named alone and beside the textures");
    // The audit reports exactly the materials the renderer refuses.
    bool agrees_with_renderer = true;
    for(std::uint32_t textures = 0; textures <= unravel::MATERIAL_GRAPH_MAX_PARTICLE_GI_TEXTURES + 2; ++textures)
    {
        for(const bool reads_scene_color : {false, true})
        {
            const bool is_reported = !audit::make_gi_ambient_message(smoke_material,
                                                                      textures,
                                                                      reads_scene_color,
                                                                      unravel::MATERIAL_GRAPH_MAX_PARTICLE_GI_TEXTURES)
                                          .empty();
            const bool fits = unravel::fits_material_graph_particle_gi(textures,
                                                                       reads_scene_color ? unravel::material_scene_texture_color : 0u);
            agrees_with_renderer = agrees_with_renderer && is_reported != fits;
        }
    }
    check(agrees_with_renderer, "the audit reports a material exactly when a particle draw cannot give it the Global Illumination's light");
    in.scan.gi_ambient_misfits.push_back({"app:/data/Main.spfb", "uid-smoke", "Root/Smoke", heavy_message});
    const auto ambient_issues = check_with(in, &audit::detail::check_scenes);
    const auto* misfit = find_rule_issue(ambient_issues, audit::rules::GI_AMBIENT_NOT_TAKEN);
    require(misfit != nullptr, "an emitter whose material cannot take the Global Illumination's light is reported");
    check(count_rule(ambient_issues, audit::rules::GI_AMBIENT_NOT_TAKEN) == 1 && misfit->where.detail == "uid-smoke" &&
              misfit->level == audit::severity::warning && misfit->message == heavy_message,
          "the issue names the entity and carries the message");

    in.scan.unshown_colors.push_back({"app:/data/Main.spfb", "uid-rope", "Root/Rope", "Line", "app:/data/Materials/Rock.mat"});
    in.scan.unshown_colors.push_back({"app:/data/Main.spfb", "uid-arc", "Root/Arc", "Trail", "app:/data/Materials/Rock.mat"});
    const auto color_issues = check_with(in, &audit::detail::check_scenes);
    const auto* unshown = find_rule_issue(color_issues, audit::rules::COLOR_NOT_SHOWN);
    require(unshown != nullptr, "a line whose colour its material never shows is reported");
    check(count_rule(color_issues, audit::rules::COLOR_NOT_SHOWN) == 2 && unshown->where.detail == "uid-rope" &&
              unshown->level == audit::severity::info && contains(unshown->message, "Line's Color Over Length") &&
              contains(unshown->message, "app:/data/Materials/Rock.mat") && contains(unshown->message, "Vertex Color"),
          "each one is an issue that names the component's setting, the material and the node it lacks");

    in.scan.unsuited_strip_materials.push_back({"app:/data/Main.spfb", "uid-rope", "Root/Rope", "Line", "app:/data/Materials/Stain.mat"});
    const auto strip_issues = check_with(in, &audit::detail::check_scenes);
    const auto* unsuited = find_rule_issue(strip_issues, audit::rules::STRIP_MATERIAL);
    require(unsuited != nullptr, "a line whose material is no Surface material is reported");
    check(unsuited->where.detail == "uid-rope" && unsuited->level == audit::severity::warning &&
              contains(unsuited->message, "The Line's Material app:/data/Materials/Stain.mat") &&
              contains(unsuited->message, "engine's strip material"),
          "the issue names the component and the material, and says what draws in its place");

    in.scan.cameras.push_back({"app:/data/Main.spfb", "uid-cam", "Root/Close Camera", 0.001f, 1000.0f});
    in.scan.cameras.push_back({"app:/data/Main.spfb", "uid-wide", "Root/Wide Camera", 0.1f, 1000.0f});
    auto web_gpu = make_profile("WebGPU", target_platform::web, {"app:/data/Main.spfb"});
    web_gpu.deploy.web.graphics = unravel::web_graphics::webgpu;
    auto web_gl = make_profile("WebGL", target_platform::web, {"app:/data/Main.spfb"});
    web_gl.deploy.web.graphics = unravel::web_graphics::webgpu_then_webgl2;
    // Desktop OpenGL clips depth 0..1 where the driver has clip control: a desktop profile is not reported.
    const auto desktop_gl = make_profile("Desktop", target_platform::desktop, {"app:/data/Main.spfb"});
    in.profiles = {desktop_gl, web_gpu, web_gl};
    const auto camera_issues = check_with(in, &audit::detail::check_scenes);
    const auto* camera = find_rule_issue(camera_issues, audit::rules::CAMERA_DEPTH_RANGE);
    require(camera != nullptr, "a camera whose far clip is a million times its near clip is reported where WebGL 2 ships");
    const auto* no_compute = find_rule_issue(camera_issues, audit::rules::SCENE_COLLISION_OFF);
    check(count_rule(camera_issues, audit::rules::SCENE_COLLISION_OFF) == 1 && no_compute != nullptr &&
              no_compute->profiles == std::vector<std::string>{"WebGL"} &&
              contains(no_compute->message, "can run on WebGL 2, which has no compute shaders. Where a browser runs WebGL 2"),
          "emitters that collide with scene surfaces are reported where WebGL 2 ships, which has no compute shaders");
    check(count_rule(camera_issues, audit::rules::CAMERA_DEPTH_RANGE) == 1 && camera->profiles == std::vector<std::string>{"WebGL"},
          "only the profile shipping WebGL 2 reports it, and a 10000 to 1 camera is not reported");
    check(camera->where.detail == "uid-cam" && contains(camera->message, "1000000 times"),
          "the issue names the camera and the ratio");
    audit::config no_limit;
    no_limit.set_threshold(*audit::find_rule(audit::rules::CAMERA_DEPTH_RANGE), audit::thresholds::MAX_FAR_TO_NEAR, target_platform::web, 0);
    check(count_rule(check_with(in, &audit::detail::check_scenes, no_limit), audit::rules::CAMERA_DEPTH_RANGE) == 0,
          "a far to near threshold of 0 turns the check off");

    in.scan.far_entities.push_back({"app:/data/Main.spfb", "uid-far", "Root/Outpost", 25000.0});
    in.scan.far_entities.push_back({"app:/data/Main.spfb", "uid-near", "Root/Camp", 900.0});
    const auto far_issues = check_with(in, &audit::detail::check_scenes);
    const auto* outpost = find_rule_issue(far_issues, audit::rules::FAR_FROM_ORIGIN);
    require(outpost != nullptr, "an entity 25 km from the origin along an axis is reported");
    check(count_rule(far_issues, audit::rules::FAR_FROM_ORIGIN) == 1 && outpost->where.detail == "uid-far" &&
              outpost->profiles.size() == 3 && contains(outpost->message, "25.0 km") &&
              contains(outpost->message, "2.0 mm"),
          "the far entity alone is reported, once for every profile shipping it, with its coordinate and the float "
          "step");
    in.scan.far_entities.clear();

    in.scan.ran = false;
    check(check_with(in, &audit::detail::check_scenes).empty(), "without a scan the scene rules report nothing");
}

void test_foliage_mesh_rule()
{
    audit::input in;
    in.scan.ran = true;
    audit::asset_record tree;
    tree.key = "app:/data/Vegetation/fir.gltf";
    tree.uid = unravel::generate_uuid();
    tree.importer = std::make_shared<unravel::mesh_importer_meta>();
    tree.facts.mesh = audit::mesh_facts{};
    tree.facts.mesh->card_submeshes = 1;
    in.assets.push_back(tree);
    // A boulder has no leaf cards: Preserve Area would change nothing in it.
    audit::asset_record boulder;
    boulder.key = "app:/data/Vegetation/boulder.gltf";
    boulder.uid = unravel::generate_uuid();
    boulder.importer = std::make_shared<unravel::mesh_importer_meta>();
    boulder.facts.mesh = audit::mesh_facts{};
    in.assets.push_back(boulder);
    audit::asset_record rock;
    rock.key = "app:/data/Vegetation/rock.gltf";
    rock.uid = unravel::generate_uuid();
    auto rock_importer = std::make_shared<unravel::mesh_importer_meta>();
    rock_importer->model.lod_preserve_area = true;
    rock.importer = rock_importer;
    in.assets.push_back(rock);
    in.scan.foliage_types.push_back({"app:/data/Vegetation/fir.foliage", tree.uid});
    in.scan.foliage_types.push_back({"app:/data/Vegetation/fir tall.foliage", tree.uid});
    in.scan.foliage_types.push_back({"app:/data/Vegetation/rock.foliage", rock.uid});
    in.scan.foliage_types.push_back({"app:/data/Vegetation/boulder.foliage", boulder.uid});
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {tree.key, rock.key, boulder.key}));
    const auto issues = check_with(in, &audit::detail::check_scenes);

    const auto* plain = find_rule_issue(issues, audit::rules::MESH_FOLIAGE_AREA);
    require(plain != nullptr, "a mesh a Foliage Type draws without Preserve Area is reported");
    check(count_rule(issues, audit::rules::MESH_FOLIAGE_AREA) == 1 && plain->where.key == tree.key,
          "the mesh of leaf cards without Preserve Area is reported once; the one with it and the one without cards are not");
    check(contains(plain->message, "fir.foliage") && plain->details.size() == 1 &&
              contains(plain->details[0], "fir tall.foliage"),
          "the issue names each Foliage Type that draws the mesh: " + plain->message);
    check(plain->fix == audit::fixes::USE_PRESERVE_AREA &&
              std::string(audit::get_fix_label(audit::fixes::USE_PRESERVE_AREA)) == "Turn on Preserve Area",
          "the issue offers to turn on Preserve Area");

    // A mesh whose LODs are off draws every card at every distance, whatever its Preserve Area says.
    audit::asset_record fern;
    fern.key = "app:/data/Vegetation/fern.gltf";
    fern.uid = unravel::generate_uuid();
    auto fern_importer = std::make_shared<unravel::mesh_importer_meta>();
    fern_importer->model.generate_lods = false;
    fern_importer->model.lod_preserve_area = true;
    fern.importer = fern_importer;
    fern.facts.mesh = audit::mesh_facts{};
    fern.facts.mesh->card_submeshes = 1;
    in.assets.push_back(fern);
    in.scan.foliage_types.push_back({"app:/data/Vegetation/fern.foliage", fern.uid});
    const auto with_fern = check_with(in, &audit::detail::check_scenes);
    const audit::issue* no_lods = nullptr;
    for(const auto& item : with_fern)
    {
        no_lods = item.rule == audit::rules::MESH_FOLIAGE_AREA && item.where.key == fern.key ? &item : no_lods;
    }
    require(no_lods != nullptr, "a foliage mesh without LODs is reported though Preserve Area is on");
    check(contains(no_lods->message, "without LODs") && no_lods->fix == audit::fixes::USE_PRESERVE_AREA,
          "the issue says the mesh has no LODs and offers the fix that turns them on: " + no_lods->message);

    in.scan.foliage_types.clear();
    check(count_rule(check_with(in, &audit::detail::check_scenes), audit::rules::MESH_FOLIAGE_AREA) == 0,
          "a mesh no Foliage Type draws is not reported");
}

void test_alpha_coverage_rule()
{
    audit::input in;
    in.scan.ran = true;
    auto leaves = make_texture("app:/data/Vegetation/leaves.png", 1024, true);
    auto kept = make_texture("app:/data/Vegetation/kept.png", 1024, true);
    auto kept_importer = std::make_shared<unravel::texture_importer_meta>(*kept.importer->safe_cast<unravel::texture_importer_meta>());
    kept_importer->keep_alpha_coverage = true;
    kept.importer = kept_importer;
    auto bark = make_texture("app:/data/Vegetation/bark.png", 1024, true);
    leaves.uid = unravel::generate_uuid();
    kept.uid = unravel::generate_uuid();
    bark.uid = unravel::generate_uuid();
    in.assets = {leaves, kept, bark};
    in.scan.coverage_textures.push_back({"The material app:/data/Vegetation/fir needles.mat", leaves.uid});
    in.scan.coverage_textures.push_back({"The material app:/data/Vegetation/pine needles.mat", leaves.uid});
    in.scan.coverage_textures.push_back({"The material app:/data/Vegetation/fern.mat", kept.uid});
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {leaves.key, kept.key, bark.key}));
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto* thins = find_rule_issue(issues, audit::rules::TEXTURE_ALPHA_COVERAGE);
    require(thins != nullptr, "a texture a masked material clips by, without Keep Alpha Coverage, is reported");
    check(count_rule(issues, audit::rules::TEXTURE_ALPHA_COVERAGE) == 1 && thins->where.key == leaves.key,
          "only that texture is reported: not one that keeps its coverage, nor one no material clips by");
    check(contains(thins->message, "fir needles.mat") && thins->details.size() == 1 && contains(thins->details[0], "pine needles.mat"),
          "the issue names each material that clips by the texture: " + thins->message);
    check(thins->fix == audit::fixes::KEEP_ALPHA_COVERAGE &&
              std::string(audit::get_fix_label(audit::fixes::KEEP_ALPHA_COVERAGE)) == "Keep Alpha Coverage",
          "the issue offers to keep the alpha coverage");
}

void test_color_texture_rule()
{
    using color_space = unravel::texture_importer_meta::color_space;
    using texture_type = unravel::texture_importer_meta::texture_type;
    const auto make = [](const char* key, color_space space, texture_type type)
    {
        auto texture = make_texture(key, 1024, true);
        auto importer = std::make_shared<unravel::texture_importer_meta>(*texture.importer->safe_cast<unravel::texture_importer_meta>());
        importer->colorspace = space;
        importer->type = type;
        texture.importer = importer;
        texture.uid = unravel::generate_uuid();
        return texture;
    };
    audit::input in;
    in.scan.ran = true;
    in.assets = {make("app:/data/wall.png", color_space::automatic, texture_type::automatic),
                 make("app:/data/chosen.png", color_space::linear, texture_type::automatic),
                 make("app:/data/right.png", color_space::srgb, texture_type::automatic),
                 make("app:/data/bumps.png", color_space::automatic, texture_type::normal_map),
                 make("app:/data/sky.hdr", color_space::automatic, texture_type::automatic),
                 make("app:/data/unused.png", color_space::automatic, texture_type::automatic)};
    for(std::size_t index = 0; index + 1 < in.assets.size(); ++index)
    {
        in.scan.color_textures.push_back({"The material app:/data/House.mat", in.assets[index].uid});
    }
    in.scan.color_textures.push_back({"The material app:/data/Barn.mat", in.assets[0].uid});
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto* pale = find_rule_issue(issues, audit::rules::TEXTURE_COLOR_READ_AS_DATA);
    require(pale != nullptr, "a texture shown as a color with nobody's choice of color space is reported");
    check(count_rule(issues, audit::rules::TEXTURE_COLOR_READ_AS_DATA) == 1 && pale->where.key == "app:/data/wall.png",
          "only that one: not a chosen color space, a normal map, a float image, or a texture no material shows");
    check(contains(pale->message, "House.mat") && pale->details.size() == 1 && contains(pale->details[0], "Barn.mat"),
          "the issue names each material that shows it: " + pale->message);
    check(pale->fix == audit::fixes::SET_COLOR_SPACE_SRGB &&
              std::string(audit::get_fix_label(audit::fixes::SET_COLOR_SPACE_SRGB)) == "Set Color Space to sRGB",
          "the issue offers sRGB");
}

void test_wind_rule()
{
    audit::input in;
    in.scan.ran = true;
    in.scan.winds.push_back({"app:/data/Valley.spfb", "w2", "Storm", "This Wind does nothing: the scene's Wind on Breeze blows."});
    const auto issues = audit::run_audit(in, {}, {}).issues;
    const auto found = std::count_if(issues.begin(),
                                     issues.end(),
                                     [](const audit::issue& item)
                                     {
                                         return item.rule == audit::rules::WIND_MORE_THAN_ONE && contains(item.message, "Breeze");
                                     });
    check_eq(found, 1, "a Wind that does nothing is reported, naming the one that blows");
}

void test_render_texture_rules()
{
    audit::input in;
    in.scan.ran = true;
    audit::asset_record monitor;
    monitor.key = "app:/data/Monitor.rtex";
    monitor.facts.render_texture = audit::render_texture_facts{2048, 1024};
    audit::asset_record minimap;
    minimap.key = "app:/data/Minimap.rtex";
    minimap.facts.render_texture = audit::render_texture_facts{512, 512};
    in.assets = {monitor, minimap};
    const std::vector<std::string> shipped{"app:/data/Monitor.rtex", "app:/data/Minimap.rtex", "app:/data/Main.spfb"};
    in.profiles = {make_profile("Desktop", target_platform::desktop, shipped), make_profile("Android", target_platform::android, shipped)};
    const auto asset_issues = check_with(in, &audit::detail::check_assets);
    const auto* oversized = find_rule_issue(asset_issues, audit::rules::RENDER_TEXTURE_OVERSIZED);
    require(oversized != nullptr, "a render texture over the phone's guideline is reported");
    check(count_rule(asset_issues, audit::rules::RENDER_TEXTURE_OVERSIZED) == 1 &&
              oversized->where.key == "app:/data/Monitor.rtex" && oversized->profiles == std::vector<std::string>{"Android"},
          "only the large render texture is reported, and only for the phone");
    check(contains(oversized->message, "2048 x 1024 pixels") && contains(oversized->message, "1024-pixel guideline"),
          "the message gives the size and the guideline: " + oversized->message);
    check(count_rule(asset_issues, audit::rules::TEXTURE_OVERSIZED) == 0 && count_rule(asset_issues, audit::rules::TEXTURE_NO_MIPS) == 0,
          "the image texture rules leave render textures alone");

    // Each camera takes Global Illumination from its own component or a volume, as the scan finds.
    const auto make_camera = [](const char* uid, const char* path, int render_every, hpp::optional<unravel::feature_limits> limits)
    {
        audit::camera_use use{"app:/data/Main.spfb", uid, path, render_every, std::move(limits)};
        use.global_illumination = true;
        return use;
    };
    in.scan.target_cameras.push_back(make_camera("uid-monitor", "Root/Monitor Camera", 1, hpp::nullopt));
    in.scan.target_cameras.push_back(make_camera("uid-slow", "Root/Slow Camera", 4, hpp::nullopt));
    unravel::feature_limits without_gi;
    without_gi.global_illumination = false;
    in.scan.target_cameras.push_back(make_camera("uid-limited", "Root/Limited Camera", 1, without_gi));
    in.profiles = {make_profile("Desktop", target_platform::desktop, shipped)};
    const auto scene_issues = check_with(in, &audit::detail::check_scenes);
    const auto* every_frame = find_rule_issue(scene_issues, audit::rules::CAMERA_TARGET_EVERY_FRAME);
    require(every_frame != nullptr, "a target camera that renders every frame with GI is reported");
    check(count_rule(scene_issues, audit::rules::CAMERA_TARGET_EVERY_FRAME) == 1 && every_frame->where.detail == "uid-monitor",
          "a camera that renders every few frames, or whose own limits leave GI out, is not reported");
    check(contains(every_frame->message, "every frame, with Global Illumination."),
          "the message names the pass: " + every_frame->message);
    auto no_gi_profile = make_profile("Phone", target_platform::android, shipped);
    no_gi_profile.resolved.graphics.limits.global_illumination = false;
    in.profiles = {no_gi_profile};
    check(count_rule(check_with(in, &audit::detail::check_scenes), audit::rules::CAMERA_TARGET_EVERY_FRAME) == 0,
          "a profile whose limits turn GI off reports no target camera");

    in.scan.overlay_cameras.push_back(make_camera("uid-minimap", "Root/Minimap Camera", 1, hpp::nullopt));
    in.scan.overlay_cameras.push_back(make_camera("uid-mirror", "Root/Mirror Camera", 1, without_gi));
    auto plain = make_camera("uid-plain", "Root/Plain Camera", 1, hpp::nullopt);
    plain.global_illumination = false;
    in.scan.overlay_cameras.push_back(plain);
    check(count_rule(check_with(in, &audit::detail::check_scenes), audit::rules::CAMERA_OVERLAY_EVERY_FRAME) == 0,
          "a profile whose limits turn GI off reports no camera over another");
    in.profiles = {make_profile("Desktop", target_platform::desktop, shipped)};
    const auto overlay_issues = check_with(in, &audit::detail::check_scenes);
    const auto* overlay = find_rule_issue(overlay_issues, audit::rules::CAMERA_OVERLAY_EVERY_FRAME);
    require(overlay != nullptr, "a screen camera over another that renders GI is reported");
    check(count_rule(overlay_issues, audit::rules::CAMERA_OVERLAY_EVERY_FRAME) == 1 && overlay->where.detail == "uid-minimap",
          "a camera over another whose own limits leave GI out, or that renders without it, is not reported");
    check(contains(overlay->message, "The camera draws over another camera every frame, with Global Illumination."),
          "the message names the pass: " + overlay->message);

    check(count_rule(overlay_issues, audit::rules::CAMERA_TRANSPARENT_SCENE_LIGHT) == 0,
          "no camera is reported as Transparent into a Scene Light texture while none is");
    auto hero = make_camera("uid-hero", "Root/Hero Camera", 0, hpp::nullopt);
    hero.transparent_into_scene_light = true;
    in.scan.target_cameras.push_back(hero);
    const auto hero_issues = check_with(in, &audit::detail::check_scenes);
    const auto* hero_issue = find_rule_issue(hero_issues, audit::rules::CAMERA_TRANSPARENT_SCENE_LIGHT);
    require(hero_issue != nullptr, "a Transparent camera into a Scene Light texture is reported");
    check(count_rule(hero_issues, audit::rules::CAMERA_TRANSPARENT_SCENE_LIGHT) == 1 &&
              hero_issue->where.detail == "uid-hero",
          "only that camera is reported");
}

void test_shadow_lights_without_distance()
{
    audit::input in;
    in.scan.ran = true;
    const std::string street = "app:/data/Street.spfb";
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {street}));
    in.profiles.push_back(make_profile("Android", target_platform::android, {street}));
    audit::document_entities lamps{street, {}};
    for(int lamp = 0; lamp < 8; ++lamp)
    {
        lamps.entities.push_back("Root/Lamp " + std::to_string(lamp));
    }
    in.scan.shadow_lights_without_distance = {lamps};
    check(count_rule(check_with(in, &audit::detail::check_scenes), audit::rules::SHADOW_LIGHTS_WITHOUT_DISTANCE) == 0,
          "as many shadow lights without a draw distance as a platform allows are not reported");
    lamps.entities.push_back("Root/Lamp 8");
    in.scan.shadow_lights_without_distance = {lamps};
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto* found = find_rule_issue(issues, audit::rules::SHADOW_LIGHTS_WITHOUT_DISTANCE);
    require(found != nullptr, "one more is reported");
    check(count_rule(issues, audit::rules::SHADOW_LIGHTS_WITHOUT_DISTANCE) == 1 &&
              found->profiles == std::vector<std::string>{"Android"} && found->level == audit::severity::info &&
              contains(found->message, "9 point and spot lights cast shadows and have no Max Draw Distance."),
          "for the phone alone, with the count: " + found->message);
}

void test_foliage_rule_problems()
{
    audit::input in;
    in.scan.ran = true;
    in.scan.foliage_rules.push_back({"app:/data/Valley.spfb", "a1", "Valley", "Placement rule 1 grows on layer 7, and the terrain has 4 layers counted from 0, so it places nothing."});
    in.scan.foliage_rules.push_back({"app:/data/Valley.spfb", "a1", "Valley", "Placement rule 2 has no Foliage Type, so it places nothing."});
    const auto report = audit::run_audit(in, {}, {});
    std::size_t found = 0;
    for(const auto& item : report.issues)
    {
        if(item.rule == audit::rules::FOLIAGE_RULE_PLACES_NOTHING)
        {
            ++found;
            check(item.level == audit::severity::warning, "a rule that places nothing is a warning");
        }
    }
    check_eq(found, 2, "each rule that places nothing is reported once, with its own reason");
    in.scan.foliage_rules.clear();
    const auto clean = audit::run_audit(in, {}, {});
    check(std::none_of(clean.issues.begin(),
                       clean.issues.end(),
                       [](const audit::issue& item)
                       {
                           return item.rule == audit::rules::FOLIAGE_RULE_PLACES_NOTHING;
                       }),
          "rules that all place plants are not reported");
}

void test_foliage_generated_rule()
{
    audit::input in;
    in.scan.ran = true;
    in.scan.foliage_generated.push_back(
        {"app:/data/Valley.spfb", "a1", "Valley", "Its generated plants are out of date: Generate places them as its rules grow now."});
    const auto report = audit::run_audit(in, {}, {});
    const auto found = std::count_if(report.issues.begin(),
                                     report.issues.end(),
                                     [](const audit::issue& item)
                                     {
                                         return item.rule == audit::rules::FOLIAGE_GENERATED_STALE &&
                                                item.level == audit::severity::warning && contains(item.message, "out of date");
                                     });
    check_eq(found, 1, "a component whose generated plants are out of date is reported once, as a warning");
    in.scan.foliage_generated.clear();
    const auto clean = audit::run_audit(in, {}, {});
    check(std::none_of(clean.issues.begin(),
                       clean.issues.end(),
                       [](const audit::issue& item)
                       {
                           return item.rule == audit::rules::FOLIAGE_GENERATED_STALE;
                       }),
          "current generated plants are not reported");
}

void test_foliage_impostor_rule(rtti::context& ctx)
{
    audit::input in;
    in.scan.ran = true;
    // An atlas the scan loaded: a texture the asset manager knows.
    auto& am = ctx.get_cached<unravel::asset_manager>();
    auto atlas = am.get_asset_from_instance<gfx::texture>("engine:/embedded/project_audit_test/impostor_atlas",
                                                          std::make_shared<gfx::texture>());
    atlas.get();
    audit::asset_record tree;
    tree.key = "app:/data/Trees/fir.gltf";
    tree.uid = unravel::generate_uuid();
    tree.importer = std::make_shared<unravel::mesh_importer_meta>();
    tree.facts.mesh = audit::mesh_facts{};
    tree.facts.mesh->bounds = math::bbox(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 6.0f, 1.0f));
    in.assets.push_back(tree);

    const auto make_type = [&](const std::string& key, bool is_baked)
    {
        auto definition = std::make_shared<unravel::foliage_type>();
        definition->use_impostor = true;
        if(is_baked)
        {
            // The fingerprint is the one the bake recorded.
            definition->impostor_color = atlas;
            definition->impostor_normal = atlas;
            definition->impostor_subsurface = atlas;
            definition->impostor_source =
                unravel::get_foliage_impostor_source(*definition, tree.facts.mesh->bounds, tree.facts.mesh->canopy_normals);
        }
        audit::foliage_type_use use;
        use.type = key;
        use.mesh = tree.uid;
        use.definition = definition;
        return use;
    };
    const auto unbaked = make_type("app:/data/Trees/fir.foliage", false);
    const auto current = make_type("app:/data/Trees/pine.foliage", true);
    // Baked for the mesh at other bounds: the mesh was reimported larger since.
    auto moved = make_type("app:/data/Trees/spruce.foliage", true);
    auto moved_definition = std::make_shared<unravel::foliage_type>(*moved.definition);
    moved_definition->impostor_source =
        unravel::get_foliage_impostor_source(*moved_definition, math::bbox(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 4.0f, 1.0f)), 0.0f);
    moved.definition = moved_definition;
    in.scan.foliage_types = {unbaked, current, moved};
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto* not_baked = find_rule_issue(issues, audit::rules::FOLIAGE_IMPOSTOR_STALE);
    require(not_baked != nullptr, "a Foliage Type whose impostor is not baked from what it draws is reported");
    check(count_rule(issues, audit::rules::FOLIAGE_IMPOSTOR_STALE) == 2 && not_baked->where.key == unbaked.type,
          "the type without atlases and the one baked for its mesh at other bounds are reported; the current one is not");
    check(std::any_of(issues.begin(),
                      issues.end(),
                      [&](const audit::issue& found)
                      {
                          return found.rule == audit::rules::FOLIAGE_IMPOSTOR_STALE && found.where.key == moved.type;
                      }),
          "a bake made for the mesh at other bounds is out of date");
    check(not_baked->fix == audit::fixes::BAKE_IMPOSTOR &&
              std::string(audit::get_fix_label(audit::fixes::BAKE_IMPOSTOR)) == "Bake the impostor",
          "the issue offers to bake the impostor");
}

void test_foliage_far_impostor_rule(rtti::context& ctx)
{
    audit::input in;
    in.scan.ran = true;
    auto& am = ctx.get_cached<unravel::asset_manager>();
    auto atlas = am.get_asset_from_instance<gfx::texture>("engine:/embedded/project_audit_test/far_impostor_atlas",
                                                          std::make_shared<gfx::texture>());
    atlas.get();
    audit::asset_record tree;
    tree.key = "app:/data/Trees/fir.gltf";
    tree.uid = unravel::generate_uuid();
    tree.importer = std::make_shared<unravel::mesh_importer_meta>();
    tree.facts.mesh = audit::mesh_facts{};
    tree.facts.mesh->lods = 3;
    tree.facts.mesh->bounds = math::bbox(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 6.0f, 1.0f));
    in.assets.push_back(tree);
    const auto make_type = [&](const std::string& key, bool impostor, float far_size, bool is_baked = true)
    {
        auto definition = std::make_shared<unravel::foliage_type>();
        definition->use_impostor = impostor;
        definition->impostor_screen_size = 0.05f;
        definition->cull_screen_size = 0.005f;
        definition->far_impostor_screen_size = far_size;
        if(is_baked)
        {
            definition->impostor_color = atlas;
            definition->impostor_normal = atlas;
            definition->impostor_subsurface = atlas;
            definition->impostor_source =
                unravel::get_foliage_impostor_source(*definition, tree.facts.mesh->bounds, tree.facts.mesh->canopy_normals);
        }
        audit::foliage_type_use use;
        use.type = key;
        use.mesh = tree.uid;
        use.definition = definition;
        return use;
    };
    const auto with_far = make_type("app:/data/Trees/with far.foliage", true, 0.02f);
    const auto without = make_type("app:/data/Trees/without.foliage", true, 0.0f);
    const auto above = make_type("app:/data/Trees/above.foliage", true, 0.08f);
    const auto meshes_only = make_type("app:/data/Trees/meshes only.foliage", false, 0.0f);
    // An impostor that never draws (its size not above the cull size) has no far form to ask for, and an unbaked one
    // is reported as unbaked alone.
    auto never = make_type("app:/data/Trees/never.foliage", true, 0.0f);
    auto never_definition = std::make_shared<unravel::foliage_type>(*never.definition);
    never_definition->impostor_screen_size = 0.004f;
    never_definition->impostor_source =
        unravel::get_foliage_impostor_source(*never_definition, tree.facts.mesh->bounds, tree.facts.mesh->canopy_normals);
    never.definition = never_definition;
    const auto unbaked = make_type("app:/data/Trees/unbaked.foliage", true, 0.0f, false);
    in.scan.foliage_types = {with_far, without, above, meshes_only, never, unbaked};
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto reported = [&](const std::string& key)
    {
        return std::any_of(issues.begin(),
                           issues.end(),
                           [&](const audit::issue& found) { return found.rule == audit::rules::FOLIAGE_NO_FAR_IMPOSTOR && found.where.key == key; });
    };
    check(count_rule(issues, audit::rules::FOLIAGE_NO_FAR_IMPOSTOR) == 2 && reported(without.type) && reported(above.type),
          "an impostor type with a Far Impostor Screen Size of 0, or one above its impostor's, is reported; one with a far "
          "form, a type without an impostor, one whose impostor never draws and one not baked are not");
    check(count_rule(issues, audit::rules::FOLIAGE_IMPOSTOR_STALE) == 1, "the type not baked is reported as not baked");
}

void test_foliage_far_canopy_rule(rtti::context& ctx)
{
    audit::input in;
    in.scan.ran = true;
    auto& am = ctx.get_cached<unravel::asset_manager>();
    auto atlas = am.get_asset_from_instance<gfx::texture>("engine:/embedded/project_audit_test/far_canopy_atlas",
                                                          std::make_shared<gfx::texture>());
    atlas.get();
    // A tree with leaf cards and a rock without.
    const auto make_mesh = [&](const std::string& key, float leaf_area)
    {
        audit::asset_record mesh;
        mesh.key = key;
        mesh.uid = unravel::generate_uuid();
        mesh.importer = std::make_shared<unravel::mesh_importer_meta>();
        mesh.facts.mesh = audit::mesh_facts{};
        mesh.facts.mesh->lods = 3;
        mesh.facts.mesh->bounds = math::bbox(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 6.0f, 1.0f));
        mesh.facts.mesh->canopy_leaf_area = leaf_area;
        return mesh;
    };
    const auto tree = make_mesh("app:/data/Trees/fir.gltf", 12.0f);
    const auto rock = make_mesh("app:/data/Rocks/rock.gltf", 0.0f);
    in.assets = {tree, rock};
    const auto make_type = [&](const std::string& key, const audit::asset_record& mesh, bool far_canopy, bool has_colour, bool is_baked = true)
    {
        auto definition = std::make_shared<unravel::foliage_type>();
        definition->use_impostor = true;
        definition->far_canopy = far_canopy;
        definition->impostor_far_colour = has_colour ? math::vec4(0.05f, 0.08f, 0.04f, 1.0f) : math::vec4(0.0f);
        if(is_baked)
        {
            definition->impostor_color = atlas;
            definition->impostor_normal = atlas;
            definition->impostor_subsurface = atlas;
            definition->impostor_source =
                unravel::get_foliage_impostor_source(*definition, mesh.facts.mesh->bounds, mesh.facts.mesh->canopy_normals);
        }
        audit::foliage_type_use use;
        use.type = key;
        use.mesh = mesh.uid;
        use.definition = definition;
        return use;
    };
    const auto old_bake = make_type("app:/data/Trees/old bake.foliage", tree, true, false);
    const auto coloured = make_type("app:/data/Trees/coloured.foliage", tree, true, true);
    const auto turned_off = make_type("app:/data/Trees/turned off.foliage", tree, false, false);
    const auto stone = make_type("app:/data/Rocks/stone.foliage", rock, true, false);
    const auto unbaked = make_type("app:/data/Trees/unbaked.foliage", tree, true, false, false);
    in.scan.foliage_types = {old_bake, coloured, turned_off, stone, unbaked};
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto found = std::find_if(issues.begin(),
                                    issues.end(),
                                    [](const audit::issue& issue) { return issue.rule == audit::rules::FOLIAGE_FAR_CANOPY_NO_COLOUR; });
    check(count_rule(issues, audit::rules::FOLIAGE_FAR_CANOPY_NO_COLOUR) == 1 && found != issues.end() && found->where.key == old_bake.type,
          "a tree whose current bake gave its far canopy no colour is reported; one with its colour, one with Far Canopy off, a "
          "rock without leaf cards and one not baked at all are not");
    check(found != issues.end() && found->fix == audit::fixes::BAKE_IMPOSTOR, "the issue offers to bake the impostor again");
}

void test_foliage_collision_rule()
{
    audit::input in;
    in.scan.ran = true;
    // A tree whose compile found its trunk and hull, and a skinned one whose found neither.
    const auto make_mesh = [](const std::string& key, bool is_measured)
    {
        audit::asset_record mesh;
        mesh.key = key;
        mesh.uid = unravel::generate_uuid();
        mesh.importer = std::make_shared<unravel::mesh_importer_meta>();
        mesh.facts.mesh = audit::mesh_facts{};
        mesh.facts.mesh->has_trunk = is_measured;
        mesh.facts.mesh->has_hull = is_measured;
        return mesh;
    };
    const auto tree = make_mesh("app:/data/Trees/fir.gltf", true);
    const auto swaying = make_mesh("app:/data/Trees/skinned.gltf", false);
    // A skinned tree 8 m tall: Auto takes its swaying plants for trees and finds no trunk in its mesh.
    auto tall_swaying = make_mesh("app:/data/Trees/skinned tall.gltf", false);
    tall_swaying.facts.mesh->detail_bounds = math::bbox(math::vec3(-2.0f, 0.0f, -2.0f), math::vec3(2.0f, 8.0f, 2.0f));
    in.assets = {tree, swaying, tall_swaying};
    const auto make_type = [](const std::string& key,
                              const audit::asset_record& mesh,
                              unravel::foliage_collision collision,
                              float wind_bend = 0.0f)
    {
        auto definition = std::make_shared<unravel::foliage_type>();
        definition->collision = collision;
        definition->wind_bend = wind_bend;
        audit::foliage_type_use use;
        use.type = key;
        use.mesh = mesh.uid;
        use.definition = definition;
        return use;
    };
    const auto trunked = make_type("app:/data/Trees/fir.foliage", tree, unravel::foliage_collision::trunk);
    const auto hulled = make_type("app:/data/Trees/fir hull.foliage", tree, unravel::foliage_collision::convex);
    const auto trunkless = make_type("app:/data/Trees/skinned.foliage", swaying, unravel::foliage_collision::trunk);
    const auto hull_less = make_type("app:/data/Trees/skinned hull.foliage", swaying, unravel::foliage_collision::convex);
    const auto passing = make_type("app:/data/Trees/skinned passing.foliage", swaying, unravel::foliage_collision::none);
    const auto automatic =
        make_type("app:/data/Trees/skinned auto.foliage", swaying, unravel::foliage_collision::automatic);
    const auto auto_tree = make_type("app:/data/Trees/skinned tall auto.foliage",
                                     tall_swaying,
                                     unravel::foliage_collision::automatic,
                                     0.2f);
    const auto auto_rock =
        make_type("app:/data/Trees/skinned tall rock.foliage", tall_swaying, unravel::foliage_collision::automatic);
    in.scan.foliage_types = {trunked, hulled, trunkless, hull_less, passing, automatic, auto_tree, auto_rock};
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto reported = [&](const std::string& key)
    {
        return std::any_of(issues.begin(),
                           issues.end(),
                           [&](const audit::issue& issue) { return issue.rule == audit::rules::FOLIAGE_COLLISION_NO_SHAPE && issue.where.key == key; });
    };
    check(count_rule(issues, audit::rules::FOLIAGE_COLLISION_NO_SHAPE) == 3 && reported(trunkless.type) &&
              reported(hull_less.type) && reported(auto_tree.type),
          "a type set to collide by a trunk or a hull its mesh's compile did not find is reported, and so is one on "
          "Auto whose swaying plants are as tall as trees without a trunk; types whose mesh has them, one that does "
          "not collide, one on Auto whose mesh measures nothing and a still one on Auto, whose materials decide, are "
          "not");
}

void test_foliage_thinning_edge()
{
    audit::input in;
    in.scan.ran = true;
    const auto make_type = [](float thinning, float blend, bool impostor)
    {
        auto definition = std::make_shared<unravel::foliage_type>();
        definition->cull_screen_size = 0.01f;
        definition->thinning_screen_size = thinning;
        definition->ground_blend = blend;
        definition->use_impostor = impostor;
        return definition;
    };
    const std::string edge = "app:/data/Vegetation/edge.foliage";
    const std::string blended = "app:/data/Vegetation/blended.foliage";
    const std::string whole = "app:/data/Vegetation/whole.foliage";
    const std::string shrub = "app:/data/Vegetation/shrub.foliage";
    in.scan.foliage_types.push_back({edge, {}, 0.01f, 0.0f, make_type(0.03f, 0.0f, false)});
    in.scan.foliage_types.push_back({blended, {}, 0.01f, 0.0f, make_type(0.03f, 0.8f, false)});
    in.scan.foliage_types.push_back({whole, {}, 0.01f, 0.0f, make_type(0.0f, 0.0f, false)});
    in.scan.foliage_types.push_back({shrub, {}, 0.01f, 0.0f, make_type(0.03f, 0.0f, true)});
    const auto issues = check_with(in, &audit::detail::check_scenes);
    const auto* found = find_rule_issue(issues, audit::rules::FOLIAGE_THINNING_EDGE);
    require(found != nullptr, "a type that thins without Ground Blend is reported");
    check(count_rule(issues, audit::rules::FOLIAGE_THINNING_EDGE) == 1 && found->where.key == edge,
          "only it: not a blended type, one that does not thin, or one drawing an impostor, which does not thin");
}

void test_foliage_cost_rules()
{
    audit::input in;
    in.scan.ran = true;
    const std::string valley = "app:/data/Valley.spfb";
    const std::string grass = "app:/data/Vegetation/grass.foliage";
    const std::string far_trees = "app:/data/Vegetation/far trees.foliage";
    const std::string capped = "app:/data/Vegetation/capped.foliage";
    in.scan.foliage_components.push_back({valley, "7", "Foliage", 2.0f});
    in.scan.foliage_types.push_back({grass, {}, 0.01f, 0.0f});
    in.scan.foliage_types.push_back({far_trees, {}, 0.002f, 0.0f});
    in.scan.foliage_types.push_back({capped, {}, 0.001f, 400.0f});
    const std::vector<std::string> shipped = {valley, grass, far_trees, capped};
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, shipped));
    in.profiles.push_back(make_profile("Android", target_platform::android, shipped));
    in.profiles.push_back(make_profile("Web", target_platform::web, shipped));
    const auto issues = check_with(in, &audit::detail::check_scenes);

    const auto* scaled = find_rule_issue(issues, audit::rules::FOLIAGE_DISTANCE_SCALE);
    require(scaled != nullptr, "a Foliage component with a Distance Scale of 2 is reported");
    check(scaled->where.key == valley && contains(scaled->message, "2 times"), "the issue names the scale: " + scaled->message);
    check(scaled->profiles == std::vector<std::string>{"Android", "Web"}, "the desktop draws the far plants; phones and the web are told");

    const auto* far_drawn = find_rule_issue(issues, audit::rules::FOLIAGE_CULL_SIZE);
    require(far_drawn != nullptr, "a Foliage Type drawn down to a small size is reported");
    check(count_rule(issues, audit::rules::FOLIAGE_CULL_SIZE) == 1 && far_drawn->where.key == far_trees,
          "only the type below the limit without a Max Distance is reported");
    check(far_drawn->profiles == std::vector<std::string>{"Android", "Web"}, "the desktop has no limit for the Cull Screen Size");

    in.scan.foliage_components.front().distance_scale = 1.0f;
    in.scan.foliage_types[1].cull_screen_size = 0.01f;
    const auto settled = check_with(in, &audit::detail::check_scenes);
    check(count_rule(settled, audit::rules::FOLIAGE_DISTANCE_SCALE) == 0 && count_rule(settled, audit::rules::FOLIAGE_CULL_SIZE) == 0,
          "a Distance Scale of 1 and the default Cull Screen Size are not reported");

    // Around Camera rules: 400 thousand plants at scales of 1 are past the phone's limit, not the desktop's or the
    // web's; a phone profile at half the density and 0.6 of the distance grows a seventh of them, under its limit.
    in.scan.foliage_camera_rules.push_back({valley, "7", "Foliage", 400000.0});
    const auto grown = check_with(in, &audit::detail::check_scenes);
    const auto* dense = find_rule_issue(grown, audit::rules::FOLIAGE_CAMERA_RULES_COST);
    require(dense != nullptr, "Around Camera rules past a platform's plants are reported");
    check(dense->profiles == std::vector<std::string>{"Android"} && contains(dense->message, "400 thousand"),
          "only the phone is told, with the count: " + dense->message);
    in.profiles[1].resolved.graphics.foliage.density_scale = 0.5f;
    in.profiles[1].resolved.graphics.foliage.distance_scale = 0.6f;
    const auto scaled_down = check_with(in, &audit::detail::check_scenes);
    check(count_rule(scaled_down, audit::rules::FOLIAGE_CAMERA_RULES_COST) == 0, "a phone profile's lower foliage scales bring the plants under its limit");
}

void test_navigation_rules()
{
    audit::input in;
    in.scan.ran = true;
    const std::string arena = "app:/data/Arena.spfb";
    in.profiles.push_back(make_profile("Desktop", target_platform::desktop, {arena}));
    in.profiles.push_back(make_profile("Android", target_platform::android, {arena}));
    in.profiles.push_back(make_profile("Web", target_platform::web, {arena}));

    // A volume whose saved build is out of date, and one that covers another's tile.
    in.scan.nav_stale.push_back({arena, "3", "Navigation", "The volume's saved build is not what the scene builds now."});
    in.scan.nav_overlaps.push_back(
        {arena, "4", "East", "The volume covers 1 tile that the volume \"West\" covers too, for \"Humanoid\"."});
    const auto found = check_with(in, &audit::detail::check_scenes);
    const auto* stale = find_rule_issue(found, audit::rules::NAV_STALE);
    require(stale != nullptr, "a volume whose saved build is out of date is reported");
    check(stale->level == audit::severity::info && count_rule(found, audit::rules::NAV_STALE) == 1,
          "once, as information: a deploy builds it");
    const auto* overlap = find_rule_issue(found, audit::rules::NAV_VOLUME_OVERLAP);
    require(overlap != nullptr, "volumes that share a tile are reported");
    check(overlap->level == audit::severity::warning && contains(overlap->message, "West"),
          "as a warning that names the other volume: " + overlap->message);

    // 40 MiB of navigation is past the phone's and the browser's limits, not the desktop's.
    in.scan.nav_volumes.push_back({arena, "3", "Navigation", size_t(8) * 1024 * 1024, size_t(32) * 1024 * 1024});
    const auto heavy = check_with(in, &audit::detail::check_scenes);
    const auto* memory = find_rule_issue(heavy, audit::rules::NAV_MEMORY);
    require(memory != nullptr, "a volume past a platform's navigation memory is reported");
    check(memory->profiles == std::vector<std::string>{"Android"} && contains(memory->message, "40.0 MiB"),
          "only for the phone (the browser allows 48 MiB), with the size: " + memory->message);

    // Nav Agents of an agent type no volume of the scene builds.
    in.scan.nav_agents_without_mesh.push_back(
        {arena,
         "7",
         "Goblin",
         "The agent and 11 other Nav Agents of the scene walk the agent type \"Large\", which no Nav Mesh Volume of the "
         "scene builds."});
    const auto stranded = check_with(in, &audit::detail::check_scenes);
    const auto* without_mesh = find_rule_issue(stranded, audit::rules::NAV_AGENT_WITHOUT_MESH);
    require(without_mesh != nullptr, "agents whose agent type no volume builds are reported");
    check(without_mesh->level == audit::severity::warning && contains(without_mesh->message, "\"Large\"") &&
              count_rule(stranded, audit::rules::NAV_AGENT_WITHOUT_MESH) == 1,
          "once, as a warning that names the agent type: " + without_mesh->message);

    // A volume set to Geometry over 400 tiles is past the phone's and the browser's limits, not the desktop's.
    in.scan.nav_volumes.push_back({arena, "5", "Arena", 0, 0, 400});
    const auto reading = check_with(in, &audit::detail::check_scenes);
    const auto* geometry = find_rule_issue(reading, audit::rules::NAV_RUNTIME_GEOMETRY);
    require(geometry != nullptr, "a volume that reads colliders over many tiles is reported");
    check(geometry->profiles == std::vector<std::string>{"Android", "Web"} && contains(geometry->message, "400 tiles") &&
              geometry->level == audit::severity::warning,
          "as a warning for the phone and the browser, with the count: " + geometry->message);
    in.scan.nav_volumes.back().geometry_tiles = 0;

    in.scan.nav_volumes.front().cache_bytes = 0;
    in.scan.nav_stale.clear();
    in.scan.nav_overlaps.clear();
    in.scan.nav_agents_without_mesh.clear();
    const auto clean = check_with(in, &audit::detail::check_scenes);
    check(count_rule(clean, audit::rules::NAV_STALE) == 0 && count_rule(clean, audit::rules::NAV_VOLUME_OVERLAP) == 0 &&
              count_rule(clean, audit::rules::NAV_MEMORY) == 0 && count_rule(clean, audit::rules::NAV_RUNTIME_GEOMETRY) == 0 &&
              count_rule(clean, audit::rules::NAV_AGENT_WITHOUT_MESH) == 0,
          "a current volume of its own tiles, under every limit, with agents of the types it builds, is not reported");
}

void test_code_grouping()
{
    audit::input in;
    in.code.ran = true;
    const auto finding = [](const char* rule, std::uint32_t line, const char* method, const char* target, const char* detail,
                            std::vector<std::string> path)
    {
        return audit::code_finding{rule, "app:/data/Player.cs", line, method, target, detail, std::move(path)};
    };
    in.code.findings.push_back(finding(audit::rules::CODE_LOG, 30, "Player.OnUpdate", "Log.Info", "", {"Player.OnUpdate"}));
    in.code.findings.push_back(finding(audit::rules::CODE_LOG, 12, "Player.OnUpdate", "Log.Info", "", {"Player.OnUpdate"}));
    in.code.findings.push_back(finding(audit::rules::CODE_LOG, 40, "Player.Move", "Log.Info", "", {"Player.OnUpdate", "Player.Move"}));
    in.code.findings.push_back(finding("code.unknown", 1, "Player.OnUpdate", "x", "", {}));
    in.code.findings.push_back(finding(audit::rules::CODE_ARRAY, 50, "Player.Move", "Object[]", "String.Format", {"Player.OnUpdate", "Player.Move"}));
    in.code.findings.push_back(finding(audit::rules::CODE_ARRAY, 51, "Player.Move", "Object[]", "", {"Player.OnUpdate", "Player.Move"}));
    in.code.findings.push_back(finding(audit::rules::CODE_ALLOCATING_CALL, 52, "Player.Move", "Entity.name", "a new string on every call", {"Player.OnUpdate", "Player.Move"}));
    in.code.findings.push_back(finding(audit::rules::CODE_STRING, 60, "Player.Move", "Int32.ToString", "", {"Player.OnUpdate", "Player.Move"}));
    in.code.findings.push_back(finding(audit::rules::CODE_STRING, 60, "Player.Move", "String.Concat", "", {"Player.OnUpdate", "Player.Move"}));
    in.code.findings.push_back(finding(audit::rules::CODE_OBJECT, 70, "Player.Spawn (iterator)", "WaitForSeconds", "", {"Player.Spawn (iterator)"}));
    const auto issues = check_with(in, &audit::detail::check_code);
    check_eq(issues.size(), 7, "findings of one rule, method and target make one issue; a params array is its own; unknown rules are dropped");
    const auto by_method = [&issues](const char* rule, const char* method) -> const audit::issue*
    {
        const auto found = std::find_if(issues.begin(),
                                        issues.end(),
                                        [&](const audit::issue& item)
                                        {
                                            return item.rule == rule && item.where.detail == method;
                                        });
        return found != issues.end() ? &*found : nullptr;
    };
    const auto* first = by_method(audit::rules::CODE_LOG, "Player.OnUpdate");
    require(first != nullptr, "the log finding is reported");
    check(first->where.line == 12 && first->lines == std::vector<std::uint32_t>{12, 30} && first->details.empty(),
          "the issue lists its lines in order, points at the first, and keeps them out of the details");
    check(!contains(first->message, "12") && !contains(first->message, "Line"), "the message does not repeat the lines");
    const auto* moved = by_method(audit::rules::CODE_LOG, "Player.Move");
    require(moved != nullptr, "the finding off the update method is reported");
    check(moved->call_path == std::vector<std::string>{"Player.OnUpdate", "Player.Move"},
          "a finding off the update method keeps how it is reached");
    const auto* call = by_method(audit::rules::CODE_ALLOCATING_CALL, "Player.Move");
    require(call != nullptr, "the allocating engine call is reported");
    check(contains(call->message, "Entity.name") && contains(call->message, "a new string"),
          "the allocating call says what it allocates");
    const auto params = std::count_if(issues.begin(),
                                      issues.end(),
                                      [](const audit::issue& item)
                                      {
                                          return item.rule == audit::rules::CODE_ARRAY && contains(item.message, "params argument of String.Format");
                                      });
    check_eq(params, 1, "a params array names the call it is passed to");
    const auto* strings = by_method(audit::rules::CODE_STRING, "Player.Move");
    require(strings != nullptr, "the string building is reported");
    check(contains(strings->message, "Int32.ToString and String.Concat") && strings->lines == std::vector<std::uint32_t>{60},
          "a concatenation and the ToString of its parts make one issue that names both");
    const auto* coroutine = by_method(audit::rules::CODE_OBJECT, "Player.Spawn (iterator)");
    require(coroutine != nullptr, "the coroutine's allocation is reported");
    check(contains(coroutine->message, "each time the coroutine resumes") && !contains(coroutine->message, "each time it runs"),
          "code in a coroutine runs each time the coroutine resumes, not every frame");
}

const char* const AUDIT_PROBE_SOURCE = R"cs(
using System.Linq;
using Unravel.Core;

public class AuditProbe : ScriptComponent
{
    private int[] values = new int[8];

    public override void OnUpdate()
    {
        var found = Scene.FindEntityByName("Player");
        var hits = Physics.RaycastAll(new Vector3(0, 0, 0), new Vector3(0, 0, 1));
        int total = values.Where(v => v > 0).Count();
        int threshold = total;
        int above = values.Count(v => v > threshold);
        object boxed = total;
        string text = "Total: " + total.ToString();
        var list = new System.Collections.Generic.List<int>();
        var array = new float[4];
        Log.Info(text);
        Use(found, hits, above, boxed, list, array);
        Helper();
    }

    private void Use(Entity a, RaycastHit[] b, int c, object d, System.Collections.Generic.List<int> e, float[] f)
    {
    }

    private void Keep(object value)
    {
    }

    private void Helper()
    {
        var method = typeof(AuditProbe).GetMethod("Helper");
        Keep(method);
    }
}

public class EmptyProbe : ScriptComponent
{
    public override void OnUpdate()
    {
    }
}

public class CacheProbe : ScriptComponent
{
    private System.Collections.Generic.Dictionary<int, System.Collections.Generic.List<int>> cache =
        new System.Collections.Generic.Dictionary<int, System.Collections.Generic.List<int>>();
    private System.Collections.Generic.List<int>[] slots = new System.Collections.Generic.List<int>[4];
    private int frame;

    public override void OnUpdate()
    {
        frame++;
        int key = frame % 4;
        if (!cache.TryGetValue(key, out var list))
        {
            list = new System.Collections.Generic.List<int>();
            cache[key] = list;
        }
        slots[key] ??= new System.Collections.Generic.List<int>();
        ModelComponent model = owner.GetComponent<ModelComponent>();
        Keep(list, slots[key], model != null ? model.GetMaterialInstance(0) : null);
        AudioSourceComponent audio = owner.GetComponent<AudioSourceComponent>();
        UIDocumentComponent ui = owner.GetComponent<UIDocumentComponent>();
        UIDocument document = ui != null ? ui.document : null;
        Keep(audio != null ? audio.clip : null, document != null ? document.root : null, Describe(key));
        MaterialInstance instance = model != null ? model.GetMaterialInstance(0) : null;
        Keep(instance != null ? instance.sharedMaterial : null, null, null);
    }

    private Label label;

    // Remade only when the key changes: a cache with a stale check, filled through an object initializer.
    private Label Describe(int key)
    {
        if (label == null || label.Key != key)
        {
            label = new Label { Key = key };
        }
        return label;
    }

    private void Keep(object a, object b, object c)
    {
    }
}

public class Label
{
    public int Key;
}

public class JoinProbe : ScriptComponent
{
    private string label;

    public override void OnUpdate()
    {
        // An array of its own, kept in a local and then joined: not the params array of a concatenation.
        var parts = new string[2];
        parts[0] = "a";
        parts[1] = label;
        label = string.Join(",", parts);
    }
}

public class ReplaceProbe : ScriptComponent
{
    private System.Collections.Generic.List<int> live;
    private System.Collections.Generic.List<int> scratch;

    public override void OnUpdate()
    {
        // Replaced every frame while it is set, and made every frame: neither is a cache.
        if (live != null)
        {
            live = new System.Collections.Generic.List<int>();
        }
        scratch = new System.Collections.Generic.List<int>();
    }
}

public class CoroutineProbe : ScriptComponent
{
    public string Sequence = "a|b";
    private int seen;

    public override void OnStart()
    {
        StartCoroutine(Run());
    }

    private System.Collections.IEnumerator Run()
    {
        string[] parts = Sequence.Split('|');
        Prepare();
        while (true)
        {
            yield return new WaitForSeconds(1.0f);
            seen += parts.Length;
        }
    }

    private void Prepare()
    {
        var once = new System.Collections.Generic.List<int>();
        seen = once.Count;
    }
}

public class ColdPathProbe : ScriptComponent
{
    public Prefab Character;
    private System.Collections.Generic.List<int> cache;
    private float[] buffer;
    private System.Collections.Generic.IEnumerable<int> items = new int[4];
    private int count;

    public override void OnLateUpdate()
    {
        if (!Spawn())
        {
            throw new System.InvalidOperationException("The spawn failed after " + count + " entities.");
        }
        cache ??= new System.Collections.Generic.List<int>();
        if (buffer == null)
        {
            buffer = new float[16];
        }
        try
        {
            count++;
        }
        catch (System.Exception error)
        {
            string text = "Caught " + error.Message;
            Keep(text);
        }
        Keep(owner.name);
        Keep(owner.transform.children);
        Keep(Assets.GetAsset<Prefab>("Prefabs/Enemy.pfb"));
        foreach (var item in items)
        {
            count += item;
        }
        Keep(System.DateTime.Now);
        if (count > 1000)
        {
            System.GC.Collect();
            System.Threading.Thread.Sleep(1);
            Keep(System.IO.File.Exists("save.json"));
        }
        string name = owner.name;
        Keep(string.Format("{0}{1}{2}{3}", name, name, name, name));
        Many(1, 2, 3);
    }

    private void Many(params int[] values)
    {
    }

    private bool Spawn()
    {
        Entity entity = Scene.Instantiate(Character);
        if (!entity.IsValid())
        {
            Log.Error($"ColdPathProbe: the Character prefab did not instantiate after {count} entities.");
            return false;
        }
        if (count < 0)
        {
            Log.Warning("ColdPathProbe: the count is negative: " + count.ToString());
        }
        return true;
    }

    private void Keep(System.DateTime value)
    {
    }

    private void Keep(bool value)
    {
    }

    private void Keep(object value)
    {
    }
}
)cs";

auto find_findings(const audit::code_analysis& code, const std::string& rule, const std::string& method)
    -> std::vector<const audit::code_finding*>
{
    std::vector<const audit::code_finding*> found;
    for(const auto& finding : code.findings)
    {
        if(finding.rule == rule && finding.method == method)
        {
            found.push_back(&finding);
        }
    }
    return found;
}

auto has_finding(const audit::code_analysis& code, const std::string& rule, const std::string& method, const std::string& target)
    -> bool
{
    const auto found = find_findings(code, rule, method);
    return std::any_of(found.begin(),
                       found.end(),
                       [&target](const audit::code_finding* finding)
                       {
                           return finding->target == target;
                       });
}

auto count_findings(const audit::code_analysis& code, const std::string& rule) -> std::size_t
{
    return static_cast<std::size_t>(std::count_if(code.findings.begin(),
                                                  code.findings.end(),
                                                  [&rule](const audit::code_finding& finding)
                                                  {
                                                      return finding.rule == rule;
                                                  }));
}

constexpr const char* AUDIT_PART_SOURCE = R"(
public class AuditPart : Unravel.Core.ScriptComponent
{
    public int count;
    public override void OnUpdate() { count++; }
    public static float[] MakeValues(int size) { return new float[size]; }
}
)";

constexpr const char* AUDIT_PART_USER_SOURCE = R"(
public class AuditPartUser : Unravel.Core.ScriptComponent
{
    public float total;
    public override void OnUpdate() { total += AuditPart.MakeValues(4)[0]; }
}
)";

void test_code_tool(const fs::path& folder)
{
    const auto tool = fs::resolve_protocol("binary:/code_audit/Unravel.CodeAudit.dll");
    const auto engine_library = fs::resolve_protocol(unravel::script_system::get_lib_compiled_key("engine"));
    fs::error_code ec;
    if(!fs::exists(tool, ec))
    {
        skip("the script analysis tool is not built beside the runner (build the code_audit target)");
    }
    if(!fs::exists(engine_library, ec))
    {
        skip("the engine's script library is not compiled yet: start the editor of this build once");
    }
    fs::create_directories(folder, ec);
    const auto source = folder / "AuditProbe.cs";
    std::ofstream(source, std::ios::binary) << AUDIT_PROBE_SOURCE;

    const auto part_source = folder / "AuditPart.cs";
    std::ofstream(part_source, std::ios::binary) << AUDIT_PART_SOURCE;
    const auto user_source = folder / "AuditPartUser.cs";
    std::ofstream(user_source, std::ios::binary) << AUDIT_PART_USER_SOURCE;

    dotnet::compiler_params params;
    params.references = {engine_library.filename().string()};
    params.references_locations = {engine_library.parent_path().string()};
    // The runner does not start the script bridge, which names the framework's reference assemblies to the
    // compiler: the ones it keeps beside itself for the target framework are passed here. The folder of another
    // framework holds a second core library, and the compiler then finds no predefined types.
    const auto framework = fs::resolve_protocol("binary:/clrpp/ref") / ("net" + dotnet::get_dotnet_version());
    for(const auto& file : fs::directory_iterator(framework, ec))
    {
        if(file.path().extension() == ".dll")
        {
            params.references.push_back(file.path().string());
        }
    }
    params.debug = true;
    params.debug_symbols = true;
    // The compiler alone: dotnet::compile also weaves the library, which needs the script bridge running.
    const auto compile = [&](const fs::path& file, const std::string& name)
    {
        params.files = {file.string()};
        params.output_name = (folder / (name + ".dll")).string();
        const auto command = dotnet::create_compile_command_detailed_rsp(params, (folder / (name + ".rsp")).string());
        std::vector<std::string> arguments{fs::to_utf8_string(fs::path(command.cmd))};
        for(const auto& argument : command.args)
        {
            arguments.push_back(fs::to_utf8_string(fs::path(argument)));
        }
        const auto compiled = subprocess::call(arguments);
        require(compiled.retcode == 0 && fs::exists(params.output_name, ec),
                "the script " + name + " compiles against the engine's library: " + compiled.out_output);
        return fs::path(params.output_name);
    };
    const auto probe_library = compile(source, "audit-probe");
    const auto part_library = compile(part_source, "audit-part");
    params.references.push_back(part_library.string());
    const auto part_user_library = compile(user_source, "audit-part-user");

    audit::code_tool_paths paths;
    paths.dotnet = dotnet::create_compile_command_detailed(dotnet::compiler_params{}).cmd;
    paths.tool = tool;
    paths.assemblies = {probe_library};
    paths.reference_folders = {engine_library.parent_path()};
    for(const auto& entry : fs::directory_iterator(fs::resolve_protocol("binary:/clrpp/ref"), ec))
    {
        paths.reference_folders.push_back(entry.path());
    }
    paths.project_root = folder;
    const auto code = audit::run_code_analysis(paths, {});
    require(code.ran, "the analysis runs: " + code.error);
    check_eq(code.entry_points.size(), 7, "the six update methods and the coroutine are entry points");
    auto with_part = paths;
    with_part.assemblies = {part_user_library, part_library};
    const auto part_code = audit::run_code_analysis(with_part, {});
    check_eq(part_code.entry_points.size(), 2, "the update methods of the library and of its part are entry points");
    check(has_finding(part_code, audit::rules::CODE_ARRAY, "AuditPart.MakeValues", "Single[]"),
          "a call into a part of the library is followed");

    const std::string probe = "AuditProbe.OnUpdate";
    check_eq(count_findings(code, audit::rules::CODE_FIND_ENTITY), 1, "the entity search is found");
    check_eq(count_findings(code, audit::rules::CODE_CAST_ALL), 1, "the allocating raycast is found");
    check(count_findings(code, audit::rules::CODE_LINQ) >= 2, "both LINQ calls are found");
    check_eq(find_findings(code, audit::rules::CODE_BOXING, probe).size(), 1, "the boxed int is found");
    check(find_findings(code, audit::rules::CODE_STRING, probe).size() >= 2, "the concatenation and the ToString are found");
    check(has_finding(code, audit::rules::CODE_ARRAY, probe, "Single[]"), "the float array is found");
    check(has_finding(code, audit::rules::CODE_OBJECT, probe, "List<Int32>"), "the list is found");
    check_eq(count_findings(code, audit::rules::CODE_LOG), 1, "the routine log line is found, the warning and error are not");
    check_eq(count_findings(code, audit::rules::CODE_EMPTY_UPDATE), 1, "the empty update method is found");
    // The capturing lambda allocates its closure and its delegate; the one that captures nothing is cached.
    std::size_t delegates = 0;
    std::size_t closures = 0;
    for(const auto& finding : code.findings)
    {
        if(finding.rule == audit::rules::CODE_CLOSURE)
        {
            delegates += finding.detail == "delegate" ? 1 : 0;
            closures += finding.detail == "closure" ? 1 : 0;
        }
    }
    check_eq(closures, 1, "the capturing lambda's closure is found");
    check_eq(delegates, 1, "only the capturing lambda's delegate is found, not the cached one");

    const auto reflection = std::find_if(code.findings.begin(),
                                         code.findings.end(),
                                         [](const audit::code_finding& finding)
                                         {
                                             return finding.rule == audit::rules::CODE_REFLECTION;
                                         });
    require(reflection != code.findings.end(), "the reflection in a called method is found");
    check(reflection->method == "AuditProbe.Helper" &&
              reflection->path == std::vector<std::string>{"AuditProbe.OnUpdate", "AuditProbe.Helper"},
          "a finding off the update method keeps its path");
    check(reflection->line > 0 && contains(reflection->file, "AuditProbe.cs"), "findings carry the script's file and line");

    // Error paths and one-time setup are not per-frame costs.
    const std::string late = "ColdPathProbe.OnLateUpdate";
    const std::string spawn = "ColdPathProbe.Spawn";
    check(find_findings(code, audit::rules::CODE_STRING, spawn).empty() && find_findings(code, audit::rules::CODE_LOG, spawn).empty(),
          "the strings built for Log.Error and Log.Warning on an error branch are not reported");
    check(find_findings(code, audit::rules::CODE_OBJECT, late).empty(),
          "neither the exception thrown on an error branch nor the list made once is reported");
    check(!has_finding(code, audit::rules::CODE_ARRAY, late, "Single[]"), "the buffer made once is not reported");
    check(find_findings(code, audit::rules::CODE_STRING, late).size() == 1 && has_finding(code, audit::rules::CODE_STRING, late, "String.Format"),
          "only the string built every run is reported, not the ones in the throw and the catch");
    check(has_finding(code, audit::rules::CODE_INSTANTIATE, spawn, "Scene.Instantiate"), "the instantiation is found");

    // A coroutine's code before its loop runs once each time it starts; its loop runs again and again.
    const std::string coroutine = "CoroutineProbe.Run (iterator)";
    check(find_findings(code, audit::rules::CODE_STRING, coroutine).empty(), "the split before the coroutine's loop is not reported");
    check(find_findings(code, audit::rules::CODE_OBJECT, "CoroutineProbe.Prepare").empty(),
          "a method the coroutine calls before its loop is not followed");
    check(has_finding(code, audit::rules::CODE_OBJECT, coroutine, "WaitForSeconds"), "the wait made in the coroutine's loop is reported");

    // What a cache makes once is not a per-frame cost: an entry a lookup missed, a slot left empty until first use, and
    // the engine's own cached wrappers.
    const std::string cached = "CacheProbe.OnUpdate";
    check(find_findings(code, audit::rules::CODE_OBJECT, cached).empty(), "the lists a cache makes on a miss and on first use are not reported");
    check(!has_finding(code, audit::rules::CODE_ALLOCATING_CALL, cached, "ModelComponent.GetMaterialInstance") &&
              !has_finding(code, audit::rules::CODE_ALLOCATING_CALL, cached, "AudioSourceComponent.clip") &&
              !has_finding(code, audit::rules::CODE_ALLOCATING_CALL, cached, "UIDocumentComponent.document") &&
              !has_finding(code, audit::rules::CODE_ALLOCATING_CALL, cached, "UIDocument.root"),
          "engine calls that make their object once and keep it are not reported");
    const auto shared = find_findings(code, audit::rules::CODE_ALLOCATING_CALL, cached);
    const auto shared_material = std::find_if(shared.begin(),
                                              shared.end(),
                                              [](const audit::code_finding* finding)
                                              {
                                                  return finding->target == "MaterialInstance.sharedMaterial";
                                              });
    require(shared_material != shared.end(), "an engine getter that allocates on some of its paths is reported");
    check(contains((*shared_material)->detail, "on some calls"), "it says only some calls allocate");
    check(find_findings(code, audit::rules::CODE_OBJECT, "CacheProbe.Describe").empty(),
          "an object remade only when its key changes is not reported");
    check(has_finding(code, audit::rules::CODE_ARRAY, "JoinProbe.OnUpdate", "String[]"),
          "an array kept in a local and passed to a call later is reported as an array of its own");
    const auto replaced = find_findings(code, audit::rules::CODE_OBJECT, "ReplaceProbe.OnUpdate");
    check_eq(replaced.size(), 2, "an object replaced while it is set, and one made every frame, are reported");

    // The engine calls that allocate, and the other per-frame costs.
    const auto names = find_findings(code, audit::rules::CODE_ALLOCATING_CALL, late);
    const auto name = std::find_if(names.begin(),
                                   names.end(),
                                   [](const audit::code_finding* finding)
                                   {
                                       return finding->target == "Entity.name";
                                   });
    require(name != names.end(), "reading an entity's name is found as an allocating call");
    check((*name)->detail == "a new string on every call", "the name allocates a new string on every call");
    const auto children = std::find_if(names.begin(),
                                       names.end(),
                                       [](const audit::code_finding* finding)
                                       {
                                           return finding->target == "TransformComponent.children";
                                       });
    require(children != names.end(), "reading a transform's children is found as an allocating call");
    check((*children)->detail == "a new Entity[] on every call", "the children allocate a new Entity[] on every call");
    check(!has_finding(code, audit::rules::CODE_ALLOCATING_CALL, late, "Entity.transform") &&
              !has_finding(code, audit::rules::CODE_ALLOCATING_CALL, late, "Component.owner"),
          "engine getters that allocate nothing are not reported");
    check(has_finding(code, audit::rules::CODE_ASSET_LOOKUP, late, "Assets.GetAsset"), "the asset lookup by key is found");
    check(has_finding(code, audit::rules::CODE_INTERFACE_ENUMERATION, late, "IEnumerable<Int32>"),
          "the loop through an interface is found");
    check(has_finding(code, audit::rules::CODE_LOCAL_TIME, late, "DateTime.Now"), "the local time read is found");
    check(has_finding(code, audit::rules::CODE_GC_COLLECT, late, "GC.Collect"), "the forced collection is found");
    check(has_finding(code, audit::rules::CODE_BLOCKING_WAIT, late, "Thread.Sleep"), "the blocking wait is found");
    check(has_finding(code, audit::rules::CODE_FILE_ACCESS, late, "File.Exists"), "the file access is found");
    const auto arrays = find_findings(code, audit::rules::CODE_ARRAY, late);
    // String.Format takes its arguments in a span on the stack (params ReadOnlySpan), so only Many allocates one.
    check(arrays.size() == 1 && arrays.front()->target == "Int32[]" && arrays.front()->detail == "ColdPathProbe.Many",
          "the params array names the call it is passed to");
}

void test_deploy_reports(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder / "data" / "app" / "compiled", ec);
    std::ofstream(folder / "data" / "app" / "compiled" / "wall.png.asset", std::ios::binary) << std::string(1000, 'a');
    std::ofstream(folder / "data" / "app" / "compiled" / "hit.wav.asset", std::ios::binary) << std::string(300, 'b');
    std::ofstream(folder / "data" / "app" / "compiled" / "app-script.dll", std::ios::binary) << std::string(50, 'c');
    const auto files = deployment::list_deploy_files(folder);
    require(files.size() == 3, "every file is listed");
    std::map<std::string, std::string> categories;
    for(const auto& file : files)
    {
        categories[file.path] = file.category;
    }
    check(categories["data/app/compiled/wall.png.asset"] == "Textures" && categories["data/app/compiled/hit.wav.asset"] == "Audio" &&
              categories["data/app/compiled/app-script.dll"] == "Scripts",
          "files fall in their categories");

    deployment::deploy_report older;
    older.build_bytes = 1350;
    older.files = files;
    auto newer = older;
    newer.files[2].bytes += 500;
    newer.files.push_back({"data/app/compiled/new.png.asset", "Textures", 2000});
    newer.build_bytes = 3850;
    const auto change = deployment::compare_deploy_reports(older, newer);
    check(change.build_bytes == 2500, "the build's growth is the difference");
    check(!change.categories.empty() && change.categories.front().first == "Textures" && change.categories.front().second == 2500,
          "the category that grew most comes first");
    check(change.files.size() == 2 && change.files.front().first == "data/app/compiled/new.png.asset",
          "new and grown files are listed, largest first");

    deployment::deploy_report read;
    std::string error;
    check(deployment::read_deploy_report(deployment::write_deploy_report(newer), read, error) && read.files.size() == 4 &&
              read.build_bytes == 3850,
          "a deploy report reads back: " + error);
}

void run_project_audit_suite(rtti::context& ctx)
{
    const auto temp = temp_path("project_audit");
    fs::error_code ec;
    fs::remove_all(temp, ec);
    try
    {
        RUN_CASE(test_config_round_trip());
        RUN_CASE(test_report_round_trip());
        RUN_CASE(test_texture_facts_from_compiled_file());
        RUN_CASE(test_texture_rules());
        RUN_CASE(test_normal_map_green_rule());
        RUN_CASE(test_normal_map_green_facts(temp / "green"));
        RUN_CASE(test_audio_and_mesh_rules());
        RUN_CASE(test_missing_texture_rule());
        RUN_CASE(test_heavy_morph_rule());
        RUN_CASE(test_duplicate_files(temp / "duplicates"));
        RUN_CASE(test_settings_rules());
        RUN_CASE(test_small_meshes_from_clusters_rule());
        RUN_CASE(test_web_phone_settings_rule());
        RUN_CASE(test_physics_slow_motion_rule());
        RUN_CASE(test_audio_voices_rule());
        RUN_CASE(test_scene_rules());
        RUN_CASE(test_foliage_mesh_rule());
        RUN_CASE(test_foliage_cost_rules());
        RUN_CASE(test_navigation_rules());
        RUN_CASE(test_foliage_thinning_edge());
        RUN_CASE(test_alpha_coverage_rule());
        RUN_CASE(test_color_texture_rule());
        RUN_CASE(test_foliage_impostor_rule(ctx));
        RUN_CASE(test_foliage_far_impostor_rule(ctx));
        RUN_CASE(test_foliage_far_canopy_rule(ctx));
        RUN_CASE(test_foliage_collision_rule());
        RUN_CASE(test_foliage_rule_problems());
        RUN_CASE(test_shadow_lights_without_distance());
        RUN_CASE(test_foliage_generated_rule());
        RUN_CASE(test_wind_rule());
        RUN_CASE(test_render_texture_rules());
        RUN_CASE(test_facts_without_import_settings(temp / "facts"));
        RUN_CASE(test_video_rules());
        RUN_CASE(test_native_library_rule());
        RUN_CASE(test_destructible_facts(temp / "destructible"));
        RUN_CASE(test_destructible_piece_rule());
        RUN_CASE(test_destructible_open_mesh_rule());
        RUN_CASE(test_debris_bodies_setting());
        RUN_CASE(test_destructible_pieces_setting());
        RUN_CASE(test_code_grouping());
        RUN_CASE(test_code_tool(temp / "code"));
        RUN_CASE(test_deploy_reports(temp / "deploy"));
    }
    catch(const std::exception& ex)
    {
        check(false, std::string("unexpected exception: ") + ex.what());
    }
    fs::remove_all(temp, ec);
}

} // namespace

REGISTER_TEST_SUITE("project audit", run_project_audit_suite, {.lane = ::unravel::suite_lane::tools})
