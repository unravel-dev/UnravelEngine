using System;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// A panel of the editor that an editor script draws: it docks, tabs and undocks as the editor's own panels do.
    /// Open it with <see cref="GetWindow{T}(string)"/>, from a static <see cref="MenuItemAttribute"/> method under "Windows/"
    /// most often.
    /// </summary>
    /// <remarks>
    /// The editor keeps one window of each type. Its public fields and properties, by the rules that save a script's,
    /// are kept per project: through play, recompiles and editor restarts, and while the window is closed. Its other
    /// members start over each time the scripts reload, so what must survive goes in public fields.
    /// <see cref="OnGUI"/> runs on every editor frame the window is visible, in edit mode and while playing. In edit
    /// mode a click of <see cref="EditorGUILayout.Button(string)"/> records the scene changes made until
    /// <see cref="OnGUI"/> returns as one undo step named after the button; while playing, changes go to the running
    /// game and play end puts them back.
    /// </remarks>
    public abstract class EditorWindow
    {
        /// <summary>
        /// The title the window's tab shows.
        /// </summary>
        [Hide]
        public string title
        {
            get => WindowInternal.internal_m2n_get_window_title(GetType());
            set => WindowInternal.internal_m2n_set_window_title(GetType(), value ?? string.Empty);
        }

        /// <summary>
        /// Whether the window had the keyboard focus when it was last drawn.
        /// </summary>
        [Hide]
        public bool hasFocus => WindowInternal.internal_m2n_window_has_focus(GetType());

        /// <summary>
        /// Called when the editor makes the window, after its kept fields are loaded and before its first
        /// <see cref="OnGUI"/>: when it opens, when the project opens with it open, and after each reload of the
        /// scripts. A window whose OnEnable throws stays closed.
        /// </summary>
        public virtual void OnEnable()
        {
        }

        /// <summary>
        /// Called when the editor drops the window: it closes, the scripts reload, or the project closes. Its public
        /// fields are kept after this returns, so it can leave in them what the next <see cref="OnEnable"/> needs.
        /// </summary>
        public virtual void OnDisable()
        {
        }

        /// <summary>
        /// Draws the window's content with <see cref="EditorGUILayout"/>, on every editor frame the window is
        /// visible. A window docked in a hidden tab or collapsed is not drawn.
        /// </summary>
        public virtual void OnGUI()
        {
        }

        /// <summary>
        /// Opens the window of type <typeparamref name="T"/>, or brings it to the front when it is open already: the
        /// editor keeps one window of each type. It first opens as a tab beside the Inspector, and later where it
        /// was last.
        /// </summary>
        /// <typeparam name="T">The window's type: an editor script class derived from <see cref="EditorWindow"/>,
        /// with a constructor without parameters.</typeparam>
        /// <param name="title">The title its tab shows; null or empty keeps the title it has, which starts as the
        /// type's name.</param>
        /// <returns>The window.</returns>
        /// <exception cref="ArgumentException"><typeparamref name="T"/> is abstract or has no constructor without
        /// parameters.</exception>
        /// <exception cref="InvalidOperationException">The window did not open: making it or its
        /// <see cref="OnEnable"/> threw (it stays closed, and the log names the exception), it closed during its
        /// <see cref="OnEnable"/>, or it was asked for from an <see cref="OnDisable"/> while the editor's windows were
        /// being closed.</exception>
        public static T GetWindow<T>(string title = null) where T : EditorWindow
        {
            return (T)WindowHost.Open(typeof(T), title);
        }

        /// <summary>
        /// Closes the window: <see cref="OnDisable"/> runs and its public fields are kept for when it opens again.
        /// Called from <see cref="OnGUI"/>, it closes once that call returns.
        /// </summary>
        public void Close()
        {
            WindowInternal.internal_m2n_close_window(GetType());
        }

        /// <summary>
        /// Brings the window to the front and gives it the keyboard focus, at its next draw.
        /// </summary>
        public void Focus()
        {
            WindowInternal.internal_m2n_focus_window(GetType());
        }

        /// <summary>
        /// Draws the window's public fields and properties as the Inspector draws a script's, with their attributes
        /// (Range, Tooltip, Header and the others). An edit changes the field at once: it is the window's setting, not
        /// part of the scene, so it makes no undo step. Call it from <see cref="OnGUI"/>.
        /// </summary>
        /// <param name="excluded">The names of the members left out.</param>
        /// <returns>Whether a row changed a value.</returns>
        protected bool DrawFields(params string[] excluded)
        {
            return EditorGUI.NoteChange(EditorInternal.internal_m2n_draw_fields(excluded ?? Array.Empty<string>()));
        }
    }
}
