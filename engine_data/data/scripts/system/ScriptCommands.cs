using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;

namespace Unravel.Core
{
    /// <summary>
    /// Finds and runs the editor commands of a script library: the <see cref="ContextMenuAttribute"/> methods of its
    /// script components, the methods the <see cref="ContextMenuItemAttribute"/> items of their members run, and its
    /// <see cref="MenuItemAttribute"/> methods. The editor lists them after every load of the scripts and runs them from
    /// its menus, the Inspector and its MCP tools.
    /// </summary>
    /// <remarks>
    /// Keeps nothing between calls, so it holds no game types when a library unloads.
    /// </remarks>
    internal static class ScriptCommands
    {
        /// <summary>Levels of nested objects and entries of a list a tool sees in a command's result.</summary>
        private const int ResultDepth = 2;
        private const int ResultItems = 32;

        private const BindingFlags DeclaredMethods =
            BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;

        private const string ContextMenuShape =
            "a context menu command is a public instance method of a script component that takes no parameters and " +
            "returns no task, awaitable or coroutine";

        private const string ContextMenuItemShape =
            "the method it names is an instance method of the script component that takes no parameters and returns no " +
            "task, awaitable or coroutine";

        private const BindingFlags DeclaredMembers =
            BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.DeclaredOnly;

        private const string MenuItemShape =
            "a menu item is a public static method of a non-generic type that takes no parameters or one Entity[] " +
            "selection and returns no task, awaitable or coroutine";

        /// <summary>
        /// Lists the commands of the library <paramref name="anchor"/> belongs to, one per line, fields separated by
        /// tabs, with type names as the native side names them (nested types with '.'):
        /// "context_menu, type, method, label, shows as button (0 or 1), summary" for each script component type that
        /// is not abstract, with the methods it inherits;
        /// "field_menu, type, method, label, member, summary" for each <see cref="ContextMenuItemAttribute"/> of the
        /// members of those types;
        /// "menu_item, type, reflection type name, method, path, takes the selection (0 or 1), priority, summary";
        /// and "warning, message" for each method marked as a command that does not have a command's shape.
        /// </summary>
        /// <param name="anchor">Any type of the library.</param>
        /// <param name="docPaths">The XML documentation files of the script libraries, ';'-separated.</param>
        internal static string internal_n2m_list(Type anchor, string docPaths)
        {
            Dictionary<string, string> summaries = ApiIndex.ReadSummaries(docPaths);
            var text = new StringBuilder();
            foreach (Type type in GetTypes(anchor.Assembly))
            {
                foreach (MethodInfo method in type.GetMethods(DeclaredMethods))
                {
                    var contextMenu = method.GetCustomAttribute<ContextMenuAttribute>(false);
                    if (contextMenu != null && !IsContextMenuShape(method))
                    {
                        AppendWarning(text, $"{NativeName(type)}.{method.Name} is marked [ContextMenu] but is not " +
                                            $"listed as a command: {ContextMenuShape}.");
                    }
                    var menuItem = method.GetCustomAttribute<MenuItemAttribute>(false);
                    if (menuItem != null)
                    {
                        AppendMenuItem(text, type, method, menuItem, summaries);
                    }
                }
                AppendFieldMenuWarnings(text, type);
                if (IsCommandHost(type))
                {
                    AppendContextMenus(text, type, summaries);
                    AppendFieldMenus(text, type, summaries);
                }
            }
            return text.ToString();
        }

