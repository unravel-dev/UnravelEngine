using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// The editors the Inspector draws: which editor draws which script type, and the editor made for each script
    /// block shown. The editor calls these methods; they are not for scripts.
    /// </summary>
    [AutoStaticsCleanup]
    internal static class EditorHost
    {
        private sealed class Registration
        {
            internal Type editorType;
            internal Type inspectedType;
            internal bool forChildClasses;
        }

        private sealed class Slot
        {
            internal Editor editor;
            internal bool isDrawn;
        }

        private static List<Registration> registrations = new List<Registration>();
        private static Dictionary<Type, Type> editorTypes = new Dictionary<Type, Type>();
        private static Dictionary<long, Slot> slots = new Dictionary<long, Slot>();

        /// <summary>A script library is unloading: nothing here may keep its types. The editor drops the editors first
        /// (internal_n2m_clear); this is what is left of that.</summary>
        private static void OnStaticsCleanup()
        {
            registrations = new List<Registration>();
            editorTypes = new Dictionary<Type, Type>();
            slots = new Dictionary<long, Slot>();
        }

        /// <summary>Adds the editor type @p editorType; returns why it draws nothing, or empty.</summary>
        internal static string internal_n2m_register(Type editorType)
        {
            if (editorType.IsAbstract)
            {
                return string.Empty;
            }
            object[] attributes = editorType.GetCustomAttributes(typeof(CustomEditorAttribute), false);
            if (attributes.Length == 0)
            {
                return $"The editor {editorType.FullName} draws no script: it has no [CustomEditor] attribute naming one.";
            }
            if (editorType.GetConstructor(Type.EmptyTypes) == null)
            {
                return $"The editor {editorType.FullName} draws no script: the Inspector makes editors with a " +
                       "constructor without parameters, and it has none.";
            }
            foreach (CustomEditorAttribute attribute in attributes)
            {
                if (attribute.inspectedType == null || !typeof(ScriptComponent).IsAssignableFrom(attribute.inspectedType))
                {
                    return $"The editor {editorType.FullName} draws no script: [CustomEditor] names " +
                           $"{attribute.inspectedType?.FullName ?? "no type"}, which is not a script component.";
                }
                registrations.Add(new Registration
                {
                    editorType = editorType,
                    inspectedType = attribute.inspectedType,
                    forChildClasses = attribute.editorForChildClasses,
                });
            }
            editorTypes.Clear();
            return string.Empty;
        }

        /// <summary>Drops every editor (OnDisable) and every registration.</summary>
        internal static void internal_n2m_clear()
        {
            Dictionary<long, Slot> dropped = slots;
            slots = new Dictionary<long, Slot>();
            foreach (Slot slot in dropped.Values)
            {
                Disable(slot);
            }
            registrations.Clear();
            editorTypes.Clear();
        }

        /// <summary>Whether an editor draws the scripts of @p scriptType: 1 or 0.</summary>
        internal static int internal_n2m_has_editor(Type scriptType)
        {
            return FindEditorType(scriptType) != null ? 1 : 0;
        }

        /// <summary>Draws @p target's editor, made for the block @p key when it has none or its targets changed.
        /// Exceptions of the editor's code reach the caller; the writes still waiting when a call throws are dropped.
        /// </summary>
        internal static void internal_n2m_draw(ScriptComponent target, long key)
        {
            Type editorType = FindEditorType(target.GetType());
            if (editorType == null)
            {
                return;
            }
            ScriptComponent[] targets = ReadTargets(target);
            if (!slots.TryGetValue(key, out Slot slot) || slot.editor.GetType() != editorType ||
                !SameTargets(slot.editor.targets, targets))
            {
                if (slot != null)
                {
                    slots.Remove(key);
                    Disable(slot);
                }
                var editor = (Editor)Activator.CreateInstance(editorType);
                editor.Bind(targets);
                // An editor whose OnEnable throws is not kept: the next draw makes it again.
                editor.OnEnable();
                slot = new Slot { editor = editor };
                slots[key] = slot;
            }
            slot.isDrawn = true;
            Editor current = slot.editor;
            EditorGUI.BeginDraw();
            try
            {
                current.OnInspectorGUI();
            }
            catch
            {
                current.serializedObject.DiscardModifications();
                EditorGUI.EndDraw();
                throw;
            }
            EditorGUI.EndDraw();
            current.serializedObject.ApplyModifiedProperties();
        }

        /// <summary>Drops the editors not drawn since the last call; returns how many are left.</summary>
        internal static int internal_n2m_sweep()
        {
            List<long> gone = null;
            foreach (KeyValuePair<long, Slot> pair in slots)
            {
                if (pair.Value.isDrawn)
                {
                    pair.Value.isDrawn = false;
                }
                else
                {
                    (gone ??= new List<long>()).Add(pair.Key);
                }
            }
            if (gone != null)
            {
                foreach (long key in gone)
                {
                    Slot slot = slots[key];
                    slots.Remove(key);
                    Disable(slot);
                }
            }
            return slots.Count;
        }

        /// <summary>The editor type of @p scriptType: its own, else the nearest base type's that draws child classes.
        /// The project's editors, registered last, come before the editor's own.</summary>
        private static Type FindEditorType(Type scriptType)
        {
            if (editorTypes.TryGetValue(scriptType, out Type found))
            {
                return found;
            }
            Type result = null;
            for (Type type = scriptType; type != null && result == null; type = type.BaseType)
            {
                for (int i = registrations.Count - 1; i >= 0; --i)
                {
                    Registration registration = registrations[i];
                    if (registration.inspectedType == type && (type == scriptType || registration.forChildClasses))
                    {
                        result = registration.editorType;
                        break;
                    }
                }
            }
            editorTypes[scriptType] = result;
            return result;
        }

        /// <summary>@p target, then the script of its type on each other entity the Inspector edits.</summary>
        private static ScriptComponent[] ReadTargets(ScriptComponent target)
        {
            var targets = new List<ScriptComponent> { target };
            int count = EditorInternal.internal_m2n_get_target_count();
            for (int i = 0; i < count; ++i)
            {
                Entity entity = EditorInternal.internal_m2n_get_target(i);
                if (!entity || entity == target.owner)
                {
                    continue;
                }
                if (entity.GetComponent(target.GetType()) is ScriptComponent script)
                {
                    targets.Add(script);
                }
            }
            return targets.ToArray();
        }

        private static bool SameTargets(ScriptComponent[] left, ScriptComponent[] right)
        {
            if (left.Length != right.Length)
            {
                return false;
            }
            for (int i = 0; i < left.Length; ++i)
            {
                if (!ReferenceEquals(left[i], right[i]))
                {
                    return false;
                }
            }
            return true;
        }

        private static void Disable(Slot slot)
        {
            try
            {
                slot.editor.OnDisable();
            }
            catch (Exception e)
            {
                Log.Error($"{slot.editor.GetType().FullName}.OnDisable threw {e}");
            }
        }
    }

    /// <summary>
    /// The editor's internal calls behind the editor API. Each raises InvalidOperationException when no editor is
    /// drawing.
    /// </summary>
    internal static class EditorInternal
    {
        internal const int HorizontalScope = 0;
        internal const int VerticalScope = 1;
        internal const int DisabledScope = 2;
        internal const int IndentScope = 3;

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int internal_m2n_get_target_count();

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Entity internal_m2n_get_target(int index);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_is_editable();

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_is_override(string[] segments);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_get_expanded(string path);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_set_expanded(string path, bool expanded);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_begin_change(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_set_mixed(bool mixed);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_property_field(string[] path, string label);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_default_inspector(string[] excluded);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int internal_m2n_int_field(string label, int value, int min, int max, bool isSlider);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern long internal_m2n_long_field(string label, long value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern float internal_m2n_float_field(string label, float value, float min, float max, bool isSlider);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern double internal_m2n_double_field(string label, double value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string internal_m2n_text_field(string label, string value, bool isArea);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_toggle(string label, bool value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Vector2 internal_m2n_vector2_field(string label, Vector2 value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Vector3 internal_m2n_vector3_field(string label, Vector3 value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Vector4 internal_m2n_vector4_field(string label, Vector4 value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Color internal_m2n_color_field(string label, Color value, bool showAlpha, bool hdr);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Vector2 internal_m2n_min_max_slider(string label, Vector2 value, float min, float max);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int internal_m2n_popup(string label, int index, string[] options);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern long internal_m2n_flags(string label, long value, string[] names, long[] values);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Guid internal_m2n_asset_field(string label, string typeName, Guid value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern Entity internal_m2n_entity_field(string label, Entity value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_label_field(string label, string text);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_help_box(string message, int type);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_foldout(string label, int open);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_space(float pixels);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_separator();

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_begin_scope(int kind, bool flag);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_end_scope(int kind);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_button(string text);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_command_button(string method, string text);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_progress_bar(float value, string text);
    }
}
