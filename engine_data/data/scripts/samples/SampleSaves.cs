using System;
using System.Collections.Generic;
using Unravel.Core;

/// <summary>
/// A player's progress in the sample: what <see cref="SampleSaves"/> keeps in its save slot. Version 2 added
/// <see cref="unlocked"/>; a save of version 1 gets the first entry when it loads.
/// </summary>
[SaveVersion(2)]
public class SampleProgress : ISaveUpgrade
{
    /// <summary>How many times play started with this save.</summary>
    public int plays;

    /// <summary>The best score so far.</summary>
    public float bestScore;

    /// <summary>What the player unlocked, by name.</summary>
    public List<string> unlocked = new List<string>();

    /// <summary>Adds what version 2 brought to a save of version 1.</summary>
    public void OnSaveUpgrade(int fromVersion)
    {
        if (fromVersion < 2)
        {
            unlocked.Add("tutorial");
        }
    }
}

/// <summary>
/// Reads a save slot when play starts, counts the play, and writes the slot back; keeps a volume in
/// <see cref="Preferences"/>. A starting point for a game's progress and settings: progress in a data class of the
/// game's own, read and written with <see cref="Saves"/>, and settings by key.
/// </summary>
public class SampleSaves : ScriptComponent
{
    /// <summary>The slot the progress is kept in.</summary>
    public string slot = "sample";

    /// <summary>The volume written to the preferences when play starts, read back on the next start.</summary>
    public float volume = 0.8f;

    /// <summary>Reads the progress, counts this play, writes it back and logs what was kept.</summary>
    public override async void OnStart()
    {
        try
        {
            float previousVolume = Preferences.GetFloat("sample-volume", -1.0f);
            Preferences.SetFloat("sample-volume", volume);
            Log.Info($"The volume kept from the last play is {previousVolume}; it is now {volume}.");

            SampleProgress progress = await Saves.ReadAsync<SampleProgress>(slot, destroyCancellationToken);
            if (progress == null)
            {
                Log.Info($"The slot {slot} has no save yet: this is a first play.");
                progress = new SampleProgress();
            }
            progress.plays += 1;
            progress.bestScore = Math.Max(progress.bestScore, progress.plays * 10.0f);
            await Saves.WriteAsync(slot, progress);
            Log.Info($"The slot {slot} is written: {progress.plays} plays, best score {progress.bestScore}, " +
                     $"unlocked {string.Join(", ", progress.unlocked)}.");
        }
        catch (SaveException e)
        {
            Log.Warning($"The save failed. {e.Message}");
        }
        catch (OperationCanceledException)
        {
            // Play ended while the save was read or written; a write still finishes on the disk.
        }
    }
}
