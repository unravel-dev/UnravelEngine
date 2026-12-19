/*
 * Validation suite for importing Video Clips.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "video clip import"
 *
 * The asset compiler reads the first video track of an MP4 or MOV file into a Video Clip, which the GPU's decoder
 * plays: a game never parses a container. This pins, on MP4 files built in memory:
 *   - the stream's own headers, read with bgfx's parsers, give the bit depth, chroma and coded size of every codec,
 *     whatever the container's boxes say: H.264 sequence parameter sets of each profile those parsers read (High
 *     4:4:4 Predictive is refused), H.265 ones up to 12-bit 4:4:4, AV1 sequence headers of each profile, VP9 key
 *     frames of each profile and the largest frame of a superframe; monochrome, 4:4:0, a cut header and a missing
 *     one are refused;
 *   - H.264 (avc1): the codec, size, Annex B parameter sets, pictures in decode order with times from the first
 *     picture shown, key pictures from the sync table, the duration, the format of a High profile without avcC's
 *     format fields and with ones that disagree;
 *   - H.265 (hvc1): the parameter sets in video, sequence, picture order whatever order the box keeps;
 *   - parameter sets carried in the first picture (avc3);
 *   - AV1 (av01): its sequence header OBU from av1C or the first picture, pictures as stored;
 *   - VP9 (vp09): no parameter sets: the first key frame, what the decoder starts from, is stored once as a picture;
 *   - 64-bit chunk offsets, compact sizes, chunks of several pictures, no sync table, signed composition offsets;
 *   - a fragmented file: its pictures read as the same pictures in sample tables do;
 *   - edit lists: one that only moves the start reads as it is; one that trims the start or the end is cut, keeping
 *     the key picture before the start and the pictures the shown ones need, timed a microsecond outside the clip,
 *     where they never show, and starting a group earlier when the first shown picture leads an open group's key
 *     picture; one that shows nothing, repeats or retimes the pictures is refused;
 *   - a box that claims more bytes than the file holds ends the file: what it holds is not read as boxes;
 *   - a first box with a 64-bit size reads;
 *   - refusals with a reason: not an MP4 (also when its first box does not fit the file or has no type), no video
 *     track, another codec, a picture outside the file, a track that does not start with a key picture, an H.264
 *     track without its configuration, a monochrome track, a VP9 track whose first picture is no key frame;
 *   - the compiled file round-trips without the pictures, which lie in its data file beside it, a damaged one does
 *     not load, and the asset type knows its formats;
 *   - a compile writes the pictures into the data file and a small compiled file;
 *   - a browser build's clip has the source file as its data file and no pictures, its manifest records the platform,
 *     and the deploy cooks one per clip for a browser profile, data file included, and none for another.
 * Everything is generated in memory or in a temp folder; no GPU is needed.
 */

#include "../tests.h"

#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/importers/video/mp4_reader.h>
#include <asset_compiler/importers/video/stream_headers.h>
#include <deploy/profile_cache.h>
#include <deploy/video_variants.h>
#include <engine/assets/asset_load.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/engine.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/video/video_clip.hpp>
#include <engine/video/video_clip.h>

#include <filesystem/filesystem.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

using byte_vector = std::vector<std::uint8_t>;

/// The picture size and time scale of every test track.
constexpr std::uint16_t TRACK_WIDTH = 64;
constexpr std::uint16_t TRACK_HEIGHT = 32;
constexpr std::uint32_t TRACK_TIMESCALE = 1000;

auto get_temp_folder() -> fs::path
{
    const auto folder = temp_path("unravel-tests-video-clip-import");
    fs::error_code ec;
    fs::create_directories(folder, ec);
    return folder;
}

void put_uint(byte_vector& out, std::uint64_t value, int bytes)
{
    for(int i = bytes - 1; i >= 0; --i)
    {
        out.push_back(std::uint8_t((value >> (i * 8)) & 0xff));
    }
}

void put_type(byte_vector& out, const char* type)
{
    out.insert(out.end(), type, type + 4);
}

void append(byte_vector& out, const byte_vector& more)
{
    out.insert(out.end(), more.begin(), more.end());
}

auto make_box(const char* type, const byte_vector& payload) -> byte_vector
{
    byte_vector box;
    put_uint(box, payload.size() + 8, 4);
    put_type(box, type);
    append(box, payload);
    return box;
}

auto make_full_box(const char* type, std::uint8_t version, const byte_vector& fields, std::uint32_t flags = 0) -> byte_vector
{
    byte_vector payload;
    put_uint(payload, version, 1);
    put_uint(payload, flags, 3);
    append(payload, fields);
    return make_box(type, payload);
}

auto concat(std::initializer_list<byte_vector> parts) -> byte_vector
{
    byte_vector out;
    for(const auto& part : parts)
    {
        append(out, part);
    }
    return out;
}

/// One picture of a test track.
struct test_sample
{
    byte_vector data;
    std::uint32_t duration{};
    std::int32_t composition_offset{};
    bool is_key{};
};

/// One edit of a track's edit list: @p duration in the movie's units (TRACK_TIMESCALE), from @p media_time in the
/// track's, -1 for an empty edit.
struct test_edit
{
    std::uint32_t duration{};
    std::int32_t media_time{};
    std::uint32_t rate{0x00010000};
};

/// What a test file holds: one track and how its tables are written.
struct test_track
{
    std::string handler{"vide"};
    std::string entry_type{"avc1"};
    /// The codec configuration box inside the sample entry (avcC, hvcC, av1C, vpcC); empty for none.
    byte_vector config_box;
    std::vector<test_sample> samples;
    /// Pictures per chunk, in order; one chunk per picture when empty.
    std::vector<std::uint32_t> chunk_sizes;
    bool has_composition_offsets{};
    bool is_ctts_signed{};
    bool has_sync_table{true};
    bool use_co64{};
    bool use_stz2{};
    /// Added to every chunk offset, to point a picture outside the file.
    std::uint64_t offset_bias{};
    /// The track's edit list; none when empty.
    std::vector<test_edit> edits;
    /// The file the track's data reference names; this file when empty.
    std::string media_file;
    /// The media header box: vmhd for video, smhd for sound.
    std::string media_header{"vmhd"};
};

/// A sound sample entry: 2 channels of 16 bits at 48 kHz.
auto make_audio_sample_entry(const test_track& track) -> byte_vector
{
    byte_vector entry;
    put_uint(entry, 0, 6);
    put_uint(entry, 1, 2);
    put_uint(entry, 0, 8);
    put_uint(entry, 2, 2);
    put_uint(entry, 16, 2);
    put_uint(entry, 0, 4);
    put_uint(entry, 48000u << 16, 4);
    return make_box(track.entry_type.c_str(), entry);
}

auto make_sample_entry(const test_track& track) -> byte_vector
{
    if(track.handler == "soun")
    {
        return make_audio_sample_entry(track);
    }
    byte_vector entry;
    put_uint(entry, 0, 6);
    put_uint(entry, 1, 2);
    put_uint(entry, 0, 16);
    put_uint(entry, TRACK_WIDTH, 2);
    put_uint(entry, TRACK_HEIGHT, 2);
    put_uint(entry, 0x00480000, 4);
    put_uint(entry, 0x00480000, 4);
    put_uint(entry, 0, 4);
    put_uint(entry, 1, 2);
    put_uint(entry, 0, 32);
    put_uint(entry, 0x0018, 2);
    put_uint(entry, 0xffff, 2);
    append(entry, track.config_box);
    return make_box(track.entry_type.c_str(), entry);
}

auto get_chunk_sizes(const test_track& track) -> std::vector<std::uint32_t>
{
    return track.chunk_sizes.empty() ? std::vector<std::uint32_t>(track.samples.size(), 1) : track.chunk_sizes;
}

/// A time table's fields: one run per picture, with the value @p value_of gives that picture.
template<typename ValueOf>
auto make_time_runs(const std::vector<test_sample>& samples, ValueOf&& value_of) -> byte_vector
{
    byte_vector table;
    put_uint(table, samples.size(), 4);
    for(const auto& sample : samples)
    {
        put_uint(table, 1, 4);
        put_uint(table, value_of(sample), 4);
    }
    return table;
}

