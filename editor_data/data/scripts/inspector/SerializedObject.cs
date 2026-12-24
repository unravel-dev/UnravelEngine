using System;
using System.Collections;
using System.Collections.Generic;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// The saved values of the scripts an <see cref="Editor"/> draws, found by member path with
    /// <see cref="FindProperty"/>. Writes wait until the editor's <see cref="Editor.OnInspectorGUI"/> returns,
    /// <see cref="ApplyModifiedProperties"/> is called or default rows are drawn
    /// (<see cref="EditorGUILayout.PropertyField(SerializedProperty, bool)"/>, <see cref="Editor.DrawDefaultInspector"/>);
    /// reads see them at once.
    /// </summary>
    public sealed class SerializedObject
    {
        private readonly ScriptComponent[] scripts;
        private readonly List<KeyValuePair<PropertyPath, object>> pending = new List<KeyValuePair<PropertyPath, object>>();

        internal SerializedObject(ScriptComponent[] scripts)
        {
            this.scripts = scripts;
        }

        /// <summary>
        /// The script the Inspector shows: the one of the entity selected last.
        /// </summary>
        public ScriptComponent targetObject => scripts[0];

        /// <summary>
        /// The scripts of every selected entity, <see cref="targetObject"/> first.
        /// </summary>
        public ScriptComponent[] targetObjects => (ScriptComponent[])scripts.Clone();

        /// <summary>
        /// Whether several entities are selected. The values shown are then <see cref="targetObject"/>'s, and a write
        /// reaches every script.
        /// </summary>
        public bool isEditingMultipleObjects => scripts.Length > 1;

        /// <summary>
        /// Whether writes wait to be applied.
        /// </summary>
        public bool hasModifiedProperties => pending.Count > 0;

        /// <summary>
        /// The saved value at <paramref name="propertyPath"/>: a member name, with nested members after dots and list
        /// elements by index in brackets ("waves[2].delay").
        /// </summary>
        /// <param name="propertyPath">The path of the value.</param>
        /// <returns>The property, or null when the script saves no value there.</returns>
        public SerializedProperty FindProperty(string propertyPath)
        {
            PropertyPath path = PropertyPath.Find(scripts[0].GetType(), propertyPath);
            return path == null ? null : new SerializedProperty(this, path);
        }

        /// <summary>
        /// Does nothing: the properties read the scripts' values live.
        /// </summary>
        public void Update()
        {
        }

        /// <summary>
        /// Applies the writes that wait to the scripts of every selected entity, as one undo step that records prefab
        /// overrides and runs the scripts' <c>OnValidate</c>. A script without a value at a path (a shorter list)
        /// keeps what it has. When the scripts cannot be edited, the writes are dropped.
        /// </summary>
        /// <returns>Whether writes were applied.</returns>
        public bool ApplyModifiedProperties()
        {
            if (pending.Count == 0)
            {
                return false;
            }
            if (!EditorInternal.internal_m2n_is_editable())
            {
                pending.Clear();
                return false;
            }
            EditorInternal.internal_m2n_begin_change(GetChangeName());
            foreach (KeyValuePair<PropertyPath, object> write in pending)
            {
                for (int i = 0; i < scripts.Length; ++i)
                {
                    // Each script gets a value of its own: a list or an object shared by two would change in both.
                    write.Key.Set(scripts[i], i == 0 ? write.Value : PropertyPath.DeepCopy(write.Value));
                }
            }
            pending.Clear();
            return true;
        }

        internal ScriptComponent[] scriptsInternal => scripts;

        internal void DiscardModifications()
        {
            pending.Clear();
        }

        /// <summary>The value at @p path as reads see it: the shown script's, with the writes that wait.</summary>
        internal object Read(PropertyPath path)
        {
            // The newest write at the path or above it gives the value; writes below it after that one are applied to
            // a copy.
            object value = null;
            int start = 0;
            bool isFromWrite = false;
            for (int i = pending.Count - 1; i >= 0; --i)
            {
                PropertyPath written = pending[i].Key;
                if (written.IsPrefixOf(path))
                {
                    value = path.Get(pending[i].Value, written.steps.Length);
                    start = i + 1;
                    isFromWrite = true;
                    break;
                }
            }
            if (!isFromWrite)
            {
                value = path.Get(scripts[0]);
            }
            for (int i = start; i < pending.Count; ++i)
            {
                PropertyPath written = pending[i].Key;
                if (written.steps.Length > path.steps.Length && path.IsPrefixOf(written))
                {
                    value = written.With(value, path.steps.Length, pending[i].Value);
                }
            }
            return value;
        }

        /// <summary>The value at @p path of the script at @p index, without the writes that wait.</summary>
        internal object ReadLive(PropertyPath path, int index)
        {
            return path.Get(scripts[index]);
        }

        /// <summary>Queues the write of a copy of @p value at @p path, unless reads see that value there already: an
        /// editor that assigns each frame what a widget returned would otherwise put back what a button of the same
        /// call changed, and give every selected script the shown one's value unasked. The copy keeps the script from
        /// sharing a list or an object with the editor.</summary>
        internal void Write(PropertyPath path, object value)
        {
            if (SerializedProperty.ValuesEqual(Read(path), value))
            {
                return;
            }
            pending.Add(new KeyValuePair<PropertyPath, object>(path, PropertyPath.DeepCopy(value)));
        }

        private string GetChangeName()
        {
            string type = scripts[0].GetType().Name;
            string first = pending[0].Key.text;
            foreach (KeyValuePair<PropertyPath, object> write in pending)
            {
                if (write.Key.text != first)
                {
                    return type;
                }
            }
            return type + "/" + first;
        }
    }
}
