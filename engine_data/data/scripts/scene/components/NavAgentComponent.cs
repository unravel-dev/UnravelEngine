using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;

namespace Unravel.Core
{
    /// <summary>
    /// Walks its entity over the navigation mesh while the game plays: to a destination, after a target, around other
    /// agents and along walls.
    /// </summary>
    /// <remarks>
    /// Every Nav Agent is a member of one crowd with the members of every <see cref="NavGroup"/>, so they all steer
    /// around each other. The crowd steps after OnUpdate, so a destination set there is walked toward the same frame,
    /// and before OnLateUpdate, which sees where the agents went. Commands outside play do nothing.
    /// </remarks>
    /// <example>
    /// <code>
    /// var agent = owner.GetComponent&lt;NavAgentComponent&gt;();
    /// if (agent.SetDestination(clickPoint)) { ... }
    /// agent.Follow(hero.owner, 1.5f);
    /// NavMoveResult result = await agent.MoveToAsync(door, token);
    /// </code>
    /// </example>
    public class NavAgentComponent : Component
    {
        /// <summary>The agent type whose navigation mesh it walks, by its place in the project's Navigation settings.</summary>
        public int agentTypeIndex
        {
            get { return internal_m2n_nav_agent_get_agent_type(owner); }
            set { internal_m2n_nav_agent_set_agent_type(owner, value); }
        }

        /// <summary>The name of the agent type whose navigation mesh it walks.</summary>
        /// <exception cref="ArgumentException">The project has no agent type of that name.</exception>
        public string agentType
        {
            get { return Navigation.internal_m2n_navigation_get_agent_type_name(agentTypeIndex); }
            set
            {
                int index = Navigation.internal_m2n_navigation_find_agent_type(value ?? string.Empty);
                if (index < 0)
                {
                    throw new ArgumentException($"The project has no agent type named \"{value}\".", nameof(value));
                }
                agentTypeIndex = index;
            }
        }

        /// <summary>The space it keeps from other agents and from walls, in meters. The mesh keeps walls at the agent
        /// type's radius; a larger radius keeps the difference as the agent steers.</summary>
        public float radius
        {
            get { return internal_m2n_nav_agent_get_radius(owner); }
            set { internal_m2n_nav_agent_set_radius(owner, value); }
        }

        /// <summary>The speed it walks at, in meters per second.</summary>
        public float speed
        {
            get { return internal_m2n_nav_agent_get_speed(owner); }
            set { internal_m2n_nav_agent_set_speed(owner, value); }
        }

        /// <summary>How fast it speeds up and slows down, in meters per second per second.</summary>
        public float acceleration
        {
            get { return internal_m2n_nav_agent_get_acceleration(owner); }
            set { internal_m2n_nav_agent_set_acceleration(owner, value); }
        }

        /// <summary>How fast the entity turns to face where it walks, in degrees per second.</summary>
        public float turnSpeed
        {
            get { return internal_m2n_nav_agent_get_turn_speed(owner); }
            set { internal_m2n_nav_agent_set_turn_speed(owner, value); }
        }

        /// <summary>How near its destination it stops, in meters.</summary>
        public float stopDistance
        {
            get { return internal_m2n_nav_agent_get_stop_distance(owner); }
            set { internal_m2n_nav_agent_set_stop_distance(owner, value); }
        }

        /// <summary>What moves the entity: the agent, the entity's character controller, or a script.</summary>
        public NavMovedBy movedBy
        {
            get { return (NavMovedBy)internal_m2n_nav_agent_get_moved_by(owner); }
            set { internal_m2n_nav_agent_set_moved_by(owner, (int)value); }
        }

        /// <summary>Whether it steers around other agents. Other agents steer around it either way.</summary>
        public bool avoidance
        {
            get { return internal_m2n_nav_agent_get_avoidance(owner); }
            set { internal_m2n_nav_agent_set_avoidance(owner, value); }
        }

        /// <summary>How much it gives way to other agents.</summary>
        public NavAgentPriority priority
        {
            get { return (NavAgentPriority)internal_m2n_nav_agent_get_priority(owner); }
            set { internal_m2n_nav_agent_set_priority(owner, (int)value); }
        }

