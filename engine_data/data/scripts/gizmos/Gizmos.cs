using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
/// <summary>
/// Draws lines, wire shapes and labels in the scene to see what a script computes: aims, ranges, paths, states.
/// </summary>
/// <remarks>
/// <para>The shapes show in the editor's Scene view while its gizmos are on and in its Game view while its Gizmos
/// toggle is on. A deployed game draws none of them, and the calls cost almost nothing there.</para>
/// <para>A shape drawn without a duration stays until the scripts update again, so draw it in every update that
/// should show it; a paused game keeps its last frame's shapes. A shape with a duration stays that many seconds of
/// game time, which stops while the game is paused. Every shape is dropped when play mode ends.</para>
/// <para>A shape with <c>depthTest</c> hides behind the scene's geometry; without it the shape is drawn on top.
/// Labels are always drawn on top, at a size that follows the view's height.</para>
/// <para>The editor's tools list what is drawn, with the entity and script that drew it, so an agent can read the
/// same shapes a person sees.</para>
/// </remarks>
public static class Gizmos
{
    // The kinds of the native list (debug_shape_kind).
    private const int KindLine = 0;
    private const int KindArrow = 1;
    private const int KindWireBox = 2;
    private const int KindWireSphere = 3;
    private const int KindWireCapsule = 4;
    private const int KindCircle = 5;
    private const int KindAxes = 6;

    /// <summary>
    /// Draws a line between two points.
    /// </summary>
    /// <param name="from">The world position the line starts at.</param>
    /// <param name="to">The world position the line ends at.</param>
    /// <param name="color">The line's color.</param>
    /// <param name="duration">Seconds of game time the line stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the line.</param>
    public static void DrawLine(Vector3 from, Vector3 to, Color color, float duration = 0.0f, bool depthTest = true)
    {
        Draw(KindLine, from, to, Quaternion.identity, 0.0f, color, duration, depthTest);
    }

    /// <summary>
    /// Draws a line from a point along a direction, as long as the direction.
    /// </summary>
    /// <param name="origin">The world position the ray starts at.</param>
    /// <param name="direction">The ray's direction and length.</param>
    /// <param name="color">The ray's color.</param>
    /// <param name="duration">Seconds of game time the ray stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the ray.</param>
    public static void DrawRay(Vector3 origin, Vector3 direction, Color color, float duration = 0.0f, bool depthTest = true)
    {
        Draw(KindLine, origin, origin + direction, Quaternion.identity, 0.0f, color, duration, depthTest);
    }

    /// <summary>
    /// Draws an arrow from one point to another, its head at the second point.
    /// </summary>
    /// <param name="from">The world position of the arrow's tail.</param>
    /// <param name="to">The world position of the arrow's tip.</param>
    /// <param name="color">The arrow's color.</param>
    /// <param name="duration">Seconds of game time the arrow stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the arrow.</param>
    public static void DrawArrow(Vector3 from, Vector3 to, Color color, float duration = 0.0f, bool depthTest = true)
    {
        Draw(KindArrow, from, to, Quaternion.identity, 0.0f, color, duration, depthTest);
    }

    /// <summary>
    /// Draws lines through a list of points: a path, a patrol route, an outline.
    /// </summary>
    /// <param name="points">The world positions, in order; fewer than two draw nothing.</param>
    /// <param name="color">The lines' color.</param>
    /// <param name="closed">Whether a line also joins the last point to the first.</param>
    /// <param name="duration">Seconds of game time the path stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the path.</param>
    public static void DrawPath(ReadOnlySpan<Vector3> points, Color color, bool closed = false, float duration = 0.0f,
                                bool depthTest = true)
    {
        if (points.Length < 2)
        {
            return;
        }
        var values = new float[points.Length * 3];
        for (int i = 0; i < points.Length; i++)
        {
            values[i * 3] = points[i].x;
            values[i * 3 + 1] = points[i].y;
            values[i * 3 + 2] = points[i].z;
        }
        var script = ScriptComponent.running;
        internal_m2n_gizmos_draw_path(values, color, closed, duration, depthTest, OwnerOf(script), Sources.TypeOf(script));
    }

