#include "inspector_assets.h"
#include "inspector_asset_picker.h"
#include "inspector_asset_preview.h"
#include "inspector_lod_sizes.h"
#include "property_override_view.h"
#include <editor/editing/authoring_root.h>
#include "inspectors.h"

#include <engine/animation/animation.h>
#include <editor/hub/panels/animation_panel/animation_controller_ui.h>
#include <engine/animation/animation_controller.h>
#include <engine/meta/animation/animation_controller.hpp>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/video/video_stream.h>
#include <editor/hub/panels/content_browser_panel/content_browser_item_details.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/physics/physics_material.h>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>


#include <engine/ecs/components/prefab_component.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/physics/physics_material.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <asset_compiler/asset_compiler.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/meta/rendering/render_texture.hpp>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_collision.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <editor/foliage/foliage_impostor_baker.h>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/rendering/texture.hpp>
#include <engine/meta/ui/style_sheet.hpp>
#include <engine/meta/ui/ui_tree.hpp>
#include <serialization/sparse_document.h>
#include "multi_edit.h"
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph_texture_use.h>
#include <engine/rendering/material_graph/material_graph_library.h>
#include <editor/hub/panels/material_graph_panel/material_graph_style.h>
#include <engine/rendering/mesh.h>


#include <editor/assets/asset_actions.h>
#include <editor/assets/asset_icons.h>
#include <editor/editing/actions/lambda_actions.h>
#include <editor/editing/actions/undo_redo_stack.h>
#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/thumbnail_manager.h>

// must be below all
#include <engine/assets/impl/asset_writer.h>
#include <editor/hub/panels/profile_labels.h>
#include <editor/imgui/integration/imgui_style.h>

#include <filesystem/filesystem.h>
#include <algorithm>
#include <cctype>
#include <functional>
#include <sstream>
#include <type_traits>
#include <utility>
#include <graphics/texture.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <imgui_widgets/sequencer/imgui_neo_sequencer.h>
#include <logging/logging.h>

namespace unravel
{
namespace
{
template<typename T>
auto process_drag_drop_target(asset_manager& am, asset_handle<T>& entry) -> bool
{
    const auto& formats = ex::get_suported_formats<T>();
    asset_picker::draw_drop_highlight(std::any_of(formats.begin(),
                                                  formats.end(),
                                                  [](const std::string& type)
                                                  {
                                                      return ImGui::IsDragDropPossibleTargetForType(type.c_str());
                                                  }));

    bool result = false;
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

        for(const auto& type : ex::get_suported_formats<T>())
        {
            auto payload = ImGui::AcceptDragDropPayload(type.c_str());
            if(payload)
            {
                std::string absolute_path(reinterpret_cast<const char*>(payload->Data), std::size_t(payload->DataSize));

                std::string key = fs::convert_to_protocol(fs::path(absolute_path)).generic_string();
                const auto& entry_future = am.template find_asset<T>(key);
                if(entry_future.is_ready())
                {
                    entry = entry_future;
                }

                if(entry.is_valid())
                {
                    result = true;
                    break;
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    return result;
}

/// Which assets a field takes beyond its type; empty takes every one.
template<typename T>
using asset_acceptor = std::function<bool(const asset_handle<T>&)>;

/// What the picker offers: the empty handle first (get_assets_with_predicate always puts it
/// there), then the assets of the project and the engine that pass @p accepts.
template<typename T>
auto find_pickable_assets(asset_manager& am, const asset_acceptor<T>& accepts = {}) -> std::vector<asset_handle<T>>
{
    return am.get_assets_with_predicate<T>(
        [&](const auto& asset)
        {
            const auto& id = asset.id();
            hpp::string_view id_view(id);
            return !id_view.starts_with("editor:/") && (!accepts || accepts(asset));
        });
}

/// Whether the picker's @p entry is what @p field holds: the same asset (asset_handle::refers_to_same) when both have
/// a load, and the empty entry (None) for a field without one.
template<typename T>
auto is_entry_of_field(const asset_handle<T>& entry, const asset_handle<T>& field) -> bool
{
    if(!entry || !field)
    {
        return !entry && !field;
    }
    return entry.refers_to_same(field);
}

/// The picker's entries, the empty handle as None, and which one the field holds now.
template<typename T>
auto make_picker_entries(const std::vector<asset_handle<T>>& assets, const asset_handle<T>& data, hpp::optional<std::size_t>& current)
    -> std::vector<asset_picker::entry>
{
    std::vector<asset_picker::entry> entries;
    entries.reserve(assets.size());
    for(std::size_t index = 0; index < assets.size(); ++index)
    {
        const auto& asset = assets[index];
        entries.push_back(asset ? asset_picker::entry{asset.id(), asset.name()} : asset_picker::entry{{}, "None"});
        if(is_entry_of_field(asset, data))
        {
            current = index;
        }
    }
    return entries;
}

/// What the picker draws of the assets: thumbnails, the content browser's badges and tooltip facts.
template<typename T>
auto make_picker_source(thumbnail_manager& tm, const std::vector<asset_handle<T>>& assets) -> asset_picker::entry_source
{
    asset_picker::entry_source source;
    source.get_preview = [&tm, &assets](std::size_t index)
    {
        if(!assets[index])
        {
            asset_picker::preview none{};
            none.icon = ICON_MDI_CANCEL;
            return none;
        }
        return asset_picker::make_preview(tm, assets[index]);
    };
    source.get_summary = [&assets](std::size_t index)
    {
        return get_asset_summary(assets[index]);
    };
    source.collect_details = [&assets](std::size_t index, content_item_sections& sections)
    {
        collect_asset_details(assets[index], sections);
    };
    return source;
}

/// Where an asset field opens its asset, and how; empty for a type nothing opens.
template<typename T>
struct asset_opener
{
    /// Where it shows the asset, "the Material Graph".
    std::string target;
    std::function<void(const asset_handle<T>&)> open;
};

//-----------------------------------------------------------------------------
/// <summary>
/// The field of an asset property: thumbnail, name and the buttons under it, a drop target for
/// assets of the type, and the picker window it opens. The first tile of the picker, the empty
/// handle, clears the property. With an @p opener, the field also opens its asset there.
/// </summary>
//-----------------------------------------------------------------------------
template<typename T>
auto pick_asset(editing_manager& em,
                thumbnail_manager& tm,
                asset_manager& am,
                asset_handle<T>& data,
                const std::string& type,
                const asset_opener<T>& opener = {},
                const asset_acceptor<T>& accepts = {}) -> inspect_result
{
    inspect_result result{};

    asset_picker::field_content content{};
    content.thumbnail = asset_picker::make_preview(tm, data);
    content.type = type;
    if(data)
    {
        content.name = data.name();
        content.path = data.id();
    }
    if(opener.open)
    {
        content.open_in = opener.target;
    }
    content.has_problem = current_row_scope::has_warning(&data);
    content.is_read_only = ImGui::IsReadonly();
    const asset_picker::field_request request = asset_picker::draw_field(content);
    if(request.is_open_pressed && data && opener.open)
    {
        opener.open(data);
    }
    if(request.is_locate_pressed)
    {
        em.foucs_asset(data);
    }
    // A read-only field takes no drop, clears nothing and opens no picker.
    if(content.is_read_only)
    {
        return result;
    }

    const bool is_dropped = process_drag_drop_target(am, data);
    result.changed |= is_dropped;
    result.edit_finished |= is_dropped;

    if(request.is_clear_pressed && data)
    {
        data = asset_handle<T>::get_empty();
        result.changed = true;
        result.edit_finished = true;
    }

    const std::string popup_id = fmt::format("Pick {}", type);
    if(request.is_pick_pressed)
    {
        asset_picker::open_window(popup_id.c_str());
    }
    if(!asset_picker::is_window_open(popup_id.c_str()))
    {
        return result;
    }

    const auto assets = find_pickable_assets<T>(am, accepts);
    asset_picker::window_content window{};
    window.icon = get_asset_icon<T>();
    window.type = type;
    window.title = fmt::format("Select {}", type);
    window.description = data ? fmt::format("The field holds {} now.", data.name()) : std::string("The field is empty now.");
    window.confirm_label = "Select";
    window.empty_text = "Nothing in the project or the engine is of this type.";
    const auto entries = make_picker_entries(assets, data, window.current);
    auto source = make_picker_source(tm, assets);
    // A row only some assets suit says which, and the picker shows it.
    if(const asset_fit_rule* rule = current_row_scope::get_fit_rule(&data); rule != nullptr && rule->get_fit)
    {
        window.fit_use = rule->use;
        source.get_fit = [&assets, rule](std::size_t index)
        {
            const asset_fit fit = rule->get_fit(assets[index].id());
            const auto state = fit.is == asset_fit::state::fits    ? asset_picker::fit_state::fits
                               : fit.is == asset_fit::state::unfit ? asset_picker::fit_state::unfit
                                                                   : asset_picker::fit_state::unknown;
            return asset_picker::entry_fit{state, fit.reason};
        };
    }
    const auto picked = asset_picker::draw_window(popup_id.c_str(), window, entries, source);
    if(picked && !is_entry_of_field(assets[*picked], data))
    {
        data = assets[*picked];
        result.changed = true;
        result.edit_finished = true;
    }
    return result;
}

template<typename T>
auto make_asset_proxy(entt::meta_any& var, const meta_any_proxy& var_proxy) -> meta_any_proxy
{
    auto& data = var.cast<asset_handle<T>&>();
    meta_any_proxy data_var_proxy;
    data_var_proxy.impl->parent = var_proxy.impl;
    data_var_proxy.impl->type_name = entt::get_pretty_name(var.type());
    data_var_proxy.impl->name = var_proxy.impl->name;
    data_var_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result)
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            auto& data = var.cast<asset_handle<T>&>();
            if(data)
            {
                auto mat = data.get(false);
                if(mat)
                {
                    result = entt::forward_as_meta(*mat);
                    return true;
                }
            }
        }
        return false;
    };
    data_var_proxy.impl->setter =
        [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        // entt::meta_any var;
        // proxy.impl->getter(var);
        // if(var)
        // {
        //     var = value;
        //     parent_proxy.impl->setter(parent_proxy, var, execution_count);
        // }
        return false;
    };
    return data_var_proxy;
}

/// The entry of inspector_context::last_drawn_assets for type T: the asset of that type the Inspector drew last through
/// a mutable asset proxy, with its uid; null without an inspector context.
template<typename T>
auto find_last_drawn_entry() -> std::pair<hpp::uuid, std::shared_ptr<void>>*
{
    auto& ctx = engine::context();
    if(!ctx.has<inspector_context>())
    {
        return nullptr;
    }
    return &ctx.get_cached<inspector_context>().last_drawn_assets[entt::type_hash<T>::value()];
}

/// The asset @p uid names as the Inspector drew it last, when it is the asset of type T the Inspector drew last; else
/// null.
template<typename T>
auto find_last_drawn_asset(const hpp::uuid& uid) -> std::shared_ptr<void>*
{
    auto* entry = find_last_drawn_entry<T>();
    return entry != nullptr && entry->second && entry->first == uid ? &entry->second : nullptr;
}

/// The whole asset @p asset: what the Inspector edits of most assets.
template<typename T>
auto get_whole_asset(T& asset) -> T&
{
    return asset;
}

/// Whether @p written, the object a mutable asset proxy's setter received, is the part @p view gives of the asset
/// @p loaded, or of the asset an undo or a redo wrote (@p replayed) before a reload replaced it with @p loaded: never a
/// copy the getter gave.
template<typename T, typename View>
auto is_written_into_asset(const View* written,
                           const std::shared_ptr<T>& loaded,
                           const std::shared_ptr<T>& replayed,
                           View& (*view)(T&)) -> bool
{
    return written != nullptr && loaded && (written == &view(*loaded) || (replayed && written == &view(*replayed)));
}

/// Writes the asset @p data holds to its file as it is.
template<typename T>
void save_asset_to_file(const asset_handle<T>& data)
{
    asset_writer::atomic_save_to_file(data.id(), data);
}

/**
 * @brief The proxy through which the Inspector edits the asset an asset_handle<T> in @p var holds, in place: an edit,
 * an undo and a redo write the asset, and an undo or redo saves it with @p save. An undo or a redo
 * (undo_redo_stack::is_replaying) waits for a load still running and writes the asset itself, which the proxy holds
 * from its getter to its setter: a reload that replaces it in between takes what was written. Nothing else waits:
 * while a load runs the proxy gives a copy, of the asset as inspect_mutable_asset drew it last while it reloads, so the
 * rows keep their values and place, else of the placeholder the handle gives. inspect_mutable_asset draws a copy read
 * only, and nothing writes one. After a failed load the proxy gives nothing, so an undo step of the asset cannot run.
 * With @p view the proxy gives the part of the asset it returns, such as the recipe of an asset that also holds what
 * its compile made, and the rows edit that part alone.
 */
template<typename T, typename View = T>
auto make_mutable_asset_proxy(entt::meta_any& var,
                              const meta_any_proxy& var_proxy,
                              void (*save)(const asset_handle<T>&) = &save_asset_to_file<T>,
                              View& (*view)(T&) = &get_whole_asset<T>) -> meta_any_proxy
{
    auto& data = var.cast<asset_handle<T>&>();
    meta_any_proxy data_var_proxy;
    data_var_proxy.impl->parent = var_proxy.impl;
    data_var_proxy.impl->type_name = entt::get_pretty_name(var.type());
    data_var_proxy.impl->name = var_proxy.impl->name;
    // The asset an undo or a redo waited for, from the getter that gave it to the setter that writes it.
    auto replayed = std::make_shared<std::shared_ptr<T>>();
    data_var_proxy.impl->getter = [parent_proxy = var_proxy, replayed, view](entt::meta_any& result)
    {
        entt::meta_any var;
        if(!parent_proxy.impl->getter(var) || !var)
        {
            return false;
        }
        auto& data = var.cast<asset_handle<T>&>();
        if(!data)
        {
            return false;
        }
        if(undo_redo_stack::is_replaying())
        {
            // An asset the project does not own keeps the values it ships with: an undo step never writes into it.
            if(!asset_actions::is_project_asset(data.id()))
            {
                return false;
            }
            const auto asset = data.get(true);
            if(!asset)
            {
                return false;
            }
            if(asset_handle<T>::is_empty(asset))
            {
                APPLOG_WARNING("An undo or redo did not change {}: the asset did not load.", data.id());
                return false;
            }
            *replayed = asset;
            result = entt::forward_as_meta(view(*asset));
            return true;
        }
        replayed->reset();
        // One look at the handle: its asset, nothing while a load runs, or the shared empty asset after a failed one.
        const auto loaded = data.try_get();
        if(asset_handle<T>::is_empty(loaded))
        {
            return false;
        }
        if(loaded)
        {
            result = entt::forward_as_meta(view(*loaded));
            return true;
        }
        // While the asset reloads the rows draw a copy of it as drawn last, else of the placeholder.
        if(const auto* last = find_last_drawn_asset<T>(data.uid()))
        {
            const View& drawn = view(*static_cast<T*>(last->get()));
            result = entt::meta_any{drawn};
            return true;
        }
        const auto stand_in = data.get(false);
        if(!stand_in)
        {
            return false;
        }
        const View& placeholder = view(*stand_in);
        result = entt::meta_any{placeholder};
        return true;
    };

    data_var_proxy.impl->setter = [data, parent_proxy = var_proxy, save, replayed, view](meta_any_proxy&,
                                                                                         const entt::meta_any& value,
                                                                                         uint64_t execution_count) mutable
    {
        // An asset the project does not own keeps the values it ships with.
        if(!asset_actions::is_project_asset(data.id()))
        {
            return false;
        }
        // An undo or a redo waits for the asset. The properties were written into what the getter gave, which must be
        // the asset itself, never a copy.
        const bool is_replaying = undo_redo_stack::is_replaying();
        const auto loaded = data.try_get(is_replaying);
        const auto replayed_asset = std::exchange(*replayed, nullptr);
        if(asset_handle<T>::is_empty(loaded))
        {
            APPLOG_WARNING("An edit of {} was not applied: the asset did not load.", data.id());
            return false;
        }
        const auto* written = value.try_cast<View>();
        if(!is_written_into_asset(written, loaded, replayed_asset, view))
        {
            APPLOG_WARNING("An edit of {} was not applied: it was made while the asset was loading.", data.id());
            return false;
        }
        // A reload replaced the asset an undo or a redo wrote: the reloaded one takes what it wrote.
        auto& loaded_view = view(*loaded);
        if(written != &loaded_view)
        {
            loaded_view = *written;
        }
        parent_proxy.impl->setter(parent_proxy, value, execution_count);
        // If the rows draw this asset, they draw it as written now while the save below reloads it.
        if(auto* last = find_last_drawn_asset<T>(data.uid()))
        {
            *last = loaded;
        }
        if(is_replaying)
        {
            engine::context().get_cached<thumbnail_manager>().regenerate_thumbnail(data.uid());
            save(data);
        }
        return true;
    };

    return data_var_proxy;
}

/**
 * @brief Saves @p data with @p save once an Inspector edit of it finished. An edit that finished while the asset
 * reloaded went into the asset the reload replaces, so nothing is saved and the log says so; after a failed load
 * nothing was written.
 */
template<typename T>
void save_finished_edit(const asset_handle<T>& data, void (*save)(const asset_handle<T>&) = &save_asset_to_file<T>)
{
    if(!asset_actions::is_project_asset(data.id()))
    {
        return;
    }
    const auto loaded = data.try_get();
    if(!loaded)
    {
        APPLOG_WARNING("An edit of {} was not saved: the asset was reloaded or removed while it was made.", data.id());
        return;
    }
    if(!asset_handle<T>::is_empty(loaded))
    {
        save(data);
    }
}

/// Says that the asset @p data holds did not load, when its load failed: make_mutable_asset_proxy then gives no values
/// to draw.
template<typename T>
void draw_failed_asset_note(const asset_handle<T>& data)
{
    if(!asset_handle<T>::is_empty(data.try_get()))
    {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color_u32());
    ImGui::TextWrapped("%s", "The asset did not load, so it cannot be edited. The log says why.");
    ImGui::PopStyleColor();
}

/**
 * @brief Inspects @p data_var, the asset @p data holds as make_mutable_asset_proxy gives it, through @p data_var_proxy.
 * While the asset reloads the rows draw the copy the proxy gave, read only; while it loads for the first time a line
 * says so instead of rows, since the placeholder the proxy gives has none of its values. The asset drawn is the one the
 * proxy copies while it reloads (inspector_context::last_drawn_assets). @p view is the one the proxy was made with.
 */
template<typename T, typename View = T>
auto inspect_mutable_asset(rtti::context& ctx,
                           const asset_handle<T>& data,
                           entt::meta_any& data_var,
                           const meta_any_proxy& data_var_proxy,
                           View& (*view)(T&) = &get_whole_asset<T>) -> inspect_result
{
    const auto loaded = data.try_get();
    if(!loaded && find_last_drawn_asset<T>(data.uid()) == nullptr)
    {
        ImGui::TextDisabled("%s", "The asset is loading.");
        return {};
    }
    const bool is_copy = !loaded || data_var.try_cast<View>() != &view(*loaded);
    if(!is_copy && !data.uid().is_nil())
    {
        if(auto* entry = find_last_drawn_entry<T>())
        {
            *entry = {data.uid(), loaded};
        }
    }
    ImGui::PushReadonly(is_copy);
    auto result = ::unravel::inspect_var(ctx, data_var, data_var_proxy);
    ImGui::PopReadonly();
    return result;
}

/// The import settings as the binary archive writes them.
template<typename Settings>
auto save_import_settings_bytes(const Settings& settings) -> std::string
{
    std::stringstream stream;
    {
        ser20::oarchive_binary_t archive(stream);
        try_save(archive, ser20::make_nvp("settings", settings));
    }
    return stream.str();
}

/// Whether two import settings hold the same values; compared as saved, so every saved field counts.
template<typename Settings>
auto is_same_import_settings(const Settings& lhs, const Settings& rhs) -> bool
{
    return save_import_settings_bytes(lhs) == save_import_settings_bytes(rhs);
}

/**
 * @brief Carries an edit of the drawn asset's import settings, from @p before to @p edited, to the other selected
 *        assets of its type: the settings the edit changed go into each, and each keeps the rest of its own. Each
 *        one's .meta is written, which imports it again.
 */
template<typename Settings>
void apply_import_edit_to_others(rtti::context& ctx, const Settings& before, const Settings& edited)
{
    auto& am = ctx.get_cached<asset_manager>();
    for(const auto& other : multi_edit::get_other_assets())
    {
        auto meta = am.get_metadata(other.uid);
        auto importer = safe_pointer_cast<Settings>(meta.meta.importer);
        // An asset the project does not own keeps the settings it ships with.
        if(!importer || !asset_actions::is_project_asset(other.key))
        {
            continue;
        }
        serialization::apply_edit(before, edited, "settings", *importer);
        editor_actions::save_import_settings(other.key, meta.meta);
    }
}

/// Under the import settings of an asset drawn for several: what Apply does to the others.
void draw_import_selection_note()
{
    const auto count = multi_edit::get_other_assets().size();
    if(count == 0)
    {
        return;
    }
    const std::string note =
        count == 1 ? std::string("Apply also gives the other selected asset every setting changed here. It keeps the "
                                 "rest of its own settings.")
                   : fmt::format("Apply also gives the {} other selected assets every setting changed here. Each of "
                                 "them keeps the rest of its own settings.",
                                 count);
    ImGui::TextWrapped("%s", note.c_str());
}

/**
 * @brief The Revert and Apply buttons under an asset's import settings, enabled while `edited` differs from
 * `applied`: Revert drops the edits, Apply writes them to the asset's .meta, which imports it again, and to the
 * other selected assets of its type. Disabled for settings shown read only.
 */
template<typename Settings>
void draw_import_buttons(const std::string& key,
                         const asset_meta& meta,
                         const std::shared_ptr<Settings>& applied,
                         std::shared_ptr<Settings>& edited)
{
    ImGui::Spacing();
    draw_import_selection_note();
    const bool has_unapplied_edits = applied && edited && !is_same_import_settings(*edited, *applied);
    ImGui::BeginDisabled(!has_unapplied_edits || ImGui::IsReadonly());
    if(ImGui::Button("Revert"))
    {
        edited = {};
    }
    ImGui::SameLine();
    if(ImGui::Button("Apply") && asset_actions::is_project_asset(key))
    {
        const Settings before = *applied;
        *applied = *edited;
        editor_actions::save_import_settings(key, meta);
        apply_import_edit_to_others(engine::context(), before, *edited);
    }
    ImGui::EndDisabled();
}

/// The properties `names` of import settings (or a part of them), in rows as the inspector draws them.
template<typename Settings>
auto inspect_import_properties(rtti::context& ctx, Settings& settings, std::initializer_list<entt::id_type> names)
    -> inspect_result
{
    entt::meta_any object = entt::forward_as_meta(settings);
    const auto type = entt::resolve<Settings>();
    inspect_result result;
    for(const auto name : names)
    {
        if(const auto prop = type.data(name))
        {
            result |= inspect_property(ctx, object, make_proxy(object), prop);
        }
    }
    return result;
}

/// Opens a platform's tab of import settings; its label is bold while the platform overrides the Default tab, as an
/// overridden setting is. False when the tab is not the open one.
auto begin_platform_tab(target_platform platform, bool is_overridden) -> bool
{
    const auto label = fmt::format("{} {}", profile_labels::get_platform_icon(platform), profile_labels::get_platform_name(platform));
    if(is_overridden)
    {
        ImGui::PushFont(ImGui::Font::ExtraBold);
        // The tab bar sizes its tabs in its own font: the bold label keeps a width measured in bold.
        ImGui::SetNextItemWidth(ImGui::TabItemCalcSize(label.c_str(), false).x);
    }
    const bool is_open = ImGui::BeginTabItem(label.c_str());
    if(is_overridden)
    {
        ImGui::PopFont();
    }
    return is_open;
}

/**
 * @brief A platform's quality tab: whether the platform overrides the Default tab's quality, then its own
 * quality while it does, or the Default tab's, read-only, while it does not. The tab's label is bold while
 * the platform overrides it, as an overridden setting is.
 */
auto inspect_platform_quality_tab(rtti::context& ctx,
                                  target_platform platform,
                                  texture_importer_meta::platform_quality_meta& own,
                                  const texture_importer_meta::quality_meta& fallback) -> inspect_result
{
    inspect_result result;
    if(!begin_platform_tab(platform, own.is_overridden))
    {
        return result;
    }
    const bool was_overridden = own.is_overridden;
    entt::meta_any object = entt::forward_as_meta(own);
    const auto prop = entt::resolve<texture_importer_meta::platform_quality_meta>().data("is_overridden"_hs);
    result |= inspect_property(ctx, object, make_proxy(object), prop);
    // An override starts from the quality the platform had, as the Default tab's.
    if(own.is_overridden && !was_overridden && own.quality == texture_importer_meta::quality_meta{})
    {
        own.quality = fallback;
    }
    if(own.is_overridden)
    {
        result |= inspect(ctx, own.quality);
    }
    else
    {
        auto inherited = fallback;
        ImGui::BeginDisabled();
        inspect(ctx, inherited);
        ImGui::EndDisabled();
    }
    ImGui::EndTabItem();
    return result;
}

/// The texture's import settings: what it is, then its quality, by default and per platform, in tabs.
auto inspect_texture_import_settings(rtti::context& ctx, texture_importer_meta& importer) -> inspect_result
{
    inspect_result result =
        inspect_import_properties(ctx,
                                  importer,
                                  {"type"_hs, "colorspace"_hs, "generate_mipmaps"_hs, "normal_y"_hs, "keep_alpha_coverage"_hs, "alpha_cutoff"_hs});
    ImGui::SeparatorText("Quality");
    if(!ImGui::BeginTabBar("##texture_quality"))
    {
        return result;
    }
    if(ImGui::BeginTabItem("Default"))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color_u32());
        ImGui::TextWrapped("%s",
                           "Every platform compiles with this quality unless its tab overrides it. Project Default is the "
                           "texture default of the profile deployed. The editor compiles with the Desktop tab and the "
                           "project settings' defaults.");
        ImGui::PopStyleColor();
        result |= inspect(ctx, importer.quality);
        ImGui::EndTabItem();
    }
    result |= inspect_platform_quality_tab(ctx, target_platform::desktop, importer.platforms.desktop, importer.quality);
    result |= inspect_platform_quality_tab(ctx, target_platform::android, importer.platforms.android, importer.quality);
    ImGui::EndTabBar();
    return result;
}

