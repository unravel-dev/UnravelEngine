using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>The shape a <see cref="NavObstacleComponent"/> blocks.</summary>
    public enum NavObstacleShape
    {
        /// <summary>The collider shapes of the entity and its children; a box of the obstacle's size without any.</summary>
        FromCollider,
        /// <summary>A box turned with the entity.</summary>
        Box,
        /// <summary>An upright cylinder standing on its base.</summary>
        Cylinder,
    }

    /// <summary>
    /// Marks something that moves while the game plays and blocks agents: a door, a barricade, a cart.
    /// </summary>
    /// <remarks>
    /// While it moves, agents steer round it. Once it has stood still for <see cref="stillTime"/>, with
    /// <see cref="carveWhenStill"/>, the tiles under it are built again without it, so paths go round it; when it
    /// moves again, they are built back. The Nav Mesh Volume under it needs Runtime Updates set to Obstacles or
    /// Geometry for that; with Runtime Updates Off it is only steered round.
    /// </remarks>
    /// <example>
    /// <code>
    /// var obstacle = door.GetComponent&lt;NavObstacleComponent&gt;();
    /// obstacle.carveWhenStill = false; // let agents push through
    /// </code>
    /// </example>
    public class NavObstacleComponent : Component
    {
        /// <summary>What it blocks: the entity's colliders, a box or an upright cylinder.</summary>
        public NavObstacleShape shape
        {
            get { return (NavObstacleShape)internal_m2n_nav_obstacle_get_shape(owner); }
            set { internal_m2n_nav_obstacle_set_shape(owner, (int)value); }
        }

        /// <summary>Box and Cylinder: the shape's middle in the entity's space.</summary>
        public Vector3 center
        {
            get { return internal_m2n_nav_obstacle_get_center(owner); }
            set { internal_m2n_nav_obstacle_set_center(owner, value); }
        }

        /// <summary>Box and Cylinder: the shape's size in meters, scaled by the entity's scale. A cylinder's diameter
        /// is its size across x and its height its size along y.</summary>
        public Vector3 size
        {
            get { return internal_m2n_nav_obstacle_get_size(owner); }
            set { internal_m2n_nav_obstacle_set_size(owner, value); }
        }

        /// <summary>Whether it is cut out of the mesh once it has stood still for <see cref="stillTime"/>.</summary>
        public bool carveWhenStill
        {
            get { return internal_m2n_nav_obstacle_get_carve_when_still(owner); }
            set { internal_m2n_nav_obstacle_set_carve_when_still(owner, value); }
        }

        /// <summary>How long it stands still before it is cut out of the mesh, in seconds.</summary>
        public float stillTime
        {
            get { return internal_m2n_nav_obstacle_get_still_time(owner); }
            set { internal_m2n_nav_obstacle_set_still_time(owner, value); }
        }

        /// <summary>Whether it is cut out of every tile under it now; while false, agents steer round it.</summary>
        public bool isCarved => internal_m2n_nav_obstacle_is_carved(owner);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_obstacle_get_shape(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_obstacle_set_shape(Entity eid, int value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_obstacle_get_center(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_obstacle_set_center(Entity eid, Vector3 value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_obstacle_get_size(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_obstacle_set_size(Entity eid, Vector3 value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_obstacle_get_carve_when_still(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_obstacle_set_carve_when_still(Entity eid, bool value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_obstacle_get_still_time(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_obstacle_set_still_time(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_obstacle_is_carved(Entity eid);
    }
}
