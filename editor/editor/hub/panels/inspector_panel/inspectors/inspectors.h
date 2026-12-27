#pragma once

#include "entt/core/fwd.hpp"
#include "inspector.h"
#include "property_override_view.h"
#include "property_path_generator.h"
#include <context/context.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <editor/editing/prefab_removal_record.h>
#include <hpp/string_view.hpp>
#include <hpp/uuid.hpp>

#include <map>
#include <memory>
#include <utility>

namespace unravel
{
class material;

/**
 * @brief Registry for managing type-specific inspector instances
 * 
 * Automatically discovers and registers all inspector types that derive from
 * the base inspector class. Maps type IDs to their corresponding inspector
 * instances for efficient lookup during property inspection.
 */
struct inspector_registry
{
    /**
     * @brief Constructor that auto-discovers and registers all inspector types
     * 
     * Uses reflection to find all types derived from inspector and creates
     * instances for each registered type-inspector pair.
     */
    inspector_registry();

    /// Map from type ID to inspector instance for fast lookup
    std::unordered_map<entt::id_type, std::shared_ptr<inspector>> type_map;
};

/**
 * @brief Stores both pretty and serialization paths for a prefab override
 * 
 * Prefab overrides need two path representations: a human-readable path for
 * display in the inspector, and a technical serialization path for matching
 * during deserialization and data persistence.
 */
struct prefab_property_override
{
    /// Human-readable path for inspector display (e.g., "Transform/Position/X")
    std::string pretty_path;
    /// Technical path for deserialization matching (e.g., "entities[0]/components/Transform/local_transform/position/x")
    std::string serialization_path;

    /**
     * @brief Default constructor
     */
    prefab_property_override() = default;
    
    /**
     * @brief Creates override from pretty path and serialization path
     * @param pretty Human-readable path for display
     * @param serialization Technical path for serialization
     * @return Constructed prefab_property_override instance
     */
    static auto create(const std::string& pretty, const std::string& serialization) -> prefab_property_override
    {
        prefab_property_override override;
        override.pretty_path = pretty;
        override.serialization_path = serialization;
        return override;
    }

    /**
     * @brief Equality comparison based on serialization path
     * @param other Other override to compare with
     * @return true if serialization paths match
     */
    auto operator==(const prefab_property_override& other) const -> bool
    {
        return serialization_path == other.serialization_path;
    }

    /**
     * @brief Less-than comparison for sorting based on serialization path
     * @param other Other override to compare with
     * @return true if this serialization path is lexicographically less
     */
    auto operator<(const prefab_property_override& other) const -> bool
    {
        return serialization_path < other.serialization_path;
    }
};

/// The property path of a script below its script component, as prefab overrides and the Inspector's rows name it:
/// "script_components[<slot>]/Game.Turret".
auto get_script_path(const hpp::uuid& slot, const std::string& type_name) -> std::string;

/// The same as the changes list shows it, by the script's place on its entity: "Scripts[0]/Game.Turret".
auto get_pretty_script_path(size_t index, const std::string& type_name) -> std::string;

/// Component headers drawn in one frame, by the state they show.
struct component_header_counts
{
    int open{};
    int folded{};

    void count(bool is_open)
    {
        (is_open ? open : folded)++;
    }
};

/**
 * @brief What the inspector panel's toolbar filters: rows whose name holds the text (or that hold such rows), and,
 * with only_overridden, rows something overrides (or that hold such rows). Inactive in every other window.
 */
struct inspector_filter
{
    /// The text to find, in lower case; empty: no text filter.
    std::string text;
    bool only_overridden{};
    /// Rows under a row whose name held the text: they all pass the text filter.
    int matched_ancestors{};

