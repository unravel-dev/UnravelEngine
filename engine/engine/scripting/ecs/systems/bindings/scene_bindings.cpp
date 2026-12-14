// Scene + Entity bindings share one TU: Entity component helpers are used by Scene find APIs.
#include "script_glue_common.h"
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/rendering/ecs/components/wind_component.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene_load.h>
#include <engine/meta/ecs/components/all_components.h>
#include <seq/seq.h>

namespace unravel
{
namespace
{

/// Scene loads and unloads run from the script queue, after a recorded command has ended, so a record could not
/// take them back: while a scene observer records they are refused, with a C# exception. True when refused.
auto refuse_scene_load_while_recording() -> bool
{
    if(get_script_scene_observer() == nullptr)
    {
        return false;
    }
    dotnet::raise_exception("System",
                            "InvalidOperationException",
                            "Scenes cannot be loaded or unloaded while a command's changes are recorded.");
    return true;
}

/// The strategy a script passed. The C# side checks the value; a number past the last strategy reads the file only.
auto to_scene_load_strategy(uint8_t value) -> scene_load_strategy
{
    return value <= uint8_t(scene_load_strategy::all) ? scene_load_strategy(value) : scene_load_strategy::document;
}

/// Runs @p call on the scene from the script queue, behind any load or unload called before it: loads and unloads
/// apply in the order scripts call them.
void queue_scene_call(std::function<void(scene&)> call)
{
    auto delay = seq::delay(0ms);
    delay.on_end.connect(
        [call = std::move(call)]()
        {
            call(engine::context().get_cached<ecs>().get_scene());
        });
    seq::queue(delay, "script");
}

/// Starts preparing the scene a script names by key or by uid. A queued switch or add reads it once prepared, and
/// waits for what is still preparing then.
template<typename Id>
auto prepare_script_scene_load(const Id& id, uint8_t strategy) -> std::shared_ptr<scene_load>
{
    auto& ctx = engine::context();
    return ctx.get_cached<scene_loader>().prepare(ctx.get_cached<asset_manager>().get_asset<scene_prefab>(id),
                                                  to_scene_load_strategy(strategy));
}

/// Switches to the prepared scene on the script queue.
void queue_commit(const std::shared_ptr<scene_load>& load)
{
    queue_scene_call(
        [load](scene& target)
        {
            target.commit(*load);
        });
}

/// Loads the prepared scene into @p group on the script queue.
void queue_commit_additive(const std::shared_ptr<scene_load>& load, scene_group_id group)
{
    queue_scene_call(
        [load, group](scene& target)
        {
            target.commit_additive(*load, group);
        });
}

/// Scene.LoadScene: prepares the scene now and switches to it on the script queue.
template<typename Id>
void load_scene(const Id& id, uint8_t strategy)
{
    if(refuse_scene_load_while_recording())
    {
        return;
    }
    queue_commit(prepare_script_scene_load(id, strategy));
}

void internal_m2n_reload_scene()
{
    if(refuse_scene_load_while_recording())
    {
        return;
    }
    queue_scene_call(
        [](scene& target)
        {
            target.reload();
        });
}

/// Scene.LoadSceneAdditive: reserves the group and prepares the scene now, and loads it into the group on the script
/// queue.
template<typename Id>
auto load_scene_additive(const Id& id, uint8_t strategy) -> scene_group_id
{
    if(refuse_scene_load_while_recording())
    {
        return MAIN_SCENE_GROUP;
    }
    const scene_group_id group = engine::context().get_cached<ecs>().get_scene().reserve_scene_group();
    queue_commit_additive(prepare_script_scene_load(id, strategy), group);
    return group;
}

//------------------------------
// Scene Load
//------------------------------

/// Scene.LoadSceneAsync: prepares the scene and keeps the load for the script under the id the SceneLoad holds.
template<typename Id>
auto load_scene_async(const Id& id, uint8_t strategy) -> uint32_t
{
    return engine::context().get_cached<scene_loader>().keep(prepare_script_scene_load(id, strategy));
}

void warn_scene_load_committed_already()
{
    APPLOG_WARNING("This scene load was already switched to or added. Start a new load to load the scene once more.");
}

/// The load a SceneLoad names, when it can still be switched to or added; otherwise null, logged with the reason.
auto find_script_scene_load_to_commit(uint32_t id) -> std::shared_ptr<scene_load>
{
    auto& loader = engine::context().get_cached<scene_loader>();
    switch(loader.get_kept_state(id))
    {
        case scene_load_state::failed:
            APPLOG_ERROR("{}", loader.get_kept_error(id));
            return nullptr;
        case scene_load_state::committed:
            warn_scene_load_committed_already();
            return nullptr;
        case scene_load_state::cancelled:
            APPLOG_WARNING("The scene load was cancelled, or ended with the play that started it, so it cannot be "
                           "loaded.");
            return nullptr;
        default:
            return loader.find_kept(id);
    }
}

/// Runs @p action once the load is done; warns when the load has a switch or an add already. True when it runs.
auto when_done_or_warn(uint32_t id, std::function<void()> action) -> bool
{
    if(engine::context().get_cached<scene_loader>().when_done(id, std::move(action)))
    {
        return true;
    }
    warn_scene_load_committed_already();
    return false;
}

void internal_m2n_scene_load_switch(uint32_t id)
{
    if(refuse_scene_load_while_recording())
    {
        return;
    }
    auto load = find_script_scene_load_to_commit(id);
    if(load == nullptr)
    {
        return;
    }
    when_done_or_warn(id,
                      [load]()
                      {
                          queue_commit(load);
                      });
}

auto internal_m2n_scene_load_add(uint32_t id) -> scene_group_id
{
    if(refuse_scene_load_while_recording())
    {
        return MAIN_SCENE_GROUP;
    }
    auto load = find_script_scene_load_to_commit(id);
    if(load == nullptr)
    {
        return MAIN_SCENE_GROUP;
    }
    const scene_group_id group = engine::context().get_cached<ecs>().get_scene().reserve_scene_group();
    const bool is_queued = when_done_or_warn(id,
                                             [load, group]()
                                             {
                                                 queue_commit_additive(load, group);
                                             });
    return is_queued ? group : MAIN_SCENE_GROUP;
}

void internal_m2n_scene_load_cancel(uint32_t id)
{
    engine::context().get_cached<scene_loader>().cancel_kept(id);
}

auto internal_m2n_scene_load_get_state(uint32_t id) -> uint8_t
{
    return uint8_t(engine::context().get_cached<scene_loader>().get_kept_state(id));
}

auto internal_m2n_scene_load_get_progress(uint32_t id) -> float
{
    return engine::context().get_cached<scene_loader>().get_kept_progress(id);
}

auto internal_m2n_scene_load_get_error(uint32_t id) -> std::string
{
    return engine::context().get_cached<scene_loader>().get_kept_error(id);
}

void internal_m2n_unload_scene(scene_group_id group)
{
    if(refuse_scene_load_while_recording())
    {
        return;
    }
    if(group < FIRST_ADDITIVE_SCENE_GROUP)
    {
        APPLOG_WARNING("Only a scene loaded with Scene.LoadSceneAdditive can be unloaded.");
        return;
    }
    queue_scene_call(
        [group](scene& target)
        {
            target.unload_group(group);
        });
}

auto internal_m2n_dont_destroy_on_load(entt::entity id) -> bool
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return false;
    }
    return scene::make_persistent(e);
}

