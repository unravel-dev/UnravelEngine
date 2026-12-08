using System.Globalization;
using Unravel.Core;
using Unravel.EditorTools;

/// <summary>
/// A window that watches the <see cref="SampleHorde"/> of the selected entity, a sample of an editor window: how many
/// members it holds against its capacity, a warning when it is nearly full, how many touch the target, and buttons
/// that spawn a test ring and remove every member. Its one setting, the share of the capacity it warns at, is kept
/// per project. Open it from Windows, Samples, Horde Monitor.
/// </summary>
public class SampleHordeMonitor : EditorWindow
{
    /// <summary>
    /// The share of the horde's capacity at which the window warns that the horde is nearly full.
    /// </summary>
    [Range(0.0f, 1.0f)]
    [Tooltip("The share of the horde's capacity at which the window warns that the horde is nearly full.")]
    public float warningShare = 0.9f;

    /// <summary>
    /// Opens the window, or brings it to the front.
    /// </summary>
    [MenuItem("Windows/Samples/Horde Monitor")]
    public static void Open()
    {
        GetWindow<SampleHordeMonitor>("Horde Monitor");
    }

    /// <summary>
    /// Draws the window's setting, then the selected horde's numbers and buttons, or a note when no horde is selected.
    /// </summary>
    public override void OnGUI()
    {
        DrawFields();
        Entity entity = Selection.activeEntity;
        SampleHorde horde = entity.IsValid() ? entity.GetComponent<SampleHorde>() : null;
        if (horde == null)
        {
            EditorGUILayout.HelpBox("Select an entity with a SampleHorde to watch it.", MessageType.Info);
            return;
        }

        EditorGUILayout.LabelField("Horde", entity.name);
        float filled = horde.capacity > 0 ? (float)horde.count / horde.capacity : 0.0f;
        EditorGUILayout.ProgressBar(filled, string.Format(CultureInfo.InvariantCulture, "{0} of {1} members", horde.count, horde.capacity));
        if (horde.count > 0 && filled >= warningShare)
        {
            EditorGUILayout.HelpBox("The horde is nearly full: spawns fail once it holds its capacity.", MessageType.Warning);
        }
        EditorGUILayout.LabelField("Touching the Target", horde.contactCount.ToString(CultureInfo.InvariantCulture));

        EditorGUILayout.Space();
        EditorGUILayout.HelpBox("The test ring spawns only in play, where the horde steps and draws its members.", MessageType.Info);
        if (EditorGUILayout.Button("Spawn Test Ring"))
        {
            horde.SpawnTestRing();
        }
        if (EditorGUILayout.Button("Remove All Members"))
        {
            horde.Clear();
        }
    }
}
