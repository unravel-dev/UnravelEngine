#include "video_stream.h"

#include <graphics/graphics.h>
#include <logging/logging.h>

#include <bx/bx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>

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

/// How often @p clip shows a picture, in microseconds; 0 for a clip that shows none.
auto get_video_picture_interval_us(const video_clip& clip) -> std::int64_t
{
    const std::size_t count = get_video_frame_count(clip);
    return count > 0 ? clip.duration_us / std::int64_t(count) : 0;
}

/// Now on a steady clock, in microseconds.
auto get_video_steady_now_us() -> std::int64_t
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

/// A picture number no stream has given yet.
auto make_video_picture_version() -> std::uint64_t
{
    static std::atomic<std::uint64_t> last_version{0};
    return last_version.fetch_add(1, std::memory_order_relaxed) + 1;
}

/// The bytes of @p batch's units, back to back in @p clip's data.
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

/// Frees the bytes of a decoder init once bgfx has created the decoder from them.
void release_video_decoder_init(void* bytes, void* /*user_data*/)
{
    delete[] static_cast<std::uint8_t*>(bytes);
}

/// What @p clip's decoder is created with (write_video_decoder_init); null when its headers cannot be read.
auto make_video_decoder_init(const video_clip& clip, const fs::readable_file& data) -> const bgfx::Memory*
{
    const std::uint32_t size = get_video_decoder_init_size(clip);
    // bgfx frees what it allocates only through the call it goes to: the bytes stay ours until the headers are read.
    std::unique_ptr<std::uint8_t[]> bytes(new std::uint8_t[size]);
    if(!write_video_decoder_init(bytes.get(), clip, data))
    {
        return nullptr;
    }
    return bgfx::makeRef(bytes.release(), size, release_video_decoder_init);
}

