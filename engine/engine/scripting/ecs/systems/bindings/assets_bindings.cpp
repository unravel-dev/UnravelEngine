#include "script_glue_common.h"
#include "script_bindings.h"
#include "asset_load_script_helpers.h"
#include "material_script_helpers.h"

#include "../script_interop.h"

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_manager.h>
#include <engine/audio/audio_clip.h>
#include <engine/ecs/prefab.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/physics_material.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material_instance.h>
#include <engine/rendering/mesh.h>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>
#include <engine/video/video_clip.h>
#include <graphics/texture.h>

#include <atomic>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>

namespace unravel
{
namespace
{

struct dotnet_asset
{
    virtual auto get_asset_uuid(const hpp::uuid& uid) const -> hpp::uuid = 0;
    virtual auto get_asset_uuid(const std::string& key) const -> hpp::uuid = 0;
    /// Starts a load of the asset for a script, kept until it is done, and returns its id.
    virtual auto load_async(const hpp::uuid& uid, asset_load_strategy strategy) const -> uint32_t = 0;
};

template<typename T>
struct dotnet_asset_impl : dotnet_asset
{
    auto load_async(const hpp::uuid& uid, asset_load_strategy strategy) const -> uint32_t override
    {
        auto& ctx = engine::context();
        auto& loader = ctx.get_cached<asset_loader>();
        auto load = loader.prepare(ctx.get_cached<asset_manager>().get_asset<T>(uid), uid, strategy);
        return loader.keep(std::move(load), asset_loader::keep_until::done);
    }

    auto get_asset_uuid(const hpp::uuid& uid) const -> hpp::uuid override
    {
        auto& ctx = engine::context();
        auto& am = ctx.get_cached<asset_manager>();

        auto asset = am.get_asset<T>(uid);
        return asset.uid();
    }

