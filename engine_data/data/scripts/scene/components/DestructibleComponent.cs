using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// What holds a destructible where it stands. Saved by value: new values go last.
    /// </summary>
    public enum DestructibleAnchors : byte
    {
        /// <summary>Nothing holds the object: it falls and tumbles as one body until it breaks (a vase, a crate).</summary>
        None = 0,
        /// <summary>The pieces at the bottom of the object hold where they stand, so a wall stands until what holds it up is broken.</summary>
        Bottom = 1,
        /// <summary>The pieces that touch static colliders or terrain hold where they stand, so a beam stays between the walls it rests on.</summary>
        StaticContact = 2,
    }

    /// <summary>
    /// Breaks the model on its entity into the pieces of a <see cref="Destructible"/> asset when it is hit hard enough.
    /// </summary>
    /// <remarks>
    /// Whole, the object costs what a static model costs: one body, the model drawn as it is. Hits, explosions and
    /// <see cref="ApplyDamage"/> damage the bonds between its pieces. Parts that lose their hold fall away as bodies of
    /// their own, raise <see cref="ScriptComponent.OnBreak"/> on the entity's scripts and are cleared once they come to
    /// rest. Breaking happens while playing only.
    /// </remarks>
    public class DestructibleComponent : Component
    {
        /// <summary>
        /// The pieces the object breaks into: a Destructible asset made from the model this entity draws. Null when none
        /// is set.
        /// </summary>
        public Destructible asset
        {
            get
            {
                var uid = internal_m2n_destructible_get_asset(owner);
                return uid == Guid.Empty ? null : new Destructible { uid = uid };
            }
            set => internal_m2n_destructible_set_asset(owner, value?.uid ?? Guid.Empty);
        }

        /// <summary>
        /// Kilograms of the whole object, shared among its pieces by their size. Values under 0.01 count as 0.01.
        /// </summary>
        public float mass
        {
            get => internal_m2n_destructible_get_mass(owner);
            set => internal_m2n_destructible_set_mass(owner, value);
        }

        /// <summary>
        /// Friction, bounce and <see cref="PhysicsMaterial.fractureStrength"/>: how much the bonds between pieces take
        /// before they break. Null when none is set, and the object then breaks at a fracture strength of 1000.
        /// </summary>
        public PhysicsMaterial material
        {
            get
            {
                var uid = internal_m2n_destructible_get_material(owner);
                return uid == Guid.Empty ? null : new PhysicsMaterial { uid = uid };
            }
            set => internal_m2n_destructible_set_material(owner, value?.uid ?? Guid.Empty);
        }

        /// <summary>
        /// What holds the object where it stands. Pieces that lose their way to a held piece fall away.
        /// </summary>
        public DestructibleAnchors anchors
        {
            get => (DestructibleAnchors)internal_m2n_destructible_get_anchors(owner);
            set => internal_m2n_destructible_set_anchors(owner, (byte)value);
        }

        /// <summary>
        /// With <see cref="DestructibleAnchors.Bottom"/> anchors: meters above the object's lowest point within which
        /// pieces hold. Negative values count as 0.
        /// </summary>
        public float anchorHeight
        {
            get => internal_m2n_destructible_get_anchor_height(owner);
            set => internal_m2n_destructible_set_anchor_height(owner, value);
        }

        /// <summary>
        /// Whether things that hit the object damage it, by their mass and speed. Off, only scripts and explosions break
        /// it.
        /// </summary>
        public bool impactDamage
        {
            get => internal_m2n_destructible_get_impact_damage(owner);
            set => internal_m2n_destructible_set_impact_damage(owner, value);
        }

        /// <summary>
        /// Seconds a broken-off part lies still before it shrinks away. 0 keeps resting parts. Negative values count as
        /// 0.
        /// </summary>
        public float debrisDelay
        {
            get => internal_m2n_destructible_get_debris_delay(owner);
            set => internal_m2n_destructible_set_debris_delay(owner, value);
        }

        /// <summary>
        /// Seconds after which a broken-off part shrinks away even if it still moves. 0 keeps it until it rests. Negative
        /// values count as 0.
        /// </summary>
        public float debrisLifetime
        {
            get => internal_m2n_destructible_get_debris_lifetime(owner);
            set => internal_m2n_destructible_set_debris_lifetime(owner, value);
        }

        /// <summary>
        /// Seconds a part that is cleared away takes to shrink to nothing. Negative values count as 0.
        /// </summary>
        public float debrisShrinkTime
        {
            get => internal_m2n_destructible_get_debris_shrink_time(owner);
            set => internal_m2n_destructible_set_debris_shrink_time(owner, value);
        }

        /// <summary>
        /// Cubic meters below which broken-off parts do not collide with each other, which keeps a pile of small pieces
        /// cheap. They still collide with everything else. Negative values count as 0.
        /// </summary>
        public float smallDebrisVolume
        {
            get => internal_m2n_destructible_get_small_debris_volume(owner);
            set => internal_m2n_destructible_set_small_debris_volume(owner, value);
        }

        /// <summary>
        /// Layers the pieces collide with (include filter).
        /// </summary>
        public LayerMask includeLayers
        {
            get => internal_m2n_destructible_get_include_layers(owner);
            set => internal_m2n_destructible_set_include_layers(owner, value);
        }

        /// <summary>
        /// Layers the pieces do not collide with, even when they are included (exclude filter).
        /// </summary>
        public LayerMask excludeLayers
        {
            get => internal_m2n_destructible_get_exclude_layers(owner);
            set => internal_m2n_destructible_set_exclude_layers(owner, value);
        }

        /// <summary>
        /// A prefab placed where a part breaks off, such as dust or a sound, scaled by the part's size in meters: a part
        /// 1 m across shows it as it was made. Null when none is set.
        /// </summary>
        public Prefab breakEffect
        {
            get
            {
                var uid = internal_m2n_destructible_get_break_effect(owner);
                return uid == Guid.Empty ? null : new Prefab { uid = uid };
            }
            set => internal_m2n_destructible_set_break_effect(owner, value?.uid ?? Guid.Empty);
        }

        /// <summary>
        /// Seconds a break effect stays before it is removed. 0 leaves it to remove itself. Negative values count as 0.
        /// </summary>
        public float breakEffectLifetime
        {
            get => internal_m2n_destructible_get_break_effect_lifetime(owner);
            set => internal_m2n_destructible_set_break_effect_lifetime(owner, value);
        }

        /// <summary>
        /// Kilograms a broken-off part needs to raise <see cref="ScriptComponent.OnBreak"/> and show the break effect.
        /// Negative values count as 0.
        /// </summary>
        public float breakEventMinMass
        {
            get => internal_m2n_destructible_get_break_event_min_mass(owner);
            set => internal_m2n_destructible_set_break_event_min_mass(owner, value);
        }

        /// <summary>
        /// Whether broken-off parts are shown between their last two physics steps every frame, so they move evenly at any
        /// frame rate.
        /// </summary>
        public bool interpolate
        {
            get => internal_m2n_destructible_get_interpolate(owner);
            set => internal_m2n_destructible_set_interpolate(owner, value);
        }

        /// <summary>
        /// Whether no bond between pieces has broken yet.
        /// </summary>
        public bool isIntact => internal_m2n_destructible_is_intact(owner);

        /// <summary>
        /// The share of the bonds between pieces that broke, from 0 to 1.
        /// </summary>
        public float brokenBondFraction => internal_m2n_destructible_get_broken_bond_fraction(owner);

        /// <summary>
        /// The number of pieces the asset holds, 0 while it is not loaded.
        /// </summary>
        public int pieceCount => internal_m2n_destructible_get_piece_count(owner);

        /// <summary>
        /// The number of pieces in the parts that broke off the object and have not been cleared away yet.
        /// </summary>
        public int detachedPieceCount => internal_m2n_destructible_get_detached_piece_count(owner);

        /// <summary>
        /// Damages the object at a world point with an impulse, spread over the bonds within <paramref name="radius"/>.
        /// The damage applies at the next physics step, and only while playing: a call in edit mode does nothing.
        /// </summary>
        /// <param name="point">The world position the damage comes from.</param>
        /// <param name="impulse">The impulse in newton seconds. 0 or less does nothing.</param>
        /// <param name="radius">Meters around <paramref name="point"/> whose bonds take the damage. 0 reaches the bonds
        /// of the piece nearest the point.</param>
        public void ApplyDamage(Vector3 point, float impulse, float radius = 0.0f)
        {
            internal_m2n_destructible_apply_damage(owner, point, impulse, radius);
        }

        /// <summary>
        /// Damages the object at a world point with an impulse, spread over the bonds within <paramref name="radius"/>,
        /// and throws the parts it breaks off with <paramref name="push"/>: a hit from a script that should knock pieces
        /// away. The damage applies at the next physics step, and only while playing: a call in edit mode does nothing.
        /// </summary>
        /// <param name="point">The world position the damage comes from.</param>
        /// <param name="impulse">The impulse in newton seconds that breaks bonds. 0 or less does nothing.</param>
        /// <param name="radius">Meters around <paramref name="point"/> whose bonds take the damage. 0 reaches the bonds
        /// of the piece nearest the point.</param>
        /// <param name="push">The impulse in newton seconds, in world space, that throws the parts the damage breaks
        /// off. Of a held object, the parts that break off near the point share it, the nearer the more, and keep the
        /// share that leads where nothing stands, so a brick pushed at a slant leaves through the wall's face instead of
        /// wedging against the bricks beside it; the parts of a moving object share it with what is left of the
        /// object.</param>
        public void ApplyDamage(Vector3 point, float impulse, float radius, Vector3 push)
        {
            internal_m2n_destructible_apply_damage_with_push(owner, point, impulse, radius, push);
        }

        /// <summary>
        /// Damages the object with an impulse per area, as an explosion does: less with distance from
        /// <paramref name="point"/>, up to <paramref name="radius"/>. The parts it breaks off fly away from the point, as
        /// from a blast. The damage applies at the next physics step, and only while playing: a call in edit mode does
        /// nothing.
        /// </summary>
        /// <param name="point">The world position the damage comes from.</param>
        /// <param name="impulsePerArea">The impulse in newton seconds per square meter of the face between two pieces. 0
        /// or less does nothing.</param>
        /// <param name="radius">Meters around <paramref name="point"/> whose bonds take the damage. 0 reaches the bonds
        /// of the piece nearest the point.</param>
        public void ApplyDamagePerArea(Vector3 point, float impulsePerArea, float radius)
        {
            internal_m2n_destructible_apply_damage_per_area(owner, point, impulsePerArea, radius);
        }

        /// <summary>
        /// Breaks every bond at the next physics step, and the pieces fall apart, pushed gently away from the object's
        /// middle. Only while playing: a call in edit mode does nothing.
        /// </summary>
        public void Shatter()
        {
            internal_m2n_destructible_shatter(owner);
        }

        /// <summary>
        /// Makes the object whole again at the next physics step and drops the damage still waiting for it. Only while
        /// playing: a call in edit mode does nothing.
        /// </summary>
        public void Repair()
        {
            internal_m2n_destructible_repair(owner);
        }

        [MethodImpl(MethodImplOptions.InternalCall)] private static extern Guid internal_m2n_destructible_get_asset(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_asset(Entity eid, Guid uid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_mass(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_mass(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern Guid internal_m2n_destructible_get_material(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_material(Entity eid, Guid uid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern byte internal_m2n_destructible_get_anchors(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_anchors(Entity eid, byte value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_anchor_height(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_anchor_height(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern bool internal_m2n_destructible_get_impact_damage(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_impact_damage(Entity eid, bool value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_debris_delay(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_debris_delay(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_debris_lifetime(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_debris_lifetime(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_debris_shrink_time(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_debris_shrink_time(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_small_debris_volume(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_small_debris_volume(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern LayerMask internal_m2n_destructible_get_include_layers(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_include_layers(Entity eid, LayerMask mask);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern LayerMask internal_m2n_destructible_get_exclude_layers(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_exclude_layers(Entity eid, LayerMask mask);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern Guid internal_m2n_destructible_get_break_effect(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_break_effect(Entity eid, Guid uid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_break_effect_lifetime(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_break_effect_lifetime(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_break_event_min_mass(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_break_event_min_mass(Entity eid, float value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern bool internal_m2n_destructible_get_interpolate(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_set_interpolate(Entity eid, bool value);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern bool internal_m2n_destructible_is_intact(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern float internal_m2n_destructible_get_broken_bond_fraction(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern int internal_m2n_destructible_get_piece_count(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern int internal_m2n_destructible_get_detached_piece_count(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_apply_damage(Entity eid, Vector3 point, float impulse, float radius);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_apply_damage_with_push(Entity eid, Vector3 point, float impulse, float radius, Vector3 push);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_apply_damage_per_area(Entity eid, Vector3 point, float impulsePerArea, float radius);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_shatter(Entity eid);
        [MethodImpl(MethodImplOptions.InternalCall)] private static extern void internal_m2n_destructible_repair(Entity eid);
    }
}
