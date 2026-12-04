using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// The wind over a scene at the ground: what bends grass and sways shrubs and trees (each Foliage Type by its Wind
    /// Bend and Wind Flutter). It blows toward <see cref="direction"/> at <see cref="speed"/>, stronger in gusts that
    /// roll across the ground, and leaves and blades flutter by <see cref="turbulence"/>.
    /// </summary>
    /// <remarks>
    /// The main scene's active Wind blows over every scene loaded with it; without one there, the persistent scene's,
    /// then the first additive scene's; without any, nothing sways. A storm is a script raising the speed and the
    /// gusts over a few seconds. The clouds drift the way it blows, at the Skylight's cloud speed.
    /// </remarks>
    public class WindComponent : Component
    {
        /// <summary>Degrees the wind blows toward on the ground: 0 is +X and 90 is +Z, as the clouds' wind.</summary>
        public float direction
        {
            get => internal_m2n_wind_get_direction(owner);
            set => internal_m2n_wind_set_direction(owner, value);
        }

        /// <summary>
        /// Metres a second, 0 to 40: 2 is a light breeze that stirs grass, 6 a fresh one that sways shrubs, 12 a strong
        /// wind that bends trees.
        /// </summary>
        public float speed
        {
            get => internal_m2n_wind_get_speed(owner);
            set => internal_m2n_wind_set_speed(owner, value);
        }

        /// <summary>0 to 1: how much stronger the gusts blow than the wind between them.</summary>
        public float gustStrength
        {
            get => internal_m2n_wind_get_gust_strength(owner);
            set => internal_m2n_wind_set_gust_strength(owner, value);
        }

        /// <summary>Metres across a gust, at least 1: the width of the waves that roll over grass.</summary>
        public float gustSize
        {
            get => internal_m2n_wind_get_gust_size(owner);
            set => internal_m2n_wind_set_gust_size(owner, value);
        }

        /// <summary>0 to 1: how much leaves and blades flutter.</summary>
        public float turbulence
        {
            get => internal_m2n_wind_get_turbulence(owner);
            set => internal_m2n_wind_set_turbulence(owner, value);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_wind_get_direction(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_wind_set_direction(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_wind_get_speed(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_wind_set_speed(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_wind_get_gust_strength(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_wind_set_gust_strength(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_wind_get_gust_size(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_wind_set_gust_size(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_wind_get_turbulence(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_wind_set_turbulence(Entity eid, float value);
    }
}
