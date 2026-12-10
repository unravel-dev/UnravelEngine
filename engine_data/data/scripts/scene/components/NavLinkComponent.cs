using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Joins two places of the navigation mesh that walking does not: a gap to jump, a ledge to drop off, a ladder, a
    /// door, a teleporter.
    /// </summary>
    /// <remarks>
    /// The tile its start lies in adds it when it is built, so moving a link builds that tile again (in play, when
    /// the volume's Runtime Updates is on); its end lands in that tile or a neighbouring one. Turning
    /// <see cref="enabled"/> off and on changes the mesh in place, with no build. Agents that reach it cross it the
    /// way <see cref="traversal"/> says; at a <see cref="NavLinkTraversal.Custom"/> link the agent waits until its
    /// script calls <see cref="NavAgentComponent.CompleteLink"/>.
    /// </remarks>
    /// <example>
    /// <code>
    /// var link = gate.GetComponent&lt;NavLinkComponent&gt;();
    /// link.enabled = false; // the gate is locked
    /// </code>
    /// </example>
    public class NavLinkComponent : Component
    {
        /// <summary>Where the link starts, in the entity's space.</summary>
        public Vector3 start
        {
            get { return internal_m2n_nav_link_get_start(owner); }
            set { internal_m2n_nav_link_set_start(owner, value); }
        }

        /// <summary>Where the link ends, in the entity's space.</summary>
        public Vector3 end
        {
            get { return internal_m2n_nav_link_get_end(owner); }
            set { internal_m2n_nav_link_set_end(owner, value); }
        }

        /// <summary>How wide it is, in meters, across the way from start to end: 0 joins two points.</summary>
        public float width
        {
            get { return internal_m2n_nav_link_get_width(owner); }
            set { internal_m2n_nav_link_set_width(owner, value); }
        }

        /// <summary>Whether agents cross it from the end back to the start too.</summary>
        public bool twoWay
        {
            get { return internal_m2n_nav_link_get_two_way(owner); }
            set { internal_m2n_nav_link_set_two_way(owner, value); }
        }

        /// <summary>What an agent does on it.</summary>
        public NavLinkTraversal traversal
        {
            get { return (NavLinkTraversal)internal_m2n_nav_link_get_traversal(owner); }
            set { internal_m2n_nav_link_set_traversal(owner, (int)value); }
        }

        /// <summary>The project's area, by its place in the Navigation settings, whose cost crossing it costs.</summary>
        public int area
        {
            get { return internal_m2n_nav_link_get_area(owner); }
            set { internal_m2n_nav_link_set_area(owner, value); }
        }

        /// <summary>Whether agents may cross it. Changing it builds no tile.</summary>
        public bool enabled
        {
            get { return internal_m2n_nav_link_get_enabled(owner); }
            set { internal_m2n_nav_link_set_enabled(owner, value); }
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_link_get_start(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_start(Entity eid, Vector3 value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_link_get_end(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_end(Entity eid, Vector3 value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_link_get_width(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_width(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_link_get_two_way(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_two_way(Entity eid, bool value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_link_get_traversal(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_traversal(Entity eid, int value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_link_get_area(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_area(Entity eid, int value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_link_get_enabled(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_link_set_enabled(Entity eid, bool value);
    }
}
