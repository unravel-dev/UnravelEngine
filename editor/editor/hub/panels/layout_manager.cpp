#include "layout_manager.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <logging/logging.h>

#include <fstream>
#include <sstream>

namespace unravel
{

namespace
{
/// Whether @p window has a place in the layouts (a top-level window whose place ImGui saves) and the layout in place
/// gives it none.
auto is_unplaced_layout_window(ImGuiWindow* window) -> bool
{
    const ImGuiWindowFlags placed_by_others = ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Popup |
                                              ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoSavedSettings |
                                              ImGuiWindowFlags_DockNodeHost;
    return (window->Flags & placed_by_others) == 0 && ImGui::FindWindowSettingsByWindow(window) == nullptr;
}

/// Turns off the ImGuiCond_FirstUseEver calls of @p window, which the layout in place gives a place: ImGui does so
/// for a window it makes from saved settings, not for one made earlier that a layout gives settings.
void keep_layout_place(ImGuiWindow* window)
{
    window->SetWindowPosAllowFlags &= ~ImGuiCond_FirstUseEver;
    window->SetWindowSizeAllowFlags &= ~ImGuiCond_FirstUseEver;
    window->SetWindowCollapsedAllowFlags &= ~ImGuiCond_FirstUseEver;
    window->SetWindowDockAllowFlags &= ~ImGuiCond_FirstUseEver;
}

/**
 * @brief Keeps every window the layout in place gives a place there, and sends every other back to where it first
 * opens.
 *
 * ImGui drops the place of a window the layout does not list but keeps its position and size, so it would float over
 * the spot the old layout gave it. Cleared, the window takes its first-use place again from the
 * ImGuiCond_FirstUseEver calls that place it, as it does on a first start.
 */
void place_windows_by_layout()
{
    // ClearWindowSettings finds the window by its name.
    std::vector<std::string> unplaced;
    for(ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
    {
        if(ImGui::FindWindowSettingsByWindow(window) != nullptr)
        {
            keep_layout_place(window);
        }
        else if(is_unplaced_layout_window(window))
        {
            unplaced.emplace_back(window->Name);
        }
    }
    for(const auto& name : unplaced)
    {
        ImGui::ClearWindowSettings(name.c_str());
        // A window first opens expanded; the clear keeps it as it is.
        if(ImGuiWindow* window = ImGui::FindWindowByName(name.c_str()))
        {
            window->Collapsed = false;
        }
    }
}
} // namespace

void layout_manager::init(const fs::path& layouts_directory)
{
    layouts_directory_ = layouts_directory;

    fs::error_code err;
    fs::create_directories(layouts_directory_, err);

    load_presets_from_disk();
}

void layout_manager::save_preset(const std::string& name)
{
    size_t ini_size = 0;
    const char* ini_data = ImGui::SaveIniSettingsToMemory(&ini_size);
    if(!ini_data || ini_size == 0)
    {
        APPLOG_WARNING("The layout '{}' was not saved: ImGui gave no settings to save.", name);
        return;
    }

    std::string data(ini_data, ini_size);
    presets_[name] = data;
    save_preset_to_disk(name, data);

    APPLOG_INFO("The layout '{}' was saved.", name);
}

void layout_manager::load_preset(const std::string& name)
{
    if(!has_preset(name))
    {
        APPLOG_WARNING("No saved layout is named '{}'.", name);
        return;
    }
    requested_layout_ = layout_request{name, false};
}

void layout_manager::apply_requested_layout()
{
    if(!requested_layout_)
    {
        return;
    }
    const layout_request request = std::move(*requested_layout_);
    requested_layout_.reset();
    const std::string* ini_data = request.is_default ? nullptr : find_preset(request.name);
    if(!request.is_default && ini_data == nullptr)
    {
        APPLOG_WARNING("No saved layout is named '{}'.", request.name);
        return;
    }

    // The default layout is no settings at all: the dock space builds it when it finds no dock nodes.
    ImGui::ClearIniSettings();
    if(ini_data != nullptr)
    {
        ImGui::LoadIniSettingsFromMemory(ini_data->c_str(), ini_data->size());
    }
    place_windows_by_layout();
    // Marked dirty so ImGui saves the new state; SettingsLoaded stays as it is, or ImGui would read the old ini file
    // again.
    ImGui::MarkIniSettingsDirty();

    if(request.is_default)
    {
        APPLOG_INFO("The layout was reset to the default.");
    }
    else
    {
        APPLOG_INFO("The layout '{}' was loaded.", request.name);
    }
}

void layout_manager::delete_preset(const std::string& name)
{
    auto it = presets_.find(name);
    if(it == presets_.end())
    {
        return;
    }

    presets_.erase(it);
    delete_preset_from_disk(name);

    APPLOG_INFO("The layout '{}' was deleted.", name);
}

void layout_manager::reset_to_default()
{
    requested_layout_ = layout_request{{}, true};
}

auto layout_manager::get_preset_names() const -> std::vector<std::string>
{
    std::vector<std::string> names;
    names.reserve(presets_.size());
    for(const auto& [name, data] : presets_)
    {
        names.push_back(name);
    }
    return names;
}

auto layout_manager::has_preset(const std::string& name) const -> bool
{
    return presets_.contains(name);
}

auto layout_manager::find_preset(const std::string& name) const -> const std::string*
{
    auto it = presets_.find(name);
    return it != presets_.end() ? &it->second : nullptr;
}

auto layout_manager::get_layouts_directory() const -> const fs::path&
{
    return layouts_directory_;
}

void layout_manager::load_presets_from_disk()
{
    fs::error_code err;
    if(!fs::exists(layouts_directory_, err))
    {
        return;
    }

    for(const auto& entry : fs::directory_iterator(layouts_directory_, err))
    {
        if(!entry.is_regular_file())
        {
            continue;
        }

        const auto& path = entry.path();
        if(path.extension() != ".ini")
        {
            continue;
        }

        std::ifstream file(path.string(), std::ios::binary);
        if(!file.is_open())
        {
            continue;
        }

        std::ostringstream ss;
        ss << file.rdbuf();
        std::string data = ss.str();

        if(!data.empty())
        {
            auto name = path.stem().string();
            presets_[name] = std::move(data);
        }
    }
}

void layout_manager::save_preset_to_disk(const std::string& name, const std::string& ini_data)
{
    auto path = get_preset_path(name);

    std::ofstream file(path.string(), std::ios::binary | std::ios::trunc);
    if(!file.is_open())
    {
        APPLOG_WARNING("The layout '{}' could not be written to the layouts folder.", name);
        return;
    }

    file.write(ini_data.data(), std::streamsize(ini_data.size()));
}

void layout_manager::delete_preset_from_disk(const std::string& name)
{
    auto path = get_preset_path(name);
    fs::error_code err;
    fs::remove(path, err);
}

auto layout_manager::get_preset_path(const std::string& name) const -> fs::path
{
    return layouts_directory_ / (name + ".ini");
}

} // namespace unravel
