namespace Unravel.Core
{
    /// <summary>
    /// How far a frame's animation moves and turns its character (<see cref="ScriptComponent.OnRootMotion"/>). Both are
    /// in world space, so they suit the animated entity and a parent that carries it alike.
    /// </summary>
    public struct RootMotion
    {
        /// <summary>The animated entity: the script's own, or a child without scripts of its own.</summary>
        public Entity entity;

        /// <summary>
        /// The frame's step in meters, for <see cref="TransformComponent.MoveBy"/> or
        /// <see cref="CharacterControllerComponent.Move"/>.
        /// </summary>
        public Vector3 move;

        /// <summary>The frame's turn, for <see cref="TransformComponent.RotateBy"/>.</summary>
        public Quaternion turn;
    }
}
