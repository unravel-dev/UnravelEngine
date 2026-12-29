#include "picking_manager.h"
#include "thumbnail_manager.h"
#include <editor/hub/hub.h>
#include <editor/hub/panels/panel.h>
#include <editor/hub/panels/scene_panel/scene_panel.h>

#include <graphics/debugdraw.h>
#include <graphics/render_pass.h>
#include <graphics/texture.h>
#include <logging/logging.h>
#include <engine/profiler/profiler.h>

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/events.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/rendering/dynamic_geometry/dynamic_geometry_draw.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/animation/ecs/components/animation_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ui/ecs/components/ui_document_component.h>

#include <algorithm>
#include <unordered_set>
namespace unravel
{

namespace
{
auto to_bx(const math::vec3& data) -> bx::Vec3
{
    return {data.x, data.y, data.z};
}

/// Pixels a line or a trail is at least wide in the pick pass.
constexpr float PICK_STRIP_PIXELS = 8.0f;

/// The least width a strip is picked with: what PICK_STRIP_PIXELS cover as @p cam sees them, at every distance.
auto get_pick_width_floor(const camera& cam) -> strip_width_floor
{
    const float viewport_height = std::max(float(cam.get_viewport_size().height), 1.0f);
    const float scale = std::max(std::abs(cam.get_projection()[1][1]), 1.0e-6f);
    // The world size of the pixels: one metre away through a perspective, anywhere through an orthographic view.
    const float width = PICK_STRIP_PIXELS * 2.0f / (scale * viewport_height);
    const bool is_orthographic = cam.get_projection_mode() == projection_mode::orthographic;
    return is_orthographic ? strip_width_floor{width, 0.0f} : strip_width_floor{0.0f, width};
}

/// How far @p floor widens anything within @p box, as a camera at @p eye sees it.
auto get_pick_margin(const strip_width_floor& floor, const math::bbox& box, const math::vec3& eye) -> float
{
    const float farthest = math::distance(eye, box.get_center()) + math::length(box.max - box.min) * 0.5f;
    return (floor.constant + floor.per_metre * farthest) * 0.5f;
}

/// The colour the pick pass draws entity @p e with: its id, a byte to a channel.
auto get_pick_id_color(entt::entity e) -> math::vec4
{
    const auto id = ENTT_ID_TYPE(e);
    return {float(id & 0xff) / 255.0f, float((id >> 8) & 0xff) / 255.0f, float((id >> 16) & 0xff) / 255.0f, float((id >> 24) & 0xff) / 255.0f};
}

auto from_bx(const bx::Vec3& data) -> math::vec3
{
    return {data.x, data.y, data.z};
}

} // namespace

// Helper functions for different picking types
namespace
{
// Type 1: Position-only picking
bool is_position_in_selection_area(const math::vec3& world_position,
                                   const camera& pick_camera,
                                   const math::vec2& pick_position,
                                   const math::vec2& pick_area)
{
    // Project position to screen space
    math::vec3 screen_pos = pick_camera.world_to_viewport(world_position);

    // Check if position is within the selection rectangle
    return (
        screen_pos.x >= pick_position.x - pick_area.x * 0.5f && screen_pos.x <= pick_position.x + pick_area.x * 0.5f &&
        screen_pos.y >= pick_position.y - pick_area.y * 0.5f && screen_pos.y <= pick_position.y + pick_area.y * 0.5f);
}

// Type 3: Global bounds (already world-space)
bool are_corners_in_selection_area(hpp::span<const math::vec3> corners,
                                   const camera& pick_camera,
                                   const math::vec2& pick_position,
                                   const math::vec2& pick_area)
{
    // Check if all corners are in selection area
    bool all_corners_in_selection = true;
    for(int i = 0; i < 8; ++i)
    {
        // Project to screen space (corners are already in world space)
        math::vec3 screen_pos = pick_camera.world_to_viewport(corners[i]);

        // Check if this corner is within the selection rectangle
        bool corner_in_selection = (screen_pos.x >= pick_position.x - pick_area.x * 0.5f &&
                                    screen_pos.x <= pick_position.x + pick_area.x * 0.5f &&
                                    screen_pos.y >= pick_position.y - pick_area.y * 0.5f &&
                                    screen_pos.y <= pick_position.y + pick_area.y * 0.5f);

        all_corners_in_selection &= corner_in_selection;
    }

    return all_corners_in_selection;
}

// Type 2: Local bounds with transform (existing logic)
bool are_local_bounds_in_selection_area(const math::bbox& local_bounds,
                                        const math::transform& world_transform,
                                        const camera& pick_camera,
                                        const math::vec2& pick_position,
                                        const math::vec2& pick_area)
{
    // Generate bounding box corners
    math::vec3 corners[8] = {
        world_transform.transform_coord({local_bounds.min.x, local_bounds.min.y, local_bounds.min.z}),
        world_transform.transform_coord({local_bounds.max.x, local_bounds.min.y, local_bounds.min.z}),
        world_transform.transform_coord({local_bounds.min.x, local_bounds.max.y, local_bounds.min.z}),
        world_transform.transform_coord({local_bounds.max.x, local_bounds.max.y, local_bounds.min.z}),
        world_transform.transform_coord({local_bounds.min.x, local_bounds.min.y, local_bounds.max.z}),
        world_transform.transform_coord({local_bounds.max.x, local_bounds.min.y, local_bounds.max.z}),
        world_transform.transform_coord({local_bounds.min.x, local_bounds.max.y, local_bounds.max.z}),
        world_transform.transform_coord({local_bounds.max.x, local_bounds.max.y, local_bounds.max.z})};

    return are_corners_in_selection_area(corners, pick_camera, pick_position, pick_area);
}

// Type 3: Global bounds (already world-space)
bool are_global_bounds_in_selection_area(const math::bbox& world_bounds,
                                         const camera& pick_camera,
                                         const math::vec2& pick_position,
                                         const math::vec2& pick_area)
{
    // Generate bounding box corners (already in world space)
    math::vec3 corners[8] = {{world_bounds.min.x, world_bounds.min.y, world_bounds.min.z},
                             {world_bounds.max.x, world_bounds.min.y, world_bounds.min.z},
                             {world_bounds.min.x, world_bounds.max.y, world_bounds.min.z},
                             {world_bounds.max.x, world_bounds.max.y, world_bounds.min.z},
                             {world_bounds.min.x, world_bounds.min.y, world_bounds.max.z},
                             {world_bounds.max.x, world_bounds.min.y, world_bounds.max.z},
                             {world_bounds.min.x, world_bounds.max.y, world_bounds.max.z},
                             {world_bounds.max.x, world_bounds.max.y, world_bounds.max.z}};

    return are_corners_in_selection_area(corners, pick_camera, pick_position, pick_area);
}
} // namespace

namespace
{
/**
 * @brief Finds the model component that owns the given armature entity.
 * @param registry The registry to search in.
 * @param armature_entity The entity that might be part of an armature.
 * @return Handle to the entity with model_component that owns this armature, or empty handle if not found.
 */
auto find_model_owner(entt::registry& registry, entt::handle armature_entity) -> entt::handle
{
    if(!armature_entity)
    {
        return {};
    }
    auto view = registry.view<model_component>();
    for(auto e : view)
    {
        entt::handle model_entity(registry, e);
        auto& model_comp = view.get<model_component>(e);
        const auto& armature_entities = model_comp.get_armature_entities();
        for(const auto& arm_ent : armature_entities)
        {
            if(arm_ent == armature_entity)
            {
                return model_entity;
            }
        }
    }
    return {};
}

/**
 * @brief Checks if two entities belong to the same imported model (armature).
 * @param registry The registry to search in.
 * @param entity1 First entity to check.
 * @param entity2 Second entity to check.
 * @return True if both entities belong to the same model's armature, false otherwise.
 */
auto are_in_same_model(entt::registry& registry, entt::handle entity1, entt::handle entity2) -> bool
{
    if(!entity1 || !entity2)
    {
        return false;
    }
    auto model_owner1 = find_model_owner(registry, entity1);
    auto model_owner2 = find_model_owner(registry, entity2);
    if(!model_owner1 || !model_owner2)
    {
        return false;
    }
    return model_owner1 == model_owner2;
}

/**
 * @brief Gets the logical top-level entity a click on @p entity selects.
 * Walks up the entire parent hierarchy to the root, records depths of markers,
 * then selects based on priority:
 * 1. First priority: Prefab root (prefab_component) - closest to root wins
 * 2. Second priority: Animation (animation_component) - closest to root wins
 * 3. Third priority: Root with no parent inside the same imported model (armature nodes)
 * @param registry The registry to search in.
 * @param entity The entity to start from.
 * @return The logical top-level entity handle.
 */
auto get_logical_top_level_entity(entt::registry& registry, entt::handle entity) -> entt::handle
{
    if(!entity)
    {
        return {};
    }
    entt::handle starting_model_owner = {};
    bool is_starting_in_armature = false;
    auto starting_model = find_model_owner(registry, entity);
    if(starting_model)
    {
        starting_model_owner = starting_model;
        is_starting_in_armature = true;
    }
    struct marker_info
    {
        entt::handle entity;
        int depth;
    };
    hpp::optional<marker_info> prefab_marker;
    hpp::optional<marker_info> animation_marker;
    hpp::optional<marker_info> model_root_marker;
    entt::handle last_in_same_model = entity;
    auto current = entity;
    int depth = 0;
    while(current)
    {
        if(current.try_get<prefab_component>())
        {
            if(!prefab_marker || prefab_marker->depth > depth)
            {
                prefab_marker = {current, depth};
            }
        }
        if(current.try_get<animation_component>())
        {
            if(!animation_marker || animation_marker->depth > depth)
            {
                animation_marker = {current, depth};
            }
        }
        auto* transform = current.try_get<transform_component>();
        if(!transform)
        {
            break;
        }
        auto parent = transform->get_parent();
        if(!parent)
        {
            if(is_starting_in_armature)
            {
                auto current_model = find_model_owner(registry, current);
                if(current_model == starting_model_owner)
                {
                    if(!model_root_marker || model_root_marker->depth > depth)
                    {
                        model_root_marker = {current, depth};
                    }
                }
            }
            else
            {
                if(!model_root_marker || model_root_marker->depth > depth)
                {
                    model_root_marker = {current, depth};
                }
            }
            break;
        }
        if(is_starting_in_armature)
        {
            if(are_in_same_model(registry, current, parent))
            {
                last_in_same_model = current;
            }
            else
            {
                if(!model_root_marker || model_root_marker->depth > depth)
                {
                    model_root_marker = {last_in_same_model, depth};
                }
                is_starting_in_armature = false;
            }
        }
        current = parent;
        depth++;
    }
    if(prefab_marker)
    {
        return prefab_marker->entity;
    }
    if(animation_marker)
    {
        return animation_marker->entity;
    }
    if(model_root_marker)
    {
        return model_root_marker->entity;
    }
    return entity;
}

/**
 * @brief Checks if a potential ancestor is an ancestor (direct or indirect parent) of a child entity.
 * @param potential_ancestor The entity that might be an ancestor.
 * @param child The entity to check ancestry for.
 * @return True if potential_ancestor is an ancestor of child, false otherwise.
 */
auto is_ancestor_of(entt::handle potential_ancestor, entt::handle child) -> bool
{
    if(!child || !potential_ancestor)
    {
        return false;
    }
    auto* transform = child.try_get<transform_component>();
    if(!transform)
    {
        return false;
    }
    entt::handle current = transform->get_parent();
    while(current)
    {
        if(current == potential_ancestor)
        {
            return true;
        }
        auto* current_transform = current.try_get<transform_component>();
        if(!current_transform)
        {
            break;
        }
        current = current_transform->get_parent();
    }
    return false;
}

/**
 * @brief Checks if selection should be skipped because a parent/ancestor is already selected in additive mode.
 * @param em The editing manager to check current selections from.
 * @param pick_mode The current pick mode (normal, ctrl, or shift).
 * @param picked_entity The entity that was picked.
 * @return True if selection should be skipped, false otherwise.
 */
auto should_skip_selection_for_additive_pick(const editing_manager& em,
                                             editing_manager::select_mode pick_mode,
                                             const math::vec2& pick_area,
                                             entt::handle picked_entity) -> bool
{
    bool is_area_picking = pick_area.x > 0.0f && pick_area.y > 0.0f;


    if(!is_area_picking)
    {
        return false;
    }
    if(!picked_entity)
    {
        return false;
    }
    if(pick_mode != editing_manager::select_mode::shift && pick_mode != editing_manager::select_mode::ctrl)
    {
        return false;
    }
    auto selections = em.get_selections();
    for(const auto& selected_obj : selections)
    {
        if(selected_obj.type() == entt::resolve<entt::handle>())
        {
            auto selected_entity = selected_obj.cast<const entt::handle&>();
            if(is_ancestor_of(selected_entity, picked_entity))
            {
                return true;
            }
        }
    }
    return false;
}

/**
 * @brief Removes entities that are descendants of another entity in the same candidate set.
 * Used by area selection so a box around a parent does not also select its children.
 */
auto filter_area_selection_roots(std::vector<entt::handle>& candidates) -> void
{
    candidates.erase(
        std::remove_if(candidates.begin(),
                       candidates.end(),
                       [&](const entt::handle& entity)
                       {
                           for(const auto& other : candidates)
                           {
                               if(other != entity && is_ancestor_of(other, entity))
                               {
                                   return true;
                               }
                           }
                           return false;
                       }),
        candidates.end());
}

auto resolve_area_selection_candidates(entt::registry& registry, std::vector<entt::handle> candidates)
    -> std::vector<entt::handle>
{
    std::vector<entt::handle> resolved;
    resolved.reserve(candidates.size());

    std::unordered_set<entt::entity> seen;
    for(const auto& candidate : candidates)
    {
        if(!candidate)
        {
            continue;
        }

        auto logical = get_logical_top_level_entity(registry, candidate);
        if(!logical)
        {
            continue;
        }

        const auto entity_id = logical.entity();
        if(seen.insert(entity_id).second)
        {
            resolved.push_back(logical);
        }
    }

    filter_area_selection_roots(resolved);
    return resolved;
}

} // namespace

constexpr int picking_manager::tex_id_dim;
void picking_manager::on_frame_render(rtti::context& ctx, const frame_times& times)
{
    on_frame_pick(ctx, times.scaled);
}

void picking_manager::on_frame_pick(rtti::context& ctx, delta_t dt)
{
    APP_SCOPE_PERF("On Frame Pick");
    auto& em = ctx.get_cached<editing_manager>();

    // Get the appropriate scene based on edit mode
    scene* target_scene = em.get_active_scene(ctx);

    if(!target_scene)
    {
        return;
    }

    if(pick_area_.x > 0.0f && pick_area_.y > 0.0f && pick_camera_)
    {
        const auto& pick_camera = *pick_camera_;

        std::vector<entt::handle> in_area_candidates;
        in_area_candidates.reserve(64);

        target_scene->registry->view<transform_component, active_component>().each(
            [&](auto e, auto&& transform_comp, auto&&)
            {
                const auto& world_transform = transform_comp.get_transform_global();
                const auto& world_position = world_transform.get_position();

                if(!pick_camera.get_frustum().test_point(world_position))
                {
                    return;
                }

                if(!is_position_in_selection_area(world_position, pick_camera, pick_position_, pick_area_))
                {
                    return;
                }

                in_area_candidates.push_back(target_scene->create_handle(e));
            });

        const auto area_selection =
            resolve_area_selection_candidates(*target_scene->registry, std::move(in_area_candidates));

        target_scene->registry->view<transform_component, active_component>().each(
            [&](auto e, auto&&, auto&&)
            {
                auto handle = target_scene->create_handle(e);
                const bool in_area_selection =
                    std::find(area_selection.begin(), area_selection.end(), handle) != area_selection.end();

                if(in_area_selection)
                {
                    process_pick_result(ctx, target_scene, ENTT_ID_TYPE(e));
                    return;
                }

                if(std::find(picked_entities_.begin(), picked_entities_.end(), handle) == picked_entities_.end())
                {
                    em.unselect(handle);
                }
            });

        pick_camera_.reset();
        original_camera_.reset();
        pick_position_ = {};
        return;
    }

    const auto render_frame = gfx::get_render_frame();

    picked_entities_.clear();
    if(pick_camera_ && original_camera_)
    {
        const auto& pick_camera = *pick_camera_;
        const auto& original_camera = *original_camera_;
        // The pick draws the levels of detail the view shows: those of the camera it is culled for.
        const auto& lod_camera = *ctx.get_cached<hub>().get_panels().get_scene_panel().get_culling_camera();

        const auto& pick_view = pick_camera.get_view();
        const auto& pick_proj = pick_camera.get_projection();

        moved_vertex_programs_.release_unused();
        gfx::render_pass pass("Picking/Buffer Pass");
        // ID buffer clears to black, which represents clicking on nothing (background)
        pass.clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x000000ff, gfx::camera_far_depth, 0);
        pass.set_view_proj(pick_view, pick_proj);
        pass.bind(surface_.get());

        bool anything_picked = false;

        // Regular picking (render-to-texture) supports:
        // Type 2: Model components - rendered with actual geometry
        // Type 1 & 3: Other components - handled via gizmo icons (see gizmo section below)
        target_scene->registry->view<transform_component, model_component, active_component>().each(
            [&](auto e, auto&& transform_comp, auto&& model_comp, auto&& active)
            {
                auto& model = model_comp.get_drawn_model();
                if(!model.is_valid())
                {
                    return;
                }

                const auto& world_transform = transform_comp.get_transform_global();

                auto& current_lod_data = model_comp.get_lod_data_for_camera(lod_camera, gfx::get_render_frame());

                // Test against the pose-aware world AABB (tracks node/bone animation),
                // never the bind-pose mesh bounds.
                if(!pick_camera.get_frustum().test_aabb(model_comp.get_world_bounds()))
                {
                    return;
                }

                const math::vec4 color_id = get_pick_id_color(e);

                anything_picked = true;
                const auto& submesh_transforms = model_comp.get_submesh_transforms();
                const auto& skinning_transforms = model_comp.get_skinning_transforms();

                model::submit_callbacks callbacks;
                callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
                {
                    auto& prog = submit_params.skinned ? program_skinned_ : program_;

                    prog->begin();
                };
                callbacks.setup_params_per_instance = [&](const model::submit_callbacks::params& submit_params)
                {
                    auto& prog = submit_params.skinned ? program_skinned_ : program_;

                    prog->set_uniform("u_id", math::value_ptr(color_id));
                };
                callbacks.setup_params_per_submesh =
                    [&](const model::submit_callbacks::params& submit_params, const material& mat)
                {
                    auto& prog = submit_params.skinned ? program_skinned_ : program_;
                    auto* moved = moved_vertex_programs_.begin_moved_vertices(mat,
                                                                              graph_material_programs::get_position_only_variant(submit_params.skinned),
                                                                              id_fragment_shader_,
                                                                              original_camera.get_position());

                    bgfx::setState(mat.get_render_states(submit_params.mirrored));
                    bgfx::submit(pass.id,
                                 moved != nullptr ? moved->native_handle() : prog->native_handle(),
                                 0,
                                 submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL);
                };
                callbacks.setup_end = [&](const model::submit_callbacks::params& submit_params)
                {
                    auto& prog = submit_params.skinned ? program_skinned_ : program_;

                    prog->end();
                };

                model.submit(world_transform,
                             submesh_transforms,
                             skinning_transforms,
                             current_lod_data.current_lod_index,
                             callbacks,
                             nullptr,
                             nullptr,
                             model_comp.get_submit_extras());
            });

        bgfx::discard();

        // Lines and trails are picked by what they draw.
        target_scene->registry->view<transform_component, line_component, active_component>().each(
            [&](auto e, auto&&, auto&&, auto&&)
            {
                anything_picked |= pick_dynamic_renderers(target_scene->create_handle(e), original_camera, pick_camera, pass.id);
            });
        target_scene->registry->view<transform_component, trail_component, active_component>(entt::exclude<line_component>).each(
            [&](auto e, auto&&, auto&&, auto&&)
            {
                anything_picked |= pick_dynamic_renderers(target_scene->create_handle(e), original_camera, pick_camera, pass.id);
            });
        // Terrains are picked by what they draw.
        anything_picked |= pick_terrains(*target_scene->registry, lod_camera, pick_camera, pass.id);

        bgfx::discard();

        if(program_gizmos_)
        {
            gfx::dd_raii dd(pass.id);

            target_scene->registry->view<transform_component, text_component, active_component>().each(
                [&](auto e, auto&& transform_comp, auto&& text_comp, auto&& active)
                {
                    if(!text_comp.can_be_rendered())
                    {
                        return;
                    }
                    const auto& world_transform = transform_comp.get_transform_global();
                    auto bbox = text_comp.get_bounds();

                    if(!pick_camera.test_obb(bbox, world_transform))
                    {
                        return;
                    }

                    auto id = ENTT_ID_TYPE(e);
                    math::color color(id);

                    dd.encoder.setColor(color);
                    dd.encoder.setState(true, true, false, true, false);

                    dd.encoder.pushTransform((const float*)world_transform);
                    bx::Aabb aabb;
                    aabb.min = to_bx(bbox.min);
                    aabb.max = to_bx(bbox.max);
                    dd.encoder.draw(aabb);
                    dd.encoder.popTransform();
                });

            target_scene->registry->view<transform_component, ui_document_component, active_component>().each(
                [&](auto e, auto&& transform_comp, auto&& ui_document_comp, auto&& active)
                {
                    const auto& world_transform = transform_comp.get_transform_global();

                    if(ui_document_comp.render_mode == ui_render_mode::screen_space_overlay)
                    {
                        return;
                    }
                    
                    const auto bbox = ui_document_comp.get_bounds();

                    if(!pick_camera.test_obb(bbox, world_transform))
                    {
                        return;
                    }

                    auto id = ENTT_ID_TYPE(e);
                    math::color color(id);

                    dd.encoder.setColor(color);
                    dd.encoder.setState(true, true, false, true, false);

                    dd.encoder.pushTransform((const float*)world_transform);
                    bx::Aabb aabb;
                    aabb.min = to_bx(bbox.min);
                    aabb.max = to_bx(bbox.max);
                    dd.encoder.draw(aabb);
                    dd.encoder.popTransform();
                });

            if(em.show_gizmos)
            {
                program_gizmos_->begin();
                dd.encoder.pushProgram(program_gizmos_->native_handle());

                auto& scn = *target_scene;
                hpp::for_each_tuple_type<billboard_components>(
                    [&](auto index)
                    {
                        using type_t = std::tuple_element_t<decltype(index)::value, billboard_components>;

                        if(!em.billboard_data.is_shown<type_t>())
                        {
                            return;
                        }

                        scn.registry->view<type_t>().each(
                            [&](auto e, auto&& comp)
                            {
                                if(!shows_billboard(comp))
                                {
                                    return;
                                }

                                auto entity = scn.create_handle(e);

                                auto& tm = ctx.get_cached<thumbnail_manager>();

                                anything_picked = true;

                                auto id = ENTT_ID_TYPE(e);
                                math::color color(id);

                                dd.encoder.setColor(color);
                                dd.encoder.setState(true, true, false, true);
                                auto& transform_comp = entity.template get<transform_component>();
                                const auto& world_transform = transform_comp.get_transform_global();

                                auto icon = tm.get_gizmo_icon(entity);
                                if(icon)
                                {
                                    if(!pick_camera.test_billboard(em.billboard_data.size, world_transform))
                                        return; // completely outside -> skip draw

                                    gfx::draw_billboard(dd.encoder,
                                                        icon->native_handle(),
                                                        to_bx(world_transform.get_position()),
                                                        to_bx(pick_camera.get_position()),
                                                        to_bx(pick_camera.z_unit_axis()),
                                                        em.billboard_data.size);
                                }
                            });
                    });

                dd.encoder.popProgram();
                program_gizmos_->end();
            }
        }

        pick_camera_.reset();
        original_camera_.reset();
        start_readback_ = anything_picked;

        if(!anything_picked && !pick_callback_)
        {
            em.unselect();
        }
    }

