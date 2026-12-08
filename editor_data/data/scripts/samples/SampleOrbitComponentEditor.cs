using System.Globalization;
using Unravel.Core;
using Unravel.EditorTools;

/// <summary>
/// The Inspector block of <see cref="SampleOrbitComponent"/>, a sample of a custom editor. It draws the target first,
/// the distance as a slider, how long a lap takes, the motion settings in a foldout the editor keeps open or closed,
/// the script's <see cref="SampleOrbitComponent.MoveToOrbitDistance"/> command as a button, and a button that turns
/// the entity to face its target, one undo step. A project's own editor can start as a copy of it in a folder named
/// Editor, with the class renamed and [CustomEditor] naming the project's type: an unchanged copy is a second editor
/// of SampleOrbitComponent.
/// </summary>
[CustomEditor(typeof(SampleOrbitComponent))]
public class SampleOrbitComponentEditor : Editor
{
    private const float MAX_DISTANCE = 50.0f;
    private const float FULL_TURN_DEGREES = 360.0f;

    /// <summary>
    /// Draws the block: the target, the distance, the lap time, the motion settings and the buttons.
    /// </summary>
    public override void OnInspectorGUI()
    {
        EditorGUILayout.PropertyField(serializedObject.FindProperty(nameof(SampleOrbitComponent.targetEntity)));

        // A write only when the slider moved: a write each frame would make an undo step each frame.
        SerializedProperty distance = serializedObject.FindProperty(nameof(SampleOrbitComponent.minimumDistance));
        EditorGUI.BeginChangeCheck();
        float newDistance = EditorGUILayout.Slider("Minimum Distance", distance.floatValue, 0.0f, MAX_DISTANCE);
        if (EditorGUI.EndChangeCheck())
        {
            distance.floatValue = newDistance;
        }

        SerializedProperty speed = serializedObject.FindProperty(nameof(SampleOrbitComponent.orbitSpeed));
        EditorGUILayout.LabelField("Lap Time", DescribeLapTime(speed.floatValue));

        if (EditorGUILayout.Foldout("Motion"))
        {
            using (new EditorGUI.IndentLevelScope())
            {
                EditorGUILayout.PropertyField(speed);
                EditorGUILayout.PropertyField(serializedObject.FindProperty(nameof(SampleOrbitComponent.axisChangeSpeed)));
                EditorGUILayout.PropertyField(serializedObject.FindProperty(nameof(SampleOrbitComponent.changeInterval)));
                EditorGUILayout.PropertyField(serializedObject.FindProperty(nameof(SampleOrbitComponent.positionSmoothTime)));
            }
        }

        var orbit = (SampleOrbitComponent)target;
        using (new EditorGUI.DisabledScope(!orbit.targetEntity.IsValid()))
        {
            EditorGUILayout.CommandButton(nameof(SampleOrbitComponent.MoveToOrbitDistance));
            if (EditorGUILayout.Button("Face Target"))
            {
                FaceTarget(orbit);
            }
        }
    }

    /// <summary>
    /// The seconds one lap takes at <paramref name="degreesPerSecond"/>, as the lap time row shows them.
    /// </summary>
    private static string DescribeLapTime(float degreesPerSecond)
    {
        float speed = Mathf.Abs(degreesPerSecond);
        if (speed <= 0.0f)
        {
            return "Stopped";
        }
        return (FULL_TURN_DEGREES / speed).ToString("0.#", CultureInfo.InvariantCulture) + " s";
    }

    /// <summary>
    /// Turns the orbiting entity to face its target: a change of the scene, which the click's undo step records.
    /// </summary>
    private static void FaceTarget(SampleOrbitComponent orbit)
    {
        Vector3 toTarget = orbit.targetEntity.transform.position - orbit.transform.position;
        if (toTarget.sqrMagnitude > 1e-8f)
        {
            orbit.transform.forward = toTarget.normalized;
        }
    }
}
