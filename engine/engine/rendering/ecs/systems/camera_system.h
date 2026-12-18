#pragma once
#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/ecs/scene.h>
#include <engine/frame_times.h>
#include <hpp/span.hpp>
#include <math/math.h>

#include <cstdint>
#include <vector>

namespace unravel
{

struct camera_updated_tag
{

};

/// Which of a scene's cameras collect_ordered_cameras takes.
enum class camera_kind : std::uint8_t
{
    /// Cameras without a Target: they render to the screen.
    screen,
    /// Cameras with a Target.
    target,
};

/**
 * @brief The active cameras of @p scn of @p kind, in the order they render: by Order, then by the Hierarchy's order
 * (the roots' order, then the children's order under each parent).
 */
auto collect_ordered_cameras(scene& scn, camera_kind kind) -> std::vector<entt::handle>;

/// A camera that renders to the screen, and the pixels of the screen it draws.
struct placed_camera
{
    entt::handle entity;
    /// Pixels of the screen, from its top left (camera_component::get_screen_rect).
    urect32_t rect;
    /// The camera shows the cameras under it where its scene is empty (a Transparent background): its image blends
    /// over them.
    bool see_through = false;

    /// @p screen_point (pixels of the screen) in the camera's own pixels, the space of its screen points
    /// (camera::viewport_to_ray, camera::project_to_quad).
    auto to_camera_point(const math::vec2& screen_point) const -> math::vec2;
};

/// A camera without a Target that does not render, and the camera drawn after it that covers all of its rect.
struct hidden_camera
{
    entt::handle entity;
    entt::handle hidden_by;
};

/**
 * @brief What the screen shows: the cameras that render to it, in the order they draw.
 *
 * A camera hides every camera drawn before it whose rect lies inside its own: those would not show, so they do not
 * render. The highest camera whose rect covers the whole screen is the base: it fills the screen (a player renders it
 * straight into the screen) and hides every camera under it. Each camera over the base renders into its own image at
 * its rect's size, copied into its rect. Without a base the screen is cleared first. A camera with a Transparent
 * background shows what is under it where its scene is empty: it hides no camera, is never the base, and its image
 * blends over its rect.
 */
struct screen_layout
{
    /// The camera that fills the screen under the others; null when no camera covers the whole screen.
    placed_camera base;
    /// The cameras drawn over the base (or over the cleared screen), by Order and the Hierarchy's order; none lies
    /// inside the rect of one drawn after it.
    std::vector<placed_camera> overlays;
    /// The cameras with pixels to draw that cameras drawn after them hide, each with the first that does.
    std::vector<hidden_camera> hidden;

    /// Whether no camera draws to the screen.
    auto empty() const -> bool;
    /// Calls @p visit with each camera that draws, in the order they draw: the base first.
    template<typename Visit>
    void for_each(Visit&& visit) const
    {
        if(base.entity)
        {
            visit(base);
        }
        for(const auto& overlay : overlays)
        {
            visit(overlay);
        }
    }
    /// The camera drawn last at @p point (pixels of the screen), whose image the screen shows there; an empty entity
    /// where no camera draws. A camera with a Transparent background counts only where no camera is under it: the
    /// pointer reaches what its empty pixels show.
    auto find_at(const math::vec2& point) const -> placed_camera;
    /// The cameras whose images the screen shows at @p point, the one drawn last first: each camera with a Transparent
    /// background drawn over the first camera that has none, and that camera. Empty where no camera draws.
    auto find_all_at(const math::vec2& point) const -> std::vector<placed_camera>;
    /**
     * @brief Where the screen shows @p world: through the camera drawn last that sees it at a pixel the screen shows
     * of it (the inverse of find_all_at and placed_camera::to_camera_point).
     * @return False when no camera the screen shows sees it there.
     */
    auto world_to_screen(const math::vec3& world, math::vec2& screen_point) const -> bool;
    /// Whether @p placed, one of the overlays, draws over part of a camera drawn before it. False for the base and for
    /// a camera the layout does not hold.
    auto is_over_another(const placed_camera& placed) const -> bool;
    /// The camera that keeps @p camera from drawing: the first drawn after it whose rect covers all of its own. Empty
    /// when it draws, or has no pixels to draw.
    auto find_hider(entt::handle camera) const -> entt::handle;
};

/**
 * @brief The layout of the screen of @p screen_size pixels: of the active cameras without a Target, those that draw
 * (screen_layout). A camera whose rect has no pixels draws nothing.
 */
auto make_screen_layout(scene& scn, const usize32_t& screen_size) -> screen_layout;

/**
 * @brief The scene's main camera (Camera.main in scripts): of the active cameras without a Target, the one of the
 * lowest Order, the first in the Hierarchy among equals. Null without one.
 */
auto find_main_camera(scene& scn) -> entt::handle;

class camera_system
{
public:
    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;
    void on_frame_update(scene& scn, const frame_times& times);
    void on_frame_before_render(scene& scn, const frame_times& times);

    void on_play_begin(hpp::span<const entt::handle> entities, delta_t dt);

private:
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};
} // namespace unravel
