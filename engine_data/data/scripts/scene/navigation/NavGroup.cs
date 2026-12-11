using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Unravel.Core
{
    /// <summary>
    /// A horde: agents with no entity that walk in the same crowd as every <see cref="NavAgentComponent"/>, for packs of
    /// hundreds or thousands that a script draws itself (instanced meshes, particles).
    /// </summary>
    /// <remarks>
    /// Each member has a number from 0 below <see cref="capacity"/>; a new member takes the lowest free one, so
    /// <see cref="GetPositions"/> fills a packed array. Members of one group that follow one target share one search,
    /// so a pack costs about what one agent does. Play's end drops every group: a group made in one play does nothing
    /// in the next. Commands outside play do nothing.
    /// </remarks>
    /// <example>
    /// <code>
    /// var pack = new NavGroup("Small", capacity: 2000) { speed = 4.0f };
    /// for (int i = 0; i &lt; 500; ++i) pack.Add(spawn + Random.insideUnitSphere * 5.0f);
    /// pack.Follow(hero.owner);
    /// int count = pack.GetPositions(positions);
    /// </code>
    /// </example>
    public sealed class NavGroup : IDisposable
    {
        private uint id;
        private float radiusValue = 0.4f;
        private float speedValue = 3.5f;
        private float accelerationValue = 20.0f;
        private float stopDistanceValue = 0.1f;
        private bool avoidanceValue = true;
        private NavAgentPriority priorityValue = NavAgentPriority.Normal;
        private bool canBePushedValue = true;

        /// <summary>A group of at most <paramref name="capacity"/> members of the project's first agent type.</summary>
        public NavGroup(int capacity) : this(0, capacity)
        {
        }

        /// <summary>A group of at most <paramref name="capacity"/> members of the agent type named <paramref name="agentType"/>.</summary>
        /// <exception cref="ArgumentException">The project has no agent type of that name.</exception>
        public NavGroup(string agentType, int capacity)
            : this(FindAgentType(agentType), capacity)
        {
        }

        private NavGroup(int agentTypeIndex, int capacity)
        {
            if (capacity < 0)
            {
                throw new ArgumentOutOfRangeException(nameof(capacity), "A capacity is a number of at least 0.");
            }
            this.agentTypeIndex = agentTypeIndex;
            this.capacity = capacity;
            id = internal_m2n_nav_group_create(agentTypeIndex, capacity);
        }

        /// <summary>The agent type whose navigation mesh the members walk.</summary>
        public int agentTypeIndex { get; }

        /// <summary>The most members the group holds.</summary>
        public int capacity { get; }

        /// <summary>How many members the group has.</summary>
        public int count => internal_m2n_nav_group_get_count(id);

        /// <summary>The space each member keeps from other agents, in meters.</summary>
        public float radius { get => radiusValue; set { radiusValue = value; SendParams(); } }

        /// <summary>The speed the members walk at, in meters per second.</summary>
        public float speed { get => speedValue; set { speedValue = value; SendParams(); } }

        /// <summary>How fast the members speed up and slow down, in meters per second per second.</summary>
        public float acceleration { get => accelerationValue; set { accelerationValue = value; SendParams(); } }

        /// <summary>How near its destination a member stops, in meters.</summary>
        public float stopDistance { get => stopDistanceValue; set { stopDistanceValue = value; SendParams(); } }

        /// <summary>Whether the members steer around other agents.</summary>
        public bool avoidance { get => avoidanceValue; set { avoidanceValue = value; SendParams(); } }

        /// <summary>How much the members give way to other agents.</summary>
        public NavAgentPriority priority { get => priorityValue; set { priorityValue = value; SendParams(); } }

        /// <summary>Whether agents that bump into a member push it aside.</summary>
        public bool canBePushed { get => canBePushedValue; set { canBePushedValue = value; SendParams(); } }

        /// <summary>Adds a member at <paramref name="position"/>; returns its number, or -1 when the group is full.</summary>
        public int Add(Vector3 position) => internal_m2n_nav_group_add(id, position);

        /// <summary>Removes member <paramref name="member"/>; its number is free for the next member.</summary>
        public void Remove(int member) => internal_m2n_nav_group_remove(id, member);

        /// <summary>Whether <paramref name="member"/> is a member of the group.</summary>
        public bool IsAlive(int member) => internal_m2n_nav_group_is_alive(id, member);

        /// <summary>Sends every member to <paramref name="point"/>.</summary>
        /// <returns>False, and nothing changes, when no mesh of the group's agent type is near the point.</returns>
        public bool SetDestination(Vector3 point) => internal_m2n_nav_group_set_destination(id, -1, point);

        /// <summary>Sends member <paramref name="member"/> to <paramref name="point"/>.</summary>
        /// <returns>False, and nothing changes, when no mesh of the group's agent type is near the point.</returns>
        public bool SetDestination(int member, Vector3 point) => internal_m2n_nav_group_set_destination(id, member, point);

        /// <summary>
        /// Every member walks after <paramref name="target"/> and stops within <paramref name="stopDistance"/> meters
        /// of it. The members share one search.
        /// </summary>
        public void Follow(Entity target, float stopDistance = 1.5f) => internal_m2n_nav_group_follow(id, -1, target, stopDistance);

        /// <summary>Member <paramref name="member"/> walks after <paramref name="target"/>.</summary>
        public void Follow(int member, Entity target, float stopDistance = 1.5f) => internal_m2n_nav_group_follow(id, member, target, stopDistance);

        /// <summary>Every member stops walking.</summary>
        public void Stop() => internal_m2n_nav_group_stop(id, -1);

        /// <summary>Member <paramref name="member"/> stops walking.</summary>
        public void Stop(int member) => internal_m2n_nav_group_stop(id, member);

        /// <summary>Moves member <paramref name="member"/> to <paramref name="point"/> at once, keeping its destination.</summary>
        /// <returns>False, and the member stays, when no navigation mesh is near the point.</returns>
        public bool Warp(int member, Vector3 point) => internal_m2n_nav_group_warp(id, member, point);

        /// <summary>Shoves member <paramref name="member"/> by <paramref name="displacement"/> in the next step: a knock-back.</summary>
        public void Push(int member, Vector3 displacement) => internal_m2n_nav_group_push(id, member, displacement);

        /// <summary>What member <paramref name="member"/>'s walk is doing.</summary>
        public NavAgentStatus GetStatus(int member) => (NavAgentStatus)internal_m2n_nav_group_get_status(id, member);

        /// <summary>Where member <paramref name="member"/> stands.</summary>
        public Vector3 GetPosition(int member) => internal_m2n_nav_group_get_position(id, member);

        /// <summary>
        /// Writes each member's position at its number into <paramref name="positions"/>; numbers not in use are left
        /// as they are.
        /// </summary>
        /// <returns>The highest member number in use plus one, at most the span's length.</returns>
        public int GetPositions(Span<Vector3> positions)
        {
            return positions.Length == 0 ? 0 : internal_m2n_nav_group_copy_positions(id, ref MemoryMarshal.GetReference(positions), positions.Length);
        }

        /// <summary>Writes each member's velocity at its number into <paramref name="velocities"/>, like <see cref="GetPositions"/>.</summary>
        public int GetVelocities(Span<Vector3> velocities)
        {
            return velocities.Length == 0 ? 0 : internal_m2n_nav_group_copy_velocities(id, ref MemoryMarshal.GetReference(velocities), velocities.Length);
        }

        /// <summary>
        /// Where member <paramref name="member"/> is in crossing a link: its phase, traversal, progress and duration;
        /// phase <see cref="NavLinkPhase.None"/> when it is on no link.
        /// </summary>
        public NavLinkState GetLinkState(int member)
        {
            internal_m2n_nav_group_get_link_state(id, member, out NavLinkState state);
            return state;
        }

        /// <summary>
        /// Writes where each member is in crossing a link at its number into <paramref name="states"/>, like
        /// <see cref="GetPositions"/>: a horde drawn with instanced meshes picks each member's pose from it.
        /// </summary>
        /// <returns>The highest member number in use plus one, at most the span's length.</returns>
        public int GetLinkStates(Span<NavLinkState> states)
        {
            return states.Length == 0 ? 0 : internal_m2n_nav_group_copy_link_states(id, ref MemoryMarshal.GetReference(states), states.Length);
        }

        /// <summary>
        /// Ends the <see cref="NavLinkTraversal.Custom"/> link member <paramref name="member"/> is on: it goes on from
        /// the link's end at the next step. Called before it reaches the start, it crosses without waiting.
        /// </summary>
        /// <returns>False when the member is on no Custom link, or it was completed already.</returns>
        public bool CompleteLink(int member) => internal_m2n_nav_group_complete_link(id, member);

        /// <summary>
        /// Gives every member <paramref name="filter"/>'s excluded areas and area costs; the agent type stays the
        /// group's.
        /// </summary>
        public void SetFilter(NavFilter filter)
        {
            filter ??= NavFilter.Default;
            internal_m2n_nav_group_set_filter(id, filter.excludedAreas, ref filter.costs[0]);
        }

        /// <summary>Removes the group and its members.</summary>
        public void Dispose()
        {
            if (id != 0)
            {
                internal_m2n_nav_group_destroy(id);
                id = 0;
            }
        }

        private void SendParams()
        {
            internal_m2n_nav_group_set_params(id, radiusValue, speedValue, accelerationValue, stopDistanceValue,
                                              avoidanceValue, (int)priorityValue, canBePushedValue);
        }

        private static int FindAgentType(string agentType)
        {
            int index = Navigation.internal_m2n_navigation_find_agent_type(agentType ?? string.Empty);
            if (index < 0)
            {
                throw new ArgumentException($"The project has no agent type named \"{agentType}\".", nameof(agentType));
            }
            return index;
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_nav_group_create(int agentType, int capacity);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_destroy(uint group);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_group_add(uint group, Vector3 position);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_remove(uint group, int member);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_group_get_count(uint group);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_group_is_alive(uint group, int member);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_set_params(uint group, float radius, float speed, float acceleration, float stopDistance, bool avoidance, int priority, bool canBePushed);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_set_filter(uint group, uint excludedAreas, ref float costs);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_group_set_destination(uint group, int member, Vector3 point);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_follow(uint group, int member, Entity target, float stopDistance);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_stop(uint group, int member);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_group_warp(uint group, int member, Vector3 point);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_push(uint group, int member, Vector3 displacement);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_group_get_status(uint group, int member);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_group_get_position(uint group, int member);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_group_copy_positions(uint group, ref Vector3 positions, int capacity);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_group_copy_velocities(uint group, ref Vector3 velocities, int capacity);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_group_get_link_state(uint group, int member, out NavLinkState state);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_group_copy_link_states(uint group, ref NavLinkState states, int capacity);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_group_complete_link(uint group, int member);
    }
}
