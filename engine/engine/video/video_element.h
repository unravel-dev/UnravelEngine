#pragma once
#include <engine/engine_export.h>

#include <engine/video/video_clip.h>

#include <graphics/texture.h>

#include <cstdint>
#include <string>

namespace unravel
{

/**
 * @brief The page's video element playing a browser build's clip (video_clip::container) into a texture: the browser
 * decodes the source file, muted, and each show() copies the element's newest picture into the texture.
 *
 * The element follows a clock the caller keeps: it plays at that clock's rate, is moved to its time when the two
 * drift apart, and holds on its time while the clock stands. Outside a browser no element exists and open() fails.
 */
class ENGINE_EXPORT video_element
{
public:
    video_element() = default;
    video_element(const video_element&) = delete;
    auto operator=(const video_element&) -> video_element& = delete;
    ~video_element();

    /**
     * @brief Makes the element on @p clip's source file.
     * @return False when the page cannot play it; @ref get_error says why.
     */
    auto open(const video_clip& clip) -> bool;

    /**
     * @brief Shows the clock at @p time_us: the element plays at @p rate (times real time) when @p playing and the
     * rate is above 0, else holds there, starts over at its end when @p loop, and its newest picture goes into
     * @p texture, an RGBA8 render target of the clip's size.
     * @return False once the browser stopped playing the file; @ref get_error says why.
     */
    auto show(const gfx::texture& texture, std::int64_t time_us, bool playing, float rate, bool loop) -> bool;

    /// Why open() failed, or why the browser stopped playing the file, as a sentence; empty while it plays.
    auto get_error() const -> const std::string&;

private:
    /// Removes the element and lets go of its copy of the file.
    void close();

    /// The page's number of the element; 0 when there is none.
    int id_{};
    std::string error_;
};

/**
 * @brief The type a browser's canPlayType answers for @p clip: an MP4 file with a codec string of the clip's codec
 * and bit depth, as 'video/mp4; codecs="avc1.640028"'.
 */
ENGINE_EXPORT auto get_video_element_type(const video_clip& clip) -> std::string;

} // namespace unravel
