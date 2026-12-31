#pragma once

#include <engine/engine_export.h>

#include <cstdint>
#include <math/math.h>

namespace unravel
{
/**
 * @brief Enum representing the type of light.
 */
enum class light_type : uint8_t
{
    spot = 0,
    point = 1,
    directional = 2,

    count
};

/**
 * @brief Enum representing the depth method for shadow mapping.
 */
enum class sm_depth : uint8_t
{
    invz = 0,
    linear = 1,

    count
};

/**
 * @brief What a shadow map holds of its casters.
 */
enum class pack_depth : uint8_t
{
    /// Their depth.
    depth = 0,
    /// The moments of a variance shadow map.
    vsm = 1,

    count
};

/**
 * @brief Enum representing the implementation type for shadow mapping.
 */
enum class sm_impl : uint8_t
{
    hard = 0,
    pcf = 1,
    pcss = 2,
    vsm = 3,
    esm = 4,

    count,
};

/// Whether the maps of @p impl are colors that the lighting interpolates. Those of the others are a depth alone, which it
/// compares.
constexpr auto has_filtered_maps(sm_impl impl) -> bool
{
    return impl == sm_impl::vsm || impl == sm_impl::esm;
}

/**
 * @brief Enum representing the resolution of shadow maps.
 */
enum class sm_resolution : uint8_t
{
    low,
    medium,
    high,
    very_high,

    count
};

/**
 * @brief Struct representing a light.
 */
struct light
{
    /// The type of the light.
    light_type type = light_type::directional;

    /**
     * @brief Struct representing spot light specific properties.
     */
    struct spot
    {
        /**
         * @brief Sets the range of the spot light.
         * @param r The range to set.
         */
        void set_range(float r);

        /**
         * @brief Gets the range of the spot light.
         * @return The range of the spot light.
         */
        float get_range() const
        {
            return range;
        }

        /**
         * @brief Sets the outer angle of the spot light.
         * @param angle The outer angle to set.
         */
        void set_outer_angle(float angle);

        /**
         * @brief Gets the outer angle of the spot light.
         * @return The outer angle of the spot light.
         */
        float get_outer_angle() const
        {
            return outer_angle;
        }

        /**
         * @brief Sets the inner angle of the spot light.
         * @param angle The inner angle to set.
         */
        void set_inner_angle(float angle);

        /**
         * @brief Gets the inner angle of the spot light.
         * @return The inner angle of the spot light.
         */
        float get_inner_angle() const
        {
            return inner_angle;
        }

        /// The range of the spot light.
        float range = 10.0f;
        /// The outer angle of the spot light.
        float outer_angle = 60.0f;
        /// The inner angle of the spot light.
        float inner_angle = 30.0f;

        /**
         * @brief Struct representing shadow map parameters for spot lights.
         */
        // struct shadowmap_params
        // {
        // } shadow_params{};
    };

    /**
     * @brief Struct representing point light specific properties.
     */
    struct point
    {
        /// The range of the point light.
        float range = 10.0f;

        /**
         * @brief Struct representing shadow map parameters for point lights.
         */
        // struct shadowmap_params
        // {
        //     /// Field of view x-axis adjustment.
        //     float fov_x_adjust = 0.0f;
        //     /// Field of view y-axis adjustment.
        //     float fov_y_adjust = 0.0f;
        //     /// Whether to use stencil packing.
        //     bool stencil_pack = false;

        // } shadow_params{};
    };

    /**
     * @brief Struct representing directional light specific properties.
     */
    struct directional
    {
    };