void internal_m2n_create_scene(const dotnet::object& this_ptr)
{
    dotnet::ignore(this_ptr);
}

void internal_m2n_destroy_scene(const dotnet::object& this_ptr)
{
    dotnet::ignore(this_ptr);
}

auto internal_m2n_create_entity(const std::string& tag) -> entt::entity
{
    auto e = get_script_scene().create_entity(tag);

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_uid(const hpp::uuid& uid) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(uid);
    auto e = get_script_scene().instantiate(pfb);

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_key(const std::string& key) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(key);
    auto e = get_script_scene().instantiate(pfb);

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_uid_with_parent(const hpp::uuid& uid, entt::entity parent) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(uid);
    auto parent_handle = get_entity_from_id(parent);
    auto e = get_script_scene().instantiate(pfb, parent_handle);

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_key_with_parent(const std::string& key, entt::entity parent) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(key);
    auto parent_handle = get_entity_from_id(parent);
    auto e = get_script_scene().instantiate(pfb, parent_handle);

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_uid_with_position(const hpp::uuid& uid, const math::vec3& position) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(uid);
    auto e = get_script_scene().instantiate(pfb);

    if(auto comp = e.try_get<transform_component>())
    {
        comp->set_position_global(position);
    }

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_key_with_position(const std::string& key, const math::vec3& position) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(key);
    auto e = get_script_scene().instantiate(pfb);

    if(auto comp = e.try_get<transform_component>())
    {
        comp->set_position_global(position);
    }

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_uid_with_position_parent(const hpp::uuid& uid,
                                                                      const math::vec3& position,
                                                                      entt::entity parent) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(uid);
    auto parent_handle = get_entity_from_id(parent);
    auto e = get_script_scene().instantiate(pfb, parent_handle);

    if(auto comp = e.try_get<transform_component>())
    {
        comp->set_position_global(position);
    }

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_key_with_position_parent(const std::string& key,
                                                                       const math::vec3& position,
                                                                       entt::entity parent) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(key);
    auto parent_handle = get_entity_from_id(parent);
    auto e = get_script_scene().instantiate(pfb, parent_handle);

    if(auto comp = e.try_get<transform_component>())
    {
        comp->set_position_global(position);
    }

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_uid_with_position_rotation_parent(const hpp::uuid& uid,
                                                                               const math::vec3& position,
                                                                               const math::quat& rotation,
                                                                               entt::entity parent) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(uid);
    auto parent_handle = get_entity_from_id(parent);
    auto e = get_script_scene().instantiate(pfb, parent_handle);

    if(auto comp = e.try_get<transform_component>())
    {
        comp->set_position_global(position);
        comp->set_rotation_global(rotation);
    }

    return e.entity();
}

