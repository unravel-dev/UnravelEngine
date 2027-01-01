#include "scene_panel.h"
#include "brush_view.h"
#include "../panel.h"
#include "../panels_defs.h"
#include "../viewport_resolution.h"
#include "../view_render_scale.h"
#include "../panel_toolbar.h"
#include "../visualization_menu.h"
#include "imgui_widgets/utils.h"
#include <editor/editing/actions/entity_actions.h>
#include <editor/editing/actions/transform_actions.h>
#include <editor/navigation/nav_status_chip.h>
#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/picking_manager.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <editor/editing/thumbnail_manager.h>
#include <editor/format/format_bytes.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <editor/events.h>
#include <editor/shortcuts.h>
#include <editor/system/project_manager.h>


#include <engine/engine.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/defaults/defaults.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/rendering/ecs/components/assao_component.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/fxaa_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/rendering/ecs/components/line_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/trail_component.h>
#include <engine/rendering/ecs/components/text_component.h>
#include <engine/rendering/ecs/components/tonemapping_component.h>

#include <engine/rendering/ecs/systems/ik_solvers.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/renderer.h>
#include <engine/ui/ecs/components/ui_document_component.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <imgui_widgets/gizmo.h>
#include <imgui_widgets/imcoolbar.h>
#include <seq/seq.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <filesystem/filesystem.h>
#include <logging/logging.h>
#include <numeric>
#include <hpp/optional.hpp>

namespace unravel
{
namespace
{

// Forward declarations
void restore_original_materials(entt::handle entity, const std::vector<asset_handle<material>>& original_materials);
void reset_preview_state();
void apply_material_preview(rtti::context& ctx,
                            entt::handle entity,
                            const std::string& material_path,
                            entt::handle& last_preview_entity,
                            std::vector<asset_handle<material>>& original_materials,
                            bool& is_previewing);
void manipulation_gizmos(bool& gizmo_at_center,
                         bool& was_using_gizmo,
                         entt::handle center,
                         entt::handle editor_camera,
                         editing_manager& em,
                         float overlay_top,
                         const line_point_edit& line_points,
                         foliage_tool& foliage);

// Material preview state
struct material_preview_state
{
    entt::handle last_preview_entity;
    std::vector<asset_handle<material>> original_materials;
    bool is_previewing = false;
    std::string current_drag_material;
};

// Global preview state
static material_preview_state g_preview_state;

// Check if a material is being dragged and get its path
auto check_material_drag(std::string& out_material_path) -> bool
{
    for(const auto& type : ex::get_suported_formats<material>())
    {
        auto payload = ImGui::GetDragDropPayload();
        if(payload && payload->IsDataType(type.c_str()))
        {
            if(payload->Data)
            {
                out_material_path =
                    std::string(reinterpret_cast<const char*>(payload->Data), std::size_t(payload->DataSize));
                out_material_path = fs::convert_to_protocol(fs::path(out_material_path)).generic_string();
                return true;
            }
        }
    }
    return false;
}

// The domain of the material at @p material_path: what dropping it in the Scene view does.
/// The domain of the material at @p material_path. A drop waits for it to load (@p wait); the drag preview, every
/// frame, does not, and takes Surface meanwhile.
auto get_dropped_material_domain(rtti::context& ctx, const std::string& material_path, bool wait) -> material_domain
{
    const auto asset = ctx.get_cached<asset_manager>().get_asset<material>(material_path);
    if(!wait)
    {
        return find_loaded_material_domain(asset).value_or(material_domain::surface);
    }
    const auto loaded = asset.get();
    return asset_handle<material>::is_empty(loaded) ? material_domain::surface : get_material_domain(*loaded);
}

// Handle material preview during drag; @p cursor is the mouse in pixels of the camera's viewport.
void handle_material_preview(rtti::context& ctx,
                             const camera_component& camera_comp,
                             const math::vec2& cursor,
                             const std::string& material_path)
{
    auto& pick_manager = ctx.get_cached<picking_manager>();
    // A decal or post-process material is never a model's: its drop places a decal or runs it on the view. Until it
    // has loaded it previews as a surface; the preview goes once its domain is known.
    if(get_dropped_material_domain(ctx, material_path, false) != material_domain::surface)
    {
        reset_preview_state();
        return;
    }

    // Check if the material path changed
    if(g_preview_state.current_drag_material != material_path)
    {
        // Restore previous preview if there was one
        if(g_preview_state.is_previewing && g_preview_state.last_preview_entity)
        {
            restore_original_materials(g_preview_state.last_preview_entity, g_preview_state.original_materials);
        }

        // Update current material
        g_preview_state.current_drag_material = material_path;
        g_preview_state.is_previewing = false;
    }

    // Query for entity under cursor to show preview
    // picking_manager handles throttling internally
    pick_manager.query_pick(cursor,
                            camera_comp.get_camera(),
                            [&ctx, material_path](entt::handle entity, const math::vec2& screen_pos)
                            {
                                apply_material_preview(ctx,
                                                       entity,
                                                       material_path,
                                                       g_preview_state.last_preview_entity,
                                                       g_preview_state.original_materials,
                                                       g_preview_state.is_previewing);
                            });
}

void queue_create_at_cursor(rtti::context& ctx,
                            const camera_component& camera_comp,
                            const math::vec2& cursor,
                            const std::string& action_name,
                            std::function<entt::handle(rtti::context&, scene&, const camera&, const math::vec2&)> producer);

/// Gives the Line or the Trail of @p entity @p dropped as its material, as one undo step. False when the entity has
/// neither.
auto set_dropped_renderer_material(editing_manager& em, entt::handle entity, const asset_handle<material>& dropped) -> bool
{
    const auto apply = [&](dynamic_renderer& renderer, const entt::meta_type& type)
    {
        auto state_before = prefab_override_context::save_component_state(entity, type);
        renderer.set_material(dropped);
        em.push_undo_stack_enabled(true);
        em.queue_action<entity_component_state_action_t>({}, entity, type, std::move(state_before));
        em.pop_undo_stack_enabled();
        return true;
    };
    if(auto* line = entity.try_get<line_component>())
    {
        return apply(*line, entt::resolve<line_component>());
    }
    if(auto* trail = entity.try_get<trail_component>())
    {
        return apply(*trail, entt::resolve<trail_component>());
    }
    return false;
}

// Handle material drop on entity; @p cursor is the mouse in pixels of the camera's viewport.
void handle_material_drop(rtti::context& ctx,
                          const camera_component& camera_comp,
                          const math::vec2& cursor,
                          const std::string& material_path)
{
    // A Decal material dropped on a surface places a decal there, laid onto it.
    const auto domain = get_dropped_material_domain(ctx, material_path, true);
    if(domain == material_domain::decal)
    {
        auto decal_material = ctx.get_cached<asset_manager>().get_asset<material>(material_path);
        queue_create_at_cursor(ctx,
                               camera_comp,
                               cursor,
                               "Drop Decal",
                               [decal_material](rtti::context& ctx, scene& scn, const camera& cam, const math::vec2& cursor) -> entt::handle
                               {
                                   return defaults::create_decal_at(ctx, scn, decal_material, cam, cursor);
                               });
        return;
    }
    // A Post Process material runs over the whole view, wherever it lands: on the scene's global volume.
    if(domain == material_domain::post_process)
    {
        auto& em = ctx.get_cached<editing_manager>();
        if(auto* scn = em.get_active_scene(ctx))
        {
            const auto post_material = ctx.get_cached<asset_manager>().get_asset<material>(material_path);
            // Dropped to show: an entry of the material switched off is switched on.
            const auto placement = editor_actions::set_post_process_material(ctx, *scn, {}, post_material, {.enabled = true});
            if(placement.entity)
            {
                em.select(placement.entity);
            }
            else
            {
                ImGui::PushNotification(ImGuiToast(ImGuiToastType_Warning, 4000, "%s", placement.error.c_str()));
            }
        }
        return;
    }
    auto& pick_manager = ctx.get_cached<picking_manager>();
    auto& am = ctx.get_cached<asset_manager>();
    auto& em = ctx.get_cached<editing_manager>();

    // Load the material asset
    auto material_asset = am.get_asset<material>(material_path);
    bool force = true;

    // Use the picking system to query what's under the cursor
    pick_manager.query_pick(
        cursor,
        camera_comp.get_camera(),
        [material_asset, &em](entt::handle entity, const math::vec2& screen_pos)
        {
            // Check if entity has a model component
            if(entity && entity.all_of<model_component>())
            {
                // Get current materials to store as old state
                auto& model_comp = entity.get<model_component>();
                const auto& current_model = model_comp.get_model();
                auto old_materials = current_model.get_shared_materials();

                em.push_undo_stack_enabled(true);

                // Create and execute the action
                em.queue_action<entity_set_materials_action_t>({}, entity, old_materials, material_asset);

                em.pop_undo_stack_enabled();
            }
            else if(entity && !set_dropped_renderer_material(em, entity, material_asset))
            {
                APPLOG_WARNING("The material was not applied. The entity under the cursor has no Model, Line or Trail.");
            }
        },
        force);
}

// Factory wrapper for viewport drops: snapshots the cursor (in pixels of the camera's viewport) and the camera,
// runs the user-supplied producer inside an undoable create_entities_action_t, and selects
// the resulting entity. No parenting action is layered - viewport drops land at scene root.
void queue_create_at_cursor(rtti::context& ctx,
                            const camera_component& camera_comp,
                            const math::vec2& cursor,
                            const std::string& action_name,
                            std::function<entt::handle(rtti::context&, scene&, const camera&, const math::vec2&)> producer)
{
    auto& em = ctx.get_cached<editing_manager>();

    em.push_undo_stack_enabled(true);
    em.queue_action<create_entities_action_t>(
        action_name,
        [&ctx, camera = camera_comp.get_camera(), cursor, producer = std::move(producer)]() -> entt::handle
        {
            auto& em = ctx.get_cached<editing_manager>();
            auto* target_scene = em.get_active_scene(ctx);
            if(!target_scene)
            {
                return {};
            }

            auto object = producer(ctx, *target_scene, camera, cursor);
            if(!object)
            {
                return {};
            }
            em.select_within_step({object});
            return object;
        });
    em.pop_undo_stack_enabled();
}

// Makes an entity of each model and prefab the drag of the asset at the path carries, as one undo step, and selects
// them. They land at the root of the scene, all at the cursor (in pixels of the camera's viewport).
void handle_placeable_drop(rtti::context& ctx,
                           const camera_component& camera_comp,
                           const math::vec2& cursor,
                           const fs::path& dropped_path)
{
    // The modifier as it is at the drop: the entities are made on a later frame.
    const bool align_to_surface = ImGui::IsKeyDown(shortcuts::modifier_drop_align_to_surface);
    editor_actions::queue_create_from_assets(
        ctx,
        editor_actions::get_action_entries(ctx, dropped_path),
        [&ctx, camera = camera_comp.get_camera(), cursor, align_to_surface, placement = hpp::optional<drop_placement>{}](
            scene& scn, const std::string& key, bool is_prefab) mutable
        {
            // Found before any of them is made: the others would land on the first.
            if(!placement)
            {
                placement = defaults::find_drop_placement(scn, camera, cursor);
            }
            return is_prefab ? defaults::create_prefab_at(ctx, scn, key, *placement, align_to_surface)
                             : defaults::create_mesh_entity_at(ctx, scn, key, *placement, align_to_surface);
        });
}

// Reset material preview state
void reset_preview_state()
{
    if(g_preview_state.is_previewing && g_preview_state.last_preview_entity)
    {
        restore_original_materials(g_preview_state.last_preview_entity, g_preview_state.original_materials);
        g_preview_state.is_previewing = false;
        g_preview_state.last_preview_entity = {};
        g_preview_state.original_materials.clear();
        g_preview_state.current_drag_material.clear();
    }
}

// ============================================================================
// Toolbar Helper Functions
// ============================================================================

/// The Scene camera's near clip in metres: close enough to work a surface from a centimetre away. Camera depth is
/// reversed, so distant surfaces keep their precision with it.
constexpr float SCENE_CAMERA_NEAR_CLIP = 0.01f;
constexpr float SCENE_CAMERA_FAR_CLIP = 10000.0f;

/// Makes the Scene panel's camera, as a reset makes it again.
auto create_scene_camera(rtti::context& ctx, scene& panel_scene) -> entt::handle
{
    auto camera_entity = defaults::create_camera_entity(ctx, panel_scene, "Scene Camera");
    camera_entity.get<camera_component>().set_near_clip(SCENE_CAMERA_NEAR_CLIP);
    camera_entity.get<camera_component>().set_far_clip(SCENE_CAMERA_FAR_CLIP);

    return camera_entity;
}

constexpr const char* SCENE_TOOLBAR_TOOLS_BAR_ID = "##scene_toolbar_tools";
constexpr const char* SCENE_TOOLBAR_VIEW_BAR_ID = "##scene_toolbar_view";
constexpr const char* SCENE_TOOLBAR_PREFAB_BAR_ID = "##scene_toolbar_prefab";
constexpr float SCENE_TOOLBAR_POPUP_ITEM_WIDTH = 270.0f;
constexpr float SCENE_TOOLBAR_POPUP_KNOB_WIDTH = 100.0f;
constexpr float SCENE_TOOLBAR_CAMERA_POPUP_WIDTH = 420.0f;
constexpr float SCENE_TOOLBAR_CAMERA_POPUP_HEIGHT = 560.0f;
constexpr float SCENE_TOOLBAR_POPUP_MIN_HEIGHT = 120.0f;
/// The tools and the view bar share the first row.
constexpr int SCENE_TOOLBAR_FIRST_ROW_BARS = 2;
/// The outline that marks prefab editing around the view's image or device.
constexpr float PREFAB_FRAME_THICKNESS = 4.0f;

struct transform_tool
{
    const char* id;
    const char* icon;
    const char* name;
    ImGuizmo::OPERATION operation;
    ImGuiKey shortcut;
    /// A scale along world axes would shear a rotated object, so these tools switch to local space.
    bool is_local_only;
};

const std::array<transform_tool, 5> TRANSFORM_TOOLS = {{
    {"##tool_translate", ICON_MDI_CURSOR_MOVE, "Translate Tool", ImGuizmo::OPERATION::TRANSLATE, shortcuts::move_tool, false},
    {"##tool_rotate", ICON_MDI_ROTATE_3D_VARIANT, "Rotate Tool", ImGuizmo::OPERATION::ROTATE, shortcuts::rotate_tool, false},
    {"##tool_scale", ICON_MDI_RELATIVE_SCALE, "Scale Tool", ImGuizmo::OPERATION::SCALE, shortcuts::scale_tool, true},
    {"##tool_universal", ICON_MDI_MOVE_RESIZE, "Transform Tool", ImGuizmo::OPERATION::UNIVERSAL, shortcuts::universal_tool, true},
    {"##tool_bounds", ICON_MDI_VECTOR_SQUARE, "Bounds Tool", ImGuizmo::OPERATION::BOUNDS, shortcuts::bounds_tool, false},
}};

// ============================================================================
// Camera Movement Helper Functions
// ============================================================================

// The reference point is a 20 m/s flight (200 m/s^2 against a drag of 10 1/s), a pan of 1 cm per
// pixel and a 96 cm dolly per wheel notch. Pan and dolly keep those ratios to the fly speed, so the
// one speed setting fits the whole navigation to the scale of the scene.
constexpr float CAMERA_REFERENCE_FLY_SPEED = 20.0f;
constexpr float CAMERA_PAN_PER_PIXEL = 0.01f / CAMERA_REFERENCE_FLY_SPEED;
constexpr float CAMERA_DOLLY_PER_NOTCH = 0.96f / CAMERA_REFERENCE_FLY_SPEED;
// The wheel changes the fly speed by 10% per notch while flying.
constexpr float CAMERA_FLY_SPEED_STEP = 1.1f;
constexpr float CAMERA_FLY_SPEED_MIN = 0.1f;
constexpr float CAMERA_FLY_SPEED_MAX = 640.0f;
constexpr float CAMERA_FLY_SPEED_BOOST = 5.0f;
// The viewport shows the fly speed for this long after the wheel changed it, at this share of its height.
constexpr float CAMERA_FLY_SPEED_HINT_DURATION = 1.5f;
constexpr float CAMERA_FLY_SPEED_HINT_HEIGHT = 0.85f;
// Mouse look in degrees per pixel.
constexpr float CAMERA_ROTATION_SPEED = 0.1f;
// A hitch must not throw the camera past the point the user was heading for.
constexpr float CAMERA_MAX_TIME_STEP = 1.0f / 30.0f;
// The orbit pivot lies on the view axis, at the depth of the selection: the focused point right
// after a focus, with no distance to carry along in between. Without a selection ahead it falls
// back to this.
constexpr float CAMERA_ORBIT_DEFAULT_DISTANCE = 10.0f;
constexpr float CAMERA_ORBIT_MIN_DISTANCE = 0.1f;

auto get_camera_fly_speed_boost() -> float
{
    return ImGui::IsKeyDown(shortcuts::modifier_camera_speed_boost) ? CAMERA_FLY_SPEED_BOOST : 1.0f;
}

void handle_middle_mouse_panning(entt::handle camera, float fly_speed)
{
    if(!ImGui::IsMouseDown(ImGuiMouseButton_Middle))
    {
        return;
    }
    // A drag is a direct manipulation: it maps pixels to distance, without the frame time and
    // without momentum.
    const ImVec2 delta_move = ImGui::GetIO().MouseDelta;
    const float pan_per_pixel = fly_speed * CAMERA_PAN_PER_PIXEL;
    auto& transform = camera.get<transform_component>();
    transform.move_by_local({-delta_move.x * pan_per_pixel, delta_move.y * pan_per_pixel, 0.0f});
}

auto get_key_axis(ImGuiKey positive_key, ImGuiKey negative_key) -> float
{
    const float positive = ImGui::IsKeyDown(positive_key) ? 1.0f : 0.0f;
    const float negative = ImGui::IsKeyDown(negative_key) ? 1.0f : 0.0f;
    return positive - negative;
}

auto collect_fly_direction(const transform_component& transform) -> math::vec3
{
    const float right = get_key_axis(shortcuts::camera_right, shortcuts::camera_left);
    const float forward = get_key_axis(shortcuts::camera_forward, shortcuts::camera_backward);
    const float up = get_key_axis(shortcuts::camera_up, shortcuts::camera_down);
    // Up / down stay on the world axis whatever the pitch.
    const math::vec3 world_up{0.0f, 1.0f, 0.0f};
    const math::vec3 direction =
        transform.get_x_axis_global() * right + transform.get_z_axis_global() * forward + world_up * up;
    const float length = math::length(direction);
    return length > 1.0f ? direction / length : direction;
}

auto handle_mouse_rotation(entt::handle camera, float rotation_speed, bool is_dragging) -> bool
{
    if(!is_dragging)
    {
        return false;
    }

    auto delta_move = ImGui::GetIO().MouseDelta;
    auto& transform = camera.get<transform_component>();

    if(delta_move.x != 0.0f || delta_move.y != 0.0f)
    {
        float dx = delta_move.x * rotation_speed;
        float dy = delta_move.y * rotation_speed;

        transform.rotate_by_euler_global({0.0f, dx, 0.0f});
        transform.rotate_by_euler_local({dy, 0.0f, 0.0f});
        return true;
    }
    return false;
}

void update_fly_drag_cursor()
{
    ImGui::WrapMousePos();
    if(ImGui::IsWindowHovered())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Cross);
    }
}

