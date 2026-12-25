/*
 * Validation suite for the cold-boot settings peek.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite boot
 *
 * Boot configuration is peeked from a project's settings.cfg before any engine system is
 * initialized - editor::init and game::prepare_boot_config both call it ahead of
 * engine::init_core. A full settings load walks asset_handle members (standalone.startup_scene,
 * splash.logos), and an asset handle resolves through the asset manager's per-type storages,
 * which only exist after asset_manager::init. Reading them that early crashed inside the
 * storage mutex.
 *
 * These pin the contract that keeps that from coming back:
 *   - the peek reports the persisted renderer;
 *   - the peek leaves the asset-bearing sections untouched, so it cannot reach a storage;
 *   - the app section loads on its own, for the user folders the player names before init;
 *   - the eviction strategy, an enum, is saved as the number the int it replaced was, so older
 *     settings files keep their strategy;
 *   - a settings file that asks for the Bullet physics backend, by the number 2, loads whole and says that physics runs
 *     on Box3D; one with the other numbers says nothing.
 */

#include "../tests.h"

#include <engine/meta/settings/settings.hpp>
#include <engine/settings/boot_config.h>
#include <engine/settings/settings.h>

#include <filesystem/filesystem.h>
#include <logging/logging.h>
#include <spdlog/sinks/ostream_sink.h>

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// A uid that is not nil, so the document carries the asset handle that crashed the peek.
constexpr const char* NON_NIL_SCENE_UID = "3f2504e0-4f89-11d3-9a0c-0305e82c3301";

/// Read by the full loader and by nothing in the boot slice - the marker for "went too far".
constexpr const char* WARM_SECTION_MARKER = "boot_peek_marker";

/**
 * @brief Builds the settings document the peek is pointed at.
 *
 * Every platform gets a distinct non-default renderer so the expectation holds wherever the
 * suite runs; the startup scene carries a real uid so the document holds the asset handle
 * whose resolution is what must not happen during a peek.
 */
auto make_authored_settings() -> settings
{
    settings authored{};
    authored.app.product = WARM_SECTION_MARKER;
    authored.graphics.renderer.windows = preferred_renderer::direct3d12;
    authored.graphics.renderer.linux = preferred_renderer::vulkan;
    authored.graphics.renderer.macos = preferred_renderer::metal;
    // A deploy names the build's profile; the project's own settings carry no build section.
    authored.build.profile = "Desktop";
    authored.build.video_decode = true;
    authored.standalone.startup_scene.set_internal_ids(hpp::uuid::from_string(NON_NIL_SCENE_UID).value(),
                                                       "app:/data/startup.spfb");
    return authored;
}

auto write_project_settings(const fs::path& root, const settings& authored) -> bool
{
    fs::error_code err;
    fs::create_directories(root / "settings", err);

    const fs::path settings_path = root / "settings" / "settings.cfg";
    save_to_file(settings_path.string(), authored);
    return fs::exists(settings_path, err);
}

void test_peek_reports_cold_fields(const fs::path& root, const settings& authored)
{
    const boot_config peeked = peek_project_boot_config(root);
    check(peeked.renderer == authored.graphics.renderer.get_for_current_platform(),
          "peek reports the persisted renderer for the current platform");
    check(peeked.video_decode, "peek opens the video decoder for a build that ships a Video Clip");
}

void test_peek_leaves_asset_sections_untouched(const fs::path& root, const settings& authored)
{
    const fs::path settings_path = root / "settings" / "settings.cfg";

    settings peeked{};
    check(load_boot_sections_from_file(settings_path.string(), peeked), "boot sections load from a settings document");
    check(peeked.graphics.renderer == authored.graphics.renderer, "boot sections carry the per-platform renderer");
    // The guard: nothing outside "graphics" and "build" may be visited, because the other
    // sections hold asset handles. If the peek ever goes back to a full load, the marker in
    // "app" comes along with them and this check fails.
    check(peeked.app.product.empty(), "boot sections read nothing outside graphics and build");

    // A full load still reads everything, so the fixture itself stays honest.
    settings complete{};
    check(load_from_file(settings_path.string(), complete), "full settings load succeeds on the same document");
    check(complete.app.product == WARM_SECTION_MARKER, "full settings load does read the warm sections");
}

void test_app_section_loads(const fs::path& root, const settings& authored)
{
    // The player names its user folders after the app before the asset manager exists.
    const fs::path settings_path = root / "settings" / "settings.cfg";
    settings::app_settings app{};
    check(load_app_section_from_file(settings_path.string(), app), "the app section loads from a settings document");
    check(app.product == authored.app.product, "the app section carries the product");
    check(!load_app_section_from_file((root / "absent.cfg").string(), app), "a missing document does not load");
    check(app.product == authored.app.product, "a failed load leaves the app section as it was");
}

