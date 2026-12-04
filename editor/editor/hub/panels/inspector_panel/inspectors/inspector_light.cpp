#include "inspector_light.h"
#include "inspectors.h"

#include <editor/editing/editing_manager.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/wind.h>

namespace unravel
{
auto inspector_skylight_component::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    row_notes notes(var.base().data());
    // The scene being edited: the prefab's in prefab mode.
    auto* scene = ctx.get_cached<editing_manager>().get_active_scene(ctx);
    if(scene != nullptr && find_scene_wind(*scene->registry).has_wind)
    {
        notes.add("cloud_wind_direction",
                  {false, "The scene's Wind sets the way the clouds drift. This direction is for scenes without one."});
    }
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_light_component::inspect(rtti::context& ctx,
                                        entt::meta_any& var,
                                        const meta_any_proxy& var_proxy,
                                        const var_info& info,
                                        const entt::meta_custom& custom) -> inspect_result
{
    auto result = inspect_var_properties(ctx, var, var_proxy, info, custom);
    auto& data = var.cast<light_component&>();
    const auto& light_val = data.get_light();
    

    if(light_val.casts_shadows)
    {
        ImGui::AlignTextToFramePadding();
        if(ImGui::TreeNode("Maps"))
        {
            ImGui::TreePush("Maps");

            auto& generator = data.get_shadowmap_generator();

            auto depth_type = generator.get_depth_type();

            ImGui::BeginGroup();
            auto program = generator.get_depth_render_program(depth_type);
            program->begin();
            // A light in the shadow atlas shows its tile, not the whole atlas.
            const auto uv_rect = generator.get_map_uv_rect();
            ImGui::Image(ImGui::ToTex(generator.get_rt_texture(0), 0, program->native_handle()).id,
                         ImVec2(256, 250),
                         ImVec2(uv_rect.x, uv_rect.y),
                         ImVec2(uv_rect.x + uv_rect.z, uv_rect.y + uv_rect.w));

            if(light_val.type == light_type::directional)
            {
                for(uint8_t ii = 1; ii < light_val.directional_shadow_params.num_splits; ++ii)
                {
                    ImGui::Image(ImGui::ToTex(generator.get_rt_texture(ii),
                                                0,
                                                program->native_handle())
                                        .id,
                                    ImVec2(256, 256));
                }
            }
            program->end();
            ImGui::EndGroup();

            ImGui::TreePop();
            ImGui::TreePop();
        }

    }


    return result;
}
} // namespace unravel
