using System;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// Draws the Inspector of the scripts of one type, named by <see cref="CustomEditorAttribute"/>, in place of their
    /// default rows. The Inspector makes an editor when it shows such a script, calls <see cref="OnInspectorGUI"/> each
    /// frame the script's block is open, and drops the editor when the selection changes or the scripts reload.
    /// </summary>
    /// <remarks>
    /// Values change through <see cref="SerializedProperty"/>: its writes are applied when <see cref="OnInspectorGUI"/>
    /// returns, as one undo step that records prefab overrides and runs <c>OnValidate</c>. A click of
    /// <see cref="EditorGUILayout.Button(string)"/> records what the code changes until the call returns as one undo
    /// step named after the button. While playing, changes go to the running game and play end puts them back.
    /// </remarks>
    public abstract class Editor
    {
        /// <summary>
        /// The script the Inspector shows: the one of the entity selected last.
        /// </summary>
        public ScriptComponent target { get; private set; }

        /// <summary>
        /// The scripts of the editor's type on every selected entity, <see cref="target"/> first.
        /// </summary>
        public ScriptComponent[] targets { get; private set; }

        /// <summary>
        /// The values of <see cref="targets"/>, read and written by member path.
        /// </summary>
        public SerializedObject serializedObject { get; private set; }

        /// <summary>
        /// Called when the Inspector makes the editor, before its first <see cref="OnInspectorGUI"/>.
        /// </summary>
        public virtual void OnEnable()
        {
        }

        /// <summary>
        /// Called when the Inspector drops the editor: the selection changed, the script's block stopped drawing, or
        /// the scripts reload.
        /// </summary>
        public virtual void OnDisable()
        {
        }

        /// <summary>
        /// Draws the script's Inspector with <see cref="EditorGUILayout"/>. The default draws the default rows.
        /// </summary>
        public virtual void OnInspectorGUI()
        {
            DrawDefaultInspector();
        }

        /// <summary>
        /// Draws the script's default rows, as the Inspector draws them without an editor.
        /// </summary>
        /// <returns>Whether a row changed a value.</returns>
        public bool DrawDefaultInspector()
        {
            serializedObject.ApplyModifiedProperties();
            return EditorGUI.NoteChange(EditorInternal.internal_m2n_default_inspector(Array.Empty<string>()));
        }

        /// <summary>
        /// Draws the default rows of every member but the ones named.
        /// </summary>
        /// <param name="propertyToExclude">The names of the members left out.</param>
        protected void DrawPropertiesExcluding(params string[] propertyToExclude)
        {
            DrawPropertiesExcluding(serializedObject, propertyToExclude);
        }

        /// <summary>
        /// Draws the default rows of every member of <paramref name="obj"/>, the editor's own serialized object, but
        /// the ones named.
        /// </summary>
        /// <param name="obj">The editor's <see cref="serializedObject"/>.</param>
        /// <param name="propertyToExclude">The names of the members left out.</param>
        protected internal static void DrawPropertiesExcluding(SerializedObject obj, params string[] propertyToExclude)
        {
            if (obj == null)
            {
                throw new ArgumentNullException(nameof(obj));
            }
            // The rows read the script: the writes that wait are applied first, so they show what reads see.
            obj.ApplyModifiedProperties();
            EditorGUI.NoteChange(EditorInternal.internal_m2n_default_inspector(propertyToExclude ?? Array.Empty<string>()));
        }

        /// <summary>
        /// Does nothing: the Inspector draws every frame.
        /// </summary>
        public void Repaint()
        {
        }

        /// <summary>
        /// Whether the editor must be drawn every frame. The Inspector draws every frame, so the answer changes
        /// nothing.
        /// </summary>
        /// <returns>False unless a derived editor says otherwise.</returns>
        public virtual bool RequiresConstantRepaint()
        {
            return false;
        }

        internal void Bind(ScriptComponent[] scripts)
        {
            targets = scripts;
            target = scripts[0];
            serializedObject = new SerializedObject(scripts);
        }
    }
}
