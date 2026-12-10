using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;

namespace Unravel.Core
{
    /// <summary>
    /// Queries over the navigation meshes the Nav Mesh Volumes build: paths, points on the mesh, raycasts across it and
    /// whether one point can reach another.
    /// </summary>
    /// <remarks>
    /// Every query takes an optional <see cref="NavFilter"/>: the agent type whose mesh it reads (the project's first
    /// without one), the areas it keeps off and what each area costs. A point a little above the ground is on it: a
    /// path's ends snap onto the mesh within a meter across and an agent's height up or down, and a target farther off,
    /// within 8 meters, gives a partial path to the nearest point of the mesh.
    /// <para>
    /// A partial or failed path always says why in <see cref="NavPath.reason"/>. A target on another island, ground with
    /// no walkable way to the start, is known without a search: <see cref="IsReachable"/> answers at once, and the path
    /// ends at the nearest point the start connects to.
    /// </para>
    /// <para>
    /// The queries run on the main thread, where scripts run. <see cref="FindPathAsync"/> asks the engine for a path
    /// that a later frame answers, so a long search never holds up the script.
    /// </para>
    /// </remarks>
    public static class Navigation
    {
        /// <summary>
        /// Finds the point of the mesh nearest <paramref name="point"/>, within <paramref name="maxDistance"/> meters.
        /// </summary>
        /// <param name="point">The point to look around.</param>
        /// <param name="maxDistance">How far from the point the mesh may be.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>The point on the mesh, or null when none is that near.</returns>
        public static NavHit? SamplePosition(Vector3 point, float maxDistance = 2.0f, NavFilter filter = null)
        {
            filter ??= NavFilter.Default;
            if (internal_m2n_navigation_sample_position(out NavHit hit, point, maxDistance, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]))
            {
                return hit;
            }
            return null;
        }

        /// <summary>
        /// Finds a path from <paramref name="from"/> to <paramref name="to"/> in a new <see cref="NavPath"/>.
        /// </summary>
        /// <param name="from">Where the path starts.</param>
        /// <param name="to">Where it should end.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>The path: check <see cref="NavPath.status"/>, and <see cref="NavPath.reason"/> when it is not complete.</returns>
        public static NavPath FindPath(Vector3 from, Vector3 to, NavFilter filter = null)
        {
            var path = new NavPath();
            FindPath(from, to, path, filter);
            return path;
        }

