using System;
using Unravel.Core;

/// <summary>
/// Marks a float member that holds an angle in degrees, as <see cref="SampleHorde.meshYawOffset"/> does. The editor's
/// sample drawer (SampleAngleDrawer) draws such a member as a slider from -180 to 180 with buttons that turn it a
/// quarter; the game reads the value as it is.
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, Inherited = true, AllowMultiple = false)]
public sealed class SampleAngleAttribute : PropertyAttribute
{
}
