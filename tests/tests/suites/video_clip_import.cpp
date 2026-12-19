/*
 * Validation suite for importing Video Clips.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "video clip import"
 *
 * The asset compiler reads the first video track of an MP4 or MOV file into a Video Clip, which the GPU's decoder
 * plays: a game never parses a container. This pins, on MP4 files built in memory:
 *   - H.264 (avc1): the codec, size, Annex B parameter sets, pictures in decode order with times from the first
 *     picture shown, key pictures from the sync table, the duration, and the bit depth and chroma of a High profile;
 *   - H.265 (hvc1): the parameter sets in video, sequence, picture order whatever order the box keeps;
 *   - parameter sets carried in the first picture (avc3);
 *   - AV1 (av01): the bit depth and chroma of av1C, its sequence header OBU, pictures as stored;
 *   - VP9 (vp09): vpcC's bit depth and chroma, the first key frame as what the decoder starts from;
 *   - 64-bit chunk offsets, compact sizes, chunks of several pictures, no sync table, signed composition offsets;
 *   - a fragmented file: its pictures read as the same pictures in sample tables do;
 *   - edit lists: one that only moves the start reads, one that trims pictures is refused;
 *   - a box that claims more bytes than the file holds ends the file: what it holds is not read as boxes;
 *   - refusals with a reason: not an MP4, no video track, another codec, a picture outside the file, a track that
 *     does not start with a key picture, an H.264 track without its configuration;
 *   - the compiled file round-trips, a damaged one does not load, and the asset type knows its formats;
 *   - a browser build's clip holds the source file and no pictures, its manifest records the platform, and the
 *     deploy cooks one per clip for a browser profile and none for another.
 * Everything is generated in memory or in a temp folder; no GPU is needed.
 */

#include "../tests.h"

#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/importers/video/mp4_reader.h>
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

const byte_vector H264_SPS = {0x67, 0x64, 0x00, 0x1f, 0xac};
const byte_vector H264_PPS = {0x68, 0xee, 0x3c, 0x80};

auto make_avcc(std::uint8_t profile, bool has_sets, const byte_vector& extension = {}) -> byte_vector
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
        put_uint(avcc, H264_SPS.size(), 2);
        append(avcc, H264_SPS);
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

auto read(const test_track& track, video_clip& clip, std::string& error) -> bool
{
    const auto file = make_mp4(track);
    return importer::read_mp4_video(file.data(), file.size(), clip, error);
}

/// Reads the track's file and ends the case when it does not read, naming the reason.
void require_read(const test_track& track, video_clip& clip, const std::string& what)
{
    std::string error;
    const bool is_read = read(track, clip, error);
    require(is_read, what + " reads: " + error);
}

auto get_unit_bytes(const video_clip& clip, std::size_t index) -> byte_vector
{
    const auto& unit = clip.access_units[index];
    return byte_vector(clip.bitstream.begin() + std::ptrdiff_t(unit.offset),
                       clip.bitstream.begin() + std::ptrdiff_t(unit.offset + unit.size));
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
    video_clip clip;
    require_read(make_h264_track(), clip, "an H.264 track");
    check(clip.codec == video_codec::h264, "the codec is H.264");
    check(clip.width == 64 && clip.height == 32, "the size comes from the sample entry");
    check(clip.bit_depth == 8 && clip.chroma == video_chroma::yuv420, "a Main profile track is 8-bit 4:2:0");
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
    // chroma_format_idc 2 (4:2:2), bit depth 10 for luma and chroma, no SPS extensions.
    track.config_box = make_avcc(110, true, {0xfe, 0xfa, 0xfa, 0x00});
    video_clip clip;
    require_read(track, clip, "a High 4:2:2 track");
    check(clip.bit_depth == 10, "the avcC extension gives the bit depth");
    check(clip.chroma == video_chroma::yuv422, "the avcC extension gives the chroma sampling");

    // High 4:4:4 Predictive: chroma_format_idc 3, 8 bits.
    track.config_box = make_avcc(244, true, {0xff, 0xf8, 0xf8, 0x00});
    video_clip predictive;
    require_read(track, predictive, "a High 4:4:4 Predictive track");
    check(predictive.chroma == video_chroma::yuv444 && predictive.bit_depth == 8,
          "every profile but Baseline, Main and Extended has the avcC extension");
}