auto internal_m2n_create_entity_from_prefab_key_with_position_rotation_parent(const std::string& key,
                                                                                const math::vec3& position,
                                                                                const math::quat& rotation,
                                                                                entt::entity parent) -> entt::entity
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    auto pfb = am.get_asset<prefab>(key);
    auto parent_handle = get_entity_from_id(parent);
    auto e = get_script_scene().instantiate(pfb, parent_handle);

    if(auto comp = e.try_get<transform_component>())
    {
        comp->set_position_global(position);
        comp->set_rotation_global(rotation);
    }

    return e.entity();
}

auto internal_m2n_clone_entity(entt::entity id) -> entt::entity
{
    auto e = get_entity_from_id(id);
    if(e)
    {
        auto cloned = get_script_scene().clone_entity(e);
        return cloned.entity();
    }

    entt::handle invalid;
    return invalid.entity();
}

auto internal_m2n_destroy_entity_immediate(entt::entity id) -> bool
{
    auto e = get_entity_from_id(id);
    if(e)
    {
        auto* observer = get_script_scene_observer();
        if(observer == nullptr || !observer->destroy_entity(e))
        {
            scene::destroy_entity(e);
        }
        return true;
    }
    return false;
}

auto internal_m2n_destroy_entity(entt::entity id, float seconds) -> bool
{
    // A destroy on the script queue would come after a recorded command has ended: while one records it is now.
    if(get_script_scene_observer() != nullptr)
    {
        if(seconds > 0.0f)
        {
            APPLOG_WARNING(
                "An entity destroyed with a delay while a command's changes are recorded is destroyed at once.");
        }
        return internal_m2n_destroy_entity_immediate(id);
    }

    seconds = std::max(0.0f, seconds);

    delta_t secs(seconds);
    auto dur = std::chrono::duration_cast<seq::duration_t>(secs);

    auto delay = seq::delay(dur);
    delay.on_end.connect(
        [id]()
        {
            internal_m2n_destroy_entity_immediate(id);
        });

    seq::queue(delay, "script");

    return true;
}

auto internal_m2n_is_entity_valid(entt::entity id) -> bool
{
    auto e = get_entity_from_id(id);
    bool valid = e.valid();
    return valid;
}

auto internal_m2n_find_entity_by_name(const std::string& name) -> entt::entity
{
    auto& scn = get_script_scene();
    auto& registry = *scn.registry;

    auto view = registry.view<tag_component>();

    for(const auto& e : view)
    {
        if(registry.get<tag_component>(e).name == name)
        {
            return e;
        }
    }

    const entt::handle invalid;
    return invalid.entity();
}

auto internal_m2n_find_entities_by_name(const std::string& name) -> hpp::small_vector<entt::entity>
{
    auto& scn = get_script_scene();
    auto& registry = *scn.registry;

    auto view = registry.view<tag_component>();

    hpp::small_vector<entt::entity> result;
    for(const auto& e : view)
    {
        if(registry.get<tag_component>(e).name == name)
        {
            result.emplace_back(e);
        }
    }

    return result;
}

auto internal_m2n_find_entity_by_tag(const std::string& tag) -> entt::entity
{
    auto& scn = get_script_scene();
    auto& registry = *scn.registry;

    auto view = registry.view<tag_component>();

    for(const auto& e : view)
    {
        if(registry.get<tag_component>(e).tag == tag)
        {
            return e;
        }
    }

    const entt::handle invalid;
    return invalid.entity();
}

auto internal_m2n_find_entities_by_tag(const std::string& tag) -> hpp::small_vector<entt::entity>
{
    auto& scn = get_script_scene();
    auto& registry = *scn.registry;

    auto view = registry.view<tag_component>();

    hpp::small_vector<entt::entity> result;
    for(const auto& e : view)
    {
        if(registry.get<tag_component>(e).tag == tag)
        {
            result.emplace_back(e);
        }
    }

    return result;
}

