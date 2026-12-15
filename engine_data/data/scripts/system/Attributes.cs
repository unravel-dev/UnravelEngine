using System;

namespace Unravel.Core
{
    /// <summary>
    /// The base of the attributes that change how the Inspector shows a public field or property of a script: its
    /// label, its range, the rows around it and when it shows. They change nothing in a game: the values are saved and
    /// read as without them.
    /// </summary>
    public abstract class PropertyAttribute : Attribute
    {
    }

    /// <summary>
    /// Specifies a range for a numeric field or property: the Inspector keeps an edit inside it.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class RangeAttribute : PropertyAttribute
    {
        /// <summary>
        /// The minimum value of the range.
        /// </summary>
        public readonly float min;

        /// <summary>
        /// The maximum value of the range.
        /// </summary>
        public readonly float max;

        /// <summary>
        /// Initializes a new instance of the <see cref="RangeAttribute"/> class.
        /// </summary>
        /// <param name="min">The minimum value of the range.</param>
        /// <param name="max">The maximum value of the range.</param>
        public RangeAttribute(float min, float max)
        {
            this.min = min;
            this.max = max;
        }
    }

    /// <summary>
    /// Specifies the maximum allowable value for a numeric field or property.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class MaxAttribute : PropertyAttribute
    {
        /// <summary>
        /// The maximum allowable value.
        /// </summary>
        public readonly float max;

        /// <summary>
        /// Initializes a new instance of the <see cref="MaxAttribute"/> class.
        /// </summary>
        /// <param name="max">The maximum allowable value.</param>
        public MaxAttribute(float max)
        {
            this.max = max;
        }
    }

    /// <summary>
    /// Specifies the minimum allowable value for a numeric field or property.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class MinAttribute : PropertyAttribute
    {
        /// <summary>
        /// The minimum allowable value.
        /// </summary>
        public readonly float min;

        /// <summary>
        /// Initializes a new instance of the <see cref="MinAttribute"/> class.
        /// </summary>
        /// <param name="min">The minimum allowable value.</param>
        public MinAttribute(float min)
        {
            this.min = min;
        }
    }

    /// <summary>
    /// Specifies how far a drag moves a numeric field or property, per pixel.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class StepAttribute : PropertyAttribute
    {
        /// <summary>
        /// The step increment value.
        /// </summary>
        public readonly float step;

        /// <summary>
        /// Initializes a new instance of the <see cref="StepAttribute"/> class.
        /// </summary>
        /// <param name="step">The step increment value.</param>
        public StepAttribute(float step)
        {
            this.step = step;
        }
    }

    /// <summary>
    /// Adds a tooltip to a field or property, providing a brief description or hint.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class TooltipAttribute : PropertyAttribute
    {
        /// <summary>
        /// The text of the tooltip.
        /// </summary>
        public readonly string tooltip;

        /// <summary>
        /// Initializes a new instance of the <see cref="TooltipAttribute"/> class.
        /// </summary>
        /// <param name="tooltip">The text of the tooltip.</param>
        public TooltipAttribute(string tooltip)
        {
            this.tooltip = tooltip;
        }
    }

    /// <summary>
    /// Puts a title row above a field or property: bold text on a separator line, which starts a group of rows.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class HeaderAttribute : PropertyAttribute
    {
        /// <summary>
        /// The text of the header.
        /// </summary>
        public readonly string header;

        /// <summary>
        /// Initializes a new instance of the <see cref="HeaderAttribute"/> class.
        /// </summary>
        /// <param name="header">The text of the header.</param>
        public HeaderAttribute(string header)
        {
            this.header = header;
        }
    }