    auto is_active() const -> bool
    {
        return !text.empty() || only_overridden;
    }
};

struct inspector_context
{
    entt::registry* inspected_registry{};
    /// The toolbar's filter, set while the inspector panel draws the inspected object.
    inspector_filter filter;
    /// A link to a row asks for the filter to go, since it may hide the row: the inspector panel drops its search
    /// and its overridden toggle before it draws again.
    bool is_filter_reset_requested{};
    /// Open state every component header drawn in this frame takes: expand and collapse all of
    /// the inspector toolbar. The inspector panel drops it once it drew the inspected object.
    hpp::optional<bool> component_headers_open_request;
    /// Component headers of the inspected object. The inspector panel restarts the count before
    /// it draws the object, so its toolbar, drawn first, reads what the last frame showed.
    component_header_counts component_headers;
    /// Where, in the window, the rows of the property list being drawn start: a property header there has no rows
    /// above it.
    float rows_top_y{};
    /// The asset of each type the Inspector drew last through a mutable asset proxy (make_mutable_asset_proxy), by the
    /// type and with the asset's uid: while it reloads its rows draw a copy of it. Dropped when the Inspector stops
    /// showing the object.
    std::map<entt::id_type, std::pair<hpp::uuid, std::shared_ptr<void>>> last_drawn_assets;
};

/**
 * @brief Global context for tracking prefab override changes during inspection
 * 
 * Manages the state needed to track which properties have been modified in
 * prefab instances, enabling the override system that allows instances to
 * deviate from their prefab templates while maintaining the connection.
 */
struct prefab_override_context
{
    /**
     * @brief Default constructor
     */
    prefab_override_context() = default;

    /// Callback function to check if a specific property path is already overridden
    std::function<bool(const hpp::uuid& entity_uuid, const std::string& component_path)> is_path_overridden_callback;

    /// Current property path context for serialization paths
    property_path_context path_context;
    /// Current property path context for human-readable paths
    property_path_context pretty_path_context;

    /// The prefab root entity that contains the prefab_component
    entt::handle prefab_root_entity;
    /// The specific entity currently being inspected
    entt::handle entity;

    /// Temporary scene for prefab comparison operations
    scene prefab_scene{"prefab_diff_scene"};
    /// Version tracking for prefab changes
    uintptr_t prefab_version{};

    /// Whether we're currently inspecting a prefab instance
    bool is_active = false;

    /// The names of the properties from the component down to the row drawn now, kept whether or not a prefab
    /// instance is inspected: what editing several entities at once compares a row by.
    std::vector<std::string> row_segments;
    /// The same names as the Inspector shows them, for the changes list.
    std::vector<std::string> pretty_row_segments;

    /// The drawn row's path inside its component, as the component's saved document names it: "light/intensity".
    auto get_row_path() const -> std::string;
    /// The drawn row's path as the Inspector names it: "Light/Intensity".
    auto get_pretty_row_path() const -> std::string;

    /**
     * @brief Sets the entity UUID for both path contexts
     * @param uuid UUID of the entity being inspected
     */
    void set_entity_uuid(const hpp::uuid& uuid);

    /**
     * @brief Sets the component type for both path contexts
     * @param type Technical component type name
     * @param pretty_type Human-readable component type name
     */
    void set_component_type(const std::string& type, const std::string& pretty_type);

    /**
     * @brief Pushes a new path segment onto both contexts and applies override styling
     * @param segment Technical path segment
     * @param pretty_segment Human-readable path segment
     */
    void push_segment(const std::string& segment, const std::string& pretty_segment);

    /**
     * @brief Pops the last path segment and removes override styling if needed
     */
    void pop_segment();

    /**
     * @brief Initialize context for inspecting a prefab instance
     * @param entity The prefab instance entity being inspected
     * @return true if successfully initialized for prefab inspection
     */
    auto begin_prefab_inspection(entt::handle entity) -> bool;

    /**
     * @brief End prefab inspection context and clean up state
     */
    void end_prefab_inspection();

    /**
     * @brief Record a property override when a change is detected
     * 
     * Uses the current property path context to determine what was changed. The override list
     * keeps the widest path (prefab_statements::add_override): this override replaces the ones
     * below it, and is not added under one that covers it already.
     * @return true if override was successfully recorded
     */
    auto record_override() -> bool;

    auto reset_override() -> bool;

    /**
     * @brief Check if the current property path is already overridden
     * @return true if the current path has an existing override
     */
    auto is_path_overridden() const -> bool
    {
        return is_path_overridden_callback
                   ? is_path_overridden_callback(path_context.get_entity_uuid(),
                                                 path_context.get_current_path_with_component_type())
                   : false;
    }

    /**
     * @brief Finds the prefab root entity by traversing up the parent hierarchy
     * @param entity The entity to start searching from
     * @return Handle to the entity with prefab_component, or empty handle if not found
     */
    static auto find_prefab_root_entity(entt::handle entity) -> entt::handle;
    