/**
 * @brief A platform's compression tab of an audio clip: whether the platform overrides the Default tab's
 * compression, then its own while it does, or the Default tab's, read-only, while it does not.
 */
auto inspect_platform_compression_tab(rtti::context& ctx,
                                      target_platform platform,
                                      audio_importer_meta::platform_compression_meta& own,
                                      audio_importer_meta::compression_quality fallback) -> inspect_result
{
    inspect_result result;
    if(!begin_platform_tab(platform, own.is_overridden))
    {
        return result;
    }
    const bool was_overridden = own.is_overridden;
    result |= inspect_import_properties(ctx, own, {"is_overridden"_hs});
    // An override starts from the compression the platform had, the Default tab's.
    if(own.is_overridden && !was_overridden && own.compression == audio_importer_meta::compression_quality::project_default)
    {
        own.compression = fallback;
    }
    if(own.is_overridden)
    {
        result |= inspect_import_properties(ctx, own, {"compression"_hs});
    }
    else
    {
        auto inherited = own;
        inherited.compression = fallback;
        ImGui::BeginDisabled();
        inspect_import_properties(ctx, inherited, {"compression"_hs});
        ImGui::EndDisabled();
    }
    ImGui::EndTabItem();
    return result;
}

/// The audio clip's import settings: Force To Mono, then its compression, by default and per platform, in tabs.
auto inspect_audio_import_settings(rtti::context& ctx, audio_importer_meta& importer) -> inspect_result
{
    inspect_result result = inspect_import_properties(ctx, importer, {"force_to_mono"_hs});
    ImGui::SeparatorText("Compression");
    if(!ImGui::BeginTabBar("##audio_compression"))
    {
        return result;
    }
    if(ImGui::BeginTabItem("Default"))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color_u32());
        ImGui::TextWrapped("%s",
                           "Every platform compiles with this compression unless its tab overrides it. Project Default "
                           "is the audio default of the profile deployed. The editor compiles with the Desktop tab and "
                           "the project settings' default.");
        ImGui::PopStyleColor();
        result |= inspect_import_properties(ctx, importer, {"compression"_hs});
        ImGui::EndTabItem();
    }
    result |= inspect_platform_compression_tab(ctx, target_platform::desktop, importer.platforms.desktop, importer.compression);
    result |= inspect_platform_compression_tab(ctx, target_platform::android, importer.platforms.android, importer.compression);
    result |= inspect_platform_compression_tab(ctx, target_platform::web, importer.platforms.web, importer.compression);
    ImGui::EndTabBar();
    return result;
}

} // namespace

void inspector_asset_handle_texture::draw_image(const asset_handle<gfx::texture>& data, ImVec2 size)
{
    // try_get, not is_ready: it also starts the load of a texture nothing has loaded yet.
    if(data.try_get())
    {
        auto sz = ImGui::GetSize(data, size);
        ImGui::ImageWithAspect(ImGui::ToId(data, inspected_mip_), sz, size);

        const auto tex = data.get(false);
        if(tex)
        {
            if(tex->info.numMips > 1)
            {
                // Which mip is looked at is the view's, not the texture's: it is picked for a read-only texture too.
                ImGui::PushReadonlyExempt();
                ImGui::KnobSliderScalarT("Mip", &inspected_mip_, 0, tex->info.numMips - 1);
                ImGui::PopReadonlyExempt();
            }
        }
        return;
    }

    ImGui::Dummy(size);
    ImGui::RenderFrameBorder(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
}

auto inspector_asset_handle_texture::inspect_render_texture(rtti::context& ctx,
                                                            const asset_handle<gfx::texture>& data,
                                                            ImVec2 size) -> inspect_result
{
    inspect_result result{};
    // The image is what the cameras whose Target it is rendered last; a new texture holds none yet.
    ImGui::TextWrapped("%s",
                       "A texture cameras render into. Set it as a camera's Target, then show it with a material, a "
                       "UI image or a script.");
    ImGui::Spacing();
    const float preview_side = std::min(size.x, 256.0f);
    draw_image(data, ImVec2(preview_side, preview_side));
    ImGui::Spacing();
    const bool is_project_texture = asset_actions::is_project_asset(data.id());
    fs::error_code ec;
    if(!is_project_texture && !fs::exists(fs::resolve_protocol(data.id()), ec))
    {
        ImGui::TextWrapped("%s",
                           "A script made this texture. It has no file to edit, and it lives until the script "
                           "releases it or play ends.");
        return result;
    }
    const auto write_time = fs::last_write_time(fs::resolve_protocol(data.id()), ec);
    if(!render_texture_ || write_time != render_texture_time_)
    {
        render_texture_ = asset_actions::read_render_texture(data.id());
        render_texture_time_ = write_time;
    }
    if(!render_texture_)
    {
        ImGui::TextDisabled("%s", "The file could not be read.");
        return result;
    }
    // Edited as a copy: the file is the asset's source, and the asset compiler builds the texture from it.
    ImGui::PushReadonly(!is_project_texture);
    result |= ::unravel::inspect(ctx, *render_texture_);
    ImGui::PopReadonly();
    if(result.edit_finished && is_project_texture)
    {
        asset_actions::save_render_texture(data.id(), *render_texture_);
    }
    return result;
}

auto inspector_asset_handle_texture::inspect_as_property(rtti::context& ctx, asset_handle<gfx::texture>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<gfx::texture>());

    return result;
}

