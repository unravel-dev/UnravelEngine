#pragma once
#include "inspector.h"

#include <engine/video/ecs/components/video_player_component.h>

namespace unravel
{

/**
 * @brief A Video Player's rows, with what their values do at the row: a Target that is no Render Texture, and a Clip
 * this device does not decode.
 */
struct inspector_video_player_component : public crtp_meta_type<inspector_video_player_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_video_player_component, video_player_component)

} // namespace unravel
