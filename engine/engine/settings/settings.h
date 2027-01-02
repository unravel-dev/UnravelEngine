#pragma once
#include <engine/engine_export.h>

#include <base/basetypes.hpp>
#include <engine/assets/asset_handle.h>
#include <engine/ecs/scene.h>
#include <engine/layers/layer_mask.h>
#include <engine/navigation/nav_settings.h>
#include <engine/input/input.h>
#include <engine/assets/asset_manager.h>
#include <engine/physics/physics_types.h>
#include <engine/rendering/eviction_settings.h>
#include <engine/rendering/feature_limits.h>
#include <engine/rendering/render_scale.h>
#include <engine/rendering/gi/gi_project_settings.h>
#include <engine/rendering/lod_screen_sizes.h>
#include <engine/rendering/material_graph/material_graph_quality.h>
#include <engine/rendering/particles/ps/particle_types.h>
#include <engine/rendering/probe_face_budget.h>
#include <engine/settings/boot_config.h>
#include <engine/settings/target_platform.h>
#include <graphics/texture.h>
#include <math/math.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>


namespace unravel
{

/// The settings a web build runs with in the browser of a phone or tablet, beside settings.cfg in its settings folder
/// (app:/settings): its profile's, lowered (web_deploy_settings::lowers_settings_on_phones). The page passes the game
/// --phone there.
constexpr const char* PHONE_SETTINGS_FILE_NAME = "phone_settings.cfg";

struct settings
{
    struct app_settings
    {
        std::string company;
        std::string product;
        std::string version;
        friend auto operator==(const app_settings& lhs, const app_settings& rhs) -> bool = default;

        auto operator=(const app_settings& rhs) -> app_settings&
        {
            if(this == &rhs)
            {
                return *this;
            }
            company = rhs.company;
            product = rhs.product;
            version = rhs.version;
            return *this;
        }
    } app;

    struct splash_logo_entry
    {
        asset_handle<gfx::texture> logo;
        float duration_sec = 2.0f;

        friend auto operator==(const splash_logo_entry& lhs, const splash_logo_entry& rhs) -> bool = default;
    };

    struct splash_settings
    {
        bool enabled = true;
        bool show_made_with = true;
        float fade_in_sec = 0.5f;
        float fade_out_sec = 0.5f;
        std::vector<splash_logo_entry> logos;

        friend auto operator==(const splash_settings& lhs, const splash_settings& rhs) -> bool = default;
    } splash;

    struct asset_settings
    {
        struct texture_importer_settings
        {
            texture_importer_meta::texture_size default_max_size{texture_importer_meta::texture_size::size_2048};
            texture_importer_meta::compression_quality default_compression{texture_importer_meta::compression_quality::normal_quality};
            friend auto operator==(const texture_importer_settings& lhs, const texture_importer_settings& rhs) -> bool = default;
        } texture;

        /// Import settings an audio clip uses while its own are Project Default.
        struct audio_importer_settings
        {
            audio_importer_meta::compression_quality default_compression{audio_importer_meta::compression_quality::normal_quality};
            friend auto operator==(const audio_importer_settings& lhs, const audio_importer_settings& rhs) -> bool = default;
        } audio;

        friend auto operator==(const asset_settings& lhs, const asset_settings& rhs) -> bool = default;
    } assets;