    // If the user previously clicked, and we're done reading data from GPU, look at ID buffer on CPU
    // Whatever mesh has the most pixels in the ID buffer is the one the user clicked on.
    if((reading_ == 0u) && start_readback_)
    {
        gfx::render_pass pass("Picking/Buffer Blit Pass");
        pass.touch();
        // Blit and read
        bgfx::blit(pass.id,
                   bgfx::TextureRegion{.handle = blit_tex_->native_handle()},
                   bgfx::TextureRegion{.handle = surface_->get_texture()->native_handle()});
        reading_ = bgfx::read(bgfx::TextureRegion{.handle = blit_tex_->native_handle()}, blit_data_.data());
        start_readback_ = false;
    }

    if(reading_ && reading_ <= render_frame)
    {
        reading_ = 0;
        std::map<std::uint32_t, std::uint32_t> ids; // This contains all the IDs found in the buffer
        std::uint32_t max_amount = 0;
        for(std::uint8_t* x = &blit_data_.front(); x < &blit_data_.back();)
        {
            std::uint8_t rr = *x++;
            std::uint8_t gg = *x++;
            std::uint8_t bb = *x++;
            std::uint8_t aa = *x++;

            // Skip background
            // if(0 == (rr | gg | bb | aa))
            // {
            //     continue;
            // }

            auto hash_key = static_cast<std::uint32_t>(rr + (gg << 8) + (bb << 16) + (aa << 24));
            std::uint32_t amount = 1;
            auto map_iter = ids.find(hash_key);
            if(map_iter != ids.end())
            {
                amount = map_iter->second + 1;
            }

            // Amount of times this ID (color) has been clicked on in buffer
            ids[hash_key] = amount;
            max_amount = max_amount > amount ? max_amount : amount;
        }

        ENTT_ID_TYPE id_key = 0;
        if(max_amount != 0u)
        {
            for(auto& pair : ids)
            {
                if(pair.second == max_amount)
                {
                    id_key = pair.first;
                    process_pick_result(ctx, target_scene, id_key);
                    break;
                }
            }
        }
        else
        {
            // If nothing was picked, still call the process_pick_result with id_key = 0
            // This will create an invalid handle that will be passed to the callback
            if(pick_callback_)
            {
                process_pick_result(ctx, target_scene, id_key);
            }
            else
            {
                em.unselect();
            }
        }

        // Clear the callback after processing
        pick_callback_ = {};
    }
}

