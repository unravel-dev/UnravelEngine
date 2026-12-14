#pragma once

#include <hpp/string_view.hpp>
#include <hpp/uuid.hpp>

#include <string>
#include <vector>

namespace unravel
{
namespace asset_references
{

/**
 * @brief Every quoted uuid in a text asset file - a scene, a prefab, a material, an import setting.
 * Asset handles and other asset fields store their asset's uid that way ("uid", "prefab_uid",
 * "document"); the caller keeps the ones the asset database knows. Nil uids are skipped.
 * @return The uids in order of first appearance, without repeats.
 */
auto find_quoted_uids(hpp::string_view text) -> std::vector<hpp::uuid>;

/**
 * @brief Every quoted string in `text` that starts with `protocol` followed by ":/", such as
 * "app:/data/ui/click.wav" - asset paths written into scene fields or script literals.
 * Single and double quotes both count.
 * @return The paths in order of first appearance, without repeats.
 */
auto find_quoted_protocol_paths(hpp::string_view text, hpp::string_view protocol) -> std::vector<std::string>;

/**
 * @brief The files a UI document or style sheet points at: href and src attribute values, url(...)
 * values and @import targets, as written (relative to the file or a protocol path). Fragments,
 * data: URIs and web addresses are skipped.
 * @return The paths in order of first appearance, without repeats.
 */
auto find_ui_linked_paths(hpp::string_view text) -> std::vector<std::string>;

/**
 * @brief The key a link of a UI document or style sheet names: a protocol path as written, or a relative path read
 * from the folder of `from_key` ("app:/data/ui/menu.rhtml" and "../images/a.png" give "app:/data/images/a.png").
 * @return Empty when the link climbs out of its protocol's root, or `from_key` has no protocol.
 */
auto resolve_linked_path(const std::string& from_key, const std::string& link) -> std::string;

/**
 * @brief The keys of the files the UI document or style sheet at `from_key` links (find_ui_linked_paths, then
 * resolve_linked_path), skipping links that climb out of its protocol's root.
 * @return The keys in order of first appearance.
 */
auto find_ui_linked_keys(const std::string& from_key, hpp::string_view text) -> std::vector<std::string>;

} // namespace asset_references
} // namespace unravel