    struct graphics_settings
    {
        /// Per-platform preferred renderer. Applied at process start (cold); changing it requires restart.
        platform_renderer_settings renderer;
        /// Draws the meshes that share a mesh and a material with one instanced draw call. The renderer
        /// applies it every frame.
        bool static_mesh_batching{true};
        /// Draws the skinned meshes that share a mesh and a material with one instanced draw call instead of a
        /// draw call each; off, the batching programs are not built. The renderer applies it every frame.
        bool skinned_mesh_batching{true};
        /// Draws the static meshes of cameras and shadow maps from clusters of triangles, which the graphics card culls
        /// and picks the level of detail of one by one, on a device that can (render_feature::cluster_rendering). It draws them in
        /// batches, so it needs static_mesh_batching.
        bool cluster_rendering{false};
        /// The range of cluster_pixel_error: a smaller one shows no difference, a larger one moves edges by whole pixels.
        static constexpr float min_cluster_pixel_error = UNSEEN_CLUSTER_PIXEL_ERROR;
        static constexpr float max_cluster_pixel_error = 1.0f;
        /// The error a cluster may have on a camera's screen, in pixels of a view UNSEEN_ERROR_VIEW_HEIGHT high
        /// (min_cluster_pixel_error to max_cluster_pixel_error). A larger one draws fewer triangles.
        float cluster_pixel_error{min_cluster_pixel_error};
        /// The time in milliseconds that the graphics card has for a whole frame before clusters may show more error than
        /// cluster_pixel_error, up to max_cluster_pixel_error (cluster_frame_budget). 0 never lets them. Not below the time between two
        /// pictures of the display: a graphics card that waits for it may lower its clock until a frame takes that long.
        float cluster_frame_budget_ms{0.0f};
        /// Compute shaders draw the small triangles of clusters in a camera's view in place of the rasterizer. It takes GPU memory and
        /// time for each pixel of the view, and pays only on a graphics card that rasterizes triangles of a few pixels slowly.
        bool cluster_small_triangles{false};

        /// Whether the project draws from clusters: they are batches.
        auto draws_clusters() const -> bool
        {
            return cluster_rendering && static_mesh_batching;
        }
        /// cluster_pixel_error in its range; the default for one that is not a number (a settings file edited by hand).
        auto get_cluster_pixel_error() const -> float
        {
            return std::isfinite(cluster_pixel_error) ? std::clamp(cluster_pixel_error, min_cluster_pixel_error, max_cluster_pixel_error)
                                                      : min_cluster_pixel_error;
        }
        /// Whether clusters may show more error in frames that run late; not for a budget that is not a number.
        auto has_cluster_frame_budget() const -> bool
        {
            return std::isfinite(cluster_frame_budget_ms) && cluster_frame_budget_ms > 0.0f;
        }
        /// Keeps a light's shadow map, or a cascade of the sun, across frames while nothing it shows changed,
        /// instead of rendering it again every frame. The renderer applies it every frame.
        bool shadow_map_caching{true};
        /// The cubemap faces all reflection probes together render in one frame (at least 1). Each face is a whole
        /// scene render, so bakes of many probes at once (a scene loading, play starting) spread over frames. The
        /// renderer applies it every frame.
        uint32_t reflection_probe_faces_per_frame{probe_face_budget::default_faces_per_frame};
        /// GPU resource eviction/paging policy. Persisted with the project so paging behaves the same
        /// in standalone builds; the renderer drives it every frame from this configuration.
        eviction_settings eviction;

        /// Project-wide particle quality and budgets. The renderer applies them every frame.
        struct particle_settings
        {
            /// Multiplier of every emitter's rates and bursts (0..1): fewer particles on smaller targets.
            float spawn_scale{1.0f};
            /// Sort particles where their emitters ask for it; off draws them in spawn order (cheaper; alpha-
            /// blended layers may then show order errors).
            bool sorting{true};
            /// Draw every emitter that can (all but multiply blend) at half resolution.
            bool force_half_resolution{false};
            /// Emitters smaller on screen than this fraction of the view's height are not drawn, and freeze with
            /// renderer-based culling. 0 = off.
            float min_screen_size{0.0f};
            /// Most particles one view draws: past it the emitters smallest on screen are skipped. 0 = no limit.
            uint32_t max_drawn_particles{0};
            /// Multiplier of every emitter's Max Particles (0..1): spawns past the scaled capacity are dropped.
            float max_particles_scale{1.0f};
            /// The most expensive lighting mode particles use: lower modes stand in for higher ones.
            ps_soa::particle_lighting max_lighting{ps_soa::particle_lighting::surface};
            /// The most casts a frame spends on particles that collide with physics colliders. Particles past it
            /// are swept in later frames: their contacts come late.
            uint32_t max_collision_casts{2048};
            /// What the particles of emitters that collide with Scene Surfaces are tested against, on the GPU.
            ps_soa::scene_collision scene_collision{ps_soa::scene_collision::depth_buffer};

            friend auto operator==(const particle_settings& lhs, const particle_settings& rhs) -> bool = default;
        } particles;

