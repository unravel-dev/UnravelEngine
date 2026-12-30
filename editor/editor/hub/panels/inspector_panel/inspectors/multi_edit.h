#pragma once

#include <context/context.hpp>
#include <entt/entity/handle.hpp>
#include <entt/meta/meta.hpp>

#include <hpp/optional.hpp>
#include <serialization/document_paths.h>
#include <uuid/generate_uuid.h>

#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace unravel
{

/**
 * @brief Editing several entities through the Inspector at once.
 *
 * The Inspector draws one entity of the selection, the one selected last, and shows the components and scripts every
 * selected entity has. An edit of one of their rows is carried to every other selected entity: the component's state
 * before and after the edit is compared, and only what changed under the edited row is loaded into the others
 * (dragging X of a position leaves each entity's Y and Z as they are). The edit of all of them is one undo step, and
 * on prefab instances each changed field becomes an override, as a single edit records it. A script reaches the one
 * that stands for it on each entity (find_script): of the same type, at the same place among those of its type.
 *
 * Rows whose value differs between the selected entities are marked; the value shown is the drawn entity's.
 */
namespace multi_edit
{

/// Starts drawing @p shown as the face of @p others too. Ended by end().
void begin(entt::handle shown, std::vector<entt::handle> others);
void end();

/// Whether the Inspector is drawing a selection of several entities.
auto is_active() -> bool;

/// The entities an edit made on @p shown reaches: every selected one while @p shown is the face of a selection, else
/// @p shown alone.
auto get_targets(entt::handle shown) -> std::vector<entt::handle>;

/// How many entities the selection drawn holds; 1 when it is one entity.
auto get_count() -> size_t;

/// Whether every selected entity has a component of @p type.
auto all_have(const entt::meta_type& type) -> bool;

/// Whether every selected entity has a script that stands for the drawn entity's one in @p slot.
auto all_have_script(const hpp::uuid& slot) -> bool;

/// The rows drawn while it lives are those of one native component or one script of the drawn entity: their edits reach
/// it on every selected entity.
class edit_scope
{
public:
    /// @param type The component; empty for rows that edit the drawn entity alone.
    explicit edit_scope(const entt::meta_type& type);
    /// @param script_slot The drawn entity's script; its edits reach the script that stands for it on each other entity.
    explicit edit_scope(const hpp::uuid& script_slot);
    ~edit_scope();

    edit_scope(const edit_scope&) = delete;
    auto operator=(const edit_scope&) -> edit_scope& = delete;
};

/// Whether an edit of a row drawn now is carried to the other selected entities.
auto covers_edit() -> bool;

/// While it lives, an edit gives every selected entity the drawn entity's value at one more row as well: the checkbox
/// of the row edited, which may be off on some of them. Each records the overrides of what changed on it.
class carried_row_scope
{
public:
    /// @param row_path The row, as its saved document names it; empty for none.
    explicit carried_row_scope(const std::string& row_path);
    ~carried_row_scope();

    carried_row_scope(const carried_row_scope&) = delete;
    auto operator=(const carried_row_scope&) -> carried_row_scope& = delete;

private:
    std::string outer_;
};

/**
 * @brief Tells that a drag field's value changed this frame. While the mouse drags it, the edit moves each selected
 *        entity's value by the same amount, as the gizmo does; a typed value, a slider and every other widget give
 *        all of them the drawn entity's value. Drag widgets call it when they change.
 * @param min, max The field's range, which each entity's moved value is kept in.
 */
void note_drag_change(double min = -std::numeric_limits<double>::infinity(),
                      double max = std::numeric_limits<double>::infinity());

/// Tells that the drag fields that changed this frame show a value saved in other numbers (a rotation in degrees, saved
/// as a quaternion): the edit gives every entity the drawn entity's value, for the saved ones do not move by an amount.
void note_drag_replaces_value();

/**
 * @brief Makes an edit of the drawn component's or script's row at @p row_path, and carries it to the others, as one
 *        undo step.
 *        Only what the edit changed is carried, element by element in arrays.
 * @param step_name The undo step's name: the row's proxy name, so undo and redo point at the row.
 * @param row_path The row's path inside the component, as its saved document names it: where each entity's prefab
 *        override is recorded, as the row's own edit records it.
 * @param pretty_row_path The row's path as the Inspector names it, for the changes list.
 * @param write Writes the edit into the drawn entity's component, as the row's own edit would.
 */
void record_edit(rtti::context& ctx,
                 const std::string& step_name,
                 const std::string& row_path,
                 const std::string& pretty_row_path,
                 const std::function<void()>& write);

/// Whether the value at @p row_path of the drawn component or script differs between the selected entities.
auto is_row_mixed(const std::string& row_path) -> bool;

/// A selected asset other than the one drawn.
struct asset_identity
{
    std::string key;
    hpp::uuid uid;
};

/// Starts drawing an asset as the face of @p others, the other selected assets of its type: Apply of its import
/// settings reaches them all. Ended by end_assets().
void begin_assets(std::vector<asset_identity> others);
void end_assets();

/// The other selected assets of the drawn asset's type; empty while one asset is drawn.
auto get_other_assets() -> const std::vector<asset_identity>&;

/**
 * @brief An edit of the drawn asset carried to the other selected assets of its type, from its first change to its
 *        end, as an entity's edit is carried (record_edit): only what it changed, element by element in arrays, each
 *        list keeping the other asset's length, and while a drag moves a number, each other's moves by the same
 *        amount. It works from every asset's document at the edit's start, so an asset reloaded meanwhile still takes
 *        all of it, and a value dragged back to where it started puts each other's back too.
 */
class asset_edit
{
public:
    /// What one other asset loads: a document under the edit's root, and the paths of it to load.
    struct load
    {
        std::string document;
        serialization::path_set paths;
    };

    /**
     * @param type The assets' reflected type.
     * @param root The node their documents hold them under.
     * @param drawn_before The drawn asset's document before the edit.
     * @param others_before The other assets' documents before the edit.
     */
    asset_edit(entt::meta_type type,
               std::string root,
               std::string drawn_before,
               std::vector<std::string> others_before);

    /// Carries the drawn asset's change in this frame, from @p frame_before to @p drawn_after: what each other asset
    /// loads, in the order of @p others_before; nothing when the frame changed nothing.
    auto carry(const std::string& frame_before, const std::string& drawn_after) -> std::vector<load>;

private:
    entt::meta_type type_;
    std::string root_;
    std::string drawn_before_;
    std::vector<std::string> others_before_;
    /// Every path the edit has changed so far.
    serialization::path_set changed_;
    /// The range a drag keeps each moved number in, once the edit has dragged.
    hpp::optional<std::pair<double, double>> drag_;
};

} // namespace multi_edit
} // namespace unravel
