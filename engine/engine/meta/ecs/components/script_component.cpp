#include "script_component.hpp"
#include "logging/logging.h"
#include "serialization/serialization.h"

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/vector.hpp>

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>
#include <engine/scripting/ecs/systems/script_interop.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script_asset_reference.h>
#include <engine/scripting/script_gradient.h>
#include <dotnetpp/dotnetpp.h>

#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/core/math/quaternion.hpp>

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/rendering/mesh.hpp>
#include <engine/meta/rendering/font.hpp>
#include <engine/meta/animation/animation.hpp>
#include <engine/meta/animation/animation_controller.hpp>
#include <engine/meta/audio/audio_clip.hpp>
#include <engine/video/video_clip.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <engine/meta/physics/physics_material.hpp>
#include <engine/meta/layers/layer_mask.hpp>
#include <graphics/texture.h>
#include <hpp/finally.hpp>
#include <hpp/optional.hpp>
#include <uuid/generate_uuid.h>

#include <map>
#include <sstream>
#include <set>
#include <utility>

namespace unravel
{

namespace
{
    /**
     * @brief The state of one script list while it loads.
     *
     * A prefab update matches each script the document lists to the live script with the same
     * slot and loads it in place. The document's scripts that match none are added afterwards,
     * and the live ones the document states as removed go.
     */
    struct script_list_load_context
    {
        /// The live scripts, for a prefab update; empty otherwise.
        script_component::script_components_t live_scripts;

        /// Scripts of each type read so far without a slot, for the slots derived for them.
        std::map<std::string, size_t> type_counts;

        /// Every slot the document lists, whether the replay let it through or not. Kept for a
        /// prefab update only, where live scripts the document does not list are checked.
        std::set<hpp::uuid> document_slots;

        /// Live scripts the document states as removed.
        std::vector<hpp::uuid> removed_slots;

        /// Whether the script whose members load now is a live one, loaded in place.
        bool is_loading_live_script{};

        /// Whether the document is a save_script_values of the script's own type as it is now. A list, dictionary,
        /// gradient or object it lacks was null then, as a save leaves those out, and an element says it was.
        bool is_loading_script_values{};

        auto find_live(const hpp::uuid& slot) -> script_component::script_object*
        {
            auto it = std::find_if(std::begin(live_scripts),
                                   std::end(live_scripts),
                                   [&](const auto& script)
                                   {
                                       return script.slot == slot;
                                   });
            return it != std::end(live_scripts) ? &(*it) : nullptr;
        }
    };

    thread_local script_list_load_context* script_list_ctx{};

    /// Whether save_script_values writes now, so a null element of a list says that it is null.
    thread_local bool is_saving_script_values{};

    /// Whether the script whose members load now is one the entity has already: a prefab replay and
    /// load_script_values load over it.
    auto is_loading_live_script() -> bool
    {
        return script_list_ctx != nullptr && script_list_ctx->is_loading_live_script;
    }

    /// What a load of a list's element starts from: over a live script the value @p element holds, so the parts of it
    /// the path filter in force leaves out (the Y of a vector) stay; otherwise the type's default.
    template<typename T>
    auto get_element_to_load_over(const dotnet::object& element) -> T
    {
        return is_loading_live_script() && element.valid()
                   ? T(dotnet_converter<T>::from_managed(dotnet::get_managed_ptr(element)))
                   : T{};
    }

    /// Loads the member under @p key into @p value: over a live script on top of what @p read_held reads of it, for the
    /// same reason. A property's getter is script code, so only a member the document has and the path filter in force
    /// lets through is read.
    template<typename Archive, typename T, typename ReadHeld>
    auto load_member_over_held(Archive& ar, const char* key, T& value, const ReadHeld& read_held) -> bool
    {
        return serialize_check(key,
                               [&]() -> bool
                               {
                                   if(is_loading_live_script() && ar.hasNextName(key))
                                   {
                                       value = read_held();
                                   }
                                   return try_serialize_direct(ar, ser20::make_nvp(key, value));
                               });
    }

    /// Whether the script values that load now were saved with something of theirs null, which the presence of @p key
    /// tells, and the path filter in force lets it through.
    template<typename Archive>
    auto is_saved_as_null(const Archive& ar, const char* key, bool is_present_when_null) -> bool
    {
        return script_list_ctx != nullptr && script_list_ctx->is_loading_script_values &&
               ar.hasNextName(key) == is_present_when_null &&
               serialize_check(key,
                               []()
                               {
                                   return true;
                               });
    }

    /// Writes that a list's element is null, which its members cannot say: an object whose own are all null has none.
    /// Returns whether @p element is null and written.
    template<typename Archive>
    auto save_null_element(Archive& ar, const dotnet::object& element) -> bool
    {
        if(!is_saving_script_values || element.valid())
        {
            return false;
        }
        try_save(ar, ser20::make_nvp(SCRIPT_LIST_NULL_ELEMENT_KEY, true));
        return true;
    }

    /// Makes @p element null when the document says it was. Returns whether it did.
    template<typename Archive>
    auto load_null_element(const Archive& ar, dotnet::object& element) -> bool
    {
        if(!is_saved_as_null(ar, SCRIPT_LIST_NULL_ELEMENT_KEY, true))
        {
            return false;
        }
        element = {};
        return true;
    }

    /// Makes the member of @p obj read and written through @p member null when the document says it was. Returns
    /// whether the member is done with. One no save writes, or that takes no value, stays.
    template<typename Archive, typename Invoker>
    auto load_null_member(const Archive& ar, const char* key, dotnet::object& obj, const Invoker& member) -> bool
    {
        if(!is_saved_as_null(ar, key, false))
        {
            return false;
        }
        const bool is_saved = !member.is_static() && !member.is_readonly() && !member.has_attribute("HideAttribute");
        if(is_saved && !member.get_type().is_valuetype() && member.get_value(obj).valid())
        {
            member.set_value(obj, dotnet::object{});
        }
        return true;
    }

    /// What precedes a script's slot in a property path below the script component.
    constexpr hpp::string_view SCRIPT_LIST_SEGMENT = "script_components[";

    /// A slot for a script saved without one. The k-th script of a type gets the same slot in a
    /// prefab and in every instance of it, so files written before slots keep matching.
    auto derive_script_slot(const std::string& type_name, size_t occurrence) -> hpp::uuid
    {
        return generate_uuid(type_name + "#" + std::to_string(occurrence));
    }

    /// Whether the replay filter lets the property at the current path load.
    auto is_current_path_replayed() -> bool
    {
        const auto* path_ctx = serialization::get_path_context();
        return path_ctx == nullptr || path_ctx->should_serialize_property(path_ctx->get_current_path());
    }

    /// Whether the next object saved or loaded is written by its members whatever its type: the object
    /// save_members_to_string or load_members_from_string is given. The first save or load takes it, so the objects
    /// inside keep the rule of script members (a serializable type, or a script component).
    thread_local bool is_member_owner_pending{};

    auto take_member_owner_pending() -> bool
    {
        return std::exchange(is_member_owner_pending, false);
    }

    /// The key the member being loaded reads from when it is not the member's name: the former name its
    /// [FormerName] gives, for a document written before the rename. The first read of a key takes it, so what the
    /// member holds reads under its own names.
    thread_local const char* member_load_key{};

    /// The key to read the member @p name from: its former name while a former_key_scope points there, else @p name.
    auto take_member_load_key(const std::string& name) -> const char*
    {
        const char* key = std::exchange(member_load_key, nullptr);
        return key != nullptr ? key : name.c_str();
    }

    /// The name a member's [FormerName] gives; empty without one.
    template<typename Member>
    auto get_former_name(const Member& member) -> std::string
    {
        if(!member.has_attribute("FormerNameAttribute"))
        {
            return {};
        }
        const auto attribute = member.get_attribute("FormerNameAttribute");
        if(!attribute.valid())
        {
            return {};
        }
        const auto name = attribute.get_type().get_property("name");
        if(!name.is_valid())
        {
            return {};
        }
        return dotnet::make_property_invoker<std::string>(name).get_value(attribute);
    }

    /**
     * @brief Points the load of one member at the key its [FormerName] gives, when the document has that key and not
     *        the member's own: a document written before the member was renamed. The path filter is asked about the
     *        member's own name, as try_load_former does.
     */
    class former_key_scope
    {
    public:
        template<typename Archive, typename Member>
        former_key_scope(const Archive& ar, const Member& member)
        {
            // The attribute names are cached per member: most members have none and never ask the archive.
            former_ = get_former_name(member);
            if(former_.empty())
            {
                return;
            }
            const std::string name = member.get_name();
            if(ar.hasNextName(name.c_str()) || !ar.hasNextName(former_.c_str()))
            {
                former_.clear();
                return;
            }
            property_.emplace(name);
            // The former key takes no segment of its own: the member's is already there.
            skip_.emplace(true);
            member_load_key = former_.c_str();
        }

        ~former_key_scope()
        {
            member_load_key = nullptr;
            // A member whose loader read no key leaves the skip set: the next member's segment must not be the one
            // skipped.
            auto* path_ctx = serialization::get_path_context();
            if(skip_ && path_ctx != nullptr)
            {
                path_ctx->ignore_next_push = false;
            }
        }

        former_key_scope(const former_key_scope&) = delete;
        auto operator=(const former_key_scope&) -> former_key_scope& = delete;

    private:
        std::string former_;
        hpp::optional<serialization::path_segment_guard> property_;
        hpp::optional<serialization::path_skip_segment_guard> skip_;
    };
}

REFLECT(script_component)
{
    entt::meta_factory<script_component>{}
        .type("script_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "script_component"},
            entt::attribute{"category", "Scripting"},
            entt::attribute{"pretty_name", "Script"},
        })
        .func<&component_meta<script_component>::exists>("component_exists"_hs)
        .func<&component_meta<script_component>::add>("component_add"_hs)
        .func<&component_meta<script_component>::save>("component_save"_hs)
        .func<&component_meta<script_component>::load>("component_load"_hs)
        .func<&component_meta<script_component>::remove>("component_remove"_hs);
}