void claim_camera_orbit_modifier()
{
    // An Alt tap toggles ImGui's menu layer on release; an owned key does not count as a tap.
    ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("scene_camera_orbit"));
}

auto calc_selection_center(const std::vector<entt::handle>& selections) -> hpp::optional<math::vec3>
{
    math::bbox bounds;
    for(const auto& entity : selections)
    {
        if(!entity.valid() || !entity.all_of<transform_component>())
        {
            continue;
        }
        const math::bbox entity_bounds = defaults::calc_bounds_global(entity);
        bounds.add_point(entity_bounds.min);
        bounds.add_point(entity_bounds.max);
    }
    if(!bounds.is_populated())
    {
        return std::nullopt;
    }
    return bounds.get_center();
}

auto calc_orbit_distance(const transform_component& transform, const std::vector<entt::handle>& selections) -> float
{
    const hpp::optional<math::vec3> selection_center = calc_selection_center(selections);
    if(!selection_center)
    {
        return CAMERA_ORBIT_DEFAULT_DISTANCE;
    }
    const math::vec3 to_selection = *selection_center - transform.get_position_global();
    const float depth = math::dot(to_selection, transform.get_z_axis_global());
    return depth > CAMERA_ORBIT_MIN_DISTANCE ? depth : CAMERA_ORBIT_DEFAULT_DISTANCE;
}

/// Turns the camera as the mouse look does - yaw about the world up, pitch about its right - then puts it back
/// onto the sphere around the pivot, so the view keeps pointing at it from the same distance (or @p distance).
void orbit_camera_by(entt::handle camera,
                     const math::vec3& pivot,
                     float yaw_degrees,
                     float pitch_degrees,
                     hpp::optional<float> distance = std::nullopt)
{
    auto& transform = camera.get<transform_component>();
    const float current_distance = math::length(transform.get_position_global() - pivot);
    transform.rotate_by_euler_global({0.0f, yaw_degrees, 0.0f});
    transform.rotate_by_euler_local({pitch_degrees, 0.0f, 0.0f});
    const float orbit_distance = math::max(distance.value_or(current_distance), CAMERA_ORBIT_MIN_DISTANCE);
    transform.set_position_global(pivot - transform.get_z_axis_global() * orbit_distance);
}

auto orbit_camera(entt::handle camera, const math::vec3& pivot) -> bool
{
    const auto delta_move = ImGui::GetIO().MouseDelta;
    if(delta_move.x == 0.0f && delta_move.y == 0.0f)
    {
        return false;
    }
    orbit_camera_by(camera, pivot, delta_move.x * CAMERA_ROTATION_SPEED, delta_move.y * CAMERA_ROTATION_SPEED);
    return true;
}

auto handle_mouse_dolly(entt::handle camera, float fly_speed) -> bool
{
    // Orbit zoom: right or down moves in, at the pan's distance per pixel.
    const ImVec2 delta_move = ImGui::GetIO().MouseDelta;
    const float dolly_pixels = delta_move.x + delta_move.y;
    if(dolly_pixels == 0.0f)
    {
        return false;
    }
    auto& transform = camera.get<transform_component>();
    transform.move_by_local({0.0f, 0.0f, dolly_pixels * fly_speed * CAMERA_PAN_PER_PIXEL});
    return true;
}

// ============================================================================
// Gizmo Manipulation Helper Functions
// ============================================================================

void setup_gizmo_context(const camera_component& camera_comp)
{
    auto p = ImGui::GetItemRectMin();
    auto s = ImGui::GetItemRectSize();
    const auto& camera = camera_comp.get_camera();

    ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
    ImGuizmo::SetRect(p.x, p.y, s.x, s.y);
    ImGuizmo::SetOrthographic(camera.get_projection_mode() == projection_mode::orthographic);
}

void handle_view_manipulator(entt::handle editor_camera, const camera_component& camera_comp, float overlay_top)
{
    auto p = ImGui::GetItemRectMin();
    auto s = ImGui::GetItemRectSize();
    // The floating toolbar owns the top edge of the panel; a letterboxed image may start below it.
    p.y = ImMax(p.y, overlay_top);
    const auto& camera = camera_comp.get_camera();
    auto& camera_trans = editor_camera.get<transform_component>();

    const math::mat4 camera_view = camera.get_view().get_matrix();
    auto view = camera_view;
    static const ImVec2 view_gizmo_sz(100.0f, 100.0f);

    ImGuizmo::ViewManipulate(value_ptr(view),
                             1.0f,
                             p + ImVec2(s.x - view_gizmo_sz.x, 0.0f),
                             view_gizmo_sz,
                             ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.0f)));

    // The camera turns only when the cube turned it: a rotation taken back out of the same view differs from the
    // camera's own in its last bits, and a camera that moves every frame restarts what accumulates over still views
    // (the path tracer's samples).
    if(view == camera_view)
    {
        return;
    }
    math::transform tr = glm::inverse(view);
    camera_trans.set_rotation_local(tr.get_rotation());
}

void handle_gizmo_shortcuts(editing_manager& em)
{
    if(!ImGui::IsWindowFocused())
    {
        return;
    }
    if(ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsAnyItemActive() || ImGuizmo::IsUsing())
    {
        return;
    }

    if(ImGui::IsKeyPressed(shortcuts::universal_tool))
    {
        em.operation = ImGuizmo::OPERATION::UNIVERSAL;
    }
    if(ImGui::IsKeyPressed(shortcuts::move_tool))
    {
        em.operation = ImGuizmo::OPERATION::TRANSLATE;
    }
    if(ImGui::IsKeyPressed(shortcuts::rotate_tool))
    {
        em.operation = ImGuizmo::OPERATION::ROTATE;
    }
    if(ImGui::IsKeyPressed(shortcuts::scale_tool))
    {
        em.operation = ImGuizmo::OPERATION::SCALE;
    }
    if(ImGui::IsKeyPressed(shortcuts::bounds_tool))
    {
        em.operation = ImGuizmo::OPERATION::BOUNDS;
    }
    if(ImGui::IsKeyPressed(shortcuts::toggle_local_global))
    {
        em.mode = em.mode == ImGuizmo::MODE::LOCAL ? ImGuizmo::MODE::WORLD : ImGuizmo::MODE::LOCAL;
    }
}

void setup_snap_data(editing_manager& em, float*& snap, float*& bounds_snap, float bounds_snap_data[3])
{
    snap = nullptr;
    bounds_snap = nullptr;

    if(!ImGui::IsKeyDown(shortcuts::modifier_snapping))
    {
        return;
    }

    bounds_snap = bounds_snap_data;

    if(em.operation == ImGuizmo::OPERATION::TRANSLATE)
    {
        snap = &em.snap_data.translation_snap[0];
    }
    else if(em.operation == ImGuizmo::OPERATION::ROTATE)
    {
        snap = &em.snap_data.rotation_degree_snap;
    }
    else if(em.operation == ImGuizmo::OPERATION::SCALE)
    {
        snap = &em.snap_data.scale_snap;
    }
}

auto calculate_center_pivot(const std::vector<entt::handle*>& selections) -> math::vec3
{
    math::vec3 pivot{0.0f, 0.0f, 0.0f};
    size_t points = 0;

    for(const auto& sel : selections)
    {
        if(sel && *sel)
        {
            auto& sel_transform_comp = sel->get<transform_component>();
            pivot += sel_transform_comp.get_position_global();
            points++;
        }
    }

    if(points > 0)
    {
        pivot /= static_cast<float>(points);
    }

    return pivot;
}

void setup_gizmo_pivot(bool gizmo_at_center,
                       entt::handle center,
                       const std::vector<entt::handle*>& selections,
                       entt::handle active_selection)
{
    auto& center_transform_comp = center.get<transform_component>();
    auto& transform_comp = active_selection.get<transform_component>();

    auto trans_global = transform_comp.get_transform_global();
    center_transform_comp.set_transform_global(trans_global);

    if(gizmo_at_center)
    {
        math::vec3 pivot = calculate_center_pivot(selections);
        center_transform_comp.set_position_global(pivot);
    }
}

struct bounds_manipulation_result_t
{
    fsize_t initial_area{};
    math::vec3 initial_position{};

    fsize_t new_area{};
    math::vec3 new_position{};
};

auto handle_component_bounds_manipulation(entt::handle active_selection,
                                          fsize_t area,
                                          const camera_component& camera_comp,
                                          editing_manager& em,
                                          float* snap,
                                          float bounds_snap_data[3],
                                          float* bounds_snap) -> hpp::optional<bounds_manipulation_result_t>
{
    auto& transform_comp = active_selection.get<transform_component>();
    const auto& camera = camera_comp.get_camera();

    // Store initial state for undo/redo
    fsize_t initial_area = area;
    math::vec3 initial_position = transform_comp.get_position_global();

    // Local-space half-extents = 0.5 in X & Y, zero thickness in Z
    float bounds[6] = {
        -0.5f,
        -0.5f,
        0.0f, // min x, y, z
        0.5f,
        0.5f,
        0.0f // max x, y, z
    };

    math::transform model_tr;
    model_tr.set_position(transform_comp.get_position_global());
    model_tr.set_rotation(transform_comp.get_rotation_global());
    model_tr.set_scale(math::vec3(area.width, area.height, 1.0f));

    math::mat4 output = model_tr;

    const bool is_changed = ImGuizmo::Manipulate(camera.get_view(),
                                                 camera.get_projection_unjittered(),
                                                 ImGuizmo::BOUNDS,
                                                 em.mode,
                                                 math::value_ptr(output),
                                                 nullptr,
                                                 snap,
                                                 bounds,
                                                 bounds_snap);

    if(is_changed)
    {
        math::transform output_tr = output;
        const auto& scale = output_tr.get_scale();
        const auto& trans = output_tr.get_translation();

        // Create new area and position
        fsize_t new_area{scale.x, scale.y};
        math::vec3 new_position = trans;
        bounds_manipulation_result_t result;
        result.initial_area = initial_area;
        result.initial_position = initial_position;
        result.new_area = new_area;
        result.new_position = new_position;
        return result;
    }

    return hpp::nullopt;
}

auto handle_text_component_bounds_manipulation(entt::handle active_selection,
                                               const camera_component& camera_comp,
                                               editing_manager& em,
                                               float* snap,
                                               float bounds_snap_data[3],
                                               float* bounds_snap) -> bool
{
    auto text_comp = active_selection.try_get<text_component>();
    if(!text_comp)
    {
        return false;
    }

    auto area = text_comp->get_area();
    if(!area.is_valid())
    {
        return false;
    }

    auto result = handle_component_bounds_manipulation(active_selection,
                                                       area,
                                                       camera_comp,
                                                       em,
                                                       snap,
                                                       bounds_snap_data,
                                                       bounds_snap);
    if(!result)
    {
        return false;
    }

    const auto& initial_area = result->initial_area;
    const auto& initial_position = result->initial_position;
    const auto& new_area = result->new_area;
    const auto& new_position = result->new_position;

    // Create composite action with both text bounds and transform changes
    auto composite_action = std::make_shared<composite_action_t>();

    // Add text bounds action
    composite_action->add_sub_action(
        std::make_shared<entity_set_text_bounds_action_t>(active_selection, initial_area, new_area));

    // Add global transform action for the center entity
    composite_action->add_sub_action(
        std::make_shared<transform_move_global_action_t>(active_selection, initial_position, new_position));

    // Execute the composite action
    em.push_undo_stack_enabled(true);
    em.do_action("Text Bounds Manipulation", composite_action);
    em.pop_undo_stack_enabled();

    return true;
}

