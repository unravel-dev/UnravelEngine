using System.Reflection;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// Draws the Inspector rows of the values of one type, or of the members that carry one attribute, named by
    /// <see cref="CustomPropertyDrawerAttribute"/>. The Inspector calls <see cref="OnGUI"/> each frame it draws such a
    /// value: in a script's default rows, in a custom editor's <see cref="EditorGUILayout.PropertyField(SerializedProperty, bool)"/>,
    /// for each element of a list or array, and for the members of nested objects.
    /// </summary>
    /// <remarks>
    /// Values change through <see cref="SerializedProperty"/>: its writes are applied when <see cref="OnGUI"/> returns,
    /// as one undo step that records prefab overrides and runs <c>OnValidate</c>. Rows lay themselves out, so a drawer
    /// draws as many as it needs and reports no height. A member's drawer draws the member's whole row and gets its
    /// label; an element's drawer draws in the element's row, beside the label the list gives it, and gets an empty
    /// label. Drawers live in scripts under a folder named Editor, which never ship with the game.
    /// </remarks>
    public abstract class PropertyDrawer
    {
        /// <summary>
        /// The attribute that chose this drawer, or null when the value's type did.
        /// </summary>
        public PropertyAttribute attribute { get; internal set; }

        /// <summary>
        /// The field whose value the drawer draws, or whose elements it draws; null when the member is a property.
        /// </summary>
        public FieldInfo fieldInfo { get; internal set; }

        /// <summary>
        /// Draws the value of <paramref name="property"/> with <see cref="EditorGUILayout"/>. The default draws the
        /// value's default row.
        /// </summary>
        /// <param name="property">The value drawn.</param>
        /// <param name="label">The row's label: the member's, or empty for an element of a list.</param>
        public virtual void OnGUI(SerializedProperty property, string label)
        {
            EditorGUILayout.PropertyField(property, label);
        }
    }
}