    /**
     * @brief Gets the prefab UUID of an entity from its prefab_id_component
     * @param entity The entity to get the UUID from
     * @return The prefab UUID, or nil UUID if entity has no prefab_id_component
     */
    static auto get_entity_prefab_uuid(entt::handle entity) -> hpp::uuid;
    
    /**
     * @brief Marks transform properties as changed in prefab override system
     * @param entity Entity whose transform was modified
     * @param position Whether position was changed
     * @param rotation Whether rotation was changed
     * @param scale Whether scale was changed
     * @param skew Whether skew was changed
     */
    static void mark_transform_as_changed(entt::handle entity, bool position, bool rotation, bool scale, bool skew);
    static void mark_transform_global_as_changed(entt::handle entity, bool position, bool rotation, bool scale, bool skew);

    /**
     * @brief Marks entity active state as changed in prefab override system
     * @param entity Entity whose active state was modified
     */
    static void mark_active_as_changed(entt::handle entity);
    
    /**
     * @brief Marks text area as changed in prefab override system
     * @param entity Entity whose text area was modified
     */
    static void mark_text_area_as_changed(entt::handle entity);
    static void mark_ui_document_size_as_changed(entt::handle entity);
    /**
     * @brief Records the material slots whose shared material differs from @p before, each at
     *        the path the inspector records for the slot ("model/materials[2]"), so setting one
     *        slot overrides that slot alone. A change in the number of slots overrides the list.
     * @param entity Entity whose model's materials were set
     * @param before The model's shared materials before they were set
     */
    static void mark_materials_as_changed(entt::handle entity, const std::vector<asset_handle<material>>& before);

    /**
     * @brief Marks one slot's material instance as changed in prefab override system
     * @param entity Entity whose material instance was modified
     * @param slot Material slot of the instance
     */
    static void mark_material_instance_as_changed(entt::handle entity, uint32_t slot);

    /// Marks the Model component's weight of the morph target @p name as changed: its override path is the name's.
    static void mark_morph_weight_as_changed(entt::handle entity, const std::string& name);

    /**
     * @brief Marks a specific property as changed using component type
     * @param entity Entity that was modified
     * @param component_type Meta type of the component
     * @param property_path Path to the specific property that changed
     */
    /**
     * @brief Records what a reparent means for the prefabs involved. Call after the move.
     *
     * Within one instance: parent, position and rotation become local overrides on the nearest
     * root (the prefab restates the old placement otherwise). Out of the instance that supplied
     * the subtree: the subtree is this scene's content now - prefab ids and slots dropped - and
     * removals are stated on the instances that supplied it, so their replays do not bring it
     * back. Into an instance from outside, or between plain entities: nothing.
     */
    static auto mark_entity_reparented(entt::handle entity, entt::handle old_parent, entt::handle new_parent)
        -> prefab_reparent_record;

    /// Undoes mark_entity_reparented. Call after the parent is restored.
    static void restore_entity_reparent(const prefab_reparent_record& record);

    static void mark_property_as_changed(entt::handle entity,
                                         const entt::meta_type& component_type,
                                         const std::string& property_path,
                                         const std::string& property_pretty_path = {});

    /**
     * @brief Marks a specific property as changed using component type names
     * @param entity Entity that was modified
     * @param component_type_name Technical name of the component type
     * @param component_pretty_type_name Human-readable name of the component type
     * @param property_path Path to the specific property that changed
     */
    static void mark_property_as_changed(entt::handle entity,
                                        const std::string& component_type_name,
                                        const std::string& component_pretty_type_name,
                                        const std::string& property_path,
                                        const std::string& property_pretty_path = {});

    /**
     * @brief Saves a component for mark_changed_properties to compare against.
     * @param entity Entity that has the component
     * @param component_type Meta type of the component
     * @return The component's saved state, or empty when the entity does not have it
     */
    static auto save_component_state(entt::handle entity, const entt::meta_type& component_type) -> std::string;

    /**
     * @brief Records the overrides implied by an edit made outside the inspector.
     *
     * For tools that write a component without walking its properties. Compares the component
     * with the state saved before the edit and records each property that differs, at the depth
     * the inspector records the same edit: into nested types it shows as groups of properties,
     * not into values it edits as one (math types, asset handles, enums, containers). Script
     * fields are recorded one per field. Call after the edit.
     * @param entity Entity that was modified
     * @param component_type Meta type of the component that was modified
     * @param state_before What save_component_state returned before the edit
     * @return What changed in the override list, for restore_overrides
     */
    /**
     * @brief Records the override an edit of one row records, for an edit made outside the row's own action: on the
     *        instance holding @p entity, at @p path of @p component_type.
     * @return What changed in the override list, for restore_overrides
     */
    static auto mark_path_changed(entt::handle entity,
                                  const entt::meta_type& component_type,
                                  const std::string& path,
                                  const std::string& pretty_path) -> prefab_override_record;

