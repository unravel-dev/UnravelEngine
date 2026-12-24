using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Text;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// One saved value of the scripts an <see cref="Editor"/> draws, from <see cref="SerializedObject.FindProperty"/>.
    /// The typed values (<see cref="floatValue"/>, <see cref="vector3Value"/>, ...) read the shown script's value and
    /// write the value of every selected entity's script. A write waits until the editor's call returns or
    /// <see cref="SerializedObject.ApplyModifiedProperties"/> is called, and a read after it sees it. Writing the value
    /// that is shown changes nothing, so assigning what a widget returned each frame leaves scripts that differ alone.
    /// </summary>
    public sealed class SerializedProperty
    {
        private readonly SerializedObject owner;
        internal readonly PropertyPath path;

        internal SerializedProperty(SerializedObject owner, PropertyPath path)
        {
            this.owner = owner;
            this.path = path;
        }

        /// <summary>
        /// The serialized object the property belongs to.
        /// </summary>
        public SerializedObject serializedObject => owner;

        /// <summary>
        /// The member's name, or the element's index in brackets.
        /// </summary>
        public string name
        {
            get
            {
                PropertyPath.Step last = path.steps[path.steps.Length - 1];
                return last.isElement ? "[" + last.index.ToString(CultureInfo.InvariantCulture) + "]" : last.member;
            }
        }

        /// <summary>
        /// The path from the script: member names joined by dots, elements by index in brackets.
        /// </summary>
        public string propertyPath => path.text;

        /// <summary>
        /// The label the Inspector shows: the member's [Label] text, else its name in words ("fireRate" is
        /// "Fire Rate"), or "Element 2" for an element.
        /// </summary>
        public string displayName
        {
            get
            {
                PropertyPath.Step last = path.steps[path.steps.Length - 1];
                if (last.isElement)
                {
                    return "Element " + last.index.ToString(CultureInfo.InvariantCulture);
                }
                LabelAttribute label = path.GetAttribute<LabelAttribute>();
                return label != null ? label.text : NicifyName(last.member);
            }
        }

        /// <summary>
        /// The member's [Tooltip] text, or empty.
        /// </summary>
        public string tooltip => path.GetAttribute<TooltipAttribute>()?.tooltip ?? string.Empty;

        /// <summary>
        /// Whether the selected scripts hold different values here.
        /// </summary>
        public bool hasMultipleDifferentValues
        {
            get
            {
                ScriptComponent[] scripts = owner.scriptsInternal;
                object first = owner.ReadLive(path, 0);
                for (int i = 1; i < scripts.Length; ++i)
                {
                    if (!ValuesEqual(first, owner.ReadLive(path, i)))
                    {
                        return true;
                    }
                }
                return false;
            }
        }

        /// <summary>
        /// Whether a prefab instance overrides the value here or a value it is part of.
        /// </summary>
        public bool isPrefabOverride => EditorInternal.internal_m2n_is_override(path.GetSegments());

        /// <summary>
        /// Whether the property's foldout is open: editor state kept for the script type and the path, not saved with
        /// the scene.
        /// </summary>
        public bool isExpanded
        {
            get => EditorInternal.internal_m2n_get_expanded(path.text);
            set => EditorInternal.internal_m2n_set_expanded(path.text, value);
        }

        /// <summary>
        /// Whether writes here are applied: false for a script the project does not own, and for a member that cannot
        /// be written ([ReadOnly], a read-only field, a property without a public setter).
        /// </summary>
        public bool editable => EditorInternal.internal_m2n_is_editable() && !path.IsReadOnly();

        /// <summary>
        /// The declared type of the value.
        /// </summary>
        public Type type => path.valueType;

        /// <summary>
        /// The value as an object: any saved type. A list, an array or a nested object is a copy: change it and write
        /// it back for the change to reach the script.
        /// </summary>
        public object boxedValue
        {
            get => PropertyPath.DeepCopy(owner.Read(path));
            set => owner.Write(path, ConvertTo(value, path.valueType));
        }

        /// <summary>The value of an integer or enum member.</summary>
        public int intValue
        {
            get => Convert.ToInt32(ReadNumber(), CultureInfo.InvariantCulture);
            set => WriteNumber(value);
        }

        /// <summary>The value of an integer or enum member, 64 bits wide.</summary>
        public long longValue
        {
            get => Convert.ToInt64(ReadNumber(), CultureInfo.InvariantCulture);
            set => WriteNumber(value);
        }

        /// <summary>The value of a float or double member.</summary>
        public float floatValue
        {
            get => Convert.ToSingle(ReadNumber(), CultureInfo.InvariantCulture);
            set => WriteNumber(value);
        }

        /// <summary>The value of a float or double member, 64 bits wide.</summary>
        public double doubleValue
        {
            get => Convert.ToDouble(ReadNumber(), CultureInfo.InvariantCulture);
            set => WriteNumber(value);
        }

        /// <summary>The value of a bool member.</summary>
        public bool boolValue
        {
            get => Read<bool>();
            set => Write(value);
        }

        /// <summary>The value of a string member.</summary>
        public string stringValue
        {
            get => Read<string>();
            set => Write(value);
        }

        /// <summary>The value of a Vector2 member.</summary>
        public Vector2 vector2Value
        {
            get => Read<Vector2>();
            set => Write(value);
        }

        /// <summary>The value of a Vector3 member.</summary>
        public Vector3 vector3Value
        {
            get => Read<Vector3>();
            set => Write(value);
        }

        /// <summary>The value of a Vector4 member.</summary>
        public Vector4 vector4Value
        {
            get => Read<Vector4>();
            set => Write(value);
        }

        /// <summary>The value of a Quaternion member.</summary>
        public Quaternion quaternionValue
        {
            get => Read<Quaternion>();
            set => Write(value);
        }

        /// <summary>The value of a Color member.</summary>
        public Color colorValue
        {
            get => Read<Color>();
            set => Write(value);
        }

        /// <summary>The value of an Entity member.</summary>
        public Entity entityValue
        {
            get => Read<Entity>();
            set => Write(value);
        }

        /// <summary>
        /// The value of an asset member (a Texture, a Material, a Prefab, ...): the asset, or null.
        /// </summary>
        public object assetValue
        {
            get => owner.Read(path);
            set => owner.Write(path, ConvertTo(value, path.valueType));
        }

        /// <summary>
        /// The position of an enum member's value among the enum's values in declaration order, or -1 for a value the
        /// enum does not name.
        /// </summary>
        public int enumValueIndex
        {
            get
            {
                RequireEnum();
                return Array.IndexOf(Enum.GetValues(path.valueType), owner.Read(path));
            }
            set
            {
                RequireEnum();
                Array values = Enum.GetValues(path.valueType);
                if (value < 0 || value >= values.Length)
                {
                    throw new ArgumentOutOfRangeException(nameof(value), $"{path.valueType.Name} has {values.Length} values.");
                }
                owner.Write(path, values.GetValue(value));
            }
        }

        /// <summary>
        /// An enum member's value as its number: the flags set, for a [Flags] enum.
        /// </summary>
        public int enumValueFlag
        {
            get
            {
                RequireEnum();
                return unchecked((int)GetEnumBits(owner.Read(path)));
            }
            set
            {
                RequireEnum();
                owner.Write(path, Enum.ToObject(path.valueType, value));
            }
        }

        /// <summary>
        /// The names of an enum member's values, in declaration order.
        /// </summary>
        public string[] enumNames
        {
            get
            {
                RequireEnum();
                return Enum.GetNames(path.valueType);
            }
        }

        /// <summary>
        /// Whether the value is an array or a list.
        /// </summary>
        public bool isArray => PropertyPath.GetElementType(path.valueType) != null;

        /// <summary>
        /// The number of elements of an array or list; 0 for a null one. Setting it adds new elements at the end or
        /// removes the last ones.
        /// </summary>
        public int arraySize
        {
            get => ReadList()?.Count ?? 0;
            set
            {
                if (value < 0)
                {
                    throw new ArgumentOutOfRangeException(nameof(value), "A list cannot have fewer than 0 elements.");
                }
                IList list = ReadList();
                var elements = new List<object>();
                for (int i = 0; i < value; ++i)
                {
                    elements.Add(list != null && i < list.Count ? list[i] : MakeElement());
                }
                WriteList(elements);
            }
        }

        /// <summary>
        /// The element at <paramref name="index"/> of an array or list.
        /// </summary>
        /// <param name="index">The element's index.</param>
        /// <returns>The element's property, or null when the index is out of range.</returns>
        public SerializedProperty GetArrayElementAtIndex(int index)
        {
            RequireArray();
            if (index < 0 || index >= arraySize)
            {
                return null;
            }
            PropertyPath element = path.Append(owner.targetObject.GetType(), "[" + index.ToString(CultureInfo.InvariantCulture) + "]");
            return element == null ? null : new SerializedProperty(owner, element);
        }

        /// <summary>
        /// Inserts a new element at <paramref name="index"/> of an array or list, as the Inspector's add makes one.
        /// </summary>
        /// <param name="index">Where the element goes: 0 to <see cref="arraySize"/>.</param>
        public void InsertArrayElementAtIndex(int index)
        {
            IList list = ReadList();
            int count = list?.Count ?? 0;
            if (index < 0 || index > count)
            {
                throw new ArgumentOutOfRangeException(nameof(index), $"{path.text} has {count} elements.");
            }
            var elements = new List<object>();
            for (int i = 0; i < count; ++i)
            {
                if (i == index)
                {
                    elements.Add(MakeElement());
                }
                elements.Add(list[i]);
            }
            if (index == count)
            {
                elements.Add(MakeElement());
            }
            WriteList(elements);
        }

        /// <summary>
        /// Removes the element at <paramref name="index"/> of an array or list.
        /// </summary>
        /// <param name="index">The element's index.</param>
        public void DeleteArrayElementAtIndex(int index)
        {
            IList list = ReadList();
            int count = list?.Count ?? 0;
            if (index < 0 || index >= count)
            {
                throw new ArgumentOutOfRangeException(nameof(index), $"{path.text} has {count} elements.");
            }
            var elements = new List<object>();
            for (int i = 0; i < count; ++i)
            {
                if (i != index)
                {
                    elements.Add(list[i]);
                }
            }
            WriteList(elements);
        }

        /// <summary>
        /// The saved value at <paramref name="relativePropertyPath"/> inside this one: a member of a nested object, or
        /// "[2]" for an element.
        /// </summary>
        /// <param name="relativePropertyPath">The path from this value.</param>
        /// <returns>The property, or null when no saved value is there.</returns>
        public SerializedProperty FindPropertyRelative(string relativePropertyPath)
        {
            PropertyPath relative = path.Append(owner.targetObject.GetType(), relativePropertyPath);
            return relative == null ? null : new SerializedProperty(owner, relative);
        }

        /// <summary>The value at the path as a number; throws for a value that is not one.</summary>
        private object ReadNumber()
        {
            object value = owner.Read(path);
            if (value == null || !(IsNumber(value.GetType()) || value.GetType().IsEnum))
            {
                throw new InvalidOperationException($"{path.text} holds a {path.valueType.Name}, not a number.");
            }
            return value;
        }

        private void WriteNumber(object value)
        {
            if (!(IsNumber(path.valueType) || path.valueType.IsEnum))
            {
                throw new InvalidOperationException($"{path.text} holds a {path.valueType.Name}, not a number.");
            }
            owner.Write(path, ConvertTo(value, path.valueType));
        }

        private T Read<T>()
        {
            object value = owner.Read(path);
            if (value is T typed)
            {
                return typed;
            }
            if (value == null && !typeof(T).IsValueType)
            {
                return default;
            }
            throw new InvalidOperationException($"{path.text} holds a {path.valueType.Name}, not a {typeof(T).Name}.");
        }

        private void Write<T>(T value)
        {
            if (!path.valueType.IsAssignableFrom(typeof(T)))
            {
                throw new InvalidOperationException($"{path.text} holds a {path.valueType.Name}, not a {typeof(T).Name}.");
            }
            owner.Write(path, value);
        }

        private void RequireEnum()
        {
            if (!path.valueType.IsEnum)
            {
                throw new InvalidOperationException($"{path.text} holds a {path.valueType.Name}, not an enum.");
            }
        }

        private void RequireArray()
        {
            if (!isArray)
            {
                throw new InvalidOperationException($"{path.text} holds a {path.valueType.Name}, not an array or a list.");
            }
        }

        private IList ReadList()
        {
            RequireArray();
            return owner.Read(path) as IList;
        }

        /// <summary>Writes @p elements as a new array or list of the member's type.</summary>
        private void WriteList(List<object> elements)
        {
            Type elementType = PropertyPath.GetElementType(path.valueType);
            IList written;
            if (path.valueType.IsArray)
            {
                Array array = Array.CreateInstance(elementType, elements.Count);
                for (int i = 0; i < elements.Count; ++i)
                {
                    array.SetValue(elements[i], i);
                }
                written = array;
            }
            else
            {
                written = (IList)Activator.CreateInstance(path.valueType);
                foreach (object element in elements)
                {
                    written.Add(element);
                }
            }
            owner.Write(path, written);
        }

        /// <summary>A new element for the list: a default value, an empty string, or a new object of a serializable
        /// class.</summary>
        private object MakeElement()
        {
            Type elementType = PropertyPath.GetElementType(path.valueType);
            if (elementType.IsValueType)
            {
                return Activator.CreateInstance(elementType);
            }
            if (elementType == typeof(string))
            {
                return string.Empty;
            }
            if (!elementType.IsAbstract && PropertyPath.IsSerializable(elementType) &&
                elementType.GetConstructor(Type.EmptyTypes) != null)
            {
                return Activator.CreateInstance(elementType);
            }
            return null;
        }

        private static bool IsNumber(Type type)
        {
            switch (Type.GetTypeCode(type))
            {
                case TypeCode.SByte:
                case TypeCode.Byte:
                case TypeCode.Int16:
                case TypeCode.UInt16:
                case TypeCode.Int32:
                case TypeCode.UInt32:
                case TypeCode.Int64:
                case TypeCode.UInt64:
                case TypeCode.Single:
                case TypeCode.Double:
                case TypeCode.Decimal:
                    return true;
                default:
                    return false;
            }
        }

        /// <summary>@p value as a value of @p type: numbers convert, enums take their number.</summary>
        private object ConvertTo(object value, Type type)
        {
            if (value == null)
            {
                if (type.IsValueType)
                {
                    throw new InvalidOperationException($"{path.text} holds a {type.Name}, which cannot be null.");
                }
                return null;
            }
            if (type.IsInstanceOfType(value))
            {
                return value;
            }
            if (type.IsEnum && value.GetType().IsEnum)
            {
                return Enum.ToObject(type, GetEnumBits(value));
            }
            if (type.IsEnum && IsNumber(value.GetType()))
            {
                return Enum.ToObject(type, Convert.ToInt64(value, CultureInfo.InvariantCulture));
            }
            if (IsNumber(type) && (IsNumber(value.GetType()) || value.GetType().IsEnum))
            {
                return Convert.ChangeType(value, type, CultureInfo.InvariantCulture);
            }
            throw new InvalidOperationException($"{path.text} holds a {type.Name}, not a {value.GetType().Name}.");
        }

        /// <summary>The bits of the enum value @p value as a long, whatever its underlying type.</summary>
        internal static long GetEnumBits(object value)
        {
            if (Type.GetTypeCode(Enum.GetUnderlyingType(value.GetType())) == TypeCode.UInt64)
            {
                return unchecked((long)Convert.ToUInt64(value, CultureInfo.InvariantCulture));
            }
            return Convert.ToInt64(value, CultureInfo.InvariantCulture);
        }

        /// <summary>Whether @p a and @p b are the same saved value: lists element by element, dictionaries entry by
        /// entry, saved objects (<see cref="PropertyPath.IsSavedByMembers"/>) member by member, other values by
        /// Equals.</summary>
        internal static bool ValuesEqual(object a, object b)
        {
            return ValuesEqual(a, b, 0);
        }

        /// <summary>Values nested deeper than this compare as different: a saved value is a tree, and an object that
        /// holds itself would never finish.</summary>
        private const int MaxCompareDepth = 32;

        private static bool ValuesEqual(object a, object b, int depth)
        {
            if (ReferenceEquals(a, b))
            {
                return true;
            }
            if (a == null || b == null || depth > MaxCompareDepth)
            {
                return false;
            }
            if (a is IList left && b is IList right)
            {
                if (left.Count != right.Count)
                {
                    return false;
                }
                for (int i = 0; i < left.Count; ++i)
                {
                    if (!ValuesEqual(left[i], right[i], depth + 1))
                    {
                        return false;
                    }
                }
                return true;
            }
            if (a is IDictionary leftMap && b is IDictionary rightMap)
            {
                if (leftMap.Count != rightMap.Count)
                {
                    return false;
                }
                foreach (DictionaryEntry entry in leftMap)
                {
                    if (!rightMap.Contains(entry.Key) || !ValuesEqual(entry.Value, rightMap[entry.Key], depth + 1))
                    {
                        return false;
                    }
                }
                return true;
            }
            Type type = a.GetType();
            if (type != b.GetType() || !PropertyPath.IsSavedByMembers(type))
            {
                return Equals(a, b);
            }
            foreach (System.Reflection.MemberInfo member in PropertyPath.GetSavedMembers(type))
            {
                if (!ValuesEqual(PropertyPath.GetMemberValue(a, member), PropertyPath.GetMemberValue(b, member), depth + 1))
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>"fireRate" as "Fire Rate": words split at capitals, the first letter capitalized, a leading "m_" or
        /// "_" dropped.</summary>
        internal static string NicifyName(string name)
        {
            if (name.StartsWith("m_", StringComparison.Ordinal))
            {
                name = name.Substring(2);
            }
            name = name.TrimStart('_');
            var text = new StringBuilder();
            for (int i = 0; i < name.Length; ++i)
            {
                char c = name[i];
                bool startsWord = i > 0 && char.IsUpper(c) && (!char.IsUpper(name[i - 1]) ||
                                                              (i + 1 < name.Length && char.IsLower(name[i + 1])));
                if (startsWord)
                {
                    text.Append(' ');
                }
                text.Append(i == 0 ? char.ToUpperInvariant(c) : c);
            }
            return text.ToString();
        }
    }
}
