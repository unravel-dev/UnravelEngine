#pragma once

#include <editor/imgui/integration/imgui.h>
#include <engine/rendering/camera.h>
#include <math/math.h>

namespace unravel
{

/// The steps a transform handle moves in while the snapping key is held.
struct snap_steps
{
    math::vec3 translation_snap = {1.0f, 1.0f, 1.0f};
    float rotation_degree_snap = 15.0f;
    float scale_snap = 0.1f;
};

/// The Scene view's grid.
struct view_grid
{
    bool is_shown{true};
    float opacity = 0.75f;
    bool depth_aware{true};
};

/// The transform tool of the Scene view's toolbar: the handle, its space and its steps.
struct view_tools
{
    ImGuizmo::OPERATION operation = ImGuizmo::TRANSLATE;
    ImGuizmo::MODE mode = ImGuizmo::LOCAL;
    snap_steps snap;
};

/// Where the Scene view's camera stands and how it projects.
struct view_camera
{
    /// False until the view of a project was kept once: the camera then starts at its default pose.
    bool is_kept{};
    math::vec3 position{0.0f, 0.0f, 0.0f};
    math::quat rotation = math::identity<math::quat>();
    camera lens;
};

/// The Scene view as the user left it, which it opens with again.
struct scene_view_setup
{
    view_camera camera;
    /// The speed the camera flies at, in metres per second.
    float fly_speed{8.0f};
    /// The handle sits at the center of the selection, not at the active object's pivot.
    bool is_handle_at_center{true};
    view_tools tools;
    /// The grid as the user last set it on the toolbar. What a tool changes for a capture never gets here.
    view_grid grid;
};

} // namespace unravel
