#pragma once

#include <context/context.hpp>
#include <editor/editing/editor_actions.h>
#include <engine/assets/asset_manager.h>

#include <memory>
#include <string>
#include <utility>

namespace unravel::asset_actions
{

/**
 * @brief Calls @p edit with a copy of the import settings of the asset @p key names and writes them as the Inspector's
 *        Apply does (editor_actions::save_import_settings), so the asset imports again with them.
 * @tparam T The settings' type (texture_importer_meta, ...).
 * @param error Set to the reason when it returns false.
 */
template<typename T, typename Edit>
auto edit_import_settings(rtti::context& ctx, const std::string& key, std::string& error, Edit&& edit) -> bool
{
    auto entry = ctx.get_cached<asset_manager>().get_metadata_for_key(key);
    const auto* current = entry.meta.importer ? entry.meta.importer->safe_cast<T>() : nullptr;
    if(current == nullptr)
    {
        error = "The asset is no longer in the project, or its import settings changed type.";
        return false;
    }
    auto edited = std::make_shared<T>(*current);
    std::forward<Edit>(edit)(*edited);
    entry.meta.importer = edited;
    if(!editor_actions::save_import_settings(key, entry.meta))
    {
        error = "The asset's .meta file could not be written.";
        return false;
    }
    return true;
}

} // namespace unravel::asset_actions
