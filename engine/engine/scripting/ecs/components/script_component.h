#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/ecs/components/basic_component.h>
#include <engine/physics/ecs/components/physics_component.h>

#include <engine/scripting/script.h>
#include <engine/scripting/ecs/systems/script_interop.h>
#include <dotnetpp/dotnetpp.h>
#include <math/math.h>
#include <uuid/generate_uuid.h>

namespace unravel
{
struct animation_event_hit;
struct animation_state_event;
struct destructible_break;
struct root_motion_step;

/**
 * @class script_component
 * @brief Class that contains core data for audio listeners.
 * There can only be one instance of it per scene.
 */
class script_component : public component_crtp<script_component, owned_component>
{
public:

    /// A warning a script's OnValidate gave one of its members (WarnField).
    struct field_note
    {
        /// The member's name, as the script wrote it.
        std::string field;
        std::string message;
        /// Whether @ref field names a public field or property of the script: only those have a row.
        bool is_member{true};
    };

    struct script_object_state
    {
        int active{-1};
        bool create_called{};
        bool start_called{};
        bool marked_for_destroy{};
        /// The callbacks the script's type overrides (script_system::script_hook bits), or -1 before they are read
        /// (script_system::get_script_hooks).
        int hooks{-1};
        /// The gizmo hooks that threw, skipped while the script system's gizmo epoch is still gizmo_failure_epoch.
        int failed_gizmo_hooks{};
        uint64_t gizmo_failure_epoch{};
        /// Whether the script's values were loaded since its OnValidate last ran (script_system::mark_for_validation).
        bool needs_validation{};
        /// The warnings of the script's last OnValidate run.
        std::vector<field_note> field_notes;
    };

    struct script_object
    {
        script_object() = default;
        script_object(const dotnet::object& obj)
        {
            pinned = dotnet::make_object_pinned(obj);
            state = std::make_shared<script_component::script_object_state>();
        }
        
        auto is_marked_for_destroy() const -> bool
        {
            if(!state)
            {
                return false;
            }
            return state->marked_for_destroy;
        }

        auto is_create_called() const -> bool
        {
            if(!state)
            {
                return false;
            }
            return state->create_called;
        }

        auto is_start_called() const -> bool
        {
            if(!state)
            {
                return false;
            }
            return state->start_called;
        }

        auto is_enabled() const -> bool
        {
            if(!state)
            {
                return false;
            }

            if(state->active == -1)
            {
                return false;
            }
            return state->active != 0;
        }

        auto is_disabled() const -> bool
        {
            if(!state)
            {
                return false;
            }

            if(state->active == -1)
            {
                return false;
            }
            return state->active == 0;
        }

        dotnet::object_pinned_ptr pinned;
        std::shared_ptr<script_object_state> state;

        /// This script's identity on its entity: kept across saves, and the same in a prefab and
        /// in every instance of it, so an override names the script rather than its position.
        hpp::uuid slot;
    };

    using script_components_t = std::vector<script_object>;
    /**
     * @brief Called when the component is created.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_create_component(entt::registry& r, entt::entity e);

    /**
     * @brief Called when the component is destroyed.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_destroy_component(entt::registry& r, entt::entity e);

    void process_pending_deletions();
    void process_pending_creates();
    void process_pending_starts();
    void process_pending_actions();
    void process_pending_actions(script_object script_obj);
    void process_pending_actions_create(script_object script_obj);

    auto add_script_component(const dotnet::type& type) -> script_object;
    auto add_script_component(const dotnet::object& obj) -> script_object;
    /// Adds a script, keeping its slot - a new one when it has none or the slot is taken here.
    auto add_script_component(const script_object& obj, bool process_callbacks = true) -> script_object;
    /// Adds a script at a position in the list, so an undone removal goes back where it was.
    auto insert_script_component(const script_object& obj, size_t index) -> script_object;
    void add_script_components(const script_components_t& comps);

    auto add_native_component(const dotnet::type& type) -> script_object;

    auto remove_script_component(const dotnet::object& obj) -> bool;
    auto remove_script_component(const dotnet::type& type) -> bool;

    auto remove_native_component(const dotnet::object& obj) -> bool;
    auto remove_native_component(const dotnet::type& type) -> bool;

    auto get_script_components(const dotnet::type& type) -> std::vector<dotnet::object>;
    auto get_script_component(const dotnet::type& type) -> script_object;
    /// The script with this slot, or an empty one. Scripts queued for removal are gone.
    auto get_script_component_by_slot(const hpp::uuid& slot) const -> script_object;
    auto get_native_component(const dotnet::type& type) -> script_object;

    auto get_script_components() const -> const script_components_t&;
    auto has_script_components() const -> bool;
    auto has_script_components(const std::string& type_name) const -> bool;

    void create();
    void start();
    void destroy();
    void enable();
    void disable();

    void on_sensor_enter(entt::handle other, const std::vector<manifold_point>& manifolds);
    void on_sensor_exit(entt::handle other, const std::vector<manifold_point>& manifolds, contact_end_reason reason);

    void on_collision_enter(entt::handle other, const std::vector<manifold_point>& manifolds, bool use_b);
    void on_collision_exit(entt::handle other,
                           const std::vector<manifold_point>& manifolds,
                           bool use_b,
                           contact_end_reason reason);

    /**
     * @brief Delivers an animation event to every script on the entity: OnAnimationEvent, plus a
     * public method named exactly like the event.
     */
    void on_animation_event(const animation_event_hit& hit);