auto inspector_asset_handle_texture::inspect(rtti::context& ctx,
                                             entt::meta_any& var,
                                             const meta_any_proxy& var_proxy,
                                             const var_info& info,
                                             const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<gfx::texture>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    bool changed = false;
    if(inspected_asset_ != data || inspected_version_ != data.version())
    {
        inspected_asset_ = data;
        inspected_version_ = data.version();
        importer_ = nullptr;
        inspected_mip_ = 0;
        render_texture_.reset();
    }

    auto& am = ctx.get_cached<unravel::asset_manager>();
    inspect_result result{};

    auto available = ImGui::GetContentRegionAvail();
    if(is_render_texture_key(data.id()))
    {
        return inspect_render_texture(ctx, data, available);
    }

    if(ImGui::BeginTabBar("asset_handle_texture",
                          ImGuiTabBarFlags_NoCloseWithMiddleMouseButton | ImGuiTabBarFlags_FittingPolicyScroll))
    {
        if(ImGui::BeginTabItem(ex::get_type(data.extension()).c_str()))
        {
            ImGui::BeginChild(ex::get_type(data.extension()).c_str());

            draw_image(data, available);

            if(data.try_get())
            {
                var_info tex_var_info;
                tex_var_info.read_only = true;
                tex_var_info.is_copyable = false;

                auto tex_var_proxy = make_asset_proxy<gfx::texture>(var, var_proxy);

                entt::meta_any tex_var;
                if(tex_var_proxy.impl->getter(tex_var))
                {
                    result |= ::unravel::inspect_var(ctx, tex_var, tex_var_proxy, tex_var_info);
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if(ImGui::BeginTabItem("Import"))
        {
            auto meta = am.get_metadata(data.uid());

            auto base_importer = meta.meta.importer;

            auto importer = safe_pointer_cast<texture_importer_meta>(base_importer);

            if(importer)
            {
                if(!importer_)
                {
                    importer_ = std::make_shared<texture_importer_meta>(*importer);
                }

                result |= inspect_texture_import_settings(ctx, *importer_);
            }
            draw_import_buttons(data.id(), meta.meta, importer, importer_);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    return result;
}

namespace
{
/// Under a material field of @p expected domain holding one of another: what it draws instead.
void draw_material_domain_mismatch(material_domain held, material_domain expected)
{
    const char* outcome = expected == material_domain::surface ? "the slot draws the default surface"
                          : expected == material_domain::decal ? "the decal draws nothing"
                                                               : "the entry runs nothing";
    ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color());
    ImGui::TextWrapped("%s", fmt::format(ICON_MDI_ALERT " This is a {} material, so {}. Pick a {} material.",
                                         get_material_domain_label(held),
                                         outcome,
                                         get_material_domain_label(expected))
                                 .c_str());
    ImGui::PopStyleColor();
}
} // namespace

auto inspector_asset_handle_material::inspect_as_property(rtti::context& ctx, asset_handle<material>& data, const std::string& domain_key)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};

    const asset_opener<material> opener{"the Material Graph",
                                        [&ctx](const asset_handle<material>& asset)
                                        {
                                            editor_actions::open_material_graph(ctx, asset);
                                        }};
    const auto expected = domain_key.empty() ? hpp::nullopt : find_material_domain(domain_key);
    asset_acceptor<material> accepts;
    if(expected)
    {
        // A material still loading shows: its domain is known a frame later.
        accepts = [domain = *expected](const asset_handle<material>& asset)
        {
            const auto held = find_loaded_material_domain(asset);
            return !held || *held == domain;
        };
    }
    result |= pick_asset(em, tm, am, data, ex::get_type<material>(), opener, accepts);
    // A row whose object's inspector warns about it says what is wrong itself, under the field.
    if(expected && data && !current_row_scope::has_warning(&data))
    {
        if(const auto held = find_loaded_material_domain(data); held && *held != *expected)
        {
            draw_material_domain_mismatch(*held, *expected);
        }
    }

    return result;
}

namespace
{
/// The way to a graph material's graph, and a note while its shader is not compiled for the renderer that draws.
void draw_graph_material_header(rtti::context& ctx, const asset_handle<material>& asset, const graph_material& mat)
{
    // The window shows the graph of a material that is read only here too.
    ImGui::PushReadonlyExempt();
    const bool is_open_pressed = ImGui::Button(ICON_MDI_GRAPH " Open in Material Graph", ImVec2(ImGui::GetContentRegionAvail().x, 0.0f));
    ImGui::PopReadonlyExempt();
    if(is_open_pressed)
    {
        editor_actions::open_material_graph(ctx, asset);
    }
    if(asset_actions::is_project_asset(asset.id()))
    {
        ImGui::SetItemTooltipEx("Edits the graph, and every finished edit is saved to this material.");
    }
    else
    {
        ImGui::SetItemTooltipEx("Shows the graph. The window opens it for viewing only.");
    }
    if(!mat.get_shader())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color_u32());
        ImGui::TextWrapped("Its shader is not compiled for this renderer yet, so it draws as a default material.");
        ImGui::PopStyleColor();
    }
}
} // namespace

auto inspector_asset_handle_material::inspect(rtti::context& ctx,
                                              entt::meta_any& var,
                                              const meta_any_proxy& var_proxy,
                                              const var_info& info,
                                              const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<material>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data, entt::get_attribute_as<std::string>(custom, "material_domain"));
    }

    inspect_result result{};

    // try_get, not is_ready: it also starts the load of a material nothing has loaded yet.
    const auto loaded = data.try_get();
    inspect_import_origin(ctx, data);
    if(asset_handle<material>::is_empty(loaded))
    {
        // A failed load hands out the shared empty material; editing it would write that over the file.
        ImGui::TextColored(imgui_style::get_muted_text_color(), "This material could not be loaded.");
    }
    else if(auto* graph = loaded ? loaded->safe_cast<graph_material>() : nullptr)
    {
        result |= inspect_graph(ctx, data, *graph);
    }

    return result;
}

namespace
{
constexpr const char* MISSING_SOURCE_NAME = "a model no longer in the project";
} // namespace

void inspector_asset_handle_material::inspect_import_origin(rtti::context& ctx, const asset_handle<material>& data)
{
    const auto status = asset_actions::get_generated_status(ctx.get_cached<asset_manager>(), data.uid());
    if(!status.is_generated)
    {
        return;
    }
    const std::string source = status.source_name.empty() ? MISSING_SOURCE_NAME : status.source_name;
    if(!status.is_edited)
    {
        draw_inspector_banner("##import_banner",
                              ICON_MDI_IMPORT,
                              imgui_style::get_imported_asset_color_u32(),
                              "Imported from " + source,
                              "Each reimport of " + source + " rewrites this material until it is edited.");
        return;
    }
    draw_inspector_banner("##import_banner",
                          ICON_MDI_PENCIL_OUTLINE,
                          imgui_style::get_edited_import_color_u32(),
                          "Edited import of " + source,
                          "Reimports of " + source + " keep these changes.",
                          [&]()
                          {
                              if(ImGui::Button(ICON_MDI_RESTORE " Reset to Imported"))
                              {
                                  asset_actions::reset_to_imported(ctx, data.id());
                              }
                              ImGui::SetItemTooltipEx("Discards the edits and reimports %s.", source.c_str());
                          });
}

namespace
{
/// @p mat as its most derived reflected type, so its base type's properties and its own are found.
auto make_material_view(material& mat) -> entt::meta_any
{
    entt::meta_any object = entt::forward_as_meta(mat);
    entt::as_derived(object);
    return object;
}

auto get_property_id(const std::string& name) -> entt::id_type
{
    return entt::hashed_string{name.c_str()}.value();
}

/// The first override that gives the slot a draw of its own (one that is not per instance), empty when none does.
auto find_own_draw_override(const material_instance& instance, const entt::meta_type& type) -> std::string
{
    for(const auto& entry : instance.get_overrides())
    {
        const auto data = type.data(entry.property);
        if(data && !entt::get_attribute_as<bool>(data, "per_instance"))
        {
            return entt::get_attribute_as<std::string>(data, "pretty_name");
        }
    }
    return {};
}

void draw_instance_status(const material_instance& instance, const entt::meta_type& type, const std::string& shared)
{
    if(!instance.has_overrides())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("No overrides: it draws exactly like %s.", shared.c_str());
        ImGui::PopTextWrapPos();
        return;
    }
    if(instance.shares_draw())
    {
        ImGui::TextWrapped("Draws together with the other models that use %s.", shared.c_str());
        ImGui::SetItemTooltipEx("Every override is per instance (a color or a number), so the model shares the "
                                "shared material's draw.");
        return;
    }
    const auto own_draw = find_own_draw_override(instance, type);
    const bool has_graph_overrides =
        !instance.get_graph_parameter_overrides().empty() || !instance.get_graph_texture_overrides().empty();
    if(own_draw.empty() && has_graph_overrides)
    {
        ImGui::TextWrapped("Draws on its own: it overrides a texture of the graph, a parameter past the graph's first "
                           "four registers, or a parameter of a graph whose World Position Offset moves the vertices.");
        return;
    }
    if(own_draw.empty())
    {
        ImGui::TextWrapped("Draws on its own until its shared material is loaded and its overrides are applied to it.");
        return;
    }
    ImGui::TextWrapped("Draws on its own: %s is overridden.", own_draw.c_str());
    ImGui::SetItemTooltipEx("Textures, tiling and modes are per material: overriding one gives the model a draw of "
                            "its own. Colors and numbers do not.");
}

/// Marks the values the instance overrides, and reverts the one whose context menu asks for it.
auto make_instance_marks(const material_instance& instance, hpp::optional<entt::id_type>& reverted)
    -> property_override_marks
{
    property_override_marks marks;
    marks.get_mark = [&instance](const std::string& path)
    {
        return instance.is_overridden(get_property_id(path)) ? override_mark::overridden : override_mark::none;
    };
    marks.revert = [&reverted](const std::string& path)
    {
        reverted = get_property_id(path);
    };
    marks.revert_label = "Revert to Shared Material";
    marks.overridden_note = "This model overrides the shared material's value.";
    marks.marker_color = INSTANCE_OVERRIDE_COLOR;
    return marks;
}

/// The path segments of a graph material's overrides, as the instance saves them (material_instance's SAVE).
constexpr const char* GRAPH_PARAMETERS_SEGMENT = "graph_parameters";
constexpr const char* GRAPH_TEXTURES_SEGMENT = "graph_textures";

/// A graph override a row's path names: a parameter or a texture node, by name.
struct graph_override_ref
{
    bool is_texture{};
    std::string name;
};

auto parse_graph_override_path(const std::string& path) -> hpp::optional<graph_override_ref>
{
    for(const bool is_texture : {false, true})
    {
        const std::string prefix = std::string(is_texture ? GRAPH_TEXTURES_SEGMENT : GRAPH_PARAMETERS_SEGMENT) + "/";
        if(path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0)
        {
            return graph_override_ref{is_texture, path.substr(prefix.size())};
        }
    }
    return {};
}

/// Marks the graph parameters and textures the instance overrides, and reverts the one whose context menu asks.
auto make_graph_override_marks(const material_instance& instance, hpp::optional<graph_override_ref>& reverted)
    -> property_override_marks
{
    property_override_marks marks;
    marks.get_mark = [&instance](const std::string& path)
    {
        const auto ref = parse_graph_override_path(path);
        if(!ref)
        {
            return override_mark::none;
        }
        const bool is_overridden =
            ref->is_texture ? instance.is_graph_texture_overridden(ref->name) : instance.is_graph_parameter_overridden(ref->name);
        return is_overridden ? override_mark::overridden : override_mark::none;
    };
    marks.revert = [&reverted](const std::string& path)
    {
        reverted = parse_graph_override_path(path);
    };
    marks.revert_label = "Revert to Shared Material";
    marks.overridden_note = "This model overrides the shared material's value.";
    marks.marker_color = INSTANCE_OVERRIDE_COLOR;
    return marks;
}

/// The path of an instance's graph override row inside the component, as the instance saves it: for marking the row
/// when the selected entities' values differ.
auto make_graph_row_path(rtti::context& ctx, const char* segment, const std::string& name) -> std::string
{
    return ctx.get_cached<prefab_override_context>().get_row_path() + "/" + segment + "/" + name;
}

/// What the graph rows of a frame did to the instance or the material.
struct graph_row_changes
{
    /// What the rows belong to, which their undo steps are named under: the slot, or the material.
    std::string owner;
    bool is_changed{};
    bool is_finished{};
    /// The undo step of the row that changed last.
    std::string step_name;

    /// Takes a change of the row whose undo step is @p step.
    void note_change(const std::string& step)
    {
        is_changed = true;
        step_name = step;
    }
};

/// The undo step of the graph row of @p label, whose value is the last item drawn: undo and redo of it point there.
auto end_graph_row_value(rtti::context& ctx, const graph_row_changes& changes, const std::string& label) -> std::string
{
    auto step = make_property_proxy_name(changes.owner, label);
    focus_row_on_undo_redo(ctx, step);
    return step;
}

/// The label of a graph parameter, texture or switch row: its name as written, or an id ("color_map") in words
/// ("Color Map").
auto make_graph_row_label(const std::string& name) -> std::string
{
    if(name.find(' ') != std::string::npos || name.find('_') == std::string::npos)
    {
        return name;
    }
    std::string label;
    bool starts_word = true;
    for(const char c : name)
    {
        if(c == '_')
        {
            label += ' ';
            starts_word = true;
            continue;
        }
        label += starts_word ? char(std::toupper(static_cast<unsigned char>(c))) : c;
        starts_word = false;
    }
    return label;
}

/// Whether texture @p index of @p textures is the first of its name: one name (a function called twice) is one row.
auto is_first_texture_of_name(const std::vector<material_graph_texture>& textures, size_t index) -> bool
{
    return std::none_of(textures.begin(),
                        textures.begin() + std::ptrdiff_t(index),
                        [&](const material_graph_texture& texture)
                        {
                            return texture.name == textures[index].name;
                        });
}

/// The row's hint: the graph's description of it, else @p fallback.
auto make_graph_row_tooltip(const std::string& description, const char* fallback) -> std::string
{
    return description.empty() ? std::string(fallback) : description;
}

/// The component of @p parameter the Fade of @p graph's Opaque surface reads: 0 to 3 (x or r to w or a); none when the
/// surface is not Opaque or its Fade reads something else.
auto find_fade_component(const material_graph& graph, const material_graph_parameter& parameter) -> hpp::optional<int>
{
    const int output = find_material_graph_output(graph);
    if(output < 0 || get_material_blend_mode(graph.nodes[size_t(output)]) != material_blend_mode::opaque)
    {
        return {};
    }
    const auto* fade = find_material_graph_input(graph.nodes[size_t(output)], MATERIAL_FADE_PIN);
    const auto source = fade != nullptr ? parse_material_graph_link(fade->link) : material_graph_link_end{};
    if(source.node.empty() || source.node != parameter.node_id || source.components.size() > 1)
    {
        return {};
    }
    // A whole value is a scalar's own; a pin named for one component reads that one ("a" of a colour).
    const auto& component = source.components.empty() ? source.pin : source.components;
    const int index = component.size() == 1 ? get_material_component_index(component.front()) : 0;
    return index >= 0 ? hpp::optional<int>(index) : hpp::optional<int>();
}

/// The note under a parameter whose value fades an Opaque surface, while the value the Fade reads is below 1: what the
/// fade does, and what makes it the Opacity instead.
void add_fade_note(row_notes& notes,
                   const graph_material& graph,
                   const material_graph_parameter& parameter,
                   const math::vec4& value)
{
    const auto component = find_fade_component(graph.get_graph(), parameter);
    if(!component || !(value[*component] < 1.0f))
    {
        return;
    }
    row_note note;
    note.is_warning = false;
    note.text = *component == 3
                    ? "The alpha fades the surface where the camera sees it. Its shadow and the GI keep it "
                      "whole. A see-through Blend Mode, such as Dithered, makes the alpha its Opacity instead."
                    : "The value fades the surface where the camera sees it. Its shadow and the GI keep it "
                      "whole.";
    notes.add(parameter.name, std::move(note));
}

/// One parameter's row, its value as the instance draws it, edited as the graph edits its default; an edit overrides
/// it.
void draw_graph_parameter_row(rtti::context& ctx,
                              material_instance& instance,
                              const graph_material& graph,
                              const material_graph_parameter& parameter,
                              graph_row_changes& changes)
{
    auto value = instance.get_graph_parameter(parameter.name).value_or(parameter.default_value);
    row_notes notes(&instance);
    add_fade_note(notes, graph, parameter, value);
    property_layout layout;
    layout.set_data(make_graph_row_label(parameter.name),
                    make_graph_row_tooltip(parameter.description,
                                           "A parameter of the material graph. Overriding it keeps a model in its "
                                           "shared material's draw while it is among the graph's first four registers."));
    layout.set_mixed_path(make_graph_row_path(ctx, GRAPH_PARAMETERS_SEGMENT, parameter.name));
    layout.push_layout();
    current_row_scope row(&instance, parameter.name, &value);
    const auto edit = inspect_vector_value(ctx, value, make_parameter_value_style(graph.get_graph(), parameter));
    const auto step = end_graph_row_value(ctx, changes, make_graph_row_label(parameter.name));
    current_row_scope::draw_notes();
    changes.is_finished = changes.is_finished || edit.edit_finished;
    if(edit.changed && instance.set_graph_parameter(parameter.name, value))
    {
        changes.note_change(step);
    }
}

/// The texture nodes a graph shows as colors, found at the first row that asks and kept for the rows drawn after it.
class graph_color_nodes
{
public:
    explicit graph_color_nodes(const material_graph& graph) : graph_(graph)
    {
    }

    auto contains(const std::string& node_id) -> bool
    {
        if(!ids_)
        {
            ids_ = find_material_graph_color_textures(graph_);
        }
        return std::find(ids_->begin(), ids_->end(), node_id) != ids_->end();
    }

private:
    const material_graph& graph_;
    hpp::optional<std::vector<std::string>> ids_;
};

/// Puts on the row of @p texture, a node of the graph of @p colors, that the image @p shown it shows as a color is read
/// as data.
void add_graph_color_space_note(rtti::context& ctx,
                                row_notes& notes,
                                graph_color_nodes& colors,
                                const material_graph_texture& texture,
                                const asset_handle<gfx::texture>& shown)
{
    if(asset_actions::is_color_space_undecided(ctx, shown) && colors.contains(texture.node_id))
    {
        add_color_space_note(ctx, notes, texture.name, shown);
    }
}

