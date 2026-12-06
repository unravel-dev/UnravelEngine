#include "inspector_script.h"
#include "editor/imgui/integration/imgui.h"
#include "entt/core/any.hpp"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "inspectors.h"
#include "inspector_container_widgets.h"
#include <engine/assets/asset_manager.h>
#include <dotnetpp/dotnetpp.h>
#include <engine/scripting/ecs/systems/script_interop.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script_asset_reference.h>
#include <type_traits>
#include <functional>

#include <core/string_utils/utils.h>

#include <graphics/texture.h>

#include <engine/layers/layer_mask.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>


#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/audio/audio_clip.h>
#include <engine/ecs/prefab.h>
#include <engine/physics/physics_material.h>
#include <stack>

namespace unravel
{

auto get_mono_type_stack() -> std::stack<dotnet::type>&
{
    static std::stack<dotnet::type> stack;
    return stack;
}

void push_mono_type(const dotnet::type& type)
{
    get_mono_type_stack().push(type);
}

void pop_mono_type()
{
    get_mono_type_stack().pop();
}

auto get_current_mono_type() -> dotnet::type
{
    if(get_mono_type_stack().empty())
    {
        return {};
    }
    return get_mono_type_stack().top();
}

namespace
{
/// The script objects whose members are being drawn, the innermost last, by their pinned object: the key their
/// inspector's row_notes take.
auto get_drawn_mono_objects() -> std::vector<const void*>&
{
    static std::vector<const void*> objects;
    return objects;
}

/// Makes @p object the innermost object whose members are drawn while it lives.
struct drawn_mono_object_scope
{
    explicit drawn_mono_object_scope(const void* object)
    {
        get_drawn_mono_objects().push_back(object);
    }
    ~drawn_mono_object_scope()
    {
        get_drawn_mono_objects().pop_back();
    }
    drawn_mono_object_scope(const drawn_mono_object_scope&) = delete;
    auto operator=(const drawn_mono_object_scope&) -> drawn_mono_object_scope& = delete;
};

/// Lays out the row of the member @p name of the object being drawn: its label and tooltip, and under its value the
/// notes its object's inspector gives the member (the warnings of a script's OnValidate).
void push_member_row(property_layout& layout, const std::string& name, const std::string& tooltip = {})
{
    layout.set_data(name, tooltip);
    layout.set_notes_row(get_drawn_mono_objects().empty() ? nullptr : get_drawn_mono_objects().back(), name);
    layout.push_layout();
}

/// The first line of an exception's text: a managed exception's type and message, without its stack trace.
auto get_first_line(const std::string& text) -> std::string
{
    return text.substr(0, text.find('\n'));
}

/// Restores ImGui's stacks after an inspector unwound out of a script getter partway through its widgets. The
/// imbalance is expected there, so ImGui's error report (assert, log, tooltip) stays quiet for it.
void recover_imgui_state_after_getter(const ImGuiErrorRecoveryState& state)
{
    ImGuiIO& io = ImGui::GetIO();
    const bool was_asserting = io.ConfigErrorRecoveryEnableAssert;
    const bool was_logging = io.ConfigErrorRecoveryEnableDebugLog;
    const bool was_showing_tooltip = io.ConfigErrorRecoveryEnableTooltip;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableDebugLog = false;
    io.ConfigErrorRecoveryEnableTooltip = false;
    ImGui::ErrorRecoveryTryToRecoverState(&state);
    io.ConfigErrorRecoveryEnableAssert = was_asserting;
    io.ConfigErrorRecoveryEnableDebugLog = was_logging;
    io.ConfigErrorRecoveryEnableTooltip = was_showing_tooltip;
}

/// A read-only row naming the exception a property's getter threw; its tooltip holds the full text.
auto inspect_getter_exception(rtti::context& ctx, const std::string& name, const std::exception& e) -> inspect_result
{
    var_info field_info;
    field_info.is_property = true;
    field_info.read_only = true;
    std::string text = "Getter threw " + get_first_line(e.what());
    entt::meta_any var = entt::forward_as_meta(text);
    auto var_proxy = make_proxy(var);
    property_layout layout;
    push_member_row(layout, name);
    const inspect_result result = inspect_var(ctx, var, var_proxy, field_info);
    ImGui::SetItemTooltipEx("%s", e.what());
    return result;
}

/**
 * @brief Runs @p inspect, which reads a script property through its getter. The getter is the script's own code and
 * may throw - one that reads state only play mode sets up, say. The throw shows as a read-only row naming the
 * exception rather than unwinding out of the inspector and the frame.
 */
template<typename Inspect>
auto inspect_property_guarded(rtti::context& ctx, const std::string& name, Inspect&& inspect) -> inspect_result
{
    ImGuiErrorRecoveryState imgui_state;
    ImGui::ErrorRecoveryStoreState(&imgui_state);
    const size_t type_depth = get_mono_type_stack().size();
    try
    {
        return inspect();
    }
    catch(const std::exception& e)
    {
        recover_imgui_state_after_getter(imgui_state);
        while(get_mono_type_stack().size() > type_depth)
        {
            pop_mono_type();
        }
        return inspect_getter_exception(ctx, name, e);
    }
}
} // namespace

auto find_attribute(const std::string& name, const std::vector<dotnet::object>& attribs) -> dotnet::object
{
    auto it = std::find_if(std::begin(attribs),
                           std::end(attribs),
                           [&](const dotnet::object& obj)
                           {
                               return obj.get_type().get_name() == name;
                           });

    if(it != std::end(attribs))
    {
        return *it;
    }

    return {};
}


auto get_header(const dotnet::field& field) -> std::string
{
    auto attribs = field.get_attributes();
    auto header_attrib = find_attribute("HeaderAttribute", attribs);
    if(header_attrib.valid())
    {
        auto invoker = dotnet::make_field_invoker<std::string>(header_attrib.get_type(), "header");
        return invoker.get_value(header_attrib);
    }
    return "";
}
auto get_header(const dotnet::property& property) -> std::string
{
    auto attribs = property.get_attributes();
    auto header_attrib = find_attribute("HeaderAttribute", attribs);
    if(header_attrib.valid())
    {
        auto invoker = dotnet::make_property_invoker<std::string>(header_attrib.get_type(), "header");
        return invoker.get_value(header_attrib);
    }
    return "";
}


/**
 * @brief Creates a proxy for a nested serializable object field
 * 
 * This creates a proxy that can access nested object fields while maintaining
 * proper property paths for the undo/redo system.
 */
template<typename Invoker>
auto make_nested_object_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_field) -> meta_any_proxy
{
    meta_any_proxy nested_proxy;
    nested_proxy.impl->parent = obj_proxy.impl;
    auto field_name = mutable_field.get_name();
    nested_proxy.impl->type_name = mutable_field.get_type().get_fullname();
    nested_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return field_name;
        }
        return fmt::format("{}/{}", parent_name, field_name);
    }();
    
    nested_proxy.impl->getter = [obj_proxy, field_name](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the field name
            auto obj_type = mono_obj.get_type();
            auto field = obj_type.get_field(field_name);
            auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
            
            auto nested_obj = invoker.get_value(mono_obj);
            if(nested_obj.valid())
            {
                // Create a pinned pointer to avoid dangling references
                auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, nested_pinned};
                return true;
            }
        }
        return false;
    };
    
    nested_proxy.impl->setter = [obj_proxy, field_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(auto nested_pinned_ptr = value.try_cast<dotnet::object_pinned_ptr>())
            {
                // Recreate the invoker from the field name
                auto mono_obj = pinned_ptr->get_object();
                auto obj_type = mono_obj.get_type();
                auto field = obj_type.get_field(field_name);
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                
                auto nested_obj = (*nested_pinned_ptr)->get_object();
                invoker.set_value(mono_obj, nested_obj);
                return obj_proxy.impl->setter(proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return nested_proxy;
}

/**
 * @brief Creates a proxy for a nested serializable object property
 * 
 * This creates a proxy that can access nested object properties while maintaining
 * proper property paths for the undo/redo system.
 */
template<typename Invoker>
auto make_nested_property_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_property) -> meta_any_proxy
{
    meta_any_proxy nested_proxy;
    nested_proxy.impl->parent = obj_proxy.impl;
    auto prop_name = mutable_property.get_name();
    nested_proxy.impl->type_name = mutable_property.get_type().get_fullname();
    nested_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return prop_name;
        }
        return fmt::format("{}/{}", parent_name, prop_name);
    }();

    nested_proxy.impl->getter = [obj_proxy, prop_name](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the property name
            auto obj_type = mono_obj.get_type();
            auto property = obj_type.get_property(prop_name);
            auto invoker = dotnet::make_property_invoker<dotnet::object>(property);
            
            auto nested_obj = invoker.get_value(mono_obj);
            if(nested_obj.valid())
            {
                // Create a pinned pointer to avoid dangling references
                auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, nested_pinned};
                return true;
            }
        }
        return false;
    };
    
    nested_proxy.impl->setter = [obj_proxy, prop_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(auto nested_pinned_ptr = value.try_cast<dotnet::object_pinned_ptr>())
            {
                // Recreate the invoker from the property name
                auto mono_obj = pinned_ptr->get_object();
                auto obj_type = mono_obj.get_type();
                auto property = obj_type.get_property(prop_name);
                auto invoker = dotnet::make_property_invoker<dotnet::object>(property);
                
                const auto& nested_obj = (*nested_pinned_ptr)->get_object();
                invoker.set_value(mono_obj, nested_obj);
                return obj_proxy.impl->setter(proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return nested_proxy;
}

/// How a nested serializable object is presented: a section titled with the member's name, as C++ sub-objects are,
/// or a foldout when the member has [Foldable].
struct nested_object_layout
{
    /// The member's name: the section's title or the foldout's label.
    std::string name;
    /// [Foldable]: a foldout instead of a titled section.
    bool is_foldable{};
    /// [Header] titles the member already, so the section draws no title of its own.
    bool has_header{};
    /// Members are drawn above this one, so its title follows a blank line.
    bool has_rows_above{};
};

// Forward declaration for recursive serializable object inspection
auto inspect_serializable_object(rtti::context& ctx,
                                 dotnet::object_pinned_ptr pinned_ptr,
                                 const meta_any_proxy& obj_proxy,
                                 const nested_object_layout& layout,
                                 const var_info& info) -> inspect_result;

/**
 * @brief Proxy wrapper for mono field access that integrates with meta_any_proxy system
 * 
 * This allows script field changes to be properly recorded in the undo/redo system
 * by providing a bridge between mono field access and the engine's property system.
 */
template<typename T>
struct mono_field_proxy
{
    dotnet::field field;
    std::string field_name;
    
    mono_field_proxy(dotnet::field f) : field(f), field_name(f.get_name()) {}
    
    auto get_name() const -> std::string { return field_name; }
    
    auto get_value(dotnet::object& obj) const -> T
    {
        auto invoker = dotnet::make_field_invoker<T>(field);
        return invoker.get_value(obj);
    }
    
    void set_value(dotnet::object& obj, const T& value) const
    {
        auto invoker = dotnet::make_field_invoker<T>(field);
        invoker.set_value(obj, value);
    }
    
    auto get_attributes() const
    {
        return field.get_attributes();
    }
    
    auto get_type() const
    {
        return field.get_type();
    }
    
    auto is_readonly() const { return field.is_readonly(); }
    auto is_const() const { return field.is_const(); }
};

/**
 * @brief Proxy wrapper for mono property access that integrates with meta_any_proxy system
 * 
 * This allows script property changes to be properly recorded in the undo/redo system
 * by providing a bridge between mono property access and the engine's property system.
 */
template<typename T>
struct mono_property_proxy
{
    dotnet::property property;
    std::string property_name;
    
    mono_property_proxy(dotnet::property p) : property(p), property_name(p.get_name()) {}
    
    auto get_name() const -> std::string { return property_name; }
    
    auto get_value(dotnet::object& obj) const -> T
    {
        auto invoker = dotnet::make_property_invoker<T>(property);
        return invoker.get_value(obj);
    }
    
    void set_value(dotnet::object& obj, const T& value) const
    {
        auto invoker = dotnet::make_property_invoker<T>(property);
        invoker.set_value(obj, value);
    }
    
    auto get_attributes() const
    {
        return property.get_attributes();
    }
    
    auto get_type() const
    {
        return property.get_type();
    }
    
    auto is_readonly() const { return property.is_readonly(); }
};

/**
 * @brief Creates a meta_any_proxy that can access script fields through the proxy wrapper
 * 
 * This creates the bridge between script field access and the engine's undo/redo system.
 * The proxy stores lambdas that know how to navigate from the parent object to the specific field.
 */
template<typename T, typename ProxyType>
auto make_script_proxy(const meta_any_proxy& obj_proxy, const ProxyType& script_proxy) -> meta_any_proxy
{
    meta_any_proxy field_proxy;
    field_proxy.impl->parent = obj_proxy.impl;
    field_proxy.impl->type_name = script_proxy.get_type().get_fullname();

    field_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return script_proxy.get_name();
        }
        return fmt::format("{}/{}", parent_name, script_proxy.get_name());
    }();

    field_proxy.impl->getter = [obj_proxy, script_proxy](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj_const = pinned_ptr->get_object();
            if(!mono_obj_const.valid())
            {
                return false;
            }
            // get_value requires non-const reference, but it only reads
            auto& mono_obj = const_cast<dotnet::object&>(mono_obj_const);
            auto field_value = script_proxy.get_value(mono_obj);
            // Create an owned copy to avoid dangling references
            result = entt::meta_any{std::in_place_type<T>, field_value};
            return true;
        }
        return false;
    };
    
    field_proxy.impl->setter = [obj_proxy, script_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(value.try_cast<T>())
            {
                auto mono_obj = pinned_ptr->get_object();
                script_proxy.set_value(mono_obj, value.cast<T>());
                return obj_proxy.impl->setter(proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return field_proxy;
}

/**
 * @brief Creates a specialized proxy for entity handle fields/properties in script objects
 * 
 * This handles the conversion between mono entity fields/properties and engine entity handles,
 * avoiding capturing heavy invoker objects by storing only the field/property name.
 */
template<typename Invoker>
auto make_entity_handle_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_field, rtti::context& ctx) -> meta_any_proxy
{
    meta_any_proxy handle_proxy;
    handle_proxy.impl->parent = obj_proxy.impl;
    auto field_name = mutable_field.get_name();
    constexpr bool is_property = std::is_base_of<dotnet::property, Invoker>::value;
    
    handle_proxy.impl->type_name = mutable_field.get_type().get_fullname();
    handle_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return field_name;
        }
        return fmt::format("{}/{}", parent_name, field_name);
    }();
    
    handle_proxy.impl->getter = [obj_proxy, field_name, &ctx](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the field/property name
            auto obj_type = mono_obj.get_type();
            entt::entity entity = entt::null;
            if constexpr(is_property)
            {
                auto property = obj_type.get_property(field_name);
                auto invoker = dotnet::make_property_invoker<entt::entity>(property);
                entity = invoker.get_value(mono_obj);
            }
            else
            {
                auto field = obj_type.get_field(field_name);
                auto invoker = dotnet::make_field_invoker<entt::entity>(field);
                entity = invoker.get_value(mono_obj);
            }
            
            auto& inspector_ctx = ctx.get_cached<inspector_context>();
            if(inspector_ctx.inspected_registry == nullptr)
            {
                return false;
            }
            entt::handle handle(*inspector_ctx.inspected_registry, entity);
            // Create an owned copy to avoid dangling references
            result = entt::meta_any{std::in_place_type<entt::handle>, handle};
            return true;
        }
        return false;
    };
    
    handle_proxy.impl->setter = [obj_proxy, field_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(value.try_cast<entt::handle>())
            {
                // Recreate the invoker from the field/property name
                auto mono_obj = pinned_ptr->get_object();
                auto obj_type = mono_obj.get_type();
                if constexpr(is_property)
                {
                    auto property = obj_type.get_property(field_name);
                    auto invoker = dotnet::make_property_invoker<entt::entity>(property);
                    auto handle = value.cast<entt::handle>();
                    invoker.set_value(mono_obj, handle.entity());
                }
                else
                {
                    auto field = obj_type.get_field(field_name);
                    auto invoker = dotnet::make_field_invoker<entt::entity>(field);
                    auto handle = value.cast<entt::handle>();
                    invoker.set_value(mono_obj, handle.entity());
                }
                return obj_proxy.impl->setter(proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return handle_proxy;
}

/**
 * @brief Creates a specialized proxy for asset handle fields in script objects
 * 
 * This handles the conversion between mono asset handles and engine asset handles,
 * including UID management and asset manager integration.
 */
template<typename T, typename Invoker>
auto make_asset_handle_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_field, rtti::context& ctx) -> meta_any_proxy
{
    meta_any_proxy asset_proxy;
    asset_proxy.impl->parent = obj_proxy.impl;
    auto field_name = mutable_field.get_name();
    
    asset_proxy.impl->type_name = mutable_field.get_type().get_fullname();
    asset_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return field_name;
        }
        return fmt::format("{}/{}", parent_name, field_name);
    }();
    asset_proxy.impl->getter = [obj_proxy, field_name, &ctx](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the field name
            auto obj_type = mono_obj.get_type();
            auto field = obj_type.get_field(field_name);
            auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
            auto asset = get_script_asset<T>(ctx.get_cached<asset_manager>(), invoker.get_value(mono_obj));
            // Create an owned copy to avoid dangling references
            result = entt::meta_any{std::in_place_type<asset_handle<T>>, asset};
            return true;
        }
        return false;
    };
    
    asset_proxy.impl->setter = [obj_proxy, field_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(value.try_cast<asset_handle<T>>())
            {
                // Recreate the invoker from the field name
                auto mono_obj = pinned_ptr->get_object();
                const auto& obj_type = mono_obj.get_type();
                auto field = obj_type.get_field(field_name);
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                set_script_asset(mono_obj, invoker, value.cast<asset_handle<T>>());
                return obj_proxy.impl->setter(proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return asset_proxy;
}

template<typename T>
struct mono_inspector
{
    /**
     * @brief Inspects a mono_object that directly represents a value of type T
     * 
     * This method is used when the mono_object itself is a value type (e.g., a boxed int32_t or math::vec2)
     * and should be inspected directly without going through fields/properties.
     * 
     * @param ctx The RTTI context
     * @param obj The mono_object to inspect (must be a value type representing T)
     * @param obj_proxy The proxy for the object
     * @param info Variable info
     * @return inspect_result The inspection result
     */
    static auto inspect_object(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const var_info& info) -> inspect_result
    {
        inspect_result result;
  
        auto type = obj.get_type();

        if(!type.valid())
        {
            type = get_current_mono_type();
        }

        // Create a proxy that can get/set the value directly from/to the mono_object
        meta_any_proxy value_proxy;
        value_proxy.impl->parent = obj_proxy.impl;
        value_proxy.impl->type_name = type.get_fullname();
        value_proxy.impl->name = obj_proxy.impl->name;
        
        value_proxy.impl->getter = [parent_proxy = obj_proxy](entt::meta_any& result) mutable -> bool
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                const auto& mono_obj = pinned_ptr->get_object();
                T value = dotnet_converter<T>::from_managed(dotnet::get_managed_ptr(mono_obj));
                result = entt::meta_any{std::in_place_type<T>, value};
                return true;
            }
            return false;
        };
        
        value_proxy.impl->setter = [parent_proxy = obj_proxy, obj_type = type](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(value.try_cast<T>() )
                {
                    auto mono_obj = pinned_ptr->get_object();
                    auto type = mono_obj.get_type();
                    if(!type.valid())
                    {
                        type = obj_type;
                    }
                    if(type.is_string())
                    {
                        if(std::is_same<T, std::string>::value)
                        {
                            auto str = value.cast<std::string>();
                            auto new_mono_obj = dotnet::object(dotnet_converter<std::string>::to_managed(str));
                            auto new_pinned = dotnet::make_object_pinned(new_mono_obj);
                            obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, new_pinned};

                            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);

                        }
                    }
                    else
                    {
                        auto mono_value = dotnet_converter<T>::to_managed(value.cast<T>());
                        // Boxing makes a new object: hand that one on, the pinned one still holds the old value.
                        mono_obj.box_value(mono_value, type);
                        auto new_pinned = dotnet::make_object_pinned(mono_obj);
                        obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, new_pinned};
                        return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);

                    }
                }
            }
            return false;
        };
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!value_proxy.impl->getter(var))
        {
            return result;
        }
        
        // Use the existing inspection infrastructure
        result |= inspect_var(ctx, var, value_proxy, info);
        
        return result;
    }

    static auto inspect_field(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                dotnet::field& field,
                                const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<T>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        // Use the new proxy system to enable undo/redo for script fields
        return inspect_invoker_with_proxy(ctx, obj, obj_proxy, field, field_info);
    }
    
    // New method that uses the proxy system for proper undo/redo support
    static auto inspect_invoker_with_proxy(rtti::context& ctx,
                                          dotnet::object& obj,
                                          const meta_any_proxy& obj_proxy,
                                          dotnet::field& field,
                                          const var_info& info) -> inspect_result
    {
        // Create script proxy wrapper
        mono_field_proxy<T> script_proxy(field);
        
        // Create meta_any_proxy that bridges to the script system
        auto field_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!field_proxy.impl->getter(var))
        {
            return {};
        }

        inspect_result result;

        // Extract attributes for custom metadata
        auto attribs = script_proxy.get_attributes();
        auto range_attrib = find_attribute("RangeAttribute", attribs);
        auto min_attrib = find_attribute("MinAttribute", attribs);
        auto max_attrib = find_attribute("MaxAttribute", attribs);
        auto step_attrib = find_attribute("StepAttribute", attribs);
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        entt::attributes meta_attribs;

        if(min_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(min_attrib.get_type(), "min");
            float min_value = invoker.get_value(min_attrib);
            meta_attribs["min"] = min_value;
        }

        if(range_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(range_attrib.get_type(), "min");
            float min_value = invoker.get_value(range_attrib);
            meta_attribs["min"] = min_value;
            
            auto max_invoker = dotnet::make_field_invoker<float>(range_attrib.get_type(), "max");
            float max_value = max_invoker.get_value(range_attrib);
            meta_attribs["max"] = max_value;
        }

        if(max_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(max_attrib.get_type(), "max");
            float max_value = invoker.get_value(max_attrib);
            meta_attribs["max"] = max_value;
        }

        if(step_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(step_attrib.get_type(), "step");
            float step_value = invoker.get_value(step_attrib);
            meta_attribs["step"] = step_value;
        }

        auto custom = entt::make_custom<entt::attributes>(meta_attribs);

        {
            property_layout layout;
            push_member_row(layout, script_proxy.get_name(), tooltip);
            result |= inspect_var(ctx, var, field_proxy, info, custom);
        }

        return result;
    }

    static auto inspect_property(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                dotnet::property& property,
                                const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<T>(property);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();

        // Use the new proxy system to enable undo/redo for script properties
        return inspect_property_with_proxy(ctx, obj, obj_proxy, property, field_info);
    }

    // New method that uses the proxy system for proper undo/redo support
    static auto inspect_property_with_proxy(rtti::context& ctx,
                                            dotnet::object& obj,
                                            const meta_any_proxy& obj_proxy,
                                            dotnet::property& property,
                                            const var_info& info) -> inspect_result
    {
        // Create script proxy wrapper
        mono_property_proxy<T> script_proxy(property);
        
        // Create meta_any_proxy that bridges to the script system
        auto prop_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!prop_proxy.impl->getter(var))
        {
            return {};
        }

        inspect_result result;

        // Extract attributes for custom metadata
        auto attribs = script_proxy.get_attributes();
        auto range_attrib = find_attribute("RangeAttribute", attribs);
        auto min_attrib = find_attribute("MinAttribute", attribs);
        auto max_attrib = find_attribute("MaxAttribute", attribs);
        auto step_attrib = find_attribute("StepAttribute", attribs);
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        entt::attributes meta_attribs;

        if(min_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(min_attrib.get_type(), "min");
            float min_value = invoker.get_value(min_attrib);
            meta_attribs["min"] = min_value;
        }

        if(range_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(range_attrib.get_type(), "min");
            float min_value = invoker.get_value(range_attrib);
            meta_attribs["min"] = min_value;
            
            auto max_invoker = dotnet::make_field_invoker<float>(range_attrib.get_type(), "max");
            float max_value = max_invoker.get_value(range_attrib);
            meta_attribs["max"] = max_value;
        }

        if(max_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(max_attrib.get_type(), "max");
            float max_value = invoker.get_value(max_attrib);
            meta_attribs["max"] = max_value;
        }

        if(step_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<float>(step_attrib.get_type(), "step");
            float step_value = invoker.get_value(step_attrib);
            meta_attribs["step"] = step_value;
        }

        auto custom = entt::make_custom<entt::attributes>(meta_attribs);

        {
            property_layout layout;
            push_member_row(layout, script_proxy.get_name(), tooltip);
            result |= inspect_var(ctx, var, prop_proxy, info, custom);
        }

        return result;
    }
};