template<typename Archive, typename T>
struct mono_saver
{
    template<typename Invoker>
    static auto try_save_mono_invoker(ser20::detail::OutputArchiveBase& arbase,
                                      const dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        auto val = invoker.get_value(obj);
        return try_save(ar, ser20::make_nvp(invoker.get_name(), val));
    }

    static auto try_save_mono_object(ser20::detail::OutputArchiveBase& arbase,
                                     const dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        // Extract value directly from mono_object using mono_converter
        T value = dotnet_converter<T>::from_managed(dotnet::get_managed_ptr(obj));
        return try_save(ar, ser20::make_nvp("value", value));
    }

    static auto try_save_mono_field(ser20::detail::OutputArchiveBase& arbase,
                                    const dotnet::object& obj,
                                    const dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<T>(field);
        return try_save_mono_invoker(arbase, obj, invoker);
    }

    static auto try_save_mono_property(ser20::detail::OutputArchiveBase& arbase,
                                       const dotnet::object& obj,
                                       const dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<T>(prop);
        return try_save_mono_invoker(arbase, obj, invoker);
    }
};

template<typename Archive>
struct mono_saver<Archive, entt::entity>
{
    /// A link to @p entity in the registry being saved; empty when no save names one.
    static auto make_link(entt::entity entity) -> ser20::const_entity_handle_link
    {
        ser20::const_entity_handle_link link;
        if(const auto* registry = get_save_context().get_registry())
        {
            link.handle = from_script_entity(*registry, entity);
        }
        return link;
    }

    template<typename Invoker>
    static auto try_save_mono_invoker(ser20::detail::OutputArchiveBase& arbase,
                                      const dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        return try_save(ar, ser20::make_nvp(invoker.get_name(), make_link(invoker.get_value(obj))));
    }

    static auto try_save_mono_object(ser20::detail::OutputArchiveBase& arbase,
                                     const dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);

        auto entity = dotnet_converter<entt::entity>::from_managed(dotnet::get_managed_ptr(obj));
        return try_save(ar, ser20::make_nvp("value", make_link(entity)));
    }

    static auto try_save_mono_field(ser20::detail::OutputArchiveBase& arbase,
                                    const dotnet::object& obj,
                                    const dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<entt::entity>(field);
        return try_save_mono_invoker(arbase, obj, invoker);
    }

    static auto try_save_mono_property(ser20::detail::OutputArchiveBase& arbase,
                                       const dotnet::object& obj,
                                       const dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<entt::entity>(prop);
        return try_save_mono_invoker(arbase, obj, invoker);
    }
};

template<typename Archive, typename T>
struct mono_saver<Archive, asset_handle<T>>
{
    template<typename Invoker>
    static auto try_save_mono_invoker(ser20::detail::OutputArchiveBase& arbase,
                                      const dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        auto& am = engine::context().get_cached<asset_manager>();
        const auto asset = get_script_asset<T>(am, invoker.get_value(obj));
        return try_save(ar, ser20::make_nvp(invoker.get_name(), asset));
    }

    static auto try_save_mono_object(ser20::detail::OutputArchiveBase& arbase,
                                     const dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        auto& am = engine::context().get_cached<asset_manager>();
        const auto asset = get_script_asset<T>(am, obj);
        return try_save(ar, ser20::make_nvp("value", asset));
    }

    static auto try_save_mono_field(ser20::detail::OutputArchiveBase& arbase,
                                    const dotnet::object& obj,
                                    const dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
        return try_save_mono_invoker(arbase, obj, invoker);
    }

    static auto try_save_mono_property(ser20::detail::OutputArchiveBase& arbase,
                                       const dotnet::object& obj,
                                       const dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
        return try_save_mono_invoker(arbase, obj, invoker);
    }
};

/// The type tag of a script Gradient (Gradient.cs), a member or an element of a list or a dictionary: saved as the
/// color gradient its keys make.
struct script_gradient_member
{
};

template<typename Archive>
struct mono_saver<Archive, script_gradient_member>
{
    template<typename Invoker>
    static auto try_save_mono_invoker(ser20::detail::OutputArchiveBase& arbase,
                                      const dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        if(!is_script_gradient_type(invoker.get_type()))
        {
            return false;
        }
        const auto value = invoker.get_value(obj);
        if(!value.valid())
        {
            // Left out, as a null list or object member is: the member loads as its script makes it.
            return true;
        }
        auto& ar = static_cast<Archive&>(arbase);
        return try_save(ar, ser20::make_nvp(invoker.get_name(), read_script_gradient(value)));
    }

    static auto try_save_mono_object(ser20::detail::OutputArchiveBase& arbase, const dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        return try_save(ar, ser20::make_nvp("value", read_script_gradient(obj)));
    }

    static auto try_save_mono_field(ser20::detail::OutputArchiveBase& arbase,
                                    const dotnet::object& obj,
                                    const dotnet::field& field) -> bool
    {
        return try_save_mono_invoker(arbase, obj, dotnet::make_field_invoker<dotnet::object>(field));
    }

    static auto try_save_mono_property(ser20::detail::OutputArchiveBase& arbase,
                                       const dotnet::object& obj,
                                       const dotnet::property& prop) -> bool
    {
        return try_save_mono_invoker(arbase, obj, dotnet::make_property_invoker<dotnet::object>(prop));
    }
};

template<typename Archive, typename T>
struct mono_loader
{
    template<typename U>
    static auto is_supported_type(const dotnet::type& type) -> bool
    {
        return dotnet::is_compatible_type<U>(type);
    }

    template<typename Invoker>
    static auto try_load_mono_invoker(ser20::detail::InputArchiveBase& arbase,
                                      dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);

        if(is_supported_type<T>(invoker.get_type()))
        {
            T val{};
            const bool is_loaded = load_member_over_held(ar,
                                                         take_member_load_key(invoker.get_name()),
                                                         val,
                                                         [&]()
                                                         {
                                                             return T(invoker.get_value(obj));
                                                         });
            if(is_loaded)
            {
                invoker.set_value(obj, val);
            }
            return true;
        }
        return false;
    }

    static auto try_load_mono_object(ser20::detail::InputArchiveBase& arbase,
                                     dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        T value = get_element_to_load_over<T>(obj);
        if(try_load(ar, ser20::make_nvp("value", value)))
        {
            // Box the value back into the mono_object
            auto obj_type = obj.get_type();
            if(obj_type.is_valuetype())
            {
                auto mono_value = dotnet_converter<T>::to_managed(value);
                obj.box_value(mono_value, obj_type);
                return true;
            }
        }
        return false;
    }

    static auto try_load_mono_field(ser20::detail::InputArchiveBase& arbase,
                                    dotnet::object& obj,
                                    dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<T>(field);
        return try_load_mono_invoker(arbase, obj, invoker);
    }

    static auto try_load_mono_property(ser20::detail::InputArchiveBase& arbase,
                                       dotnet::object& obj,
                                       dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<T>(prop);
        return try_load_mono_invoker(arbase, obj, invoker);
    }
};


template<typename Archive>
struct mono_loader<Archive, script_gradient_member>
{
    template<typename Invoker>
    static auto try_load_mono_invoker(ser20::detail::InputArchiveBase& arbase,
                                      dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        const auto& member_type = invoker.get_type();
        if(!is_script_gradient_type(member_type))
        {
            return false;
        }
        auto& ar = static_cast<Archive&>(arbase);
        const std::string name = invoker.get_name();
        const char* key = take_member_load_key(name);
        if(load_null_member(ar, key, obj, invoker))
        {
            return true;
        }
        math::gradient<math::color> value;
        const bool is_loaded =
            load_member_over_held(ar,
                                  key,
                                  value,
                                  [&]()
                                  {
                                      const auto held = invoker.get_value(obj);
                                      return held.valid() ? read_script_gradient(held) : math::gradient<math::color>{};
                                  });
        if(!is_loaded)
        {
            return false;
        }
        invoker.set_value(obj, make_script_gradient_object(member_type, value));
        return true;
    }

    /// Replaces the element @p obj with a new Gradient holding the saved keys.
    static auto try_load_mono_object(ser20::detail::InputArchiveBase& arbase, dotnet::object& obj) -> bool
    {
        const auto element_type = obj.get_type();
        if(!is_script_gradient_type(element_type))
        {
            return false;
        }
        auto& ar = static_cast<Archive&>(arbase);
        math::gradient<math::color> value;
        if(is_loading_live_script())
        {
            value = read_script_gradient(obj);
        }
        if(!try_load(ar, ser20::make_nvp("value", value)))
        {
            return false;
        }
        obj = make_script_gradient_object(element_type, value);
        return true;
    }

    static auto try_load_mono_field(ser20::detail::InputArchiveBase& arbase,
                                    dotnet::object& obj,
                                    dotnet::field& field) -> bool
    {
        return try_load_mono_invoker(arbase, obj, dotnet::make_field_invoker<dotnet::object>(field));
    }

    static auto try_load_mono_property(ser20::detail::InputArchiveBase& arbase,
                                       dotnet::object& obj,
                                       dotnet::property& prop) -> bool
    {
        return try_load_mono_invoker(arbase, obj, dotnet::make_property_invoker<dotnet::object>(prop));
    }
};

template<typename Archive>
struct mono_loader<Archive, std::string>
{
    template<typename U>
    static auto is_supported_type(const dotnet::type& type) -> bool
    {
        return type.is_string();
    }

    template<typename Invoker>
    static auto try_load_mono_invoker(ser20::detail::InputArchiveBase& arbase,
                                      dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);