auto picking_manager::pick_terrains(entt::registry& registry, const camera& lod_camera, const camera& pick_camera, bgfx::ViewId view)
    -> bool
{
    if(registry.storage<terrain_component>().empty())
    {
        terrain_picking_.set_wanted(false);
        return false;
    }
    terrain_picking_.set_wanted(true);
    bool is_picked = false;
    terrain_draw draw;
    registry.view<terrain_component, active_component>().each(
        [&](auto e, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.get_data() || !pick_camera.test_aabb(terrain.get_world_bounds()))
            {
                return;
            }
            draw.data = terrain.get_data();
            draw.origin = terrain.get_origin();
            draw.settings = terrain.get_draw_settings();
            // The patches the view draws, in the pick camera's narrow frustum.
            terrain_picking_.select(draw,
                                    lod_camera.get_position(),
                                    &pick_camera.get_frustum(),
                                    terrain_renderer::get_project_error_allowance(lod_camera));
            const math::vec4 color_id = get_pick_id_color(e);
            const uint64_t state =
                BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | gfx::depth_test_nearer | BGFX_STATE_CULL_CCW;
            const uint32_t draws = terrain_picking_.submit_position_only(view,
                                                                        draw,
                                                                        id_fragment_shader_,
                                                                        gfx::shader::DEFAULT_VARIANT,
                                                                        state,
                                                                        [&]()
                                                                        {
                                                                            program_->set_uniform("u_id", math::value_ptr(color_id));
                                                                        });
            is_picked = is_picked || draws > 0;
        });
    return is_picked;
}

