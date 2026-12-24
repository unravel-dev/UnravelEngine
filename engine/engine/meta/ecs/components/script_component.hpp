#pragma once
#include <engine/scripting/ecs/components/script_component.h>
#include <reflection/reflection.h>
#include <serialization/associative_archive.h>
#include <serialization/serialization.h>

#include <hpp/optional.hpp>
#include <string>
#include <hpp/string_view.hpp>

namespace ser20
{
    SAVE_EXTERN(dotnet::object);
    LOAD_EXTERN(dotnet::object);
}

namespace unravel
{
/// The key a saved script keeps its slot under, beside its type. Not a C# identifier, so it
/// cannot collide with a field of the script.
inline constexpr const char* SCRIPT_SLOT_KEY = "@slot";

/// The node save_to_stream writes one script under.
inline constexpr const char* SCRIPT_OBJECT_KEY = "script_object";

/// How a script's array or List is saved: the name of its element type, its size and its elements. Its elements are
/// named in property paths as the list's own ("waves[1]"), without these keys.
inline constexpr const char* SCRIPT_LIST_TYPE_KEY = "type";
inline constexpr const char* SCRIPT_LIST_SIZE_KEY = "size";
inline constexpr const char* SCRIPT_LIST_ELEMENTS_KEY = "container";
/// What save_script_values writes in a list's element that is null, which a saved scene writes as an object without
/// members. No C# member can have the name.
inline constexpr const char* SCRIPT_LIST_NULL_ELEMENT_KEY = "$null";

/// How a script's Dictionary is saved: two such lists of one length.
inline constexpr const char* SCRIPT_DICTIONARY_KEYS_KEY = "keys";
inline constexpr const char* SCRIPT_DICTIONARY_VALUES_KEY = "values";

/**
 * @brief How a script is named in a property path: "[<slot>]" after "script_components".
 *
 * By slot rather than position, so an override follows the script wherever it sits in the
 * list - with several scripts of one type, and after another script is removed.
 */
auto script_slot_segment(const hpp::uuid& slot) -> std::string;

/// The slot a script property path names ("script_components[<slot>]/..."), if it names one.
auto parse_script_slot(hpp::string_view property_path) -> hpp::optional<hpp::uuid>;

SAVE_EXTERN(script_component);
LOAD_EXTERN(script_component);
REFLECT_EXTERN(script_component);

LOAD_EXTERN(script_component::script_object);
SAVE_EXTERN(script_component::script_object);

auto save_to_stream(std::ostream& stream, entt::const_handle e, const script_component::script_object& obj) -> bool;
auto load_from_stream(std::istream& stream, entt::handle e, script_component::script_object& obj) -> bool;

/// @p script of @p e as save_to_stream writes it, in compact text; empty when it has no object.
auto save_script_values(entt::const_handle e, const script_component::script_object& script) -> std::string;

/**
 * @brief Loads the values of @p saved, a script of the same type as save_script_values wrote it, into the live @p script
 *        of @p e: the object stays, with what it does not save. The script keeps its slot.
 *
 * A path filter in force names the values to load below the node SCRIPT_OBJECT_KEY, as the Inspector's rows name them
 * ("waves[1]/delay", "offset/x"); every other value stays as it is. A list, a dictionary, a gradient, an object or an
 * element of a list that was null when it was saved becomes null.
 * @return False when @p saved does not read.
 */
auto load_script_values(const std::string& saved, entt::handle e, const script_component::script_object& script) -> bool;

/**
 * @brief Writes the public fields and properties of @p object into @p ar under @p name, as a script's members are
 *        saved, whatever its type: for objects a host keeps that are no script, such as C# windows and a game's saves.
 *        An Entity member is written as a link to nothing, since the object belongs to no scene.
 * @return False when the save failed, as the log says.
 */
auto save_members(ser20::oarchive_associative_t& ar, const char* name, const dotnet::object& object) -> bool;

/**
 * @brief Loads into @p object the members @p ar holds under @p name, as save_members wrote them. A member that does
 *        not load keeps its value, and an Entity member loads as no entity.
 * @return False when the object does not read.
 */
auto load_members(ser20::iarchive_associative_t& ar, const char* name, dotnet::object& object) -> bool;

/**
 * @brief Writes the public fields and properties of @p object as a script's members are saved, whatever its type: for
 *        objects a host keeps that are no script, such as C# windows. An Entity member is written as a link to
 *        nothing, since the object belongs to no scene.
 * @return The saved members; empty when the save failed, as the log says.
 */
auto save_members_to_string(const dotnet::object& object) -> std::string;

/**
 * @brief Loads into @p object the members @p saved holds, as save_members_to_string wrote them. A member that does not
 *        load keeps its value, and an Entity member loads as no entity.
 * @return False when @p saved does not read.
 */
auto load_members_from_string(const std::string& saved, dotnet::object& object) -> bool;

/**
 * @brief Puts the script @p saved holds (as save_to_stream wrote it) in the place of the script in @p slot, at
 *        @p index of the entity's list, keeping the slot; a slot the entity does not have yet is inserted there.
 * @return False when @p saved does not load: the entity's scripts are left as they were.
 */
auto replace_script(entt::handle e,
                    script_component& scripts,
                    const hpp::uuid& slot,
                    size_t index,
                    const std::string& saved) -> bool;


} // namespace unravel