    /// Tells the scripts that override it that the controller of @p animated entered or left a state
    /// (OnAnimationStateEnter, OnAnimationStateExit).
    void on_animation_state(entt::handle animated, const animation_state_event& event);
    /// Hands the frame's root motion of @p animated to the scripts that override OnRootMotion.
    void on_root_motion(entt::handle animated, const root_motion_step& step);

    /// Tells every script on the entity that a joint it takes part in broke.
    void on_joint_break(entt::handle joint, entt::handle body_a, entt::handle body_b, float force, float torque);
    /// Tells the scripts that a part broke off the destructible on this entity.
    void on_destructible_break(const destructible_break& record);

    /// Tells every script on the entity what happened to the particles of the emitter on entity @p emitter
    /// (OnParticleEvents).
    void on_particle_events(entt::entity emitter,
                            const std::vector<dotnetpp_backend::managed_interface::particle_event>& events);
    /// Tells every script on the entity which particles of the emitter on entity @p emitter touched its colliders
    /// (OnParticleHits). The emitter's entity may be gone by now.
    void on_particle_hits(entt::entity emitter, const std::vector<dotnetpp_backend::managed_interface::particle_event>& hits);

private:
    /// Whether a script of the entity overrides one of these callbacks (script_system::script_hook bits).
    auto has_hook(int hooks) const -> bool;
    /// Marks the entity with what its scripts ask to be told, or takes the marks away (hears_collisions,
    /// hears_animation_states).
    void update_marks();
    /// Calls @p call with the object of each script that overrides @p hook (a script_system::script_hook bit). What a
    /// script throws is logged, and the next script is called.
    template<typename F>
    void each_overriding(int hook, F&& call);

    void enable(script_object& script_obj, bool check_order);
    void disable(script_object& script_obj, bool check_order);
    void create(script_object& script_obj);
    void start(script_object& script_obj);
    void destroy(script_object& script_obj);
    void set_entity(const dotnet::object& obj, entt::handle e);
    void on_sensor_enter(const dotnet::object& obj, entt::handle other, const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds);
    void on_sensor_exit(const dotnet::object& obj,
                        entt::handle other,
                        const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds,
                        contact_end_reason reason);

    void on_collision_enter(const dotnet::object& obj,
                            entt::handle other,
                            const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds);
    void on_collision_exit(const dotnet::object& obj,
                           entt::handle other,
                           const std::vector<dotnetpp_backend::managed_interface::manifold_point>& manifolds,
                           contact_end_reason reason);
    void on_animation_event(const dotnet::object& obj, const animation_event_hit& hit);
    /// Calls @p method (an emitter and its events) on every script of the entity.
    void send_particle_events(const dotnet::method& method,
                              entt::entity emitter,
                              const std::vector<dotnetpp_backend::managed_interface::particle_event>& events);

    template<typename F>
    auto safe_foreach(script_components_t& components, F&& f)
    {
        auto comps = components;

        for(auto& script : comps)
        {
            f(script);
        }
    }

    script_components_t script_components_;
    script_components_t script_components_to_create_;
    script_components_t script_components_to_start_;

    script_components_t native_components_;
};

/**
 * @brief Which script of one entity stands for a script of another: the one of the same type at the same place among
 *        the entity's scripts of that type. A slot names a script within its own entity only.
 */
struct script_identity
{
    /// The script's full C# type name; empty for no script.
    std::string type_name{};
    size_t place{};
};

/// The entity whose scripts are told what happens to @p entity: itself, or its nearest ancestor with scripts; an empty
/// handle when there is none. Reads only.
auto find_script_receiver(entt::handle entity) -> entt::handle;

/// Whether the entity whose scripts are told what happens to @p entity (find_script_receiver) carries @p Mark, which
/// says what they ask to be told (hears_animation_states). Reads only.
template<typename Mark>
auto is_receiver_marked(entt::handle entity) -> bool
{
    const entt::handle receiver = find_script_receiver(entity);
    return receiver && receiver.all_of<Mark>();
}

/// Whether @p script still counts among its entity's scripts: it has its object and is not queued for removal.
auto is_live_script(const script_component::script_object& script) -> bool;

/// The identity of @p entity's script in @p slot; without a type name when there is none.
auto identify_script(entt::const_handle entity, const hpp::uuid& slot) -> script_identity;

/// @p entity's script in @p slot; an empty one when it has none.
auto find_script(entt::const_handle entity, const hpp::uuid& slot) -> script_component::script_object;

/// @p entity's script of @p identity; an empty one when it has none.
auto find_script(entt::const_handle entity, const script_identity& identity) -> script_component::script_object;

/// Where the script in @p slot stands in the entity's list; the list's size when there is none.
auto find_script_index(const script_component& scripts, const hpp::uuid& slot) -> size_t;

} // namespace unravel
