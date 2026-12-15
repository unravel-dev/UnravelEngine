using System;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Threading;
using System.Threading.Tasks;

namespace Unravel.Core
{
    /// <summary>
    /// The version of a save data class's layout. Raise it when the class changes in a way old saves need help with,
    /// and read the old version in <see cref="ISaveUpgrade.OnSaveUpgrade"/>. A class without it is version 0.
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = false)]
    public sealed class SaveVersionAttribute : Attribute
    {
        /// <summary>Gives the class the save version <paramref name="version"/>.</summary>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="version"/> is below 0.</exception>
        public SaveVersionAttribute(int version)
        {
            if (version < 0)
            {
                throw new ArgumentOutOfRangeException(nameof(version), "A save version is 0 or more.");
            }
            this.version = version;
        }

        /// <summary>The version of the class's layout.</summary>
        public int version { get; }
    }

    /// <summary>
    /// A save data class that brings a save of an older version up to date after it loaded.
    /// </summary>
    public interface ISaveUpgrade
    {
        /// <summary>
        /// Called by <see cref="Saves.ReadAsync{T}(string, CancellationToken)"/> after it loaded a save whose version
        /// is below the class's <see cref="SaveVersionAttribute"/>. Members the old save did not have keep the values
        /// the constructor gave them.
        /// </summary>
        /// <param name="fromVersion">The version the save was written with.</param>
        void OnSaveUpgrade(int fromVersion);
    }

    /// <summary>
    /// A save slot as the saves folder shows it, from <see cref="Saves.List"/>.
    /// </summary>
    public readonly struct SaveSlotInfo
    {
        internal SaveSlotInfo(string name, DateTime lastWriteTimeUtc, long size)
        {
            this.name = name;
            this.lastWriteTimeUtc = lastWriteTimeUtc;
            this.size = size;
        }

        /// <summary>The slot's name, in lower case.</summary>
        public string name { get; }

        /// <summary>When the slot was last written, in UTC.</summary>
        public DateTime lastWriteTimeUtc { get; }

        /// <summary>The size of its file in bytes.</summary>
        public long size { get; }
    }

    /// <summary>
    /// A save that could not be written or read. The message says why, in a sentence a player can be shown.
    /// </summary>
    public sealed class SaveException : Exception
    {
        /// <summary>Makes the exception with its message.</summary>
        public SaveException(string message) : base(message)
        {
        }
    }

    /// <summary>
    /// A player's progress in named slots, each a file in the player's folder
    /// (<see cref="Application.persistentDataPath"/>, under saves) holding an object of a data class of the game's own.
    /// </summary>
    /// <remarks>
    /// <para>What is saved of the data is what is saved of a script's members: public fields and settable properties;
    /// nested [Serializable] classes; lists, arrays, dictionaries, enums, math types, Color, Gradient and LayerMask;
    /// assets by their id (an asset the game no longer ships loads as none). Entity members are not kept: a save
    /// outlives the entities of a play. Private members and members marked [Hide] are not saved.</para>
    /// <para>Slots are written, read and deleted one at a time in the background, in the order asked for: a read after
    /// a write reads what it wrote. A write keeps the previous file as a copy, which a read loads when the file is
    /// damaged. A save written by a newer version of the game is refused, never replaced by its older copy.</para>
    /// <para>A slot name is 1 to 64 letters, digits, '-' and '_'; names that differ only by case are the same slot.</para>
    /// <para>In the browser a write is kept once the browser stores it, moments after the task completes, and a hidden
    /// tab still stores it. A tab that closes or reloads can end the page first, so a save made then, in
    /// <see cref="ScriptComponent.OnApplicationPause"/> included, can be lost. Write a save when the progress changes
    /// (a level done, a checkpoint), not only when the game goes to the background.</para>
    /// </remarks>
    /// <example><code>
    /// [SaveVersion(2)]
    /// public class Progress : ISaveUpgrade
    /// {
    ///     public int level;
    ///     public List&lt;string&gt; unlocked = new();
    ///
    ///     public void OnSaveUpgrade(int fromVersion)
    ///     {
    ///         if (fromVersion &lt; 2) { unlocked.Add("tutorial"); }
    ///     }
    /// }
    ///
    /// await Saves.WriteAsync("slot1", progress);
    /// Progress loaded = await Saves.ReadAsync&lt;Progress&gt;("slot1", destroyCancellationToken) ?? new Progress();
    /// </code></example>
    public static class Saves
    {
        /// <summary>Where a job of the native queue is, as it reports it.</summary>
        private enum JobState : byte
        {
            Queued,
            Working,
            Done,
            NotFound,
            Failed,
            Cancelled,
        }

        /// <summary>
        /// Writes <paramref name="data"/> as the slot <paramref name="slot"/>, in place of the save it had.
        /// </summary>
        /// <remarks>
        /// The data is read when this is called: changes made afterwards are not in the save. The task completes once
        /// the file is on the disk; in the browser, once it is in the page's storage, which the browser keeps moments
        /// later unless the tab closes first. A write still finishes when play ends, but the wait is cancelled then. A float or double member
        /// that is NaN or infinite is left out with a warning, and reads back as the value the class starts with.
        /// </remarks>
        /// <exception cref="ArgumentException">The slot name is not one a save can have, or the data is a script
        /// component or an engine object.</exception>
        /// <exception cref="ArgumentNullException"><paramref name="data"/> is null.</exception>
        /// <exception cref="SaveException">The file could not be written; the previous save is unchanged.</exception>
        public static async Task WriteAsync<T>(string slot, T data) where T : class
        {
            string name = CheckSlot(slot);
            if (data == null)
            {
                throw new ArgumentNullException(nameof(data));
            }
            CheckDataType(data.GetType());
            uint id = internal_m2n_saves_write(name, data, GetSaveVersion(data.GetType()));
            if (id == 0)
            {
                throw new SaveException("The save " + name + " was not written: its data could not be saved, as the log says.");
            }
            await WaitAsync(id, default);
            ThrowIfFailed(id);
            internal_m2n_saves_forget(id);
        }

        /// <summary>
        /// Reads the slot <paramref name="slot"/> as a new <typeparamref name="T"/>, or null when the slot has no save.
        /// </summary>
        /// <remarks>
        /// Only <typeparamref name="T"/> and the member types it declares are made: the file never names a type. When
        /// the save's version is below <typeparamref name="T"/>'s <see cref="SaveVersionAttribute"/>, the loaded
        /// object's <see cref="ISaveUpgrade.OnSaveUpgrade"/> is called.
        /// </remarks>
        /// <param name="slot">The slot's name.</param>
        /// <param name="cancellationToken">Ends the wait cancelled. Without one the wait is cancelled when play
        /// stops.</param>
        /// <exception cref="ArgumentException">The slot name is not one a save can have, or
        /// <typeparamref name="T"/> is a script component or an engine object.</exception>
        /// <exception cref="SaveException">The save could not be read, or a newer version of the game wrote
        /// it.</exception>
        public static async Task<T> ReadAsync<T>(string slot, CancellationToken cancellationToken = default)
            where T : class, new()
        {
            string name = CheckSlot(slot);
            CheckDataType(typeof(T));
            int version = GetSaveVersion(typeof(T));
            uint id = internal_m2n_saves_read(name, version);
            await WaitAsync(id, cancellationToken);
            JobState state = (JobState)internal_m2n_saves_get_state(id);
            if (state == JobState.NotFound)
            {
                internal_m2n_saves_forget(id);
                return null;
            }
            ThrowIfFailed(id);
            T data;
            int fromVersion;
            try
            {
                data = new T();
                fromVersion = internal_m2n_saves_load_read(id, data);
            }
            finally
            {
                internal_m2n_saves_forget(id);
            }
            if (fromVersion < 0)
            {
                throw new SaveException("The save " + name + " could not be read: its data does not fit " +
                                        typeof(T).Name + ".");
            }
            if (fromVersion < version && data is ISaveUpgrade upgrade)
            {
                upgrade.OnSaveUpgrade(fromVersion);
            }
            return data;
        }

        /// <summary>
        /// Deletes the slot <paramref name="slot"/> and its previous copy. A slot without a save is not an error.
        /// </summary>
        /// <exception cref="ArgumentException">The slot name is not one a save can have.</exception>
        /// <exception cref="SaveException">The files could not be deleted.</exception>
        public static async Task DeleteAsync(string slot)
        {
            string name = CheckSlot(slot);
            uint id = internal_m2n_saves_delete(name);
            await WaitAsync(id, default);
            ThrowIfFailed(id);
            internal_m2n_saves_forget(id);
        }

        /// <summary>
        /// Whether the slot <paramref name="slot"/> has a save, as the folder is now: a write still running is not
        /// there yet.
        /// </summary>
        public static bool Exists(string slot)
        {
            string name = internal_m2n_saves_normalize(slot ?? string.Empty);
            return name.Length > 0 && internal_m2n_saves_exists(name);
        }

        /// <summary>The slots of the saves folder, by name.</summary>
        public static SaveSlotInfo[] List()
        {
            string listed = internal_m2n_saves_list();
            var slots = new List<SaveSlotInfo>();
            foreach (string line in listed.Split('\n', StringSplitOptions.RemoveEmptyEntries))
            {
                string[] fields = line.Split(' ');
                if (fields.Length != 3)
                {
                    continue;
                }
                long milliseconds = long.Parse(fields[1], CultureInfo.InvariantCulture);
                long size = long.Parse(fields[2], CultureInfo.InvariantCulture);
                DateTime written = DateTimeOffset.FromUnixTimeMilliseconds(milliseconds).UtcDateTime;
                slots.Add(new SaveSlotInfo(fields[0], written, size));
            }
            return slots.ToArray();
        }

        /// <summary>The slot's file name.</summary>
        /// <exception cref="ArgumentException">The name is not one a save can have.</exception>
        private static string CheckSlot(string slot)
        {
            string name = internal_m2n_saves_normalize(slot ?? string.Empty);
            if (name.Length == 0)
            {
                throw new ArgumentException("\"" + slot + "\" is not a save name. A save name is 1 to 64 letters, " +
                                            "digits, '-' and '_'.", nameof(slot));
            }
            return name;
        }

        /// <exception cref="ArgumentException"><paramref name="type"/> is a script component or an engine
        /// object.</exception>
        private static void CheckDataType(Type type)
        {
            if (typeof(ScriptComponent).IsAssignableFrom(type) || IsEngineType(type))
            {
                throw new ArgumentException("Save a data class of your own, not a script component or an engine " +
                                            "object: " + type.Name + ".");
            }
        }

        /// <summary>Whether <paramref name="type"/> is one of the engine's own: an asset, an entity, a
        /// service.</summary>
        private static bool IsEngineType(Type type)
        {
            string space = type.Namespace;
            return space != null && (space == "Unravel.Core" || space.StartsWith("Unravel.Core.", StringComparison.Ordinal));
        }

        private static int GetSaveVersion(Type type)
        {
            var attribute = type.GetCustomAttribute<SaveVersionAttribute>(false);
            return attribute != null ? attribute.version : 0;
        }

        /// <summary>Waits, without blocking the script thread, until the job <paramref name="id"/> ended.</summary>
        private static async Task WaitAsync(uint id, CancellationToken cancellationToken)
        {
            CancellationToken token = cancellationToken.CanBeCanceled ? cancellationToken
                                                                      : Application.exitCancellationToken;
            try
            {
                while (!IsEnded((JobState)internal_m2n_saves_get_state(id)))
                {
                    await Awaitable.NextFrameAsync(token);
                }
            }
            catch (OperationCanceledException)
            {
                // A write or a delete still runs to its end; nobody asks how it ended.
                internal_m2n_saves_forget(id);
                throw;
            }
        }

        private static bool IsEnded(JobState state)
        {
            return state != JobState.Queued && state != JobState.Working;
        }

        /// <exception cref="SaveException">The job failed, or ended with the play that asked for it.</exception>
        private static void ThrowIfFailed(uint id)
        {
            var state = (JobState)internal_m2n_saves_get_state(id);
            if (state == JobState.Failed)
            {
                string error = internal_m2n_saves_get_error(id);
                internal_m2n_saves_forget(id);
                throw new SaveException(error);
            }
            if (state == JobState.Cancelled)
            {
                internal_m2n_saves_forget(id);
                throw new OperationCanceledException("The save was cancelled when play ended.");
            }
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_saves_normalize(string slot);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_saves_write(string slot, object data, int version);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_saves_read(string slot, int highestVersion);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_saves_delete(string slot);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_saves_exists(string slot);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_saves_list();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte internal_m2n_saves_get_state(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_saves_get_error(uint id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_saves_load_read(uint id, object target);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_saves_forget(uint id);
    }
}