        if(is_supported_type<std::string>(invoker.get_type()))
        {
            std::string val{};
            if(try_load(ar, ser20::make_nvp(take_member_load_key(invoker.get_name()), val)))
            {
                invoker.set_value(obj, val);
            }
            return true;
        }
        return false;
    }

    static auto try_load_mono_object(ser20::detail::InputArchiveBase& arbase,
                                     dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        auto obj_type = obj.get_type();
        if(is_supported_type<std::string>(obj_type))
        {
            std::string value{};
            if(try_load(ar, ser20::make_nvp("value", value)))
            {
                obj = dotnet::object(dotnet_converter<std::string>::to_managed(value));
                return true;      
            }
        }

        
        return false;
    }

    static auto try_load_mono_field(ser20::detail::InputArchiveBase& arbase,
                                    dotnet::object& obj,
                                    dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<std::string>(field);
        return try_load_mono_invoker(arbase, obj, invoker);
    }

    static auto try_load_mono_property(ser20::detail::InputArchiveBase& arbase,
                                       dotnet::object& obj,
                                       dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<std::string>(prop);
        return try_load_mono_invoker(arbase, obj, invoker);
    }
};

template<typename Archive>
struct mono_loader<Archive, entt::entity>
{
    template<typename U>
    static auto is_supported_type(const dotnet::type& type) -> bool
    {
        const auto& expected_name = type.get_name();
        bool is_supported = std::is_same_v<entt::entity, U> && expected_name == "Entity";
        return is_supported;
    }

    template<typename Invoker>
    static auto try_load_mono_invoker(ser20::detail::InputArchiveBase& arbase,
                                      dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);

        if(is_supported_type<entt::entity>(invoker.get_type()))
        {
            ser20::entity_handle_link val{};
            if(try_load(ar, ser20::make_nvp(take_member_load_key(invoker.get_name()), val)))
            {
                invoker.set_value(obj, to_script_entity(val.handle));
            }
            else
            {
                return true;
            }
            return true;
        }
        return false;
    }

    static auto try_load_mono_object(ser20::detail::InputArchiveBase& arbase,
                                     dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        ser20::entity_handle_link val{};
        if(try_load(ar, ser20::make_nvp("value", val)))
        {
            // Box the entity value back into the mono_object
            auto obj_type = obj.get_type();
            if(obj_type.is_valuetype())
            {
                auto mono_entity = dotnet_converter<entt::entity>::to_managed(to_script_entity(val.handle));
                obj.box_value(mono_entity, obj_type);
                return true;
            }
        }
        return false;
    }

    static auto try_load_mono_field(ser20::detail::InputArchiveBase& arbase,
                                    dotnet::object& obj,
                                    dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<entt::entity>(field);
        return try_load_mono_invoker(arbase, obj, invoker);
    }

    static auto try_load_mono_property(ser20::detail::InputArchiveBase& arbase,
                                       dotnet::object& obj,
                                       dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<entt::entity>(prop);
        return try_load_mono_invoker(arbase, obj, invoker);
    }
};

template<typename Archive, typename T>
struct mono_loader<Archive, asset_handle<T>>
{
    template<typename U>
    static auto is_supported_type(const dotnet::type& type) -> bool
    {
        const auto& expected_name = type.get_name();
        bool is_supported = false;

        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<gfx::texture>, U> && expected_name == "Texture";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<material>, U> && expected_name == "Material";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<mesh>, U> && expected_name == "Mesh";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<animation_clip>, U> && expected_name == "AnimationClip";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<animation_controller>, U> && expected_name == "AnimationController";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<prefab>, U> && expected_name == "Prefab";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<scene_prefab>, U> && expected_name == "Scene";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<physics_material>, U> && expected_name == "PhysicsMaterial";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<destructible>, U> && expected_name == "Destructible";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<audio_clip>, U> && expected_name == "AudioClip";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<video_clip>, U> && expected_name == "VideoClip";
        }
        if(!is_supported)
        {
            is_supported |= std::is_same_v<asset_handle<font>, U> && expected_name == "Font";
        }
        return is_supported;
    }

    template<typename Invoker>
    static auto try_load_mono_invoker(ser20::detail::InputArchiveBase& arbase,
                                      dotnet::object& obj,
                                      const Invoker& invoker) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);

        if(is_supported_type<asset_handle<T>>(invoker.get_type()))
        {
            asset_handle<T> val{};
            if(try_load(ar, ser20::make_nvp(take_member_load_key(invoker.get_name()), val)))
            {
                set_script_asset(obj, invoker, val);
                return true;
            }
        }
        return false;
    }

    static auto try_load_mono_object(ser20::detail::InputArchiveBase& arbase,
                                     dotnet::object& obj) -> bool
    {
        auto& ar = static_cast<Archive&>(arbase);
        const auto& obj_type = obj.get_type();

        if(is_supported_type<asset_handle<T>>(obj_type))
        {
            asset_handle<T> asset{};
            if(try_load(ar, ser20::make_nvp("value", asset)))
            {
                // A new reference: the one the element holds may be held by other scripts too.
                if(const auto uid = asset.uid(); get_script_asset_uid(obj) != uid)
                {
                    obj = make_script_asset_reference(obj_type, uid);
                }
                return true;
            }
        }
        return false;
    }

    static auto try_load_mono_field(ser20::detail::InputArchiveBase& arbase,
                                    dotnet::object& obj,
                                    dotnet::field& field) -> bool
    {
        auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
        return try_load_mono_invoker(arbase, obj, invoker);
    }

    static auto try_load_mono_property(ser20::detail::InputArchiveBase& arbase,
                                       dotnet::object& obj,
                                       dotnet::property& prop) -> bool
    {
        auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
        return try_load_mono_invoker(arbase, obj, invoker);
    }
};
} // namespace unravel


auto get_type_by_fullname(const std::string& fullname) -> dotnet::type
{
    auto& ctx = unravel::engine::context();
    auto& script_sys = ctx.get_cached<unravel::script_system>();
    return script_sys.get_type_by_fullname(fullname);
}