    /// <summary>
    /// Shows a nested serializable object as a foldout the user can collapse, instead of a section titled with the
    /// member's name.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class FoldableAttribute : PropertyAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="FoldableAttribute"/> class.
        /// </summary>
        public FoldableAttribute()
        {
        }
    }

    /// <summary>
    /// Keeps the value of a renamed field or property: scenes, prefabs and saves written before the rename hold it
    /// under the former name, and it loads from there while the file has no value under the new one. Saving writes
    /// the new name.
    /// </summary>
    /// <example><code>
    /// [FormerName("hp")]
    /// public int health;
    /// </code></example>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class FormerNameAttribute : Attribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="FormerNameAttribute"/> class.
        /// </summary>
        /// <param name="name">The member's name before the rename.</param>
        public FormerNameAttribute(string name)
        {
            this.name = name;
        }

        /// <summary>The member's name before the rename.</summary>
        public string name { get; }
    }

    /// <summary>
    /// Hides a field or property from the Inspector and from saving: the member keeps the value its code gives it.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class HideAttribute : PropertyAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="HideAttribute"/> class.
        /// </summary>
        public HideAttribute()
        {
        }
    }

    /// <summary>
    /// Leaves a gap above a field or property in the Inspector, to set groups of rows apart.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class SpaceAttribute : PropertyAttribute
    {
        /// <summary>
        /// The height of the gap, in pixels at a display scale of 100%.
        /// </summary>
        public readonly float height;

        /// <summary>
        /// Initializes a new instance of the <see cref="SpaceAttribute"/> class with a gap of 8 pixels.
        /// </summary>
        public SpaceAttribute()
        {
            height = 8.0f;
        }

        /// <summary>
        /// Initializes a new instance of the <see cref="SpaceAttribute"/> class.
        /// </summary>
        /// <param name="height">The height of the gap, in pixels at a display scale of 100%.</param>
        public SpaceAttribute(float height)
        {
            this.height = height;
        }
    }

    /// <summary>
    /// Shows a string field or property as a box of several lines that wraps its words. The box grows with its text
    /// from <see cref="minLines"/> to <see cref="maxLines"/> lines, then scrolls.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class TextAreaAttribute : PropertyAttribute
    {
        /// <summary>
        /// The lines the box shows at least.
        /// </summary>
        public readonly int minLines;

        /// <summary>
        /// The lines the box grows to before it scrolls.
        /// </summary>
        public readonly int maxLines;

        /// <summary>
        /// Initializes a new instance of the <see cref="TextAreaAttribute"/> class with a box of 3 lines.
        /// </summary>
        public TextAreaAttribute()
        {
            minLines = 3;
            maxLines = 3;
        }

        /// <summary>
        /// Initializes a new instance of the <see cref="TextAreaAttribute"/> class.
        /// </summary>
        /// <param name="minLines">The lines the box shows at least.</param>
        /// <param name="maxLines">The lines the box grows to before it scrolls.</param>
        public TextAreaAttribute(int minLines, int maxLines)
        {
            this.minLines = minLines;
            this.maxLines = maxLines;
        }
    }

    /// <summary>
    /// Sets how the Inspector edits a <see cref="Color"/> field or property: without its alpha, or as a high dynamic
    /// range color whose channels go above 1.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class ColorUsageAttribute : PropertyAttribute
    {
        /// <summary>
        /// Whether the Inspector shows and edits the alpha.
        /// </summary>
        public readonly bool showAlpha;

        /// <summary>
        /// Whether the channels go above 1, for colors that light the scene.
        /// </summary>
        public readonly bool hdr;

        /// <summary>
        /// Initializes a new instance of the <see cref="ColorUsageAttribute"/> class.
        /// </summary>
        /// <param name="showAlpha">Whether the Inspector shows and edits the alpha.</param>
        public ColorUsageAttribute(bool showAlpha)
        {
            this.showAlpha = showAlpha;
        }

        /// <summary>
        /// Initializes a new instance of the <see cref="ColorUsageAttribute"/> class.
        /// </summary>
        /// <param name="showAlpha">Whether the Inspector shows and edits the alpha.</param>
        /// <param name="hdr">Whether the channels go above 1.</param>
        public ColorUsageAttribute(bool showAlpha, bool hdr)
        {
            this.showAlpha = showAlpha;
            this.hdr = hdr;
        }
    }

    /// <summary>
    /// Shows a field or property in the Inspector without letting it be edited there: for values the script computes.
    /// Code, tools and saved files still set it.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class ReadOnlyAttribute : PropertyAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="ReadOnlyAttribute"/> class.
        /// </summary>
        public ReadOnlyAttribute()
        {
        }
    }

    /// <summary>
    /// Gives a field or property's Inspector row its own label in place of the member's name, which saved files and
    /// tools keep using.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class LabelAttribute : PropertyAttribute
    {
        /// <summary>
        /// The text of the label.
        /// </summary>
        public readonly string text;

        /// <summary>
        /// Initializes a new instance of the <see cref="LabelAttribute"/> class.
        /// </summary>
        /// <param name="text">The text of the label.</param>
        public LabelAttribute(string text)
        {
            this.text = text;
        }
    }

    /// <summary>
    /// Writes an Inspector edit of a field or property when the edit ends (Enter, a click elsewhere, the end of a
    /// drag) instead of at each keystroke or drag step, so <c>OnValidate</c> and the game see the finished value.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class DelayedAttribute : PropertyAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="DelayedAttribute"/> class.
        /// </summary>
        public DelayedAttribute()
        {
        }
    }

    /// <summary>
    /// The base of the attributes that show, hide, enable or disable an Inspector row by the value of another member
    /// of the same object.
    /// </summary>
    /// <remarks>
    /// The member is a field or property of the object whose type is a bool, an enum or an integer. Without values, the
    /// condition holds while the member is true or not zero. With values, it holds while the member equals one of
    /// them; for an enum marked <see cref="FlagsAttribute"/>, while it has all the flags of one of them. The Inspector
    /// reads the member as it reads the row's own value and calls no method of the script.
    /// </remarks>
    public abstract class ConditionAttribute : PropertyAttribute
    {
        /// <summary>
        /// The name of the member the condition reads: use <c>nameof</c>.
        /// </summary>
        public readonly string member;

        /// <summary>
        /// The values the member is compared with; empty to test whether it is true or not zero.
        /// </summary>
        public readonly object[] values;

        /// <summary>
        /// Initializes a condition on <paramref name="member"/>.
        /// </summary>
        /// <param name="member">The name of the member the condition reads.</param>
        /// <param name="values">The values the member is compared with; none to test whether it is true or not zero.</param>
        protected ConditionAttribute(string member, object[] values)
        {
            this.member = member;
            this.values = values ?? Array.Empty<object>();
        }
    }

    /// <summary>
    /// Shows a field or property's Inspector row only while a condition on another member holds, as
    /// <c>[ShowIf(nameof(useAmmo))]</c> or <c>[ShowIf(nameof(mode), FireMode.Burst)]</c>. A row with several
    /// conditions shows while all of them hold. See <see cref="ConditionAttribute"/>.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class ShowIfAttribute : ConditionAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="ShowIfAttribute"/> class.
        /// </summary>
        /// <param name="member">The name of the member the condition reads: use <c>nameof</c>.</param>
        /// <param name="values">The values the member is compared with; none to test whether it is true or not zero.</param>
        public ShowIfAttribute(string member, params object[] values) : base(member, values)
        {
        }
    }

    /// <summary>
    /// Hides a field or property's Inspector row while a condition on another member holds. See
    /// <see cref="ConditionAttribute"/>.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class HideIfAttribute : ConditionAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="HideIfAttribute"/> class.
        /// </summary>
        /// <param name="member">The name of the member the condition reads: use <c>nameof</c>.</param>
        /// <param name="values">The values the member is compared with; none to test whether it is true or not zero.</param>
        public HideIfAttribute(string member, params object[] values) : base(member, values)
        {
        }
    }

    /// <summary>
    /// Lets a field or property be edited in the Inspector only while a condition on another member holds; otherwise
    /// its row shows read only. See <see cref="ConditionAttribute"/>.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class EnableIfAttribute : ConditionAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="EnableIfAttribute"/> class.
        /// </summary>
        /// <param name="member">The name of the member the condition reads: use <c>nameof</c>.</param>
        /// <param name="values">The values the member is compared with; none to test whether it is true or not zero.</param>
        public EnableIfAttribute(string member, params object[] values) : base(member, values)
        {
        }
    }

    /// <summary>
    /// Shows a field or property's Inspector row read only while a condition on another member holds. See
    /// <see cref="ConditionAttribute"/>.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class DisableIfAttribute : ConditionAttribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="DisableIfAttribute"/> class.
        /// </summary>
        /// <param name="member">The name of the member the condition reads: use <c>nameof</c>.</param>
        /// <param name="values">The values the member is compared with; none to test whether it is true or not zero.</param>
        public DisableIfAttribute(string member, params object[] values) : base(member, values)
        {
        }
    }

    /// <summary>
    /// What a help box says about the row it sits under.
    /// </summary>
    public enum MessageType
    {
        /// <summary>
        /// Plain text, without an icon.
        /// </summary>
        None,

        /// <summary>
        /// What the value means or does.
        /// </summary>
        Info,

        /// <summary>
        /// What to watch for when the value is changed.
        /// </summary>
        Warning,

        /// <summary>
        /// What breaks when the value is wrong.
        /// </summary>
        Error
    }

    /// <summary>
    /// Shows a box of text under a field or property's Inspector row: what the value means, or what to watch for when
    /// changing it. The text is fixed; <c>WarnField</c> in <c>OnValidate</c> warns about the value the row holds.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class HelpBoxAttribute : PropertyAttribute
    {
        /// <summary>
        /// The text of the box, in full sentences.
        /// </summary>
        public readonly string text;

        /// <summary>
        /// The kind of message: its icon and color.
        /// </summary>
        public readonly MessageType type;

        /// <summary>
        /// Initializes a new instance of the <see cref="HelpBoxAttribute"/> class.
        /// </summary>
        /// <param name="text">The text of the box, in full sentences.</param>
        /// <param name="type">The kind of message: its icon and color.</param>
        public HelpBoxAttribute(string text, MessageType type = MessageType.Info)
        {
            this.text = text;
            this.type = type;
        }
    }

    /// <summary>
    /// Sets where a field or property's row sits among the script's rows: lower first. Members without one are at 0,
    /// and members with the same order keep the order they are declared in, fields before properties.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class OrderAttribute : PropertyAttribute
    {
        /// <summary>
        /// The row's place: lower first.
        /// </summary>
        public readonly int order;

        /// <summary>
        /// Initializes a new instance of the <see cref="OrderAttribute"/> class.
        /// </summary>
        /// <param name="order">The row's place: lower first.</param>
        public OrderAttribute(int order)
        {
            this.order = order;
        }
    }

    /// <summary>
    /// Adds an item to the menu of a script field or property's Inspector row (a right-click on its label) that runs a
    /// method of the script, as <c>[ContextMenuItem("Reset To Default", nameof(ResetRange))]</c>.
    /// </summary>
    /// <remarks>
    /// The method is an instance method of the script component, of any visibility, without parameters, that returns no
    /// task, awaitable or coroutine. It runs on each selected entity that carries the script, and in edit mode what it
    /// changes in the scene is one undo step named after the item, as a <see cref="ContextMenuAttribute"/> command's
    /// run is. The scripts_run_command MCP tool runs it too. Only the members of a script component get the item.
    /// </remarks>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class ContextMenuItemAttribute : PropertyAttribute
    {
        /// <summary>
        /// The text of the item in the menu and the name of its undo step.
        /// </summary>
        public readonly string name;

        /// <summary>
        /// The name of the method the item runs: use <c>nameof</c>.
        /// </summary>
        public readonly string function;

        /// <summary>
        /// Initializes a new instance of the <see cref="ContextMenuItemAttribute"/> class.
        /// </summary>
        /// <param name="name">The text of the item in the menu and the name of its undo step.</param>
        /// <param name="function">The name of the method the item runs.</param>
        public ContextMenuItemAttribute(string name, string function)
        {
            this.name = name;
            this.function = function;
        }
    }

    /// <summary>
    /// Makes a method of a script component a command: the script's settings menu in the Inspector lists it,
    /// and the scripts_run_command MCP tool runs it.
    /// </summary>
    /// <remarks>
    /// The method is a public instance method without parameters that returns no task, awaitable or coroutine. It runs
    /// on each selected entity that carries the script. In edit mode what it changes in the scene is one undo step,
    /// named after the label; in play it changes the running game until play ends. Only the authoring tools run
    /// commands: a deployed game never shows them.
    /// </remarks>
    [AttributeUsage(AttributeTargets.Method, Inherited = true, AllowMultiple = false)]
    public sealed class ContextMenuAttribute : Attribute
    {
        /// <summary>
        /// The text of the command in the menu and the name of its undo step.
        /// </summary>
        public readonly string label;

        /// <summary>
        /// Also shows the command as a button at the end of the script's block in the Inspector.
        /// </summary>
        public bool ShowAsButton { get; set; }

        /// <summary>
        /// Initializes a new instance of the <see cref="ContextMenuAttribute"/> class.
        /// </summary>
        /// <param name="label">The text of the command in the menu and the name of its undo step.</param>
        public ContextMenuAttribute(string label)
        {
            this.label = label;
        }
    }

    /// <summary>
    /// Makes a static method a command in the main menu bar: the scripts_run_command MCP tool runs it too.
    /// </summary>
    /// <remarks>
    /// The method is public and static, takes no parameters or one <c>Entity[] selection</c>, which holds the selected
    /// entities, and returns no task, awaitable or coroutine. In edit mode what it changes in the scene is one undo
    /// step, named after the last segment of the path; in play it changes the running game until play ends. Only the
    /// authoring tools run commands: a deployed game never shows them.
    /// </remarks>
    [AttributeUsage(AttributeTargets.Method, Inherited = false, AllowMultiple = false)]
    public sealed class MenuItemAttribute : Attribute
    {
        /// <summary>
        /// Where the item sits, as "Menu/Submenu/Item": the first segment names a menu of the menu bar, an existing
        /// one or a new one, the last segment is the item's text, and the segments between are submenus.
        /// </summary>
        public readonly string path;

        /// <summary>
        /// Orders the items of a menu: lower first, then by text.
        /// </summary>
        public int Priority { get; set; }

        /// <summary>
        /// Initializes a new instance of the <see cref="MenuItemAttribute"/> class.
        /// </summary>
        /// <param name="path">Where the item sits, as "Menu/Submenu/Item".</param>
        public MenuItemAttribute(string path)
        {
            this.path = path;
        }
    }
}
