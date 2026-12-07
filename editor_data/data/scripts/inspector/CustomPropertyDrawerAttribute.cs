using System;

namespace Unravel.EditorTools
{
    /// <summary>
    /// Makes the class it marks, a <see cref="PropertyDrawer"/>, draw the Inspector rows of the values of one type, or
    /// of the members that carry one attribute (a <see cref="Unravel.Core.PropertyAttribute"/>). A drawer of an
    /// attribute on a list or array draws each element.
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = true)]
    public sealed class CustomPropertyDrawerAttribute : Attribute
    {
        /// <summary>
        /// The type of the values drawn, or the attribute whose members are drawn.
        /// </summary>
        public readonly Type type;

        /// <summary>
        /// Whether the drawer also draws the types derived from <see cref="type"/> that have no drawer of their own.
        /// </summary>
        public readonly bool useForChildren;

        /// <summary>
        /// Makes the drawer draw the values of <paramref name="type"/>, or the members that carry it when it is an
        /// attribute.
        /// </summary>
        /// <param name="type">The type of the values drawn, or an attribute.</param>
        public CustomPropertyDrawerAttribute(Type type)
            : this(type, false)
        {
        }

        /// <summary>
        /// Makes the drawer draw the values of <paramref name="type"/>, and when <paramref name="useForChildren"/> is
        /// set, of its derived types without a drawer of their own.
        /// </summary>
        /// <param name="type">The type of the values drawn, or an attribute.</param>
        /// <param name="useForChildren">Whether the derived types without a drawer use this one.</param>
        public CustomPropertyDrawerAttribute(Type type, bool useForChildren)
        {
            this.type = type;
            this.useForChildren = useForChildren;
        }
    }
}
