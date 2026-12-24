#include "mcp_protocol.h"
#include "mcp_tools_common.h"

#include <editor/editing/editor_actions.h>
#include <editor/system/mcp_manager.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/joint_component.h>
#include <engine/physics/ecs/components/ragdoll_component.h>
#include <engine/physics/ecs/systems/physics_system.h>
#include <engine/settings/settings.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace unravel::mcp
{
// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace mcp_destruction_detail
{
/// The action that only reads; every other action breaks or repairs, which happens in the physics steps of a playing
/// scene.
constexpr const char* k_stats_action = "stats";
/// The action that sets the asset in edit mode: a Destructible that cuts the entity's model.
constexpr const char* k_make_action = "make_from_model";

/// The arguments only some actions read.
constexpr std::array<const char*, 5> k_action_arguments{"point", "impulse", "impulse_per_area", "radius", "push"};

/// What the islands of a destructible's run-time state amount to.
struct island_counts
{
    /// Islands that still hold pieces: the part that stays and the parts that broke off, cleared ones left out.
    std::size_t islands{0};
    /// Parts that move by physics and clear away in time (destructible_runtime::is_debris): what the debris settings
    /// and the project's debris budget act on. Not the broken-off parts: a broken-off part something holds is no
    /// debris, and the object itself is once nothing holds it and it keeps fewer than half its pieces.
    std::size_t debris{0};
    /// Debris that moves as bodies in the running world.
    std::size_t debris_bodies{0};
    /// Parts shrinking away now.
    std::size_t clearing{0};
};

/// The destructibles of a scene, as physics_world reports them.
struct scene_destructible_counts
{
    std::size_t destructibles{0};
    /// Destructibles with a broken bond.
    std::size_t broken{0};
    /// Islands of the destructibles the physics holds run-time state for.
    std::size_t islands{0};
    std::size_t debris_bodies{0};
};

auto count_islands(const destructible_runtime& runtime) -> island_counts
{
    island_counts counts;
    const auto& islands = runtime.graph.get_islands();
    for(std::size_t i = 0; i < islands.size(); ++i)
    {
        const auto* state = i < runtime.islands.size() ? &runtime.islands[i] : nullptr;
        counts.islands += islands[i].removed ? 0 : 1;
        if(runtime.is_debris(i))
        {
            ++counts.debris;
            counts.debris_bodies += state != nullptr && state->has_body ? 1 : 0;
        }
        counts.clearing += runtime.is_clearing(i) && state != nullptr && state->size > 0.0f ? 1 : 0;
    }
    return counts;
}

auto count_scene_destructibles(entt::registry& registry) -> scene_destructible_counts
{
    scene_destructible_counts counts;
    registry.view<destructible_component>().each(
        [&](auto /*entity*/, const auto& comp)
        {
            ++counts.destructibles;
            counts.broken += comp.is_intact() ? 0 : 1;
            if(const auto& runtime = comp.get_runtime())
            {
                const auto islands = count_islands(*runtime);
                counts.islands += islands.islands;
                counts.debris_bodies += islands.debris_bodies;
            }
        });
    return counts;
}

/// Bonds between the pieces: the run-time graph's while the physics holds one, else the loaded asset's.
auto get_bond_count(const destructible_component& comp, const destructible* asset) -> std::size_t
{
    const auto& runtime = comp.get_runtime();
    if(runtime && runtime->graph.is_ready())
    {
        return runtime->graph.get_bond_count();
    }
    return asset != nullptr ? asset->bonds.size() : 0;
}

auto stats_to_json(entt::handle entity, const destructible_component& comp, bool is_playing) -> std::string
{
    const auto asset = comp.get_shown_asset();
    const auto& runtime = comp.get_runtime();
    const auto& handle = comp.get_asset();
    const auto* tag = entity.try_get<tag_component>();
    const auto broken_off = runtime ? runtime->count_broken_off() : destructible_part_count{};
    std::string islands;
    if(runtime)
    {
        const auto counts = count_islands(*runtime);
        islands = fmt::format(R"(,"islands":{},"debris":{},"debris_bodies":{},"clearing":{})",
                              counts.islands,
                              counts.debris,
                              counts.debris_bodies,
                              counts.clearing);
    }
    return fmt::format(R"({{"entity_id":{},"name":{},"playing":{},"asset":{},"asset_name":{},"asset_loaded":{},)"
                       R"("pieces":{},"bonds":{},"intact":{},"broken_bond_fraction":{:.4f},"broken_bonds":{},)"
                       R"("broken_off_parts":{},"detached_pieces":{},"damage_queued":{},"has_runtime":{}{}}})",
                       make_json_string(entity_id_string(entity)),
                       make_json_string(tag ? tag->name : std::string{}),
                       bool_to_json(is_playing),
                       asset_handle_key_json(handle),
                       handle ? make_json_string(handle.name()) : std::string("null"),
                       bool_to_json(asset != nullptr),
                       comp.get_piece_count(),
                       get_bond_count(comp, asset.get()),
                       bool_to_json(comp.is_intact()),
                       comp.get_broken_bond_fraction(),
                       runtime ? runtime->graph.get_broken_bond_count() : 0u,
                       broken_off.parts,
                       broken_off.pieces,
                       bool_to_json(comp.has_damage_requests()),
                       bool_to_json(runtime != nullptr),
                       islands);
}

/// Whether breaking can be asked for now: damage, shatter and repair run in the physics steps of a playing scene, and
/// what is asked for before play starts is dropped when it starts. False with @p error saying when to call again.
auto require_running_physics(const play_state_info& play, std::string& error) -> bool
{
    if(play.is_simulation_running)
    {
        return true;
    }
    error = play.is_splash
                ? "Play is showing the splash screen and the physics does not step yet: wait with editor_wait_for "
                  "{\"play_phase\":\"running\"}, then call physics_destruction again."
                : "Destructibles break only while the scene plays, in its physics steps, and a request made in edit "
                  "mode would be dropped when play starts. Start play with play_set_active {\"active\":true}, wait "
                  "with editor_wait_for {\"play_phase\":\"running\"}, then call physics_destruction again; action "
                  "stats reads the object in edit mode too.";
    return false;
}

/// Reads the number @p key into @p out when it is given; false with @p error when it does not fit a float.
auto read_float_argument(const simdjson::dom::object& args, const char* key, float& out, std::string& error) -> bool
{
    double value = 0.0;
    if(!read_double(args, key, value))
    {
        return true;
    }
    if(!fits_float(value))
    {
        error = fmt::format("{} is outside the range a float holds.", key);
        return false;
    }
    out = static_cast<float>(value);
    return true;
}

/// Reads the number @p key an action needs; false with @p error, @p missing when it is not given.
auto read_required_float(const simdjson::dom::object& args,
                         const char* key,
                         const char* missing,
                         float& out,
                         std::string& error) -> bool
{
    if(args[key].error() != simdjson::SUCCESS)
    {
        error = missing;
        return false;
    }
    return read_float_argument(args, key, out, error);
}

/// Queues @p action on the component, as the script calls of DestructibleComponent do. False with @p error when an
/// argument it needs is missing or malformed.
auto queue_request(destructible_component& comp,
                   const std::string& action,
                   const simdjson::dom::object& args,
                   std::string& error) -> bool
{
    if(action == "shatter")
    {
        comp.shatter();
        return true;
    }
    if(action == "repair")
    {
        comp.repair();
        return true;
    }
    if(action != "damage" && action != "damage_per_area")
    {
        error = "action must be stats, make_from_model, damage, damage_per_area, shatter or repair.";
        return false;
    }
    math::vec3 point{0.0f};
    if(!read_vec3(args, "point", point))
    {
        error = "Action " + action + " needs point: the world position [x, y, z] the damage comes from.";
        return false;
    }
    float radius = 0.0f;
    if(!read_float_argument(args, "radius", radius, error))
    {
        return false;
    }
    if(action == "damage_per_area")
    {
        float impulse_per_area = 0.0f;
        if(!read_required_float(args,
                                "impulse_per_area",
                                "Action damage_per_area needs impulse_per_area: newton seconds per square meter of "
                                "the face between two pieces, above 0.",
                                impulse_per_area,
                                error))
        {
            return false;
        }
        comp.apply_damage_per_area(point, impulse_per_area, radius);
        return true;
    }
    float impulse = 0.0f;
    if(!read_required_float(args, "impulse", "Action damage needs impulse: newton seconds, above 0.", impulse, error))
    {
        return false;
    }
    math::vec3 push{0.0f};
    if(args["push"].error() == simdjson::SUCCESS && !read_vec3(args, "push", push))
    {
        error = "push must be [x, y, z] of numbers that fit a float.";
        return false;
    }
    comp.apply_damage(point, impulse, radius, push);
    return true;
}

/// Whether @p action reads @p argument, one of k_action_arguments.
auto is_read_by(const std::string& action, const std::string& argument) -> bool
{
    if(action == "damage")
    {
        return argument != "impulse_per_area";
    }
    if(action == "damage_per_area")
    {
        return argument != "impulse" && argument != "push";
    }
    return false;
}

/// Warnings for the arguments given that @p action does not read.
auto find_unread_arguments(const std::string& action, const simdjson::dom::object& args) -> std::vector<std::string>
{
    std::vector<std::string> warnings;
    for(const char* argument : k_action_arguments)
    {
        if(args[argument].error() == simdjson::SUCCESS && !is_read_by(action, argument))
        {
            warnings.push_back(fmt::format("{} was ignored: action {} does not read it.", argument, action));
        }
    }
    return warnings;
}

auto handle_destruction(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string action;
    read_string(args, "action", action);
    const bool is_stats = action == k_stats_action;
    const bool is_make = action == k_make_action;
    const auto play = editor_actions::get_play_state(ctx);
    std::string error;
    if(!is_stats && !is_make && !require_running_physics(play, error))
    {
        return {.text = error, .is_error = true};
    }
    scene* scn = nullptr;
    if(!require_active_scene(ctx, scn, error))
    {
        return {.text = error, .is_error = true};
    }
    std::string id;
    read_string(args, "entity_id", id);
    auto entity = resolve_entity(*scn, id, error);
    if(!entity)
    {
        return {.text = error, .is_error = true};
    }
    auto* comp = entity.try_get<destructible_component>();
    if(comp == nullptr)
    {
        return {.text = "Entity " + id + " has no Destructible component: add it with scene_add_components_batch "
                                         "{\"component\":\"Destructible\"} on the entity whose Model it breaks, and "
                                         "set its asset.",
                .is_error = true};
    }
    auto warnings = find_unread_arguments(action, args);
    if(is_stats)
    {
        return {.text = stats_to_json(entity, *comp, play.is_simulation_running), .warnings = std::move(warnings)};
    }
    if(is_make)
    {
        const auto made = editor_actions::make_destructible_from_model(ctx, entity);
        if(!made.error.empty())
        {
            return {.text = made.error, .is_error = true};
        }
        return {.text = fmt::format(R"({{"ok":true,"action":"make_from_model","entity_id":{},"asset":{},)"
                                    R"("note":"The asset cuts the model when it compiles: wait for it with )"
                                    R"(assets_wait_ready_batch, then read the pieces with action stats."}})",
                                    make_json_string(entity_id_string(entity)),
                                    asset_handle_key_json(made.asset)),
                .warnings = std::move(warnings)};
    }
    if(!comp->get_asset())
    {
        return {.text = "The Destructible on entity " + id + " has no asset, so it has no pieces to break: set its "
                                                             "asset to a Destructible made from its model.",
                .is_error = true};
    }
    if(!queue_request(*comp, action, args, error))
    {
        return {.text = error, .is_error = true};
    }
    if(comp->get_piece_count() == 0)
    {
        warnings.push_back("The Destructible asset has no pieces yet: it is still loading, or its compile has not cut "
                           "the model (assets_wait_ready_batch says which).");
    }
    const char* note =
        play.is_paused ? "The game is paused: the request takes effect at the end of the next physics step, which "
                         "play_skip_frame or play_set_paused {\"paused\":false} runs. Read the outcome with action "
                         "stats after it; play stopping makes the object whole again."
                       : "The request takes effect at the end of the next physics step. Read the outcome with action "
                         "stats after it; play stopping makes the object whole again.";
    return {.text = fmt::format(R"({{"ok":true,"action":{},"entity_id":{},"queued":true,"note":{}}})",
                                make_json_string(action),
                                make_json_string(entity_id_string(entity)),
                                make_json_string(note)),
            .warnings = std::move(warnings)};
}
} // namespace mcp_destruction_detail

