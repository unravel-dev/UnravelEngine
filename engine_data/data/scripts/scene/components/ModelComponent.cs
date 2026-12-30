using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{

    /// <summary>
    /// Whether decals draw on a model (<see cref="ModelComponent.receiveDecals"/>).
    /// </summary>
    public enum DecalReceive
    {
        /// <summary>Every model but a skinned one: a decal fixed in the world slides on a moving character.</summary>
        Auto = 0,
        /// <summary>Decals draw on the model.</summary>
        On = 1,
        /// <summary>Decals never draw on the model.</summary>
        Off = 2,
    }

    /// <summary>
    /// Represents a component that provides model rendering capabilities for an entity.
    /// </summary>
    public class ModelComponent : Component
    {
        /// <summary>
        /// Gets or sets a value indicating whether the model is enabled.
        /// </summary>
        /// <value>
        /// <c>true</c> if the model is enabled; otherwise, <c>false</c>.
        /// </value>
        public bool enabled
        {
            get
            {
                return internal_m2n_model_get_enabled(owner);
            }
            set
            {
                internal_m2n_model_set_enabled(owner, value);
            }
        }

        /// <summary>
        /// Whether the model casts shadows.
        /// </summary>
        public bool castsShadow
        {
            get => internal_m2n_model_get_casts_shadow(owner);
            set => internal_m2n_model_set_casts_shadow(owner, value);
        }

        /// <summary>
        /// Whether decals draw on the model: Auto (every model but a skinned one), On or Off.
        /// </summary>
        public DecalReceive receiveDecals
        {
            get => (DecalReceive)internal_m2n_model_get_receive_decals(owner);
            set => internal_m2n_model_set_receive_decals(owner, (int)value);
        }

        /// <summary>
        /// The value, 1 to 255, that post-process materials find the model by, also where something hides it (Scene
        /// Texture Custom Mask and Custom Depth, Run Where Mask): highlight what the player looks at by setting it.
        /// 0 leaves the model out.
        /// </summary>
        public int postProcessMask
        {
            get => internal_m2n_model_get_post_process_mask(owner);
            set => internal_m2n_model_set_post_process_mask(owner, value);
        }

        /// <summary>
        /// Where the model's see-through surfaces of the translucency pass draw among the other see-through surfaces
        /// and particles: a lower value draws first, behind the others; equal values draw from far to near.
        /// </summary>
        public int sortPriority
        {
            get => internal_m2n_model_get_sort_priority(owner);
            set => internal_m2n_model_set_sort_priority(owner, value);
        }

        /// <summary>
        /// Whether the model is treated as static for rendering.
        /// </summary>
        public bool isStatic
        {
            get => internal_m2n_model_get_static(owner);
            set => internal_m2n_model_set_static(owner, value);
        }

        /// <summary>
        /// How many morph targets (blend shapes) the model's mesh has: shapes its vertices move toward by a weight
        /// each. 0 while the mesh is loading.
        /// </summary>
        public int morphTargetCount => internal_m2n_model_get_morph_target_count(owner);

        /// <summary>
        /// The name of the morph target at <paramref name="index"/>, or an empty string past the last one.
        /// </summary>
        public string GetMorphTargetName(int index)
        {
            return internal_m2n_model_get_morph_target_name(owner, index);
        }

        /// <summary>
        /// The index of the morph target named <paramref name="name"/>, or -1 when the mesh has none of that name.
        /// </summary>
        public int GetMorphTargetIndex(string name)
        {
            return internal_m2n_model_get_morph_target_index(owner, name ?? string.Empty);
        }

        /// <summary>
        /// The weight of the morph target named <paramref name="name"/>: the model's, or the mesh's default.
        /// </summary>
        public float GetMorphWeight(string name)
        {
            return internal_m2n_model_get_morph_weight(owner, name ?? string.Empty);
        }

        /// <summary>
        /// The weight of the morph target at <paramref name="index"/>.
        /// </summary>
        public float GetMorphWeight(int index)
        {
            return GetMorphWeight(GetMorphTargetName(index));
        }

        /// <summary>
        /// Sets the weight of the morph target named <paramref name="name"/>: 0 is the rest shape and 1 its full
        /// shape. Weights past 1 or below 0 are kept, and one that is not a finite number is ignored. An animation that
        /// keys the target sets it again on its next update; Update and LateUpdate run after the animation, so a
        /// weight set there holds for the frame.
        /// </summary>
        public void SetMorphWeight(string name, float weight)
        {
            internal_m2n_model_set_morph_weight(owner, name ?? string.Empty, weight);
        }

        /// <summary>
        /// Sets the weight of the morph target at <paramref name="index"/>.
        /// </summary>
        public void SetMorphWeight(int index, float weight)
        {
            internal_m2n_model_set_morph_weight_at(owner, index, weight);
        }

        /// <summary>
        /// Sets the weights of the morph targets from the first on, one per value: a stream from lip sync or face
        /// capture. Values past the last target are ignored.
        /// </summary>
        public void SetMorphWeights(ReadOnlySpan<float> weights)
        {
            if (weights.IsEmpty)
            {
                return;
            }
            unsafe
            {
                fixed (float* values = weights)
                {
                    internal_m2n_model_set_morph_weights(owner, (IntPtr)values, weights.Length);
                }
            }
        }

        /// <summary>
        /// Every morph target back to the mesh's default weight.
        /// </summary>
        public void ResetMorphWeights()
        {
            internal_m2n_model_reset_morph_weights(owner);
        }

        /// <summary>
        /// LOD 0 mesh asset assigned to the model.
        /// </summary>
        public Mesh mesh
        {
            get
            {
                var uid = internal_m2n_model_get_mesh(owner);
                if (uid == Guid.Empty)
                {
                    return null;
                }
                return new Mesh { uid = uid };
            }
            set => internal_m2n_model_set_mesh(owner, value?.uid ?? Guid.Empty);
        }

        /// <summary>
        /// LOD selection bias applied when choosing mesh LOD levels.
        /// </summary>
        public float lodSelectionBias
        {
            get => internal_m2n_model_get_lod_selection_bias(owner);
            set => internal_m2n_model_set_lod_selection_bias(owner, value);
        }

        /// <summary>
        /// The share of the view's height at which each level of detail takes over from the one before, level 0 first.
        /// Empty takes the default sizes: 1, 0.3, then half of the one before, or larger ones where a level looks the
        /// same as full detail sooner. Setting null empties it. The array is a copy: change it and set it again.
        /// </summary>
        public float[] lodScreenSizes
        {
            get => internal_m2n_model_get_lod_screen_sizes(owner) ?? Array.Empty<float>();
            set => internal_m2n_model_set_lod_screen_sizes(owner, value ?? Array.Empty<float>());
        }

        /// <summary>
        /// The share of the view's height the model must cover to be drawn and to cast a shadow, 0 to 1: at 0.005 it
        /// disappears once it is smaller than half a percent of the view; at 0 it is never hidden for its size.
        /// </summary>
        public float cullScreenSize
        {
            get => internal_m2n_model_get_cull_screen_size(owner);
            set => internal_m2n_model_set_cull_screen_size(owner, value);
        }

        /// <summary>
        /// Gets the number of material slots of the model: each slot has a shared material and a material instance.
        /// </summary>
        public int GetSharedMaterialsCount()
        {
            return internal_m2n_model_get_shared_material_count(owner);
        }

        /// <summary>
        /// Gets the shared material of a slot: the material asset every renderer that uses it shares.
        /// </summary>
        /// <param name="slot">The material slot.</param>
        /// <returns>The shared material, or <c>null</c> when the slot has none.</returns>
        public Material GetSharedMaterial(uint slot = 0)
        {
            var uid = internal_m2n_model_get_shared_material(owner, slot);
            return uid == Guid.Empty ? null : new Material { uid = uid };
        }

        /// <summary>
        /// Sets the shared material of a slot. The slot's material instance keeps its overrides, which then apply on
        /// top of this material.
        /// </summary>
        /// <param name="material">The shared material, or <c>null</c> to clear the slot.</param>
        /// <param name="slot">The material slot.</param>
        public void SetSharedMaterial(Material material, uint slot = 0)
        {
            internal_m2n_model_set_shared_material(owner, material?.uid ?? Guid.Empty, slot);
        }

        /// <summary>
        /// Gets the material instance of a slot: this renderer's overrides of the slot's shared material. Setting one
        /// of its properties changes this renderer only.
        /// </summary>
        /// <remarks>Every call for a slot returns the same object, so keeping it costs nothing.</remarks>
        /// <param name="slot">The material slot.</param>
        public MaterialInstance GetMaterialInstance(uint slot = 0)
        {
            if (slot >= materialInstances.Length)
            {
                Array.Resize(ref materialInstances, (int)slot + 1);
            }
            return materialInstances[slot] ??= new MaterialInstance(owner, slot);
        }

        private MaterialInstance[] materialInstances = Array.Empty<MaterialInstance>();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_model_get_enabled(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_enabled(Entity eid, bool enabled);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_model_get_receive_decals(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_model_get_post_process_mask(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_model_get_sort_priority(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_sort_priority(Entity eid, int value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_post_process_mask(Entity eid, int value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_receive_decals(Entity eid, int mode);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_model_get_casts_shadow(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_casts_shadow(Entity eid, bool castsShadow);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_model_get_static(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_static(Entity eid, bool isStatic);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Guid internal_m2n_model_get_mesh(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_model_get_morph_target_count(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_model_get_morph_target_name(Entity eid, int index);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_model_get_morph_target_index(Entity eid, string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_model_get_morph_weight(Entity eid, string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_morph_weight(Entity eid, string name, float weight);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_morph_weight_at(Entity eid, int index, float weight);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_morph_weights(Entity eid, IntPtr weights, int count);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_reset_morph_weights(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_mesh(Entity eid, Guid uid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_model_get_lod_selection_bias(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_lod_selection_bias(Entity eid, float bias);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float[] internal_m2n_model_get_lod_screen_sizes(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_lod_screen_sizes(Entity eid, float[] sizes);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_model_get_cull_screen_size(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_cull_screen_size(Entity eid, float size);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Guid internal_m2n_model_get_shared_material(Entity eid, uint index);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_model_get_shared_material_count(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_model_set_shared_material(Entity eid, Guid guid, uint index);

    }
}