auto picking_manager::pick_dynamic_renderers(entt::handle entity, const camera& original_camera, const camera& pick_camera, bgfx::ViewId view)
    -> bool
{
    const math::bbox box = get_dynamic_renderer_bounds(entity);
    if(!box.is_populated())
    {
        return false;
    }
    const math::vec3 pick_origin = original_camera.get_position();
    const strip_width_floor pick_floor = get_pick_width_floor(original_camera);
    const math::vec3 margin(get_pick_margin(pick_floor, box, pick_origin));
    if(!pick_camera.test_aabb(math::bbox(box.min - margin, box.max + margin)))
    {
        return false;
    }
    const math::vec4 color_id = get_pick_id_color(entity.entity());
    const math::mat4 world = get_dynamic_geometry_world(pick_origin);
    bool is_picked = false;
    draw_dynamic_renderers(entity,
                           original_camera,
                           pick_origin,
                           pick_floor,
                           pick_geometry_,
                           [&](const dynamic_geometry& geometry, const std::shared_ptr<material>& drawn)
                           {
                               program_->begin();
                               program_->set_uniform("u_id", math::value_ptr(color_id));
                               gfx::set_world_transform(math::value_ptr(world));
                               if(bind_dynamic_geometry(geometry))
                               {
                                   // A material that moves its vertices is picked where it draws them.
                                   auto* moved = drawn ? moved_vertex_programs_.begin_moved_vertices(
                                                             *drawn,
                                                             graph_material_programs::get_position_only_variant(false),
                                                             id_fragment_shader_,
                                                             pick_origin)
                                                       : nullptr;
                                   // Both sides: a strip is a sheet.
                                   bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | gfx::depth_test_nearer);
                                   bgfx::submit(view, moved != nullptr ? moved->native_handle() : program_->native_handle(), 0, BGFX_DISCARD_ALL);
                                   is_picked = true;
                               }
                               program_->end();
                           });
    return is_picked;
}

