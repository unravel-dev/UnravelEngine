#pragma once
#include <editor/imgui/integration/imgui.h>

#include <context/context.hpp>

#include <cstdint>

namespace unravel
{

class imgui_panels;
struct nav_volume_status;

/**
 * @class navigation_panel
 * @brief The Navigation window: each Nav Mesh Volume of the scene with where its mesh stands (tiles, polygons, memory,
 * last build), its Build, Clear and Fit buttons and its problems, Build All, Add Nav Mesh Volume and Rebuild
 * Automatically.
 */
class navigation_panel
{
public:
    explicit navigation_panel(imgui_panels* parent);

    void on_frame_ui_render(rtti::context& ctx, const char* name);

    void show(bool s);

private:
    void draw_ui(rtti::context& ctx);
    void draw_toolbar(rtti::context& ctx);
    void draw_volume(rtti::context& ctx, const nav_volume_status& status, bool is_playing);

    imgui_panels* parent_{nullptr};
    bool show_request_{};
    bool show_{false};
};

/// Draws Build, Clear and Fit to Scene for the volume of @p status: the inspector and the Navigation window share them.
void draw_nav_volume_buttons(rtti::context& ctx, const nav_volume_status& status, bool is_playing);

/// Selects the entity of the volume of @p status.
void select_nav_volume(rtti::context& ctx, const nav_volume_status& status);

} // namespace unravel
