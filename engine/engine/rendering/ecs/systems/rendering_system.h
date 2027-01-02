#pragma once

#include <engine/ecs/ecs.h>
#include <engine/rendering/clusters/cluster_frame_budget.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/rendering/ecs/systems/particle_system.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/debug_draw_list.h>
#include <engine/rendering/debug_draw_renderer.h>
#include <engine/rendering/instanced_draw_list.h>
#include <engine/rendering/morph_deformer.h>
#include <engine/rendering/pipeline/culling_view.h>
#include <engine/rendering/pipeline/lit_image.h>
#include <engine/rendering/render_texture.h>
#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>
#include <graphics/debugdraw.h>
#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <hpp/optional.hpp>
#include <hpp/span.hpp>

#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{

class cluster_store;
namespace shadow
{
class shadow_resources;
} // namespace shadow

/// Whether a view renders with the project's graphics settings.
enum class graphics_settings_use : std::uint8_t
{
    /// The feature limits and the render scale.
    project,
    /// The engine's defaults: an asset preview (a thumbnail) does not depend on the profile being previewed.
    none,
};

/// How the host of a camera view renders it.
struct view_render_params
{
    /// The view shows the game: it draws the screen-space UI into its output. Otherwise only the world-space UI.
    bool render_screen_space = true;
    /// The user is editing the scene in this view (pipeline::run_params::is_being_edited).
    bool is_being_edited = false;
    /// Whether the view renders with the project's graphics settings.
    graphics_settings_use settings_use = graphics_settings_use::project;
    /// The view's own render scale, over the project's graphics.render_scale; empty: the project's, or 1 with
    /// the engine's defaults.
    hpp::optional<float> render_scale;
    /// The size the scene renders at before the render scale; empty: the view's size
    /// (pipeline::run_params::render_resolution).
    usize32_t render_resolution{};
    /// The view keeps a depth at its output's size after the run, for overlays drawn over its image with the
    /// scene's depth (pipeline::run_params::needs_output_depth). Without it they draw over everything.
    bool needs_output_depth = false;
    /// The view runs the post-process materials of its volumes and camera.
    bool post_process_materials = true;
    /// The debug view the view's cameras show (pipeline::set_debug_pass; -1 is the lit image). Empty: each camera
    /// keeps the one it has. Cameras with a Target show the lit image. The rendering system's own debug view
    /// (rendering_system::set_debug_pass), when set, is shown by every camera instead.
    hpp::optional<int> debug_pass;
    /// The view draws the debug shapes of its scene (get_debug_draws) over its image: a scene view with
    /// its gizmos on and a game view with its Gizmos toggle on; thumbnails and previews do not.
    bool draws_debug_shapes = false;
    /// Draws the view's own overlays over its image, after the debug shapes and before the screen-space UI, so the
    /// game's UI stays on top: a game view draws the navigation overlay there. Empty: none.
    std::function<void(const camera& cam, const gfx::render_view& rview)> draw_overlays;
    /// Replaces the lit scene the view's post-processing shows (pipeline::run_params::replace_lit_image): the
    /// reference path tracer. Empty: the lit scene is shown.
    std::function<gfx::frame_buffer::ptr(const rendering::lit_image& lit)> replace_lit_image;
    /// What the view's cameras draw in place of what they see themselves: another camera's objects, to look at what that
    /// one culls from anywhere else. It outlives the render. Null: each camera draws what it sees, as cameras with a
    /// Target always do.
    const rendering::culling_view* culling = nullptr;
    /// The view's cameras finish with the light they see (pipeline::apply_scene_light_finish): a camera whose Target
    /// holds Scene Light.
    bool finishes_with_scene_light = false;
};

/**
 * @brief The size @p camera_comp sees at when the screen is @p screen_size pixels: its Target's size, or its rect's on
 * the screen (at least a pixel each way).
 */
auto get_camera_view_size(const camera_component& camera_comp, const usize32_t& screen_size) -> usize32_t;

/**
 * @class rendering_system
 * @brief Base class for different rendering paths in the ACE framework.
 */
class rendering_system
{
public:
    rendering_system() = default;
    ~rendering_system() = default;

    /**
     * @brief Initializes the rendering path with the given context.
     * @param ctx The context to initialize with.
     * @return True if initialization was successful, false otherwise.
     */
    auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Deinitializes the rendering path with the given context.
     * @param ctx The context to deinitialize.
     * @return True if deinitialization was successful, false otherwise.
     */
    auto deinit(rtti::context& ctx) -> bool;


    void on_frame_end(rtti::context& ctx, const frame_times& times);
    /// Play begins: the scene's trails forget their points.
    void on_play_begin(rtti::context& ctx);
    void on_play_end(rtti::context& ctx);
    /// Drops the instanced draws and debug shapes scripts made before a frame in which they update again, and
    /// advances the debug shapes' clock.
    void reset_script_draws(rtti::context& ctx, const frame_times& times);