auto handle_ui_document_component_bounds_manipulation(entt::handle active_selection,
                                                      const camera_component& camera_comp,
                                                      editing_manager& em,
                                                      float* snap,
                                                      float bounds_snap_data[3],
                                                      float* bounds_snap) -> bool
{
    auto ui_document_comp = active_selection.try_get<ui_document_component>();
    if(!ui_document_comp)
    {
        return false;
    }

    if(ui_document_comp->render_mode == ui_render_mode::screen_space_overlay)
    {
        return false;
    }

    if(!ui_document_comp->size.is_valid())
    {
        return false;
    }
    auto area = ui_document_comp->get_world_space_scale();

    auto result = handle_component_bounds_manipulation(active_selection,
                                                       fsize_t(area.x, area.y),
                                                       camera_comp,
                                                       em,
                                                       snap,
                                                       bounds_snap_data,
                                                       bounds_snap);
    if(!result)
    {
        return false;
    }

    const auto& initial_area = fsize_t(result->initial_area.width * ui_document_comp->pixels_per_world_unit,
                                       result->initial_area.height * ui_document_comp->pixels_per_world_unit);
    const auto& initial_position = result->initial_position;
    const auto& new_area = fsize_t(result->new_area.width * ui_document_comp->pixels_per_world_unit,
                                   result->new_area.height * ui_document_comp->pixels_per_world_unit);
    const auto& new_position = result->new_position;

    // Create composite action with both text bounds and transform changes
    auto composite_action = std::make_shared<composite_action_t>();

    usize32_t initial_area_size = usize32_t(initial_area.width, initial_area.height);
    usize32_t new_area_size = usize32_t(new_area.width, new_area.height);
    // Add text bounds action
    composite_action->add_sub_action(
        std::make_shared<entity_set_ui_document_component_bounds_action_t>(active_selection,
                                                                           initial_area_size,
                                                                           new_area_size));

    // Add global transform action for the center entity
    composite_action->add_sub_action(
        std::make_shared<transform_move_global_action_t>(active_selection, initial_position, new_position));

    // Execute the composite action
    em.push_undo_stack_enabled(true);
    em.do_action("UI Document Size Manipulation", composite_action);
    em.pop_undo_stack_enabled();

    return true;
}

/// The radius of a line point's handle, and how near the mouse must be to be on it, in pixels.
constexpr float LINE_POINT_HANDLE_RADIUS = 5.0f;
constexpr float LINE_POINT_HOVER_RADIUS = 7.0f;
constexpr ImU32 LINE_POINT_COLOR = IM_COL32(255, 255, 255, 230);
constexpr ImU32 LINE_POINT_HOVERED_COLOR = IM_COL32(255, 200, 60, 255);
constexpr ImU32 LINE_POINT_PICKED_COLOR = IM_COL32(255, 140, 0, 255);
constexpr ImU32 LINE_POINT_OUTLINE_COLOR = IM_COL32(20, 20, 20, 255);

/// The entity whose points the Scene view edits: the one entity selected, when it has a Line or a Nav Link.
auto find_edited_line(editing_manager& em) -> entt::handle
{
    const auto selections = em.try_get_selections_as<entt::handle>();
    const bool is_one_entity = selections.size() == 1 && selections.front() != nullptr && selections.front()->valid();
    if(!is_one_entity || !selections.front()->all_of<transform_component>() ||
       !selections.front()->any_of<line_component, nav_link_component>())
    {
        return {};
    }
    return *selections.front();
}

/// Where the edited points of @p entity are in the world: a Line's points, or a Nav Link's start and end.
auto get_edited_points_world(entt::handle entity) -> std::vector<math::vec3>
{
    std::vector<math::vec3> points;
    const auto& world = entity.get<transform_component>().get_transform_global();
    if(const auto* line = entity.try_get<line_component>())
    {
        const size_t count = std::min(line->points.size(), line_component::MAX_POINTS);
        points.reserve(count);
        for(size_t i = 0; i < count; ++i)
        {
            const math::transform::position_t point(line->points[i]);
            points.emplace_back(line->world_space ? point : world.transform_coord(point));
        }
    }
    else if(const auto* link = entity.try_get<nav_link_component>())
    {
        points.emplace_back(world.transform_coord(math::transform::position_t(link->start)));
        points.emplace_back(world.transform_coord(math::transform::position_t(link->end)));
    }
    return points;
}

/// Where a point at @p position shows in the view's image; false behind the camera and outside the image.
auto find_line_point_on_screen(const line_point_edit& edit, const math::vec3& position, const camera& camera, ImVec2& screen) -> bool
{
    const auto on_window = edit.image.world_to_window(camera, position);
    if(!on_window || !edit.image.contains(*on_window))
    {
        return false;
    }
    screen = *on_window;
    return true;
}

/// The point of @p points whose handle is nearest the mouse and under it, but the picked one, whose place the gizmo
/// holds; -1 for none.
auto find_hovered_line_point(const line_point_edit& edit, const std::vector<math::vec3>& points, const camera& camera) -> int
{
    const ImVec2 mouse = ImGui::GetMousePos();
    int nearest = -1;
    float nearest_distance = LINE_POINT_HOVER_RADIUS * LINE_POINT_HOVER_RADIUS;
    for(size_t i = 0; i < points.size(); ++i)
    {
        ImVec2 screen;
        if(int(i) == edit.picked || !find_line_point_on_screen(edit, points[i], camera, screen))
        {
            continue;
        }
        const float distance = ImLengthSqr(screen - mouse);
        if(distance <= nearest_distance)
        {
            nearest = int(i);
            nearest_distance = distance;
        }
    }
    return nearest;
}

/// Whether the mouse can be on a point handle: it is over the view's image and not on the view cube, no gizmo is
/// dragged, and no other gesture of the mouse is under way. A click on a handle starts on the frame the left button
/// goes down.
auto can_hover_line_points() -> bool
{
    const bool holds_other_button = ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool drags_left = ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    return ImGui::IsItemHovered() && !ImGuizmo::IsOverViewManipulate() && !ImGuizmo::IsUsing() && !holds_other_button &&
           !drags_left;
}

/// Once a frame, right after the view's image is drawn and before its clicks are read: which entity's points are
/// edited, and which of them is under the mouse. Escape in the view hands the gizmo back to the entity.
void update_line_point_edit(line_point_edit& edit, editing_manager& em, const camera& camera, const viewport_image& image)
{
    const bool held_gizmo = edit.picked >= 0;
    const auto edited = find_edited_line(em);
    if(edited != edit.entity)
    {
        edit = {};
        edit.entity = edited;
    }
    edit.hovered = -1;
    edit.holds_press = edit.holds_press && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    if(edit.entity)
    {
        edit.image = image;
        const auto points = get_edited_points_world(edit.entity);
        const bool cancels = ImGui::IsWindowFocused() && !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing() &&
                             ImGui::IsKeyPressed(shortcuts::item_cancel, false);
        if(cancels || edit.picked >= int(points.size()))
        {
            edit.picked = -1;
        }
        if(can_hover_line_points())
        {
            edit.hovered = find_hovered_line_point(edit, points, camera);
        }
    }
    // A point that held the gizmo and is gone (another selection, a shorter list) takes the gizmo's drag with it.
    if(held_gizmo && edit.picked < 0 && ImGuizmo::IsUsing())
    {
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
    }
}

/// Whether the mouse is on a point handle, or holds a press that began on one: the view's own clicks and drags
/// (selection, the selection rectangle) stand aside.
auto is_line_point_engaged(const line_point_edit& edit) -> bool
{
    return edit.hovered >= 0 || edit.holds_press;
}

/// A click in the view on a point handle picks that point; false when the click is on no handle.
auto pick_hovered_line_point(line_point_edit& edit) -> bool
{
    if(edit.hovered < 0)
    {
        return false;
    }
    edit.picked = edit.hovered;
    edit.hovered = -1;
    edit.holds_press = true;
    return true;
}

/// Takes the picked point out of its Line, as one undo step, and hands the gizmo back to the entity. A Nav Link keeps
/// both its ends: Delete only hands the gizmo back. False when no point is picked.
auto remove_picked_line_point(line_point_edit& edit, editing_manager& em) -> bool
{
    if(!edit.entity || edit.picked < 0)
    {
        return false;
    }
    auto* line = edit.entity.try_get<line_component>();
    if(line == nullptr)
    {
        edit.picked = -1;
        return edit.entity.all_of<nav_link_component>();
    }
    if(edit.picked >= int(line->points.size()))
    {
        return false;
    }
    const auto index = size_t(edit.picked);
    auto points = line->points;
    points.erase(points.begin() + ptrdiff_t(index));
    em.push_undo_stack_enabled(true);
    em.do_action("Remove Line Point",
                 std::make_shared<entity_set_line_points_action_t>(edit.entity, line_points_edit::remove_point, index, line->points, std::move(points)));
    em.pop_undo_stack_enabled();
    edit.picked = -1;
    return true;
}

/// Draws a handle on each of @p points the view shows. Handles that would lie over the one before them are left out,
/// so a line of many points stays readable; the picked and the hovered one always show.
void draw_line_point_handles(const line_point_edit& edit, const std::vector<math::vec3>& points, const camera& camera)
{
    auto* draw_list = ImGui::GetWindowDrawList();
    const float min_gap = LINE_POINT_HANDLE_RADIUS * LINE_POINT_HANDLE_RADIUS;
    ImVec2 last_drawn(-FLT_MAX, -FLT_MAX);
    for(size_t i = 0; i < points.size(); ++i)
    {
        ImVec2 center;
        if(!find_line_point_on_screen(edit, points[i], camera, center))
        {
            continue;
        }
        const bool is_picked = int(i) == edit.picked;
        const bool is_hovered = int(i) == edit.hovered;
        if(!is_picked && !is_hovered && ImLengthSqr(center - last_drawn) < min_gap)
        {
            continue;
        }
        last_drawn = center;
        const ImU32 color = is_picked ? LINE_POINT_PICKED_COLOR : (is_hovered ? LINE_POINT_HOVERED_COLOR : LINE_POINT_COLOR);
        draw_list->AddCircleFilled(center, LINE_POINT_HANDLE_RADIUS, color);
        draw_list->AddCircle(center, LINE_POINT_HANDLE_RADIUS, LINE_POINT_OUTLINE_COLOR);
    }
    if(edit.hovered < 0)
    {
        return;
    }
    if(edit.entity.all_of<nav_link_component>())
    {
        ImGui::SetTooltip("The link's %s. Click it to move it with the gizmo, and Escape hands the gizmo back to the "
                          "entity.",
                          edit.hovered == 0 ? "start" : "end");
        return;
    }
    ImGui::SetTooltip("Point %d. Click it to move it with the gizmo. Delete removes the picked point, and Escape hands the gizmo back "
                      "to the entity.",
                      edit.hovered);
}

/// Moves the picked point to @p moved in the world, as one undo step per drag.
void set_picked_point_world(const line_point_edit& edit, const math::transform& world, const math::transform::position_t& moved, editing_manager& em)
{
    const auto index = size_t(edit.picked);
    em.push_undo_stack_enabled(true);
    if(const auto* line = edit.entity.try_get<line_component>())
    {
        auto points = line->points;
        points[index] = math::vec3(line->world_space ? moved : world.inverse_transform_coord(moved));
        // A press on the gizmo that moved nothing is no edit.
        if(points[index] != line->points[index])
        {
            em.do_action("Move Line Point",
                         std::make_shared<entity_set_line_points_action_t>(edit.entity, line_points_edit::move_point, index, line->points, std::move(points)));
        }
    }
    else if(const auto* link = edit.entity.try_get<nav_link_component>())
    {
        const bool is_end = index == 1;
        const math::vec3 old_point = is_end ? link->end : link->start;
        const math::vec3 new_point(world.inverse_transform_coord(moved));
        if(new_point != old_point)
        {
            em.do_action(is_end ? "Move Nav Link End" : "Move Nav Link Start",
                         std::make_shared<entity_set_nav_link_end_action_t>(edit.entity, is_end, old_point, new_point));
        }
    }
    em.pop_undo_stack_enabled();
}

/// Moves the picked point with a translate gizmo, as one undo step per drag.
void move_picked_line_point(const line_point_edit& edit, const math::vec3& point, const camera& camera, editing_manager& em)
{
    const auto& world = edit.entity.get<transform_component>().get_transform_global();
    const auto* line = edit.entity.try_get<line_component>();
    math::transform placed;
    placed.set_position(math::transform::position_t(point));
    if(em.mode == ImGuizmo::MODE::LOCAL && (line == nullptr || !line->world_space))
    {
        placed.set_rotation(world.get_rotation());
    }
    // The move tool's snap applies while it is the tool in use.
    const bool snaps = em.operation == ImGuizmo::OPERATION::TRANSLATE && ImGui::IsKeyDown(shortcuts::modifier_snapping);
    math::mat4 output = placed;
    ImGuizmo::AllowAxisFlip(false);
    const bool is_changed = ImGuizmo::Manipulate(camera.get_view(),
                                                 camera.get_projection_unjittered(),
                                                 ImGuizmo::OPERATION::TRANSLATE,
                                                 em.mode,
                                                 math::value_ptr(output),
                                                 nullptr,
                                                 snaps ? &em.snap_data.translation_snap[0] : nullptr,
                                                 nullptr,
                                                 nullptr);
    if(!is_changed)
    {
        return;
    }
    set_picked_point_world(edit, world, math::transform(output).get_position(), em);
}

/// The Scene view's editing of the selected entity's points: draws their handles and runs the gizmo of the one picked.
/// True while a point holds the gizmo, so the entity's own stays away.
auto handle_line_point_editing(const line_point_edit& edit, const camera_component& camera_comp, editing_manager& em) -> bool
{
    if(!edit.entity || !edit.entity.all_of<transform_component>() ||
       !edit.entity.any_of<line_component, nav_link_component>())
    {
        return false;
    }
    const auto& camera = camera_comp.get_camera();
    const auto points = get_edited_points_world(edit.entity);
    draw_line_point_handles(edit, points, camera);
    if(edit.picked < 0 || edit.picked >= int(points.size()))
    {
        return false;
    }
    // The press that picked the point is the pick's alone: the gizmo takes the next one.
    ImGuizmo::Enable(!edit.holds_press);
    move_picked_line_point(edit, points[size_t(edit.picked)], camera, em);
    ImGuizmo::Enable(true);
    return true;
}

auto handle_inverse_kinematics(entt::handle selection, entt::handle center, editing_manager& em) -> bool
{
    // Allow IK when gizmo is being used, but block for other ImGui items (like text inputs, sliders, etc.)
    bool is_gizmo_active = ImGuizmo::IsUsing();
    bool is_other_item_active = ImGui::IsAnyItemActive() && !is_gizmo_active;

    if(is_other_item_active)
    {
        return false;
    }

    auto& center_transform_comp = center.get<transform_component>();
    const math::vec3 target = center_transform_comp.get_position_global();

    // No pole: the solvers keep the chain's current bend plane, so dragging
    // rotates the limb the way the artist expects.
    //
    // A pole must NOT be derived from the gizmo here. setup_gizmo_pivot copies
    // the active selection's whole global transform - rotation included - onto
    // the gizmo every frame, and during IK the active selection is the end
    // effector. A position solve rotates the effector (its parents turn and it
    // rides along), the gizmo re-copies that rotation next frame, and the pole
    // it feeds back rotates the chain further: the limb spins. Past ~90 degrees
    // of bend it spins hard, because that is where the pole's component
    // perpendicular to the root->end axis collapses and flips sign.
    const ik_pole pole{};

    if(em.ik_data.num_nodes <= 0)
    {
        return false;
    }
    const auto num_bones = size_t(em.ik_data.num_nodes);

    ik_solver_params params;
    // Interactive dragging: iterate harder than the runtime default, the cost is
    // paid only while a shortcut is held.
    params.max_iterations = 100;

    if(ImGui::IsKeyDown(shortcuts::ik_ccd))
    {
        return ik_set_position_ccd(selection, target, pole, num_bones, params).applied;
    }
    if(ImGui::IsKeyDown(shortcuts::ik_fabrik))
    {
        return ik_set_position_fabrik(selection, target, pole, num_bones, params).applied;
    }
    if(ImGui::IsKeyDown(shortcuts::ik_two_bone))
    {
        return ik_set_position_two_bone(selection, target, pole).applied;
    }
    return false;
}