auto make_sample_table(const test_track& track, const std::vector<std::uint64_t>& chunk_offsets) -> byte_vector
{
    byte_vector stsd;
    put_uint(stsd, 1, 4);
    append(stsd, make_sample_entry(track));

    const auto stts = make_time_runs(track.samples, [](const test_sample& sample) { return sample.duration; });
    const auto ctts =
        make_time_runs(track.samples, [](const test_sample& sample) { return std::uint32_t(sample.composition_offset); });

    byte_vector stss;
    std::uint32_t key_count = 0;
    byte_vector keys;
    for(std::size_t i = 0; i < track.samples.size(); ++i)
    {
        if(track.samples[i].is_key)
        {
            put_uint(keys, i + 1, 4);
            ++key_count;
        }
    }
    put_uint(stss, key_count, 4);
    append(stss, keys);

    const auto chunk_sizes = get_chunk_sizes(track);
    byte_vector stsc;
    put_uint(stsc, chunk_sizes.size(), 4);
    for(std::size_t i = 0; i < chunk_sizes.size(); ++i)
    {
        put_uint(stsc, i + 1, 4);
        put_uint(stsc, chunk_sizes[i], 4);
        put_uint(stsc, 1, 4);
    }

    byte_vector sizes;
    if(track.use_stz2)
    {
        put_uint(sizes, 0, 3);
        put_uint(sizes, 8, 1);
        put_uint(sizes, track.samples.size(), 4);
        for(const auto& sample : track.samples)
        {
            put_uint(sizes, sample.data.size(), 1);
        }
    }
    else
    {
        put_uint(sizes, 0, 4);
        put_uint(sizes, track.samples.size(), 4);
        for(const auto& sample : track.samples)
        {
            put_uint(sizes, sample.data.size(), 4);
        }
    }

    byte_vector offsets;
    put_uint(offsets, chunk_offsets.size(), 4);
    for(const auto offset : chunk_offsets)
    {
        put_uint(offsets, offset + track.offset_bias, track.use_co64 ? 8 : 4);
    }

    byte_vector stbl;
    append(stbl, make_full_box("stsd", 0, stsd));
    append(stbl, make_full_box("stts", 0, stts));
    if(track.has_composition_offsets)
    {
        append(stbl, make_full_box("ctts", track.is_ctts_signed ? 1 : 0, ctts));
    }
    if(track.has_sync_table)
    {
        append(stbl, make_full_box("stss", 0, stss));
    }
    append(stbl, make_full_box("stsc", 0, stsc));
    append(stbl, make_full_box(track.use_stz2 ? "stz2" : "stsz", 0, sizes));
    append(stbl, make_full_box(track.use_co64 ? "co64" : "stco", 0, offsets));
    return make_box("stbl", stbl);
}

/// The identity transform the movie and track headers carry.
auto make_identity_matrix() -> byte_vector
{
    byte_vector matrix;
    for(const std::uint32_t value : {0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u})
    {
        put_uint(matrix, value, 4);
    }
    return matrix;
}

auto make_mvhd() -> byte_vector
{
    byte_vector mvhd;
    put_uint(mvhd, 0, 8);
    put_uint(mvhd, TRACK_TIMESCALE, 4);
    put_uint(mvhd, 0, 4);
    put_uint(mvhd, 0x00010000, 4);
    put_uint(mvhd, 0x0100, 2);
    put_uint(mvhd, 0, 10);
    append(mvhd, make_identity_matrix());
    put_uint(mvhd, 0, 24);
    put_uint(mvhd, 2, 4);
    return make_full_box("mvhd", 0, mvhd);
}

auto make_tkhd() -> byte_vector
{
    constexpr std::uint32_t TRACK_ENABLED = 1;
    byte_vector tkhd;
    put_uint(tkhd, 0, 8);
    put_uint(tkhd, 1, 4);
    put_uint(tkhd, 0, 4);
    put_uint(tkhd, 0, 4);
    put_uint(tkhd, 0, 8);
    put_uint(tkhd, 0, 8);
    append(tkhd, make_identity_matrix());
    put_uint(tkhd, std::uint32_t(TRACK_WIDTH) << 16, 4);
    put_uint(tkhd, std::uint32_t(TRACK_HEIGHT) << 16, 4);
    return make_full_box("tkhd", 0, tkhd, TRACK_ENABLED);
}

/// The media header and the data reference to the file that holds the pictures, which every track's media information
/// holds.
auto make_media_information_headers(const test_track& track) -> byte_vector
{
    const auto media_header = track.media_header == "smhd" ? make_full_box("smhd", 0, byte_vector(4, 0))
                                                           : make_full_box("vmhd", 0, byte_vector(8, 0), 1);
    constexpr std::uint32_t SELF_CONTAINED = 1;
    const byte_vector location(track.media_file.c_str(), track.media_file.c_str() + track.media_file.size() + 1);
    const auto url = track.media_file.empty() ? make_full_box("url ", 0, {}, SELF_CONTAINED) : make_full_box("url ", 0, location);
    byte_vector dref;
    put_uint(dref, 1, 4);
    append(dref, url);
    return concat({media_header, make_box("dinf", make_full_box("dref", 0, dref))});
}

/// The edit box of the track's edit list, empty for a track without one.
auto make_edts(const test_track& track) -> byte_vector
{
    if(track.edits.empty())
    {
        return {};
    }
    byte_vector elst;
    put_uint(elst, track.edits.size(), 4);
    for(const auto& edit : track.edits)
    {
        put_uint(elst, edit.duration, 4);
        put_uint(elst, std::uint32_t(edit.media_time), 4);
        put_uint(elst, edit.rate, 4);
    }
    return make_box("edts", make_full_box("elst", 0, elst));
}

/// The movie box of one track whose sample table is @p stbl; @p movie_extends follows the track in a fragmented file.
auto make_moov(const test_track& track, const byte_vector& stbl, const byte_vector& movie_extends = {}) -> byte_vector
{
    byte_vector mdhd;
    put_uint(mdhd, 0, 8);
    put_uint(mdhd, TRACK_TIMESCALE, 4);
    put_uint(mdhd, 0, 4);
    put_uint(mdhd, 0, 4);

    byte_vector hdlr;
    put_uint(hdlr, 0, 4);
    put_type(hdlr, track.handler.c_str());
    put_uint(hdlr, 0, 12);
    put_uint(hdlr, 0, 1);

    const auto minf = make_box("minf", concat({make_media_information_headers(track), stbl}));
    const auto mdia = make_box("mdia", concat({make_full_box("mdhd", 0, mdhd), make_full_box("hdlr", 0, hdlr), minf}));
    return make_box("moov", concat({make_mvhd(), make_box("trak", concat({make_tkhd(), make_edts(track), mdia})), movie_extends}));
}

/// The file type box. The iso4 brand is what allows signed composition offsets.
auto make_ftyp() -> byte_vector
{
    byte_vector fields;
    put_type(fields, "isom");
    put_uint(fields, 512, 4);
    put_type(fields, "isom");
    put_type(fields, "iso4");
    return make_box("ftyp", fields);
}

/// The whole file: ftyp, moov, then the pictures in one mdat.
auto make_mp4(const test_track& track) -> byte_vector
{
    const auto ftyp = make_ftyp();
    const auto chunk_sizes = get_chunk_sizes(track);
    // The moov's size does not depend on the offsets' values, so a first pass with zeros places the mdat.
    const auto moov_size = make_moov(track, make_sample_table(track, std::vector<std::uint64_t>(chunk_sizes.size(), 0))).size();
    std::uint64_t position = ftyp.size() + moov_size + 8;
    std::vector<std::uint64_t> chunk_offsets;
    std::size_t sample = 0;
    byte_vector mdat;
    for(const auto count : chunk_sizes)
    {
        chunk_offsets.push_back(position);
        for(std::uint32_t i = 0; i < count && sample < track.samples.size(); ++i, ++sample)
        {
            append(mdat, track.samples[sample].data);
            position += track.samples[sample].data.size();
        }
    }
    return concat({ftyp, make_moov(track, make_sample_table(track, chunk_offsets)), make_box("mdat", mdat)});
}

/// The track run of a fragment holding every picture, each with its own duration, size, flags and composition offset.
auto make_trun(const test_track& track, std::uint32_t data_offset) -> byte_vector
{
    constexpr std::uint32_t HAS_DATA_OFFSET = 0x000001;
    constexpr std::uint32_t HAS_DURATIONS = 0x000100;
    constexpr std::uint32_t HAS_SIZES = 0x000200;
    constexpr std::uint32_t HAS_FLAGS = 0x000400;
    constexpr std::uint32_t HAS_COMPOSITION_OFFSETS = 0x000800;
    // A key picture depends on no other; any other picture depends on others and is not a sync sample.
    constexpr std::uint32_t KEY_PICTURE_FLAGS = 0x02000000;
    constexpr std::uint32_t OTHER_PICTURE_FLAGS = 0x01010000;
    byte_vector fields;
    put_uint(fields, track.samples.size(), 4);
    put_uint(fields, data_offset, 4);
    for(const auto& sample : track.samples)
    {
        put_uint(fields, sample.duration, 4);
        put_uint(fields, sample.data.size(), 4);
        put_uint(fields, sample.is_key ? KEY_PICTURE_FLAGS : OTHER_PICTURE_FLAGS, 4);
        put_uint(fields, std::uint32_t(sample.composition_offset), 4);
    }
    return make_full_box("trun", 0, fields, HAS_DATA_OFFSET | HAS_DURATIONS | HAS_SIZES | HAS_FLAGS | HAS_COMPOSITION_OFFSETS);
}

/// One movie fragment of track 1; its pictures start @p data_offset bytes after the fragment's own start.
auto make_moof(const test_track& track, std::uint32_t data_offset) -> byte_vector
{
    constexpr std::uint32_t DEFAULT_BASE_IS_MOOF = 0x020000;
    byte_vector mfhd;
    put_uint(mfhd, 1, 4);
    byte_vector tfhd;
    put_uint(tfhd, 1, 4);
    byte_vector tfdt;
    put_uint(tfdt, 0, 8);
    const auto traf = make_box("traf",
                               concat({make_full_box("tfhd", 0, tfhd, DEFAULT_BASE_IS_MOOF),
                                       make_full_box("tfdt", 1, tfdt),
                                       make_trun(track, data_offset)}));
    return make_box("moof", concat({make_full_box("mfhd", 0, mfhd), traf}));
}