struct native_comp_lut
{
    auto is_valid() const -> bool
    {
        return add_native != nullptr;
    }
    std::function<bool(size_t type_hash, entt::handle e)> add_native;
    std::function<bool(size_t type_hash, entt::handle e)> has_native;
    std::function<bool(size_t type_hash, entt::handle e)> remove_native;

    static auto get_registry() -> std::unordered_map<size_t, native_comp_lut>&
    {
        static std::unordered_map<size_t, native_comp_lut> lut;
        return lut;
    }

    static auto get_action_table(size_t type_hash) -> const native_comp_lut&
    {
        const auto& registry = get_registry();
        auto it = registry.find(type_hash);
        if(it != registry.end())
        {
            return it->second;
        }

        static const native_comp_lut empty;
        return empty;
    }

    template<typename T>
    static auto register_native_component(const std::string& name)
    {
        size_t hash = dotnet::type::get_hash(name);
        native_comp_lut lut;
        lut.add_native = [hash](size_t type_hash, entt::handle e)
        {
            if(type_hash == hash)
            {
                auto& native = e.get_or_emplace<T>();
                return true;
            }

            return false;
        };

        lut.has_native = [hash](size_t type_hash, entt::handle e)
        {
            if(type_hash == hash)
            {
                return e.all_of<T>();
            }

            return false;
        };

        lut.remove_native = [hash](size_t type_hash, entt::handle e)
        {
            if(type_hash == hash)
            {
                return e.remove<T>() > 0;
            }

            return false;
        };

        get_registry()[hash] = lut;
    }
};

int register_componetns = []()
{
    native_comp_lut::register_native_component<transform_component>("Unravel.Core.TransformComponent");
    native_comp_lut::register_native_component<id_component>("Unravel.Core.IdComponent");
    native_comp_lut::register_native_component<model_component>("Unravel.Core.ModelComponent");
    native_comp_lut::register_native_component<camera_component>("Unravel.Core.CameraComponent");
    native_comp_lut::register_native_component<terrain_component>("Unravel.Core.TerrainComponent");
    native_comp_lut::register_native_component<wind_component>("Unravel.Core.WindComponent");
    native_comp_lut::register_native_component<foliage_component>("Unravel.Core.FoliageComponent");
    native_comp_lut::register_native_component<light_component>("Unravel.Core.LightComponent");
    native_comp_lut::register_native_component<skylight_component>("Unravel.Core.SkylightComponent");
    native_comp_lut::register_native_component<reflection_probe_component>("Unravel.Core.ReflectionProbeComponent");
    native_comp_lut::register_native_component<physics_component>("Unravel.Core.PhysicsComponent");
    native_comp_lut::register_native_component<animation_component>("Unravel.Core.AnimationComponent");
    native_comp_lut::register_native_component<audio_listener_component>("Unravel.Core.AudioListenerComponent");
    native_comp_lut::register_native_component<audio_source_component>("Unravel.Core.AudioSourceComponent");
    native_comp_lut::register_native_component<bone_component>("Unravel.Core.BoneComponent");
    native_comp_lut::register_native_component<submesh_component>("Unravel.Core.SubmeshComponent");
    native_comp_lut::register_native_component<text_component>("Unravel.Core.TextComponent");
    native_comp_lut::register_native_component<particle_emitter_component>("Unravel.Core.ParticleEmitterComponent");
    native_comp_lut::register_native_component<ui_document_component>("Unravel.Core.UIDocumentComponent");
    native_comp_lut::register_native_component<character_controller_component>("Unravel.Core.CharacterControllerComponent");
    native_comp_lut::register_native_component<nav_agent_component>("Unravel.Core.NavAgentComponent");
    native_comp_lut::register_native_component<nav_obstacle_component>("Unravel.Core.NavObstacleComponent");
    native_comp_lut::register_native_component<nav_link_component>("Unravel.Core.NavLinkComponent");
    native_comp_lut::register_native_component<nav_build_around_component>("Unravel.Core.NavBuildAroundComponent");
    native_comp_lut::register_native_component<volume_component>("Unravel.Core.VolumeComponent");
    native_comp_lut::register_native_component<decal_component>("Unravel.Core.DecalComponent");
    native_comp_lut::register_native_component<line_component>("Unravel.Core.LineComponent");
    native_comp_lut::register_native_component<trail_component>("Unravel.Core.TrailComponent");
    native_comp_lut::register_native_component<post_process_material_component>("Unravel.Core.PostProcessMaterialComponent");
    native_comp_lut::register_native_component<two_bone_ik_component>("Unravel.Core.TwoBoneIKComponent");
    native_comp_lut::register_native_component<chain_ik_component>("Unravel.Core.ChainIKComponent");
    native_comp_lut::register_native_component<look_at_ik_component>("Unravel.Core.LookAtIKComponent");
    native_comp_lut::register_native_component<foot_ik_component>("Unravel.Core.FootIKComponent");
    native_comp_lut::register_native_component<spring_bone_component>("Unravel.Core.SpringBoneComponent");
    native_comp_lut::register_native_component<joint_component>("Unravel.Core.JointComponent");
    native_comp_lut::register_native_component<ragdoll_component>("Unravel.Core.RagdollComponent");

    return 0;
}();

