#include "mp4_reader.h"
#include "stream_headers.h"

#include <hpp/optional.hpp>

#include <l-smash/lsmash.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace unravel
{
namespace importer
{
namespace
{

constexpr auto make_fourcc(const char (&name)[5]) -> std::uint32_t
{
    return (std::uint32_t(std::uint8_t(name[0])) << 24) | (std::uint32_t(std::uint8_t(name[1])) << 16) |
           (std::uint32_t(std::uint8_t(name[2])) << 8) | std::uint32_t(std::uint8_t(name[3]));
}

/// The fields of a box before its payload: its size and its type.
constexpr std::size_t BOX_HEADER_SIZE = 8;
/// How much l-smash reads from the file at a time.
constexpr std::uint64_t LSMASH_READ_SIZE = 4 * 1024 * 1024;
constexpr std::uint8_t H264_NAL_SPS = 7;
constexpr std::uint8_t H264_NAL_PPS = 8;
constexpr std::uint8_t H265_NAL_VPS = 32;
constexpr std::uint8_t H265_NAL_SPS = 33;
constexpr std::uint8_t H265_NAL_PPS = 34;

/// Big-endian reads within one span of bytes. A read past the end yields zeros and marks the reader failed.
class byte_reader
{
public:
    byte_reader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size)
    {
    }

    explicit byte_reader(const std::vector<std::uint8_t>& bytes) : byte_reader(bytes.data(), bytes.size())
    {
    }

    auto is_ok() const -> bool
    {
        return ok_;
    }

    auto get_remaining() const -> std::size_t
    {
        return size_ - pos_;
    }

    auto get_position() const -> const std::uint8_t*
    {
        return data_ + pos_;
    }

    auto read_bytes(std::size_t count) -> const std::uint8_t*
    {
        if(!ok_ || count > get_remaining())
        {
            ok_ = false;
            return nullptr;
        }
        const auto* result = data_ + pos_;
        pos_ += count;
        return result;
    }

    void skip(std::size_t count)
    {
        read_bytes(count);
    }

    auto read_uint(std::size_t bytes) -> std::uint64_t
    {
        const auto* field = read_bytes(bytes);
        std::uint64_t value = 0;
        for(std::size_t i = 0; field && i < bytes; ++i)
        {
            value = (value << 8) | field[i];
        }
        return value;
    }

    auto read_u8() -> std::uint8_t
    {
        return std::uint8_t(read_uint(1));
    }

    auto read_u16() -> std::uint16_t
    {
        return std::uint16_t(read_uint(2));
    }

private:
    const std::uint8_t* data_{};
    std::size_t size_{};
    std::size_t pos_{};
    bool ok_{true};
};

/// The source file as l-smash reads it: its bytes in memory and a read position, which may pass the end as a file's
/// can.
struct memory_stream
{
    const std::uint8_t* data{};
    std::uint64_t size{};
    std::uint64_t position{};
};

auto read_memory_stream(void* opaque, std::uint8_t* buffer, int size) -> int
{
    auto& stream = *static_cast<memory_stream*>(opaque);
    const auto remaining = stream.position < stream.size ? stream.size - stream.position : 0;
    const auto count = std::min(std::uint64_t(std::max(size, 0)), remaining);
    if(count > 0)
    {
        std::memcpy(buffer, stream.data + stream.position, std::size_t(count));
    }
    stream.position += count;
    return int(count);
}

/// Moves the read position as a file's seek does: l-smash skips a box by seeking past it, and a box that claims more
/// bytes than the file holds must leave the position at the end, where reads find nothing, not where it was.
auto seek_memory_stream(void* opaque, std::int64_t offset, int whence) -> std::int64_t
{
    auto& stream = *static_cast<memory_stream*>(opaque);
    const auto origin = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? std::int64_t(stream.position) : std::int64_t(stream.size);
    const auto position = origin + offset;
    if(position < 0)
    {
        return -1;
    }
    stream.position = std::uint64_t(position);
    return position;
}

struct root_deleter
{
    void operator()(lsmash_root_t* root) const
    {
        lsmash_destroy_root(root);
    }
};
using root_ptr = std::unique_ptr<lsmash_root_t, root_deleter>;

struct summary_deleter
{
    void operator()(lsmash_summary_t* summary) const
    {
        lsmash_cleanup_summary(summary);
    }
};
using summary_ptr = std::unique_ptr<lsmash_summary_t, summary_deleter>;

/// Whether @p c may stand in a box type: a printable character.
auto is_box_type_char(std::uint8_t c) -> bool
{
    return c >= 0x20 && c < 0x7f;
}

/**
 * @brief Whether the file @p stream holds starts with a box header that fits in it, as every ISO base media file does:
 * a size of 0 (to the end), or of a header and over (a longer header when 1 says a 64-bit size follows) and no larger
 * than the file, and a type of four printable characters. l-smash prints an error to the console for a file it
 * cannot read, so a file that does not start like one never reaches it; a damaged one that does still prints it.
 */
auto starts_with_iso_box(const memory_stream& stream) -> bool
{
    constexpr std::size_t large_header_size = BOX_HEADER_SIZE + 8;
    byte_reader reader(stream.data, std::size_t(std::min<std::uint64_t>(stream.size, large_header_size)));
    const std::uint64_t size_field = reader.read_uint(4);
    const std::uint8_t* type = reader.read_bytes(4);
    const bool has_large_size = size_field == 1;
    const std::uint64_t box_size = has_large_size ? reader.read_uint(8) : size_field;
    if(!reader.is_ok() || !std::all_of(type, type + 4, is_box_type_char))
    {
        return false;
    }
    const std::size_t header_size = has_large_size ? large_header_size : BOX_HEADER_SIZE;
    return box_size == 0 || (box_size >= header_size && box_size <= stream.size);
}

/// The box structure of the file @p stream holds, read into a new root; null when it is not an ISO base media file.
/// @p stream must outlive the root.
auto read_movie(memory_stream& stream) -> root_ptr
{
    if(!starts_with_iso_box(stream))
    {
        return nullptr;
    }
    root_ptr root(lsmash_create_root());
    if(!root)
    {
        return nullptr;
    }
    lsmash_file_parameters_t parameters{};
    parameters.mode = LSMASH_FILE_MODE_READ;
    parameters.opaque = &stream;
    parameters.read = read_memory_stream;
    parameters.seek = seek_memory_stream;
    parameters.max_read_size = LSMASH_READ_SIZE;
    auto* file = lsmash_set_file(root.get(), &parameters);
    if(!file || lsmash_read_file(file, &parameters) < 0)
    {
        return nullptr;
    }
    return root;
}

/// A track of the movie: its ID, 0 for none, its time units per second, and the movie's, which edit lists count in.
struct mp4_track
{
    std::uint32_t id{};
    std::uint32_t timescale{};
    std::uint32_t movie_timescale{};
};

auto find_video_track(lsmash_root_t* root) -> mp4_track
{
    lsmash_movie_parameters_t movie;
    lsmash_initialize_movie_parameters(&movie);
    if(lsmash_get_movie_parameters(root, &movie) < 0)
    {
        return {};
    }
    for(std::uint32_t number = 1; number <= movie.number_of_tracks; ++number)
    {
        const auto id = lsmash_get_track_ID(root, number);
        lsmash_media_parameters_t media;
        lsmash_initialize_media_parameters(&media);
        const bool is_video = id != 0 && lsmash_get_media_parameters(root, id, &media) == 0 &&
                              media.handler_type == ISOM_MEDIA_HANDLER_TYPE_VIDEO_TRACK;
        if(is_video)
        {
            return {id, media.timescale, movie.timescale};
        }
    }
    return {};
}

/// The codec of a sample entry's type; false for one the decoder does not take.
auto get_codec(std::uint32_t entry_type, video_codec& codec) -> bool
{
    switch(entry_type)
    {
        case make_fourcc("avc1"):
        case make_fourcc("avc2"):
        case make_fourcc("avc3"):
        case make_fourcc("avc4"):
            codec = video_codec::h264;
            return true;
        case make_fourcc("hvc1"):
        case make_fourcc("hev1"):
            codec = video_codec::h265;
            return true;
        case make_fourcc("av01"):
            codec = video_codec::av1;
            return true;
        case make_fourcc("vp09"):
            codec = video_codec::vp9;
            return true;
        default:
            return false;
    }
}

auto get_fourcc_name(std::uint32_t fourcc) -> std::string
{
    std::string name;
    for(int shift = 24; shift >= 0; shift -= 8)
    {
        const auto c = std::uint8_t((fourcc >> shift) & 0xff);
        name += is_box_type_char(c) ? char(c) : '?';
    }
    return name;
}

/// The payload of the sample entry's child box of @p box_type, as l-smash keeps the entry's codec configurations.
auto find_codec_config(lsmash_summary_t* summary, std::uint32_t box_type) -> hpp::optional<std::vector<std::uint8_t>>
{
    for(std::uint32_t number = 1;; ++number)
    {
        auto* specific = lsmash_get_codec_specific_data(summary, number);
        if(!specific)
        {
            return hpp::nullopt;
        }
        auto* box = specific->format == LSMASH_CODEC_SPECIFIC_FORMAT_UNSTRUCTURED
                        ? specific
                        : lsmash_convert_codec_specific_format(specific, LSMASH_CODEC_SPECIFIC_FORMAT_UNSTRUCTURED);
        hpp::optional<std::vector<std::uint8_t>> payload;
        if(box && box->size >= BOX_HEADER_SIZE)
        {
            const auto* bytes = box->data.unstructured;
            if(byte_reader(bytes + 4, 4).read_uint(4) == box_type)
            {
                payload.emplace(bytes + BOX_HEADER_SIZE, bytes + box->size);
            }
        }
        if(box && box != specific)
        {
            lsmash_destroy_codec_specific_data(box);
        }
        if(payload)
        {
            return payload;
        }
    }
}

void append_annex_b_nal(std::vector<std::uint8_t>& out, const std::uint8_t* nal, std::size_t size)
{
    static constexpr std::uint8_t START_CODE[] = {0, 0, 1};
    out.insert(out.end(), std::begin(START_CODE), std::end(START_CODE));
    out.insert(out.end(), nal, nal + size);
}

/// Appends @p count NAL units, each after a 16-bit length, as Annex B; false when one runs past the end.
auto append_length16_nals(byte_reader& reader, std::uint32_t count, std::vector<std::uint8_t>& out) -> bool
{
    for(std::uint32_t i = 0; i < count; ++i)
    {
        const auto size = reader.read_u16();
        const auto* nal = reader.read_bytes(size);
        if(!nal)
        {
            return false;
        }
        append_annex_b_nal(out, nal, size);
    }
    return true;
}

auto read_avcc(const std::vector<std::uint8_t>& avcc, video_clip& clip, std::uint32_t& nal_length_size) -> bool
{
    byte_reader reader(avcc);
    // The version, profile and level. The format fields some profiles add after the parameter sets are not read: the
    // sequence parameter set gives them (read_video_stream_format).
    reader.skip(4);
    nal_length_size = std::uint32_t(reader.read_u8() & 0x03) + 1;
    const auto sps_count = std::uint32_t(reader.read_u8() & 0x1f);
    if(!append_length16_nals(reader, sps_count, clip.parameter_sets))
    {
        return false;
    }
    const auto pps_count = std::uint32_t(reader.read_u8());
    if(!append_length16_nals(reader, pps_count, clip.parameter_sets))
    {
        return false;
    }
    return reader.is_ok();
}

/// Where an H.265 parameter set goes among the video, sequence and picture parameter sets, the order the decoder takes
/// them in; 3 for a NAL unit the decoder is not created with.
auto get_h265_parameter_set_slot(std::uint8_t nal_type) -> std::size_t
{
    switch(nal_type)
    {
        case H265_NAL_VPS:
            return 0;
        case H265_NAL_SPS:
            return 1;
        case H265_NAL_PPS:
            return 2;
        default:
            return 3;
    }
}

auto read_hvcc(const std::vector<std::uint8_t>& hvcc, video_clip& clip, std::uint32_t& nal_length_size) -> bool
{
    byte_reader reader(hvcc);
    // The profile, level, format and frame rate, which the sequence parameter set gives too.
    reader.skip(21);
    nal_length_size = std::uint32_t(reader.read_u8() & 0x03) + 1;
    const auto array_count = reader.read_u8();
    std::vector<std::uint8_t> slots[4];
    for(std::uint32_t i = 0; i < array_count && reader.is_ok(); ++i)
    {
        const auto nal_type = std::uint8_t(reader.read_u8() & 0x3f);
        const auto count = reader.read_u16();
        if(!append_length16_nals(reader, count, slots[get_h265_parameter_set_slot(nal_type)]))
        {
            return false;
        }
    }
    for(std::size_t slot = 0; slot < 3; ++slot)
    {
        clip.parameter_sets.insert(clip.parameter_sets.end(), slots[slot].begin(), slots[slot].end());
    }
    return reader.is_ok();
}

auto read_av1c(const std::vector<std::uint8_t>& av1c, video_clip& clip) -> bool
{
    byte_reader reader(av1c);
    // The profile, level and format, which the sequence header gives too, before the configuration OBUs.
    reader.skip(4);
    if(!reader.is_ok())
    {
        return false;
    }
    find_av1_sequence_header(reader.get_position(), reader.get_remaining(), clip.parameter_sets);
    return true;
}

/// Reads the codec configuration box of the sample entry @p summary for a codec with parameter sets
/// (has_video_parameter_sets): the parameter sets it holds and, for H.264 and H.265, the size of NAL unit lengths.
auto read_codec_config(lsmash_summary_t* summary, video_clip& clip, std::uint32_t& nal_length_size) -> bool
{
    switch(clip.codec)
    {
        case video_codec::h264:
            if(const auto avcc = find_codec_config(summary, make_fourcc("avcC")))
            {
                return read_avcc(*avcc, clip, nal_length_size);
            }
            break;
        case video_codec::h265:
            if(const auto hvcc = find_codec_config(summary, make_fourcc("hvcC")))
            {
                return read_hvcc(*hvcc, clip, nal_length_size);
            }
            break;
        case video_codec::av1:
            if(const auto av1c = find_codec_config(summary, make_fourcc("av1C")))
            {
                return read_av1c(*av1c, clip);
            }
            break;
        case video_codec::vp9:
            break;
    }
    return false;
}

/// Whether the pictures of sample entries that use data reference @p index lie in this file, not in one it points to.
auto is_self_contained(lsmash_root_t* root, std::uint32_t track, std::uint32_t index) -> bool
{
    lsmash_data_reference_t reference{};
    reference.index = index;
    if(lsmash_get_data_reference(root, track, &reference) < 0)
    {
        return false;
    }
    const bool is_in_file = reference.location == nullptr;
    lsmash_cleanup_data_reference(&reference);
    return is_in_file;
}

/// The codec, picture size and codec configuration of the track's first sample description.
auto read_sample_description(lsmash_root_t* root,
                             std::uint32_t track,
                             video_clip& clip,
                             std::uint32_t& nal_length_size,
                             std::string& error) -> bool
{
    const summary_ptr summary(lsmash_get_summary(root, track, 1));
    if(!summary || summary->summary_type != LSMASH_SUMMARY_TYPE_VIDEO)
    {
        error = "the video track's sample description is damaged";
        return false;
    }
    const auto entry_type = summary->sample_type.fourcc;
    if(!get_codec(entry_type, clip.codec))
    {
        error = "the video track's codec (" + get_fourcc_name(entry_type) + ") is not H.264, H.265, AV1 or VP9";
        return false;
    }
    if(!is_self_contained(root, track, summary->data_ref_index))
    {
        error = "the video track's pictures are in another file, which is not supported: save the video as one file";
        return false;
    }
    const auto* video = reinterpret_cast<const lsmash_video_summary_t*>(summary.get());
    clip.width = std::uint16_t(std::min<std::uint32_t>(video->width, std::numeric_limits<std::uint16_t>::max()));
    clip.height = std::uint16_t(std::min<std::uint32_t>(video->height, std::numeric_limits<std::uint16_t>::max()));
    // VP9's decoder and format come from its first key frame: its vpcC box is not read.
    if(has_video_parameter_sets(clip.codec) &&
       !read_codec_config(summary.get(), clip, nal_length_size))
    {
        error = std::string("the video track's ") + get_video_codec_name(clip.codec) + " configuration is missing or damaged";
        return false;
    }
    if(clip.width == 0 || clip.height == 0)
    {
        error = "the video track has no picture size";
        return false;
    }
    return true;
}

/// One picture of the track, in decode order.
struct mp4_sample
{
    /// Where its bytes start in the file.
    std::uint64_t offset{};
    std::uint32_t size{};
    /// Its presentation start and end in the track's time units.
    std::int64_t pts{};
    std::int64_t end{};
    /// The sample description it is coded with, from 1.
    std::uint32_t description{};
    bool is_key{};
    /// Whether the clip shows it, rather than only decoding it for the pictures that refer to it.
    bool is_shown{};
};

/// Whether the decoder can start from the picture. l-smash marks a picture a fragment random access index lists as a
/// sync sample even when its own flags say it depends on other pictures, as some writers list each fragment's first
/// picture: those flags win.
auto is_key_sample(const lsmash_sample_property_t& property) -> bool
{
    return (property.ra_flags & ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC) != 0 &&
           property.independent != ISOM_SAMPLE_IS_NOT_INDEPENDENT;
}

/// The track's pictures in decode order, from its timeline (sample tables, or movie fragments); false when the
/// timeline does not build.
auto read_samples(lsmash_root_t* root, std::uint32_t track, std::vector<mp4_sample>& samples) -> bool
{
    if(lsmash_construct_timeline(root, track) < 0)
    {
        return false;
    }
    samples.resize(lsmash_get_sample_count_in_media_timeline(root, track));
    for(std::uint32_t number = 1; number <= samples.size(); ++number)
    {
        lsmash_sample_t info{};
        std::uint32_t duration = 0;
        if(lsmash_get_sample_info_from_media_timeline(root, track, number, &info) < 0 ||
           lsmash_get_sample_delta_from_media_timeline(root, track, number, &duration) < 0)
        {
            return false;
        }
        auto& sample = samples[number - 1];
        sample.offset = info.pos;
        sample.size = info.length;
        sample.pts = std::int64_t(info.cts);
        sample.end = sample.pts + duration;
        sample.description = info.index;
        sample.is_key = is_key_sample(info.prop);
    }
    return true;
}

/// Why the pictures a clip keeps cannot make it, empty when they can: each lies in the file, all use the first sample
/// description, and the first is a key picture.
auto get_samples_problem(const std::vector<mp4_sample>& samples, std::uint64_t file_size) -> std::string
{
    for(const auto& sample : samples)
    {
        if(sample.size == 0)
        {
            return "a picture of the video track is empty";
        }
        if(sample.offset > file_size || sample.size > file_size - sample.offset)
        {
            return "a picture of the video track lies outside the file";
        }
        if(sample.description != 1)
        {
            return "the video track changes its sample description midway, which is not supported";
        }
    }
    if(!samples.front().is_key)
    {
        return "the video track does not start with a key picture";
    }
    return {};
}

/// @p time counted @p from units per second, in @p to units per second, without overflowing on long times.
auto rescale(std::int64_t time, std::uint32_t from, std::uint32_t to) -> std::int64_t
{
    const auto from_scale = std::int64_t(from);
    return (time / from_scale) * to + (time % from_scale) * to / from_scale;
}

auto is_edit_to_the_end(const lsmash_edit_t& edit) -> bool
{
    return edit.duration == ISOM_EDIT_DURATION_IMPLICIT || edit.duration == ISOM_EDIT_DURATION_UNKNOWN32 ||
           edit.duration == ISOM_EDIT_DURATION_UNKNOWN64;
}

/// The part of a track's media a clip shows, [start, end) in the track's time units.
struct mp4_presentation
{
    std::int64_t start{std::numeric_limits<std::int64_t>::min()};
    std::int64_t end{std::numeric_limits<std::int64_t>::max()};
};

/**
 * @brief Reads the part of the media the track's edit list shows: the one edit that selects media, or all of it
 * without one. Empty edits, which delay the start, are left out: a clip starts with its first picture.
 * @return False, with the reason, for an edit list that selects media more than once or changes its speed.
 */
auto read_presentation(lsmash_root_t* root, const mp4_track& track, mp4_presentation& presentation, std::string& error)
    -> bool
{
    hpp::optional<lsmash_edit_t> media_edit;
    const auto count = lsmash_count_explicit_timeline_map(root, track.id);
    for(std::uint32_t number = 1; number <= count; ++number)
    {
        lsmash_edit_t edit{};
        if(lsmash_get_explicit_timeline_map(root, track.id, number, &edit) < 0)
        {
            error = "the video track's edit list is damaged";
            return false;
        }
        if(edit.start_time == ISOM_EDIT_MODE_EMPTY)
        {
            continue;
        }
        if(media_edit || edit.rate != ISOM_EDIT_MODE_NORMAL)
        {
            error = "the video track's edit list repeats or retimes its pictures, which is not supported: export the "
                    "video again";
            return false;
        }
        media_edit = edit;
    }
    if(media_edit)
    {
        presentation.start = media_edit->start_time;
        if(!is_edit_to_the_end(*media_edit) && track.movie_timescale != 0)
        {
            presentation.end = presentation.start + rescale(std::int64_t(media_edit->duration),
                                                            track.movie_timescale,
                                                            track.timescale);
        }
    }
    return true;
}

/// Whether @p sample shows in @p presentation: it starts within it, or it shows when it starts.
auto is_shown_in(const mp4_sample& sample, const mp4_presentation& presentation) -> bool
{
    const bool starts_within = sample.pts >= presentation.start && sample.pts < presentation.end;
    const bool spans_start = sample.pts < presentation.start && sample.end > presentation.start;
    return starts_within || spans_start;
}

/// Where the pictures a presentation shows lie: in decode order, and in the track's time units.
struct mp4_shown_span
{
    /// The first and the last one shown in decode order; first is the picture count when none shows.
    std::size_t first{};
    std::size_t last{};
    /// From the first one's start to the last one's end.
    std::int64_t start{std::numeric_limits<std::int64_t>::max()};
    std::int64_t end{std::numeric_limits<std::int64_t>::min()};
};

/// Marks the pictures @p presentation shows and finds where they lie.
auto mark_shown_samples(std::vector<mp4_sample>& samples, const mp4_presentation& presentation) -> mp4_shown_span
{
    mp4_shown_span span{.first = samples.size()};
    for(std::size_t index = 0; index < samples.size(); ++index)
    {
        mp4_sample& sample = samples[index];
        sample.is_shown = is_shown_in(sample, presentation);
        if(!sample.is_shown)
        {
            continue;
        }
        if(span.first == samples.size())
        {
            span.first = index;
        }
        span.last = index;
        span.start = std::min(span.start, sample.pts);
        span.end = std::max(span.end, sample.end);
    }
    return span;
}

/**
 * @brief The key picture a cut starts decoding at: the last one at or before the first shown picture in decode order
 * that shows no later than every shown picture. A key picture shown after one that follows it in decode order (a
 * leading picture of an open group of pictures, which refers to the group before) cannot start the cut: a decoder
 * starting there drops that picture. The first picture when there is none.
 */
auto find_cut_key_sample(const std::vector<mp4_sample>& samples, const mp4_shown_span& shown) -> std::size_t
{
    std::size_t index = shown.first;
    while(index > 0 && !(samples[index].is_key && samples[index].pts <= shown.start))
    {
        --index;
    }
    return index;
}

/**
 * @brief Cuts @p samples, in decode order, to the pictures @p presentation shows and those the decoder needs for
 * them: from the key picture the cut starts at (find_cut_key_sample) to the last one shown. The others between stay
 * to be decoded, not shown. Narrows the presentation to the pictures shown: from the first one's start to the last
 * one's end, within the edit.
 * @return False, with the reason, when it shows no picture.
 */
auto cut_to_presentation(std::vector<mp4_sample>& samples, mp4_presentation& presentation, std::string& error) -> bool
{
    const mp4_shown_span shown = mark_shown_samples(samples, presentation);
    if(shown.first == samples.size())
    {
        error = samples.empty() ? "the video track holds no pictures"
                                : "the video track's edit list shows none of its pictures";
        return false;
    }
    const std::size_t key = find_cut_key_sample(samples, shown);
    samples.erase(samples.begin() + std::ptrdiff_t(shown.last) + 1, samples.end());
    samples.erase(samples.begin(), samples.begin() + std::ptrdiff_t(key));
    presentation.start = std::max(presentation.start, shown.start);
    presentation.end = std::min(presentation.end, shown.end);
    return true;
}

/// Calls @p visit with each NAL unit of an H.264 or H.265 picture stored with length prefixes; false when one runs past
/// the picture.
template<typename Visit>
auto for_each_nal(const std::uint8_t* data, std::size_t size, std::uint32_t length_size, Visit&& visit) -> bool
{
    byte_reader reader(data, size);
    while(reader.get_remaining() > 0)
    {
        const auto nal_size = reader.read_uint(length_size);
        const auto* nal = reader.read_bytes(std::size_t(nal_size));
        if(!nal)
        {
            return false;
        }
        if(nal_size > 0)
        {
            visit(nal, std::size_t(nal_size));
        }
    }
    return true;
}

auto is_parameter_set_nal(video_codec codec, const std::uint8_t* nal) -> bool
{
    if(codec == video_codec::h264)
    {
        const auto type = std::uint8_t(nal[0] & 0x1f);
        return type == H264_NAL_SPS || type == H264_NAL_PPS;
    }
    const auto type = std::uint8_t((nal[0] >> 1) & 0x3f);
    return type == H265_NAL_VPS || type == H265_NAL_SPS || type == H265_NAL_PPS;
}

/// The parameter sets a track that carries them in its pictures (avc3, hev1, an AV1 track) gives in its first picture.
void take_in_band_parameter_sets(const std::uint8_t* file, const mp4_sample& first, std::uint32_t nal_length_size, video_clip& clip)
{
    const auto* picture = file + first.offset;
    if(clip.codec == video_codec::av1)
    {
        find_av1_sequence_header(picture, first.size, clip.parameter_sets);
        return;
    }
    for_each_nal(picture,
                 first.size,
                 nal_length_size,
                 [&](const std::uint8_t* nal, std::size_t size)
                 {
                     if(is_parameter_set_nal(clip.codec, nal))
                     {
                         append_annex_b_nal(clip.parameter_sets, nal, size);
                     }
                 });
}

/// Reads @p clip's bit depth, chroma and coded size from its stream's own headers: its parameter sets, or a VP9
/// track's first picture, @p first of @p file.
auto read_stream_format(const std::uint8_t* file, const mp4_sample& first, video_clip& clip, std::string& error) -> bool
{
    if(has_video_parameter_sets(clip.codec))
    {
        return read_video_stream_format(clip.parameter_sets.data(), clip.parameter_sets.size(), clip, error);
    }
    return read_video_stream_format(file + first.offset, first.size, clip, error);
}

auto to_microseconds(std::int64_t time, std::uint32_t timescale) -> std::int64_t
{
    constexpr std::uint32_t MICROSECONDS_PER_SECOND = 1000000;
    return rescale(time, timescale, MICROSECONDS_PER_SECOND);
}

/// The pictures' bytes together: the bitstream's size, give or take the start codes that replace NAL unit lengths.
auto get_stored_size(const std::vector<mp4_sample>& samples) -> std::uint64_t
{
    std::uint64_t total = 0;
    for(const auto& sample : samples)
    {
        total += sample.size;
    }
    return total;
}

/**
 * @brief The time @p sample shows at in microseconds from the start of @p presentation: a picture shown from before
 * the start shows from 0. The clock runs from 0 to the clip's end and stops there, both included, so a picture the
 * decoder only needs is timed a microsecond outside them, before 0 or past the end, which the clock never reaches.
 */
auto get_presentation_time_us(const mp4_sample& sample, const mp4_presentation& presentation, std::uint32_t timescale)
    -> std::int64_t
{
    const std::int64_t time_us = to_microseconds(sample.pts - presentation.start, timescale);
    if(sample.is_shown)
    {
        return std::max<std::int64_t>(time_us, 0);
    }
    return sample.pts < presentation.start ? time_us - 1 : time_us + 1;
}

/// Where the video track's pictures lie in the file and how to read them.
struct mp4_video_layout
{
    std::uint32_t timescale{};
    /// Bytes of the length before each NAL unit of an H.264 or H.265 picture.
    std::uint32_t nal_length_size{4};
    /// The pictures the clip keeps, in decode order: those shown, and those the decoder needs for them.
    std::vector<mp4_sample> samples;
    /// The part of the media the clip shows.
    mp4_presentation presentation;
};

/// Copies the pictures back to back into @p pictures, H.264 and H.265 ones as Annex B, and lists them in the clip with
/// times from the start of what it shows.
auto copy_samples(const std::uint8_t* file,
                  const mp4_video_layout& layout,
                  video_clip& clip,
                  std::vector<std::uint8_t>& pictures,
                  std::string& error) -> bool
{
    const bool is_nal_stream = clip.codec == video_codec::h264 || clip.codec == video_codec::h265;
    const auto& samples = layout.samples;
    clip.access_units.reserve(samples.size());
    pictures.reserve(std::size_t(get_stored_size(samples)));
    for(const auto& sample : samples)
    {
        video_access_unit unit;
        unit.offset = pictures.size();
        unit.pts_us = get_presentation_time_us(sample, layout.presentation, layout.timescale);
        unit.is_key = sample.is_key;
        const auto* picture = file + sample.offset;
        if(is_nal_stream)
        {
            const bool is_whole = for_each_nal(picture,
                                               sample.size,
                                               layout.nal_length_size,
                                               [&](const std::uint8_t* nal, std::size_t size)
                                               {
                                                   append_annex_b_nal(pictures, nal, size);
                                               });
            if(!is_whole)
            {
                error = "a picture of the video track holds a damaged NAL unit";
                return false;
            }
        }
        else
        {
            pictures.insert(pictures.end(), picture, picture + sample.size);
        }
        const auto size = pictures.size() - unit.offset;
        if(size == 0 || size > std::numeric_limits<std::uint32_t>::max())
        {
            error = "a picture of the video track is empty or larger than 4 GB";
            return false;
        }
        unit.size = std::uint32_t(size);
        clip.access_units.push_back(unit);
    }
    return true;
}

/// Reads the file's structure through l-smash: the clip's codec, size and configuration, and where its pictures are.
auto read_video_layout(const std::uint8_t* data, std::size_t size, video_clip& clip, mp4_video_layout& layout, std::string& error)
    -> bool
{
    // Compiles of different files run at once, each through a root of its own: l-smash fills its lookup tables once,
    // under a lock of its own (deps/3rdparty/bgfx/patches).
    memory_stream stream{data, size};
    const auto root = read_movie(stream);
    if(!root)
    {
        error = "the file is not an ISO base media file (MP4 or MOV), or it is damaged";
        return false;
    }
    const auto track = find_video_track(root.get());
    if(track.id == 0)
    {
        error = "the file holds no video track";
        return false;
    }
    if(track.timescale == 0)
    {
        error = "the video track has no time scale";
        return false;
    }
    layout.timescale = track.timescale;
    if(!read_sample_description(root.get(), track.id, clip, layout.nal_length_size, error))
    {
        return false;
    }
    if(!read_samples(root.get(), track.id, layout.samples))
    {
        error = "the video track's sample tables are damaged";
        return false;
    }
    if(!read_presentation(root.get(), track, layout.presentation, error) ||
       !cut_to_presentation(layout.samples, layout.presentation, error))
    {
        return false;
    }
    error = get_samples_problem(layout.samples, size);
    return error.empty();
}

/// Reads the clip's description - codec, size, configuration and duration - and where its pictures are.
auto read_video_description(const std::uint8_t* data,
                            std::size_t size,
                            video_clip& clip,
                            mp4_video_layout& layout,
                            std::string& error) -> bool
{
    clip = {};
    if(!read_video_layout(data, size, clip, layout, error))
    {
        return false;
    }
    const mp4_sample& first = layout.samples.front();
    if(has_video_parameter_sets(clip.codec) && clip.parameter_sets.empty())
    {
        take_in_band_parameter_sets(data, first, layout.nal_length_size, clip);
    }
    if(!read_stream_format(data, first, clip, error))
    {
        return false;
    }
    clip.duration_us = to_microseconds(layout.presentation.end - layout.presentation.start, layout.timescale);
    return true;
}

} // namespace

auto read_mp4_video(const std::uint8_t* data,
                    std::size_t size,
                    video_clip& clip,
                    std::vector<std::uint8_t>& pictures,
                    std::string& error) -> bool
{
    mp4_video_layout layout;
    pictures.clear();
    return read_video_description(data, size, clip, layout, error) &&
           copy_samples(data, layout, clip, pictures, error);
}

auto read_mp4_video_description(const std::uint8_t* data, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    mp4_video_layout layout;
    return read_video_description(data, size, clip, layout, error);
}

} // namespace importer
} // namespace unravel
