using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Base class for managed wrappers around native engine objects.
    /// An object whose native instance is gone (a destroyed component, the element of a closed document) compares
    /// equal to null and is false as a condition, although the C# reference still points at the wrapper.
    /// </summary>
    /// <remarks>
    /// The operators <c>?.</c> and <c>??</c> and the pattern <c>is null</c> look at the C# reference alone: they do not
    /// tell a destroyed object from a live one.
    /// </remarks>
    public abstract class NativeObject : IEquatable<NativeObject>
    {
        /// <summary>
        /// Returns whether this object still refers to a valid native instance.
        /// </summary>
        public abstract bool IsValid();

        /// <summary>
        /// Determines whether this instance is equal to another <see cref="NativeObject"/>.
        /// </summary>
        public bool Equals(NativeObject other)
        {
            // Each native instance has one wrapper.
            return ReferenceEquals(this, other);
        }

        /// <summary>
        /// Determines whether this instance is equal to the specified object.
        /// </summary>
        public override bool Equals(object obj)
        {
            return Equals(obj as NativeObject);
        }

        /// <summary>
        /// Returns a hash code for this instance. It stays the same when the native instance goes, so a destroyed object
        /// can still be found in, and removed from, a set or a dictionary.
        /// </summary>
        public override int GetHashCode()
        {
            return RuntimeHelpers.GetHashCode(this);
        }

        /// <summary>
        /// Compares two <see cref="NativeObject"/> instances for equality. An object whose native instance is gone
        /// equals null.
        /// </summary>
        /// <remarks>
        /// Calls <see cref="IsValid"/>, which asks the engine: only on the script thread, and not free in a tight loop.
        /// Where only the C# reference matters, use <c>is null</c>.
        /// </remarks>
        public static bool operator ==(NativeObject left, NativeObject right)
        {
            if (left is null)
                return right is null || !right.IsValid();

            if (right is null)
                return !left.IsValid();

            return left.Equals(right);
        }

        /// <summary>
        /// Compares two <see cref="NativeObject"/> instances for inequality. An object whose native instance is gone
        /// equals null.
        /// </summary>
        public static bool operator !=(NativeObject left, NativeObject right)
        {
            return !(left == right);
        }

        /// <summary>
        /// Whether the object is there to use: <c>if (component)</c> is false for null and for an object whose native
        /// instance is gone.
        /// </summary>
        /// <param name="obj">The object to check, which may be null.</param>
        /// <returns><c>true</c> if the object is not null and valid; otherwise, <c>false</c>.</returns>
        public static implicit operator bool(NativeObject obj)
        {
            return obj is not null && obj.IsValid();
        }
    }
}