namespace
{
auto shape_to_json(const physics_compound_shape& shape) -> std::string
{
    if(const auto* capsule = hpp::get_if<physics_capsule_shape>(&shape.shape))
    {
        return fmt::format(R"({{"type":"capsule","radius":{:.4f},"length":{:.4f}}})", capsule->radius, capsule->length);
    }
    if(const auto* box = hpp::get_if<physics_box_shape>(&shape.shape))
    {
        return fmt::format(R"({{"type":"box","extends":{}}})", vec3_to_json(box->extends));
    }
    if(const auto* sphere = hpp::get_if<physics_sphere_shape>(&shape.shape))
    {
        return fmt::format(R"({{"type":"sphere","radius":{:.4f}}})", sphere->radius);
    }
    return R"({"type":"other"})";
}

auto joint_type_name(ragdoll_joint_type type) -> const char*
{
    switch(type)
    {
        case ragdoll_joint_type::hinge:
            return "hinge";
        case ragdoll_joint_type::fixed:
            return "fixed";
        case ragdoll_joint_type::ball:
        default:
            return "ball";
    }
}

auto state_name(ragdoll_state state) -> const char*
{
    switch(state)
    {
        case ragdoll_state::simulated:
            return "simulated";
        case ragdoll_state::powered:
            return "powered";
        case ragdoll_state::animated:
        default:
            return "animated";
    }
}

auto body_to_json(const ragdoll_body& body, bool is_root) -> std::string
{
    return fmt::format(R"({{"bone":{},"shape":{},"mass":{:.3f},"joint":{},"swing":{:.1f},"twist":[{:.1f},{:.1f}]}})",
                       make_json_string(body.bone),
                       shape_to_json(body.shape),
                       body.mass,
                       is_root ? "null" : make_json_string(joint_type_name(body.joint)),
                       body.swing_limit,
                       body.twist_lower,
                       body.twist_upper);
}

/// A body's physics pose between its last two fixed steps.
struct interpolated_pose
{
    math::vec3 position{};
    math::quat rotation{};
};

/// Where the drawing puts a simulating body: between its last two fixed steps by @p step_fraction, as show_ragdolls
/// places it, so it trails the last step by up to one step by design.
auto get_interpolated_pose(const ragdoll_body_runtime& body, float step_fraction) -> interpolated_pose
{
    return {math::mix(body.world_previous.get_position(), body.world.get_position(), step_fraction),
            math::slerp(body.world_previous.get_rotation(), body.world.get_rotation(), step_fraction)};
}

/// Degrees between two rotations.
auto get_turn_degrees(const math::quat& from, const math::quat& to) -> float
{
    const math::quat delta = math::normalize(glm::inverse(from) * to);
    return math::degrees(2.0f * std::acos(math::clamp(std::abs(delta.w), 0.0f, 1.0f)));
}

/// One body: its last step's position, the pose the drawing interpolates to, and its bone as drawn.
auto ragdoll_body_pose_to_json(const ragdoll_body_runtime& body, const std::string& bone_name, float step_fraction)
    -> std::string
{
    const bool has_bone = body.bone && body.bone.all_of<transform_component>();
    const auto interpolated = get_interpolated_pose(body, step_fraction);
    const auto* transform = has_bone ? &body.bone.get<transform_component>() : nullptr;
    const bool can_compare = transform != nullptr && body.has_physics_pose;
    return fmt::format(
        R"({{"bone":{},"simulated":{},"weight":{:.2f},"physics":{},"interpolated":{},"drawn":{},"turn":{},)"
        R"("speed":{:.3f}}})",
        make_json_string(bone_name),
        bool_to_json(body.simulated),
        body.weight,
        body.has_physics_pose ? position_to_json(body.world.get_position()) : "null",
        body.has_physics_pose ? position_to_json(interpolated.position) : "null",
        transform != nullptr ? position_to_json(transform->get_position_global()) : "null",
        can_compare ? fmt::format("{:.1f}", get_turn_degrees(transform->get_rotation_global(), interpolated.rotation))
                    : "null",
        math::length(body.linear_velocity));
}

/// Where each body is in the physics world against where its bone is drawn, for checking a pose with numbers. The
/// interpolated pose uses the step fraction the ragdoll was last shown at, which a late show after LateUpdate keeps.
auto ragdoll_bodies_to_json(const ragdoll_component& ragdoll) -> std::string
{
    const auto& runtime = ragdoll.get_runtime();
    const auto& definition = ragdoll.get_bodies();
    std::string out = "[";
    for(size_t i = 0; i < runtime.bodies.size(); ++i)
    {
        out += (i > 0 ? "," : "") +
               ragdoll_body_pose_to_json(runtime.bodies[i],
                                         i < definition.size() ? definition[i].bone : std::string{},
                                         runtime.shown_step_fraction);
    }
    return out + "]";
}

auto ragdoll_to_json(entt::handle entity, const ragdoll_component& ragdoll, bool with_bodies) -> std::string
{
    const auto& runtime = ragdoll.get_runtime();
    int simulated = 0;
    for(const auto& body : runtime.bodies)
    {
        simulated += body.simulated ? 1 : 0;
    }
    const auto* tag = entity.try_get<tag_component>();
    return fmt::format(R"({{"entity_id":{},"name":{},"state":"{}","built":{},"bodies":{},"simulated_bodies":{},)"
                       R"("average_speed":{:.3f},"rest_time":{:.2f},"face_up":{},"root":{}{}}})",
                       make_json_string(entity_id_string(entity)),
                       make_json_string(tag ? tag->name : std::string{}),
                       state_name(ragdoll.get_state()),
                       bool_to_json(runtime.is_built),
                       ragdoll.get_bodies().size(),
                       simulated,
                       ragdoll.get_average_speed(),
                       ragdoll.get_rest_time(),
                       bool_to_json(ragdoll.is_face_up()),
                       position_to_json(ragdoll.get_root_pose().get_position()),
                       with_bodies ? R"(,"body_poses":)" + ragdoll_bodies_to_json(ragdoll) : std::string{});
}

auto handle_ragdoll(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    scene* scn = nullptr;
    std::string error;
    if(!require_edit_scene(ctx, scn, error))
    {
        return {.text = error, .is_error = true};
    }
    std::string id;
    if(!read_string(args, "entity_id", id))
    {
        return {.text = "entity_id is required: the entity with the skinned model and the Ragdoll component.",
                .is_error = true};
    }
    auto entity = resolve_entity(*scn, id, error);
    if(!entity)
    {
        return {.text = error, .is_error = true};
    }
    if(!entity.all_of<ragdoll_component>())
    {
        return {.text = "Entity " + id + " has no Ragdoll component: add it with scene_add_components_batch "
                                         "{\"component\":\"Ragdoll\"} first.",
                .is_error = true};
    }
    ragdoll_build_options options;
    double total_mass = options.total_mass;
    if(read_double(args, "total_mass", total_mass))
    {
        options.total_mass = float(total_mass);
    }
    read_bool(args, "fit_to_skin", options.fit_to_skin);
    read_bool(args, "include_hands", options.include_hands);
    read_bool(args, "include_feet", options.include_feet);
    read_bool(args, "include_neck", options.include_neck);
    const auto setup = editor_actions::auto_setup_ragdoll(ctx, entity, options);
    const auto& result = setup.build;
    if(!result.ok)
    {
        return {.text = result.error, .is_error = true};
    }
    std::string bodies = "[";
    for(size_t i = 0; i < result.bodies.size(); ++i)
    {
        bodies += (i > 0 ? "," : "") + body_to_json(result.bodies[i], i == 0);
    }
    bodies += "]";
    float mass = 0.0f;
    for(const auto& body : result.bodies)
    {
        mass += body.mass;
    }
    return {.text = fmt::format(
                R"({{"ok":true,"changed":{},"bodies":{},"skin_fitted":{},"disabled_pairs":{},"total_mass":{:.2f}}})",
                bool_to_json(setup.is_changed),
                bodies,
                result.skin_fitted_bodies,
                result.disabled_collisions.size(),
                mass)};
}

auto handle_world(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    // The physics world simulates the main scene, also while a prefab is open in prefab mode: the stats, the joints,
    // the destructibles and the ragdolls all describe that one scene.
    scene* scn = &ctx.get_cached<ecs>().get_scene();
    if(!scn->registry)
    {
        return {.text = "No scene is open: open one with scene_open, or make one with scene_new_from_preset.",
                .is_error = true};
    }
    auto& physics = ctx.get_cached<physics_system>();
    const auto stats = physics.get_world_stats();
    // The same test get_gravity makes: the world runs from the end of the splash screen to play stop, paused or not.
    const bool is_running = ctx.get_cached<play_mode>().is_simulation_running();
    const int sub_steps = (ctx.has<settings>() ? ctx.get<settings>().physics : settings::physics_settings{}).sub_steps;
    bool with_bodies = false;
    read_bool(args, "ragdoll_bodies", with_bodies);
    std::string ragdolls = "[";
    scn->registry->view<ragdoll_component>().each(
        [&](auto e, auto& ragdoll)
        {
            ragdolls +=
                (ragdolls.size() > 1 ? "," : "") + ragdoll_to_json(scn->create_handle(e), ragdoll, with_bodies);
        });
    ragdolls += "]";
    int joints = 0;
    int active_joints = 0;
    std::vector<std::string> broken;
    scn->registry->view<joint_component>().each(
        [&](auto e, auto& joint)
        {
            ++joints;
            active_joints += joint.get_state().is_active ? 1 : 0;
            if(joint.get_state().is_broken)
            {
                broken.push_back(entity_id_string(scn->create_handle(e)));
            }
        });
    const auto destructibles = mcp_destruction_detail::count_scene_destructibles(*scn->registry);
    const fixed_step_settings fixed_steps = physics.get_fixed_steps();
    return {.text = fmt::format(R"({{"playing":{},"gravity":{},"fixed_timestep":{:.4f},"max_fixed_steps":{},)"
                                R"("sub_steps":{},"step_fraction":{:.3f},)"
                                R"("bodies":{},"awake_bodies":{},"shapes":{},"contacts":{},"constraints":{},)"
                                R"("islands":{},"step_ms":{:.3f},"joint_components":{},"active_joints":{},)"
                                R"("broken_joints":{},"destructibles":{},"broken_destructibles":{},)"
                                R"("destructible_islands":{},"debris_bodies":{},"ragdolls":{}}})",
                                bool_to_json(is_running),
                                vec3_to_json(physics.get_gravity()),
                                fixed_steps.step_seconds,
                                fixed_steps.max_steps,
                                sub_steps,
                                physics.get_step_fraction(),
                                stats.body_count,
                                stats.awake_body_count,
                                stats.shape_count,
                                stats.contact_count,
                                stats.joint_count,
                                stats.island_count,
                                stats.step_ms,
                                joints,
                                active_joints,
                                strings_to_json_array(broken),
                                destructibles.destructibles,
                                destructibles.broken,
                                destructibles.islands,
                                destructibles.debris_bodies,
                                ragdolls)};
}
} // namespace

