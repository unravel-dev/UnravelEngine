#include "hierarchy_panel.h"
#include "hierarchy_cells.h"
#include "../panel.h"
#include "../panel_toolbar.h"
#include "../panels_defs.h"
#include "imgui/imgui.h"
#include "imgui_widgets/tooltips.h"
#include <imgui/imgui_internal.h>

#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/navigation/nav_editing.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/prefab_instance_changes.h>
#include <editor/shortcuts.h>
#include <editor/events.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspector_entity.h>

#include <engine/assets/impl/asset_extensions.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <editor/editing/authoring_root.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/scripting/ecs/components/script_component.h>

#include <editor/terrain/terrain_brush.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/terrain/terrain_starter.h>
#include <filesystem/filesystem.h>
#include <hpp/utility.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace unravel
{

namespace
{

// ============================================================================
// Layout
// ============================================================================

enum class hierarchy_column : int
{
    active,
    name,
    static_flag,
    layer,
    tag,
    count
};

/// A column past the name, shown only while the panel has room for it.
struct hierarchy_value_column
{
    hierarchy_column column;
    const char* label;
    /// In units of the font size.
    float width;
};

// Widths in units of the font size, so the table follows the UI scale of the editor.
constexpr float HIERARCHY_TABLE_NAME_MIN_WIDTH = 12.0f;
constexpr float HIERARCHY_TABLE_CELL_PADDING_X = 0.25f;
// Room on either side of the tree arrow.
constexpr float HIERARCHY_TABLE_ARROW_PADDING_X = 0.2f;
// The value columns, left to right.
constexpr std::array<hierarchy_value_column, 3> HIERARCHY_VALUE_COLUMNS{{
    {hierarchy_column::static_flag, "Static", 3.2f},
    {hierarchy_column::layer, "Layer", 5.0f},
    {hierarchy_column::tag, "Tag", 6.0f},
}};
// The order the value columns give way in when the panel narrows: the layer stays longest.
constexpr std::array<hierarchy_column, 3> HIERARCHY_COLUMN_PRIORITY{hierarchy_column::layer,
                                                                    hierarchy_column::tag,
                                                                    hierarchy_column::static_flag};
constexpr ImGuiTableFlags HIERARCHY_TABLE_FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                                  ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable |
                                                  ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoBordersInBody;

constexpr float HIERARCHY_SEARCH_FIELD_MIN_WIDTH = 60.0f;
constexpr float HIERARCHY_SEARCH_FIELD_MAX_WIDTH = 100000.0f;
// The row under the pointer, in the wash the console uses.
constexpr float HIERARCHY_ROW_HOVERED_ALPHA = 0.45f;
// The scene heads the tree on a band of its own.
constexpr ImU32 HIERARCHY_SCENE_ROW_COLOR = IM_COL32(0, 0, 0, 36);
// While searching, the entities that only lead to a match stay in the tree, dimmed.
constexpr float HIERARCHY_UNMATCHED_ALPHA = 0.45f;
constexpr float HIERARCHY_HIGHLIGHT_ALPHA = 0.45f;
constexpr float HIERARCHY_HIGHLIGHT_ROUNDING = 0.2f;
constexpr ImVec4 HIERARCHY_FOCUS_FRAME_COLOR{1.0f, 1.0f, 0.0f, 1.0f};

// A search term after this prefix matches component names only ("t:Light").
constexpr const char* HIERARCHY_COMPONENT_TERM_PREFIX = "t:";
constexpr const char* HIERARCHY_SEARCH_TOOLTIP = "Finds entities by name and by component. Every word of a term has to occur.\n"
                                                 "t:Light finds components only, -word leaves names out,\n"
                                                 "and commas separate terms.";
// An entity found by a component carries a chip with it at the end of its name cell: green, apart
// from the accent a matching name is marked with and the accent of the selection.
constexpr ImU32 HIERARCHY_CHIP_TEXT_COLOR = IM_COL32(140, 215, 155, 255);
constexpr ImU32 HIERARCHY_CHIP_FILL_COLOR = IM_COL32(140, 215, 155, 36);
constexpr float HIERARCHY_CHIP_PADDING_X = 0.35f;
constexpr float HIERARCHY_CHIP_INSET_Y = 0.2f;
constexpr float HIERARCHY_CHIP_ROUNDING = 0.25f;
constexpr float HIERARCHY_CHIP_GAP = 0.3f;
// Past this share of the name cell the chip keeps only its icon.
constexpr float HIERARCHY_CHIP_MAX_SHARE = 0.5f;

// ============================================================================
// State Management
// ============================================================================

// Label editing state
bool prev_edit_label{};
bool edit_label_{};

auto update_editing() -> void
{
    prev_edit_label = edit_label_;
}

auto is_just_started_editing_label() -> bool
{
    return edit_label_ && edit_label_ != prev_edit_label;
}

auto is_editing_label() -> bool
{
    return edit_label_;
}

void start_editing_label(rtti::context& ctx, entt::handle entity)
{
    auto& em = ctx.get_cached<editing_manager>();
    em.select(entity);
    edit_label_ = true;
}

void queue_rename(rtti::context& ctx, entt::handle entity)
{
    ctx.get_cached<editing_manager>().queue_action<untracked_editor_state_action_t>(
        "Rename Entity",
        [&ctx, entity]()
        {
            start_editing_label(ctx, entity);
        });
}

void stop_editing_label(rtti::context& ctx, entt::handle entity)
{
    edit_label_ = false;
}

// ============================================================================
// Entity Creation Helper Functions
// ============================================================================

// Factory wrapper used by all create_* helpers below. Creation + parenting happen inside a single
// create_entities_action_t whose snapshot captures the parent link, so undo/redo treat the whole
// "create at parent" as one atomic step. When start_label_edit is true the new entity is selected
// and the rename field is opened; otherwise it is just selected.
void queue_create_with_parent(rtti::context& ctx,
                              entt::handle parent_entity,
                              const std::string& action_name,
                              std::function<entt::handle(rtti::context&, scene&)> producer,
                              bool start_label_edit = true)
{
    auto& em = ctx.get_cached<editing_manager>();
    em.push_undo_stack_enabled(true);
    em.queue_action<create_entities_action_t>(
        action_name,
        [&ctx, parent_uh = entt::make_uhandle(parent_entity), producer = std::move(producer), start_label_edit]() -> entt::handle
        {
            auto& em = ctx.get_cached<editing_manager>();
            auto* active_scene = em.get_active_scene(ctx);
            if(!active_scene)
            {
                return {};
            }

            auto new_entity = producer(ctx, *active_scene);
            if(!new_entity)
            {
                return {};
            }

            // Set parent inline: create_entities_action_t snapshots the parent uhandle in its
            // subtree capture, so redo restores the hierarchy without a second action entry.
            if(auto parent = parent_uh.resolve())
            {
                if(auto* tr = new_entity.try_get<transform_component>())
                {
                    tr->set_parent(parent, false);
                }
            }

            em.select_within_step({new_entity});
            edit_label_ = edit_label_ || start_label_edit;
            return new_entity;
        });
    em.pop_undo_stack_enabled();
}

void create_empty_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return scn.create_entity();
        });
}

void create_empty_parent_entity(rtti::context& ctx, entt::handle child_entity)
{
    if(!child_entity)
    {
        return;
    }

    auto& em = ctx.get_cached<editing_manager>();
    auto current_parent = child_entity.get<transform_component>().get_parent();

    // Shared slot so the second step can reference the wrapper produced by step 1.
    auto created_uh = std::make_shared<entt::uhandle>();

    auto seq = std::make_shared<sequence_action_t>();

    // Step 1: create the wrapper entity and parent it under the child's original parent.
    // create_entities_action_t snapshots the parent link, so redo restores the hierarchy
    // without needing a separate set-parent action for the wrapper itself.
    seq->add_step(
        [&ctx, current_parent, created_uh]() -> std::shared_ptr<editing_action_t>
        {
            return std::make_shared<create_entities_action_t>(
                [&ctx, current_parent, created_uh]() -> entt::handle
                {
                    auto& em = ctx.get_cached<editing_manager>();
                    auto* active_scene = em.get_active_scene(ctx);
                    if(!active_scene)
                    {
                        return {};
                    }
                    auto new_entity = active_scene->create_entity();
                    if(!new_entity)
                    {
                        return {};
                    }
                    if(current_parent)
                    {
                        new_entity.get<transform_component>().set_parent(current_parent, false);
                    }
                    *created_uh = entt::make_uhandle(new_entity);
                    em.select_within_step({new_entity});
                    edit_label_ = true;
                    return new_entity;
                });
        });

    // Step 2: reparent the original child under the new wrapper. Kept as a separate step
    // so undo unwinds it BEFORE the wrapper is destroyed (otherwise the child would be
    // swept up in the wrapper's subtree teardown).
    seq->add_step(
        [child_entity, current_parent, created_uh]() -> std::shared_ptr<editing_action_t>
        {
            auto new_wrapper = created_uh->resolve();
            if(!new_wrapper)
            {
                return nullptr;
            }
            return std::make_shared<transform_set_parent_action_t>(child_entity, current_parent, new_wrapper);
        });

    em.push_undo_stack_enabled(true);
    em.queue_action("Create Parent Entity", seq);
    em.pop_undo_stack_enabled();
}