/**
 * @brief The texture @p clip's pictures go into, in @p format with @p flags (BGFX_TEXTURE_*): the GPU's decoder made
 * from @p decoder_init writes it, or without one a page's video element copies into it. It starts transparent black:
 * a new texture holds whatever its memory held (Vulkan's) until the first picture comes.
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
    if(texture->has_gpu_copy())
    {
        bgfx::clear(texture->native_handle());
    }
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
    if(!open_video_data(*clip, data_, error_))
    {
        return false;
    }
    const bgfx::Memory* decoder_init = make_video_decoder_init(*clip, data_);
    if(decoder_init == nullptr)
    {
        close();
        error_ = "The video's data file could not be read.";
        return false;
    }
    texture_ = create_video_texture(*clip, get_video_texture_format(caps), BGFX_TEXTURE_NONE, decoder_init);
    if(!texture_->has_gpu_copy())
    {
        close();
        // The device check found the codec, format and size taken: bgfx refuses the rest of the headers.
        error_ = fmt::format("The video decoder does not take this {} stream: its headers use a profile or coding "
                             "tools that GPU video decoders do not decode.",
                             get_video_codec_name(clip->codec));
        return false;
    }
    clip_ = std::move(clip);
    playback_.reset(clip_->access_units, clip_->duration_us);
    picture_watch_ = video_picture_watch(get_video_picture_interval_us(*clip_));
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
    data_.close();
    clip_.reset();
    playback_.reset({}, 0);
    picture_watch_ = {};
    picture_version_ = 0;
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
        const video_element_show shown = element_->show(*texture_,
                                                        playback_.get_time_us(),
                                                        playback_.is_playing(),
                                                        playback_.get_speed() * time_scale,
                                                        playback_.is_looping());
        if(shown == video_element_show::failed)
        {
            // The element plays no more: the stream closes and keeps the reason.
            error_ = element_->get_error();
            close();
            return;
        }
        if(shown == video_element_show::copied)
        {
            note_new_picture();
        }
        return;
    }
    const video_batch batch = playback_.advance(elapsed_us);
    // Once the last unit went, every frame says so: MediaCodec ends the stream when it comes with an empty queue.
    const std::uint8_t final_flag = batch.is_complete ? BGFX_VIDEO_DECODE_FRAME_FINAL : BGFX_VIDEO_DECODE_FRAME_NONE;
    if(!batch.empty())
    {
        const std::uint8_t restart_flag = batch.restart ? BGFX_VIDEO_DECODE_FRAME_SET : BGFX_VIDEO_DECODE_FRAME_NONE;
        if(!submit(batch, std::uint8_t(restart_flag | final_flag)))
        {
            return;
        }
    }
    // bgfx picks the picture to show only for a frame without units.
    if(!submit(video_batch{}, final_flag))
    {
        return;
    }
    picture_watch_.note_update(playback_.get_time_us(), batch.end - batch.first, get_video_steady_now_us());
    if(picture_watch_.may_have_changed())
    {
        note_new_picture();
    }
}

void video_stream::note_new_picture()
{
    picture_version_ = make_video_picture_version();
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

auto video_stream::get_picture_version() const -> std::uint64_t
{
    return picture_version_;
}

auto video_stream::submit(const video_batch& batch, std::uint8_t flags) -> bool
{
    const bgfx::Memory* memory = bgfx::alloc(get_video_decoder_frame_size(*clip_, batch));
    const bool is_read = write_video_decoder_frame(memory->data, *clip_, data_, batch, playback_.get_time_us(), flags);
    // A frame that could not be read goes too, without units: bgfx frees the memory it was given.
    bgfx::updateTexture2D(texture_->native_handle(), 0, 0, 0, 0, clip_->width, clip_->height, memory);
    if(!is_read)
    {
        error_ = "The video's data file could not be read.";
        close();
    }
    return is_read;
}

auto open_video_data(const video_clip& clip, fs::readable_file& data, std::string& error) -> bool
{
    if(!data.open(clip.data_file))
    {
        error = fmt::format("The video's data file {} cannot be read.", clip.data_file);
        return false;
    }
    if(data.size() != get_video_picture_bytes(clip))
    {
        data.close();
        error = fmt::format("The video's data file {} does not match its compiled clip.", clip.data_file);
        return false;
    }
    return true;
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
    // The picture's texture is made at the picture's size.
    if(clip.width > caps.max_texture_size || clip.height > caps.max_texture_size)
    {
        return fmt::format("The video is {} x {}, larger than the {} pixels a texture spans on this device.",
                           clip.width,
                           clip.height,
                           caps.max_texture_size);
    }
    // The decoder writes whole coded blocks, so the coded size must fit a texture too.
    if(clip.coded_width > caps.max_texture_size || clip.coded_height > caps.max_texture_size)
    {
        return fmt::format("The video is coded at {} x {} pixels, larger than the {} a texture spans on this device.",
                           clip.coded_width,
                           clip.coded_height,
                           caps.max_texture_size);
    }
    return {};
}

auto is_gpu_decodable_video_format(video_codec codec, std::uint32_t bit_depth, video_chroma chroma) -> bool
{
    constexpr std::uint32_t h264_formats = BGFX_CAPS_VIDEO_CODEC_BIT_8 | BGFX_CAPS_VIDEO_CODEC_CHROMA_420;
    constexpr std::uint32_t other_formats = h264_formats | BGFX_CAPS_VIDEO_CODEC_BIT_10;
    const std::uint32_t formats = codec == video_codec::h264 ? h264_formats : other_formats;
    if(bit_depth > 0xff)
    {
        return false;
    }
    const std::uint32_t needed = gfx::get_video_format_caps(std::uint8_t(bit_depth), std::uint8_t(chroma));
    return needed != 0 && (formats & needed) == needed;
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

namespace
{
/// The size of the headers @p clip's decoder starts from: its parameter sets, or VP9's first picture.
auto get_video_decoder_headers_size(const video_clip& clip) -> std::uint32_t
{
    return has_video_parameter_sets(clip.codec) ? std::uint32_t(clip.parameter_sets.size())
                                                : clip.access_units.front().size;
}
} // namespace

auto get_video_decoder_init_size(const video_clip& clip) -> std::uint32_t
{
    return std::uint32_t(sizeof(bgfx::VideoDecoderInit)) + get_video_decoder_headers_size(clip);
}

auto write_video_decoder_init(std::uint8_t* destination, const video_clip& clip, const fs::readable_file& data) -> bool
{
    std::uint8_t* headers = destination + sizeof(bgfx::VideoDecoderInit);
    const std::uint32_t header_bytes = get_video_decoder_headers_size(clip);
    if(has_video_parameter_sets(clip.codec))
    {
        std::memcpy(headers, clip.parameter_sets.data(), header_bytes);
    }
    else if(!data.read(clip.access_units.front().offset, headers, header_bytes))
    {
        return false;
    }
    const bgfx::VideoDecoderInit init{
        .magic = k_video_decoder_init_magic,
        .codec = to_bgfx_video_codec(clip.codec),
        .parameterSets = headers,
        .parameterSetsSize = header_bytes,
        .cachedAuBytes = get_video_queue_bytes(clip),
        .flags = BGFX_VIDEO_DECODER_INIT_NONE,
    };
    std::memcpy(destination, &init, sizeof(init));
    return true;
}

auto get_video_decoder_frame_size(const video_clip& clip, const video_batch& batch) -> std::uint32_t
{
    return k_video_units_offset + (batch.end - batch.first) * std::uint32_t(sizeof(bgfx::VideoDecoderAu)) +
           get_video_batch_bytes(clip, batch);
}

auto write_video_decoder_frame(std::uint8_t* destination,
                               const video_clip& clip,
                               const fs::readable_file& data,
                               const video_batch& batch,
                               std::int64_t presentation_us,
                               std::uint8_t flags) -> bool
{
    std::uint8_t* units = destination + k_video_units_offset;
    std::uint8_t* bytes = units + (batch.end - batch.first) * sizeof(bgfx::VideoDecoderAu);
    for(std::uint32_t index = batch.first; index < batch.end; ++index)
    {
        const video_access_unit& unit = clip.access_units[index];
        const bgfx::VideoDecoderAu entry{.size = unit.size, .ptsUs = unit.pts_us};
        std::memcpy(units + (index - batch.first) * sizeof(entry), &entry, sizeof(entry));
    }
    const bool is_read =
        batch.empty() || data.read(clip.access_units[batch.first].offset, bytes, get_video_batch_bytes(clip, batch));
    const bool has_units = !batch.empty() && is_read;
    const bgfx::VideoDecoderFrame frame{
        .magic = k_video_decoder_frame_magic,
        .bitstream = has_units ? bytes : nullptr,
        .aus = has_units ? reinterpret_cast<const bgfx::VideoDecoderAu*>(units) : nullptr,
        .numAus = has_units ? batch.end - batch.first : 0,
        .presentationTimeUs = presentation_us,
        .flags = flags,
    };
    std::memcpy(destination, &frame, sizeof(frame));
    return is_read;
}

} // namespace unravel