void register_physics_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "physics_ragdoll",
         .description = fmt::format(
             "Ragdoll Auto Setup (the Ragdoll inspector's button, one undo step): builds the bodies of the humanoid "
             "skinned model on entity_id from its skeleton - capsules fitted to the skin, boxes on the soles of the "
             "feet, human joint ranges (hinges at elbows and knees, swing cones of at most 90 degrees), masses shared "
             "out of total_mass (kilograms above 0, default {:g}) by body segment, and the body pairs that overlap at "
             "rest left apart. The entity needs a Model and a Ragdoll component (add it with "
             "scene_add_components_batch first); bones are matched by humanoid role, so any naming works. Replaces "
             "the bodies there are; when the result matches them, \"changed\" is false and no undo step is made. "
             "Tune the result with scene_set_component_properties_batch on the Ragdoll (start_state, joint_friction, "
             "drive, bodies). Edit mode only.",
             ragdoll_build_options{}.total_mass),
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string"},"total_mass":{"type":"number"},)json"
             R"json("fit_to_skin":{"type":"boolean"},"include_hands":{"type":"boolean"},"include_feet":{"type":"boolean"},)json"
             R"json("include_neck":{"type":"boolean"}},"required":["entity_id"]})json",
         .handler = handle_ragdoll,
         .mutates_scene = true});

    registry.add(
        {.name = "physics_world",
         .description =
             "The physics world of the main scene, also while a prefab is open: whether it runs (play mode after the "
             "splash screen, paused or not), gravity, the fixed step and the most of them a frame runs (the values "
             "in use, which scripts may have set), solver sub-steps, step_fraction (how far between "
             "the last two fixed steps the frame is drawn: interpolated bodies, characters and ragdolls show there), "
             "and the running world's bodies, awake bodies, shapes, contacts, constraints, islands and last step "
             "time; then every joint component (how many are active, which broke), the destructibles (how many, how "
             "many broke, the islands of those the physics holds run-time state for, and the broken-off parts that "
             "move as bodies; physics_destruction reads one) and every ragdoll (state, bodies simulating, average "
             "speed, seconds at rest, face up, root body position). With ragdoll_bodies true, "
             "each ragdoll also lists its bodies: bone, whether it simulates, its blend weight, physics (the last "
             "step's position), interpolated (the position the drawing uses, which trails physics by up to one step "
             "by design), drawn (its bone's position), turn (degrees between the drawn bone and the interpolated "
             "body) and speed. Compare drawn with interpolated, not with physics: a simulating body at weight 1 is "
             "drawn turned as interpolated (turn near 0), and only the root body's bone also stands at that "
             "position, since the others keep their bone lengths; a lower weight is drawn partly from the animation. "
             "Bullet simulates no joints or ragdolls. Body and joint details are component properties: read them "
             "with scene_get_component_properties_batch (Physics: velocity, is_sleeping; Joint: state).",
         .input_schema_json = R"json({"type":"object","properties":{"ragdoll_bodies":{"type":"boolean"}}})json",
         .handler = handle_world,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "physics_destruction",
         .description =
             "Reads, sets up and breaks the destructible on entity_id, an entity with a Destructible component. "
             "Action make_from_model, in edit mode, sets on the component a Destructible that cuts the mesh the "
             "entity's Model draws, as the Inspector's Make From Model does: the one named for the model that already "
             "cuts it, else a new one beside a project model or in app:/data/Destructibles for a built-in shape; one "
             "undo step. Action stats "
             "works in edit mode and in play: it reports the Destructible asset (its key, its name and asset_loaded, "
             "whether it is loaded with pieces), the pieces and bonds it holds, whether the object is intact, the "
             "share and the number of bonds that broke, broken_off_parts (the parts that broke off the object and "
             "are still there, as the Inspector counts them) and detached_pieces (the pieces they hold), whether "
             "damage waits for the next physics step, and has_runtime, whether the physics holds run-time state for "
             "the object (from its first damage, or from play start for an object nothing holds). With that state "
             "it also reports islands (parts that hang together, cleared ones left out), debris (the parts that move "
             "by physics and clear away in time, which the debris settings and the debris budget act on: a "
             "broken-off part something holds is not debris, and the object itself is once nothing holds it and it "
             "keeps fewer than half its pieces), debris_bodies (debris that moves as bodies) and clearing (parts "
             "shrinking away). Action damage takes point [x, y, z] in world space, "
             "impulse in newton seconds, radius in meters (0, the default, reaches the bonds of the piece nearest "
             "the point) and an optional push [x, y, z] in newton seconds that throws the parts it breaks off, as "
             "DestructibleComponent.ApplyDamage does. Action damage_per_area takes point, impulse_per_area in newton "
             "seconds per square meter and radius, as an explosion deals it, and throws what it breaks off as a blast does. Action shatter breaks every bond, and "
             "repair makes the object whole again and drops the damage still waiting. These four run only while the "
             "scene plays, after the splash screen: each is queued and takes effect at the end of the next physics "
             "step (a paused game takes it at play_skip_frame), and play stopping makes the object whole again. "
             "Breaking needs the Box3D backend: Bullet keeps destructibles whole.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string"},)json"
             R"json("action":{"type":"string","enum":["stats","make_from_model","damage","damage_per_area","shatter","repair"]},)json"
             R"json("point":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},)json"
             R"json("impulse":{"type":"number","exclusiveMinimum":0},)json"
             R"json("impulse_per_area":{"type":"number","exclusiveMinimum":0},)json"
             R"json("radius":{"type":"number","minimum":0},)json"
             R"json("push":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},)json"
             R"json("required":["entity_id","action"]})json",
         .handler = mcp_destruction_detail::handle_destruction,
         .mutates_scene = true,
         .writes_project_files = true});
}

} // namespace unravel::mcp
