#pragma once

#include <engine/assets/asset_handle.h>
#include <engine/assets/asset_manager.h>

#include <dotnetpp/dotnetpp.h>
#include <uuid/generate_uuid.h>

namespace unravel
{

/// The uid a script's asset reference carries; nil for a null reference.
inline auto get_script_asset_uid(const dotnet::object& reference) -> hpp::uuid
{
    if(!reference.valid())
    {
        return {};
    }
    const auto uid_property = reference.get_type().get_property("uid");
    return uid_property.is_valid() ? dotnet::make_property_invoker<hpp::uuid>(uid_property).get_value(reference)
                                   : hpp::uuid{};
}

/// A new reference of `reference_type` that carries `uid`.
inline auto make_script_asset_reference(const dotnet::type& reference_type, const hpp::uuid& uid) -> dotnet::object
{
    auto reference = reference_type.new_instance();
    dotnet::make_property_invoker<hpp::uuid>(reference_type.get_property("uid")).set_value(reference, uid);
    return reference;
}

/**
 * @brief The asset a script's asset reference points at. A script holds an asset (Prefab, Texture,
 * AnimationClip, ...) as a managed object carrying the asset's uid; a null reference, or one whose
 * uid names no asset, gives an empty handle.
 */
template<typename T>
auto get_script_asset(asset_manager& assets, const dotnet::object& reference) -> asset_handle<T>
{
    const auto uid = get_script_asset_uid(reference);
    return uid.is_nil() ? asset_handle<T>{} : assets.get_asset<T>(uid);
}

/**
 * @brief Points a script member holding an asset reference (a field or property, read and written
 * through `member`) at `asset`. The member gets a new reference, or null for an empty handle: the one it holds may be
 * held by other scripts too, so it is never written. A member that points there already is left alone.
 */
template<typename T, typename Invoker>
void set_script_asset(dotnet::object& owner, const Invoker& member, const asset_handle<T>& asset)
{
    const auto uid = asset.uid();
    if(get_script_asset_uid(member.get_value(owner)) == uid)
    {
        return;
    }
    member.set_value(owner, uid.is_nil() ? dotnet::object{} : make_script_asset_reference(member.get_type(), uid));
}

} // namespace unravel