    /// <summary>
    /// Draws the edges of a box aligned with the world's axes.
    /// </summary>
    /// <param name="center">The world position of the box's center.</param>
    /// <param name="size">The box's size along each axis.</param>
    /// <param name="color">The edges' color.</param>
    /// <param name="duration">Seconds of game time the box stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the box.</param>
    public static void DrawWireBox(Vector3 center, Vector3 size, Color color, float duration = 0.0f, bool depthTest = true)
    {
        Draw(KindWireBox, center, size, Quaternion.identity, 0.0f, color, duration, depthTest);
    }

    /// <summary>
    /// Draws the edges of a turned box.
    /// </summary>
    /// <param name="center">The world position of the box's center.</param>
    /// <param name="size">The box's size along its own axes.</param>
    /// <param name="rotation">The box's rotation in the world.</param>
    /// <param name="color">The edges' color.</param>
    /// <param name="duration">Seconds of game time the box stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the box.</param>
    public static void DrawWireBox(Vector3 center, Vector3 size, Quaternion rotation, Color color, float duration = 0.0f,
                                   bool depthTest = true)
    {
        Draw(KindWireBox, center, size, rotation, 0.0f, color, duration, depthTest);
    }

    /// <summary>
    /// Draws a sphere as three circles, one around each world axis: a range, a radius, a trigger.
    /// </summary>
    /// <param name="center">The world position of the sphere's center.</param>
    /// <param name="radius">The sphere's radius.</param>
    /// <param name="color">The circles' color.</param>
    /// <param name="duration">Seconds of game time the sphere stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the sphere.</param>
    public static void DrawWireSphere(Vector3 center, float radius, Color color, float duration = 0.0f, bool depthTest = true)
    {
        Draw(KindWireSphere, center, Vector3.zero, Quaternion.identity, radius, color, duration, depthTest);
    }

    /// <summary>
    /// Draws the outline of a capsule: a character's body, a swept sphere.
    /// </summary>
    /// <param name="a">The world position of the center of one end's half sphere.</param>
    /// <param name="b">The world position of the center of the other end's half sphere.</param>
    /// <param name="radius">The capsule's radius.</param>
    /// <param name="color">The outline's color.</param>
    /// <param name="duration">Seconds of game time the capsule stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the capsule.</param>
    public static void DrawWireCapsule(Vector3 a, Vector3 b, float radius, Color color, float duration = 0.0f,
                                       bool depthTest = true)
    {
        Draw(KindWireCapsule, a, b, Quaternion.identity, radius, color, duration, depthTest);
    }

    /// <summary>
    /// Draws a circle: a range on the ground, an orbit.
    /// </summary>
    /// <param name="center">The world position of the circle's center.</param>
    /// <param name="normal">The direction the circle faces; <c>Vector3.up</c> lays it flat on the ground.</param>
    /// <param name="radius">The circle's radius.</param>
    /// <param name="color">The circle's color.</param>
    /// <param name="duration">Seconds of game time the circle stays; 0 keeps it until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the circle.</param>
    public static void DrawCircle(Vector3 center, Vector3 normal, float radius, Color color, float duration = 0.0f,
                                  bool depthTest = true)
    {
        Draw(KindCircle, center, normal, Quaternion.identity, radius, color, duration, depthTest);
    }

    /// <summary>
    /// Draws the three axes of a rotation at a point: x red, y green, z blue.
    /// </summary>
    /// <param name="position">The world position the axes start at.</param>
    /// <param name="rotation">The rotation whose axes are drawn.</param>
    /// <param name="size">The length of each axis.</param>
    /// <param name="duration">Seconds of game time the axes stay; 0 keeps them until the scripts update again.</param>
    /// <param name="depthTest">Whether the scene's geometry hides the axes.</param>
    public static void DrawAxes(Vector3 position, Quaternion rotation, float size = 1.0f, float duration = 0.0f,
                                bool depthTest = true)
    {
        Draw(KindAxes, position, Vector3.zero, rotation, size, Color.white, duration, depthTest);
    }