/// The fragment random access index at the end of a file, with one entry: picture @p sample_number (from 1) of the
/// fragment at @p moof_offset.
auto make_mfra(std::uint64_t moof_offset, std::uint8_t sample_number) -> byte_vector
{
    byte_vector tfra;
    put_uint(tfra, 1, 4);
    put_uint(tfra, 0, 4);
    put_uint(tfra, 1, 4);
    put_uint(tfra, 0, 8);
    put_uint(tfra, moof_offset, 8);
    put_uint(tfra, 1, 1);
    put_uint(tfra, 1, 1);
    put_uint(tfra, sample_number, 1);
    const auto tfra_box = make_full_box("tfra", 1, tfra);
    constexpr std::size_t MFRO_SIZE = 16;
    byte_vector mfro;
    put_uint(mfro, make_box("mfra", tfra_box).size() + MFRO_SIZE, 4);
    return make_box("mfra", concat({tfra_box, make_full_box("mfro", 0, mfro)}));
}

/// A fragmented file: a moov whose sample tables are empty and whose mvex sets the track's defaults, then one fragment
/// holding every picture, then its mdat. With @p indexed_sample (from 1) an mfra at the end lists that picture as a
/// place to start playing from, as some writers do for each fragment whatever picture starts it.
auto make_fragmented_mp4(const test_track& track, std::uint8_t indexed_sample = 0) -> byte_vector
{
    auto empty_tables = track;
    empty_tables.samples.clear();
    empty_tables.chunk_sizes.clear();
    empty_tables.has_composition_offsets = false;
    empty_tables.has_sync_table = false;
    byte_vector trex;
    put_uint(trex, 1, 4);
    put_uint(trex, 1, 4);
    put_uint(trex, 0, 12);
    const auto mvex = make_box("mvex", make_full_box("trex", 0, trex));
    const auto moov = make_moov(track, make_sample_table(empty_tables, {}), mvex);
    // The moof's size does not depend on the offset's value: the pictures start after it and the mdat's header.
    const auto data_offset = std::uint32_t(make_moof(track, 0).size() + 8);
    byte_vector mdat;
    for(const auto& sample : track.samples)
    {
        append(mdat, sample.data);
    }
    const auto ftyp = make_ftyp();
    const auto mfra = indexed_sample != 0 ? make_mfra(ftyp.size() + moov.size(), indexed_sample) : byte_vector{};
    return concat({ftyp, moov, make_moof(track, data_offset), make_box("mdat", mdat), mfra});
}

/// An H.264 picture of one NAL unit, with a 4-byte length.
auto make_h264_picture(std::uint8_t nal_type, std::uint8_t tag) -> byte_vector
{
    byte_vector picture;
    put_uint(picture, 3, 4);
    picture.push_back(std::uint8_t(0x60 | nal_type));
    picture.push_back(0xaa);
    picture.push_back(tag);
    return picture;
}

/// Writes bits most significant first, as the codecs' headers are read.
class bit_writer
{
public:
    void put(std::uint64_t value, int count)
    {
        for(int bit = count - 1; bit >= 0; --bit)
        {
            put_bit(((value >> bit) & 1) != 0);
        }
    }

    /// An unsigned Exp-Golomb number (ue(v)).
    void put_ue(std::uint32_t value)
    {
        const std::uint64_t coded = std::uint64_t(value) + 1;
        int length = 0;
        while((coded >> (length + 1)) != 0)
        {
            ++length;
        }
        put(0, length);
        put(coded, length + 1);
    }

    /// A stop bit and zeros to the next byte, as an H.264 or H.265 payload ends.
    void put_trailing_bits()
    {
        put_bit(true);
        align();
    }

    void align()
    {
        while(used_ != 0)
        {
            put_bit(false);
        }
    }

    auto get_bytes() const -> const byte_vector&
    {
        return bytes_;
    }

private:
    void put_bit(bool bit)
    {
        if(used_ == 0)
        {
            bytes_.push_back(0);
        }
        if(bit)
        {
            bytes_.back() |= std::uint8_t(0x80 >> used_);
        }
        used_ = (used_ + 1) % 8;
    }

    byte_vector bytes_;
    int used_{};
};

/// Puts emulation prevention bytes into a NAL unit, so no 00 00 0x with x below 4 appears in it.
auto escape_nal(const byte_vector& nal) -> byte_vector
{
    byte_vector escaped;
    int zeros = 0;
    for(const auto byte : nal)
    {
        if(zeros >= 2 && byte <= 3)
        {
            escaped.push_back(3);
            zeros = 0;
        }
        escaped.push_back(byte);
        zeros = byte == 0 ? zeros + 1 : 0;
    }
    return escaped;
}

/// The stream format a test's headers describe.
struct test_stream_format
{
    int profile{};
    int bit_depth{8};
    /// H.264's and H.265's chroma_format_idc: 0 monochrome, 1 4:2:0, 2 4:2:2, 3 4:4:4.
    int chroma_format_idc{1};
    /// VP9's chroma subsampling, written for profiles 1 and 3, which say it.
    bool subsampling_x{true};
    bool subsampling_y{true};
    std::uint32_t width{TRACK_WIDTH};
    std::uint32_t height{TRACK_HEIGHT};
};

/// An H.264 sequence parameter set NAL unit of @p format, its profile an H.264 profile_idc.
auto make_h264_sps(const test_stream_format& format) -> byte_vector
{
    bit_writer bits;
    bits.put(0x67, 8);
    bits.put(std::uint32_t(format.profile), 8);
    bits.put(0, 8); // constraint flags and reserved bits
    bits.put(31, 8); // level 3.1
    bits.put_ue(0); // seq_parameter_set_id
    if(format.profile == 100 || format.profile == 110 || format.profile == 122 || format.profile == 144)
    {
        bits.put_ue(std::uint32_t(format.chroma_format_idc));
        if(format.chroma_format_idc == 3)
        {
            bits.put(0, 1); // separate_colour_plane_flag
        }
        bits.put_ue(std::uint32_t(format.bit_depth - 8));
        bits.put_ue(std::uint32_t(format.bit_depth - 8));
        bits.put(0, 1); // qpprime_y_zero_transform_bypass_flag
        bits.put(0, 1); // seq_scaling_matrix_present_flag
    }
    bits.put_ue(0); // log2_max_frame_num_minus4
    bits.put_ue(2); // pic_order_cnt_type
    bits.put_ue(1); // num_ref_frames
    bits.put(0, 1); // gaps_in_frame_num_value_allowed_flag
    bits.put_ue((format.width + 15) / 16 - 1);
    bits.put_ue((format.height + 15) / 16 - 1);
    bits.put(1, 1); // frame_mbs_only_flag
    bits.put(1, 1); // direct_8x8_inference_flag
    bits.put(0, 1); // frame_cropping_flag
    bits.put(0, 1); // vui_parameters_present_flag
    bits.put_trailing_bits();
    return escape_nal(bits.get_bytes());
}

/// An H.265 sequence parameter set NAL unit of @p format, its profile a general_profile_idc.
auto make_h265_sps(const test_stream_format& format) -> byte_vector
{
    bit_writer bits;
    bits.put(0x4201, 16); // NAL unit type 33, layer 0, temporal id 1
    bits.put(0, 4); // sps_video_parameter_set_id
    bits.put(0, 3); // sps_max_sub_layers_minus1
    bits.put(1, 1); // sps_temporal_id_nesting_flag
    bits.put(0, 2); // general_profile_space
    bits.put(0, 1); // general_tier_flag
    bits.put(std::uint32_t(format.profile), 5);
    bits.put(0x60000000u, 32); // compatible with Main and Main 10
    bits.put(0x9, 4); // progressive, frame only
    bits.put(0, 44);
    bits.put(93, 8); // level 3.1
    bits.put_ue(0); // sps_seq_parameter_set_id
    bits.put_ue(std::uint32_t(format.chroma_format_idc));
    if(format.chroma_format_idc == 3)
    {
        bits.put(0, 1); // separate_colour_plane_flag
    }
    bits.put_ue(format.width);
    bits.put_ue(format.height);
    bits.put(0, 1); // conformance_window_flag
    bits.put_ue(std::uint32_t(format.bit_depth - 8));
    bits.put_ue(std::uint32_t(format.bit_depth - 8));
    bits.put_ue(4); // log2_max_pic_order_cnt_lsb_minus4
    bits.put(1, 1); // sps_sub_layer_ordering_info_present_flag
    bits.put_ue(0); // sps_max_dec_pic_buffering_minus1
    bits.put_ue(0); // sps_max_num_reorder_pics
    bits.put_ue(0); // sps_max_latency_increase_plus1
    bits.put_ue(0); // log2_min_luma_coding_block_size_minus3
    bits.put_ue(1); // log2_diff_max_min_luma_coding_block_size
    bits.put_ue(0); // log2_min_luma_transform_block_size_minus2
    bits.put_ue(1); // log2_diff_max_min_luma_transform_block_size
    bits.put_ue(0); // max_transform_hierarchy_depth_inter
    bits.put_ue(0); // max_transform_hierarchy_depth_intra
    bits.put(0, 4); // scaling lists, amp, sample adaptive offset, pcm
    bits.put_ue(0); // num_short_term_ref_pic_sets
    bits.put(0, 4); // long term references, temporal motion vectors, strong intra smoothing, vui
    bits.put(0, 1); // sps_extension_present_flag
    bits.put_trailing_bits();
    return escape_nal(bits.get_bytes());
}