auto internal_add_native_component(const dotnet::type& type, entt::handle e, script_component& script_comp)
    -> dotnet::object
{
    // TODO OPTIMIZE

    const auto& type_hash = type.get_hash();
    bool add = false;

    const auto& lut = native_comp_lut::get_action_table(type_hash);
    if(lut.is_valid())
    {
        add = lut.add_native(type_hash, e);
    }

    if(add)
    {
        auto comp = script_comp.get_native_component(type);

        if(!comp.pinned)
        {
            comp = script_comp.add_native_component(type);
        }
        return comp.pinned->get_object();
    }

    return {};
}

auto internal_get_native_component_impl(const dotnet::type& type,
                                        entt::handle e,
                                        script_component& script_comp,
                                        bool exists) -> dotnet::object
{
    auto comp = script_comp.get_native_component(type);
    if(exists)
    {
        if(!comp.pinned)
        {
            comp = script_comp.add_native_component(type);
        }
        return comp.pinned->get_object();
    }

    if(comp.pinned)
    {
        script_comp.remove_native_component(comp.pinned->get_object());
    }

    return {};
}

auto internal_get_native_component(const dotnet::type& type, entt::handle e, script_component& script_comp)
    -> dotnet::object
{
    const auto& type_hash = type.get_hash();

    // TODO OPTIMIZE
    bool native = false;
    bool has = false;

    const auto& lut = native_comp_lut::get_action_table(type_hash);
    if(lut.is_valid())
    {
        has = lut.has_native(type_hash, e);
        native = true;
    }

    if(native)
    {
        return internal_get_native_component_impl(type, e, script_comp, has);
    }

    return {};
}

auto internal_remove_native_component(const dotnet::object& obj, entt::handle e, script_component& script_comp)
    -> bool
{
    const auto& type = obj.get_type();
    const auto& type_hash = type.get_hash();

    // TODO OPTIMIZE

    bool removed = false;
    const auto& lut = native_comp_lut::get_action_table(type_hash);
    if(lut.is_valid())
    {
        removed = lut.remove_native(type_hash, e);
    }

    if(removed)
    {
        return script_comp.remove_native_component(obj);
    }

    return false;
}

auto internal_remove_native_component(const dotnet::type& type, entt::handle e, script_component& script_comp)
    -> bool
{
    const auto& type_hash = type.get_hash();

    // TODO OPTIMIZE

    bool removed = false;
    const auto& lut = native_comp_lut::get_action_table(type_hash);
    if(lut.is_valid())
    {
        removed = lut.remove_native(type_hash, e);
    }

    if(removed)
    {
        return script_comp.remove_native_component(type);
    }

    return false;
}

auto internal_m2n_add_component(entt::entity id, const dotnet::type& type) -> dotnet::object
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return {};
    }
    auto& script_comp = e.get_or_emplace<script_component>();

    if(auto native_comp = internal_add_native_component(type, e, script_comp))
    {
        return native_comp;
    }

    auto component = script_comp.add_script_component(type);
    return component.pinned->get_object();
}

auto internal_m2n_get_component(entt::entity id, const dotnet::type& type) -> dotnet::object
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return {};
    }

    auto& script_comp = e.get_or_emplace<script_component>();

    if(auto native_comp = internal_get_native_component(type, e, script_comp))
    {
        return native_comp;
    }

    auto component = script_comp.get_script_component(type);

    if(component.pinned)
    {
        // Validate the object is still valid before returning
        // Even with pinned handles, objects can be finalized or corrupted
        if(!component.is_marked_for_destroy())
        {
            return component.pinned->get_object();
        }
    }

    return {};
}


auto internal_m2n_get_components_impl(entt::entity id, const dotnet::type& type) -> std::vector<dotnet::object>
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return {};
    }

    auto& script_comp = e.get_or_emplace<script_component>();

    if(auto native_comp = internal_get_native_component(type, e, script_comp))
    {
        return {native_comp};
    }

    return script_comp.get_script_components(type);
}

auto internal_m2n_get_components(entt::entity id, const dotnet::type& type) -> dotnet::array<dotnet::object>
{
    auto components = internal_m2n_get_components_impl(id, type);
    return dotnet::array<dotnet::object>(components, type);
}

