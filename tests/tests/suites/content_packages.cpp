/*
 * Validation suite for content packages (.unravelpkg): export, import, update and removal.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "content packages"
 *
 * Projects are folders under a temp folder, their asset databases read from their .meta files the way the
 * editor reads them. This pins:
 *   - versions and ranges parse and order (pre-releases before releases, caret and tilde ranges);
 *   - package paths that climb out of the data folder, are absolute, hold odd characters, name a Windows device or
 *     end in a dot or a space are refused, and so is a package whose folder or demo scene has such a path;
 *   - an export takes the folder's assets, the project assets they reference (outside the folder too), the
 *     script that defines a script type a prefab uses, and lists the engine assets without shipping them;
 *   - the same content exports to the same bytes; the folder's README travels beside the content;
 *   - a script outside the folder that belongs to another package (installed, or with its source folder in the project)
 *     stays out, and that package becomes one the exported one needs; a range its author gave stays while it fits;
 *   - the export's script check builds the package's game scripts, then its editor scripts against the editor's API,
 *     with the scripts of the packages it needs, each package's as a library of its own;
 *   - it adds the project's scripts that declare what the build misses (a type of the same namespace or of one the
 *     script uses, an attribute, a generic type, a full name), never one the user left out, and names the needed package
 *     whose scripts do not build;
 *   - a first import writes every file with its .meta and its id and records the package; importing it again
 *     changes nothing;
 *   - an update writes the files unchanged since the install, keeps an edited one, and moves a file the new
 *     version dropped to the trash;
 *   - a file whose id the project uses for another file is added as a copy with an id made from the project, and
 *     the package's other files point at the copy; a file whose name is taken is added under a free name;
 *   - a copy whose made id the project holds already gets a new one, and the record names the id it was written with;
 *   - a scene or prefab in a layout this engine does not read stays out; a package that needs a newer engine is
 *     refused; a type two files of one script library would declare blocks the import for the actions picked, and
 *     another action clears it, while partial types, and an editor script's beside a game script's, do not; a file with
 *     no free name left for its copy can only be skipped;
 *   - a damaged package is refused and writes nothing; a trash that fails at once or part way puts the project back
 *     as it was, for an import and for a removal;
 *   - a project record (packages.cfg) that does not read stops imports and removals instead of being written over;
 *   - two plans of an unchanged project are the same, a file created in between makes them differ, and the actions
 *     picked carry over to the files planned alike;
 *   - a package with its own script library brings the packages it needs into libraries of their own too, and keeps
 *     what the project chose over an update; the option is refused where the scripts would not build that way or a
 *     partial type would span two libraries, with the reason; such a package's types clash with another library's only
 *     when they are script components;
 *   - the project's library is built with a part for each such package, which another build without it takes away;
 *   - removing a package moves its unchanged files to the trash, keeps the edited ones and those another package
 *     installed too, names the packages that need it, and drops its record.
 */

#include "../tests.h"

#include <packages/package_archive.h>
#include <packages/package_export.h>
#include <packages/package_import.h>
#include <packages/package_install.h>
#include <packages/package_libraries.h>
#include <packages/package_scripts.h>
#include <packages/package_version.h>

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/asset_manager.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script.h>
#include <filesystem/filesystem.h>
#include <uuid/generate_uuid.h>
#include <version/version.h>

#include <dotnetpp/dotnetpp.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace unravel::test;

