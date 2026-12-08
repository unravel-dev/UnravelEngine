using System.Runtime.CompilerServices;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// The entities selected in the editor, for tools that act on them. Read only: the selection changes in the
    /// Hierarchy, the Scene view and the other panels of the editor.
    /// </summary>
    /// <remarks>
    /// Only the entities of the scene editor scripts reach are listed: the scene being edited (the open prefab's in
    /// prefab mode), or the running game while playing.
    /// </remarks>
    public static class Selection
    {
        /// <summary>
        /// The entity selected last, the one the Inspector shows; <see cref="Entity.Invalid"/> when none is.
        /// </summary>
        public static Entity activeEntity => internal_m2n_get_active_selected_entity();

        /// <summary>
        /// Every selected entity, in the order they were selected; empty when none is.
        /// </summary>
        public static Entity[] entities
        {
            get
            {
                int count = internal_m2n_get_selected_entity_count();
                var result = new Entity[count];
                for (int i = 0; i < count; ++i)
                {
                    result[i] = internal_m2n_get_selected_entity(i);
                }
                return result;
            }
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_get_active_selected_entity();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_get_selected_entity_count();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_get_selected_entity(int index);
    }
}
