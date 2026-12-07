using System;
using System.Collections.Generic;

namespace Unravel.EditorTools
{
    /// <summary>
    /// The state the widgets of <see cref="EditorGUILayout"/> share while an <see cref="Editor"/> draws: change checks,
    /// the mixed look, and the disabled and indented scopes.
    /// </summary>
    public static class EditorGUI
    {
        private static readonly List<bool> changeChecks = new List<bool>();
        private static bool isMixed;

        /// <summary>
        /// Whether a widget changed a value since the editor's call began or since the innermost
        /// <see cref="BeginChangeCheck"/>.
        /// </summary>
        public static bool changed
        {
            get => changeChecks.Count > 0 && changeChecks[changeChecks.Count - 1];
            set
            {
                if (changeChecks.Count > 0)
                {
                    changeChecks[changeChecks.Count - 1] = value;
                }
            }
        }

        /// <summary>
        /// Draws the next widgets' labels as showing values that differ between the selected entities, until it is
        /// set back.
        /// </summary>
        public static bool showMixedValue
        {
            get => isMixed;
            set
            {
                isMixed = value;
                EditorInternal.internal_m2n_set_mixed(value);
            }
        }

        /// <summary>
        /// Starts a check of whether the widgets drawn until <see cref="EndChangeCheck"/> change a value.
        /// </summary>
        public static void BeginChangeCheck()
        {
            changeChecks.Add(false);
        }

        /// <summary>
        /// Ends the check <see cref="BeginChangeCheck"/> started.
        /// </summary>
        /// <returns>Whether a widget drawn since changed a value.</returns>
        public static bool EndChangeCheck()
        {
            if (changeChecks.Count <= 1)
            {
                throw new InvalidOperationException("EndChangeCheck has no BeginChangeCheck to end.");
            }
            bool result = changeChecks[changeChecks.Count - 1];
            changeChecks.RemoveAt(changeChecks.Count - 1);
            changeChecks[changeChecks.Count - 1] |= result;
            return result;
        }

        /// <summary>
        /// Greys out and stops the widgets drawn while it lives when <c>disabled</c> is true:
        /// <c>using (new EditorGUI.DisabledScope(locked)) { ... }</c>.
        /// </summary>
        public sealed class DisabledScope : IDisposable
        {
            private bool isOpen;

            /// <summary>
            /// Opens the scope.
            /// </summary>
            /// <param name="disabled">Whether the widgets inside are disabled.</param>
            public DisabledScope(bool disabled)
            {
                EditorInternal.internal_m2n_begin_scope(EditorInternal.DisabledScope, disabled);
                isOpen = true;
            }

            /// <summary>
            /// Closes the scope.
            /// </summary>
            public void Dispose()
            {
                if (isOpen)
                {
                    isOpen = false;
                    EditorInternal.internal_m2n_end_scope(EditorInternal.DisabledScope);
                }
            }
        }

        /// <summary>
        /// Indents the widgets drawn while it lives by one step:
        /// <c>using (new EditorGUI.IndentLevelScope()) { ... }</c>.
        /// </summary>
        public sealed class IndentLevelScope : IDisposable
        {
            private bool isOpen;

            /// <summary>
            /// Opens the scope.
            /// </summary>
            public IndentLevelScope()
            {
                EditorInternal.internal_m2n_begin_scope(EditorInternal.IndentScope, true);
                isOpen = true;
            }

            /// <summary>
            /// Closes the scope.
            /// </summary>
            public void Dispose()
            {
                if (isOpen)
                {
                    isOpen = false;
                    EditorInternal.internal_m2n_end_scope(EditorInternal.IndentScope);
                }
            }
        }

        /// <summary>The state of the call a drawer's call runs inside: put back when the drawer's call ends.</summary>
        internal struct DrawState
        {
            internal bool[] changeChecks;
            internal bool isMixed;
        }

        /// <summary>Starts an editor's or a drawer's call: no change noted, labels not mixed. Returns the state of the
        /// call it runs inside, for <see cref="EndDraw"/>.</summary>
        internal static DrawState BeginDraw()
        {
            var outer = new DrawState
            {
                changeChecks = changeChecks.Count > 0 ? changeChecks.ToArray() : null,
                isMixed = isMixed,
            };
            changeChecks.Clear();
            changeChecks.Add(false);
            isMixed = false;
            return outer;
        }

        /// <summary>Ends an editor's or a drawer's call: change checks left open are dropped, and the call it ran inside
        /// gets its state back.</summary>
        internal static void EndDraw(DrawState outer)
        {
            changeChecks.Clear();
            if (outer.changeChecks != null)
            {
                changeChecks.AddRange(outer.changeChecks);
            }
            isMixed = outer.isMixed;
        }

        /// <summary>Notes a change when @p isChanged; returns it.</summary>
        internal static bool NoteChange(bool isChanged)
        {
            if (isChanged && changeChecks.Count > 0)
            {
                changeChecks[changeChecks.Count - 1] = true;
            }
            return isChanged;
        }
    }
}