template<typename T>
struct mono_inspector_enum
{
    static auto value_to_name(T value, const std::vector<std::pair<T, std::string>>& mapping) -> const std::string&
    {
        for(const auto& kvp : mapping)
        {
            if(kvp.first == value)
            {
                return kvp.second;
            }
        }

        static const std::string empty;
        return empty;
    }

    static auto name_to_value(const std::string& name, const std::vector<std::pair<T, std::string>>& mapping) -> T
    {
        for(const auto& kvp : mapping)
        {
            if(kvp.second == name)
            {
                return kvp.first;
            }
        }

        return std::numeric_limits<T>::max();
    }

    template<typename Invoker>
    static auto inspect_invoker(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const Invoker& mutable_field,
                                const std::vector<std::pair<T, std::string>>& mapping,
                                const var_info& info) -> inspect_result
    {
        auto val = mutable_field.get_value(obj);

        inspect_result result;

        auto attribs = mutable_field.get_attributes();
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        auto current_name = value_to_name(val, mapping);

        std::vector<const char*> cstrings{};
        cstrings.reserve(mapping.size());

        int current_idx = 0;
        int i = 0;
        for(const auto& pair : mapping)
        {
            cstrings.push_back(pair.second.c_str());

            if(current_name == pair.second)
            {
                current_idx = i;
            }
            i++;
        }

        property_layout layout;
        push_member_row(layout, mutable_field.get_name(), tooltip);

        if(info.read_only)
        {
            ImGui::LabelText("##enum", "%s", cstrings[current_idx]);
        }
        else
        {
            int listbox_item_size = static_cast<int>(cstrings.size());

            ImGuiComboFlags flags = 0;

            if(ImGui::BeginCombo("##enum", cstrings[current_idx], flags))
            {
                for(int n = 0; n < listbox_item_size; n++)
                {
                    const bool is_selected = (current_idx == n);

                    if(ImGui::Selectable(cstrings[n], is_selected))
                    {
                        current_idx = n;
                        result.changed = true;
                        result.edit_finished |= true;
                        val = name_to_value(cstrings[current_idx], mapping);
                    }

                    ImGui::DrawItemActivityOutline();

                    if(is_selected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }

                ImGui::EndCombo();
            }
            ImGui::DrawItemActivityOutline();
        }

        if(result.changed)
        {
            mutable_field.set_value(obj, val);
        }

        return result;
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        const auto& field_type = field.get_type();

        auto mapping = field_type.get_enum_values<T>();

        // Use the new proxy system to enable undo/redo for enum script fields
        return inspect_enum_field_with_proxy(ctx, obj, obj_proxy, field, mapping, field_info);
    }
    
    // New method that uses the proxy system for proper undo/redo support for enum fields
    static auto inspect_enum_field_with_proxy(rtti::context& ctx,
                                              dotnet::object& obj,
                                              const meta_any_proxy& obj_proxy,
                                              dotnet::field& field,
                                              const std::vector<std::pair<T, std::string>>& mapping,
                                              const var_info& info) -> inspect_result
    {
        // Create script proxy wrapper
        mono_field_proxy<T> script_proxy(field);
        
        // Create meta_any_proxy that bridges to the script system
        auto field_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        
        // Get current value for display
        auto val = script_proxy.get_value(obj);

        inspect_result result;

        auto attribs = script_proxy.get_attributes();
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        auto current_name = value_to_name(val, mapping);

        std::vector<const char*> cstrings{};
        cstrings.reserve(mapping.size());

        int current_idx = 0;
        int i = 0;
        for(const auto& pair : mapping)
        {
            cstrings.push_back(pair.second.c_str());

            if(current_name == pair.second)
            {
                current_idx = i;
            }
            i++;
        }

        property_layout layout;
        push_member_row(layout, script_proxy.get_name(), tooltip);

        if(info.read_only)
        {
            ImGui::LabelText("##enum", "%s", cstrings[current_idx]);
        }
        else
        {
            int listbox_item_size = static_cast<int>(cstrings.size());

            ImGuiComboFlags flags = 0;

            if(ImGui::BeginCombo("##enum", cstrings[current_idx], flags))
            {
                for(int n = 0; n < listbox_item_size; n++)
                {
                    const bool is_selected = (current_idx == n);

                    if(ImGui::Selectable(cstrings[n], is_selected))
                    {
                        current_idx = n;
                        result.changed = true;
                        result.edit_finished |= true;
                        val = name_to_value(cstrings[current_idx], mapping);
                        
                        // Record the change using the proxy
                        entt::meta_any new_value = entt::forward_as_meta(val);
                        entt::meta_any old_value;
                        field_proxy.impl->getter(old_value);
                        
                        auto& override_ctx = ctx.get_cached<prefab_override_context>();
                        add_property_action(ctx, override_ctx, result, field_proxy, old_value, new_value, {});
                    }

                    ImGui::DrawItemActivityOutline();

                    if(is_selected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }

                ImGui::EndCombo();
            }
            ImGui::DrawItemActivityOutline();
        }

        return result;
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& property,
                                 const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();

        const auto& field_type = property.get_type();

        auto mapping = field_type.get_enum_values<T>();

        // Use the new proxy system to enable undo/redo for enum script properties
        return inspect_enum_property_with_proxy(ctx, obj, obj_proxy, property, mapping, field_info);
    }
    
    // New method that uses the proxy system for proper undo/redo support for enum properties
    static auto inspect_enum_property_with_proxy(rtti::context& ctx,
                                                 dotnet::object& obj,
                                                 const meta_any_proxy& obj_proxy,
                                                 dotnet::property& property,
                                                 const std::vector<std::pair<T, std::string>>& mapping,
                                                 const var_info& info) -> inspect_result
    {
        // Create script proxy wrapper
        mono_property_proxy<T> script_proxy(property);
        
        // Create meta_any_proxy that bridges to the script system
        auto prop_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        
        // Get current value for display
        auto val = script_proxy.get_value(obj);

        inspect_result result;

        auto attribs = script_proxy.get_attributes();
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        auto current_name = value_to_name(val, mapping);

        std::vector<const char*> cstrings{};
        cstrings.reserve(mapping.size());

        int current_idx = 0;
        int i = 0;
        for(const auto& pair : mapping)
        {
            cstrings.push_back(pair.second.c_str());

            if(current_name == pair.second)
            {
                current_idx = i;
            }
            i++;
        }

        property_layout layout;
        push_member_row(layout, script_proxy.get_name(), tooltip);

        if(info.read_only)
        {
            ImGui::LabelText("##enum", "%s", cstrings[current_idx]);
        }
        else
        {
            int listbox_item_size = static_cast<int>(cstrings.size());

            ImGuiComboFlags flags = 0;

            if(ImGui::BeginCombo("##enum", cstrings[current_idx], flags))
            {
                for(int n = 0; n < listbox_item_size; n++)
                {
                    const bool is_selected = (current_idx == n);

                    if(ImGui::Selectable(cstrings[n], is_selected))
                    {
                        current_idx = n;
                        result.changed = true;
                        result.edit_finished |= true;
                        val = name_to_value(cstrings[current_idx], mapping);
                        
                        // Record the change using the proxy
                        entt::meta_any new_value = entt::forward_as_meta(val);
                        entt::meta_any old_value;
                        prop_proxy.impl->getter(old_value);
                        
                        auto& override_ctx = ctx.get_cached<prefab_override_context>();
                        add_property_action(ctx, override_ctx, result, prop_proxy, old_value, new_value, {});
                    }

                    ImGui::DrawItemActivityOutline();

                    if(is_selected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }

                ImGui::EndCombo();
            }
            ImGui::DrawItemActivityOutline();
        }

        return result;
    }
};

template<>
struct mono_inspector<entt::handle>
{
    static auto inspect_object(rtti::context& ctx,
                               dotnet::object& obj,
                               const meta_any_proxy& obj_proxy,
                               const var_info& info) -> inspect_result
    {
        inspect_result result;
        
        // Create a proxy that can get/set the handle value directly from/to the mono_object
        meta_any_proxy handle_proxy;
        handle_proxy.impl->parent = obj_proxy.impl;
        handle_proxy.impl->type_name = obj.get_type().get_fullname();
        handle_proxy.impl->name = obj_proxy.impl->name;
        handle_proxy.impl->getter = [obj_proxy, &ctx](entt::meta_any& result) mutable -> bool
        {
            entt::meta_any obj_var;
            if(obj_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                const auto& mono_obj = pinned_ptr->get_object();
                
                // Unbox the Entity value from the mono_object
                // Entity is a value type in C#, so we need to unbox it
                auto obj_type = mono_obj.get_type();
                if(!obj_type.is_valuetype())
                {
                    return false;
                }
                auto entity = dotnet_converter<entt::entity>::from_managed(dotnet::get_managed_ptr(mono_obj));                
                // Convert entity to handle using the scene
                auto& inspector_ctx = ctx.get_cached<inspector_context>();
                if(inspector_ctx.inspected_registry == nullptr)
                {
                    return false;
                }
                entt::handle handle(*inspector_ctx.inspected_registry, entity);
                
                result = entt::meta_any{std::in_place_type<entt::handle>, handle};
                return true;
            }
            return false;
        };
        
        handle_proxy.impl->setter = [parent_proxy = obj_proxy, &ctx](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(value.try_cast<entt::handle>())
                {
                    auto handle = value.cast<entt::handle>();
                    entt::entity entity = handle ? handle.entity() : entt::null;
                    
                    // Box the entity value back into the mono_object
                    auto mono_obj = pinned_ptr->get_object();
                    auto obj_type = mono_obj.get_type();
                    if(obj_type.is_valuetype())
                    {
                        auto mono_entity = dotnet_converter<entt::entity>::to_managed(entity);
                        mono_obj.box_value(mono_entity, obj_type);
                        obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
                        return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
                    }
                }
            }
            return false;
        };
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!handle_proxy.impl->getter(var))
        {
            return result;
        }
        
        // Use the existing inspection infrastructure
        result |= inspect_var(ctx, var, handle_proxy, info);
        
        return result;
    }

    template<typename Invoker>
    static auto inspect_invoker(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const Invoker& mutable_field,
                                const var_info& info) -> inspect_result
    {
        inspect_result result;

        auto attribs = mutable_field.get_attributes();
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        // Use the helper function to create a clean entity handle proxy
        auto handle_proxy = make_entity_handle_proxy(obj_proxy, mutable_field, ctx);

        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!handle_proxy.impl->getter(var))
        {
            return {};
        }

        {
            property_layout layout;
            push_member_row(layout, mutable_field.get_name(), tooltip);
            result |= inspect_var(ctx, var, handle_proxy, info);
        }

        return result;
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<entt::entity>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& field,
                                 const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<entt::entity>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }
};