/// An AV1 sequence header OBU of @p format, its profile a seq_profile (0 Main, 1 High, 2 Professional).
auto make_av1_sequence_header(const test_stream_format& format) -> byte_vector
{
    bit_writer bits;
    bits.put(std::uint32_t(format.profile), 3);
    bits.put(0, 2); // still_picture, reduced_still_picture_header
    bits.put(0, 2); // timing_info_present_flag, initial_display_delay_present_flag
    bits.put(0, 5); // operating_points_cnt_minus_1
    bits.put(0, 12); // operating_point_idc
    bits.put(5, 5); // seq_level_idx 3.1
    bits.put(15, 4); // frame_width_bits_minus_1
    bits.put(15, 4); // frame_height_bits_minus_1
    bits.put(format.width - 1, 16);
    bits.put(format.height - 1, 16);
    bits.put(0, 1); // frame_id_numbers_present_flag
    bits.put(0, 3); // use_128x128_superblock, enable_filter_intra, enable_intra_edge_filter
    bits.put(0, 5); // interintra, masked compound, warped motion, dual filter, order hints
    bits.put(1, 1); // seq_choose_screen_content_tools
    bits.put(1, 1); // seq_choose_integer_mv
    bits.put(0, 3); // enable_superres, enable_cdef, enable_restoration
    bits.put(format.bit_depth > 8 ? 1 : 0, 1); // high_bitdepth
    if(format.profile == 2 && format.bit_depth > 8)
    {
        bits.put(format.bit_depth == 12 ? 1 : 0, 1); // twelve_bit
    }
    if(format.profile != 1)
    {
        bits.put(0, 1); // mono_chrome
    }
    bits.put(0, 1); // color_description_present_flag
    bits.put(0, 1); // color_range
    if(format.profile == 0)
    {
        bits.put(0, 2); // chroma_sample_position
    }
    bits.put(0, 1); // separate_uv_delta_q
    bits.put(0, 1); // film_grain_params_present
    bits.put_trailing_bits();
    byte_vector obu = {0x0a, std::uint8_t(bits.get_bytes().size())};
    append(obu, bits.get_bytes());
    return obu;
}

/// A VP9 key frame of @p format, its profile 0 to 3, with headers only: what the decoder reads its format from.
auto make_vp9_key_frame(const test_stream_format& format) -> byte_vector
{
    bit_writer bits;
    bits.put(2, 2); // frame_marker
    bits.put(std::uint32_t(format.profile & 1), 1);
    bits.put(std::uint32_t(format.profile >> 1), 1);
    if(format.profile == 3)
    {
        bits.put(0, 1); // reserved_zero
    }
    bits.put(0, 1); // show_existing_frame
    bits.put(0, 1); // frame_type: key frame
    bits.put(1, 1); // show_frame
    bits.put(0, 1); // error_resilient_mode
    bits.put(0x498342, 24); // frame_sync_code
    if(format.profile >= 2)
    {
        bits.put(format.bit_depth == 12 ? 1 : 0, 1); // ten_or_twelve_bit
    }
    bits.put(2, 3); // color_space: BT.709
    bits.put(0, 1); // color_range
    if(format.profile == 1 || format.profile == 3)
    {
        bits.put(format.subsampling_x ? 1 : 0, 1);
        bits.put(format.subsampling_y ? 1 : 0, 1);
        bits.put(0, 1); // reserved_zero
    }
    bits.put(format.width - 1, 16);
    bits.put(format.height - 1, 16);
    bits.put(0, 1); // render_and_frame_size_different
    bits.put(0, 2); // refresh_frame_context, frame_parallel_decoding_mode
    bits.put(0, 2); // frame_context_idx
    bits.put(0, 6); // loop_filter_level
    bits.put(0, 3); // loop_filter_sharpness
    bits.put(0, 1); // loop_filter_delta_enabled
    bits.put(0, 8); // base_q_idx
    bits.put(0, 3); // no deltas for y dc, uv dc, uv ac
    bits.put(0, 1); // segmentation_enabled
    const std::uint32_t superblock_columns = (((format.width + 7) >> 3) + 7) >> 3;
    if((superblock_columns >> 1) >= 4)
    {
        bits.put(0, 1); // increment_tile_cols_log2
    }
    bits.put(0, 1); // tile_rows_log2
    bits.put(1, 16); // header_size_in_bytes
    bits.align();
    byte_vector frame = bits.get_bytes();
    frame.resize(frame.size() + 2, 0); // the compressed header, and a byte of tiles
    return frame;
}

/// The sequence parameter set of every H.264 test track: Main profile, 8-bit 4:2:0, the track's size.
const byte_vector H264_SPS = make_h264_sps({.profile = 77});
const byte_vector H264_PPS = {0x68, 0xee, 0x3c, 0x80};

auto make_avcc(std::uint8_t profile, bool has_sets, const byte_vector& extension = {}, const byte_vector& sps = H264_SPS)
    -> byte_vector
{
    byte_vector avcc;
    put_uint(avcc, 1, 1);
    put_uint(avcc, profile, 1);
    put_uint(avcc, 0, 1);
    put_uint(avcc, 31, 1);
    put_uint(avcc, 0xff, 1);
    put_uint(avcc, has_sets ? 0xe1 : 0xe0, 1);
    if(has_sets)
    {
        put_uint(avcc, sps.size(), 2);
        append(avcc, sps);
    }
    put_uint(avcc, has_sets ? 1 : 0, 1);
    if(has_sets)
    {
        put_uint(avcc, H264_PPS.size(), 2);
        append(avcc, H264_PPS);
    }
    append(avcc, extension);
    return make_box("avcC", avcc);
}

/// Five H.264 pictures in decode order I P B B P, shown I B B P P, 40 ms each at a 1000 Hz time scale.
auto make_h264_track() -> test_track
{
    test_track track;
    track.config_box = make_avcc(77, true);
    track.has_composition_offsets = true;
    track.samples = {
        {make_h264_picture(5, 0), 40, 40, true},
        {make_h264_picture(1, 1), 40, 120, false},
        {make_h264_picture(1, 2), 40, 0, false},
        {make_h264_picture(1, 3), 40, 0, false},
        {make_h264_picture(5, 4), 40, 40, true},
    };
    track.chunk_sizes = {2, 3};
    return track;
}

/// make_h264_track() with the edit list @p edits.
auto make_edited_h264_track(std::vector<test_edit> edits) -> test_track
{
    auto track = make_h264_track();
    track.edits = std::move(edits);
    return track;
}

/// A clip as the importer reads it: the clip, and its pictures' bytes, where its units point (its data file).
struct imported_clip : video_clip
{
    byte_vector data;
};

auto read_mp4(const byte_vector& file, imported_clip& clip, std::string& error) -> bool
{
    return importer::read_mp4_video(file.data(), file.size(), clip, clip.data, error);
}

auto read(const test_track& track, imported_clip& clip, std::string& error) -> bool
{
    return read_mp4(make_mp4(track), clip, error);
}

/// Reads the track's file and ends the case when it does not read, naming the reason.
void require_read(const test_track& track, imported_clip& clip, const std::string& what)
{
    std::string error;
    const bool is_read = read(track, clip, error);
    require(is_read, what + " reads: " + error);
}

/// Reads the file and checks that it is refused, with a reason that holds @p expected.
void check_refused(const byte_vector& file, const std::string& expected, const std::string& what)
{
    imported_clip clip;
    std::string error;
    check(!read_mp4(file, clip, error), what + " is refused");
    check(error.find(expected) != std::string::npos, what + " says why (\"" + error + "\")");
}

auto get_unit_bytes(const imported_clip& clip, std::size_t index) -> byte_vector
{
    const auto& unit = clip.access_units[index];
    return byte_vector(clip.data.begin() + std::ptrdiff_t(unit.offset),
                       clip.data.begin() + std::ptrdiff_t(unit.offset + unit.size));
}

auto make_annex_b(std::initializer_list<byte_vector> nals) -> byte_vector
{
    byte_vector out;
    for(const auto& nal : nals)
    {
        out.insert(out.end(), {0, 0, 1});
        append(out, nal);
    }
    return out;
}

