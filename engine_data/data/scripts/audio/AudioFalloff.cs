namespace Unravel.Core
{
    /// <summary>
    /// How a 3D sound gets quieter between its min and its max distance.
    /// </summary>
    public enum AudioFalloff : byte
    {
        /// <summary>Loses the same share of its volume with every metre.</summary>
        Linear = 0,
        /// <summary>Halves with every doubling of the distance, as sound does in the open, and fades out before the max distance.</summary>
        Logarithmic = 1,
        /// <summary>Follows a curve over the range: 0 is the min distance, 1 the max distance.</summary>
        Custom = 2
    }
}
