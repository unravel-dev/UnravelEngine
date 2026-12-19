#include "video_stream.h"

#include <graphics/graphics.h>
#include <logging/logging.h>

#include <bx/bx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace unravel
{

namespace
{
static_assert(int(video_codec::h264) == bgfx::VideoCodec::H264 && int(video_codec::h265) == bgfx::VideoCodec::H265 &&
                  int(video_codec::av1) == bgfx::VideoCodec::AV1 && int(video_codec::vp9) == bgfx::VideoCodec::VP9,
              "video_codec follows bgfx::VideoCodec");
static_assert(sizeof(bgfx::VideoDecoderFrame) % alignof(bgfx::VideoDecoderAu) == 0,
              "a decoder frame's units follow it aligned");

constexpr std::uint32_t k_video_decoder_init_magic = BX_MAKEFOURCC('V', 'D', 'I', 0x0);
constexpr std::uint32_t k_video_decoder_frame_magic = BX_MAKEFOURCC('V', 'D', 'F', 0x0);
constexpr std::uint32_t k_min_video_queue_bytes = 16u << 20;
/// Where a decoder frame's units start: right after the frame.
constexpr std::uint32_t k_video_units_offset = sizeof(bgfx::VideoDecoderFrame);

auto to_bgfx_video_codec(video_codec codec) -> bgfx::VideoCodec::Enum
{
    return bgfx::VideoCodec::Enum(codec);
}

/// The bytes of @p batch's units, back to back in @p clip's bitstream.
auto get_video_batch_bytes(const video_clip& clip, const video_batch& batch) -> std::uint32_t
{
    if(batch.empty())
    {
        return 0;
    }
    const video_access_unit& last = clip.access_units[batch.end - 1];
    return std::uint32_t(last.offset + last.size - clip.access_units[batch.first].offset);
}

/// The most bytes @p window units of @p clip in a row hold, in decode order.
auto get_video_window_bytes(const video_clip& clip, std::size_t window) -> std::uint64_t
{
    std::uint64_t bytes = 0;
    std::uint64_t largest = 0;
    for(std::size_t index = 0; index < clip.access_units.size(); ++index)
    {
        bytes += clip.access_units[index].size;
        if(index >= window)
        {
            bytes -= clip.access_units[index - window].size;
        }
        largest = std::max(largest, bytes);
    }
    return largest;
}

/// The bytes of the largest batch a restart hands the decoder: from a key picture (or the first unit) to the first
/// unit past the look-ahead of the next key picture's time, the farthest a restart within that key's pictures goes.
auto get_video_restart_bytes(const video_clip& clip) -> std::uint64_t
{
    const auto& units = clip.access_units;
    std::uint64_t largest = 0;
    std::uint64_t bytes = 0;
    std::size_t start = 0;
    std::size_t end = 0;
    for(std::size_t key = 0; key < units.size();)
    {
        std::size_t next_key = key + 1;
        while(next_key < units.size() && !units[next_key].is_key)
        {
            ++next_key;
        }
        const std::int64_t last_time = next_key < units.size() ? units[next_key].pts_us : clip.duration_us;
        const std::int64_t limit = last_time + video_playback::lookahead_us;
        // The batch [start, end) moves forward only: a unit the last batch took is within this one's look-ahead too.
        if(end <= key)
        {
            start = key;
            end = key;
            bytes = 0;
        }
        for(; start < key; ++start)
        {
            bytes -= units[start].size;
        }
        for(; end < units.size() && units[end].pts_us <= limit; ++end)
        {
            bytes += units[end].size;
        }
        largest = std::max(largest, bytes);
        key = next_key;
    }
    return largest;
}

/// Why @p clip cannot play on a device with @p caps, as a sentence; empty when it can.
auto get_video_open_problem(const std::shared_ptr<const video_clip>& clip, const gfx::device_caps& caps)
    -> std::string
{
    if(!clip)
    {
        return "No video to play.";
    }
    if(std::string problem = get_video_clip_problem(*clip); !problem.empty())
    {
        return problem;
    }
    // The page's video element says itself whether the browser plays the file.
    if(is_browser_video_clip(*clip))
    {
        return {};
    }
    return get_video_decode_problem(*clip, caps);
}

auto make_video_decoder_init(const video_clip& clip) -> const bgfx::Memory*
{
    const auto parameter_bytes = std::uint32_t(clip.parameter_sets.size());
    const bgfx::Memory* memory = bgfx::alloc(std::uint32_t(sizeof(bgfx::VideoDecoderInit)) + parameter_bytes);
    std::uint8_t* parameter_sets = memory->data + sizeof(bgfx::VideoDecoderInit);
    std::memcpy(parameter_sets, clip.parameter_sets.data(), parameter_bytes);
    const bgfx::VideoDecoderInit init{
        .magic = k_video_decoder_init_magic,
        .codec = to_bgfx_video_codec(clip.codec),
        .parameterSets = parameter_sets,
        .parameterSetsSize = parameter_bytes,
        .cachedAuBytes = get_video_queue_bytes(clip),
        .flags = BGFX_VIDEO_DECODER_INIT_NONE,
    };
    std::memcpy(memory->data, &init, sizeof(init));
    return memory;
}

/**
 * @brief The texture @p clip's pictures go into, in @p format with @p flags (BGFX_TEXTURE_*): the GPU's decoder made
 * from @p decoder_init writes it, or without one a page's video element copies into it.
 */
auto create_video_texture(const video_clip& clip,
                          bgfx::TextureFormat::Enum format,
                          std::uint64_t flags,
                          const bgfx::Memory* decoder_init) -> gfx::texture::ptr
{
    const gfx::texture_desc desc{
        .size = {clip.width, clip.height},
        .format = format,
        .flags = flags | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP,
        .is_gpu_written = true,
    };
    auto texture = std::make_shared<gfx::texture>(desc, decoder_init);
    texture->set_name("video");
    return texture;
}
} // namespace

video_stream::~video_stream()
{
    close();
}

auto video_stream::open(std::shared_ptr<const video_clip> clip) -> bool
{
    close();
    const gfx::device_caps& caps = gfx::get_device_caps();
    error_ = get_video_open_problem(clip, caps);
    if(!error_.empty())
    {
        return false;
    }
    if(is_browser_video_clip(*clip))
    {
        return open_element(std::move(clip));
    }
    texture_ = create_video_texture(*clip,
                                    get_video_texture_format(caps),
                                    BGFX_TEXTURE_NONE,
                                    make_video_decoder_init(*clip));
    if(!texture_->has_gpu_copy())
    {
        texture_.reset();
        error_ = fmt::format("The video decoder does not take this {} stream: its coded size or its reference "
                             "pictures are beyond what this device decodes.",
                             get_video_codec_name(clip->codec));
        return false;
    }
    clip_ = std::move(clip);
    playback_.reset(clip_->access_units, clip_->duration_us);
    return true;
}

auto video_stream::open_element(std::shared_ptr<const video_clip> clip) -> bool
{
    auto element = std::make_unique<video_element>();
    if(!element->open(*clip))
    {
        error_ = element->get_error();
        return false;
    }
    // copyExternalImageToTexture writes only render targets.
    texture_ = create_video_texture(*clip, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_RT, nullptr);
    element_ = std::move(element);
    clip_ = std::move(clip);
    playback_.reset({}, clip_->duration_us);
    return true;
}

void video_stream::close()
{
    element_.reset();
    texture_.reset();
    clip_.reset();
    playback_.reset({}, 0);
}

auto video_stream::is_open() const -> bool
{
    return texture_ != nullptr;
}

void video_stream::update(std::int64_t elapsed_us, float time_scale)
{
    if(!is_open())
    {
        return;
    }
    if(element_)
    {
        playback_.advance(elapsed_us);
        if(!element_->show(*texture_,
                           playback_.get_time_us(),
                           playback_.is_playing(),
                           playback_.get_speed() * time_scale,
                           playback_.is_looping()))
        {
            // The element plays no more: the stream closes and keeps the reason.
            error_ = element_->get_error();
            close();
        }
        return;
    }
    const video_batch batch = playback_.advance(elapsed_us);
    // Once the last unit went, every frame says so: MediaCodec ends the stream when it comes with an empty queue.
    const std::uint8_t final_flag = batch.is_complete ? BGFX_VIDEO_DECODE_FRAME_FINAL : BGFX_VIDEO_DECODE_FRAME_NONE;
    if(!batch.empty())
    {
        const std::uint8_t restart_flag = batch.restart ? BGFX_VIDEO_DECODE_FRAME_SET : BGFX_VIDEO_DECODE_FRAME_NONE;
        submit(batch, std::uint8_t(restart_flag | final_flag));
    }
    // bgfx picks the picture to show only for a frame without units.
    submit(video_batch{}, final_flag);
}

void video_stream::follow(std::int64_t sound_us)
{
    if(!is_open())
    {
        return;
    }
    // The page's element seeks on its own when it drifts; the decoder holds a picture ahead of the sound rather than
    // start over at a key picture.
    playback_.seek(element_ ? sound_us : get_followed_video_time(playback_.get_time_us(), sound_us));
    update(0);
}

auto video_stream::get_playback() -> video_playback&
{
    return playback_;
}

auto video_stream::get_texture() const -> const gfx::texture::ptr&
{
    return texture_;
}

auto video_stream::get_error() const -> const std::string&
{
    return error_;
}

void video_stream::submit(const video_batch& batch, std::uint8_t flags)
{
    const bgfx::Memory* memory = bgfx::alloc(get_video_decoder_frame_size(*clip_, batch));
    write_video_decoder_frame(memory->data, *clip_, batch, playback_.get_time_us(), flags);
    bgfx::updateTexture2D(texture_->native_handle(), 0, 0, 0, 0, clip_->width, clip_->height, memory);
}

auto get_video_decode_problem(const video_clip& clip, const gfx::device_caps& caps) -> std::string
{
    const char* codec_name = get_video_codec_name(clip.codec);
    const bgfx::VideoCodec::Enum codec = to_bgfx_video_codec(clip.codec);
    if(!caps.has_video_decode)
    {
        return fmt::format("This device decodes no video with {}.", bgfx::getRendererName(caps.renderer));
    }
    if(codec >= bgfx::VideoCodec::Count || caps.video_codecs[codec] == 0)
    {
        return fmt::format("This device does not decode {} video.", codec_name);
    }
    if(!caps.can_decode_video(codec, clip.bit_depth, std::uint8_t(clip.chroma)))
    {
        return fmt::format("This device does not decode {}-bit {} {} video.",
                           std::uint32_t(clip.bit_depth),
                           get_video_chroma_name(clip.chroma),
                           codec_name);
    }
    if(get_video_texture_format(caps) == bgfx::TextureFormat::Unknown)
    {
        return "This device has no texture format its video decoder writes.";
    }
    if(clip.width > caps.max_texture_size || clip.height > caps.max_texture_size)
    {
        return fmt::format("The video is {} x {}, larger than the {} pixels a texture spans on this device.",
                           clip.width,
                           clip.height,
                           caps.max_texture_size);
    }
    return {};
}

auto get_video_texture_format(const gfx::device_caps& caps) -> bgfx::TextureFormat::Enum
{
    for(const auto format : {bgfx::TextureFormat::RGBA8, bgfx::TextureFormat::BGRA8})
    {
        if(caps.has_format_caps(format, BGFX_CAPS_FORMAT_TEXTURE_VIDEO_DECODE_DST))
        {
            return format;
        }
    }
    return bgfx::TextureFormat::Unknown;
}

auto get_video_queue_bytes(const video_clip& clip) -> std::uint32_t
{
    const std::size_t count = clip.access_units.size();
    // A look-ahead in pictures, at the clip's frame rate: the units of one update and the next.
    const double frame_rate = get_video_frame_rate(clip);
    const double lookahead_frames = std::ceil(frame_rate * double(video_playback::lookahead_us) / 1000000.0);
    const std::size_t window = frame_rate > 0.0 ? std::min(std::size_t(lookahead_frames) + 1, count) : count;
    // bgfx drops the oldest pictures past the queue when a later key picture waits: a restart's batch must fit whole.
    const std::uint64_t bytes = std::max(2 * get_video_window_bytes(clip, window), get_video_restart_bytes(clip));
    return std::uint32_t(
        std::clamp<std::uint64_t>(bytes, k_min_video_queue_bytes, std::numeric_limits<std::uint32_t>::max()));
}

auto get_video_decoder_frame_size(const video_clip& clip, const video_batch& batch) -> std::uint32_t
{
    return k_video_units_offset + (batch.end - batch.first) * std::uint32_t(sizeof(bgfx::VideoDecoderAu)) +
           get_video_batch_bytes(clip, batch);
}

void write_video_decoder_frame(std::uint8_t* destination,
                               const video_clip& clip,
                               const video_batch& batch,
                               std::int64_t presentation_us,
                               std::uint8_t flags)
{
    std::uint8_t* units = destination + k_video_units_offset;
    std::uint8_t* bytes = units + (batch.end - batch.first) * sizeof(bgfx::VideoDecoderAu);
    for(std::uint32_t index = batch.first; index < batch.end; ++index)
    {
        const video_access_unit& unit = clip.access_units[index];
        const bgfx::VideoDecoderAu entry{.size = unit.size, .ptsUs = unit.pts_us};
        std::memcpy(units + (index - batch.first) * sizeof(entry), &entry, sizeof(entry));
    }
    if(!batch.empty())
    {
        std::memcpy(bytes,
                    clip.bitstream.data() + clip.access_units[batch.first].offset,
                    get_video_batch_bytes(clip, batch));
    }
    const bgfx::VideoDecoderFrame frame{
        .magic = k_video_decoder_frame_magic,
        .bitstream = batch.empty() ? nullptr : bytes,
        .aus = batch.empty() ? nullptr : reinterpret_cast<const bgfx::VideoDecoderAu*>(units),
        .numAus = batch.end - batch.first,
        .presentationTimeUs = presentation_us,
        .flags = flags,
    };
    std::memcpy(destination, &frame, sizeof(frame));
}

} // namespace unravel
