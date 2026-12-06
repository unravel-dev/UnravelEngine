using System;
using System.Globalization;
using Unravel.Core;

/// <summary>
/// Circles <see cref="targetEntity"/> at <see cref="minimumDistance"/>, about an axis that drifts to a new random
/// direction every <see cref="changeInterval"/> seconds, and faces it. It also shows the editor hooks a component
/// can have: <see cref="OnValidate"/> keeps its values in range and flags a missing target,
/// <see cref="OnDrawGizmosSelected"/> draws the orbit while the entity is selected, and
/// <see cref="MoveToOrbitDistance"/> is a command in the script's settings menu and a button in the Inspector.
/// </summary>
public class SampleOrbitComponent : ScriptComponent
{
    [Tooltip("Distance (m) the entity keeps from the target.")]
    public float minimumDistance = 5f;

    [Tooltip("Speed (degrees per second) the entity circles the target at.")]
    public float orbitSpeed = 30f;

    [Tooltip("How fast the orbit's axis turns toward the next one, as a share of the turn per second.")]
    public float axisChangeSpeed = 0.5f;

    [Tooltip("Seconds between picks of a new axis.")]
    public float changeInterval = 2f;

    [Tooltip("Seconds the entity takes to settle back at its distance when the target moves.")]
    public float positionSmoothTime = 0.5f;

    [Tooltip("The entity to circle.")]
    public Entity targetEntity;

    // Shorter intervals pick a new axis nearly every frame and the orbit shakes.
    private const float MIN_CHANGE_INTERVAL = 0.1f;
    private const float MIN_SMOOTH_TIME = 0.01f;
    private static readonly Color ORBIT_COLOR = new Color(1.0f, 0.8f, 0.2f, 1.0f);

    private Vector3 currentAxis;  // Current axis of rotation
    private Vector3 targetAxis;   // Target axis to transition to
    private float changeTimer;    // Timer to manage axis change intervals
    private Vector3 velocity = Vector3.zero; // For smooth position interpolation (used by SmoothDamp)

    public override void OnStart()
    {
        // Initialize with a random axis
        currentAxis = Random.onUnitSphere;
        targetAxis = Random.onUnitSphere;
        changeTimer = changeInterval;
    }

    public override void OnUpdate()
    {
        if(!targetEntity.IsValid())
        {
            return;
        }

        var target = targetEntity.transform;

        // Calculate the desired position based on minimum distance
        Vector3 desiredPosition = target.position + (transform.position - target.position).normalized * minimumDistance;

        // Smoothly interpolate the object's position towards the desired position
        transform.position = Vector3.SmoothDamp(transform.position, desiredPosition, ref velocity, positionSmoothTime, Mathf.Infinity, Time.deltaTime);

        // Update the timer for axis change
        changeTimer -= Time.deltaTime;
        if (changeTimer <= 0f)
        {
            // Choose a new random axis
            targetAxis = Random.onUnitSphere;
            changeTimer = changeInterval;
        }

        // Smoothly interpolate to the new axis
        currentAxis = Vector3.Slerp(currentAxis, targetAxis, axisChangeSpeed * Time.deltaTime);

        // Rotate around the target using the dynamic axis
        transform.RotateAround(target.position, currentAxis, orbitSpeed * Time.deltaTime);

        transform.forward = (target.position - transform.position).normalized;
    }

    /// <summary>
    /// Keeps the values in range and flags a missing target. The editor calls it after the values change: an
    /// Inspector edit, a tool's write, a paste, an undo, and when the scene opens.
    /// </summary>
    public override void OnValidate()
    {
        minimumDistance = Mathf.Max(0.0f, minimumDistance);
        axisChangeSpeed = Mathf.Max(0.0f, axisChangeSpeed);
        changeInterval = Mathf.Max(MIN_CHANGE_INTERVAL, changeInterval);
        positionSmoothTime = Mathf.Max(MIN_SMOOTH_TIME, positionSmoothTime);
        if(!targetEntity.IsValid())
        {
            WarnField(nameof(targetEntity), "No target is set, so the entity stays where it is.");
        }
    }

    /// <summary>
    /// Draws the sphere the entity circles on and a line to the target while the entity is selected, with the
    /// distance as a label; in play also the axis it circles about now.
    /// </summary>
    public override void OnDrawGizmosSelected()
    {
        if(!targetEntity.IsValid())
        {
            return;
        }
        Vector3 center = targetEntity.transform.position;
        Gizmos.DrawWireSphere(center, minimumDistance, ORBIT_COLOR);
        Gizmos.DrawLine(transform.position, center, ORBIT_COLOR);
        string distance = minimumDistance.ToString("0.##", CultureInfo.InvariantCulture);
        Gizmos.DrawLabel(center + Vector3.up * minimumDistance, distance + " m", ORBIT_COLOR);
        if(currentAxis.sqrMagnitude > 0.0f)
        {
            Gizmos.DrawArrow(center - currentAxis * minimumDistance, center + currentAxis * minimumDistance, Color.cyan);
        }
    }

    /// <summary>
    /// Puts the entity at <see cref="minimumDistance"/> from the target, on the side it is on now, facing the
    /// target. In edit mode the move is one undo step.
    /// </summary>
    /// <returns>False when no target is set: nothing moves.</returns>
    [ContextMenu("Move To Orbit Distance", ShowAsButton = true)]
    public bool MoveToOrbitDistance()
    {
        if(!targetEntity.IsValid())
        {
            return false;
        }
        Vector3 center = targetEntity.transform.position;
        Vector3 offset = transform.position - center;
        Vector3 direction = offset.sqrMagnitude > 1e-8f ? offset.normalized : Vector3.back;
        transform.position = center + direction * minimumDistance;
        transform.forward = -direction;
        return true;
    }
}
