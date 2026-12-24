using System;
using System.Collections.Generic;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// The widgets an <see cref="Editor"/> draws, one under the other in the order it calls them, each a row of the
    /// Inspector with its label on the left. A value widget returns the value as the user left it; write it back
    /// through a <see cref="SerializedProperty"/> to keep it, or draw the member's default row with
    /// <see cref="PropertyField(SerializedProperty, bool)"/>. Call them only from <see cref="Editor.OnInspectorGUI"/>.
    /// </summary>
    public static class EditorGUILayout
    {
        /// <summary>
        /// Draws the default row of a member: its label, tooltip, range, notes and prefab override mark, with its edits
        /// undone as the Inspector's are. A nested object or a list draws with its members or elements.
        /// </summary>
        /// <param name="property">The member drawn.</param>
        /// <param name="includeChildren">Kept for familiarity: nested members always draw.</param>
        /// <returns>Whether the row changed the value.</returns>
        public static bool PropertyField(SerializedProperty property, bool includeChildren = true)
        {
            return PropertyField(property, null, includeChildren);
        }

        /// <summary>
        /// Draws the default row of a member with <paramref name="label"/> as its label.
        /// </summary>
        /// <param name="property">The member drawn.</param>
        /// <param name="label">The row's label, or null for the member's own.</param>
        /// <param name="includeChildren">Kept for familiarity: nested members always draw.</param>
        /// <returns>Whether the row changed the value.</returns>
        public static bool PropertyField(SerializedProperty property, string label, bool includeChildren = true)
        {
            if (property == null)
            {
                throw new ArgumentNullException(nameof(property));
            }
            if (property.path.HasOnlyMembers())
            {
                // The row reads the script: the writes that wait are applied first, so it shows what reads see.
                property.serializedObject.ApplyModifiedProperties();
                return EditorGUI.NoteChange(
                    EditorInternal.internal_m2n_property_field(property.path.GetMemberNames(), label ?? string.Empty));
            }
            if (EditorHost.HasDrawer(property.path))
            {
                // An element with a drawer: the drawer reads the script, so the writes that wait are applied first.
                property.serializedObject.ApplyModifiedProperties();
                int drawn = EditorInternal.internal_m2n_drawer_field(property.propertyPath, label ?? property.displayName);
                if (drawn >= 0)
                {
                    return EditorGUI.NoteChange(drawn > 0);
                }
            }
            // An element's row: a widget for its type, written back through the property.
            bool wasMixed = EditorGUI.showMixedValue;
            EditorGUI.showMixedValue = wasMixed || property.hasMultipleDifferentValues;
            try
            {
                return DrawValue(property, label ?? property.displayName);
            }
            finally
            {
                EditorGUI.showMixedValue = wasMixed;
            }
        }

        /// <summary>Draws an integer field.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static int IntField(string label, int value)
        {
            return Note(EditorInternal.internal_m2n_int_field(label ?? string.Empty, value, 0, 0, false), value);
        }

        /// <summary>Draws a 64-bit integer field.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static long LongField(string label, long value)
        {
            return Note(EditorInternal.internal_m2n_long_field(label ?? string.Empty, value), value);
        }

        /// <summary>Draws a float field.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static float FloatField(string label, float value)
        {
            return Note(EditorInternal.internal_m2n_float_field(label ?? string.Empty, value, 0.0f, 0.0f, false), value);
        }

        /// <summary>Draws a double field.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static double DoubleField(string label, double value)
        {
            return Note(EditorInternal.internal_m2n_double_field(label ?? string.Empty, value), value);
        }

        /// <summary>Draws a one-line text field.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="text">The text shown.</param>
        /// <returns>The text as the user left it.</returns>
        public static string TextField(string label, string text)
        {
            return Note(EditorInternal.internal_m2n_text_field(label ?? string.Empty, text ?? string.Empty, false), text);
        }

        /// <summary>Draws a text area across the row, without a label.</summary>
        /// <param name="text">The text shown.</param>
        /// <returns>The text as the user left it.</returns>
        public static string TextArea(string text)
        {
            return Note(EditorInternal.internal_m2n_text_field(string.Empty, text ?? string.Empty, true), text);
        }

        /// <summary>Draws a checkbox.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">Whether it is checked.</param>
        /// <returns>The value as the user left it.</returns>
        public static bool Toggle(string label, bool value)
        {
            return Note(EditorInternal.internal_m2n_toggle(label ?? string.Empty, value), value);
        }

        /// <summary>Draws the two numbers of a Vector2.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static Vector2 Vector2Field(string label, Vector2 value)
        {
            return Note(EditorInternal.internal_m2n_vector2_field(label ?? string.Empty, value), value);
        }

        /// <summary>Draws the three numbers of a Vector3.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static Vector3 Vector3Field(string label, Vector3 value)
        {
            return Note(EditorInternal.internal_m2n_vector3_field(label ?? string.Empty, value), value);
        }

        /// <summary>Draws the four numbers of a Vector4.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static Vector4 Vector4Field(string label, Vector4 value)
        {
            return Note(EditorInternal.internal_m2n_vector4_field(label ?? string.Empty, value), value);
        }

        /// <summary>Draws a color swatch that opens a picker, with alpha.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The color shown.</param>
        /// <returns>The color as the user left it.</returns>
        public static Color ColorField(string label, Color value)
        {
            return Note(EditorInternal.internal_m2n_color_field(label ?? string.Empty, value, true, false), value);
        }

        /// <summary>Draws a color swatch that opens a picker.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The color shown.</param>
        /// <param name="showAlpha">Whether the picker edits alpha.</param>
        /// <param name="hdr">Whether the channels may go above 1.</param>
        /// <returns>The color as the user left it.</returns>
        public static Color ColorField(string label, Color value, bool showAlpha, bool hdr)
        {
            return Note(EditorInternal.internal_m2n_color_field(label ?? string.Empty, value, showAlpha, hdr), value);
        }

        /// <summary>Draws a slider between two limits.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <param name="leftValue">The smallest value.</param>
        /// <param name="rightValue">The largest value.</param>
        /// <returns>The value as the user left it.</returns>
        public static float Slider(string label, float value, float leftValue, float rightValue)
        {
            return Note(EditorInternal.internal_m2n_float_field(label ?? string.Empty, value, leftValue, rightValue, true), value);
        }

        /// <summary>Draws an integer slider between two limits.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="value">The value shown.</param>
        /// <param name="leftValue">The smallest value.</param>
        /// <param name="rightValue">The largest value.</param>
        /// <returns>The value as the user left it.</returns>
        public static int IntSlider(string label, int value, int leftValue, int rightValue)
        {
            return Note(EditorInternal.internal_m2n_int_field(label ?? string.Empty, value, leftValue, rightValue, true), value);
        }

        /// <summary>Draws a range of two handles between two limits.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="minValue">The low end, changed in place.</param>
        /// <param name="maxValue">The high end, changed in place.</param>
        /// <param name="minLimit">The smallest value.</param>
        /// <param name="maxLimit">The largest value.</param>
        /// <returns>Whether the user changed the range.</returns>
        public static bool MinMaxSlider(string label, ref float minValue, ref float maxValue, float minLimit, float maxLimit)
        {
            Vector2 range = EditorInternal.internal_m2n_min_max_slider(label ?? string.Empty, new Vector2(minValue, maxValue),
                                                                     minLimit, maxLimit);
            bool isChanged = range.x != minValue || range.y != maxValue;
            minValue = range.x;
            maxValue = range.y;
            return EditorGUI.NoteChange(isChanged);
        }

        /// <summary>Draws a dropdown of options.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="selectedIndex">The index of the option shown; -1 for none.</param>
        /// <param name="displayedOptions">The options.</param>
        /// <returns>The index as the user left it.</returns>
        public static int Popup(string label, int selectedIndex, string[] displayedOptions)
        {
            return Note(EditorInternal.internal_m2n_popup(label ?? string.Empty, selectedIndex,
                                                          displayedOptions ?? Array.Empty<string>()), selectedIndex);
        }

        /// <summary>Draws a dropdown of an enum's values.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="selected">The value shown.</param>
        /// <returns>The value as the user left it.</returns>
        public static Enum EnumPopup(string label, Enum selected)
        {
            if (selected == null)
            {
                throw new ArgumentNullException(nameof(selected));
            }
            Type type = selected.GetType();
            Array values = Enum.GetValues(type);
            int index = Array.IndexOf(values, selected);
            int chosen = EditorInternal.internal_m2n_popup(label ?? string.Empty, index, Enum.GetNames(type));
            if (chosen == index || chosen < 0 || chosen >= values.Length)
            {
                return selected;
            }
            EditorGUI.NoteChange(true);
            return (Enum)values.GetValue(chosen);
        }

        /// <summary>Draws a dropdown of a [Flags] enum's values, each checked on or off.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="enumValue">The flags shown.</param>
        /// <returns>The flags as the user left them.</returns>
        public static Enum EnumFlagsField(string label, Enum enumValue)
        {
            if (enumValue == null)
            {
                throw new ArgumentNullException(nameof(enumValue));
            }
            Type type = enumValue.GetType();
            Array values = Enum.GetValues(type);
            var numbers = new long[values.Length];
            for (int i = 0; i < values.Length; ++i)
            {
                numbers[i] = SerializedProperty.GetEnumBits(values.GetValue(i));
            }
            long current = SerializedProperty.GetEnumBits(enumValue);
            long chosen = EditorInternal.internal_m2n_flags(label ?? string.Empty, current, Enum.GetNames(type), numbers);
            if (chosen == current)
            {
                return enumValue;
            }
            EditorGUI.NoteChange(true);
            return (Enum)Enum.ToObject(type, chosen);
        }

        /// <summary>Draws a dropdown of the project's layers.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="layer">The index of the layer shown.</param>
        /// <returns>The layer as the user left it.</returns>
        public static int LayerField(string label, int layer)
        {
            var names = new List<string>();
            var layers = new List<int>();
            for (int i = 0; i < 32; ++i)
            {
                string name = LayerMask.LayerToName(i);
                if (!string.IsNullOrEmpty(name))
                {
                    names.Add(name);
                    layers.Add(i);
                }
            }
            int index = layers.IndexOf(layer);
            int chosen = EditorInternal.internal_m2n_popup(label ?? string.Empty, index, names.ToArray());
            return chosen == index || chosen < 0 || chosen >= layers.Count ? layer : Note(layers[chosen], layer);
        }

        /// <summary>Draws an asset field with a picker of the assets of type <typeparamref name="T"/>.</summary>
        /// <typeparam name="T">The asset type: Texture, Material, Mesh, Prefab, Scene, AudioClip, ...</typeparam>
        /// <param name="label">The row's label.</param>
        /// <param name="asset">The asset shown, or null.</param>
        /// <returns>The asset as the user left it, or null.</returns>
        public static T ObjectField<T>(string label, T asset) where T : Asset<T>, new()
        {
            Guid shown = asset?.uid ?? Guid.Empty;
            Guid chosen = EditorInternal.internal_m2n_asset_field(label ?? string.Empty, typeof(T).Name, shown);
            if (chosen == shown)
            {
                return asset;
            }
            EditorGUI.NoteChange(true);
            return chosen == Guid.Empty ? null : Assets.GetAsset<T>(chosen);
        }

        /// <summary>Draws an entity field: drop an entity from the Hierarchy on it, or clear it.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="entity">The entity shown.</param>
        /// <returns>The entity as the user left it.</returns>
        public static Entity EntityField(string label, Entity entity)
        {
            return Note(EditorInternal.internal_m2n_entity_field(label ?? string.Empty, entity), entity);
        }

        /// <summary>Draws a line of text across the row.</summary>
        /// <param name="label">The text.</param>
        public static void LabelField(string label)
        {
            EditorInternal.internal_m2n_label_field(label ?? string.Empty, string.Empty);
        }

        /// <summary>Draws a label and a line of text beside it, as a read-only row.</summary>
        /// <param name="label">The row's label.</param>
        /// <param name="label2">The text beside it.</param>
        public static void LabelField(string label, string label2)
        {
            EditorInternal.internal_m2n_label_field(label ?? string.Empty, label2 ?? string.Empty);
        }

        /// <summary>Draws a box of text with an icon for its type.</summary>
        /// <param name="message">The text.</param>
        /// <param name="type">What the text is: information, a warning or an error.</param>
        public static void HelpBox(string message, MessageType type)
        {
            EditorInternal.internal_m2n_help_box(message ?? string.Empty, (int)type);
        }

        /// <summary>
        /// Draws a foldout whose state the editor keeps for the script type and the label.
        /// </summary>
        /// <param name="content">The foldout's label.</param>
        /// <returns>Whether it is open.</returns>
        public static bool Foldout(string content)
        {
            return EditorInternal.internal_m2n_foldout(content ?? string.Empty, -1);
        }

        /// <summary>
        /// Draws a foldout open or closed as <paramref name="foldout"/> says.
        /// </summary>
        /// <param name="foldout">Whether it is open.</param>
        /// <param name="content">The foldout's label.</param>
        /// <returns>Whether it is open as the user left it.</returns>
        public static bool Foldout(bool foldout, string content)
        {
            return EditorInternal.internal_m2n_foldout(content ?? string.Empty, foldout ? 1 : 0);
        }

        /// <summary>Leaves a small gap.</summary>
        public static void Space()
        {
            EditorInternal.internal_m2n_space(6.0f);
        }

        /// <summary>Leaves a gap of <paramref name="width"/> pixels at a display scale of 100%.</summary>
        /// <param name="width">The gap's size.</param>
        public static void Space(float width)
        {
            EditorInternal.internal_m2n_space(width);
        }

        /// <summary>Draws a separator line.</summary>
        public static void Separator()
        {
            EditorInternal.internal_m2n_separator();
        }

        /// <summary>
        /// Draws a button across the row. A click records what the code changes until the editor's call returns as one
        /// undo step named after the button.
        /// </summary>
        /// <param name="text">The button's text.</param>
        /// <returns>Whether it was clicked this frame.</returns>
        public static bool Button(string text)
        {
            return EditorInternal.internal_m2n_button(text ?? string.Empty);
        }

        /// <summary>
        /// Draws a button that runs the script's [ContextMenu] method <paramref name="method"/> on the selected
        /// entities, as its menu item does: one undo step, the error shown when it throws, and the same run agents
        /// start by name.
        /// </summary>
        /// <param name="method">The method's name: <c>nameof(Turret.AimAtNearest)</c>.</param>
        public static void CommandButton(string method)
        {
            EditorInternal.internal_m2n_command_button(method ?? string.Empty, string.Empty);
        }

        /// <summary>
        /// Draws a button labelled <paramref name="text"/> that runs the script's [ContextMenu] method
        /// <paramref name="method"/> on the selected entities.
        /// </summary>
        /// <param name="method">The method's name.</param>
        /// <param name="text">The button's text.</param>
        public static void CommandButton(string method, string text)
        {
            EditorInternal.internal_m2n_command_button(method ?? string.Empty, text ?? string.Empty);
        }

        /// <summary>Draws a progress bar across the row.</summary>
        /// <param name="value">How far it is, from 0 to 1.</param>
        /// <param name="text">The text on the bar.</param>
        public static void ProgressBar(float value, string text)
        {
            EditorInternal.internal_m2n_progress_bar(value, text ?? string.Empty);
        }

        /// <summary>Starts a row of widgets side by side; end it with <see cref="EndHorizontal"/>.</summary>
        public static void BeginHorizontal()
        {
            EditorInternal.internal_m2n_begin_scope(EditorInternal.HorizontalScope, true);
        }

        /// <summary>Ends the row <see cref="BeginHorizontal"/> started.</summary>
        public static void EndHorizontal()
        {
            EditorInternal.internal_m2n_end_scope(EditorInternal.HorizontalScope);
        }

        /// <summary>Starts a column of widgets, one cell of a horizontal row; end it with <see cref="EndVertical"/>.
        /// </summary>
        public static void BeginVertical()
        {
            EditorInternal.internal_m2n_begin_scope(EditorInternal.VerticalScope, true);
        }

        /// <summary>Ends the column <see cref="BeginVertical"/> started.</summary>
        public static void EndVertical()
        {
            EditorInternal.internal_m2n_end_scope(EditorInternal.VerticalScope);
        }

        /// <summary>
        /// Lays the widgets drawn while it lives side by side, sharing the row's width:
        /// <c>using (new EditorGUILayout.HorizontalScope()) { ... }</c>.
        /// </summary>
        public sealed class HorizontalScope : IDisposable
        {
            private bool isOpen;

            /// <summary>Opens the scope.</summary>
            public HorizontalScope()
            {
                BeginHorizontal();
                isOpen = true;
            }

            /// <summary>Closes the scope.</summary>
            public void Dispose()
            {
                if (isOpen)
                {
                    isOpen = false;
                    EndHorizontal();
                }
            }
        }

        /// <summary>
        /// Stacks the widgets drawn while it lives in one cell of a horizontal row:
        /// <c>using (new EditorGUILayout.VerticalScope()) { ... }</c>.
        /// </summary>
        public sealed class VerticalScope : IDisposable
        {
            private bool isOpen;

            /// <summary>Opens the scope.</summary>
            public VerticalScope()
            {
                BeginVertical();
                isOpen = true;
            }

            /// <summary>Closes the scope.</summary>
            public void Dispose()
            {
                if (isOpen)
                {
                    isOpen = false;
                    EndVertical();
                }
            }
        }

        private static T Note<T>(T value, T shown)
        {
            EditorGUI.NoteChange(!EqualityComparer<T>.Default.Equals(value, shown));
            return value;
        }

        /// <summary>A widget for the type of @p property's value, written back through it; a label for a type without
        /// one.</summary>
        private static bool DrawValue(SerializedProperty property, string label)
        {
            Type type = property.type;
            object value = property.boxedValue;
            object edited = value;
            if (value == null && type.IsValueType)
            {
                // An element past the end of its list, or a member of a null object.
                LabelField(label, "Missing");
                return false;
            }
            if (type == typeof(int))
            {
                edited = IntField(label, (int)value);
            }
            else if (type == typeof(long))
            {
                edited = LongField(label, (long)value);
            }
            else if (type == typeof(float))
            {
                edited = FloatField(label, (float)value);
            }
            else if (type == typeof(double))
            {
                edited = DoubleField(label, (double)value);
            }
            else if (type == typeof(bool))
            {
                edited = Toggle(label, (bool)value);
            }
            else if (type == typeof(string))
            {
                edited = TextField(label, (string)value);
            }
            else if (type == typeof(Vector2))
            {
                edited = Vector2Field(label, (Vector2)value);
            }
            else if (type == typeof(Vector3))
            {
                edited = Vector3Field(label, (Vector3)value);
            }
            else if (type == typeof(Vector4))
            {
                edited = Vector4Field(label, (Vector4)value);
            }
            else if (type == typeof(Color))
            {
                edited = ColorField(label, (Color)value);
            }
            else if (type == typeof(Entity))
            {
                edited = EntityField(label, (Entity)value);
            }
            else if (type.IsEnum)
            {
                edited = EnumPopup(label, (Enum)value);
            }
            else
            {
                LabelField(label, value == null ? "null" : value.ToString());
                return false;
            }
            if (Equals(edited, value))
            {
                return false;
            }
            property.boxedValue = edited;
            return true;
        }
    }
}