void apply_transform_delta_to_selections(const std::vector<entt::handle>& top_level_selections,
                                         const std::vector<entt::handle>& original_parents,
                                         const math::mat4& center_delta)
{
    for(size_t i = 0; i < top_level_selections.size(); ++i)
    {
        auto& sel = top_level_selections[i];
        if(!sel)
        {
            continue;
        }

        auto& sel_transform_comp = sel.get<transform_component>();

        // "old_global" is the entity's transform BEFORE we moved the center.
        math::mat4 old_global = sel_transform_comp.get_transform_global();

        // Compute the new global by applying the same delta we applied to the center
        math::mat4 new_global = center_delta * old_global;

        // Convert that new global transform back into local space for the entity's
        // actual/original parent (which we never physically changed).
        entt::handle original_parent = original_parents[i];
        if(original_parent)
        {
            const auto& parent_transform = original_parent.get<transform_component>();
            math::mat4 parent_global = parent_transform.get_transform_global();
            math::mat4 parent_global_inv = glm::inverse(parent_global);

            math::mat4 new_local = parent_global_inv * new_global;
            sel_transform_comp.set_transform_local(math::transform(new_local));
        }
        else
        {
            // If no valid parent, the new local == new global
            sel_transform_comp.set_transform_local(math::transform(new_global));
        }
    }
}

/// The parts of a transform a gizmo drag edits: those of the handle it holds.
struct transform_edit_parts
{
    bool position{};
    bool rotation{};
    bool scale{};

    auto any() const -> bool
    {
        return position || rotation || scale;
    }
};

auto get_edited_parts(ImGuizmo::MOVETYPE handle) -> transform_edit_parts
{
    transform_edit_parts parts;
    parts.position = handle >= ImGuizmo::MT_MOVE_X && handle <= ImGuizmo::MT_MOVE_SCREEN;
    parts.rotation = handle >= ImGuizmo::MT_ROTATE_X && handle <= ImGuizmo::MT_ROTATE_SCREEN;
    parts.scale = handle >= ImGuizmo::MT_SCALE_X && handle <= ImGuizmo::MT_SCALE_XYZ;
    return parts;
}

/// Runs the gizmo of the selected tool on the center entity. Returns the parts it changed this frame.
auto handle_standard_gizmo_manipulation(entt::handle active_selection,
                                        entt::handle center,
                                        const camera_component& camera_comp,
                                        editing_manager& em,
                                        float* snap) -> transform_edit_parts
{
    auto& center_transform_comp = center.get<transform_component>();
    const auto& camera = camera_comp.get_camera();

    math::mat4 output = center_transform_comp.get_transform_global();
    math::mat4 output_delta;

    ImGuizmo::AllowAxisFlip(false);

    // The press takes the handle inside the call and the release lets go of it there, each with a change to apply, so
    // the handle is read on both sides.
    const auto held_before = ImGuizmo::GetActiveHandleType();
    const bool is_changed = ImGuizmo::Manipulate(camera.get_view(),
                                                 camera.get_projection_unjittered(),
                                                 em.operation,
                                                 em.mode,
                                                 math::value_ptr(output),
                                                 math::value_ptr(output_delta),
                                                 snap,
                                                 nullptr,
                                                 nullptr);
    const auto held = held_before != ImGuizmo::MT_NONE ? held_before : ImGuizmo::GetActiveHandleType();
    const auto edited = is_changed ? get_edited_parts(held) : transform_edit_parts{};

    if(edited.any())
    {
        math::transform delta = output_delta;

        auto perspective = center_transform_comp.get_perspective_local();
        auto skew = center_transform_comp.get_skew_local();

        if(edited.scale)
        {
            center_transform_comp.scale_by_local(delta.get_scale());
        }
        if(edited.rotation)
        {
            center_transform_comp.rotate_by_global(delta.get_rotation());
        }
        if(edited.position)
        {
            center_transform_comp.move_by_global(delta.get_translation());
        }

        center_transform_comp.set_skew_local(skew);
        center_transform_comp.set_perspective_local(perspective);
    }

    return edited;
}

void manipulation_gizmos(bool& gizmo_at_center,
                         bool& was_using_gizmo,
                         entt::handle center,
                         entt::handle editor_camera,
                         editing_manager& em,
                         float overlay_top,
                         const line_point_edit& line_points,
                         foliage_tool& foliage)
{
    auto& camera_trans = editor_camera.get<transform_component>();
    auto& camera_comp = editor_camera.get<camera_component>();

    setup_gizmo_context(camera_comp);
    ImGuizmo::Enable(true);
    handle_view_manipulator(editor_camera, camera_comp, overlay_top);
    handle_gizmo_shortcuts(em);

    auto active_sel = em.try_get_active_selection_as<entt::handle>();
    if(!active_sel || !active_sel->valid() || !active_sel->all_of<transform_component>())
    {
        return;
    }

    float bounds_snap_data[3] = {0.1f, 0.1f, 0.0f};
    float* snap = nullptr;
    float* bounds_snap = nullptr;

    setup_snap_data(em, snap, bounds_snap, bounds_snap_data);

    // A plant selected in the Foliage entity takes the gizmo from the entity.
    if(foliage.manipulate_plant(engine::context(), em, camera_comp.get_camera(), snap))
    {
        return;
    }

    if(handle_line_point_editing(line_points, camera_comp, em))
    {
        return;
    }
    // A press on a point handle is that handle's alone: the entity's gizmo under it does not take it too.
    ImGuizmo::Enable(line_points.hovered < 0);

    auto selections = em.try_get_selections_as<entt::handle>();
    setup_gizmo_pivot(gizmo_at_center, center, selections, *active_sel);

    // Store initial center transform before any manipulation
    auto& center_transform_comp = center.get<transform_component>();
    math::mat4 center_initial_global = center_transform_comp.get_transform_global();

    auto top_level_selections =
        transform_component::get_top_level_entities(em.try_get_selections_as_copy<entt::handle>());

    std::vector<entt::handle> original_parents;
    std::vector<math::transform> original_transforms;
    original_parents.reserve(top_level_selections.size());
    original_transforms.reserve(top_level_selections.size());

    // Store initial state before any manipulation
    for(const auto& sel : top_level_selections)
    {
        if(sel)
        {
            auto& sel_transform_comp = sel.get<transform_component>();
            original_parents.emplace_back(sel_transform_comp.get_parent());
            original_transforms.emplace_back(sel_transform_comp.get_transform_local());
        }
    }

    bool bounds_changed = false;
    // Handle text component bounds manipulation for non-rotate/scale operations
    if(em.operation != ImGuizmo::ROTATE && em.operation != ImGuizmo::SCALE && top_level_selections.size() == 1)
    {
        bounds_changed = handle_text_component_bounds_manipulation(*active_sel,
                                                                   camera_comp,
                                                                   em,
                                                                   snap,
                                                                   bounds_snap_data,
                                                                   bounds_snap);

        bounds_changed = handle_ui_document_component_bounds_manipulation(*active_sel,
                                                                          camera_comp,
                                                                          em,
                                                                          snap,
                                                                          bounds_snap_data,
                                                                          bounds_snap);
    }

    transform_edit_parts edited;
    // Handle standard gizmo manipulation for non-bounds operations
    if(em.operation != ImGuizmo::BOUNDS)
    {
        edited = handle_standard_gizmo_manipulation(*active_sel, center, camera_comp, em, snap);
    }

    // After all manipulations, compute the delta and apply it to all selections.
    // IMPORTANT: only rewrite locals when the gizmo/bounds actually moved. Reconstructing
    // from a mat4 every frame (even with an identity delta) drops the authored Euler hint
    // and makes inspector XYZ jump at gimbal lock after typing e.g. Y=90.
    math::mat4 center_final_global = center_transform_comp.get_transform_global();
    math::mat4 center_delta = center_final_global * glm::inverse(center_initial_global);
    const bool should_apply_gizmo_delta = edited.any() || bounds_changed;

    auto batch_action = std::make_shared<composite_action_t>();
    // Apply transforms and create undoable actions
    for(size_t i = 0; i < top_level_selections.size(); ++i)
    {
        auto& sel = top_level_selections[i];
        if(sel)
        {
            bool ik_keys_down = ImGui::IsKeyDown(shortcuts::ik_ccd) || ImGui::IsKeyDown(shortcuts::ik_fabrik) ||
                                ImGui::IsKeyDown(shortcuts::ik_two_bone);

            if(ik_keys_down)
            {
                // When IK is active, only the center entity (gizmo target) is moved by the gizmo.
                // IK algorithm adjusts parent bones to make the end effector reach the target.
                // Do NOT apply any direct transform to the selection - let IK handle it.
                handle_inverse_kinematics(sel, center, em);
                continue;
            }

            if(!should_apply_gizmo_delta)
            {
                continue;
            }

            // Apply transform delta to each selection (normal case when IK is not active)
            auto& sel_transform_comp = sel.get<transform_component>();
            math::mat4 old_global = sel_transform_comp.get_transform_global();
            math::mat4 new_global = center_delta * old_global;

            // Convert to local space based on parent
            entt::handle original_parent = original_parents[i];
            math::transform new_local_transform;

            if(original_parent)
            {
                const auto& parent_transform = original_parent.get<transform_component>();
                math::mat4 parent_global = parent_transform.get_transform_global();
                math::mat4 parent_global_inv = glm::inverse(parent_global);
                math::mat4 new_local = parent_global_inv * new_global;
                new_local_transform = math::transform(new_local);
            }
            else
            {
                // If no valid parent, the new local == new global
                new_local_transform = math::transform(new_global);
            }

            // Apply the new transform
            sel_transform_comp.set_transform_local(new_local_transform);
            // Create undoable action if there was a manipulation
            if(edited.any())
            {
                // if(ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    bool position = edited.position;
                    bool rotation = edited.rotation;
                    bool scale = edited.scale;
                    bool skew = false;

                    if(top_level_selections.size() > 1)
                    {
                        position = true;
                    }

                    // batch_action->add_sub_action(std::make_shared<transform_manipulation_action_t>(
                    //     sel,
                    //     original_transforms[i],
                    //     new_local_transform,
                    //     position, rotation, scale, skew));

                    auto composite_action = std::make_shared<composite_action_t>();

                    if(position)
                    {
                        composite_action->add_sub_action(
                            std::make_shared<transform_move_action_t>(sel,
                                                                      original_transforms[i].get_position(),
                                                                      new_local_transform.get_position()));
                    }
                    if(rotation)
                    {
                        composite_action->add_sub_action(
                            std::make_shared<transform_rotate_action_t>(sel,
                                                                        original_transforms[i].get_rotation(),
                                                                        new_local_transform.get_rotation()));
                    }
                    if(scale)
                    {
                        composite_action->add_sub_action(
                            std::make_shared<transform_scale_action_t>(sel,
                                                                       original_transforms[i].get_scale(),
                                                                       new_local_transform.get_scale()));
                    }
                    if(skew)
                    {
                        composite_action->add_sub_action(
                            std::make_shared<transform_skew_action_t>(sel,
                                                                      original_transforms[i].get_skew(),
                                                                      new_local_transform.get_skew()));
                    }

                    batch_action->add_sub_action(composite_action);
                }
            }
        }
    }

    if(batch_action->sub_actions.size() > 0)
    {
        em.push_undo_stack_enabled(true);
        em.do_action("Transform Manipulation", batch_action);
        em.pop_undo_stack_enabled();
    }
    ImGuizmo::Enable(true);
}

// Process drag and drop for assets
void process_drag_drop_target(rtti::context& ctx, const camera_component& camera_comp, const viewport_image& image)
{
    if(!ImGui::BeginDragDropTarget())
    {
        // If we were previewing and drag ended without dropping, restore materials
        reset_preview_state();
        return;
    }

    // Where a drop lands: the mouse in pixels of the camera's viewport.
    const math::vec2 cursor = image.get_mouse_in_view();

    // Set cursor based on whether payload is being accepted
    if(ImGui::IsDragDropPayloadBeingAccepted())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

        // Check for material drag and show preview
        std::string material_path;
        if(check_material_drag(material_path))
        {
            handle_material_preview(ctx, camera_comp, cursor, material_path);
        }
    }
    else
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
        reset_preview_state();
    }

    // Handle material drop
    for(const auto& type : ex::get_suported_formats<material>())
    {
        auto payload = ImGui::AcceptDragDropPayload(type.c_str());
        if(payload != nullptr)
        {
            std::string absolute_path(reinterpret_cast<const char*>(payload->Data), std::size_t(payload->DataSize));
            std::string key = fs::convert_to_protocol(fs::path(absolute_path)).generic_string();

            // Clear preview state since we're actually dropping now
            reset_preview_state();

            handle_material_drop(ctx, camera_comp, cursor, key);
        }
    }

    // Handle mesh and prefab drops
    for(const auto* formats : {&ex::get_suported_formats<mesh>(), &ex::get_suported_formats<prefab>()})
    {
        for(const auto& type : *formats)
        {
            auto payload = ImGui::AcceptDragDropPayload(type.c_str());
            if(payload != nullptr)
            {
                // Clear preview state
                reset_preview_state();

                std::string absolute_path(reinterpret_cast<const char*>(payload->Data), std::size_t(payload->DataSize));
                handle_placeable_drop(ctx, camera_comp, cursor, absolute_path);
            }
        }
    }

    ImGui::EndDragDropTarget();
}

// Helper function to restore original materials
void restore_original_materials(entt::handle entity, const std::vector<asset_handle<material>>& original_materials)
{
    if(!entity || !entity.all_of<model_component>() || original_materials.empty())
        return;

    auto& model_comp = entity.get<model_component>();
    class model model_copy = model_comp.get_model();

    // Restore original materials
    for(size_t i = 0; i < original_materials.size() && i < model_copy.get_shared_materials().size(); ++i)
    {
        model_copy.set_shared_material(original_materials[i], i);
    }

    // Update the model
    model_comp.set_model(model_copy);
}