template<typename T>
struct mono_inspector<asset_handle<T>>
{
    static auto inspect_object(rtti::context& ctx,
                               dotnet::object& obj,
                               const meta_any_proxy& obj_proxy,
                               const var_info& info) -> inspect_result
    {
        inspect_result result;
        
        // Create a proxy that can get/set the asset handle value directly from/to the mono_object
        meta_any_proxy asset_proxy;
        asset_proxy.impl->parent = obj_proxy.impl;
        asset_proxy.impl->type_name = obj.get_type().get_fullname();
        asset_proxy.impl->name = obj_proxy.impl->name;
        asset_proxy.impl->getter = [obj_proxy, &ctx](entt::meta_any& result) mutable -> bool
        {
            entt::meta_any obj_var;
            if(obj_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                // The mono_object itself is the asset reference.
                const auto& mono_obj = pinned_ptr->get_object();
                auto asset = get_script_asset<T>(ctx.get_cached<asset_manager>(), mono_obj);
                result = entt::meta_any{std::in_place_type<asset_handle<T>>, asset};
                return true;
            }
            return false;
        };
        
        asset_proxy.impl->setter = [parent_proxy = obj_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(value.try_cast<asset_handle<T>>())
                {
                    auto asset = value.cast<asset_handle<T>>();
                    auto mono_obj = pinned_ptr->get_object();
                    const auto& obj_type = mono_obj.get_type();

                    // Set the UID property on the asset handle object
                    if(!mono_obj.valid() && obj_type.valid())
                    {  
                        auto new_obj = obj_type.new_instance();
                        mono_obj = new_obj;
                    }
                    
                    if(mono_obj.valid())
                    {
                        auto prop = obj_type.get_property("uid");
                        if(prop.is_valid())
                        {
                            auto uid_prop = dotnet::make_property_invoker<hpp::uuid>(prop);
                            uid_prop.set_value(mono_obj, asset ? asset.uid() : hpp::uuid{});
                            obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
                            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
                        }
                    }
                }
            }
            return false;
        };
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!asset_proxy.impl->getter(var))
        {
            return result;
        }
        
        // Use the existing inspection infrastructure
        result |= inspect_var(ctx, var, asset_proxy, info);
        
        return result;
    }

    template<typename Invoker>
    static auto inspect_invoker(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const Invoker& mutable_field,
                                const var_info& info) -> inspect_result
    {
        inspect_result result;

        auto attribs = mutable_field.get_attributes();
        auto tooltip_attrib = find_attribute("TooltipAttribute", attribs);

        std::string tooltip;
        if(tooltip_attrib.valid())
        {
            auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
            tooltip = invoker.get_value(tooltip_attrib);
        }

        // Use the helper function to create a clean asset handle proxy
        auto asset_proxy = make_asset_handle_proxy<T>(obj_proxy, mutable_field, ctx);

        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!asset_proxy.impl->getter(var))
        {
            return {};
        }

        {
            property_layout layout;
            push_member_row(layout, mutable_field.get_name(), tooltip);
            result |= inspect_var(ctx, var, asset_proxy, info);
        }

        return result;
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<dotnet::object>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& field,
                                 const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<dotnet::object>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }
};

