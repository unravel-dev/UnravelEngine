#pragma once

#include <engine/ecs/ecs.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/pipeline/culling_view.h>
#include <graphics/render_view.h>

#include <context/context.hpp>
#include <hpp/optional.hpp>
#include <uuid/generate_uuid.h>

#include <cstdint>
#include <string>

namespace unravel
{

/**
 * @brief The camera the Scene view is culled for: its own, or another one's, to look at what that camera culls from
 * anywhere else. The Scene view's camera draws the image either way.
 */
class view_culling
{
public:
    /// Whose culling the view shows.
    enum class source : std::uint8_t
    {
        /// The view's own camera.
        own,
        /// The camera that fills the Game view, whichever it is at the time.
        game_camera,
        /// One camera of the scene (set_scene_camera).
        scene_camera,
        /// The view's own camera as it was when it was frozen.
        frozen,
    };

    /// Culls for @p value from the next frame on; frozen freezes the view again where its camera is then. A view frozen
    /// before is let go, with its GPU memory.
    void set_source(source value);
    auto get_source() const -> source;
    /// Culls for the camera with @p id (id_component) from the next frame on.
    void set_scene_camera(const hpp::uuid& id);

    /**
     * @brief The culling the next render of @p view_camera takes, read from the cameras as they are now; null to cull
     * for @p view_camera itself, as in prefab mode. Call once a frame, before the view renders @p scn. The result lives as
     * long as the cameras do, at most until the next call.
     */
    auto update(rtti::context& ctx, scene& scn, entt::handle view_camera) -> const rendering::culling_view*;

    /// The camera the view was culled for last; null when that was the view's own, or the camera is gone.
    auto get_camera() const -> const camera*;
    /// The name of the camera the view was culled for last, for the user; empty when get_camera is null.
    auto get_camera_name() const -> std::string;

    /// The dropdown of the Scene toolbar; call between panel_toolbar::begin_bar() and end_bar().
    void draw_toolbar_dropdown(scene& scn, float max_height);

private:
    /// A camera kept as it was, with the depth that hides plants from it.
    struct frozen_view
    {
        camera cam;
        layer_mask layers;
        gfx::render_view rview;
    };

    auto cull_for_frozen_view(entt::handle view_camera) -> const rendering::culling_view*;
    auto cull_for_scene_camera(rtti::context& ctx, scene& scn, entt::handle view_camera) -> const rendering::culling_view*;
    void freeze(entt::handle view_camera);
    /// Forgets what the view was culled for last.
    void clear_frame();
    /// A row of the dropdown that picks @p value.
    void draw_source_choice(source value, const char* label, const char* tooltip);

    source source_{source::own};
    hpp::uuid scene_camera_;
    /// The entity the view was culled for last, while the source names one.
    entt::handle camera_entity_;
    hpp::optional<frozen_view> frozen_;
    /// The view has culled for itself since frozen was picked: that render leaves the depth the freeze keeps.
    bool can_freeze_{};
    hpp::optional<rendering::culling_view> culling_;
};

} // namespace unravel