        /// <summary>Whether agents that bump into it push it aside.</summary>
        public bool canBePushed
        {
            get { return internal_m2n_nav_agent_get_can_be_pushed(owner); }
            set { internal_m2n_nav_agent_set_can_be_pushed(owner, value); }
        }

        /// <summary>What its walk is doing.</summary>
        public NavAgentStatus status => (NavAgentStatus)internal_m2n_nav_agent_get_status(owner);

        /// <summary>Whether its path reaches the destination, or ends at the nearest point of the mesh to it.</summary>
        public NavPathStatus pathStatus => (NavPathStatus)internal_m2n_nav_agent_get_path_status(owner);

        /// <summary>Why it failed, is stuck, is off the mesh or walks a partial path; empty otherwise.</summary>
        public string reason => internal_m2n_nav_agent_get_reason(owner);

        /// <summary>Whether it has a destination or a target to follow.</summary>
        public bool hasDestination => internal_m2n_nav_agent_get_has_destination(owner);

        /// <summary>The destination it walks to; the followed target's last place while it follows one.</summary>
        public Vector3 destination => internal_m2n_nav_agent_get_destination(owner);

        /// <summary>How far it still has to walk along its path, in meters.</summary>
        public float remainingDistance => internal_m2n_nav_agent_get_remaining_distance(owner);

        /// <summary>For how many seconds it has made almost no progress while it should move.</summary>
        public float stuckSeconds => internal_m2n_nav_agent_get_stuck_seconds(owner);

        /// <summary>The velocity it moved at in the last step, in meters per second.</summary>
        public Vector3 velocity => internal_m2n_nav_agent_get_velocity(owner);

        /// <summary>
        /// The velocity it would walk at, around other agents: what a script that moves the entity
        /// (<see cref="NavMovedBy.Script"/>) or an animation reads.
        /// </summary>
        public Vector3 desiredVelocity => internal_m2n_nav_agent_get_desired_velocity(owner);

        /// <summary>The next corner of its path it walks straight toward; its own place without one.</summary>
        public Vector3 nextCorner => internal_m2n_nav_agent_get_next_corner(owner);

        /// <summary>
        /// Whether it is on a link now (<see cref="NavAgentStatus.OnLink"/>): from the step it takes the link, a little
        /// before its start, until the step it lands. <see cref="linkPhase"/> says where it is in crossing.
        /// </summary>
        /// <remarks>
        /// While it crosses, the agent places its entity along the link. A script that animates the crossing moves a
        /// child (the model), not the entity: with <see cref="NavMovedBy.Agent"/>, an entity moved by anything else is
        /// warped to where it was put, which drops the link. To move the entity itself during a link, set
        /// <see cref="movedBy"/> to <see cref="NavMovedBy.Script"/> first.
        /// </remarks>
        /// <example>
        /// <code>
        /// // The model child's controller takes off as the crossing begins and follows its progress.
        /// bool crossing = agent.linkPhase == NavLinkPhase.Crossing;
        /// if (crossing &amp;&amp; !wasCrossing)
        /// {
        ///     model.CrossFade(agent.linkTraversal == NavLinkTraversal.Climb ? "Climb" : "Jump", 0.1f);
        /// }
        /// model.SetFloat("LinkProgress", agent.linkProgress);
        /// wasCrossing = crossing;
        /// </code>
        /// </example>
        public bool isOnLink => status == NavAgentStatus.OnLink;

        /// <summary>
        /// Where it is in crossing the link it is on: going to its start, waiting at a Custom link, or crossing;
        /// <see cref="NavLinkPhase.None"/> when it is on none.
        /// </summary>
        public NavLinkPhase linkPhase => (NavLinkPhase)internal_m2n_nav_agent_get_link_phase(owner);

        /// <summary>
        /// How far across the link it is, from 0 at the start to 1 at the end: the normalized time of a crossing's
        /// animation. 0 until it crosses and on no link.
        /// </summary>
        public float linkProgress => internal_m2n_nav_agent_get_link_progress(owner);

        /// <summary>
        /// The seconds crossing the link takes, from its speed and what the link asks of it: a jump or a drop is at
        /// least 0.35 s in the air, and a climb goes at half its speed. 0 for a link crossed at once (Teleport,
        /// Custom) and on no link.
        /// </summary>
        public float linkDuration => internal_m2n_nav_agent_get_link_duration(owner);