    auto get_asset_uuid(const std::string& key) const -> hpp::uuid override
    {
        auto& ctx = engine::context();
        auto& am = ctx.get_cached<asset_manager>();

        auto asset = am.get_asset<T>(key);
        return asset.uid();
    }
};

auto get_dotnet_asset(size_t type_hash) -> const dotnet_asset*
{
    // clang-format off
    static std::map<size_t, std::shared_ptr<dotnet_asset>> reg =
    {
        {dotnet::type::get_hash("Unravel.Core.Texture"),         std::make_shared<dotnet_asset_impl<gfx::texture>>()},
        {dotnet::type::get_hash("Unravel.Core.Material"),        std::make_shared<dotnet_asset_impl<material>>()},
        {dotnet::type::get_hash("Unravel.Core.Mesh"),            std::make_shared<dotnet_asset_impl<mesh>>()},
        {dotnet::type::get_hash("Unravel.Core.AnimationClip"),   std::make_shared<dotnet_asset_impl<animation_clip>>()},
        {dotnet::type::get_hash("Unravel.Core.Prefab"),          std::make_shared<dotnet_asset_impl<prefab>>()},
        {dotnet::type::get_hash("Unravel.Core.Scene"),           std::make_shared<dotnet_asset_impl<scene_prefab>>()},
        {dotnet::type::get_hash("Unravel.Core.PhysicsMaterial"), std::make_shared<dotnet_asset_impl<physics_material>>()},
        {dotnet::type::get_hash("Unravel.Core.Destructible"),    std::make_shared<dotnet_asset_impl<destructible>>()},
        {dotnet::type::get_hash("Unravel.Core.AnimationController"),
         std::make_shared<dotnet_asset_impl<animation_controller>>()},
        {dotnet::type::get_hash("Unravel.Core.AudioClip"),       std::make_shared<dotnet_asset_impl<audio_clip>>()},
        {dotnet::type::get_hash("Unravel.Core.VideoClip"),       std::make_shared<dotnet_asset_impl<video_clip>>()},
        {dotnet::type::get_hash("Unravel.Core.Font"),            std::make_shared<dotnet_asset_impl<font>>()},
        {dotnet::type::get_hash("Unravel.Core.VisualTree"),      std::make_shared<dotnet_asset_impl<ui_tree>>()},
        {dotnet::type::get_hash("Unravel.Core.StyleSheet"),      std::make_shared<dotnet_asset_impl<style_sheet>>()}
    };
    // clang-format on

    auto it = reg.find(type_hash);
    if(it != reg.end())
    {
        return it->second.get();
    }
    static const dotnet_asset* empty{};
    return empty;
};

auto internal_m2n_get_asset_by_uuid(const hpp::uuid& uid, const dotnet::type& type) -> hpp::uuid
{
    if(auto asset = get_dotnet_asset(type.get_hash()))
    {
        return asset->get_asset_uuid(uid);
    }

    return {};
}

auto internal_m2n_get_asset_by_key(const std::string& key, const dotnet::type& type) -> hpp::uuid
{
    if(auto asset = get_dotnet_asset(type.get_hash()))
    {
        return asset->get_asset_uuid(key);
    }

    return {};
}

/// The id of a failed load, for a script that asked to load a type no asset of the engine has.
auto keep_unknown_asset_type_load(const dotnet::type& type) -> uint32_t
{
    return engine::context().get_cached<asset_loader>().keep_failed(
        fmt::format("{} is not an asset type the engine loads, so nothing was loaded.", type.get_name()));
}

/// Assets.GetAssetAsync: starts the load of the asset GetAsset resolved and returns the id its AssetLoad holds.
auto internal_m2n_load_asset_async_uid(const hpp::uuid& uid, const dotnet::type& type, uint8_t strategy) -> uint32_t
{
    if(const auto* asset = get_dotnet_asset(type.get_hash()))
    {
        return asset->load_async(uid, to_asset_load_strategy(strategy));
    }
    return keep_unknown_asset_type_load(type);
}

void internal_m2n_asset_load_cancel(uint32_t id)
{
    engine::context().get_cached<asset_loader>().cancel_kept(id);
}

auto internal_m2n_asset_load_get_state(uint32_t id) -> uint8_t
{
    return uint8_t(engine::context().get_cached<asset_loader>().get_kept_state(id));
}

auto internal_m2n_asset_load_get_progress(uint32_t id) -> float
{
    return engine::context().get_cached<asset_loader>().get_kept_progress(id);
}

auto internal_m2n_asset_load_get_error(uint32_t id) -> std::string
{
    return engine::context().get_cached<asset_loader>().get_kept_error(id);
}

/// A shared material scripts edited, with its values from before the first edit.
struct shared_material_edit
{
    std::weak_ptr<graph_material> live;
    std::shared_ptr<const graph_material> original;
};

auto get_shared_material_edits() -> std::unordered_map<const material*, shared_material_edit>&
{
    static std::unordered_map<const material*, shared_material_edit> edits;
    return edits;
}

auto find_shared_material(const hpp::uuid& uid) -> material::sptr
{
    auto& am = engine::context().get_cached<asset_manager>();
    auto asset = am.get_asset<material>(uid);
    if(!asset)
    {
        return {};
    }
    auto shared = asset.get();
    return shared && !asset_handle<material>::is_empty(shared) ? shared : nullptr;
}

/// The shared material of @p uid as a graph material; null for another kind.
auto find_shared_graph(const hpp::uuid& uid) -> std::shared_ptr<graph_material>
{
    return safe_pointer_cast<graph_material>(find_shared_material(uid));
}

/// What the shared material draws a managed MaterialProperty with (its Standard parameter or texture).
auto get_shared_value(const hpp::uuid& uid, int32_t property) -> entt::meta_any
{
    const auto graph = find_shared_graph(uid);
    return graph ? get_script_material_value(*graph, property) : entt::meta_any{};
}

/// Changes the shared material for every renderer that uses it; restored when play stops.
void set_shared_value(const hpp::uuid& uid, int32_t property, const entt::meta_any& value)
{
    const auto graph = find_shared_graph(uid);
    if(!graph)
    {
        return;
    }
    remember_shared_material_edit(graph);
    if(!set_script_material_value(*graph, property, value))
    {
        warn_script_property_missing(engine::context().get_cached<asset_manager>().get_asset<material>(uid), *graph, property);
    }
}

auto internal_m2n_material_has_parameter(const hpp::uuid& uid, const std::string& name) -> bool
{
    const auto graph = find_shared_graph(uid);
    return graph && graph->find_parameter(name) != nullptr;
}

auto internal_m2n_material_get_parameter(const hpp::uuid& uid, const std::string& name) -> managed_vector4
{
    const auto graph = find_shared_graph(uid);
    const auto value = graph ? graph->get_parameter(name) : hpp::optional<math::vec4>{};
    return make_managed_vector4(value.value_or(math::vec4(0.0f)));
}

/// Changes a graph parameter for every renderer that uses the material; restored when play stops.
auto internal_m2n_material_set_parameter(const hpp::uuid& uid, const std::string& name, const managed_vector4& value) -> bool
{
    const auto graph = find_shared_graph(uid);
    if(!graph || graph->find_parameter(name) == nullptr)
    {
        return false;
    }
    remember_shared_material_edit(graph);
    return graph->set_parameter(name, make_vector4(value));
}

auto internal_m2n_material_has_texture_node(const hpp::uuid& uid, const std::string& name) -> bool
{
    const auto graph = find_shared_graph(uid);
    return graph && graph->find_texture(name) != nullptr;
}

auto internal_m2n_material_get_texture_by_name(const hpp::uuid& uid, const std::string& name) -> hpp::uuid
{
    const auto graph = find_shared_graph(uid);
    return graph ? graph->get_texture(name).uid() : hpp::uuid{};
}

/// Changes a graph texture node's texture for every renderer that uses the material; restored when play stops.
auto internal_m2n_material_set_texture_by_name(const hpp::uuid& uid, const std::string& name, const hpp::uuid& texture) -> bool
{
    const auto graph = find_shared_graph(uid);
    if(!graph || graph->find_texture(name) == nullptr)
    {
        return false;
    }
    remember_shared_material_edit(graph);
    return graph->set_texture(name, make_texture_value(texture).cast<texture_handle>());
}

void internal_m2n_material_set_color(const hpp::uuid& uid, int32_t property, const managed_color& value)
{
    set_shared_value(uid, property, make_color_value(value));
}

auto internal_m2n_material_get_color(const hpp::uuid& uid, int32_t property) -> managed_color
{
    return read_color_value(get_shared_value(uid, property));
}

void internal_m2n_material_set_float(const hpp::uuid& uid, int32_t property, float value)
{
    set_shared_value(uid, property, value);
}

auto internal_m2n_material_get_float(const hpp::uuid& uid, int32_t property) -> float
{
    return read_float_value(get_shared_value(uid, property));
}

void internal_m2n_material_set_vector(const hpp::uuid& uid, int32_t property, const managed_vector2& value)
{
    set_shared_value(uid, property, make_vector_value(value));
}

auto internal_m2n_material_get_vector(const hpp::uuid& uid, int32_t property) -> managed_vector2
{
    return read_vector_value(get_shared_value(uid, property));
}

void internal_m2n_material_set_texture(const hpp::uuid& uid, int32_t property, const hpp::uuid& texture)
{
    set_shared_value(uid, property, make_texture_value(texture));
}

auto internal_m2n_material_get_texture(const hpp::uuid& uid, int32_t property) -> hpp::uuid
{
    return read_texture_value(get_shared_value(uid, property));
}

void internal_m2n_material_set_mode(const hpp::uuid& /*uid*/, int32_t property, int32_t /*value*/)
{
    warn_script_mode_ignored(property);
}

auto internal_m2n_material_get_mode(const hpp::uuid& uid, int32_t property) -> int32_t
{
    return read_mode_value(get_shared_value(uid, property));
}

auto internal_m2n_material_get_blend_mode(const hpp::uuid& uid) -> int32_t
{
    const auto graph = find_shared_graph(uid);
    return graph ? int32_t(graph->get_blend_mode()) : int32_t(material_blend_mode::opaque);
}

auto internal_m2n_material_get_particle_use(const hpp::uuid& uid) -> bool
{
    const auto graph = find_shared_graph(uid);
    return graph && graph->is_particle_use();
}

auto internal_m2n_material_get_shading_model(const hpp::uuid& uid) -> int32_t
{
    const auto graph = find_shared_graph(uid);
    return graph ? int32_t(graph->get_shading_model()) : int32_t(material_shading_model::default_lit);
}

/// The clip with @p uid, loaded: the empty clip, of size and length 0, when there is none or its load failed.
auto get_loaded_video_clip(const hpp::uuid& uid) -> std::shared_ptr<const video_clip>
{
    return engine::context().get_cached<asset_manager>().try_get_asset<video_clip>(uid).get();
}

/// The physics material with @p uid, loaded: the empty material, with the default values, when there is none or its
/// load failed.
auto get_loaded_physics_material(const hpp::uuid& uid) -> std::shared_ptr<const physics_material>
{
    return engine::context().get_cached<asset_manager>().try_get_asset<physics_material>(uid).get();
}

auto internal_m2n_physics_material_get_fracture_strength(const hpp::uuid& uid) -> float
{
    const auto loaded = get_loaded_physics_material(uid);
    return loaded ? loaded->fracture_strength : physics_material{}.fracture_strength;
}

auto internal_m2n_physics_material_get_load_strength(const hpp::uuid& uid) -> float
{
    const auto loaded = get_loaded_physics_material(uid);
    return loaded ? loaded->load_strength : physics_material{}.load_strength;
}

auto internal_m2n_video_clip_get_length(const hpp::uuid& uid) -> double
{
    return get_video_duration_seconds(*get_loaded_video_clip(uid));
}

auto internal_m2n_video_clip_get_width(const hpp::uuid& uid) -> int32_t
{
    return int32_t(get_loaded_video_clip(uid)->width);
}

auto internal_m2n_video_clip_get_height(const hpp::uuid& uid) -> int32_t
{
    return int32_t(get_loaded_video_clip(uid)->height);
}

auto internal_m2n_audio_clip_get_length(const hpp::uuid& uid) -> float
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto asset = am.get_asset<audio_clip>(uid);