        /// <summary>
        /// Runs the <see cref="MenuItemAttribute"/> method <paramref name="method"/> of the type named
        /// <paramref name="typeName"/> in the library of <paramref name="anchor"/>. An exception it throws reaches the
        /// caller as it was thrown.
        /// </summary>
        /// <param name="anchor">Any type of the library.</param>
        /// <param name="typeName">The type's name as reflection names it (nested types with '+').</param>
        /// <param name="method">The method's name.</param>
        /// <param name="entityIds">The selected entities' ids, ','-separated, for a method that takes a selection.</param>
        /// <returns>"result TAB value as JSON" (null for a void method), or "refused TAB message" when the type has no
        /// such menu item.</returns>
        internal static string internal_n2m_run_menu_item(Type anchor, string typeName, string method, string entityIds)
        {
            Type type = anchor.Assembly.GetType(typeName);
            MethodInfo found = type?.GetMethod(method, BindingFlags.Public | BindingFlags.Static, null,
                                               new[] { typeof(Entity[]) }, null) ??
                               type?.GetMethod(method, BindingFlags.Public | BindingFlags.Static, null, Type.EmptyTypes, null);
            if (found == null || !found.IsDefined(typeof(MenuItemAttribute), false) || !IsMenuItemShape(found))
            {
                return Refuse($"{typeName}.{method} is not a menu item of the loaded scripts.");
            }
            object[] arguments = found.GetParameters().Length == 0 ? null : new object[] { ParseEntities(entityIds) };
            return Invoke(found, null, arguments);
        }

        /// <summary>
        /// Runs the <see cref="ContextMenuAttribute"/> method <paramref name="method"/> of <paramref name="script"/>, or
        /// the method a <see cref="ContextMenuItemAttribute"/> of one of its members names, with the script as the
        /// running one. An exception it throws reaches the caller as it was thrown.
        /// </summary>
        /// <returns>"result TAB value as JSON" (null for a void method), or "refused TAB message" when the script has
        /// no such command.</returns>
        internal static string RunContextMenu(ScriptComponent script, string method)
        {
            Type type = script.GetType();
            MethodInfo found = type.GetMethod(method, BindingFlags.Public | BindingFlags.Instance, null, Type.EmptyTypes, null);
            bool isContextMenu = found != null && found.IsDefined(typeof(ContextMenuAttribute), true) && IsContextMenuShape(found);
            if (!isContextMenu)
            {
                found = IsFieldMenuMethod(type, method) ? FindInstanceMethod(type, method) : null;
            }
            if (found == null || (!isContextMenu && !IsFieldMenuShape(found)))
            {
                return Refuse($"{NativeName(type)}.{method} is not a context menu command of the script.");
            }
            using (ScriptComponent.Run(script))
            {
                return Invoke(found, script, null);
            }
        }

        private static string Invoke(MethodInfo method, object target, object[] arguments)
        {
            // DoNotWrapExceptions: the method's own exception reaches the editor, with the script line it was thrown at.
            object result = method.Invoke(target, BindingFlags.DoNotWrapExceptions, null, arguments, CultureInfo.InvariantCulture);
            var json = new StringBuilder();
            UIDataModels.AppendJsonValue(json, result, ResultDepth, ResultItems);
            // The value goes on one line: the answer is read as tab-separated fields.
            return "result\t" + json.ToString().Replace('\t', ' ').Replace('\r', ' ').Replace('\n', ' ');
        }

        private static IEnumerable<Type> GetTypes(Assembly assembly)
        {
            Type[] types;
            try
            {
                types = assembly.GetTypes();
            }
            catch (ReflectionTypeLoadException ex)
            {
                types = ex.Types;
            }
            return types.Where(t => t != null && !t.IsDefined(typeof(CompilerGeneratedAttribute), false));
        }

        /// <summary>A script component type an entity can take: its context menu commands are listed under it.</summary>
        private static bool IsCommandHost(Type type)
        {
            return typeof(ScriptComponent).IsAssignableFrom(type) && !type.IsAbstract && !type.ContainsGenericParameters;
        }

        private static void AppendContextMenus(StringBuilder text, Type type, Dictionary<string, string> summaries)
        {
            foreach (MethodInfo method in type.GetMethods(BindingFlags.Public | BindingFlags.Instance))
            {
                var contextMenu = method.GetCustomAttribute<ContextMenuAttribute>(true);
                if (contextMenu == null || !IsContextMenuShape(method))
                {
                    continue;
                }
                string label = string.IsNullOrWhiteSpace(contextMenu.label) ? method.Name : contextMenu.label;
                AppendLine(text, "context_menu", NativeName(type), method.Name, label, contextMenu.ShowAsButton ? "1" : "0",
                           ApiIndex.FindMethodSummary(summaries, method));
            }
        }