/// The first component of `type` on the entity or anywhere below it, depth first (a character's
/// bones sit several levels down).
auto internal_m2n_get_component_in_children(entt::entity id, const dotnet::type& type) -> dotnet::object
{
    auto comp = internal_m2n_get_component(id, type);
    if(comp.valid())
    {
        return comp;
    }
    if(auto transform = safe_get_component<transform_component>(id))
    {
        for(const auto& child : transform->get_children())
        {
            if(auto result = internal_m2n_get_component_in_children(child, type))
            {
                return result;
            }
        }
    }

    return {};
}

/// Appends the components of `type` on the entity and everything below it, depth first.
void collect_components_in_children(entt::entity id, const dotnet::type& type, std::vector<dotnet::object>& components)
{
    auto own = internal_m2n_get_components_impl(id, type);
    std::move(own.begin(), own.end(), std::back_inserter(components));
    if(auto transform = safe_get_component<transform_component>(id))
    {
        for(const auto& child : transform->get_children())
        {
            collect_components_in_children(child, type, components);
        }
    }
}

auto internal_m2n_get_components_in_children(entt::entity id, const dotnet::type& type)
    -> dotnet::array<dotnet::object>
{
    std::vector<dotnet::object> components;
    collect_components_in_children(id, type, components);
    return dotnet::array<dotnet::object>(components, type);
}

auto internal_m2n_get_transform_component(entt::entity id, const dotnet::type& type) -> dotnet::object
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return {};
    }

    auto& script_comp = e.get_or_emplace<script_component>();
    return internal_get_native_component_impl(type, e, script_comp, true);
}

auto internal_m2n_get_name(entt::entity id) -> const std::string&
{
    if(auto comp = safe_get_component<tag_component>(id))
    {
        return comp->name;
    }

    static const std::string empty;
    return empty;
}

void internal_m2n_set_name(entt::entity id, const std::string& name)
{
    if(auto comp = safe_get_component<tag_component>(id))
    {
        comp->name = name;
    }
}

auto internal_m2n_get_tag(entt::entity id) -> const std::string&
{
    if(auto comp = safe_get_component<tag_component>(id))
    {
        return comp->tag;
    }

    static const std::string empty;
    return empty;
}

void internal_m2n_set_tag(entt::entity id, const std::string& tag)
{
    if(auto comp = safe_get_component<tag_component>(id))
    {
        comp->tag = tag;
    }
}

auto internal_m2n_get_layers(entt::entity id) -> int
{
    if(auto comp = safe_get_component<layer_component>(id))
    {
        return comp->layers.mask;
    }

    return layer_reserved::nothing_layer;
}

void internal_m2n_set_layers(entt::entity id, int mask)
{
    if(auto comp = safe_get_component<layer_component>(id))
    {
        comp->layers.mask = mask;
    }
}

auto internal_m2n_get_active_global(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<transform_component>(id))
    {
        return comp->is_active_global();
    }

    return false;
}

auto internal_m2n_get_active_local(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<transform_component>(id))
    {
        return comp->is_active();
    }

    return false;
}

void internal_m2n_set_active_local(entt::entity id, bool active)
{
    if(auto comp = safe_get_component<transform_component>(id))
    {
        comp->set_active(active);
    }
}

auto internal_m2n_has_component(entt::entity id, const dotnet::type& type) -> bool
{
    auto comp = internal_m2n_get_component(id, type);

    return comp.valid();
}

auto internal_m2n_find_entities_with_component(const dotnet::type& component_type) -> hpp::small_vector<entt::entity>
{
    auto& scn = get_script_scene();
    auto& registry = *scn.registry;

    hpp::small_vector<entt::entity> result;
    
    // Iterate through all entities using the storage directly
    for(auto [entity] : registry.storage<entt::entity>().each())
    {
        if(registry.valid(entity))
        {
            // Check if entity has the component using the same logic as internal_m2n_has_component
            auto comp = internal_m2n_get_component(entity, component_type);
            if(comp.valid())
            {
                result.emplace_back(entity);
            }
        }
    }

    return result;
}

auto internal_m2n_find_entities_with_components(const std::vector<dotnet::type>& component_types) -> hpp::small_vector<entt::entity>
{
    auto& scn = get_script_scene();
    auto& registry = *scn.registry;

    hpp::small_vector<entt::entity> result;
    
    if(component_types.empty())
    {
        return result;
    }
    
    // Iterate through all entities using the storage directly
    for(auto [entity] : registry.storage<entt::entity>().each())
    {
        if(registry.valid(entity))
        {
            bool has_all_components = true;
            
            // Check if entity has all required components
            for(const auto& component_type : component_types)
            {
                auto comp = internal_m2n_get_component(entity, component_type);
                if(!comp.valid())
                {
                    has_all_components = false;
                    break;
                }
            }
            
            if(has_all_components)
            {
                result.emplace_back(entity);
            }
        }
    }

    return result;
}

