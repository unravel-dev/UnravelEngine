using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// A terrain: a heightfield shaped by the terrain modifiers in its scene and baked into tiles. Its first sample is
    /// at the entity's position; it lies along the world's X and Z axes.
    /// </summary>
    /// <remarks>
    /// The height queries read the same baked samples the terrain is drawn and collides with, on the same triangles.
    /// A terrain is baked in the editor and by a deploy; a game reads the bake, so it cannot be reshaped while
    /// playing.
    /// </remarks>
    public class TerrainComponent : Component
    {
        /// <summary>
        /// The height of the surface under <paramref name="position"/>'s X and Z, in world metres.
        /// </summary>
        /// <param name="position">A world position; its Y is not read.</param>
        /// <param name="height">The surface's world height there, or 0 when there is none.</param>
        /// <returns>False outside the terrain, over a hole, and before the terrain is baked.</returns>
        public bool TryGetHeight(Vector3 position, out float height)
        {
            var result = internal_m2n_terrain_sample_height(owner, position);
            height = result.x;
            return result.y != 0.0f;
        }

        /// <summary>
        /// The height of the surface under <paramref name="position"/>'s X and Z, in world metres: the position's own
        /// Y where there is none (outside the terrain, over a hole, before it is baked).
        /// </summary>
        /// <param name="position">A world position.</param>
        /// <returns>The surface's world height.</returns>
        public float SampleHeight(Vector3 position)
        {
            return TryGetHeight(position, out var height) ? height : position.y;
        }

        /// <summary>
        /// The unit normal of the surface under <paramref name="position"/>'s X and Z: up outside the terrain and before
        /// it is baked.
        /// </summary>
        /// <param name="position">A world position; its Y is not read.</param>
        /// <returns>The world normal of the triangle there.</returns>
        public Vector3 SampleNormal(Vector3 position)
        {
            return internal_m2n_terrain_sample_normal(owner, position);
        }

        /// <summary>
        /// The terrain layer painted most under <paramref name="position"/>'s X and Z: what a cast that hit the terrain
        /// there struck (grass or rock, for footsteps and tyre grip). Box3D gives the ground the physics material of this
        /// layer; Bullet gives a whole tile the one of the layer painted most over it.
        /// </summary>
        /// <param name="position">A world position, such as a cast's hit point; its Y is not read.</param>
        /// <param name="layer">The layer's index in the terrain's Layers, or -1 when there is none.</param>
        /// <returns>False outside the terrain, over a hole, and before the terrain is baked.</returns>
        public bool TryGetLayer(Vector3 position, out int layer)
        {
            layer = internal_m2n_terrain_sample_layer(owner, position);
            return layer >= 0;
        }

        /// <summary>The terrain's world box: its extent and the range its heights can take.</summary>
        public Bounds bounds => internal_m2n_terrain_get_bounds(owner);

        /// <summary>Whether the terrain's bake is loaded: before it is, the height queries find no surface.</summary>
        public bool isBaked => internal_m2n_terrain_is_baked(owner);

        /// <summary>Whether the terrain casts shadows from the lights that cast them.</summary>
        public bool castShadows
        {
            get => internal_m2n_terrain_get_casts_shadows(owner);
            set => internal_m2n_terrain_set_casts_shadows(owner, value);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector2 internal_m2n_terrain_sample_height(Entity eid, Vector3 position);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_terrain_sample_normal(Entity eid, Vector3 position);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_terrain_sample_layer(Entity eid, Vector3 position);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Bounds internal_m2n_terrain_get_bounds(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_terrain_is_baked(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_terrain_get_casts_shadows(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_terrain_set_casts_shadows(Entity eid, bool value);
    }
}
