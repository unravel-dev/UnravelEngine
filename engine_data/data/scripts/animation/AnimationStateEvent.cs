namespace Unravel.Core
{
    /// <summary>
    /// A state that a layer of an <see cref="AnimationController"/> entered or left
    /// (<see cref="ScriptComponent.OnAnimationStateEnter"/>, <see cref="ScriptComponent.OnAnimationStateExit"/>).
    /// </summary>
    public struct AnimationStateEvent
    {
        /// <summary>The animated entity: the script's own, or a child without scripts of its own.</summary>
        public Entity entity;

        /// <summary>The state's name.</summary>
        public string state;

        /// <summary>The state's tag; empty for a state without one.</summary>
        public string tag;

        /// <summary>Index of the controller layer that plays the state (0 = base layer).</summary>
        public int layer;
    }
}
