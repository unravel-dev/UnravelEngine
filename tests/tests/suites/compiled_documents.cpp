/*
 * Compiled scenes and prefabs (asset_compiler::compile<prefab>, compile<scene_prefab>): the JSON source people edit,
 * compiled to the binary document the runtime loads, with a manifest beside it. These pin:
 *   - a compile writes the binary document of the source and its manifest;
 *   - a compile of a source the manifest says is compiled as it is touches neither file, so the watcher of compiled
 *     files reloads the asset, and re-syncs a prefab's instances, once per change: a save compiles its file at once,
 *     and the watcher's compile of the same change then has nothing to write;
 *   - a changed source, or a changed .meta, writes both again;
 *   - a source that is not a JSON document fails and leaves the compiled file as it was;
 *   - a source in a new folder compiles before anything else has made the folder of its compiled file;
 *   - a UI document or style sheet that cannot be read fails and leaves the compiled file as it was;
 *   - the compiled file of a .meta file has the source's name and the renderer's extension, for every renderer.
 *
 * Every run writes into a fresh folder under app:/compiled_documents and nothing is deleted.
 */

#include "../tests.h"

#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/asset_manifest.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/prefab.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>
#include <graphics/graphics.h>
#include <serialization/document_convert.h>
#include <uuid/generate_uuid.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace unravel::test;
using namespace unravel;
using namespace std::chrono_literals;