    if(asset.is_valid())
    {
        if(auto clip = asset.get())
        {
            float secs = clip->get_info().duration.count();
            return secs;
        }
    }

    return 0.0f;
}

auto internal_m2n_animation_clip_get_length(const hpp::uuid& uid) -> float
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto asset = am.get_asset<animation_clip>(uid);

    if(asset.is_valid())
    {
        if(auto clip = asset.get())
        {
            return clip->duration.count();
        }
    }

    return 0.0f;
}

auto internal_m2n_animation_clip_get_name(const hpp::uuid& uid) -> std::string
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto asset = am.get_asset<animation_clip>(uid);

    if(asset.is_valid())
    {
        if(auto clip = asset.get())
        {
            return clip->name;
        }
    }

    return {};
}

} // namespace

auto make_texture_value(const hpp::uuid& uid) -> entt::meta_any
{
    texture_handle texture;
    if(!uid.is_nil())
    {
        texture = engine::context().get_cached<asset_manager>().get_asset<gfx::texture>(uid);
    }
    return texture;
}

void remember_shared_material_edit(const std::shared_ptr<graph_material>& shared)
{
    auto& edits = get_shared_material_edits();
    if(edits.find(shared.get()) == edits.end())
    {
        edits.emplace(shared.get(), shared_material_edit{shared, std::make_shared<graph_material>(*shared)});
    }
}