/// One texture node's row, the texture the instance samples; picking one overrides it.
void draw_graph_texture_row(rtti::context& ctx,
                            material_instance& instance,
                            graph_color_nodes& colors,
                            const material_graph_texture& texture,
                            graph_row_changes& changes)
{
    auto handle = instance.get_graph_texture(texture.name);
    row_notes notes(&instance);
    add_graph_color_space_note(ctx, notes, colors, texture, handle);
    property_layout layout;
    layout.set_notes_row(&instance, texture.name);
    layout.set_data(make_graph_row_label(texture.name),
                    make_graph_row_tooltip(texture.description,
                                           "A texture node of the material graph. Overriding it gives a model a draw "
                                           "of its own."));
    layout.set_mixed_path(make_graph_row_path(ctx, GRAPH_TEXTURES_SEGMENT, texture.name));
    layout.push_layout();
    const current_row_scope row(&instance, texture.name, &handle);
    entt::meta_any value = entt::forward_as_meta(handle);
    var_info info;
    info.is_property = true;
    const auto result = inspect_var(ctx, value, make_proxy(value, texture.name), info);
    const auto step = end_graph_row_value(ctx, changes, make_graph_row_label(texture.name));
    changes.is_finished = changes.is_finished || result.edit_finished;
    if(result.changed && instance.set_graph_texture(texture.name, handle))
    {
        changes.note_change(step);
        if(colors.contains(texture.node_id))
        {
            asset_actions::use_srgb_for_scene_texture(ctx, handle);
        }
    }
}

/// Whether going from @p before to @p after changes the generated code (a Static Switch), not values alone.
auto is_code_edit(const material_graph& before, const material_graph& after) -> bool
{
    return !has_same_material_graph_code(before, after);
}

/// Puts @p graph into the graph material @p asset holds and saves it: what each step of an edit of its rows does, done
/// and undone. A graph of new code (a Static Switch) is saved from a copy, and reaches the loaded material with the
/// shader its compile makes.
void write_graph_material_graph(rtti::context& ctx, const asset_handle<material>& asset, const material_graph& graph)
{
    if(!asset_actions::is_project_asset(asset.id()))
    {
        return;
    }
    const auto loaded = asset.try_get();
    auto* mat = loaded && !asset_handle<material>::is_empty(loaded) ? loaded->safe_cast<graph_material>() : nullptr;
    if(mat == nullptr || is_code_edit(mat->get_graph(), graph))
    {
        // New code, or a material still loading (the reload a save started), is written from a copy: the loaded
        // material keeps its graph and its shader until the recompile the save starts reloads both, so no draw binds
        // the new layout to the old shader.
        asset_actions::save_material_graph(ctx, asset, graph);
        return;
    }
    mat->set_graph(graph);
    asset_writer::atomic_save_to_file(asset.id(), asset);
    ctx.get_cached<thumbnail_manager>().regenerate_thumbnail(asset.uid());
}

} // namespace

void record_graph_material_edit(rtti::context& ctx,
                                const asset_handle<material>& asset,
                                material_graph before,
                                material_graph after,
                                const std::string& step_name)
{
    if(!asset_actions::is_project_asset(asset.id()))
    {
        APPLOG_ERROR("{} Its graph was not changed.", asset_actions::get_shipped_asset_note(asset.id()));
        return;
    }
    asset_actions::use_srgb_for_new_color_textures(ctx, before, after);
    auto& em = ctx.get_cached<editing_manager>();
    em.do_action<tracked_editor_state_action_t>(
        step_name,
        [&ctx, asset, after = std::move(after)]()
        {
            write_graph_material_graph(ctx, asset, after);
        },
        [&ctx, asset, before = std::move(before)]()
        {
            write_graph_material_graph(ctx, asset, before);
        });
}

namespace
{
/// Whether a parameter or texture of @p mat comes from a node of its own graph, so the graph's rows can edit it: one
/// inside a material function is the function's.
auto is_own_graph_node(const graph_material& mat, const std::string& node_id) -> bool
{
    return find_material_graph_node(mat.get_graph(), node_id) >= 0;
}

/// One parameter's row of a graph material: its default; an edit writes it into @p edited, a copy of the graph.
void draw_graph_default_row(rtti::context& ctx,
                            const graph_material& mat,
                            const material_graph_parameter& parameter,
                            hpp::optional<material_graph>& edited,
                            graph_row_changes& changes)
{
    auto value = parameter.default_value;
    const bool is_own = is_own_graph_node(mat, parameter.node_id);
    row_notes notes(&mat);
    add_fade_note(notes, mat, parameter, value);
    property_layout layout(make_graph_row_label(parameter.name),
                           make_graph_row_tooltip(parameter.description,
                                                  is_own ? "A parameter of the material graph: its default, which "
                                                           "material instances and scripts may change."
                                                         : "A parameter of a material function the graph calls: its "
                                                           "default is the function's."));
    current_row_scope row(&mat, parameter.name, &value);
    ImGui::BeginDisabled(!is_own || ImGui::IsReadonly());
    const auto edit = inspect_vector_value(ctx, value, make_parameter_value_style(mat.get_graph(), parameter));
    ImGui::EndDisabled();
    const auto step = end_graph_row_value(ctx, changes, make_graph_row_label(parameter.name));
    current_row_scope::draw_notes();
    changes.is_finished = changes.is_finished || edit.edit_finished;
    if(edit.changed)
    {
        if(!edited)
        {
            edited = mat.get_graph();
        }
        if(set_material_graph_parameter_default(*edited, parameter.node_id, value))
        {
            changes.note_change(step);
        }
    }
}

/// One texture node's row of a graph material: the texture it reads; picking one writes it into @p edited.
void draw_graph_default_texture_row(rtti::context& ctx,
                                    const graph_material& mat,
                                    graph_color_nodes& colors,
                                    const material_graph_texture& texture,
                                    hpp::optional<material_graph>& edited,
                                    graph_row_changes& changes)
{
    auto handle = texture.texture;
    const bool is_own = is_own_graph_node(mat, texture.node_id);
    row_notes notes(&mat);
    add_graph_color_space_note(ctx, notes, colors, texture, handle);
    property_layout layout;
    layout.set_data(make_graph_row_label(texture.name),
                    make_graph_row_tooltip(texture.description,
                                           is_own ? "A texture node of the material graph: the texture it reads."
                                                  : "A texture node of a material function the graph calls: its "
                                                    "texture is the function's."));
    layout.set_notes_row(&mat, texture.name);
    layout.push_layout();
    const current_row_scope row(&mat, texture.name, &handle);
    entt::meta_any value = entt::forward_as_meta(handle);
    var_info info;
    info.is_property = true;
    info.read_only = !is_own;
    const auto result = inspect_var(ctx, value, make_proxy(value, texture.name), info);
    const auto step = end_graph_row_value(ctx, changes, make_graph_row_label(texture.name));
    changes.is_finished = changes.is_finished || result.edit_finished;
    if(result.changed && is_own)
    {
        if(!edited)
        {
            edited = mat.get_graph();
        }
        if(set_material_graph_node_texture(*edited, texture.node_id, handle))
        {
            changes.note_change(step);
        }
    }
}

/// One named Static Switch's row: a checkbox; a change writes it into @p edited, and the material compiles again.
void draw_graph_static_switch_row(rtti::context& ctx,
                                  const graph_material& mat,
                                  const material_graph_static_switch& entry,
                                  hpp::optional<material_graph>& edited,
                                  graph_row_changes& changes)
{
    property_layout layout(make_graph_row_label(entry.name),
                           make_graph_row_tooltip(entry.description,
                                                  "A Static Switch of the material graph: it picks code when the "
                                                  "material compiles, so a change compiles the material again."));
    bool value = entry.value;
    ImGui::BeginDisabled(ImGui::IsReadonly());
    const bool is_toggled = ImGui::Checkbox(("##" + entry.node_id).c_str(), &value);
    ImGui::EndDisabled();
    const auto step = end_graph_row_value(ctx, changes, make_graph_row_label(entry.name));
    if(!is_toggled)
    {
        return;
    }
    if(!edited)
    {
        edited = mat.get_graph();
    }
    if(set_material_graph_static_switch(*edited, entry.node_id, value))
    {
        changes.note_change(step);
        changes.is_finished = true;
    }
}

/// The row naming how the graph describes the surface, and its hint.
constexpr const char* WORKFLOW_ROW_LABEL = "Workflow";
constexpr const char* WORKFLOW_ROW_TOOLTIP = "How the graph describes the surface, set on its Surface Output in the "
                                             "Material Graph. Metallic: Base Color, Metallic and Roughness. Specular: "
                                             "Base Color is the diffuse color, with Specular and Glossiness, which the "
                                             "shader converts per pixel.";

/// The surface's workflow, read only: the graph's Surface Output sets it, and the Material Graph edits it.
void draw_graph_workflow_row(rtti::context& ctx, const graph_material& mat)
{
    if(!match_row_filter(ctx, WORKFLOW_ROW_LABEL).is_shown)
    {
        return;
    }
    std::string text = get_material_graph_workflow_label(mat.get_graph());
    entt::meta_any var = entt::forward_as_meta(text);
    const auto var_proxy = make_proxy(var);
    var_info info;
    info.is_property = true;
    info.read_only = true;
    property_layout layout(WORKFLOW_ROW_LABEL, WORKFLOW_ROW_TOOLTIP);
    inspect_var(ctx, var, var_proxy, info);
}

constexpr const char* BLEND_MODE_ROW_LABEL = "Blend Mode";
constexpr const char* BLEND_MODE_ROW_TOOLTIP = "How the surface covers what is behind it, the Surface Output's Blend Mode. "
                                               "Opaque covers it, and Dithered leaves out pixels by the Opacity. "
                                               "Translucent, Premultiplied, Additive and Modulate blend over the scene "
                                               "after the lighting. A change compiles the material again.";
constexpr const char* SHADING_MODEL_ROW_LABEL = "Shading Model";
constexpr const char* SHADING_MODEL_ROW_TOOLTIP = "Which light the surface takes, set on its Surface Output in the Material "
                                                  "Graph. Unlit shows its Emissive alone.";

/// A surface material's Blend Mode: a choice; a change writes it into @p edited, and the material compiles again.
void draw_graph_blend_mode_row(rtti::context& ctx,
                               const graph_material& mat,
                               hpp::optional<material_graph>& edited,
                               graph_row_changes& changes)
{
    if(mat.get_domain() != material_domain::surface || !match_row_filter(ctx, BLEND_MODE_ROW_LABEL).is_shown)
    {
        return;
    }
    property_layout layout(BLEND_MODE_ROW_LABEL, BLEND_MODE_ROW_TOOLTIP);
    const material_blend_mode current = get_material_graph_blend_mode(edited ? *edited : mat.get_graph());
    hpp::optional<material_blend_mode> picked;
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::BeginDisabled(ImGui::IsReadonly());
    if(ImGui::BeginCombo("##blend_mode", get_material_blend_mode_label(current)))
    {
        for(uint32_t i = 0; i < MATERIAL_BLEND_MODE_COUNT; ++i)
        {
            const auto mode = material_blend_mode(i);
            if(ImGui::Selectable(get_material_blend_mode_label(mode), mode == current) && mode != current)
            {
                picked = mode;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    const auto step = end_graph_row_value(ctx, changes, BLEND_MODE_ROW_LABEL);
    if(!picked)
    {
        return;
    }
    if(!edited)
    {
        edited = mat.get_graph();
    }
    if(apply_material_graph_blend_mode(*edited, *picked))
    {
        changes.note_change(step);
        changes.is_finished = true;
    }
}

/// A surface material's Shading Model, read only: the graph's Surface Output sets it, and the Material Graph edits it.
void draw_graph_shading_model_row(rtti::context& ctx, const graph_material& mat)
{
    if(mat.get_domain() != material_domain::surface || !match_row_filter(ctx, SHADING_MODEL_ROW_LABEL).is_shown)
    {
        return;
    }
    std::string text = get_material_shading_model_label(get_material_graph_shading_model(mat.get_graph()));
    entt::meta_any var = entt::forward_as_meta(text);
    const auto var_proxy = make_proxy(var);
    var_info info;
    info.is_property = true;
    info.read_only = true;
    property_layout layout(SHADING_MODEL_ROW_LABEL, SHADING_MODEL_ROW_TOOLTIP);
    inspect_var(ctx, var, var_proxy, info);
}

/// A graph material's workflow, Blend Mode and Shading Model, then its parameter, texture and switch rows, under their
/// headers, as the inspector's filter shows them.
void draw_graph_default_rows(rtti::context& ctx, const graph_material& mat, hpp::optional<material_graph>& edited, graph_row_changes& changes)
{
    draw_graph_workflow_row(ctx, mat);
    draw_graph_blend_mode_row(ctx, mat, edited, changes);
    draw_graph_shading_model_row(ctx, mat);
    bool has_header = false;
    for(const auto& parameter : mat.get_parameters())
    {
        if(match_row_filter(ctx, make_graph_row_label(parameter.name)).is_shown)
        {
            if(!std::exchange(has_header, true))
            {
                draw_property_header("Parameters", true);
            }
            draw_graph_default_row(ctx, mat, parameter, edited, changes);
        }
    }
    has_header = false;
    graph_color_nodes colors(mat.get_graph());
    const auto& textures = mat.get_textures();
    for(size_t index = 0; index < textures.size(); ++index)
    {
        const auto& texture = textures[index];
        if(is_first_texture_of_name(textures, index) && match_row_filter(ctx, make_graph_row_label(texture.name)).is_shown)
        {
            if(!std::exchange(has_header, true))
            {
                draw_property_header("Textures", true);
            }
            draw_graph_default_texture_row(ctx, mat, colors, texture, edited, changes);
        }
    }
    has_header = false;
    for(const auto& entry : mat.get_static_switches())
    {
        if(match_row_filter(ctx, entry.name).is_shown)
        {
            if(!std::exchange(has_header, true))
            {
                draw_property_header("Switches", true);
            }
            draw_graph_static_switch_row(ctx, mat, entry, edited, changes);
        }
    }
}

/// The slot's value under @p step_name, which names one of its rows: the undo step of that row's edit or revert takes
/// the name, so undo and redo point at the row, not at the end of the slot.
auto make_row_proxy(const meta_any_proxy& slot_proxy, const std::string& step_name) -> meta_any_proxy
{
    meta_any_proxy row_proxy;
    row_proxy.impl->parent = slot_proxy.impl;
    row_proxy.impl->type_name = slot_proxy.impl->type_name;
    row_proxy.impl->name = step_name;
    row_proxy.impl->getter = [parent_proxy = slot_proxy](entt::meta_any& result)
    {
        return parent_proxy.impl->getter(result);
    };
    row_proxy.impl->setter =
        [parent_proxy = slot_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        return parent_proxy.impl->setter(parent_proxy, value, execution_count);
    };
    return row_proxy;
}

/**
 * @brief Draws a graph material's parameters and textures as the instance draws them, and records what an edit or a
 * revert of one changed as an undo step named after its row.
 */
auto inspect_graph_overrides(rtti::context& ctx,
                             material_instance& instance,
                             const graph_material& graph,
                             const meta_any_proxy& slot_proxy,
                             const entt::meta_custom& custom) -> inspect_result
{
    inspect_result result{};
    if(graph.get_parameters().empty() && graph.get_textures().empty())
    {
        return result;
    }
    const material_instance before = instance;
    hpp::optional<graph_override_ref> reverted;
    graph_row_changes changes;
    changes.owner = slot_proxy.impl->name;
    {
        property_override_scope marked(ctx, {}, make_graph_override_marks(instance, reverted));
        inspect_without_undo_scope no_undo;
        auto& view = ctx.get_cached<property_override_view>();
        view.push_segment(GRAPH_PARAMETERS_SEGMENT);
        for(const auto& parameter : graph.get_parameters())
        {
            view.push_segment(parameter.name);
            if(match_row_filter(ctx, make_graph_row_label(parameter.name)).is_shown)
            {
                draw_graph_parameter_row(ctx, instance, graph, parameter, changes);
            }
            view.pop_segment();
        }
        view.pop_segment();
        view.push_segment(GRAPH_TEXTURES_SEGMENT);
        graph_color_nodes colors(graph.get_graph());
        const auto& textures = graph.get_textures();
        for(size_t index = 0; index < textures.size(); ++index)
        {
            const auto& texture = textures[index];
            if(!is_first_texture_of_name(textures, index))
            {
                continue;
            }
            view.push_segment(texture.name);
            if(match_row_filter(ctx, make_graph_row_label(texture.name)).is_shown)
            {
                draw_graph_texture_row(ctx, instance, colors, texture, changes);
            }
            view.pop_segment();
        }
        view.pop_segment();
    }
    if(reverted)
    {
        reverted->is_texture ? instance.revert_graph_texture(reverted->name) : instance.revert_graph_parameter(reverted->name);
        changes.note_change(make_property_proxy_name(changes.owner, make_graph_row_label(reverted->name)));
        changes.is_finished = true;
    }
    if(!changes.is_changed)
    {
        result.edit_finished = changes.is_finished;
        return result;
    }
    result.changed = true;
    result.edit_finished = changes.is_finished;
    meta_any_proxy step_proxy = make_row_proxy(slot_proxy, changes.step_name);
    add_property_action(ctx,
                        ctx.get_cached<prefab_override_context>(),
                        result,
                        step_proxy,
                        entt::meta_any{before},
                        entt::meta_any{instance},
                        custom);
    return result;
}

/// Applies a row's revert, or the edits made on the view, to the instance, and records the change as the undo step of
/// the row that changed.
auto apply_row_change(rtti::context& ctx,
                      material_instance& instance,
                      entt::meta_any& view,
                      const material& values,
                      const meta_any_proxy& slot_proxy,
                      const hpp::optional<entt::id_type>& reverted,
                      const entt::meta_custom& custom) -> inspect_result
{
    const material_instance before = instance;
    entt::meta_data row{};
    if(reverted)
    {
        instance.revert(*reverted);
        row = view.type().data(*reverted);
    }
    else
    {
        const auto changes = override_changed_values(instance, values);
        if(!changes.overridden.empty())
        {
            row = view.type().data(changes.overridden.back());
        }
    }
    inspect_result result{};
    result.changed = true;
    result.edit_finished = reverted.has_value();
    meta_any_proxy step_proxy =
        row ? make_row_proxy(slot_proxy, make_property_proxy_name(slot_proxy.impl->name, row)) : slot_proxy;
    add_property_action(ctx,
                        ctx.get_cached<prefab_override_context>(),
                        result,
                        step_proxy,
                        entt::meta_any{before},
                        entt::meta_any{instance},
                        custom);
    return result;
}

/// A color as the theme sets it: the value under the first push of it this frame.
auto get_theme_color(ImGuiCol color) -> ImVec4
{
    for(const auto& pushed : ImGui::GetCurrentContext()->ColorStack)
    {
        if(pushed.Col == color)
        {
            return pushed.BackupValue;
        }
    }
    return ImGui::GetStyleColorVec4(color);
}

/**
 * @brief While alive, text is drawn in the base font and the theme's colors when the slot is drawn as a prefab
 * instance's override: the slot is one prefab override, so its values show the material instance's own overrides.
 */
class unmarked_slot_scope
{
public:
    explicit unmarked_slot_scope(rtti::context& ctx)
    {
        const auto& prefab_marks = ctx.get_cached<prefab_override_context>();
        is_pushed_ = prefab_marks.is_active && prefab_marks.is_path_overridden();
        if(!is_pushed_)
        {
            return;
        }
        ImGui::PushFont(ImGui::Font::Regular);
        ImGui::PushStyleColor(ImGuiCol_Text, get_theme_color(ImGuiCol_Text));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, get_theme_color(ImGuiCol_CheckMark));
    }

    ~unmarked_slot_scope()
    {
        if(is_pushed_)
        {
            ImGui::PopStyleColor(2);
            ImGui::PopFont();
        }
    }

    unmarked_slot_scope(const unmarked_slot_scope&) = delete;
    auto operator=(const unmarked_slot_scope&) -> unmarked_slot_scope& = delete;

private:
    bool is_pushed_{};
};
} // namespace

auto inspector_asset_handle_material::inspect_graph(rtti::context& ctx, const asset_handle<material>& data, graph_material& mat)
    -> inspect_result
{
    draw_graph_material_header(ctx, data, mat);
    hpp::optional<material_graph> edited;
    graph_row_changes changes;
    changes.owner = data.name();
    {
        inspect_without_undo_scope no_undo;
        draw_graph_default_rows(ctx, mat, edited, changes);
    }
    // The rows of a material the project does not own are drawn read only, and nothing they report reaches the
    // loaded material, which every project's scenes draw.
    if(!asset_actions::is_project_asset(data.id()))
    {
        return {};
    }
    if(edited && changes.is_changed && is_code_edit(mat.get_graph(), *edited))
    {
        // A Static Switch is one finished step that changes the code: it goes to the file alone (write_graph_material_graph).
        record_graph_material_edit(ctx, data, mat.get_graph(), std::move(*edited), changes.step_name);
        edited.reset();
    }
    if(edited && changes.is_changed)
    {
        // The rows edit the loaded material while a drag goes on; the file and the undo step take the edit once it
        // is finished.
        if(!graph_edit_ || graph_edit_->asset != data.uid())
        {
            graph_edit_ = graph_edit{data.uid(), mat.get_graph(), {}};
        }
        graph_edit_->step_name = changes.step_name;
        mat.set_graph(std::move(*edited));
    }
    if(changes.is_finished && graph_edit_ && graph_edit_->asset == data.uid())
    {
        record_graph_material_edit(ctx, data, std::move(graph_edit_->before), mat.get_graph(), graph_edit_->step_name);
        graph_edit_.reset();
    }
    inspect_result result{};
    result.changed = changes.is_changed;
    result.edit_finished = changes.is_finished;
    return result;
}

auto inspector_material_instance::get_rows_object(const entt::meta_any& value) const -> entt::meta_any
{
    const auto* data = value.try_cast<material_instance>();
    const auto shared = data != nullptr ? data->get_shared_material().get() : nullptr;
    if(!shared || asset_handle<material>::is_empty(shared))
    {
        return {};
    }
    return make_material_view(*shared);
}

auto inspector_material_instance::holds_row_name(const entt::meta_any& value, const std::string& lowercase_text) const -> bool
{
    const auto* data = value.try_cast<material_instance>();
    const auto shared = data != nullptr ? data->get_shared_material().get() : nullptr;
    const auto* graph = shared ? shared->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr)
    {
        return false;
    }
    const auto& parameters = graph->get_parameters();
    const auto& textures = graph->get_textures();
    return std::any_of(parameters.begin(),
                       parameters.end(),
                       [&](const material_graph_parameter& parameter)
                       {
                           return holds_text(make_graph_row_label(parameter.name), lowercase_text);
                       }) ||
           std::any_of(textures.begin(),
                       textures.end(),
                       [&](const material_graph_texture& texture)
                       {
                           return holds_text(make_graph_row_label(texture.name), lowercase_text);
                       });
}

auto inspector_material_instance::has_overridden_rows(const entt::meta_any& value) const -> bool
{
    const auto* data = value.try_cast<material_instance>();
    return data != nullptr && data->has_overrides();
}

auto inspector_material_instance::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<material_instance&>();
    inspect_result result{};
    const auto& shared_handle = data.get_shared_material();
    const auto shared = shared_handle.get();
    if(!shared || asset_handle<material>::is_empty(shared))
    {
        ImGui::TextDisabled("No shared material is set.");
        return result;
    }
    // A block: the slot's row folds the values out, and they line up with the model's other rows.
    const unmarked_slot_scope unmarked(ctx);
    auto values = make_instance_values(data, *shared);
    auto view = make_material_view(*values);
    // One item, which undo and redo of a step of the whole slot (Revert All) point at.
    ImGui::BeginGroup();
    // A text search shows the matching rows only: the slot's status and its Revert All are no rows.
    const bool is_searching = !ctx.get_cached<inspector_context>().filter.text.empty();
    if(!is_searching)
    {
        draw_instance_status(data, view.type(), shared_handle.name());
    }
    // The values are edited on a copy, as the shared material with the overrides; what changed becomes overrides of
    // the instance, and the instance is what the model's undo step records. The rows are named after the slot, as
    // that step is (make_row_proxy).
    hpp::optional<entt::id_type> reverted;
    inspect_result view_result;
    {
        property_override_scope marked(ctx, {}, make_instance_marks(data, reverted));
        inspect_without_undo_scope no_undo;
        view_result = ::unravel::inspect_var(ctx, view, make_proxy(view, var_proxy.impl->name));
    }
    if(reverted || view_result.changed)
    {
        result |= apply_row_change(ctx, data, view, *values, var_proxy, reverted, custom);
    }
    result.edit_finished |= view_result.edit_finished;
    if(const auto* graph = shared->safe_cast<graph_material>())
    {
        result |= inspect_graph_overrides(ctx, data, *graph, var_proxy, custom);
    }
    if(data.has_overrides() && !is_searching)
    {
        if(ImGui::Button("Revert All"))
        {
            data.revert_all();
            result.changed = true;
            result.edit_finished = true;
        }
        ImGui::SetItemTooltipEx("Drop every override: it draws exactly like its shared material.");
    }
    ImGui::EndGroup();
    return result;
}

