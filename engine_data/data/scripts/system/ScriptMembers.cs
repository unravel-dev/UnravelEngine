using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Text;

namespace Unravel.Core
{
    /// <summary>
    /// Describes how the Inspector shows the members of a type: the <see cref="PropertyAttribute"/> attributes of its
    /// fields and properties, read once for the host, which keeps the answer while the scripts stay loaded.
    /// </summary>
    /// <remarks>
    /// Keeps nothing between calls, so it holds no game types when a library unloads.
    /// </remarks>
    internal static class ScriptMembers
    {
        private const BindingFlags DeclaredMembers =
            BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.DeclaredOnly;

        /// <summary>
        /// Lists the members of <paramref name="type"/> and its base types that carry an attribute deriving from
        /// <see cref="PropertyAttribute"/> or hold an enum marked [Flags], one line per fact, fields separated by
        /// tabs. Each member starts with "member, name, order"; the lines after it, up to the next member, are its own:
        /// "flags" (the member's enum is marked [Flags]); "hide"; "header, text"; "space, height"; "tooltip, text";
        /// "label, text"; "range, min, max"; "min, value"; "max, value"; "step, value"; "read_only"; "delayed";
        /// "foldable"; "text_area, min lines, max lines";
        /// "color_usage, shows alpha (0 or 1), hdr (0 or 1)"; "help, None|Info|Warning|Error, text";
        /// "condition, show|hide|enable|disable, member, field|property, the type the member is read as (Boolean or the
        /// integer type of the member or of its enum: SByte to UInt64), flags enum (0 or 1), values as integers,
        /// ','-separated".
        /// A line "warning, message" names an attribute the Inspector cannot follow. A line break in a text is the unit
        /// separator character.
        /// </summary>
        /// <param name="type">The type whose members are described.</param>
        internal static string internal_n2m_describe(Type type)
        {
            var text = new StringBuilder();
            if (type == null)
            {
                return "";
            }
            Dictionary<string, MemberInfo> members = GetMembers(type);
            foreach (MemberInfo member in members.Values)
            {
                PropertyAttribute[] attributes = member.GetCustomAttributes(typeof(PropertyAttribute), true)
                                                       .Cast<PropertyAttribute>()
                                                       .ToArray();
                bool isFlags = IsFlagsEnum(GetMemberType(member));
                if (attributes.Length == 0 && !isFlags)
                {
                    continue;
                }
                AppendMember(text, type, member, attributes, isFlags, members);
            }
            return text.ToString();
        }

        /// <summary>
        /// The instance fields and properties of <paramref name="type"/> and its base types by name, a derived
        /// type's member before a base type's of the same name, in the order the Inspector draws them.
        /// </summary>
        private static Dictionary<string, MemberInfo> GetMembers(Type type)
        {
            var members = new Dictionary<string, MemberInfo>();
            for (Type current = type; current != null && current != typeof(object); current = current.BaseType)
            {
                foreach (FieldInfo field in current.GetFields(DeclaredMembers))
                {
                    if (!members.ContainsKey(field.Name))
                    {
                        members.Add(field.Name, field);
                    }
                }
                foreach (PropertyInfo property in current.GetProperties(DeclaredMembers))
                {
                    if (property.GetIndexParameters().Length == 0 && !members.ContainsKey(property.Name))
                    {
                        members.Add(property.Name, property);
                    }
                }
            }
            return members;
        }

        private static void AppendMember(StringBuilder text,
                                         Type type,
                                         MemberInfo member,
                                         PropertyAttribute[] attributes,
                                         bool isFlags,
                                         Dictionary<string, MemberInfo> members)
        {
            var order = attributes.OfType<OrderAttribute>().FirstOrDefault();
            AppendLine(text, "member", member.Name, Format(order?.order ?? 0));
            if (isFlags)
            {
                AppendLine(text, "flags");
            }
            foreach (PropertyAttribute attribute in attributes)
            {
                switch (attribute)
                {
                    case HideAttribute _:
                        AppendLine(text, "hide");
                        break;
                    case HeaderAttribute header:
                        AppendLine(text, "header", header.header);
                        break;
                    case SpaceAttribute space:
                        AppendLine(text, "space", Format(space.height));
                        break;
                    case TooltipAttribute tooltip:
                        AppendLine(text, "tooltip", tooltip.tooltip);
                        break;
                    case LabelAttribute label:
                        AppendLine(text, "label", label.text);
                        break;
                    case RangeAttribute range:
                        AppendLine(text, "range", Format(range.min), Format(range.max));
                        break;
                    case MinAttribute min:
                        AppendLine(text, "min", Format(min.min));
                        break;
                    case MaxAttribute max:
                        AppendLine(text, "max", Format(max.max));
                        break;
                    case StepAttribute step:
                        AppendLine(text, "step", Format(step.step));
                        break;
                    case ReadOnlyAttribute _:
                        AppendLine(text, "read_only");
                        break;
                    case DelayedAttribute _:
                        AppendLine(text, "delayed");
                        break;
                    case FoldableAttribute _:
                        AppendLine(text, "foldable");
                        break;
                    case TextAreaAttribute area:
                        int minLines = Math.Max(1, area.minLines);
                        AppendLine(text, "text_area", Format(minLines), Format(Math.Max(minLines, area.maxLines)));
                        break;
                    case ColorUsageAttribute usage:
                        AppendLine(text, "color_usage", usage.showAlpha ? "1" : "0", usage.hdr ? "1" : "0");
                        break;
                    case HelpBoxAttribute help:
                        AppendLine(text, "help", help.type.ToString(), help.text);
                        break;
                    case ConditionAttribute condition:
                        AppendCondition(text, type, member, condition, members);
                        break;
                }
            }
        }

