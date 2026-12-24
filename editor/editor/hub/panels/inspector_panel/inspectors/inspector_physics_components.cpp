#include "inspector_physics_components.h"
#include "inspectors.h"
#include "multi_edit.h"
#include <editor/assets/asset_actions.h>
#include <editor/editing/editor_actions.h>
#include <editor/events.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/physics/destruction/destruction_system.h>
#include <engine/physics/ecs/components/joint_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/physics_types.h>
#include <engine/play_mode.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/settings/boot_config.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace unravel
{

void draw_inspector_hint(hpp::string_view text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%.*s", int(text.size()), text.data());
    ImGui::PopStyleColor();
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace physics_inspector_detail
{
constexpr float MIN_TOTAL_MASS = 1.0f;
constexpr float MAX_TOTAL_MASS = 500.0f;
/// Kilograms the total mass field changes by per pixel dragged.
constexpr float TOTAL_MASS_DRAG_SPEED = 0.5f;
/// Width of the total mass field, in font heights.
constexpr float TOTAL_MASS_FIELD_WIDTH = 6.0f;
constexpr const char* TOTAL_MASS_TOOLTIP =
    "The mass Auto Setup shares out over the bodies, by the mass of each part of a human body.";
constexpr const char* AUTO_SETUP_TOOLTIP =
    "Makes the bodies of a humanoid from its skeleton: capsules fitted to the skin, boxes on the soles of the feet, "
    "human joint ranges, masses by body segment, and the pairs that overlap at rest left apart. Replaces the bodies "
    "there are.";
constexpr const char* AUTO_SETUP_PLAY_TOOLTIP = "Auto Setup works in edit mode only: stop play to use it.";
constexpr const char* BULLET_JOINT_HINT = "Bullet, the physics backend this editor runs, does not simulate joints: "
                                          "this joint does nothing in play. Box3D simulates them.";
constexpr const char* BULLET_RAGDOLL_HINT = "Bullet, the physics backend this editor runs, does not simulate "
                                            "ragdolls: these bodies do nothing in play. Box3D simulates them.";
constexpr const char* BULLET_DESTRUCTIBLE_HINT = "Bullet, the physics backend this editor runs, does not break "
                                                 "destructibles: this object stays whole in play, as one static body. "
                                                 "Box3D breaks them.";
/// The physics rows the inspector puts notes on, by the names of their properties.
constexpr const char* PHYSICS_SHAPES_ROW = "shapes";
constexpr const char* PHYSICS_GRAVITY_ROW = "is_using_gravity";
/// The destructible rows the inspector puts notes on, by the names of their properties.
constexpr const char* DESTRUCTIBLE_ASSET_ROW = "asset";
constexpr const char* DESTRUCTIBLE_ANCHORS_ROW = "anchors";
constexpr const char* DESTRUCTIBLE_EXPLODE_LABEL = "Explode";
constexpr const char* DESTRUCTIBLE_MAKE_TOOLTIP =
    "Makes a Destructible that cuts the mesh this entity's Model component draws into pieces, for the scale the entity "
    "is drawn at, and sets it here. Entities that draw the same mesh at the same scale share it. Select the asset to "
    "change how it is cut.";
constexpr const char* DESTRUCTIBLE_EXPLODE_TOOLTIP =
    "Shows how the object will come apart: its pieces pushed away from its middle, further as the value grows. It "
    "works in edit mode only and saves nothing, and the object is drawn whole again once something else is selected.";

/// One status line in @p color, wrapping at the inspector's edge.
void draw_status(ImU32 color, const std::string& text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

/// Whether this editor runs Bullet, which simulates neither joints nor ragdolls. The backend is picked when the
/// editor starts, so a changed project setting counts only after a restart.
auto is_running_bullet(rtti::context& ctx) -> bool
{
    const physics_backend_type selected =
        ctx.has<boot_config>() ? ctx.get<boot_config>().physics : physics_backend_type::auto_detect;
    return resolve_physics_backend(selected) == physics_backend_type::bullet;
}

auto get_state_name(ragdoll_state state) -> const char*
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

auto get_total_mass(const std::vector<ragdoll_body>& bodies) -> float
{
    return std::accumulate(bodies.begin(),
                           bodies.end(),
                           0.0f,
                           [](float sum, const ragdoll_body& body)
                           {
                               return sum + body.mass;
                           });
}

auto describe_setup(const ragdoll_auto_setup_result& setup) -> std::string
{
    const auto& build = setup.build;
    if(!build.ok)
    {
        return build.error;
    }
    const std::string made =
        fmt::format("Auto Setup made {} bodies, {} of them fitted to the skin, and {} pairs of bodies that never "
                    "collide.",
                    build.bodies.size(),
                    build.skin_fitted_bodies,
                    build.disabled_collisions.size());
    return setup.is_changed ? made : made + " The ragdoll had these already, so nothing changed.";
}

void draw_ragdoll_edit_status(const ragdoll_component& data)
{
    const auto& bodies = data.get_bodies();
    draw_status(INSPECTOR_STATUS_IDLE_COLOR,
                fmt::format(ICON_MDI_HUMAN " The ragdoll has {} bodies weighing {:.1f} kg in all, and it starts {}.",
                            bodies.size(),
                            get_total_mass(bodies),
                            get_state_name(data.get_start_state())));
}

void draw_ragdoll_play_status(const ragdoll_component& data)
{
    const auto& runtime = data.get_runtime();
    const char* state = get_state_name(data.get_state());
    if(!runtime.is_built)
    {
        draw_status(INSPECTOR_STATUS_IDLE_COLOR,
                    fmt::format(ICON_MDI_HUMAN " The ragdoll is {}, and its physics bodies are not built yet.", state));
        return;
    }
    const auto simulated = std::count_if(runtime.bodies.begin(),
                                         runtime.bodies.end(),
                                         [](const ragdoll_body_runtime& body)
                                         {
                                             return body.simulated;
                                         });
    draw_status(INSPECTOR_STATUS_ACTIVE_COLOR,
                fmt::format(ICON_MDI_HUMAN " The ragdoll is built and {}: {} of {} bodies simulate, at {:.2f} m/s on "
                                           "average, and it has been at rest for {:.1f} s.",
                            state,
                            simulated,
                            runtime.bodies.size(),
                            data.get_average_speed(),
                            data.get_rest_time()));
}

void draw_ragdoll_status(rtti::context& ctx, const ragdoll_component& data)
{
    if(data.get_bodies().empty())
    {
        draw_status(INSPECTOR_STATUS_IDLE_COLOR,
                    ICON_MDI_INFORMATION_OUTLINE " The ragdoll has no bodies yet: use Auto Setup on a humanoid.");
        return;
    }
    if(ctx.get_cached<play_mode>().is_active())
    {
        draw_ragdoll_play_status(data);
    }
    else
    {
        draw_ragdoll_edit_status(data);
    }
    if(is_running_bullet(ctx))
    {
        draw_inspector_hint(BULLET_RAGDOLL_HINT);
    }
}

/// The Auto Setup button, disabled while playing; true when it was clicked.
auto draw_auto_setup_button(rtti::context& ctx) -> bool
{
    const bool is_playing = ctx.get_cached<play_mode>().is_active();
    ImGui::BeginDisabled(is_playing);
    const bool is_clicked = ImGui::Button(ICON_MDI_AUTO_FIX " Auto Setup");
    ImGui::EndDisabled();
    ImGui::SetItemTooltipEx("%s", is_playing ? AUTO_SETUP_PLAY_TOOLTIP : AUTO_SETUP_TOOLTIP);
    return is_clicked;
}

/// What a running joint of @p type reports, in its units; empty for a fixed joint.
auto describe_joint_motion(joint_type type, const joint_state& state) -> std::string
{
    switch(type)
    {
        case joint_type::hinge:
            return fmt::format("at {:.1f} degrees, turning at {:.1f} degrees per second", state.angle, state.speed);
        case joint_type::slider:
            return fmt::format("at {:.3f} m, moving at {:.2f} m/s", state.position, state.speed);
        case joint_type::ball:
            return fmt::format("twisted by {:.1f} degrees", state.angle);
        case joint_type::wheel:
            return fmt::format("steered to {:.1f} degrees, spinning at {:.0f} degrees per second",
                               state.angle,
                               state.speed);
        case joint_type::distance:
            return fmt::format("{:.3f} m long", state.position);
        case joint_type::fixed:
        default:
            return {};
    }
}

/// The running joint's status: what its type reports, and the force and torque that hold its bodies.
auto describe_active_joint(const joint_component& joint) -> std::string
{
    const auto& state = joint.get_state();
    const std::string motion = describe_joint_motion(joint.get_type(), state);
    return fmt::format(ICON_MDI_LINK " The joint is active{} and holds its bodies with {:.0f} N and {:.1f} N m.",
                       motion.empty() ? std::string{} : ", " + motion + ",",
                       math::length(state.force),
                       math::length(state.torque));
}

void draw_joint_play_status(const joint_component& joint)
{
    const auto& state = joint.get_state();
    if(state.is_broken)
    {
        draw_status(INSPECTOR_STATUS_FAILED_COLOR,
                    ICON_MDI_LINK_OFF " The joint is broken, and it stays broken until a script repairs it or play "
                                      "ends.");
        return;
    }
    if(!state.is_active)
    {
        draw_status(INSPECTOR_STATUS_IDLE_COLOR,
                    ICON_MDI_LINK " The joint waits for both of its bodies to be in the simulation.");
        return;
    }
    draw_status(INSPECTOR_STATUS_ACTIVE_COLOR, describe_active_joint(joint));
}

void draw_joint_status(rtti::context& ctx, joint_component& joint)
{
    if(const auto problem = find_joint_problem(joint); !problem.empty())
    {
        draw_status(INSPECTOR_STATUS_IDLE_COLOR, ICON_MDI_INFORMATION_OUTLINE " " + std::string(problem));
        return;
    }
    if(is_running_bullet(ctx))
    {
        draw_inspector_hint(BULLET_JOINT_HINT);
        return;
    }
    if(!ctx.get_cached<play_mode>().is_active())
    {
        draw_inspector_hint("The joint is made when play starts, from where this entity and its bodies stand.");
        return;
    }
    draw_joint_play_status(joint);
}

auto is_play_mode_active(rtti::context& ctx) -> bool
{
    return ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
}

/// What one draw of the Destructible inspector reads of the component: its asset loaded with pieces, and why those
/// pieces do not fit what the entity draws. The row notes, Make From Model and the Explode row read it.
struct destructible_status
{
    /// The asset loaded with pieces (destructible_component::get_loaded_asset); null while it loads or holds none.
    std::shared_ptr<destructible> loaded;
    /// Why the pieces do not match what the entity draws; empty when they match or it is not known yet.
    std::string model_problem;
    /// Why the pieces look stretched; empty when they do not, or when model_problem already says why they do not fit.
    std::string scale_problem;
};

/// Whether @p owner has a Model component that draws a mesh, which Make From Model cuts and Fit to Model encloses.
auto has_drawn_mesh(entt::handle owner) -> bool
{
    const auto* model_comp = owner ? owner.try_get<model_component>() : nullptr;
    return model_comp != nullptr && !model_comp->get_model().get_lod(0).id().empty();
}

/// Why the Destructible @p asset gives the object no pieces to break into; empty while it loads or when it has them.
auto get_destructible_asset_problem(const asset_handle<destructible>& asset) -> std::string
{
    if(!asset)
    {
        return "The Destructible has not compiled yet, so the object has no pieces to break into.";
    }
    const auto loaded = asset.try_get();
    if(!loaded)
    {
        return {};
    }
    if(asset_handle<destructible>::is_empty(loaded))
    {
        return "The Destructible could not be loaded, so the object has no pieces to break into.";
    }
    if(!loaded->has_pieces())
    {
        return "The Destructible holds no pieces yet, so the object cannot break. Select the asset to see why.";
    }
    return {};
}

/// Why the pieces of @p loaded, the asset of @p data, do not match what its entity draws: the entity has no model, or
/// its model draws another mesh than the asset was cut from. Empty when they match or it is not known yet.
auto get_destructible_model_problem(destructible_component& data, const destructible* loaded) -> std::string
{
    const auto owner = data.get_owner();
    const auto* model_comp = owner ? owner.try_get<model_component>() : nullptr;
    if(model_comp == nullptr)
    {
        return "This entity has no Model component, so nothing draws the pieces. Add a Model component that draws the "
               "model the asset was cut from.";
    }
    if(loaded == nullptr)
    {
        return {};
    }
    const auto& source = loaded->recipe.source;
    const auto& drawn = model_comp->get_model().get_lod(0);
    if(source.id().empty() || drawn.id().empty() || source.refers_to_same(drawn))
    {
        return {};
    }
    return fmt::format("The asset was cut from {}, but this entity draws {}, so the pieces do not match what is drawn. "
                       "Pick a Destructible made from {}, or press Make From Model.",
                       source.name(),
                       drawn.name(),
                       drawn.name());
}

/// The proportions of @p scale: each side's size over the largest side's.
auto get_proportions(const math::vec3& scale) -> math::vec3
{
    const math::vec3 size = math::abs(scale);
    const float largest = std::max({size.x, size.y, size.z});
    return largest > 0.0f ? size / largest : math::vec3(1.0f);
}

/// @p scale for a sentence, rounded as a Destructible's cut scale is: "2 x 2 x 0.3".
auto describe_scale(const math::vec3& scale) -> std::string
{
    const math::vec3 rounded = asset_actions::round_destructible_cut_scale(scale);
    return fmt::format("{:g} x {:g} x {:g}", rounded.x, rounded.y, rounded.z);
}

/// Why the pieces of @p loaded, the asset of @p data, look stretched: the entity is drawn in other proportions than
/// the asset was cut for. Empty when they match or the asset is not loaded.
auto get_destructible_scale_problem(destructible_component& data, const destructible* loaded) -> std::string
{
    const auto owner = data.get_owner();
    const auto* transform = owner ? owner.try_get<transform_component>() : nullptr;
    if(transform == nullptr || loaded == nullptr)
    {
        return {};
    }
    const auto& drawn = transform->get_scale_global();
    const auto& cut = loaded->recipe.cut_scale;
    const math::vec3 ratio = get_proportions(drawn) / math::max(get_proportions(cut), math::vec3(1e-6f));
    const float most = std::max({ratio.x, ratio.y, ratio.z});
    const float least = std::min({ratio.x, ratio.y, ratio.z});
    if(least > 0.0f && most / least < 1.25f)
    {
        return {};
    }
    return fmt::format("The asset was cut for a scale of {}, and this entity is drawn at {}, so its pieces look "
                       "stretched. Press Make From Model to cut the model for this scale.",
                       describe_scale(cut),
                       describe_scale(drawn));
}

/// What the inspector shows of @p data in this draw: its loaded asset and why its pieces do not fit what is drawn.
auto get_destructible_status(destructible_component& data) -> destructible_status
{
    destructible_status status;
    status.loaded = data.get_loaded_asset();
    status.model_problem = get_destructible_model_problem(data, status.loaded.get());
    if(status.model_problem.empty())
    {
        status.scale_problem = get_destructible_scale_problem(data, status.loaded.get());
    }
    return status;
}

/// The Destructible row says what keeps the object from breaking into the pieces it draws.
void add_destructible_asset_notes(destructible_component& data, const destructible_status& status, row_notes& notes)
{
    if(data.get_asset().id().empty())
    {
        notes.add(DESTRUCTIBLE_ASSET_ROW,
                  {true,
                   has_drawn_mesh(data.get_owner()) ? "Pick a Destructible asset, or press Make From Model to cut the mesh this "
                                          "entity draws."
                                        : "Pick a Destructible asset, or use Make Destructible on a model in the "
                                          "Content Browser."});
    }
    else if(auto problem = get_destructible_asset_problem(data.get_asset()); !problem.empty())
    {
        notes.add(DESTRUCTIBLE_ASSET_ROW, {true, std::move(problem)});
    }
    if(!status.model_problem.empty())
    {
        notes.add(DESTRUCTIBLE_ASSET_ROW, {true, status.model_problem});
    }
    else if(!status.scale_problem.empty())
    {
        notes.add(DESTRUCTIBLE_ASSET_ROW, {false, status.scale_problem});
    }
}

/// The Shapes row says when nothing can collide with the body, and offers the shape of the mesh the entity draws.
void add_physics_shape_note(rtti::context& ctx, entt::handle owner, row_notes& notes)
{
    const auto problem = find_body_shape_problem(owner);
    if(problem.empty())
    {
        return;
    }
    row_note note;
    note.text = std::string(problem);
    if(has_drawn_mesh(owner))
    {
        note.fix_label = "Fit to Model";
        note.fix_tooltip = "Gives the body the box, sphere, capsule or cylinder that encloses the mesh this entity draws.";
        note.fix = [&ctx, owner]()
        {
            editor_actions::fit_physics_shapes_to_models(ctx, multi_edit::get_targets(owner));
        };
    }
    notes.add(PHYSICS_SHAPES_ROW, std::move(note));
}

/// The Use Gravity row says that a dynamic body without gravity stays where it is.
void add_physics_gravity_note(const physics_component& data, row_notes& notes)
{
    if(data.get_body_type() == rigidbody_type::dynamic && !data.is_using_gravity())
    {
        notes.add(PHYSICS_GRAVITY_ROW, {false, "Without gravity the body stays where it is until something pushes it."});
    }
}

/// The Anchors row says when Static Contact picks the pieces it holds.
void add_destructible_anchor_notes(const destructible_component& data, row_notes& notes)
{
    if(data.get_anchors() == destructible_anchors::static_contact)
    {
        notes.add(DESTRUCTIBLE_ANCHORS_ROW,
                  {false,
                   "The pieces that touch static colliders or terrain when the object is first damaged hold where "
                   "they stand."});
    }
}

/// Whether Make From Model is offered: while the component has no asset, one cut from another mesh, or one cut for
/// other proportions, and editor_actions::make_destructible_from_model can make one (in edit mode, for an entity that
/// draws a mesh).
auto wants_make_from_model(rtti::context& ctx, destructible_component& data, const destructible_status& status) -> bool
{
    const bool needs_asset =
        data.get_asset().id().empty() || !status.model_problem.empty() || !status.scale_problem.empty();
    return needs_asset && editor_actions::find_destructible_from_model_problem(ctx, data.get_owner()).empty();
}

/// Whether the Explode preview has pieces to show: the asset is loaded with pieces and a model draws them.
auto can_show_exploded(destructible_component& data, const destructible_status& status) -> bool
{
    const auto owner = data.get_owner();
    return owner && owner.all_of<model_component>() && status.loaded != nullptr;
}

/// Whether the Explode preview of @p entity is ended by drawing it whole: in edit mode, while its scene exists (a
/// handle kept across frames can outlive its scene). Play draws the object whole on its first frame by itself.
auto can_end_explode_preview(rtti::context& ctx, entt::handle entity) -> bool
{
    return !is_play_mode_active(ctx) && scene::is_live_registry(entity.registry()) && entity.valid();
}

/// A read-only row of the destructible's play state: @p label, its @p tooltip, and @p value.
void draw_destructible_stat_row(const char* label, const char* tooltip, const std::string& value)
{
    property_layout layout(label, tooltip);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(value.c_str());
}

/// What broke while playing: the pieces, the parts that broke off and the bonds that broke.
void draw_destructible_play_rows(const destructible_component& data)
{
    destructible_part_count broken_off;
    std::uint32_t broken_bond_count = 0;
    std::uint32_t bond_count = 0;
    if(const auto& runtime = data.get_runtime())
    {
        broken_off = runtime->count_broken_off();
        broken_bond_count = runtime->graph.get_broken_bond_count();
        bond_count = runtime->graph.get_bond_count();
    }
    else if(const auto loaded = data.get_loaded_asset())
    {
        bond_count = std::uint32_t(loaded->bonds.size());
    }

    draw_property_header("Damage", true);
    draw_destructible_stat_row("Pieces", "The pieces the object breaks into.", std::to_string(data.get_piece_count()));
    draw_destructible_stat_row("Broken-Off Parts",
                               "The parts that broke off the object and are still in the scene, and the pieces they "
                               "hold.",
                               broken_off.parts == 0 ? std::string("None")
                                                     : fmt::format("{} ({} {})",
                                                                   broken_off.parts,
                                                                   broken_off.pieces,
                                                                   broken_off.pieces == 1 ? "piece" : "pieces"));
    draw_destructible_stat_row("Bonds",
                               "The bonds between touching pieces that broke, of all the object's bonds.",
                               bond_count == 0 ? std::string("None")
                                               : fmt::format("{} of {} broken ({:.1f}%)",
                                                             broken_bond_count,
                                                             bond_count,
                                                             100.0 * double(broken_bond_count) / double(bond_count)));
}
} // namespace physics_inspector_detail

auto inspector_ragdoll_component::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<ragdoll_component&>();
    ImGui::PushID("ragdoll_tools");
    physics_inspector_detail::draw_ragdoll_status(ctx, data);
    auto result = draw_auto_setup(ctx, data);
    ImGui::PopID();
    ImGui::Spacing();
    const auto properties = inspect_var_properties(ctx, var, var_proxy, info, custom);
    result.changed |= properties.changed;
    result.edit_finished |= properties.edit_finished;
    result.change_recorded |= properties.change_recorded;
    return result;
}

auto inspector_ragdoll_component::draw_auto_setup(rtti::context& ctx, ragdoll_component& data) -> inspect_result
{
    namespace detail = physics_inspector_detail;
    inspect_result result;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * detail::TOTAL_MASS_FIELD_WIDTH);
    ImGui::DragFloat("##total_mass",
                     &total_mass_,
                     detail::TOTAL_MASS_DRAG_SPEED,
                     detail::MIN_TOTAL_MASS,
                     detail::MAX_TOTAL_MASS,
                     "%.1f kg",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltipEx("%s", detail::TOTAL_MASS_TOOLTIP);
    ImGui::SameLine();
    if(detail::draw_auto_setup_button(ctx))
    {
        ragdoll_build_options options;
        options.total_mass = total_mass_;
        const auto setup = editor_actions::auto_setup_ragdoll(ctx, data.get_owner(), options);
        auto_setup_report_ = detail::describe_setup(setup);
        auto_setup_owner_ = data.get_owner();
        result.changed = setup.is_changed;
        result.edit_finished = setup.is_changed;
        result.change_recorded = setup.is_changed;
    }
    if(!auto_setup_report_.empty() && auto_setup_owner_ == data.get_owner())
    {
        draw_inspector_hint(auto_setup_report_);
    }
    return result;
}

auto inspector_physics_component::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    namespace detail = physics_inspector_detail;
    auto& data = var.cast<physics_component&>();
    row_notes notes(var.base().data());
    detail::add_physics_shape_note(ctx, data.get_owner(), notes);
    detail::add_physics_gravity_note(data, notes);
    notes.draw_summary(var.type());
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_joint_component::inspect(rtti::context& ctx,
                                        entt::meta_any& var,
                                        const meta_any_proxy& var_proxy,
                                        const var_info& info,
                                        const entt::meta_custom& custom) -> inspect_result
{
    auto result = inspect_var_properties(ctx, var, var_proxy, info, custom);
    ImGui::PushID("joint_tools");
    ImGui::Spacing();
    physics_inspector_detail::draw_joint_status(ctx, var.cast<joint_component&>());
    ImGui::PopID();
    return result;
}

auto inspector_destructible_component::inspect(rtti::context& ctx,
                                               entt::meta_any& var,
                                               const meta_any_proxy& var_proxy,
                                               const var_info& info,
                                               const entt::meta_custom& custom) -> inspect_result
{
    namespace detail = physics_inspector_detail;
    auto& data = var.cast<destructible_component&>();
    const auto status = detail::get_destructible_status(data);
    // What the rows say about their values, each at its row: the summary names the rows that warn.
    row_notes notes(var.base().data());
    detail::add_destructible_asset_notes(data, status, notes);
    detail::add_destructible_anchor_notes(data, notes);
    if(detail::is_running_bullet(ctx))
    {
        draw_inspector_hint(detail::BULLET_DESTRUCTIBLE_HINT);
    }
    notes.draw_summary(var.type());
    auto result = draw_make_from_model(ctx, data, detail::wants_make_from_model(ctx, data, status));
    const auto properties = inspect_var_properties(ctx, var, var_proxy, info, custom);
    result.changed |= properties.changed;
    result.edit_finished |= properties.edit_finished;
    result.change_recorded |= properties.change_recorded;

    ImGui::PushID("destructible_tools");
    if(detail::is_play_mode_active(ctx))
    {
        detail::draw_destructible_play_rows(data);
    }
    else
    {
        draw_explode_row(ctx, data, detail::can_show_exploded(data, status));
    }
    ImGui::PopID();
    return result;
}

auto inspector_destructible_component::draw_make_from_model(rtti::context& ctx,
                                                           destructible_component& data,
                                                           bool is_offered) -> inspect_result
{
    namespace detail = physics_inspector_detail;
    inspect_result result;
    if(make_owner_ != data.get_owner())
    {
        make_error_.clear();
    }
    if(!is_offered)
    {
        return result;
    }
    ImGui::PushID("destructible_make");
    if(ImGui::Button(ICON_MDI_PUZZLE_OUTLINE " Make From Model"))
    {
        const auto made = editor_actions::make_destructible_from_model(ctx, data.get_owner());
        make_error_ = made.error;
        make_owner_ = data.get_owner();
        const bool is_set = made.error.empty();
        result.changed = is_set;
        result.edit_finished = is_set;
        result.change_recorded = is_set;
    }
    ImGui::SetItemTooltipEx("%s", detail::DESTRUCTIBLE_MAKE_TOOLTIP);
    ImGui::PopID();
    if(!make_error_.empty())
    {
        draw_inspector_hint(make_error_);
    }
    ImGui::Spacing();
    return result;
}

void inspector_destructible_component::draw_explode_row(rtti::context& ctx,
                                                        destructible_component& data,
                                                        bool can_explode)
{
    namespace detail = physics_inspector_detail;
    connect_frame_hook(ctx);
    const entt::handle entity = data.get_owner();
    const std::uintptr_t asset_version = data.get_asset().version();
    if(explode_entity_ != entity || explode_asset_version_ != asset_version)
    {
        // Another entity starts whole; the same one keeps its spread and shows the pieces of its new asset.
        const float spread = explode_entity_ == entity ? explode_spread_ : 0.0f;
        clear_explode_preview(ctx);
        explode_entity_ = entity;
        explode_spread_ = spread;
        explode_asset_version_ = asset_version;
    }
    is_explode_row_drawn_ = true;

    draw_property_header("Preview", true);
    {
        property_layout layout(detail::DESTRUCTIBLE_EXPLODE_LABEL, detail::DESTRUCTIBLE_EXPLODE_TOOLTIP);
        // Watching the pieces changes nothing of the object: a read-only object shows them too.
        ImGui::PushReadonlyExempt();
        ImGui::BeginDisabled(!can_explode);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##destructible_explode",
                           &explode_spread_,
                           0.0f,
                           1.0f,
                           "%.2f",
                           ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
        ImGui::PopReadonlyExempt();
    }

    if(explode_spread_ > 0.0f)
    {
        destruction::show_exploded(ctx, entity, explode_spread_);
        is_exploded_ = true;
    }
    else if(std::exchange(is_exploded_, false))
    {
        destruction::show_exploded(ctx, entity, 0.0f);
    }
}

void inspector_destructible_component::clear_explode_preview(rtti::context& ctx)
{
    if(std::exchange(is_exploded_, false) && physics_inspector_detail::can_end_explode_preview(ctx, explode_entity_))
    {
        destruction::show_exploded(ctx, explode_entity_, 0.0f);
    }
    explode_entity_ = {};
    explode_spread_ = 0.0f;
    explode_asset_version_ = 0;
}

void inspector_destructible_component::connect_frame_hook(rtti::context& ctx)
{
    if(is_frame_hook_connected_ || !ctx.has<ui_events>())
    {
        return;
    }
    ctx.get_cached<ui_events>().on_frame_ui_render.connect(sentinel_,
                                                           this,
                                                           &inspector_destructible_component::on_frame_ui_render);
    is_frame_hook_connected_ = true;
}

void inspector_destructible_component::on_frame_ui_render(rtti::context& ctx, const frame_times& times)
{
    // The Inspector draws inside the same UI frame, before or after this: a row drawn in neither the last frame nor
    // this one is no longer shown.
    const bool was_drawn = std::exchange(is_explode_row_drawn_, false);
    if(!was_drawn || physics_inspector_detail::is_play_mode_active(ctx))
    {
        clear_explode_preview(ctx);
    }
}

} // namespace unravel