/// The text of the member's Tooltip attribute, empty when it has none.
template<typename Invoker>
auto get_member_tooltip(const Invoker& member) -> std::string
{
    auto tooltip_attrib = find_attribute("TooltipAttribute", member.get_attributes());
    if(!tooltip_attrib.valid())
    {
        return {};
    }
    auto invoker = dotnet::make_field_invoker<std::string>(tooltip_attrib.get_type(), "tooltip");
    return invoker.get_value(tooltip_attrib);
}

/// The attributes a script member hands to the inspector of its value: its name and tooltip.
template<typename Invoker>
auto make_member_attributes(const Invoker& member) -> entt::attributes
{
    entt::attributes attributes;
    attributes["name"] = member.get_name();
    attributes["pretty_name"] = member.get_name();
    auto tooltip = get_member_tooltip(member);
    if(!tooltip.empty())
    {
        attributes["tooltip"] = tooltip;
    }
    return attributes;
}

/**
 * @brief Inspector for collections (arrays and List<T>) with add/remove support
 */
struct mono_inspector_collection
{
    template<typename Invoker>
    static auto inspect_collection(rtti::context& ctx,
                                   dotnet::object& obj,
                                   const meta_any_proxy& obj_proxy,
                                   const Invoker& mutable_field,
                                   const dotnet::type& collection_type,
                                   const var_info& info) -> inspect_result
    {
        inspect_result result;
        
        auto val = mutable_field.get_value(obj);
        if (!val.valid())
        {
            return result;
        }
        
        bool is_array = collection_type.is_array();
        bool is_list = collection_type.is_list();
        
        if (!is_array && !is_list)
        {
            return result;
        }
        
        
        meta_any_proxy collection_proxy;
        collection_proxy.impl->parent = obj_proxy.impl;
        collection_proxy.impl->type_name = collection_type.get_fullname();
        collection_proxy.impl->name = [&]()
        {
            const auto& parent_name = obj_proxy.impl->name;
            auto field_name = mutable_field.get_name();
            if(parent_name.empty())
            {
                return field_name;
            }
            return fmt::format("{}/{}", parent_name, field_name);
        }();
        collection_proxy.impl->getter = [obj_proxy, mutable_field, is_array, is_list](entt::meta_any& result) mutable
        {
            entt::meta_any obj_var;
            if(obj_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                const auto& mono_obj = pinned_ptr->get_object();
                auto collection_obj = mutable_field.get_value(mono_obj);


                if(is_array)
                {
                    auto array = dotnet::array<dotnet::object>(collection_obj);
                    auto array_vec = array.to_vector();
                    auto pinned_vec = dotnet::pin_vector_elements(array_vec);
                    result = pinned_vec;
                    return true;
                }
                if(is_list)
                {
                    auto list = dotnet::list<dotnet::object>(collection_obj);
                    auto list_vec = list.to_vector();
                    auto pinned_vec = dotnet::pin_vector_elements(list_vec);
                    result = pinned_vec;
                    return true;
                }

            }
            return false;
        };
        collection_proxy.impl->setter = [parent_proxy = obj_proxy, mutable_field, is_array, is_list](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(auto pinned_vec = value.try_cast<std::vector<dotnet::object_pinned_ptr>>())
                {
                    // Convert pinned pointers to mono_objects for setting
                    std::vector<dotnet::object> vec;
                    vec.reserve(pinned_vec->size());
                    for(const auto& pinned_elem : *pinned_vec)
                    {
                        if(pinned_elem)
                        {
                            vec.emplace_back(pinned_elem->get_object());
                        }
                        else
                        {
                            vec.emplace_back(dotnet::object());
                        }
                    }
                    
                    auto mono_obj = pinned_ptr->get_object();
                    
                    if(is_array)
                    {
                        auto element_type = mutable_field.get_type().get_element_type();

                        auto collection_obj = mutable_field.get_value(mono_obj);
                        
                        auto collection = dotnet::array<dotnet::object>(collection_obj);

                        if(!collection_obj.valid())
                        {
                            collection = dotnet::array<dotnet::object>(vec, element_type);
                        }
                        else
                        {
                            collection.set(vec, element_type, true);
                        }

                        mutable_field.set_value(mono_obj, collection);
                    }
                    if(is_list)
                    {
                        auto element_type = mutable_field.get_type().get_element_type();

                        auto collection_obj = mutable_field.get_value(mono_obj);
                        auto collection = dotnet::list<dotnet::object>(collection_obj);
                        
                        if(!collection_obj.valid())
                        {
                            collection = dotnet::list<dotnet::object>(vec, element_type);
                        }
                        else
                        {
                            collection.set(vec, element_type, true);
                        }

                        mutable_field.set_value(mono_obj, collection);
                    }
                    return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
                }
            }
            return false;
        };


