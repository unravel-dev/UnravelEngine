using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{

    /// <summary>
    /// Represents an audio source component that can play, pause, and control audio playback in a scene.
    /// </summary>
    public class AudioSourceComponent : Component
    {
        private AudioClip clip_;

        /// <summary>
        /// Gets or sets the audio clip currently assigned to the audio source.
        /// </summary>
        /// <value>The currently assigned audio clip.</value>
        public AudioClip clip
        {
            get
            {
                var uid = internal_m2n_audio_source_get_audio_clip(owner);

                if (uid == Guid.Empty)
                {
                    clip_ = null;
                }
                else if (clip_ == null || clip_.uid != uid)
                {
                    clip_ = new AudioClip { uid = uid };
                }

                return clip_;
            }
            set
            {
                clip_ = value;
                internal_m2n_audio_source_set_audio_clip(owner, clip_?.uid ?? Guid.Empty);
            }
        }

        /// <summary>
        /// Gets or sets a value indicating whether the audio source loops playback.
        /// </summary>
        /// <value><c>true</c> if the audio source is set to loop; otherwise, <c>false</c>.</value>
        public bool loop
        {
            get
            {
                return internal_m2n_audio_source_get_loop(owner);
            }
            set
            {
                internal_m2n_audio_source_set_loop(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets the volume of the audio source.
        /// </summary>
        /// <value>A float value representing the audio source volume, where 1.0 is the default level.</value>
        public float volume
        {
            get
            {
                return internal_m2n_audio_source_get_volume(owner);
            }
            set
            {
                internal_m2n_audio_source_set_volume(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets the pitch of the audio source.
        /// </summary>
        /// <value>A float value representing the pitch, where 1.0 is normal pitch.</value>
        public float pitch
        {
            get
            {
                return internal_m2n_audio_source_get_pitch(owner);
            }
            set
            {
                internal_m2n_audio_source_set_pitch(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets how a spatial source gets quieter between <see cref="minDistance"/> and
        /// <see cref="maxDistance"/>.
        /// </summary>
        /// <value>The shape of the falloff; Linear by default.</value>
        public AudioFalloff falloff
        {
            get => (AudioFalloff)internal_m2n_audio_source_get_falloff(owner);
            set => internal_m2n_audio_source_set_falloff(owner, (byte)value);
        }

        /// <summary>
        /// Gets or sets the volume over the distance range that a Custom <see cref="falloff"/> follows: 0 is
        /// <see cref="minDistance"/>, 1 is <see cref="maxDistance"/> and everything past it.
        /// </summary>
        /// <value>A curve with at least one key.</value>
        public Curve falloffCurve
        {
            get => new Curve(internal_m2n_audio_source_get_falloff_curve(owner).ToStructArray<CurveKey>());
            set => internal_m2n_audio_source_set_falloff_curve(owner, CurveSampling.RequireKeys(value?.keys, nameof(falloffCurve)).ToByteArray());
        }

        /// <summary>
        /// Gets or sets how strongly the Linear and the Logarithmic <see cref="falloff"/> act.
        /// </summary>
        /// <value>0 to 10. With a Linear falloff, 0 keeps the volume at every distance and 1 reaches silence at
        /// <see cref="maxDistance"/>. A Logarithmic one always ends in silence there.</value>
        public float volumeRolloff
        {
            get
            {
                return internal_m2n_audio_source_get_volume_rolloff(owner);
            }
            set
            {
                internal_m2n_audio_source_set_volume_rolloff(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets the minimum distance for the audio source.
        /// </summary>
        /// <value>The minimum distance within which the audio source plays at full volume.</value>
        public float minDistance
        {
            get
            {
                return internal_m2n_audio_source_get_min_distance(owner);
            }
            set
            {
                internal_m2n_audio_source_set_min_distance(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets the maximum distance for the audio source.
        /// </summary>
        /// <value>The distance at which the falloff ends: silence, unless a low <see cref="volumeRolloff"/> or a
        /// Custom <see cref="falloff"/> keeps the source audible.</value>
        public float maxDistance
        {
            get
            {
                return internal_m2n_audio_source_get_max_distance(owner);
            }
            set
            {
                internal_m2n_audio_source_set_max_distance(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets a value indicating whether the audio source is muted.
        /// </summary>
        /// <value><c>true</c> if the audio source is muted; otherwise, <c>false</c>.</value>
        public bool mute
        {
            get
            {
                return internal_m2n_audio_source_get_mute(owner);
            }
            set
            {
                internal_m2n_audio_source_set_mute(owner, value);
            }
        }

        /// <summary>
        /// Gets or sets whether the source is spatial (3D world). When false, playback is
        /// listener-relative (2D / UI / music) and does not distance-attenuate.
        /// </summary>
        public bool spatial
        {
            get => internal_m2n_audio_source_get_spatial(owner);
            set => internal_m2n_audio_source_set_spatial(owner, value);
        }

        /// <summary>
        /// Gets or sets the mixer bus this source routes through.
        /// </summary>
        public AudioBus bus
        {
            get => (AudioBus)internal_m2n_audio_source_get_bus(owner);
            set => internal_m2n_audio_source_set_bus(owner, (byte)value);
        }

        /// <summary>
        /// Gets or sets the priority at the voice cap (<see cref="Audio.maxVoices"/>): higher values are kept, then
        /// louder sources. A source that is not heard plays on and comes back when there is room.
        /// </summary>
        public int priority
        {
            get => internal_m2n_audio_source_get_priority(owner);
            set => internal_m2n_audio_source_set_priority(owner, value);
        }

        /// <summary>
        /// Gets a value indicating whether the audio source is currently playing.
        /// </summary>
        /// <value><c>true</c> if the audio source is playing; otherwise, <c>false</c>.</value>
        public bool isPlaying
        {
            get
            {
                return internal_m2n_audio_source_is_playing(owner);
            }
        }

        /// <summary>
        /// Gets a value indicating whether the audio source is currently paused.
        /// </summary>
        /// <value><c>true</c> if the audio source is paused; otherwise, <c>false</c>.</value>
        public bool isPaused
        {
            get
            {
                return internal_m2n_audio_source_is_paused(owner);
            }
        }

        /// <summary>
        /// Gets or sets the current playback time of the audio source.
        /// </summary>
        /// <value>The current playback time in seconds.</value>
        public float time
        {
            get
            {
                return internal_m2n_audio_source_get_time(owner);
            }
            set
            {
                internal_m2n_audio_source_set_time(owner, value);
            }
        }

        /// <summary>
        /// Starts playing the audio source from the beginning.
        /// </summary>
        public void Play()
        {
            internal_m2n_audio_source_play(owner);
        }

        /// <summary>
        /// Stops playback of the audio source.
        /// </summary>
        public void Stop()
        {
            internal_m2n_audio_source_stop(owner);
        }

        /// <summary>
        /// Pauses playback of the audio source.
        /// </summary>
        public void Pause()
        {
            internal_m2n_audio_source_pause(owner);
        }

        /// <summary>
        /// Resumes playback of the audio source.
        /// </summary>
        public void Resume()
        {
            internal_m2n_audio_source_resume(owner);
        }

        /// <summary>
        /// Ramps the volume to @p volume over @p seconds of unscaled time, then stops the source when
        /// @p stopAtEnd. Setting volume ends a running fade.
        /// </summary>
        public void FadeTo(float volume, float seconds, bool stopAtEnd = false)
        {
            internal_m2n_audio_source_fade_to(owner, volume, seconds, stopAtEnd);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_fade_to(Entity eid, float volume, float seconds, bool stopAtEnd);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_audio_source_get_loop(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_loop(Entity eid, bool loop);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_audio_source_get_volume(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_volume(Entity eid, float volume);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_audio_source_get_pitch(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_pitch(Entity eid, float pitch);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_audio_source_get_volume_rolloff(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_volume_rolloff(Entity eid, float rolloff);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_audio_source_get_min_distance(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_min_distance(Entity eid, float distance);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_audio_source_get_max_distance(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_max_distance(Entity eid, float distance);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_audio_source_get_time(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_time(Entity eid, float seconds);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_audio_source_get_mute(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_mute(Entity eid, bool mute);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_audio_source_is_playing(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_audio_source_is_paused(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_play(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_stop(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_pause(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_resume(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Guid internal_m2n_audio_source_get_audio_clip(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_audio_clip(Entity eid, Guid uid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte internal_m2n_audio_source_get_falloff(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_falloff(Entity eid, byte falloff);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte[] internal_m2n_audio_source_get_falloff_curve(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_falloff_curve(Entity eid, byte[] keys);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_audio_source_get_spatial(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_spatial(Entity eid, bool spatial);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte internal_m2n_audio_source_get_bus(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_bus(Entity eid, byte bus);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern int internal_m2n_audio_source_get_priority(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_audio_source_set_priority(Entity eid, int priority);
    }
}
