#pragma once
#include <engine/engine_export.h>

#include <engine/video/video_clip.h>

#include <graphics/texture.h>

#include <cstdint>
#include <string>

namespace unravel
{

/// What a video_element::show did with the texture.
enum class video_element_show
{
    /// The browser stopped playing the file; video_element::get_error says why.
    failed,
    /// The texture keeps its picture: the element has no newer one.
    kept,
    /// The element's newest picture went into the texture.
    copied,
};

/**
 * @brief The page's video element playing a browser build's clip into a texture: the browser decodes the source file,
 * which the page holds as the clip's data file outside the player's memory, muted, and each show() copies the
 * element's newest picture into the texture.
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
     * @brief Makes the element on @p clip's source file, the page's file of @ref get_video_page_file_name.
     * @return False when the page has no such file or cannot play it; @ref get_error says why.
     */
    auto open(const video_clip& clip) -> bool;

    /**
     * @brief Shows the clock at @p time_us: the element plays at @p rate (times real time) when @p playing and the
     * rate is above 0, else holds there, starts over at its end when @p loop, and its newest picture goes into
     * @p texture, an RGBA8 render target of the clip's size, when it is new.
     * @return Whether a new picture went in; failed once the browser stopped playing the file, which
     * @ref get_error explains.
     */
    auto show(const gfx::texture& texture, std::int64_t time_us, bool playing, float rate, bool loop)
        -> video_element_show;

    /// Why open() failed, or why the browser stopped playing the file, as a sentence; empty while it plays.
    auto get_error() const -> const std::string&;

private:
    /// Removes the element and lets go of the file.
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

/**
 * @brief The name the page holds a loaded browser clip's data file by: its path below the application's folder
 * (binary:/), '/' separated, as the build's data manifest lists it ("data/app/compiled/intro.mp4.asset.video").
 */
ENGINE_EXPORT auto get_video_page_file_name(const video_clip& clip) -> std::string;

} // namespace unravel