        /// <summary>
        /// The next link on its way while it walks, once the next corners of its path lead to it; null when none is
        /// that near or it is on a link. It turns into <see cref="isOnLink"/> about one and a half radii before the
        /// link's start: a character slows down or plays an anticipation as the distance shrinks.
        /// </summary>
        public NavLinkAhead? linkAhead
        {
            get
            {
                if (internal_m2n_nav_agent_get_link_ahead(owner, out NavLinkAhead ahead))
                {
                    return ahead;
                }
                return null;
            }
        }

        /// <summary>What it does on the link it crosses; <see cref="NavLinkTraversal.Walk"/> when it is on none.</summary>
        public NavLinkTraversal linkTraversal => (NavLinkTraversal)internal_m2n_nav_agent_get_link_traversal(owner);

        /// <summary>Where the link it crosses starts, in world space.</summary>
        public Vector3 linkStart => internal_m2n_nav_agent_get_link_start(owner);

        /// <summary>Where the link it crosses ends, in world space.</summary>
        public Vector3 linkEnd => internal_m2n_nav_agent_get_link_end(owner);

        /// <summary>
        /// The entity of the <see cref="NavLinkComponent"/> it crosses; not valid for a link the agent type's Generate
        /// Links made.
        /// </summary>
        public Entity link => internal_m2n_nav_agent_get_link_entity(owner);

        /// <summary>
        /// Whether it stands at the start of a <see cref="NavLinkTraversal.Custom"/> link, waiting for its script to
        /// play the crossing and call <see cref="CompleteLink"/>.
        /// </summary>
        public bool isWaitingAtLink => internal_m2n_nav_agent_is_waiting_at_link(owner);

        /// <summary>
        /// Ends the Custom link it waits at: it goes on from <see cref="linkEnd"/> at the next step. Call it once the
        /// crossing's animation is done.
        /// </summary>
        /// <example>
        /// <code>
        /// if (agent.isWaitingAtLink &amp;&amp; !opening) { opening = true; door.Open(() =&gt; agent.CompleteLink()); }
        /// </code>
        /// </example>
        /// <returns>False when it waits at no Custom link.</returns>
        public bool CompleteLink() => internal_m2n_nav_agent_complete_link(owner);

        /// <summary>The next few corners of its path into <paramref name="corners"/>; returns how many.</summary>
        public int GetCorners(Span<Vector3> corners)
        {
            return corners.Length == 0 ? 0 : internal_m2n_nav_agent_copy_corners(owner, ref MemoryMarshal.GetReference(corners), corners.Length);
        }

        /// <summary>
        /// Walks to <paramref name="point"/>. The path is searched within a few frames: <see cref="status"/> is
        /// <see cref="NavAgentStatus.Waiting"/> until then.
        /// </summary>
        /// <returns>False, and nothing changes, when no mesh of its agent type is near the point or the game is not running.</returns>
        public bool SetDestination(Vector3 point) => internal_m2n_nav_agent_set_destination(owner, point);

        /// <summary>
        /// Walks after <paramref name="target"/> and stops within <paramref name="stopDistance"/> meters of it, every
        /// frame until another command. Many agents that follow one target share one search.
        /// </summary>
        public void Follow(Entity target, float stopDistance = 1.5f) => internal_m2n_nav_agent_follow(owner, target, stopDistance);

        /// <summary>Stops walking: it slows down and stands.</summary>
        public void Stop() => internal_m2n_nav_agent_stop(owner);

        /// <summary>
        /// Moves the agent and its entity to <paramref name="point"/> at once, keeping its destination.
        /// </summary>
        /// <returns>False, and nothing moves, when no mesh of its agent type is near the point.</returns>
        public bool Warp(Vector3 point) => internal_m2n_nav_agent_warp(owner, point);

        /// <summary>
        /// Shoves the agent by <paramref name="displacement"/> in the next step, along the mesh: a knock-back.
        /// </summary>
        public void Push(Vector3 displacement) => internal_m2n_nav_agent_push(owner, displacement);

