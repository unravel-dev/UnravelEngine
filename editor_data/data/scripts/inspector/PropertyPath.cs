using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Text;
using Unravel.Core;

namespace Unravel.EditorTools
{
    /// <summary>
    /// A path from a script to one of its saved values: member names joined by dots, and list or array elements by
    /// their index in brackets ("waves[2].delay"). Reads and writes values by reflection.
    /// </summary>
    internal sealed class PropertyPath
    {
        /// <summary>One step of a path: a member, or an element by index.</summary>
        internal struct Step
        {
            internal string member;
            internal int index;

            internal bool isElement => member == null;
        }

        internal readonly string text;
        internal readonly Step[] steps;
        /// <summary>The declared type of the value at the path.</summary>
        internal readonly Type valueType;
        /// <summary>The member each member step names, null for elements.</summary>
        internal readonly MemberInfo[] members;

        private PropertyPath(string text, Step[] steps, Type valueType, MemberInfo[] members)
        {
            this.text = text;
            this.steps = steps;
            this.valueType = valueType;
            this.members = members;
        }

        /// <summary>The path @p text names in scripts of @p rootType, or null when no saved value has it.</summary>
        internal static PropertyPath Find(Type rootType, string text)
        {
            Step[] steps = Parse(text);
            if (steps == null || steps.Length == 0 || steps[0].isElement)
            {
                return null;
            }
            Type type = rootType;
            var members = new MemberInfo[steps.Length];
            for (int i = 0; i < steps.Length; ++i)
            {
                if (steps[i].isElement)
                {
                    type = GetElementType(type);
                }
                else
                {
                    members[i] = FindMember(type, steps[i].member);
                    type = members[i] == null ? null : GetMemberType(members[i]);
                }
                if (type == null)
                {
                    return null;
                }
            }
            return new PropertyPath(Format(steps), steps, type, members);
        }

        /// <summary>This path with @p relative appended, or null when no saved value has it.</summary>
        internal PropertyPath Append(Type rootType, string relative)
        {
            if (string.IsNullOrEmpty(relative))
            {
                return null;
            }
            return Find(rootType, relative[0] == '[' ? text + relative : text + "." + relative);
        }

