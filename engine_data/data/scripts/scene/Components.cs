using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Represents a base class for all components in the entity-component system.
    /// </summary>
    public abstract class Component : NativeObject
    {
        /// <summary>
        /// Gets the entity that owns this component.
        /// </summary>
        [Hide]
        public Entity owner { get; internal set; }

        private bool cacheDirty = true;
        private TransformComponent cachedTransform = null;

        /// <summary>The number the engine knows this component's type by; 0 until <see cref="IsValid"/> asks.</summary>
        private ulong nativeType = 0;

        /// <summary>
        /// Gets the <see cref="TransformComponent"/> associated with this component's owner.
        /// </summary>
        /// <remarks>
        /// The transform is lazily loaded and cached for performance. The cache is updated
        /// if the owner entity is reassigned.
        /// </remarks>
        [Hide]
        public TransformComponent transform
        {
            get
            {
                if (cacheDirty)
                {
                    cacheDirty = false;
                    cachedTransform = owner.transform;
                }
                return cachedTransform;
            }
        }

        /// <summary>
        /// Determines whether this component is valid.
        /// </summary>
        /// <returns>
        /// <c>true</c> if the owner entity is valid and this component exists on the owner;
        /// otherwise, <c>false</c>.
        /// </returns>
        public override bool IsValid()
        {
            if (nativeType == 0)
            {
                nativeType = internal_m2n_get_native_component_type(GetType());
            }
            return internal_m2n_has_native_component(owner, nativeType);
        }

        /// <summary>
        /// Sets the owning entity of this component.
        /// </summary>
        /// <param name="id">The unique identifier of the entity to associate with this component.</param>
        /// <remarks>
        /// This method is called internally and is not intended for direct use. It updates
        /// the owner entity and invalidates the cached transform.
        /// </remarks>
        private void internal_n2m_set_entity(uint id)
        {
            owner = new Entity(id);
            cacheDirty = true;
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern ulong internal_m2n_get_native_component_type(Type type);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_has_native_component(Entity id, ulong nativeType);
    }
}
