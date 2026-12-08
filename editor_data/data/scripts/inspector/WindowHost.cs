using System;
using System.Runtime.CompilerServices;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// What the editor calls on the editor windows it keeps: making one, its OnEnable, OnGUI and OnDisable. The
    /// editor keeps the windows; these methods are not for scripts.
    /// </summary>
    internal static class WindowHost
    {
        /// <summary>Opens the window of <paramref name="type"/> titled <paramref name="title"/>, or brings it to the
        /// front: what GetWindow does.</summary>
        internal static EditorWindow Open(Type type, string title)
        {
            if (type.IsAbstract)
            {
                throw new ArgumentException($"{type.FullName} is abstract, so no window of it can open.");
            }
            if (type.GetConstructor(Type.EmptyTypes) == null)
            {
                throw new ArgumentException($"{type.FullName} does not open: the editor makes windows with a " +
                                            "constructor without parameters, and it has none.");
            }
            EditorWindow window = WindowInternal.internal_m2n_open_window(type, title ?? string.Empty);
            if (window == null)
            {
                throw new InvalidOperationException($"The window {type.FullName} did not open: making it or its " +
                                                    "OnEnable threw, as the log says, it closed during its " +
                                                    "OnEnable, or it was asked for while the editor's windows " +
                                                    "were being closed.");
            }
            return window;
        }

        /// <summary>Makes a window of @p type, its OnEnable not called yet.</summary>
        internal static EditorWindow internal_n2m_make(Type type)
        {
            return (EditorWindow)Activator.CreateInstance(type);
        }

        internal static void internal_n2m_enable(EditorWindow window)
        {
            window.OnEnable();
        }

        internal static void internal_n2m_disable(EditorWindow window)
        {
            window.OnDisable();
        }

        /// <summary>Draws @p window. Exceptions of its code reach the caller.</summary>
        internal static void internal_n2m_draw(EditorWindow window)
        {
            EditorGUI.DrawState outer = EditorGUI.BeginDraw();
            try
            {
                window.OnGUI();
            }
            finally
            {
                EditorGUI.EndDraw(outer);
            }
        }
    }

    /// <summary>
    /// The editor's internal calls behind <see cref="EditorWindow"/>; each names the window by its type.
    /// </summary>
    internal static class WindowInternal
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern EditorWindow internal_m2n_open_window(Type type, string title);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_close_window(Type type);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_focus_window(Type type);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string internal_m2n_get_window_title(Type type);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_set_window_title(Type type, string title);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_window_has_focus(Type type);
    }
}