    /**
     * @brief Prepares the scene for rendering.
     * @param scn The scene to prepare.
     * @param times The frame's times; each system picks the clock it follows.
     */
    void on_frame_update(scene& scn, const frame_times& times);
    void on_frame_before_render(scene& scn, const frame_times& times);


    void on_play_begin(hpp::span<const entt::handle> entities, delta_t dt);

    /// Releases the render targets of every camera of @p scn: a scene only a thumbnail or a preview renders.
    auto release_pipeline_resources(scene& scn) -> bool;

    /// Releases what render_screen renders, the targets of the cameras without a Target and the screen image, while no
    /// game view shows @p scn. The cameras with a Target keep theirs, since every view that shows the scene renders
    /// them.
    void release_screen_resources(scene& scn);

    /**
     * @brief Renders the scene as the game's screen shows it, at the game view's size: the cameras with a Target that
     * are due, by Order and the Hierarchy's order, then the cameras of the screen's layout (make_screen_layout,
     * camera_system.h), each copied into its rect, then the screen-space UI over all of them.
     * @param scn The scene to render.
     * @param times The frame's times; the pipeline and the UI advance by the scaled time.
     * @param view How the host shows the screen; every camera takes its graphics settings, the cameras with a Target
     * those alone.
     * @return The screen: the base camera's output when no camera draws over it, otherwise an image this system keeps,
     * so each camera's output stays its own image; null when no camera draws to the screen.
     */
    auto render_scene(scene& scn, const frame_times& times, const view_render_params& view = {}) -> gfx::frame_buffer::ptr;

    /**
     * @brief Renders the scene as the game's screen shows it into @p output, at its size.
     * @param output The output frame buffer.
     * @param scn The scene to render.
     * @param times The frame's times; the pipeline and the UI advance by the scaled time.
     * @return Whether a camera drew to the screen: the screen's cameras then write the whole output.
     */
    auto render_scene(const gfx::frame_buffer::ptr& output, scene& scn, const frame_times& times) -> bool;

    /**
     * @brief Renders the active cameras of @p scn whose Target is due (camera_component::is_target_render_due) into
     * their textures, by Order and the Hierarchy's order. A camera renders at most once a frame, so a second view
     * of the scene in the same frame renders none again: the Scene view calls it for the monitors it shows.
     * @param view The host's view; the cameras take its graphics settings alone.
     */
    void render_target_cameras(scene& scn, const frame_times& times, const view_render_params& view = {});


    /**
     * @brief Renders the scene and returns the frame buffer.
     * @param camera_ent Camera entity
     * @param comp Camera component
     * @param scn The scene to render.
     * @param times The frame's times; the pipeline and the UI advance by the scaled time.
     * @param view How the host shows the camera.
     * @return A shared pointer to the frame buffer containing the rendered scene.
     */
    auto render_scene(entt::handle camera_ent, camera_component& comp, scene& scn, const frame_times& times, const view_render_params& view = {})
        -> gfx::frame_buffer::ptr;

    /**
     * @brief Renders the scene to the specified output.
     * @param output The output frame buffer.
     * @param camera_ent Camera entity
     * @param comp Camera component
     * @param scn The scene to render.
     * @param times The frame's times; the pipeline and the UI advance by the scaled time.
     * @param view How the host shows the camera.
     */
    void render_scene(const gfx::frame_buffer::ptr& output,
                      entt::handle camera_ent,
                      camera_component& comp,
                      scene& scn,
                      const frame_times& times,
                      const view_render_params& view = {});

    /**
     * @brief Sets the size of the view the game is shown in: the main window in the player, the
     * resolution a host gives its game view.
     *
     * The host showing the game sets it whenever it sizes the game cameras; scripts read it as the
     * screen size.
     * @param size The size in pixels.
     */
    void set_game_view_size(const usize32_t& size);

    /**
     * @brief Sets the size of the view the game is shown in and sizes every camera of @p scn to it.
     *
     * The host calls it in the frame update ahead of the scripts, so a frame's scripts read the
     * size that frame renders at.
     * @param scn The scene whose cameras show the game.
     * @param size The size in pixels.
     */
    void apply_game_view_size(scene& scn, const usize32_t& size);

    /**
     * @brief Gets the size of the view the game is shown in.
     * @return The size in pixels, or zero until a host has shown the game.
     */
    auto get_game_view_size() const -> const usize32_t&;