namespace
{
/// Above a model's tabs: the textures its materials name that its import did not find, and what to do about it.
void draw_missing_textures_banner(const asset_handle<mesh>& data, const std::vector<std::string>& missing)
{
    constexpr size_t MAX_LISTED = 8;
    std::string list;
    for(size_t i = 0; i < math::min(missing.size(), MAX_LISTED); ++i)
    {
        list += "\n" + missing[i];
    }
    if(missing.size() > MAX_LISTED)
    {
        list += fmt::format("\nand {} more", missing.size() - MAX_LISTED);
    }
    draw_inspector_banner("##missing_textures_banner",
                          ICON_MDI_ALERT,
                          imgui_style::get_warning_color_u32(),
                          missing.size() == 1 ? std::string("A texture was not found")
                                              : fmt::format("{} textures were not found", missing.size()),
                          "Put them beside the model or in a Textures folder above it, then press Reimport." + list,
                          [&]()
                          {
                              if(ImGui::Button(ICON_MDI_REFRESH " Reimport"))
                              {
                                  asset_actions::reimport(data);
                              }
                          });
}
} // namespace

auto inspector_asset_handle_mesh::inspect_as_property(rtti::context& ctx, asset_handle<mesh>& data) -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};

    result |= pick_asset(em, tm, am, data, ex::get_type<mesh>());
    return result;
}

auto inspector_asset_handle_mesh::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<mesh>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    if(inspected_asset_ != data || inspected_version_ != data.version())
    {
        inspected_asset_ = data;
        inspected_version_ = data.version();
        importer_ = nullptr;
        missing_textures_ = asset_compiler::read_missing_textures(asset_reader::resolve_compiled_path<mesh>(data.id()).string());
    }

    auto& am = ctx.get_cached<asset_manager>();
    inspect_result result{};

    if(!missing_textures_.empty())
    {
        draw_missing_textures_banner(data, missing_textures_);
    }

    if(ImGui::BeginTabBar("asset_handle_mesh",
                          ImGuiTabBarFlags_NoCloseWithMiddleMouseButton | ImGuiTabBarFlags_FittingPolicyScroll))
    {
        if(ImGui::BeginTabItem(ex::get_type(data.extension()).c_str()))
        {
            ImGui::BeginChild(ex::get_type(data.extension()).c_str());

            if(data)
            {
                var_info mesh_var_info;
                mesh_var_info.read_only = true;
                mesh_var_info.is_copyable = false;

                auto mesh_var_proxy = make_asset_proxy<mesh>(var, var_proxy);

                entt::meta_any mesh_var;
                if(mesh_var_proxy.impl->getter(mesh_var))
                {
                    result |= ::unravel::inspect_var(ctx, mesh_var, mesh_var_proxy, mesh_var_info);
                }
            }

            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        if(ImGui::BeginTabItem("Import"))
        {
            auto meta = am.get_metadata(data.uid());

            auto base_importer = meta.meta.importer;

            auto importer = safe_pointer_cast<mesh_importer_meta>(base_importer);

            if(importer)
            {
                if(!importer_)
                {
                    importer_ = std::make_shared<mesh_importer_meta>(*importer);
                }

                if(ImGui::BeginTabBar("asset_handle_mesh_import",
                                      ImGuiTabBarFlags_NoCloseWithMiddleMouseButton |
                                          ImGuiTabBarFlags_FittingPolicyScroll))
                {
                    if(ImGui::BeginTabItem("Model"))
                    {
                        result |= ::unravel::inspect(ctx, importer_->model);

                        ImGui::EndTabItem();
                    }

                    if(ImGui::BeginTabItem("Sdf"))
                    {
                        result |= ::unravel::inspect(ctx, importer_->sdf);

                        ImGui::EndTabItem();
                    }

                    if(ImGui::BeginTabItem("Cards"))
                    {
                        result |= ::unravel::inspect(ctx, importer_->cards);

                        ImGui::EndTabItem();
                    }

                    if(ImGui::BeginTabItem("Rig"))
                    {
                        result |= ::unravel::inspect(ctx, importer_->rig);

                        ImGui::EndTabItem();
                    }

                    if(ImGui::BeginTabItem("Animations"))
                    {
                        result |= ::unravel::inspect(ctx, importer_->animations);

                        ImGui::EndTabItem();
                    }

                    if(ImGui::BeginTabItem("Materials"))
                    {
                        result |= ::unravel::inspect(ctx, importer_->materials);

                        ImGui::EndTabItem();
                    }

                    ImGui::EndTabBar();
                }
            }

            draw_import_selection_note();
            ImGui::BeginDisabled(ImGui::IsReadonly());
            if(ImGui::Button("Revert"))
            {
                importer_ = {};
            }
            ImGui::SameLine();
            if(ImGui::Button("Apply") && asset_actions::is_project_asset(data.id()))
            {
                if(importer_ && importer)
                {
                    const mesh_importer_meta before = *importer;
                    *importer = *importer_;
                    apply_import_edit_to_others(ctx, before, *importer_);
                }

                editor_actions::save_import_settings(data.id(), meta.meta);
            }
            ImGui::EndDisabled();

            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    return result;
}

auto inspector_asset_handle_animation::inspect_as_property(rtti::context& ctx, asset_handle<animation_clip>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<animation_clip>());

    return result;
}

void inspector_asset_handle_animation::apply_import_settings(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    auto meta = am.get_metadata(inspected_asset_.uid());
    auto importer = safe_pointer_cast<animation_importer_meta>(meta.meta.importer);
    if(importer && importer_ && asset_actions::is_project_asset(inspected_asset_.id()))
    {
        *importer = *importer_;
        editor_actions::save_import_settings(inspected_asset_.id(), meta.meta);
    }
}

auto inspector_asset_handle_animation::has_unapplied_edits(rtti::context& ctx) const -> bool
{
    if(!committed_ || !inspected_asset_)
    {
        return false;
    }
    const auto meta = ctx.get_cached<asset_manager>().get_metadata(inspected_asset_.uid());
    const auto applied = safe_pointer_cast<animation_importer_meta>(meta.meta.importer);
    return applied && !is_same_import_settings(*committed_, *applied);
}

void inspector_asset_handle_animation::drop_staged_edits()
{
    importer_ = nullptr;
    committed_ = nullptr;
}

void inspector_asset_handle_animation::end_inspection(rtti::context& ctx)
{
    if(has_unapplied_edits(ctx))
    {
        apply_import_settings(ctx);
    }
    drop_staged_edits();
    inspected_asset_ = {};
}

void inspector_asset_handle_animation::record_import_edit(rtti::context& ctx)
{
    // A finished edit that changed nothing (a marker clicked, not moved) is neither an undo step
    // nor an unapplied change.
    if(is_same_import_settings(*committed_, *importer_))
    {
        return;
    }
    const animation_importer_meta before = *committed_;
    const animation_importer_meta after = *importer_;
    *committed_ = after;
    std::weak_ptr<animation_importer_meta> staged = importer_;
    std::weak_ptr<animation_importer_meta> committed = committed_;
    const auto restore = [staged, committed](const animation_importer_meta& settings)
    {
        auto staged_settings = staged.lock();
        auto committed_settings = committed.lock();
        if(staged_settings && committed_settings)
        {
            *staged_settings = settings;
            *committed_settings = settings;
        }
    };
    ctx.get_cached<editing_manager>().do_action<tracked_editor_state_action_t>(
        "Edit Import Settings",
        [restore, after]()
        {
            restore(after);
        },
        [restore, before]()
        {
            restore(before);
        });
}

void inspector_asset_handle_animation::draw_unapplied_bar(rtti::context& ctx)
{
    if(!has_unapplied_edits(ctx))
    {
        return;
    }
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), ICON_MDI_ALERT " Unapplied import changes");
    ImGui::SetItemTooltipEx("Apply reimports the clip with them. Showing anything else in the inspector applies them too.");
    ImGui::SameLine();
    if(ImGui::SmallButton("Apply##unapplied"))
    {
        apply_import_settings(ctx);
    }
    ImGui::SameLine();
    if(ImGui::SmallButton("Revert##unapplied"))
    {
        drop_staged_edits();
    }
    ImGui::Separator();
}