        /// Project-wide foliage scales, on top of each Foliage component's own. The renderer applies them every frame.
        struct foliage_settings
        {
            /// Multiplier of every Foliage component's Density Scale (0..1): a lower value draws exactly a part of the
            /// plants a higher one draws, and grows that much less ground cover.
            float density_scale{1.0f};
            /// Multiplier of every Foliage component's Distance Scale: how far plants, their levels of detail and the
            /// ground cover reach.
            float distance_scale{1.0f};
            /// Metres from the camera within which plants swaying in the wind, animated by their material or laid over
            /// by bodies move in their shadows too (0 to 100). Their nearest shadow cascades are drawn again every frame
            /// while the wind blows, a material animates them or bodies move through them; 0 casts every shadow still
            /// and keeps every cascade cached.
            float shadow_wind_distance{15.0f};
            /// Seconds plants that characters and bodies laid over take to stand up again once they pass (0 to 10;
            /// foliage_interactors); 0 lays no plant over.
            float interaction_recovery{1.5f};

            friend auto operator==(const foliage_settings& lhs, const foliage_settings& rhs) -> bool = default;
        } foliage;

        /// Project-wide terrain detail and terrain sun shadows. The renderer applies them every frame.
        struct terrain_settings
        {
            /// The range of pixel_error.
            static constexpr float min_pixel_error = 0.5f;
            static constexpr float max_pixel_error = 16.0f;
            /// The range of sun_shadow_passes_per_frame: the most covers a map of any size in one frame.
            static constexpr uint32_t min_sun_shadow_passes_per_frame = 1;
            static constexpr uint32_t max_sun_shadow_passes_per_frame = 8;

            /// The texels of the terrains' sun shadow map along the longer side of the terrains that cast shadows.
            enum class sun_shadow_size : uint32_t
            {
                off = 0,
                size_512 = 512,
                size_1024 = 1024,
                size_2048 = 2048,
            };

            /// About the most pixels a terrain's ground drawn at a coarser level may lie off its full-detail shape,
            /// through the view's field of view (min_pixel_error to max_pixel_error): lower keeps ridges and peaks
            /// closer to their shape far away and draws more triangles.
            float pixel_error{2.0f};
            /// The size of the map of the sun's shadow that terrains which cast shadows lay at any distance, past the
            /// sun's cascades and in the fog and the global illumination; off, terrains shadow the sun within a
            /// camera's cascades alone (a reflection probe capture's cascades hold no terrain).
            sun_shadow_size sun_shadows{sun_shadow_size::size_2048};
            /// The passes of a new sun shadow map one frame runs at most (min_sun_shadow_passes_per_frame to
            /// max_sun_shadow_passes_per_frame), when the sun turns or a terrain changes: fewer spread the map over
            /// more frames, in a third texture of its size while the last map shows.
            uint32_t sun_shadow_passes_per_frame{max_sun_shadow_passes_per_frame};

            /// pixel_error in its range; the default for one that is not a number (a settings file edited by hand).
            auto get_pixel_error() const -> float
            {
                return std::isfinite(pixel_error) ? std::clamp(pixel_error, min_pixel_error, max_pixel_error)
                                                  : terrain_settings{}.pixel_error;
            }

            /// The sun shadow map's texels along its longer side, 0 when off; the default for a value that is none of
            /// the sizes (a settings file edited by hand).
            auto get_sun_shadow_resolution() const -> uint32_t
            {
                switch(sun_shadows)
                {
                    case sun_shadow_size::off:
                    case sun_shadow_size::size_512:
                    case sun_shadow_size::size_1024:
                    case sun_shadow_size::size_2048:
                        return static_cast<uint32_t>(sun_shadows);
                }
                return static_cast<uint32_t>(terrain_settings{}.sun_shadows);
            }

            /// sun_shadow_passes_per_frame in its range.
            auto get_sun_shadow_passes_per_frame() const -> uint32_t
            {
                return std::clamp(sun_shadow_passes_per_frame,
                                  min_sun_shadow_passes_per_frame,
                                  max_sun_shadow_passes_per_frame);
            }

            friend auto operator==(const terrain_settings& lhs, const terrain_settings& rhs) -> bool = default;
        } terrain;

