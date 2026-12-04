using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Unravel.Core
{
    /// <summary>
    /// The space <see cref="FoliageComponent.FindInstances"/> looks in around its center.
    /// </summary>
    public enum FoliageQueryShape
    {
        /// <summary>Within the radius of the center.</summary>
        Sphere = 0,

        /// <summary>Within the radius of the center across x and z, at any height: the plants under or above a point.</summary>
        Column = 1,
    }

    /// <summary>
    /// A plant of a <see cref="FoliageComponent"/>, in world space.
    /// </summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct FoliageInstance
    {
        /// <summary>The plant's id: what <see cref="FoliageComponent.HideInstance"/> takes.</summary>
        public uint id;

        /// <summary>
        /// The plant's type, counted from 0 in the component's Types: <see cref="FoliageComponent.GetTypeName"/> names it.
        /// </summary>
        public int type;

        /// <summary>Where the plant stands, in world space.</summary>
        public Vector3 position;

        /// <summary>The plant's turn in world space: an object spawned with it stands as the plant does.</summary>
        public Quaternion rotation;

        /// <summary>The plant's up axis, in world space.</summary>
        public Vector3 up;

        /// <summary>The plant's turn about its up axis, in radians.</summary>
        public float yaw;

        /// <summary>The plant's uniform scale, in world space.</summary>
        public float scale;
    }

    /// <summary>
    /// Many plants and rocks drawn without an entity each: the instances of a palette of Foliage Types that the editor's
    /// foliage tool paints and its placement rules generate.
    /// </summary>
    /// <remarks>
    /// A game reads the plants it needs (a tree to fell, the rocks near a player) with <see cref="FindInstances"/> and
    /// hides one with <see cref="HideInstance"/>. The plants themselves are edited in the editor only. A hidden plant
    /// stays hidden until play stops in the editor, and in a game until the scene loads again.
    /// The grass and other plants an Around Camera rule grows are not instances and are not found.
    /// While the physics runs, the plants of a type whose Collision makes them collide (Auto does for trees, rocks, stumps
    /// and logs, and Trunk and Convex always do) collide near bodies, characters and falling ragdolls, unless
    /// <see cref="plantsCollide"/> is off. A ray or a cast that hits one reports this component's entity, and
    /// <see cref="FindInstances"/> around the hit point finds the plant. As with a terrain, a body that touches a plant
    /// raises no collision callback. A ray cast far from every body passes through the plants; to test a line of sight
    /// across a forest, read the plants along it with <see cref="FindInstances"/>.
    /// </remarks>
    public class FoliageComponent : Component
    {
        /// <summary>
        /// The plants within <paramref name="radius"/> metres of <paramref name="center"/>, nearest first. Hidden plants
        /// and the plants that <see cref="densityScale"/> and the project's foliage density thin are left out, as the
        /// draw leaves them out. Only the cells the radius reaches are read.
        /// </summary>
        /// <param name="center">A world position.</param>
        /// <param name="radius">Metres from the center. <c>float.PositiveInfinity</c> reaches every plant, and a radius
        /// below 0 finds none.</param>
        /// <param name="limit">The most plants returned: the nearest ones.</param>
        /// <param name="type">The one type looked for, counted from 0 in the component's Types (see
        /// <see cref="FindType"/>), or -1 for every type.</param>
        /// <param name="shape">Whether the radius is measured in three dimensions or across x and z only.</param>
        /// <returns>The plants found. The array is empty until <see cref="isLoaded"/>.</returns>
        public FoliageInstance[] FindInstances(Vector3 center, float radius, int limit = 256, int type = -1,
                                               FoliageQueryShape shape = FoliageQueryShape.Sphere)
        {
            return internal_m2n_foliage_find_instances(owner, center, radius, limit, type, (int)shape).ToStructArray<FoliageInstance>();
        }

        /// <summary>
        /// Hides a plant (a felled tree, a picked flower): it is drawn no more, casts no shadow and is not found, and from the
        /// next frame it collides no more. It stays hidden until play stops in the editor, and in a game until the scene
        /// loads again.
        /// </summary>
        /// <param name="id">The plant's <see cref="FoliageInstance.id"/>.</param>
        public void HideInstance(uint id)
        {
            internal_m2n_foliage_hide_instance(owner, id);
        }

        /// <summary>Shows a plant <see cref="HideInstance"/> hid.</summary>
        /// <param name="id">The plant's <see cref="FoliageInstance.id"/>.</param>
        public void ShowInstance(uint id)
        {
            internal_m2n_foliage_show_instance(owner, id);
        }

        /// <summary>Whether <see cref="HideInstance"/> hid a plant.</summary>
        /// <param name="id">The plant's <see cref="FoliageInstance.id"/>.</param>
        /// <returns>True while the plant is hidden.</returns>
        public bool IsHidden(uint id)
        {
            return internal_m2n_foliage_is_hidden(owner, id);
        }

        /// <summary>The name of a type of the palette: its Foliage Type asset's file name, such as "fir_01".</summary>
        /// <param name="index">The type, counted from 0 in the component's Types.</param>
        /// <returns>The name, or an empty string for an index outside the palette.</returns>
        public string GetTypeName(int index)
        {
            return internal_m2n_foliage_get_type_name(owner, index);
        }

        /// <summary>The palette index of the type named <paramref name="name"/>, for <see cref="FindInstances"/>.</summary>
        /// <param name="name">A Foliage Type asset's file name, such as "fir_01".</param>
        /// <returns>The index, or -1 when no type of the palette has that name.</returns>
        public int FindType(string name)
        {
            int count = typeCount;
            for(int index = 0; index < count; ++index)
            {
                if(GetTypeName(index) == name)
                {
                    return index;
                }
            }
            return -1;
        }

        /// <summary>
        /// Whether the placed plants can be read: <see cref="FindInstances"/> finds nothing and
        /// <see cref="instanceCount"/> is 0 until then. A component with no placed plants is ready at once.
        /// </summary>
        public bool isLoaded => internal_m2n_foliage_is_loaded(owner);

        /// <summary>
        /// How many plants the component holds at the foliage Density Scale of the settings the game runs with
        /// (Graphics, Foliage), hidden ones and the ones <see cref="densityScale"/> thins out included: a build holds
        /// no others. A profile or a phone's browser with a lower density counts fewer than the editor at a higher
        /// one. At a density below the one the build was made with, the first read after the plants load counts them
        /// one by one. It is 0 until <see cref="isLoaded"/>.
        /// </summary>
        public int instanceCount => internal_m2n_foliage_get_instance_count(owner);

        /// <summary>How many Foliage Types the component's palette holds.</summary>
        public int typeCount => internal_m2n_foliage_get_type_count(owner);

        /// <summary>
        /// 0 to 1: the share of the plants drawn, times the project's foliage density. A lower density keeps exactly a
        /// part of the plants a higher one keeps, so thinning never moves a plant: a quality menu can lower it.
        /// </summary>
        public float densityScale
        {
            get => internal_m2n_foliage_get_density_scale(owner);
            set => internal_m2n_foliage_set_density_scale(owner, value);
        }

        /// <summary>
        /// Scales how far every type is drawn, times the project's foliage distance: 2 keeps each level of detail twice
        /// as far, 0.5 half as far.
        /// </summary>
        public float distanceScale
        {
            get => internal_m2n_foliage_get_distance_scale(owner);
            set => internal_m2n_foliage_set_distance_scale(owner, value);
        }

        /// <summary>Whether the plants cast shadows, where their types do.</summary>
        public bool castShadows
        {
            get => internal_m2n_foliage_get_casts_shadows(owner);
            set => internal_m2n_foliage_set_casts_shadows(owner, value);
        }

        /// <summary>
        /// Whether characters and bodies lay the plants over as they pass, as far as each type's Interaction says. Off,
        /// none of this component's plants lay over, and plants laid over stand straight at once.
        /// </summary>
        public bool bodiesBendPlants
        {
            get => internal_m2n_foliage_get_bodies_bend_plants(owner);
            set => internal_m2n_foliage_set_bodies_bend_plants(owner, value);
        }

        /// <summary>
        /// Whether the plants collide with bodies near them while the physics runs, as each type's Collision says. Off,
        /// from the next physics step none of this component's plants collide.
        /// </summary>
        public bool plantsCollide
        {
            get => internal_m2n_foliage_get_plants_collide(owner);
            set => internal_m2n_foliage_set_plants_collide(owner, value);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte[] internal_m2n_foliage_find_instances(Entity eid, Vector3 center, float radius, int limit, int type, int shape);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_foliage_is_loaded(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_foliage_get_type_name(Entity eid, int index);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_hide_instance(Entity eid, uint instance);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_show_instance(Entity eid, uint instance);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_foliage_is_hidden(Entity eid, uint instance);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_foliage_get_instance_count(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_foliage_get_type_count(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_foliage_get_density_scale(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_set_density_scale(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_foliage_get_distance_scale(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_set_distance_scale(Entity eid, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_foliage_get_casts_shadows(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_set_casts_shadows(Entity eid, bool value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_foliage_get_bodies_bend_plants(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_set_bodies_bend_plants(Entity eid, bool value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_foliage_get_plants_collide(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_foliage_set_plants_collide(Entity eid, bool value);
    }
}
