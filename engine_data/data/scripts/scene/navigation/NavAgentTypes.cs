namespace Unravel.Core
{
    /// <summary>What an agent's walk is doing.</summary>
    public enum NavAgentStatus
    {
        /// <summary>No destination: it stands where it is.</summary>
        Idle,
        /// <summary>Its path is being searched: the crowd searches a few paths a frame.</summary>
        Waiting,
        /// <summary>It walks its path.</summary>
        Moving,
        /// <summary>
        /// It reached its destination, or the nearest point of the mesh to it when the path is partial. An agent that
        /// follows stays here while it is within its stop distance of the target.
        /// </summary>
        Arrived,
        /// <summary>No path leads to its destination: <see cref="NavAgentComponent.reason"/> says why.</summary>
        Failed,
        /// <summary>It has made almost no progress for three seconds while it should move.</summary>
        Stuck,
        /// <summary>
        /// It is more than its radius from the navigation mesh: it was pushed off, or placed where there is none.
        /// </summary>
        OffMesh,
        /// <summary>
        /// It crosses a link: it walks, jumps, drops or climbs across, or waits at a Custom link for its script
        /// (<see cref="NavAgentComponent.isWaitingAtLink"/>).
        /// </summary>
        OnLink,
    }

    /// <summary>What an agent does on a <see cref="NavLinkComponent"/>, between its ends.</summary>
    public enum NavLinkTraversal
    {
        /// <summary>Walks across, in a straight line.</summary>
        Walk,
        /// <summary>Jumps across, in an arc.</summary>
        Jump,
        /// <summary>Steps off and falls.</summary>
        Drop,
        /// <summary>Climbs at half its speed: a ladder or a wall.</summary>
        Climb,
        /// <summary>Is at the other end at once.</summary>
        Teleport,
        /// <summary>
        /// Stops at the start until its script calls <see cref="NavAgentComponent.CompleteLink"/>: a door that opens,
        /// a lever, a vault animation.
        /// </summary>
        Custom,
    }

    /// <summary>What moves a Nav Agent's entity.</summary>
    public enum NavMovedBy
    {
        /// <summary>The agent places the entity on the mesh and turns it the way it walks.</summary>
        Agent,
        /// <summary>
        /// The agent gives its velocity to the entity's character controller, which moves it with collisions and
        /// gravity, and follows where the controller went.
        /// </summary>
        CharacterController,
        /// <summary>
        /// A script or root motion moves the entity, reading <see cref="NavAgentComponent.desiredVelocity"/> and
        /// <see cref="NavAgentComponent.nextCorner"/>, and the agent follows where the entity went.
        /// </summary>
        Script,
    }

    /// <summary>How much an agent gives way to others: less to those of a lower priority.</summary>
    public enum NavAgentPriority
    {
        /// <summary>Gives way to agents of a higher priority more than they give way to it.</summary>
        Low,
        /// <summary>Two agents of this priority give way to each other alike.</summary>
        Normal,
        /// <summary>Agents of a lower priority give way to it more than it gives way to them.</summary>
        High,
        /// <summary>
        /// Every other agent gives way to it wholly, and its path searches run at once, outside the crowd's budget: for
        /// a hero the player clicks around.
        /// </summary>
        Highest,
    }

    /// <summary>How a walk that <see cref="NavAgentComponent.MoveToAsync"/> waited for ended.</summary>
    public enum NavMoveResult
    {
        /// <summary>The agent reached the destination.</summary>
        Arrived,
        /// <summary>
        /// The agent reached the point of the mesh nearest the destination: no path leads all the way.
        /// </summary>
        ReachedNearest,
        /// <summary>No path leads toward the destination, no mesh is near it, or the agent left the mesh.</summary>
        Failed,
        /// <summary>Another command (a destination, a follow or a stop) replaced the walk, or the agent was removed.</summary>
        Stopped,
        /// <summary>The agent stopped making progress.</summary>
        Stuck,
    }
}