    /// <summary>
    /// Draws text over a point: a state, a value, a name. Labels are always drawn on top, centered over the point.
    /// </summary>
    /// <param name="position">The world position the text stands over.</param>
    /// <param name="text">The text; one line, up to 256 bytes.</param>
    /// <param name="color">The text's color; an outline keeps it readable over any background.</param>
    /// <param name="duration">Seconds of game time the label stays; 0 keeps it until the scripts update again.</param>
    public static void DrawLabel(Vector3 position, string text, Color color, float duration = 0.0f)
    {
        if (string.IsNullOrEmpty(text))
        {
            return;
        }
        var script = ScriptComponent.running;
        internal_m2n_gizmos_draw_label(position, text, color, duration, OwnerOf(script), Sources.TypeOf(script));
    }

    /// <summary>
    /// Draws a sphere; the same as <see cref="DrawWireSphere"/>.
    /// </summary>
    /// <param name="color">The sphere color.</param>
    /// <param name="position">World-space center of the sphere.</param>
    /// <param name="radius">Sphere radius.</param>
    [Obsolete("Use Gizmos.DrawWireSphere(center, radius, color).")]
    public static void AddSphere(Color color, Vector3 position, float radius)
    {
        DrawWireSphere(position, radius, color);
    }

    /// <summary>
    /// Draws a ray <paramref name="maxDistance"/> long, whatever the length of the direction; see
    /// <see cref="DrawRay"/>.
    /// </summary>
    /// <param name="color">The ray color.</param>
    /// <param name="position">World-space origin of the ray.</param>
    /// <param name="direction">Ray direction (need not be normalized).</param>
    /// <param name="maxDistance">The ray's length.</param>
    [Obsolete("Use Gizmos.DrawRay(origin, direction, color): the ray is as long as the direction.")]
    public static void AddRay(Color color, Vector3 position, Vector3 direction, float maxDistance = 99999.0f)
    {
        float length = direction.magnitude;
        if (length <= 0.0f)
        {
            return;
        }
        DrawRay(position, direction * (maxDistance / length), color);
    }

    private static void Draw(int kind, Vector3 a, Vector3 b, Quaternion rotation, float radius, Color color,
                             float duration, bool depthTest)
    {
        var script = ScriptComponent.running;
        internal_m2n_gizmos_draw(kind, a, b, rotation, radius, color, duration, depthTest, OwnerOf(script),
                                 Sources.TypeOf(script));
    }

    private static Entity OwnerOf(ScriptComponent script)
    {
        return script != null ? script.owner : default;
    }

    /// <summary>The native ids of the script types that draw, so a shape names its script without a string.</summary>
    [AutoStaticsCleanup]
    private static class Sources
    {
        private static Dictionary<Type, uint> ids_ = new Dictionary<Type, uint>();

        private static void OnStaticsCleanup()
        {
            ids_ = new Dictionary<Type, uint>();
        }

        internal static uint TypeOf(ScriptComponent script)
        {
            if (script == null)
            {
                return 0;
            }
            var type = script.GetType();
            if (!ids_.TryGetValue(type, out uint id))
            {
                id = internal_m2n_gizmos_script_type(type.FullName ?? type.Name);
                ids_[type] = id;
            }
            return id;
        }
    }

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_gizmos_draw(int kind, Vector3 a, Vector3 b, Quaternion rotation, float radius,
                                                        Color color, float duration, bool depthTest, Entity owner,
                                                        uint scriptType);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_gizmos_draw_path(float[] points, Color color, bool closed, float duration,
                                                             bool depthTest, Entity owner, uint scriptType);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_gizmos_draw_label(Vector3 position, string text, Color color, float duration,
                                                              Entity owner, uint scriptType);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern uint internal_m2n_gizmos_script_type(string typeName);
}

}