// Apply material preview to an entity and save original materials for restoration
void apply_material_preview(rtti::context& ctx,
                            entt::handle entity,
                            const std::string& material_path,
                            entt::handle& last_preview_entity,
                            std::vector<asset_handle<material>>& original_materials,
                            bool& is_previewing)
{
    // If entity is invalid, restore previous preview if there was one
    if(!entity)
    {
        if(is_previewing && last_preview_entity)
        {
            restore_original_materials(last_preview_entity, original_materials);
            is_previewing = false;
            last_preview_entity = {};
            original_materials.clear();
        }
        return;
    }

    // If entity changed, restore previous preview
    if(is_previewing && last_preview_entity && entity != last_preview_entity)
    {
        restore_original_materials(last_preview_entity, original_materials);
        is_previewing = false;
        original_materials.clear();
    }

    // If entity has model component and is different from last preview
    if(entity && entity.all_of<model_component>() && (!is_previewing || entity != last_preview_entity))
    {
        // Load material for preview
        auto& am = ctx.get_cached<asset_manager>();
        auto material_asset = am.get_asset<material>(material_path);

        // Store original materials for restoration
        auto& model_comp = entity.get<model_component>();
        auto& model = model_comp.get_model();

        // Save original materials if not already previewing this entity
        if(!is_previewing || entity != last_preview_entity)
        {
            original_materials.clear();
            for(const auto& mat : model.get_shared_materials())
            {
                original_materials.push_back(mat);
            }
        }

        // Apply preview material
        class model model_copy = model;
        for(size_t i = 0; i < model_copy.get_shared_materials().size(); ++i)
        {
            model_copy.set_shared_material(material_asset, i);
        }
        model_comp.set_model(model_copy);

        // Update preview state
        is_previewing = true;
        last_preview_entity = entity;
    }
}

} // namespace

// ============================================================================
// Scene Panel Implementation
// ============================================================================

scene_panel::scene_panel(imgui_panels* parent, const char* name)
    : entity_panel(parent, name)
    , fullscreen_name_(get_name() + " (Fullscreen)")
{
}

auto scene_panel::get_window_name() const -> const char*
{
    return is_fullscreen() ? fullscreen_name_.c_str() : panel_base::get_window_name();
}

void scene_panel::init(rtti::context& ctx)
{
    ctx.add<gizmo_registry>();
    gizmos_.init(ctx);

    // create editor camera
    create_scene_camera(ctx, panel_scene_);

    // create center entity
    panel_scene_.create_entity();

    ctx.get_cached<ui_events>().on_close_project.connect(sentinel_, this, &scene_panel::on_close_project);
}

void scene_panel::deinit(rtti::context& ctx)
{
    // As the editor closes, the project closes after the panels are gone.
    on_close_project(ctx);
    sentinel_.reset();
    path_tracer_.reset();
    gizmos_.deinit(ctx);
    ctx.remove<gizmo_registry>();
}

// ============================================================================
// Drag Selection Helper Functions
// ============================================================================

void scene_panel::handle_drag_selection(rtti::context& ctx, const camera& camera, editing_manager& em)
{
    // The orbit modifier hands the left drag to the camera.
    const bool is_camera_drag = is_orbiting_ || ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    if(!is_camera_drag && !ImGui::IsAnyItemHovered() && !ImGuizmo::IsOver() && ImGui::IsWindowHovered() && !is_line_point_engaged(line_point_edit_))
    {
        if(ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            drag_start_pos_ = ImGui::GetMousePos();
        }
        // Check if we should start drag selection
        if(ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            // Only start drag selection if we're not clicking on anything and not over a gizmo
            if(!is_drag_selecting_)
            {
                is_drag_selecting_ = true;
            }
        }
    }

    // Update drag selection
    if(is_drag_selecting_)
    {
        drag_current_pos_ = ImGui::GetMousePos();

        // End drag selection on mouse release
        if(ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            auto& pick_manager = ctx.get_cached<picking_manager>();
            pick_manager.cancel_pick();
            is_drag_selecting_ = false;
        }
    }
}

void scene_panel::draw_drag_selection_rect(const ImVec2& start_pos, const ImVec2& current_pos)
{
    if(start_pos.x == current_pos.x && start_pos.y == current_pos.y)
    {
        return;
    }

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    // Calculate the rectangle bounds
    ImVec2 min_pos(std::min(start_pos.x, current_pos.x), std::min(start_pos.y, current_pos.y));
    ImVec2 max_pos(std::max(start_pos.x, current_pos.x), std::max(start_pos.y, current_pos.y));

    // Draw the selection rectangle
    ImU32 rect_color = ImGui::GetColorU32(ImVec4(0.2f, 0.6f, 1.0f, 0.3f));   // Semi-transparent blue
    ImU32 border_color = ImGui::GetColorU32(ImVec4(0.2f, 0.6f, 1.0f, 0.8f)); // Solid blue border

    // Fill rectangle
    draw_list->AddRectFilled(min_pos, max_pos, rect_color);

    // Border
    draw_list->AddRect(min_pos, max_pos, border_color, 0.0f, 2.0f);
}

void scene_panel::handle_prefab_mode_changes(rtti::context& ctx)
{
    auto& em = ctx.get_cached<editing_manager>();
    bool is_prefab_mode = em.is_prefab_mode();

    // Detect when we enter prefab mode
    if(is_prefab_mode && !was_prefab_mode_)
    {
        std::array<entt::handle, 1> entities = {em.prefab_entity};
        defaults::focus_camera_on_entities(get_camera(), entities, 0.4);
    }
    // Detect when we exit prefab mode (e.g., due to external factors)
    else if(!is_prefab_mode && was_prefab_mode_)
    {
        // If we're exiting prefab mode and auto-save is enabled, save changes
        if(auto_save_prefab_ && em.edited_prefab)
        {
            em.save_prefab_changes(ctx);
        }
    }

    was_prefab_mode_ = is_prefab_mode;
}

void scene_panel::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    handle_prefab_mode_changes(ctx);

    if(!is_visible())
    {
        return;
    }

    auto& path = ctx.get_cached<rendering_system>();
    path.on_frame_update(panel_scene_, times);

    auto& em = ctx.get_cached<editing_manager>();
    if(em.is_prefab_mode())
    {
        path.on_frame_update(em.prefab_scene, times);
    }
}

void scene_panel::on_frame_before_render(rtti::context& ctx, const frame_times& times)
{
    auto& path = ctx.get_cached<rendering_system>();
    path.on_frame_before_render(panel_scene_, times);

    auto& em = ctx.get_cached<editing_manager>();
    if(em.is_prefab_mode())
    {
        path.on_frame_before_render(em.prefab_scene, times);
    }
}

auto scene_panel::begin_panel(const char* name, ImGuiWindowFlags flags) -> bool
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    bool open = panel_base::begin_panel(name, flags);
    ImGui::PopStyleVar();
    return open;
}

void scene_panel::draw_scene(rtti::context& ctx, const frame_times& times)
{
    auto& em = ctx.get_cached<editing_manager>();
    auto& path = ctx.get_cached<rendering_system>();
    auto handle = get_camera();

    if(!handle)
    {
        return;
    }

    auto& camera_comp = handle.get<camera_component>();

    // Use the appropriate scene based on mode
    auto target_scene = em.get_active_scene(ctx);

    if(target_scene)
    {
        view_render_params view{};
        view.render_screen_space = false;
        // A gizmo or a widget being dragged edits the scene: the GI follows the edit sooner while it lasts.
        view.is_being_edited = ImGuizmo::IsUsing() || ImGui::IsAnyItemActive();
        view.render_scale = view_render_scale::get_render_scale(render_scale_);
        view.render_resolution = get_render_resolution(ctx);
        // The gizmos, the grid and the selection outline draw over the image with the scene's depth.
        view.needs_output_depth = true;
        // The shapes scripts draw go with the other gizmos.
        view.draws_debug_shapes = em.show_gizmos;
        view.post_process_materials = visualization_menu_state_.show_post_process_materials;
        if(path_tracer_)
        {
            view.replace_lit_image = [this, &ctx](const rendering::lit_image& lit)
            {
                path_tracer_->set_traced_share(path_tracer_share_);
                path_tracer_->set_settings(path_tracer_settings_);
                return path_tracer_->render(ctx, lit);
            };
        }
        // The scene's monitors show what their cameras see: cameras with a Target render first, once a frame
        // whichever view renders the scene.
        path.render_target_cameras(*target_scene, times, view);
        view.culling = view_culling_.update(ctx, *target_scene, handle);
        path.render_scene(handle, camera_comp, *target_scene, times, view);
        gizmos_.on_frame_render(ctx, *target_scene, handle, *get_culling_camera(), dd_2d_);
    }
}

auto scene_panel::get_render_resolution(rtti::context& ctx) const -> usize32_t
{
    if(forced_render_width_ > 0 && forced_render_height_ > 0)
    {
        return {};
    }
    const auto preset =
        viewport_resolution::get_oriented_resolution(ctx, current_resolution_index_, resolution_orientation_);
    return preset ? viewport_resolution::get_render_resolution(*preset) : usize32_t{};
}

void scene_panel::on_frame_render(rtti::context& ctx, const frame_times& times)
{
    if(m_skip_frames_ > 0)
    {
        m_skip_frames_--;
        return;
    }

    if(!is_visible() && !is_visible_force_)
    {
        auto handle = get_camera();
        if(handle)
        {    
            auto& camera_comp = handle.get<camera_component>();
            camera_comp.get_render_view() = {};
        }
        return;
    }
    draw_scene(ctx, times);
    end_forced_frame();
}

void scene_panel::on_project_opened(rtti::context& ctx)
{
    const auto& kept = ctx.get_cached<project_manager>().get_project_editor_settings().scene_view;
    auto& em = ctx.get_cached<editing_manager>();
    em.apply_view_tools(kept.tools);
    em.grid_data = kept.grid;
    gizmo_at_center_ = kept.is_handle_at_center;
    camera_fly_speed_ = math::clamp(kept.fly_speed, CAMERA_FLY_SPEED_MIN, CAMERA_FLY_SPEED_MAX);
    stop_camera_motion();
    reset_camera(ctx);
    auto camera = get_camera();
    if(!camera || !kept.camera.is_kept)
    {
        return;
    }
    camera.get<camera_component>().set_camera(kept.camera.lens);
    auto& transform = camera.get<transform_component>();
    transform.set_position_global(kept.camera.position);
    transform.set_rotation_global(kept.camera.rotation);
}

void scene_panel::on_close_project(rtti::context& ctx)
{
    keep_view_setup(ctx);
    // A frozen view shows a place of the scene that closes.
    view_culling_.set_source(view_culling::source::own);
}

void scene_panel::keep_view_setup(rtti::context& ctx)
{
    auto& pm = ctx.get_cached<project_manager>();
    auto camera = get_camera();
    if(!pm.has_open_project() || !camera)
    {
        return;
    }
    const auto& transform = camera.get<transform_component>();
    auto& kept = pm.get_project_editor_settings().scene_view;
    kept.tools = ctx.get_cached<editing_manager>().get_view_tools();
    kept.is_handle_at_center = gizmo_at_center_;
    kept.fly_speed = camera_fly_speed_;
    kept.camera.is_kept = true;
    kept.camera.position = transform.get_position_global();
    kept.camera.rotation = transform.get_rotation_global();
    kept.camera.lens = camera.get<camera_component>().get_camera();
}

auto scene_panel::get_window_flags() const -> ImGuiWindowFlags
{
    ImGuiWindowFlags flags = ImGuiWindowFlags_None;
    if(is_fullscreen())
    {
        flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus;
    }
    return flags;
}

auto scene_panel::get_view_culling() -> view_culling&
{
    return view_culling_;
}

auto scene_panel::get_culling_camera() -> const camera*
{
    if(const auto* other = view_culling_.get_camera())
    {
        return other;
    }
    const auto own = get_camera();
    return own ? &own.get<camera_component>().get_camera() : nullptr;
}

auto scene_panel::get_output() -> gfx::frame_buffer::ptr
{
    auto camera = get_camera();
    auto* camera_comp = camera ? camera.try_get<camera_component>() : nullptr;
    if(camera_comp == nullptr)
    {
        return {};
    }
    return camera_comp->get_render_view().fbo_find("OBUFFER");
}

auto scene_panel::get_camera() -> entt::handle
{
    entt::handle camera_entity;
    panel_scene_.registry->view<camera_component>().each(
        [&](auto e, auto&& camera_comp)
        {
            camera_entity = panel_scene_.create_handle(e);
        });
    return camera_entity;
}

void scene_panel::reset_camera(rtti::context& ctx)
{
    auto camera = get_camera();
    if(camera)
    {
        scene::destroy_entity(camera);
    }
    create_scene_camera(ctx, panel_scene_);
    camera_controller_.stop();
}

auto scene_panel::get_center() -> entt::handle
{
    entt::handle center_entity;

    auto view = panel_scene_.registry->view<root_component>(entt::exclude<camera_component>);
    view.each(
        [&](auto e, auto&& comp)
        {
            center_entity = panel_scene_.create_handle(e);
        });
    return center_entity;
}

auto scene_panel::get_auto_save_prefab() const -> bool
{
    return auto_save_prefab_;
}

// ============================================================================
// Floating Toolbar
// ============================================================================

void scene_panel::update_toolbar_layout(rtti::context& ctx, const ImRect& area)
{
    auto& em = ctx.get_cached<editing_manager>();
    const float bars_width = panel_toolbar::get_bar_width(SCENE_TOOLBAR_TOOLS_BAR_ID) +
                             panel_toolbar::get_bar_width(SCENE_TOOLBAR_VIEW_BAR_ID);
    panel_toolbar::update_layout(toolbar_layout_, bars_width, SCENE_TOOLBAR_FIRST_ROW_BARS, area.GetWidth());
    const int bar_rows = toolbar_layout_.is_stacked ? 2 : 1;
    const int rows = em.is_prefab_mode() ? bar_rows + 1 : bar_rows;
    toolbar_extent_ = panel_toolbar::get_rows_extent(rows);
    const float popup_room = area.GetHeight() - toolbar_extent_ - 2.0f * panel_toolbar::get_bar_margin();
    toolbar_popup_max_height_ = ImMax(popup_room, SCENE_TOOLBAR_POPUP_MIN_HEIGHT);
}

void scene_panel::draw_toolbar(rtti::context& ctx, const ImRect& area)
{
    auto& em = ctx.get_cached<editing_manager>();
    draw_tools_bar(em, area);
    draw_view_bar(ctx, em, area);
    draw_prefab_bar(ctx, area);
}

void scene_panel::draw_tools_bar(editing_manager& em, const ImRect& area)
{
    panel_toolbar::bar_placement placement{};
    placement.area = area;
    placement.anchor = panel_toolbar::bar_anchor::left;
    if(panel_toolbar::begin_bar(SCENE_TOOLBAR_TOOLS_BAR_ID, placement))
    {
        draw_transform_tools(em);
        panel_toolbar::separator();
        draw_pivot_mode_toggle();
        draw_coordinate_system_toggle(em);
        panel_toolbar::separator();
        draw_snapping_dropdown(em);
    }
    panel_toolbar::end_bar();
}

void scene_panel::draw_view_bar(rtti::context& ctx, editing_manager& em, const ImRect& area)
{
    panel_toolbar::bar_placement placement{};
    placement.area = area;
    placement.anchor = panel_toolbar::bar_anchor::right;
    placement.row = toolbar_layout_.is_stacked ? 1 : 0;
    if(panel_toolbar::begin_bar(SCENE_TOOLBAR_VIEW_BAR_ID, placement))
    {
        viewport_resolution::draw_toolbar_dropdown(ctx,
                                                   current_resolution_index_,
                                                   resolution_orientation_,
                                                   toolbar_layout_.is_compact);
        view_render_scale::draw_toolbar_dropdown(ctx, render_scale_, toolbar_layout_.is_compact);
        panel_toolbar::separator();
        draw_grid_controls(ctx, em);
        gizmos_menu::draw_toolbar_controls(ctx, em, gizmos_menu_state_, toolbar_popup_max_height_);
        panel_toolbar::separator();
        int mode = visualize_passes_;
        visualization_menu::draw_toolbar_dropdown(mode, visualization_menu_state_);
        set_visualization_mode(mode);
        draw_inverse_kinematics_dropdown(em);
        draw_camera_dropdown(ctx);
        if(auto* scn = em.get_active_scene(ctx); scn != nullptr && !em.is_prefab_mode())
        {
            view_culling_.draw_toolbar_dropdown(*scn, toolbar_popup_max_height_);
        }
        draw_path_tracer_toggle(ctx);
        panel_toolbar::separator();
        viewport_stats_overlay::draw_toolbar_toggle(stats_overlay_state_);
    }
    panel_toolbar::end_bar();
}