        auto meta_attribs = make_member_attributes(mutable_field);
        meta_attribs["is_fixed_size_array"] = is_array;
        auto custom = entt::make_custom<entt::attributes>(meta_attribs);
        {
            ImGui::PushID(mutable_field.get_name().c_str());
            
            if (is_array)
            {
                dotnet::array<dotnet::object> array(val);
                push_mono_type(array.get_element_type());
                auto array_vec = array.to_vector();
                auto pinned_vec = dotnet::pin_vector_elements(array_vec);
                entt::meta_any vec_var = entt::forward_as_meta(pinned_vec);
                result |= unravel::inspect_var(ctx, vec_var, collection_proxy, info, custom);
                pop_mono_type();
            }
            else if (is_list)
            {
                dotnet::list<dotnet::object> list(val);
                push_mono_type(list.get_element_type());
                auto list_vec = list.to_vector();
                auto pinned_vec = dotnet::pin_vector_elements(list_vec);
                entt::meta_any vec_var = entt::forward_as_meta(pinned_vec);
                result |= unravel::inspect_var(ctx, vec_var, collection_proxy, info, custom);
                pop_mono_type();
            }

            ImGui::PopID();
        }


        return result;
    }
    
    static auto inspect_field(rtti::context& ctx,
                             dotnet::object& obj,
                             const meta_any_proxy& obj_proxy,
                             dotnet::field& field,
                             const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
        auto field_type = field.get_type();
        
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();
        
        return inspect_collection(ctx, obj, obj_proxy, invoker, field_type, field_info);
    }
    
    static auto inspect_property(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                dotnet::property& property,
                                const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<dotnet::object>(property);
        auto prop_type = property.get_type();
        
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();
        
        return inspect_collection(ctx, obj, obj_proxy, invoker, prop_type, field_info);
    }
};

/// Calls the visitor with a value of the C++ type that matches the underlying type of the enum.
template<typename Visitor>
auto visit_enum_underlying_type(const dotnet::type& enum_type, Visitor&& visitor)
{
    const auto underlying_name = enum_type.get_enum_base_type().get_name();
    if(underlying_name == "SByte")
    {
        return visitor(std::int8_t{});
    }
    if(underlying_name == "Byte")
    {
        return visitor(std::uint8_t{});
    }
    if(underlying_name == "Int16")
    {
        return visitor(std::int16_t{});
    }
    if(underlying_name == "UInt16")
    {
        return visitor(std::uint16_t{});
    }
    if(underlying_name == "UInt32")
    {
        return visitor(std::uint32_t{});
    }
    if(underlying_name == "Int64")
    {
        return visitor(std::int64_t{});
    }
    if(underlying_name == "UInt64")
    {
        return visitor(std::uint64_t{});
    }
    return visitor(std::int32_t{});
}

/// Turns the keys of a C# dictionary into the keys of its editor copy, and back.
template<typename Key>
struct mono_dictionary_key
{
    static auto to_native(const dotnet::object& key) -> Key
    {
        return dotnet::unbox_value<Key>(key);
    }

    static auto to_managed(const Key& key, const dotnet::type& key_type) -> dotnet::object
    {
        return dotnet::box_value(key, key_type);
    }
};

template<>
struct mono_dictionary_key<std::string>
{
    static auto to_native(const dotnet::object& key) -> std::string
    {
        return dotnet_converter<std::string>::from_managed(dotnet::get_managed_ptr(key));
    }

    static auto to_managed(const std::string& key, const dotnet::type& key_type) -> dotnet::object
    {
        return dotnet::object(dotnet_converter<std::string>::to_managed(key));
    }
};

template<>
struct mono_dictionary_key<mono_enum_key>
{
    static auto to_native(const dotnet::object& key) -> mono_enum_key
    {
        const auto read_value = [&](auto underlying)
        {
            using underlying_type = decltype(underlying);
            return static_cast<std::int64_t>(dotnet::unbox_value<underlying_type>(key));
        };
        return {visit_enum_underlying_type(key.get_type(), read_value), key.get_type()};
    }

    static auto to_managed(const mono_enum_key& key, const dotnet::type& key_type) -> dotnet::object
    {
        const auto box_value = [&](auto underlying)
        {
            using underlying_type = decltype(underlying);
            return dotnet::box_value(static_cast<underlying_type>(key.value), key_type);
        };
        return visit_enum_underlying_type(key_type, box_value);
    }
};

/// The keys a new entry of a dictionary with enum keys may take: the values the enum names.
auto make_enum_key_candidates(const dotnet::type& enum_type) -> std::vector<entt::meta_any>
{
    std::vector<entt::meta_any> candidates;
    for(const auto& [value, name] : enum_type.get_enum_values<std::int64_t>())
    {
        candidates.emplace_back(mono_enum_key{value, enum_type});
    }
    return candidates;
}

/// The value of an entry just added. A type without a parameterless constructor cannot make one,
/// so its entry starts out null.
auto make_new_dictionary_value(const dotnet::type& value_type) -> dotnet::object
{
    try
    {
        return value_type.new_instance();
    }
    catch(const dotnet::exception&)
    {
        return {};
    }
}

/**
 * @brief Inspector for C# dictionaries. The map inspector shows an editor copy of the dictionary,
 * a std::map with the keys as C++ values and the values as objects; an edit writes the copy back.
 */
template<typename Key>
struct mono_inspector_dictionary
{
    using editor_map = std::map<Key, dotnet::object_pinned_ptr>;

    static auto to_editor_map(const dotnet::dictionary& dictionary) -> editor_map
    {
        editor_map map;
        for(const auto& entry : dictionary.to_vector())
        {
            map.emplace(mono_dictionary_key<Key>::to_native(entry.first), dotnet::make_object_pinned(entry.second));
        }
        return map;
    }

    /// Writes the editor copy into the dictionary the member holds, or into a new one when it
    /// holds none.
    template<typename Invoker>
    static void write_editor_map(const editor_map& map, dotnet::object& obj, const Invoker& member)
    {
        auto dictionary_obj = member.get_value(obj);
        const bool is_new = !dictionary_obj.valid();
        auto dictionary = is_new ? dotnet::dictionary::create(member.get_type()) : dotnet::dictionary(dictionary_obj);
        const auto key_type = dictionary.get_key_type();
        const auto value_type = dictionary.get_value_type();
        std::vector<dotnet::dictionary::entry> entries;
        entries.reserve(map.size());
        for(const auto& [key, value] : map)
        {
            // An entry the map inspector just added has no value object yet.
            auto value_obj = value ? value->get_object() : make_new_dictionary_value(value_type);
            entries.emplace_back(mono_dictionary_key<Key>::to_managed(key, key_type), std::move(value_obj));
        }
        dictionary.assign(entries);
        if(is_new)
        {
            member.set_value(obj, dictionary);
        }
    }