namespace
{

constexpr const char* k_tree_document = R"({"version": 1, "entities": [{"name": "Tree"}]})";
constexpr const char* k_bush_document = R"({"version": 1, "entities": [{"name": "Bush"}]})";

auto get_run_root() -> fs::path
{
    const auto stamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    const fs::path root = fs::resolve_protocol("app:/compiled_documents") / ("run_" + std::to_string(stamp));
    fs::error_code err;
    fs::create_directories(root / "compiled", err);
    return root;
}

void write_text(const fs::path& path, const std::string& text)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

auto read_bytes(const fs::path& path) -> std::vector<uint8_t>
{
    std::ifstream stream(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

auto get_meta_path(const fs::path& source) -> fs::path
{
    return fs::path(source.string() + ".meta");
}

auto get_output_path(const fs::path& source) -> fs::path
{
    return source.parent_path() / "compiled" / (source.filename().string() + ".asset");
}

/// Gives @p source a .meta with a new id.
void write_new_meta(const fs::path& source)
{
    asset_meta meta;
    meta.uid = generate_uuid();
    meta.type = source.extension().string();
    save_to_file(get_meta_path(source).string(), meta);
}

template<typename T>
auto compile_source(asset_manager& am, const fs::path& source) -> bool
{
    return asset_compiler::compile<T>(am, get_meta_path(source), get_output_path(source));
}

/// The source @p file_name in the run folder, holding the tree document, with a .meta of its own, compiled.
template<typename T>
auto write_compiled_source(asset_manager& am, const fs::path& run_root, const char* file_name) -> fs::path
{
    const auto source = run_root / file_name;
    write_text(source, k_tree_document);
    write_new_meta(source);
    require(compile_source<T>(am, source), "the source compiles");
    return source;
}

auto get_binary_document(const std::string& json) -> std::vector<uint8_t>
{
    std::string error;
    return serialization::json_to_binary_document(json, error);
}

auto get_write_time(const fs::path& path) -> fs::file_time_type
{
    fs::error_code err;
    return fs::last_write_time(path, err);
}

/// Sets the file's time a day back, so a write after this call gives it a later one. Returns the time set.
auto age_file(const fs::path& path) -> fs::file_time_type
{
    fs::error_code err;
    fs::last_write_time(path, fs::file_time_type::clock::now() - 24h, err);
    return get_write_time(path);
}

template<typename T>
void test_compile_writes_document_and_manifest(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = write_compiled_source<T>(am, run_root, file_name);

    const auto output = get_output_path(source);
    check(read_bytes(output) == get_binary_document(k_tree_document),
          "the compiled file holds the binary document of the source");
    fs::error_code err;
    check(fs::exists(asset_compiler::get_manifest_path(output), err), "a manifest lies beside it");
}

template<typename T>
void test_unchanged_source_leaves_files_alone(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = write_compiled_source<T>(am, run_root, file_name);

    const auto output = get_output_path(source);
    const auto output_time = age_file(output);
    const auto manifest_time = age_file(asset_compiler::get_manifest_path(output));
    require(compile_source<T>(am, source), "the unchanged source compiles again");
    check(get_write_time(output) == output_time, "the compiled file is not written again");
    check(get_write_time(asset_compiler::get_manifest_path(output)) == manifest_time, "nor is its manifest");
}

template<typename T>
void test_changed_source_rewrites(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = write_compiled_source<T>(am, run_root, file_name);

    const auto output = get_output_path(source);
    const auto output_time = age_file(output);
    write_text(source, k_bush_document);
    require(compile_source<T>(am, source), "the changed source compiles");
    check(get_write_time(output) != output_time, "the compiled file is written again");
    check(read_bytes(output) == get_binary_document(k_bush_document), "and holds the changed source");
}

template<typename T>
void test_changed_meta_rewrites(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = write_compiled_source<T>(am, run_root, file_name);

    // The document compiles to the same bytes, but the manifest records the .meta's fingerprint, and the watcher
    // reloads the asset, which takes its id from the .meta, only when the compiled file changes.
    const auto output = get_output_path(source);
    const auto output_time = age_file(output);
    const auto manifest_time = age_file(asset_compiler::get_manifest_path(output));
    write_new_meta(source);
    require(compile_source<T>(am, source), "the source compiles with its new .meta");
    check(get_write_time(output) != output_time, "the compiled file is written again");
    check(get_write_time(asset_compiler::get_manifest_path(output)) != manifest_time, "and so is its manifest");
}

template<typename T>
void test_broken_source_keeps_compiled_file(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = write_compiled_source<T>(am, run_root, file_name);

    const auto output = get_output_path(source);
    const auto output_time = age_file(output);
    write_text(source, "{\"version\": 1, \"entities\": [");
    std::printf("A compile error about %s is expected next.\n", source.filename().string().c_str());
    check(!compile_source<T>(am, source), "a source that is not a JSON document does not compile");
    check(get_write_time(output) == output_time, "the compiled file is not written");
    check(read_bytes(output) == get_binary_document(k_tree_document), "and still holds the last source that compiled");
}

/// A file moved into a new folder is compiled before that folder's compiled one exists.
template<typename T>
void test_missing_output_folder_is_made(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = run_root / "Moved" / file_name;
    fs::error_code err;
    fs::create_directories(source.parent_path(), err);
    write_text(source, k_tree_document);
    write_new_meta(source);
    check(compile_source<T>(am, source), "the source compiles into a folder that does not exist yet");
    check(read_bytes(get_output_path(source)) == get_binary_document(k_tree_document), "and its compiled file is there");
}

/// A UI document or style sheet that is gone or cannot be read leaves the compiled one as it was.
template<typename T>
void test_unreadable_text_keeps_compiled_file(asset_manager& am, const fs::path& run_root, const char* file_name)
{
    const auto source = run_root / file_name;
    write_text(source, "body { }");
    write_new_meta(source);
    require(compile_source<T>(am, source), "the source compiles");

    const auto output = get_output_path(source);
    const auto compiled = read_bytes(output);
    fs::error_code err;
    fs::rename(source, fs::path(source.string() + ".gone"), err);
    std::printf("A compile error about %s is expected next.\n", source.filename().string().c_str());
    check(!compile_source<T>(am, source), "a source that cannot be read does not compile");
    check(read_bytes(output) == compiled, "and the compiled file holds the last one that did");

    write_text(source, "");
    check(compile_source<T>(am, source), "an empty source compiles");
}

void test_meta_tag_is_removed_from_names()
{
    const auto check_name = [](const fs::path& name, const fs::path& expected)
    {
        const auto result = asset_compiler::remove_meta_tag(name);
        check(result == expected, name.generic_string() + " names " + expected.generic_string() + ", got " + result.generic_string());
    };
    for(int type = bgfx::RendererType::Noop + 1; type < bgfx::RendererType::Count; ++type)
    {
        const auto& extension = gfx::get_renderer_filename_extension(bgfx::RendererType::Enum(type));
        check_name("shaders/vs_rock.eshader.meta.asset" + extension, "shaders/vs_rock.eshader.asset" + extension);
        check_name("shaders/vs_rock.eshader.asset" + extension, "shaders/vs_rock.eshader.asset" + extension);
    }
    check_name("rock.png.meta", "rock.png");
    check_name("rock.png.meta.asset", "rock.png.asset");
    check_name("game.meta.old/rock.png.meta.asset", "game.meta.old/rock.png.asset");
    check_name("rock.meta.png.meta.asset", "rock.meta.png.asset");
    check_name("rock.metadata.png.meta.asset", "rock.metadata.png.asset");
}

void run_compiled_documents_suite(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto run_root = get_run_root();
    std::printf("scratch folder %s\n", run_root.string().c_str());
    RUN_CASE(test_meta_tag_is_removed_from_names());
    RUN_CASE(test_compile_writes_document_and_manifest<prefab>(am, run_root, "written.pfb"));
    RUN_CASE(test_compile_writes_document_and_manifest<scene_prefab>(am, run_root, "written.spfb"));
    RUN_CASE(test_unchanged_source_leaves_files_alone<prefab>(am, run_root, "unchanged.pfb"));
    RUN_CASE(test_unchanged_source_leaves_files_alone<scene_prefab>(am, run_root, "unchanged.spfb"));
    RUN_CASE(test_changed_source_rewrites<prefab>(am, run_root, "changed.pfb"));
    RUN_CASE(test_changed_source_rewrites<scene_prefab>(am, run_root, "changed.spfb"));
    RUN_CASE(test_changed_meta_rewrites<prefab>(am, run_root, "meta_changed.pfb"));
    RUN_CASE(test_changed_meta_rewrites<scene_prefab>(am, run_root, "meta_changed.spfb"));
    RUN_CASE(test_broken_source_keeps_compiled_file<prefab>(am, run_root, "broken.pfb"));
    RUN_CASE(test_broken_source_keeps_compiled_file<scene_prefab>(am, run_root, "broken.spfb"));
    RUN_CASE(test_missing_output_folder_is_made<prefab>(am, run_root, "moved.pfb"));
    RUN_CASE(test_missing_output_folder_is_made<scene_prefab>(am, run_root, "moved.spfb"));
    RUN_CASE(test_unreadable_text_keeps_compiled_file<ui_tree>(am, run_root, "text.rhtml"));
    RUN_CASE(test_unreadable_text_keeps_compiled_file<style_sheet>(am, run_root, "text.rcss"));
}

} // namespace

REGISTER_TEST_SUITE("compiled documents", run_compiled_documents_suite)
