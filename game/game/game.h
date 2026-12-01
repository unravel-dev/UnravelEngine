#pragma once

#include <cmd_line/parser.h>
#include <context/context.hpp>

namespace unravel
{

struct game
{
    static auto create(rtti::context& ctx, cmd_line::parser& parser) -> bool;
    static auto init(const cmd_line::parser& parser) -> bool;
    static auto deinit() -> bool;
    static auto destroy() -> bool;
    static auto process() -> int;
    static auto interrupt() -> bool;

    static auto init_protocols(const cmd_line::parser& parser) -> bool;
    /**
     * @brief Points user:/ and cache:/ at the folders named after the application settings' company and
     *        product; the executable's name stands in for an empty product. Before the renderer, which
     *        keeps its pipeline cache in cache:/.
     */
    static void init_user_protocols(const cmd_line::parser& parser);
    /**
     * @brief Writes the log and the crash log into the "logs" folder of user:/, or beside the executable
     *        with --log-here. Falls back to the executable's folder when user:/ cannot hold them.
     */
    static void open_log(const cmd_line::parser& parser);
    static auto prepare_boot_config(rtti::context& ctx, const cmd_line::parser& parser) -> bool;
    /**
     * @brief Loads the settings the game runs with: the build's, or with --phone the phone settings a web build ships
     *        for the browsers of phones and tablets (PHONE_SETTINGS_FILE_NAME).
     */
    static auto init_settings(rtti::context& ctx, const cmd_line::parser& parser) -> bool;
    /**
     * @brief Creates the main window, hidden, before the graphics backend is initialized on it.
     */
    static auto create_main_window(rtti::context& ctx, const cmd_line::parser& parser) -> bool;
    /**
     * @brief Titles the main window from the loaded settings and shows it.
     */
    static auto show_main_window(rtti::context& ctx) -> bool;
    static auto init_assets(rtti::context& ctx) -> bool;
};
} // namespace unravel