void warn_script_property_missing(const asset_handle<material>& handle, const graph_material& mat, int32_t property)
{
    static std::mutex mutex;
    static std::set<std::pair<std::string, int32_t>> warned;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if(!warned.emplace(handle.id(), property).second)
        {
            return;
        }
    }
    const auto* standard = find_script_standard_property(property);
    const std::string name = standard != nullptr ? standard->name : get_material_property_key(property);
    const char* hint = is_material_graph_specular_workflow(mat.get_graph()) ? "The material is in the specular workflow: set its Specular Color and Glossiness, "
                                     "or its Specular Map, instead (SetVector and SetFloat by name)."
                                   : "Set the graph's own parameters by name instead (SetFloat, SetVector, SetTexture).";
    APPLOG_WARNING("A script set {} on the material {}, whose graph has no {}: nothing changed. {}", name, handle.id(), name, hint);
}

void warn_script_mode_ignored(int32_t property)
{
    static std::atomic<bool> is_alpha_mode_warned{false};
    static std::atomic<bool> is_cull_mode_warned{false};
    const bool is_cull = static_cast<material_property>(property) == material_property::cull_mode;
    auto& is_warned = is_cull ? is_cull_mode_warned : is_alpha_mode_warned;
    if(is_warned.exchange(true))
    {
        return;
    }
    APPLOG_WARNING("A script set a material's {}, which only reads: it is the material graph's {}. Edit the graph's "
                   "Surface Output instead.",
                   is_cull ? "cull mode" : "alpha mode",
                   is_cull ? "Two Sided and Cull Front Faces settings" : "coverage (its Opacity Mask and Translucent setting)");
}

void restore_shared_material_edits()
{
    auto& edits = get_shared_material_edits();
    for(const auto& [key, edit] : edits)
    {
        // In place: renderers and material instances keep referencing the same material.
        if(const auto live = edit.live.lock())
        {
            live->copy_values(*edit.original);
        }
    }
    edits.clear();
}

