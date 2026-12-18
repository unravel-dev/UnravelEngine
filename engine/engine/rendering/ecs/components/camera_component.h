#pragma once
#include <base/basetypes.hpp>
#include <engine/ecs/components/basic_component.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/pipeline/pipeline_camera.h>
#include <engine/rendering/pipeline/passes/assao_pass.h>
#include <engine/rendering/pipeline/passes/tonemapping_pass.h>
#include <engine/rendering/pipeline/passes/fxaa_pass.h>
#include <engine/layers/layer_mask.h>
#include <engine/assets/asset_handle.h>
#include <engine/rendering/feature_limits.h>

#include <graphics/render_pass.h>
#include <graphics/render_view.h>
#include <math/color.h>
#include <math/math.h>

#include <hpp/optional.hpp>

#include <cstdint>
#include <memory>

namespace unravel
{
/// What a camera shows where nothing was drawn.
enum class camera_background : std::uint8_t
{
    /// The scene's sky.
    sky,
    /// The camera's Background Color.
    color,
    /// Nothing: the image's alpha is what the scene covers, and its colour is premultiplied by it in display values.
    /// The light drawn over the empty background (bloom, glow, particles, see-through surfaces, world-space UI) adds
    /// to what lies behind it and covers none of it.
    transparent,
};

/// A part of the screen in shares of its width and height, from its top left: what a screen camera draws.
struct viewport_rect
{
    float x{0.0f};
    float y{0.0f};
    float width{1.0f};
    float height{1.0f};

    auto operator==(const viewport_rect& other) const -> bool = default;

    /**
     * @brief The pixels of a screen of @p screen_size the rect covers, clipped to the screen. Each edge rounds to the
     * nearest pixel, so rects that share an edge in shares share it in pixels too.
     */
    auto to_pixels(const usize32_t& screen_size) const -> urect32_t;
};

/**
 * @class camera_component
 * @brief Class that contains core camera data, used for rendering and other purposes.
 */
class camera_component : public component_crtp<camera_component>
{
public:
    /**
     * @brief Default constructor for camera_component.
     */
    camera_component();

    /**
     * @brief Sets the field of view (FOV).
     * @param[in] fov_degrees The FOV in degrees.
     */
    void set_fov(float fov_degrees);

    /**
     * @brief Sets the near clipping distance.
     * @param[in] distance The near clipping distance.
     */
    void set_near_clip(float distance);

    /**
     * @brief Sets the far clipping distance.
     * @param[in] distance The far clipping distance.
     */
    void set_far_clip(float distance);

    /**
     * @brief Sets the projection mode.
     * @param[in] mode The projection mode to set.
     */
    void set_projection_mode(projection_mode mode);

    /**
     * @brief Gets the field of view (FOV).
     * @return The FOV in degrees.
     */
    auto get_fov() const -> float;

    /**
     * @brief Gets the near clipping distance.
     * @return The near clipping distance.
     */
    auto get_near_clip() const -> float;

    /**
     * @brief Gets the far clipping distance.
     * @return The far clipping distance.
     */
    auto get_far_clip() const -> float;

    /**
     * @brief Gets the projection mode.
     * @return The current projection mode.
     */
    auto get_projection_mode() const -> projection_mode;

    /**
     * @brief Gets the camera object.
     * @return A reference to the camera object.
     */
    auto get_camera() -> camera&;

    /**
     * @brief Gets the camera object (const version).
     * @return A constant reference to the camera object.
     */
    auto get_camera() const -> const camera&;

    /**
     * @brief Sets the camera object: its projection settings and its view state.
     * @param[in] cam The camera to copy.
     */
    void set_camera(const camera& cam);

    /**
     * @brief Updates the camera with the given transform.
     * @param[in] t The transform to update the camera with.
     */
    void update(const math::transform& t);

    /**
     * @brief Releases the pipeline resources.
     */
    void release_resources();

    /**
     * @brief Sets the viewport size.
     * @param[in] size The size of the viewport.
     */
    void set_viewport_size(const usize32_t& size);

    /**
     * @brief Gets the viewport size.
     * @return A constant reference to the size of the viewport.
     */
    auto get_viewport_size() const -> const usize32_t&;

    /**
     * @brief Gets the orthographic size.
     * @return The orthographic size.
     */
    auto get_ortho_size() const -> float;

    /**
     * @brief Sets the orthographic size.
     * @param[in] size The orthographic size to set.
     */
    void set_ortho_size(float size);

    /**
     * @brief Gets the pixels per unit (PPU).
     * @return The pixels per unit.
     */
    auto get_ppu() const -> float;

    /**
     * @brief Gets the render view.
     * @return A reference to the render view.
     */
    auto get_render_view() -> gfx::render_view&;
    auto get_render_view() const -> const gfx::render_view&;

    /**
     * @brief Gets the camera storage.
     * @return A reference to the camera storage.
     */
    auto get_storage() -> camera_storage&;

    auto get_pipeline_data() -> pipeline_camera&;
    auto get_pipeline_data() const -> const pipeline_camera&;

