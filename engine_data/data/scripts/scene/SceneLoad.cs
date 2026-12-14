using System;
using System.Runtime.CompilerServices;
using System.Threading;
using System.Threading.Tasks;

namespace Unravel.Core
{
    /// <summary>
    /// What a scene load reads and loads before the scene is switched to or added.
    /// </summary>
    public enum SceneLoadStrategy : byte
    {
        /// <summary>The scene's file only. Each asset loads when the scene first uses it.</summary>
        Document,
        /// <summary>The file, and a start for every asset the file names. Done once the file is read; the switch
        /// waits for each asset the scene uses that is still loading.</summary>
        Start,
        /// <summary>The file, every asset it names and what those name in turn: a material's textures, a prefab's
        /// content, a UI document's images and style sheets, a controller's clips. Done once all of them are
        /// loaded, so the switch waits for none.</summary>
        All,
    }

    /// <summary>
    /// Where a <see cref="SceneLoad"/> is.
    /// </summary>
    public enum SceneLoadState : byte
    {
        /// <summary>Reading the file, or loading what the strategy loads.</summary>
        Preparing,
        /// <summary>Done, and ready to be switched to or added.</summary>
        Ready,
        /// <summary>Done without a scene to load: <see cref="SceneLoad.error"/> says why.</summary>
        Failed,
        /// <summary>Switched to or added.</summary>
        Committed,
        /// <summary>Cancelled, or ended with the play that started it.</summary>
        Cancelled,
    }

    /// <summary>
    /// A scene loading in the background, from <see cref="Scene.LoadSceneAsync(string, SceneLoadStrategy)"/>.
    /// Nothing changes in the game until <see cref="Switch"/> or <see cref="Add"/>, and only one of them, once.
    /// </summary>
    /// <remarks>
    /// The load lasts until it is switched to or added, <see cref="Cancel"/> is called or play stops, whatever
    /// happens to the script that started it. A ready load holds the assets it loaded until then, so cancel a load
    /// the game no longer needs. A load made in one play does nothing in the next.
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
    public sealed class SceneLoad
    {
        private readonly uint id;

        internal SceneLoad(uint id, SceneLoadStrategy strategy)
        {
            this.id = id;
            this.strategy = strategy;
        }

        /// <summary>What the load reads and loads before it is done.</summary>
        public SceneLoadStrategy strategy { get; }

        /// <summary>Where the load is.</summary>
        public SceneLoadState state => (SceneLoadState)internal_m2n_scene_load_get_state(id);

        /// <summary>Whether the load is no longer preparing: ready, failed, loaded or cancelled.</summary>
        public bool isDone => state != SceneLoadState.Preparing;

        /// <summary>How much of the load is done, from 0 to 1. It never goes down, and it is 1 once the load is
        /// done. The load finds more assets as it reads, so the value can pause while it finds them.</summary>
        public float progress => internal_m2n_scene_load_get_progress(id);

        /// <summary>Why the load failed, or that it ended with the play that started it; empty otherwise, also after
        /// <see cref="Cancel"/>.</summary>
        public string error => internal_m2n_scene_load_get_error(id);

        /// <summary>
        /// Switches to the scene, as <see cref="Scene.LoadScene(string, SceneLoadStrategy)"/> would. On a load that
        /// is done, the switch happens on the next script update, in order with the scene calls made before and
        /// after this one. On a load still preparing, it happens on the first script update after the load is done,
        /// and nothing waits for it: scene calls made in the meantime apply first.
        /// </summary>
        public void Switch()
        {
            internal_m2n_scene_load_switch(id);
        }

        /// <summary>
        /// Adds the scene next to the current one, as <see cref="Scene.LoadSceneAdditive(string, SceneLoadStrategy)"/>
        /// would, at the point <see cref="Switch"/> describes.
        /// </summary>
        /// <returns>The added scene, for <see cref="Scene.UnloadScene(SceneInstance)"/>; unloading it before the
        /// scene is added cancels the add. Not valid when this load failed, was switched to or added already, was
        /// cancelled, or ended with play.</returns>
        public SceneInstance Add()
        {
            return new SceneInstance(internal_m2n_scene_load_add(id));
        }

        /// <summary>
        /// Stops the load and lets go of what it loaded; a switch or add asked for while it prepared does not happen.
        /// Assets loaded already stay with the asset manager until nothing uses them. A load switched to or added
        /// already stays so.
        /// </summary>
        public void Cancel()
        {
            internal_m2n_scene_load_cancel(id);
        }

        /// <summary>
        /// Waits, without blocking the script thread, until the load is done.
        /// </summary>
        /// <param name="cancellationToken">Ends the wait cancelled; the load goes on. Without one the wait is cancelled when play stops.</param>
        /// <returns>A task that completes in the first frame the load is done in.</returns>
        public async Task WaitAsync(CancellationToken cancellationToken = default)
        {
            CancellationToken token = cancellationToken.CanBeCanceled ? cancellationToken : Application.exitCancellationToken;
            while (!isDone)
            {
                await Awaitable.NextFrameAsync(token);
            }
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_scene_load_switch(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_scene_load_add(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_scene_load_cancel(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte internal_m2n_scene_load_get_state(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_scene_load_get_progress(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_scene_load_get_error(uint id);
    }
}