void register_assets_script_bindings()
{
    APPLOG_TRACE("{}", __func__);
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.Assets");
        reg.add_internal_call("internal_m2n_get_asset_by_uuid", script_internal_call(internal_m2n_get_asset_by_uuid));
        reg.add_internal_call("internal_m2n_get_asset_by_key", script_internal_call(internal_m2n_get_asset_by_key));
        reg.add_internal_call("internal_m2n_load_asset_async_uid",
                              script_internal_call(internal_m2n_load_asset_async_uid));
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.AssetLoad");
        reg.add_internal_call("internal_m2n_asset_load_cancel", script_internal_call(internal_m2n_asset_load_cancel));
        reg.add_internal_call("internal_m2n_asset_load_get_state",
                              script_internal_call(internal_m2n_asset_load_get_state));
        reg.add_internal_call("internal_m2n_asset_load_get_progress",
                              script_internal_call(internal_m2n_asset_load_get_progress));
        reg.add_internal_call("internal_m2n_asset_load_get_error",
                              script_internal_call(internal_m2n_asset_load_get_error));
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.Material");
        reg.add_internal_call("internal_m2n_material_set_color", script_internal_call(internal_m2n_material_set_color));
        reg.add_internal_call("internal_m2n_material_get_blend_mode", script_internal_call(internal_m2n_material_get_blend_mode));
        reg.add_internal_call("internal_m2n_material_get_particle_use", script_internal_call(internal_m2n_material_get_particle_use));
        reg.add_internal_call("internal_m2n_material_get_shading_model", script_internal_call(internal_m2n_material_get_shading_model));
        reg.add_internal_call("internal_m2n_material_get_color", script_internal_call(internal_m2n_material_get_color));
        reg.add_internal_call("internal_m2n_material_set_float", script_internal_call(internal_m2n_material_set_float));
        reg.add_internal_call("internal_m2n_material_get_float", script_internal_call(internal_m2n_material_get_float));
        reg.add_internal_call("internal_m2n_material_set_vector", script_internal_call(internal_m2n_material_set_vector));
        reg.add_internal_call("internal_m2n_material_get_vector", script_internal_call(internal_m2n_material_get_vector));
        reg.add_internal_call("internal_m2n_material_set_texture",
                              script_internal_call(internal_m2n_material_set_texture));
        reg.add_internal_call("internal_m2n_material_get_texture",
                              script_internal_call(internal_m2n_material_get_texture));
        reg.add_internal_call("internal_m2n_material_set_mode", script_internal_call(internal_m2n_material_set_mode));
        reg.add_internal_call("internal_m2n_material_get_mode", script_internal_call(internal_m2n_material_get_mode));
        reg.add_internal_call("internal_m2n_material_has_parameter", script_internal_call(internal_m2n_material_has_parameter));
        reg.add_internal_call("internal_m2n_material_get_parameter", script_internal_call(internal_m2n_material_get_parameter));
        reg.add_internal_call("internal_m2n_material_set_parameter", script_internal_call(internal_m2n_material_set_parameter));
        reg.add_internal_call("internal_m2n_material_has_texture_node",
                              script_internal_call(internal_m2n_material_has_texture_node));
        reg.add_internal_call("internal_m2n_material_get_texture_by_name",
                              script_internal_call(internal_m2n_material_get_texture_by_name));
        reg.add_internal_call("internal_m2n_material_set_texture_by_name",
                              script_internal_call(internal_m2n_material_set_texture_by_name));
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.PhysicsMaterial");
        reg.add_internal_call("internal_m2n_physics_material_get_fracture_strength",
                              script_internal_call(internal_m2n_physics_material_get_fracture_strength));
        reg.add_internal_call("internal_m2n_physics_material_get_load_strength",
                              script_internal_call(internal_m2n_physics_material_get_load_strength));
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.AudioClip");
        reg.add_internal_call("internal_m2n_audio_clip_get_length", script_internal_call(internal_m2n_audio_clip_get_length));

    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.VideoClip");
        reg.add_internal_call("internal_m2n_video_clip_get_length", script_internal_call(internal_m2n_video_clip_get_length));
        reg.add_internal_call("internal_m2n_video_clip_get_width", script_internal_call(internal_m2n_video_clip_get_width));
        reg.add_internal_call("internal_m2n_video_clip_get_height", script_internal_call(internal_m2n_video_clip_get_height));
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.AnimationClip");
        reg.add_internal_call("internal_m2n_animation_clip_get_length", script_internal_call(internal_m2n_animation_clip_get_length));
        reg.add_internal_call("internal_m2n_animation_clip_get_name", script_internal_call(internal_m2n_animation_clip_get_name));
    }
}

} // namespace unravel