    static auto mark_changed_properties(entt::handle entity,
                                        const entt::meta_type& component_type,
                                        const std::string& state_before) -> prefab_override_record;

    /**
     * @brief Records that an instance no longer has a component its prefab gives it.
     *
     * The component as a whole becomes an override, which keeps the replay from restating it -
     * the removal survives the prefab's next save. Overrides on its fields go: the whole
     * component is this scene's now, and a narrower override would keep the broader one out.
     * Nothing is recorded for a component the prefab does not have. Call after the removal.
     * @param entity Entity the component was removed from
     * @param component_type Meta type of the removed component
     * @return What changed in the override list, for restore_overrides
     */
    static auto mark_component_removed(entt::handle entity, const entt::meta_type& component_type)
        -> prefab_override_record;

    /**
     * @brief Records that an instance no longer has a script its prefab gives it.
     *
     * The script as a whole becomes an override, named by its slot, which keeps the replay from
     * bringing it back; overrides on its fields go. Nothing is recorded for a script the prefab
     * does not have. Call after the removal.
     * @param entity Entity the script was removed from
     * @param slot Slot of the removed script
     * @param type_name Full name of the script's type, for the changes list
     * @param index Where the script sat in the entity's list, for the changes list
     * @return What changed in the override list, for restore_overrides
     */
    static auto mark_script_removed(entt::handle entity, const hpp::uuid& slot, const std::string& type_name, size_t index)
        -> prefab_override_record;

    /**
     * @brief Puts an override list back as it was before mark_changed_properties,
     *        mark_component_removed or mark_script_removed.
     *
     * Call on undo, after the values or the component are restored.
     */
    static void restore_overrides(const prefab_override_record& record);

    /**
     * @brief Checks if a property exists in the original prefab
     * @param cache_scene Temporary scene for prefab loading
     * @param prefab Handle to the prefab asset
     * @param entity_uuid UUID of the entity in the prefab
     * @param component_type Type name of the component
     * @param property_path Path to the property
     * @return true if the property exists in the original prefab
     */
    static auto exists_in_prefab(scene& cache_scene,
                                 const asset_handle<prefab>& prefab,
                                 hpp::uuid entity_uuid,
                                 const std::string& component_type,
                                 const std::string& property_path) -> bool;

    /**
     * @brief Marks an entity as removed from the prefab instance
     * @param entity Entity that was removed
     * @return What was changed, to hand to restore_entity_removal on undo
     */
    static auto mark_entity_as_removed(entt::handle entity) -> prefab_removal_record;