    template<typename Invoker>
    static auto make_dictionary_proxy(const meta_any_proxy& obj_proxy, const Invoker& member) -> meta_any_proxy
    {
        meta_any_proxy dictionary_proxy;
        dictionary_proxy.impl->parent = obj_proxy.impl;
        dictionary_proxy.impl->type_name = member.get_type().get_fullname();
        const auto& parent_name = obj_proxy.impl->name;
        dictionary_proxy.impl->name =
            parent_name.empty() ? member.get_name() : fmt::format("{}/{}", parent_name, member.get_name());
        dictionary_proxy.impl->getter = [obj_proxy, member](entt::meta_any& result) mutable
        {
            entt::meta_any obj_var;
            if(!obj_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            auto dictionary_obj = member.get_value(pinned_ptr->get_object());
            if(!dictionary_obj.valid())
            {
                return false;
            }
            result = to_editor_map(dotnet::dictionary(dictionary_obj));
            return true;
        };
        dictionary_proxy.impl->setter =
            [parent_proxy = obj_proxy, member](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            const auto* map = value.try_cast<editor_map>();
            entt::meta_any obj_var;
            if(map == nullptr || !parent_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            auto mono_obj = pinned_ptr->get_object();
            write_editor_map(*map, mono_obj, member);
            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
        };
        return dictionary_proxy;
    }

    template<typename Invoker>
    static auto inspect(rtti::context& ctx,
                        dotnet::object& obj,
                        const meta_any_proxy& obj_proxy,
                        const Invoker& member,
                        const var_info& info) -> inspect_result
    {
        auto dictionary_obj = member.get_value(obj);
        if(!dictionary_obj.valid())
        {
            return {};
        }
        dotnet::dictionary dictionary(dictionary_obj);
        auto attributes = make_member_attributes(member);
        if constexpr(std::is_same_v<Key, mono_enum_key>)
        {
            attributes[ASSOCIATIVE_KEY_CANDIDATES_ATTRIBUTE] = make_enum_key_candidates(dictionary.get_key_type());
        }
        auto custom = entt::make_custom<entt::attributes>(attributes);
        auto map = to_editor_map(dictionary);
        entt::meta_any map_var = entt::forward_as_meta(map);

        inspect_result result{};
        ImGui::PushID(member.get_name().c_str());
        // A null value takes its type from here.
        push_mono_type(dictionary.get_value_type());
        result |= unravel::inspect_var(ctx, map_var, make_dictionary_proxy(obj_proxy, member), info, custom);
        pop_mono_type();
        ImGui::PopID();
        return result;
    }
};

/**
 * @brief Inspector for C# dictionaries of any key type: picks the editor copy that fits the key
 * type. A dictionary whose keys have no C++ counterpart only shows how many entries it has.
 */
struct mono_inspector_dictionary_member
{
    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();
        return inspect(ctx, obj, obj_proxy, dotnet::make_field_invoker<dotnet::object>(field), field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& property,
                                 const var_info& info) -> inspect_result
    {
        var_info property_info;
        property_info.is_property = true;
        property_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();
        return inspect(ctx, obj, obj_proxy, dotnet::make_property_invoker<dotnet::object>(property), property_info);
    }

private:
    template<typename Invoker>
    static auto inspect(rtti::context& ctx,
                        dotnet::object& obj,
                        const meta_any_proxy& obj_proxy,
                        const Invoker& member,
                        const var_info& info) -> inspect_result
    {
        using inspect_function =
            inspect_result (*)(rtti::context&, dotnet::object&, const meta_any_proxy&, const Invoker&, const var_info&);

        // clang-format off
        static const std::map<std::string, inspect_function> reg = {
            {"SByte",   &mono_inspector_dictionary<std::int8_t>::template inspect<Invoker>},
            {"Byte",    &mono_inspector_dictionary<std::uint8_t>::template inspect<Invoker>},
            {"Int16",   &mono_inspector_dictionary<std::int16_t>::template inspect<Invoker>},
            {"UInt16",  &mono_inspector_dictionary<std::uint16_t>::template inspect<Invoker>},
            {"Int32",   &mono_inspector_dictionary<std::int32_t>::template inspect<Invoker>},
            {"UInt32",  &mono_inspector_dictionary<std::uint32_t>::template inspect<Invoker>},
            {"Int64",   &mono_inspector_dictionary<std::int64_t>::template inspect<Invoker>},
            {"UInt64",  &mono_inspector_dictionary<std::uint64_t>::template inspect<Invoker>},
            {"Boolean", &mono_inspector_dictionary<bool>::template inspect<Invoker>},
            {"Single",  &mono_inspector_dictionary<float>::template inspect<Invoker>},
            {"Double",  &mono_inspector_dictionary<double>::template inspect<Invoker>},
            {"String",  &mono_inspector_dictionary<std::string>::template inspect<Invoker>},
        };
        // clang-format on

        const auto arguments = member.get_type().get_generic_arguments();
        const dotnet::type key_type = arguments.empty() ? dotnet::type{} : arguments.front();
        if(key_type.is_enum())
        {
            return mono_inspector_dictionary<mono_enum_key>::inspect(ctx, obj, obj_proxy, member, info);
        }
        auto it = reg.find(key_type.get_name());
        if(it != reg.end())
        {
            return it->second(ctx, obj, obj_proxy, member, info);
        }
        return inspect_unsupported(obj, member, key_type);
    }

    template<typename Invoker>
    static auto inspect_unsupported(dotnet::object& obj, const Invoker& member, const dotnet::type& key_type)
        -> inspect_result
    {
        auto dictionary_obj = member.get_value(obj);
        if(!dictionary_obj.valid())
        {
            return {};
        }
        property_layout layout;
        push_member_row(layout, member.get_name(), get_member_tooltip(member));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%zu entries - %s keys are not supported",
                            dotnet::dictionary(dictionary_obj).size(),
                            key_type.get_name().c_str());
        return {};
    }
};

auto inspector_mono_object::inspect(rtti::context& ctx,
                                    entt::meta_any& var,
                                    const meta_any_proxy& var_proxy,
                                    const var_info& info,
                                    const entt::meta_custom& custom) -> inspect_result
{


    meta_any_proxy obj_proxy;
    obj_proxy.impl->parent = var_proxy.impl;
    obj_proxy.impl->type_name = entt::get_pretty_name(var.type());
    obj_proxy.impl->name = var_proxy.impl->name;
    obj_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result) -> bool
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
            return true;
        }
        return false;
    };
    obj_proxy.impl->setter = [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(proxy.impl->getter(var) && var)
        {
            var.assign(value);
            return parent_proxy.impl->setter(parent_proxy, var, execution_count);
        }
        return false;
    };

 
    auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
    if(!pinned_ptr)
    {
        return {};
    }
    const drawn_mono_object_scope drawn_object(pinned_ptr.get());
    const auto& data = pinned_ptr->get_object();

    inspect_result result{};
    auto type = data.get_type();

    if(!type.valid())
    {
        type = get_current_mono_type();
    }

    if(!data.valid() && !type.valid())
    {
        // Fallback to unknown type display
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = true;
        std::string unknown_text;
        unknown_text = "null(object)";
        entt::meta_any unknown_var = entt::forward_as_meta(unknown_text);
        auto unknown_var_proxy = make_proxy(unknown_var);
        {
            property_layout layout(unknown_var_proxy.impl->name);
            result |= inspect_var(ctx, unknown_var, unknown_var_proxy, field_info);
        }
        return result;
    
    }

    using mono_object_inspector = std::function<inspect_result(rtti::context& ctx,
                                                                    dotnet::object& obj,
                                                                    const meta_any_proxy& obj_proxy,
                                                                    const var_info& info)>;
    
    auto get_object_inspector = [](const std::string& type_name) -> const mono_object_inspector&
    {
        // clang-format off
        static std::map<std::string, mono_object_inspector> reg = {
            {"SByte",   &mono_inspector<int8_t>::inspect_object},
            {"Byte",    &mono_inspector<uint8_t>::inspect_object},
            {"Int16",   &mono_inspector<int16_t>::inspect_object},
            {"UInt16",  &mono_inspector<uint16_t>::inspect_object},
            {"Int32",   &mono_inspector<int32_t>::inspect_object},
            {"UInt32",  &mono_inspector<uint32_t>::inspect_object},
            {"Int64",   &mono_inspector<int64_t>::inspect_object},
            {"UInt64",  &mono_inspector<uint64_t>::inspect_object},
            {"Boolean", &mono_inspector<bool>::inspect_object},
            {"Single",  &mono_inspector<float>::inspect_object},
            {"Double",  &mono_inspector<double>::inspect_object},
            {"Char",    &mono_inspector<char16_t>::inspect_object},
            {"String",  &mono_inspector<std::string>::inspect_object},
            {"Entity",  &mono_inspector<entt::handle>::inspect_object},
            {"Vector2", &mono_inspector<math::vec2>::inspect_object},
            {"Vector3", &mono_inspector<math::vec3>::inspect_object},
            {"Vector4", &mono_inspector<math::vec4>::inspect_object},
            {"Quaternion", &mono_inspector<math::quat>::inspect_object},
            {"Color", &mono_inspector<math::color>::inspect_object},
            {"LayerMask", &mono_inspector<layer_mask>::inspect_object},
            {"Texture",         &mono_inspector<asset_handle<gfx::texture>>::inspect_object},
            {"Material",        &mono_inspector<asset_handle<material>>::inspect_object},
            {"Mesh",            &mono_inspector<asset_handle<mesh>>::inspect_object},
            {"AnimationClip",   &mono_inspector<asset_handle<animation_clip>>::inspect_object},
            {"AnimationController", &mono_inspector<asset_handle<animation_controller>>::inspect_object},
            {"Prefab",          &mono_inspector<asset_handle<prefab>>::inspect_object},
            {"Scene",           &mono_inspector<asset_handle<scene_prefab>>::inspect_object},
            {"PhysicsMaterial", &mono_inspector<asset_handle<physics_material>>::inspect_object},
            {"AudioClip",       &mono_inspector<asset_handle<audio_clip>>::inspect_object},
            {"Font",            &mono_inspector<asset_handle<font>>::inspect_object},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_object_inspector empty;
        return empty;
    };



    using mono_field_inspector = std::function<inspect_result(rtti::context&,
                                                              dotnet::object&,
                                                              const meta_any_proxy& obj_proxy,
                                                              dotnet::field&,
                                                              const var_info&)>;

    auto get_field_inspector = [](const std::string& type_name) -> const mono_field_inspector&
    {
        // clang-format off
        static std::map<std::string, mono_field_inspector> reg = {
            {"SByte",   &mono_inspector<int8_t>::inspect_field},
            {"Byte",    &mono_inspector<uint8_t>::inspect_field},
            {"Int16",   &mono_inspector<int16_t>::inspect_field},
            {"UInt16",  &mono_inspector<uint16_t>::inspect_field},
            {"Int32",   &mono_inspector<int32_t>::inspect_field},
            {"UInt32",  &mono_inspector<uint32_t>::inspect_field},
            {"Int64",   &mono_inspector<int64_t>::inspect_field},
            {"UInt64",  &mono_inspector<uint64_t>::inspect_field},
            {"Boolean", &mono_inspector<bool>::inspect_field},
            {"Single",  &mono_inspector<float>::inspect_field},
            {"Double",  &mono_inspector<double>::inspect_field},
            {"Char",    &mono_inspector<char16_t>::inspect_field},
            {"String",  &mono_inspector<std::string>::inspect_field},
            {"Entity",  &mono_inspector<entt::handle>::inspect_field},
            {"Vector2", &mono_inspector<math::vec2>::inspect_field},
            {"Vector3", &mono_inspector<math::vec3>::inspect_field},
            {"Vector4", &mono_inspector<math::vec4>::inspect_field},
            {"Quaternion", &mono_inspector<math::quat>::inspect_field},
            {"Color", &mono_inspector<math::color>::inspect_field},
            {"LayerMask", &mono_inspector<layer_mask>::inspect_field},
            {"Texture",         &mono_inspector<asset_handle<gfx::texture>>::inspect_field},
            {"Material",        &mono_inspector<asset_handle<material>>::inspect_field},
            {"Mesh",            &mono_inspector<asset_handle<mesh>>::inspect_field},
            {"AnimationClip",   &mono_inspector<asset_handle<animation_clip>>::inspect_field},
            {"AnimationController", &mono_inspector<asset_handle<animation_controller>>::inspect_field},
            {"Prefab",          &mono_inspector<asset_handle<prefab>>::inspect_field},
            {"Scene",           &mono_inspector<asset_handle<scene_prefab>>::inspect_field},
            {"PhysicsMaterial", &mono_inspector<asset_handle<physics_material>>::inspect_field},
            {"AudioClip",       &mono_inspector<asset_handle<audio_clip>>::inspect_field},
            {"Font",            &mono_inspector<asset_handle<font>>::inspect_field},

        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_field_inspector empty;
        return empty;
    };

    auto get_enum_field_inspector = [](const std::string& type_name) -> const mono_field_inspector&
    {
        // clang-format off
        static std::map<std::string, mono_field_inspector> reg = {
          {"SByte",   &mono_inspector_enum<int8_t>::inspect_field},
          {"Byte",    &mono_inspector_enum<uint8_t>::inspect_field},
          {"Int16",   &mono_inspector_enum<int16_t>::inspect_field},
          {"UInt16",  &mono_inspector_enum<uint16_t>::inspect_field},
          {"Int32",   &mono_inspector_enum<int32_t>::inspect_field},
          {"UInt32",  &mono_inspector_enum<uint32_t>::inspect_field},
          {"Int64",   &mono_inspector_enum<int64_t>::inspect_field},
          {"UInt64",  &mono_inspector_enum<uint64_t>::inspect_field},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_field_inspector empty;
        return empty;
    };


    auto& script_sys = ctx.get_cached<script_system>();
    bool should_inspect = (type.is_serializable() || type.is_derived_from(script_sys.get_scriptable_component_base_type()));

    auto object_inspector = get_object_inspector(type.get_name());
    if(object_inspector)
    {
        // object_inspector expects dotnet::object&, so we need to use mutate_pinned
        // However, since inspect_object typically only reads, we can use get_object()
        // But to be safe and allow mutations, we'll create a temporary mutable reference
        auto mono_obj = pinned_ptr->get_object();
        result |= object_inspector(ctx, mono_obj, obj_proxy, info);
    }
    else if(should_inspect)
    {
        if(!data.valid())
        {
            // if(ImGui::Button("New"))
            // {
            //     auto new_data = type.new_instance();
            //     pinned_ptr->lock(new_data);
            //     result.changed = true;
            //     result.edit_finished = result.changed;
            //     return result;
            // }
            
            // ImGui::SameLine();
            // Object is null, show as read-only field
            var_info field_info;
            field_info.is_property = true;
            field_info.read_only = true;

            std::string null_text = "null (" + type.get_name() + ")";
            entt::meta_any null_var = entt::forward_as_meta(null_text);
            auto null_var_proxy = make_proxy(null_var);
            
            {
                result |= inspect_var(ctx, null_var, null_var_proxy, field_info);
            }

            return result;
        }

        // if(ImGui::Button("Null"))
        // {
        //     pinned_ptr->unlock();
        //     pinned_ptr->lock(dotnet::object());

        //     result.changed = true;
        //     result.edit_finished = result.changed;
        //     return result;
        // }

        // ImGui::SameLine();

        bool include_base = true;
        auto fields = type.get_fields(      include_base);
        int i = 0;
        for(auto& field : fields)
        {
            bool inspect_predicate = field.get_visibility() == dotnet::visibility::vis_public;

            ImGui::PushReadonly(!inspect_predicate);

            if(is_debug_view())
            {
                inspect_predicate = !field.is_backing_field();
            }

            if(field.is_static() || field.has_attribute("HideAttribute"))
            {
                inspect_predicate = false;
            }


            if(inspect_predicate)
            {
                std::string header = get_header(field);
                if(!header.empty())
                {
                    draw_property_header(header, i != 0);
                }
                

                const auto& field_type = field.get_type();

                auto field_inspector = get_field_inspector(field_type.get_name());

                auto& override_ctx = ctx.get_cached<prefab_override_context>();
                override_ctx.push_segment(field.get_name(), field.get_name());

                if(field_inspector)
                {
                    auto mono_obj = pinned_ptr->get_object();
                    result |= field_inspector(ctx, mono_obj, obj_proxy, field, info);
                }
                else if(field_type.is_enum())
                {
                    auto enum_type = field_type.get_enum_base_type();
                    auto enum_inspector = get_enum_field_inspector(enum_type.get_name());
                    if(enum_inspector)
                    {
                        auto mono_obj = pinned_ptr->get_object();
                        result |= enum_inspector(ctx, mono_obj, obj_proxy, field, info);
                    }
                }
                else if(field_type.is_array() || field_type.is_list())
                {
                    //Handle arrays and List<T> with add/remove support
                    auto mono_obj = pinned_ptr->get_object();
                    result |= mono_inspector_collection::inspect_field(ctx, mono_obj, obj_proxy, field, info);
                }
                else if(field_type.is_dictionary())
                {
                    auto mono_obj = pinned_ptr->get_object();
                    result |= mono_inspector_dictionary_member::inspect_field(ctx, mono_obj, obj_proxy, field, info);
                }
                else if(field_type.is_serializable())
                {
                    // Recursively inspect serializable nested objects
                    auto mono_obj = pinned_ptr->get_object();
                    auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                    auto nested_obj = invoker.get_value(mono_obj);
                    
                    if(nested_obj.valid())
                    {
                        auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                        auto nested_proxy = make_nested_object_proxy(obj_proxy, invoker);
                        const nested_object_layout layout{.name = field.get_name(),
                                                          .is_foldable = field.has_attribute("FoldableAttribute"),
                                                          .has_header = !header.empty(),
                                                          .has_rows_above = i != 0};
                        result |= inspect_serializable_object(ctx, nested_pinned, nested_proxy, layout, info);
                    }
                    else
                    {
                        // Object is null, show as read-only field
                        var_info field_info;
                        field_info.is_property = true;
                        field_info.read_only = true;

                        std::string null_text = "null (" + field_type.get_name() + ")";
                        entt::meta_any null_var = entt::forward_as_meta(null_text);
                        auto null_var_proxy = make_proxy(null_var);
                        
                        {
                            property_layout layout;
                            push_member_row(layout, field.get_name());
                            result |= inspect_var(ctx, null_var, null_var_proxy, field_info);
                        }
                    }
                }
                // else
                // {
                //     // Fallback to unknown type display
                //     var_info field_info;
                //     field_info.is_property = true;
                //     field_info.read_only = true;

                //     std::string unknown_text;

                //     try
                //     {
                //         auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                //         auto nested_obj = invoker.get_value(data);
                //         if(nested_obj.valid())
                //         {
                //             unknown_text = fmt::format("Unknown ({})", nested_obj.get_type().get_name());
                //         }
                //         else
                //         {
                //             unknown_text = "null (" + field_type.get_name() + ")";
                //         }
                //     }
                //     catch(const std::exception& e)
                //     {
                //         unknown_text = fmt::format("Unknown ({})", e.what());
                //     }

                    
                //     entt::meta_any unknown_var = entt::forward_as_meta(unknown_text);
                //     auto unknown_var_proxy = make_proxy(unknown_var);
                    
                //     {
                //         property_layout layout(field.get_name());
                //         result |= inspect_var(ctx, unknown_var, unknown_var_proxy, field_info);
                //     }
                // }

                override_ctx.pop_segment();
            }
            ImGui::PopReadonly();

            i++;
        }

        using mono_property_inspector = std::function<inspect_result(rtti::context&,
                                                                    dotnet::object&,
                                                                    const meta_any_proxy& obj_proxy,
                                                                    dotnet::property&,
                                                                    const var_info&)>;

        auto get_property_inspector = [](const std::string& type_name) -> const mono_property_inspector&
        {
            // clang-format off
            static std::map<std::string, mono_property_inspector> reg = {
                {"SByte",   &mono_inspector<int8_t>::inspect_property},
                {"Byte",    &mono_inspector<uint8_t>::inspect_property},
                {"Int16",   &mono_inspector<int16_t>::inspect_property},
                {"UInt16",  &mono_inspector<uint16_t>::inspect_property},
                {"Int32",   &mono_inspector<int32_t>::inspect_property},
                {"UInt32",  &mono_inspector<uint32_t>::inspect_property},
                {"Int64",   &mono_inspector<int64_t>::inspect_property},
                {"UInt64",  &mono_inspector<uint64_t>::inspect_property},
                {"Boolean", &mono_inspector<bool>::inspect_property},
                {"Single",  &mono_inspector<float>::inspect_property},
                {"Double",  &mono_inspector<double>::inspect_property},
                {"Char",    &mono_inspector<char16_t>::inspect_property},
                {"String",  &mono_inspector<std::string>::inspect_property},
                {"Entity",  &mono_inspector<entt::handle>::inspect_property},
                {"Vector2",  &mono_inspector<math::vec2>::inspect_property},
                {"Vector3",  &mono_inspector<math::vec3>::inspect_property},
                {"Vector4",  &mono_inspector<math::vec4>::inspect_property},
                {"Quaternion",  &mono_inspector<math::quat>::inspect_property},
                {"Color",  &mono_inspector<math::color>::inspect_property},
                {"LayerMask",  &mono_inspector<layer_mask>::inspect_property},
                {"Texture",         &mono_inspector<asset_handle<gfx::texture>>::inspect_property},
                {"Material",        &mono_inspector<asset_handle<material>>::inspect_property},
                {"Mesh",            &mono_inspector<asset_handle<mesh>>::inspect_property},
                {"AnimationClip",   &mono_inspector<asset_handle<animation_clip>>::inspect_property},
                {"AnimationController", &mono_inspector<asset_handle<animation_controller>>::inspect_property},
                {"Prefab",          &mono_inspector<asset_handle<prefab>>::inspect_property},
                {"Scene",           &mono_inspector<asset_handle<scene_prefab>>::inspect_property},
                {"PhysicsMaterial", &mono_inspector<asset_handle<physics_material>>::inspect_property},
                {"AudioClip",       &mono_inspector<asset_handle<audio_clip>>::inspect_property},
                {"Font",            &mono_inspector<asset_handle<font>>::inspect_property}

            };
            // clang-format on

            auto it = reg.find(type_name);
            if(it != reg.end())
            {
                return it->second;
            }
            static const mono_property_inspector empty;
            return empty;
        };

        auto get_enum_property_inspector = [](const std::string& type_name) -> const mono_property_inspector&
        {
            // clang-format off
            static std::map<std::string, mono_property_inspector> reg = {
            {"SByte",   &mono_inspector_enum<int8_t>::inspect_property},
            {"Byte",    &mono_inspector_enum<uint8_t>::inspect_property},
            {"Int16",   &mono_inspector_enum<int16_t>::inspect_property},
            {"UInt16",  &mono_inspector_enum<uint16_t>::inspect_property},
            {"Int32",   &mono_inspector_enum<int32_t>::inspect_property},
            {"UInt32",  &mono_inspector_enum<uint32_t>::inspect_property},
            {"Int64",   &mono_inspector_enum<int64_t>::inspect_property},
            {"UInt64",  &mono_inspector_enum<uint64_t>::inspect_property},
            };
            // clang-format on

            auto it = reg.find(type_name);
            if(it != reg.end())
            {
                return it->second;
            }
            static const mono_property_inspector empty;
            return empty;
        };

        auto properties = type.get_properties(include_base);
        for(auto& prop : properties)
        {
            bool inspect_predicate = prop.get_visibility() == dotnet::visibility::vis_public;
            ImGui::PushReadonly(!inspect_predicate);

            if(is_debug_view())
            {
                inspect_predicate = true;
            }

            if(prop.is_static() || prop.has_attribute("HideAttribute"))
            {
                inspect_predicate = false;
            }

            if(inspect_predicate)
            {
                std::string header = get_header(prop);
                if(!header.empty())
                {
                    draw_property_header(header, i != 0);
                }
                const auto& prop_type = prop.get_type();

                auto property_inspector = get_property_inspector(prop_type.get_name());

                auto& override_ctx = ctx.get_cached<prefab_override_context>();
                override_ctx.push_segment(prop.get_name(), prop.get_name());

                if(property_inspector)
                {
                    auto mono_obj = pinned_ptr->get_object();
                    result |= inspect_property_guarded(ctx,
                                                       prop.get_name(),
                                                       [&]()
                                                       {
                                                           return property_inspector(ctx, mono_obj, obj_proxy, prop, info);
                                                       });
                }
                else if(prop_type.is_enum())
                {
                    auto enum_type = prop_type.get_enum_base_type();
                    auto enum_inspector = get_enum_property_inspector(enum_type.get_name());
                    if(enum_inspector)
                    {
                        auto mono_obj = pinned_ptr->get_object();
                        result |= inspect_property_guarded(ctx,
                                                           prop.get_name(),
                                                           [&]()
                                                           {
                                                               return enum_inspector(ctx, mono_obj, obj_proxy, prop, info);
                                                           });
                    }
                }
                else if(prop_type.is_array() || prop_type.is_list())
                {
                    // Handle arrays and List<T> with add/remove support
                    auto mono_obj = pinned_ptr->get_object();
                    result |= inspect_property_guarded(
                        ctx,
                        prop.get_name(),
                        [&]()
                        {
                            return mono_inspector_collection::inspect_property(ctx, mono_obj, obj_proxy, prop, info);
                        });
                }
                else if(prop_type.is_dictionary())
                {
                    auto mono_obj = pinned_ptr->get_object();
                    result |= inspect_property_guarded(
                        ctx,
                        prop.get_name(),
                        [&]()
                        {
                            return mono_inspector_dictionary_member::inspect_property(ctx, mono_obj, obj_proxy, prop, info);
                        });
                }
                else if(prop_type.is_serializable())
                {
                    // Recursively inspect serializable nested objects
                    auto mono_obj = pinned_ptr->get_object();
                    auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
                    dotnet::object nested_obj;
                    bool is_read = false;
                    result |= inspect_property_guarded(ctx,
                                                       prop.get_name(),
                                                       [&]() -> inspect_result
                                                       {
                                                           nested_obj = invoker.get_value(mono_obj);
                                                           is_read = true;
                                                           return {};
                                                       });

                    if(is_read && nested_obj.valid())
                    {
                        auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                        auto nested_proxy = make_nested_property_proxy(obj_proxy, invoker);
                        const nested_object_layout layout{.name = prop.get_name(),
                                                          .is_foldable = prop.has_attribute("FoldableAttribute"),
                                                          .has_header = !header.empty(),
                                                          .has_rows_above = i != 0};
                        result |= inspect_serializable_object(ctx, nested_pinned, nested_proxy, layout, info);
                    }
                    else if(is_read)
                    {
                        // Object is null, show as read-only field
                        var_info field_info;
                        field_info.is_property = true;
                        field_info.read_only = true;

                        std::string null_text = "null (" + prop_type.get_name() + ")";
                        entt::meta_any null_var = entt::forward_as_meta(null_text);
                        auto null_var_proxy = make_proxy(null_var);
                        
                        {
                            property_layout layout;
                            push_member_row(layout, prop.get_name());
                            result |= inspect_var(ctx, null_var, null_var_proxy, field_info);
                        }
                    }
                }
                // else
                // {
                //     // Fallback to unknown type display
                //     var_info field_info;
                //     field_info.is_property = true;
                //     field_info.read_only = true;

                //     std::string unknown_text;

                //     try
                //     {
                //         auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
                //         auto nested_obj = invoker.get_value(data);
                //         if(nested_obj.valid())
                //         {
                //             unknown_text = fmt::format("Unknown ({})", nested_obj.get_type().get_name());
                //         }
                //         else
                //         {
                //             unknown_text = "null (" + prop.get_type().get_name() + ")";
                //         }
                //     }
                //     catch(const std::exception& e)
                //     {
                //         unknown_text = fmt::format("Unknown ({})", e.what());
                //     }

                    
                //     entt::meta_any unknown_var = entt::forward_as_meta(unknown_text);
                //     auto unknown_var_proxy = make_proxy(unknown_var);
                    
                //     {
                //         property_layout layout(prop.get_name());
                //         result |= inspect_var(ctx, unknown_var, unknown_var_proxy, field_info);
                //     }
                // }

                override_ctx.pop_segment();
            }
            ImGui::PopReadonly();
            i++;
        }
    }
    else
    {
        // // Object is null, show as read-only field
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = true;

        std::string null_text = "Unknown (" + type.get_name() + ")";
        entt::meta_any null_var = entt::forward_as_meta(null_text);
        auto null_var_proxy = make_proxy(null_var);
        
        {
            result |= inspect_var(ctx, null_var, null_var_proxy, field_info);
        }
    }

    return result;
}

auto inspector_mono_object_pinned::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    meta_any_proxy obj_proxy;
    obj_proxy.impl->parent = var_proxy.impl;
    obj_proxy.impl->type_name = entt::get_pretty_name(var.type());
    obj_proxy.impl->name = var_proxy.impl->name;
    obj_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result) -> bool
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
            return true;
        }
        return false;
    };
    obj_proxy.impl->setter = [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(proxy.impl->getter(var) && var)
        {
            var.assign(value);
            return parent_proxy.impl->setter(parent_proxy, var, execution_count);
        }
        return false;
    };


    auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
    if(!pinned_ptr)
    {
        return {};
    }
    auto obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};

    return inspector_mono_object::inspect(ctx, obj_var, obj_proxy, info, custom);
}