namespace
{
using namespace unravel;
using namespace unravel::packages;

constexpr const char* PACKAGES_TEST_NAME = "com.tests.kit";
constexpr const char* PACKAGES_SCRIPT_TYPE = "Kit.ButtonScript";
constexpr const char* PACKAGES_ENGINE_CUBE_KEY = "engine:/data/meshes/cube.emesh";
/// A layout no build reads.
constexpr int PACKAGES_FUTURE_DOCUMENT_VERSION = 99;

auto get_temp_folder() -> fs::path
{
    return temp_path("unravel-tests-content-packages");
}

void write_text(const fs::path& file, const std::string& text)
{
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(text.data(), std::streamsize(text.size()));
}

void write_binary(const fs::path& file, const fs::byte_array_t& bytes)
{
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

auto read_text(const fs::path& file) -> std::string
{
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

auto is_on_disk(const fs::path& file) -> bool
{
    fs::error_code ec;
    return fs::exists(file, ec);
}

/// A .meta as the editor writes one, with the asset's type and id.
auto make_meta(const std::string& type, const hpp::uuid& uid) -> std::string
{
    return "{\n \"meta\": {\n  \"type\": \"" + type + "\",\n  \"uid\": \"" + hpp::to_string(uid) + "\"\n }\n}\n";
}

/// Writes an asset and its .meta into the project's data folder.
void write_asset(const fs::path& project, const std::string& path, const std::string& text, const hpp::uuid& uid)
{
    const auto file = project / "data" / fs::path(path);
    write_text(file, text);
    write_text(fs::path(file.string() + ".meta"), make_meta(fs::path(path).extension().string(), uid));
}

/// The project's asset database, read from its .meta files.
auto read_database(const fs::path& project) -> asset_database::database_t
{
    asset_database::database_t database;
    const auto data = project / "data";
    fs::error_code ec;
    for(fs::recursive_directory_iterator it(data, ec), end; !ec && it != end; it.increment(ec))
    {
        if(it->path().extension() != ".meta")
        {
            continue;
        }
        asset_meta meta;
        if(!load_from_file(it->path().string(), meta) || meta.uid.is_nil())
        {
            continue;
        }
        auto source = it->path();
        source.replace_extension();
        const auto relative = fs::relative(source, data, ec).generic_string();
        database[meta.uid] = {get_data_key(relative), meta};
    }
    return database;
}

/// Everything the test project's engine has: the cube.
auto get_engine_cube_uid() -> hpp::uuid
{
    return generate_uuid("tests-engine-cube");
}

auto make_project_view(const fs::path& project) -> project_view
{
    project_view view;
    view.project_root = project;
    view.project_guid = project.filename().string();
    view.database = read_database(project);
    view.engine_uids.insert(get_engine_cube_uid());
    view.engine = version::get_current();
    if(!load_registry(get_registry_path(project), view.registry, view.registry_error) && view.registry_error.empty())
    {
        view.registry_error = "The record does not read.";
    }
    return view;
}

/// The trash: a folder of batches beside the projects.
struct test_trash
{
    fs::path root;
    int batches{};
    /// How many files the trash moves before it refuses, as a locked file stops the editor's; -1 never refuses.
    int fails_after{-1};

    auto make_hooks() -> install_hooks
    {
        install_hooks hooks;
        hooks.move_to_trash = [this](const std::vector<fs::path>& files, std::string& batch, std::string& err) -> bool
        {
            batch = std::to_string(++batches);
            fs::error_code ec;
            for(std::size_t index = 0; index < files.size(); ++index)
            {
                if(fails_after >= 0 && int(index) >= fails_after)
                {
                    err = "The trash refuses.";
                    return false;
                }
                const auto folder = root / batch / std::to_string(index);
                fs::create_directories(folder, ec);
                const auto meta = fs::path(files[index].string() + ".meta");
                fs::rename(files[index], folder / files[index].filename(), ec);
                fs::rename(meta, folder / meta.filename(), ec);
                write_text(folder / "origin.txt", files[index].string());
            }
            return true;
        };
        hooks.restore_from_trash = [this](const std::string& batch, std::string&) -> bool
        {
            fs::error_code ec;
            for(fs::directory_iterator it(root / batch, ec), end; !ec && it != end; it.increment(ec))
            {
                const fs::path origin(read_text(it->path() / "origin.txt"));
                fs::rename(it->path() / origin.filename(), origin, ec);
                fs::rename(it->path() / (origin.filename().string() + ".meta"), fs::path(origin.string() + ".meta"), ec);
            }
            return true;
        };
        return hooks;
    }
};

/// The ids of the source project's assets.
struct source_ids
{
    hpp::uuid prefab = generate_uuid("tests-kit-button-prefab");
    hpp::uuid material = generate_uuid("tests-kit-button-material");
    hpp::uuid texture = generate_uuid("tests-shared-wood-texture");
    hpp::uuid script = generate_uuid("tests-scripts-button-script");
    hpp::uuid unrelated = generate_uuid("tests-other-unrelated");
};

auto make_prefab_text(const source_ids& ids, int version) -> std::string
{
    return "{\n \"version\": " + std::to_string(version) + ",\n \"entities\": [\n  {\n   \"material\": {\"uid\": \"" +
           hpp::to_string(ids.material) + "\"},\n   \"scripts\": [\n    {\n     \"type\": \"" + PACKAGES_SCRIPT_TYPE +
           "\",\n     \"@slot\": \"" + hpp::to_string(generate_uuid("tests-slot")) + "\"\n    }\n   ]\n  }\n ]\n}\n";
}

auto make_material_text(const source_ids& ids, const std::string& tint) -> std::string
{
    return "{\n \"material\": {\n  \"tint\": \"" + tint + "\",\n  \"color_map\": {\"uid\": \"" + hpp::to_string(ids.texture) +
           "\"},\n  \"mesh\": {\"uid\": \"" + hpp::to_string(get_engine_cube_uid()) + "\"}\n }\n}\n";
}

/// Bytes with zeros: a binary asset.
auto make_texture_bytes() -> fs::byte_array_t
{
    fs::byte_array_t bytes(256);
    for(std::size_t index = 0; index < bytes.size(); ++index)
    {
        bytes[index] = std::uint8_t(index % 7 == 0 ? 0 : index);
    }
    return bytes;
}

void make_source_project(const fs::path& project, const source_ids& ids)
{
    write_asset(project, "Kit/Button.pfb", make_prefab_text(ids, 1), ids.prefab);
    write_asset(project, "Kit/Button.mat", make_material_text(ids, "red"), ids.material);
    write_binary(project / "data/Shared/wood.png", make_texture_bytes());
    write_text(project / "data/Shared/wood.png.meta", make_meta(".png", ids.texture));
    write_asset(project, "Scripts/ButtonScript.cs", "namespace Kit { public class ButtonScript {} }\n", ids.script);
    write_asset(project, "Other/unrelated.mat", "{\"material\": {}}\n", ids.unrelated);
    write_text(project / "data/Kit/README.md", "# Kit\n\nButtons.\n");
}

auto make_export_source(const fs::path& project) -> export_source
{
    export_source source;
    source.content.database = read_database(project);
    source.content.project_root = project;
    asset_database::meta cube;
    cube.location = PACKAGES_ENGINE_CUBE_KEY;
    cube.meta.uid = get_engine_cube_uid();
    cube.meta.type = ".emesh";
    source.content.engine_database[cube.meta.uid] = cube;
    source.content.engine_root = project / "engine";
    return source;
}

/// Exports the Kit folder at `version`, optionally leaving the script out.
auto export_kit(const fs::path& project, const fs::path& output, const std::string& version, bool include_script = true)
    -> export_plan
{
    auto plan = plan_export(make_export_source(project), "app:/data/Kit");
    auto definition = plan.definition;
    definition.name = PACKAGES_TEST_NAME;
    definition.display_name = "Kit";
    definition.version = version;
    for(auto& entry : plan.entries)
    {
        entry.is_included = include_script || entry.type != ".cs";
    }
    std::string err;
    const bool is_exported = export_package(plan, definition, output, err);
    check(is_exported, "export of version " + version + " (" + err + ")");
    return plan;
}

auto find_entry(const export_plan& plan, const std::string& path) -> const export_entry*
{
    for(const auto& entry : plan.entries)
    {
        if(entry.path == path)
        {
            return &entry;
        }
    }
    return nullptr;
}

/// Sets the action of the package's script in the plan and checks the clashes again, as the review does.
void set_script_action(import_plan& plan, file_action action)
{
    for(auto& planned : plan.files)
    {
        if(plan.manifest.files[planned.index].type == ".cs")
        {
            planned.action = action;
        }
    }
    update_script_clashes(plan);
}

auto find_planned(const import_plan& plan, const std::string& path) -> const planned_file*
{
    for(const auto& planned : plan.files)
    {
        if(plan.manifest.files[planned.index].path == path)
        {
            return &planned;
        }
    }
    return nullptr;
}

auto open_archive(const fs::path& file, package_archive& archive) -> bool
{
    std::string err;
    const bool is_open = archive.open(file, err);
    check(is_open, "open " + file.filename().string() + " (" + err + ")");
    return is_open;
}

auto install(const fs::path& package, const fs::path& project, test_trash& trash) -> install_result
{
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return {};
    }
    const auto view = make_project_view(project);
    const auto plan = plan_import(archive, view);
    return install_package(archive, plan, view, get_temp_folder() / "stage", trash.make_hooks());
}

void test_versions()
{
    check(parse_version("1.2.3").has_value() && parse_version("v1.2.3").has_value(), "plain versions parse");
    check(!parse_version("1.2").has_value() && !parse_version("1.2.x").has_value() && !parse_version("").has_value(),
          "malformed versions do not parse");
    check(*parse_version("1.2.3-preview.1") < *parse_version("1.2.3"), "a pre-release orders before its release");
    check(*parse_version("1.10.0") > *parse_version("1.9.9"), "numbers compare as numbers");
    check(is_in_range("1.4.0", "^1.2.0") && !is_in_range("2.0.0", "^1.2.0"), "caret stays below the next major");
    check(is_in_range("0.3.5", "^0.3.0") && !is_in_range("0.4.0", "^0.3.0"), "caret below 1.0 stays in the minor");
    check(is_in_range("1.2.9", "~1.2.0") && !is_in_range("1.3.0", "~1.2.0"), "tilde stays in the minor");
    check(is_in_range("1.5.0", ">=1.0.0 <2.0.0") && !is_in_range("2.0.0", ">=1.0.0 <2.0.0"), "bounds hold together");
    check(is_in_range("7.0.0", "*") && is_in_range("7.0.0", ""), "any version");
    check(parse_version("1.2.3")->get_next_patch().to_string() == "1.2.4", "the next patch");
    check(check_package_name("com.studio.ui-kit").empty() && !check_package_name("Com.Studio").empty() &&
              !check_package_name("").empty() && !check_package_name("a b").empty(),
          "package names");
}

void test_paths()
{
    check(is_safe_package_path("Kit/Button.pfb"), "a plain path is safe");
    check(!is_safe_package_path("../Kit/Button.pfb") && !is_safe_package_path("Kit/../../x") && !is_safe_package_path("Kit/./x"),
          "climbing paths are refused");
    check(!is_safe_package_path("/Kit/x") && !is_safe_package_path("C:/x") && !is_safe_package_path("Kit\\x") &&
              !is_safe_package_path("Kit//x") && !is_safe_package_path(""),
          "absolute, drive and odd paths are refused");
    check(!is_safe_package_path("Audio/NUL.wav") && !is_safe_package_path("con") && !is_safe_package_path("Kit/Com1.txt") &&
              is_safe_package_path("Kit/Console.cs") && is_safe_package_path("Kit/Null.cs"),
          "Windows device names are refused, longer names are not");
    check(!is_safe_package_path("Kit/Button.pfb.") && !is_safe_package_path("Kit /Button.pfb") && !is_safe_package_path("Kit/x "),
          "names Windows would cut a dot or a space from are refused");
}

void test_export(const fs::path& source_project, const fs::path& folder, const source_ids& ids)
{
    const auto package = folder / "kit-1.0.0.unravelpkg";
    const auto plan = export_kit(source_project, package, "1.0.0");
    const auto* prefab = find_entry(plan, "Kit/Button.pfb");
    const auto* material = find_entry(plan, "Kit/Button.mat");
    const auto* texture = find_entry(plan, "Shared/wood.png");
    const auto* script = find_entry(plan, "Scripts/ButtonScript.cs");
    check(prefab != nullptr && material != nullptr && prefab->reason == export_reason::in_folder, "the folder's files are in");
    check(texture != nullptr && texture->reason == export_reason::referenced && texture->is_outside_root &&
              texture->used_by == "app:/data/Kit/Button.mat",
          "a referenced file outside the folder is in, with what uses it");
    check(script != nullptr && script->reason == export_reason::script, "the script of a used script type is in");
    check(find_entry(plan, "Other/unrelated.mat") == nullptr, "an unrelated file stays out");
    check(plan.entries.size() == 4, "four files are planned");
    check(plan.engine_assets.size() == 1 && plan.engine_assets.front().key == PACKAGES_ENGINE_CUBE_KEY,
          "the engine asset is listed");
    check(plan.dependencies.empty(), "a package whose scripts are all the project's own needs no other");
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    const auto& manifest = archive.get_manifest();
    check(manifest.files.size() == 4 && manifest.name == PACKAGES_TEST_NAME && manifest.root == "Kit", "the manifest");
    check(!manifest.exported_with.empty(), "the manifest records the engine");
    check(manifest.find_file("Kit/Button.pfb") != nullptr && manifest.find_file("Kit/Button.pfb")->document_version == 1,
          "a prefab records its layout");
    check(manifest.has_scripts(), "the manifest tells that the package has scripts");
    check(archive.read_document(PACKAGE_README_NAME).find("Buttons.") != std::string::npos, "the README travels");
    fs::byte_array_t bytes;
    std::string err;
    check(archive.read_file(*manifest.find_file("Shared/wood.png"), bytes, err) && bytes == make_texture_bytes(),
          "a binary file reads back");
    const auto again = folder / "kit-1.0.0-again.unravelpkg";
    export_kit(source_project, again, "1.0.0");
    check(read_text(package) == read_text(again), "the same content exports to the same bytes");
}

/// Records a package the project installed, of one script.
void install_script_package(const fs::path& project, const std::string& name, const std::string& version, const hpp::uuid& script)
{
    installed_package package;
    package.name = name;
    package.version = version;
    installed_file file;
    file.uid = script;
    file.source_uid = script;
    file.path = "Installed.cs";
    package.files.push_back(file);
    package_registry registry;
    std::string err;
    load_registry(get_registry_path(project), registry, err);
    registry.put(package);
    save_registry(get_registry_path(project), registry, err);
}

auto describe_errors(const script_resolution& resolution) -> std::string
{
    std::string text;
    for(const auto& error : resolution.errors)
    {
        text += "\n" + error.msg;
    }
    return text;
}

void test_script_lookup(const fs::path& folder)
{
    const auto project = folder / "lookup";
    write_asset(project,
                "Kit/Game (1).cs",
                "using Shared.Tools;\nusing Base;\nnamespace Kit\n{\n    [Marked]\n    public class Game\n    {\n"
                "        Direction way; Pool<int> pool; Shared.Math.Curve curve;\n    }\n}\n",
                generate_uuid("tests-lookup-game"));
    write_asset(project, "Scripts/Board.cs", "namespace Kit { public enum Direction { Up, Down } }\n", generate_uuid("tests-lookup-board"));
    write_asset(project,
                "Scripts/Marked.cs",
                "namespace Kit { public class MarkedAttribute : System.Attribute { } }\n",
                generate_uuid("tests-lookup-marked"));
    write_asset(project, "Scripts/Pool.cs", "namespace Shared.Tools { public class Pool<T> { } }\n", generate_uuid("tests-lookup-pool"));
    write_asset(project, "Scripts/Curve.cs", "namespace Shared.Math { public class Curve { } }\n", generate_uuid("tests-lookup-curve"));
    write_asset(project,
                "Scripts/Other.cs",
                "namespace Other { public class Direction { } }\nnamespace Shared.Tools { public class Unused { } }\n",
                generate_uuid("tests-lookup-other"));
    const auto base_uid = generate_uuid("tests-lookup-base");
    write_asset(project, "Base/Counter.cs", "namespace Base { public class Counter { } }\n", base_uid);
    install_script_package(project, "com.tests.base", "1.4.0", base_uid);
    auto plan = plan_export(make_export_source(project), "app:/data/Kit");
    check(plan.entries.size() == 1 && plan.dependencies.empty(), "nothing in the documents leads to the other scripts");
    const auto resolution = resolve_scripts(plan);
    std::vector<std::string> added;
    for(const auto& entry : resolution.added_entries)
    {
        added.push_back(entry.path);
    }
    check(resolution.builds && added == std::vector<std::string>{"Scripts/Board.cs", "Scripts/Curve.cs", "Scripts/Marked.cs", "Scripts/Pool.cs"},
          "the scripts declaring the missing types are added, and no other" + describe_errors(resolution));
    check(resolution.dependencies.size() == 1 && resolution.dependencies.front().name == "com.tests.base" &&
              resolution.dependencies.front().range == "^1.4.0",
          "a using line of another package's namespace makes that package one this one needs");
    // The user leaves one of them out.
    plan.entries.insert(plan.entries.end(), resolution.added_entries.begin(), resolution.added_entries.end());
    for(auto& entry : plan.entries)
    {
        entry.is_included = entry.path != "Scripts/Board.cs";
    }
    const auto without = resolve_scripts(plan);
    check(!without.builds && without.failed_package.empty() && without.added_entries.empty() && without.errors.size() == 1,
          "a script the user left out stays out, and the check says what misses it" + describe_errors(without));
    check(!without.errors.empty() && format_compiler_message(without.errors.front()) ==
                                         "Game (1).cs line 8: The type or namespace name 'Direction' could not be found (are you missing a "
                                         "using directive or an assembly reference?)",
          "a compiler message reads short");
}

void test_first_import(const fs::path& package, const fs::path& target, test_trash& trash, const source_ids& ids)
{
    const auto result = install(package, target, trash);
    check(result.is_done && result.written_keys.size() == 4, "a first import writes every file (" + result.error + ")");
    check(is_on_disk(target / "data/Kit/Button.pfb.meta") && is_on_disk(target / "data/Shared/wood.png"), "files land with their .meta");
    const auto database = read_database(target);
    check(database.count(ids.prefab) != 0 && database.count(ids.texture) != 0, "files keep their ids");
    package_registry registry;
    std::string err;
    check(load_registry(get_registry_path(target), registry, err) && registry.find(PACKAGES_TEST_NAME) != nullptr &&
              registry.find(PACKAGES_TEST_NAME)->files.size() == 4,
          "the registry records the package");
    package_archive archive;
    if(open_archive(package, archive))
    {
        const auto plan = plan_import(archive, make_project_view(target));
        check(plan.count(file_status::unchanged) == 4 && !plan.has_changes() && !plan.can_apply(),
              "importing it again changes nothing");
    }
}

void test_update(const fs::path& source_project, const fs::path& folder, const fs::path& target, test_trash& trash, const source_ids& ids)
{
    write_text(source_project / "data/Kit/Button.mat", make_material_text(ids, "blue"));
    write_text(source_project / "data/Kit/Button.mat.meta", make_meta(".mat", ids.material));
    const auto package = folder / "kit-1.1.0.unravelpkg";
    export_kit(source_project, package, "1.1.0", false);
    const std::string edited_prefab = make_prefab_text(ids, 1) + "\n";
    write_text(target / "data/Kit/Button.pfb", edited_prefab);
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    const auto view = make_project_view(target);
    const auto plan = plan_import(archive, view);
    const auto* material = find_planned(plan, "Kit/Button.mat");
    const auto* prefab = find_planned(plan, "Kit/Button.pfb");
    check(plan.is_update(), "an installed package is an update");
    check(material != nullptr && material->status == file_status::updated && material->action == file_action::write,
          "an unchanged file is updated");
    check(prefab != nullptr && prefab->status == file_status::edited && prefab->action == file_action::keep_mine,
          "an edited file is kept by default");
    check(plan.removals.size() == 1 && plan.removals.front().is_removed && plan.removals.front().uid == ids.script,
          "the dropped script is planned for the trash");
    const auto result = install_package(archive, plan, view, get_temp_folder() / "stage", trash.make_hooks());
    check(result.is_done, "the update applies (" + result.error + ")");
    check(read_text(target / "data/Kit/Button.mat").find("blue") != std::string::npos, "the updated file has the new content");
    check(read_text(target / "data/Kit/Button.pfb") == edited_prefab, "the edited file is kept");
    check(!is_on_disk(target / "data/Scripts/ButtonScript.cs") && result.trash_batch.size() > 0, "the dropped script went to the trash");
    package_registry registry;
    std::string err;
    load_registry(get_registry_path(target), registry, err);
    const auto* record = registry.find(PACKAGES_TEST_NAME);
    check(record != nullptr && record->version == "1.1.0" && record->files.size() == 3, "the registry holds the new version");
}

void test_clashes(const fs::path& package, const fs::path& folder, test_trash& trash, const source_ids& ids)
{
    // Another file of the project holds the material's id.
    const auto id_project = folder / "id-clash";
    write_asset(id_project, "Mine/Other.mat", "{\"material\": {\"mine\": true}}\n", ids.material);
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    const auto view = make_project_view(id_project);
    const auto plan = plan_import(archive, view);
    const auto* material = find_planned(plan, "Kit/Button.mat");
    check(material != nullptr && material->status == file_status::uid_clash && material->action == file_action::write_copy,
          "an id in use is added as a copy by default");
    const auto result = install_package(archive, plan, view, get_temp_folder() / "stage", trash.make_hooks());
    check(result.is_done, "the import with a copy applies (" + result.error + ")");
    const auto copy_uid = make_copy_uid(view.project_guid, PACKAGES_TEST_NAME, ids.material);
    const auto prefab_text = read_text(id_project / "data/Kit/Button.pfb");
    check(prefab_text.find(hpp::to_string(copy_uid)) != std::string::npos &&
              prefab_text.find(hpp::to_string(ids.material)) == std::string::npos,
          "the package's prefab points at the copy");
    check(read_text(id_project / "data/Kit/Button.mat.meta").find(hpp::to_string(copy_uid)) != std::string::npos,
          "the copy's .meta has the copy's id");
    check(read_text(id_project / "data/Mine/Other.mat").find("mine") != std::string::npos, "the project's file is untouched");
    // The record is gone and the package comes again: the made copy id is taken by the first copy.
    fs::error_code ec;
    fs::remove(get_registry_path(id_project), ec);
    const auto again_view = make_project_view(id_project);
    const auto again =
        install_package(archive, plan_import(archive, again_view), again_view, get_temp_folder() / "stage", trash.make_hooks());
    package_registry again_registry;
    std::string err;
    load_registry(get_registry_path(id_project), again_registry, err);
    const auto* again_record = again_registry.find(PACKAGES_TEST_NAME);
    const installed_file* again_material = nullptr;
    for(std::size_t index = 0; again_record != nullptr && index < again_record->files.size(); ++index)
    {
        if(again_record->files[index].source_uid == ids.material)
        {
            again_material = &again_record->files[index];
        }
    }
    check(again.is_done && again_material != nullptr && again_material->uid != copy_uid &&
              read_text(id_project / "data/Kit/Button (1).mat.meta").find(hpp::to_string(again_material->uid)) != std::string::npos,
          "a second copy gets an id of its own, and the record names the id it was written with (" + again.error + ")");
    // Another file of the project is where the prefab goes.
    const auto name_project = folder / "name-clash";
    write_asset(name_project, "Kit/Button.pfb", "{\"version\": 1, \"entities\": []}\n", generate_uuid("tests-someone-elses-prefab"));
    const auto name_plan = plan_import(archive, make_project_view(name_project));
    const auto* prefab = find_planned(name_plan, "Kit/Button.pfb");
    check(prefab != nullptr && prefab->status == file_status::path_clash && prefab->copy_key == "app:/data/Kit/Button (1).pfb",
          "a taken name gets a free one");
    // A script type the project defines in another file.
    const auto script_project = folder / "script-clash";
    write_asset(script_project, "Mine/MyButton.cs", "namespace Kit { public class ButtonScript {} }\n", generate_uuid("tests-my-script"));
    const auto script_view = make_project_view(script_project);
    auto script_plan = plan_import(archive, script_view);
    check(!script_plan.clashes.empty() && !script_plan.can_apply(), "a script type defined twice is refused");
    set_script_action(script_plan, file_action::skip);
    check(script_plan.clashes.empty() && script_plan.can_apply(), "skipping the package's script clears the clash");
}

void test_script_clash_actions(const fs::path& package, const fs::path& folder, test_trash& trash, const source_ids& ids)
{
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    // The installed script, edited since.
    const auto edited_project = folder / "script-edited";
    install(package, edited_project, trash);
    write_text(edited_project / "data/Scripts/ButtonScript.cs", "namespace Kit { public class ButtonScript { int mine; } }\n");
    const auto edited_view = make_project_view(edited_project);
    auto edited_plan = plan_import(archive, edited_view);
    check(edited_plan.clashes.empty(), "keeping an edited script defines its type once");
    set_script_action(edited_plan, file_action::write_copy);
    check(!edited_plan.clashes.empty() && !edited_plan.can_apply(), "adding the edited script's copy defines its type twice");
    set_script_action(edited_plan, file_action::replace);
    check(edited_plan.clashes.empty(), "replacing the edited script defines its type once");
    // A project script with the package script's id and type, somewhere else.
    const auto id_project = folder / "script-id";
    write_asset(id_project, "Mine/MyButton.cs", "namespace Kit { public class ButtonScript { int other; } }\n", ids.script);
    const auto id_view = make_project_view(id_project);
    auto id_plan = plan_import(archive, id_view);
    check(!id_plan.clashes.empty(), "the copy of a script whose id is in use defines its type a second time");
    set_script_action(id_plan, file_action::replace);
    check(id_plan.clashes.empty() && id_plan.can_apply(), "replacing the script whose id is in use clears the clash");
}

/// The clashes of importing the kit into a project that holds one script.
auto count_script_clashes(const package_archive& archive, const fs::path& project, const std::string& path, const std::string& source)
    -> std::size_t
{
    fs::error_code ec;
    fs::remove_all(project, ec);
    write_asset(project, path, source, generate_uuid("tests-clash-script"));
    return plan_import(archive, make_project_view(project)).clashes.size();
}

void test_type_clashes(const fs::path& folder)
{
    const auto source_project = folder / "types-source";
    write_asset(source_project,
                "Kit/Types.cs",
                "namespace Kit { public enum Side { Left } public partial class Settings { } public class Pool<T> { } }\n",
                generate_uuid("tests-types-script"));
    const auto package = folder / "types.unravelpkg";
    export_kit(source_project, package, "1.0.0");
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    const auto project = folder / "types-target";
    check(count_script_clashes(archive, project, "Mine/A.cs", "namespace Kit { enum Side { Right } }\n") == 1,
          "a type that is no script component clashes");
    check(count_script_clashes(archive, project, "Mine/A.cs", "enum Side { Right }\nnamespace Kit { class Pool { } }\n") == 0,
          "a type of another namespace, or with other type parameters, does not clash");
    check(count_script_clashes(archive, project, "Mine/A.cs", "namespace Kit { partial class Settings { } }\n") == 0,
          "a partial type completes the package's");
    check(count_script_clashes(archive, project, "Mine/A.cs", "namespace Kit { class Settings { } }\n") == 1,
          "a type that is not partial clashes with a partial one");
    check(count_script_clashes(archive, project, "Mine/Editor/A.cs", "namespace Kit { enum Side { Right } }\n") == 0,
          "an editor script's type does not clash with a game script's");
}

/// A project with the package "com.tests.base" installed and "com.tests.source" as a source folder, whose scripts the
/// folder Kit uses.
void make_dependent_project(const fs::path& project, const std::vector<package_dependency>& source_dependencies)
{
    const auto base_uid = generate_uuid("tests-base-script");
    write_asset(project, "Moved/Base.cs", "namespace Base { public class Counter { public int value; } }\n", base_uid);
    write_asset(project, "Source/Code/Tool.cs", "namespace Source { public class Tool { public Base.Counter counter; } }\n", generate_uuid("tests-source-script"));
    write_asset(project, "Kit/Game.cs", "namespace Kit { public class Game { public Source.Tool tool; } }\n", generate_uuid("tests-kit-game"));
    write_asset(project,
                "Kit/Editor/Window.cs",
                "using Unravel.EditorTools;\nnamespace Kit { public class Window : EditorWindow { Game game; } }\n",
                generate_uuid("tests-kit-window"));
    std::string err;
    package_manifest source;
    source.name = "com.tests.source";
    source.version = "2.1.0";
    source.dependencies = source_dependencies;
    save_manifest(get_definition_path(project, "Source"), source, err);
    install_script_package(project, "com.tests.base", "1.4.0", base_uid);
}

/// Builds the C# API library `name` from the scripts under `scripts`, against the libraries it uses.
void build_script_api(const std::string& name, const fs::path& scripts)
{
    const auto library = fs::resolve_protocol(script_system::get_lib_compiled_key(name));
    fs::error_code ec;
    fs::create_directories(library.parent_path(), ec);
    asset_compiler::script_build build;
    for(fs::recursive_directory_iterator it(scripts, ec), end; !ec && it != end; it.increment(ec))
    {
        if(it->path().extension() == ".cs")
        {
            build.files.push_back(it->path());
        }
    }
    for(const auto& reference : script_system::get_library_references(name))
    {
        build.references.push_back(fs::resolve_protocol(script_system::get_lib_compiled_key(reference)));
    }
    build.output = library;
    const auto result = asset_compiler::build_script_files(build);
    check(result.succeeded,
          "the C# API of the " + name + " library builds (" + (result.errors.empty() ? std::string{} : result.errors.front().msg) + ")");
}

/// Builds the engine's and the editor's C# API, which the scripts of packages are checked against, into folders of the
/// suite's: the runtime folder holds the engine's only once an editor ran from it.
void build_script_apis(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder / "engine", ec);
    fs::create_directories(folder / "editor", ec);
    fs::add_path_protocol("engine", folder / "engine");
    fs::add_path_protocol("editor", folder / "editor");
    build_script_api("engine", fs::path(ENGINE_DATA_DIR) / "data/scripts");
    build_script_api(asset_compiler::EDITOR_SCRIPT_LIBRARY, fs::path(EDITOR_DATA_DIR) / "data/scripts");
}

void test_dependencies(const fs::path& folder)
{
    const auto project = folder / "dependent";
    make_dependent_project(project, {{"com.tests.base", "^1.4.0"}});
    auto plan = plan_export(make_export_source(project), "app:/data/Kit");
    const auto resolution = resolve_scripts(plan);
    check(resolution.builds, "game and editor scripts build with the packages they need" + describe_errors(resolution));
    check(resolution.added_entries.empty() && plan.entries.size() == 2, "another package's scripts stay out");
    check(resolution.dependencies.size() == 1 && resolution.dependencies.front().name == "com.tests.source",
          "the package whose scripts it uses is one it needs, with the ones that one needs");
    plan.dependencies = resolution.dependencies;
    auto definition = plan.definition;
    definition.name = PACKAGES_TEST_NAME;
    definition.version = "1.0.0";
    definition.dependencies = {{"com.tests.source", ">=2.0.0"}, {"com.tests.assets", "*"}};
    const auto package = folder / "dependent.unravelpkg";
    std::string err;
    package_manifest written;
    check(export_package(plan, definition, package, err, &written), "the dependent package exports (" + err + ")");
    check(written.dependencies.size() == 2 && written.dependencies[0].range == ">=2.0.0" && written.dependencies[1].range == "*",
          "a declared range stays while it takes the version used");
    definition.dependencies = {{"com.tests.source", "^1.0.0"}};
    check(export_package(plan, definition, package, err, &written) && written.dependencies.size() == 1 &&
              written.dependencies[0].range == "^2.1.0",
          "a declared range that does not take it is replaced");
    test_trash trash;
    trash.root = folder / "dependent-trash";
    const auto target = folder / "dependent-target";
    const auto result = install(package, target, trash);
    check(result.is_done && result.record.dependencies.size() == 1, "the record lists what the package needs (" + result.error + ")");
}

void test_failing_dependency(const fs::path& folder)
{
    const auto project = folder / "failing-dependency";
    make_dependent_project(project, {});
    const auto resolution = resolve_scripts(plan_export(make_export_source(project), "app:/data/Kit"));
    check(!resolution.builds && resolution.failed_package == "com.tests.source" && !resolution.errors.empty(),
          "a needed package that does not list what it needs is named as the one that does not build" + describe_errors(resolution));
    const auto removal = plan_removal(make_project_view(project), "com.tests.base");
    check(removal.dependents.empty() && removal.source_root.empty(), "a package nothing lists as needed has no dependents");
}

/// Packages whose names differ in the ending "-editor", and one whose scripts are used without naming a type.
void test_dependency_builds(const fs::path& folder)
{
    const auto project = folder / "dependency-builds";
    write_asset(project,
                "Ui/Editor/Drawer.cs",
                "using Unravel.EditorTools;\nnamespace Ui { public class Drawer : EditorWindow { } }\n",
                generate_uuid("tests-ui-drawer"));
    write_asset(project, "UiEditor/Tool.cs", "namespace UiEditor { public class Tool { } }\n", generate_uuid("tests-ui-editor-tool"));
    write_asset(project,
                "Kit/Editor/Window.cs",
                "namespace Kit { public class Window { Ui.Drawer drawer; UiEditor.Tool tool; } }\n",
                generate_uuid("tests-builds-window"));
    std::string err;
    package_manifest ui;
    ui.name = "com.tests.ui";
    ui.version = "1.0.0";
    save_manifest(get_definition_path(project, "Ui"), ui, err);
    package_manifest ui_editor = ui;
    ui_editor.name = "com.tests.ui-editor";
    save_manifest(get_definition_path(project, "UiEditor"), ui_editor, err);
    const auto both = resolve_scripts(plan_export(make_export_source(project), "app:/data/Kit"));
    check(both.builds && both.dependencies.size() == 2, "the libraries of two packages of like names stay apart" + describe_errors(both));
    // The game finds the extension method through the namespace of its own scripts.
    write_asset(project,
                "UiEditor/Texts.cs",
                "namespace Game { public static class Texts { public static int Count(this string text) { return text.Length; } } }\n",
                generate_uuid("tests-ui-editor-texts"));
    write_asset(project,
                "Game/Score.cs",
                "namespace Game { public class Score { int Get() { return \"abc\".Count(); } } }\n",
                generate_uuid("tests-builds-score"));
    const auto undeclared = resolve_scripts(plan_export(make_export_source(project), "app:/data/Game"));
    check(!undeclared.builds && undeclared.failed_package.empty(), "an extension method names no type to look up");
    package_manifest game = ui;
    game.name = "com.tests.game";
    game.dependencies = {{"com.tests.ui-editor", "^1.0.0"}, {"com.tests.absent", "*"}};
    save_manifest(get_definition_path(project, "Game"), game, err);
    const auto declared = resolve_scripts(plan_export(make_export_source(project), "app:/data/Game"));
    check(declared.builds && declared.dependencies.size() == 1, "a package the package.json lists is built with" + describe_errors(declared));
    installed_package installed;
    installed.name = game.name;
    installed.root = "Old/Game";
    package_registry registry;
    registry.put(installed);
    save_registry(get_registry_path(project), registry, err);
    check(plan_removal(make_project_view(project), game.name).source_root == "Game",
          "the source folder is where its package.json is, not where the package was imported");
}

/// Writes the package.json of the package whose source folder is `folder` of the project.
void write_definition(const fs::path& project,
                      const std::string& folder,
                      const std::string& name,
                      const std::vector<package_dependency>& dependencies,
                      bool own_script_library)
{
    package_manifest definition;
    definition.name = name;
    definition.version = "1.0.0";
    definition.dependencies = dependencies;
    definition.own_script_library = own_script_library;
    std::string err;
    check(save_manifest(get_definition_path(project, folder), definition, err), "the package.json of " + name + " saves (" + err + ")");
}

/// A project whose package "com.tests.tools" needs "com.tests.math", and whose own scripts use both.
void make_library_project(const fs::path& project, bool own_script_library)
{
    write_asset(project, "Math/Curve.cs", "namespace Math { public class Curve { public int value; } }\n", generate_uuid("tests-library-math"));
    write_asset(project,
                "Tools/Ruler.cs",
                "namespace Tools { public class Ruler { public Math.Curve curve; } }\n",
                generate_uuid("tests-library-tools"));
    write_asset(project,
                "Game/Level.cs",
                "namespace Game { public class Level { public Tools.Ruler ruler; public Math.Curve curve; } }\n",
                generate_uuid("tests-library-game"));
    write_definition(project, "Math", "com.tests.math", {}, false);
    write_definition(project, "Tools", "com.tests.tools", {{"com.tests.math", "*"}}, own_script_library);
}

auto check_switch(const fs::path& project, const std::string& name, bool is_own) -> own_library_check
{
    const auto view = make_project_view(project);
    auto result = check_own_library(view.project_root, view.registry, view.database, name, is_own);
    if(!result.errors.empty())
    {
        result.reason += "\n" + result.errors.front().msg;
    }
    return result;
}

void test_own_library_owners(const fs::path& folder)
{
    const auto project = folder / "library-owners";
    make_library_project(project, true);
    const auto view = make_project_view(project);
    project_packages packages(project, view.registry, view.database);
    const auto own = packages.list_with_own_library();
    check(own.size() == 2 && own.front()->name == "com.tests.math" && own.back()->name == "com.tests.tools",
          "a package a library of its own needs has one too, and comes first");
    const auto* dependent = packages.find_own_library_dependent("com.tests.math");
    check(dependent != nullptr && dependent->name == "com.tests.tools" && !packages.find("com.tests.math")->own_script_library,
          "it has one because of the package that needs it");
    check(packages.find_own_library_dependent("com.tests.tools") == nullptr, "a package nothing needs has one by its own choice");
    packages.set_own_library("com.tests.tools", false);
    check(packages.list_with_own_library().empty(), "turned off, neither has one");
    // Two packages that need each other.
    write_definition(project, "Math", "com.tests.math", {{"com.tests.tools", "*"}}, false);
    write_definition(project, "Tools", "com.tests.tools", {{"com.tests.math", "*"}}, true);
    const project_packages loop(project, view.registry, view.database);
    check(loop.has_own_library("com.tests.math") && loop.find_own_library_dependent("com.tests.tools") == nullptr &&
              loop.find_own_library_dependent("com.tests.math") != nullptr,
          "a package that has a library only because this one does is no reason for this one's");
}

void test_library_file_moves(const fs::path& folder)
{
    const auto from = folder / "library-build/temp-app-script.dll";
    const auto to = folder / "library-installed/app-script.dll";
    const auto add_build = [&](const std::string& content)
    {
        write_text(from, content);
        write_text(script_system::get_library_part_file(from, "com.tests.a"), content);
        write_text(script_system::get_library_part_file(from, "com.tests.b"), content);
    };
    add_build("first");
    write_text(script_system::get_library_part_file(to, "com.tests.old"), "old");
    check(script_system::copy_compiled_lib(from, to) && script_system::find_library_parts(to).size() == 2 && !is_on_disk(from),
          "a library moves with its parts, and a part it no longer has goes");
    // A folder in the place of the last part.
    const auto blocked = script_system::get_library_part_file(to, "com.tests.b");
    fs::error_code ec;
    fs::remove(blocked, ec);
    write_text(blocked / "file.txt", "in the way");
    add_build("second");
    check(!script_system::copy_compiled_lib(from, to), "a part that cannot be copied fails the move");
    check(read_text(to) == "first" && read_text(script_system::get_library_part_file(to, "com.tests.a")) == "first" && is_on_disk(from),
          "the library then stays as it was, and the build too");
}

void test_own_library_switch(const fs::path& folder)
{
    const auto project = folder / "library-switch";
    make_library_project(project, false);
    const auto on = check_switch(project, "com.tests.tools", true);
    check(on.is_possible(), "scripts that use only the packages they need build on their own (" + on.reason + ")");
    make_library_project(project, true);
    const auto off = check_switch(project, "com.tests.tools", false);
    check(off.is_possible(), "it can be turned off again (" + off.reason + ")");
    const auto needed = check_switch(project, "com.tests.math", false);
    check(!needed.is_possible() && needed.errors.empty() && needed.reason.find("com.tests.tools") != std::string::npos,
          "a package an own library needs cannot go back alone, and the reason names what needs it");
    // The package uses a script of the project.
    write_asset(project,
                "Math/Level.cs",
                "namespace Math { public class Editor { public Game.Level level; } }\n",
                generate_uuid("tests-library-math-level"));
    make_library_project(project, false);
    const auto uses_project = check_switch(project, "com.tests.math", true);
    check(!uses_project.is_possible() && !uses_project.errors.empty() && uses_project.reason.find("com.tests.math") != std::string::npos,
          "scripts that use the project's do not build on their own, and the package is named (" + uses_project.reason + ")");
    // A partial type of the package that a project script completes.
    write_asset(project, "Math/Level.cs", "namespace Math { public partial class Sheet { } }\n", generate_uuid("tests-library-math-level"));
    write_asset(project, "Game/Sheet.cs", "namespace Math { public partial class Sheet { } }\n", generate_uuid("tests-library-sheet"));
    const auto split = check_switch(project, "com.tests.math", true);
    check(!split.is_possible() && split.errors.empty() && split.reason.find("Math.Sheet") != std::string::npos,
          "a partial type cannot span two libraries, and the reason names it (" + split.reason + ")");
}

/// Exports a package of one script, and gives its archive.
auto export_library_package(const fs::path& folder,
                            const std::string& name,
                            const std::string& version,
                            const std::string& source,
                            bool own_script_library,
                            const std::vector<package_dependency>& dependencies = {}) -> fs::path
{
    const auto project = folder / ("library-source-" + name);
    write_asset(project, "Lib/Part.cs", source, generate_uuid("tests-library-part"));
    auto plan = plan_export(make_export_source(project), "app:/data/Lib");
    auto definition = plan.definition;
    definition.name = PACKAGES_TEST_NAME;
    definition.version = version;
    definition.own_script_library = own_script_library;
    definition.dependencies = dependencies;
    const auto package = folder / ("library-" + name + ".unravelpkg");
    std::string err;
    check(export_package(plan, definition, package, err), "the package exports (" + err + ")");
    return package;
}

void test_own_library_import(const fs::path& folder)
{
    const auto first = export_library_package(folder, "first", "1.0.0", "namespace Lib { public enum Side { Left } }\n", true);
    const auto next = export_library_package(folder, "next", "1.1.0", "namespace Lib { public enum Side { Left, Right } }\n", true);
    package_archive archive;
    package_archive update;
    if(!open_archive(first, archive) || !open_archive(next, update))
    {
        return;
    }
    check(archive.get_manifest().own_script_library, "the package carries its author's choice");
    const auto needing =
        export_library_package(folder, "needing", "1.0.0", "namespace Lib { public class Kit { } }\n", true, {{"com.tests.tools", "*"}});
    package_archive needing_archive;
    if(open_archive(needing, needing_archive))
    {
        const auto needed_project = folder / "library-needed";
        make_library_project(needed_project, false);
        const auto needing_plan = plan_import(needing_archive, make_project_view(needed_project));
        check(needing_plan.moved_packages == std::vector<std::string>{"com.tests.math", "com.tests.tools"},
              "the packages that get libraries of their own with it are named");
        make_library_project(needed_project, true);
        check(plan_import(needing_archive, make_project_view(needed_project)).moved_packages.empty(), "those that have one are not");
    }
    const auto project = folder / "library-target";
    write_asset(project, "Mine/Side.cs", "namespace Lib { public enum Side { Up } }\n", generate_uuid("tests-library-mine"));
    auto view = make_project_view(project);
    auto plan = plan_import(archive, view);
    check(plan.own_script_library && plan.clashes.empty(), "a type of the package's own library may have the name of a project's");
    plan.own_script_library = false;
    update_script_clashes(plan);
    check(plan.clashes.size() == 1, "built with the project's scripts, the two types clash");
    auto again = plan_import(archive, view);
    carry_actions(plan, again);
    check(!again.own_script_library, "the choice carries over to a plan made again");
    fs::error_code ec;
    fs::remove_all(project / "data/Mine", ec);
    view = make_project_view(project);
    again = plan_import(archive, view);
    again.own_script_library = false;
    update_script_clashes(again);
    test_trash trash;
    trash.root = folder / "library-trash";
    const auto installed = install_package(archive, again, view, project / "stage", trash.make_hooks());
    check(installed.is_done && !installed.record.own_script_library, "the record keeps the importer's choice (" + installed.error + ")");
    view = make_project_view(project);
    check(!plan_import(update, view).own_script_library, "an update keeps it, whatever the new version says");
    // Script components are found by name in every library.
    const std::string component = "public class Mover : Unravel.Core.ScriptComponent { }\n";
    const auto components = export_library_package(folder, "component", "1.0.0", component, true);
    package_archive component_archive;
    const auto component_project = folder / "library-component-target";
    write_asset(component_project, "Mine/Mover.cs", component, generate_uuid("tests-library-mover"));
    if(open_archive(components, component_archive))
    {
        auto component_view = make_project_view(component_project);
        component_view.project_components.insert("Mover");
        check(plan_import(component_archive, component_view).clashes.size() == 1,
              "a script component clashes with one of another library");
    }
}

auto count_library_parts() -> std::size_t
{
    return script_system::find_library_parts(fs::resolve_protocol(script_system::get_lib_compiled_key("app"))).size();
}

/// Loads the project's library with its parts and follows the types across them.
void check_library_loads(const fs::path& library)
{
    dotnet::domain domain("Unravel.Tests.Packages");
    dotnet::domain::set_current_domain(&domain);
    {
        const auto assemblies = script_system::load_library(domain, library);
        check(assemblies.size() == 3, "the library loads with its parts");
        if(assemblies.size() == 3)
        {
            const auto curve = assemblies[1].get_type("Math.Curve");
            const auto ruler = assemblies[2].get_type("Tools.Ruler");
            const auto level = assemblies[0].get_type("Game.Level");
            check(level.get_field("ruler").get_type() == ruler && level.get_field("curve").get_type() == curve &&
                      ruler.get_field("curve").get_type() == curve,
                  "a type of a part is the same one in every library that uses it");
        }
    }
    dotnet::domain::set_current_domain(nullptr);
}

/// The header of an ELF library for the processor `machine`: what tells its kind.
auto make_elf_text(char machine) -> std::string
{
    std::string text(64, '\0');
    text.replace(0, 5, std::string("\x7f") + "ELF\x02");
    text[18] = machine;
    return text;
}

/// The headers of a 64-bit Windows library without a CLI header.
auto make_pe_text() -> std::string
{
    constexpr std::size_t START = 0x40;
    std::string text(512, '\0');
    text.replace(0, 2, "MZ");
    text[0x3c] = char(START);
    text.replace(START, 2, "PE");
    text[START + 4] = char(0x64);
    text[START + 5] = char(0x86);
    text[START + 24] = char(0x0b);
    text[START + 25] = char(0x02);
    text[START + 24 + 108] = char(16);
    return text;
}

constexpr char LIBRARIES_MACHINE_X64 = char(62);
constexpr char LIBRARIES_MACHINE_ARM64 = char(183);

/// Builds the .NET library `path` of the project's data folder from `source`, against the libraries `references` there.
void write_dotnet_library(const fs::path& project,
                          const std::string& path,
                          const std::string& source,
                          const std::vector<std::string>& references = {})
{
    const auto source_file = project / "library-sources" / (fs::path(path).stem().string() + ".cs");
    write_text(source_file, source);
    asset_compiler::script_build build;
    build.files = {source_file};
    build.output = project / "data" / path;
    for(const auto& reference : references)
    {
        build.references.push_back(project / "data" / reference);
    }
    fs::error_code ec;
    fs::create_directories(build.output.parent_path(), ec);
    const auto result = asset_compiler::build_script_files(build);
    check(result.succeeded, path + " builds (" + (result.errors.empty() ? std::string{} : result.errors.front().msg) + ")");
    write_text(fs::path(build.output.string() + ".meta"), make_meta(".dll", generate_uuid("tests-library-" + path)));
}

/// Loads the project's library and follows a type of a .NET library its scripts use.
void check_plugin_loads(const fs::path& library)
{
    dotnet::domain domain("Unravel.Tests.Plugins");
    dotnet::domain::set_current_domain(&domain);
    {
        const auto assemblies = script_system::load_library(domain, library);
        const auto value = assemblies.front().get_type("Math.Curve").get_field("value");
        check(value.get_type().get_fullname() == "Shared.Maths.Number", "the library's scripts find the .NET library they use");
    }
    dotnet::domain::set_current_domain(nullptr);
}

/// Builds the project library of the scripts in the suite's app: folder.
void test_own_library_build(rtti::context& ctx)
{
    // The build rewrites the libraries in the runtime.
    if(!dotnet::init(script_system::find_dotnet_paths(ctx), {}))
    {
        check(false, "the .NET runtime starts");
        return;
    }
    auto& am = ctx.get_cached<asset_manager>();
    const auto project = fs::resolve_protocol("app:/");
    make_library_project(project, true);
    std::vector<std::string> keys;
    for(const char* path : {"Math/Curve.cs", "Tools/Ruler.cs", "Game/Level.cs"})
    {
        keys.push_back(get_data_key(path));
        am.get_asset_from_instance<script>(keys.back(), std::make_shared<script>());
    }
    const auto library = fs::resolve_protocol(script_system::get_lib_compiled_key("app"));
    const auto build = [&]()
    {
        const bool is_built = build_script_library(am, "app", library, script_library::compilation_flags::debug);
        const auto errors = asset_compiler::get_last_script_compilation("app").errors;
        check(is_built, "the project's library builds (" + (errors.empty() ? std::string{} : errors.front().msg) + ")");
    };
    build();
    check(is_on_disk(library) && count_library_parts() == 2 &&
              is_on_disk(script_system::get_library_part_file(library, "com.tests.math")),
          "each package with its own library builds into a part beside the project's");
    check_library_loads(library);
    fs::error_code ec;
    const auto part = script_system::get_library_part_file(library, "com.tests.tools");
    const auto built_at = fs::last_write_time(part, ec);
    build();
    check(count_library_parts() == 2 && fs::last_write_time(part, ec) == built_at,
          "a build that finds its parts unchanged installs them again without compiling them");
    write_definition(project, "Tools", "com.tests.tools", {{"com.tests.math", "*"}}, false);
    build();
    check(is_on_disk(library) && count_library_parts() == 0, "turned off, the parts go and the project's library holds the scripts");
    // A .NET library among the project's assets, which one of its scripts uses.
    write_dotnet_library(project, "Plugins/Shared.Maths.dll", "namespace Shared.Maths { public class Number { } }\n");
    asset_meta meta;
    meta.type = ".dll";
    meta.uid = generate_uuid("tests-library-Plugins/Shared.Maths.dll");
    am.add_asset_info_for_key(get_data_key("Plugins/Shared.Maths.dll"), meta, true);
    write_text(project / "data/Math/Curve.cs", "namespace Math { public class Curve { public Shared.Maths.Number value; } }\n");
    build();
    check(is_on_disk(script_system::get_plugin_folder(library) / "Shared.Maths.dll"), "a build puts the libraries its scripts use beside it");
    check_plugin_loads(library);
    // A folder in the place of the library's file, which no copy can replace.
    const auto installed = script_system::get_plugin_folder(library) / "Shared.Maths.dll";
    fs::remove(installed, ec);
    fs::create_directories(installed / "held", ec);
    check(!build_script_library(am, "app", library, script_library::compilation_flags::debug) &&
              !asset_compiler::get_last_script_compilation("app").succeeded && !is_on_disk(library),
          "a build whose libraries cannot be put in place fails and leaves nothing to load");
    build();
    check(fs::is_regular_file(installed, ec), "the next build puts them in place");
    am.remove_asset_info_for_key(get_data_key("Plugins/Shared.Maths.dll"));
    for(const auto& key : keys)
    {
        am.unload_asset<script>(key);
    }
    dotnet::shutdown();
}

/// A project whose package's script uses a .NET library, which uses another that calls into a native one.
void make_code_project(const fs::path& project)
{
    write_dotnet_library(project,
                         "Plugins/Shared.Maths.dll",
                         "namespace Shared.Maths { public static class Sum { [System.Runtime.InteropServices.DllImport(\"solver\")] "
                         "static extern int solve(); public static int Add(int a, int b) { return a + b; } } }\n");
    write_dotnet_library(project,
                         "Plugins/Shared.Shapes.dll",
                         "namespace Shared.Shapes { public class Box { public int GetSides() { return Shared.Maths.Sum.Add(4, 2); } } }\n",
                         {"Plugins/Shared.Maths.dll"});
    write_dotnet_library(project, "Plugins/Shared.Unused.dll", "namespace Shared.Unused { public class Nothing { } }\n");
    const auto write_native = [&project](const std::string& path, const std::string& text)
    {
        write_asset(project, path, text, generate_uuid("tests-library-" + path));
    };
    write_native("Plugins/Linux/libsolver.so", make_elf_text(LIBRARIES_MACHINE_X64));
    write_native("Plugins/Android/libsolver.so", make_elf_text(LIBRARIES_MACHINE_ARM64));
    write_native("Plugins/Windows/solver.dll", make_pe_text());
    write_native("Plugins/Linux/libother.so", make_elf_text(LIBRARIES_MACHINE_X64));
    write_asset(project,
                "Kit/Crate.cs",
                "namespace Kit { public class Crate { public Shared.Shapes.Box box = new Shared.Shapes.Box(); "
                "public int Get() { return box.GetSides(); } } }\n",
                generate_uuid("tests-library-crate"));
}

auto list_paths(const std::vector<export_entry>& entries) -> std::vector<std::string>
{
    std::vector<std::string> paths;
    for(const auto& entry : entries)
    {
        paths.push_back(entry.path);
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

void test_library_kinds(const fs::path& project)
{
    using asset_compiler::library_kind;
    const auto kind_of = [&project](const std::string& path)
    {
        return asset_compiler::read_library_kind(project / "data" / path);
    };
    check(kind_of("Plugins/Shared.Maths.dll") == library_kind::dotnet && kind_of("Plugins/Windows/solver.dll") == library_kind::windows,
          "a .NET library and a Windows one, both .dll files, are told apart");
    check(kind_of("Plugins/Linux/libsolver.so") == library_kind::linux_desktop && kind_of("Plugins/Android/libsolver.so") == library_kind::android,
          "a Linux library and an Android one, both .so files, are told apart");
    check(asset_compiler::detect_library_kind("MZ") == library_kind::unknown && asset_compiler::detect_library_kind("") == library_kind::unknown &&
              kind_of("Kit/Crate.cs") == library_kind::unknown,
          "a damaged file and another file are no library");
    check(asset_compiler::get_native_library_name("libSolver.so") == "solver" && asset_compiler::get_native_library_name("solver.dll") == "solver" &&
              asset_compiler::get_native_library_name("solver") == "solver" && asset_compiler::get_native_library_name("my.solver") == "my.solver",
          "a native library has one name on every platform");
}

void test_library_folders(const fs::path& project, const fs::path& folder)
{
    using asset_compiler::library_kind;
    const auto libraries = asset_compiler::list_project_libraries(project, read_database(project));
    check(libraries.size() == 7, "the project's libraries are its .dll and .so assets");
    const auto script_library = folder / "library-folders/app-script.dll";
    const auto plugins = script_system::get_plugin_folder(script_library);
    const auto native = script_system::get_native_plugin_folder(script_library);
    const auto dotnet_libraries = asset_compiler::pick_libraries(libraries, library_kind::dotnet, false);
    const auto native_libraries = asset_compiler::pick_libraries(libraries, library_kind::linux_desktop, false);
    check(asset_compiler::install_libraries(dotnet_libraries, native_libraries, script_library) && is_on_disk(plugins / "Shared.Maths.dll") &&
              is_on_disk(native / "libsolver.so") && !is_on_disk(native / "solver.dll") && !is_on_disk(plugins / "libsolver.so"),
          "the .NET libraries go beside the script library, and the platform's native ones into a folder of their own");
    check(script_system::is_plugin_file(script_library, native / "libsolver.so") && !script_system::is_plugin_file(script_library, script_library),
          "a file there is known as one of the library's");
    write_text(native / "notes.txt", "kept");
    check(asset_compiler::install_libraries({}, {}, script_library) && !is_on_disk(plugins / "Shared.Maths.dll") && !is_on_disk(native / "libsolver.so") &&
              is_on_disk(native / "notes.txt"),
          "libraries the project no longer has go, and another file stays");
    check(asset_compiler::pick_libraries(libraries, library_kind::dotnet, true).empty(), "none of them is the editor's alone");
}

/// Two libraries of one name, one of them for the editor's scripts alone.
void test_same_named_libraries()
{
    using asset_compiler::library_kind;
    const auto make_library = [](const std::string& path)
    {
        asset_compiler::project_library library;
        library.key = get_data_key(path);
        library.file = path;
        library.kind = library_kind::dotnet;
        library.is_editor = asset_compiler::is_editor_script_key(library.key);
        return library;
    };
    const auto tools = make_library("Kit/Editor/Json.dll");
    const auto game = make_library("Plugins/json.dll");
    const std::vector<asset_compiler::project_library> libraries{tools, game, make_library("Plugins/old/Json.dll")};
    const auto picked = asset_compiler::pick_libraries(libraries, library_kind::dotnet, false);
    check(picked.size() == 1 && picked.front().key == game.key && asset_compiler::pick_libraries(libraries, library_kind::dotnet, true).empty() &&
              asset_compiler::get_library_references(libraries, true) == std::vector<fs::path>{game.file},
          "the game's library is the one editor scripts are built against and load");
    const auto shadowed = asset_compiler::list_shadowed_libraries(libraries);
    check(shadowed.size() == 2 && shadowed.front().library.key == tools.key && shadowed.front().used.key == game.key,
          "each library its name leaves out is listed with the one used");
    check(asset_compiler::pick_libraries({tools}, library_kind::dotnet, true).size() == 1, "alone, the editor's own is used");
}

void test_library_export(const fs::path& project)
{
    auto plan = plan_export(make_export_source(project), "app:/data/Kit");
    check(plan.entries.size() == 1, "nothing in the documents leads to the libraries");
    const auto resolution = resolve_scripts(plan);
    check(resolution.builds && list_paths(resolution.added_entries) ==
                                   std::vector<std::string>{"Plugins/Android/libsolver.so", "Plugins/Linux/libsolver.so",
                                                            "Plugins/Shared.Maths.dll", "Plugins/Shared.Shapes.dll", "Plugins/Windows/solver.dll"},
          "the .NET libraries the scripts use are added, with those they use and the native ones of every platform, and no "
          "other" + describe_errors(resolution));
    plan.entries.insert(plan.entries.end(), resolution.added_entries.begin(), resolution.added_entries.end());
    for(auto& entry : plan.entries)
    {
        entry.is_included = entry.path != "Plugins/Shared.Shapes.dll";
    }
    const auto without = resolve_scripts(plan);
    check(!without.builds && without.added_entries.empty(), "a library the user left out stays out, and the check says what misses it");
}

/// The .NET library belongs to a package of its own.
void test_library_dependency(const fs::path& folder)
{
    const auto project = folder / "code-dependency";
    make_code_project(project);
    install_script_package(project, "com.tests.maths", "1.2.0", generate_uuid("tests-library-Plugins/Shared.Maths.dll"));
    const auto resolution = resolve_scripts(plan_export(make_export_source(project), "app:/data/Kit"));
    check(resolution.builds && list_paths(resolution.added_entries) == std::vector<std::string>{"Plugins/Shared.Shapes.dll"} &&
              resolution.dependencies.size() == 1 && resolution.dependencies.front().name == "com.tests.maths",
          "a library another package brings makes that package one this one needs" + describe_errors(resolution));
}

void test_library_import(const fs::path& project, const fs::path& folder)
{
    auto plan = plan_export(make_export_source(project), "app:/data/Kit");
    const auto resolution = resolve_scripts(plan);
    plan.entries.insert(plan.entries.end(), resolution.added_entries.begin(), resolution.added_entries.end());
    auto definition = plan.definition;
    definition.name = PACKAGES_TEST_NAME;
    definition.version = "1.0.0";
    const auto package = folder / "code.unravelpkg";
    std::string err;
    check(export_package(plan, definition, package, err), "a package with libraries exports (" + err + ")");
    const auto target = folder / "code-target";
    write_dotnet_library(target, "Own/Shared.Maths.dll", "namespace Shared.Maths { public class Other { } }\n");
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    auto review = plan_import(archive, make_project_view(target));
    check(review.has_code() && review.list_native_libraries().size() == 3, "the review names the native libraries of the package");
    check(review.library_notes.size() == 1 && review.can_apply(), "a library with the name of one the project has is noted, and does not stop the import");
    for(auto& planned : review.files)
    {
        planned.action = planned.library == asset_compiler::library_kind::dotnet ? file_action::skip : planned.action;
    }
    update_script_clashes(review);
    check(review.library_notes.empty(), "left out, it is not");
    test_trash trash;
    trash.root = folder / "code-trash";
    const auto result = install(package, target, trash);
    check(result.is_done && read_text(target / "data/Plugins/Shared.Shapes.dll") == read_text(project / "data/Plugins/Shared.Shapes.dll") &&
              is_on_disk(target / "data/Plugins/Android/libsolver.so"),
          "the libraries are written as they are (" + result.error + ")");
}

/// Packages with .NET and native libraries.
void test_code_libraries(const fs::path& folder)
{
    const auto project = folder / "code";
    make_code_project(project);
    test_library_kinds(project);
    test_library_folders(project, folder);
    test_same_named_libraries();
    test_library_export(project);
    test_library_dependency(folder);
    test_library_import(project, folder);
}

/// Two packages that bring the same file, one of them needing the other.
void test_shared_file(const fs::path& folder)
{
    const auto project = folder / "shared";
    const auto shared_uid = generate_uuid("tests-shared-file");
    write_asset(project, "Base/shared.mat", "{\"material\": {}}\n", shared_uid);
    installed_file file;
    file.uid = shared_uid;
    file.source_uid = shared_uid;
    file.path = "Base/shared.mat";
    file.hash = fingerprint_file(project / "data/Base/shared.mat");
    installed_package base;
    base.name = "com.tests.base";
    base.files = {file};
    auto user = base;
    user.name = "com.tests.user";
    user.dependencies = {{"com.tests.base", "*"}};
    package_registry registry;
    registry.put(base);
    registry.put(user);
    std::string err;
    save_registry(get_registry_path(project), registry, err);
    const auto view = make_project_view(project);
    const auto base_plan = plan_removal(view, "com.tests.base");
    check(base_plan.dependents == std::vector<std::string>{"com.tests.user"}, "a removal names the packages that need the package");
    test_trash trash;
    trash.root = folder / "shared-trash";
    const auto result = remove_package(plan_removal(view, "com.tests.user"), view, trash.make_hooks());
    check(result.is_done && is_on_disk(project / "data/Base/shared.mat"), "a file another package installed too stays (" + result.error + ")");
}

void test_no_free_name(const fs::path& package, const fs::path& folder)
{
    const auto project = folder / "no-free-name";
    write_asset(project, "Kit/Button.pfb", "{\"version\": 1, \"entities\": []}\n", generate_uuid("tests-crowded-prefab"));
    for(int number = 1; number < 1000; ++number)
    {
        write_text(project / "data/Kit" / ("Button (" + std::to_string(number) + ").pfb"), "{}\n");
    }
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    const auto plan = plan_import(archive, make_project_view(project));
    const auto* prefab = find_planned(plan, "Kit/Button.pfb");
    const bool is_warned = std::any_of(plan.warnings.begin(),
                                       plan.warnings.end(),
                                       [](const std::string& warning)
                                       {
                                           return warning.find("Kit/Button.pfb") != std::string::npos;
                                       });
    check(prefab != nullptr && prefab->action == file_action::skip && prefab->choices == std::vector<file_action>{file_action::skip} &&
              is_warned,
          "a file with no free name for its copy can only be skipped, with a warning");
}

void test_same_plan(const fs::path& package, const fs::path& folder)
{
    const auto project = folder / "same-plan";
    fs::error_code ec;
    fs::create_directories(project / "data", ec);
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    auto first = plan_import(archive, make_project_view(project));
    const auto second = plan_import(archive, make_project_view(project));
    check(is_same_plan(first, second), "an unchanged project plans the same");
    for(auto& planned : first.files)
    {
        planned.action = file_action::skip;
    }
    write_asset(project, "Kit/Button.mat", "{\"material\": {\"theirs\": true}}\n", generate_uuid("tests-late-material"));
    auto third = plan_import(archive, make_project_view(project));
    check(!is_same_plan(first, third), "a file created in between changes the plan");
    carry_actions(first, third);
    const auto* prefab = find_planned(third, "Kit/Button.pfb");
    const auto* material = find_planned(third, "Kit/Button.mat");
    check(prefab != nullptr && prefab->action == file_action::skip && material != nullptr &&
              material->status == file_status::path_clash && material->action == file_action::write_copy,
          "the actions picked carry over to the files planned alike only");
}

void test_registry_error(const fs::path& package, const fs::path& folder, test_trash& trash)
{
    package_archive archive;
    if(!open_archive(package, archive))
    {
        return;
    }
    for(const std::string& record : {std::string("<<<<<<< HEAD\n"), std::string("{}\n")})
    {
        const auto project = folder / "bad-record";
        fs::error_code ec;
        fs::create_directories(project / "data", ec);
        write_text(get_registry_path(project), record);
        const auto view = make_project_view(project);
        const auto plan = plan_import(archive, view);
        const auto result = install_package(archive, plan, view, get_temp_folder() / "stage", trash.make_hooks());
        removal_plan removal;
        removal.package.name = PACKAGES_TEST_NAME;
        const auto removed = remove_package(removal, view, trash.make_hooks());
        check(!view.registry_error.empty() && !plan.can_apply() && !result.is_done && !removed.is_done &&
                  read_text(get_registry_path(project)) == record && !is_on_disk(project / "data/Kit/Button.pfb"),
              "a project record that does not read stops the import and the removal and stays as it is");
    }
}

void test_unsafe_manifest(const fs::path& folder)
{
    package_manifest manifest;
    manifest.name = PACKAGES_TEST_NAME;
    manifest.version = "1.0.0";
    manifest.root = "../Outside";
    const auto file = folder / "kit-unsafe-root.unravelpkg";
    std::string err;
    write_package(file, manifest, {}, {}, err);
    package_archive archive;
    check(is_on_disk(file) && !archive.open(file, err), "a package whose folder climbs out of the data folder is refused");
}

void test_compatibility(const fs::path& source_project, const fs::path& folder, const source_ids& ids)
{
    write_text(source_project / "data/Kit/Button.pfb", make_prefab_text(ids, PACKAGES_FUTURE_DOCUMENT_VERSION));
    const auto future = folder / "kit-future.unravelpkg";
    export_kit(source_project, future, "2.0.0");
    write_text(source_project / "data/Kit/Button.pfb", make_prefab_text(ids, 1));
    package_archive archive;
    if(open_archive(future, archive))
    {
        const auto plan = plan_import(archive, make_project_view(folder / "fresh"));
        const auto* prefab = find_planned(plan, "Kit/Button.pfb");
        check(prefab != nullptr && prefab->status == file_status::incompatible && prefab->action == file_action::skip,
              "a prefab of a newer layout stays out");
    }
    auto plan = plan_export(make_export_source(source_project), "app:/data/Kit");
    auto definition = plan.definition;
    definition.name = PACKAGES_TEST_NAME;
    definition.version = "3.0.0";
    definition.minimum_engine = "999.0.0";
    const auto newer = folder / "kit-newer.unravelpkg";
    std::string err;
    export_package(plan, definition, newer, err);
    package_archive newer_archive;
    if(open_archive(newer, newer_archive))
    {
        const auto newer_plan = plan_import(newer_archive, make_project_view(folder / "fresh"));
        check(!newer_plan.problems.empty() && !newer_plan.can_apply(), "a package for a newer engine is refused");
    }
}

void test_damage(const fs::path& package, const fs::path& folder, test_trash& trash)
{
    auto bytes = read_text(package);
    const auto damaged = folder / "kit-damaged.unravelpkg";
    // The first entry's bytes: the table of contents stays whole, the entry no longer matches its hash.
    bytes[bytes.size() / 4] = char(bytes[bytes.size() / 4] ^ 0x5a);
    write_text(damaged, bytes);
    const auto project = folder / "damaged-target";
    fs::error_code ec;
    fs::create_directories(project / "data", ec);
    package_archive archive;
    std::string err;
    if(archive.open(damaged, err))
    {
        const auto view = make_project_view(project);
        const auto plan = plan_import(archive, view);
        const auto result = install_package(archive, plan, view, get_temp_folder() / "stage", trash.make_hooks());
        check(!result.is_done && !result.error.empty(), "a damaged package does not install");
    }
    check(read_database(project).empty() && !is_on_disk(get_registry_path(project)), "a damaged package writes nothing");
}

void test_failed_trash(const fs::path& source_project, const fs::path& folder, test_trash& trash, const source_ids& ids)
{
    const auto project = folder / "rollback";
    install(folder / "kit-1.0.0.unravelpkg", project, trash);
    const std::string edited = "{\"version\": 1, \"entities\": [], \"edited\": true}\n";
    write_text(project / "data/Kit/Button.pfb", edited);
    const auto material_before = read_text(project / "data/Kit/Button.mat");
    package_archive archive;
    if(!open_archive(folder / "kit-1.1.0.unravelpkg", archive))
    {
        return;
    }
    const auto view = make_project_view(project);
    auto plan = plan_import(archive, view);
    for(auto& planned : plan.files)
    {
        if(planned.status == file_status::edited)
        {
            planned.action = file_action::replace;
        }
    }
    // The trash refuses at once, then after the first file (the replaced prefab; the dropped script comes next).
    for(const int fails_after : {0, 1})
    {
        trash.fails_after = fails_after;
        const auto result = install_package(archive, plan, view, get_temp_folder() / "stage", trash.make_hooks());
        trash.fails_after = -1;
        const auto when = " (the trash refuses after " + std::to_string(fails_after) + " file(s))";
        check(!result.is_done && result.trash_batch.empty(), "an install whose trash fails stops" + when);
        check(read_text(project / "data/Kit/Button.pfb") == edited && read_text(project / "data/Kit/Button.mat") == material_before &&
                  is_on_disk(project / "data/Scripts/ButtonScript.cs") && is_on_disk(project / "data/Kit/Button.pfb.meta"),
              "the project is as it was" + when);
    }
    package_registry registry;
    std::string err;
    load_registry(get_registry_path(project), registry, err);
    check(registry.find(PACKAGES_TEST_NAME) != nullptr && registry.find(PACKAGES_TEST_NAME)->version == "1.0.0",
          "the registry is as it was");
}

void test_removal(const fs::path& target, test_trash& trash)
{
    const auto view = make_project_view(target);
    const auto plan = plan_removal(view, PACKAGES_TEST_NAME);
    std::size_t edited = 0;
    for(const auto& file : plan.files)
    {
        edited += file.is_edited ? 1 : 0;
    }
    check(plan.files.size() == 3 && edited == 1, "removal finds the files and the edited one");
    trash.fails_after = 1;
    const auto refused = remove_package(plan, view, trash.make_hooks());
    trash.fails_after = -1;
    check(!refused.is_done && is_on_disk(target / "data/Kit/Button.mat") && is_on_disk(target / "data/Shared/wood.png") &&
              is_on_disk(get_registry_path(target)),
          "a removal whose trash fails part way puts the files back and keeps the record");
    const auto result = remove_package(plan, view, trash.make_hooks());
    check(result.is_done && result.kept_count == 1 && result.removed_keys.size() == 2, "removal applies (" + result.error + ")");
    check(is_on_disk(target / "data/Kit/Button.pfb") && !is_on_disk(target / "data/Kit/Button.mat"),
          "the edited file stays and the others go");
    check(!is_on_disk(get_registry_path(target)), "the record is gone with the last package");
}

void run_content_packages_suite(rtti::context& ctx)
{
    const auto folder = get_temp_folder();
    fs::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder, ec);
    const source_ids ids;
    const auto source_project = folder / "source";
    const auto target_project = folder / "target";
    make_source_project(source_project, ids);
    fs::create_directories(target_project / "data", ec);
    test_trash trash;
    trash.root = folder / "trash";
    const auto engine_data = fs::resolve_protocol("engine:/");
    build_script_apis(folder);
    RUN_CASE(test_versions());
    RUN_CASE(test_paths());
    RUN_CASE(test_export(source_project, folder, ids));
    RUN_CASE(test_first_import(folder / "kit-1.0.0.unravelpkg", target_project, trash, ids));
    RUN_CASE(test_update(source_project, folder, target_project, trash, ids));
    RUN_CASE(test_clashes(folder / "kit-1.0.0.unravelpkg", folder, trash, ids));
    RUN_CASE(test_compatibility(source_project, folder, ids));
    RUN_CASE(test_damage(folder / "kit-1.0.0.unravelpkg", folder, trash));
    RUN_CASE(test_failed_trash(source_project, folder, trash, ids));
    RUN_CASE(test_script_clash_actions(folder / "kit-1.0.0.unravelpkg", folder, trash, ids));
    RUN_CASE(test_type_clashes(folder));
    RUN_CASE(test_script_lookup(folder));
    RUN_CASE(test_dependencies(folder));
    RUN_CASE(test_failing_dependency(folder));
    RUN_CASE(test_dependency_builds(folder));
    RUN_CASE(test_own_library_owners(folder));
    RUN_CASE(test_library_file_moves(folder));
    RUN_CASE(test_own_library_switch(folder));
    RUN_CASE(test_own_library_import(folder));
    RUN_CASE(test_own_library_build(ctx));
    RUN_CASE(test_code_libraries(folder));
    RUN_CASE(test_shared_file(folder));
    RUN_CASE(test_no_free_name(folder / "kit-1.0.0.unravelpkg", folder));
    RUN_CASE(test_same_plan(folder / "kit-1.0.0.unravelpkg", folder));
    RUN_CASE(test_registry_error(folder / "kit-1.0.0.unravelpkg", folder, trash));
    RUN_CASE(test_unsafe_manifest(folder));
    RUN_CASE(test_removal(target_project, trash));
    fs::add_path_protocol("engine", engine_data);
    fs::remove_all(folder, ec);
}

} // namespace

REGISTER_TEST_SUITE("content packages", run_content_packages_suite)
