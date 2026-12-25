using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Type of light source.
    /// </summary>
    public enum LightType : byte
    {
        /// <summary>Spot light with cone angles and range.</summary>
        Spot = 0,
        /// <summary>Omnidirectional point light with range.</summary>
        Point = 1,
        /// <summary>Infinite directional light (sun).</summary>
        Directional = 2,
    }

    /// <summary>
    /// Light source component attached to an entity.
    /// </summary>
    public class LightComponent : Component
    {
        /// <summary>
        /// Whether the light shines. A disabled light renders no light and no shadows and adds
        /// nothing to the global illumination, while its entity stays active.
        /// </summary>
        public bool enabled
        {
            get => internal_m2n_light_get_enabled(owner);
            set => internal_m2n_light_set_enabled(owner, value);
        }

        /// <summary>
        /// Color of the light.
        /// </summary>
        public Color color
        {
            get => internal_m2n_light_get_color(owner);
            set => internal_m2n_light_set_color(owner, value);
        }

        /// <summary>
        /// Whether the light has the color of its <see cref="temperature"/>, which <see cref="color"/> then tints.
        /// </summary>
        public bool useTemperature
        {
            get => internal_m2n_light_get_use_temperature(owner);
            set => internal_m2n_light_set_use_temperature(owner, value);
        }

        /// <summary>
        /// Color temperature in Kelvin, from 1000 to 15000: a candle is about 1900, a warm light bulb 2700,
        /// daylight 6500 (white) and a clear blue sky above 10000. It changes the color and not the brightness, and
        /// only while <see cref="useTemperature"/> is on.
        /// </summary>
        public float temperature
        {
            get => internal_m2n_light_get_temperature(owner);
            set => internal_m2n_light_set_temperature(owner, value);
        }

        /// <summary>
        /// Light type (spot, point, or directional).
        /// </summary>
        public LightType type
        {
            get => (LightType)internal_m2n_light_get_type(owner);
            set => internal_m2n_light_set_type(owner, (byte)value);
        }

        /// <summary>
        /// Light intensity.
        /// </summary>
        public float intensity
        {
            get => internal_m2n_light_get_intensity(owner);
            set => internal_m2n_light_set_intensity(owner, value);
        }

        /// <summary>
        /// Scale of the light in the global illumination (what it bounces); 0 leaves it out.
        /// </summary>
        public float indirectIntensity
        {
            get => internal_m2n_light_get_indirect_intensity(owner);
            set => internal_m2n_light_set_indirect_intensity(owner, value);
        }

        /// <summary>
        /// Scale of the light in the fog (its glow and light shafts); 0 leaves it out. Point and spot lights show
        /// only in volumetric fog.
        /// </summary>
        public float volumetricIntensity
        {
            get => internal_m2n_light_get_volumetric_intensity(owner);
            set => internal_m2n_light_set_volumetric_intensity(owner, value);
        }

        /// <summary>
        /// Whether the light casts shadows.
        /// </summary>
        public bool castsShadows
        {
            get => internal_m2n_light_get_casts_shadows(owner);
            set => internal_m2n_light_set_casts_shadows(owner, value);
        }

        /// <summary>
        /// How dark the shadows are, from 0 to 1: at 0.7 a shadowed place still gets 30% of the light. At 0 the
        /// light casts no shadows.
        /// </summary>
        public float shadowStrength
        {
            get => internal_m2n_light_get_shadow_strength(owner);
            set => internal_m2n_light_set_shadow_strength(owner, value);
        }

        /// <summary>
        /// Range for point and spot lights.
        /// </summary>
        public float range
        {
            get => internal_m2n_light_get_range(owner);
            set => internal_m2n_light_set_range(owner, value);
        }

        /// <summary>
        /// Spot light outer angle in degrees.
        /// </summary>
        public float spotOuterAngle
        {
            get => internal_m2n_light_get_spot_outer_angle(owner);
            set => internal_m2n_light_set_spot_outer_angle(owner, value);
        }

        /// <summary>
        /// Spot light inner angle in degrees.
        /// </summary>
        public float spotInnerAngle
        {
            get => internal_m2n_light_get_spot_inner_angle(owner);
            set => internal_m2n_light_set_spot_inner_angle(owner, value);
        }

        /// <summary>
        /// Radius of a point or spot light's emitting sphere, in world units. Widens and softens
        /// the highlight without changing the light emitted. 0 = a point source.
        /// </summary>
        public float sourceRadius
        {
            get => internal_m2n_light_get_source_radius(owner);
            set => internal_m2n_light_set_source_radius(owner, value);
        }

        /// <summary>
        /// Length of a point or spot light's emitting tube along its local Y axis, in world units.
        /// 0 = a sphere.
        /// </summary>
        public float sourceLength
        {
            get => internal_m2n_light_get_source_length(owner);
            set => internal_m2n_light_set_source_length(owner, value);
        }

        /// <summary>
        /// Metres from the camera to a point or spot light beyond which the light is off, with its shadows and what it
        /// bounces (0 = no limit). Reflection probes keep the light at any distance.
        /// </summary>
        public float maxDrawDistance
        {
            get => internal_m2n_light_get_max_draw_distance(owner);
            set => internal_m2n_light_set_max_draw_distance(owner, value);
        }

        /// <summary>
        /// Metres before <see cref="maxDrawDistance"/> over which the light fades out.
        /// </summary>
        public float drawDistanceFade
        {
            get => internal_m2n_light_get_draw_distance_fade(owner);
            set => internal_m2n_light_set_draw_distance_fade(owner, value);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Color internal_m2n_light_get_color(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_color(Entity eid, Color color);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte internal_m2n_light_get_type(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_type(Entity eid, byte type);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_intensity(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_intensity(Entity eid, float intensity);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_indirect_intensity(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_indirect_intensity(Entity eid, float indirectIntensity);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_volumetric_intensity(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_volumetric_intensity(Entity eid, float volumetricIntensity);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_light_get_enabled(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_enabled(Entity eid, bool enabled);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_light_get_casts_shadows(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_casts_shadows(Entity eid, bool castsShadows);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_range(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_range(Entity eid, float range);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_spot_outer_angle(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_spot_outer_angle(Entity eid, float angle);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_spot_inner_angle(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_spot_inner_angle(Entity eid, float angle);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_source_radius(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_source_radius(Entity eid, float radius);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_source_length(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_source_length(Entity eid, float length);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_light_get_use_temperature(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_use_temperature(Entity eid, bool useTemperature);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_temperature(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_temperature(Entity eid, float temperature);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_shadow_strength(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_shadow_strength(Entity eid, float strength);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_max_draw_distance(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_max_draw_distance(Entity eid, float distance);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_light_get_draw_distance_fade(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_light_set_draw_distance_fade(Entity eid, float distance);
    }
}