    /**
     * @brief Undoes exactly what mark_entity_as_removed recorded.
     */
    static void restore_entity_removal(const prefab_removal_record& record);
};

/**
 * @brief While alive, the drawn row's path keeps only its first @p depth segments, so the rows drawn in the scope are
 *        named from there down: a C# drawer that draws its script's rows again names them from the script, not from
 *        the value it draws. The segments come back when it ends; the override style of the rows it cut stays.
 */
class prefab_override_path_cut_scope
{
public:
    prefab_override_path_cut_scope(prefab_override_context& override_ctx, size_t depth);
    ~prefab_override_path_cut_scope();
    prefab_override_path_cut_scope(const prefab_override_path_cut_scope&) = delete;
    auto operator=(const prefab_override_path_cut_scope&) -> prefab_override_path_cut_scope& = delete;

private:
    prefab_override_context& override_ctx_;
    bool is_cut_{};
    property_path_context path_;
    property_path_context pretty_path_;
    std::vector<std::string> rows_;
    std::vector<std::string> pretty_rows_;
};

/**
 * @brief While alive, the drawn row's path names @p sibling, another property of the row's object, in place of the
 *        row's own: a row that shows two properties reads and writes the marks of each under its own path.
 */
class sibling_row_path_scope
{
public:
    sibling_row_path_scope(prefab_override_context& override_ctx, const entt::meta_data& sibling);
    ~sibling_row_path_scope();
    sibling_row_path_scope(const sibling_row_path_scope&) = delete;
    auto operator=(const sibling_row_path_scope&) -> sibling_row_path_scope& = delete;

private:
    prefab_override_path_cut_scope cut_;
    prefab_override_context& override_ctx_;
};

/**
 * @brief Points at the last item drawn while the undo step named @p step_name was just undone or redone: frames it for
 * a second and scrolls to it. A row calls it right after its value, before its notes and buttons.
 */
void focus_row_on_undo_redo(rtti::context& ctx, const std::string& step_name);

auto add_property_action(rtti::context& ctx,
                         prefab_override_context& override_ctx,
                         inspect_result& result,
                         meta_any_proxy& var_proxy,
                         const entt::meta_any& old_var,
                         const entt::meta_any& new_var,
                         const entt::meta_custom& custom) -> bool;
/**
 * @brief Pushes debug view mode (increases debug view counter)
 */
void push_debug_view();

/**
 * @brief Pops debug view mode (decreases debug view counter)
 */
void pop_debug_view();

/**
 * @brief Checks if currently in debug view mode
 * @return true if debug view counter is greater than 0
 */
auto is_debug_view() -> bool;

/**
 * @brief Finds the inspector registered for a type
 * @param ctx Runtime type information context
 * @param type Type to look up
 * @return The inspector, or null when the type has none and is inspected through its properties
 */
auto get_inspector(rtti::context& ctx, const entt::meta_type& type) -> std::shared_ptr<inspector>;

/**
 * @brief Main entry point for inspecting any variable with automatic type resolution
 * @param ctx Runtime type information context
 * @param var Variable to inspect (will be modified if changed)
 * @param var_proxy Proxy for accessing the variable
 * @param info Metadata about the variable (read-only, property flags, etc.)
 * @param custom Custom attributes for specialized behavior
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_var(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info = {},
                 const entt::meta_custom& custom = {}) -> inspect_result;

/**
 * @brief Inspects all properties of a complex object recursively
 * @param ctx Runtime type information context
 * @param var Object whose properties to inspect
 * @param var_proxy Proxy for accessing the object
 * @param info Metadata about the object
 * @param custom Custom attributes for specialized behavior
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_var_properties(rtti::context& ctx,
                                entt::meta_any& var,
                                const meta_any_proxy& var_proxy,
                                const var_info& info = {},
                                const entt::meta_custom& custom = {}) -> inspect_result;

/**
 * @brief Draws one property in place of the inspector: returns true when it drew it (adding what
 * happened to `result`), false to let the inspector draw it as usual.
 */
using property_drawer = std::function<bool(entt::meta_any& object, const entt::meta_data& prop, inspect_result& result)>;

/**
 * @brief inspect_var_properties, with `drawer` taking over the properties it knows: a type's
 * inspector keeps the generic layout, groups and visibility rules and draws a few of its fields
 * its own way.
 */
auto inspect_var_properties(rtti::context& ctx,
                            entt::meta_any& var,
                            const meta_any_proxy& var_proxy,
                            const var_info& info,
                            const entt::meta_custom& custom,
                            const property_drawer& drawer) -> inspect_result;

/// Whether something passes the inspector's filter, and whether all of it does because its name held the text.
struct filter_match
{
    bool is_shown{true};
    bool is_whole{};
};

/// The filter match of a component of the inspected entity, by its name and everything its properties hold (none for
/// a component without reflected properties); type_name is the component's in prefab override paths.
auto match_component_filter(rtti::context& ctx,
                            entt::meta_any component,
                            const std::string& pretty_name,
                            const std::string& type_name) -> filter_match;

/// Whether `name` holds `lowercase_text`, in any case: the text test of the inspector's filter.
auto holds_text(const std::string& name, const std::string& lowercase_text) -> bool;

/**
 * @brief The filter match of a row an inspector draws with no reflected property behind it, by its name, its segment
 * taken on the override views: with the overridden toggle, it shows when the views mark it.
 */
auto match_row_filter(rtti::context& ctx, const std::string& name) -> filter_match;

/// While alive with `is_whole` set, every row passes the inspector's text filter: they are inside a match.
class inspector_filter_whole_scope
{
public:
    inspector_filter_whole_scope(rtti::context& ctx, bool is_whole);
    ~inspector_filter_whole_scope();
    inspector_filter_whole_scope(const inspector_filter_whole_scope&) = delete;
    auto operator=(const inspector_filter_whole_scope&) -> inspector_filter_whole_scope& = delete;

private:
    inspector_filter* filter_{};
};

/// While the inspector filters, the next tree node opens, so what passes the filter shows.
void open_next_node_while_filtering();

/// A property_drawer for the rows of a sub-object, which gets the sub-object's proxy too.
using sub_object_drawer = std::function<bool(entt::meta_any& object,
                                             const meta_any_proxy& object_proxy,
                                             const entt::meta_data& prop,
                                             inspect_result& result)>;

/// Draws the value of a property's row, changing the value it is given.
using property_value_drawer = std::function<inspect_result(entt::meta_any& value)>;

/**
 * @brief Inspects one reflected property of `object` the way inspect_var_properties draws each of
 * its properties: a labeled row (or group), its tooltip, and the edit recorded for undo. When the property is a
 * sub-object without an inspector of its own, `drawer` takes over the rows it knows. With `draw_value` the row shows
 * what it draws in place of the value's own widget, and is a row like any other in the rest.
 */
auto inspect_property(rtti::context& ctx,
                      entt::meta_any& object,
                      const meta_any_proxy& var_proxy,
                      const entt::meta_data& prop,
                      const sub_object_drawer& drawer = {},
                      const property_value_drawer& draw_value = {}) -> inspect_result;

/**
 * @brief inspect_var_properties, with `drawer` taking over the rows it knows inside the object's sub-objects.
 */
auto inspect_var_sub_objects(rtti::context& ctx,
                             entt::meta_any& var,
                             const meta_any_proxy& var_proxy,
                             const var_info& info,
                             const entt::meta_custom& custom,
                             const sub_object_drawer& drawer) -> inspect_result;

/**
 * @brief Gives @p prop of @p object the value @p value as its own row would: the undo step, the prefab override and the
 * other selected entities. A value it has already writes nothing. For a widget drawn among the object's rows, whose
 * path is the one being drawn.
 */
auto write_property(rtti::context& ctx,
                    entt::meta_any& object,
                    const meta_any_proxy& object_proxy,
                    const entt::meta_data& prop,
                    const entt::meta_any& value) -> inspect_result;

/// write_property from inside the row of another property of @p object, for a row that edits more than its own.
auto write_sibling_property(rtti::context& ctx,
                            entt::meta_any& object,
                            const meta_any_proxy& object_proxy,
                            const entt::meta_data& sibling,
                            const entt::meta_any& value) -> inspect_result;

/// Custom attribute of a property: the name of a sibling bool that turns it on, drawn as a checkbox before the
/// property's value. The bool has no row of its own: the property's row answers for it in the filter, in what differs
/// between the selected entities and in the prefab override it marks and reverts. An edit of a value that is off turns
/// it on, in the same undo step.
inline constexpr const char* TOGGLE_PROPERTY_ATTRIBUTE = "toggle_property";

/// The sibling of @p prop in @p type that turns it on (TOGGLE_PROPERTY_ATTRIBUTE); empty for none.
auto find_toggle_property(const entt::meta_type& type, const entt::meta_data& prop) -> entt::meta_data;

/// The checkbox of a row (TOGGLE_PROPERTY_ATTRIBUTE), for the inspector of the row's value.
struct row_toggle
{
    /// Whether the value is on. An inspector may show one that is off as idle.
    bool is_on{true};
    /// Set by the inspector to turn the value on without an edit of it.
    bool is_turned_on{};
};

/// The checkbox of the row whose value is drawn now; null for a row without one.
auto get_row_toggle() -> row_toggle*;

/// Custom attribute of an array property: the name of a sibling array property whose element i is drawn under
/// element i, so the two read as one list (a model's shared materials and their material instances). The sibling
/// has no row of its own, and the array keeps one element per index: no adding, removing or moving.
inline constexpr const char* PAIRED_PROPERTY_ATTRIBUTE = "paired_property";

/**
 * @brief The sibling array an array draws under its elements (PAIRED_PROPERTY_ATTRIBUTE).
 */
struct array_pairing
{
    /// The sibling array, read for this frame; an element edited in it is written back through `proxy`.
    entt::meta_any var;
    meta_any_proxy proxy;
    entt::meta_data prop;
};

/**
 * @brief Inspects array-like containers with add/remove functionality
 * @param ctx Runtime type information context
 * @param var Array container to inspect
 * @param var_proxy Proxy for accessing the container
 * @param prop Meta property information for the array
 * @param info Metadata about the container
 * @param custom Custom attributes for specialized behavior
 * @param pairing The sibling array drawn under the elements, if any
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_array(rtti::context& ctx,
                       entt::meta_any& var,
                       const meta_any_proxy& var_proxy,
                       const entt::meta_data& prop,
                       const var_info& info = {},
                       const entt::meta_custom& custom = {},
                       array_pairing* pairing = nullptr) -> inspect_result;

/**
 * @brief Inspects array-like containers with custom name and tooltip
 * @param ctx Runtime type information context
 * @param var Array container to inspect
 * @param var_proxy Proxy for accessing the container
 * @param name Display name for the array
 * @param tooltip Help text for the array
 * @param info Metadata about the container
 * @param custom Custom attributes for specialized behavior
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_array(rtti::context& ctx,
                       entt::meta_any& var,
                       const meta_any_proxy& var_proxy,
                       const std::string& name,
                       const std::string& tooltip,
                       const var_info& info = {},
                       const entt::meta_custom& custom = {},
                       array_pairing* pairing = nullptr) -> inspect_result;

/// Custom attribute of an associative container: a std::vector<entt::meta_any> of keys a new entry
/// may take, tried in order. For a key type that cannot list its own values, like a C# enum.
inline constexpr const char* ASSOCIATIVE_KEY_CANDIDATES_ATTRIBUTE = "key_candidates";

/**
 * @brief Inspects associative containers like maps and sets
 * @param ctx Runtime type information context
 * @param var Associative container to inspect
 * @param var_proxy Proxy for accessing the container
 * @param prop Meta property information for the container
 * @param info Metadata about the container
 * @param custom Custom attributes for specialized behavior
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_associative_container(rtti::context& ctx,
                                   entt::meta_any& var,
                                   const meta_any_proxy& var_proxy,
                                   const entt::meta_data& prop,
                                   const var_info& info = {},
                                   const entt::meta_custom& custom = {}) -> inspect_result;

/**
 * @brief Inspects associative containers with a custom name and tooltip
 * @param ctx Runtime type information context
 * @param var Associative container to inspect
 * @param var_proxy Proxy for accessing the container
 * @param name Display name for the container
 * @param tooltip Help text for the container
 * @param info Metadata about the container
 * @param custom Custom attributes for specialized behavior
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_associative_container(rtti::context& ctx,
                                   entt::meta_any& var,
                                   const meta_any_proxy& var_proxy,
                                   const std::string& name,
                                   const std::string& tooltip,
                                   const var_info& info = {},
                                   const entt::meta_custom& custom = {}) -> inspect_result;

/**
 * @brief Inspects enumeration types with dropdown selection
 * @param ctx Runtime type information context
 * @param var Enum variable to inspect
 * @param var_proxy Proxy for accessing the enum
 * @param info Metadata about the enum
 * @return Result indicating what changes occurred during inspection
 */
auto inspect_enum(rtti::context& ctx,
                  entt::meta_any& var,
                  const meta_any_proxy& var_proxy,
                  const var_info& info = {}) -> inspect_result;

/// Colours of the status line a component's inspector draws over its properties: doing what it is set to (a joint
/// active, a target reached), idle or waiting, and failed (a joint broken).
inline constexpr ImU32 INSPECTOR_STATUS_ACTIVE_COLOR = IM_COL32(96, 200, 110, 255);
inline constexpr ImU32 INSPECTOR_STATUS_IDLE_COLOR = IM_COL32(150, 150, 150, 255);
inline constexpr ImU32 INSPECTOR_STATUS_FAILED_COLOR = IM_COL32(230, 90, 80, 255);

/**
 * @brief Draws a dimmed hint that wraps at the window's edge: the notes an inspector or panel shows beside its own
 *        tools.
 * @param text The hint, in full sentences.
 */
void draw_inspector_hint(hpp::string_view text);

/**
 * @brief Convenience template function for inspecting objects of known type
 * @tparam T Type of the object to inspect
 * @param ctx Runtime type information context
 * @param obj Object to inspect
 * @return Result indicating what changes occurred during inspection
 */
template<typename T>
auto inspect(rtti::context& ctx, T& obj, const std::string& name = {}) -> inspect_result
{
    entt::meta_any var = entt::forward_as_meta(obj);
    return inspect_var(ctx, var, make_proxy(var, name));
}

} // namespace unravel