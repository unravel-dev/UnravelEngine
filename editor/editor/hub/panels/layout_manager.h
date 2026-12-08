#pragma once

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>

#include <map>
#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief The named layouts of the editor's panels and windows: ImGui's settings (where each window docks), kept in
 * the layouts folder.
 */
class layout_manager
{
public:
    /// Reads the saved layouts from @p layouts_directory, which it creates when missing.
    void init(const fs::path& layouts_directory);

    /// Saves the current layout as @p name, in memory and in the layouts folder, replacing a layout of that name.
    void save_preset(const std::string& name);
    /// Asks for the layout @p name, which apply_requested_layout puts in place before the next ImGui frame.
    void load_preset(const std::string& name);
    /// Deletes the layout @p name, in memory and in the layouts folder.
    void delete_preset(const std::string& name);
    /// Asks for the default layout, which apply_requested_layout puts in place before the next ImGui frame.
    void reset_to_default();
    /**
     * @brief Puts the layout asked for since the last call in place, if any.
     *
     * Called between ImGui frames, before ImGui::NewFrame, where ImGui reads its settings at startup: NewFrame then
     * brings every dock node of the layout to life, floating ones included. A layout put in place inside a frame
     * makes new nodes that are not alive in that frame, so ImGui undocks every window drawn in them, which then
     * floats over the place it was saved at.
     *
     * A window the layout has no place for goes back to where it first opens: under the default layout every window
     * the dock space does not dock, under a saved layout a window it does not list.
     */
    void apply_requested_layout();

    /// The names of the saved layouts.
    auto get_preset_names() const -> std::vector<std::string>;
    /// Whether a layout named @p name is saved.
    auto has_preset(const std::string& name) const -> bool;
    /// The folder the layouts are saved in.
    auto get_layouts_directory() const -> const fs::path&;

private:
    void load_presets_from_disk();
    void save_preset_to_disk(const std::string& name, const std::string& ini_data);
    void delete_preset_from_disk(const std::string& name);
    auto get_preset_path(const std::string& name) const -> fs::path;
    /// The saved ImGui settings of the layout @p name; null when no layout of that name is saved.
    auto find_preset(const std::string& name) const -> const std::string*;

    /// A layout asked for: a saved layout by its name, or the default layout.
    struct layout_request
    {
        std::string name;
        bool is_default{};
    };

    fs::path layouts_directory_;
    std::map<std::string, std::string> presets_;
    /// The layout that waits for the start of the next frame, if any.
    hpp::optional<layout_request> requested_layout_;
};

} // namespace unravel