void scene_panel::draw_prefab_bar(rtti::context& ctx, const ImRect& area)
{
    auto& em = ctx.get_cached<editing_manager>();
    if(!em.is_prefab_mode())
    {
        return;
    }
    panel_toolbar::bar_placement placement{};
    placement.area = area;
    placement.anchor = panel_toolbar::bar_anchor::center;
    placement.row = toolbar_layout_.is_stacked ? 2 : 1;
    if(panel_toolbar::begin_bar(SCENE_TOOLBAR_PREFAB_BAR_ID, placement))
    {
        if(panel_toolbar::button("##back_to_scene", ICON_MDI_ARROW_LEFT " Back to Scene", "Leave the prefab", true))
        {
            em.exit_prefab_mode(ctx,
                                auto_save_prefab_ ? editing_manager::save_option::yes
                                                  : editing_manager::save_option::prompt);
        }
        if(em.edited_prefab)
        {
            const std::string prefab_name = fs::path(em.edited_prefab.id()).filename().string();
            panel_toolbar::label(fmt::format("Editing Prefab: {}", prefab_name).c_str());
            panel_toolbar::separator();
            if(panel_toolbar::button("##save_prefab", ICON_MDI_CONTENT_SAVE_OUTLINE " Save", "Save the prefab"))
            {
                em.save_prefab_changes(ctx);
            }
            if(panel_toolbar::toggle("##auto_save_prefab",
                                        "Auto Save",
                                        auto_save_prefab_,
                                        "Automatically save changes when exiting prefab mode"))
            {
                auto_save_prefab_ = !auto_save_prefab_;
            }
        }
    }
    panel_toolbar::end_bar();
}

void scene_panel::draw_transform_tools(editing_manager& em)
{
    for(const auto& tool : TRANSFORM_TOOLS)
    {
        const std::string tooltip = fmt::format("{} ({})", tool.name, ImGui::GetKeyName(tool.shortcut));
        if(!panel_toolbar::toggle(tool.id, tool.icon, em.operation == tool.operation, tooltip.c_str()))
        {
            continue;
        }
        em.operation = tool.operation;
        if(tool.is_local_only)
        {
            em.mode = ImGuizmo::MODE::LOCAL;
        }
    }
}

void scene_panel::draw_pivot_mode_toggle()
{
    const char* icon = gizmo_at_center_ ? ICON_MDI_SET_CENTER : ICON_MDI_ROTATE_3D;
    const char* name = gizmo_at_center_ ? "Center" : "Pivot";
    const char* tooltip = gizmo_at_center_ ? "Tool Handle: Center\n"
                                             "The handle sits at the center of the selections' pivots.\n"
                                             "Click to place it at the active object's pivot."
                                           : "Tool Handle: Pivot\n"
                                             "The handle sits at the active object's pivot point.\n"
                                             "Click to place it at the center of the selection.";
    const std::string text = panel_toolbar::make_text(icon, name, toolbar_layout_.is_compact);
    const std::string width_text = panel_toolbar::make_text(icon, "Center", toolbar_layout_.is_compact);
    if(panel_toolbar::button("##pivot_mode", text.c_str(), tooltip, false, width_text.c_str()))
    {
        gizmo_at_center_ = !gizmo_at_center_;
    }
}

void scene_panel::draw_coordinate_system_toggle(editing_manager& em)
{
    const bool is_local = em.mode == ImGuizmo::MODE::LOCAL;
    const char* icon = is_local ? ICON_MDI_CUBE : ICON_MDI_WEB;
    const char* name = is_local ? "Local" : "Global";
    const std::string tooltip = fmt::format("Tool Coordinate System: {} ({})\nClick for {}.",
                                            name,
                                            ImGui::GetKeyName(shortcuts::toggle_local_global),
                                            is_local ? "Global" : "Local");
    const std::string text = panel_toolbar::make_text(icon, name, toolbar_layout_.is_compact);
    const std::string width_text = panel_toolbar::make_text(icon, "Global", toolbar_layout_.is_compact);
    if(panel_toolbar::button("##coordinate_system", text.c_str(), tooltip.c_str(), false, width_text.c_str()))
    {
        em.mode = is_local ? ImGuizmo::MODE::WORLD : ImGuizmo::MODE::LOCAL;
    }
}

void scene_panel::draw_snapping_dropdown(editing_manager& em)
{
    const std::string tooltip =
        fmt::format("Snapping (hold {} while dragging)", ImGui::GetKeyName(shortcuts::modifier_snapping));
    if(!panel_toolbar::begin_dropdown("##snapping", ICON_MDI_MAGNET, tooltip.c_str()))
    {
        return;
    }
    ImGui::SeparatorText("Snapping");
    ImGui::PushItemWidth(SCENE_TOOLBAR_POPUP_ITEM_WIDTH);
    ImGui::DragVecN("Translation",
                    ImGuiDataType_Float,
                    math::value_ptr(em.snap_data.translation_snap),
                    em.snap_data.translation_snap.length(),
                    0.5f,
                    nullptr,
                    nullptr,
                    "%.2f");
    ImGui::DragFloat("Rotation", &em.snap_data.rotation_degree_snap, 1.0f, 0.0f, 0.0f, "%.1f deg");
    ImGui::DragFloat("Scale", &em.snap_data.scale_snap, 1.0f, 0.0f, 0.0f, "%.2f");
    ImGui::PopItemWidth();
    panel_toolbar::end_dropdown();
}

void scene_panel::draw_grid_controls(rtti::context& ctx, editing_manager& em)
{
    view_grid& grid = em.grid_data;
    const view_grid grid_before = grid;
    if(panel_toolbar::toggle("##grid", ICON_MDI_GRID, grid.is_shown, "Show / Hide Grid"))
    {
        grid.is_shown = !grid.is_shown;
    }
    if(panel_toolbar::begin_dropdown("##grid_settings", nullptr, "Grid Settings"))
    {
        ImGui::SeparatorText("Grid");
        ImGui::PushItemWidth(SCENE_TOOLBAR_POPUP_KNOB_WIDTH);
        ImGui::LabelText("Plane", "%s", "X Z");
        ImGui::KnobSliderScalarT("Opacity", &grid.opacity, 0.0f, 1.0f);
        ImGui::Checkbox("Depth Aware", &grid.depth_aware);
        ImGui::SetItemTooltipEx("%s", "Grid is depth aware.");
        ImGui::PopItemWidth();
        panel_toolbar::end_dropdown();
    }
    // Only a change made here is the project's, as with the icons and gizmos.
    auto& saved = ctx.get_cached<project_manager>().get_project_editor_settings().scene_view.grid;
    carry_change(saved, grid_before, grid, &view_grid::is_shown);
    carry_change(saved, grid_before, grid, &view_grid::opacity);
    carry_change(saved, grid_before, grid, &view_grid::depth_aware);
}

void scene_panel::set_visualization_mode(int mode)
{
    if(mode != visualize_passes_)
    {
        // The scale means something else in each view.
        visualize_scale_ = 1.0f;
    }
    visualize_passes_ = mode;
}

void scene_panel::set_forced_render_size(uint32_t width, uint32_t height)
{
    const bool is_forced = width > 0u && height > 0u;
    forced_render_width_ = is_forced ? width : 0u;
    forced_render_height_ = is_forced ? height : 0u;
}

auto scene_panel::get_forced_render_size() const -> std::pair<uint32_t, uint32_t>
{
    return {forced_render_width_, forced_render_height_};
}

auto scene_panel::get_visualization_mode() const -> int
{
    return visualize_passes_;
}

void scene_panel::set_gi_visualize(const gi_visualize_pass::world_settings& settings)
{
    visualization_menu_state_.gi = settings;
}

auto scene_panel::get_gi_visualize() const -> const gi_visualize_pass::world_settings&
{
    return visualization_menu_state_.gi;
}

void scene_panel::set_gi_cursor_override(const hpp::optional<math::vec2>& cursor)
{
    visualization_menu_state_.gi_cursor_override = cursor;
}

auto scene_panel::get_gi_cursor_override() const -> const hpp::optional<math::vec2>&
{
    return visualization_menu_state_.gi_cursor_override;
}

void scene_panel::request_debug_popover(bool is_open, visualization_menu::popover_tab tab)
{
    visualization_menu_state_.request = is_open ? visualization_menu::popover_request::open
                                                : visualization_menu::popover_request::close;
    if(is_open)
    {
        visualization_menu_state_.tab = tab;
    }
}

void scene_panel::set_visualization_scale(float scale)
{
    visualize_scale_ = scale > 0.0f ? scale : 1.0f;
}

auto scene_panel::get_visualization_scale() const -> float
{
    return visualize_scale_;
}

auto scene_panel::set_path_tracing(rtti::context& ctx, bool is_on) -> bool
{
    if(!is_on)
    {
        path_tracer_.reset();
        return true;
    }
    if(path_tracer_)
    {
        return true;
    }
    path_tracer_ = std::make_unique<path_tracer>();
    if(!path_tracer_->init(ctx))
    {
        path_tracer_.reset();
        return false;
    }
    return true;
}

auto scene_panel::get_path_tracer() const -> const path_tracer*
{
    return path_tracer_.get();
}

void scene_panel::set_path_tracer_share(float share)
{
    path_tracer_share_ = ImClamp(share, 0.0f, 1.0f);
}

auto scene_panel::get_path_tracer_share() const -> float
{
    return path_tracer_share_;
}

void scene_panel::set_path_tracer_settings(const path_tracer_settings& settings)
{
    path_tracer_settings_ = settings.get_valid();
}

auto scene_panel::get_path_tracer_settings() const -> const path_tracer_settings&
{
    return path_tracer_settings_;
}

void scene_panel::draw_path_tracer_toggle(rtti::context& ctx)
{
    const bool is_on = path_tracer_ != nullptr;
    const char* tooltip = is_on ? "Show the rendered image again."
                                : "Show a path traced reference of this view, to compare its lighting with the "
                                  "rendered image.";
    if(panel_toolbar::toggle("##path_tracer", ICON_MDI_CAMERA_IRIS, is_on, tooltip))
    {
        set_path_tracing(ctx, !is_on);
    }
    draw_path_tracer_settings();
}

/// The path tracer's settings, in the dropdown beside its toggle.
void scene_panel::draw_path_tracer_settings()
{
    if(!panel_toolbar::begin_dropdown("##path_tracer_settings", nullptr, "Path Tracing Settings"))
    {
        return;
    }
    ImGui::SeparatorText("Path Tracing");
    ImGui::PushItemWidth(SCENE_TOOLBAR_POPUP_KNOB_WIDTH);
    auto settings = path_tracer_settings_;
    ImGui::KnobSliderScalarT("Noise Threshold", &settings.noise_threshold, 0.0f, 8.0f, "%.2f");
    ImGui::SetItemTooltipEx("%s",
                            "The noise, in steps of an 8-bit display value, below which a pixel stops taking samples, "
                            "so the samples go where the image is still noisy. At 0 every pixel takes samples for as "
                            "long as the path tracer runs.");
    ImGui::KnobSliderScalarT("Min Samples", &settings.min_samples, 2u, 1024u, "%u", ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltipEx("%s", "The samples every pixel takes before its noise decides whether it takes more.");
    ImGui::Checkbox("Show Samples", &settings.shows_samples);
    ImGui::SetItemTooltipEx("%s",
                            "Show how many samples each pixel took, from blue (few) to red (the most a pixel has), in "
                            "place of the path traced image.");
    ImGui::PopItemWidth();
    set_path_tracer_settings(settings);
    panel_toolbar::end_dropdown();
}

/// What the path tracer is doing, at the bottom right of @p view while it shows: preparing the scene, or its samples.
void scene_panel::draw_path_tracer_status(const ImRect& view) const
{
    if(!path_tracer_)
    {
        return;
    }
    std::string text;
    std::string tooltip;
    if(path_tracer_->is_preparing())
    {
        const uint32_t meshes = path_tracer_->get_scene().get_building_meshes();
        const uint32_t materials = path_tracer_->get_materials().get_compiling_count();
        text = fmt::format("Path Tracing: preparing {} mesh{} and {} material{}",
                           meshes,
                           meshes == 1 ? "" : "es",
                           materials,
                           materials == 1 ? "" : "s");
        if(meshes == 0 && materials == 0 && path_tracer_->get_scene().is_reading())
        {
            text = "Path Tracing: reading the scene's triangles";
        }
        tooltip = "The view shows the rendered image until every mesh of the scene is built and read and every material's "
                  "shader compiled.";
    }
    else
    {
        const uint32_t samples = path_tracer_->get_samples_per_pixel();
        const float active_percent = path_tracer_->get_active_share() * 100.0f;
        const bool is_converged = path_tracer_->is_converged();
        // Once pixels stop, they differ: the count is the most a pixel has.
        text = fmt::format("Path Tracing: {}{}{} sample{} per pixel",
                           is_converged ? "done, " : "",
                           active_percent < 100.0f ? "up to " : "",
                           samples,
                           samples == 1 ? "" : "s");
        if(!is_converged && active_percent < 100.0f)
        {
            // Never 100 while a pixel has stopped, never 0 while one samples.
            text += fmt::format(", {:.0f}% of pixels sampling", std::min(std::ceil(active_percent), 99.0f));
        }
        tooltip = "Samples add up while the camera, the scene and its lighting stay as they are. A change starts the "
                  "image over. A pixel stops taking samples once its noise falls below the threshold in the path "
                  "tracer's settings, and the image is done when no pixel takes more.";
        const auto& loss = path_tracer_->get_scene().get_detail_loss();
        if(loss.has_any())
        {
            text += fmt::format(" | {} of {} submeshes simplified, {} left out",
                                loss.simplified_submeshes,
                                loss.submeshes,
                                loss.left_out_submeshes);
            if(path_tracer_->get_scene().is_reading())
            {
                tooltip += "\n\nThis image is no full reference yet: finer detail is still being read.";
            }
            else
            {
                tooltip += fmt::format("\n\nThis image is no full reference. The scene's triangles take {} at full detail, more "
                                       "than the path tracer may use on this GPU. The submeshes whose loss shows least from "
                                       "here are traced at a lower level of detail, or left out when not even that fits.",
                                       format_bytes(loss.full.get_total(), 1));
            }
        }
    }
    const float padding = panel_toolbar::get_overlay_padding();
    const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
    const ImVec2 card_size(text_size.x + padding * 2.0f + ImGui::GetStyle().FramePadding.x * 2.0f,
                           ImGui::GetFrameHeight() + padding * 2.0f);
    const ImVec2 min(view.Max.x - padding - card_size.x, view.Max.y - padding - card_size.y);
    if(panel_toolbar::begin_overlay("##path_tracer_status", ImRect(min, min + card_size)))
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text.c_str());
        ImGui::SetItemTooltip("%s", tooltip.c_str());
    }
    panel_toolbar::end_overlay();
}