void create_mesh_entity(rtti::context& ctx, entt::handle parent_entity, const std::string& mesh_name)
{
    queue_create_with_parent(ctx, parent_entity, "Create Mesh Entity",
        [mesh_name](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_built_in_mesh_entity(ctx, scn, mesh_name);
        });
}

void create_text_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Text Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_text_entity(ctx, scn, "Text");
        });
}

void create_line_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Line Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_line_entity(ctx, scn, "Line");
        });
}

void create_trail_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Trail Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_trail_entity(ctx, scn, "Trail");
        });
}

void create_particle_emitter_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Particle Emitter Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_particle_emitter_entity(ctx, scn, "Particle Emitter");
        });
}

void create_light_entity(rtti::context& ctx, entt::handle parent_entity, light_type type, const std::string& name)
{
    queue_create_with_parent(ctx, parent_entity, "Create Light Entity",
        [type, name](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_light_entity(ctx, scn, type, name);
        });
}

void create_reflection_probe_entity(rtti::context& ctx, entt::handle parent_entity, probe_type type, const std::string& name)
{
    queue_create_with_parent(ctx, parent_entity, "Create Reflection Probe Entity",
        [type, name](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_reflection_probe_entity(ctx, scn, type, name);
        });
}

void create_camera_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Camera Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_camera_entity(ctx, scn, "Camera");
        });
}

void create_volume_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Volume Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_volume_entity(ctx, scn, "Volume");
        });
}

void create_decal_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Decal Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_decal_entity(ctx, scn, "Decal");
        });
}

void create_audio_source_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create Audio Source Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_audio_source_entity(ctx, scn, "Audio Source");
        });
}

void create_ui_document_entity(rtti::context& ctx, entt::handle parent_entity)
{
    queue_create_with_parent(ctx, parent_entity, "Create UI Document Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            return defaults::create_ui_document_entity(ctx, scn, "UI Document");
        });
}

void create_terrain_entity(rtti::context& ctx, entt::handle parent_entity)
{
    // Selected with the Raise brush on, so a drag in the Scene view sculpts it at once.
    queue_create_with_parent(
        ctx,
        parent_entity,
        "Create Terrain Entity",
        [](rtti::context& ctx, scene& scn) -> entt::handle
        {
            auto terrain = create_starter_terrain(ctx, scn, math::vec3(0.0f));
            auto& brushes = ctx.get_cached<terrain_brush_service>();
            brushes.is_tool_active = true;
            brushes.settings.mode = terrain_brush_mode::raise;
            return terrain;
        },
        false);
}

// ============================================================================
// Drag and Drop Operations
// ============================================================================

auto process_drag_drop_source(rtti::context& ctx, entt::handle entity) -> bool
{
    if(entity && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
    {
        ImGui::TextUnformatted(entity_panel::get_entity_name(entity).c_str());
        const size_t count = editor_actions::get_dragged_entities(ctx, entity).size();
        if(count > 1)
        {
            ImGui::TextDisabled("and %d more", int(count - 1));
        }
        ImGui::SetDragDropPayload("entity", &entity, sizeof(entity));
        ImGui::EndDragDropSource();
        return true;
    }

    return false;
}

void handle_entity_drop(rtti::context& ctx, entt::handle target_entity, entt::handle dropped_entity)
{
    auto& em = ctx.get_cached<editing_manager>();
    // The whole drop is one undo step, however many entities it moves.
    auto action = std::make_shared<composite_action_t>();
    for(const auto& moved : editor_actions::get_dragged_entities(ctx, dropped_entity))
    {
        if(moved != target_entity)
        {
            action->add_sub_action(
                std::make_shared<transform_set_parent_action_t>(moved,
                                                                moved.get<transform_component>().get_parent(),
                                                                target_entity));
        }
    }
    if(action->sub_actions.empty())
    {
        return;
    }
    const editing_manager::undo_scope undo(&em);
    em.queue_action(target_entity ? "Set Parent" : "Remove Parent", std::move(action));
}

/// Makes an entity under the parent of each model and prefab the drag of the asset at the path carries.
void handle_placeable_drop(rtti::context& ctx, entt::handle parent_entity, const fs::path& dropped_path)
{
    editor_actions::queue_create_from_assets(
        ctx,
        editor_actions::get_action_entries(ctx, dropped_path),
        [&ctx, parent_uh = entt::make_uhandle(parent_entity)](scene& scn, const std::string& key, bool is_prefab)
        {
            const auto entity = is_prefab ? defaults::create_prefab_at(ctx, scn, key)
                                          : defaults::create_mesh_entity_at(ctx, scn, key);
            const auto parent = parent_uh.resolve();
            if(entity && parent)
            {
                entity.get<transform_component>().set_parent(parent, false);
            }
            return entity;
        });
}

/// Takes what is dropped on the entity, or on the scene itself for a null entity: it becomes the
/// entity's child, or goes to the top level of the scene. Call between a successful
/// BeginDragDropTarget*() and EndDragDropTarget().
void accept_drop_payloads(rtti::context& ctx, entt::handle entity)
{
    if(ImGui::IsDragDropPayloadBeingAccepted())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    else
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    }

    // Handle entity drag and drop
    auto payload = ImGui::AcceptDragDropPayload("entity");
    if(payload != nullptr)
    {
        entt::handle dropped{};
        std::memcpy(&dropped, payload->Data, size_t(payload->DataSize));
        if(dropped)
        {
            handle_entity_drop(ctx, entity, dropped);
        }
    }

    // Handle mesh and prefab drag and drop
    for(const auto* formats : {&ex::get_suported_formats<mesh>(), &ex::get_suported_formats<prefab>()})
    {
        for(const auto& type : *formats)
        {
            const auto* asset_payload = ImGui::AcceptDragDropPayload(type.c_str());
            if(asset_payload != nullptr)
            {
                std::string absolute_path(reinterpret_cast<const char*>(asset_payload->Data),
                                          std::size_t(asset_payload->DataSize));
                handle_placeable_drop(ctx, entity, absolute_path);
            }
        }
    }
}

void process_drag_drop_target(rtti::context& ctx, entt::handle entity)
{
    if(!ImGui::BeginDragDropTarget())
    {
        return;
    }
    accept_drop_payloads(ctx, entity);
    ImGui::EndDragDropTarget();
}

/// The whole table takes drops for the scene. The rows are smaller targets, so they win over it.
void process_scene_drop_target(rtti::context& ctx, const ImRect& rect)
{
    if(!ImGui::BeginDragDropTargetCustom(rect, ImGui::GetID("##scene_drop_target")))
    {
        return;
    }
    accept_drop_payloads(ctx, {});
    ImGui::EndDragDropTarget();
}

void check_drag(rtti::context& ctx, entt::handle entity)
{
    if(!process_drag_drop_source(ctx, entity))
    {
        process_drag_drop_target(ctx, entity);
    }
}

// ============================================================================
// Context Menu Functions
// ============================================================================

void draw_3d_objects_menu(rtti::context& ctx, entt::handle parent_entity)
{
    if(!ImGui::BeginMenuIcon(ICON_MDI_CUBE, "3D Objects"))
    {
        return;
    }

    static const std::vector<std::pair<std::string, std::vector<std::string>>> menu_objects = {
        {"Cube", {"Cube"}},
        {"Cube Rounded", {"Cube Rounded"}},
        {"Sphere", {"Sphere"}},
        {"Plane", {"Plane"}},
        {"Cylinder", {"Cylinder"}},
        {"Capsule", {"Capsule_1m"}},
        {"Capsule Tall", {"Capsule_2m"}},
        {"Cone", {"Cone"}},
        {"Torus", {"Torus"}},
        {"Teapot", {"Teapot"}},
        {"Separator", {}},
        {"Polygon", {"Icosahedron", "Dodecahedron"}},
        {"Icosphere", {"Icosphere0",  "Icosphere1",  "Icosphere2",  "Icosphere3",  "Icosphere4",
                       "Icosphere5",  "Icosphere6",  "Icosphere7",  "Icosphere8",  "Icosphere9",
                       "Icosphere10", "Icosphere11", "Icosphere12", "Icosphere13", "Icosphere14",
                       "Icosphere15", "Icosphere16", "Icosphere17", "Icosphere18", "Icosphere19"}}};

    for(const auto& p : menu_objects)
    {
        const auto& name = p.first;
        const auto& objects_name = p.second;

        if(name == "Separator")
        {
            ImGui::Separator();
        }
        else if(name == "New Line")
        {
            ImGui::NextLine();
        }
        else if(objects_name.size() == 1)
        {
            if(ImGui::MenuItem(name.c_str()))
            {
                create_mesh_entity(ctx, parent_entity, objects_name.front());
            }
        }
        else
        {
            if(ImGui::BeginMenu(name.c_str()))
            {
                for(const auto& n : objects_name)
                {
                    if(ImGui::MenuItem(n.c_str()))
                    {
                        create_mesh_entity(ctx, parent_entity, n);
                    }
                }
                ImGui::EndMenu();
            }
        }
    }

    ImGui::NextLine();
    ImGui::Separator();

    if(ImGui::MenuItem("Text"))
    {
        create_text_entity(ctx, parent_entity);
    }

    ImGui::NextLine();
    ImGui::Separator();

    if(ImGui::MenuItem("Terrain"))
    {
        create_terrain_entity(ctx, parent_entity);
    }

    ImGui::EndMenu();
}