void test_h265()
{
    const byte_vector vps = {0x40, 0x01, 0x0c};
    const byte_vector sps = {0x42, 0x01, 0x01};
    const byte_vector pps = {0x44, 0x01, 0xc1};
    byte_vector hvcc(22, 0);
    hvcc[0] = 1;
    hvcc[16] = 0xfc | 1;
    hvcc[17] = 0xf8 | 2;
    hvcc[18] = 0xf8 | 2;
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
    video_clip clip;
    require_read(track, clip, "an H.265 track");
    check(clip.codec == video_codec::h265, "the codec is H.265");
    check(clip.parameter_sets == make_annex_b({vps, sps, pps}), "the parameter sets are VPS, SPS, PPS");
    check(clip.bit_depth == 10, "hvcC gives the bit depth");
    check(clip.chroma == video_chroma::yuv420, "hvcC gives the chroma sampling");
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
    video_clip clip;
    require_read(track, clip, "an avc3 track");
    check(clip.parameter_sets == make_annex_b({H264_SPS, H264_PPS}), "the first picture's parameter sets are taken");
    check(get_unit_bytes(clip, 0) == make_annex_b({H264_SPS, H264_PPS, {0x65, 0xaa, 0}}),
          "the first picture keeps its own parameter sets");
}

void test_av1()
{
    // A sequence header OBU (type 1, with a size) and a frame OBU (type 6).
    const byte_vector sequence_header = {0x0a, 0x03, 0x00, 0x00, 0x00};
    const byte_vector frame = {0x32, 0x02, 0x10, 0x20};
    // high_bitdepth set, subsampling x and y set: 10-bit 4:2:0.
    byte_vector av1c = {0x81, 0x00, 0x4c, 0x00};
    append(av1c, sequence_header);
    test_track track;
    track.entry_type = "av01";
    track.config_box = make_box("av1C", av1c);
    track.samples = {{concat({sequence_header, frame}), 20, 0, true}, {frame, 20, 0, false}};
    video_clip clip;
    require_read(track, clip, "an AV1 track");
    check(clip.codec == video_codec::av1, "the codec is AV1");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv420, "av1C gives 10-bit 4:2:0");
    check(clip.parameter_sets == sequence_header, "the sequence header OBU is what the decoder starts from");
    check(get_unit_bytes(clip, 1) == frame, "AV1 pictures are stored as they are");

    // Without configuration OBUs, the first picture's sequence header is taken.
    track.config_box = make_box("av1C", {0x81, 0x00, 0x0c, 0x00});
    require_read(track, clip, "an AV1 track with an empty av1C");
    check(clip.parameter_sets == sequence_header, "the first picture's sequence header is taken");
    check(clip.bit_depth == 8, "an 8-bit av1C gives 8 bits");
}

void test_vp9()
{
    const byte_vector key_frame = {0x82, 0x49, 0x83, 0x42, 0x00};
    const byte_vector inter_frame = {0x86, 0x00};
    // Version 1: profile 2, level 10, bit depth 10, chroma 4:4:4 (3), limited range.
    const byte_vector vpcc = {0x02, 0x0a, 0xa6, 0x01, 0x01, 0x01, 0x00, 0x00};
    test_track track;
    track.entry_type = "vp09";
    track.config_box = make_full_box("vpcC", 1, vpcc);
    track.samples = {{key_frame, 30, 0, true}, {inter_frame, 30, 0, false}};
    video_clip clip;
    require_read(track, clip, "a VP9 track");
    check(clip.codec == video_codec::vp9, "the codec is VP9");
    check(clip.bit_depth == 10 && clip.chroma == video_chroma::yuv444, "vpcC gives the bit depth and chroma");
    check(clip.parameter_sets == key_frame, "the first key frame is what the decoder starts from");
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
    video_clip clip;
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
    video_clip regular;
    require_read(make_h264_track(), regular, "an H.264 file with sample tables");
    const auto file = make_fragmented_mp4(make_h264_track());
    video_clip fragmented;
    std::string error;
    const bool is_read = importer::read_mp4_video(file.data(), file.size(), fragmented, error);
    require(is_read, "a fragmented H.264 file reads: " + error);
    check(fragmented.access_units == regular.access_units, "a fragment's pictures keep their times and key flags");
    check(fragmented.bitstream == regular.bitstream, "a fragment's pictures keep their bytes");
    check(fragmented.duration_us == regular.duration_us && fragmented.parameter_sets == regular.parameter_sets,
          "a fragmented file has the duration and parameter sets of the same pictures in sample tables");

    const auto indexed = make_fragmented_mp4(make_h264_track(), 2);
    video_clip indexed_clip;
    const bool is_indexed_read = importer::read_mp4_video(indexed.data(), indexed.size(), indexed_clip, error);
    require(is_indexed_read, "a fragmented file with a random access index reads: " + error);
    check(indexed_clip.access_units.size() == regular.access_units.size() && !indexed_clip.access_units[1].is_key,
          "a picture that depends on others is not a key picture, though the random access index lists it");
}

