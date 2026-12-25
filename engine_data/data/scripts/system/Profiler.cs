using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Unravel.Core
{
    /// <summary>
    /// Adds the times of script code to the profiler, beside the engine's own scopes. The engine measures each
    /// script type's updates, coroutines and awaited code by itself.
    /// </summary>
    public static class Profiler
    {
        /// <summary>The script thread while the profiler records, else 0.</summary>
        private static int recordedThreadId;

        /// <summary>Whether the profiler records.</summary>
        internal static bool isRecording => recordedThreadId != 0;

        /// <summary>Whether the profiler records the calling thread: only the script thread is measured.</summary>
        internal static bool isRecordingThread =>
            isRecording && recordedThreadId == Environment.CurrentManagedThreadId;

        /// <summary>The engine calls it on the script thread when a frame begins.</summary>
        internal static void SetRecording(bool isOn)
        {
            recordedThreadId = isOn ? Environment.CurrentManagedThreadId : 0;
        }

        /// <summary>
        /// Add a performance record with a custom name and time measurement. It ends now. On another thread than the
        /// script thread it adds nothing.
        /// </summary>
        /// <param name="name">Name of the performance record</param>
        /// <param name="timeMs">Time in milliseconds</param>
        public static void AddRecord(string name, float timeMs)
        {
            if (isRecordingThread)
            {
                internal_m2n_profiler_add_record(name, timeMs);
            }
        }

        /// <summary>
        /// Create a scope that records the time and the memory allocated until it is disposed. Use it with a
        /// 'using' statement. It costs next to nothing while the profiler does not record. A scope that begins or
        /// ends on another thread than the script thread is not recorded.
        /// </summary>
        /// <param name="name">Name of the performance record</param>
        /// <returns>ProfilerScope that measures until disposed</returns>
        /// <example>
        /// using (Profiler.Scope("MyFunction"))
        /// {
        ///     // Code to profile
        /// }
        /// </example>
        public static ProfilerScope Scope(string name)
        {
            return new ProfilerScope(name);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_profiler_add_record(string name, float timeMs);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool internal_m2n_profiler_start_span(out ProfilerSpanStart start);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_profiler_add_span(string name, ref ProfilerSpanStart start,
                                                                   long allocatedBytes);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern int internal_m2n_profiler_begin(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void internal_m2n_profiler_end(int scope, long allocatedBytes);
    }

    /// <summary>Where a span began, on the profiler's own clocks.</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct ProfilerSpanStart
    {
        /// <summary>Wall clock, in nanoseconds.</summary>
        internal long startNs;
        /// <summary>Processor time of the thread, in nanoseconds.</summary>
        internal long cpuStartNs;
        /// <summary>The thread's next event when it began.</summary>
        internal ulong nextPosition;
        /// <summary>The scope around it.</summary>
        internal ulong scopePosition;
        /// <summary>The scopes open around it.</summary>
        internal uint depth;
    }

    /// <summary>
    /// Records the time and the managed memory allocated between its creation and its disposal. Use it with a
    /// 'using' statement. It may stay open across an 'await' or a 'yield': the record then also holds the time spent
    /// waiting and what other scripts allocated meanwhile. A scope that begins or ends on another thread than the
    /// script thread is not recorded.
    /// </summary>
    /// <example>
    /// using (var scope = new ProfilerScope("MyFunction"))
    /// {
    ///     // Code to profile
    /// }
    /// // The record is added here
    /// 
    /// // Or use the static helper:
    /// using (Profiler.Scope("MyFunction"))
    /// {
    ///     // Code to profile
    /// }
    /// </example>
    public struct ProfilerScope : IDisposable
    {
        private readonly string _name;
        private ProfilerSpanStart _start;
        private readonly long _allocatedAtStart;
        private bool _isOpen;

        /// <summary>
        /// Creates a new ProfilerScope and starts measuring, if the profiler records.
        /// </summary>
        /// <param name="name">Name of the performance record</param>
        public ProfilerScope(string name)
        {
            _name = name;
            _start = default;
            _isOpen = Profiler.isRecordingThread && Profiler.internal_m2n_profiler_start_span(out _start);
            _allocatedAtStart = _isOpen ? GC.GetAllocatedBytesForCurrentThread() : 0;
        }

        /// <summary>
        /// Stops measuring and adds the record to the profiler.
        /// </summary>
        public void Dispose()
        {
            if (!_isOpen)
            {
                return;
            }
            _isOpen = false;
            if (!Profiler.isRecordingThread)
            {
                return;
            }
            long allocated = GC.GetAllocatedBytesForCurrentThread() - _allocatedAtStart;
            Profiler.internal_m2n_profiler_add_span(_name, ref _start, allocated);
        }
    }

    /// <summary>
    /// The scopes the engine keeps around the code of scripts while the profiler records, named after the kind of
    /// call and the script's type: "Script/Update/Enemy".
    /// </summary>
    [AutoStaticsCleanup]
    internal static class ScriptScopes
    {
        internal const string Update = "Script/Update/";
        internal const string FixedUpdate = "Script/Fixed Update/";
        internal const string LateUpdate = "Script/Late Update/";
        internal const string ApplicationPause = "Script/Application Pause/";
        internal const string Coroutine = "Script/Coroutine/";
        internal const string Async = "Script/Async/";

        private const string NoScript = "No Script";

        private static Dictionary<(string call, Type type), string> names = new();

        // The names hold script types, which would keep an unloading domain alive.
        private static void OnStaticsCleanup()
        {
            names = new();
        }

        /// <summary>
        /// Opens the scope of a <paramref name="call"/> into scripts of <paramref name="type"/>, null for code no
        /// script runs. Dispose what it returns.
        /// </summary>
        internal static ScriptScope Begin(string call, Type type)
        {
            return Profiler.isRecording ? new ScriptScope(GetName(call, type)) : default;
        }

        /// <summary>
        /// Opens the scope of a <paramref name="call"/> into <paramref name="script"/>, null for code no script runs.
        /// Dispose what it returns.
        /// </summary>
        internal static ScriptScope Begin(string call, ScriptComponent script)
        {
            return Profiler.isRecording ? Begin(call, script?.GetType()) : default;
        }

        private static string GetName(string call, Type type)
        {
            if (!names.TryGetValue((call, type), out string name))
            {
                name = call + (type == null ? NoScript : ScriptCommands.NativeName(type));
                names.Add((call, type), name);
            }
            return name;
        }
    }

    /// <summary>A scope of <see cref="ScriptScopes"/>, closed when disposed. The default one is closed.</summary>
    internal readonly struct ScriptScope : IDisposable
    {
        private readonly bool isOpen;
        private readonly int scope;
        private readonly long allocatedAtStart;

        internal ScriptScope(string name)
        {
            scope = Profiler.internal_m2n_profiler_begin(name);
            isOpen = scope != -1;
            allocatedAtStart = isOpen ? GC.GetAllocatedBytesForCurrentThread() : 0;
        }

        /// <summary>Closes the scope.</summary>
        public void Dispose()
        {
            if (isOpen)
            {
                Profiler.internal_m2n_profiler_end(scope, GC.GetAllocatedBytesForCurrentThread() - allocatedAtStart);
            }
        }
    }
}
