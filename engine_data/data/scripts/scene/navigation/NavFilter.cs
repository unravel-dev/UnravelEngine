using System;

namespace Unravel.Core
{
    /// <summary>
    /// What a navigation query searches with: the agent type whose mesh it reads, the areas it never walks and what each
    /// area costs, on top of the project's Navigation settings.
    /// </summary>
    /// <example>
    /// <code>
    /// var filter = new NavFilter("Large") { excludedAreas = NavAreas.Mask("Water") };
    /// filter.SetCost("Road", 0.5f);
    /// Navigation.FindPath(from, to, path, filter);
    /// </code>
    /// </example>
    public sealed class NavFilter
    {
        /// <summary>The most areas a project has.</summary>
        public const int MaxAreas = 32;

        internal readonly float[] costs = new float[MaxAreas];

        /// <summary>The filter of the project's first agent type, with the project's costs.</summary>
        public NavFilter()
        {
            Array.Fill(costs, -1.0f);
        }

        /// <summary>The filter of the agent type named <paramref name="agentType"/>, with the project's costs.</summary>
        /// <exception cref="ArgumentException">The project has no agent type of that name.</exception>
        public NavFilter(string agentType) : this()
        {
            agentTypeIndex = Navigation.internal_m2n_navigation_find_agent_type(agentType ?? string.Empty);
            if (agentTypeIndex < 0)
            {
                throw new ArgumentException($"The project has no agent type named \"{agentType}\".", nameof(agentType));
            }
        }

        /// <summary>The agent type's place in the project's Navigation settings.</summary>
        public int agentTypeIndex { get; private set; }

        /// <summary>The agent type's name.</summary>
        public string agentType => Navigation.internal_m2n_navigation_get_agent_type_name(agentTypeIndex);

        /// <summary>
        /// The areas the query never walks: bit i is the project's area i (<see cref="NavAreas.Mask"/>). Not Walkable
        /// is never walked whatever this holds.
        /// </summary>
        public uint excludedAreas { get; set; }

        /// <summary>
        /// Makes a meter of the area named <paramref name="area"/> cost <paramref name="cost"/> for this filter, in
        /// place of the project's cost; a path takes the cheapest way.
        /// </summary>
        /// <exception cref="ArgumentException">The project has no area of that name.</exception>
        public void SetCost(string area, float cost) => SetCost(NavAreas.IndexOf(area, nameof(area)), cost);

        /// <summary>Makes a meter of area <paramref name="area"/> cost <paramref name="cost"/> for this filter.</summary>
        /// <exception cref="ArgumentOutOfRangeException">The area is not between 0 and 31, or the cost is negative.</exception>
        public void SetCost(int area, float cost)
        {
            if (area < 0 || area >= MaxAreas)
            {
                throw new ArgumentOutOfRangeException(nameof(area), "An area is a number from 0 to 31.");
            }
            if (!(cost >= 0.0f) || float.IsInfinity(cost))
            {
                throw new ArgumentOutOfRangeException(nameof(cost), "A cost is a finite number of at least 0.");
            }
            costs[area] = cost;
        }

        /// <summary>Gives the area named <paramref name="area"/> the project's cost again.</summary>
        public void ResetCost(string area) => costs[NavAreas.IndexOf(area, nameof(area))] = -1.0f;

        /// <summary>The filter of the project's first agent type with its own costs: what a query without one uses.</summary>
        internal static readonly NavFilter Default = new NavFilter();
    }

    /// <summary>
    /// The project's areas, the kinds of ground of its Navigation settings, by name and number.
    /// </summary>
    public static class NavAreas
    {
        /// <summary>Ground walked at the plain cost.</summary>
        public const int Walkable = 0;

        /// <summary>Ground left out of the mesh: nothing walks there.</summary>
        public const int NotWalkable = 1;

        /// <summary>The area of jump and drop links.</summary>
        public const int Jump = 2;

        /// <summary>The number of the area named <paramref name="name"/>, or -1 when the project has none.</summary>
        public static int Find(string name) => Navigation.internal_m2n_navigation_find_area(name ?? string.Empty);

        /// <summary>The name of area <paramref name="area"/>, or an empty string when the project has none.</summary>
        public static string GetName(int area) => Navigation.internal_m2n_navigation_get_area_name(area);

        /// <summary>The mask of the areas named <paramref name="names"/>, for <see cref="NavFilter.excludedAreas"/>.</summary>
        /// <exception cref="ArgumentException">The project has no area of one of the names.</exception>
        public static uint Mask(params string[] names)
        {
            uint mask = 0;
            foreach (string name in names ?? Array.Empty<string>())
            {
                mask |= 1u << IndexOf(name, nameof(names));
            }
            return mask;
        }

        internal static int IndexOf(string name, string parameter)
        {
            int index = Find(name);
            if (index < 0)
            {
                throw new ArgumentException($"The project has no navigation area named \"{name}\".", parameter);
            }
            return index;
        }
    }
}
