#include "video_element.h"

#include <base/platform/config.hpp>
#include <engine/web/web_page.h>
#include <filesystem/mapped_file.h>
#include <logging/logging.h>

#include <bgfx/bgfx.h>

#if UNRAVEL_PLATFORM_EMSCRIPTEN
#include <emscripten/emscripten.h>

EM_JS_DEPS(unravel_video_element, "$GL,$WebGPU,$UTF8ToString,$stringToNewUTF8");

// A muted video element on the page's media file `name` (Module.unravelMediaFiles, a Blob the page assembled from the
// file's chunks), kept in Module.unravelVideos by its number with the size of its pictures, the clip's duration in
// seconds and whether its pictures go into WebGPU textures; -1 when the page holds no such file, 0 when it cannot play
// `type`. A picture callback marks each new picture, so a held one is copied once.
EM_JS(int, unravel_video_create, (const char* name, const char* type, int width, int height, double duration, int webgpu), {
    const files = Module.unravelMediaFiles;
    const file = files && files.get(UTF8ToString(name));
    if (!file) {
        return -1;
    }
    const video = document.createElement('video');
    if (!video.canPlayType(UTF8ToString(type))) {
        return 0;
    }
    const videos = Module.unravelVideos || (Module.unravelVideos = { next: 1, items: new Map() });
    const id = videos.next++;
    // The URL names the page's Blob: the element reads the file from there, no copy is made.
    const url = URL.createObjectURL(file);
    const state = {
        video, url, width, height, duration, webgpu: webgpu !== 0, error: null, newPicture: true, tracksPictures: false,
        copiedAt: -1, heldAt: -1
    };
    video.muted = true;
    video.defaultMuted = true;
    video.playsInline = true;
    video.preload = 'auto';
    video.addEventListener('error', () => {
        const error = video.error;
        state.error = error && error.message ? error.message : 'the file did not decode';
    });
    if (typeof video.requestVideoFrameCallback === 'function') {
        const onPicture = () => {
            state.newPicture = true;
            if (videos.items.has(id)) {
                video.requestVideoFrameCallback(onPicture);
            }
        };
        video.requestVideoFrameCallback(onPicture);
        state.tracksPictures = true;
    }
    video.src = url;
    videos.items.set(id, state);
    return id;
});

// Moves the element after the clock, then copies its newest picture into the texture: 1 when it copied one, 0 when
// there is none to copy yet, -1 when the element failed (unravel_video_take_error says why).
EM_JS(int, unravel_video_show, (int id, double time, int playing, double rate, int loop, unsigned texture), {
    const state = Module.unravelVideos && Module.unravelVideos.items.get(id);
    if (!state || state.error) {
        return -1;
    }
    const video = state.video;
    try {
        if (video.loop !== (loop !== 0)) {
            video.loop = loop !== 0;
        }
        // How far the element is ahead of the clock, the nearer way round a loop's end. The clip's duration, not the
        // element's: an element reports its file's whole length when the file's edit list cuts the clip shorter. An
        // element past the clip's end shows pictures the clip cuts away, wherever a loop puts the clock.
        const duration = state.duration;
        const isPastEnd = video.currentTime > duration + 0.05;
        let ahead = video.currentTime - time;
        if (loop && duration > 0 && !isPastEnd) {
            ahead = ((ahead % duration) + 1.5 * duration) % duration - 0.5 * duration;
        }
        const drift = Math.abs(ahead);
        if (playing && rate > 0) {
            state.heldAt = -1;
            if (drift > 0.2 && !video.seeking) {
                video.currentTime = time;
            }
            // A small gap closes by playing up to a tenth slower or faster, in steps of 2%, where a seek would stall.
            const nudge = drift > 0.03 ? Math.round(Math.min(Math.max(-ahead, -0.1), 0.1) * 50) / 50 : 0;
            const wanted = Math.min(Math.max(rate * (1 + nudge), 0.0625), 16);
            if (Math.abs(video.playbackRate - wanted) > 0.001) {
                video.playbackRate = wanted;
            }
            // play() on an element that ended starts it over: it holds its last picture until the clock moves back.
            if (video.paused && !video.ended) {
                video.play().catch(() => {});
            }
        } else {
            if (!video.paused) {
                video.pause();
            }
            // Once per clock time: an element that ends before the clock does keeps its own end.
            if (state.heldAt !== time && drift > 0.001 && !video.seeking) {
                video.currentTime = time;
                state.heldAt = time;
            }
        }
        // Without picture callbacks a picture is new when the element's time moved since the last copy.
        const isStale = state.tracksPictures ? !state.newPicture : state.copiedAt === video.currentTime;
        if (texture === 0 || video.readyState < 2 || isStale) {
            return 0;
        }
        if (video.videoWidth !== state.width || video.videoHeight !== state.height) {
            state.error = 'its pictures are ' + video.videoWidth + ' x ' + video.videoHeight + ', not ' + state.width +
                          ' x ' + state.height + ' as the clip says';
            return -1;
        }
        if (state.webgpu) {
            Module.preinitializedWebGPUDevice.queue.copyExternalImageToTexture(
                { source: video }, { texture: WebGPU.getJsObject(texture) }, [state.width, state.height]);
        } else {
            const gl = GL.currentContext.GLctx;
            const bound = gl.getParameter(gl.TEXTURE_BINDING_2D);
            gl.bindTexture(gl.TEXTURE_2D, GL.textures[texture]);
            gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, video);
            gl.bindTexture(gl.TEXTURE_2D, bound);
        }
        state.newPicture = false;
        state.copiedAt = video.currentTime;
        return 1;
    } catch (e) {
        state.error = String(e);
        return -1;
    }
});