        /// <summary>
        /// Finds a path from <paramref name="from"/> to <paramref name="to"/> into <paramref name="path"/>, which keeps
        /// its corners' room from one call to the next.
        /// </summary>
        /// <param name="from">Where the path starts.</param>
        /// <param name="to">Where it should end.</param>
        /// <param name="path">The path to fill.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>True when the path reaches the target.</returns>
        public static bool FindPath(Vector3 from, Vector3 to, NavPath path, NavFilter filter = null)
        {
            if (path == null)
            {
                throw new ArgumentNullException(nameof(path));
            }
            filter ??= NavFilter.Default;
            bool complete = internal_m2n_navigation_find_path(out PathInfo info, from, to, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]);
            path.Fill(info);
            return complete;
        }

        /// <summary>
        /// Asks for a path from <paramref name="from"/> to <paramref name="to"/>, which the engine finds between frames
        /// beside the other requests, and waits for it without holding up the script.
        /// </summary>
        /// <param name="from">Where the path starts.</param>
        /// <param name="to">Where it should end.</param>
        /// <param name="cancellationToken">Drops the request. Without one the request is dropped when play stops.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>The path: check <see cref="NavPath.status"/>, and <see cref="NavPath.reason"/> when it is not complete.</returns>
        public static async Task<NavPath> FindPathAsync(Vector3 from, Vector3 to, CancellationToken cancellationToken = default, NavFilter filter = null)
        {
            filter ??= NavFilter.Default;
            CancellationToken token = cancellationToken.CanBeCanceled ? cancellationToken : Application.exitCancellationToken;
            uint request = internal_m2n_navigation_request_path(from, to, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]);
            try
            {
                while (!internal_m2n_navigation_is_request_done(request))
                {
                    await Awaitable.NextFrameAsync(token);
                }
                var path = new NavPath();
                internal_m2n_navigation_take_request_path(request, out PathInfo info);
                path.Fill(info);
                return path;
            }
            finally
            {
                internal_m2n_navigation_forget_request(request);
            }
        }

        /// <summary>
        /// Builds every Nav Mesh Volume set to Bake In Game in the loaded scenes, from what they hold now: for a level
        /// made while the game runs. The tiles build on the worker threads, nearest the cameras first, and come into
        /// the mesh as they finish; the task ends once all of them are in.
        /// </summary>
        /// <remarks>
        /// A volume set to Bake In Game has no mesh until this is called, and builds again only when it is called
        /// again. Obstacles and areas change its tiles afterwards as they do any volume's, by its Runtime Updates.
        /// While a <see cref="NavBuildAroundComponent"/> is active, the volumes keep only the tiles around those
        /// entities built, without this call, and this call builds and waits for the tiles wanted now.
        /// </remarks>
        /// <param name="cancellationToken">Stops waiting; the tiles still build. Without one, waiting stops when play
        /// stops.</param>
        /// <example>
        /// <code>
        /// generator.PlaceRooms();
        /// await Navigation.BuildAsync(token);
        /// SpawnEnemies();
        /// </code>
        /// </example>
        public static async Task BuildAsync(CancellationToken cancellationToken = default)
        {
            CancellationToken token = cancellationToken.CanBeCanceled ? cancellationToken : Application.exitCancellationToken;
            uint build = internal_m2n_navigation_request_build();
            while (!internal_m2n_navigation_is_build_done(build))
            {
                await Awaitable.NextFrameAsync(token);
            }
        }

        /// <summary>
        /// Walks a straight line across the mesh from <paramref name="from"/> toward <paramref name="to"/> and finds
        /// where an edge of the mesh, such as a wall, stops it. The line follows the ground up and down.
        /// </summary>
        /// <param name="from">Where the line starts; a point off the mesh is stopped where it starts.</param>
        /// <param name="to">Where it should end.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>Where the line was stopped, or null when it reaches <paramref name="to"/>.</returns>
        public static NavHit? Raycast(Vector3 from, Vector3 to, NavFilter filter = null)
        {
            filter ??= NavFilter.Default;
            if (internal_m2n_navigation_raycast(out NavHit hit, from, to, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]))
            {
                return hit;
            }
            return null;
        }

        /// <summary>
        /// Whether a path leads from <paramref name="from"/> all the way to <paramref name="to"/>. A target on another
        /// island is answered without a search.
        /// </summary>
        /// <param name="from">Where the path would start.</param>
        /// <param name="to">Where it should end.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        public static bool IsReachable(Vector3 from, Vector3 to, NavFilter filter = null)
        {
            filter ??= NavFilter.Default;
            return internal_m2n_navigation_is_reachable(from, to, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]);
        }

        /// <summary>
        /// A random point of the mesh within <paramref name="radius"/> meters of <paramref name="center"/> across, on
        /// the island under the center: every square meter of it is as likely as another.
        /// </summary>
        /// <param name="center">The middle of the circle; it must be on or near the mesh.</param>
        /// <param name="radius">The circle's radius.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>The point, or null when the center is not near the mesh.</returns>
        public static Vector3? RandomPoint(Vector3 center, float radius, NavFilter filter = null)
        {
            filter ??= NavFilter.Default;
            if (internal_m2n_navigation_random_point(out NavHit hit, center, radius, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]))
            {
                return hit.position;
            }
            return null;
        }

        /// <summary>
        /// The edge of the mesh nearest <paramref name="point"/>, such as the foot of a wall or a cliff's rim, within
        /// <paramref name="maxDistance"/> meters.
        /// </summary>
        /// <param name="point">The point on the mesh to look around.</param>
        /// <param name="maxDistance">How far the edge may be.</param>
        /// <param name="filter">The agent type and areas; null for the project's first agent type.</param>
        /// <returns>The nearest point of the edge, with its normal pointing away from it, or null when none is that near.</returns>
        public static NavHit? FindNearestEdge(Vector3 point, float maxDistance, NavFilter filter = null)
        {
            filter ??= NavFilter.Default;
            if (internal_m2n_navigation_find_nearest_edge(out NavHit hit, point, maxDistance, filter.agentTypeIndex, filter.excludedAreas, ref filter.costs[0]))
            {
                return hit;
            }
            return null;
        }

        /// <summary>A path's fields apart from its corners and reason: nav_path_info in the native bindings.</summary>
        [StructLayout(LayoutKind.Sequential)]
        internal struct PathInfo
        {
            public int status;
            public int cornerCount;
            public float length;
            public float cost;
            public int polygonsExplored;
            public int hasReason;
        }

        /// <summary>Copies the corners of the path found last into <paramref name="buffer"/>.</summary>
        internal static int CopyCorners(Vector3[] buffer)
        {
            return buffer.Length == 0 ? 0 : internal_m2n_navigation_copy_path_corners(ref buffer[0], buffer.Length);
        }

        /// <summary>The reason of the path found last.</summary>
        internal static string GetReason() => internal_m2n_navigation_get_path_reason();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_sample_position(out NavHit hit, Vector3 point, float maxDistance, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_find_path(out PathInfo info, Vector3 from, Vector3 to, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_navigation_copy_path_corners(ref Vector3 corners, int capacity);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_navigation_get_path_reason();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_raycast(out NavHit hit, Vector3 from, Vector3 to, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_is_reachable(Vector3 from, Vector3 to, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_random_point(out NavHit hit, Vector3 center, float radius, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_find_nearest_edge(out NavHit hit, Vector3 point, float maxDistance, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int internal_m2n_navigation_find_agent_type(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string internal_m2n_navigation_get_agent_type_name(int index);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int internal_m2n_navigation_find_area(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string internal_m2n_navigation_get_area_name(int index);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_navigation_request_path(Vector3 from, Vector3 to, int agentType, uint excludedAreas, ref float costs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_is_request_done(uint request);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_take_request_path(uint request, out PathInfo info);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_navigation_forget_request(uint request);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_navigation_request_build();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_navigation_is_build_done(uint build);
    }
}
