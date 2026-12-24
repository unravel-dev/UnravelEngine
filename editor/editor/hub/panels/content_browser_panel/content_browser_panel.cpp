#include "content_browser_panel.h"
#include <engine/rendering/render_texture.h>
#include <editor/events.h>
#include <editor/system/project_manager.h>
#include "../panel.h"
#include "../panel_hint.h"
#include "../panel_toolbar.h"
#include "../panels_defs.h"
#include "filesystem/filesystem.h"
#include "imgui_widgets/utils.h"
#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/thumbnail_manager.h>
#include <editor/assets/asset_actions.h>
#include <editor/assets/asset_watcher.h>
#include <editor/assets/browser_asset_types.h>
#include <editor/assets/package_actions.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/imgui/integration/imgui_messagebox.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <editor/system/project_manager.h>
#include <editor/shortcuts.h>
#include <engine/animation/animation.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/physics/physics_material.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/ui/ui_tree.hpp>
#include <engine/meta/ui/style_sheet.hpp>
#include <engine/physics/physics_material.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/animation/animation_controller.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_graph/particle_material.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/font.h>
#include <engine/ui/ui_tree.h>
#include <engine/ui/style_sheet.h>
#include <engine/rendering/renderer.h>
#include <engine/scripting/script.h>

#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/engine.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/assets/impl/asset_writer.h>

#include <filedialog/filedialog.h>
#include <filesystem/watcher.h>
#include <algorithm>
#include <cctype>
#include <hpp/filesystem.hpp>
#include <fstream>
#include <regex>
#include <sstream>
#include <string_utils/utils.h>
#include <utility>
#include <hpp/utility.hpp>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <imgui/imgui_internal.h>
#include <imgui_widgets/imcoolbar.h>
#include <logging/logging.h>
#include <subprocess/subprocess.hpp>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>