// Why the element failed, as text the caller frees; null when it did not.
EM_JS(char*, unravel_video_take_error, (int id), {
    const state = Module.unravelVideos && Module.unravelVideos.items.get(id);
    return state && state.error ? stringToNewUTF8(state.error) : 0;
});

EM_JS(void, unravel_video_destroy, (int id), {
    const videos = Module.unravelVideos;
    const state = videos && videos.items.get(id);
    if (!state) {
        return;
    }
    videos.items.delete(id);
    state.video.pause();
    state.video.removeAttribute('src');
    state.video.load();
    URL.revokeObjectURL(state.url);
});
#endif

namespace unravel
{

namespace
{
/// The codec string of @p clip's codec and bit depth, in the form a browser's canPlayType reads.
auto get_video_codec_string(const video_clip& clip) -> std::string
{
    const bool is_deep = clip.bit_depth > 8;
    switch(clip.codec)
    {
        case video_codec::h264:
            return is_deep ? "avc1.6E0028" : "avc1.640028";
        case video_codec::h265:
            return is_deep ? "hvc1.2.4.L120.90" : "hvc1.1.6.L120.90";
        case video_codec::av1:
            return fmt::format("av01.0.08M.{:02}", std::uint32_t(clip.bit_depth));
        case video_codec::vp9:
            return is_deep ? "vp09.02.40.10" : "vp09.00.40.08";
    }
    return {};
}
} // namespace

video_element::~video_element()
{
    close();
}

auto video_element::open(const video_clip& clip) -> bool
{
    close();
    error_.clear();
#if UNRAVEL_PLATFORM_EMSCRIPTEN
    const std::string name = get_video_page_file_name(clip);
    id_ = unravel_video_create(name.c_str(),
                               get_video_element_type(clip).c_str(),
                               int(clip.width),
                               int(clip.height),
                               get_video_duration_seconds(clip),
                               bgfx::getRendererType() == bgfx::RendererType::WebGPU ? 1 : 0);
    if(id_ < 0)
    {
        id_ = 0;
        error_ = fmt::format("The page did not load the video's file {}.", name);
        return false;
    }
    if(id_ == 0)
    {
        error_ = fmt::format("This browser does not play {}-bit {} video.",
                             std::uint32_t(clip.bit_depth),
                             get_video_codec_name(clip.codec));
        return false;
    }
    return true;
#else
    error_ = "Only a browser plays this clip: it holds the source file for the page's video element.";
    return false;
#endif
}

auto video_element::show(const gfx::texture& texture, std::int64_t time_us, bool playing, float rate, bool loop)
    -> video_element_show
{
#if UNRAVEL_PLATFORM_EMSCRIPTEN
    if(id_ == 0 || !error_.empty())
    {
        return video_element_show::failed;
    }
    // Zero until the frame that creates the texture has run: the element moves meanwhile, and copies after.
    const auto native = bgfx::getInternal(texture.native_handle());
    const int shown = unravel_video_show(id_,
                                         double(time_us) / 1000000.0,
                                         playing ? 1 : 0,
                                         double(rate),
                                         loop ? 1 : 0,
                                         unsigned(native));
    if(shown < 0)
    {
        error_ = fmt::format("The browser stopped playing it: {}.", web_page::take_text(unravel_video_take_error(id_)));
        return video_element_show::failed;
    }
    return shown > 0 ? video_element_show::copied : video_element_show::kept;
#else
    (void)texture;
    (void)time_us;
    (void)playing;
    (void)rate;
    (void)loop;
    return video_element_show::failed;
#endif
}

auto video_element::get_error() const -> const std::string&
{
    return error_;
}

void video_element::close()
{
#if UNRAVEL_PLATFORM_EMSCRIPTEN
    if(id_ != 0)
    {
        unravel_video_destroy(id_);
    }
#endif
    id_ = 0;
}

auto get_video_element_type(const video_clip& clip) -> std::string
{
    return fmt::format("video/mp4; codecs=\"{}\"", get_video_codec_string(clip));
}

auto get_video_page_file_name(const video_clip& clip) -> std::string
{
    return fs::get_host_file_name(clip.data_file);
}

} // namespace unravel