void draw_lighting_menu(rtti::context& ctx, entt::handle parent_entity)
{
    if(!ImGui::BeginMenuIcon(ICON_MDI_LIGHTBULB_ON, "Lighting"))
    {
        return;
    }

    // Light submenu
    if(ImGui::BeginMenu("Light"))
    {
        static const std::vector<std::pair<std::string, light_type>> light_objects = {
            {"Directional", light_type::directional},
            {"Spot", light_type::spot},
            {"Point", light_type::point}};

        for(const auto& p : light_objects)
        {
            const auto& name = p.first;
            const auto& type = p.second;
            if(ImGui::MenuItem(name.c_str()))
            {
                create_light_entity(ctx, parent_entity, type, name);
            }
        }
        ImGui::EndMenu();
    }

    // Reflection probes submenu
    if(ImGui::BeginMenu("Reflection Probes"))
    {
        static const std::vector<std::pair<std::string, probe_type>> reflection_probes = {
            {"Sphere", probe_type::sphere},
            {"Box", probe_type::box}};
        
        for(const auto& p : reflection_probes)
        {
            const auto& name = p.first;
            const auto& type = p.second;

            if(ImGui::MenuItem(name.c_str()))
            {
                create_reflection_probe_entity(ctx, parent_entity, type, name);
            }
        }
        ImGui::EndMenu();
    }

    ImGui::EndMenu();
}

void draw_common_menu_items(rtti::context& ctx, entt::handle parent_entity)
{
    if(ImGui::MenuItemIcon(ICON_MDI_PLUS_BOX_OUTLINE, "Create Empty"))
    {
        create_empty_entity(ctx, parent_entity);
    }

    draw_3d_objects_menu(ctx, parent_entity);
    draw_lighting_menu(ctx, parent_entity);

    if(ImGui::MenuItemIcon(ICON_MDI_CAMERA, "Camera"))
    {
        create_camera_entity(ctx, parent_entity);
    }

    if(ImGui::MenuItemIcon(ICON_MDI_RESIZE, "Volume"))
    {
        create_volume_entity(ctx, parent_entity);
    }

    if(ImGui::MenuItemIcon(ICON_MDI_SIGN_DIRECTION, "Nav Mesh Volume"))
    {
        queue_create_fitted_nav_volume(ctx);
    }
    ImGui::SetItemTooltipEx("A box where navigation meshes are built, fitted to the scene's geometry in whole tiles. Agents "
                            "walk only where a volume built a mesh.");

    if(ImGui::MenuItemIcon(ICON_MDI_STICKER_OUTLINE, "Decal"))
    {
        create_decal_entity(ctx, parent_entity);
    }
    ImGui::SetItemTooltipEx("A box that lays a Decal material onto the surfaces inside it. Dragging a Decal material onto "
                            "a surface in the Scene view places one there.");

    if(ImGui::MenuItemIcon(ICON_MDI_VOLUME_HIGH, "Audio Source"))
    {
        create_audio_source_entity(ctx, parent_entity);
    }

    if(ImGui::MenuItemIcon(ICON_MDI_FLARE, "Particle Emitter"))
    {
        create_particle_emitter_entity(ctx, parent_entity);
    }

    if(ImGui::MenuItemIcon(ICON_MDI_VECTOR_POLYLINE, "Line"))
    {
        create_line_entity(ctx, parent_entity);
    }
    ImGui::SetItemTooltipEx("A strip through a list of points, drawn with a material: a laser, a rope, a path.");

    if(ImGui::MenuItemIcon(ICON_MDI_CHART_BELL_CURVE, "Trail"))
    {
        create_trail_entity(ctx, parent_entity);
    }
    ImGui::SetItemTooltipEx("A strip along where the entity has been, or the sheet a blade sweeps in Edge mode.");

    if(ImGui::MenuItemIcon(ICON_MDI_FILE_DOCUMENT, "UI Document"))
    {
        create_ui_document_entity(ctx, parent_entity);
    }
}

/// Opens the prefab of the instance the entity belongs to. Not a scene edit: the action runs to
/// the end in prefab mode, so counting it as one would mark the prefab unsaved as it opens.
void open_prefab_of(rtti::context& ctx, entt::handle entity)
{
    auto& em = ctx.get_cached<editing_manager>();
    em.queue_action<untracked_editor_state_action_t>("Open Prefab",
    [&ctx, entity]() mutable
    {
        auto prefab_root = prefab_override_context::find_prefab_root_entity(entity);
        if(prefab_root)
        {
            auto prefab = prefab_root.get<prefab_component>().source;
            if(prefab)
            {
                auto& em = ctx.get_cached<editing_manager>();
                em.enter_prefab_mode(ctx, prefab, true);
            }
        }
    });
}

/// The prefab can be opened from the instance root. Not from the prefab being edited: it would
/// open itself.
auto is_prefab_instance_root(entt::handle entity) -> bool
{
    return entity.all_of<prefab_component>() && !is_authoring_root(entity);
}

void draw_entity_context_menu(rtti::context& ctx, imgui_panels* panels, entt::handle entity)
{
    if(ImGui::BeginPopupContextItem("Entity Context Menu"))
    {
        {
            ImGui::ContextMenuStyleScope style_scope;

            if(ImGui::MenuItemIcon(ICON_MDI_ARRANGE_BRING_FORWARD, "Create Empty Parent"))
            {
                create_empty_parent_entity(ctx, entity);
            }

            draw_common_menu_items(ctx, entity);

            ImGui::Separator();

            if(ImGui::MenuItemIcon(ICON_MDI_PENCIL, "Rename", ImGui::GetKeyName(shortcuts::rename_item)))
            {
                queue_rename(ctx, entity);
            }

            auto& em = ctx.get_cached<editing_manager>();
            const auto targets = editor_actions::get_action_entities(ctx, entity);
            entity_panel::draw_clipboard_menu_items(ctx, targets, entity);

            if(ImGui::MenuItemIcon(ICON_MDI_DELETE, "Delete", ImGui::GetKeyName(shortcuts::delete_item)))
            {
                panels->get_scene_panel().delete_entities(targets);
            }

            if(ImGui::MenuItemIcon(ICON_MDI_CROSSHAIRS_GPS, "Focus", ImGui::GetKeyName(shortcuts::focus_selected)))
            {
                panels->get_scene_panel().focus_entities(panels->get_scene_panel().get_camera(), targets);
            }

            const bool has_models = std::any_of(targets.begin(),
                                                targets.end(),
                                                [](const entt::handle& target)
                                                {
                                                    return target && target.all_of<model_component>();
                                                });
            if(has_models && ImGui::MenuItemIcon(ICON_MDI_PINE_TREE, "Convert to Foliage"))
            {
                std::string error;
                if(!ctx.get_cached<foliage_brush_service>().convert_entities(ctx, {}, targets, &error))
                {
                    APPLOG_WARNING("{}", error);
                }
            }
            ImGui::SetItemTooltipEx("Turns the selected models into instances of the scene's Foliage component, one Foliage "
                                    "Type per mesh, and deletes their entities. Thousands of plants then draw without an "
                                    "entity each.");

            ImGui::Separator();

            // Not for the prefab being edited: "Open Prefab" would open itself, and "Unlink"
            // would unpack the file's own content - strip its prefab ids - under the user.
            if(entity.any_of<prefab_component, prefab_id_component>() && !is_authoring_root(entity))
            {
                if(ImGui::MenuItemIcon(ICON_MDI_OPEN_IN_NEW, "Open Prefab"))
                {
                    open_prefab_of(ctx, entity);
                }

                const auto unlink_problem = find_unlink_problem(entity);
                if(ImGui::MenuItemIcon(ICON_MDI_LINK_OFF, "Unlink from Prefab", nullptr, unlink_problem.empty()))
                {
                    const editing_manager::undo_scope undo(&em);
                    em.queue_action("Unlink from Prefab", make_unlink_action({entity}));
                }
                if(!unlink_problem.empty())
                {
                    ImGui::SetItemTooltipEx("%s", unlink_problem.c_str());
                }
            }
        }
        ImGui::EndPopup();
    }
}