        /// The fraction of a game view's size its scene renders at (MIN_RENDER_SCALE..1). The finished scene
        /// is upscaled to the view's size before the screen-space UI. A host's views can use it, a scale
        /// of their own or none (view_render_params). The renderer applies it every frame.
        float render_scale{1.0f};
        /// The most expensive rendering features scenes may use. The renderer applies them every frame.
        feature_limits limits;
        /// The input the graph materials' Quality Switch nodes take in a build: High, which they draw at outside a
        /// deployed game, or the cheaper Low. A deploy cooks the materials at the value of its profile.
        material_graph_quality material_quality{material_graph_quality::high};

        friend auto operator==(const graphics_settings& lhs, const graphics_settings& rhs) -> bool = default;
    } graphics;

    /// Project-wide global illumination: the surface cache's budgets and card resolution rule. The renderer
    /// applies them every frame; the per-volume settings live on the Global Illumination component.
    gi_project_settings global_illumination;

    struct resolution_settings
    {
        friend auto operator==(const resolution_settings& lhs, const resolution_settings& rhs) -> bool = default;

        /// What a preset stands for. The pickers of the views group the presets by it, and the views show a phone
        /// or a tablet inside a frame of that device.
        enum class device_type : uint8_t
        {
            desktop,
            phone,
            tablet
        };

        /// How a phone or a tablet is held. Desktop presets keep the shape they have.
        enum class screen_orientation : uint8_t
        {
            portrait,
            landscape
        };

        auto get_current_resolution_index() const -> int
        {
            for(size_t i = 0; i < resolutions.size(); ++i)
            {
                if(resolutions[i].name == current_resolution.name)
                {
                    return static_cast<int>(i);
                }
            }
            return 0;
        }
        auto set_current_resolution_index(size_t index) -> void
        {
            if(index < resolutions.size())
            {
                current_resolution = resolutions[index];
            }
        }

        struct resolution
        {
            std::string name;
            int width;
            int height;
            float aspect; // 0 means free aspect
            /// Phones and tablets are listed held upright; the view's orientation turns them.
            device_type device{device_type::desktop};
            /// Pixels per inch the device reports (Android's density, 450 on many phones); 0 assumes a
            /// typical density for a phone or a tablet of this size.
            float dpi{0.0f};
            /// Pixels the device's cutout, rounded corners and system bars cover on each edge, held upright; all zero
            /// assumes a typical cutout.
            int safe_left{0};
            int safe_top{0};
            int safe_right{0};
            int safe_bottom{0};

            friend auto operator==(const resolution& lhs, const resolution& rhs) -> bool = default;
        };

        // A few common shapes per device rather than every model: the shapes are what a layout has to survive.
        std::vector<resolution> resolutions = {
            {"Free Aspect", 0, 0, 0.0f},
            {"16:9 Aspect", 0, 0, 16.0f / 9.0f},
            {"16:10 Aspect", 0, 0, 16.0f / 10.0f},
            {"WXGA", 1366, 768, 1366.0f / 768.0f},
            {"Full HD", 1920, 1080, 1920.0f / 1080.0f},
            {"QHD", 2560, 1440, 2560.0f / 1440.0f},
            {"4K UHD", 3840, 2160, 3840.0f / 2160.0f},
            {"Phone 16:9", 1080, 1920, 1080.0f / 1920.0f, device_type::phone},
            {"Phone 19.5:9", 1080, 2340, 1080.0f / 2340.0f, device_type::phone},
            {"Phone 20:9", 1080, 2400, 1080.0f / 2400.0f, device_type::phone},
            {"Phone 20:9 HD+", 720, 1600, 720.0f / 1600.0f, device_type::phone},
            {"Tablet 4:3", 1536, 2048, 1536.0f / 2048.0f, device_type::tablet},
            {"Tablet 16:10", 1200, 1920, 1200.0f / 1920.0f, device_type::tablet}
        };

        resolution current_resolution = resolutions[0];
        /// How the Game view holds a phone or a tablet preset.
        screen_orientation orientation{screen_orientation::portrait};
    } resolution;
   

    struct standalone_settings
    {
        friend auto operator==(const standalone_settings& lhs, const standalone_settings& rhs) -> bool = default;