/**
 * The divider over @p image between the path traced image, left of it, and the rendered one, right of it, once the
 * path tracer shows its image: dragging it moves the split, a double-click splits the view in half. Its line below the
 * toolbar and its handle are small child windows, so a click on them never reaches the scene.
 */
void scene_panel::draw_path_tracer_divider(const ImRect& image)
{
    if(!path_tracer_ || path_tracer_->is_preparing() || image.GetWidth() <= 0.0f || image.GetHeight() <= 0.0f)
    {
        return;
    }
    const float frame_height = ImGui::GetFrameHeight();
    const float line_x = image.Min.x + path_tracer_share_ * image.GetWidth();
    const ImVec2 handle_center(line_x, image.GetCenter().y);
    const float handle_radius = frame_height * 0.5f;

    auto draw_list = ImGui::GetWindowDrawList();
    draw_list->AddLineV(line_x, image.Min.y, image.Max.y, IM_COL32(0, 0, 0, 160), 3.0f, ImDrawFlags_StrokeCenterBiased);
    draw_list->AddLineV(line_x, image.Min.y, image.Max.y, IM_COL32(255, 255, 255, 230));
    draw_list->AddCircleFilled(handle_center, handle_radius, ImGui::GetColorU32(ImGuiCol_PopupBg));
    draw_list->AddCircle(handle_center, handle_radius, IM_COL32(255, 255, 255, 230), 0, 1.0f);
    const ImVec2 icon_size = ImGui::CalcTextSize(ICON_MDI_ARROW_LEFT_RIGHT);
    draw_list->AddText(handle_center - icon_size * 0.5f, ImGui::GetColorU32(ImGuiCol_Text), ICON_MDI_ARROW_LEFT_RIGHT);

    // A side's name beside the handle, where that side has room for it.
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    auto draw_side_label = [&](const char* label, bool is_left)
    {
        const ImVec2 size = ImGui::CalcTextSize(label);
        const float gap = handle_radius + padding.x * 2.0f;
        const float x = is_left ? line_x - gap - size.x : line_x + gap;
        if(x - padding.x < image.Min.x || x + size.x + padding.x > image.Max.x)
        {
            return;
        }
        const ImVec2 pos(x, handle_center.y - size.y * 0.5f);
        draw_list->AddRectFilled(pos - padding,
                                 pos + size + padding,
                                 ImGui::GetColorU32(ImGuiCol_PopupBg),
                                 ImGui::GetStyle().FrameRounding);
        draw_list->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), label);
    };
    draw_side_label("Path Traced", true);
    draw_side_label("Rendered", false);

    auto drag_area = [&](const char* id, const ImVec2& min, const ImVec2& size)
    {
        const ImVec2 clamped(ImClamp(min.x, image.Min.x, image.Max.x - size.x), min.y);
        ImGui::SetCursorScreenPos(clamped);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                       ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoNav;
        if(ImGui::BeginChild(id, size, ImGuiChildFlags_None, flags))
        {
            ImGui::InvisibleButton("##drag", size);
            if(ImGui::IsItemActive())
            {
                set_path_tracer_share((ImGui::GetIO().MousePos.x - image.Min.x) / image.GetWidth());
            }
            if(ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                set_path_tracer_share(0.5f);
            }
            if(ImGui::IsItemHovered() || ImGui::IsItemActive())
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            }
            ImGui::SetItemTooltip("%s",
                                  "Drag to compare the path traced image, left of the line, with the rendered image, "
                                  "right of it. Double-click to split the view in half.");
        }
        ImGui::EndChild();
    };
    // The line's drag area leaves the toolbar's bars their clicks.
    const float line_width = frame_height * 0.4f;
    const float below_toolbar = ImGui::GetCurrentWindow()->ContentRegionRect.Min.y + toolbar_extent_ +
                                panel_toolbar::get_bar_margin();
    const float line_top = ImMax(image.Min.y, below_toolbar);
    if(line_top < image.Max.y)
    {
        drag_area("##path_tracer_divider_line",
                  ImVec2(line_x - line_width * 0.5f, line_top),
                  ImVec2(line_width, image.Max.y - line_top));
    }
    drag_area("##path_tracer_divider_handle",
              handle_center - ImVec2(handle_radius, handle_radius),
              ImVec2(handle_radius * 2.0f, handle_radius * 2.0f));
}

void scene_panel::draw_inverse_kinematics_dropdown(editing_manager& em)
{
    if(!panel_toolbar::begin_dropdown("##inverse_kinematics", ICON_MDI_CRANE, "Inverse Kinematics"))
    {
        return;
    }
    ImGui::SeparatorText("Inverse Kinematics");
    ImGui::PushItemWidth(SCENE_TOOLBAR_POPUP_ITEM_WIDTH);
    ImGui::InputInt("Nodes", &em.ik_data.num_nodes);
    ImGui::PopItemWidth();
    ImGui::SeparatorText("Shortcuts");
    ImGui::Text("CCD: %s", shortcuts::get_shortcut_name(shortcuts::ik_ccd).c_str());
    ImGui::Text("Fabrik: %s", shortcuts::get_shortcut_name(shortcuts::ik_fabrik).c_str());
    ImGui::Text("Two Bone: %s", shortcuts::get_shortcut_name(shortcuts::ik_two_bone).c_str());
    panel_toolbar::end_dropdown();
}

