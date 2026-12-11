using System.Runtime.InteropServices;

namespace Unravel.Core
{
    /// <summary>Where an agent is in crossing a link.</summary>
    public enum NavLinkPhase
    {
        /// <summary>It is on no link.</summary>
        None,
        /// <summary>
        /// It took the link and walks the last stretch to its start from where it stood: the crowd takes a link once the
        /// agent is within about one and a half radii of it.
        /// </summary>
        Approaching,
        /// <summary>
        /// It stands at the start of a <see cref="NavLinkTraversal.Custom"/> link until its script calls
        /// <see cref="NavAgentComponent.CompleteLink"/> or <see cref="NavGroup.CompleteLink"/>.
        /// </summary>
        Waiting,
        /// <summary>
        /// It left the start and crosses to the end: the moment a jump takes off, a climb begins or a drop steps off.
        /// </summary>
        Crossing,
    }

    /// <summary>
    /// Where a <see cref="NavGroup"/> member is in crossing a link: what <see cref="NavGroup.GetLinkState"/> and
    /// <see cref="NavGroup.GetLinkStates"/> read.
    /// </summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NavLinkState
    {
        /// <summary>Where it is in crossing; <see cref="NavLinkPhase.None"/> when it is on no link.</summary>
        public NavLinkPhase phase;

        /// <summary>What it does on the link.</summary>
        public NavLinkTraversal traversal;

        /// <summary>How far across it is, from 0 at the start to 1 at the end; 0 until it crosses.</summary>
        public float progress;

        /// <summary>
        /// The seconds the crossing takes, from its speed and what the link asks of it; 0 for a link crossed at once
        /// (Teleport, Custom).
        /// </summary>
        public float duration;

        /// <summary>Where the link starts, in world space.</summary>
        public Vector3 start;

        /// <summary>Where the link ends, in world space.</summary>
        public Vector3 end;

        /// <summary>Returns a string that describes the state.</summary>
        public override string ToString()
        {
            return $"NavLinkState(phase: {phase}, traversal: {traversal}, progress: {progress:0.##}, " +
                   $"duration: {duration:0.##})";
        }
    }

    /// <summary>
    /// The next link on an agent's way, before it takes it: what <see cref="NavAgentComponent.linkAhead"/> reads.
    /// </summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NavLinkAhead
    {
        /// <summary>What the agent will do on the link.</summary>
        public NavLinkTraversal traversal;

        /// <summary>Where the link starts, in world space: where the agent takes it.</summary>
        public Vector3 start;

        /// <summary>Where the link ends, in world space: where the agent lands.</summary>
        public Vector3 end;

        /// <summary>How far the agent walks along its path to the link's start, in meters.</summary>
        public float distance;

        /// <summary>
        /// The entity of the <see cref="NavLinkComponent"/>; not valid for a link the agent type's Generate Links made.
        /// </summary>
        public Entity link;

        /// <summary>Returns a string that describes the link ahead.</summary>
        public override string ToString()
        {
            return $"NavLinkAhead(traversal: {traversal}, distance: {distance:0.##})";
        }
    }
}
