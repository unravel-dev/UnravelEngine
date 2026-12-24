#pragma once
#include "inspector.h"

#include <engine/frame_times.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/joint_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/ecs/components/ragdoll_component.h>
#include <engine/physics/ragdoll_builder.h>

#include <cstdint>
#include <memory>

namespace unravel
{

/**
 * @brief Ragdoll: reflected properties, what it holds and does, and Auto Setup from the humanoid skeleton
 *        (editor_actions::auto_setup_ragdoll).
 */
struct inspector_ragdoll_component : public crtp_meta_type<inspector_ragdoll_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;

private:
    /// The total mass field, the Auto Setup button and what the last Auto Setup made.
    auto draw_auto_setup(rtti::context& ctx, ragdoll_component& data) -> inspect_result;

    /// What the last Auto Setup made, and on which ragdoll: shown under its button for that one only.
    std::string auto_setup_report_;
    entt::handle auto_setup_owner_;
    float total_mass_{ragdoll_build_options{}.total_mass};
};

/**
 * @brief Physics: reflected properties with notes at their rows: no shape to collide with, with a button that fits one to
 *        the model, and a dynamic body that nothing pulls down.
 */
struct inspector_physics_component : public crtp_meta_type<inspector_physics_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

/**
 * @brief Joint: reflected properties and, while playing, what the simulation reports about it.
 */
struct inspector_joint_component : public crtp_meta_type<inspector_joint_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

/**
 * @brief Destructible: reflected properties with notes at their rows (no asset, an asset without pieces or cut from
 *        another model than the entity draws, no model, Static Contact anchors), the Explode preview in edit mode,
 *        and what broke while playing.
 */
struct inspector_destructible_component : public crtp_meta_type<inspector_destructible_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;

private:
    /// The Make From Model button, drawn when @p is_offered: the component has no asset that cuts the entity's model
    /// as it is drawn, and one can be made.
    auto draw_make_from_model(rtti::context& ctx, destructible_component& data, bool is_offered) -> inspect_result;
    /// The Explode row: while its value is above 0 the entity draws its pieces pushed apart. UI state only: it is
    /// neither saved nor undone. The slider is disabled unless @p can_explode: the asset is loaded with pieces and a
    /// model draws them.
    void draw_explode_row(rtti::context& ctx, destructible_component& data, bool can_explode);
    /// Draws the previewed entity whole again, in edit mode, and forgets the preview.
    void clear_explode_preview(rtti::context& ctx);
    /// Connects on_frame_ui_render to the editor's UI frame, once.
    void connect_frame_hook(rtti::context& ctx);
    /// Each UI frame: a preview whose row was not drawn since the last frame (another selection, the component folded,
    /// the panel hidden) or that play started over is cleared.
    void on_frame_ui_render(rtti::context& ctx, const frame_times& times);

    /// The entity the Explode row was drawn for, how far apart it shows the pieces, and the asset it shows them of
    /// (asset_handle::version): another asset, or the same one reloaded, draws the pieces anew.
    entt::handle explode_entity_;
    float explode_spread_{0.0f};
    std::uintptr_t explode_asset_version_{0};
    /// Whether the entity was asked to show its pieces and not yet to draw whole again.
    bool is_exploded_{false};
    /// Whether the Explode row was drawn since the last UI frame.
    bool is_explode_row_drawn_{false};
    bool is_frame_hook_connected_{false};
    /// Why the last Make From Model set nothing, and the entity it was for.
    std::string make_error_;
    entt::handle make_owner_;
    /// Ends the frame hook with this inspector.
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

REFLECT_INSPECTOR_INLINE(inspector_ragdoll_component, ragdoll_component)
REFLECT_INSPECTOR_INLINE(inspector_physics_component, physics_component)
REFLECT_INSPECTOR_INLINE(inspector_joint_component, joint_component)
REFLECT_INSPECTOR_INLINE(inspector_destructible_component, destructible_component)

} // namespace unravel
