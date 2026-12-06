using System;

namespace Unravel.Core
{
    /// <summary>
    /// Specifies a range for a numeric field in a class or struct.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field, Inherited = true, AllowMultiple = false)]
    public sealed class RangeAttribute : Attribute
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
    /// Specifies the maximum allowable value for a numeric field.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field, Inherited = true, AllowMultiple = false)]
    public sealed class MaxAttribute : Attribute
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
    /// Specifies the minimum allowable value for a numeric field.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field, Inherited = true, AllowMultiple = false)]
    public sealed class MinAttribute : Attribute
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
    /// Specifies a step increment for a numeric field in a class or struct.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field, Inherited = true, AllowMultiple = false)]
    public sealed class StepAttribute : Attribute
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
    /// Adds a tooltip to a field, providing a brief description or hint.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field, Inherited = true, AllowMultiple = false)]
    public sealed class TooltipAttribute : Attribute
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
    /// Adds a header to a field, providing a brief description or hint.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = true)]
    public sealed class HeaderAttribute : Attribute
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
    public sealed class FoldableAttribute : Attribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="FoldableAttribute"/> class.
        /// </summary>
        public FoldableAttribute()
        {
        }
    }

    /// <summary>
    /// Hides a field from the inspector, preventing it from being displayed or edited.
    /// </summary>
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
    public sealed class HideAttribute : Attribute
    {
        /// <summary>
        /// Initializes a new instance of the <see cref="HideAttribute"/> class.
        /// </summary>
        public HideAttribute()
        {
        }
    }

    /// <summary>
    /// Makes a method of a script component an editor command: the script's settings menu in the Inspector lists it,
    /// and the scripts_run_command MCP tool runs it.
    /// </summary>
    /// <remarks>
    /// The method is a public instance method without parameters that returns no task, awaitable or coroutine. It runs
    /// on each selected entity that carries the script. In edit mode what it changes in the scene is one undo step,
    /// named after the label; in play it changes the running game until play ends. The editor alone runs commands: a
    /// deployed game never shows them.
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
    /// Makes a static method an editor command in the editor's menu bar: the scripts_run_command MCP tool runs it too.
    /// </summary>
    /// <remarks>
    /// The method is public and static, takes no parameters or one <c>Entity[] selection</c>, which holds the selected
    /// entities, and returns no task, awaitable or coroutine. In edit mode what it changes in the scene is one undo
    /// step, named after the last segment of the path; in play it changes the running game until play ends. The editor
    /// alone runs commands: a deployed game never shows them.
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