auto inspector_asset_handle_animation::inspect(rtti::context& ctx,
                                               entt::meta_any& var,
                                               const meta_any_proxy& var_proxy,
                                               const var_info& info,
                                               const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<animation_clip>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    if(inspected_asset_ != data || inspected_version_ != data.version())
    {
        const bool unapplied = has_unapplied_edits(ctx);
        // Edits nobody applied or reverted are applied rather than lost with the clip shown.
        if(unapplied && inspected_asset_ != data)
        {
            apply_import_settings(ctx);
        }
        // A reimport of the same asset keeps them staged, still offered to Apply or Revert; anything
        // else reads the settings afresh.
        if(!unapplied || inspected_asset_ != data)
        {
            drop_staged_edits();
        }
        inspected_asset_ = data;
        inspected_version_ = data.version();
    }

    auto& am = ctx.get_cached<asset_manager>();
    inspect_result result{};

    if(ImGui::BeginTabBar("asset_handle_animation",
                          ImGuiTabBarFlags_NoCloseWithMiddleMouseButton | ImGuiTabBarFlags_FittingPolicyScroll))
    {
        if(ImGui::BeginTabItem(ex::get_type(data.extension()).c_str()))
        {
            if(data)
            {
                var_info clip_var_info;
                clip_var_info.read_only = true;

                auto clip_var_proxy = make_asset_proxy<animation_clip>(var, var_proxy);

                entt::meta_any clip_var;
                if(clip_var_proxy.impl->getter(clip_var))
                {
                    result |= ::unravel::inspect_var(ctx, clip_var, clip_var_proxy, clip_var_info);
                }
            }
            ImGui::EndTabItem();
        }
        if(ImGui::BeginTabItem("Import"))
        {
            auto meta = am.get_metadata(data.uid());
            auto base_importer = meta.meta.importer;

            auto importer = safe_pointer_cast<animation_importer_meta>(base_importer);

            if(importer)
            {
                if(!importer_)
                {
                    importer_ = std::make_shared<animation_importer_meta>(*importer);
                    committed_ = std::make_shared<animation_importer_meta>(*importer);
                }
                draw_unapplied_bar(ctx);
                // The staged settings record their own undo step per finished edit.
                inspect_result import_result;
                if(importer_ && ImGui::BeginTabBar("asset_handle_mesh_import",
                                                   ImGuiTabBarFlags_NoCloseWithMiddleMouseButton |
                                                       ImGuiTabBarFlags_FittingPolicyScroll))
                {
                    inspect_without_undo_scope no_undo;
                    // The timelines are widgets of their own: shown read only, they take no input.
                    const bool is_read_only = ImGui::IsReadonly();
                    if(ImGui::BeginTabItem(ICON_MDI_MAP_MARKER " Events"))
                    {
                        ImGui::BeginDisabled(is_read_only);
                        import_result |= timeline_.draw_events(ctx, data, *importer_);
                        ImGui::EndDisabled();
                        ImGui::EndTabItem();
                    }
                    if(ImGui::BeginTabItem(ICON_MDI_CHART_BELL_CURVE " Curves"))
                    {
                        ImGui::BeginDisabled(is_read_only);
                        import_result |= timeline_.draw_curves(ctx, data, *importer_);
                        ImGui::EndDisabled();
                        ImGui::EndTabItem();
                    }
                    if(ImGui::BeginTabItem("Root Motion"))
                    {
                        import_result |= ::unravel::inspect(ctx, importer_->root_motion);
                        ImGui::EndTabItem();
                    }
                    ImGui::EndTabBar();
                }
                if(import_result.edit_finished && importer_ && !ImGui::IsReadonly())
                {
                    record_import_edit(ctx);
                }
                result.changed |= import_result.changed;
                result.edit_finished |= import_result.edit_finished;
            }

            ImGui::BeginDisabled(ImGui::IsReadonly());
            if(ImGui::Button("Revert"))
            {
                drop_staged_edits();
            }
            ImGui::SameLine();
            if(ImGui::Button("Apply"))
            {
                apply_import_settings(ctx);
            }
            ImGui::EndDisabled();

            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    return result;
}

void inspector_asset_handle_prefab::end_inspection(rtti::context& ctx)
{
    inspected_scene_.unload();
    inspected_root_ = {};
    inspected_uid_ = {};
    inspected_failed_ = false;
}

auto inspector_asset_handle_prefab::get_prefab_entity(rtti::context& ctx, const asset_handle<prefab>& prefab)
    -> entt::handle
{
    const bool is_same_prefab = inspected_uid_ == prefab.uid() && inspected_version_ == prefab.version();
    const bool cached = is_same_prefab && (inspected_failed_ || (inspected_root_ && inspected_root_.valid()));
    if(cached)
    {
        return inspected_root_;
    }

    inspected_scene_.unload();
    inspected_root_ = inspected_scene_.instantiate(prefab, false);
    inspected_uid_ = prefab.uid();
    inspected_version_ = prefab.version();
    // A prefab that did not load (broken, or in a layout this build refuses) has nothing to inspect.
    inspected_failed_ = !inspected_root_;
    if(inspected_failed_)
    {
        return inspected_root_;
    }

    // An instance of the prefab that is upstream of it - its edits are saved straight back
    // into the file. The tag keeps it from being synced against that file (which would put a
    // reverted override straight back, before the save that would have made the revert stick)
    // and from recording its own content as overrides of it.
    inspected_root_.emplace<authoring_root_tag>();
    scene::adopt_document_statements(inspected_root_);

    return inspected_root_;
}

auto inspector_asset_handle_prefab::inspect_as_property(rtti::context& ctx, asset_handle<prefab>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<prefab>());

    return result;
}

auto inspector_asset_handle_prefab::inspect(rtti::context& ctx,
                                            entt::meta_any& var,
                                            const meta_any_proxy& var_proxy,
                                            const var_info& info,
                                            const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<prefab>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    auto prefab_entity = get_prefab_entity(ctx, data);
    auto& am = ctx.get_cached<asset_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    // Two authoring roots of one file would be last-writer-wins; while prefab mode has it,
    // this one only shows it.
    const bool open_in_prefab_mode = em.is_prefab_mode() && em.edited_prefab.uid() == data.uid();
    inspect_result result{};

    if(ImGui::BeginTabBar("asset_handle_prefab",
                          ImGuiTabBarFlags_NoCloseWithMiddleMouseButton | ImGuiTabBarFlags_FittingPolicyScroll))
    {
        if(ImGui::BeginTabItem(ex::get_type(data.extension()).c_str()))
        {
            ImGui::BeginChild(ex::get_type(data.extension()).c_str());

            if(data && open_in_prefab_mode)
            {
                ImGui::TextWrapped("This prefab is open in prefab mode. Edit it there.");
            }
            else if(data && !prefab_entity)
            {
                const auto problem = editor_actions::find_newer_prefab_problem(data);
                ImGui::TextWrapped("%s",
                                   problem.empty() ? "This prefab could not be loaded. The console says why."
                                                   : problem.c_str());
            }
            else if(data)
            {
                // A prefab the project does not own shows its content and takes no input: its entity's rows, menus
                // and buttons would edit the file.
                const bool is_editable = asset_actions::is_project_asset(data.id());
                ImGui::BeginDisabled(!is_editable);
                result |= ::unravel::inspect(ctx, prefab_entity);
                ImGui::EndDisabled();
                if(result.edit_finished && is_editable)
                {
                    editor_actions::save_prefab_file(ctx, data.id(), prefab_entity);
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if(ImGui::BeginTabItem("Import"))
        {
            ImGui::TextUnformatted("Import options");

            ImGui::BeginDisabled(ImGui::IsReadonly());
            if(ImGui::Button("Reimport"))
            {
                asset_actions::reimport(data);
            }
            ImGui::EndDisabled();

            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    return result;
}

auto inspector_asset_handle_scene_prefab::inspect_as_property(rtti::context& ctx, asset_handle<scene_prefab>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};

    result |= pick_asset(em, tm, am, data, ex::get_type<scene_prefab>());

    return result;
}

auto inspector_asset_handle_scene_prefab::inspect(rtti::context& ctx,
                                                  entt::meta_any& var,
                                                  const meta_any_proxy& var_proxy,
                                                  const var_info& info,
                                                  const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<scene_prefab>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    auto& am = ctx.get_cached<asset_manager>();
    inspect_result result{};

    if(ImGui::BeginTabBar("asset_handle_scene_prefab",
                          ImGuiTabBarFlags_NoCloseWithMiddleMouseButton | ImGuiTabBarFlags_FittingPolicyScroll))
    {
        if(ImGui::BeginTabItem(ex::get_type(data.extension()).c_str()))
        {
            ImGui::EndTabItem();
        }
        if(ImGui::BeginTabItem("Import"))
        {
            ImGui::BeginChild("Import");

            ImGui::TextUnformatted("Import options");

            ImGui::BeginDisabled(ImGui::IsReadonly());
            if(ImGui::Button("Reimport"))
            {
                asset_actions::reimport(data);
            }
            ImGui::EndDisabled();

            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    return result;
}

auto inspector_asset_handle_physics_material::inspect_as_property(rtti::context& ctx,
                                                                  asset_handle<physics_material>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<physics_material>());

    return result;
}

auto inspector_asset_handle_physics_material::inspect(rtti::context& ctx,
                                                      entt::meta_any& var,
                                                      const meta_any_proxy& var_proxy,
                                                      const var_info& info,
                                                      const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<physics_material>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    inspect_result result{};
    draw_failed_asset_note(data);
    {
        auto data_var_proxy = make_mutable_asset_proxy<physics_material>(var, var_proxy);

        entt::meta_any data_var;
        if(data_var_proxy.impl->getter(data_var))
        {
            result |= inspect_mutable_asset(ctx, data, data_var, data_var_proxy);
        }
    }
    if(result.edit_finished)
    {
        save_finished_edit(data);
    }

    return result;
}

namespace
{
/// The recipe of a Destructible: what its Inspector edits and its file keeps. The pieces come from its compile.
auto get_destructible_recipe(destructible& asset) -> destructible_recipe&
{
    return asset.recipe;
}

/// Why @p asset holds no pieces, in full sentences, for when its last compile gave no warning that says why.
auto get_destructible_uncut_text(const destructible& asset) -> std::string
{
    const auto model_key = asset.recipe.source.id();
    if(model_key.empty())
    {
        return "No model is set. Pick the model to cut, and it is cut into pieces when the asset compiles.";
    }
    fs::error_code exists_error;
    if(!fs::exists(asset_reader::resolve_compiled_path(model_key), exists_error))
    {
        return "The asset waits for its model to compile, and cuts it once the model has compiled.";
    }
    return "The model is cut into pieces when the asset compiles.";
}

/// A read-only row of what the last compile of a Destructible cut: @p label and @p value, with the notes the
/// Inspector gives @p property of @p report.
void draw_destructible_result_row(const destructible_report& report,
                                  const char* property,
                                  const std::string& label,
                                  const char* tooltip,
                                  const std::string& value)
{
    property_layout layout;
    layout.set_data(label, tooltip);
    layout.set_notes_row(&report, property);
    layout.push_layout();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(value.c_str());
}

/**
 * @brief What the last compile of @p asset cut, read only: its pieces, bonds, chunks and the model's triangles. The
 * cut's warnings are notes of the Pieces row; with no pieces and no warning, a note there says why it holds none.
 */
void draw_destructible_result(const destructible& asset)
{
    const auto& report = asset.report;
    row_notes notes(&report);
    for(const auto& warning : report.warnings)
    {
        notes.add("pieces", {true, warning});
    }
    const bool has_pieces = asset.has_pieces();
    if(!has_pieces && report.warnings.empty())
    {
        notes.add("pieces", {false, get_destructible_uncut_text(asset)});
    }
    if(has_pieces && asset.gi_parts.empty())
    {
        notes.add("gi_parts",
                  {false,
                   "The model bakes no distance field, so global illumination sees nothing of the object once it "
                   "breaks."});
    }

    ImGui::SeparatorText("Last Compile");
    draw_destructible_result_row(report,
                                 "pieces",
                                 "Pieces",
                                 "The pieces the model was cut into. Each breaks off as a body of its own.",
                                 has_pieces ? std::to_string(asset.pieces.size()) : std::string("None"));
    if(!has_pieces)
    {
        return;
    }
    draw_destructible_result_row(report,
                                 "bonds",
                                 "Bonds",
                                 "The bonds that hold touching pieces together until a hit breaks them.",
                                 std::to_string(asset.bonds.size()));
    draw_destructible_result_row(report,
                                 "chunks",
                                 "Chunks",
                                 "The groups of pieces that break off together before they break apart.",
                                 std::to_string(asset.chunks.size()));
    draw_destructible_result_row(report,
                                 "gi_parts",
                                 "GI Parts",
                                 "The smallest parts global illumination keeps of a broken object. Parts that hold "
                                 "together stay in the lighting as one larger part, and a part leaves it when one of "
                                 "its pieces breaks away.",
                                 asset.gi_parts.empty() ? std::string("None") : std::to_string(asset.get_smallest_gi_part_count()));
    draw_destructible_result_row(report,
                                 "source_triangle_count",
                                 "Source Triangles",
                                 "The triangles of the model that was cut.",
                                 std::to_string(report.source_triangle_count));
}
} // namespace

auto inspector_asset_handle_destructible::inspect_as_property(rtti::context& ctx, asset_handle<destructible>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<destructible>());

    return result;
}

auto inspector_asset_handle_destructible::inspect(rtti::context& ctx,
                                                  entt::meta_any& var,
                                                  const meta_any_proxy& var_proxy,
                                                  const var_info& info,
                                                  const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<destructible>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    inspect_result result{};
    draw_failed_asset_note(data);
    if(asset_handle<destructible>::is_empty(data.try_get()))
    {
        ImGui::TextWrapped("%s", "A Destructible compiles once its model has compiled, and does not load before.");
    }
    {
        // The rows edit the recipe; the pieces its compile cut are drawn below them, read only.
        auto data_var_proxy = make_mutable_asset_proxy<destructible>(var,
                                                                     var_proxy,
                                                                     &save_asset_to_file<destructible>,
                                                                     &get_destructible_recipe);

        entt::meta_any data_var;
        if(data_var_proxy.impl->getter(data_var))
        {
            result |= inspect_mutable_asset(ctx, data, data_var, data_var_proxy, &get_destructible_recipe);
        }
    }
    if(result.edit_finished)
    {
        save_finished_edit(data);
    }

    // While the asset reloads after a save, what it cut is drawn as it was.
    const auto loaded = data.try_get();
    const destructible* shown = loaded.get();
    if(shown == nullptr)
    {
        if(const auto* last = find_last_drawn_asset<destructible>(data.uid()))
        {
            shown = static_cast<const destructible*>(last->get());
        }
    }
    if(shown != nullptr && !asset_handle<destructible>::is_empty(shown))
    {
        draw_destructible_result(*shown);
    }

    return result;
}

auto inspector_asset_handle_foliage_type::inspect_as_property(rtti::context& ctx, asset_handle<foliage_type>& data) -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<foliage_type>());
    return result;
}

namespace
{
/// The impostor's state under a Foliage Type with Impostor on, and the button that bakes it again.
void inspect_foliage_impostor_bake(rtti::context& ctx, const asset_handle<foliage_type>& data)
{
    auto type = data.try_get();
    if(!type || asset_handle<foliage_type>::is_empty(type) || !type->use_impostor || !asset_actions::is_project_asset(data.id()))
    {
        return;
    }
    auto& baker = ctx.get_cached<foliage_impostor_baker>();
    const auto pending = baker.get_pending();
    const bool is_pending = std::find(pending.begin(), pending.end(), data.id()) != pending.end();
    auto mesh_ptr = type->mesh_asset ? type->mesh_asset.try_get() : nullptr;
    const bool is_mesh_loaded = mesh_ptr && !asset_handle<mesh>::is_empty(mesh_ptr);
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color_u32());
    const char* state = is_pending ? "The impostor is being baked."
                      : !is_mesh_loaded ? "The mesh is loading."
                      : has_current_foliage_impostor(*type, mesh_ptr->get_bounds(), mesh_ptr->get_canopy_normals())
                          ? "The impostor shows what the type draws."
                          : "The impostor is not baked from what the type draws: far plants draw the coarsest LOD.";
    ImGui::TextWrapped("%s", state);
    ImGui::PopStyleColor();
    ImGui::BeginDisabled(is_pending);
    if(ImGui::Button("Bake Impostor"))
    {
        baker.request(data);
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltipEx("%s", "Draws the mesh from every frame again and writes the impostor's atlases beside the type.");
}

/// What Auto Interaction makes of @p type, whose plants lay over by @p interaction, drawing @p mesh_ref.
auto describe_auto_interaction(const foliage_type& type, const mesh& mesh_ref, float interaction) -> std::string
{
    if(!mesh_ref.get_detail_bounds().is_populated())
    {
        return "Auto leaves the plants standing: the mesh's compile measured no bounds.";
    }
    if(!(type.wind_bend > 0.0f))
    {
        return "Auto leaves the plants standing: they do not lean in the wind.";
    }
    const float height = get_foliage_type_height(type, mesh_ref.get_detail_bounds());
    if(height >= FOLIAGE_AUTO_TREE_HEIGHT)
    {
        return fmt::format(
            "Auto leaves the plants standing: they are {:.1f} m tall, and plants from {:g} m up are trees.",
            height,
            FOLIAGE_AUTO_TREE_HEIGHT);
    }
    return fmt::format(
        "Auto lays the plants over by {:.2f}, by their height of {:.1f} m at the middle of their Scale Range.",
        interaction,
        height);
}

/// What Auto Collision makes of @p type, drawing @p mesh_ref: a warning where it finds no shape for plants that ask for
/// one.
auto describe_auto_collision(const foliage_type& type, const mesh& mesh_ref) -> row_note
{
    const auto measures = get_foliage_plant_measures(type, mesh_ref);
    if(!measures.detail.is_populated())
    {
        return {false, "Auto picks None: the mesh's compile measured no bounds."};
    }
    const float height = get_foliage_type_height(type, measures.detail);
    const bool is_plant = is_foliage_type_plant(type, measures);
    if(!is_plant && !measures.are_materials_loaded && height >= FOLIAGE_AUTO_SOLID_HEIGHT)
    {
        return {
            false,
            "Auto picks None until the type's materials load: one with the Foliage shading model makes it a plant."};
    }
    if(is_plant && height >= FOLIAGE_AUTO_TREE_HEIGHT && !measures.trunk.is_populated())
    {
        return {true,
                fmt::format("Auto picks None: these are plants {:.1f} m tall, as tall as trees, and the mesh's compile "
                            "found no trunk to collide by.",
                            height)};
    }
    if(!is_plant && height >= FOLIAGE_AUTO_SOLID_HEIGHT && !measures.has_hull &&
       get_foliage_type_collision(type, measures) == foliage_collision::none)
    {
        return {true, "Auto picks None: these are no plants, and the mesh's compile found no hull to collide by."};
    }
    switch(get_foliage_type_collision(type, measures))
    {
        case foliage_collision::trunk:
            return {false,
                    is_plant
                        ? fmt::format("Auto picks Trunk: these are plants {:.1f} m tall, and plants from {:g} m up "
                                      "are trees.",
                                      height,
                                      FOLIAGE_AUTO_TREE_HEIGHT)
                        : fmt::format("Auto picks Trunk: they stand {:.1f} m tall on a narrow trunk, as a tree "
                                      "whose leaves are part of its mesh does.",
                                      height)};
        case foliage_collision::convex:
            return {
                false,
                fmt::format("Auto picks Convex: these are no plants, as they do not lean in the wind, have no leaf "
                            "cards and draw no material with the Foliage shading model, and at {:.2f} m tall they "
                            "stop bodies. One hull wraps the whole mesh, so pick None for a set of separate stones.",
                            height)};
        default:
            return {false,
                    is_plant
                        ? fmt::format("Auto picks None: these are plants {:.1f} m tall, and bodies pass through "
                                      "plants lower than {:g} m.",
                                      height,
                                      FOLIAGE_AUTO_TREE_HEIGHT)
                        : fmt::format("Auto picks None: at {:.2f} m tall they are lower than the {:g} m that stops "
                                      "bodies.",
                                      height,
                                      FOLIAGE_AUTO_SOLID_HEIGHT)};
    }
}

/// Puts on the rows of @p type what its settings, mesh and bake make of them: what Auto Interaction and Auto Collision
/// pick, a Wind Stiffness without a Wind Bend or an Interaction changes nothing, an Interaction lays nothing over while
/// the project's Interaction Recovery (@p interaction_recovery) is 0 and lays a mesh too tall to move in its shadows
/// over without them, a Branch Sway over a mesh that reaches no farther than its trunk moves nothing, a Canopy
/// Occlusion over a mesh without a canopy darkens nothing, a Far Impostor Screen Size that leaves no far form changes
/// nothing, a far canopy waits for the impostor's colour, and a Collision whose shape the mesh's compile did not find
/// collides with nothing.
void add_foliage_type_notes(row_notes& notes, const foliage_type& type, float interaction_recovery)
{
    auto mesh_ptr = type.mesh_asset ? type.mesh_asset.try_get() : nullptr;
    const bool is_mesh_loaded = mesh_ptr && !asset_handle<mesh>::is_empty(mesh_ptr);
    const float interaction = get_foliage_type_interaction(type, is_mesh_loaded ? mesh_ptr.get() : nullptr);
    if(type.wind_stiffness > 0.0f && !(type.wind_bend > 0.0f) && !(interaction > 0.0f))
    {
        notes.add("wind_stiffness",
                  {true, "Wind Stiffness shapes the lean, so it does nothing while Wind Bend and Interaction are 0."});
    }
    if(is_mesh_loaded && type.interaction_mode == foliage_interaction_mode::automatic)
    {
        notes.add("interaction_mode", {false, describe_auto_interaction(type, *mesh_ptr, interaction)});
    }
    if(interaction > 0.0f && !(interaction_recovery > 0.0f))
    {
        notes.add("interaction_mode", {true, "No plant lays over while the project's Interaction Recovery is 0."});
    }
    if(!is_mesh_loaded)
    {
        return;
    }
    if(type.use_impostor && type.far_canopy && mesh_ptr->get_canopy_leaf_area() > 0.0f && !(type.impostor_far_colour.w > 0.0f))
    {
        notes.add("far_canopy", {true, "The far canopy shows once the impostor is baked again: the bake gives it its colour."});
    }
    if(type.canopy_occlusion > 0.0f && !mesh_ptr->get_canopy_bounds().is_populated())
    {
        notes.add("canopy_occlusion",
                  {true, "The mesh has no canopy, so nothing darkens. A mesh with bones or morph targets has none."});
    }
    if(type.use_impostor && type.far_impostor_screen_size > 0.0f && !has_foliage_far_impostor(type, mesh_ptr->get_lod_count()))
    {
        notes.add("far_impostor_screen_size",
                  {true,
                   "No far form is drawn: it needs a size between the Cull Screen Size and the Impostor Screen Size, and "
                   "a level left after the mesh's."});
    }
    const auto& detail = mesh_ptr->get_detail_bounds();
    const float reach =
        detail.is_populated() ? 0.5f * math::length(detail.max - detail.min) + math::length(detail.get_center()) : 0.0f;
    if(interaction > 0.0f && interaction_recovery > 0.0f && reach > FOLIAGE_SHADOW_SWAY_MAX_REACH)
    {
        notes.add("interaction_mode",
                  {true,
                   fmt::format("At scale 1 the plants reach farther than {:.0f} m from their base, so they lay over "
                               "without their shadows: only plants that reach less move in their shadows.",
                               FOLIAGE_SHADOW_SWAY_MAX_REACH)});
    }
    if(type.wind_branch > 0.0f && mesh_ptr->get_detail_bounds().is_populated() && !(get_foliage_type_branches(*mesh_ptr).w > 0.0f))
    {
        notes.add("wind_branch", {true, "The branches do not sway: the mesh reaches out no farther than its trunk."});
    }
    if(type.collision == foliage_collision::automatic)
    {
        notes.add("collision", describe_auto_collision(type, *mesh_ptr));
    }
    const bool collides = get_foliage_type_collision(type, mesh_ptr.get()) != foliage_collision::none;
    if(collides && make_foliage_collision_shape(type, mesh_ptr.get()).kind == foliage_collision::none)
    {
        notes.add("collision",
                  {true,
                   "The plants collide with nothing: the mesh's compile measures no trunk or hull for a mesh with bones or "
                   "morph targets, and no hull for a flat mesh."});
    }
}

/// What a plant of @p type draws by its size on screen: the mesh's levels, the impostor and its far form while it has
/// them, and nothing below the Cull Screen Size. Empty until the mesh is loaded.
auto make_foliage_lod_steps(const foliage_type& type) -> std::vector<lod_size_step>
{
    const auto drawn = type.mesh_asset.try_get();
    const auto unseen_sizes =
        drawn ? get_foliage_lod_unseen_sizes(type, *drawn, drawn->get_imported_materials()) : lod_unseen_sizes{};
    auto steps = make_lod_level_steps(type.lod_screen_sizes, unseen_sizes, {type.mesh_asset});
    if(steps.empty())
    {
        return steps;
    }
    const auto level_count = uint32_t(steps.size());
    if(type.use_impostor)
    {
        steps.push_back({.name = "Impostor",
                         .short_name = "Imp",
                         .details = "A picture of the plant takes the place of its mesh. This is the Impostor Screen "
                                    "Size.",
                         .size = type.impostor_screen_size,
                         .property = "impostor_screen_size"});
    }
    if(has_foliage_far_impostor(type, level_count))
    {
        steps.push_back({.name = "Far Impostor",
                         .short_name = "Far",
                         .details = "The impostor's cheaper far form. This is the Far Impostor Screen Size.",
                         .size = type.far_impostor_screen_size,
                         .property = "far_impostor_screen_size"});
    }
    steps.push_back(make_hidden_lod_step(type.cull_screen_size));
    return steps;
}

/// The other selected Foliage Types the drawn one's edits reach, in the project and loaded, after a load still running;
/// one whose load failed is left out.
auto get_other_foliage_types(rtti::context& ctx) -> std::vector<asset_handle<foliage_type>>
{
    auto& am = ctx.get_cached<asset_manager>();
    std::vector<asset_handle<foliage_type>> types;
    for(const auto& other : multi_edit::get_other_assets())
    {
        auto handle = am.get_asset<foliage_type>(other.key);
        const auto type = handle.try_get(true);
        if(type && !asset_handle<foliage_type>::is_empty(type) && asset_actions::is_project_asset(other.key))
        {
            types.push_back(std::move(handle));
        }
    }
    return types;
}

/// Asks for the other selected Foliage Types without waiting: a save reloads a type, and one nothing asks for loads
/// again only when asked, which an edit reaching it would wait for.
void keep_other_foliage_types_loaded(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    for(const auto& other : multi_edit::get_other_assets())
    {
        (void)am.get_asset<foliage_type>(other.key).try_get();
    }
}

/// The root a Foliage Type's document is saved under.
constexpr const char* FOLIAGE_TYPE_DOCUMENT_ROOT = "foliage_type";

/// A Foliage Type's key and its document.
struct foliage_type_document
{
    std::string key;
    std::string document;
};

/// The drawn Foliage Type's key and document, @p drawn_key and @p drawn, then those of the other selected types
/// @p others, as they are.
auto save_foliage_type_documents(const std::string& drawn_key,
                                 const std::string& drawn,
                                 const std::vector<asset_handle<foliage_type>>& others)
    -> std::vector<foliage_type_document>
{
    std::vector<foliage_type_document> documents{{drawn_key, drawn}};
    for(const auto& handle : others)
    {
        documents.push_back({handle.id(), serialization::save_to_document(*handle.get(), FOLIAGE_TYPE_DOCUMENT_ROOT)});
    }
    return documents;
}

/// The Foliage Type under @p key, loaded, after a load still running; null when it does not load.
auto find_loaded_foliage_type(rtti::context& ctx, const std::string& key) -> std::shared_ptr<foliage_type>
{
    const auto type = ctx.get_cached<asset_manager>().get_asset<foliage_type>(key).try_get(true);
    return type && !asset_handle<foliage_type>::is_empty(type) ? type : nullptr;
}

/// Loads each of @p documents into its Foliage Type, saves it and draws its thumbnail again.
void put_foliage_types(const std::vector<foliage_type_document>& documents)
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    for(const auto& document : documents)
    {
        const auto type = find_loaded_foliage_type(ctx, document.key);
        if(type && asset_actions::is_project_asset(document.key))
        {
            serialization::load_from_document(document.document, FOLIAGE_TYPE_DOCUMENT_ROOT, *type);
            const auto handle = am.get_asset<foliage_type>(document.key);
            asset_actions::save_foliage_type(ctx, handle);
            ctx.get_cached<thumbnail_manager>().regenerate_thumbnail(handle.uid());
        }
    }
}

/// Records an edit of several selected Foliage Types: one undo step puts each back to its document in @p before and
/// forward to its document in @p after, and saves it. Doing it saves them now; an edit that changed none records
/// nothing.
void record_foliage_types_edit(rtti::context& ctx,
                               std::vector<foliage_type_document> before,
                               std::vector<foliage_type_document> after)
{
    const auto changed = std::mismatch(before.begin(),
                                       before.end(),
                                       after.begin(),
                                       after.end(),
                                       [](const foliage_type_document& lhs, const foliage_type_document& rhs)
                                       {
                                           return lhs.document == rhs.document;
                                       });
    if(changed.first == before.end())
    {
        return;
    }
    ctx.get_cached<editing_manager>().do_action<tracked_editor_state_action_t>(
        "Edit Foliage Types",
        [after = std::move(after)]()
        {
            put_foliage_types(after);
        },
        [before = std::move(before)]()
        {
            put_foliage_types(before);
        });
}

/// An edit of several selected Foliage Types, from its first change to its end.
struct foliage_types_edit
{
    /// The keys of the drawn type and of the other selected types when it started.
    std::vector<std::string> selection;
    /// The types it reaches, the drawn one first, each as it was before the edit.
    std::vector<foliage_type_document> before;
    /// What each of the others loads as the drawn one changes.
    multi_edit::asset_edit carrier;
    /// The drawn type's document after its last change, and what each other type loaded for it: the edit's end, which
    /// a type reloaded since then does not show.
    std::string drawn_after;
    std::vector<multi_edit::asset_edit::load> loads;
};

/// The edit of several selected Foliage Types under way; inspectors draw on the main thread only.
hpp::optional<foliage_types_edit> foliage_types_edit_under_way;

/// The key of the drawn Foliage Type, @p drawn_key, then those of the other selected types.
auto get_foliage_type_selection(const std::string& drawn_key) -> std::vector<std::string>
{
    std::vector<std::string> keys{drawn_key};
    for(const auto& other : multi_edit::get_other_assets())
    {
        keys.push_back(other.key);
    }
    return keys;
}

/// Starts an edit of the drawn Foliage Type @p drawn_key, as it was before this frame's change (its document
/// @p drawn_before), and of the other selected types, as they are: one still reloading after a save is waited for.
void start_foliage_types_edit(rtti::context& ctx, const std::string& drawn_key, const std::string& drawn_before)
{
    auto before = save_foliage_type_documents(drawn_key, drawn_before, get_other_foliage_types(ctx));
    std::vector<std::string> others_before;
    for(auto it = before.begin() + 1; it != before.end(); ++it)
    {
        others_before.push_back(it->document);
    }
    multi_edit::asset_edit carrier(entt::resolve<foliage_type>(),
                                   FOLIAGE_TYPE_DOCUMENT_ROOT,
                                   before.front().document,
                                   std::move(others_before));
    foliage_types_edit_under_way =
        foliage_types_edit{get_foliage_type_selection(drawn_key), std::move(before), std::move(carrier)};
}

/// @p document with @p load over it: what a type loads for an edit, from where it was before the edit.
auto load_over_document(const std::string& document, const multi_edit::asset_edit::load& load) -> std::string
{
    foliage_type type;
    serialization::load_from_document(document, FOLIAGE_TYPE_DOCUMENT_ROOT, type);
    {
        const serialization::scoped_path_filter filter(FOLIAGE_TYPE_DOCUMENT_ROOT, load.paths);
        serialization::load_from_document(load.document, FOLIAGE_TYPE_DOCUMENT_ROOT, type);
    }
    return serialization::save_to_document(type, FOLIAGE_TYPE_DOCUMENT_ROOT);
}

/// Carries the drawn Foliage Type's change in this frame, from its document @p frame_before to @p drawn, to the other
/// types of the edit under way. A type still loading is passed over: each change carries the whole edit, and its end
/// loads it.
void carry_foliage_types_edit(rtti::context& ctx, const std::string& frame_before, std::string drawn)
{
    auto& edit = *foliage_types_edit_under_way;
    edit.drawn_after = std::move(drawn);
    auto loads = edit.carrier.carry(frame_before, edit.drawn_after);
    if(loads.empty())
    {
        return;
    }
    auto& am = ctx.get_cached<asset_manager>();
    for(size_t index = 0; index < loads.size() && index + 1 < edit.before.size(); ++index)
    {
        const auto type = am.get_asset<foliage_type>(edit.before[index + 1].key).try_get();
        if(type && !asset_handle<foliage_type>::is_empty(type))
        {
            const serialization::scoped_path_filter filter(FOLIAGE_TYPE_DOCUMENT_ROOT, loads[index].paths);
            serialization::load_from_document(loads[index].document, FOLIAGE_TYPE_DOCUMENT_ROOT, *type);
        }
    }
    edit.loads = std::move(loads);
}

/// Ends the edit of several Foliage Types under way, if any: it is recorded from where each type was before it to where
/// its last change took each (record_foliage_types_edit).
void finish_foliage_types_edit(rtti::context& ctx)
{
    if(!foliage_types_edit_under_way)
    {
        return;
    }
    auto edit = std::move(*foliage_types_edit_under_way);
    foliage_types_edit_under_way.reset();
    std::vector<foliage_type_document> after;
    after.reserve(edit.before.size());
    for(size_t index = 0; index < edit.before.size(); ++index)
    {
        const auto& before = edit.before[index];
        if(index == 0)
        {
            after.push_back({before.key, edit.drawn_after.empty() ? before.document : edit.drawn_after});
        }
        else
        {
            const bool is_carried = index - 1 < edit.loads.size();
            after.push_back(
                {before.key,
                 is_carried ? load_over_document(before.document, edit.loads[index - 1]) : before.document});
        }
    }
    record_foliage_types_edit(ctx, std::move(edit.before), std::move(after));
}

/// Saves a Foliage Type as the Inspector does after an edit, an undo or a redo: with its plants' import settings and
/// its impostor's bake.
void save_foliage_type_asset(const asset_handle<foliage_type>& type)
{
    asset_actions::save_foliage_type(engine::context(), type);
}
} // namespace

void inspector_asset_handle_foliage_type::end_inspection(rtti::context& ctx)
{
    finish_foliage_types_edit(ctx);
}

auto inspector_asset_handle_foliage_type::inspect(rtti::context& ctx,
                                                  entt::meta_any& var,
                                                  const meta_any_proxy& var_proxy,
                                                  const var_info& info,
                                                  const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<foliage_type>&>();
    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }
    inspect_result result{};
    bool edits_others = false;
    draw_failed_asset_note(data);
    {
        auto data_var_proxy = make_mutable_asset_proxy<foliage_type>(var, var_proxy, &save_foliage_type_asset);
        entt::meta_any data_var;
        if(data_var_proxy.impl->getter(data_var))
        {
            row_notes notes(data_var.base().data());
            const auto* type = data_var.try_cast<foliage_type>();
            if(type != nullptr)
            {
                add_foliage_type_notes(notes, *type, ctx.get_cached<foliage_system>().get_interaction_recovery());
            }
            // Drawn for several selected types, an edit reaches the others too, and all of them take it in one undo
            // step of their own (record_foliage_types_edit) that saves them. A changed selection ends an edit.
            edits_others = type != nullptr && !multi_edit::get_other_assets().empty();
            const bool is_same_selection =
                foliage_types_edit_under_way && edits_others &&
                foliage_types_edit_under_way->selection == get_foliage_type_selection(data.id());
            if(!is_same_selection)
            {
                finish_foliage_types_edit(ctx);
            }
            hpp::optional<foliage_type> before;
            if(edits_others)
            {
                before = *type;
                keep_other_foliage_types_loaded(ctx);
            }
            {
                hpp::optional<inspect_without_undo_scope> without_undo;
                if(edits_others)
                {
                    without_undo.emplace();
                }
                result |= inspect_mutable_asset(ctx, data, data_var, data_var_proxy);
            }
            // A typed value is written in the frame its edit finishes, which reports no change of its own; a click that
            // changes nothing starts no edit.
            if(before && (result.changed || result.edit_finished))
            {
                auto frame_before = serialization::save_to_document(*before, FOLIAGE_TYPE_DOCUMENT_ROOT);
                auto drawn = serialization::save_to_document(*type, FOLIAGE_TYPE_DOCUMENT_ROOT);
                if(foliage_types_edit_under_way || frame_before != drawn)
                {
                    if(!foliage_types_edit_under_way)
                    {
                        start_foliage_types_edit(ctx, data.id(), frame_before);
                    }
                    carry_foliage_types_edit(ctx, frame_before, std::move(drawn));
                }
            }
            // An edit ends where its widget ends it, or once nothing is being edited.
            if(result.edit_finished || (!result.changed && !ImGui::IsAnyItemActive()))
            {
                finish_foliage_types_edit(ctx);
            }
        }
    }
    if(result.edit_finished && !edits_others)
    {
        save_finished_edit(data, &save_foliage_type_asset);
    }
    inspect_foliage_impostor_bake(ctx, data);
    return result;
}

auto inspector_foliage_type::inspect(rtti::context& ctx,
                                     entt::meta_any& var,
                                     const meta_any_proxy& var_proxy,
                                     const var_info& info,
                                     const entt::meta_custom& custom) -> inspect_result
{
    const property_drawer draw_lod_sizes = [&](entt::meta_any& object, const entt::meta_data& prop, inspect_result& row)
    {
        if(entt::get_name(prop) != "lod_screen_sizes")
        {
            return false;
        }
        const auto steps = make_foliage_lod_steps(object.cast<const foliage_type&>());
        row |= inspect_lod_screen_sizes(ctx, object, var_proxy, prop, steps, hpp::nullopt);
        return true;
    };
    return inspect_var_properties(ctx, var, var_proxy, info, custom, draw_lod_sizes);
}

auto inspector_asset_handle_foliage_store::inspect_as_property(rtti::context& ctx, asset_handle<foliage_store>& data) -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<foliage_store>());
    return result;
}