    /// Data specific to spot lights.
    spot spot_data;
    /// Data specific to point lights.
    point point_data;
    /// Data specific to directional lights.
    directional directional_data;
    /// The color of the light. Pure white by default: warmth is an artistic choice
    /// per light, and a tinted default skews every material's perceived albedo.
    math::color color = math::color(255, 255, 255, 255);
    /// Whether the light shines with the color of a glowing body at @ref temperature, tinted by @ref color.
    bool use_temperature = false;
    /// The color temperature, in Kelvin (min_temperature to max_temperature): a candle glows at about 1900, a light
    /// bulb at 2700, daylight is 6500 (white) and a clear blue sky goes past 10000. It changes the color alone, never
    /// how bright the light is.
    float temperature = 6500.0f;
    static constexpr float min_temperature = 1000.0f;
    static constexpr float max_temperature = 15000.0f;
    /// The intensity of the light. Directional: the illuminance on a surface facing the light, outside the
    /// atmosphere when the light is the sky's atmosphere sun (skylight_component::get_atmosphere_sun). Point and spot: the luminous intensity, so the
    /// illuminance at distance d (world units) is intensity / d^2 (inverse-squared falloff), cut to zero at the
    /// range by a smooth window. The default suits a directional light (10 lux); new point and spot lights
    /// get the local light default instead (default_local_intensity).
    float intensity = 10.0f;
    /// The default point / spot intensity: 8 candela.
    static constexpr float default_local_intensity = 8.0f;
    /// Radius of a point or spot light's emitting sphere, in world units. A larger source widens
    /// and softens the highlight, keeping its energy (a wider, dimmer reflection), and wraps the
    /// diffuse light past the terminator; the light emitted stays the same. 0 = a point source.
    float source_radius = 0.0f;
    /// Length of a point or spot light's emitting tube, in world units, along the light's local Y
    /// axis: the diffuse light integrates the segment and the highlight stretches along it, again
    /// without changing the light emitted. 0 = a sphere (or a point when the radius is 0 too).
    float source_length = 0.0f;
    /// The light's scale in the global illumination: the surface cache is lit with
    /// intensity x this, so what the light bounces scales with it; 0 leaves the light out of the GI.
    float indirect_intensity = 1.0f;
    /// The light's scale in the fog (fog_pass): the fog scatters intensity x this, so a light's glow and shafts in
    /// the fog scale with it; 0 leaves the light out of the fog. Point and spot lights reach only the volumetric
    /// fog.
    float volumetric_intensity = 1.0f;
    /// Distance, in metres, from the camera to a point or spot light beyond which the light is off for that camera: it
    /// lights nothing there and its shadow map is not drawn. Reflection probes, which every camera reads, capture the
    /// light at any distance. 0 = no limit. A directional light has none.
    float max_draw_distance = 0.0f;
    /// Metres before max_draw_distance over which the light fades out. 0 = it switches off at once.
    float draw_distance_fade = 10.0f;

    /// Whether the light casts shadows.
    bool casts_shadows{true};

    /**
     * @brief The color the light shines with, linear: the picker color, times the color of its temperature when it uses
     * one.
     */
    auto get_linear_color() const -> math::vec3;

    /**
     * @brief The color the light shines with as a screen shows it, sRGB-encoded, with the picker color's alpha. A color
     * with a channel above 1 is dimmed until its brightest channel is 1, so it keeps its hue.
     */
    auto get_display_color() const -> math::color;

    /**
     * @brief Whether the light draws shadows: it casts them, and they take some of its light away.
     */
    auto draws_shadows() const -> bool;

    /**
     * @brief How much of the light a camera at @p eye sees when the light stands at @p position: 1 up to where the
     * light starts to fade, 0 from its draw distance on, always 1 for a light without one.
     */
    auto compute_draw_fade(const math::vec3& position, const math::vec3& eye) const -> float;

    /**
     * @brief Dims the light to what a camera at @p eye sees of it when it stands at @p position (compute_draw_fade): a
     * light past its draw distance is left with intensity 0.
     */
    void fade_for_camera(const math::vec3& position, const math::vec3& eye);

    /**
     * @brief World-space bounding sphere of the volume the light reaches.
     * A point light reaches its range around @p position, a spot light gets the sphere that
     * encloses its cone (apex at @p position, axis along @p direction), a directional light
     * reaches everything.
     * @param[in] position World position of the light.
     * @param[in] direction World direction of the light (unit length).
     * @return The sphere in WORLD space. Test it as is, never through the light's transform:
     *         @p direction already carries the rotation, applying it again moves a spot
     *         light's sphere off its cone.
     */
    auto compute_world_bounds_sphere(const math::vec3& position, const math::vec3& direction) const -> math::bsphere;

