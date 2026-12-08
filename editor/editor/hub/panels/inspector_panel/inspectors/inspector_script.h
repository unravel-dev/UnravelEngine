#pragma once
#include "inspector.h"

#include <engine/scripting/ecs/components/script_component.h>

#include <entt/entity/handle.hpp>

#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief The entities the menu items of a script's member rows run on while the Inspector draws that script's values:
 * the entity it shows and those selected with it. The entity inspector fills it with an inspected_context_scope.
 */
auto get_script_command_targets() -> std::vector<entt::handle>&;

/**
 * @brief Which members of the script object the Inspector draws next it draws, while the scope lives: the member at one
 *        path, or every member but some. A custom editor's PropertyField and DrawPropertiesExcluding draw the default
 *        rows through it. A member the path passes through draws without its section title; the member at its end
 *        draws whole, nested members included.
 */
class script_member_filter_scope
{
public:
    /**
     * @param path The member names from the object down to the member drawn, or empty for every member.
     * @param label The label of the member drawn in place of its own, or empty.
     * @param excluded Members of the object left out when @p path is empty.
     */
    script_member_filter_scope(std::vector<std::string> path, std::string label, std::vector<std::string> excluded);
    ~script_member_filter_scope();
    script_member_filter_scope(const script_member_filter_scope&) = delete;
    auto operator=(const script_member_filter_scope&) -> script_member_filter_scope& = delete;
};

/**
 * @brief Has the Inspector draw the members of @p object while the scope lives, whatever its type: for objects the
 *        editor keeps that are no script and not [Serializable], its C# windows. Objects its members hold are drawn
 *        by the usual rule.
 */
class script_member_owner_scope
{
public:
    explicit script_member_owner_scope(const dotnet::object_pinned_ptr& object);
    ~script_member_owner_scope();
    script_member_owner_scope(const script_member_owner_scope&) = delete;
    auto operator=(const script_member_owner_scope&) -> script_member_owner_scope& = delete;

private:
    const void* previous_{};
};

struct inspector_mono_object : public crtp_meta_type<inspector_mono_object, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_mono_object, dotnet::object)

struct inspector_mono_object_pinned : public crtp_meta_type<inspector_mono_object_pinned, inspector_mono_object>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_mono_object_pinned, dotnet::object_pinned_ptr)

/// A key of a C# enum type in the editor copy of a dictionary: the value, and the enum type that
/// names it. Keys compare by value alone.
struct mono_enum_key
{
    std::int64_t value{};
    dotnet::type type{};

    friend auto operator<(const mono_enum_key& lhs, const mono_enum_key& rhs) -> bool
    {
        return lhs.value < rhs.value;
    }

    friend auto operator==(const mono_enum_key& lhs, const mono_enum_key& rhs) -> bool
    {
        return lhs.value == rhs.value;
    }
};

/// A combo of the names of the enum; a value the enum does not name shows as its number.
struct inspector_mono_enum_key : public crtp_meta_type<inspector_mono_enum_key, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_mono_enum_key, mono_enum_key)
} // namespace unravel