void scene_panel::draw_camera_dropdown(rtti::context& ctx)
{
    // The entity inspector fills the height it is given, so an auto-sized popup would collapse it.
    const float popup_height = ImMin(SCENE_TOOLBAR_CAMERA_POPUP_HEIGHT, toolbar_popup_max_height_);
    ImGui::SetNextWindowSize({SCENE_TOOLBAR_CAMERA_POPUP_WIDTH, popup_height});
    if(!panel_toolbar::begin_dropdown("##camera", ICON_MDI_CAMERA, "Scene Camera"))
    {
        return;
    }
    ImGui::SeparatorText("Scene Camera");
    if(ImGui::Button("Reset Camera"))
    {
        reset_camera(ctx);
    }
    ImGui::SetItemTooltipEx("%s", "Reset the Scene camera.");
    ImGui::SliderFloat("Fly Speed",
                       &camera_fly_speed_,
                       CAMERA_FLY_SPEED_MIN,
                       CAMERA_FLY_SPEED_MAX,
                       "%.2f m/s",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltipEx("%s", "Speed of the fly camera. The mouse wheel changes it while flying.");
    entt::meta_any cam = get_camera();
    inspect_var(ctx, cam, make_proxy(cam));
    panel_toolbar::end_dropdown();
}

void scene_panel::handle_viewport_interaction(rtti::context& ctx, const camera& camera, editing_manager& em)
{
    bool is_using = ImGuizmo::IsUsing();
    bool is_over = ImGuizmo::IsOver();
    bool is_entity = em.is_selected_type<entt::handle>();

    // Handle drag selection; the terrain brushes take the left button for their strokes.
    if(!terrain_tool_has_mouse_)
    {
        handle_drag_selection(ctx, camera, em);
    }

    if(is_drag_selection_active())
    {
        auto& pick_manager = ctx.get_cached<picking_manager>();
        // The rectangle is drawn in the window; the pick takes it in pixels of the camera's viewport.
        const auto bounds = get_drag_selection_bounds();
        const math::vec2 view_min = view_image_.to_view(bounds.first);
        const math::vec2 view_max = view_image_.to_view(bounds.second);
        const math::vec2 area = view_max - view_min;
        const math::vec2 center = view_min + area * 0.5f;

        pick_manager.request_pick(camera, em.get_select_mode(), center, area);
    }

    // Only handle single-click selection if we're not drag selecting. A click on the view cube is the cube's alone.
    if(ImGui::IsItemClicked(ImGuiMouseButton_Left) && !is_using && !is_drag_selecting_ && !terrain_tool_has_mouse_ &&
       !ImGuizmo::IsOverViewManipulate())
    {
        // A point handle under the mouse takes the click: the entity's gizmo is off while one is hovered.
        bool is_over_active_gizmo = is_over && is_entity && line_point_edit_.hovered < 0;
        if(!is_over_active_gizmo)
        {
            ImGui::SetWindowFocus();
            if(ImGui::IsKeyDown(shortcuts::modifier_camera_orbit))
            {
                begin_camera_orbit(em);
            }
            else if(!pick_hovered_line_point(line_point_edit_))
            {
                auto& pick_manager = ctx.get_cached<picking_manager>();
                pick_manager.request_pick(camera, em.get_select_mode(), view_image_.get_mouse_in_view());
            }
        }
    }

    if(ImGui::IsItemClicked(ImGuiMouseButton_Middle) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
    {
        ImGui::SetWindowFocus();
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }

    if(ImGui::IsItemReleased(ImGuiMouseButton_Middle) || ImGui::IsItemReleased(ImGuiMouseButton_Right))
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
    }
}

void scene_panel::handle_keyboard_shortcuts(editing_manager& em)
{
    bool is_delete_pressed = ImGui::IsItemKeyPressed(shortcuts::delete_item);
    // With Shift the key is Align with View, which reads the view this would move.
    bool is_focus_pressed = ImGui::IsItemKeyPressed(shortcuts::focus_selected) && !ImGui::GetIO().KeyShift;

    auto selections = em.try_get_selections_as_copy<entt::handle>();

    // Delete takes out the picked point of a Line, or the selected plant of a Foliage entity, before it takes the entity.
    if(is_delete_pressed && !remove_picked_line_point(line_point_edit_, em) &&
       !foliage_tool_.delete_selected_plant(engine::context(), em))
    {
        delete_entities(selections);
    }

    if(is_focus_pressed)
    {
        focus_entities(get_camera(), selections);
    }

    if(ImGui::IsWindowFocused())
    {
        if(ImGui::IsCombinationKeyPressed(shortcuts::select_all))
        {
            select_all_entities(engine::context());
        }
        handle_entity_shortcuts(engine::context(), selections);
    }
}

auto scene_panel::handle_camera_wheel(const math::vec3& view_direction, float fly_speed) -> bool
{
    const float wheel = ImGui::GetIO().MouseWheel;
    if(wheel == 0.0f)
    {
        return false;
    }
    if(is_dragging_)
    {
        const float stepped_speed = camera_fly_speed_ * std::pow(CAMERA_FLY_SPEED_STEP, wheel);
        camera_fly_speed_ = math::clamp(stepped_speed, CAMERA_FLY_SPEED_MIN, CAMERA_FLY_SPEED_MAX);
        camera_fly_speed_hint_time_ = CAMERA_FLY_SPEED_HINT_DURATION;
        return false;
    }
    // The dolly rides the same momentum as the flight instead of stepping the camera.
    camera_controller_.add_travel(view_direction * (wheel * fly_speed * CAMERA_DOLLY_PER_NOTCH));
    return true;
}

void scene_panel::stop_camera_motion()
{
    camera_controller_.stop();
    seq::scope::stop_all("camera_focus");
}

void scene_panel::orbit_camera_by_degrees(const math::vec3& pivot,float yaw_degrees, float pitch_degrees, hpp::optional<float> distance)
{
    auto camera = get_camera();
    if(camera && camera.all_of<transform_component>())
    {
        orbit_camera_by(camera, pivot, yaw_degrees, pitch_degrees, distance);
    }
}

auto scene_panel::get_orbit_pivot(const editing_manager& em) -> math::vec3
{
    auto camera = get_camera();
    if(!camera)
    {
        return {};
    }
    const auto& transform = camera.get<transform_component>();
    const auto selections = em.try_get_selections_as_copy<entt::handle>();
    const float distance = calc_orbit_distance(transform, selections);
    return transform.get_position_global() + transform.get_z_axis_global() * distance;
}

void scene_panel::begin_camera_orbit(const editing_manager& em)
{
    if(!get_camera())
    {
        return;
    }
    camera_orbit_pivot_ = get_orbit_pivot(em);
    is_orbiting_ = true;
    // A coast would pull the camera off the sphere around the pivot.
    camera_controller_.stop();
}

auto scene_panel::handle_camera_mouse_drag(entt::handle camera, float fly_speed) -> bool
{
    if(is_orbiting_)
    {
        return orbit_camera(camera, camera_orbit_pivot_);
    }
    if(is_dragging_ && ImGui::IsKeyDown(shortcuts::modifier_camera_orbit))
    {
        return handle_mouse_dolly(camera, fly_speed);
    }
    return handle_mouse_rotation(camera, CAMERA_ROTATION_SPEED, is_dragging_);
}

auto scene_panel::process_camera_input(entt::handle camera, float fly_speed) -> math::vec3
{
    handle_middle_mouse_panning(camera, fly_speed);
    is_dragging_ = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool is_orbit_modifier_down = ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    if(is_dragging_ || is_orbiting_)
    {
        update_fly_drag_cursor();
    }
    if(is_orbit_modifier_down && (is_dragging_ || is_orbiting_))
    {
        claim_camera_orbit_modifier();
    }
    const bool any_view_change = handle_camera_mouse_drag(camera, fly_speed);
    const auto& transform = camera.get<transform_component>();
    const math::vec3 no_direction{0.0f, 0.0f, 0.0f};
    const bool is_flying = is_dragging_ && !is_orbiting_ && !is_orbit_modifier_down;
    const math::vec3 fly_direction = is_flying ? collect_fly_direction(transform) : no_direction;
    const bool any_flight = math::dot(fly_direction, fly_direction) > 0.0f;
    const bool any_dolly = handle_camera_wheel(transform.get_z_axis_global(), fly_speed);
    if(any_flight || any_dolly || any_view_change)
    {
        seq::scope::stop_all("camera_focus");
    }
    return fly_direction;
}

void scene_panel::handle_camera_movement(entt::handle camera)
{
    const float dt = ImMin(CAMERA_MAX_TIME_STEP, ImGui::GetIO().DeltaTime);
    const float fly_speed = camera_fly_speed_ * get_camera_fly_speed_boost();
    // The orbit ends with the button wherever the release happens, also while the panel is out of focus.
    is_orbiting_ = is_orbiting_ && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool is_camera_drag = is_dragging_ || is_orbiting_;
    const bool can_navigate = ImGui::IsWindowFocused() && (ImGui::IsWindowHovered() || is_camera_drag);
    math::vec3 fly_direction{0.0f, 0.0f, 0.0f};
    if(can_navigate)
    {
        fly_direction = process_camera_input(camera, fly_speed);
    }
    // The simulation also runs without the input: a momentum frozen while the panel is out of
    // focus would fire the moment the focus returns.
    const math::vec3 displacement = camera_controller_.update(fly_direction, fly_speed, dt);
    if(math::dot(displacement, displacement) > 0.0f)
    {
        camera.get<transform_component>().move_by_global(displacement);
    }
}

void scene_panel::draw_camera_fly_speed_hint(const ImVec2& size, const ImVec2& pos)
{
    if(camera_fly_speed_hint_time_ <= 0.0f)
    {
        return;
    }
    camera_fly_speed_hint_time_ -= ImGui::GetIO().DeltaTime;
    const std::string text = fmt::format("Fly Speed {:.2f} m/s", camera_fly_speed_);
    const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    const ImVec2 text_pos{pos.x + (size.x - text_size.x) * 0.5f, pos.y + size.y * CAMERA_FLY_SPEED_HINT_HEIGHT};
    auto draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(text_pos - padding,
                             text_pos + text_size + padding,
                             ImGui::GetColorU32(ImGuiCol_PopupBg),
                             ImGui::GetStyle().FrameRounding);
    draw_list->AddText(text_pos, ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
}

void scene_panel::setup_camera_viewport(camera_component& camera_comp, const ImVec2& size, const ImRect& image)
{
    if(size.x > 0 && size.y > 0)
    {
        camera_comp.set_viewport_size({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
    }
    view_image_ = viewport_image(camera_comp.get_camera(), image);
}

void scene_panel::draw_scene_viewport(rtti::context& ctx,
                                      const ImVec2& size,
                                      const ImVec2& pos,
                                      const hpp::optional<viewport_device_frame::layout>& device_frame)
{
    auto& em = ctx.get_cached<editing_manager>();

    auto camera_entity = get_camera();
    if(!camera_entity)
    {
        return;
    }
    auto& camera_comp = camera_entity.get<camera_component>();
    const auto& camera = camera_comp.get_camera();
    const auto& rview = camera_comp.get_render_view();
    const auto& obuffer = rview.fbo_find("OBUFFER");

    ImGui::SetCursorScreenPos(pos);
    const bool has_output = obuffer && obuffer->get_attachment_count() > 0;
    if(device_frame)
    {
        viewport_device_frame::draw(*device_frame, has_output ? ImGui::ToId(obuffer->get_texture(0)) : ImTextureID{});
    }
    else if(has_output)
    {
        const auto& tex = obuffer->get_texture(0);
        ImGui::Image(ImGui::ToId(tex), size);
    }
    else
    {
        ImGui::Dummy(size);
    }
    const auto gi_visualize =
        visualization_menu::make_gi_visualize(visualization_menu_state_, pos, pos + size, camera.get_viewport_size());

    if(em.is_prefab_mode())
    {
        auto color = ImGui::GetColorU32(ImGuiCol_ButtonActive);
        if(device_frame)
        {
            viewport_device_frame::draw_outline(*device_frame, color, PREFAB_FRAME_THICKNESS);
        }
        else
        {
            const ImVec2 padding(PREFAB_FRAME_THICKNESS, PREFAB_FRAME_THICKNESS);
            auto min = ImGui::GetItemRectMin() - padding;
            auto max = ImGui::GetItemRectMax() + padding;
            ImGui::RenderFocusFrame(min, max, color, PREFAB_FRAME_THICKNESS);
        }
    }

    update_line_point_edit(line_point_edit_, em, camera, view_image_);
    terrain_tool_has_mouse_ = terrain_tool_.update(ctx, em, camera, view_image_);
    terrain_tool_has_mouse_ = foliage_tool_.update(ctx, em, camera_comp, view_image_, terrain_tool_has_mouse_) ||
                              terrain_tool_has_mouse_;
    terrain_tool_has_mouse_ = path_probe_tool_.update(ctx, camera, view_image_, terrain_tool_has_mouse_) ||
                              terrain_tool_has_mouse_;
    handle_viewport_interaction(ctx, camera, em);
    handle_keyboard_shortcuts(em);

    const float overlay_top = ImGui::GetCurrentWindow()->ContentRegionRect.Min.y + toolbar_extent_;
    manipulation_gizmos(gizmo_at_center_, was_using_gizmo_, get_center(), camera_entity, em, overlay_top, line_point_edit_, foliage_tool_);
    handle_camera_movement(camera_entity);
    draw_camera_fly_speed_hint(size, pos);
    draw_selected_camera(ctx, camera_entity, ImRect(pos, pos + size));
    // The tools' cards stand under the toolbar, each beside the one before it, or under it in a view too narrow for
    // both: Terrain, Foliage, then the Path Probe.
    const ImRect tools_area(ImVec2(pos.x, ImMax(pos.y, overlay_top)), pos + size);
    const auto next_card_area = [&](const hpp::optional<ImRect>& card, const ImRect& area)
    {
        if(!card)
        {
            return area;
        }
        ImRect next = area;
        const bool fits_beside = card->Max.x + brush_view::get_panel_room() <= tools_area.Max.x;
        next.Min = fits_beside ? ImVec2(card->Max.x, area.Min.y) : ImVec2(tools_area.Min.x, card->Max.y);
        return next;
    };
    const auto terrain_card = terrain_tool_.draw_panel(ctx, em, tools_area);
    const ImRect foliage_area = next_card_area(terrain_card, tools_area);
    const auto foliage_card = foliage_tool_.draw_panel(ctx, em, foliage_area);
    path_probe_tool_.draw_panel(ctx, em, next_card_area(foliage_card ? foliage_card : terrain_card,
                                                        foliage_card ? foliage_area : tools_area));
    // One brush works at a time: the one just turned on takes over, and the other goes back to Select.
    auto& terrain_brushes = ctx.get_cached<terrain_brush_service>();
    auto& foliage_brushes = ctx.get_cached<foliage_brush_service>();
    if(terrain_brushes.is_tool_active && foliage_brushes.is_tool_active)
    {
        (was_terrain_brush_active_ ? terrain_brushes.is_tool_active : foliage_brushes.is_tool_active) = false;
    }
    was_terrain_brush_active_ = terrain_brushes.is_tool_active;

    // {

    //     const float& ref_font_scale = ImGui::GetCurrentContext()->FontSizeBase;

    //     ImGui::ImCoolBarConfig config;
    //     config.normal_size = 50.0f;
    //     config.hovered_size = 80.0f;
    //     config.anchor = ImVec2(0.5f, 1.0f);
    //     config.anchor_area = ImRect(pos,  pos + size);

    //     if (ImGui::BeginCoolBar("CoolBarMainWin", ImCoolBarFlags_Horizontal, config))
    //     {
    //         if (ImGui::CoolBarItemGuard item{"imgui_demo"})
    //         {
    //             ImVec2 size(item.ctx.width, 0);
    //             ImGui::Button("Play", size);
    //         }

    //         if (ImGui::CoolBarItemGuard item{"imgui_demo1"})
    //         {
    //             ImVec2 size(item.ctx.width, 0);
    //             ImGui::Button("Pause", size);
    //         }

    //         if (ImGui::CoolBarItemGuard item{"imgui_demo2"})
    //         {
    //             ImVec2 size(item.ctx.width, 0);
    //             ImGui::Button("Stop", size);
    //         }

    //         if (ImGui::CoolBarItemGuard item{"imgui_demo3"})
    //         {
    //             ImVec2 size(item.ctx.width, 0);
    //             ImGui::Button("Stop & Reset", size);
    //         }
    //         ImGui::EndCoolBar();
    //     }
    // }
    // Draw drag selection rectangle if active
    if(is_drag_selecting_)
    {
        draw_drag_selection_rect(drag_start_pos_, drag_current_pos_);
    }

    const auto& pipeline = camera_comp.get_pipeline_data().get_pipeline();
    pipeline->set_debug_pass(visualize_passes_);
    pipeline->set_debug_view_scale(visualize_scale_);
    pipeline->set_gi_visualize_settings(gi_visualize);
    viewport_stats_overlay::update_gpu_counts(stats_overlay_state_, *pipeline);
    visualization_menu::keep_prints_below(*pipeline, ImRect(pos, pos + size), overlay_top);

    auto window = ImGui::GetCurrentWindow();
    auto draw_list = window->DrawList;
    auto clip_rect = window->ClipRect;
    clip_rect.Expand(-ImGui::GetStyle().FramePadding);
    draw_list->PushClipRect(clip_rect.Min, clip_rect.Max);

    auto callbacks = std::move(dd_2d_.callbacks);
    for(const auto& callback : callbacks)
    {
        callback(camera, view_image_);
    }
    gizmos_menu::draw_find_markers(ctx, gizmos_menu_state_, camera, view_image_);

    draw_list->PopClipRect();
}

void scene_panel::draw_ui(rtti::context& ctx)
{
    if(m_skip_frames_ > 0)
    {
        auto spinner_size = ImGui::GetContentRegionAvail().y * 0.2f;

        ImGui::SetCursorPosY(ImGui::GetContentRegionAvail().y * 0.5f - spinner_size * 0.5f);
        ImGui::AlignedItem(0.5f,
                           ImGui::GetContentRegionAvail().x,
                           spinner_size,
                           [spinner_size]()
                           {
                                ImSpinner::Spinner<ImSpinner::SpinnerTypeT::e_st_eclipse>("spinner", 
                                    ImSpinner::Radius{spinner_size * 0.5f},
                                    ImSpinner::Thickness{6.0f},
                                    ImSpinner::Color{ImSpinner::white},
                                    ImSpinner::Speed{6.0f});

                           });

        return;
    }

    auto camera_entity = get_camera();

    bool has_edit_camera = camera_entity && camera_entity.all_of<transform_component, camera_component>();

    if(!has_edit_camera)
    {
        return;
    }

    auto avail = ImGui::GetContentRegionAvail();
    if(avail.x <= 0 || avail.y <= 0)
    {
        return;
    }

    const auto avail_origin = ImGui::GetCursorScreenPos();
    // The toolbar floats over the whole panel area, not over the (possibly letterboxed) image.
    const ImRect toolbar_area(avail_origin, avail_origin + avail);
    update_toolbar_layout(ctx, toolbar_area);

    // The camera's viewport is as many pixels as the image has on screen (a capture's forced size has
    // more), the preset's aspect fitted in the available area; view_image_ maps between the window and
    // the camera's pixels. A preset with pixels renders the scene at them (get_render_resolution) and the
    // pipeline resamples it to the viewport. Without a preset the view takes the whole area. A phone
    // or a tablet shows the image on the screen of its device, clear of the toolbar rows and the
    // margin under them.
    ImVec2 view_size = avail;
    hpp::optional<viewport_device_frame::layout> device_frame;
    const bool is_render_size_forced = forced_render_width_ > 0u && forced_render_height_ > 0u;
    if(is_render_size_forced)
    {
        const float scale = std::min(avail.x / float(forced_render_width_), avail.y / float(forced_render_height_));
        view_size = ImVec2(float(forced_render_width_) * scale, float(forced_render_height_) * scale);
    }
    else if(const auto current_res = viewport_resolution::get_oriented_resolution(ctx,
                                                                                  current_resolution_index_,
                                                                                  resolution_orientation_))
    {
        view_size = viewport_resolution::compute_fitted_size(*current_res, avail);
        if(viewport_resolution::has_device_frame(*current_res))
        {
            device_frame = viewport_device_frame::compute_layout(current_res->device,
                                                                 current_res->aspect,
                                                                 toolbar_area,
                                                                 toolbar_extent_ + panel_toolbar::get_bar_margin());
            view_size = device_frame->screen.GetSize();
        }
    }

    const ImVec2 view_pos = device_frame ? device_frame->screen.Min
                                         : ImVec2(avail_origin.x + (avail.x - view_size.x) * 0.5f,
                                                  avail_origin.y + (avail.y - view_size.y) * 0.5f);

    auto& camera_comp = camera_entity.get<camera_component>();

    const ImVec2 render_size = is_render_size_forced
                                   ? ImVec2(float(forced_render_width_), float(forced_render_height_))
                                   : view_size;
    setup_camera_viewport(camera_comp, render_size, ImRect(view_pos, view_pos + view_size));
    draw_scene_viewport(ctx, view_size, view_pos, device_frame);
    process_drag_drop_target(ctx, camera_comp, view_image_);
    draw_path_tracer_divider(view_image_.get_rect());
    // After the image: the shadows of the bars go into this window's draw list, on top of it.
    draw_toolbar(ctx, toolbar_area);

    const auto& pipeline = camera_comp.get_pipeline_data().get_pipeline();
    visualization_menu::draw_view_labels(visualize_passes_,
                                         visualization_menu_state_,
                                         pipeline->get_debug_view_labels(),
                                         view_pos,
                                         view_pos + view_size);
    const auto& pstats = pipeline->get_stats();
    viewport_stats_overlay::draw(ctx, pstats, stats_overlay_state_, "scene", toolbar_extent_);
    if(draw_nav_status_chip(ctx, ImRect(view_pos, view_pos + view_size)))
    {
        parent_->get_navigation_panel().show(true);
    }
    draw_path_tracer_status(ImRect(view_pos, view_pos + view_size));
    visualization_menu::draw_legend_overlay(visualize_passes_, visualization_menu_state_, "scene");

    if(stats_overlay_state_.open_profiler_requested)
    {
        stats_overlay_state_.open_profiler_requested = false;
        parent_->get_profiler_timeline_panel().show(true);
    }
}

namespace
{
auto make_camera_preview_projection(const camera& preview_camera) -> std::string
{
    if(preview_camera.get_projection_mode() == projection_mode::orthographic)
    {
        return fmt::format("Ortho {:.1f}", preview_camera.get_ortho_size());
    }
    return fmt::format("FOV {:.0f}", preview_camera.get_fov());
}

auto make_camera_preview_name(entt::handle entity) -> std::string
{
    const auto* tag = entity.try_get<tag_component>();
    if(tag == nullptr || tag->name.empty())
    {
        return "Camera";
    }
    return tag->name;
}

/// Whether the user pressed the key of Align with View in the Scene view, rather than typed its letter somewhere.
auto is_align_with_view_pressed() -> bool
{
    return ImGui::IsWindowFocused() && !ImGui::IsAnyItemActive() &&
           ImGui::IsKeyChordPressed(shortcuts::snap_scene_camera_to_selected_camera);
}

/// Moves and turns the entity to where the view is, as one undo step. Its scale stays.
void align_with_view(editing_manager& em, entt::handle entity, const math::transform& view)
{
    auto& transform = entity.get<transform_component>();
    const math::transform before = transform.get_transform_local();
    transform.set_position_global(view.get_position());
    transform.set_rotation_global(view.get_rotation());
    const math::transform after = transform.get_transform_local();
    auto action = std::make_shared<composite_action_t>();
    action->add_sub_action(
        std::make_shared<transform_move_action_t>(entity, before.get_position(), after.get_position()));
    action->add_sub_action(
        std::make_shared<transform_rotate_action_t>(entity, before.get_rotation(), after.get_rotation()));
    // Two aligns in a row are two steps, also with no mouse press between them.
    em.break_undo_merge();
    const editing_manager::undo_scope undo(&em);
    em.do_action("Align with View", action);
}
} // namespace

void scene_panel::draw_selected_camera(rtti::context& ctx, entt::handle editor_camera, const ImRect& view_rect)
{
    auto& em = ctx.get_cached<editing_manager>();
    const auto* selection = em.try_get_active_selection_as<entt::handle>();
    if(selection == nullptr || !selection->valid() || !selection->all_of<camera_component>())
    {
        return;
    }
    const entt::handle selected = *selection;
    // The camera renders its output only while the game view is shown.
    parent_->get_game_panel().set_visible_force(true);
    const auto& selected_camera = selected.get<camera_component>();
    const auto& camera = selected_camera.get_camera();
    const auto& viewport_size = camera.get_viewport_size();
    const auto image = selected_camera.get_output_texture();
    const std::string name = make_camera_preview_name(selected);
    const std::string projection = make_camera_preview_projection(camera);
    camera_preview_overlay::preview_desc desc{};
    desc.name = name.c_str();
    if(image)
    {
        desc.texture = ImGui::ToId(image);
    }
    desc.resolution = ImVec2(static_cast<float>(viewport_size.width), static_cast<float>(viewport_size.height));
    desc.projection = projection.c_str();
    const auto request = camera_preview_overlay::draw("##camera_preview", desc, view_rect, camera_preview_state_);
    if(request.is_align_pressed || is_align_with_view_pressed())
    {
        align_with_view(em, selected, editor_camera.get<transform_component>().get_transform_global());
    }
}

} // namespace unravel