namespace ser20
{
template<typename Archive>
inline auto try_save_mono_type(Archive& ar, const char* name, const dotnet::type& t) -> bool
{
    return try_save(ar, ser20::make_nvp(name, t.get_fullname()));
}

template<typename Archive>
inline auto try_load_mono_type(Archive& ar, const char* name, dotnet::type& t) -> bool
{
    std::string fullname;
    if(try_load(ar, ser20::make_nvp(name, fullname)))
    {
        t = get_type_by_fullname(fullname);
        return true;
    }
    return false;
}

/// Saves a list as the name of its element type, its size and its elements.
template<typename Archive, typename VectorLike>
void save_mono_elements(Archive& ar, const dotnet::type& type, const VectorLike& container)
{
    try_save_mono_type(ar, unravel::SCRIPT_LIST_TYPE_KEY, type);

    try_save(ar, ser20::make_nvp(unravel::SCRIPT_LIST_SIZE_KEY, container.size()));
    try_save(ar, ser20::make_nvp(unravel::SCRIPT_LIST_ELEMENTS_KEY, container));
}

/// Whether the path filter in force lets the element at @p index of the list at the current path through.
inline auto is_element_loaded(size_t index) -> bool
{
    auto& context = ser20::get_vector_serialization_context();
    context.begin_element_serialization(index);
    const bool is_loaded = context.should_serialize_element_at(index);
    context.end_element_serialization(index);
    return is_loaded;
}

/// Whether an element before the one at @p index is the same object.
template<typename VectorLike>
auto is_held_earlier(const VectorLike& container, size_t index) -> bool
{
    const auto end = container.begin() + static_cast<std::ptrdiff_t>(index);
    return std::any_of(container.begin(),
                       end,
                       [&](const dotnet::object& earlier)
                       {
                           return earlier.valid() && earlier.equals(container[index]);
                       });
}

/// Gives every element the load reaches an object to load into: the one it is, or a new one where the list holds null
/// or an object an earlier element is too, so a load into one element cannot change another. An element the path
/// filter in force leaves out stays what it is. The elements from @p held_count on are new to the list.
template<typename VectorLike>
void prepare_mono_elements(const dotnet::type& type, VectorLike& container, size_t held_count)
{
    const bool can_share = !type.is_valuetype();
    for(size_t index = 0; index < container.size(); ++index)
    {
        auto& element = container[index];
        const bool needs_object = !element.valid() || (can_share && is_held_earlier(container, index));
        if(needs_object && (index >= held_count || is_element_loaded(index)))
        {
            element = type.new_instance();
        }
    }
}

/// Loads the size and the elements of a saved list, over the elements the container holds already.
template<typename Archive, typename VectorLike>
void load_mono_elements(Archive& ar, const dotnet::type& type, VectorLike& container)
{
    // The size is how the list is written, not a value of it: a filter that lets one element through says nothing
    // about it.
    ser20::size_type size{};
    try_serialize_direct(ar, ser20::make_nvp(unravel::SCRIPT_LIST_SIZE_KEY, size));
    const auto held_count = container.size();
    container.resize(static_cast<std::size_t>(size));
    prepare_mono_elements(type, container, held_count);
    const auto element_pins = dotnet::pin_vector_elements(container);
    {
        serialization::path_skip_segment_guard guard(true);
        try_load(ar, ser20::make_nvp(unravel::SCRIPT_LIST_ELEMENTS_KEY, container));
    }
}

template<typename Archive, typename T>
inline void SAVE_FUNCTION_NAME(Archive& ar, const dotnet::vector_like_wrapper<T>& obj)
{
    save_mono_elements(ar, obj.type, obj.container);
}

/// The elements of an array, a List or one side of a Dictionary. They are saved with the name of
/// their type but loaded as the type the member declares: a saved name can lead to another type of
/// that name (Vector3, which has no namespace, found System.Numerics.Vector3), and a collection of
/// the wrong type throws on assignment, which drops every script of the entity.
struct mono_element_list
{
    dotnet::type type;
    std::vector<dotnet::object> container;
};

template<typename Archive>
inline void SAVE_FUNCTION_NAME(Archive& ar, const mono_element_list& obj)
{
    save_mono_elements(ar, obj.type, obj.container);
}

template<typename Archive>
inline void LOAD_FUNCTION_NAME(Archive& ar, mono_element_list& obj)
{
    load_mono_elements(ar, obj.type, obj.container);
}

/// The elements the array or List member of @p obj holds; none when the member holds no collection.
template<typename Invoker>
auto get_mono_collection_elements(const dotnet::object& obj, const Invoker& invoker) -> std::vector<dotnet::object>
{
    const auto collection_obj = invoker.get_value(obj);
    if(!collection_obj.valid())
    {
        return {};
    }
    return invoker.get_type().is_array() ? dotnet::array<dotnet::object>(collection_obj).to_vector()
                                         : dotnet::list<dotnet::object>(collection_obj).to_vector();
}

//-----------------------------------------------------------------------------
/// <summary>
/// Loads an array or a List member as a new collection of the element type the member declares. Over a script the
/// entity has already (a prefab replay), each element loads into the element the member holds at that index, so an
/// element the replay leaves out (an override of "list[1]") or a member of one ("list[1]/min") keeps its value.
/// </summary>
//-----------------------------------------------------------------------------
template<typename Archive, typename Invoker>
void try_load_mono_collection(Archive& ar, dotnet::object& obj, const Invoker& invoker)
{
    const auto collection_type = invoker.get_type();
    mono_element_list elements{collection_type.get_element_type(), {}};
    if(!elements.type.valid())
    {
        return;
    }
    const std::string name = invoker.get_name();
    const char* key = unravel::take_member_load_key(name);
    if(unravel::load_null_member(ar, key, obj, invoker))
    {
        return;
    }
    if(unravel::is_loading_live_script())
    {
        elements.container = get_mono_collection_elements(obj, invoker);
    }
    auto current_pins = dotnet::pin_vector_elements(elements.container);
    if(!try_load(ar, ser20::make_nvp(key, elements)))
    {
        return;
    }
    auto element_pins = dotnet::pin_vector_elements(elements.container);
    if(collection_type.is_array())
    {
        dotnet::array<dotnet::object> array(elements.container, elements.type);
        invoker.set_value(obj, array);
    }
    else
    {
        dotnet::list<dotnet::object> list(elements.container, elements.type);
        invoker.set_value(obj, list);
    }
}

/// The entries of a C# Dictionary as two lists of the same length, keys and values, so a dictionary
/// serializes in the form lists have here already.
struct mono_dictionary_entries
{
    mono_element_list keys;
    mono_element_list values;
};

template<typename Archive>
inline void SAVE_FUNCTION_NAME(Archive& ar, const mono_dictionary_entries& obj)
{
    try_save(ar, ser20::make_nvp(unravel::SCRIPT_DICTIONARY_KEYS_KEY, obj.keys));
    try_save(ar, ser20::make_nvp(unravel::SCRIPT_DICTIONARY_VALUES_KEY, obj.values));
}

template<typename Archive>
inline void LOAD_FUNCTION_NAME(Archive& ar, mono_dictionary_entries& obj)
{
    try_load(ar, ser20::make_nvp(unravel::SCRIPT_DICTIONARY_KEYS_KEY, obj.keys));
    try_load(ar, ser20::make_nvp(unravel::SCRIPT_DICTIONARY_VALUES_KEY, obj.values));
}

template<typename Archive, typename Invoker>
void try_save_mono_dictionary(Archive& ar, const dotnet::object& obj, const Invoker& invoker)
{
    auto dictionary_obj = invoker.get_value(obj);
    if(!dictionary_obj.valid())
    {
        return;
    }
    dotnet::dictionary dictionary(dictionary_obj);
    auto pinned_dictionary = dotnet::make_object_pinned(dictionary);
    mono_dictionary_entries entries{{dictionary.get_key_type(), {}}, {dictionary.get_value_type(), {}}};
    for(const auto& entry : dictionary.to_vector())
    {
        entries.keys.container.push_back(entry.first);
        entries.values.container.push_back(entry.second);
    }
    auto key_pins = dotnet::pin_vector_elements(entries.keys.container);
    auto value_pins = dotnet::pin_vector_elements(entries.values.container);
    serialization::path_segment_guard guard(invoker.get_name());
    try_save(ar, ser20::make_nvp(invoker.get_name(), entries));
}

//-----------------------------------------------------------------------------
/// <summary>
/// Loads the entries into the dictionary the member holds, so a get-only member works too, or into
/// a new one when it holds none.
/// </summary>
//-----------------------------------------------------------------------------
template<typename Archive, typename Invoker>
void try_load_mono_dictionary(Archive& ar, dotnet::object& obj, const Invoker& invoker)
{
    // TKey and TValue.
    const auto arguments = invoker.get_type().get_generic_arguments();
    if(arguments.size() != 2)
    {
        return;
    }
    const std::string name = invoker.get_name();
    const char* key = unravel::take_member_load_key(name);
    if(unravel::load_null_member(ar, key, obj, invoker))
    {
        return;
    }
    mono_dictionary_entries entries{{arguments[0], {}}, {arguments[1], {}}};
    if(!try_load(ar, ser20::make_nvp(key, entries)))
    {
        return;
    }
    auto key_pins = dotnet::pin_vector_elements(entries.keys.container);
    auto value_pins = dotnet::pin_vector_elements(entries.values.container);
    const auto count = std::min(entries.keys.container.size(), entries.values.container.size());
    std::vector<dotnet::dictionary::entry> items;
    items.reserve(count);
    for(std::size_t i = 0; i < count; ++i)
    {
        items.emplace_back(entries.keys.container[i], entries.values.container[i]);
    }

    auto dictionary_obj = invoker.get_value(obj);
    const bool is_new = !dictionary_obj.valid();
    auto dictionary = is_new ? dotnet::dictionary::create(invoker.get_type()) : dotnet::dictionary(dictionary_obj);
    auto pinned_dictionary = dotnet::make_object_pinned(dictionary);
    dictionary.assign(items);
    if(is_new)
    {
        invoker.set_value(obj, dictionary);
    }
}

//-----------------------------------------------------------------------------
/// <summary>
/// Loads a member that holds a [Serializable] object into the object it holds, or into a new one of
/// its declared type when it holds none. A member the document lacks, or the path filter in force
/// leaves out, is neither read nor written.
/// </summary>
//-----------------------------------------------------------------------------
template<typename Archive, typename Invoker>
void try_load_mono_nested(Archive& ar, dotnet::object& obj, const Invoker& invoker)
{
    const std::string name = invoker.get_name();
    const char* key = unravel::take_member_load_key(name);
    if(unravel::load_null_member(ar, key, obj, invoker) || !ar.hasNextName(key))
    {
        return;
    }
    serialize_check(key,
                    [&]() -> bool
                    {
                        auto nested = invoker.get_value(obj);
                        if(!nested.valid())
                        {
                            nested = invoker.get_type().new_instance();
                        }
                        auto pinned_nested = dotnet::make_object_pinned(nested);
                        const bool is_loaded = try_serialize_direct(ar, ser20::make_nvp(key, nested));
                        invoker.set_value(obj, nested);
                        return is_loaded;
                    });
}

//-----------------------------------------------------------------------------
/// <summary>
/// Runs the load of one public member of a script object. try_load already skips a member that
/// is missing or does not read; this catches what fails around it, such as assigning the loaded
/// value to the member, so that member keeps its current value and is reported while the rest
/// of the object and the other scripts of the entity still load.
/// </summary>
//-----------------------------------------------------------------------------
template<typename Load>
void load_mono_member(const dotnet::type& owner, const std::string& member, Load&& load)
{
    try
    {
        load();
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("Script member {}.{} did not load and keeps its current value: {}",
                       owner.get_fullname(),
                       member,
                       e.what());
    }
}

//-----------------------------------------------------------------------------
/// <summary>
/// Runs the save of one public member of a script object. Every member's value is read before
/// anything of it is written, so a getter that throws leaves the archive where the member began:
/// the member is left out and reported, and the rest of the entity and the document still save.
/// Let through, the throw would end the save of the whole object inside nodes it had opened, and
/// everything written after it would land inside them.
/// </summary>
//-----------------------------------------------------------------------------
template<typename Save>
void save_mono_member(const dotnet::type& owner, const std::string& member, Save&& save)
{
    try
    {
        save();
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("Script member {}.{} was not saved: {}", owner.get_fullname(), member, e.what());
    }
}

SAVE(dotnet::object)
{
    using namespace unravel;
    const bool is_member_owner = take_member_owner_pending();
    if(save_null_element(ar, obj))
    {
        return;
    }
    auto pinned_obj = dotnet::make_object_pinned(obj);
    // First, try object-level serializer (like inspector's get_object_inspector)
    using mono_object_serializer = std::function<bool(ser20::detail::OutputArchiveBase&, const dotnet::object&)>;
    
    auto get_object_serializer = [](const std::string& type_name) -> const mono_object_serializer&
    {
        // clang-format off
        static std::map<std::string, mono_object_serializer> reg = {
            {"SByte",   &mono_saver<Archive, int8_t>::try_save_mono_object},
            {"Byte",    &mono_saver<Archive, uint8_t>::try_save_mono_object},
            {"Int16",   &mono_saver<Archive, int16_t>::try_save_mono_object},
            {"UInt16",  &mono_saver<Archive, uint16_t>::try_save_mono_object},
            {"Int32",   &mono_saver<Archive, int32_t>::try_save_mono_object},
            {"UInt32",  &mono_saver<Archive, uint32_t>::try_save_mono_object},
            {"Int64",   &mono_saver<Archive, int64_t>::try_save_mono_object},
            {"UInt64",  &mono_saver<Archive, uint64_t>::try_save_mono_object},
            {"Boolean", &mono_saver<Archive, bool>::try_save_mono_object},
            {"Single",  &mono_saver<Archive, float>::try_save_mono_object},
            {"Double",  &mono_saver<Archive, double>::try_save_mono_object},
            {"Char",    &mono_saver<Archive, char16_t>::try_save_mono_object},
            {"String",  &mono_saver<Archive, std::string>::try_save_mono_object},
            {"Entity",  &mono_saver<Archive, entt::entity>::try_save_mono_object},
            {"Vector2", &mono_saver<Archive, math::vec2>::try_save_mono_object},
            {"Vector3", &mono_saver<Archive, math::vec3>::try_save_mono_object},
            {"Vector4", &mono_saver<Archive, math::vec4>::try_save_mono_object},
            {"Quaternion", &mono_saver<Archive, math::quat>::try_save_mono_object},
            {"Color", &mono_saver<Archive, math::color>::try_save_mono_object},
            {"LayerMask", &mono_saver<Archive, layer_mask>::try_save_mono_object},
            {"Texture",         &mono_saver<Archive, asset_handle<gfx::texture>>::try_save_mono_object},
            {"Material",        &mono_saver<Archive, asset_handle<material>>::try_save_mono_object},
            {"Mesh",            &mono_saver<Archive, asset_handle<mesh>>::try_save_mono_object},
            {"AnimationClip",   &mono_saver<Archive, asset_handle<animation_clip>>::try_save_mono_object},
            {"AnimationController", &mono_saver<Archive, asset_handle<animation_controller>>::try_save_mono_object},
            {"Prefab",          &mono_saver<Archive, asset_handle<prefab>>::try_save_mono_object},
            {"Scene",           &mono_saver<Archive, asset_handle<scene_prefab>>::try_save_mono_object},
            {"PhysicsMaterial", &mono_saver<Archive, asset_handle<physics_material>>::try_save_mono_object},
            {"Destructible", &mono_saver<Archive, asset_handle<destructible>>::try_save_mono_object},
            {"AudioClip",       &mono_saver<Archive, asset_handle<audio_clip>>::try_save_mono_object},
            {"VideoClip",       &mono_saver<Archive, asset_handle<video_clip>>::try_save_mono_object},
            {"Font",            &mono_saver<Archive, asset_handle<font>>::try_save_mono_object},
            {"Gradient",        &mono_saver<Archive, script_gradient_member>::try_save_mono_object},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_object_serializer empty;
        return empty;
    };

    const auto& type = obj.get_type();
    if(!type.valid())
    {
        return;
    }
    auto object_serializer = get_object_serializer(type.get_name());
    if(object_serializer)
    {
        object_serializer(ar, obj);
        return;
    }

    auto& ctx = engine::context();
    auto& script_sys = ctx.get_cached<script_system>();
    bool should_serialize = is_member_owner || type.is_serializable() ||
                            type.is_derived_from(script_sys.get_scriptable_component_base_type());

    if(!should_serialize)
    {
        return;
    }

    
    if(!obj.valid())
    {
        return;
    }

    // If no object serializer found, iterate through fields/properties (like inspector)
    using mono_field_serializer =
        std::function<bool(ser20::detail::OutputArchiveBase&, const dotnet::object&, const dotnet::field&)>;

    auto get_field_serilizer = [](const std::string& type_name) -> const mono_field_serializer&
    {
        // clang-format off
        static std::map<std::string, mono_field_serializer> reg = {
            {"SByte",   &mono_saver<Archive, int8_t>::try_save_mono_field},
            {"Byte",    &mono_saver<Archive, uint8_t>::try_save_mono_field},
            {"Int16",   &mono_saver<Archive, int16_t>::try_save_mono_field},
            {"UInt16",  &mono_saver<Archive, uint16_t>::try_save_mono_field},
            {"Int32",   &mono_saver<Archive, int32_t>::try_save_mono_field},
            {"UInt32",  &mono_saver<Archive, uint32_t>::try_save_mono_field},
            {"Int64",   &mono_saver<Archive, int64_t>::try_save_mono_field},
            {"UInt64",  &mono_saver<Archive, uint64_t>::try_save_mono_field},
            {"Boolean", &mono_saver<Archive, bool>::try_save_mono_field},
            {"Single",  &mono_saver<Archive, float>::try_save_mono_field},
            {"Double",  &mono_saver<Archive, double>::try_save_mono_field},
            {"Char",    &mono_saver<Archive, char16_t>::try_save_mono_field},
            {"String",  &mono_saver<Archive, std::string>::try_save_mono_field},
            {"Entity",  &mono_saver<Archive, entt::entity>::try_save_mono_field},
            {"Vector2", &mono_saver<Archive, math::vec2>::try_save_mono_field},
            {"Vector3", &mono_saver<Archive, math::vec3>::try_save_mono_field},
            {"Vector4", &mono_saver<Archive, math::vec4>::try_save_mono_field},
            {"Quaternion", &mono_saver<Archive, math::quat>::try_save_mono_field},
            {"Color", &mono_saver<Archive, math::color>::try_save_mono_field},
            {"LayerMask", &mono_saver<Archive, layer_mask>::try_save_mono_field},
            {"Texture",         &mono_saver<Archive, asset_handle<gfx::texture>>::try_save_mono_field},
            {"Material",        &mono_saver<Archive, asset_handle<material>>::try_save_mono_field},
            {"Mesh",            &mono_saver<Archive, asset_handle<mesh>>::try_save_mono_field},
            {"AnimationClip",   &mono_saver<Archive, asset_handle<animation_clip>>::try_save_mono_field},
            {"AnimationController", &mono_saver<Archive, asset_handle<animation_controller>>::try_save_mono_field},
            {"Prefab",          &mono_saver<Archive, asset_handle<prefab>>::try_save_mono_field},
            {"Scene",           &mono_saver<Archive, asset_handle<scene_prefab>>::try_save_mono_field},
            {"PhysicsMaterial", &mono_saver<Archive, asset_handle<physics_material>>::try_save_mono_field},
            {"Destructible", &mono_saver<Archive, asset_handle<destructible>>::try_save_mono_field},
            {"AudioClip",       &mono_saver<Archive, asset_handle<audio_clip>>::try_save_mono_field},
            {"VideoClip",       &mono_saver<Archive, asset_handle<video_clip>>::try_save_mono_field},
            {"Font",            &mono_saver<Archive, asset_handle<font>>::try_save_mono_field},
            {"Gradient",        &mono_saver<Archive, script_gradient_member>::try_save_mono_field},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_field_serializer empty;
        return empty;
    };

    using mono_property_serializer =
        std::function<bool(ser20::detail::OutputArchiveBase&, const dotnet::object&, const dotnet::property&)>;

    auto get_property_serilizer = [](const std::string& type_name) -> const mono_property_serializer&
    {
        // clang-format off
        static std::map<std::string, mono_property_serializer> reg = {
            {"SByte",   &mono_saver<Archive, int8_t>::try_save_mono_property},
            {"Byte",    &mono_saver<Archive, uint8_t>::try_save_mono_property},
            {"Int16",   &mono_saver<Archive, int16_t>::try_save_mono_property},
            {"UInt16",  &mono_saver<Archive, uint16_t>::try_save_mono_property},
            {"Int32",   &mono_saver<Archive, int32_t>::try_save_mono_property},
            {"UInt32",  &mono_saver<Archive, uint32_t>::try_save_mono_property},
            {"Int64",   &mono_saver<Archive, int64_t>::try_save_mono_property},
            {"UInt64",  &mono_saver<Archive, uint64_t>::try_save_mono_property},
            {"Boolean", &mono_saver<Archive, bool>::try_save_mono_property},
            {"Single",  &mono_saver<Archive, float>::try_save_mono_property},
            {"Double",  &mono_saver<Archive, double>::try_save_mono_property},
            {"Char",    &mono_saver<Archive, char16_t>::try_save_mono_property},
            {"String",  &mono_saver<Archive, std::string>::try_save_mono_property},
            {"Entity",  &mono_saver<Archive, entt::entity>::try_save_mono_property},
            {"Vector2", &mono_saver<Archive, math::vec2>::try_save_mono_property},
            {"Vector3", &mono_saver<Archive, math::vec3>::try_save_mono_property},
            {"Vector4", &mono_saver<Archive, math::vec4>::try_save_mono_property},
            {"Quaternion", &mono_saver<Archive, math::quat>::try_save_mono_property},
            {"Color", &mono_saver<Archive, math::color>::try_save_mono_property},
            {"LayerMask", &mono_saver<Archive, layer_mask>::try_save_mono_property},
            {"Texture",         &mono_saver<Archive, asset_handle<gfx::texture>>::try_save_mono_property},
            {"Material",        &mono_saver<Archive, asset_handle<material>>::try_save_mono_property},
            {"Mesh",            &mono_saver<Archive, asset_handle<mesh>>::try_save_mono_property},
            {"AnimationClip",   &mono_saver<Archive, asset_handle<animation_clip>>::try_save_mono_property},
            {"AnimationController", &mono_saver<Archive, asset_handle<animation_controller>>::try_save_mono_property},
            {"Prefab",          &mono_saver<Archive, asset_handle<prefab>>::try_save_mono_property},
            {"Scene",           &mono_saver<Archive, asset_handle<scene_prefab>>::try_save_mono_property},
            {"PhysicsMaterial", &mono_saver<Archive, asset_handle<physics_material>>::try_save_mono_property},
            {"Destructible", &mono_saver<Archive, asset_handle<destructible>>::try_save_mono_property},
            {"AudioClip",       &mono_saver<Archive, asset_handle<audio_clip>>::try_save_mono_property},
            {"VideoClip",       &mono_saver<Archive, asset_handle<video_clip>>::try_save_mono_property},
            {"Font",            &mono_saver<Archive, asset_handle<font>>::try_save_mono_property},
            {"Gradient",        &mono_saver<Archive, script_gradient_member>::try_save_mono_property},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_property_serializer empty;
        return empty;
    };

    bool include_base = true;
    auto fields = type.get_fields(include_base);
    auto properties = type.get_properties(include_base);
    
    for(auto& field : fields)
    {
        if(field.get_visibility() != dotnet::visibility::vis_public || field.is_static() || field.has_attribute("HideAttribute"))
        {
            continue;
        }
        save_mono_member(type, field.get_name(), [&]()
        {
            const auto& field_type = field.get_type();
            auto field_serilizer = get_field_serilizer(field_type.get_name());
            if(field_serilizer)
            {
                field_serilizer(ar, obj, field);
            }
            else if(field_type.is_enum())
            {
                auto enum_type = field_type.get_enum_base_type();
                auto enum_serilizer = get_field_serilizer(enum_type.get_name());
                if(enum_serilizer)
                {
                    enum_serilizer(ar, obj, field);
                }
            }
            else if(field_type.is_array() || field_type.is_list())
            {
                // Handle arrays and lists - convert to vector and serialize
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                auto collection_obj = invoker.get_value(obj);
                if(collection_obj.valid())
                {
                    serialization::path_segment_guard guard(field.get_name());
                    if(field_type.is_array())
                    {
                        dotnet::array<dotnet::object> array(collection_obj);
                        auto pinned_array = dotnet::make_array_pinned(array);
                        auto vec = array.to_vector_wrapper<std::vector<dotnet::object>>();
                        auto element_pins = dotnet::pin_vector_elements(vec.container);
                        try_save(ar, ser20::make_nvp(field.get_name(), vec));
                    }
                    else if(field_type.is_list())
                    {
                        dotnet::list<dotnet::object> list(collection_obj);
                        auto pinned_list = dotnet::make_list_pinned(list);
                        auto vec = list.to_vector_wrapper<std::vector<dotnet::object>>();
                        auto element_pins = dotnet::pin_vector_elements(vec.container);
                        try_save(ar, ser20::make_nvp(field.get_name(), vec));
                    }
                }
            }
            else if(field_type.is_dictionary())
            {
                try_save_mono_dictionary(ar, obj, dotnet::make_field_invoker<dotnet::object>(field));
            }
            else if(field_type.is_serializable())
            {
                // Recursively handle serializable nested objects
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                auto nested_obj = invoker.get_value(obj);
                if(nested_obj.valid())
                {
                    auto pinned_nested = dotnet::make_object_pinned(nested_obj);
                    serialization::path_segment_guard guard(field.get_name());
                    try_save(ar, ser20::make_nvp(field.get_name(), nested_obj));
                }
            }
        });
    }

    for(auto& prop : properties)
    {
        if(prop.get_visibility() != dotnet::visibility::vis_public || prop.is_static() || prop.has_attribute("HideAttribute"))
        {
            continue;
        }
        // A property without a setter never loads back - only a dictionary is filled in place - and
        // its getter may need state the script has only while it plays.
        if(prop.is_readonly() && !prop.get_type().is_dictionary())
        {
            continue;
        }
        save_mono_member(type, prop.get_name(), [&]()
        {
            const auto& prop_type = prop.get_type();

            auto prop_serilizer = get_property_serilizer(prop_type.get_name());
            if(prop_serilizer)
            {
                prop_serilizer(ar, obj, prop);
            }
            else if(prop_type.is_enum())
            {
                auto enum_type = prop_type.get_enum_base_type();
                auto enum_serilizer = get_property_serilizer(enum_type.get_name());
                if(enum_serilizer)
                {
                    enum_serilizer(ar, obj, prop);
                }
            }
            else if(prop_type.is_array() || prop_type.is_list())
            {
                // Handle arrays and lists - convert to vector and serialize
                auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
                auto collection_obj = invoker.get_value(obj);
                if(collection_obj.valid())
                {
                    serialization::path_segment_guard guard(prop.get_name());
                    if(prop_type.is_array())
                    {
                        dotnet::array<dotnet::object> array(collection_obj);
                        auto pinned_array = dotnet::make_array_pinned(array);
                        auto vec = array.to_vector_wrapper<std::vector<dotnet::object>>();
                        auto element_pins = dotnet::pin_vector_elements(vec.container);
                        try_save(ar, ser20::make_nvp(prop.get_name(), vec));
                    }
                    else if(prop_type.is_list())
                    {
                        dotnet::list<dotnet::object> list(collection_obj);
                        auto pinned_list = dotnet::make_list_pinned(list);
                        auto vec = list.to_vector_wrapper<std::vector<dotnet::object>>();
                        auto element_pins = dotnet::pin_vector_elements(vec.container);
                        try_save(ar, ser20::make_nvp(prop.get_name(), vec));
                    }
                }
            }
            else if(prop_type.is_dictionary())
            {
                try_save_mono_dictionary(ar, obj, dotnet::make_property_invoker<dotnet::object>(prop));
            }
            else if(prop_type.is_serializable())
            {
                // Recursively handle serializable nested objects
                auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
                auto nested_obj = invoker.get_value(obj);
                if(nested_obj.valid())
                {
                    auto pinned_nested = dotnet::make_object_pinned(nested_obj);
                    serialization::path_segment_guard guard(prop.get_name());
                    try_save(ar, ser20::make_nvp(prop.get_name(), nested_obj));
                }
            }
        });
    }
}

LOAD(dotnet::object)
{
    using namespace unravel;
    const bool is_member_owner = take_member_owner_pending();
    if(load_null_element(ar, obj))
    {
        return;
    }

    auto pinned_obj = dotnet::make_object_pinned(obj);
    // First, try object-level serializer (like inspector's get_object_inspector)
    using mono_object_serializer = std::function<bool(ser20::detail::InputArchiveBase&, dotnet::object&)>;
    
    auto get_object_serializer = [](const std::string& type_name) -> const mono_object_serializer&
    {
        // clang-format off
        static const std::map<std::string, mono_object_serializer> reg = {
            {"SByte",   &mono_loader<Archive, int8_t>::try_load_mono_object},
            {"Byte",    &mono_loader<Archive, uint8_t>::try_load_mono_object},
            {"Int16",   &mono_loader<Archive, int16_t>::try_load_mono_object},
            {"UInt16",  &mono_loader<Archive, uint16_t>::try_load_mono_object},
            {"Int32",   &mono_loader<Archive, int32_t>::try_load_mono_object},
            {"UInt32",  &mono_loader<Archive, uint32_t>::try_load_mono_object},
            {"Int64",   &mono_loader<Archive, int64_t>::try_load_mono_object},
            {"UInt64",  &mono_loader<Archive, uint64_t>::try_load_mono_object},
            {"Boolean", &mono_loader<Archive, bool>::try_load_mono_object},
            {"Single",  &mono_loader<Archive, float>::try_load_mono_object},
            {"Double",  &mono_loader<Archive, double>::try_load_mono_object},
            {"Char",    &mono_loader<Archive, char16_t>::try_load_mono_object},
            {"String",  &mono_loader<Archive, std::string>::try_load_mono_object},
            {"Entity",  &mono_loader<Archive, entt::entity>::try_load_mono_object},
            {"Vector2", &mono_loader<Archive, math::vec2>::try_load_mono_object},
            {"Vector3", &mono_loader<Archive, math::vec3>::try_load_mono_object},
            {"Vector4", &mono_loader<Archive, math::vec4>::try_load_mono_object},
            {"Quaternion", &mono_loader<Archive, math::quat>::try_load_mono_object},
            {"Color", &mono_loader<Archive, math::color>::try_load_mono_object},
            {"LayerMask", &mono_loader<Archive, layer_mask>::try_load_mono_object},
            {"Texture",         &mono_loader<Archive, asset_handle<gfx::texture>>::try_load_mono_object},
            {"Material",        &mono_loader<Archive, asset_handle<material>>::try_load_mono_object},
            {"Mesh",            &mono_loader<Archive, asset_handle<mesh>>::try_load_mono_object},
            {"AnimationClip",   &mono_loader<Archive, asset_handle<animation_clip>>::try_load_mono_object},
            {"AnimationController", &mono_loader<Archive, asset_handle<animation_controller>>::try_load_mono_object},
            {"Prefab",          &mono_loader<Archive, asset_handle<prefab>>::try_load_mono_object},
            {"Scene",           &mono_loader<Archive, asset_handle<scene_prefab>>::try_load_mono_object},
            {"PhysicsMaterial", &mono_loader<Archive, asset_handle<physics_material>>::try_load_mono_object},
            {"Destructible", &mono_loader<Archive, asset_handle<destructible>>::try_load_mono_object},
            {"AudioClip",       &mono_loader<Archive, asset_handle<audio_clip>>::try_load_mono_object},
            {"VideoClip",       &mono_loader<Archive, asset_handle<video_clip>>::try_load_mono_object},
            {"Font",            &mono_loader<Archive, asset_handle<font>>::try_load_mono_object},
            {"Gradient",        &mono_loader<Archive, script_gradient_member>::try_load_mono_object},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_object_serializer empty;
        return empty;
    };

    const auto& type = obj.get_type();


    if(!type.valid())
    {
        return;
    }
    auto object_serializer = get_object_serializer(type.get_name());
    if(object_serializer)
    {
        object_serializer(ar, obj);
        return;
    }

    
    auto& ctx = engine::context();
    auto& script_sys = ctx.get_cached<script_system>();
    bool should_serialize = is_member_owner || type.is_serializable() ||
                            type.is_derived_from(script_sys.get_scriptable_component_base_type());

    if(!should_serialize)
    {
        return;
    }
    
    // If no object serializer found, iterate through fields/properties (like inspector)
    using mono_field_serializer =
        std::function<bool(ser20::detail::InputArchiveBase&, dotnet::object&, dotnet::field&)>;

    auto get_field_serilizer = [](const std::string& type_name) -> const mono_field_serializer&
    {
        // clang-format off
        static const std::map<std::string, mono_field_serializer> reg = {
            {"SByte",   &mono_loader<Archive, int8_t>::try_load_mono_field},
            {"Byte",    &mono_loader<Archive, uint8_t>::try_load_mono_field},
            {"Int16",   &mono_loader<Archive, int16_t>::try_load_mono_field},
            {"UInt16",  &mono_loader<Archive, uint16_t>::try_load_mono_field},
            {"Int32",   &mono_loader<Archive, int32_t>::try_load_mono_field},
            {"UInt32",  &mono_loader<Archive, uint32_t>::try_load_mono_field},
            {"Int64",   &mono_loader<Archive, int64_t>::try_load_mono_field},
            {"UInt64",  &mono_loader<Archive, uint64_t>::try_load_mono_field},
            {"Boolean", &mono_loader<Archive, bool>::try_load_mono_field},
            {"Single",  &mono_loader<Archive, float>::try_load_mono_field},
            {"Double",  &mono_loader<Archive, double>::try_load_mono_field},
            {"Char",    &mono_loader<Archive, char16_t>::try_load_mono_field},
            {"String",  &mono_loader<Archive, std::string>::try_load_mono_field},
            {"Entity",  &mono_loader<Archive, entt::entity>::try_load_mono_field},
            {"Vector2", &mono_loader<Archive, math::vec2>::try_load_mono_field},
            {"Vector3", &mono_loader<Archive, math::vec3>::try_load_mono_field},
            {"Vector4", &mono_loader<Archive, math::vec4>::try_load_mono_field},
            {"Quaternion", &mono_loader<Archive, math::quat>::try_load_mono_field},
            {"Color", &mono_loader<Archive, math::color>::try_load_mono_field},
            {"LayerMask", &mono_loader<Archive, layer_mask>::try_load_mono_field},
            {"Texture",         &mono_loader<Archive, asset_handle<gfx::texture>>::try_load_mono_field},
            {"Material",        &mono_loader<Archive, asset_handle<material>>::try_load_mono_field},
            {"Mesh",            &mono_loader<Archive, asset_handle<mesh>>::try_load_mono_field},
            {"AnimationClip",   &mono_loader<Archive, asset_handle<animation_clip>>::try_load_mono_field},
            {"AnimationController", &mono_loader<Archive, asset_handle<animation_controller>>::try_load_mono_field},
            {"Prefab",          &mono_loader<Archive, asset_handle<prefab>>::try_load_mono_field},
            {"Scene",           &mono_loader<Archive, asset_handle<scene_prefab>>::try_load_mono_field},
            {"PhysicsMaterial", &mono_loader<Archive, asset_handle<physics_material>>::try_load_mono_field},
            {"Destructible", &mono_loader<Archive, asset_handle<destructible>>::try_load_mono_field},
            {"AudioClip",       &mono_loader<Archive, asset_handle<audio_clip>>::try_load_mono_field},
            {"VideoClip",       &mono_loader<Archive, asset_handle<video_clip>>::try_load_mono_field},
            {"Font",            &mono_loader<Archive, asset_handle<font>>::try_load_mono_field},
            {"Gradient",        &mono_loader<Archive, script_gradient_member>::try_load_mono_field},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_field_serializer empty;
        return empty;
    };

    using mono_property_serializer =
        std::function<bool(ser20::detail::InputArchiveBase&, dotnet::object&, dotnet::property&)>;

    auto get_property_serilizer = [](const std::string& type_name) -> const mono_property_serializer&
    {
        // clang-format off
        static const std::map<std::string, mono_property_serializer> reg = {
            {"SByte",   &mono_loader<Archive, int8_t>::try_load_mono_property},
            {"Byte",    &mono_loader<Archive, uint8_t>::try_load_mono_property},
            {"Int16",   &mono_loader<Archive, int16_t>::try_load_mono_property},
            {"UInt16",  &mono_loader<Archive, uint16_t>::try_load_mono_property},
            {"Int32",   &mono_loader<Archive, int32_t>::try_load_mono_property},
            {"UInt32",  &mono_loader<Archive, uint32_t>::try_load_mono_property},
            {"Int64",   &mono_loader<Archive, int64_t>::try_load_mono_property},
            {"UInt64",  &mono_loader<Archive, uint64_t>::try_load_mono_property},
            {"Boolean", &mono_loader<Archive, bool>::try_load_mono_property},
            {"Single",  &mono_loader<Archive, float>::try_load_mono_property},
            {"Double",  &mono_loader<Archive, double>::try_load_mono_property},
            {"Char",    &mono_loader<Archive, char16_t>::try_load_mono_property},
            {"String",  &mono_loader<Archive, std::string>::try_load_mono_property},
            {"Entity",  &mono_loader<Archive, entt::entity>::try_load_mono_property},
            {"Vector2", &mono_loader<Archive, math::vec2>::try_load_mono_property},
            {"Vector3", &mono_loader<Archive, math::vec3>::try_load_mono_property},
            {"Vector4", &mono_loader<Archive, math::vec4>::try_load_mono_property},
            {"Quaternion", &mono_loader<Archive, math::quat>::try_load_mono_property},
            {"Color", &mono_loader<Archive, math::color>::try_load_mono_property},
            {"LayerMask", &mono_loader<Archive, layer_mask>::try_load_mono_property},
            {"Texture",         &mono_loader<Archive, asset_handle<gfx::texture>>::try_load_mono_property},
            {"Material",        &mono_loader<Archive, asset_handle<material>>::try_load_mono_property},
            {"Mesh",            &mono_loader<Archive, asset_handle<mesh>>::try_load_mono_property},
            {"AnimationClip",   &mono_loader<Archive, asset_handle<animation_clip>>::try_load_mono_property},
            {"AnimationController", &mono_loader<Archive, asset_handle<animation_controller>>::try_load_mono_property},
            {"Prefab",          &mono_loader<Archive, asset_handle<prefab>>::try_load_mono_property},
            {"Scene",           &mono_loader<Archive, asset_handle<scene_prefab>>::try_load_mono_property},
            {"PhysicsMaterial", &mono_loader<Archive, asset_handle<physics_material>>::try_load_mono_property},
            {"Destructible", &mono_loader<Archive, asset_handle<destructible>>::try_load_mono_property},
            {"AudioClip",       &mono_loader<Archive, asset_handle<audio_clip>>::try_load_mono_property},
            {"VideoClip",       &mono_loader<Archive, asset_handle<video_clip>>::try_load_mono_property},
            {"Font",            &mono_loader<Archive, asset_handle<font>>::try_load_mono_property},
            {"Gradient",        &mono_loader<Archive, script_gradient_member>::try_load_mono_property},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_property_serializer empty;
        return empty;
    };

    bool include_base = true;
    auto fields = type.get_fields(include_base);
    auto properties = type.get_properties(include_base);
    
    for(auto& field : fields)
    {
        if(field.get_visibility() != dotnet::visibility::vis_public)
        {
            continue;
        }
        load_mono_member(type, field.get_name(), [&]()
        {
            const former_key_scope former(ar, field);
            const auto& field_type = field.get_type();
            auto field_serilizer = get_field_serilizer(field_type.get_name());
            if(field_serilizer)
            {
                field_serilizer(ar, obj, field);
            }
            else if(field_type.is_enum())
            {
                auto enum_type = field_type.get_enum_base_type();
                auto enum_serilizer = get_field_serilizer(enum_type.get_name());
                if(enum_serilizer)
                {
                    enum_serilizer(ar, obj, field);
                }
            }
            else if(field_type.is_array() || field_type.is_list())
            {
                try_load_mono_collection(ar, obj, dotnet::make_field_invoker<dotnet::object>(field));
            }
            else if(field_type.is_dictionary())
            {
                try_load_mono_dictionary(ar, obj, dotnet::make_field_invoker<dotnet::object>(field));
            }
            else if(field_type.is_serializable())
            {
                try_load_mono_nested(ar, obj, dotnet::make_field_invoker<dotnet::object>(field));
            }
        });
    }
    
    for(auto& prop : properties)
    {
        // A property without a setter is not saved and takes no value; only a dictionary is filled in place.
        if(prop.get_visibility() != dotnet::visibility::vis_public ||
           (prop.is_readonly() && !prop.get_type().is_dictionary()))
        {
            continue;
        }
        load_mono_member(type, prop.get_name(), [&]()
        {
            const former_key_scope former(ar, prop);
            const auto& prop_type = prop.get_type();
            auto prop_serilizer = get_property_serilizer(prop_type.get_name());
            if(prop_serilizer)
            {
                prop_serilizer(ar, obj, prop);
            }
            else if(prop_type.is_enum())
            {
                auto enum_type = prop_type.get_enum_base_type();
                auto enum_serilizer = get_property_serilizer(enum_type.get_name());
                if(enum_serilizer)
                {
                    enum_serilizer(ar, obj, prop);
                }
            }
            else if(prop_type.is_array() || prop_type.is_list())
            {
                try_load_mono_collection(ar, obj, dotnet::make_property_invoker<dotnet::object>(prop));
            }
            else if(prop_type.is_dictionary())
            {
                try_load_mono_dictionary(ar, obj, dotnet::make_property_invoker<dotnet::object>(prop));
            }
            else if(prop_type.is_serializable())
            {
                try_load_mono_nested(ar, obj, dotnet::make_property_invoker<dotnet::object>(prop));
            }
        });
    }
    
}
LOAD_INSTANTIATE(dotnet::object, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(dotnet::object, ser20::iarchive_binary_t);
}





namespace unravel
{
SAVE(script_component::script_object)
{
    auto object = obj.pinned->get_object();
    const auto& type = object.get_type();

    try_save_mono_type(ar, "type", type);
    try_save(ar, ser20::make_nvp(SCRIPT_SLOT_KEY, obj.slot));

    SAVE_FUNCTION_NAME(ar, object);
}
SAVE_INSTANTIATE(script_component::script_object, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(script_component::script_object, ser20::oarchive_binary_t);

LOAD(script_component::script_object)
{
    // Which script this is decides what the replay filter is asked, so it is read past it.
    std::string type_name;
    try_serialize_direct(ar, ser20::make_nvp("type", type_name));
    hpp::uuid slot;
    try_serialize_direct(ar, ser20::make_nvp(SCRIPT_SLOT_KEY, slot));

    const auto script_type = get_type_by_fullname(type_name);
    if(!script_type.valid())
    {
        return;
    }

    auto* list_ctx = script_list_ctx;
    if(slot.is_nil())
    {
        // A list is written by one save, so a script without a slot is in a list without any:
        // counting those alone numbers them as a whole list would.
        auto occurrence = size_t{0};
        if(list_ctx != nullptr)
        {
            occurrence = list_ctx->type_counts[type_name]++;
        }
        slot = derive_script_slot(type_name, occurrence);
    }
    if(list_ctx != nullptr && !list_ctx->live_scripts.empty())
    {
        list_ctx->document_slots.insert(slot);
    }
    obj.slot = slot;

    // Held back as a whole: removed here, or not the replayed document's to state.
    serialization::path_segment_guard slot_guard;
    if(serialization::get_path_context() != nullptr)
    {
        slot_guard.push_segment(script_slot_segment(slot));
        if(!is_current_path_replayed())
        {
            return;
        }
    }

    serialization::path_segment_guard type_guard(script_type.get_fullname());

    auto* existing_obj = list_ctx != nullptr ? list_ctx->find_live(slot) : nullptr;
    if(existing_obj)
    {
        obj = *existing_obj;
    }
    else
    {
        obj = script_component::script_object(script_type.new_instance());
        obj.slot = slot;
    }

    auto pinned_object = obj.pinned->get_object();

    if(list_ctx != nullptr)
    {
        list_ctx->is_loading_live_script = existing_obj != nullptr;
    }
    auto end_live_load = hpp::finally(
        [&]()
        {
            if(list_ctx != nullptr)
            {
                list_ctx->is_loading_live_script = false;
            }
        });
    LOAD_FUNCTION_NAME(ar, pinned_object);
    // Where scripts are validated, values that were loaded are checked by the script's OnValidate.
    script_system::mark_for_validation(obj);
}
LOAD_INSTANTIATE(script_component::script_object, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(script_component::script_object, ser20::iarchive_binary_t);

SAVE(script_component)
{
    const auto& comps = obj.get_script_components();
    try_save(ar, ser20::make_nvp("script_components", comps));
}
SAVE_INSTANTIATE(script_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(script_component, ser20::oarchive_binary_t);

namespace
{
/// A script list as the loader reads it: saved like any vector, read script by script - no
/// position in the path and no position-based filtering; each script names itself by its slot.
struct script_list
{
    script_component::script_components_t scripts;
};

template<typename Archive>
void LOAD_FUNCTION_NAME(Archive& ar, script_list& list)
{
    ser20::size_type size{};
    ar(ser20::make_size_tag(size));
    list.scripts.resize(static_cast<std::size_t>(size));
    for(auto& script : list.scripts)
    {
        ar(script);
    }

    // A document that states a live script as a whole and does not list it removed it.
    auto* list_ctx = script_list_ctx;
    const auto* path_ctx = serialization::get_path_context();
    if(list_ctx == nullptr || path_ctx == nullptr)
    {
        return;
    }
    for(const auto& live : list_ctx->live_scripts)
    {
        if(list_ctx->document_slots.contains(live.slot))
        {
            continue;
        }
        serialization::path_segment_guard slot_guard(script_slot_segment(live.slot));
        if(path_ctx->is_property_stated_whole(path_ctx->get_current_path()))
        {
            list_ctx->removed_slots.push_back(live.slot);
        }
    }
}
} // namespace

LOAD(script_component)
{
    APP_SCOPE_PERF("Script/Load Component");
    const bool is_update = get_load_context().is_updating_prefab();

    script_list_load_context list_ctx;
    if(is_update)
    {
        list_ctx.live_scripts = obj.get_script_components();
    }
    auto* previous_ctx = std::exchange(script_list_ctx, &list_ctx);
    auto restore_ctx = hpp::finally(
        [&]()
        {
            script_list_ctx = previous_ctx;
        });

    script_list list;
    if(!try_load(ar, ser20::make_nvp("script_components", list)))
    {
        return;
    }

    if(!is_update)
    {
        obj.add_script_components(list.scripts);
        return;
    }

    // Live scripts were loaded in place; the document's scripts that matched none are new to
    // this instance.
    for(const auto& script : list.scripts)
    {
        if(script.pinned && list_ctx.find_live(script.slot) == nullptr)
        {
            obj.add_script_component(script);
        }
    }

    for(const auto& slot : list_ctx.removed_slots)
    {
        if(auto removed = obj.get_script_component_by_slot(slot); removed.pinned)
        {
            obj.remove_script_component(removed.pinned->get_object());
        }
    }
    if(!list_ctx.removed_slots.empty())
    {
        obj.process_pending_deletions();
    }
}
LOAD_INSTANTIATE(script_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(script_component, ser20::iarchive_binary_t);




auto script_slot_segment(const hpp::uuid& slot) -> std::string
{
    return "[" + hpp::to_string(slot) + "]";
}

auto parse_script_slot(hpp::string_view property_path) -> hpp::optional<hpp::uuid>
{
    if(!property_path.starts_with(SCRIPT_LIST_SEGMENT))
    {
        return std::nullopt;
    }
    const auto close = property_path.find(']', SCRIPT_LIST_SEGMENT.size());
    if(close == hpp::string_view::npos)
    {
        return std::nullopt;
    }
    return hpp::uuid::from_string(property_path.substr(SCRIPT_LIST_SEGMENT.size(), close - SCRIPT_LIST_SEGMENT.size()));
}

auto save_to_stream(std::ostream& stream, entt::const_handle e, const script_component::script_object& obj) -> bool
{
    bool pushed = push_save_context();
    auto& save_ctx = get_save_context();
    save_ctx.save_source = e;
    save_ctx.to_prefab = false;

    bool was_successful = false;
    try
    {
        ser20::oarchive_associative_t ar(stream);
        ar(ser20::make_nvp(SCRIPT_OBJECT_KEY, obj));
        was_successful = true;
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to save script component to stream: {}", e.what());
    }

    save_ctx.to_prefab = false;
    save_ctx.save_source = {};
    pop_save_context(pushed);
    return was_successful;
}
auto load_from_stream(std::istream& stream, entt::handle e, script_component::script_object& obj) -> bool
{
    bool pushed = push_load_context(*e.registry());

    bool was_successful = false;
    try
    {
        ser20::iarchive_associative_t ar(stream);
        ar(ser20::make_nvp(SCRIPT_OBJECT_KEY, obj));
        was_successful = true;
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to load script component from stream: {}", e.what());
    }
    pop_load_context(pushed);
    return was_successful;
}

auto save_script_values(entt::const_handle e, const script_component::script_object& script) -> std::string
{
    if(!script.pinned)
    {
        return {};
    }
    std::stringstream stream;
    const serialization::scoped_output_format format(serialization::output_format::compact);
    is_saving_script_values = true;
    const bool is_saved = save_to_stream(stream, e, script);
    is_saving_script_values = false;
    return is_saved ? stream.str() : std::string{};
}

auto load_script_values(const std::string& saved, entt::handle e, const script_component::script_object& script) -> bool
{
    if(!script.pinned || !e)
    {
        return false;
    }
    const bool pushed = push_load_context(*e.registry());
    script_list_load_context list_ctx;
    list_ctx.is_loading_live_script = true;
    list_ctx.is_loading_script_values = true;
    auto* previous_ctx = std::exchange(script_list_ctx, &list_ctx);
    bool is_loaded = false;
    try
    {
        std::istringstream stream(saved);
        ser20::iarchive_associative_t ar(stream);
        // The script's members lie in the node beside its type and slot.
        auto object = script.pinned->get_object();
        is_loaded = try_load(ar, ser20::make_nvp(SCRIPT_OBJECT_KEY, object));
    }
    catch(const std::exception& e)
    {
        APPLOG_ERROR("Failed to load script values from stream: {}", e.what());
    }
    script_list_ctx = previous_ctx;
    pop_load_context(pushed);
    if(is_loaded)
    {
        script_system::mark_for_validation(script);
    }
    return is_loaded;
}

auto save_members(ser20::oarchive_associative_t& ar, const char* name, const dotnet::object& object) -> bool
{
    // The save names no registry, so Entity members are written as links to nothing.
    const bool pushed = push_save_context();
    bool is_saved = false;
    try
    {
        is_member_owner_pending = true;
        ar(ser20::make_nvp(name, object));
        is_saved = true;
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("The members of {} were not saved. {}", object.get_type().get_fullname(), e.what());
    }
    is_member_owner_pending = false;
    pop_save_context(pushed);
    return is_saved;
}

auto load_members(ser20::iarchive_associative_t& ar, const char* name, dotnet::object& object) -> bool
{
    // The links of Entity members point at nothing, as they were saved: a registry of no scene reads them.
    entt::registry no_scene;
    const bool pushed = push_load_context(no_scene);
    bool is_loaded = false;
    try
    {
        is_member_owner_pending = true;
        ar(ser20::make_nvp(name, object));
        is_loaded = true;
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("The saved members of {} did not load. {}", object.get_type().get_fullname(), e.what());
    }
    is_member_owner_pending = false;
    pop_load_context(pushed);
    return is_loaded;
}

auto save_members_to_string(const dotnet::object& object) -> std::string
{
    std::ostringstream stream;
    bool is_saved = false;
    {
        ser20::oarchive_associative_t ar(stream);
        is_saved = save_members(ar, "members", object);
    }
    return is_saved ? stream.str() : std::string{};
}

auto load_members_from_string(const std::string& saved, dotnet::object& object) -> bool
{
    try
    {
        std::istringstream stream(saved);
        ser20::iarchive_associative_t ar(stream);
        return load_members(ar, "members", object);
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("The saved members of {} did not load. {}", object.get_type().get_fullname(), e.what());
        return false;
    }
}

auto replace_script(entt::handle e,
                    script_component& scripts,
                    const hpp::uuid& slot,
                    size_t index,
                    const std::string& saved) -> bool
{
    script_component::script_object loaded;
    std::stringstream stream(saved);
    if(!load_from_stream(stream, e, loaded) || loaded.pinned == nullptr)
    {
        return false;
    }
    if(auto current = scripts.get_script_component_by_slot(slot); current.pinned)
    {
        scripts.remove_script_component(current.pinned->get_object());
        scripts.process_pending_deletions();
    }
    loaded.slot = slot;
    scripts.insert_script_component(loaded, index);
    return true;
}

} // namespace unravel

