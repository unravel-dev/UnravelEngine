#pragma once
#include "../panel_base.h"
#include "content_browser_item.h"
#include <editor/imgui/integration/imgui.h>
#include <filesystem/cache.hpp>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <entt/meta/meta.hpp>

#include <functional>
#include <string>
#include <vector>

namespace unravel
{
class imgui_panels;
class asset_manager;

class content_browser_panel : public panel_base
{
public:
    content_browser_panel(imgui_panels* parent, const char* name);

    void init(rtti::context& ctx);
    void deinit(rtti::context& ctx);

    void on_project_closed(rtti::context& ctx);

    void draw_ui(rtti::context& ctx) override;

    auto get_window_flags() const -> ImGuiWindowFlags override;

    /// The folder its grid shows: where the editor puts a new asset the user gave no place for. The project's data
    /// folder until the panel is first drawn.
    auto get_current_folder() const -> fs::path;
    /// Drops from @p entries those of the shown folder that the search hides.
    void remove_hidden_entries(rtti::context& ctx, std::vector<fs::path>& entries) const;

private:
    void draw(rtti::context& ctx);
    /// The folders under path as a tree; a click makes a folder the current one.
    void draw_folder_tree(rtti::context& ctx, const fs::path& path);

    /// The current folder: toolbar, asset grid, status bar.
    void draw_explorer(rtti::context& ctx, const fs::path& root_path);
    void handle_navigate_back(const fs::path& root_path);
    void draw_toolbar(rtti::context& ctx, const fs::path& root_path);
    void draw_add_dropdown(rtti::context& ctx);
    /// The way from the root to the current folder, every step a button and a drop target.
    void draw_breadcrumb(const fs::path& root_path);
    void draw_search_field();
    /// Says how the folder gets content, or that the search leaves nothing of it.
    void draw_empty_folder_hint() const;
    /// Draws the grid and returns how many entries it shows.
    auto draw_assets(rtti::context& ctx, const ImVec2& size) -> size_t;
    /// Draws one entry of the grid; returns true while its context popup is open. A double
    /// click on a folder writes it to current_path.
    auto draw_cache_entry(rtti::context& ctx,
                          const fs::directory_cache::cache_entry& cache_entry,
                          float item_size,
                          fs::path& current_path) -> bool;
    /// Sets the item up as the asset its extension names; returns false for folders, files of no
    /// asset type and sources whose compile failed without a compiled asset left.
    auto setup_known_asset_item(rtti::context& ctx, content_browser_item& item) -> bool;
    /// Sets a folder or a file of no asset type up; a double click on a folder writes it to
    /// current_path.
    void setup_path_item(rtti::context& ctx, content_browser_item& item, fs::path& current_path);
    void draw_status_bar(size_t shown_count);
    /// Indices into the cache of the entries that pass the search, all of them without one.
    auto collect_shown_entries(asset_manager& am) const -> std::vector<size_t>;
    /// Position of the entry at path among the shown entries, -1 when it is not shown.
    auto find_shown_index(const std::vector<size_t>& shown_entries, const fs::path& path) const -> int;
    /// The search matches the name, the asset type and the uid.
    auto passes_filter(asset_manager& am, const fs::directory_cache::cache_entry& cache_entry) const -> bool;

    void context_menu(rtti::context& ctx, bool use_context_item, const fs::path& target_path);
    void context_create_menu(rtti::context& ctx, const fs::path& target_path);
    void draw_import_menu_item(rtti::context& ctx, const fs::path& target_path);
    void set_cache_path(const fs::path& path);
    void handle_external_drop(rtti::context& ctx);
    void import(rtti::context& ctx, const fs::path& target_path);
    void on_import(rtti::context& ctx, const std::vector<std::string>& paths, const fs::path& target_path);
    void handle_window_empty_click(rtti::context& ctx) const;
    void draw_external_drop_overlay() const;
    
    /// Sets the item up as an asset of AssetType: thumbnail, state, type-specific summary and
    /// details, and its actions. A member template rather than a generic lambda to avoid an MSVC ICE.
    /// Returns false, with the failure set on the item, for a source whose compile failed and left no
    /// compiled asset: it is set up as a file.
    template<typename AssetType>
    auto setup_asset_item(rtti::context& ctx, content_browser_item& item) -> bool;

    /// What every entry does with entry, the object it is selected as: selecting it, a range up to it with Shift held,
    /// deleting it with what is selected beside it, and removing it unasked when its creation is canceled.
    template<typename EntryType>
    void setup_entry_actions(rtti::context& ctx, content_browser_item& item, const EntryType& entry);
    /// Renaming keeps the extension, and the class name of a C# script in step with its file.
    void setup_rename_handler(content_browser_item& item);
    /// Select all, and delete and duplicate for the entries selected in the folder shown, by their shortcuts.
    void handle_shortcuts(rtti::context& ctx);
    /// What the shown entries are selected as, in their order: an asset's handle, or the path of a folder or of a file
    /// without one.
    auto collect_shown_objects(rtti::context& ctx) const -> std::vector<entt::meta_any>;

    fs::directory_cache cache_;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);

    ImGuiTextFilter filter_;
    fs::path root_;
    int refresh_{};
    float scale_ = 0.5f;

    /// The entry a focus request asked to show, scrolled to the next time its folder is drawn.
    fs::path reveal_path_;

    /// The entries the grid shows this frame, as indices into the cache.
    std::vector<size_t> shown_entries_;

    imgui_panels* parent_{};

};
} // namespace unravel