void check_refused(const byte_vector& file, const std::string& expected, const std::string& what)
{
    video_clip clip;
    std::string error;
    check(!importer::read_mp4_video(file.data(), file.size(), clip, error), what + " is refused");
    check(error.find(expected) != std::string::npos, what + " says why (\"" + error + "\")");
}

void test_edit_lists()
{
    video_clip plain;
    require_read(make_h264_track(), plain, "an H.264 track without an edit list");
    // The track's pictures show from 40 to 240 in its units.
    for(const auto& [edits, what] : {std::pair<std::vector<test_edit>, std::string>{{{200, 40}}, "an edit that starts at the first picture"},
                                     {{{100, -1}, {200, 40}}, "an empty edit before one that selects every picture"},
                                     {{{0, 40}}, "an edit that runs to the end of the media"}})
    {
        auto track = make_h264_track();
        track.edits = edits;
        video_clip clip;
        require_read(track, clip, what);
        check(clip.access_units == plain.access_units && clip.duration_us == plain.duration_us,
              what + " leaves the pictures and their times as they are");
    }

    auto trimmed_start = make_h264_track();
    trimmed_start.edits = {{160, 80}};
    check_refused(make_mp4(trimmed_start), "edit list", "an edit list that cuts the first picture");
    auto trimmed_end = make_h264_track();
    trimmed_end.edits = {{120, 40}};
    check_refused(make_mp4(trimmed_end), "edit list", "an edit list that cuts the last pictures");
    auto slowed = make_h264_track();
    slowed.edits = {{400, 40, 0x00008000}};
    check_refused(make_mp4(slowed), "edit list", "an edit list that plays at half speed");
}

void test_box_past_the_end()
{
    video_clip plain;
    require_read(make_h264_track(), plain, "an H.264 file");
    // A fragmented file, then a box that claims a megabyte though the file ends a fragment's worth of bytes into it:
    // read as boxes, those bytes would add a fragment whose pictures lie past the end.
    byte_vector oversized;
    put_uint(oversized, 1 << 20, 4);
    put_type(oversized, "free");
    append(oversized, make_moof(make_h264_track(), 0));
    const auto file = concat({make_fragmented_mp4(make_h264_track()), oversized});
    video_clip clip;
    std::string error;
    const bool is_read = importer::read_mp4_video(file.data(), file.size(), clip, error);
    require(is_read, "a file that ends inside a box reads: " + error);
    check(clip.access_units == plain.access_units, "the bytes inside a box that runs past the end are not read as boxes");
}

void test_refusals()
{
    check_refused({'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'}, "not an ISO base media file", "a text file");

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
    video_clip clip;
};

auto read_file(const byte_vector& file) -> read_result
{
    read_result result;
    result.is_read = importer::read_mp4_video(file.data(), file.size(), result.clip, result.error);
    return result;
}

auto is_same_read(const read_result& a, const read_result& b) -> bool
{
    return a.is_read == b.is_read && a.error == b.error && a.clip.parameter_sets == b.clip.parameter_sets &&
           a.clip.bitstream == b.clip.bitstream && a.clip.access_units == b.clip.access_units;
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

void test_compiled_file_round_trip()
{
    video_clip clip;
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
    check(loaded.bitstream == clip.bitstream, "the bitstream round-trips");
    check(loaded.access_units == clip.access_units, "each picture's place, time and key flag round-trip");
}

void test_damaged_compiled_file()
{
    video_clip clip;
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
    check(web.container == file && is_browser_video_clip(web), "a browser's clip holds the source file whole");
    check(web.access_units.empty() && web.bitstream.empty() && web.parameter_sets.empty(), "and no pictures");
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
    check(ac::is_video_clip_compiled_for(key, web_variants / "video_clip_import_browser" / "clip.mp4.asset", target_platform::web),
          "laid out as the compiled folder, holding the source file");
    report = deployment::cook_video_variants(deployment::make_video_cook_plan(project, params, database, {}));
    check(report.variants == 1 && report.compiled == 0, "a current variant is reused");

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
    RUN_CASE(test_h264_high_profile());
    RUN_CASE(test_h265());
    RUN_CASE(test_in_band_parameter_sets());
    RUN_CASE(test_av1());
    RUN_CASE(test_vp9());
    RUN_CASE(test_table_variants());
    RUN_CASE(test_fragmented());
    RUN_CASE(test_edit_lists());
    RUN_CASE(test_box_past_the_end());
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