    /**
     * @brief Gets the render include mask.
     * @return The render include mask.
     */
    auto get_render_include_mask() const -> layer_mask;

    /**
     * @brief Sets the render include mask.
     * @param mask The render include mask to set.
     */
    void set_render_include_mask(layer_mask mask);

    /**
     * @brief Gets the render exclude mask.
     * @return The render exclude mask.
     */
    auto get_render_exclude_mask() const -> layer_mask;

    /**
     * @brief Sets the render exclude mask.
     * @param mask The render exclude mask to set.
     */
    void set_render_exclude_mask(layer_mask mask);

    /**
     * @brief Gets the effective render mask (include - exclude).
     * @return The effective render mask.
     */
    auto get_render_mask() const -> layer_mask;

    /// The most frames Render Every waits between renders.
    static constexpr int MAX_RENDER_EVERY = 1000;

    /**
     * @brief The Render Texture the camera renders into, at its size; empty: the camera renders to the screen.
     */
    auto get_target() const -> const asset_handle<gfx::texture>&;
    void set_target(const asset_handle<gfx::texture>& target);
    /// Whether the camera renders into a Target instead of to the screen, whether or not its texture has loaded.
    auto has_target() const -> bool;
    /// The Target's texture when it has loaded and a camera can render into it (is_render_texture); null otherwise.
    auto get_target_texture() const -> gfx::texture::ptr;
    /// The camera's last image: its Target's texture when it renders into one, else its output's color; null before
    /// it has one.
    auto get_output_texture() const -> gfx::texture::ptr;

    /**
     * @brief The part of the screen the camera draws, when it renders to the screen. A camera with a Target fills its
     * texture whatever its rect.
     */
    auto get_viewport_rect() const -> const viewport_rect&;
    /// Sets the part of the screen the camera draws; each value is kept within 0 to 1.
    void set_viewport_rect(const viewport_rect& rect);
    /// The pixels of a screen of @p screen_size the camera draws: its Viewport Rect's (viewport_rect::to_pixels).
    auto get_screen_rect(const usize32_t& screen_size) const -> urect32_t;

    /**
     * @brief The camera's order: cameras render from the lowest, and on the screen a higher one draws over a lower
     * one. Equal orders keep the Hierarchy's order.
     */
    auto get_order() const -> int;
    void set_order(int order);

    /// What the camera shows where nothing was drawn.
    auto get_background() const -> camera_background;
    void set_background(camera_background background);
    /// The color the camera shows where nothing was drawn, with the Color background.
    auto get_background_color() const -> const math::color&;
    void set_background_color(const math::color& color);

    /**
     * @brief How often a camera with a Target renders: every N frames, or with 0 only when asked to (request_render).
     * A camera renders to the screen every frame.
     */
    auto get_render_every() const -> int;
    void set_render_every(int frames);
    /// Asks the camera to render into its Target once, in the next frame that renders the scene.
    void request_render();

    /// Whether the camera's own Allowed Features lower the project's for it.
    auto get_limits_features() const -> bool;
    void set_limits_features(bool limits);
    /// The features the camera may use when it limits them, within the project's and the device's.
    auto get_feature_limits() const -> const feature_limits&;
    void set_feature_limits(const feature_limits& limits);

    /**
     * @brief Whether the camera renders into its Target in the frame @p frame (gfx::get_render_frame): it has not
     * rendered in that frame, and Render Every is due, a render was asked for, or its texture holds none of its
     * images yet.
     */
    auto is_target_render_due(std::uint32_t frame) const -> bool;
    /// Notes that the camera rendered into its Target in the frame @p frame.
    void mark_target_rendered(std::uint32_t frame);

private:
    /// Releases the render targets the camera stopped using; a camera with a Target keeps them between its renders.
    void release_unused_targets();

    /// @brief The camera object this component represents
    pipeline_camera pipeline_camera_;

    /// @brief The render view for this component
    gfx::render_view rview_;

    /// @brief The camera storage
    camera_storage storage_;

    /// @brief Layers to include when rendering
    layer_mask render_include_mask_{layer_reserved::everything_layer};

    /// @brief Layers to exclude when rendering
    layer_mask render_exclude_mask_{layer_reserved::nothing_layer};

    /// The Render Texture the camera renders into; empty for the screen.
    asset_handle<gfx::texture> target_;
    viewport_rect viewport_rect_{};
    int order_{0};
    camera_background background_{camera_background::sky};
    math::color background_color_{0.0f, 0.0f, 0.0f, 1.0f};
    int render_every_{1};
    bool limits_features_{false};
    feature_limits feature_limits_{};

    /// A render into the Target asked for by request_render, not yet made.
    bool render_requested_{false};
    /// The frame the camera last rendered into a Target in; empty until it first does.
    hpp::optional<std::uint32_t> last_target_frame_;
    /// The texture the camera last rendered into: a new one (a reload, another asset) holds none of its images.
    std::weak_ptr<gfx::texture> rendered_texture_;
};

} // namespace unravel