auto read_settings_text(const fs::path& settings_path) -> std::string
{
    std::ifstream stream(settings_path.string(), std::ios::binary);
    return fs::read_stream_str(stream);
}

/// Saves @p authored at @p settings_path and puts @p edited in the place of @p saved in the file's text.
void write_edited_settings(const fs::path& settings_path,
                           const settings& authored,
                           const std::string& saved,
                           const std::string& edited)
{
    fs::error_code err;
    fs::create_directories(settings_path.parent_path(), err);
    save_to_file(settings_path.string(), authored);
    std::string text = read_settings_text(settings_path);
    const auto at = text.find(saved);
    require(at != std::string::npos, "the settings hold " + saved);
    text.replace(at, saved.size(), edited);
    std::ofstream stream(settings_path.string(), std::ios::binary | std::ios::trunc);
    stream << text;
}

void test_eviction_strategy_keeps_its_number(const fs::path& root)
{
    const fs::path settings_path = root / "strategy" / "settings.cfg";
    settings authored{};
    authored.graphics.eviction.strategy = gfx::residency::strategy::largest_first;
    // A file from before the enum holds the same number; age TTL was 3.
    write_edited_settings(settings_path, authored, "\"strategy\": 2", "\"strategy\": 3");
    settings loaded{};
    check(load_boot_sections_from_file(settings_path.string(), loaded), "the settings load");
    check(loaded.graphics.eviction.strategy == gfx::residency::strategy::age_ttl,
          "a strategy saved as a number loads as that strategy");
}

/// Loads a settings file whose physics section starts with the backend's number @p backend; gives what it logged.
auto load_with_physics_backend(const fs::path& settings_path, int backend, settings& loaded) -> std::string
{
    settings authored{};
    authored.physics.sub_steps = 7;
    const std::string section = "\"physics\": {";
    write_edited_settings(settings_path, authored, section, section + "\"backend\": " + std::to_string(backend) + ",");
    std::ostringstream lines;
    const auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(lines);
    get_mutable_logging_container()->add_sink(sink);
    const bool is_loaded = load_from_file(settings_path.string(), loaded);
    get_mutable_logging_container()->remove_sink(sink);
    check(is_loaded, "settings with a physics backend load");
    return lines.str();
}

void test_a_file_that_asks_for_bullet_loads(const fs::path& root)
{
    const fs::path settings_path = root / "bullet" / "settings.cfg";
    // 0 let the engine choose and 1 was Box3D: both ask for what runs.
    for(const int backend : {0, 1})
    {
        settings loaded{};
        const std::string log = load_with_physics_backend(settings_path, backend, loaded);
        check(log.find("Bullet") == std::string::npos, "a file that asks for no other backend says nothing");
        check(loaded.physics.sub_steps == 7, "and keeps its physics settings");
    }
    settings loaded{};
    const std::string log = load_with_physics_backend(settings_path, 2, loaded);
    const auto said = log.find("Physics runs on Box3D.");
    check(said != std::string::npos, "a file that asks for Bullet says that physics runs on Box3D");
    check(log.find("Physics runs on Box3D.", said + 1) == std::string::npos, "once");
    check(loaded.physics.sub_steps == 7, "and keeps its other physics settings");

    save_to_file(settings_path.string(), loaded);
    check(read_settings_text(settings_path).find("\"backend\"") == std::string::npos,
          "the next save leaves the backend out");
}

void test_missing_settings_peeks_defaults(const fs::path& root)
{
    const boot_config peeked = peek_project_boot_config(root / "absent_project");
    check(peeked.renderer == preferred_renderer::auto_detect, "a missing settings file peeks the default renderer");
    check(!peeked.video_decode, "a missing settings file leaves the video decoder closed");
}

} // namespace

void run_boot_config_peek_suite(rtti::context& ctx)
{
    (void)ctx;

    const fs::path root = temp_path("unravel_boot_config_peek");
    fs::error_code err;
    fs::remove_all(root, err);

    const settings authored = make_authored_settings();
    if(!write_project_settings(root, authored))
    {
        check(false, "the settings fixture is written at " + root.string());
        return;
    }

    RUN_CASE(test_peek_reports_cold_fields(root, authored));
    RUN_CASE(test_peek_leaves_asset_sections_untouched(root, authored));
    RUN_CASE(test_app_section_loads(root, authored));
    RUN_CASE(test_missing_settings_peeks_defaults(root));
    RUN_CASE(test_eviction_strategy_keeps_its_number(root));
    RUN_CASE(test_a_file_that_asks_for_bullet_loads(root));

    fs::remove_all(root, err);
}

REGISTER_TEST_SUITE("boot config peek", run_boot_config_peek_suite)
