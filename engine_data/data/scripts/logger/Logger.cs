using System;
using System.Diagnostics;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Writes messages to the engine log with automatic call-site information.
    /// </summary>
    public static class Log
    {
        /// <summary>
        /// Writes a trace-level log message.
        /// </summary>
        /// <param name="message">The message to log.</param>
        /// <param name="func">Caller member name (filled automatically).</param>
        /// <param name="file">Caller file path (filled automatically).</param>
        /// <param name="line">Caller line number (filled automatically).</param>
        public static void Trace(string message,
                                    [CallerMemberName] string func = "",
                                    [CallerFilePath] string file = "",
                                    [CallerLineNumber] int line = 0)
        {
            internal_m2n_log_trace(message, func, file, line);
        }

        /// <summary>
        /// Writes an info-level log message.
        /// </summary>
        /// <param name="message">The message to log.</param>
        /// <param name="func">Caller member name (filled automatically).</param>
        /// <param name="file">Caller file path (filled automatically).</param>
        /// <param name="line">Caller line number (filled automatically).</param>
        public static void Info(string message,
                                   [CallerMemberName] string func = "",
                                   [CallerFilePath] string file = "",
                                   [CallerLineNumber] int line = 0)
        {
            internal_m2n_log_info(message, func, file, line);
        }

        /// <summary>
        /// Writes a warning-level log message.
        /// </summary>
        /// <param name="message">The message to log.</param>
        /// <param name="func">Caller member name (filled automatically).</param>
        /// <param name="file">Caller file path (filled automatically).</param>
        /// <param name="line">Caller line number (filled automatically).</param>
        public static void Warning(string message,
                                      [CallerMemberName] string func = "",
                                      [CallerFilePath] string file = "",
                                      [CallerLineNumber] int line = 0)
        {
            internal_m2n_log_warning(message, func, file, line);
        }

        /// <summary>
        /// Writes an error-level log message.
        /// </summary>
        /// <param name="message">The message to log.</param>
        /// <param name="func">Caller member name (filled automatically).</param>
        /// <param name="file">Caller file path (filled automatically).</param>
        /// <param name="line">Caller line number (filled automatically).</param>
        public static void Error(string message,
                                    [CallerMemberName] string func = "",
                                    [CallerFilePath] string file = "",
                                    [CallerLineNumber] int line = 0)
        {
            internal_m2n_log_error(message, func, file, line);
        }

        /// <summary>
        /// Writes an exception to the log as an error at the line that failed, so opening the message from the console
        /// goes to that line: the innermost one of the project's scripts, where the stack trace has any.
        /// </summary>
        /// <param name="exception">The exception, logged with its stack trace.</param>
        /// <param name="context">What failed, written before the exception; may be empty.</param>
        /// <param name="func">Caller member name (filled automatically).</param>
        /// <param name="file">Caller file path (filled automatically).</param>
        /// <param name="line">Caller line number (filled automatically).</param>
        public static void Exception(Exception exception,
                                     string context = "",
                                     [CallerMemberName] string func = "",
                                     [CallerFilePath] string file = "",
                                     [CallerLineNumber] int line = 0)
        {
            StackFrame frame = FindFailingFrame(exception);
            if (frame != null)
            {
                func = frame.GetMethod()?.Name ?? "";
                file = frame.GetFileName();
                line = frame.GetFileLineNumber();
            }
            string message = string.IsNullOrEmpty(context) ? $"{exception}" : $"{context}: {exception}";
            internal_m2n_log_error(message, func, file, line);
        }

        /// <summary>The frame an exception's message links to; null when no frame has a source line.</summary>
        private static StackFrame FindFailingFrame(Exception exception)
        {
            StackFrame engineFrame = null;
            // The cause of a wrapped exception lies in the exception inside it.
            for (Exception cause = exception?.GetBaseException(); cause != null; cause = cause == exception ? null : exception)
            {
                foreach (StackFrame frame in new StackTrace(cause, true).GetFrames())
                {
                    if (string.IsNullOrEmpty(frame.GetFileName()))
                    {
                        continue;
                    }
                    if (frame.GetMethod()?.DeclaringType?.Assembly != typeof(Log).Assembly)
                    {
                        return frame;
                    }
                    engineFrame ??= frame;
                }
            }
            return engineFrame;
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_log_trace(string message, string func, string file, int line);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_log_info(string message, string func, string file, int line);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_log_warning(string message, string func, string file, int line);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_log_error(string message, string func, string file, int line);
    }
}