        /// <summary>Whether every step of this path is a member: the default rows can draw it.</summary>
        internal bool HasOnlyMembers()
        {
            foreach (Step step in steps)
            {
                if (step.isElement)
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>The member names of the path, in order.</summary>
        internal string[] GetMemberNames()
        {
            var names = new string[steps.Length];
            for (int i = 0; i < steps.Length; ++i)
            {
                names[i] = steps[i].member;
            }
            return names;
        }

        /// <summary>The path's segments as the Inspector's override paths name them: a member's name, an element's
        /// index in brackets.</summary>
        internal string[] GetSegments()
        {
            var segments = new string[steps.Length];
            for (int i = 0; i < steps.Length; ++i)
            {
                segments[i] = steps[i].isElement ? "[" + steps[i].index.ToString(CultureInfo.InvariantCulture) + "]"
                                                 : steps[i].member;
            }
            return segments;
        }

        /// <summary>Whether @p other starts with every step of this path.</summary>
        internal bool IsPrefixOf(PropertyPath other)
        {
            if (other.steps.Length < steps.Length)
            {
                return false;
            }
            for (int i = 0; i < steps.Length; ++i)
            {
                if (steps[i].member != other.steps[i].member || steps[i].index != other.steps[i].index)
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>Whether a member on the path cannot be written: a read-only field, a property without a public
        /// setter, or a member marked [ReadOnly].</summary>
        internal bool IsReadOnly()
        {
            foreach (MemberInfo member in members)
            {
                if (member == null)
                {
                    continue;
                }
                if (member.IsDefined(typeof(ReadOnlyAttribute), true))
                {
                    return true;
                }
                if (member is FieldInfo field && (field.IsInitOnly || field.IsLiteral))
                {
                    return true;
                }
                if (member is PropertyInfo property && property.GetSetMethod() == null)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>The attribute @p T of the last member of the path, or null.</summary>
        internal T GetAttribute<T>() where T : Attribute
        {
            MemberInfo member = members[members.Length - 1];
            return member == null ? null : member.GetCustomAttribute<T>(true);
        }

        /// <summary>The value at the path from @p root, steps [@p from, end); null when a value on the way is null or an
        /// index is out of range.</summary>
        internal object Get(object root, int from = 0)
        {
            object value = root;
            for (int i = from; i < steps.Length && value != null; ++i)
            {
                value = GetStep(value, steps[i], members[i]);
            }
            return value;
        }

        /// <summary>Writes @p value at the path into @p root in place, writing changed struct copies back up the path.
        /// </summary>
        internal void Set(object root, object value)
        {
            SetFrom(root, 0, value);
        }

        /// <summary>A copy of @p container with @p value at steps [@p from, end): every object on the way is copied, so
        /// nothing @p container shares changes.</summary>
        internal object With(object container, int from, object value)
        {
            if (from == steps.Length)
            {
                return value;
            }
            object copy = ShallowCopy(container);
            if (copy == null)
            {
                return null;
            }
            object child = GetStep(copy, steps[from], members[from]);
            SetStep(copy, steps[from], members[from], With(child, from + 1, value));
            return copy;
        }

        private object SetFrom(object container, int from, object value)
        {
            if (container == null)
            {
                return null;
            }
            if (from == steps.Length - 1)
            {
                SetStep(container, steps[from], members[from], value);
                return container;
            }
            object child = GetStep(container, steps[from], members[from]);
            object written = SetFrom(child, from + 1, value);
            // A struct comes back as a changed copy; a class was changed in place and is written back as it is.
            if (written != null && written.GetType().IsValueType)
            {
                SetStep(container, steps[from], members[from], written);
            }
            return container;
        }

        private static object GetStep(object container, Step step, MemberInfo member)
        {
            if (!step.isElement)
            {
                return GetMemberValue(container, member);
            }
            if (container is IList list && step.index >= 0 && step.index < list.Count)
            {
                return list[step.index];
            }
            return null;
        }

        private static void SetStep(object container, Step step, MemberInfo member, object value)
        {
            if (!step.isElement)
            {
                if (member is FieldInfo field)
                {
                    field.SetValue(container, value);
                }
                else
                {
                    ((PropertyInfo)member).SetValue(container, value);
                }
                return;
            }
            if (container is IList list && step.index >= 0 && step.index < list.Count)
            {
                list[step.index] = value;
            }
        }

        /// <summary>A copy of @p value one level deep: an array or list with the same elements, an object with the same
        /// member values.</summary>
        private static object ShallowCopy(object value)
        {
            if (value == null)
            {
                return null;
            }
            if (value is Array array)
            {
                return array.Clone();
            }
            if (value is IList list && value.GetType().GetConstructor(Type.EmptyTypes) != null)
            {
                var copy = (IList)Activator.CreateInstance(value.GetType());
                foreach (object element in list)
                {
                    copy.Add(element);
                }
                return copy;
            }
            return MemberwiseCloneMethod.Invoke(value, null);
        }

        /// <summary>A copy of @p value that shares nothing a change could reach: arrays, lists, dictionaries and saved
        /// objects and structs (<see cref="IsSavedByMembers"/>) are copied with what they hold; strings, numbers,
        /// other structs, assets and other objects are kept. An object held twice is copied once, and a dictionary's
        /// keys are kept.</summary>
        internal static object DeepCopy(object value)
        {
            return DeepCopy(value, new Dictionary<object, object>(ReferenceEqualityComparer.Instance));
        }

        private static object DeepCopy(object value, Dictionary<object, object> copies)
        {
            if (value == null || value is string || (value.GetType().IsValueType && !IsSavedByMembers(value.GetType())))
            {
                return value;
            }
            if (copies.TryGetValue(value, out object done))
            {
                return done;
            }
            Type type = value.GetType();
            if (value is Array array)
            {
                var copiedArray = (Array)array.Clone();
                copies[value] = copiedArray;
                if (array.Rank == 1)
                {
                    for (int i = 0; i < array.Length; ++i)
                    {
                        copiedArray.SetValue(DeepCopy(array.GetValue(i), copies), i);
                    }
                }
                return copiedArray;
            }
            bool isMadeEmpty = type.GetConstructor(Type.EmptyTypes) != null;
            if (value is IList list && isMadeEmpty)
            {
                var copiedList = (IList)Activator.CreateInstance(type);
                copies[value] = copiedList;
                foreach (object element in list)
                {
                    copiedList.Add(DeepCopy(element, copies));
                }
                return copiedList;
            }
            if (value is IDictionary dictionary && isMadeEmpty)
            {
                var copiedDictionary = (IDictionary)Activator.CreateInstance(type);
                copies[value] = copiedDictionary;
                foreach (DictionaryEntry entry in dictionary)
                {
                    copiedDictionary[entry.Key] = DeepCopy(entry.Value, copies);
                }
                return copiedDictionary;
            }
            if (!IsSavedByMembers(type))
            {
                return value;
            }
            object copy = MemberwiseCloneMethod.Invoke(value, null);
            copies[value] = copy;
            for (Type declaring = type; declaring != null && declaring != typeof(object); declaring = declaring.BaseType)
            {
                const BindingFlags flags =
                    BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
                foreach (FieldInfo field in declaring.GetFields(flags))
                {
                    if (!field.FieldType.IsValueType)
                    {
                        field.SetValue(copy, DeepCopy(field.GetValue(copy), copies));
                    }
                }
            }
            return copy;
        }

        /// <summary>Whether @p type is a class or struct marked [Serializable]: the script's saved values hold its
        /// members.</summary>
        internal static bool IsSerializable(Type type)
        {
            return !type.IsPrimitive && !type.IsEnum && type.IsDefined(typeof(SerializableAttribute), false);
        }

        /// <summary>Whether a saved value of @p type is its members: a [Serializable] class or struct of the project or
        /// the engine, and a Gradient, which is saved by its keys. The system library's types are not.</summary>
        internal static bool IsSavedByMembers(Type type)
        {
            if (type == typeof(Gradient))
            {
                return true;
            }
            return IsSerializable(type) && type.Assembly != typeof(object).Assembly;
        }

        /// <summary>The saved members of @p type: its public instance fields and public properties with a getter,
        /// without [Hide].</summary>
        internal static IEnumerable<MemberInfo> GetSavedMembers(Type type)
        {
            const BindingFlags flags = BindingFlags.Public | BindingFlags.Instance;
            foreach (FieldInfo field in type.GetFields(flags))
            {
                if (IsSaved(field))
                {
                    yield return field;
                }
            }
            foreach (PropertyInfo property in type.GetProperties(flags))
            {
                if (IsSaved(property))
                {
                    yield return property;
                }
            }
        }

        /// <summary>The value of the field or property @p member of @p container.</summary>
        internal static object GetMemberValue(object container, MemberInfo member)
        {
            return member is FieldInfo field ? field.GetValue(container) : ((PropertyInfo)member).GetValue(container);
        }

        private static readonly MethodInfo MemberwiseCloneMethod =
            typeof(object).GetMethod("MemberwiseClone", BindingFlags.Instance | BindingFlags.NonPublic);

        /// <summary>The element type of an array or a list type, or null.</summary>
        internal static Type GetElementType(Type type)
        {
            if (type == null)
            {
                return null;
            }
            if (type.IsArray)
            {
                return type.GetElementType();
            }
            if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>))
            {
                return type.GetGenericArguments()[0];
            }
            return null;
        }

        /// <summary>A saved member of @p type named @p name: a public instance field or a public property with a
        /// getter, without [Hide].</summary>
        internal static MemberInfo FindMember(Type type, string name)
        {
            const BindingFlags flags = BindingFlags.Public | BindingFlags.Instance;
            MemberInfo member = (MemberInfo)type.GetField(name, flags) ?? type.GetProperty(name, flags);
            return member != null && IsSaved(member) ? member : null;
        }

        /// <summary>Whether the public member @p member is saved: not [Hide], and a property has a getter and no
        /// index.</summary>
        private static bool IsSaved(MemberInfo member)
        {
            if (member.IsDefined(typeof(HideAttribute), true))
            {
                return false;
            }
            return !(member is PropertyInfo property) ||
                   (property.GetGetMethod() != null && property.GetIndexParameters().Length == 0);
        }

        internal static Type GetMemberType(MemberInfo member)
        {
            return member is FieldInfo field ? field.FieldType : ((PropertyInfo)member).PropertyType;
        }

        private static Step[] Parse(string text)
        {
            if (string.IsNullOrEmpty(text))
            {
                return null;
            }
            var steps = new List<Step>();
            int at = 0;
            while (at < text.Length)
            {
                char c = text[at];
                if (c == '.' || c == '/')
                {
                    if (steps.Count == 0 || at + 1 >= text.Length)
                    {
                        return null;
                    }
                    ++at;
                    continue;
                }
                if (c == '[')
                {
                    int end = text.IndexOf(']', at);
                    if (end < 0 || !int.TryParse(text.Substring(at + 1, end - at - 1), NumberStyles.None,
                                                 CultureInfo.InvariantCulture, out int index))
                    {
                        return null;
                    }
                    steps.Add(new Step { index = index });
                    at = end + 1;
                    continue;
                }
                int stop = at;
                while (stop < text.Length && text[stop] != '.' && text[stop] != '/' && text[stop] != '[')
                {
                    ++stop;
                }
                steps.Add(new Step { member = text.Substring(at, stop - at), index = -1 });
                at = stop;
            }
            return steps.ToArray();
        }

        private static string Format(Step[] steps)
        {
            var text = new StringBuilder();
            foreach (Step step in steps)
            {
                if (step.isElement)
                {
                    text.Append('[').Append(step.index.ToString(CultureInfo.InvariantCulture)).Append(']');
                }
                else
                {
                    if (text.Length > 0)
                    {
                        text.Append('.');
                    }
                    text.Append(step.member);
                }
            }
            return text.ToString();
        }
    }
}