auto internal_m2n_remove_component_instance(entt::entity id, const dotnet::object& comp) -> bool
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return false;
    }
    auto& script_comp = e.get_or_emplace<script_component>();

    if(internal_remove_native_component(comp, e, script_comp))
    {
        return true;
    }

    return script_comp.remove_script_component(comp);
}

auto internal_m2n_remove_component_instance_delay(entt::entity id, const dotnet::object& comp, float seconds_delay)
    -> bool
{
    delta_t secs(seconds_delay);
    auto dur = std::chrono::duration_cast<seq::duration_t>(secs);

    auto delay = seq::delay(dur);
    delay.on_end.connect(
        [id, comp]()
        {
            internal_m2n_remove_component_instance(id, comp);
        });

    seq::start(delay, "script");

    return true;
}

auto internal_m2n_remove_component(entt::entity id, const dotnet::type& type) -> bool
{
    auto e = get_entity_from_id(id);
    if(!e)
    {
        raise_invalid_entity_exception();
        return false;
    }
    auto& script_comp = e.get_or_emplace<script_component>();

    if(internal_remove_native_component(type, e, script_comp))
    {
        return true;
    }

    return script_comp.remove_script_component(type);
}

auto internal_m2n_remove_component_delay(entt::entity id, const dotnet::type& type, float seconds_delay) -> bool
{
    delta_t secs(seconds_delay);
    auto dur = std::chrono::duration_cast<seq::duration_t>(secs);

    auto delay = seq::delay(dur);
    delay.on_end.connect(
        [id, type]()
        {
            internal_m2n_remove_component(id, type);
        });

    seq::start(delay, "script");

    return true;
}

//-------------------------------------------------------------------------
/*

  _      ____   _____
 | |    / __ \ / ____|
 | |   | |  | | |  __
 | |   | |  | | | |_ |
 | |___| |__| | |__| |
 |______\____/ \_____|


*/
//-------------------------------------------------------------------------

} // namespace

void register_scene_script_bindings()
{
    APPLOG_TRACE("{}", __func__);

    auto reg = dotnet::internal_call_registry("Unravel.Core.Scene");
    reg.add_internal_call("internal_m2n_load_scene", script_internal_call(load_scene<std::string>));
    reg.add_internal_call("internal_m2n_load_scene_uid", script_internal_call(load_scene<hpp::uuid>));
    reg.add_internal_call("internal_m2n_reload_scene", script_internal_call(internal_m2n_reload_scene));
    reg.add_internal_call("internal_m2n_load_scene_additive", script_internal_call(load_scene_additive<std::string>));
    reg.add_internal_call("internal_m2n_load_scene_additive_uid",
                            script_internal_call(load_scene_additive<hpp::uuid>));
    reg.add_internal_call("internal_m2n_unload_scene", script_internal_call(internal_m2n_unload_scene));
    reg.add_internal_call("internal_m2n_load_scene_async", script_internal_call(load_scene_async<std::string>));
    reg.add_internal_call("internal_m2n_load_scene_async_uid", script_internal_call(load_scene_async<hpp::uuid>));
    reg.add_internal_call("internal_m2n_dont_destroy_on_load", script_internal_call(internal_m2n_dont_destroy_on_load));
    reg.add_internal_call("internal_m2n_create_scene", script_internal_call(internal_m2n_create_scene));
    reg.add_internal_call("internal_m2n_destroy_scene", script_internal_call(internal_m2n_destroy_scene));
    reg.add_internal_call("internal_m2n_create_entity", script_internal_call(internal_m2n_create_entity));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_uid",
                            script_internal_call(internal_m2n_create_entity_from_prefab_uid));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_key",
                            script_internal_call(internal_m2n_create_entity_from_prefab_key));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_uid_with_parent",
                            script_internal_call(internal_m2n_create_entity_from_prefab_uid_with_parent));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_key_with_parent",
                            script_internal_call(internal_m2n_create_entity_from_prefab_key_with_parent));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_uid_with_position",
                            script_internal_call(internal_m2n_create_entity_from_prefab_uid_with_position));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_key_with_position",
                            script_internal_call(internal_m2n_create_entity_from_prefab_key_with_position));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_uid_with_position_parent",
                            script_internal_call(internal_m2n_create_entity_from_prefab_uid_with_position_parent));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_key_with_position_parent",
                            script_internal_call(internal_m2n_create_entity_from_prefab_key_with_position_parent));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_uid_with_position_rotation_parent",
                            script_internal_call(internal_m2n_create_entity_from_prefab_uid_with_position_rotation_parent));
    reg.add_internal_call("internal_m2n_create_entity_from_prefab_key_with_position_rotation_parent",
                            script_internal_call(internal_m2n_create_entity_from_prefab_key_with_position_rotation_parent));
    reg.add_internal_call("internal_m2n_clone_entity", script_internal_call(internal_m2n_clone_entity));
    reg.add_internal_call("internal_m2n_destroy_entity", script_internal_call(internal_m2n_destroy_entity));
    reg.add_internal_call("internal_m2n_destroy_entity_immediate",
                            script_internal_call(internal_m2n_destroy_entity_immediate));

    reg.add_internal_call("internal_m2n_is_entity_valid", script_internal_call(internal_m2n_is_entity_valid));
    reg.add_internal_call("internal_m2n_find_entity_by_name", script_internal_call(internal_m2n_find_entity_by_name));
    reg.add_internal_call("internal_m2n_find_entities_by_name", script_internal_call(internal_m2n_find_entities_by_name));
    reg.add_internal_call("internal_m2n_find_entity_by_tag", script_internal_call(internal_m2n_find_entity_by_tag));
    reg.add_internal_call("internal_m2n_find_entities_by_tag", script_internal_call(internal_m2n_find_entities_by_tag));
    reg.add_internal_call("internal_m2n_find_entities_with_component", script_internal_call(internal_m2n_find_entities_with_component));
    reg.add_internal_call("internal_m2n_find_entities_with_components", script_internal_call(internal_m2n_find_entities_with_components));

    auto load_reg = dotnet::internal_call_registry("Unravel.Core.SceneLoad");
    load_reg.add_internal_call("internal_m2n_scene_load_switch", script_internal_call(internal_m2n_scene_load_switch));
    load_reg.add_internal_call("internal_m2n_scene_load_add", script_internal_call(internal_m2n_scene_load_add));
    load_reg.add_internal_call("internal_m2n_scene_load_cancel", script_internal_call(internal_m2n_scene_load_cancel));
    load_reg.add_internal_call("internal_m2n_scene_load_get_state",
                               script_internal_call(internal_m2n_scene_load_get_state));
    load_reg.add_internal_call("internal_m2n_scene_load_get_progress",
                               script_internal_call(internal_m2n_scene_load_get_progress));
    load_reg.add_internal_call("internal_m2n_scene_load_get_error",
                               script_internal_call(internal_m2n_scene_load_get_error));
}

