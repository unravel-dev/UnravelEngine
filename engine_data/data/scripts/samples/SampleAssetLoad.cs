using System;
using Unravel.Core;

/// <summary>
/// Loads <see cref="prefab"/> in the background when play starts, logs the load's progress every frame, then
/// instantiates it <see cref="count"/> times. With <see cref="LoadStrategy.All"/> the prefab's meshes, materials and
/// textures are loaded before the first instance is made, so the frame that makes them waits for none. A starting
/// point for spawning a large prefab without a stall: load it once, keep the asset, and instantiate it as often as
/// needed.
/// </summary>
public class SampleAssetLoad : ScriptComponent
{
    /// <summary>The prefab to load and instantiate.</summary>
    public Prefab prefab;

    /// <summary>What loads before the load is done. <see cref="LoadStrategy.All"/> loads everything the prefab names,
    /// so instantiating it waits for nothing.</summary>
    public LoadStrategy strategy = LoadStrategy.All;

    /// <summary>How many instances are made once the prefab is loaded, each one unit to the right of the last.</summary>
    public int count = 1;

    /// <summary>Seconds of game time from the start of play to the start of the load.</summary>
    public float startDelay = 1.0f;

    /// <summary>Starts the load after <see cref="startDelay"/>, logs its progress until it is done, then makes the
    /// instances.</summary>
    public override async void OnStart()
    {
        if (prefab == null)
        {
            Log.Warning("The sample asset load has no prefab to load: set its Prefab field.");
            return;
        }
        AssetLoad<Prefab> load = null;
        try
        {
            await Awaitable.WaitForSecondsAsync(startDelay, destroyCancellationToken);
            load = Assets.GetAssetAsync<Prefab>(prefab.uid, strategy);
            var started = Time.realtimeSinceStartup;
            var frames = 0;
            while (!load.isDone)
            {
                Log.Info($"Loading the prefab: {load.progress:P0} after {frames} frames.");
                ++frames;
                await Awaitable.NextFrameAsync(destroyCancellationToken);
            }
            var seconds = Time.realtimeSinceStartup - started;
            if (load.state != LoadState.Ready)
            {
                Log.Warning($"The prefab did not load: {load.error}");
                return;
            }
            Log.Info($"The prefab is loaded ({load.strategy}) after {frames} frames and {seconds:F2} seconds.");
            for (int i = 0; i < count; ++i)
            {
                Scene.Instantiate(load.asset, new Vector3(i, 0.0f, 0.0f));
            }
        }
        catch (OperationCanceledException)
        {
            // Play stopped, or the entity was destroyed, before the load was done.
            load?.Cancel();
        }
    }
}