void picking_manager::process_pick_result(rtti::context& ctx, scene* target_scene, ENTT_ID_TYPE id_key)
{
    // Create entity handle (may be invalid if id_key is 0)
    auto entity = entt::entity(id_key);
    entt::handle picked_entity;
    auto& em = ctx.get_cached<editing_manager>();

    // Only try to create a handle if the entity ID is valid
    if(id_key != 0)
    {
        picked_entity = target_scene->create_handle(entity);
        const bool is_area_picking = pick_area_.x > 0.0f && pick_area_.y > 0.0f;
        // A plain click selection on a decal's surface selects the decal; drag-and-drop picks (a callback) and area
        // picks keep what they hit.
        if(picked_entity && !pick_callback_ && !is_area_picking)
        {
            picked_entity = pick_decal_over(ctx, *target_scene, picked_entity);
        }
        if(picked_entity)
        {
            auto logical_pick = get_logical_top_level_entity(*target_scene->registry, picked_entity);

            if(is_area_picking || !em.is_selected(logical_pick))
            {
                picked_entity = logical_pick;
            }
        }
    }

    if(pick_callback_)
    {
        // Call the custom callback with either a valid entity or an invalid handle
        // Do this because the callback can reassign the pick_callback_ variable
        auto callback = pick_callback_;
        callback(picked_entity, pick_position_);
    }
    else
    {
        // Use the traditional selection mechanism
        if(picked_entity)
        {
            if(!should_skip_selection_for_additive_pick(em, pick_mode_, pick_area_, picked_entity))
            {
                em.select(picked_entity, pick_mode_);
            }
        }
        else
        {
            em.unselect();
        }
    }
}