        asset_handle<scene_prefab> startup_scene;
        /// Whether a minimized game keeps its frame rate; otherwise the player caps it (display_manager).
        bool run_in_background{};
    } standalone;

    struct input_settings
    {
        friend auto operator==(const input_settings& lhs, const input_settings& rhs) -> bool = default;

        input::action_map actions = input_system::get_default_mapping();
    } input;

    struct layer_settings
    {
        friend auto operator==(const layer_settings& lhs, const layer_settings& rhs) -> bool = default;

        std::array<std::string, 32> layers = get_reserved_layers_as_array();
    } layer;

    struct physics_settings
    {
        /// The shortest fixed step the settings and scripts take.
        static constexpr float min_fixed_timestep{0.001f};
        /// Seconds of a fixed step. Scripts change it while playing through Time.fixedDeltaTime.
        float fixed_timestep{0.02f};
        /// The most fixed steps one frame runs: 8 steps of 0.02 s keep real time down to about 6 frames a second.
        /// Scripts change it while playing through Time.maxFixedSteps.
        int max_fixed_steps{8};

        /// World gravity in meters per second squared. Scripts change it while playing through Physics.gravity.
        math::vec3 gravity{get_default_gravity()};

        /// Solver sub-steps per fixed step. More keep stacks and ragdoll joints stiffer at the cost of solve time; 4 is
        /// Box3D's own recommendation.
        int sub_steps{4};

        /// Broken-off parts of destructibles that move as bodies at once, across the scene. Past it the oldest parts
        /// are cleared away first.
        int max_debris_bodies{256};

        /// The most pieces a build cuts a destructible into: a deploy cuts one whose recipe makes more into fewer,
        /// larger pieces in the same layout. 0 keeps the pieces every recipe cuts, as the host does.
        int max_destructible_pieces{0};

        friend auto operator==(const physics_settings& lhs, const physics_settings& rhs) -> bool = default;
    } physics;

    struct audio_settings
    {
        /// The most sounds heard at once: one-shots and audio sources together. Past it the ones that matter least,
        /// by priority and then by loudness, go unheard.
        int max_voices{64};

        friend auto operator==(const audio_settings& lhs, const audio_settings& rhs) -> bool = default;
    } audio;

    /// The walkers and the kinds of ground of the project's navigation meshes, and how they are built.
    struct navigation_settings
    {
        /// The sizes of walker, each with a mesh of its own; the first is the default. At most 32.
        std::vector<nav_agent_type> agent_types{nav_agent_type{}};
        /// The kinds of ground: the built-in ones (nav_area) first, then the project's own. At most NAV_MAX_AREAS.
        std::vector<nav_area_type> areas{get_builtin_nav_areas()};
        /// The side of every tile, in metres.
        float tile_size{NAV_DEFAULT_TILE_SIZE};
        /// Milliseconds a frame spends building tiles where the game has no worker threads (the browser).
        float single_thread_budget_ms{2.0f};
        /// The most polygons one path search looks at before it gives up with a partial path.
        uint32_t path_search_budget{4096};
        /// Agents farther than this from every camera, in metres, step every fourth frame; 0 steps them all every frame.
        float crowd_detail_distance{40.0f};
        /// The most path searches the crowd runs a frame, besides those of agents of the highest priority.
        uint32_t crowd_path_searches{32};

        friend auto operator==(const navigation_settings& lhs, const navigation_settings& rhs) -> bool = default;
    } navigation;

    /// What a deployed game was built as. The deploy writes it into the settings it ships; while a
    /// profile is previewed, it names that profile. Empty in the project's own settings.
    struct build_settings
    {
        /// The settings profile the build was made from.
        std::string profile;
        target_platform platform{target_platform::desktop};
        /// The graphics APIs the build ships shaders for, in the order the game tries them when it starts. Empty:
        /// every API of its platform ships, and the platform's own choice among them starts.
        std::vector<preferred_renderer> renderers;
        /// Whether the game opens the GPU's video decoder at start (boot_config::video_decode): the build ships a
        /// Video Clip.
        bool video_decode{false};

        friend auto operator==(const build_settings& lhs, const build_settings& rhs) -> bool = default;
    } build;

    friend auto operator==(const settings& lhs, const settings& rhs) -> bool = default;

};
} // namespace unravel