/**
 * @brief Inspects a serializable object held by a member, its fields and properties drawn by the main inspector: in a
 * section titled with the member's name, or in a foldout when the member has [Foldable].
 */
auto inspect_serializable_object(rtti::context& ctx,
                                 dotnet::object_pinned_ptr pinned_ptr,
                                 const meta_any_proxy& obj_proxy,
                                 const nested_object_layout& layout,
                                 const var_info& info) -> inspect_result
{
    inspect_result result{};
    auto obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
    inspector_mono_object inspector;
    if(!layout.is_foldable)
    {
        if(!layout.has_header)
        {
            draw_property_header(layout.name, layout.has_rows_above);
        }
        // The nested members' ids stay apart from those of the members around the object.
        ImGui::PushID(layout.name.c_str());
        result |= inspector.inspect(ctx, obj_var, obj_proxy, info, {});
        ImGui::PopID();
        return result;
    }
    const float header_x = ImGui::GetCursorScreenPos().x;
    // Labelled as the rows are, identified by the member's name.
    if(ImGui::TreeNodeEx(layout.name.c_str(),
                         ImGuiTreeNodeFlags_DefaultOpen,
                         "%s",
                         string_utils::capitalize(layout.name).c_str()))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 8.0f);
        {
            const container_widgets::body_frame body(header_x);
            result |= inspector.inspect(ctx, obj_var, obj_proxy, info, {});
        }
        ImGui::PopStyleVar();
        ImGui::TreePop();
    }
    return result;
}

auto inspector_mono_enum_key::inspect(rtti::context& ctx,
                                      entt::meta_any& var,
                                      const meta_any_proxy& var_proxy,
                                      const var_info& info,
                                      const entt::meta_custom& custom) -> inspect_result
{
    auto& key = var.cast<mono_enum_key&>();
    const auto names = key.type.get_enum_values<std::int64_t>();
    const auto current = std::find_if(names.begin(),
                                      names.end(),
                                      [&](const auto& name)
                                      {
                                          return name.first == key.value;
                                      });
    const std::string preview = current != names.end() ? current->second : std::to_string(key.value);

    inspect_result result{};
    if(info.read_only)
    {
        ImGui::LabelText("##enum_key", "%s", preview.c_str());
        return result;
    }
    if(ImGui::BeginCombo("##enum_key", preview.c_str()))
    {
        for(const auto& [value, name] : names)
        {
            const bool is_selected = value == key.value;
            if(ImGui::Selectable(name.c_str(), is_selected))
            {
                key.value = value;
                result.changed = true;
                result.edit_finished = true;
            }
            if(is_selected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::DrawItemActivityOutline();
    return result;
}

} // namespace unravel