    /**
     * @brief The handheld device a view stands for: a game view showing a phone or a tablet preset.
     *
     * Scripts then see that device instead of the desktop the host runs on: a touch screen, its pixel density
     * and the edges its cutout covers, all in the pixels of the game view. Unset in the player, where the window
     * and the platform answer.
     */
    struct game_view_device
    {
        /// The density at which a handheld's display scale is 1 (Android's mdpi).
        static constexpr float BASE_DPI = 160.0f;

        /// Pixels of the game view per inch of the device's screen.
        float dpi{};
        /// Game view pixels covered on each edge (camera cutout, rounded corners).
        float inset_left{};
        float inset_top{};
        float inset_right{};
        float inset_bottom{};
    };

    /**
     * @brief Sets the device the game view stands for, or clears it with nothing.
     * @param device The device the scripts see, in the game view's pixels.
     */
    void set_game_view_device(const hpp::optional<game_view_device>& device);

    /**
     * @brief Gets the device the game view stands for.
     * @return The device, or nothing when the game view is the real screen.
     */
    auto get_game_view_device() const -> const hpp::optional<game_view_device>&;

    /**
     * @brief The meshes scripts draw as instances (Graphics.DrawMeshInstanced); emptied before each frame in which
     * scripts update, so a paused game keeps drawing them.
     */
    auto get_instanced_draws() -> instanced_draw_list&;

    /**
     * @brief The shapes and labels scripts draw for debugging (Gizmos.Draw*). Off unless a host turns it on: a
     * host that shows gizmos does, the player stores nothing. Game shapes are dropped when play mode ends.
     */
    auto get_debug_draws() -> debug_draw_list&;

    /// The animations scripts baked (BakedAnimation.Bake); released when play mode ends.
    auto get_baked_animations() -> baked_animation_store&;

    /// The uniforms and programs the shadow maps of every light share.
    auto get_shadow_resources() const -> const std::shared_ptr<shadow::shadow_resources>&;

    /// The clusters of the meshes, which every view shares: made for the first run that draws from clusters, and gone at the
    /// end of a frame in which the project does not (graphics.cluster_rendering).
    auto get_cluster_store() -> cluster_store&;
    /// The error that the clusters of a camera may show in this frame: the project's (graphics.cluster_pixel_error), or more while
    /// frames run late (graphics.cluster_frame_budget_ms).
    auto get_cluster_pixel_error(rtti::context& ctx) const -> float;

    /**
     * @brief Creates a material instance of @p shared that belongs to no renderer (new MaterialInstance(material) in
     * scripts), for instanced draws to draw in place of @p shared. Released by its script, or when play mode ends.
     * @return Its id; 0 when @p shared is not set.
     */
    auto create_material_instance(const asset_handle<material>& shared) -> uint32_t;
    /// The material instance @p id of create_material_instance(), or null.
    auto find_material_instance(uint32_t id) const -> std::shared_ptr<material_instance>;
    void release_material_instance(uint32_t id);

    /**
     * @brief Makes a Render Texture for a script (RenderTexture.Create) as @p desc describes it, within the device's
     * largest texture: an asset no file holds, which a camera's Target, a material and the UI take as any texture.
     * Released by its script (release_render_texture), or when play mode ends.
     * @return Its handle; empty when the device cannot make it.
     */
    auto create_render_texture(const render_texture_desc& desc) -> asset_handle<gfx::texture>;
    /// Releases the texture of create_render_texture() with @p uid; a texture it did not make stays.
    void release_render_texture(const hpp::uuid& uid);

    /**
     * @brief Shows one of the pipeline's debug views (pipeline::set_debug_pass) in every camera this system renders,
     * for a player without debug views of its own: the player's --debug-pass.
     * @param pass The debug pass, or nothing for the lit image; a host with views of its own sets them on the
     * pipelines itself.
     */
    void set_debug_pass(const hpp::optional<int>& pass);

private:
    /// Releases every texture of create_render_texture(): play mode ended, and their scripts with it.
    void release_render_textures();

    /// Draws the debug shapes of @p scn over what the camera entity just rendered, when the view asks for them.
    void render_debug(entt::handle camera_entity, const scene& scn, const view_render_params& view);

    /**
     * @brief One camera's run: the UI around the pipeline, in order.
     * @param output The frame buffer to render into; null renders into the pipeline's own output.
     * @return The frame buffer rendered into.
     */
    auto render_camera(const gfx::frame_buffer::ptr& output,
                       entt::handle camera_ent,
                       camera_component& camera_comp,
                       scene& scn,
                       const frame_times& times,
                       const view_render_params& view) -> gfx::frame_buffer::ptr;

    /// The UI's work before the cameras of a screen render: the screen-space documents take its size, the documents
    /// take the input when the view shows the game (a world-space one through the camera under the pointer), and the
    /// world-space documents render their images.
    void update_ui(scene& scn,
                   const screen_layout& screen,
                   const usize32_t& screen_size,
                   const frame_times& times,
                   const view_render_params& view);