void draw_window_context_menu(rtti::context& ctx, imgui_panels* panels)
{
    // Rows and column headers have menus of their own.
    if(ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
    {
        {
            ImGui::ContextMenuStyleScope style_scope;

            draw_common_menu_items(ctx, {});
            ImGui::Separator();
            entity_panel::draw_clipboard_menu_items(ctx, {}, {});
        }
        ImGui::EndPopup();
    }
}

void check_context_menu(rtti::context& ctx, imgui_panels* panels, entt::handle entity)
{
    if(entity)
    {
        draw_entity_context_menu(ctx, panels, entity);
    }
    else
    {
        draw_window_context_menu(ctx, panels);
    }
}
// ============================================================================
// Entity Drawing and Interaction
// ============================================================================

/// What the rows of one frame share.
struct hierarchy_draw_context
{
    rtti::context& ctx;
    imgui_panels* panels{};
    const hierarchy_search& search;
    entt::dense_set<entt::entity> selected;

    auto is_selected(entt::handle entity) const -> bool
    {
        return selected.contains(entity.entity());
    }
};

/// The selected entities of the scene.
auto collect_selected_entities(editing_manager& em, const scene& shown) -> entt::dense_set<entt::entity>
{
    entt::dense_set<entt::entity> entities;
    for(const entt::handle* selected : em.try_get_selections_as<entt::handle>())
    {
        if(selected != nullptr && selected->registry() == shown.registry.get())
        {
            entities.insert(selected->entity());
        }
    }
    return entities;
}

auto calc_hierarchy_table_pixels(float font_units) -> float
{
    return ImFloor(ImGui::GetFontSize() * font_units);
}

/// Where a row keeps whether it is open: a key per entity under the seed, so that a row out of
/// view can be asked too. ImGui would key it by the tree pushed above the node, and the rows push
/// none.
auto get_row_storage_id(ImGuiID seed, entt::entity entity) -> ImGuiID
{
    return ImHashData(&entity, sizeof(entity), seed);
}

/// The focused entity is brought into view: the rows above it open.
void open_focused_ancestors(rtti::context& ctx, const entt::registry& registry, ImGuiID storage_seed)
{
    auto& em = ctx.get_cached<editing_manager>();
    const auto* focus = em.try_get_active_focus_as<entt::handle>();
    if(focus == nullptr || !*focus || focus->registry() != &registry)
    {
        return;
    }
    entt::handle parent = focus->get<transform_component>().get_parent();
    while(parent)
    {
        ImGui::TreeNodeSetOpen(get_row_storage_id(storage_seed, parent.entity()), true);
        parent = parent.get<transform_component>().get_parent();
    }
}

auto get_entity_tree_node_flags(bool is_selected, bool has_children) -> ImGuiTreeNodeFlags
{
    // The node spans the row, so a click anywhere on it selects. The value cells are laid over it.
    // It pushes no tree: the rows are drawn flat, and they draw the tree lines themselves.
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_AllowOverlap |
                               ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_NoTreePushOnOpen |
                               ImGuiTreeNodeFlags_DrawLinesNone;

    if(is_selected)
    {
        flags |= ImGuiTreeNodeFlags_Selected;
    }

    if(!has_children)
    {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }

    return flags;
}

auto get_entity_display_text(entt::handle entity) -> std::string
{
    auto name = entity_panel::get_entity_name(entity);
    auto icon = entity_panel::get_entity_icon(entity);

    // Badged only when it is *not* what the surrounding subtree implies. A prefab instance
    // inside a prefab is the ordinary case and stays clean; one added here is the exception,
    // and the exception is what a row has to call out.
    const char* badge = "";
    switch(entity_panel::get_entity_prefab_role(entity))
    {
        case entity_panel::prefab_role::local_instance:
            badge = " " ICON_MDI_PLUS_CIRCLE_OUTLINE;
            break;
        case entity_panel::prefab_role::local_content:
            badge = " " ICON_MDI_PLUS;
            break;
        default:
            break;
    }

    return icon + name + badge;
}

void set_entity_tooltip(entt::handle entity)
{
    if(!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
    {
        return;
    }
    const auto ent = entity.entity();
    const auto idx = entt::to_entity(ent);
    const auto ver = entt::to_version(ent);
    const auto id = entt::to_integral(ent);

    const char* provenance = entity_panel::describe_prefab_role(entity_panel::get_entity_prefab_role(entity));
    if(provenance[0] != '\0')
    {
        ImGui::SetItemTooltipEx("%s\n\nId: %d\nIndex: %d\nVersion: %d", provenance, id, idx, ver);
    }
    else
    {
        ImGui::SetItemTooltipEx("Id: %d\nIndex: %d\nVersion: %d", id, idx, ver);
    }
}

/// What the rows are selected as, in their order, without those a search shows only for what is under them; the row of
/// @p always_kept stays.
auto collect_selectable_rows(const std::vector<hierarchy_row>& rows,
                             const hierarchy_search& search,
                             entt::handle always_kept = {}) -> std::vector<entt::meta_any>
{
    std::vector<entt::meta_any> objects;
    objects.reserve(rows.size());
    for(const auto& row : rows)
    {
        if(row.entity == always_kept || search.is_match(row.entity.entity()))
        {
            objects.emplace_back(row.entity);
        }
    }
    return objects;
}

/// Selects what a click on the row of the entity does: with Shift the rows from the last one clicked without it.
void handle_entity_selection(const hierarchy_draw_context& draw_ctx,
                             const std::vector<hierarchy_row>& rows,
                             entt::handle entity)
{
    rtti::context& ctx = draw_ctx.ctx;
    auto& em = ctx.get_cached<editing_manager>();
    if(ImGui::GetIO().KeyShift)
    {
        stop_editing_label(ctx, entity);
        em.select_range(collect_selectable_rows(rows, draw_ctx.search, entity), entity, ImGui::GetIO().KeyCtrl);
        return;
    }
    auto mode = em.get_select_mode();
    em.queue_action<untracked_editor_state_action_t>("Select Entity",
        [&ctx, entity, mode]() mutable
        {
            stop_editing_label(ctx, entity);
            auto& em = ctx.get_cached<editing_manager>();
            em.select(entity, mode);
        });
}

void handle_entity_mouse_interactions(rtti::context& ctx, imgui_panels* panels, entt::handle entity, bool is_item_clicked_middle, bool is_item_double_clicked_left)
{
    if(is_item_clicked_middle)
    {
        panels->get_scene_panel().focus_entities(panels->get_scene_panel().get_camera(), {entity});
    }

    if(is_item_double_clicked_left)
    {
        panels->get_scene_panel().focus_entities(panels->get_scene_panel().get_camera(), {entity});
    }
}

/// The rename field, over the label: its text starts where the label's does.
void draw_entity_name_editor(rtti::context& ctx, entt::handle entity, const ImVec2& pos)
{
    auto& em = ctx.get_cached<editing_manager>();
    if(!em.is_selected(entity) || !is_editing_label())
    {
        return;
    }

    if(is_just_started_editing_label())
    {
        ImGui::SetKeyboardFocusHere();
    }

    ImGui::SetCursorScreenPos(pos);
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);

    auto edit_name = entity_panel::get_entity_name(entity);
    auto old_name = edit_name;
    ImGui::InputTextString("##rename", edit_name, ImGuiInputTextFlags_AutoSelectAll);

    if(ImGui::IsItemDeactivatedAfterEdit())
    {
        em.push_undo_stack_enabled(true);
        em.queue_action<entity_set_name_action_t>({},
            entity,
            old_name,
            edit_name);
        em.pop_undo_stack_enabled();
        stop_editing_label(ctx, entity);
    }

    ImGui::PopItemWidth();

    if(ImGui::IsItemDeactivated())
    {
        stop_editing_label(ctx, entity);
    }
}

auto has_shown_children(const hierarchy_search& search, const transform_component& transform) -> bool
{
    const auto& children = transform.get_children();
    return std::any_of(children.begin(),
                       children.end(),
                       [&](const entt::handle& child)
                       {
                           return child && search.is_shown(child.entity());
                       });
}

void collect_entity_rows(const hierarchy_search& search,
                         ImGuiID storage_seed,
                         entt::handle entity,
                         int depth,
                         int parent_index,
                         std::vector<hierarchy_row>& rows);

/// The rows of the shown entities among the siblings, each followed by the rows under it. The last
/// one ends the tree line of their parent.
void collect_sibling_rows(const hierarchy_search& search,
                          ImGuiID storage_seed,
                          const std::vector<entt::handle>& siblings,
                          int depth,
                          int parent_index,
                          std::vector<hierarchy_row>& rows)
{
    int last_index = -1;
    for(const entt::handle& sibling : siblings)
    {
        if(sibling && search.is_shown(sibling.entity()))
        {
            last_index = static_cast<int>(rows.size());
            collect_entity_rows(search, storage_seed, sibling, depth, parent_index, rows);
        }
    }
    if(last_index >= 0)
    {
        rows[last_index].is_last = true;
    }
}

/// The row of the entity, then the rows under it when it is open. A search opens every row.
void collect_entity_rows(const hierarchy_search& search,
                         ImGuiID storage_seed,
                         entt::handle entity,
                         int depth,
                         int parent_index,
                         std::vector<hierarchy_row>& rows)
{
    const auto& transform = entity.get<transform_component>();
    hierarchy_row row{};
    row.entity = entity;
    row.storage_id = get_row_storage_id(storage_seed, entity.entity());
    row.parent_index = parent_index;
    row.depth = depth;
    row.has_children = has_shown_children(search, transform);
    row.is_open = row.has_children && (search.is_active || ImGui::TreeNodeGetOpen(row.storage_id));
    const int index = static_cast<int>(rows.size());
    rows.push_back(row);
    if(row.is_open)
    {
        collect_sibling_rows(search, storage_seed, transform.get_children(), depth + 1, index, rows);
    }
}

/// The rows of the scene top to bottom, through the open rows only.
void collect_scene_rows(entt::registry& registry,
                        const hierarchy_search& search,
                        ImGuiID storage_seed,
                        std::vector<hierarchy_row>& rows)
{
    std::vector<entt::handle> roots;
    // Led by root_component, so that the order is its order.
    registry.view<root_component, transform_component>().each(
        [&](auto entity, auto&& root, auto&& transform)
        {
            roots.push_back(transform.get_owner());
        });
    rows.clear();
    collect_sibling_rows(search, storage_seed, roots, 0, -1, rows);
}

/// The rows drawn wherever they are: the focused one scrolls itself into view, and the active one takes the rename
/// field.
void include_pinned_rows(rtti::context& ctx,
                         const entt::registry& registry,
                         const std::vector<hierarchy_row>& rows,
                         ImGuiListClipper& clipper)
{
    auto& em = ctx.get_cached<editing_manager>();
    std::unordered_set<entt::entity> pinned;
    const auto* active = em.try_get_active_selection_as<entt::handle>();
    if(active != nullptr && active->registry() == &registry)
    {
        pinned.insert(active->entity());
    }
    const auto* focus = em.try_get_active_focus_as<entt::handle>();
    if(focus != nullptr && focus->registry() == &registry)
    {
        pinned.insert(focus->entity());
    }
    if(pinned.empty())
    {
        return;
    }
    for(int index = 0; index < static_cast<int>(rows.size()); ++index)
    {
        if(pinned.contains(rows[index].entity.entity()))
        {
            clipper.IncludeItemByIndex(index);
        }
    }
}

/// Where the tree line through the children of a node runs: under the middle of its arrow.
auto calc_tree_line_x(float node_min_x) -> float
{
    return ImTrunc(node_min_x + ImGui::GetFontSize() * 0.5f + ImGui::GetStyle().FramePadding.x);
}

void add_tree_line_down(float x, float min_y, float max_y)
{
    ImGui::GetWindowDrawList()->AddLineV(x, min_y, max_y, ImGui::GetColorU32(ImGuiCol_TreeLines), ImGui::GetStyle().TreeLinesSize);
}

void add_tree_line_across(float min_x, float max_x, float y)
{
    ImGui::GetWindowDrawList()->AddLineH(min_x, max_x, y, ImGui::GetColorU32(ImGuiCol_TreeLines), ImGui::GetStyle().TreeLinesSize);
}

/// The line of an open node's children starts under its arrow.
void draw_tree_line_to_children(float node_min_x, float node_max_y, float row_max_y)
{
    if(ImGui::GetStyle().TreeLinesSize > 0.0f)
    {
        add_tree_line_down(calc_tree_line_x(node_min_x), node_max_y, row_max_y);
    }
}

//-----------------------------------------------------------------------------
/// <summary>
/// The tree lines through a row, as ImGui draws them for the trees it pushes: from the line of the
/// parent to the arrow, the line of the parent on down to its last child, the lines above that go
/// on past the row, and the line of the row's own children. Each row draws its share, as only the
/// rows in view are drawn.
/// </summary>
//-----------------------------------------------------------------------------
void draw_entity_tree_lines(const std::vector<hierarchy_row>& rows, int index, const ImVec2& cell_min, float node_max_y)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    if(style.TreeLinesSize <= 0.0f)
    {
        return;
    }
    const hierarchy_row& row = rows[index];
    const float row_max_y = cell_min.y + hierarchy_cells::get_row_height();
    const float arrow_y = ImTrunc(cell_min.y + style.FramePadding.y + ImGui::GetFontSize() * 0.5f);
    // The line through the children of the rows at the depth; -1 is the scene's.
    const auto get_line_x = [&](int depth)
    {
        return calc_tree_line_x(cell_min.x - static_cast<float>(row.depth - depth) * style.IndentSpacing);
    };
    const float parent_line_x = get_line_x(row.depth - 1);
    const float arrow_x = ImTrunc(cell_min.x + style.FramePadding.x - style.ItemInnerSpacing.x);
    if(parent_line_x < arrow_x)
    {
        add_tree_line_across(parent_line_x, arrow_x, arrow_y);
    }
    add_tree_line_down(parent_line_x, cell_min.y, row.is_last ? arrow_y : row_max_y);
    for(int ancestor = row.parent_index; ancestor >= 0; ancestor = rows[ancestor].parent_index)
    {
        if(!rows[ancestor].is_last)
        {
            add_tree_line_down(get_line_x(rows[ancestor].depth - 1), cell_min.y, row_max_y);
        }
    }
    if(row.is_open)
    {
        draw_tree_line_to_children(cell_min.x, node_max_y, row_max_y);
    }
}

