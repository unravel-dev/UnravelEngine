#include "mp4_reader.h"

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
/// The H.264 profiles (Baseline, Main, Extended) whose avcC ends after its picture parameter sets; every other profile's
/// avcC goes on with the chroma format and bit depth.
constexpr std::uint8_t H264_PROFILES_WITHOUT_FORMAT[] = {66, 77, 88};

constexpr std::uint8_t H264_NAL_SPS = 7;
constexpr std::uint8_t H264_NAL_PPS = 8;
constexpr std::uint8_t H265_NAL_VPS = 32;
constexpr std::uint8_t H265_NAL_SPS = 33;
constexpr std::uint8_t H265_NAL_PPS = 34;
constexpr std::uint8_t AV1_OBU_SEQUENCE_HEADER = 1;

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

/// The box structure of the file @p stream holds, read into a new root; null when it is not an ISO base media file.
/// @p stream must outlive the root.
auto read_movie(memory_stream& stream) -> root_ptr
{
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

/// The box of a sample entry that holds its codec's configuration.
auto get_config_box_type(video_codec codec) -> std::uint32_t
{
    switch(codec)
    {
        case video_codec::h264:
            return make_fourcc("avcC");
        case video_codec::h265:
            return make_fourcc("hvcC");
        case video_codec::av1:
            return make_fourcc("av1C");
        case video_codec::vp9:
            return make_fourcc("vpcC");
    }
    return 0;
}

auto get_fourcc_name(std::uint32_t fourcc) -> std::string
{
    std::string name;
    for(int shift = 24; shift >= 0; shift -= 8)
    {
        const auto c = char((fourcc >> shift) & 0xff);
        name += (c >= 32 && c < 127) ? c : '?';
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

/// The chroma sampling of an H.264 or H.265 chroma format, or of a vpcC box's subsampling field, whose values 0 and 1
/// both mean 4:2:0.
auto get_chroma_from_format_idc(std::uint32_t chroma_format_idc) -> video_chroma
{
    return chroma_format_idc == 3 ? video_chroma::yuv444 : chroma_format_idc == 2 ? video_chroma::yuv422 : video_chroma::yuv420;
}

auto get_chroma_from_subsampling(bool subsampling_x, bool subsampling_y) -> video_chroma
{
    return subsampling_x && subsampling_y ? video_chroma::yuv420 : subsampling_x ? video_chroma::yuv422 : video_chroma::yuv444;
}

/// Reads the chroma format and luma bit depth an avcC or hvcC box stores in two bytes, each in its low bits.
void read_chroma_and_bit_depth(byte_reader& reader, video_clip& clip)
{
    clip.chroma = get_chroma_from_format_idc(reader.read_u8() & 0x03);
    clip.bit_depth = std::uint8_t((reader.read_u8() & 0x07) + 8);
}

auto has_h264_format_fields(std::uint8_t profile) -> bool
{
    return std::find(std::begin(H264_PROFILES_WITHOUT_FORMAT), std::end(H264_PROFILES_WITHOUT_FORMAT), profile) ==
           std::end(H264_PROFILES_WITHOUT_FORMAT);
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
    reader.skip(1);
    const auto profile = reader.read_u8();
    reader.skip(2);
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
    if(has_h264_format_fields(profile) && reader.get_remaining() >= 3)
    {
        read_chroma_and_bit_depth(reader, clip);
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
    reader.skip(16);
    read_chroma_and_bit_depth(reader, clip);
    reader.skip(3);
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

/// A little-endian base 128 number as AV1 stores sizes.
auto read_leb128(byte_reader& reader) -> std::uint64_t
{
    std::uint64_t value = 0;
    for(int i = 0; i < 8; ++i)
    {
        const auto byte = reader.read_u8();
        value |= std::uint64_t(byte & 0x7f) << (i * 7);
        if((byte & 0x80) == 0)
        {
            break;
        }
    }
    return value;
}

/// The first sequence header OBU in @p size bytes of OBUs, header and size included.
auto find_av1_sequence_header(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out) -> bool
{
    byte_reader reader(data, size);
    while(reader.get_remaining() > 0 && reader.is_ok())
    {
        const auto* obu = reader.get_position();
        const auto header = reader.read_u8();
        const auto type = std::uint8_t((header >> 3) & 0x0f);
        const bool has_extension = (header & 0x04) != 0;
        const bool has_size = (header & 0x02) != 0;
        if(has_extension)
        {
            reader.skip(1);
        }
        const auto payload_size = has_size ? read_leb128(reader) : std::uint64_t(reader.get_remaining());
        if(!reader.is_ok() || payload_size > reader.get_remaining())
        {
            return false;
        }
        reader.skip(std::size_t(payload_size));
        if(type == AV1_OBU_SEQUENCE_HEADER)
        {
            out.assign(obu, reader.get_position());
            return true;
        }
    }
    return false;
}

auto read_av1c(const std::vector<std::uint8_t>& av1c, video_clip& clip) -> bool
{
    byte_reader reader(av1c);
    reader.skip(2);
    const auto flags = reader.read_u8();
    reader.skip(1);
    if(!reader.is_ok())
    {
        return false;
    }
    const bool high_bitdepth = (flags >> 6) & 1;
    const bool twelve_bit = (flags >> 5) & 1;
    clip.bit_depth = twelve_bit ? 12 : high_bitdepth ? 10 : 8;
    clip.chroma = get_chroma_from_subsampling((flags >> 3) & 1, (flags >> 2) & 1);
    find_av1_sequence_header(reader.get_position(), reader.get_remaining(), clip.parameter_sets);
    return true;
}

auto read_vpcc(const std::vector<std::uint8_t>& vpcc, video_clip& clip) -> bool
{
    byte_reader reader(vpcc);
    const auto version = reader.read_u8();
    reader.skip(3);
    // Version 1 holds the bit depth and chroma sampling; an older box leaves the defaults (8 bits, 4:2:0).
    if(version != 1)
    {
        return reader.is_ok();
    }
    reader.skip(2);
    const auto fields = reader.read_u8();
    clip.bit_depth = std::uint8_t(fields >> 4);
    clip.chroma = get_chroma_from_format_idc((fields >> 1) & 0x07);
    return reader.is_ok();
}

/// Reads the sample entry's codec configuration box @p config, which a VP9 track may leave out.
auto read_codec_config(const hpp::optional<std::vector<std::uint8_t>>& config, video_clip& clip, std::uint32_t& nal_length_size)
    -> bool
{
    if(!config)
    {
        return clip.codec == video_codec::vp9;
    }
    switch(clip.codec)
    {
        case video_codec::h264:
            return read_avcc(*config, clip, nal_length_size);
        case video_codec::h265:
            return read_hvcc(*config, clip, nal_length_size);
        case video_codec::av1:
            return read_av1c(*config, clip);
        case video_codec::vp9:
            return read_vpcc(*config, clip);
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
    if(!read_codec_config(find_codec_config(summary.get(), get_config_box_type(clip.codec)), clip, nal_length_size))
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

/// Why the pictures cannot make a clip, empty when they can: each lies in the file, all use the first sample
/// description, and the first is a key picture.
auto get_samples_problem(const std::vector<mp4_sample>& samples, std::uint64_t file_size) -> std::string
{
    if(samples.empty())
    {
        return "the video track holds no pictures";
    }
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

/// Why the track's edit list cannot make a clip, empty when it can. A clip shows every picture of the track at its
/// speed, so the one edit that selects media may only move the start; an edit list that hides pictures (a trim),
/// selects the media more than once or changes the speed is refused. Empty edits, which delay the start, are ignored.
auto get_edit_list_problem(lsmash_root_t* root, const mp4_track& track, const std::vector<mp4_sample>& samples) -> std::string
{
    static const std::string problem =
        "the video track is trimmed or retimed by an edit list, which is not supported: export the video again";
    hpp::optional<lsmash_edit_t> media_edit;
    const auto count = lsmash_count_explicit_timeline_map(root, track.id);
    for(std::uint32_t number = 1; number <= count; ++number)
    {
        lsmash_edit_t edit{};
        if(lsmash_get_explicit_timeline_map(root, track.id, number, &edit) < 0)
        {
            return "the video track's edit list is damaged";
        }
        if(edit.start_time == ISOM_EDIT_MODE_EMPTY)
        {
            continue;
        }
        if(media_edit || edit.rate != ISOM_EDIT_MODE_NORMAL)
        {
            return problem;
        }
        media_edit = edit;
    }
    if(!media_edit)
    {
        return {};
    }
    const bool has_end = !is_edit_to_the_end(*media_edit) && track.movie_timescale != 0;
    const auto end = has_end ? media_edit->start_time +
                                   rescale(std::int64_t(media_edit->duration), track.movie_timescale, track.timescale)
                             : std::numeric_limits<std::int64_t>::max();
    const bool hides_a_picture = std::any_of(samples.begin(),
                                             samples.end(),
                                             [&](const mp4_sample& sample)
                                             {
                                                 return sample.end <= media_edit->start_time || sample.pts >= end;
                                             });
    return hides_a_picture ? problem : std::string{};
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

/// The parameter sets a track that carries them in its pictures (avc3, hev1, an AV1 or VP9 track) gives in its first
/// picture.
void take_in_band_parameter_sets(const std::uint8_t* file, const mp4_sample& first, std::uint32_t nal_length_size, video_clip& clip)
{
    const auto* picture = file + first.offset;
    switch(clip.codec)
    {
        case video_codec::h264:
        case video_codec::h265:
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
            break;
        case video_codec::av1:
            find_av1_sequence_header(picture, first.size, clip.parameter_sets);
            break;
        case video_codec::vp9:
            // The decoder reads a VP9 stream's size and format from its first key frame.
            clip.parameter_sets.assign(picture, picture + first.size);
            break;
    }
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

/// The time the first picture shows at, in the track's time scale.
auto get_first_pts(const std::vector<mp4_sample>& samples) -> std::int64_t
{
    return std::min_element(samples.begin(), samples.end(), [](const mp4_sample& a, const mp4_sample& b) { return a.pts < b.pts; })->pts;
}

/// How long the track shows pictures: from the first one's time to the end of the last one.
auto get_duration_us(const std::vector<mp4_sample>& samples, std::uint32_t timescale) -> std::int64_t
{
    const auto first_pts = get_first_pts(samples);
    std::int64_t last_end = first_pts;
    for(const auto& sample : samples)
    {
        last_end = std::max(last_end, sample.end);
    }
    return to_microseconds(last_end - first_pts, timescale);
}

/// Copies the pictures into the clip, H.264 and H.265 ones as Annex B, with times from the first picture's.
auto copy_samples(const std::uint8_t* file,
                  const std::vector<mp4_sample>& samples,
                  std::uint32_t timescale,
                  std::uint32_t nal_length_size,
                  video_clip& clip,
                  std::string& error) -> bool
{
    const bool is_nal_stream = clip.codec == video_codec::h264 || clip.codec == video_codec::h265;
    const auto first_pts = get_first_pts(samples);
    clip.access_units.reserve(samples.size());
    clip.bitstream.reserve(std::size_t(get_stored_size(samples)));
    for(const auto& sample : samples)
    {
        video_access_unit unit;
        unit.offset = clip.bitstream.size();
        unit.pts_us = to_microseconds(sample.pts - first_pts, timescale);
        unit.is_key = sample.is_key;
        const auto* picture = file + sample.offset;
        if(is_nal_stream)
        {
            const bool is_whole = for_each_nal(picture,
                                               sample.size,
                                               nal_length_size,
                                               [&](const std::uint8_t* nal, std::size_t size)
                                               {
                                                   append_annex_b_nal(clip.bitstream, nal, size);
                                               });
            if(!is_whole)
            {
                error = "a picture of the video track holds a damaged NAL unit";
                return false;
            }
        }
        else
        {
            clip.bitstream.insert(clip.bitstream.end(), picture, picture + sample.size);
        }
        const auto size = clip.bitstream.size() - unit.offset;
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

/// Where the video track's pictures lie in the file and how to read them.
struct mp4_video_layout
{
    std::uint32_t timescale{};
    /// Bytes of the length before each NAL unit of an H.264 or H.265 picture.
    std::uint32_t nal_length_size{4};
    std::vector<mp4_sample> samples;
};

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
    error = get_samples_problem(layout.samples, size);
    if(error.empty())
    {
        error = get_edit_list_problem(root.get(), track, layout.samples);
    }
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
    if(clip.parameter_sets.empty())
    {
        take_in_band_parameter_sets(data, layout.samples.front(), layout.nal_length_size, clip);
    }
    if(clip.parameter_sets.empty())
    {
        error = std::string("the video track holds no ") + get_video_codec_name(clip.codec) + " parameter sets";
        return false;
    }
    clip.duration_us = get_duration_us(layout.samples, layout.timescale);
    return true;
}

} // namespace

auto read_mp4_video(const std::uint8_t* data, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    mp4_video_layout layout;
    return read_video_description(data, size, clip, layout, error) &&
           copy_samples(data, layout.samples, layout.timescale, layout.nal_length_size, clip, error);
}

auto read_mp4_video_description(const std::uint8_t* data, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    mp4_video_layout layout;
    return read_video_description(data, size, clip, layout, error);
}

} // namespace importer
} // namespace unravel
