using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Keeps the tiles of Bake In Game Nav Mesh Volumes built around its entity while the game plays: for a world too
    /// large to build whole, such as one that streams in or is made as the player goes.
    /// </summary>
    /// <remarks>
    /// While at least one is active, every Bake In Game volume builds its tiles that come within
    /// <see cref="buildRadius"/> of one of them, nearest first, and drops the tiles it built that lie farther than
    /// <see cref="dropRadius"/> from all of them. <see cref="Navigation.BuildAsync"/> then waits for the tiles wanted
    /// now, not the whole volume.
    /// </remarks>
    /// <example>
    /// <code>
    /// var around = hero.AddComponent&lt;NavBuildAroundComponent&gt;();
    /// around.buildRadius = 64.0f;
    /// around.dropRadius = 96.0f;
    /// </code>
    /// </example>
    public class NavBuildAroundComponent : Component
    {
        /// <summary>Tiles that come within this many meters of the entity, across x and z, are built.</summary>
        public float buildRadius
        {
            get { return internal_m2n_nav_build_around_get_build_radius(owner); }
            set { internal_m2n_nav_build_around_set_build_radius(owner, value); }
        }

        /// <summary>Tiles built that lie farther than this from every Nav Build Around are dropped; never less than
        /// <see cref="buildRadius"/>.</summary>
        public float dropRadius
        {
            get { return internal_m2n_nav_build_around_get_drop_radius(owner); }
            set { internal_m2n_nav_build_around_set_drop_radius(owner, value); }
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_build_around_get_build_radius(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_build_around_set_build_radius(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_build_around_get_drop_radius(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_build_around_set_drop_radius(Entity eid, float value);
    }
}
