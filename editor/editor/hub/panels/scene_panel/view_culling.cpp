#include "view_culling.h"
#include "../entity_panel.h"
#include "../panel_toolbar.h"

#include <editor/editing/editing_manager.h>
#include <editor/hub/hub.h>
#include <editor/hub/panels/game_panel/game_panel.h>
#include <editor/hub/panels/panel.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/pipeline/pipeline.h>

#include <imgui/imgui.h>
#include <imgui_widgets/tooltips.h>
#include <logging/logging.h>

#include <algorithm>
#include <cfloat>
#include <limits>

namespace unravel
{
namespace
{
constexpr const char* VIEW_CULLING_FROZEN_NAME = "Frozen View";
/// Frames the hidden Game view goes on rendering for a camera the Scene view is culled for: through the next frame's
/// update, which sizes the view and picks its device.
constexpr uint32_t VIEW_CULLING_GAME_VIEW_FRAMES = 2;

/// The camera of @p scn with @p id, or none.
auto find_scene_camera(scene& scn, const hpp::uuid& id) -> entt::handle
{
    entt::handle found;
    scn.registry->view<camera_component, id_component>().each(
        [&](auto e, auto&& /*camera_comp*/, auto&& id_comp)
        {
            if(id_comp.id == id)
            {
                found = scn.create_handle(e);
            }
        });
    return found;
}

/// Whether the Scene view of @p view_camera draws what a camera's depth hides. What else it is culled by needs no render of that
/// camera.
auto reads_culling_depth(entt::handle view_camera) -> bool
{
    const auto pipeline = view_camera.get<camera_component>().get_pipeline_data().get_pipeline();
    return pipeline != nullptr && pipeline->reads_culling_depth();
}

/// Whether the Game view of @p layout draws @p entity's camera.
auto draws_camera(const screen_layout& layout, entt::handle entity) -> bool
{
    bool is_drawn = false;
    layout.for_each(
        [&](const placed_camera& placed)
        {
            is_drawn |= placed.entity == entity;
        });
    return is_drawn;
}

auto draw_culling_choice(const char* label, const char* tooltip, bool is_picked) -> bool
{
    const bool is_pressed = ImGui::RadioButton(label, is_picked);
    ImGui::SetItemTooltipEx("%s", tooltip);
    return is_pressed;
}
} // namespace

void view_culling::set_source(source value)
{
    clear_frame();
    source_ = value;
    frozen_.reset();
    can_freeze_ = false;
}

auto view_culling::get_source() const -> source
{
    return source_;
}

void view_culling::set_scene_camera(const hpp::uuid& id)
{
    set_source(source::scene_camera);
    scene_camera_ = id;
}

auto view_culling::update(rtti::context& ctx, scene& scn, entt::handle view_camera) -> const rendering::culling_view*
{
    clear_frame();
    // A prefab is edited in a scene of its own, which the scene's cameras do not see.
    if(source_ == source::own || ctx.get_cached<editing_manager>().is_prefab_mode())
    {
        return nullptr;
    }
    return source_ == source::frozen ? cull_for_frozen_view(view_camera) : cull_for_scene_camera(ctx, scn, view_camera);
}

auto view_culling::cull_for_frozen_view(entt::handle view_camera) -> const rendering::culling_view*
{
    if(!frozen_ && !can_freeze_)
    {
        can_freeze_ = true;
        return nullptr;
    }
    if(!frozen_)
    {
        freeze(view_camera);
    }
    constexpr auto any_age = std::numeric_limits<uint64_t>::max();
    culling_.emplace(rendering::culling_view{frozen_->cam, frozen_->layers, frozen_->rview, any_age});
    return &*culling_;
}

auto view_culling::cull_for_scene_camera(rtti::context& ctx, scene& scn, entt::handle view_camera) -> const rendering::culling_view*
{
    auto& game_view = ctx.get_cached<hub>().get_panels().get_game_panel();
    // A camera sees in the shape of the screen it draws to, which a Game view that was never shown has not given it.
    game_view.size_cameras(ctx, scn);
    const auto layout = make_screen_layout(scn, ctx.get_cached<rendering_system>().get_game_view_size());
    if(source_ == source::scene_camera)
    {
        camera_entity_ = find_scene_camera(scn, scene_camera_);
    }
    else
    {
        camera_entity_ = layout.base.entity ? layout.base.entity : find_main_camera(scn);
    }
    if(!camera_entity_)
    {
        return nullptr;
    }
    if(reads_culling_depth(view_camera) && draws_camera(layout, camera_entity_))
    {
        game_view.hold_visible_force(VIEW_CULLING_GAME_VIEW_FRAMES);
    }
    const auto& camera_comp = camera_entity_.get<camera_component>();
    // A camera with a Target may render every few frames only.
    const int depth_age = std::max(2, camera_comp.get_render_every() + 1);
    culling_.emplace(rendering::culling_view{camera_comp.get_camera(),
                                             camera_comp.get_render_mask(),
                                             camera_comp.get_render_view(),
                                             static_cast<uint64_t>(depth_age)});
    return &*culling_;
}

void view_culling::clear_frame()
{
    culling_.reset();
    camera_entity_ = {};
}

auto view_culling::get_camera() const -> const camera*
{
    if(source_ == source::frozen)
    {
        return culling_ ? &frozen_->cam : nullptr;
    }
    // The entity may be gone since the view rendered.
    const auto* camera_comp = camera_entity_.valid() ? camera_entity_.try_get<camera_component>() : nullptr;
    return camera_comp != nullptr ? &camera_comp->get_camera() : nullptr;
}

auto view_culling::get_camera_name() const -> std::string
{
    if(get_camera() == nullptr)
    {
        return {};
    }
    return source_ == source::frozen ? std::string(VIEW_CULLING_FROZEN_NAME) : entity_panel::get_entity_name(camera_entity_);
}

void view_culling::freeze(entt::handle view_camera)
{
    auto& camera_comp = view_camera.get<camera_component>();
    frozen_.emplace();
    frozen_->cam = camera_comp.get_camera();
    frozen_->layers = camera_comp.get_render_mask();
    camera_comp.get_pipeline_data().get_pipeline()->hold_culling_depth(camera_comp.get_render_view(), frozen_->rview);
}

void view_culling::draw_source_choice(source value, const char* label, const char* tooltip)
{
    if(draw_culling_choice(label, tooltip, source_ == value))
    {
        set_source(value);
    }
}

void view_culling::draw_toolbar_dropdown(scene& scn, float max_height)
{
    const std::string name = get_camera_name();
    const std::string tooltip = name.empty() ? std::string("Cull With")
                                             : fmt::format("Cull With: {}\nThis view draws only what that camera draws.", name);
    const ImU32 text_color = name.empty() ? 0 : imgui_style::get_changed_value_color_u32();
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, max_height));
    if(!panel_toolbar::begin_dropdown("##view_culling", ICON_MDI_CAMERA_CONTROL, tooltip.c_str(), text_color))
    {
        return;
    }
    ImGui::SeparatorText("Cull With");
    draw_source_choice(source::own, "This View", "Draw what this view's own camera sees.");
    draw_source_choice(source::game_camera,
                       "Game Camera",
                       "Draw only what the Game view's camera draws, with its levels of detail, its layers and its shadows, "
                       "to look at its culling from anywhere. Its view is outlined in the scene.");
    draw_source_choice(source::frozen,
                       "Frozen View",
                       "Keep drawing what this view's camera sees now while you move it away. Pick it again to freeze the "
                       "view where the camera is then.");
    ImGui::SeparatorText("Scene Cameras");
    bool has_cameras = false;
    scn.registry->view<camera_component, id_component>().each(
        [&](auto e, auto&& /*camera_comp*/, auto&& id_comp)
        {
            has_cameras = true;
            ImGui::PushID(static_cast<int>(entt::to_integral(e)));
            const bool is_picked = source_ == source::scene_camera && scene_camera_ == id_comp.id;
            const auto label = entity_panel::get_entity_name(scn.create_handle(e));
            if(draw_culling_choice(label.c_str(), "Draw only what this camera draws.", is_picked))
            {
                set_scene_camera(id_comp.id);
            }
            ImGui::PopID();
        });
    if(!has_cameras)
    {
        ImGui::TextDisabled("The scene has no cameras.");
    }
    panel_toolbar::end_dropdown();
}

} // namespace unravel