void register_entity_script_bindings()
{
    APPLOG_TRACE("{}", __func__);

    auto reg = dotnet::internal_call_registry("Unravel.Core.Entity");
    reg.add_internal_call("internal_m2n_add_component", script_internal_call(internal_m2n_add_component));
    reg.add_internal_call("internal_m2n_get_component", script_internal_call(internal_m2n_get_component));
    reg.add_internal_call("internal_m2n_get_component_in_children",
                            script_internal_call(internal_m2n_get_component_in_children));
    reg.add_internal_call("internal_m2n_has_component", script_internal_call(internal_m2n_has_component));
    reg.add_internal_call("internal_m2n_get_components", script_internal_call(internal_m2n_get_components));
    reg.add_internal_call("internal_m2n_get_components_in_children",
                            script_internal_call(internal_m2n_get_components_in_children));

    reg.add_internal_call("internal_m2n_remove_component_instance",
                            script_internal_call(internal_m2n_remove_component_instance));
    reg.add_internal_call("internal_m2n_remove_component_instance_delay",
                            script_internal_call(internal_m2n_remove_component_instance_delay));

    reg.add_internal_call("internal_m2n_remove_component", script_internal_call(internal_m2n_remove_component));
    reg.add_internal_call("internal_m2n_remove_component_delay",
                            script_internal_call(internal_m2n_remove_component_delay));

    reg.add_internal_call("internal_m2n_get_transform_component",
                            script_internal_call(internal_m2n_get_transform_component));
    reg.add_internal_call("internal_m2n_get_name", script_internal_call(internal_m2n_get_name));
    reg.add_internal_call("internal_m2n_set_name", script_internal_call(internal_m2n_set_name));
    reg.add_internal_call("internal_m2n_get_tag", script_internal_call(internal_m2n_get_tag));
    reg.add_internal_call("internal_m2n_set_tag", script_internal_call(internal_m2n_set_tag));
    reg.add_internal_call("internal_m2n_get_layers", script_internal_call(internal_m2n_get_layers));
    reg.add_internal_call("internal_m2n_set_layers", script_internal_call(internal_m2n_set_layers));

    reg.add_internal_call("internal_m2n_get_active_global", script_internal_call(internal_m2n_get_active_global));
    reg.add_internal_call("internal_m2n_get_active_local", script_internal_call(internal_m2n_get_active_local));
    reg.add_internal_call("internal_m2n_set_active_local", script_internal_call(internal_m2n_set_active_local));
}

} // namespace unravel