        /// <summary>
        /// Gives the agent <paramref name="filter"/>'s excluded areas and area costs; its agent type stays
        /// <see cref="agentType"/>. Kept until play ends.
        /// </summary>
        public void SetFilter(NavFilter filter)
        {
            filter ??= NavFilter.Default;
            internal_m2n_nav_agent_set_filter(owner, filter.excludedAreas, ref filter.costs[0]);
        }

        /// <summary>
        /// Walks to <paramref name="point"/> and waits until the walk ends: it arrives, reaches the nearest point it
        /// can, fails, leaves the mesh, gets stuck, or another command replaces it.
        /// </summary>
        /// <param name="point">Where to walk.</param>
        /// <param name="cancellationToken">Cancelling it stops the agent; play's end cancels the wait.</param>
        /// <returns>How the walk ended.</returns>
        public async Task<NavMoveResult> MoveToAsync(Vector3 point, CancellationToken cancellationToken = default)
        {
            if (!SetDestination(point))
            {
                return NavMoveResult.Failed;
            }
            Entity entity = owner;
            uint walk = internal_m2n_nav_agent_get_walk(entity);
            // Play's end ends the wait whether or not the caller gave a token of its own.
            using CancellationTokenSource linked = cancellationToken.CanBeCanceled
                ? CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, Application.exitCancellationToken)
                : null;
            CancellationToken token = linked != null ? linked.Token : Application.exitCancellationToken;
            try
            {
                while (true)
                {
                    await Awaitable.NextFrameAsync(token);
                    if (!entity.IsValid() || !entity.HasComponent<NavAgentComponent>() || internal_m2n_nav_agent_get_walk(entity) != walk)
                    {
                        return NavMoveResult.Stopped;
                    }
                    switch ((NavAgentStatus)internal_m2n_nav_agent_get_status(entity))
                    {
                        case NavAgentStatus.Arrived:
                            return (NavPathStatus)internal_m2n_nav_agent_get_path_status(entity) == NavPathStatus.Complete
                                ? NavMoveResult.Arrived
                                : NavMoveResult.ReachedNearest;
                        case NavAgentStatus.Failed:
                        case NavAgentStatus.OffMesh:
                            return NavMoveResult.Failed;
                        case NavAgentStatus.Stuck:
                            return NavMoveResult.Stuck;
                        case NavAgentStatus.Idle:
                            return NavMoveResult.Stopped;
                    }
                }
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
            {
                if (entity.IsValid() && entity.HasComponent<NavAgentComponent>() && internal_m2n_nav_agent_get_walk(entity) == walk)
                {
                    internal_m2n_nav_agent_stop(entity);
                }
                throw;
            }
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_agent_type(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_agent_type(Entity eid, int value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_radius(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_radius(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_speed(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_speed(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_acceleration(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_acceleration(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_turn_speed(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_turn_speed(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_stop_distance(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_stop_distance(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_moved_by(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_moved_by(Entity eid, int value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_get_avoidance(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_avoidance(Entity eid, bool value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_priority(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_priority(Entity eid, int value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_get_can_be_pushed(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_can_be_pushed(Entity eid, bool value);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_set_destination(Entity eid, Vector3 point);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_follow(Entity eid, Entity target, float stopDistance);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_stop(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_warp(Entity eid, Vector3 point);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_push(Entity eid, Vector3 displacement);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_nav_agent_set_filter(Entity eid, uint excludedAreas, ref float costs);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_status(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_path_status(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_nav_agent_get_reason(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_nav_agent_get_walk(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_get_has_destination(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_remaining_distance(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_stuck_seconds(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_agent_get_velocity(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_agent_get_desired_velocity(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_agent_get_next_corner(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_agent_get_destination(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_copy_corners(Entity eid, ref Vector3 corners, int capacity);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_link_traversal(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_agent_get_link_start(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Vector3 internal_m2n_nav_agent_get_link_end(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_is_waiting_at_link(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_nav_agent_get_link_phase(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_link_progress(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_nav_agent_get_link_duration(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_get_link_ahead(Entity eid, out NavLinkAhead ahead);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_nav_agent_get_link_entity(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_nav_agent_complete_link(Entity eid);
    }
}