    /**
     * @brief The depth its shadow maps store: shadowmap_params::depth for a spot or point light. A directional light's
     * projection gives linear depth by itself.
     */
    auto get_shadow_map_depth() const -> sm_depth
    {
        return type == light_type::directional ? sm_depth::invz : shadow_params.depth;
    }

    /**
     * @brief The emitting tube's segment: its direction scaled by source_length.
     * @param[in] world_y_axis The light's world Y axis (unit length), which the tube runs along.
     * @return Zero for a sphere or a point, and for a directional light.
     */
    auto compute_source_axis(const math::vec3& world_y_axis) const -> math::vec3;

    /**
     * @brief Struct representing common shadow map parameters.
     */
    struct shadowmap_params
    {
        /// Depth method for shadow mapping.
        sm_depth depth = sm_depth::invz;
        /// Implementation type for shadow mapping.
        sm_impl type = sm_impl::pcf;
        /// Resolution of the shadow map.
        sm_resolution resolution = sm_resolution::high;
        /// How dark the shadows are, 0..1: the share of the light they take away. At 0.7 a shadowed place keeps 30 % of
        /// the light. A light whose shadows take nothing away casts none (limit_light).
        float strength{1.0f};
        /// Near plane distance for shadow mapping.
        float near_plane{0.2f};
        /// Far plane distance for shadow mapping. For directional lights this is the shadow
        /// distance: the last cascade ends (and fades out) here, and the texel size of every
        /// cascade scales with it (about 0.07 % of the cascade's far distance at 2048): 200 m
        /// keeps the far cascade around 15 cm per texel; 500 m and more leaves it too coarse for
        /// the shadows of small objects at low sun.
        float far_plane{200.0f};
        /// Constant receiver depth bias, in shadow-map texels: the world size of one texel of
        /// the cascade that answers (directional) or of the map at the receiver's distance
        /// (spot / point). Texel units keep the bias minimal near the camera and sufficient in
        /// the far cascades without retuning per scene. Planar receivers are compared against
        /// their own plane at the texel centre (see fs_pbr_lighting.sh), so the three terms only
        /// cover what that plane does not know: curvature, normal maps and position error.
        /// 0.5 for each term is the smallest set that keeps curved and normal-mapped receivers
        /// free of acne for every light type and filter: lower slope and normal values speckle
        /// them, a lower constant gains no visible contact.
        float bias{0.5f};
        /// Receiver offset along the surface normal, in shadow-map texels, scaled by the sine
        /// of the angle between the normal and the light (zero when facing the light).
        float normal_bias{0.5f};
        /// Slope-scaled receiver depth bias, in shadow-map texels per unit tan(angle between
        /// the normal and the light); the slope is clamped in the shader.
        float slope_bias{0.5f};

        /**
         * @brief Struct representing implementation parameters for hard shadow mapping.
         */
        struct hard_impl_params
        {
            // Hard shadows don't require any special parameters
        };

        /**
         * @brief Struct representing implementation parameters for PCF shadow mapping.
         */
        struct pcf_impl_params
        {
            /// PCF softness along x; the larger of x_offset and y_offset picks the tent filter size
            /// (deferred pipeline get_pcf_tent_slot).
            float x_offset{1.0f};
            /// PCF softness along y; see x_offset.
            float y_offset{1.0f};
        };

        /**
         * @brief Struct representing implementation parameters for PCSS shadow mapping.
         */
        struct pcss_impl_params
        {
            /// Offset along the x-axis for PCSS sampling.
            float penumbra_x_offset{1.0f};
            /// Offset along the y-axis for PCSS sampling.
            float penumbra_y_offset{1.5f};
        };

        /**
         * @brief Struct representing implementation parameters for VSM shadow mapping.
         */
        struct vsm_impl_params
        {
            /// Minimum variance for VSM filtering.
            float min_variance{0.02f};
            /// Depth multiplier for VSM.
            float depth_multiplier{450.0f};
            /// Whether to blur the shadow map.
            bool do_blur{true};
            /// Blur offset along the x-axis.
            float blur_x_offset{1.0f};
            /// Blur offset along the y-axis.
            float blur_y_offset{1.0f};
        };