/// Call after TableNextRow(). The cells ask before the name cell has told who is hovered, and
/// they take the hover from the row: the row is hovered wherever the pointer is on it.
auto is_hierarchy_row_hovered() -> bool
{
    const ImGuiTable* table = ImGui::GetCurrentTable();
    const ImVec2 row_min(table->WorkRect.Min.x, table->RowPosY1);
    const ImVec2 row_max(table->WorkRect.Max.x, table->RowPosY1 + hierarchy_cells::get_row_height());
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
           ImGui::IsMouseHoveringRect(row_min, row_max, false);
}

/// The node draws the selection, in the accent wherever it was made: a selection made in the Scene view reads as one
/// made here. The hover is drawn for the whole row instead, since the value cells take it from the node.
constexpr int HIERARCHY_ROW_STYLE_COLORS = 2;
void push_entity_row_colors(bool is_selected)
{
    const ImVec4 selected_color = imgui_style::get_accent_color();
    ImGui::PushStyleColor(ImGuiCol_Header, selected_color);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, is_selected ? selected_color : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
}

/// Where the label of a tree node starts: past its arrow.
auto calc_tree_label_x(float cell_min_x) -> float
{
    return cell_min_x + ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.x * 2.0f;
}

auto calc_row_text_y(float row_min_y) -> float
{
    return ImFloor(row_min_y + (hierarchy_cells::get_row_height() - ImGui::GetFontSize()) * 0.5f);
}

/// Marks the first place the word of a search occurs in the text.
void draw_search_highlight(const ImVec2& text_pos, const std::string& text, const std::string& word, float max_x)
{
    const char* text_begin = text.c_str();
    const char* match = ImStristr(text_begin, text_begin + text.size(), word.c_str(), word.c_str() + word.size());
    if(match == nullptr)
    {
        return;
    }
    const float match_min_x = text_pos.x + ImGui::CalcTextSize(text_begin, match).x;
    const float match_max_x = ImMin(match_min_x + ImGui::CalcTextSize(match, match + word.size()).x, max_x);
    if(match_max_x <= match_min_x)
    {
        return;
    }
    ImVec4 color = imgui_style::get_accent_color();
    color.w = HIERARCHY_HIGHLIGHT_ALPHA;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(match_min_x, text_pos.y),
                                              ImVec2(match_max_x, text_pos.y + ImGui::GetFontSize()),
                                              ImGui::GetColorU32(color),
                                              calc_hierarchy_table_pixels(HIERARCHY_HIGHLIGHT_ROUNDING));
}

//-----------------------------------------------------------------------------
/// <summary>
/// The chip of the component a search found the entity by: its icon and name, right aligned at
/// max_x. With little room it keeps only the icon.
/// </summary>
/// <returns>Where the chip starts, or max_x when there is no room for it</returns>
//-----------------------------------------------------------------------------
auto draw_component_match_chip(const hierarchy_component_match& match, float label_x, float row_min_y, float max_x)
    -> float
{
    const std::string full_text = match.icon.empty() ? match.name : match.icon + " " + match.name;
    const float padding = calc_hierarchy_table_pixels(HIERARCHY_CHIP_PADDING_X);
    const float max_width = (max_x - label_x) * HIERARCHY_CHIP_MAX_SHARE;
    const bool is_full_fitting = ImGui::CalcTextSize(full_text.c_str()).x + 2.0f * padding <= max_width;
    const std::string text = is_full_fitting || match.icon.empty() ? full_text : match.icon;
    const float width = ImGui::CalcTextSize(text.c_str()).x + 2.0f * padding;
    if(width > max_width)
    {
        return max_x;
    }
    const float inset = calc_hierarchy_table_pixels(HIERARCHY_CHIP_INSET_Y);
    const ImRect chip(max_x - width, row_min_y + inset, max_x, row_min_y + hierarchy_cells::get_row_height() - inset);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(chip.Min, chip.Max, HIERARCHY_CHIP_FILL_COLOR, calc_hierarchy_table_pixels(HIERARCHY_CHIP_ROUNDING));
    draw_list->AddText(ImVec2(chip.Min.x + padding, calc_row_text_y(row_min_y)), HIERARCHY_CHIP_TEXT_COLOR, text.c_str());
    return chip.Min.x;
}

