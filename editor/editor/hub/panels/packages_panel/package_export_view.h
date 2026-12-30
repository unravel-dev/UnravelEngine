#pragma once

#include "packages_widgets.h"

#include <context/context.hpp>
#include <packages/package_export.h>
#include <packages/package_scripts.h>
#include <engine/threading/threader.h>

#include <imgui/imgui.h>

#include <array>
#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief The Packages window's export of a project folder: the package's name, version and the rest (saved in the
 * folder's package.json), every file that goes in and why, a build of the package's scripts on their own, and the
 * button that writes the .unravelpkg into the project's .packages folder.
 */
class package_export_view
{
public:
    /// Starts planning the export of the folder (a key such as "app:/data/UIKit") in the background.
    void open(rtti::context& ctx, const std::string& folder_key);
    void close();
    auto is_open() const -> bool
    {
        return is_open_;
    }
    /// Draws the export into the rest of the window. @return False once the user closes it.
    auto draw(rtti::context& ctx) -> bool;

private:
    void poll_jobs();
    /// Puts the scripts and libraries a check found into the plan, unless the plan has them already.
    void add_found_code();
    void start_script_check(rtti::context& ctx);
    void draw_planning();
    void draw_header();
    void draw_form();
    void draw_contents();
    void draw_contents_toolbar();
    /// The check box that puts the file into the package or leaves it out.
    void draw_entry_check(std::size_t index);
    void draw_entry_tooltip(std::size_t index) const;
    void draw_scripts();
    void draw_script_check() const;
    /// @return False once the user closes the view.
    auto draw_footer(rtti::context& ctx) -> bool;
    auto draw_result() -> bool;
    void export_package(rtti::context& ctx);
    auto get_blocking_reason() const -> std::string;
    auto get_output_file() const -> fs::path;
    /// The scenes the package holds, for the demo scene pick.
    auto get_scene_paths() const -> std::vector<std::string>;

    bool is_open_{};
    std::string folder_key_;
    /// Scripts the checks added because the package's scripts use them.
    std::size_t added_script_count_{};
    /// The .NET and native libraries they added for the same reason.
    std::size_t added_library_count_{};
    tpp::shared_future<packages::export_plan> plan_job_;
    bool has_plan_{};
    packages::export_plan plan_;
    packages::package_manifest definition_;
    tpp::shared_future<packages::script_resolution> script_job_;
    bool has_script_check_{};
    /// A script was put in or left out: the check runs again.
    bool is_script_check_stale_{};
    packages::script_resolution script_check_;
    std::string name_error_;
    std::string export_error_;
    bool is_exported_{};
    fs::path exported_file_;
    packages::package_manifest exported_;
    ImGuiTextFilter search_;
    packages_widgets::file_list_state files_state_;
};

} // namespace unravel