        /**
         * @brief Struct representing implementation parameters for ESM shadow mapping.
         */
        struct esm_impl_params
        {
            /// ESM hardness parameter.
            float hardness{0.7f};
            /// Depth multiplier for ESM.
            float depth_multiplier{9000.0f};
            /// Whether to blur the shadow map.
            bool do_blur{true};
            /// Blur offset along the x-axis.
            float blur_x_offset{1.0f};
            /// Blur offset along the y-axis.
            float blur_y_offset{1.0f};
        };

    
        hard_impl_params hard;
        pcf_impl_params pcf;
        pcss_impl_params pcss;
        vsm_impl_params vsm;
        esm_impl_params esm;


        /// Whether to show shadow map coverage.
        bool show_coverage{false};

       

    } shadow_params;

    
    /**
     * @brief How a directional light's cascades split the view (shadow::place_cascades): cascade 0 is sized for the
     * view up to split_1, cascade 1 for the view from there to split_2, cascade 2 to split_3, and the last one holds
     * the view up to the Shadow Distance. Each keeps its size while the camera moves or turns.
     */
    struct directional_shadowmap_params
    {
        /// Number of cascades, 1 to 4.
        uint8_t num_splits = 4;
        /// View distances, in metres, where cascades 0, 1 and 2 end, in order and below the Shadow Distance. A light
        /// with fewer cascades uses the first of them. The defaults are where a practical split of 0.2 m to 200 m
        /// puts them.
        float split_1 = 10.9f;
        float split_2 = 25.1f;
        float split_3 = 58.5f;
        /// Metres before the Shadow Distance over which the last cascade fades out.
        float last_border = 20.0f;
        /// Whether to stabilize the shadow map.
        bool stabilize = true;
    } directional_shadow_params{};

    struct point_shadowmap_params
    {
        /// Field of view x-axis adjustment.
        float fov_x_adjust = 0.0f;
        /// Field of view y-axis adjustment.
        float fov_y_adjust = 0.0f;
        /// Whether to use stencil packing.
        bool stencil_pack = true;

    } point_shadow_params{};
    
    struct spot_shadowmap_params
    {
    } spot_shadow_params{};

    /**
     * @brief Struct representing contact shadow parameters.
     * Screen-space ray-marched shadows that add fine detail at object contact
     * points where shadow maps lack resolution (fs_pbr_lighting.sh, ContactShadow).
     */
    struct contact_shadow_params
    {
        /// Whether contact shadows are enabled for this light.
        bool enabled{false};
        /// Ray length in world units along the light. Near the camera the ray is shortened
        /// so that its projection stays within a bounded number of pixels; a receiver closer
        /// to a spot / point light than this marches only up to the light.
        float ray_length{0.2f};
        /// Minimum occluder thickness in world units: a visible surface up to this far in
        /// front of the ray counts as blocking it. The march also never steps through a
        /// surface it entered (the per-step depth travel is a floor), so this only has to
        /// cover occluders the ray crosses sideways. Small values keep the side halo of
        /// objects invisible; the shadow map covers what is missed.
        float occluder_thickness{0.03f};
        /// Distance from the camera in world units where contact shadows end (fading out over
        /// the outer part). Zero = unlimited.
        float max_distance{50.0f};
        /// Strength of the contact shadow, 0..1.
        float opacity{1.0f};
    } contact_shadow;
};

/// The PCF kernels the deferred light programs filter with, from the narrowest: tents of 3x3, 5x5 and 7x7 texels.
enum class pcf_kernel : uint8_t
{
    tent3,
    tent5,
    tent7,
};

/**
 * @brief The PCF kernel a PCF light filters with: the larger of its PCF offsets gives a filter radius in shadow map
 * texels (a quarter of it on a point light's tetrahedron faces), and a tent of N texels stands in for a disk of radius
 * (N - 1) / 2.
 */
ENGINE_EXPORT auto get_pcf_kernel(const light& l) -> pcf_kernel;

/// Narrows @p l's PCF offsets to the 3x3 tent's radius, one texel, where they are wider: get_pcf_kernel then gives
/// pcf_kernel::tent3.
ENGINE_EXPORT void narrow_pcf_to_tent3(light& l);

} // namespace unravel