/// Icon, name and badge after the arrow, cut with an ellipsis at max_x. While searching, the name
/// that matches is marked, and a match by component gets its chip.
void draw_entity_label(const hierarchy_draw_context& draw_ctx, entt::handle entity, const ImVec2& cell_min, float max_x)
{
    const std::string text = get_entity_display_text(entity);
    const bool is_match = draw_ctx.search.is_match(entity.entity());
    ImVec4 color = entity_panel::get_entity_display_color(entity);
    if(!is_match)
    {
        color.w *= HIERARCHY_UNMATCHED_ALPHA;
    }
    const ImVec2 text_pos(calc_tree_label_x(cell_min.x), calc_row_text_y(cell_min.y));
    if(const hierarchy_component_match* component_match = draw_ctx.search.find_component_match(entity.entity()))
    {
        const float chip_min_x = draw_component_match_chip(*component_match, text_pos.x, cell_min.y, max_x);
        if(chip_min_x < max_x)
        {
            max_x = chip_min_x - calc_hierarchy_table_pixels(HIERARCHY_CHIP_GAP);
        }
    }
    if(draw_ctx.search.is_name_match(entity.entity()))
    {
        for(const std::string& word : draw_ctx.search.highlighted_words)
        {
            draw_search_highlight(text_pos, text, word, max_x);
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                              text_pos,
                              ImVec2(max_x, cell_min.y + hierarchy_cells::get_row_height()),
                              max_x,
                              text.c_str(),
                              nullptr,
                              nullptr);
    ImGui::PopStyleColor();
}

/// Everything the row's node answers to: focus, drag and drop, menu, selection and shortcuts.
/// Call right after the node, while it is the last item.
void handle_entity_row_input(const hierarchy_draw_context& draw_ctx,
                             const std::vector<hierarchy_row>& rows,
                             entt::handle entity)
{
    rtti::context& ctx = draw_ctx.ctx;
    auto& em = ctx.get_cached<editing_manager>();
    if(em.is_focused(entity))
    {
        ImGui::SetItemFocusFrame(ImGui::GetColorU32(HIERARCHY_FOCUS_FRAME_COLOR));
        if(!ImGui::IsItemVisible())
        {
            ImGui::SetScrollHereY();
        }
    }

    if(!is_editing_label())
    {
        check_drag(ctx, entity);
        check_context_menu(ctx, draw_ctx.panels, entity);
    }

    const bool is_item_focus_changed = ImGui::IsItemFocusChanged();
    const bool is_item_released_left = ImGui::IsItemReleased(ImGuiMouseButton_Left);
    const bool is_item_clicked_middle = ImGui::IsItemClicked(ImGuiMouseButton_Middle);
    const bool is_item_double_clicked_left = ImGui::IsItemDoubleClicked(ImGuiMouseButton_Left);
    if(is_item_released_left || is_item_focus_changed)
    {
        handle_entity_selection(draw_ctx, rows, entity);
    }

    if(draw_ctx.is_selected(entity))
    {
        handle_entity_mouse_interactions(ctx, draw_ctx.panels, entity, is_item_clicked_middle, is_item_double_clicked_left);
    }
}

/// The tree node, the tree lines, its label, the rename field and the prefab button.
void draw_entity_name_cell(const hierarchy_draw_context& draw_ctx, const std::vector<hierarchy_row>& rows, int index)
{
    rtti::context& ctx = draw_ctx.ctx;
    const hierarchy_row& row = rows[index];
    const entt::handle entity = row.entity;
    const ImVec2 cell_min = ImGui::GetCursorScreenPos();
    const float cell_max_x = cell_min.x + ImGui::GetContentRegionAvail().x;
    const bool is_selected = draw_ctx.is_selected(entity);
    if(draw_ctx.search.is_active)
    {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    }

    push_entity_row_colors(is_selected);
    ImGui::AlignTextToFramePadding();
    // The node draws no label: the row draws it, so that it can give way to the prefab button.
    ImGui::SetNextItemStorageID(row.storage_id);
    ImGui::TreeNodeEx("##node", get_entity_tree_node_flags(is_selected, row.has_children));
    const float node_max_y = ImGui::GetItemRectMax().y;
    ImGui::PopStyleColor(HIERARCHY_ROW_STYLE_COLORS);
    set_entity_tooltip(entity);
    handle_entity_row_input(draw_ctx, rows, entity);
    draw_entity_tree_lines(rows, index, cell_min, node_max_y);

    const bool has_open_prefab = is_prefab_instance_root(entity);
    const float label_max_x = cell_max_x - (has_open_prefab ? hierarchy_cells::get_open_prefab_button_width() : 0.0f);
    const bool is_renaming = is_selected && is_editing_label();
    if(!is_renaming)
    {
        draw_entity_label(draw_ctx, entity, cell_min, label_max_x);
    }
    const ImVec2 editor_pos(calc_tree_label_x(cell_min.x) - ImGui::GetStyle().FramePadding.x, cell_min.y);
    draw_entity_name_editor(ctx, entity, editor_pos);

    if(has_open_prefab)
    {
        const ImRect cell_rect(cell_min, ImVec2(cell_max_x, cell_min.y + hierarchy_cells::get_row_height()));
        if(hierarchy_cells::draw_open_prefab_button(cell_rect))
        {
            open_prefab_of(ctx, entity);
        }
    }
}

/// The cells besides the name. They come after the node that spans the row: an item laid over
/// one that allows overlap takes the hover from it only when it is submitted later.
void draw_entity_value_cells(rtti::context& ctx, const hierarchy_cells::row_state& row)
{
    if(ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::active)))
    {
        hierarchy_cells::draw_active_cell(ctx, row);
    }
    if(ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::static_flag)))
    {
        hierarchy_cells::draw_static_cell(ctx, row);
    }
    if(ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::layer)))
    {
        hierarchy_cells::draw_layer_cell(ctx, row);
    }
    if(ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::tag)))
    {
        hierarchy_cells::draw_tag_cell(ctx, row);
    }
}

void draw_entity_row(const hierarchy_draw_context& draw_ctx, const std::vector<hierarchy_row>& rows, int index)
{
    const hierarchy_row& row = rows[index];
    // The row is indented to its depth while it is drawn: the rows push no tree.
    const float indent = static_cast<float>(row.depth) * ImGui::GetStyle().IndentSpacing;
    const bool is_indented = row.depth > 0;
    if(is_indented)
    {
        ImGui::Indent(indent);
    }
    ImGui::PushID(static_cast<int>(row.entity.entity()));

    ImGui::TableNextRow(ImGuiTableRowFlags_None, hierarchy_cells::get_row_height());
    const hierarchy_cells::row_state row_state{row.entity, is_hierarchy_row_hovered()};
    if(row_state.is_hovered)
    {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(ImGuiCol_HeaderHovered, HIERARCHY_ROW_HOVERED_ALPHA));
    }
    ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::name));
    draw_entity_name_cell(draw_ctx, rows, index);
    draw_entity_value_cells(draw_ctx.ctx, row_state);

    ImGui::PopID();
    if(is_indented)
    {
        ImGui::Unindent(indent);
    }
}

/// Only the rows in view are drawn, and those the clipper keeps for keyboard navigation and
/// include_pinned_rows() adds.
void draw_entity_rows(const hierarchy_draw_context& draw_ctx, const entt::registry& registry, const std::vector<hierarchy_row>& rows)
{
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()), hierarchy_cells::get_row_height());
    include_pinned_rows(draw_ctx.ctx, registry, rows, clipper);
    while(clipper.Step())
    {
        for(int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
        {
            draw_entity_row(draw_ctx, rows, index);
        }
    }
}

/// The scene heads the tree: a drop on it moves entities to the top level, its menu creates there.
auto draw_scene_row(const hierarchy_draw_context& draw_ctx, const std::string& scene_name, const char* icon, bool has_children)
    -> bool
{
    ImGui::TableNextRow(ImGuiTableRowFlags_None, hierarchy_cells::get_row_height());
    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, HIERARCHY_SCENE_ROW_COLOR);
    ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::name));
    const ImVec2 cell_min = ImGui::GetCursorScreenPos();
    const float cell_max_x = cell_min.x + ImGui::GetContentRegionAvail().x;
    if(draw_ctx.search.is_active)
    {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    }
    ImGui::AlignTextToFramePadding();
    // Its rows draw the tree lines; the scene draws only the start of the line to them.
    const bool is_open = ImGui::TreeNodeEx("###scene_root",
                                           ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAllColumns |
                                               ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                               ImGuiTreeNodeFlags_DrawLinesNone);
    if(is_open && has_children)
    {
        draw_tree_line_to_children(cell_min.x, ImGui::GetItemRectMax().y, cell_min.y + hierarchy_cells::get_row_height());
    }
    process_drag_drop_target(draw_ctx.ctx, {});
    if(ImGui::BeginPopupContextItem("##scene_context_menu"))
    {
        {
            ImGui::ContextMenuStyleScope style_scope;
            draw_common_menu_items(draw_ctx.ctx, {});
        }
        ImGui::EndPopup();
    }

    const std::string text = std::string(icon) + " " + scene_name;
    ImGui::PushFont(ImGui::Font::Bold);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                              ImVec2(calc_tree_label_x(cell_min.x), calc_row_text_y(cell_min.y)),
                              ImVec2(cell_max_x, cell_min.y + hierarchy_cells::get_row_height()),
                              cell_max_x,
                              text.c_str(),
                              nullptr,
                              nullptr);
    ImGui::PopFont();
    return is_open;
}

/// A muted line in place of the entities, where there are none to show.
void draw_hierarchy_note_row(const char* note)
{
    ImGui::TableNextRow(ImGuiTableRowFlags_None, hierarchy_cells::get_row_height());
    ImGui::TableSetColumnIndex(static_cast<int>(hierarchy_column::name));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", note);
}

