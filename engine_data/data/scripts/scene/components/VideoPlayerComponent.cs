using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Plays a <see cref="VideoClip"/> into a Render Texture while the game runs, so a material, a UI image or a
    /// script shows it. The clip decodes on the graphics processor, or in a browser in the page's video element; a
    /// device or graphics API that decodes neither (OpenGL alone, a browser without the codec) shows no picture and
    /// logs why once. A clip holds no sound: <see cref="audioSource"/> plays it.
    /// </summary>
    public class VideoPlayerComponent : Component
    {
        private VideoClip clip_;

        /// <summary>
        /// The clip it plays. A playing player starts the new clip from its beginning once it loads.
        /// </summary>
        public VideoClip clip
        {
            get
            {
                Guid uid = internal_m2n_video_player_get_clip(owner);
                if (uid == Guid.Empty)
                {
                    clip_ = null;
                }
                else if (clip_ == null || clip_.uid != uid)
                {
                    clip_ = new VideoClip { uid = uid };
                }
                return clip_;
            }
            set
            {
                clip_ = value;
                internal_m2n_video_player_set_clip(owner, value?.uid ?? Guid.Empty);
            }
        }

        /// <summary>
        /// The Render Texture its pictures are copied into, at the texture's size: a Render Texture asset (.rtex) or
        /// one made with <see cref="RenderTexture.Create(int, int)"/>. Null copies nothing. A texture that is not a
        /// render texture shows nothing.
        /// </summary>
        public Texture targetTexture
        {
            get
            {
                Guid uid = internal_m2n_video_player_get_target(owner);
                return uid == Guid.Empty ? null : new Texture { uid = uid };
            }
            set => internal_m2n_video_player_set_target(owner, value?.uid ?? Guid.Empty);
        }

        /// <summary>
        /// Whether the clip starts playing when play starts, or when the entity becomes active in play.
        /// </summary>
        public bool autoPlay
        {
            get => internal_m2n_video_player_get_auto_play(owner);
            set => internal_m2n_video_player_set_auto_play(owner, value);
        }

        /// <summary>
        /// Whether the clip starts over at its end instead of stopping on its last picture.
        /// </summary>
        public bool loop
        {
            get => internal_m2n_video_player_get_loop(owner);
            set => internal_m2n_video_player_set_loop(owner, value);
        }

        /// <summary>
        /// How fast the clip plays: 1 is real time, 0.5 half speed, from 0 to 4. It plays on game time, so it also
        /// follows <see cref="Time.timeScale"/> and stops while the game is paused. While its
        /// <see cref="audioSource"/> plays, it follows the sound, which plays at this speed and no time scale slows.
        /// </summary>
        public float speed
        {
            get => internal_m2n_video_player_get_speed(owner);
            set => internal_m2n_video_player_set_speed(owner, value);
        }

        /// <summary>
        /// The entity whose <see cref="AudioSourceComponent"/> plays the video's sound. The player starts, pauses,
        /// stops, moves and loops the sound with the video and plays it at <see cref="speed"/>, and while the sound
        /// plays the video keeps to it. Set in play, the old entity's sound stops, and the new one plays from the
        /// video's time while the video plays. <see cref="Entity.Invalid"/> plays no sound, and reads back for an entity that was
        /// destroyed.
        /// </summary>
        public Entity audioSource
        {
            get => internal_m2n_video_player_get_audio_source(owner);
            set => internal_m2n_video_player_set_audio_source(owner, value);
        }

        /// <summary>
        /// Whether the clip's clock runs. It is false again once a clip that does not loop reaches its end.
        /// </summary>
        public bool isPlaying => internal_m2n_video_player_is_playing(owner);

        /// <summary>
        /// Where the clip is, in seconds from its first picture; 0 while stopped. Setting it moves a playing or paused
        /// clip there, clamped to its length. A clip that waits to start, still loading or before Auto Play starts it
        /// (as in <c>OnStart</c>), starts there; a stopped player ignores it. A time read and written back leaves the
        /// clip where it is.
        /// </summary>
        public double time
        {
            get => internal_m2n_video_player_get_time(owner);
            set => internal_m2n_video_player_set_time(owner, value);
        }

        /// <summary>
        /// Plays the clip, from where it was paused or else from its beginning. A clip still loading starts when it
        /// finishes.
        /// </summary>
        public void Play()
        {
            internal_m2n_video_player_play(owner);
        }

        /// <summary>
        /// Holds the picture where it is; <see cref="Play"/> goes on from there.
        /// </summary>
        public void Pause()
        {
            internal_m2n_video_player_pause(owner);
        }

        /// <summary>
        /// Closes the clip's decoder: the next <see cref="Play"/> starts the clip from its beginning. The Render
        /// Texture keeps the last picture copied into it.
        /// </summary>
        public void Stop()
        {
            internal_m2n_video_player_stop(owner);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Guid internal_m2n_video_player_get_clip(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_clip(Entity eid, Guid clip);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Guid internal_m2n_video_player_get_target(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_target(Entity eid, Guid texture);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_video_player_get_auto_play(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_auto_play(Entity eid, bool on);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_video_player_get_loop(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_loop(Entity eid, bool on);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern float internal_m2n_video_player_get_speed(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_speed(Entity eid, float speed);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_video_player_get_audio_source(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_audio_source(Entity eid, Entity value);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern double internal_m2n_video_player_get_time(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_set_time(Entity eid, double seconds);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_video_player_is_playing(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_play(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_pause(Entity eid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_video_player_stop(Entity eid);
    }
}