        private static void AppendCondition(StringBuilder text,
                                            Type type,
                                            MemberInfo member,
                                            ConditionAttribute condition,
                                            Dictionary<string, MemberInfo> members)
        {
            string attributeName = condition.GetType().Name.Replace("Attribute", "");
            string where = $"{NativeName(type)}.{member.Name} has [{attributeName}(\"{condition.member}\")]";
            if (string.IsNullOrEmpty(condition.member) || !members.TryGetValue(condition.member, out MemberInfo read))
            {
                AppendLine(text, "warning", $"{where}, but the type has no field or property of that name, so the row " +
                                            "always shows and stays editable.");
                return;
            }
            Type readType = GetMemberType(read);
            if (!IsConditionType(readType))
            {
                AppendLine(text, "warning", $"{where}, but that member is a {readType.Name}, not a bool, an enum or an " +
                                            "integer, so the row always shows and stays editable.");
                return;
            }
            var values = new List<string>();
            foreach (object value in condition.values)
            {
                if (!TryConvert(value, out long converted))
                {
                    AppendLine(text, "warning", $"{where} with the value {value ?? "null"}, which is not a bool, an enum " +
                                                "or an integer, so the row always shows and stays editable.");
                    return;
                }
                values.Add(Format(converted));
            }
            string kind = condition is ShowIfAttribute ? "show" :
                          condition is HideIfAttribute ? "hide" :
                          condition is EnableIfAttribute ? "enable" : "disable";
            bool isFlags = IsFlagsEnum(readType);
            Type valueType = readType.IsEnum ? Enum.GetUnderlyingType(readType) : readType;
            AppendLine(text, "condition", kind, condition.member, read is FieldInfo ? "field" : "property", valueType.Name,
                       isFlags ? "1" : "0", string.Join(",", values));
        }

        private static Type GetMemberType(MemberInfo member)
        {
            return member is FieldInfo field ? field.FieldType : ((PropertyInfo)member).PropertyType;
        }

        private static bool IsFlagsEnum(Type type)
        {
            return type.IsEnum && type.IsDefined(typeof(FlagsAttribute), false);
        }

        private static bool IsConditionType(Type type)
        {
            return type == typeof(bool) || type.IsEnum || type == typeof(sbyte) || type == typeof(byte) ||
                   type == typeof(short) || type == typeof(ushort) || type == typeof(int) || type == typeof(uint) ||
                   type == typeof(long) || type == typeof(ulong);
        }

        /// <summary>
        /// A condition's value as the Inspector compares it: bools as 0 and 1, enums by their number.
        /// </summary>
        private static bool TryConvert(object value, out long converted)
        {
            converted = 0;
            if (value is Enum)
            {
                value = Convert.ChangeType(value, Enum.GetUnderlyingType(value.GetType()), CultureInfo.InvariantCulture);
            }
            switch (value)
            {
                case bool b: converted = b ? 1 : 0; return true;
                case sbyte v: converted = v; return true;
                case byte v: converted = v; return true;
                case short v: converted = v; return true;
                case ushort v: converted = v; return true;
                case int v: converted = v; return true;
                case uint v: converted = v; return true;
                case long v: converted = v; return true;
                case ulong v: converted = unchecked((long)v); return true;
                default: return false;
            }
        }

        private static string Format(float value)
        {
            return value.ToString("R", CultureInfo.InvariantCulture);
        }

        private static string Format(long value)
        {
            return value.ToString(CultureInfo.InvariantCulture);
        }

        /// <summary>The type's full name as the native side names it: nested types with '.'.</summary>
        private static string NativeName(Type type)
        {
            return (type.FullName ?? type.Name).Replace('+', '.');
        }

        /// <summary>
        /// Appends one line of fields. A line break inside a field (a tooltip's paragraphs) becomes the unit separator
        /// character, which the host turns back into a line break.
        /// </summary>
        private static void AppendLine(StringBuilder text, params string[] fields)
        {
            for (int i = 0; i < fields.Length; i++)
            {
                if (i > 0)
                {
                    text.Append('\t');
                }
                string field = (fields[i] ?? "").Replace('\t', ' ').Replace("\r\n", "\n").Replace('\r', '\n');
                text.Append(field.Replace('\n', '\u001F'));
            }
            text.Append('\n');
        }
    }
}
