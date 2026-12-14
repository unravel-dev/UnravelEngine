using System;
using Unravel.Core;

/// <summary>
/// Loads <see cref="scene"/> in the background when play starts, logs the load's progress every frame, then switches
/// to it or adds it. A starting point for a loading screen: replace the log line with a progress bar.
/// </summary>
public class SampleSceneLoad : ScriptComponent
{
    /// <summary>The scene to load.</summary>
    public Scene scene;

    /// <summary>What loads before the load is done. <see cref="SceneLoadStrategy.All"/> loads every asset the scene
    /// names, so the switch waits for none.</summary>
    public SceneLoadStrategy strategy = SceneLoadStrategy.All;

    /// <summary>Whether the scene is added next to the current one instead of replacing it.</summary>
    public bool additive;

    /// <summary>Seconds of game time from the start of play to the start of the load.</summary>
    public float startDelay = 1.0f;

    /// <summary>Starts the load after <see cref="startDelay"/>, logs its progress until it is done, then loads the
    /// scene.</summary>
    public override async void OnStart()
    {
        if (scene == null)
        {
            Log.Warning("The sample scene load has no scene to load: set its Scene field.");
            return;
        }
        SceneLoad load = null;
        try
        {
            await Awaitable.WaitForSecondsAsync(startDelay, destroyCancellationToken);
            load = Scene.LoadSceneAsync(scene, strategy);
            var started = Time.realtimeSinceStartup;
            var frames = 0;
            while (!load.isDone)
            {
                Log.Info($"Loading the scene: {load.progress:P0} after {frames} frames.");
                ++frames;
                await Awaitable.NextFrameAsync(destroyCancellationToken);
            }
            var seconds = Time.realtimeSinceStartup - started;
            if (load.state != SceneLoadState.Ready)
            {
                Log.Warning($"The scene did not load: {load.error}");
                return;
            }
            Log.Info($"The scene is loaded ({load.strategy}) after {frames} frames and {seconds:F2} seconds.");
            if (additive)
            {
                load.Add();
            }
            else
            {
                load.Switch();
            }
        }
        catch (OperationCanceledException)
        {
            // Play stopped, or the entity was destroyed, before the load was done: nothing will load the scene.
            load?.Cancel();
        }
    }
}