auto picking_manager::pick_decal_over(rtti::context& ctx, scene& scn, entt::handle picked) const -> entt::handle
{
    // Nothing changes for a click on anything but a model, or in a scene without decals.
    if(!pick_ray_ || !picked.all_of<model_component>() || scn.registry->view<decal_component>().size_hint() == 0)
    {
        return picked;
    }
    const auto hits = raycast_scene_models(scn, *pick_ray_);
    if(hits.empty() || hits.front().entity != picked)
    {
        return picked;
    }
    const auto& hit = hits.front();
    const entt::handle decal = find_decal_at(scn, picked, hit.point, hit.normal, pick_ray_->origin);
    if(!decal || ctx.get_cached<editing_manager>().is_selected(decal))
    {
        return picked;
    }
    return decal;
}

picking_manager::picking_manager()
{
}

picking_manager::~picking_manager()
{
}

auto picking_manager::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_render.connect(sentinel_, 850, this, &picking_manager::on_frame_render);

    auto& am = ctx.get_cached<asset_manager>();

    // Set up ID buffer, which has a color target and depth buffer
    auto picking_rt =
        std::make_shared<gfx::texture>(tex_id_dim,
                                       tex_id_dim,
                                       false,
                                       1,
                                       bgfx::TextureFormat::RGBA8,
                                       0 | BGFX_TEXTURE_RT | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT |
                                           BGFX_SAMPLER_MIP_POINT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);

    auto picking_rt_depth =
        std::make_shared<gfx::texture>(tex_id_dim,
                                       tex_id_dim,
                                       false,
                                       1,
                                       bgfx::TextureFormat::D24S8,
                                       0 | BGFX_TEXTURE_RT | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT |
                                           BGFX_SAMPLER_MIP_POINT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);

    std::vector<std::shared_ptr<gfx::texture>> textures{picking_rt, picking_rt_depth};
    surface_ = std::make_shared<gfx::frame_buffer>(textures);

    // CPU texture for blitting to and reading ID buffer so we can see what was clicked on.
    // Impossible to read directly from a render target, you *must* blit to a CPU texture
    // first. Algorithm Overview: Render on GPU -> Blit to CPU texture -> Read from CPU
    // texture.
    blit_tex_ = std::make_shared<gfx::texture>(
        tex_id_dim,
        tex_id_dim,
        false,
        1,
        bgfx::TextureFormat::RGBA8,
        0 | BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT |
            BGFX_SAMPLER_MIP_POINT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);

    auto vs = am.get_asset<gfx::shader>("editor:/data/shaders/vs_picking_id.eshader");
    auto fs = am.get_asset<gfx::shader>("editor:/data/shaders/fs_picking_id.eshader");

    program_ = std::make_unique<gpu_program>(vs, fs);
    program_skinned_ = std::make_unique<gpu_program>(vs, "skinned", fs);
    moved_vertex_programs_.init(am.get_asset<gfx::shader>("engine:/data/shaders/deferred_geom/vs_deferred_geom.eshader"));
    id_fragment_shader_ = fs;

    auto vs_gizmos = am.get_asset<gfx::shader>("editor:/data/shaders/vs_picking_debugdraw_fill_texture.eshader");
    auto fs_gizmos = am.get_asset<gfx::shader>("editor:/data/shaders/fs_picking_debugdraw_fill_texture.eshader");
    program_gizmos_ = std::make_unique<gpu_program>(vs_gizmos, fs_gizmos);

    return true;
}