namespace unravel
{
using namespace std::literals;
namespace
{
constexpr float CONTENT_SEARCH_FIELD_WIDTH = 220.0f;
constexpr float CONTENT_SEARCH_FIELD_MIN_WIDTH = 70.0f;
constexpr float CONTENT_SCALE_SLIDER_WIDTH = 100.0f;
/// Side of a grid item at scale 1, in frame heights.
constexpr float CONTENT_ITEM_SIZE_IN_FRAMES = 6.0f;
/// How long a toast stays that says what went wrong or was left out.
constexpr int CONTENT_NOTE_TOAST_MS = 6000;

fs::path pending_rename;
/// A folder whose context menu asked for Export as Package: the panel opens the export once the grid is drawn.
fs::path pending_package_export;

auto process_drag_drop_source(const gfx::texture::ptr& preview, const fs::path& absolute_path) -> bool
{
    if(ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
    {
        const auto filename = absolute_path.filename();
        const std::string extension = filename.has_extension() ? filename.extension().string() : "folder";
        const std::string id = absolute_path.string();
        const std::string strfilename = filename.string();
        ImVec2 item_size = {64, 64};
        ImVec2 texture_size = ImGui::GetSize(preview);
        texture_size = ImMax(texture_size, item_size);

        ImGui::ContentItem citem{};
        citem.texId = ImGui::ToId(preview);
        citem.name = strfilename.c_str();
        citem.texture_size = texture_size;
        citem.image_size = item_size;

        ImGui::ContentButtonItem(citem);
        const size_t count = editor_actions::get_action_entries(engine::context(), absolute_path).size();
        if(count > 1)
        {
            ImGui::TextDisabled("and %d more", int(count - 1));
        }

        ImGui::SetDragDropPayload(extension.c_str(), id.data(), id.size());
        ImGui::EndDragDropSource();
        return true;
    }

    return false;
}

/// Moves files and folders into the folder. One that is there already stays, and so does the folder itself.
void move_entries_into(const std::vector<fs::path>& entries, const fs::path& folder)
{
    std::vector<std::string> errors;
    for(const auto& entry : entries)
    {
        const fs::path target = folder / entry.filename();
        std::string error;
        if(entry != target && entry != folder && !asset_actions::rename_entry(entry, target, &error))
        {
            errors.push_back(error);
        }
    }
    if(!errors.empty())
    {
        const std::string others = errors.size() > 1 ? fmt::format("\nAnd {} more.", errors.size() - 1) : std::string{};
        ImGui::PushNotification(
            ImGuiToast(ImGuiToastType_Error, CONTENT_NOTE_TOAST_MS, "%s%s", errors.front().c_str(), others.c_str()));
    }
}

void process_drag_drop_target(const fs::path& absolute_path)
{
    if(ImGui::BeginDragDropTarget())
    {
        if(ImGui::IsDragDropPayloadBeingAccepted())
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        else
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
        }

        fs::error_code err;
        if(fs::is_directory(absolute_path, err))
        {
            static const auto types = ex::get_all_formats();

            const auto process_drop = [&absolute_path](const std::string& type)
            {
                auto payload = ImGui::AcceptDragDropPayload(type.c_str());
                if(payload != nullptr)
                {
                    std::string data(reinterpret_cast<const char*>(payload->Data), std::size_t(payload->DataSize));
                    move_entries_into(editor_actions::get_action_entries(engine::context(), data), absolute_path);
                }
                return payload;
            };

            for(const auto& asset_set : types)
            {
                for(const auto& type : asset_set)
                {
                    if(process_drop(type) != nullptr)
                    {
                        break;
                    }
                }
            }
            {
                process_drop("folder");
            }
            {
                {
                    auto payload = ImGui::AcceptDragDropPayload("entity");
                    if(payload != nullptr)
                    {
                        entt::handle dropped{};
                        std::memcpy(&dropped, payload->Data, size_t(payload->DataSize));
                        auto& ctx = engine::context();
                        for(const auto& entity : editor_actions::get_dragged_entities(ctx, dropped))
                        {
                            const auto& tag = entity.get<tag_component>();
                            const auto prefab_path = absolute_path / fs::path(tag.name + ".pfb").make_preferred();
                            editor_actions::save_entity_as_prefab(ctx, entity, prefab_path, true);
                        }
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
}

/// The tooltip section of an asset an import writes: where it comes from and what a reimport does to it.
void collect_generated_details(const asset_actions::generated_status& status, content_item_sections& sections)
{
    if(!status.is_generated)
    {
        return;
    }
    content_item_section section{"Import"};
    section.add("Source", status.source_name.empty() ? "No longer in the project" : status.source_name);
    section.add("On Reimport", status.is_edited ? "Kept as edited" : "Rewritten until edited");
    sections.push_back(std::move(section));
}

// A unity build merges the anonymous namespaces of the editor's sources; the grid entry helpers' own
// namespace keeps their generic names from clashing.
namespace browser_entry
{
/// A second press this soon after a double click on the same entry is not a click.
constexpr float DOUBLE_CLICK_TIMEOUT = 0.5f;
constexpr float RENAME_FIELD_WIDTH = 150.0f;

/// Bytes of a file name's field, the closing zero included: as many as a file system allows in one name.
constexpr size_t NAME_CAPACITY = 256;
using name_buffer_t = std::array<char, NAME_CAPACITY>;

/// What the user did to a grid entry this frame.
enum class entry_action
{
    none,
    clicked,
    double_clicked,
    renamed,
    deleted,
    canceled,
    duplicate,
};

/// What happened to one grid entry while it was drawn, acted on once it is through.
struct entry_interaction
{
    entry_action action{entry_action::none};
    bool open_rename_menu{};
    bool is_popup_opened{};
};

/// The label an entry is selected with, e.g. "crate (Mesh)".
auto get_selection_label(const content_browser_item& item) -> std::string
{
    return fmt::format("{} ({})", item.entry.stem, item.type);
}

/// The rename shortcut of the active entry, and the rename a just created entry starts with.
void read_rename_shortcut(const content_browser_item& item,
                          bool is_editing_label_after_create,
                          entry_interaction& interaction)
{
    const bool is_shortcut_pressed = item.is_active && !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused() &&
                                     ImGui::IsKeyPressed(shortcuts::rename_item);
    if(is_shortcut_pressed || is_editing_label_after_create)
    {
        interaction.open_rename_menu = true;
    }
}

/// Turns presses on the card drawn last, double clicks and keyboard navigation into the entry's
/// action.
void read_entry_clicks(const content_browser_item& item, bool is_card_pressed, entry_interaction& interaction)
{
    // The release of a double click's second press also reports a press; it is ignored for a
    // moment so the double click's action is not followed by a click.
    static ImGuiID last_double_clicked_id = 0;
    static float last_double_click_time = -1.0f;
    const ImGuiID current_id = ImGui::GetID(item.entry.stem.c_str());
    const auto current_time = float(ImGui::GetTime());
    const bool was_just_double_clicked = last_double_clicked_id == current_id &&
                                         current_time - last_double_click_time < DOUBLE_CLICK_TIMEOUT;
    if(ImGui::IsItemDoubleClicked(ImGuiMouseButton_Left))
    {
        last_double_clicked_id = current_id;
        last_double_click_time = current_time;
        interaction.action = entry_action::double_clicked;
    }
    else if(is_card_pressed && !was_just_double_clicked)
    {
        interaction.action = entry_action::clicked;
    }
    if(!ImGui::IsItemFocused())
    {
        return;
    }
    // Keyboard navigation selects the entry it lands on.
    if(ImGui::IsItemFocusChanged() && !item.is_selected)
    {
        interaction.action = entry_action::clicked;
    }
    if(ImGui::IsKeyPressed(shortcuts::item_action) || ImGui::IsKeyPressed(shortcuts::item_action_alt))
    {
        interaction.action = entry_action::double_clicked;
    }
    if(ImGui::IsKeyPressed(shortcuts::item_cancel))
    {
        interaction.action = entry_action::none;
    }
}

/// Puts the paths of the entries on the clipboard as the project names them, a line each.
void copy_entry_paths(const std::vector<fs::path>& entries)
{
    std::string text;
    for(const auto& entry : entries)
    {
        text += (text.empty() ? "" : "\n") + fs::convert_to_protocol(entry).generic_string();
    }
    ImGui::SetClipboardText(text.c_str());
}

/// The entry's right-click menu: the items of its type (@p draw_type_items), then show in the explorer, copy the
/// path, reimport, rename, duplicate and delete. With several entries selected it acts on them all, and what is for one
/// entry is not offered.
void draw_entry_context_menu(const fs::path& absolute_path,
                             const content_browser_item::draw_menu_items_t& draw_type_items,
                             entry_interaction& interaction)
{
    if(!ImGui::BeginPopupContextItem("ENTRY_CONTEXT_MENU"))
    {
        return;
    }
    interaction.is_popup_opened = true;
    {
        ImGui::ContextMenuStyleScope style_scope;
        const auto entries = editor_actions::get_action_entries(engine::context(), absolute_path);
        const bool is_single = entries.size() == 1;
        if(!is_single)
        {
            ImGui::TextDisabled("%d selected", int(entries.size()));
            ImGui::Separator();
        }
        else if(draw_type_items)
        {
            draw_type_items();
            ImGui::Separator();
        }
        if(ImGui::MenuItemIcon(ICON_MDI_FOLDER_OPEN, "Open in Explorer"))
        {
            fs::show_in_graphical_env(absolute_path);
        }
        if(ImGui::MenuItemIcon(ICON_MDI_LINK, "Copy Path"))
        {
            copy_entry_paths(entries);
        }
        const bool can_reimport_any = std::any_of(entries.begin(),
                                                  entries.end(),
                                                  [](const fs::path& entry)
                                                  {
                                                      return asset_actions::can_reimport(entry);
                                                  });
        if(ImGui::MenuItemIcon(ICON_MDI_REFRESH, "Reimport", nullptr, can_reimport_any))
        {
            for(const auto& entry : entries)
            {
                if(asset_actions::can_reimport(entry))
                {
                    asset_actions::reimport_path(entry);
                }
            }
        }
        fs::error_code err;
        if(is_single && fs::is_directory(absolute_path, err) && ImGui::MenuItemIcon(ICON_MDI_PACKAGE_UP, "Export as Package..."))
        {
            pending_package_export = absolute_path;
        }
        ImGui::Separator();
        if(ImGui::MenuItemIcon(ICON_MDI_PENCIL, "Rename", ImGui::GetKeyName(shortcuts::rename_item), is_single))
        {
            interaction.open_rename_menu = true;
            ImGui::CloseCurrentPopup();
        }
        if(ImGui::MenuItemIcon(ICON_MDI_CONTENT_COPY,
                               "Duplicate",
                               ImGui::GetKeyCombinationName(shortcuts::duplicate_item).c_str()))
        {
            interaction.action = entry_action::duplicate;
            ImGui::CloseCurrentPopup();
        }
        if(ImGui::MenuItemIcon(ICON_MDI_DELETE, "Delete", ImGui::GetKeyName(shortcuts::delete_item)))
        {
            interaction.action = entry_action::deleted;
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndPopup();
}

/// The rename field, opened at popup_pos (under the card) and centered on it when wider; Enter
/// renames, and Escape on a just created entry cancels its creation.
void draw_entry_rename_popup(const content_browser_item& item,
                             ImVec2 popup_pos,
                             bool is_editing_label_after_create,
                             name_buffer_t& name_buffer,
                             entry_interaction& interaction)
{
    if(interaction.open_rename_menu)
    {
        ImGui::OpenPopup("ENTRY_RENAME_MENU");
        const float field_with_padding = RENAME_FIELD_WIDTH + ImGui::GetStyle().WindowPadding.x * 2.0f;
        if(item.size < field_with_padding)
        {
            popup_pos.x -= (field_with_padding - item.size) * 0.5f;
        }
        ImGui::SetNextWindowPos(popup_pos);
    }
    if(!ImGui::BeginPopup("ENTRY_RENAME_MENU"))
    {
        return;
    }
    interaction.is_popup_opened = true;
    if(interaction.open_rename_menu)
    {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::PushItemWidth(RENAME_FIELD_WIDTH);
    if(ImGui::InputTextWidget("##NAME",
                              name_buffer,
                              false,
                              ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
    {
        interaction.action = entry_action::renamed;
        ImGui::CloseCurrentPopup();
    }
    if(interaction.open_rename_menu)
    {
        ImGui::ActivateItemByID(ImGui::GetItemID());
    }
    if(is_editing_label_after_create && ImGui::IsItemKeyPressed(shortcuts::item_cancel))
    {
        interaction.action = entry_action::canceled;
    }
    ImGui::PopItemWidth();
    ImGui::EndPopup();
}

/// Duplicates entries and says what was not copied. The failure itself is logged where it happens.
void duplicate_entries(const std::vector<fs::path>& paths)
{
    for(const auto& result : asset_actions::duplicate_entries(engine::context(), paths))
    {
        if(!result.error.empty())
        {
            ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error, CONTENT_NOTE_TOAST_MS, "%s", result.error.c_str()));
        }
        else if(!result.left_out_scripts.empty())
        {
            ImGui::PushNotification(ImGuiToast(ImGuiToastType_Info,
                                               CONTENT_NOTE_TOAST_MS,
                                               "The scripts of the folder were not copied (%d), because a copy would "
                                               "define their types a second time.",
                                               int(result.left_out_scripts.size())));
        }
    }
}

/// Runs the entry's action once its card, menu and popups are drawn.
void apply_entry_action(const content_browser_item& item, entry_action action, const std::string& typed_name)
{
    if(action != entry_action::none)
    {
        pending_rename.clear();
    }
    const auto run = [](const content_browser_item::on_action_t& callback)
    {
        if(callback)
        {
            callback();
        }
    };
    switch(action)
    {
        case entry_action::clicked:
            run(item.on_click);
            break;
        case entry_action::double_clicked:
            run(item.on_double_click);
            break;
        case entry_action::renamed:
            if(item.on_rename && !typed_name.empty() && typed_name != item.entry.stem)
            {
                item.on_rename(typed_name);
            }
            break;
        case entry_action::deleted:
            run(item.on_delete);
            break;
        case entry_action::duplicate:
            duplicate_entries(editor_actions::get_action_entries(engine::context(), item.entry.entry.path()));
            break;
        case entry_action::canceled:
            run(item.on_cancel);
            break;
        default:
            break;
    }
}

/// Draws one grid entry and acts on what the user did to it; returns true while one of its
/// popups is open.
auto draw_item(const content_browser_item& item) -> bool
{
    const auto& absolute_path = item.entry.entry.path();
    entry_interaction interaction;
    ImGui::PushID(item.entry.stem.c_str());
    const bool is_editing_label_after_create = pending_rename == absolute_path;
    read_rename_shortcut(item, is_editing_label_after_create, interaction);
    const ImVec2 card_pos = ImGui::GetCursorScreenPos();
    const bool is_card_pressed = draw_content_card(item);
    const ImVec2 rename_pos(card_pos.x, card_pos.y + ImGui::GetItemRectSize().y);
    // The card draws its own hover and selection, so the outline only highlights the active card.
    ImGui::DrawItemActivityOutline(ImGui::OutlineFlags_WhenActive | ImGui::OutlineFlags_HighlightActive);
    read_entry_clicks(item, is_card_pressed, interaction);
    if(item.on_double_click && ImGui::IsItemHovered())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    draw_content_tooltip(item);
    draw_entry_context_menu(absolute_path, item.draw_type_menu_items, interaction);
    auto name_buffer = ImGui::CreateInputTextBuffer<NAME_CAPACITY>(item.entry.stem);
    draw_entry_rename_popup(item, rename_pos, is_editing_label_after_create, name_buffer, interaction);
    if(item.is_loading)
    {
        interaction.action = entry_action::none;
    }
    if(interaction.open_rename_menu && item.on_click)
    {
        item.on_click();
    }
    apply_entry_action(item, interaction.action, std::string(name_buffer.data()));
    if(!process_drag_drop_source(item.icon, absolute_path))
    {
        process_drag_drop_target(absolute_path);
    }
    ImGui::PopID();
    return interaction.is_popup_opened;
}
} // namespace browser_entry

// The delete dialog and the trash menu, in a namespace of their own for the unity build.
namespace browser_trash
{
/// How many entries the delete dialog and a trash batch's tooltip list before "And N more.".
constexpr size_t LISTED_ENTRIES = 8;
/// How many of the newest trash batches Restore From Trash offers.
constexpr size_t LISTED_BATCHES = 20;
constexpr int DONE_TOAST_MS = 2000;

void show_error(const std::string& error)
{
    APPLOG_ERROR("{}", error);
    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error, CONTENT_NOTE_TOAST_MS, "%s", error.c_str()));
}

/// The lines of a list, at most LISTED_ENTRIES of them, then how many more there are.
auto make_listing(const std::vector<std::string>& lines) -> std::string
{
    std::string listing;
    for(size_t i = 0; i < lines.size() && i < LISTED_ENTRIES; ++i)
    {
        listing += lines[i] + "\n";
    }
    if(lines.size() > LISTED_ENTRIES)
    {
        listing += fmt::format("And {} more.\n", lines.size() - LISTED_ENTRIES);
    }
    return listing;
}

auto make_delete_title(const std::vector<fs::path>& paths) -> std::string
{
    return paths.size() == 1 ? fmt::format("Delete {}?", paths.front().filename().string())
                             : fmt::format("Delete {} entries?", paths.size());
}

auto make_delete_message(const std::vector<fs::path>& paths) -> std::string
{
    std::vector<std::string> lines;
    for(const auto& path : paths)
    {
        lines.push_back(fs::convert_to_protocol(path).generic_string());
    }
    const char* pronoun = paths.size() == 1 ? "it" : "them";
    return make_listing(lines) +
           fmt::format("\nMove to Trash keeps {0} in the project's trash, and Restore From Trash in the Content "
                       "Browser's right-click menu brings {0} back. Delete Permanently cannot be undone.",
                       pronoun);
}

void move_entries_to_trash(const std::vector<fs::path>& paths)
{
    std::string batch;
    std::string error;
    if(!asset_actions::move_to_trash(paths, batch, &error))
    {
        show_error(error);
    }
}

void delete_entries_permanently(const std::vector<fs::path>& paths)
{
    for(const auto& path : paths)
    {
        fs::error_code err;
        fs::remove_all(path, err);
        if(err)
        {
            show_error(fmt::format("Could not delete {}: {}.", fs::convert_to_protocol(path).generic_string(),
                                   err.message()));
        }
    }
}

/// Asks whether to delete the entries, and deletes them the way the user picks.
void confirm_delete(rtti::context& ctx, const std::vector<fs::path>& paths)
{
    if(paths.empty())
    {
        return;
    }
    ImBox::ShowTrashConfirmation(make_delete_title(paths),
                                 make_delete_message(paths),
                                 [&ctx, paths](ImBox::ModalResult result)
                                 {
                                     if(result == ImBox::ModalResult::MoveToTrash)
                                     {
                                         move_entries_to_trash(paths);
                                     }
                                     else if(result == ImBox::ModalResult::DeletePermanently)
                                     {
                                         delete_entries_permanently(paths);
                                     }
                                     else
                                     {
                                         return;
                                     }
                                     editor_actions::unselect_entries(ctx, paths);
                                 });
}

/// "2026-12-13 14:03:22" of a batch move_to_trash named yyyymmdd-hhmmss-mmm; any other name as it is.
auto get_batch_time(const std::string& batch) -> std::string
{
    const auto is_digits = [&](size_t from, size_t count)
    {
        return std::all_of(batch.begin() + std::ptrdiff_t(from),
                           batch.begin() + std::ptrdiff_t(from + count),
                           [](char c)
                           {
                               return std::isdigit(static_cast<unsigned char>(c)) != 0;
                           });
    };
    const bool is_timed = batch.size() >= 15 && batch[8] == '-' && is_digits(0, 8) && is_digits(9, 6);
    if(!is_timed)
    {
        return batch;
    }
    return fmt::format("{}-{}-{} {}:{}:{}",
                       batch.substr(0, 4),
                       batch.substr(4, 2),
                       batch.substr(6, 2),
                       batch.substr(9, 2),
                       batch.substr(11, 2),
                       batch.substr(13, 2));
}

/// "rock.mat and 2 more" of what a trash batch holds.
auto get_batch_summary(const std::vector<fs::path>& entries) -> std::string
{
    if(entries.empty())
    {
        return "nothing";
    }
    const auto first = entries.front().filename().string();
    return entries.size() == 1 ? first : fmt::format("{} and {} more", first, entries.size() - 1);
}

auto make_batch_tooltip(const std::vector<fs::path>& entries) -> std::string
{
    std::vector<std::string> lines;
    for(const auto& entry : entries)
    {
        lines.push_back("app:/data/" + entry.generic_string());
    }
    return "Moves these back into the data folder with their ids, so references to them work again.\n\n" +
           make_listing(lines);
}

void restore_batch(const std::string& batch, const std::string& summary)
{
    std::vector<fs::path> restored;
    std::string error;
    if(!asset_actions::restore_from_trash(batch, restored, &error))
    {
        show_error(error);
        return;
    }
    const auto done = fmt::format("Restored {} from the trash.", summary);
    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Success, DONE_TOAST_MS, "%s", done.c_str()));
}

/// The newest batches, each named for when it was deleted and what it holds; a click restores it.
void draw_batches(const std::vector<std::string>& batches)
{
    for(size_t i = 0; i < batches.size() && i < LISTED_BATCHES; ++i)
    {
        const auto& batch = batches[i];
        const auto entries = asset_actions::list_trash_batch_entries(batch);
        const auto summary = get_batch_summary(entries);
        const auto label = fmt::format("{} - {}##{}", get_batch_time(batch), summary, batch);
        if(ImGui::MenuItem(label.c_str()))
        {
            restore_batch(batch, summary);
        }
        ImGui::SetItemTooltipEx("%s", make_batch_tooltip(entries).c_str());
    }
    if(batches.size() > LISTED_BATCHES)
    {
        const auto older = fmt::format("{} older batches are not listed.", batches.size() - LISTED_BATCHES);
        ImGui::TextDisabled("%s", older.c_str());
    }
}

void prompt_empty_trash(size_t batch_count)
{
    const auto message =
        batch_count == 1
            ? std::string("The trash holds one batch of deleted entries. Emptying it deletes them permanently, "
                          "which cannot be undone.")
            : fmt::format("The trash holds {} batches of deleted entries. Emptying it deletes them permanently, "
                          "which cannot be undone.",
                          batch_count);
    ImBox::ShowDeleteConfirmation("Empty the trash?",
                                  message,
                                  [](ImBox::ModalResult result)
                                  {
                                      std::string error;
                                      if(result == ImBox::ModalResult::Delete && !asset_actions::empty_trash(&error))
                                      {
                                          show_error(error);
                                      }
                                  });
}

/// Restore From Trash, with the trash's newest batches, and Empty Trash.
void draw_trash_menu()
{
    const auto batches = asset_actions::list_trash_batches();
    const bool has_batches = !batches.empty();
    if(ImGui::BeginMenuIcon(ICON_MDI_DELETE_RESTORE, "Restore From Trash", has_batches))
    {
        draw_batches(batches);
        ImGui::EndMenu();
    }
    if(ImGui::MenuItemIcon(ICON_MDI_DELETE_FOREVER, "Empty Trash...", nullptr, has_batches))
    {
        prompt_empty_trash(batches.size());
    }
}
} // namespace browser_trash

// The question about files an import replaces, in a namespace of its own for the unity build.
namespace browser_import
{
auto make_replace_title(const std::vector<fs::path>& existing) -> std::string
{
    return existing.size() == 1 ? fmt::format("Replace {}?", existing.front().filename().string())
                                : fmt::format("Replace {} files?", existing.size());
}

auto make_replace_message(const std::vector<fs::path>& existing) -> std::string
{
    std::vector<std::string> lines;
    for(const auto& path : existing)
    {
        lines.push_back(fs::convert_to_protocol(path).generic_string());
    }
    return browser_trash::make_listing(lines) +
           fmt::format("\n{} in the project already. Replace keeps the ids, so references stay, and moves the old files "
                       "to the project's trash. Skip Existing imports only the files that are new.",
                       existing.size() == 1 ? "This file is" : "These files are");
}

/// Copies @p files into @p target_path, asking first when files of the project would be replaced.
void import_files(rtti::context& ctx, const std::vector<std::string>& files, const fs::path& target_path)
{
    const auto existing =
        editor_actions::collect_overwritten_files(editor_actions::resolve_import_items(files, target_path));
    if(existing.empty())
    {
        editor_actions::import_files(ctx, files, target_path);
        return;
    }
    ImBox::ShowReplaceConfirmation(make_replace_title(existing),
                                   make_replace_message(existing),
                                   [&ctx, files, target_path](ImBox::ModalResult result)
                                   {
                                       if(result == ImBox::ModalResult::Replace)
                                       {
                                           editor_actions::import_files(ctx, files, target_path);
                                       }
                                       else if(result == ImBox::ModalResult::SkipExisting)
                                       {
                                           editor_actions::import_files(ctx, files, target_path, true, import_existing::skip);
                                       }
                                   });
}
} // namespace browser_import

// Make Destructible of a model's right-click menu, in a namespace of its own for the unity build.
namespace browser_destructible
{
/// Makes a Destructible of @p model beside it, which cuts the model when it compiles, and selects it, so the Inspector
/// shows how it is cut.
void make_for_model(rtti::context& ctx, const asset_handle<mesh>& model)
{
    const auto path = asset_actions::get_destructible_path_for_model(fs::resolve_protocol(model.id()));
    const auto created = asset_actions::create_destructible(ctx, path, model);
    if(!created)
    {
        browser_trash::show_error(fmt::format("The Destructible {} could not be saved.", path.generic_string()));
        return;
    }
    auto& em = ctx.get_cached<editing_manager>();
    em.select(created,
              editing_manager::select_mode::normal,
              fmt::format("{} ({})", path.stem().string(), ex::get_type<destructible>()));
    em.focus_path(path);
}

/// The Make Destructible item of @p model's right-click menu; disabled for a model outside the project, beside which
/// nothing is written.
void draw_make_item(rtti::context& ctx, const asset_handle<mesh>& model)
{
    const bool is_project_model = asset_actions::is_project_asset(model.id());
    const bool is_pressed =
        ImGui::MenuItemIcon(ICON_MDI_PUZZLE_OUTLINE, "Make Destructible", nullptr, is_project_model);
    ImGui::SetItemTooltipEx("%s",
                            is_project_model
                                ? "Makes a Destructible beside the model that cuts it into pieces when it compiles, "
                                  "and selects it so the Inspector shows how it is cut."
                                : "The model is not one of the project's, so nothing is written beside it. Create a "
                                  "Destructible in the project's folders and pick this model as its Model.");
    if(is_pressed)
    {
        make_for_model(ctx, model);
    }
}
} // namespace browser_destructible

} // namespace
content_browser_panel::content_browser_panel(imgui_panels* parent, const char* name) : panel_base(name), parent_(parent)
{
}
void content_browser_panel::init(rtti::context& ctx)
{
    auto& ui_ev = ctx.get_cached<ui_events>();
    ui_ev.on_close_project.connect(sentinel_, 100, this, &content_browser_panel::on_project_closed);
}

void content_browser_panel::on_project_closed(rtti::context& /*ctx*/)
{
    cache_.clear();
    root_.clear();
}

void content_browser_panel::deinit(rtti::context& ctx)
{
    filter_ = {};
}

auto content_browser_panel::get_window_flags() const -> ImGuiWindowFlags
{
    return 0;
}

void content_browser_panel::draw_ui(rtti::context& ctx)
{
    draw(ctx);
    handle_external_drop(ctx);
}

void content_browser_panel::handle_external_drop(rtti::context& ctx)
{
    if(!parent_->get_external_drop_in_progress())
    {
        const auto& files = parent_->get_external_drop_files();
        if(!files.empty())
        {
            on_import(ctx, files, cache_.get_path());

            parent_->clear_external_drop_files();
        }
    }
}

void content_browser_panel::draw(rtti::context& ctx)
{
    auto& pm = ctx.get_cached<project_manager>();
    if(!pm.has_open_project())
    {
        if(!cache_.get_path().empty())
        {
            on_project_closed(ctx);
        }
        return;
    }

    auto& em = ctx.get_cached<editing_manager>();

    if(!pending_package_export.empty())
    {
        parent_->get_packages_panel().open_export(ctx, fs::convert_to_protocol(pending_package_export).generic_string());
        pending_package_export.clear();
    }

    const auto root_path = fs::resolve_protocol("app:/data");

    fs::error_code err;
    if(root_ != root_path || !fs::exists(cache_.get_path(), err))
    {
        root_ = root_path;
        set_cache_path(root_);
    }

    if(!em.focused_data.focus_path.empty())
    {
        reveal_path_ = em.focused_data.focus_path;
        set_cache_path(reveal_path_.parent_path());
        em.focused_data.focus_path.clear();
    }

    auto avail = ImGui::GetContentRegionAvail();
    if(avail.x < 1.0f || avail.y < 1.0f)
    {
        return;
    }

    if(ImGui::BeginChild("DETAILS_AREA",
                         avail * ImVec2(0.15f, 1.0f),
                         ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX))
    {
        // ImGui::WindowTimeBlock block(ImGui::GetFont(ImGui::Font::Mono));

        if(fs::is_directory(root_path, err))
        {
            draw_folder_tree(ctx, root_path);
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    if(ImGui::BeginChild("EXPLORER"))
    {
        // ImGui::WindowTimeBlock block(ImGui::GetFont(ImGui::Font::Mono));
        draw_explorer(ctx, root_path);
    }
    ImGui::EndChild();

    const auto& current_path = cache_.get_path();
    process_drag_drop_target(current_path);

    if(refresh_ > 0)
    {
        refresh_--;
    }

    draw_external_drop_overlay();
}

void content_browser_panel::draw_external_drop_overlay() const
{
    if(parent_ == nullptr || !parent_->get_external_drop_in_progress())
    {
        return;
    }

    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if(window == nullptr)
    {
        return;
    }

    const ImRect bounds(window->InnerRect.Min, window->InnerRect.Max);


    if(bounds.GetWidth() < 1.0f || bounds.GetHeight() < 1.0f)
    {
        return;
    }

    // Foreground draw list renders above all panel children without affecting layout/scroll.
    ImDrawList* draw_list = ImGui::GetForegroundDrawList(window->Viewport);
    draw_list->PushClipRect(bounds.Min, bounds.Max, true);

    draw_list->AddRectFilled(bounds.Min,
                             bounds.Max,
                             ImGui::GetColorU32(ImGuiCol_ModalWindowDimBg, 0.72f));

    const ImU32 border_color = ImGui::GetColorU32(ImGuiCol_ButtonActive, 0.95f);
    draw_list->AddRect(bounds.Min, bounds.Max, border_color, 0.0f, 0, 2.0f);

    const char* headline = ICON_MDI_IMPORT "  Drop to import";
    const std::string folder_line = fmt::format("Import into: {}", cache_.get_path().generic_string());
    const char* hint = "Release to add files to this folder";

    ImFont* headline_font = ImGui::GetFont(ImGui::Font::Bold);
    if(headline_font == nullptr)
    {
        headline_font = ImGui::GetFont();
    }
    ImFont* body_font = ImGui::GetFont();

    constexpr float card_padding = 28.0f;
    constexpr float line_spacing = 10.0f;

    const float headline_font_size = headline_font->LegacySize * 1.65f;
    const float body_font_size = body_font->LegacySize * 1.5f;

    const ImVec2 headline_size = headline_font->CalcTextSizeA(headline_font_size, FLT_MAX, 0.0f, headline);
    const ImVec2 folder_size = body_font->CalcTextSizeA(body_font_size, FLT_MAX, 0.0f, folder_line.c_str());
    const ImVec2 hint_size = body_font->CalcTextSizeA(body_font_size, FLT_MAX, 0.0f, hint);

    const float card_width =
        std::max({headline_size.x, folder_size.x, hint_size.x}) + card_padding * 2.0f;
    const float card_height =
        headline_size.y + folder_size.y + hint_size.y + line_spacing * 2.0f + card_padding * 2.0f;

    const ImVec2 center = bounds.GetCenter();
    const ImVec2 card_min(center.x - card_width * 0.5f, center.y - card_height * 0.5f);
    const ImVec2 card_max(center.x + card_width * 0.5f, center.y + card_height * 0.5f);

    draw_list->AddRectFilled(card_min, card_max, ImGui::GetColorU32(ImGuiCol_PopupBg, 0.98f), 8.0f);
    draw_list->AddRect(card_min, card_max, border_color, 8.0f, 0, 1.5f);

    ImVec2 text_pos(card_min.x + card_padding, card_min.y + card_padding);
    draw_list->AddText(headline_font,
                       headline_font_size,
                       text_pos,
                       ImGui::GetColorU32(ImGuiCol_Text),
                       headline);

    text_pos.y += headline_size.y + line_spacing;
    draw_list->AddText(body_font,
                       body_font_size,
                       text_pos,
                       ImGui::GetColorU32(ImGuiCol_TextDisabled),
                       folder_line.c_str());

    text_pos.y += folder_size.y + line_spacing;
    draw_list->AddText(body_font,
                       body_font_size,
                       text_pos,
                       ImGui::GetColorU32(ImGuiCol_TextDisabled),
                       hint);

    draw_list->PopClipRect();
}

void content_browser_panel::draw_folder_tree(rtti::context& ctx, const fs::path& path)
{
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth;
    const auto& selected_path = cache_.get_path();
    if(selected_path == path)
    {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    if(refresh_ > 0 && (path == selected_path || fs::is_any_parent_path(path, selected_path)))
    {
        ImGui::SetNextItemOpen(true);
    }
    // The id is the name alone, so the icon can follow the open state without changing it.
    const std::string name = path.stem().generic_string();
    const std::string node_id = fmt::format("###{}", name);
    const bool was_open = ImGui::GetStateStorage()->GetInt(ImGui::GetID(node_id.c_str()), 0) != 0;
    const char* icon = was_open ? ICON_MDI_FOLDER_OPEN : ICON_MDI_FOLDER;
    const bool open = ImGui::TreeNodeEx(fmt::format("{} {}{}", icon, name, node_id).c_str(), flags);
    process_drag_drop_target(path);
    context_menu(ctx, true, path);
    const bool clicked = !ImGui::IsItemToggledOpen() && ImGui::IsItemClicked(ImGuiMouseButton_Left);
    // Keyboard navigation through the tree browses the folders as it goes.
    if(ImGui::IsItemFocused() && ImGui::IsItemFocusChanged())
    {
        set_cache_path(path);
    }
    if(open)
    {
        const fs::directory_iterator it(path);
        for(const auto& p : it)
        {
            if(fs::is_directory(p.status()))
            {
                draw_folder_tree(ctx, p.path());
            }
        }
        ImGui::TreePop();
    }
    if(clicked)
    {
        set_cache_path(path);
    }
}

void content_browser_panel::draw_explorer(rtti::context& ctx, const fs::path& root_path)
{
    handle_navigate_back(root_path);
    draw_toolbar(ctx, root_path);
    const float status_bar_height = ImGui::GetFrameHeightWithSpacing();
    const ImVec2 assets_size(0.0f, ImMax(ImGui::GetContentRegionAvail().y - status_bar_height, 1.0f));
    const size_t shown_count = draw_assets(ctx, assets_size);
    draw_status_bar(shown_count);
}

void content_browser_panel::handle_navigate_back(const fs::path& root_path)
{
    const bool is_listening = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive();
    if(!is_listening || !ImGui::IsKeyPressed(shortcuts::navigate_back))
    {
        return;
    }
    const bool is_at_root = fs::split_until(cache_.get_path(), root_path).size() <= 1;
    if(is_at_root)
    {
        return;
    }
    const fs::path parent_path = cache_.get_path().parent_path();
    if(fs::exists(parent_path) && parent_path != cache_.get_path())
    {
        set_cache_path(parent_path);
    }
}

void content_browser_panel::draw_toolbar(rtti::context& ctx, const fs::path& root_path)
{
    if(panel_toolbar::begin_strip("##content_toolbar"))
    {
        draw_add_dropdown(ctx);
        panel_toolbar::separator();
        draw_breadcrumb(root_path);
        panel_toolbar::align_right();
        draw_search_field();
    }
    panel_toolbar::end_strip();
}

void content_browser_panel::draw_add_dropdown(rtti::context& ctx)
{
    if(!panel_toolbar::begin_dropdown("##add", ICON_MDI_PLUS " Add", "Create or import assets in this folder"))
    {
        return;
    }
    {
        ImGui::ContextMenuStyleScope style_scope;
        const fs::path target_path = cache_.get_path();
        context_create_menu(ctx, target_path);
        draw_import_menu_item(ctx, target_path);
    }
    panel_toolbar::end_dropdown();
}

void content_browser_panel::draw_breadcrumb(const fs::path& root_path)
{
    const auto hierarchy = fs::split_until(cache_.get_path(), root_path);
    int step = 0;
    for(const auto& dir : hierarchy)
    {
        const bool is_root = step == 0;
        if(!is_root)
        {
            panel_toolbar::path_separator();
        }
        const std::string name = dir.filename().string();
        const std::string text = is_root ? fmt::format("{} app:/{}", ICON_MDI_HOME, name) : name;
        const std::string id = fmt::format("##step_{}", step++);
        if(panel_toolbar::button(id.c_str(), text.c_str(), nullptr))
        {
            // The steps behind this one are gone with the click.
            set_cache_path(dir);
            break;
        }
        process_drag_drop_target(dir);
    }
}

void content_browser_panel::draw_search_field()
{
    const float width =
        panel_toolbar::calc_flexible_width(CONTENT_SEARCH_FIELD_MIN_WIDTH, CONTENT_SEARCH_FIELD_WIDTH);
    panel_toolbar::begin_field(width);
    ImGui::DrawFilterWithHint(filter_, ICON_MDI_MAGNIFY " Search...", width);
    ImGui::DrawItemActivityOutline();
    panel_toolbar::end_field();
}

auto content_browser_panel::passes_filter(asset_manager& am,
                                          const fs::directory_cache::cache_entry& cache_entry) const -> bool
{
    if(filter_.PassFilter(cache_entry.stem.c_str()))
    {
        return true;
    }
    const auto& type = ex::get_type(cache_entry.extension, cache_entry.entry.is_directory());
    if(filter_.PassFilter(type.c_str()))
    {
        return true;
    }
    const auto& metadata = am.get_metadata_for_path(cache_entry.entry.path()).meta;
    return filter_.PassFilter(metadata.uid.to_string().c_str());
}

auto content_browser_panel::collect_shown_entries(asset_manager& am) const -> std::vector<size_t>
{
    std::vector<size_t> shown_entries;
    shown_entries.reserve(cache_.size());
    for(size_t index = 0; index < cache_.size(); ++index)
    {
        if(!filter_.IsActive() || passes_filter(am, cache_[index]))
        {
            shown_entries.emplace_back(index);
        }
    }
    return shown_entries;
}

auto content_browser_panel::find_shown_index(const std::vector<size_t>& shown_entries, const fs::path& path) const -> int
{
    if(path.empty())
    {
        return -1;
    }
    const auto found = std::find_if(shown_entries.begin(),
                                    shown_entries.end(),
                                    [&](size_t index)
                                    {
                                        return cache_[index].entry.path() == path;
                                    });
    return found == shown_entries.end() ? -1 : int(std::distance(shown_entries.begin(), found));
}

void content_browser_panel::draw_empty_folder_hint() const
{
    if(filter_.IsActive() && cache_.size() > 0)
    {
        panel_hint::draw_centered("No item matches", "Change the search to see the other items of this folder.");
        return;
    }
    panel_hint::draw_centered("This folder is empty",
                              "Drop files here to import them, or press Add to create an asset or import one.");
}

auto content_browser_panel::draw_assets(rtti::context& ctx, const ImVec2& size) -> size_t
{
    size_t shown_count = 0;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoSavedSettings;
    if(ImGui::BeginChild("assets_content", size, false, flags))
    {
        auto& am = ctx.get_cached<asset_manager>();
        const float item_size = ImGui::GetFrameHeight() * CONTENT_ITEM_SIZE_IN_FRAMES * scale_;
        shown_entries_ = collect_shown_entries(am);
        shown_count = shown_entries_.size();
        const int reveal_index = find_shown_index(shown_entries_, reveal_path_);
        reveal_path_.clear();
        // A double click on a folder lands here and is applied once the grid is through.
        fs::path current_path = cache_.get_path();
        bool is_popup_opened = false;
        ImGui::ItemBrowser(
            item_size,
            shown_entries_.size(),
            [&](int index)
            {
                const auto& cache_entry = cache_[shown_entries_[index]];
                is_popup_opened |= draw_cache_entry(ctx, cache_entry, item_size, current_path);
            },
            reveal_index);
        if(shown_entries_.empty())
        {
            draw_empty_folder_hint();
        }
        handle_shortcuts(ctx);
        if(!is_popup_opened)
        {
            context_menu(ctx, false, cache_.get_path());
        }
        set_cache_path(current_path);
        handle_window_empty_click(ctx);
    }
    ImGui::EndChild();
    return shown_count;
}

auto content_browser_panel::draw_cache_entry(rtti::context& ctx,
                                             const fs::directory_cache::cache_entry& cache_entry,
                                             float item_size,
                                             fs::path& current_path) -> bool
{
    content_browser_item item(cache_entry);
    item.size = item_size;
    setup_rename_handler(item);
    if(!setup_known_asset_item(ctx, item))
    {
        setup_path_item(ctx, item, current_path);
    }
    return browser_entry::draw_item(item);
}

auto content_browser_panel::setup_known_asset_item(rtti::context& ctx, content_browser_item& item) -> bool
{
    bool is_asset_type = false;
    bool is_asset_item = false;
    for_each_browser_asset_type(
        [&](auto tag)
        {
            using asset_t = typename std::decay_t<decltype(tag)>::type;
            if(!is_asset_type && ex::is_format<asset_t>(item.entry.extension))
            {
                is_asset_type = true;
                is_asset_item = setup_asset_item<asset_t>(ctx, item);
            }
        });
    return is_asset_item;
}

void content_browser_panel::setup_path_item(rtti::context& ctx, content_browser_item& item, fs::path& current_path)
{
    auto& em = ctx.get_cached<editing_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    const fs::path& entry = item.entry.entry.path();
    item.icon = tm.get_thumbnail(entry);
    item.is_selected = em.is_selected(entry);
    item.is_focused = em.is_focused(entry);
    setup_entry_actions(ctx, item, entry);
    if(item.is_folder())
    {
        item.on_double_click = [&current_path, &em, entry]()
        {
            current_path = entry;
            em.try_unselect<fs::path>();
        };
    }
    else if(entry.extension() == MATERIAL_GRAPH_FILE_EXTENSION)
    {
        item.on_double_click = [&ctx, entry]()
        {
            editor_actions::open_material_graph_file(ctx, entry.string());
        };
    }
}

void content_browser_panel::draw_status_bar(size_t shown_count)
{
    const std::string summary = filter_.IsActive() ? fmt::format("{} of {} items", shown_count, cache_.size())
                                                   : fmt::format("{} items", shown_count);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", summary.c_str());
    ImGui::SameLine();
    ImGui::AlignedItem(1.0f,
                       ImGui::GetContentRegionAvail().x,
                       CONTENT_SCALE_SLIDER_WIDTH,
                       [&]()
                       {
                           ImGui::PushItemWidth(CONTENT_SCALE_SLIDER_WIDTH);
                           ImGui::KnobSliderScalarT("##scale", &scale_, 0.5f, 1.0f);
                           ImGui::SetItemTooltipEx("%s", "Icons scale");
                           ImGui::PopItemWidth();
                       });
}

void content_browser_panel::handle_window_empty_click(rtti::context& ctx) const
{
    auto& em = ctx.get_cached<editing_manager>();
    if(ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        if(!ImGui::IsAnyItemHovered())
        {
            em.unselect();
        }
    }
}

void content_browser_panel::context_menu(rtti::context& ctx, bool use_context_item, const fs::path& target_path)
{
    const bool opened = use_context_item ? ImGui::BeginPopupContextItem()
                                         : ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight);
    if(!opened)
    {
        return;
    }

    {
        ImGui::ContextMenuStyleScope style_scope;

        set_cache_path(target_path);

        context_create_menu(ctx, target_path);


        if(ImGui::MenuItemIcon(ICON_MDI_FOLDER_OPEN, "Open in Explorer"))
        {
            fs::show_in_graphical_env(target_path);
        }


        draw_import_menu_item(ctx, target_path);

        ImGui::Separator();
        browser_trash::draw_trash_menu();
    }
    ImGui::EndPopup();
}

void content_browser_panel::draw_import_menu_item(rtti::context& ctx, const fs::path& target_path)
{
    if(ImGui::MenuItemIcon(ICON_MDI_IMPORT, "Import..."))
    {
        import(ctx, target_path);
    }
    ImGui::SetItemTooltipEx("If import asset consists of multiple files,\n"
                            "just copy paste all the files the data folder.\n"
                            "Preferably in a new folder. The importer will\n"
                            "automatically pick them up as dependencies.");
}

void content_browser_panel::context_create_menu(rtti::context& ctx, const fs::path& target_path)
{
    if(ImGui::BeginMenuIcon(ICON_MDI_PLUS, "Create"))
    {
        if(ImGui::MenuItem("Folder"))
        {
            const auto available = asset_actions::get_free_copy_path(target_path, "New Folder", {});
            fs::error_code ec;
            fs::create_directory(available, ec);

            if(!ec)
            {
                pending_rename = available;
            }
        }

        ImGui::Separator();

        if(ImGui::MenuItem("C# Script"))
        {
            if(const auto created = asset_actions::create_new_script(target_path, "NewScriptComponent"); !created.empty())
            {
                pending_rename = created;
            }
        }

        ImGui::Separator();

        if(ImGui::MenuItem(ex::get_type<material>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<material>());
            const auto available = asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<material>());

            asset_actions::create_material(ctx, available);

            {
                pending_rename = available;
            }
        }

        if(ImGui::MenuItem("Material Graph"))
        {
            const auto available =
                asset_actions::get_free_copy_path(target_path, "New Material Graph", ex::get_format<material>());
            if(asset_actions::create_material_graph(ctx, available, asset_actions::make_starter_material_graph()))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("A material made of nodes. Double-click it to edit it in the Material Graph window.");

        if(ImGui::MenuItem("Decal Material"))
        {
            const auto available =
                asset_actions::get_free_copy_path(target_path, "New Decal Material", ex::get_format<material>());
            if(asset_actions::create_material_graph(ctx, available, asset_actions::make_starter_material_graph(material_domain::decal)))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("A material a Decal component projects onto the surfaces in its box: a tinted colour map to "
                                "start from. Drag it onto a surface in the Scene view to place a decal there.");

        if(ImGui::MenuItem("Particle Material"))
        {
            const auto available =
                asset_actions::get_free_copy_path(target_path, "New Particle Material", ex::get_format<material>());
            if(asset_actions::create_material_graph(ctx, available, make_particle_material_graph({})))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("A material a Particle Emitter draws on its sprites, trails and ribbons: a texture, or the "
                                "frames of a sheet, tinted by each particle's colour. Assign it as an emitter's Material.");

        if(ImGui::MenuItem("Post Process Material"))
        {
            const auto available =
                asset_actions::get_free_copy_path(target_path, "New Post Process Material", ex::get_format<material>());
            if(asset_actions::create_material_graph(ctx, available, asset_actions::make_starter_material_graph(material_domain::post_process)))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("A material that changes the colour of the view: a volume's or a camera's Post Process "
                                "Materials run it. It starts as the scene's colour tinted.");

        if(ImGui::MenuItem("Material Function"))
        {
            const auto available =
                asset_actions::get_free_copy_path(target_path, "New Material Function", MATERIAL_GRAPH_FILE_EXTENSION);
            if(asset_actions::create_material_function(available, asset_actions::make_starter_material_function()))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("Nodes that material graphs use through Material Function nodes. Double-click it to "
                                "edit it in the Material Graph window.");

        if(ImGui::MenuItem(ex::get_type<foliage_type>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<foliage_type>());
            const auto available = asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<foliage_type>());
            asset_actions::create_foliage_type(ctx, available);
            pending_rename = available;
        }
        ImGui::SetItemTooltipEx("A kind of plant or rock that a Foliage component places many of: its mesh, materials, "
                                "draw distances and how the foliage tool places it.");

        if(ImGui::MenuItem("Render Texture"))
        {
            const auto available = asset_actions::get_free_copy_path(target_path, "New Render Texture", ex::get_render_texture_format());
            if(asset_actions::create_render_texture(ctx, available))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("A texture a camera renders into: set it as a camera's Target, then show it with a "
                                "material, a UI image or a script, for a minimap, a monitor or a character in a menu.");

        if(ImGui::MenuItem(ex::get_type<physics_material>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<physics_material>());
            const auto available =
                asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<physics_material>());

            asset_actions::create_physics_material(ctx, available);

            {
                pending_rename = available;
            }
        }

        if(ImGui::MenuItem(ex::get_type<destructible>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<destructible>());
            const auto available =
                asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<destructible>());
            if(asset_actions::create_destructible(ctx, available))
            {
                pending_rename = available;
            }
        }
        ImGui::SetItemTooltipEx("A model cut into pieces that can break apart. Pick its model and how to cut it, and the "
                                "model is cut when the asset compiles. Make Destructible in a model's right-click menu "
                                "makes one for that model.");

        if(ImGui::MenuItem(ex::get_type<animation_controller>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<animation_controller>());
            const auto available =
                asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<animation_controller>());

            asset_actions::create_animation_controller(ctx, available);

            {
                pending_rename = available;
            }
        }

        ImGui::Separator();

        if(ImGui::MenuItem(ex::get_type<ui_tree>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<ui_tree>());
            const auto available =
                asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<ui_tree>());

            if(asset_actions::create_ui_document(available))
            {
                pending_rename = available;
            }
        }

        if(ImGui::MenuItem(ex::get_type<style_sheet>().c_str()))
        {
            auto new_name = fmt::format("New {}", ex::get_type<style_sheet>());
            const auto available =
                asset_actions::get_free_copy_path(target_path, new_name, ex::get_format<style_sheet>());

            if(asset_actions::create_style_sheet(available))
            {
                pending_rename = available;
            }
        }

        ImGui::EndMenu();
    }
}

auto content_browser_panel::get_current_folder() const -> fs::path
{
    const fs::path& shown = cache_.get_path();
    return shown.empty() ? fs::resolve_protocol("app:/data") : shown;
}

void content_browser_panel::remove_hidden_entries(rtti::context& ctx, std::vector<fs::path>& entries) const
{
    if(!filter_.IsActive())
    {
        return;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // Asked of the search itself: the positions in shown_entries_ hold only while the grid draws.
    const auto is_hidden = [&](const fs::path& path)
    {
        if(path.parent_path() != cache_.get_path())
        {
            return false;
        }
        fs::error_code err;
        fs::directory_cache::cache_entry entry;
        entry.entry = fs::directory_entry(path, err);
        entry.stem = path.stem().string();
        entry.extension = path.extension().string();
        return !passes_filter(am, entry);
    };
    entries.erase(std::remove_if(entries.begin(), entries.end(), is_hidden), entries.end());
}

void content_browser_panel::set_cache_path(const fs::path& path)
{
    if(cache_.get_path() == path)
    {
        return;
    }

    auto resolved = fs::resolve_protocol("app:/data");
    
    
    fs::error_code ec;
    if(!fs::equivalent(resolved, path, ec))
    {
        if(!fs::is_any_parent_path(resolved, path))
        {
            return;
        }
    }


    if(!fs::exists(path, ec))
    {
        return;
    }


    fs::pattern_filter filter;
    filter.add_include_pattern("*");
    filter.add_exclude_pattern("*" + ex::get_meta_format());
    cache_.set_path(path, filter);
    refresh_ = 3;
}

void content_browser_panel::import(rtti::context& ctx, const fs::path& target_path)
{
    std::vector<std::string> paths;
    if(native::open_files_dialog(paths, {}))
    {
        on_import(ctx, paths, target_path);
    }
}

void content_browser_panel::on_import(rtti::context& ctx, const std::vector<std::string>& paths, const fs::path& target_path)
{
    // A package is reviewed in the Packages window, never copied in as a file; several are reviewed one after the other.
    std::vector<std::string> files;
    std::vector<fs::path> package_files;
    for(const auto& path : paths)
    {
        if(package_actions::is_package_file(path))
        {
            package_files.emplace_back(path);
            continue;
        }
        files.push_back(path);
    }
    parent_->get_packages_panel().open_imports(ctx, package_files);
    if(!files.empty())
    {
        browser_import::import_files(ctx, files, target_path);
    }
}

auto content_browser_panel::collect_shown_objects(rtti::context& ctx) const -> std::vector<entt::meta_any>
{
    std::vector<entt::meta_any> objects;
    objects.reserve(shown_entries_.size());
    for(const size_t index : shown_entries_)
    {
        const auto& entry = cache_[index];
        auto asset = editor_actions::find_asset_object(ctx, entry.protocol_path);
        objects.push_back(asset ? std::move(asset) : entt::meta_any{entry.entry.path()});
    }
    return objects;
}

void content_browser_panel::handle_shortcuts(rtti::context& ctx)
{
    constexpr ImGuiFocusedFlags FOCUSED_FLAGS = ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy;
    if(!ImGui::IsWindowFocused(FOCUSED_FLAGS) || ImGui::IsAnyItemActive())
    {
        return;
    }
    if(ImGui::IsCombinationKeyPressed(shortcuts::select_all))
    {
        const auto objects = collect_shown_objects(ctx);
        ctx.get_cached<editing_manager>().select_objects(objects, fmt::format("All ({})", objects.size()));
    }
    if(ImGui::IsKeyPressed(shortcuts::delete_item))
    {
        browser_trash::confirm_delete(ctx, editor_actions::get_selected_entries(ctx, cache_.get_path()));
    }
    if(ImGui::IsCombinationKeyPressed(shortcuts::duplicate_item))
    {
        browser_entry::duplicate_entries(editor_actions::get_selected_entries(ctx, cache_.get_path()));
    }
}

template<typename EntryType>
void content_browser_panel::setup_entry_actions(rtti::context& ctx, content_browser_item& item, const EntryType& entry)
{
    auto& em = ctx.get_cached<editing_manager>();
    const fs::path& absolute_path = item.entry.entry.path();
    const auto* active = em.try_get_active_selection_as<EntryType>();
    item.is_active = active != nullptr && *active == entry;
    item.on_click = [this, &ctx, &em, entry, &item]()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if(io.KeyShift)
        {
            em.select_range(collect_shown_objects(ctx), entry, io.KeyCtrl);
            return;
        }
        em.select(entry, em.get_select_mode(), browser_entry::get_selection_label(item));
    };
    item.on_delete = [&ctx, absolute_path]()
    {
        browser_trash::confirm_delete(ctx, editor_actions::get_action_entries(ctx, absolute_path));
    };
    item.on_cancel = [absolute_path, &em, entry]()
    {
        fs::error_code err;
        fs::remove_all(absolute_path, err);
        em.unselect(entry);  // Works for both asset handles and fs::path
    };
}

void content_browser_panel::setup_rename_handler(content_browser_item& item)
{
    const fs::path& absolute_path = item.entry.entry.path();
    const std::string& file_ext = item.entry.extension;
    item.on_rename = [absolute_path, file_ext](const std::string& new_name)
    {
        fs::path new_absolute_path = absolute_path;
        new_absolute_path.remove_filename();
        new_absolute_path /= new_name + file_ext;
        asset_actions::rename_entry(absolute_path, new_absolute_path);
    };
}

template<typename AssetType>
auto content_browser_panel::setup_asset_item(rtti::context& ctx, content_browser_item& item) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& aw = ctx.get_cached<asset_watcher>();
    const auto& entry = am.find_asset<AssetType>(item.entry.protocol_path);
    item.compile_failure = aw.get_compile_failure(item.entry.protocol_path);
    // With no compiled asset to stand for it, the source is selected, renamed and deleted as the file it is.
    if(item.compile_failure && !entry.is_valid())
    {
        return false;
    }
    item.uid = entry.uid();
    item.icon = tm.get_thumbnail(entry);
    item.is_selected = em.is_selected(entry);
    item.is_focused = em.is_focused(entry);
    // A file with no handle yet is still compiling. A compiled asset nothing asked to load, such as a Video Clip,
    // whose icon does not load it, is not loading. A failed compile shows in place of the asset it left.
    item.is_loading = !item.compile_failure && (!entry.is_valid() || entry.is_loading());
    item.summary = get_asset_summary(entry);
    const auto generated = asset_actions::get_generated_status(am, item.uid);
    item.is_generated = generated.is_generated;
    item.is_generated_edited = generated.is_edited;
    item.collect_details = [entry, generated](content_item_sections& sections)
    {
        collect_asset_details(entry, sections);
        collect_generated_details(generated, sections);
    };
    setup_entry_actions(ctx, item, entry);
    if constexpr(std::is_same_v<AssetType, mesh>)
    {
        item.draw_type_menu_items = [&ctx, entry]()
        {
            browser_destructible::draw_make_item(ctx, entry);
        };
    }
    if constexpr(std::is_same_v<AssetType, scene_prefab>)
    {
        item.on_double_click = [&ctx, entry]()
        {
            editor_actions::open_scene_from_asset(ctx, entry);
        };
    }
    else if constexpr(std::is_same_v<AssetType, animation_controller>)
    {
        item.on_double_click = [&ctx, entry]()
        {
            editor_actions::open_animation_controller(ctx, entry);
        };
    }
    else if constexpr(std::is_same_v<AssetType, material>)
    {
        // Graph materials open in the Material Graph window; the others have no double-click action.
        item.on_double_click = [&ctx, entry]()
        {
            editor_actions::open_material_graph(ctx, entry);
        };
    }
    else if constexpr(std::is_same_v<AssetType, prefab>)
    {
        item.on_double_click = [this, &ctx, entry]()
        {
            auto& em_local = ctx.get_cached<editing_manager>();
            auto& scene_panel = parent_->get_scene_panel();
            bool auto_save = scene_panel.get_auto_save_prefab();
            em_local.enter_prefab_mode(ctx, entry, auto_save);
        };
    }
    else if constexpr(std::is_same_v<AssetType, script> ||
                      std::is_same_v<AssetType, gfx::shader> ||
                      std::is_same_v<AssetType, style_sheet> ||
                      std::is_same_v<AssetType, ui_tree>)
    {
        item.on_double_click = [absolute_path = item.entry.entry.path()]()
        {
            editor_actions::open_workspace_on_file(absolute_path);
        };
    }
    // Other asset types have no double-click action.
    return true;
}

} // namespace unravel