auto inspector_asset_handle_foliage_store::inspect(rtti::context& ctx,
                                                   entt::meta_any& var,
                                                   const meta_any_proxy& /*var_proxy*/,
                                                   const var_info& info,
                                                   const entt::meta_custom& /*custom*/) -> inspect_result
{
    auto& data = var.cast<asset_handle<foliage_store>&>();
    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }
    // The foliage tools write the instances: the store shows what it holds.
    if(const auto store = data.try_get())
    {
        size_t used = 0;
        for(const auto& cell : store->get_cells())
        {
            used += cell.instances.empty() ? 0 : 1;
        }
        ImGui::TextWrapped("%zu instances in %zu cells of %.0f m.", store->get_instance_count(), used, double(store->get_cell_size()));
        ImGui::TextDisabled("%s", "Paint and erase them with the foliage tool in the Scene view.");
    }
    return {};
}

auto inspector_asset_handle_animation_controller::inspect_as_property(rtti::context& ctx,
                                                                      asset_handle<animation_controller>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<animation_controller>());

    return result;
}

auto inspector_asset_handle_animation_controller::inspect(rtti::context& ctx,
                                                          entt::meta_any& var,
                                                          const meta_any_proxy& var_proxy,
                                                          const var_info& info,
                                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<animation_controller>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    inspect_result result{};
    // try_get, not is_ready: it also starts the load of a controller nothing has used yet.
    const auto controller = data.try_get();
    if(!controller)
    {
        ImGui::TextDisabled("Loading...");
        return result;
    }
    if(asset_handle<animation_controller>::is_empty(controller))
    {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), ICON_MDI_ALERT " The controller could not be loaded.");
        return result;
    }

    if(ImGui::Button(ICON_MDI_STATE_MACHINE " Open in Animation Controller Editor", ImVec2(-1.0f, 0.0f)))
    {
        editor_actions::open_animation_controller(ctx, data);
    }

    const auto problems = validate_animation_controller(*controller);
    if(!problems.empty())
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.3f, 1.0f));
        for(const auto& problem : problems)
        {
            ImGui::TextWrapped(ICON_MDI_ALERT " %s", problem.c_str());
        }
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    // A summary: the controller is edited in its own window, which keeps references to renamed
    // states and parameters, undo and running instances in step.
    size_t state_count = 0;
    size_t transition_count = 0;
    for(const auto& layer : controller->layers)
    {
        state_count += layer.states.size();
        transition_count += layer.transitions.size();
    }
    ImGui::TextDisabled("%d layers, %d states, %d transitions",
                        int(controller->layers.size()),
                        int(state_count),
                        int(transition_count));
    if(controller->preview_model)
    {
        ImGui::TextDisabled("Preview model: %s", controller->preview_model.name().c_str());
    }
    if(!controller->parameters.empty())
    {
        ImGui::SeparatorText("Parameters");
    }
    if(!controller->parameters.empty() && ImGui::BeginTable("##controller_parameters", 3, ImGuiTableFlags_RowBg))
    {
        for(const auto& parameter : controller->parameters)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(parameter.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextDisabled("%s", get_parameter_type_name(parameter.type));
            ImGui::TableSetColumnIndex(2);
            switch(parameter.type)
            {
                case animation_parameter_type::float_value:
                    ImGui::TextDisabled("%.2f", parameter.default_float);
                    break;
                case animation_parameter_type::int_value:
                    ImGui::TextDisabled("%d", parameter.default_int);
                    break;
                case animation_parameter_type::bool_value:
                    ImGui::TextDisabled("%s", parameter.default_bool ? "true" : "false");
                    break;
                case animation_parameter_type::trigger:
                    break;
            }
        }
        ImGui::EndTable();
    }
    return result;
}