void test_h264()
{
    imported_clip clip;
    require_read(make_h264_track(), clip, "an H.264 track");
    check(clip.codec == video_codec::h264, "the codec is H.264");
    check(clip.width == 64 && clip.height == 32, "the size comes from the sample entry");
    check(clip.bit_depth == 8 && clip.chroma == video_chroma::yuv420, "a Main profile track is 8-bit 4:2:0");
    check(clip.coded_width == 64 && clip.coded_height == 32, "the coded size comes from the sequence parameter set");
    check(clip.parameter_sets == make_annex_b({H264_SPS, H264_PPS}), "the parameter sets are Annex B, SPS then PPS");
    require(clip.access_units.size() == 5, "every picture is read");
    // Shown at 40, 160, 80, 120, 200 ms: the first picture shown is at 40, so times move back by 40 ms.
    const std::int64_t expected_pts[] = {0, 120000, 40000, 80000, 160000};
    for(std::size_t i = 0; i < 5; ++i)
    {
        check(clip.access_units[i].pts_us == expected_pts[i], "picture " + std::to_string(i) + " shows at its time");
    }
    check(clip.access_units[0].is_key && clip.access_units[4].is_key, "the sync table's pictures are key pictures");
    check(!clip.access_units[1].is_key && !clip.access_units[2].is_key, "other pictures are not");
    check(clip.duration_us == 200000, "the duration runs from the first picture shown to the last one's end");
    check(get_unit_bytes(clip, 0) == make_annex_b({{0x65, 0xaa, 0}}), "a picture's NAL units become Annex B");
    check(get_unit_bytes(clip, 3) == make_annex_b({{0x61, 0xaa, 3}}), "pictures keep their decode order");
    check(clip.access_units[1].offset == clip.access_units[0].offset + clip.access_units[0].size,
          "the pictures lie back to back");
}

void test_h264_high_profile()
{
    auto track = make_h264_track();
    // High 4:2:2 at 10 bits, in an avcC without the format fields some writers leave out.
    const auto high_422 = make_h264_sps({.profile = 122, .bit_depth = 10, .chroma_format_idc = 2});
    track.config_box = make_avcc(122, true, {}, high_422);
    imported_clip clip;
    require_read(track, clip, "a High 4:2:2 track without the avcC format fields");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv422,
          "the sequence parameter set gives the bit depth and chroma");

    // Format fields that say 8-bit 4:2:0 (chroma_format 1, both depths 8, no extensions).
    track.config_box = make_avcc(122, true, {0xfd, 0xf8, 0xf8, 0x00}, high_422);
    require_read(track, clip, "a High 4:2:2 track whose avcC disagrees with it");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv422,
          "the stream's own header wins over the container's");

    // High 4:4:4 Predictive: the parsers bgfx's decoders use do not read its sequence parameter set.
    track.config_box = make_avcc(244, true, {0xff, 0xf8, 0xf8, 0x00}, make_h264_sps({.profile = 244}));
    check_refused(make_mp4(track), "H.264 profile is not", "a High 4:4:4 Predictive track");
}

void test_h265()
{
    const byte_vector vps = {0x40, 0x01, 0x0c};
    const byte_vector sps = make_h265_sps({.profile = 2, .bit_depth = 10});
    const byte_vector pps = {0x44, 0x01, 0xc1};
    // hvcC's format fields say 8-bit 4:2:0; the sequence parameter set says 10 bits.
    byte_vector hvcc(22, 0);
    hvcc[0] = 1;
    hvcc[16] = 0xfc | 1;
    hvcc[17] = 0xf8;
    hvcc[18] = 0xf8;
    hvcc[21] = 0x0f | 0x03;
    put_uint(hvcc, 3, 1);
    // Kept in picture, sequence, video order: the decoder wants them the other way round.
    for(const auto& [type, nal] : {std::pair<std::uint8_t, byte_vector>{34, pps}, {33, sps}, {32, vps}})
    {
        put_uint(hvcc, 0x80 | type, 1);
        put_uint(hvcc, 1, 2);
        put_uint(hvcc, nal.size(), 2);
        append(hvcc, nal);
    }
    test_track track;
    track.entry_type = "hvc1";
    track.config_box = make_box("hvcC", hvcc);
    byte_vector picture;
    put_uint(picture, 3, 4);
    append(picture, {0x26, 0x01, 0xaf});
    track.samples = {{picture, 33, 0, true}};
    imported_clip clip;
    require_read(track, clip, "an H.265 track");
    check(clip.codec == video_codec::h265, "the codec is H.265");
    check(clip.parameter_sets == make_annex_b({vps, sps, pps}), "the parameter sets are VPS, SPS, PPS");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv420,
          "the sequence parameter set gives the bit depth and chroma, whatever hvcC says");
    check(clip.coded_width == 64 && clip.coded_height == 32, "the coded size comes from the sequence parameter set");
    check(get_unit_bytes(clip, 0) == make_annex_b({{0x26, 0x01, 0xaf}}), "the picture becomes Annex B");
    check(clip.duration_us == 33000, "a one-picture clip lasts its picture's duration");
}

void test_in_band_parameter_sets()
{
    auto track = make_h264_track();
    track.entry_type = "avc3";
    track.config_box = make_avcc(77, false);
    byte_vector first;
    put_uint(first, H264_SPS.size(), 4);
    append(first, H264_SPS);
    put_uint(first, H264_PPS.size(), 4);
    append(first, H264_PPS);
    append(first, make_h264_picture(5, 0));
    track.samples[0].data = first;
    imported_clip clip;
    require_read(track, clip, "an avc3 track");
    check(clip.parameter_sets == make_annex_b({H264_SPS, H264_PPS}), "the first picture's parameter sets are taken");
    check(get_unit_bytes(clip, 0) == make_annex_b({H264_SPS, H264_PPS, {0x65, 0xaa, 0}}),
          "the first picture keeps its own parameter sets");
}

void test_av1()
{
    // A sequence header OBU (type 1, with a size) of a 10-bit 4:2:0 Main stream, and a frame OBU (type 6).
    const byte_vector sequence_header = make_av1_sequence_header({.bit_depth = 10});
    const byte_vector frame = {0x32, 0x02, 0x10, 0x20};
    // av1C's format fields say 8-bit 4:2:0 (high_bitdepth clear, subsampling x and y set).
    byte_vector av1c = {0x81, 0x00, 0x0c, 0x00};
    append(av1c, sequence_header);
    test_track track;
    track.entry_type = "av01";
    track.config_box = make_box("av1C", av1c);
    track.samples = {{concat({sequence_header, frame}), 20, 0, true}, {frame, 20, 0, false}};
    imported_clip clip;
    require_read(track, clip, "an AV1 track");
    check(clip.codec == video_codec::av1, "the codec is AV1");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv420,
          "the sequence header gives the bit depth and chroma, whatever av1C says");
    check(clip.coded_width == 64 && clip.coded_height == 32, "the coded size comes from the sequence header");
    check(clip.parameter_sets == sequence_header, "the sequence header OBU is what the decoder starts from");
    check(get_unit_bytes(clip, 1) == frame, "AV1 pictures are stored as they are");

    // Without configuration OBUs, the first picture's sequence header is taken.
    track.config_box = make_box("av1C", {0x81, 0x00, 0x0c, 0x00});
    require_read(track, clip, "an AV1 track with an empty av1C");
    check(clip.parameter_sets == sequence_header, "the first picture's sequence header is taken");
    check(clip.bit_depth == 10, "and gives the bit depth");
}

/// A VP9 inter frame's first bytes: frame marker, profile 0, not a key frame, shown.
const byte_vector VP9_INTER_FRAME = {0x86, 0x00};

void test_vp9()
{
    const byte_vector key_frame = make_vp9_key_frame({.profile = 2, .bit_depth = 10});
    // Version 1 says profile 2, 10 bits and 4:4:4 (3); the key frame says 4:2:0, the only sampling of profile 2.
    const byte_vector vpcc = {0x02, 0x0a, 0xa6, 0x01, 0x01, 0x01, 0x00, 0x00};
    test_track track;
    track.entry_type = "vp09";
    track.config_box = make_full_box("vpcC", 1, vpcc);
    track.samples = {{key_frame, 30, 0, true}, {VP9_INTER_FRAME, 30, 0, false}};
    imported_clip clip;
    require_read(track, clip, "a VP9 track");
    check(clip.codec == video_codec::vp9, "the codec is VP9");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv420,
          "the first key frame gives the bit depth and chroma, whatever vpcC says");
    check(clip.coded_width == 64 && clip.coded_height == 32, "the coded size comes from the key frame");
    check(clip.parameter_sets.empty() && get_unit_bytes(clip, 0) == key_frame,
          "the first key frame, what the decoder starts from, is stored once, as the first picture");

    track.config_box.clear();
    imported_clip without_box;
    require_read(track, without_box, "a VP9 track without vpcC");
    check(without_box.bit_depth == 10 && without_box.chroma == video_chroma::yuv420, "reads the same format");
}

void test_table_variants()
{
    auto track = make_h264_track();
    track.use_co64 = true;
    track.use_stz2 = true;
    track.chunk_sizes = {5};
    track.has_sync_table = false;
    track.is_ctts_signed = true;
    for(auto& sample : track.samples)
    {
        sample.composition_offset -= 40;
    }
    imported_clip clip;
    std::string error;
    require(read(track, clip, error), "co64, stz2, one chunk and signed offsets read: " + error);
    require(clip.access_units.size() == 5, "every picture is read");
    check(clip.access_units[2].pts_us == 40000 && clip.access_units[1].pts_us == 120000, "signed offsets time the pictures");
    const bool is_every_picture_key = std::all_of(clip.access_units.begin(),
                                                  clip.access_units.end(),
                                                  [](const video_access_unit& unit) { return unit.is_key; });
    check(is_every_picture_key, "without a sync table every picture is a key picture");
    check(get_unit_bytes(clip, 4) == make_annex_b({{0x65, 0xaa, 4}}), "a chunk of five pictures is split by size");
}