        /// <summary>
        /// Lists the <see cref="ContextMenuItemAttribute"/> items of the members of the script component
        /// <paramref name="type"/>, the members it inherits included, whose method has the shape of a command.
        /// </summary>
        private static void AppendFieldMenus(StringBuilder text, Type type, Dictionary<string, string> summaries)
        {
            foreach (MemberInfo member in GetInstanceMembers(type))
            {
                foreach (ContextMenuItemAttribute item in member.GetCustomAttributes<ContextMenuItemAttribute>(true))
                {
                    MethodInfo method = FindInstanceMethod(type, item.function);
                    if (method == null || !IsFieldMenuShape(method))
                    {
                        continue;
                    }
                    string label = string.IsNullOrWhiteSpace(item.name) ? method.Name : item.name;
                    AppendLine(text, "field_menu", NativeName(type), method.Name, label, member.Name,
                               ApiIndex.FindMethodSummary(summaries, method));
                }
            }
        }

        /// <summary>
        /// Warns about the <see cref="ContextMenuItemAttribute"/> items declared on the members of
        /// <paramref name="type"/> that no row can offer: on a type that is not a script component, or naming no method
        /// with the shape of a command.
        /// </summary>
        private static void AppendFieldMenuWarnings(StringBuilder text, Type type)
        {
            bool isScript = typeof(ScriptComponent).IsAssignableFrom(type);
            IEnumerable<MemberInfo> declared =
                type.GetFields(DeclaredMembers).Cast<MemberInfo>().Concat(type.GetProperties(DeclaredMembers));
            foreach (MemberInfo member in declared)
            {
                foreach (ContextMenuItemAttribute item in member.GetCustomAttributes<ContextMenuItemAttribute>(false))
                {
                    string where = $"{NativeName(type)}.{member.Name} has " +
                                   $"[ContextMenuItem(\"{item.name}\", \"{item.function}\")]";
                    if (!isScript)
                    {
                        AppendWarning(text, $"{where}, but only the members of a script component get the item.");
                        continue;
                    }
                    MethodInfo method = FindInstanceMethod(type, item.function);
                    if (method == null || !IsFieldMenuShape(method))
                    {
                        AppendWarning(text, $"{where}, but the item is not listed: {ContextMenuItemShape}.");
                    }
                }
            }
        }

        /// <summary>The instance fields and properties of <paramref name="type"/> and its base types.</summary>
        private static IEnumerable<MemberInfo> GetInstanceMembers(Type type)
        {
            for (Type current = type; current != null && current != typeof(object); current = current.BaseType)
            {
                foreach (FieldInfo field in current.GetFields(DeclaredMembers))
                {
                    yield return field;
                }
                foreach (PropertyInfo property in current.GetProperties(DeclaredMembers))
                {
                    yield return property;
                }
            }
        }

        /// <summary>
        /// The instance method named <paramref name="name"/> that takes no parameters, of any visibility, declared on
        /// <paramref name="type"/> or one of its base types; null when there is none.
        /// </summary>
        private static MethodInfo FindInstanceMethod(Type type, string name)
        {
            if (string.IsNullOrEmpty(name))
            {
                return null;
            }
            for (Type current = type; current != null && current != typeof(object); current = current.BaseType)
            {
                MethodInfo method = current.GetMethod(name, DeclaredMembers, null, Type.EmptyTypes, null);
                if (method != null)
                {
                    return method;
                }
            }
            return null;
        }

        /// <summary>Whether a <see cref="ContextMenuItemAttribute"/> of a member of <paramref name="type"/> names
        /// <paramref name="method"/>.</summary>
        private static bool IsFieldMenuMethod(Type type, string method)
        {
            return GetInstanceMembers(type).Any(member => member.GetCustomAttributes<ContextMenuItemAttribute>(true)
                                                                .Any(item => item.function == method));
        }