//-----------------------------------------------------------------------------
/// <summary>
/// The columns of the table. The value columns the panel has no room for are switched off: the
/// name keeps its minimum width, and the others give way in HIERARCHY_COLUMN_PRIORITY order.
/// Columns the user hid take no room.
/// </summary>
//-----------------------------------------------------------------------------
void setup_hierarchy_columns(float table_width)
{
    const ImGuiTable* table = ImGui::GetCurrentTable();
    const float active_width = hierarchy_cells::get_row_height();
    std::array<bool, static_cast<size_t>(hierarchy_column::count)> is_disabled{};
    float room = table_width - active_width - calc_hierarchy_table_pixels(HIERARCHY_TABLE_NAME_MIN_WIDTH);
    for(const hierarchy_column column : HIERARCHY_COLUMN_PRIORITY)
    {
        const auto& desc = *std::find_if(HIERARCHY_VALUE_COLUMNS.begin(),
                                         HIERARCHY_VALUE_COLUMNS.end(),
                                         [&](const hierarchy_value_column& value_column)
                                         {
                                             return value_column.column == column;
                                         });
        if(!table->Columns[static_cast<int>(column)].IsUserEnabled)
        {
            continue;
        }
        const float width = calc_hierarchy_table_pixels(desc.width);
        is_disabled[static_cast<size_t>(column)] = room < width;
        room -= is_disabled[static_cast<size_t>(column)] ? 0.0f : width;
    }

    const ImGuiTableColumnFlags fixed_flags = ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_IndentDisable;
    ImGui::TableSetupColumn(ICON_MDI_EYE_OUTLINE "###active",
                            fixed_flags | ImGuiTableColumnFlags_NoResize | ImGuiTableColumnFlags_NoHide,
                            active_width,
                            static_cast<ImGuiID>(hierarchy_column::active));
    ImGui::TableSetupColumn("Name",
                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_IndentEnable,
                            0.0f,
                            static_cast<ImGuiID>(hierarchy_column::name));
    for(const hierarchy_value_column& value_column : HIERARCHY_VALUE_COLUMNS)
    {
        const bool is_column_disabled = is_disabled[static_cast<size_t>(value_column.column)];
        ImGui::TableSetupColumn(value_column.label,
                                fixed_flags | (is_column_disabled ? ImGuiTableColumnFlags_Disabled : 0),
                                calc_hierarchy_table_pixels(value_column.width),
                                static_cast<ImGuiID>(value_column.column));
    }
    ImGui::TableSetupScrollFreeze(0, 1);
}

/// The header row, one row high with the names centered on it. The eye column shows its icon.
void draw_hierarchy_header_row()
{
    const float row_height = hierarchy_cells::get_row_height();
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers, row_height);
    for(int column = 0; column < ImGui::TableGetColumnCount(); ++column)
    {
        if(!ImGui::TableSetColumnIndex(column))
        {
            continue;
        }
        const ImVec2 cell_min = ImGui::GetCursorScreenPos();
        const float cell_max_x = cell_min.x + ImGui::GetContentRegionAvail().x;
        const char* name = ImGui::TableGetColumnName(column);
        const char* name_end = ImGui::FindRenderedTextEnd(name);
        ImGui::PushID(column);
        ImGui::TableHeader("##header");
        ImGui::PopID();
        const bool is_active_column = column == static_cast<int>(hierarchy_column::active);
        const float name_width = ImGui::CalcTextSize(name, name_end).x;
        const float name_x = is_active_column ? ImFloor(cell_min.x + (cell_max_x - cell_min.x - name_width) * 0.5f) : cell_min.x;
        const float text_y = calc_row_text_y(cell_min.y);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_TextDisabled));
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                                  ImVec2(name_x, text_y),
                                  ImVec2(cell_max_x, cell_min.y + row_height),
                                  cell_max_x,
                                  name,
                                  name_end,
                                  nullptr);
        ImGui::PopStyleColor();
        if(is_active_column)
        {
            ImGui::SetItemTooltipEx("%s", "Active");
        }
    }
}

using search_words = std::vector<std::string>;

/// The terms of a search, split the way ImGuiTextFilter splits them: into terms at the commas, and each term into words.
struct hierarchy_search_terms
{
    /// A component whose name contains every word of one of these matches, with the component prefix stripped.
    std::vector<search_words> component_terms;
    /// An entity whose name matches one of these, a single word each, is left out.
    std::vector<search_words> excluded_terms;
    /// The words of the first term that is not for components only.
    search_words highlighted_words;
};

auto parse_search_terms(const ImGuiTextFilter& filter) -> hierarchy_search_terms
{
    const auto get_words = [&](int first, int count)
    {
        search_words words;
        for(int index = first; index < first + count; ++index)
        {
            const ImGuiTextFilterItem& item = filter._Items[index];
            words.emplace_back(item.Begin, size_t(item.Len));
        }
        return words;
    };
    hierarchy_search_terms terms;
    for(int index = 0; index < filter._CountExclude; ++index)
    {
        terms.excluded_terms.push_back(get_words(index, 1));
    }
    const size_t prefix_length = std::strlen(HIERARCHY_COMPONENT_TERM_PREFIX);
    // The first word of a term holds how many words the term has.
    for(int first = filter._CountExclude; first < filter._Items.Size; first += filter._Items[first].CountInclude)
    {
        search_words words = get_words(first, filter._Items[first].CountInclude);
        std::string& first_word = words.front();
        const bool is_component_only = ImStrnicmp(first_word.c_str(), HIERARCHY_COMPONENT_TERM_PREFIX, prefix_length) == 0;
        if(is_component_only)
        {
            first_word.erase(0, prefix_length);
            if(first_word.empty())
            {
                words.erase(words.begin());
            }
        }
        else if(terms.highlighted_words.empty())
        {
            terms.highlighted_words = words;
        }
        if(!words.empty())
        {
            terms.component_terms.push_back(std::move(words));
        }
    }
    return terms;
}

auto matches_any_term(const std::string& text, const std::vector<search_words>& terms) -> bool
{
    const char* text_end = text.c_str() + text.size();
    const auto contains_word = [&](const std::string& word)
    {
        return ImStristr(text.c_str(), text_end, word.c_str(), word.c_str() + word.size()) != nullptr;
    };
    return std::any_of(terms.begin(),
                       terms.end(),
                       [&](const search_words& words)
                       {
                           return std::all_of(words.begin(), words.end(), contains_word);
                       });
}

/// A component type a search looks for.
struct hierarchy_component_kind
{
    std::string name;
    std::string icon;
    /// Appends the entities of the registry that have the component.
    void (*collect_entities)(entt::registry& registry, std::vector<entt::entity>& entities);
};

/// Every entity has these: searching by them would find everything.
template<typename T>
constexpr bool is_hierarchy_core_component = std::is_same_v<T, id_component> || std::is_same_v<T, tag_component> ||
                                             std::is_same_v<T, layer_component> ||
                                             std::is_same_v<T, transform_component> ||
                                             std::is_same_v<T, prefab_id_component>;

/// The components the inspector lists, the core ones aside.
auto get_searchable_components() -> const std::vector<hierarchy_component_kind>&
{
    static const std::vector<hierarchy_component_kind> kinds = []()
    {
        std::vector<hierarchy_component_kind> result;
        hpp::for_each_tuple_type<all_inspectable_components>(
            [&](auto index)
            {
                using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
                if constexpr(!is_hierarchy_core_component<ctype>)
                {
                    const entt::meta_type type = entt::resolve<ctype>();
                    result.push_back({entt::get_pretty_name(type),
                                      get_component_icon(type),
                                      [](entt::registry& registry, std::vector<entt::entity>& entities)
                                      {
                                          const auto view = registry.view<ctype>();
                                          entities.insert(entities.end(), view.begin(), view.end());
                                      }});
                }
            });
        return result;
    }();
    return kinds;
}

/// C# scripts are components to the user: they are searched by their class names.
auto find_matching_script_name(const script_component& scripts, const std::vector<search_words>& terms) -> std::string
{
    for(const auto& script : scripts.get_script_components())
    {
        if(!script.pinned)
        {
            continue;
        }
        const auto& object = script.pinned->get_object();
        if(!object.valid())
        {
            continue;
        }
        const auto& type = object.get_type();
        if(!type.valid())
        {
            continue;
        }
        std::string name = type.get_name();
        if(matches_any_term(name, terms))
        {
            return name;
        }
    }
    return {};
}

/// The entities of the registry with a component whose name matches, and the first such component
/// of each. An entity whose name matches an excluded term is left out.
void collect_component_matches(entt::registry& registry,
                               const hierarchy_search_terms& terms,
                               std::unordered_map<entt::entity, hierarchy_component_match>& matches)
{
    if(terms.component_terms.empty())
    {
        return;
    }
    const auto is_excluded = [&](entt::entity entity)
    {
        return !terms.excluded_terms.empty() &&
               matches_any_term(entity_panel::get_entity_name(entt::handle(registry, entity)), terms.excluded_terms);
    };
    std::vector<entt::entity> entities;
    for(const hierarchy_component_kind& kind : get_searchable_components())
    {
        if(!matches_any_term(kind.name, terms.component_terms))
        {
            continue;
        }
        entities.clear();
        kind.collect_entities(registry, entities);
        for(const entt::entity entity : entities)
        {
            if(!is_excluded(entity))
            {
                matches.try_emplace(entity, hierarchy_component_match{kind.name, kind.icon});
            }
        }
    }
    registry.view<script_component>().each(
        [&](entt::entity entity, const script_component& scripts)
        {
            const std::string script_name = find_matching_script_name(scripts, terms.component_terms);
            if(!script_name.empty() && !is_excluded(entity))
            {
                matches.try_emplace(entity, hierarchy_component_match{script_name, ICON_MDI_LANGUAGE_CSHARP});
            }
        });
}