auto picking_manager::deinit(rtti::context& ctx) -> bool
{
    return true;
}

void picking_manager::setup_pick_camera(const camera& cam, math::vec2 pos, math::vec2 area)
{
    pick_ray_.reset();
    camera pick_camera;
    if(area.x > 0.0f && area.y > 0.0f)
    {
        // Area picking: copy the passed camera and adjust for the selection area
        pick_camera = cam; // Copy the passed camera
    }
    else
    {
        // Single point picking (existing logic)
        const auto near_clip = cam.get_near_clip();
        const auto far_clip = cam.get_far_clip();
        const auto& frustum = cam.get_frustum();

        math::vec3 pick_eye;
        math::vec3 pick_at;
        math::vec3 pick_up = cam.y_unit_axis();

        if(!cam.viewport_to_world(pos, frustum.planes[math::volume_plane::near_plane], pick_eye, true))
            return;

        if(!cam.viewport_to_world(pos, frustum.planes[math::volume_plane::far_plane], pick_at, true))
            return;

        pick_ray_ = scene_ray{.origin = pick_eye, .direction = math::normalize(pick_at - pick_eye)};

        pick_camera.set_aspect_ratio(1.0f);
        pick_camera.set_fov(1.0f);
        pick_camera.set_near_clip(near_clip);
        pick_camera.set_far_clip(far_clip);
        pick_camera.look_at(pick_eye, pick_at, pick_up);
    }
    original_camera_ = cam;
    pick_camera_ = pick_camera;
    pick_position_ = pos;
    pick_area_ = area;
    reading_ = 0;
    start_readback_ = true;
}