void test_fragmented()
{
    imported_clip regular;
    require_read(make_h264_track(), regular, "an H.264 file with sample tables");
    const auto file = make_fragmented_mp4(make_h264_track());
    imported_clip fragmented;
    std::string error;
    const bool is_read = read_mp4(file, fragmented, error);
    require(is_read, "a fragmented H.264 file reads: " + error);
    check(fragmented.access_units == regular.access_units, "a fragment's pictures keep their times and key flags");
    check(fragmented.data == regular.data, "a fragment's pictures keep their bytes");
    check(fragmented.duration_us == regular.duration_us && fragmented.parameter_sets == regular.parameter_sets,
          "a fragmented file has the duration and parameter sets of the same pictures in sample tables");

    const auto indexed = make_fragmented_mp4(make_h264_track(), 2);
    imported_clip indexed_clip;
    const bool is_indexed_read = read_mp4(indexed, indexed_clip, error);
    require(is_indexed_read, "a fragmented file with a random access index reads: " + error);
    check(indexed_clip.access_units.size() == regular.access_units.size() && !indexed_clip.access_units[1].is_key,
          "a picture that depends on others is not a key picture, though the random access index lists it");
}

void test_edit_lists()
{
    imported_clip plain;
    require_read(make_h264_track(), plain, "an H.264 track without an edit list");
    // The track's pictures show from 40 to 240 in its units.
    for(const auto& [edits, what] : {std::pair<std::vector<test_edit>, std::string>{{{200, 40}}, "an edit that starts at the first picture"},
                                     {{{100, -1}, {200, 40}}, "an empty edit before one that selects every picture"},
                                     {{{0, 40}}, "an edit that runs to the end of the media"}})
    {
        imported_clip clip;
        require_read(make_edited_h264_track(edits), clip, what);
        check(clip.access_units == plain.access_units && clip.duration_us == plain.duration_us,
              what + " leaves the pictures and their times as they are");
    }

    // In decode order the pictures show at 40, 160, 80, 120 and 200; the first and last are key pictures.
    const auto shifted = [&](std::int64_t by_us)
    {
        auto units = plain.access_units;
        for(auto& unit : units)
        {
            unit.pts_us += by_us;
        }
        return units;
    };

    imported_clip trimmed_start;
    require_read(make_edited_h264_track({{160, 80}}), trimmed_start, "an edit list that hides the first picture");
    auto expected = shifted(-40000);
    expected[0].pts_us -= 1;
    check(trimmed_start.access_units == expected && trimmed_start.data == plain.data,
          "the hidden first picture stays, as the key picture the others decode from, timed before the start");
    check(trimmed_start.duration_us == 160000 && get_video_frame_count(trimmed_start) == 4,
          "the clip lasts the edit, four pictures");

    imported_clip trimmed_end;
    require_read(make_edited_h264_track({{120, 40}}), trimmed_end, "an edit list that hides the last pictures");
    require(trimmed_end.access_units.size() == 4, "the last picture in decode order, needed by none shown, is left out");
    expected.assign(plain.access_units.begin(), plain.access_units.begin() + 4);
    expected[1].pts_us += 1;
    check(trimmed_end.access_units == expected,
          "the picture shown at 160, which the one at 80 refers to, stays, timed past the end, where the clock stops");
    check(trimmed_end.duration_us == 120000 && get_video_frame_count(trimmed_end) == 3,
          "the clip lasts the edit, three pictures");
    check(trimmed_end.data.size() == get_video_picture_bytes(trimmed_end), "the data ends with the last picture kept");

    imported_clip partial;
    require_read(make_edited_h264_track({{150, 60}}), partial, "an edit list that starts halfway through the first picture");
    expected = shifted(-20000);
    expected[0].pts_us = 0;
    check(partial.access_units == expected && partial.duration_us == 150000 && get_video_frame_count(partial) == 5,
          "a picture shown when the edit starts shows from 0");

    imported_clip second_key;
    require_read(make_edited_h264_track({{40, 200}}), second_key, "an edit list that shows the last picture alone");
    require(second_key.access_units.size() == 1, "decoding starts at the key picture shown, the only one kept");
    check(second_key.access_units[0] == video_access_unit{0, plain.access_units[4].size, 0, true} &&
              second_key.data == get_unit_bytes(plain, 4) && second_key.duration_us == 40000,
          "it shows from 0, its bytes the clip's data");

    video_clip described;
    std::string error;
    const auto described_file = make_mp4(make_edited_h264_track({{160, 80}}));
    require(importer::read_mp4_video_description(described_file.data(), described_file.size(), described, error),
            "a trimmed track's description reads: " + error);
    check(described.duration_us == 160000, "a browser build's clip lasts the edit as well");

    // In decode order these show at 40, 80, 160, 120 and 200: the key picture shown at 160 is an open group's, and the
    // picture shown at 120 after it in decode order refers to the group before.
    auto open_group = make_h264_track();
    open_group.samples = {
        {make_h264_picture(5, 0), 40, 40, true},
        {make_h264_picture(1, 1), 40, 40, false},
        {make_h264_picture(1, 2), 40, 80, true},
        {make_h264_picture(1, 3), 40, 0, false},
        {make_h264_picture(1, 4), 40, 40, false},
    };
    open_group.chunk_sizes = {};
    open_group.edits = {{120, 120}};
    imported_clip leading;
    require_read(open_group, leading, "an edit list that starts at a leading picture of an open group of pictures");
    require(leading.access_units.size() == 5,
            "the cut starts at the group before, not at the key picture shown after the edit's first picture");
    check(leading.access_units[0].pts_us == -80001 && leading.access_units[1].pts_us == -40001 &&
              leading.access_units[3].pts_us == 0 && get_video_frame_count(leading) == 3,
          "the group before is decoded, not shown, and the leading picture shows first");

    check_refused(make_mp4(make_edited_h264_track({{100, 500}})),
                  "shows none of its pictures",
                  "an edit list past the last picture");
    check_refused(make_mp4(make_edited_h264_track({{400, 40, 0x00008000}})),
                  "repeats or retimes",
                  "an edit list that plays at half speed");
    check_refused(make_mp4(make_edited_h264_track({{200, 40}, {200, 40}})),
                  "repeats or retimes",
                  "an edit list that plays the pictures twice");
}

void test_box_past_the_end()
{
    imported_clip plain;
    require_read(make_h264_track(), plain, "an H.264 file");
    // A fragmented file, then a box that claims a megabyte though the file ends a fragment's worth of bytes into it:
    // read as boxes, those bytes would add a fragment whose pictures lie past the end.
    byte_vector oversized;
    put_uint(oversized, 1 << 20, 4);
    put_type(oversized, "free");
    append(oversized, make_moof(make_h264_track(), 0));
    const auto file = concat({make_fragmented_mp4(make_h264_track()), oversized});
    imported_clip clip;
    std::string error;
    const bool is_read = read_mp4(file, clip, error);
    require(is_read, "a file that ends inside a box reads: " + error);
    check(clip.access_units == plain.access_units, "the bytes inside a box that runs past the end are not read as boxes");
}

void test_large_size_first_box()
{
    // The same file with its ftyp in a box of a 64-bit size and of the same length: the compatible brands make room
    // for the longer header.
    const auto plain_file = make_mp4(make_h264_track());
    const auto ftyp = make_ftyp();
    const std::ptrdiff_t brands_offset = 16;
    byte_vector file;
    put_uint(file, 1, 4);
    put_type(file, "ftyp");
    put_uint(file, ftyp.size(), 8);
    file.insert(file.end(), ftyp.begin() + 8, ftyp.begin() + brands_offset);
    require(file.size() == ftyp.size(), "the 64-bit size ftyp keeps the file's length");
    file.insert(file.end(), plain_file.begin() + std::ptrdiff_t(ftyp.size()), plain_file.end());

    imported_clip plain;
    std::string error;
    require(read_mp4(plain_file, plain, error), "the plain file reads: " + error);
    imported_clip large_size;
    check(read_mp4(file, large_size, error) && large_size.access_units == plain.access_units,
          "a first box with a 64-bit size reads: " + error);
}