auto inspector_asset_handle_audio_clip::inspect_as_property(rtti::context& ctx, asset_handle<audio_clip>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<audio_clip>());

    return result;
}

void inspector_asset_handle_audio_clip::inspect_clip(const std::shared_ptr<audio_clip>& var)
{
    if(!source_)
    {
        source_ = std::make_shared<audio::source>();
    }
    source_->update(audio::duration_t(0.0166));

    property_layout layout("clip",
                           [&]()
                           {
                               ImGui::BeginGroup();

                               if(ImGui::Button(ICON_MDI_PLAY))
                               {
                                   if(source_->is_playing())
                                   {
                                       source_->resume();
                                   }
                                   else
                                   {
                                       source_->bind(*var);
                                       source_->play();
                                   }
                               }
                               ImGui::SameLine();
                               if(ImGui::Button(ICON_MDI_PAUSE))
                               {
                                   source_->pause();
                               }
                               ImGui::SameLine();
                               if(ImGui::Button(ICON_MDI_STOP))
                               {
                                   source_->stop();
                               }
                               ImGui::EndGroup();
                           });

    auto duration = source_->has_bound_sound() ? source_->get_playback_duration() : var->get_info().duration;

    float total_time = floorf(float(duration.count()) * 100.0f) / 100.0f;

    auto current_time = float(source_->get_playback_position().count());

    if(ImGui::KnobSliderScalarT("##playing_offset", &current_time, 0.0f, total_time))
    {
        source_->set_playback_position(audio::duration_t(current_time));
    }
}

auto inspector_asset_handle_audio_clip::inspect(rtti::context& ctx,
                                                entt::meta_any& var,
                                                const meta_any_proxy& var_proxy,
                                                const var_info& info,
                                                const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<audio_clip>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    if(inspected_asset_ != data || inspected_version_ != data.version())
    {
        inspected_asset_ = data;
        inspected_version_ = data.version();
        importer_ = nullptr;
    }

    auto& am = ctx.get_cached<asset_manager>();
    inspect_result result{};

    if(ImGui::BeginTabBar("asset_handle_audio_clip",
                          ImGuiTabBarFlags_NoCloseWithMiddleMouseButton | ImGuiTabBarFlags_FittingPolicyScroll))
    {
        if(ImGui::BeginTabItem(ex::get_type(data.extension()).c_str()))
        {
            ImGui::BeginChild(ex::get_type(data.extension()).c_str());

            auto data_var = data.get(false);
            if(data_var)
            {
                var_info data_var_info;
                data_var_info.read_only = true;
                data_var_info.is_copyable = false;

                auto data_var_proxy = make_asset_proxy<audio_clip>(var, var_proxy);

                entt::meta_any data_var;
                if(data_var_proxy.impl->getter(data_var))
                {
                    result |= ::unravel::inspect_var(ctx, data_var, data_var_proxy, data_var_info);
                }

                auto clip = data.get(false);

                if(clip)
                {
                    // Listening to a clip changes nothing of it: a read-only clip plays too.
                    ImGui::PushReadonlyExempt();
                    inspect_clip(clip);
                    ImGui::PopReadonlyExempt();
                }
            }

            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if(ImGui::BeginTabItem("Import"))
        {
            auto meta = am.get_metadata(data.uid());
            auto base_importer = meta.meta.importer;

            auto importer = safe_pointer_cast<audio_importer_meta>(base_importer);

            if(importer)
            {
                if(!importer_)
                {
                    importer_ = std::make_shared<audio_importer_meta>(*importer);
                }

                result |= inspect_audio_import_settings(ctx, *importer_);
            }
            draw_import_buttons(data.id(), meta.meta, importer, importer_);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    return result;
}

auto inspector_asset_handle_video_clip::inspect_as_property(rtti::context& ctx, asset_handle<video_clip>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<video_clip>());

    return result;
}

void inspector_asset_handle_video_clip::inspect_preview(const std::shared_ptr<video_clip>& clip)
{
    if(!preview_)
    {
        preview_ = std::make_shared<video_stream>();
        preview_->open(clip);
    }
    if(!preview_->is_open())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color_u32());
        ImGui::TextWrapped("%s", preview_->get_error().c_str());
        ImGui::PopStyleColor();
        return;
    }

    auto& playback = preview_->get_playback();
    preview_->update(std::llround(double(ImGui::GetIO().DeltaTime) * 1000000.0));

    const float width = ImGui::GetContentRegionAvail().x;
    const float aspect = float(clip->height) / float(std::max<std::uint16_t>(clip->width, 1));
    ImGui::Image(ImGui::ToId(preview_->get_texture()), ImVec2(width, width * aspect));

    {
        property_layout layout("Playback");
        const bool is_playing = playback.is_playing();
        if(ImGui::IconButton("##video_play",
                             is_playing ? ICON_MDI_PAUSE : ICON_MDI_PLAY,
                             is_playing ? "Pauses the preview." : "Plays the preview."))
        {
            if(is_playing)
            {
                playback.pause();
            }
            else
            {
                playback.play();
            }
        }
        ImGui::SameLine();
        if(ImGui::IconButton("##video_stop", ICON_MDI_STOP, "Stops the preview at the first picture."))
        {
            playback.stop();
        }
        ImGui::SameLine();
        bool loop = playback.is_looping();
        if(ImGui::Checkbox("Loop", &loop))
        {
            playback.set_loop(loop);
        }
        ImGui::SetItemTooltipEx("%s", "Plays the preview again from the start when it ends.");
    }
    {
        property_layout layout("Time", "Where the preview is, in seconds. Drag it to show another picture.", "");
        float seconds = float(double(playback.get_time_us()) / 1000000.0);
        const float duration = float(get_video_duration_seconds(*clip));
        ImGui::SetNextItemWidth(-1.0f);
        if(ImGui::SliderFloat("##video_time", &seconds, 0.0f, duration, "%.2f s"))
        {
            playback.seek(std::llround(double(seconds) * 1000000.0));
        }
    }
}

auto inspector_asset_handle_video_clip::inspect(rtti::context& ctx,
                                                entt::meta_any& var,
                                                const meta_any_proxy& var_proxy,
                                                const var_info& info,
                                                const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<video_clip>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    if(inspected_asset_ != data || inspected_version_ != data.version())
    {
        inspected_asset_ = data;
        inspected_version_ = data.version();
        preview_.reset();
    }

    inspect_result result{};
    const auto clip = data.get(false);
    if(!clip)
    {
        return result;
    }

    content_item_sections sections;
    collect_asset_details(data, sections);
    for(const auto& section : sections)
    {
        for(const auto& detail : section.details)
        {
            property_layout layout(detail.label);
            ImGui::TextUnformatted(detail.value.c_str());
        }
    }

    // Watching a clip changes nothing of it: a read-only clip plays too.
    ImGui::PushReadonlyExempt();
    inspect_preview(clip);
    ImGui::PopReadonlyExempt();

    return result;
}

void inspector_asset_handle_video_clip::end_inspection(rtti::context& ctx)
{
    preview_.reset();
    inspected_asset_ = {};
}

auto inspector_asset_handle_font::inspect_as_property(rtti::context& ctx, asset_handle<font>& data) -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<font>());

    return result;
}

auto inspector_asset_handle_font::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<font>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    inspect_result result{};

    {
        auto data_var = data.get(false);
        if(data_var)
        {
            var_info data_var_info;
            data_var_info.read_only = true;
            data_var_info.is_copyable = false;

            auto data_var_proxy = make_asset_proxy<font>(var, var_proxy);
            entt::meta_any data_var;
            if(data_var_proxy.impl->getter(data_var))
            {
                result |= ::unravel::inspect_var(ctx, data_var, data_var_proxy, data_var_info);
            }
        }
    }

    return result;
}

auto inspector_asset_handle_ui_tree::inspect_as_property(rtti::context& ctx, asset_handle<ui_tree>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<ui_tree>());

    return result;
}

auto inspector_asset_handle_ui_tree::inspect(rtti::context& ctx,
                                             entt::meta_any& var,
                                             const meta_any_proxy& var_proxy,
                                             const var_info& info,
                                             const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<ui_tree>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    inspect_result result{};
    draw_failed_asset_note(data);
    {
        auto data_var_proxy = make_mutable_asset_proxy<ui_tree>(var, var_proxy);

        entt::meta_any data_var;
        if(data_var_proxy.impl->getter(data_var))
        {
            result |= inspect_mutable_asset(ctx, data, data_var, data_var_proxy);
        }
    }
    if(result.edit_finished)
    {
        save_finished_edit(data);
    }

    return result;
}

auto inspector_asset_handle_style_sheet::inspect_as_property(rtti::context& ctx, asset_handle<style_sheet>& data)
    -> inspect_result
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& tm = ctx.get_cached<thumbnail_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    inspect_result result{};
    result |= pick_asset(em, tm, am, data, ex::get_type<style_sheet>());

    return result;
}

auto inspector_asset_handle_style_sheet::inspect(rtti::context& ctx,
                                                 entt::meta_any& var,
                                                 const meta_any_proxy& var_proxy,
                                                 const var_info& info,
                                                 const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<asset_handle<style_sheet>&>();

    if(info.is_property)
    {
        return inspect_as_property(ctx, data);
    }

    inspect_result result{};
    draw_failed_asset_note(data);
    {
        auto data_var_proxy = make_mutable_asset_proxy<style_sheet>(var, var_proxy);

        entt::meta_any data_var;
        if(data_var_proxy.impl->getter(data_var))
        {
            result |= inspect_mutable_asset(ctx, data, data_var, data_var_proxy);
        }
    }
    if(result.edit_finished)
    {
        save_finished_edit(data);
    }

    return result;
}

} // namespace unravel
