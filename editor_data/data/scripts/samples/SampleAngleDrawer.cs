using Unravel.Core;
using Unravel.EditorTools;

/// <summary>
/// Draws the members marked <see cref="SampleAngleAttribute"/>, a sample of a property drawer: a slider from -180 to
/// 180 degrees, and buttons that turn the angle a quarter either way, kept in that range. It draws wherever the
/// member's row shows: in the default rows, in a custom editor's PropertyField and for each element of a list.
/// </summary>
[CustomPropertyDrawer(typeof(SampleAngleAttribute))]
public class SampleAngleDrawer : PropertyDrawer
{
    private const float HALF_TURN = 180.0f;
    private const float QUARTER_TURN = 90.0f;

    /// <summary>
    /// Draws the angle's slider and its two buttons.
    /// </summary>
    /// <param name="property">The angle, in degrees.</param>
    /// <param name="label">The row's label.</param>
    public override void OnGUI(SerializedProperty property, string label)
    {
        float angle = property.floatValue;
        EditorGUI.BeginChangeCheck();
        float dragged = EditorGUILayout.Slider(label, angle, -HALF_TURN, HALF_TURN);
        if (EditorGUI.EndChangeCheck())
        {
            property.floatValue = dragged;
        }
        EditorGUILayout.BeginHorizontal();
        if (EditorGUILayout.Button("Turn -90"))
        {
            property.floatValue = Wrap(angle - QUARTER_TURN);
        }
        if (EditorGUILayout.Button("Turn +90"))
        {
            property.floatValue = Wrap(angle + QUARTER_TURN);
        }
        EditorGUILayout.EndHorizontal();
    }

    /// <summary>
    /// <paramref name="degrees"/> brought into -180 to 180.
    /// </summary>
    private static float Wrap(float degrees)
    {
        float wrapped = (degrees + HALF_TURN) % (2.0f * HALF_TURN);
        if (wrapped < 0.0f)
        {
            wrapped += 2.0f * HALF_TURN;
        }
        return wrapped - HALF_TURN;
    }
}
