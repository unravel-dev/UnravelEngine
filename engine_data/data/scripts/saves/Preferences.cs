using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// The game's own settings, a value by key (volume, language, key bindings), kept between runs in the player's
    /// folder (<see cref="Application.persistentDataPath"/>, under settings).
    /// </summary>
    /// <remarks>
    /// A key holds one value of one type: setting another type replaces it, and a get of another type returns the
    /// default. The values are written when one changed: on <see cref="Save"/>, when the app goes to the background,
    /// when play ends and when the game quits. The write runs in the background and keeps the previous file as a copy,
    /// which is read when the file is damaged. Keep a player's progress in <see cref="Saves"/>, not here.
    /// <para>In the browser a tab that closes or reloads can end the page before the browser stores the values, so a
    /// change not written before is lost: call <see cref="Save"/> after a change the player expects to keep.</para>
    /// </remarks>
    /// <example><code>
    /// float volume = Preferences.GetFloat("volume", 0.8f);
    /// Preferences.SetFloat("volume", slider.value);
    /// </code></example>
    public static class Preferences
    {
        /// <summary>The int of <paramref name="key"/>, or <paramref name="defaultValue"/> when it has none or one of
        /// another type.</summary>
        public static int GetInt(string key, int defaultValue = 0)
        {
            return string.IsNullOrEmpty(key) ? defaultValue : internal_m2n_preferences_get_int(key, defaultValue);
        }

        /// <summary>Gives <paramref name="key"/> the int <paramref name="value"/>.</summary>
        /// <exception cref="ArgumentException"><paramref name="key"/> is null or empty.</exception>
        public static void SetInt(string key, int value)
        {
            internal_m2n_preferences_set_int(CheckKey(key), value);
        }

        /// <summary>The float of <paramref name="key"/>, or <paramref name="defaultValue"/> when it has none or one of
        /// another type.</summary>
        public static float GetFloat(string key, float defaultValue = 0f)
        {
            return string.IsNullOrEmpty(key) ? defaultValue : internal_m2n_preferences_get_float(key, defaultValue);
        }

        /// <summary>Gives <paramref name="key"/> the float <paramref name="value"/>.</summary>
        /// <exception cref="ArgumentException"><paramref name="key"/> is null or empty, or <paramref name="value"/> is
        /// not a number or infinite: the file has no spelling for them.</exception>
        public static void SetFloat(string key, float value)
        {
            if (float.IsNaN(value) || float.IsInfinity(value))
            {
                throw new ArgumentException("A preference is a finite number: NaN and infinity cannot be kept.",
                                            nameof(value));
            }
            internal_m2n_preferences_set_float(CheckKey(key), value);
        }

        /// <summary>The bool of <paramref name="key"/>, or <paramref name="defaultValue"/> when it has none or one of
        /// another type.</summary>
        public static bool GetBool(string key, bool defaultValue = false)
        {
            return string.IsNullOrEmpty(key) ? defaultValue : internal_m2n_preferences_get_bool(key, defaultValue);
        }

        /// <summary>Gives <paramref name="key"/> the bool <paramref name="value"/>.</summary>
        /// <exception cref="ArgumentException"><paramref name="key"/> is null or empty.</exception>
        public static void SetBool(string key, bool value)
        {
            internal_m2n_preferences_set_bool(CheckKey(key), value);
        }

        /// <summary>The string of <paramref name="key"/>, or <paramref name="defaultValue"/> when it has none or one
        /// of another type.</summary>
        public static string GetString(string key, string defaultValue = "")
        {
            return string.IsNullOrEmpty(key) ? defaultValue
                                             : internal_m2n_preferences_get_string(key, defaultValue ?? string.Empty);
        }

        /// <summary>Gives <paramref name="key"/> the string <paramref name="value"/>; null keeps an empty
        /// string.</summary>
        /// <exception cref="ArgumentException"><paramref name="key"/> is null or empty.</exception>
        public static void SetString(string key, string value)
        {
            internal_m2n_preferences_set_string(CheckKey(key), value ?? string.Empty);
        }

        /// <summary>Whether <paramref name="key"/> has a value of any type.</summary>
        public static bool HasKey(string key)
        {
            return !string.IsNullOrEmpty(key) && internal_m2n_preferences_has_key(key);
        }

        /// <summary>Forgets the value of <paramref name="key"/>.</summary>
        public static void DeleteKey(string key)
        {
            if (!string.IsNullOrEmpty(key))
            {
                internal_m2n_preferences_delete_key(key);
            }
        }

        /// <summary>Forgets every value.</summary>
        public static void DeleteAll()
        {
            internal_m2n_preferences_delete_all();
        }

        /// <summary>
        /// Writes the values now when one changed, in the background. The game writes them on its own when it goes to
        /// the background, when play ends and when it quits; call this after a settings screen closes.
        /// </summary>
        public static void Save()
        {
            internal_m2n_preferences_save();
        }

        /// <exception cref="ArgumentException"><paramref name="key"/> is null or empty.</exception>
        private static string CheckKey(string key)
        {
            if (string.IsNullOrEmpty(key))
            {
                throw new ArgumentException("A preference key is a non-empty string.", nameof(key));
            }
            return key;
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_preferences_get_int(string key, int fallback);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_preferences_set_int(string key, int value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_preferences_get_float(string key, float fallback);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_preferences_set_float(string key, float value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_preferences_get_bool(string key, bool fallback);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_preferences_set_bool(string key, bool value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern string internal_m2n_preferences_get_string(string key, string fallback);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_preferences_set_string(string key, string value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_preferences_has_key(string key);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_preferences_delete_key(string key);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_preferences_delete_all();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_preferences_save();
    }
}