        private static void AppendMenuItem(StringBuilder text, Type type, MethodInfo method, MenuItemAttribute menuItem,
                                           Dictionary<string, string> summaries)
        {
            string name = $"{NativeName(type)}.{method.Name}";
            if (!IsMenuItemShape(method))
            {
                AppendWarning(text, $"{name} is marked [MenuItem] but is not listed as a command: {MenuItemShape}.");
                return;
            }
            string[] segments = (menuItem.path ?? "").Split('/').Select(s => s.Trim()).ToArray();
            if (segments.Length < 2 || segments.Any(string.IsNullOrEmpty))
            {
                AppendWarning(text, $"{name} is marked [MenuItem(\"{menuItem.path}\")] but is not listed as a command: " +
                                    "a menu item's path names a menu and an item, as \"Tools/Snap To Ground\".");
                return;
            }
            bool takesSelection = method.GetParameters().Length == 1;
            AppendLine(text, "menu_item", NativeName(type), type.FullName, method.Name, string.Join("/", segments),
                       takesSelection ? "1" : "0", menuItem.Priority.ToString(CultureInfo.InvariantCulture),
                       ApiIndex.FindMethodSummary(summaries, method));
        }

        private static bool IsContextMenuShape(MethodInfo method)
        {
            return method.IsPublic && !method.IsStatic && !method.IsGenericMethodDefinition &&
                   method.GetParameters().Length == 0 && typeof(ScriptComponent).IsAssignableFrom(method.DeclaringType) &&
                   !RunsLater(method);
        }

        private static bool IsFieldMenuShape(MethodInfo method)
        {
            return !method.IsStatic && !method.IsGenericMethodDefinition && method.GetParameters().Length == 0 &&
                   typeof(ScriptComponent).IsAssignableFrom(method.DeclaringType) && !RunsLater(method);
        }

        private static bool IsMenuItemShape(MethodInfo method)
        {
            ParameterInfo[] parameters = method.GetParameters();
            bool takesNothingOrSelection =
                parameters.Length == 0 || (parameters.Length == 1 && parameters[0].ParameterType == typeof(Entity[]));
            return method.IsPublic && method.IsStatic && !method.IsGenericMethodDefinition &&
                   !method.DeclaringType.ContainsGenericParameters && takesNothingOrSelection && !RunsLater(method);
        }

        /// <summary>
        /// Whether the method's work continues after it returns: an async method, or one that returns something to
        /// await or a coroutine. Edit mode runs no script updates, so that work would never run.
        /// </summary>
        private static bool RunsLater(MethodInfo method)
        {
            Type result = method.ReturnType;
            return method.IsDefined(typeof(AsyncStateMachineAttribute), false) || typeof(IEnumerator).IsAssignableFrom(result) ||
                   result.GetMethod("GetAwaiter", BindingFlags.Public | BindingFlags.Instance, null, Type.EmptyTypes, null) != null;
        }

        private static Entity[] ParseEntities(string entityIds)
        {
            var entities = new List<Entity>();
            foreach (string id in (entityIds ?? "").Split(new[] { ',' }, StringSplitOptions.RemoveEmptyEntries))
            {
                if (uint.TryParse(id, NumberStyles.Integer, CultureInfo.InvariantCulture, out uint value))
                {
                    entities.Add(new Entity(value));
                }
            }
            return entities.ToArray();
        }

        /// <summary>The type's full name as the native side names it: nested types with '.'.</summary>
        private static string NativeName(Type type)
        {
            return (type.FullName ?? type.Name).Replace('+', '.');
        }

        private static void AppendWarning(StringBuilder text, string message)
        {
            AppendLine(text, "warning", message);
        }

        private static void AppendLine(StringBuilder text, params string[] fields)
        {
            for (int i = 0; i < fields.Length; i++)
            {
                if (i > 0)
                {
                    text.Append('\t');
                }
                text.Append((fields[i] ?? "").Replace('\t', ' ').Replace('\r', ' ').Replace('\n', ' '));
            }
            text.Append('\n');
        }

        private static string Refuse(string message)
        {
            return "refused\t" + message.Replace('\t', ' ').Replace('\r', ' ').Replace('\n', ' ');
        }
    }
}