    /// update_ui for a view that shows @p camera_ent alone, over all of it.
    void update_view_ui(entt::handle camera_ent, scene& scn, const frame_times& times, const view_render_params& view);

    /// Runs the camera's pipeline with the view's settings and the camera's own; returns the frame buffer rendered
    /// into, @p output or, with null, the pipeline's own output.
    auto run_camera_pipeline(const gfx::frame_buffer::ptr& output,
                             entt::handle camera_ent,
                             camera_component& camera_comp,
                             scene& scn,
                             const frame_times& times,
                             const view_render_params& view) -> gfx::frame_buffer::ptr;

    /// The camera's pipeline, then what the view draws over its image, as one run: the UI has taken its input already.
    auto render_camera_image(const gfx::frame_buffer::ptr& output,
                             entt::handle camera_ent,
                             camera_component& camera_comp,
                             scene& scn,
                             const frame_times& times,
                             const view_render_params& view) -> gfx::frame_buffer::ptr;

    /// Draws over a camera's finished image what the view asks for with the camera's view: debug shapes, overlays.
    void draw_over_camera_image(entt::handle camera_ent, camera_component& camera_comp, scene& scn, const view_render_params& view);

    /// Draws the screen-space UI over @p screen when the view shows the game.
    void draw_screen_ui(const gfx::frame_buffer::ptr& screen, scene& scn, const frame_times& times, const view_render_params& view);

    /// Renders a camera into its Target's texture, at its size: its pipeline into its own output, then a copy.
    void render_target_camera(entt::handle camera_ent,
                              camera_component& camera_comp,
                              scene& scn,
                              const frame_times& times,
                              const view_render_params& view);

    /// The game's screen: the UI's update, the cameras with a Target, the screen's cameras, the screen-space UI.
    auto render_screen(const gfx::frame_buffer::ptr& output, scene& scn, const frame_times& times, const view_render_params& view)
        -> gfx::frame_buffer::ptr;

    /// The screen the layout's cameras draw into: the base camera's image, rendered into @p output, or its own output
    /// when no camera draws over it, or else copied into this system's screen image; without a base, @p output or the
    /// screen image, cleared.
    auto render_screen_base(const gfx::frame_buffer::ptr& output,
                            const screen_layout& layout,
                            const usize32_t& screen_size,
                            scene& scn,
                            const frame_times& times,
                            const view_render_params& view) -> gfx::frame_buffer::ptr;

    /// Renders a camera drawn over the base into its own output, then copies that into its rect of @p screen.
    void render_screen_overlay(const gfx::frame_buffer::ptr& screen,
                               const placed_camera& overlay,
                               scene& scn,
                               const frame_times& times,
                               const view_render_params& view);

    /// The screen image this system keeps for a host without an output, at @p size.
    auto acquire_screen(const usize32_t& size) -> gfx::frame_buffer::ptr;
    /// Clears @p screen to black, under the cameras that draw into parts of it.
    static void clear_screen(const gfx::frame_buffer::ptr& screen);

    /// Brings the cluster store up to date for the next frame, or lets go of it (get_cluster_store).
    void update_cluster_store(rtti::context& ctx);
    /// Lets clusters show more error while the graphics card takes longer for a frame than the project gives it.
    void update_cluster_frame_budget(rtti::context& ctx);

    debug_draw_list debug_draws_;
    debug_draw_renderer debug_draw_renderer_;
    instanced_draw_list instanced_draws_;
    baked_animation_store baked_animations_;
    std::shared_ptr<shadow::shadow_resources> shadow_resources_;
    std::shared_ptr<cluster_store> cluster_store_;
    cluster_frame_budget cluster_frame_budget_;
    /// Writes the morphed vertices of the models whose morph weights move their meshes, once a frame per scene.
    std::unique_ptr<morph_deformer> morph_deformer_;
    /// The material instances of create_material_instance(), by id.
    std::unordered_map<uint32_t, std::shared_ptr<material_instance>> material_instances_;
    uint32_t next_material_instance_id_ = 1;
    /// The Render Textures of create_render_texture().
    std::vector<asset_handle<gfx::texture>> render_textures_;
    uint32_t next_render_texture_id_ = 1;
    /// Size of the view the game is shown in; zero until a host sets it.
    usize32_t game_view_size_{};
    /// The screen image of a screen no camera covers whole, when the host gives no output ("SCREEN").
    gfx::render_view screen_view_;
    /// The handheld device the game view stands for, set by a host for phone and tablet presets.
    hpp::optional<game_view_device> game_view_device_;
    /// The debug pass of set_debug_pass; nothing leaves the pipelines' own.
    hpp::optional<int> debug_pass_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);


};

} // namespace unravel
