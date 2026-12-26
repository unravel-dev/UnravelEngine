using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// A scene loading in the background, from <see cref="Scene.LoadSceneAsync(string, LoadStrategy)"/>.
    /// Nothing changes in the game until <see cref="Switch"/> or <see cref="Add"/>, and only one of them, once.
    /// </summary>
    /// <remarks>
    /// The load lasts until it is switched to or added, <see cref="AssetLoad.Cancel"/> is called or play stops,
    /// whatever happens to the script that started it. A ready load holds the assets it loaded until then, so cancel
    /// a load the game no longer needs. A load made in one play does nothing in the next.
    /// </remarks>
    /// <example><code>
    /// async void OnStart()
    /// {
    ///     var load = Scene.LoadSceneAsync(nextLevel);
    ///     while (!load.isDone)
    ///     {
    ///         progressBar.value = load.progress;
    ///         await Awaitable.NextFrameAsync(destroyCancellationToken);
    ///     }
    ///     load.Switch();
    /// }
    /// </code></example>
    public sealed class SceneLoad : AssetLoad<Scene>
    {
        internal SceneLoad(uint id, LoadStrategy strategy, Scene scene) : base(id, strategy, scene)
        {
        }

        /// <summary>
        /// Switches to the scene, as <see cref="Scene.LoadScene(string, LoadStrategy)"/> would. On a load that
        /// is done, the switch happens on the next script update, in order with the scene calls made before and
        /// after this one. On a load still preparing, it happens on the first script update after the load is done,
        /// and nothing waits for it: scene calls made in the meantime apply first. When a later switch replaces this
        /// one, the load ends as <see cref="LoadState.Cancelled"/>.
        /// </summary>
        public void Switch()
        {
            internal_m2n_scene_load_switch(id);
        }

        /// <summary>
        /// Adds the scene next to the current one, as <see cref="Scene.LoadSceneAdditive(string, LoadStrategy)"/>
        /// would, at the point <see cref="Switch"/> describes.
        /// </summary>
        /// <returns>The added scene, for <see cref="Scene.UnloadScene(SceneInstance)"/>; unloading it before the
        /// scene is added cancels the add. Not valid when this load failed, was switched to or added already, was
        /// cancelled, or ended with play.</returns>
        public SceneInstance Add()
        {
            return new SceneInstance(internal_m2n_scene_load_add(id));
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_scene_load_switch(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_scene_load_add(uint id);
    }
}
