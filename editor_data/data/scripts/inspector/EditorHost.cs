using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// The editors and drawers the Inspector draws: which editor draws which script type, which drawer draws which
    /// value type or attribute, and the editor made for each script block shown and the drawer for each value. The
    /// editor calls these methods; they are not for scripts.
    /// </summary>
    [AutoStaticsCleanup]
    internal static class EditorHost
    {
        /// <summary>What draws a member, as internal_n2m_find_member_drawer answers.</summary>
        private const int DefaultRow = 0;
        private const int DrawerRow = 1;
        private const int DrawerElements = 2;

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

        private sealed class DrawerRegistration
        {
            internal Type drawerType;
            internal Type drawnType;
            internal bool forChildren;
        }

        private sealed class DrawerSlot
        {
            internal PropertyDrawer drawer;
            internal SerializedObject values;
            internal bool isDrawn;
        }

        private static List<Registration> registrations = new List<Registration>();
        private static Dictionary<Type, Type> editorTypes = new Dictionary<Type, Type>();
        private static Dictionary<long, Slot> slots = new Dictionary<long, Slot>();
        private static List<DrawerRegistration> drawerRegistrations = new List<DrawerRegistration>();
        private static Dictionary<Type, Type> drawerTypes = new Dictionary<Type, Type>();
        private static Dictionary<long, DrawerSlot> drawerSlots = new Dictionary<long, DrawerSlot>();

        /// <summary>A script library is unloading: nothing here may keep its types. The editor drops the editors first
        /// (internal_n2m_clear); this is what is left of that.</summary>
        private static void OnStaticsCleanup()
        {
            registrations = new List<Registration>();
            editorTypes = new Dictionary<Type, Type>();
            slots = new Dictionary<long, Slot>();
            drawerRegistrations = new List<DrawerRegistration>();
            drawerTypes = new Dictionary<Type, Type>();
            drawerSlots = new Dictionary<long, DrawerSlot>();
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

        /// <summary>Adds the drawer type @p drawerType; returns why it draws nothing, or empty.</summary>
        internal static string internal_n2m_register_drawer(Type drawerType)
        {
            if (drawerType.IsAbstract)
            {
                return string.Empty;
            }
            object[] attributes = drawerType.GetCustomAttributes(typeof(CustomPropertyDrawerAttribute), false);
            if (attributes.Length == 0)
            {
                return $"The drawer {drawerType.FullName} draws nothing: it has no [CustomPropertyDrawer] attribute naming " +
                       "a type.";
            }
            if (drawerType.GetConstructor(Type.EmptyTypes) == null)
            {
                return $"The drawer {drawerType.FullName} draws nothing: the Inspector makes drawers with a constructor " +
                       "without parameters, and it has none.";
            }
            foreach (CustomPropertyDrawerAttribute attribute in attributes)
            {
                string problem = GetDrawnTypeProblem(attribute.type);
                if (problem != null)
                {
                    return $"The drawer {drawerType.FullName} draws nothing: [CustomPropertyDrawer] names {problem}.";
                }
            }
            foreach (CustomPropertyDrawerAttribute attribute in attributes)
            {
                drawerRegistrations.Add(new DrawerRegistration
                {
                    drawerType = drawerType,
                    drawnType = attribute.type,
                    forChildren = attribute.useForChildren,
                });
            }
            drawerTypes.Clear();
            return string.Empty;
        }

        /// <summary>How many drawers are registered: none means no member needs a look-up.</summary>
        internal static int internal_n2m_get_drawer_count()
        {
            return drawerRegistrations.Count;
        }

        /// <summary>What draws the member @p memberName of @p ownerType: 0 its default row, 1 a drawer in place of its
        /// row, 2 a drawer in each element's row of its list or array. A drawer of one of the member's attributes comes
        /// before a drawer of its type, or of its elements' type.</summary>
        internal static int internal_n2m_find_member_drawer(Type ownerType, string memberName)
        {
            MemberInfo member = PropertyPath.FindMember(ownerType, memberName);
            if (member == null)
            {
                return DefaultRow;
            }
            Type memberType = PropertyPath.GetMemberType(member);
            Type elementType = PropertyPath.GetElementType(memberType);
            if (FindAttributeDrawer(member, out _) != null)
            {
                return elementType != null ? DrawerElements : DrawerRow;
            }
            if (elementType != null)
            {
                return FindDrawerType(elementType) != null ? DrawerElements : DefaultRow;
            }
            return FindDrawerType(memberType) != null ? DrawerRow : DefaultRow;
        }

        /// <summary>Whether a drawer draws the value @p path names: one of its member's attributes has one, or its
        /// type has, as internal_n2m_draw_property chooses.</summary>
        internal static bool HasDrawer(PropertyPath path)
        {
            if (drawerRegistrations.Count == 0)
            {
                return false;
            }
            MemberInfo member = GetLastMember(path);
            return (member != null && FindAttributeDrawer(member, out _) != null) || FindDrawerType(path.valueType) != null;
        }

        /// <summary>Draws the value at @p path of @p target with its drawer, made for the value @p key when it has none
        /// or its targets changed. Exceptions of the drawer's code reach the caller; the writes still waiting when a call
        /// throws are dropped.</summary>
        internal static void internal_n2m_draw_property(ScriptComponent target, long key, string path, string label)
        {
            PropertyPath found = PropertyPath.Find(target.GetType(), path);
            if (found == null)
            {
                throw new InvalidOperationException($"{target.GetType().FullName} saves no value at '{path}'.");
            }
            // An element's drawer is chosen by the attributes of its list.
            MemberInfo member = GetLastMember(found);
            PropertyAttribute chosenBy = null;
            Type drawerType = member == null ? null : FindAttributeDrawer(member, out chosenBy);
            if (drawerType == null)
            {
                drawerType = FindDrawerType(found.valueType);
            }
            if (drawerType == null)
            {
                throw new InvalidOperationException($"No drawer draws '{path}' of {target.GetType().FullName}.");
            }
            ScriptComponent[] targets = ReadTargets(target);
            if (!drawerSlots.TryGetValue(key, out DrawerSlot slot) || slot.drawer.GetType() != drawerType ||
                !SameTargets(slot.values.scriptsInternal, targets))
            {
                slot = new DrawerSlot
                {
                    drawer = (PropertyDrawer)Activator.CreateInstance(drawerType),
                    values = new SerializedObject(targets),
                };
                drawerSlots[key] = slot;
            }
            slot.isDrawn = true;
            PropertyDrawer drawer = slot.drawer;
            drawer.attribute = chosenBy;
            drawer.fieldInfo = member as FieldInfo;
            SerializedObject values = slot.values;
            EditorGUI.DrawState outer = EditorGUI.BeginDraw();
            try
            {
                drawer.OnGUI(new SerializedProperty(values, found), label ?? string.Empty);
            }
            catch
            {
                values.DiscardModifications();
                EditorGUI.EndDraw(outer);
                throw;
            }
            EditorGUI.EndDraw(outer);
            values.ApplyModifiedProperties();
        }

        /// <summary>Drops every editor (OnDisable), every drawer and every registration.</summary>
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
            drawerSlots = new Dictionary<long, DrawerSlot>();
            drawerRegistrations.Clear();
            drawerTypes.Clear();
        }

        /// <summary>Whether an editor draws the scripts of @p scriptType: 1 or 0.</summary>
        internal static int internal_n2m_has_editor(Type scriptType)
        {
            return FindEditorType(scriptType) != null ? 1 : 0;
        }

        /// <summary>The full name of the editor that draws the scripts of @p scriptType; empty when none does.
        /// </summary>
        internal static string internal_n2m_get_editor_name(Type scriptType)
        {
            return FindEditorType(scriptType)?.FullName ?? string.Empty;
        }

        /// <summary>The drawers of the saved members of @p ownerType, as internal_n2m_find_member_drawer chooses them:
        /// each member's name followed by its drawer's full name, for the members a drawer draws or whose elements it
        /// draws.</summary>
        internal static string[] internal_n2m_get_member_drawers(Type ownerType)
        {
            var names = new List<string>();
            if (drawerRegistrations.Count == 0)
            {
                return names.ToArray();
            }
            foreach (MemberInfo member in PropertyPath.GetSavedMembers(ownerType))
            {
                Type memberType = PropertyPath.GetMemberType(member);
                Type drawerType = FindAttributeDrawer(member, out _) ??
                                  FindDrawerType(PropertyPath.GetElementType(memberType) ?? memberType);
                if (drawerType != null)
                {
                    names.Add(member.Name);
                    names.Add(drawerType.FullName);
                }
            }
            return names.ToArray();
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
            EditorGUI.DrawState outer = EditorGUI.BeginDraw();
            try
            {
                current.OnInspectorGUI();
            }
            catch
            {
                current.serializedObject.DiscardModifications();
                EditorGUI.EndDraw(outer);
                throw;
            }
            EditorGUI.EndDraw(outer);
            current.serializedObject.ApplyModifiedProperties();
        }

        /// <summary>Drops the editors and drawers not drawn since the last call; returns how many are left.</summary>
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
            List<long> goneDrawers = null;
            foreach (KeyValuePair<long, DrawerSlot> pair in drawerSlots)
            {
                if (pair.Value.isDrawn)
                {
                    pair.Value.isDrawn = false;
                }
                else
                {
                    (goneDrawers ??= new List<long>()).Add(pair.Key);
                }
            }
            if (goneDrawers != null)
            {
                foreach (long key in goneDrawers)
                {
                    drawerSlots.Remove(key);
                }
            }
            return slots.Count + drawerSlots.Count;
        }

        /// <summary>Why a drawer cannot draw @p type, completing "[CustomPropertyDrawer] names ..."; null when it can.
        /// </summary>
        private static string GetDrawnTypeProblem(Type type)
        {
            if (type == null)
            {
                return "no type";
            }
            if (typeof(ScriptComponent).IsAssignableFrom(type))
            {
                return $"{type.FullName}, a script component: a custom editor draws those";
            }
            if (typeof(Attribute).IsAssignableFrom(type) && !typeof(PropertyAttribute).IsAssignableFrom(type))
            {
                return $"{type.FullName}, an attribute that does not derive from PropertyAttribute";
            }
            return null;
        }

        /// <summary>The drawer of @p type: its own, else the nearest base type's that draws child classes. The project's
        /// drawers, registered last, come before the editor's own.</summary>
        private static Type FindDrawerType(Type type)
        {
            if (type == null)
            {
                return null;
            }
            if (drawerTypes.TryGetValue(type, out Type found))
            {
                return found;
            }
            Type result = null;
            for (Type at = type; at != null && result == null; at = at.BaseType)
            {
                for (int i = drawerRegistrations.Count - 1; i >= 0; --i)
                {
                    DrawerRegistration registration = drawerRegistrations[i];
                    if (registration.drawnType == at && (at == type || registration.forChildren))
                    {
                        result = registration.drawerType;
                        break;
                    }
                }
            }
            drawerTypes[type] = result;
            return result;
        }

        /// <summary>The drawer of the first attribute of @p member that has one, that attribute in @p chosenBy; null
        /// when none has.</summary>
        private static Type FindAttributeDrawer(MemberInfo member, out PropertyAttribute chosenBy)
        {
            foreach (PropertyAttribute attribute in member.GetCustomAttributes(typeof(PropertyAttribute), true))
            {
                Type drawerType = FindDrawerType(attribute.GetType());
                if (drawerType != null)
                {
                    chosenBy = attribute;
                    return drawerType;
                }
            }
            chosenBy = null;
            return null;
        }

        /// <summary>The last member @p path names: the member itself, or the list or array of an element.</summary>
        private static MemberInfo GetLastMember(PropertyPath path)
        {
            for (int i = path.members.Length - 1; i >= 0; --i)
            {
                if (path.members[i] != null)
                {
                    return path.members[i];
                }
            }
            return null;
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
    /// The editor's internal calls behind the editor API. Each raises InvalidOperationException when no editor, drawer
    /// or window is drawing, and the calls that read inspected scripts raise it in a window.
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
        internal static extern int internal_m2n_drawer_field(string path, string label);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_default_inspector(string[] excluded);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_draw_fields(string[] excluded);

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
