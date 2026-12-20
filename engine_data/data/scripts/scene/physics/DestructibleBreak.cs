using System;
using System.Globalization;

namespace Unravel.Core
{
    /// <summary>
    /// A part that broke off a destructible: bonds broke and the pieces past them lost their hold.
    /// </summary>
    public struct DestructibleBreak : IFormattable
    {
        /// <summary>
        /// The entity of the destructible component the part broke off.
        /// </summary>
        public Entity entity;

        /// <summary>
        /// Where the part's mass is centred, in world space.
        /// </summary>
        public Vector3 position;

        /// <summary>
        /// Meters per second the part starts moving with.
        /// </summary>
        public Vector3 velocity;

        /// <summary>
        /// The part's mass in kilograms: its share of the object's mass.
        /// </summary>
        public float mass;

        /// <summary>
        /// The part's volume in cubic meters, at the object's scale.
        /// </summary>
        public float volume;

        /// <summary>
        /// How many pieces the part holds.
        /// </summary>
        public int pieceCount;

        /// <summary>
        /// Gets the destructible component the part broke off.
        /// </summary>
        public DestructibleComponent destructibleComponent => entity.GetComponent<DestructibleComponent>();

        /// <summary>
        /// Returns a string with the part's position, mass and pieces.
        /// </summary>
        public override string ToString()
        {
            return ToString(null, null);
        }

        /// <summary>
        /// Returns a string with the part's position, mass and pieces.
        /// </summary>
        /// <param name="format">The numeric format for the position, mass and volume.</param>
        /// <param name="formatProvider">The culture the numbers are formatted with.</param>
        public string ToString(string format, IFormatProvider formatProvider)
        {
            if (string.IsNullOrEmpty(format))
            {
                format = "F2";
            }
            formatProvider ??= CultureInfo.InvariantCulture.NumberFormat;
            return string.Format(formatProvider, "DestructibleBreak(entity: {0}, position: {1}, mass: {2} kg, volume: {3} m3, pieces: {4})",
                entity, position.ToString(format, formatProvider), mass.ToString(format, formatProvider),
                volume.ToString(format, formatProvider), pieceCount);
        }
    }
}