void test_refusals()
{
    check_refused({'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'}, "not an ISO base media file", "a text file");
    const auto plain_file = make_mp4(make_h264_track());
    auto overlong = plain_file;
    overlong[0] = 0x7f;
    check_refused(overlong, "not an ISO base media file", "a file whose first box claims more bytes than it holds");
    auto untyped = plain_file;
    untyped[4] = 0x01;
    check_refused(untyped, "not an ISO base media file", "a file whose first box has no type");

    auto audio = make_h264_track();
    audio.handler = "soun";
    audio.entry_type = "mp4a";
    check_refused(make_mp4(audio), "no video track", "a file with only a sound track");

    auto other_codec = make_h264_track();
    other_codec.entry_type = "mp4v";
    check_refused(make_mp4(other_codec), "(mp4v)", "an MPEG-4 Part 2 track");

    auto outside = make_h264_track();
    outside.offset_bias = 1000000;
    check_refused(make_mp4(outside), "outside the file", "a picture past the end of the file");

    auto no_key = make_h264_track();
    no_key.samples[0].is_key = false;
    check_refused(make_mp4(no_key), "key picture", "a track that does not start with a key picture");

    auto no_config = make_h264_track();
    no_config.config_box.clear();
    check_refused(make_mp4(no_config), "H.264 configuration", "an H.264 track without avcC");

    auto cut = make_mp4(make_h264_track());
    cut.resize(cut.size() - 4);
    check_refused(cut, "outside the file", "a file cut short");

    auto elsewhere = make_h264_track();
    elsewhere.media_file = "media.mov";
    check_refused(make_mp4(elsewhere), "in another file", "a track whose pictures are in another file");

    auto empty_picture = make_h264_track();
    empty_picture.samples[1].data.clear();
    check_refused(make_mp4(empty_picture), "is empty", "a track with an empty picture");

    auto monochrome = make_h264_track();
    monochrome.config_box = make_avcc(100, true, {}, make_h264_sps({.profile = 100, .chroma_format_idc = 0}));
    check_refused(make_mp4(monochrome), "monochrome", "a monochrome H.264 track");

    test_track vp9_inter_first;
    vp9_inter_first.entry_type = "vp09";
    vp9_inter_first.samples = {{VP9_INTER_FRAME, 30, 0, true}};
    check_refused(make_mp4(vp9_inter_first), "not a readable key frame", "a VP9 track whose first picture is no key frame");
}

auto read_format(video_codec codec, const byte_vector& headers, video_clip& clip, std::string& error) -> bool
{
    clip.codec = codec;
    return importer::read_video_stream_format(headers.data(), headers.size(), clip, error);
}

/// A VP9 superframe of @p frames: the frames back to back, then the index of their sizes, one byte each.
auto make_vp9_superframe(std::initializer_list<byte_vector> frames) -> byte_vector
{
    const auto marker = std::uint8_t(0xc0 | (frames.size() - 1));
    byte_vector superframe;
    byte_vector index = {marker};
    for(const auto& frame : frames)
    {
        append(superframe, frame);
        index.push_back(std::uint8_t(frame.size()));
    }
    index.push_back(marker);
    append(superframe, index);
    return superframe;
}

void test_stream_headers()
{
    video_clip format;
    std::string error;
    const auto high = make_h264_sps({.profile = 100, .width = 1920, .height = 1080});
    require(read_format(video_codec::h264, make_annex_b({high, H264_PPS}), format, error),
            "an H.264 High sequence parameter set reads: " + error);
    check(format.coded_width == 1920 && format.coded_height == 1088,
          "H.264 codes whole macroblocks: 1080 rows are coded as 1088");
    check(format.bit_depth == 8 && format.chroma == video_chroma::yuv420, "with its bit depth and chroma");

    // Four-byte start codes, the picture parameter set first.
    byte_vector four_byte_codes = {0, 0, 0, 1};
    append(four_byte_codes, H264_PPS);
    append(four_byte_codes, {0, 0, 0, 1});
    append(four_byte_codes, make_h264_sps({.profile = 110, .bit_depth = 10}));
    require(read_format(video_codec::h264, four_byte_codes, format, error), "four-byte start codes read: " + error);
    check(format.bit_depth == 10, "the first sequence parameter set is found after another unit");

    check(!read_format(video_codec::h264, make_annex_b({H264_PPS}), format, error), "no sequence parameter set fails");
    check_eq(error, std::string("the video track holds no H.264 sequence parameter set"), "and says so");
    check(!read_format(video_codec::h264,
                       make_annex_b({make_h264_sps({.profile = 100, .chroma_format_idc = 0})}),
                       format,
                       error),
          "a monochrome H.264 stream is refused");
    check_eq(error, std::string("the video track is monochrome, which no GPU video decoder takes"), "and says why");

    const auto full = make_h265_sps({.profile = 4, .bit_depth = 12, .chroma_format_idc = 3, .width = 128, .height = 72});
    require(read_format(video_codec::h265, make_annex_b({full}), format, error), "an H.265 4:4:4 SPS reads: " + error);
    check(format.chroma == video_chroma::yuv444 && format.bit_depth == 12, "H.265 4:4:4 at 12 bits");
    check(format.coded_width == 128 && format.coded_height == 72, "the H.265 coded size");
    check(!read_format(video_codec::h265, make_annex_b({make_h265_sps({.chroma_format_idc = 0})}), format, error),
          "a monochrome H.265 stream is refused");

    require(read_format(video_codec::av1, make_av1_sequence_header({.profile = 1}), format, error),
            "an AV1 High sequence header reads: " + error);
    check(format.chroma == video_chroma::yuv444 && format.bit_depth == 8, "AV1 High is 4:4:4");
    require(read_format(video_codec::av1, make_av1_sequence_header({.profile = 2, .bit_depth = 10}), format, error),
            "an AV1 Professional sequence header reads: " + error);
    check(format.chroma == video_chroma::yuv422 && format.bit_depth == 10, "AV1 Professional at 10 bits is 4:2:2");
    auto cut_header = make_av1_sequence_header({});
    cut_header.resize(cut_header.size() - 2);
    check(!read_format(video_codec::av1, cut_header, format, error), "a cut AV1 sequence header is refused");

    const auto vp9_444 = make_vp9_key_frame({.profile = 1, .subsampling_x = false, .subsampling_y = false});
    require(read_format(video_codec::vp9, vp9_444, format, error), "a VP9 profile 1 key frame reads: " + error);
    check(format.chroma == video_chroma::yuv444 && format.bit_depth == 8, "VP9 profile 1 says its sampling");
    const auto vp9_422 = make_vp9_key_frame({.profile = 3, .bit_depth = 12, .subsampling_y = false});
    require(read_format(video_codec::vp9, vp9_422, format, error), "a VP9 profile 3 key frame reads: " + error);
    check(format.chroma == video_chroma::yuv422 && format.bit_depth == 12, "VP9 profile 3 at 12 bits, 4:2:2");
    const auto vp9_440 = make_vp9_key_frame({.profile = 1, .subsampling_x = false, .subsampling_y = true});
    check(!read_format(video_codec::vp9, vp9_440, format, error), "a VP9 4:4:0 stream is refused");
    check_eq(error,
             std::string("the video track's chroma is sampled 4:4:0, which no GPU video decoder takes"),
             "and says why");
    const auto superframe = make_vp9_superframe({make_vp9_key_frame({}), make_vp9_key_frame({.width = 128, .height = 64})});
    require(read_format(video_codec::vp9, superframe, format, error), "a VP9 superframe reads: " + error);
    check(format.coded_width == 128 && format.coded_height == 64, "a superframe is coded at its largest frame's size");
}

/// A sound track whose sample entry is H.264. l-smash reads an entry as the kind its track's handler names.
auto make_sound_track_with_video_entry() -> test_track
{
    auto track = make_h264_track();
    track.handler = "soun";
    return track;
}

/// A video track whose sample entry is AAC.
auto make_video_track_with_sound_entry() -> test_track
{
    auto track = make_h264_track();
    track.entry_type = "mp4a";
    return track;
}

/// Tracks whose handler, media header and sample entry disagree are refused, and the entry is neither read nor freed
/// as the other kind.
void test_contradictory_tracks()
{
    check_refused(make_mp4(make_sound_track_with_video_entry()), "no video track", "a sound track whose entry is H.264");
    check_refused(make_mp4(make_video_track_with_sound_entry()), "(mp4a)", "a video track whose entry is AAC");
    auto sound_header = make_h264_track();
    sound_header.media_header = "smhd";
    check_refused(make_mp4(sound_header), "sample description is damaged", "a video track with a sound media header");
}

/// One read's outcome.
struct read_result
{
    bool is_read{};
    std::string error;
    imported_clip clip;
};

auto read_file(const byte_vector& file) -> read_result
{
    read_result result;
    result.is_read = read_mp4(file, result.clip, result.error);
    return result;
}

auto is_same_read(const read_result& a, const read_result& b) -> bool
{
    return a.is_read == b.is_read && a.error == b.error && a.clip.parameter_sets == b.clip.parameter_sets &&
           a.clip.data == b.clip.data && a.clip.access_units == b.clip.access_units;
}

/// Several threads read files that read and files that are refused, all starting together, so that l-smash fills its
/// lookup tables while they use them: every read gives what the same read gives alone. The case runs before any other
/// of the suite, so the tables are still empty when the threads start.
void test_parallel_reads()
{
    constexpr std::size_t THREADS = 8;
    constexpr std::size_t ROUNDS = 4;
    const std::vector<byte_vector> files = {make_mp4(make_h264_track()),
                                            make_fragmented_mp4(make_h264_track()),
                                            make_fragmented_mp4(make_h264_track(), 2),
                                            make_mp4(make_sound_track_with_video_entry()),
                                            make_mp4(make_video_track_with_sound_entry())};
    std::vector<std::vector<read_result>> results(THREADS);
    std::atomic<bool> is_started{false};
    std::vector<std::thread> threads;
    for(std::size_t t = 0; t < THREADS; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                while(!is_started.load())
                {
                    std::this_thread::yield();
                }
                for(std::size_t i = 0; i < ROUNDS * files.size(); ++i)
                {
                    results[t].push_back(read_file(files[(t + i) % files.size()]));
                }
            });
    }
    is_started = true;
    for(auto& thread : threads)
    {
        thread.join();
    }
    std::vector<read_result> alone;
    for(const auto& file : files)
    {
        alone.push_back(read_file(file));
    }
    std::size_t different = 0;
    for(std::size_t t = 0; t < THREADS; ++t)
    {
        for(std::size_t i = 0; i < results[t].size(); ++i)
        {
            different += is_same_read(results[t][i], alone[(t + i) % files.size()]) ? 0 : 1;
        }
    }
    check(alone[0].is_read && alone[1].is_read && !alone[3].is_read, "the files read and are refused as alone");
    check_eq(different, std::size_t(0), "reads made at the same time that differ from the same read made alone");
}

