using System;

namespace Unravel.EditorTools
{
    /// <summary>
    /// Makes the class it marks, an <see cref="Editor"/>, draw the Inspector of the scripts of one type in place of
    /// their default rows. Editors live in scripts under a folder named Editor, which never ship with the game.
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = true)]
    public sealed class CustomEditorAttribute : Attribute
    {
        /// <summary>
        /// The script type the editor draws.
        /// </summary>
        public readonly Type inspectedType;

        /// <summary>
        /// Whether the editor also draws the types derived from <see cref="inspectedType"/> that have no editor of
        /// their own.
        /// </summary>
        public readonly bool editorForChildClasses;

        /// <summary>
        /// Makes the editor draw the scripts of <paramref name="inspectedType"/>.
        /// </summary>
        /// <param name="inspectedType">The script type the editor draws.</param>
        public CustomEditorAttribute(Type inspectedType)
            : this(inspectedType, false)
        {
        }

        /// <summary>
        /// Makes the editor draw the scripts of <paramref name="inspectedType"/>, and when
        /// <paramref name="editorForChildClasses"/> is set, of its derived types without an editor of their own.
        /// </summary>
        /// <param name="inspectedType">The script type the editor draws.</param>
        /// <param name="editorForChildClasses">Whether the derived types without an editor use this one.</param>
        public CustomEditorAttribute(Type inspectedType, bool editorForChildClasses)
        {
            this.inspectedType = inspectedType;
            this.editorForChildClasses = editorForChildClasses;
        }
    }
}