void picking_manager::cancel_pick()
{
    pick_ray_.reset();
    pick_camera_.reset();
    original_camera_.reset();
    pick_position_ = {};
    pick_area_ = {};
    reading_ = 0;
    start_readback_ = false;
    picked_entities_.clear();
}

void picking_manager::request_pick(const camera& cam,
                                   editing_manager::select_mode mode,
                                   math::vec2 pos,
                                   math::vec2 area)
{
    bool was_area_picking = pick_area_.x > 0.0f && pick_area_.y > 0.0f;
    bool is_area_picking = area.x > 0.0f && area.y > 0.0f;

    setup_pick_camera(cam, pos, area);
    pick_mode_ = mode;

    if(is_area_picking)
    {
        if(!was_area_picking)
        {
            if(mode == editing_manager::select_mode::normal)
            {
                picked_entities_.clear();
            }
            else
            {
                auto& ctx = engine::context();
                auto& em = ctx.get_cached<editing_manager>();
                picked_entities_ = em.try_get_selections_as_copy<entt::handle>();
            }
        }
     
        
        pick_mode_ = editing_manager::select_mode::shift;
    }

    pick_callback_ = {}; // Clear any existing callback
}

void picking_manager::query_pick(math::vec2 pos, const camera& cam, pick_callback callback, bool force)
{
    // If already picking, ignore this request
    if(!force && is_picking())
    {
        return;
    }

    // Set up the pick operation
    setup_pick_camera(cam, pos);
    pick_callback_ = callback;
}

auto picking_manager::is_picking() const -> bool
{
    return pick_camera_.has_value() || reading_ != 0;
}

auto picking_manager::get_pick_texture() const -> const std::shared_ptr<gfx::texture>&
{
    return blit_tex_;
}

} // namespace unravel
