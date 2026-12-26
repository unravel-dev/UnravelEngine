using System;
using System.Runtime.CompilerServices;
using System.Threading;
using System.Threading.Tasks;

namespace Unravel.Core
{
    /// <summary>
    /// What a load reads and loads before it is done, for <see cref="Assets.GetAssetAsync{T}(string, LoadStrategy)"/>
    /// and the scene loads of <see cref="Scene"/>. For an asset that names no other (a texture, a sound, an animation
    /// clip, a font) the three are the same.
    /// </summary>
    public enum LoadStrategy : byte
    {
        /// <summary>The asset's own file only. What it names loads where it is first used: a prefab's or a scene's
        /// content when it is instantiated or switched to, a material's textures when it is first drawn.</summary>
        File,
        /// <summary>The file, and a start for every asset it names. Done once the file is read; what is still loading
        /// then is waited for where it is first used.</summary>
        Start,
        /// <summary>The file, every asset it names and what those name in turn: a material's textures, a prefab's
        /// content, a UI document's images and style sheets, a controller's clips. Done once each of them finished
        /// loading, so nothing waits for them where they are used.</summary>
        All,
    }

    /// <summary>
    /// Where an <see cref="AssetLoad"/> is.
    /// </summary>
    public enum LoadState : byte
    {
        /// <summary>Reading the file, or loading what the strategy loads.</summary>
        Preparing,
        /// <summary>Done as the strategy has it: the asset is loaded, and under <see cref="LoadStrategy.All"/> so is
        /// everything it names; under <see cref="LoadStrategy.Start"/> those are started and may still be loading. A
        /// <see cref="SceneLoad"/> is then ready to be switched to or added.</summary>
        Ready,
        /// <summary>Done without the asset: <see cref="AssetLoad.error"/> says why. An asset it names that failed does
        /// not fail the load.</summary>
        Failed,
        /// <summary>Switched to or added. Only a <see cref="SceneLoad"/> gets here.</summary>
        Committed,
        /// <summary>Cancelled, ended with the play that started it, or for a <see cref="SceneLoad"/>, replaced by a
        /// scene switch asked for after it.</summary>
        Cancelled,
    }

    /// <summary>
    /// An asset loading in the background, from <see cref="Assets.GetAssetAsync{T}(string, LoadStrategy)"/> or
    /// <see cref="Scene.LoadSceneAsync(string, LoadStrategy)"/>. Read <see cref="progress"/>, or await
    /// <see cref="WaitAsync"/>, to know when it is done.
    /// </summary>
    /// <remarks>
    /// Loads of every asset type share this type, so a loading screen can follow them together. A load made in one
    /// play does nothing in the next.
    /// </remarks>
    /// <example><code>
    /// AssetLoad[] loads = { Scene.LoadSceneAsync(level), Assets.GetAssetAsync&lt;AudioClip&gt;(music) };
    /// while (!loads.All(load => load.isDone))
    /// {
    ///     progressBar.value = loads.Average(load => load.progress);
    ///     await Awaitable.NextFrameAsync(destroyCancellationToken);
    /// }
    /// </code></example>
    public class AssetLoad
    {
        internal readonly uint id;

        internal AssetLoad(uint id, LoadStrategy strategy)
        {
            this.id = id;
            this.strategy = strategy;
        }

        /// <summary>What the load reads and loads before it is done.</summary>
        public LoadStrategy strategy { get; }

        /// <summary>Where the load is.</summary>
        public LoadState state => (LoadState)internal_m2n_asset_load_get_state(id);

        /// <summary>Whether the load is no longer preparing: ready, failed, committed or cancelled.</summary>
        public bool isDone => state != LoadState.Preparing;

        /// <summary>How much of the load is done, from 0 to 1. It never goes down, and it is 1 once the load is
        /// done. The load finds more assets as it reads, so the value can pause while it finds them.</summary>
        public float progress => internal_m2n_asset_load_get_progress(id);

        /// <summary>Why the load failed, or that it ended with the play that started it; empty otherwise, also after
        /// <see cref="Cancel"/>.</summary>
        public string error => internal_m2n_asset_load_get_error(id);

        /// <summary>
        /// Stops a load that is still preparing and lets go of what it started; assets loaded already stay with the
        /// asset manager until nothing uses them. A load of an asset that is done stays as it is. A
        /// <see cref="SceneLoad"/> that is ready is cancelled too, so a switch or add asked for does not happen; one
        /// switched to or added already stays so.
        /// </summary>
        public void Cancel()
        {
            internal_m2n_asset_load_cancel(id);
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

        /// <summary>The strategy as the native side takes it.</summary>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        internal static byte CheckStrategy(LoadStrategy strategy)
        {
            if (strategy > LoadStrategy.All)
            {
                throw new ArgumentOutOfRangeException(nameof(strategy), "The strategy is not a LoadStrategy value.");
            }
            return (byte)strategy;
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_asset_load_cancel(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte internal_m2n_asset_load_get_state(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_asset_load_get_progress(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_asset_load_get_error(uint id);
    }

    /// <summary>
    /// An asset of type <typeparamref name="T"/> loading in the background, from
    /// <see cref="Assets.GetAssetAsync{T}(string, LoadStrategy)"/>.
    /// </summary>
    /// <typeparam name="T">The asset type.</typeparam>
    /// <remarks>
    /// A load that is done lets go of what it loaded: the assets stay with the asset manager while the game uses
    /// them. Load an asset once and keep <see cref="asset"/>; each load of a prefab or a scene reads its file again.
    /// </remarks>
    /// <example><code>
    /// AssetLoad&lt;Prefab&gt; load = Assets.GetAssetAsync&lt;Prefab&gt;("app:/data/boss.pfb");
    /// await load.WaitAsync(destroyCancellationToken);
    /// if (load.state == LoadState.Ready)
    /// {
    ///     Scene.Instantiate(load.asset); // waits for nothing: the prefab's meshes, materials and textures are loaded
    /// }
    /// </code></example>
    public class AssetLoad<T> : AssetLoad where T : Asset<T>, new()
    {
        internal AssetLoad(uint id, LoadStrategy strategy, T asset) : base(id, strategy)
        {
            this.asset = asset;
        }

        /// <summary>
        /// The asset, as <see cref="Assets.GetAsset{T}(string)"/> returns it, known as soon as the load starts. Used
        /// before the load is done it waits for what it needs, as such an asset does; after a failed load it acts as
        /// an asset that could not be loaded.
        /// </summary>
        public T asset { get; }
    }
}