/// A cross over the right end of the search field just submitted, which empties it.
} // namespace

// ============================================================================
// Hierarchy Panel Implementation
// ============================================================================

hierarchy_panel::hierarchy_panel(imgui_panels* parent, const char* name) : entity_panel(parent, name)
{
}

void hierarchy_panel::init(rtti::context& ctx)
{
}

auto hierarchy_panel::get_scene_display_name(const editing_manager& em, scene* target_scene) const -> std::string
{
    std::string name;

    if (em.is_prefab_mode())
    {
        name = fs::path(em.edited_prefab.id()).filename().string();
        if (name.empty())
        {
            name = "Prefab";
        }
        if(em.has_unsaved_prefab_changes())
        {
            name.append("*");
        }
    }
    else
    {
        name = target_scene->source.name();
        if (name.empty())
        {
            name = "Unnamed";
        }
        name.append(" ").append(ex::get_type<scene_prefab>());

        if(em.has_unsaved_changes())
        {
            name.append("*");
        }
    }

    return name;
}

void hierarchy_panel::draw_toolbar(rtti::context& ctx)
{
    auto& em = ctx.get_cached<editing_manager>();
    if(panel_toolbar::begin_strip("##hierarchy_toolbar"))
    {
        if(em.is_prefab_mode())
        {
            if(panel_toolbar::button("##back_to_scene", ICON_MDI_ARROW_LEFT " Scene", "Save the prefab and go back to the scene", true))
            {
                em.exit_prefab_mode(ctx, editing_manager::save_option::yes);
            }
            panel_toolbar::separator();
        }
        draw_create_dropdown(ctx);
        draw_search_field();
    }
    panel_toolbar::end_strip();
}

void hierarchy_panel::draw_create_dropdown(rtti::context& ctx)
{
    if(!panel_toolbar::begin_dropdown("##create", ICON_MDI_PLUS, "Create an entity at the top level of the scene"))
    {
        return;
    }
    {
        ImGui::ContextMenuStyleScope style_scope;
        draw_common_menu_items(ctx, {});
    }
    panel_toolbar::end_dropdown();
}

void hierarchy_panel::draw_search_field()
{
    panel_toolbar::search_field(filter_,
                                ICON_MDI_MAGNIFY " Search...",
                                HIERARCHY_SEARCH_TOOLTIP,
                                HIERARCHY_SEARCH_FIELD_MIN_WIDTH,
                                HIERARCHY_SEARCH_FIELD_MAX_WIDTH);
}

void hierarchy_panel::update_search(scene& target_scene)
{
    search_.name_matches.clear();
    search_.component_matches.clear();
    search_.shown.clear();
    search_.is_active = filter_.IsActive();
    const hierarchy_search_terms terms = parse_search_terms(filter_);
    search_.highlighted_words = terms.highlighted_words;
    if(!search_.is_active)
    {
        return;
    }
    entt::registry& registry = *target_scene.registry;
    // A component-only term is in no name, so the filter matches names by the other terms alone.
    registry.view<transform_component>().each(
        [&](entt::entity entity, transform_component& transform)
        {
            if(filter_.PassFilter(entity_panel::get_entity_name(entt::handle(registry, entity)).c_str()))
            {
                search_.name_matches.insert(entity);
            }
        });
    collect_component_matches(registry, terms, search_.component_matches);
    for(const entt::entity entity : search_.name_matches)
    {
        add_search_path(registry, entity);
    }
    for(const auto& [entity, match] : search_.component_matches)
    {
        add_search_path(registry, entity);
    }
}

void hierarchy_panel::add_search_path(entt::registry& registry, entt::entity entity)
{
    // Every entity on the way up is shown too. The walk ends at one already shown: the entities
    // above it are as well.
    entt::handle current(registry, entity);
    while(current && search_.shown.insert(current.entity()).second)
    {
        const auto* transform = current.try_get<transform_component>();
        current = transform != nullptr ? transform->get_parent() : entt::handle{};
    }
}

void hierarchy_panel::draw_scene_table(rtti::context& ctx, scene& target_scene)
{
    const float table_width = ImGui::GetContentRegionAvail().x;
    // Each table row latches the cell padding: it stays pushed until the table ends.
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(calc_hierarchy_table_pixels(HIERARCHY_TABLE_CELL_PADDING_X), 0.0f));
    if(ImGui::BeginTable("##hierarchy_table", static_cast<int>(hierarchy_column::count), HIERARCHY_TABLE_FLAGS))
    {
        setup_hierarchy_columns(table_width);
        draw_hierarchy_header_row();
        draw_scene_rows(ctx, target_scene);
        // After the rows, so that the menu knows whether one of them is under the pointer.
        draw_window_context_menu(ctx, parent_);
        handle_window_empty_click(ctx);
        const ImRect table_rect = ImGui::GetCurrentTable()->OuterRect;
        ImGui::EndTable();
        process_scene_drop_target(ctx, table_rect);
    }
    ImGui::PopStyleVar();
}

void hierarchy_panel::draw_scene_rows(rtti::context& ctx, scene& target_scene)
{
    auto& em = ctx.get_cached<editing_manager>();
    const hierarchy_draw_context draw_ctx{ctx, parent_, search_, collect_selected_entities(em, target_scene)};
    const std::string scene_name = get_scene_display_name(em, &target_scene);
    // The frame padding sets the height of the tree nodes, one row, and the room around the arrow.
    const float frame_padding_y = ImFloor((hierarchy_cells::get_row_height() - ImGui::GetFontSize()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(calc_hierarchy_table_pixels(HIERARCHY_TABLE_ARROW_PADDING_X), frame_padding_y));
    // A search unfolds its results on tree state of its own, so the folding of the plain tree is
    // as it was once the search is cleared.
    ImGui::PushID(search_.is_active ? "##search_tree" : "##tree");
    entt::registry& registry = *target_scene.registry;
    if(is_roots_order_changed())
    {
        registry.sort<root_component>(
            [](auto const& lhs, auto const& rhs)
            {
                // Return true if lhs should come before rhs
                return lhs.order < rhs.order;
            });

        reset_roots_order_changed();
    }
    const ImGuiID storage_seed = ImGui::GetID("##rows");
    // A search opens every row on its own.
    if(!search_.is_active)
    {
        open_focused_ancestors(ctx, registry, storage_seed);
    }
    collect_scene_rows(registry, search_, storage_seed, rows_);

    const char* scene_icon = em.is_prefab_mode() ? ICON_MDI_CUBE : ICON_MDI_MOVIE_OPEN_OUTLINE;
    if(draw_scene_row(draw_ctx, scene_name, scene_icon, !rows_.empty()))
    {
        draw_entity_rows(draw_ctx, registry, rows_);

        if(rows_.empty())
        {
            draw_hierarchy_note_row(search_.is_active ? fmt::format("No entity matches \"{}\".", filter_.InputBuf).c_str()
                                                      : "Press " ICON_MDI_PLUS " to create an entity.");
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
    ImGui::PopStyleVar();
}

void hierarchy_panel::handle_window_empty_click(rtti::context& ctx) const
{
    auto& em = ctx.get_cached<editing_manager>();
    if(ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        if(!ImGui::IsAnyItemHovered())
        {
            em.unselect();
        }
    }
}

void hierarchy_panel::on_after_render(rtti::context& ctx)
{
    (void)ctx;
    update_editing();
}

auto hierarchy_panel::get_window_flags() const -> ImGuiWindowFlags
{
    // The table scrolls on its own, under a toolbar that stays.
    return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
}

void hierarchy_panel::draw_ui(rtti::context& ctx)
{
    draw_toolbar(ctx);

    auto& em = ctx.get_cached<editing_manager>();
    scene* target_scene = em.get_active_scene(ctx);
    if(target_scene == nullptr)
    {
        return;
    }
    update_search(*target_scene);
    draw_scene_table(ctx, *target_scene);
    handle_panel_shortcuts(ctx);
}

void hierarchy_panel::handle_panel_shortcuts(rtti::context& ctx)
{
    // Not while a field takes the keys: a rename or the search field.
    if(!ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || ImGui::IsAnyItemActive() || is_editing_label())
    {
        return;
    }
    auto& em = ctx.get_cached<editing_manager>();
    if(ImGui::IsCombinationKeyPressed(shortcuts::select_all))
    {
        select_all_rows(ctx);
    }
    const auto selections = em.try_get_selections_as_copy<entt::handle>();
    if(ImGui::IsKeyPressed(shortcuts::delete_item) && !selections.empty())
    {
        delete_entities(selections);
    }
    if(ImGui::IsKeyPressed(shortcuts::rename_item, false) && !selections.empty())
    {
        queue_rename(ctx, selections.back());
    }
    if(ImGui::IsKeyPressed(shortcuts::focus_selected, false) && !selections.empty())
    {
        auto& scene_view = parent_->get_scene_panel();
        scene_view.focus_entities(scene_view.get_camera(), selections);
    }
    handle_entity_shortcuts(ctx, selections);
}

void hierarchy_panel::select_all_rows(rtti::context& ctx) const
{
    const auto objects = collect_selectable_rows(rows_, search_);
    ctx.get_cached<editing_manager>().select_objects(objects, fmt::format("All ({})", objects.size()));
}

} // namespace unravel
