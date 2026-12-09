using System;
using System.Runtime.InteropServices;

namespace Unravel.Core
{
    /// <summary>
    /// A path over a navigation mesh: the corners to walk through in order, from the start to the end, and how far it
    /// got. Keep one and pass it to <see cref="Navigation.FindPath(Vector3, Vector3, NavPath, NavFilter)"/> to find
    /// paths without allocating.
    /// </summary>
    public sealed class NavPath
    {
        private Vector3[] cornerBuffer = Array.Empty<Vector3>();
        private int count;

        /// <summary>Whether the path reaches the target, ends short of it or was not found.</summary>
        public NavPathStatus status { get; private set; } = NavPathStatus.Failed;

        /// <summary>
        /// Why the path is partial or failed, as a sentence, such as "The target is on another island: the path ends at
        /// the nearest point the start connects to."; empty for a complete path.
        /// </summary>
        public string reason { get; private set; } = string.Empty;

        /// <summary>
        /// The corners, from the start to the end: straight lines join them over walkable ground. Valid until the path
        /// is filled again.
        /// </summary>
        public ReadOnlySpan<Vector3> corners => new ReadOnlySpan<Vector3>(cornerBuffer, 0, count);

        /// <summary>How many corners the path has.</summary>
        public int cornerCount => count;

        /// <summary>The length of the lines between the corners, in meters.</summary>
        public float length { get; private set; }

        /// <summary>What walking it costs: meters times the cost of each area walked.</summary>
        public float cost { get; private set; }

        /// <summary>How many mesh polygons the search looked at.</summary>
        public int polygonsExplored { get; private set; }

        /// <summary>Whether the path reaches the target.</summary>
        public bool isComplete => status == NavPathStatus.Complete;

        /// <summary>The corners in a new array.</summary>
        public Vector3[] GetCorners() => corners.ToArray();

        /// <summary>Reads the path the engine found last.</summary>
        internal void Fill(in Navigation.PathInfo info)
        {
            status = (NavPathStatus)info.status;
            length = info.length;
            cost = info.cost;
            polygonsExplored = info.polygonsExplored;
            if (cornerBuffer.Length < info.cornerCount)
            {
                cornerBuffer = new Vector3[Math.Max(info.cornerCount, cornerBuffer.Length * 2)];
            }
            count = info.cornerCount > 0 ? Navigation.CopyCorners(cornerBuffer) : 0;
            reason = info.hasReason != 0 ? Navigation.GetReason() : string.Empty;
        }

        /// <summary>Returns a string that describes the path.</summary>
        public override string ToString()
        {
            return reason.Length == 0
                ? $"NavPath({status}, {count} corners, {length:0.##} m)"
                : $"NavPath({status}, {count} corners, {length:0.##} m: {reason})";
        }
    }
}
