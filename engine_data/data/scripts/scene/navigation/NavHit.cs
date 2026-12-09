using System;
using System.Runtime.InteropServices;

namespace Unravel.Core
{
    /// <summary>
    /// A point of a navigation mesh that a query found: where it is, the ground's area there and the island it is on.
    /// </summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NavHit
    {
        /// <summary>The point on the mesh, in world space.</summary>
        public Vector3 position;

        /// <summary>
        /// For <see cref="Navigation.Raycast"/> and <see cref="Navigation.FindNearestEdge"/>, the direction away from
        /// the edge that was hit, across the ground; up for the other queries.
        /// </summary>
        public Vector3 normal;

        /// <summary>How far the query went to find the point, in meters.</summary>
        public float distance;

        /// <summary>The project's area of the ground at the point (<see cref="NavAreas"/>).</summary>
        public int area;

        /// <summary>
        /// The island the point is on, from 1, the largest first: points on different islands have no walkable way
        /// between them. 0 when the islands do not know the point yet.
        /// </summary>
        public uint island;

        /// <summary>The mesh polygon the point lies on. It stays valid until the tile it is in is built again.</summary>
        public ulong polygon;

        /// <summary>Returns a string that describes the hit.</summary>
        public override string ToString()
        {
            return $"NavHit(position: {position}, distance: {distance:0.###}, area: {area}, island: {island})";
        }
    }

    /// <summary>
    /// How far a <see cref="NavPath"/> got.
    /// </summary>
    public enum NavPathStatus
    {
        /// <summary>The path reaches the target.</summary>
        Complete,
        /// <summary>The path ends short of the target; <see cref="NavPath.reason"/> says why.</summary>
        Partial,
        /// <summary>No path was found; <see cref="NavPath.reason"/> says why.</summary>
        Failed,
    }
}