/// The bytes of @p file; empty when it cannot be read.
auto read_file_bytes(const fs::path& file) -> byte_vector
{
    std::ifstream in(file, std::ios::binary);
    return fs::read_stream(in);
}

void test_compiled_file_round_trip()
{
    imported_clip clip;
    require_read(make_h264_track(), clip, "an H.264 track");
    const auto path = (get_temp_folder() / "clip.mp4.asset").string();
    require(save_to_file_bin(path, clip), "the compiled clip is written");
    video_clip loaded;
    require(load_from_file_bin(path, loaded), "the compiled clip reads back");
    check(loaded.codec == clip.codec && loaded.width == clip.width && loaded.height == clip.height,
          "the codec and size round-trip");
    check(loaded.bit_depth == clip.bit_depth && loaded.chroma == clip.chroma, "the format round-trips");
    check(loaded.duration_us == clip.duration_us, "the duration round-trips");
    check(loaded.parameter_sets == clip.parameter_sets, "the parameter sets round-trip");
    check(loaded.access_units == clip.access_units, "each picture's place, time and key flag round-trip");
    check(!loaded.holds_source_file, "a clip of pictures round-trips as one");
    check(loaded.data_file == path + ".video",
          "a loaded clip leaves its pictures in the data file beside it, which it names");
    check(get_video_picture_bytes(loaded) == clip.data.size(), "its table says how many bytes its pictures take");
}

void test_damaged_compiled_file()
{
    imported_clip clip;
    require_read(make_h264_track(), clip, "an H.264 track");
    require(clip.access_units.size() > 1, "the track has more than one picture");
    clip.access_units[1].offset += 1;
    const std::string key = "app:/data/video_clip_import_damaged.mp4";
    const fs::path compiled = asset_reader::resolve_compiled_path<video_clip>(key);
    fs::error_code ec;
    fs::create_directories(compiled.parent_path(), ec);
    require(save_to_file_bin(compiled.string(), clip), "the damaged compiled clip is written");

    auto& am = engine::context().get_cached<asset_manager>();
    const auto handle = am.get_asset<video_clip>(key);
    auto load = engine::context().get_cached<asset_loader>().prepare(handle, asset_load_strategy::all);
    load->wait();
    check(load->get_state() == asset_load_state::failed, "a compiled clip whose pictures lie outside its stream fails");
    am.unload_asset<video_clip>(key);
}

/// Writes @p bytes to @p file, its folders made first.
void write_bytes(const fs::path& file, const byte_vector& bytes)
{
    fs::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

void test_browser_clips()
{
    namespace ac = asset_compiler;
    const byte_vector file = make_mp4(make_h264_track());
    const std::string key = "app:/data/video_clip_import_browser/clip.mp4";
    write_bytes(fs::resolve_protocol(key), file);
    const fs::path web_file = get_temp_folder() / "browser" / "clip.mp4.asset";
    require(ac::compile_video_clip(key, web_file, target_platform::web), "a clip compiles for the browser");
    video_clip web;
    require(load_from_file_bin(web_file.string(), web), "and its compiled file loads");
    check(is_browser_video_clip(web) && read_file_bytes(web.data_file) == file,
          "a browser's clip has the source file whole as its data file");
    check(web.access_units.empty() && web.parameter_sets.empty(), "and no pictures");
    check(web.codec == video_codec::h264 && web.width == TRACK_WIDTH && web.height == TRACK_HEIGHT && web.duration_us > 0,
          "with the track's description");
    check(get_video_clip_problem(web).empty(), "which loads as a playable clip");
    check(ac::is_video_clip_compiled_for(key, web_file, target_platform::web) &&
              !ac::is_video_clip_compiled_for(key, web_file, target_platform::desktop),
          "its manifest says it is the browser's");

    const fs::path editor_file = asset_reader::resolve_compiled_path<video_clip>(key);
    require(ac::compile_video_clip(key, editor_file, target_platform::desktop), "the clip compiles for the GPU's decoder");
    video_clip desktop;
    require(load_from_file_bin(editor_file.string(), desktop), "and that file loads");
    check(!is_browser_video_clip(desktop) && !desktop.access_units.empty(), "with pictures and no source file");
    imported_clip read_clip;
    require_read(make_h264_track(), read_clip, "the same track");
    check(read_file_bytes(desktop.data_file) == read_clip.data, "the data file holds the pictures, back to back");
    fs::error_code size_error;
    check(fs::file_size(editor_file, size_error) < read_clip.data.size() + 1024,
          "the compiled file holds the pictures' table, not the pictures");
    check(desktop.duration_us == web.duration_us, "both forms give the track the same duration");
    check(ac::is_video_clip_compiled_for(key, editor_file, target_platform::desktop) &&
              !ac::is_video_clip_compiled_for(key, editor_file, target_platform::web),
          "and a manifest that says so");

    const fs::path project = get_temp_folder() / "project";
    asset_database::database_t database;
    asset_database::meta entry;
    entry.location = key;
    entry.meta.uid = hpp::uuid::from_string("60000000-0000-4000-8000-000000000001").value();
    database.emplace(entry.meta.uid, entry);
    deploy_settings params;
    params.profile = "Web";
    params.deploy_target = target_platform::web;
    const auto web_variants = deployment::get_profile_video_folder(project, "Web", "app");
    auto report = deployment::cook_video_variants(deployment::make_video_cook_plan(project, params, database, {}));
    check(report.failed.empty() && report.variants == 1 && report.compiled == 1,
          "a browser profile cooks a variant per clip");
    const fs::path web_variant = web_variants / "video_clip_import_browser" / "clip.mp4.asset";
    check(ac::is_video_clip_compiled_for(key, web_variant, target_platform::web),
          "laid out as the compiled folder");
    check(read_file_bytes(get_video_data_file(web_variant.string())) == file,
          "its data file, the source file, kept beside it in the cache");
    report = deployment::cook_video_variants(deployment::make_video_cook_plan(project, params, database, {}));
    check(report.variants == 1 && report.compiled == 0, "a current variant is reused");
    fs::error_code remove_error;
    fs::remove(get_video_data_file(web_variant.string()), remove_error);
    check(!ac::is_video_clip_compiled_for(key, web_variant, target_platform::web), "a variant without its data is not current");
    report = deployment::cook_video_variants(deployment::make_video_cook_plan(project, params, database, {}));
    check(report.compiled == 1 && read_file_bytes(get_video_data_file(web_variant.string())) == file,
          "and is compiled again");

    params.profile = "Desktop";
    params.deploy_target = target_platform::desktop;
    report = deployment::cook_video_variants(deployment::make_video_cook_plan(project, params, database, {}));
    check(report.failed.empty() && report.variants == 0 && report.compiled == 0,
          "a desktop profile ships the editor's current clip, cooking none");

    fs::error_code ec;
    fs::remove_all(fs::resolve_protocol("app:/data/video_clip_import_browser"), ec);
    fs::remove_all(editor_file.parent_path(), ec);
}

void test_asset_type()
{
    check(ex::is_format<video_clip>(".mp4") && ex::is_format<video_clip>(".mov") && ex::is_format<video_clip>(".m4v"),
          "MP4, MOV and M4V files are Video Clips");
    check(!ex::is_format<video_clip>(".mp3"), "an MP3 file is not a Video Clip");
    check(ex::is_known_format(".MP4"), "an MP4 file is a known format in any case");
    check_eq(ex::get_type(".mp4"), "Video Clip", "a Video Clip's type name");
    check(ex::get_format_version(".mp4") == ex::get_format_version<video_clip>(), "the format version reaches by extension");
    check(get_video_frame_rate(video_clip{}) == 0.0, "a clip with no duration has no frame rate");
}

void run_video_clip_import_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_parallel_reads());
    RUN_CASE(test_h264());
    RUN_CASE(test_stream_headers());
    RUN_CASE(test_h264_high_profile());
    RUN_CASE(test_h265());
    RUN_CASE(test_in_band_parameter_sets());
    RUN_CASE(test_av1());
    RUN_CASE(test_vp9());
    RUN_CASE(test_table_variants());
    RUN_CASE(test_fragmented());
    RUN_CASE(test_edit_lists());
    RUN_CASE(test_box_past_the_end());
    RUN_CASE(test_large_size_first_box());
    RUN_CASE(test_refusals());
    RUN_CASE(test_contradictory_tracks());
    RUN_CASE(test_compiled_file_round_trip());
    RUN_CASE(test_damaged_compiled_file());
    RUN_CASE(test_asset_type());
    RUN_CASE(test_browser_clips());
    fs::error_code ec;
    fs::remove_all(get_temp_folder(), ec);
}

} // namespace

REGISTER_TEST_SUITE("video clip import", run_video_clip_import_suite)
