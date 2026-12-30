/*
 * Validation suite for playing Video Clips.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "video playback"
 *
 * A video_stream plays a clip through the GPU's video decoder: each update hands the decoder the pictures the clock
 * comes within a second of, in one batch, then the time to show. This pins what needs no GPU:
 *   - the clock: paused at the start, real time times the speed while playing, a pause on the last picture at the
 *     end, a loop that starts over, play after the end starting over, stop;
 *   - the batches: units in decode order up to a second past the clock, stopping at the first unit past it; the
 *     first batch restarts the decoder, later ones continue; the batch with the last unit says so;
 *   - seeks: back, or past the units the decoder has, restart at the key picture at or before the time; forward
 *     within them continues; a seek is clamped to the clip;
 *   - which updates may change the decoder's picture, so its copy runs only then: one that moves the clock or hands
 *     the decoder units, and after it until both an update per unit and the real time a decoder that plays the
 *     clip takes for them have passed; a held clock whose decoder caught up keeps its picture;
 *   - a clip cut from a longer track: decoding starts at the key picture timed before its start, and the pictures
 *     only decoded, before the start or after the end, are no frames;
 *   - what the decoder is created with: the init, then the parameter sets or, for VP9, the first picture read from
 *     the data file, the init's pointer into its own memory; a VP9 init whose picture cannot be read is refused;
 *   - the decoder frame a batch is written into: sizes and times of its units, their bytes, its pointers into its
 *     own memory, the time and flags; a frame with no units; one whose bytes cannot be read has no units;
 *   - a clip's data, read from its data file as it plays, which a stream refuses when it is missing or not the size
 *     of the clip's pictures, and goes on reading after a compile replaced it;
 *   - the decoder's queue size: twice the largest second of the stream, the largest batch a restart sends (a key
 *     picture to a second past the next one), at least 16 MiB;
 *   - why a device cannot play a clip: no decoder, the codec, the bit depth and chroma, no texture format, a picture
 *     or a coded size beyond a texture; the texture format; the device caps' video decode bits and the
 *     video_decode simulation switch;
 *   - a clip's pictures, as a load checks them: back to back from the start, with parameter sets but for VP9; a
 *     browser build's clip has the source file and no pictures, which only a browser plays, and names its data file
 *     as the page lists it;
 *   - the type a browser's video element is asked about for a clip: its codec and bit depth;
 *   - a video that follows its sound: the sound's time, held while the sound is less than 0.25 s behind;
 *   - a stream does not open without a decoder, on a damaged clip, or on no clip, and says why;
 *   - the Video Player's settings: Auto Play on, Loop off and Speed 1 at first, Speed within [0, 4]; Auto Play asks
 *     for play when play begins and not otherwise, read at the first update, so a player loaded in play keeps its
 *     saved Auto Play; a player with no clip plays nothing and holds no texture; pause and stop drop a request; a copy
 *     of a player has none; its Audio Source says when its entity was deleted or has no Audio Source.
 * No GPU is needed: the runner has no renderer, so the device decodes nothing.
 */

#include "../tests.h"

#include <engine/audio/ecs/components/audio_source_component.h>
#include <engine/video/ecs/components/video_player_component.h>
#include <engine/video/video_clip.h>
#include <engine/video/video_playback.h>
#include <engine/video/video_stream.h>

#include <filesystem/atomic_file.h>
#include <filesystem/filesystem.h>
#include <filesystem/pack.h>
#include <graphics/device_caps.h>

#include <bgfx/bgfx.h>
#include <bx/bx.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

constexpr std::int64_t FRAME_US = 33333;
constexpr std::uint32_t FRAME_COUNT = 90;
constexpr std::uint32_t KEY_INTERVAL = 30;
constexpr std::int64_t CLIP_DURATION_US = FRAME_US * FRAME_COUNT;
/// One frame of play at 60 Hz, the same on every clock.
const frame_times PLAYER_FRAME = frame_times::make_uniform(delta_t(0.016f));

/// A clip of @p count pictures in display order, @p frame_us apart, a key picture every KEY_INTERVAL, each @p size
/// bytes (make_clip_pictures).
auto make_clip(std::uint32_t count = FRAME_COUNT, std::int64_t frame_us = FRAME_US, std::uint32_t size = 16) -> video_clip
{
    video_clip clip;
    clip.width = 64;
    clip.height = 32;
    clip.coded_width = 64;
    clip.coded_height = 32;
    clip.duration_us = frame_us * count;
    clip.parameter_sets = {0, 0, 0, 1, 0x67};
    for(std::uint32_t index = 0; index < count; ++index)
    {
        clip.access_units.push_back({.offset = std::uint64_t(index) * size,
                                     .size = size,
                                     .pts_us = frame_us * index,
                                     .is_key = index % KEY_INTERVAL == 0});
    }
    return clip;
}

/// The data file's bytes of a clip of make_clip's pictures: each picture its size in bytes of its own index.
auto make_clip_pictures(const video_clip& clip) -> std::vector<std::uint8_t>
{
    std::vector<std::uint8_t> bytes;
    for(std::size_t index = 0; index < clip.access_units.size(); ++index)
    {
        bytes.insert(bytes.end(), clip.access_units[index].size, std::uint8_t(index));
    }
    return bytes;
}

/// The folder the suite writes clips' data files in.
auto get_test_folder() -> fs::path
{
    const fs::path folder = temp_path("unravel-tests-video-playback");
    fs::error_code ec;
    fs::create_directories(folder, ec);
    return folder;
}

/// Writes @p bytes as the data file @p file, as a compile does (fs::write_file_atomically).
void write_data_file(const fs::path& file, const std::vector<std::uint8_t>& bytes)
{
    fs::error_code ec;
    fs::write_file_atomically(file, {reinterpret_cast<const char*>(bytes.data()), bytes.size()}, ec);
    check(!ec, "the data file is written: " + ec.message());
}

/// Writes @p clip's pictures (make_clip_pictures) as its data file @p name in the test folder, opens it into @p data
/// and returns the pictures.
auto open_clip_data(video_clip& clip, const char* name, fs::readable_file& data) -> std::vector<std::uint8_t>
{
    auto pictures = make_clip_pictures(clip);
    clip.data_file = (get_test_folder() / name).string();
    write_data_file(clip.data_file, pictures);
    std::string error;
    require(open_video_data(clip, data, error), "a clip's data file opens: " + error);
    return pictures;
}

/// The units whose times are at or before @p time_us, in a clip of make_clip's pictures.
auto count_units_until(std::int64_t time_us) -> std::uint32_t
{
    return std::uint32_t(std::min<std::int64_t>(time_us / FRAME_US + 1, FRAME_COUNT));
}

auto make_playback(const video_clip& clip) -> video_playback
{
    video_playback playback;
    playback.reset(clip.access_units, clip.duration_us);
    return playback;
}

void test_first_batch()
{
    const video_clip clip = make_clip();
    video_playback playback = make_playback(clip);
    check(!playback.is_playing(), "a clip opens paused");
    const video_batch first = playback.advance(500000);
    check_eq(std::size_t(playback.get_time_us()), 0, "a paused clock stays at the start");
    check(first.restart, "the first batch starts the decoder");
    check_eq(first.first, 0, "the first batch starts at the first unit");
    check_eq(first.end, count_units_until(video_playback::lookahead_us), "the first batch holds a second of units");
    check(!first.is_complete, "the first batch is not the clip's last");
    const video_batch second = playback.advance(16000);
    check(second.empty() && !second.restart, "a paused clock hands the decoder nothing more");
}

/// A clip cut from a longer track holds the key picture before its start and a picture after its end that a shown one
/// refers to: decoding starts at that key picture, and neither counts as a frame.
void test_cut_clip()
{
    video_clip clip;
    clip.duration_us = 120000;
    clip.access_units = {{0, 4, -40001, true}, {4, 4, 120001, false}, {8, 4, 0, false}, {12, 4, 40000, false},
                         {16, 4, 80000, false}};
    check_eq(get_video_frame_count(clip), std::size_t(3), "the pictures before the start and after the end are no frames");
    video_playback playback = make_playback(clip);
    const video_batch first = playback.advance(0);
    check(first.restart && first.first == 0 && first.end == 5 && first.is_complete,
          "decoding starts at the key picture before the start, and the look-ahead takes the picture after the end");
    playback.play();
    playback.advance(100000);
    playback.seek(0);
    const video_batch again = playback.advance(0);
    check(again.restart && again.first == 0, "a seek back to the start restarts at that key picture");
}

void test_playing_clock()
{
    const video_clip clip = make_clip();
    video_playback playback = make_playback(clip);
    playback.advance(0);
    playback.play();
    const video_batch batch = playback.advance(500000);
    check_eq(std::size_t(playback.get_time_us()), 500000, "a playing clock follows real time");
    check(!batch.restart, "a playing clip continues the decoder");
    check_eq(batch.first, count_units_until(video_playback::lookahead_us), "a batch starts where the last ended");
    check_eq(batch.end, count_units_until(500000 + video_playback::lookahead_us), "a batch reaches a second ahead");

    playback.set_speed(2.0f);
    playback.advance(100000);
    check_eq(std::size_t(playback.get_time_us()), 700000, "the speed scales the clock");
    playback.set_speed(-1.0f);
    check(playback.get_speed() == 0.0f, "a speed below zero is zero");
    playback.advance(100000);
    check_eq(std::size_t(playback.get_time_us()), 700000, "a clock at speed zero stands");
}

void test_end_of_clip()
{
    const video_clip clip = make_clip();
    video_playback playback = make_playback(clip);
    playback.play();
    playback.advance(0);
    const video_batch last = playback.advance(CLIP_DURATION_US + 500000);
    check_eq(std::size_t(playback.get_time_us()), std::size_t(CLIP_DURATION_US), "the clock ends at the clip's end");
    check(!playback.is_playing(), "a clip that does not loop pauses on its last picture");
    check(last.is_complete && last.end == FRAME_COUNT, "the batch with the last unit says so");
    check(playback.advance(16000).is_complete, "every batch after the last unit says so");

    playback.play();
    const video_batch again = playback.advance(0);
    check(playback.is_playing() && playback.get_time_us() == 0, "play after the end starts over");
    check(again.restart && again.first == 0, "playing again restarts the decoder at the first unit");
}

void test_loop()
{
    const video_clip clip = make_clip();
    video_playback playback = make_playback(clip);
    playback.set_loop(true);
    playback.play();
    playback.advance(0);
    playback.advance(CLIP_DURATION_US - 100000);
    const video_batch wrapped = playback.advance(300000);
    check(playback.is_playing(), "a looping clip keeps playing");
    check_eq(std::size_t(playback.get_time_us()), 200000, "the clock wraps over the clip's duration");
    check(wrapped.restart && wrapped.first == 0, "a loop restarts the decoder at the first unit");
    check_eq(wrapped.end, count_units_until(200000 + video_playback::lookahead_us), "the loop's batch reaches ahead");
}

void test_seeks()
{
    const video_clip clip = make_clip();
    video_playback playback = make_playback(clip);
    playback.play();
    playback.advance(0);
    playback.advance(500000);

    playback.seek(1200000);
    const video_batch forward = playback.advance(0);
    check(!forward.restart, "a seek forward within the decoder's units continues it");
    check_eq(std::size_t(playback.get_time_us()), 1200000, "a seek moves the clock");

    playback.seek(300000);
    const video_batch back = playback.advance(0);
    check(back.restart && back.first == 0, "a seek back restarts the decoder at the key picture before it");

    playback.seek(2100000);
    const video_batch past = playback.advance(0);
    check(past.restart, "a seek past the decoder's units restarts it");
    check_eq(past.first, 2 * KEY_INTERVAL, "the restart is at the key picture at or before the time");
    playback.seek(1500000);
    check_eq(playback.advance(0).first, KEY_INTERVAL, "a seek back after it restarts at the key picture before its time");

    playback.seek(-5);
    check_eq(std::size_t(playback.get_time_us()), 0, "a seek before the start goes to the start");
    playback.seek(CLIP_DURATION_US * 3);
    check_eq(std::size_t(playback.get_time_us()), std::size_t(CLIP_DURATION_US), "a seek past the end goes to the end");

    playback.stop();
    const video_batch stopped = playback.advance(16000);
    check(!playback.is_playing() && playback.get_time_us() == 0, "stop pauses at the start");
    check(stopped.restart && stopped.first == 0, "stop restarts the decoder at the first unit");
}

/// A picture watch's updates: their real time moves on by a step each.
struct watch_updates
{
    video_picture_watch& watch;
    std::int64_t step_us;
    std::int64_t now_us{};

    void note(std::int64_t time_us, std::uint32_t unit_count)
    {
        now_us += step_us;
        watch.note_update(time_us, unit_count, now_us);
    }

    /// Notes held updates until the picture keeps still: how many of them may still change it.
    auto count_changing(std::int64_t time_us) -> std::uint32_t
    {
        std::uint32_t count = 0;
        for(; count < 1000; ++count)
        {
            note(time_us, 0);
            if(!watch.may_have_changed())
            {
                break;
            }
        }
        return count;
    }
};

void test_picture_watch()
{
    // A picture every 1/30 s; a second between updates, so their count decides.
    constexpr std::int64_t unit_us = 33333;
    video_picture_watch watch(unit_us);
    watch_updates slow{watch, 1000000};
    check(!watch.may_have_changed(), "a picture watch sees no change before its first update");
    slow.note(0, 3);
    check(watch.may_have_changed(), "an update that hands the decoder units may change the picture");
    check_eq(slow.count_changing(0),
             3 + video_picture_watch::delay_updates - 1,
             "the picture may change while the decoder reaches each unit and hands the last picture back");
    slow.note(0, 0);
    check(!watch.may_have_changed(), "a held clock whose decoder caught up keeps its picture");

    slow.note(40000, 0);
    check(watch.may_have_changed(), "a clock that moves may change the picture");
    check_eq(slow.count_changing(40000),
             video_picture_watch::delay_updates - 1,
             "a moved clock's picture may come back some updates late");

    slow.note(80000, 20);
    slow.count_changing(80000);
    slow.note(80000, 20);
    slow.note(120000, 0);
    check_eq(slow.count_changing(120000),
             20 + video_picture_watch::delay_updates - 2,
             "a move during a catch-up keeps the catch-up's updates");

    // 240 updates a second: real time decides, as for a decoder on its own thread.
    watch_updates fast{watch, 4167, slow.now_us};
    fast.note(160000, 30);
    const std::int64_t budget_us = 30 * unit_us + video_picture_watch::delay_us;
    check_eq(fast.count_changing(160000),
             std::uint32_t((budget_us - 1) / fast.step_us),
             "the picture may change while a decoder that plays the clip in real time decodes the units handed");
    fast.note(160000, 0);
    check(!watch.may_have_changed(), "a held clock keeps its picture once that time has passed");
}

void test_decode_order()
{
    // A B-picture stream in decode order: I0 P3 B1 B2 P6 B4 B5, a picture every 200 ms.
    video_clip clip;
    const std::int64_t picture_us = 200000;
    for(const int display : {0, 3, 1, 2, 6, 4, 5})
    {
        clip.access_units.push_back({.offset = clip.access_units.size(),
                                     .size = 1,
                                     .pts_us = display * picture_us,
                                     .is_key = display == 0});
    }
    clip.duration_us = 7 * picture_us;
    video_playback playback = make_playback(clip);
    const video_batch batch = playback.advance(0);
    check_eq(batch.end, 4, "a batch stops at the first unit past the look-ahead in decode order");
}

void test_decoder_frame()
{
    video_clip clip = make_clip(10, FRAME_US, 8);
    fs::readable_file data;
    const auto pictures = open_clip_data(clip, "frame.mp4.asset.video", data);
    const video_batch batch{.first = 2, .end = 5};
    const std::uint32_t size = get_video_decoder_frame_size(clip, batch);
    std::vector<std::uint64_t> storage((size + 7) / 8);
    auto* destination = reinterpret_cast<std::uint8_t*>(storage.data());
    check(write_video_decoder_frame(destination, clip, data, batch, 123456, BGFX_VIDEO_DECODE_FRAME_SET),
          "a frame of units the data holds is written");

    bgfx::VideoDecoderFrame frame{};
    std::memcpy(&frame, destination, sizeof(frame));
    check(frame.magic == BX_MAKEFOURCC('V', 'D', 'F', 0x0), "the frame starts with bgfx's frame magic");
    check_eq(frame.numAus, 3, "the frame holds the batch's units");
    check(frame.presentationTimeUs == 123456, "the frame carries the time to show");
    check(frame.flags == BGFX_VIDEO_DECODE_FRAME_SET, "the frame carries its flags");
    const auto* units = reinterpret_cast<const std::uint8_t*>(frame.aus);
    const auto* bytes = frame.bitstream;
    check(units > destination && units < destination + size, "the units lie in the frame's own memory");
    check(bytes > units && bytes + 3 * 8 == destination + size, "the bytes end the frame's memory");
    bool units_match = true;
    for(std::uint32_t index = 0; index < 3; ++index)
    {
        bgfx::VideoDecoderAu unit{};
        std::memcpy(&unit, units + index * sizeof(unit), sizeof(unit));
        units_match = units_match && unit.size == 8 && unit.ptsUs == FRAME_US * (index + 2);
    }
    check(units_match, "each unit has its size and time");
    check(std::memcmp(bytes, pictures.data() + 16, 24) == 0, "the bytes are the batch's units, back to back");

    const video_batch none{.first = 4, .end = 4};
    std::vector<std::uint64_t> empty_storage((get_video_decoder_frame_size(clip, none) + 7) / 8);
    check(write_video_decoder_frame(reinterpret_cast<std::uint8_t*>(empty_storage.data()), clip, data, none, 0, 0),
          "a frame without units reads nothing");
    bgfx::VideoDecoderFrame empty{};
    std::memcpy(&empty, empty_storage.data(), sizeof(empty));
    check(empty.numAus == 0 && empty.bitstream == nullptr && empty.aus == nullptr, "a frame without units has none");

    video_clip longer = clip;
    longer.access_units.push_back({.offset = 80, .size = 8, .pts_us = FRAME_US * 10, .is_key = false});
    const video_batch past{.first = 9, .end = 11};
    std::vector<std::uint64_t> past_storage((get_video_decoder_frame_size(longer, past) + 7) / 8);
    check(!write_video_decoder_frame(reinterpret_cast<std::uint8_t*>(past_storage.data()), longer, data, past, 0, 0),
          "a frame of units past the data is not read");
    bgfx::VideoDecoderFrame unread{};
    std::memcpy(&unread, past_storage.data(), sizeof(unread));
    check(unread.numAus == 0 && unread.bitstream == nullptr && unread.aus == nullptr,
          "and is written without units, for bgfx to free");
}

void test_decoder_init()
{
    video_clip clip = make_clip(10, FRAME_US, 8);
    fs::readable_file data;
    const auto pictures = open_clip_data(clip, "init.mp4.asset.video", data);

    const auto read_init = [&](const video_clip& of, std::vector<std::uint64_t>& storage) -> bool
    {
        storage.assign((get_video_decoder_init_size(of) + 7) / 8, 0);
        return write_video_decoder_init(reinterpret_cast<std::uint8_t*>(storage.data()), of, data);
    };
    std::vector<std::uint64_t> storage;
    require(read_init(clip, storage), "an H.264 clip's init is written");
    bgfx::VideoDecoderInit init{};
    std::memcpy(&init, storage.data(), sizeof(init));
    const auto* memory = reinterpret_cast<const std::uint8_t*>(storage.data());
    check(init.magic == BX_MAKEFOURCC('V', 'D', 'I', 0x0), "the init starts with bgfx's init magic");
    check(init.codec == bgfx::VideoCodec::H264, "the init names the codec");
    check(init.parameterSets == memory + sizeof(init), "the headers follow the init in its own memory");
    check(init.parameterSetsSize == clip.parameter_sets.size() &&
              std::memcmp(init.parameterSets, clip.parameter_sets.data(), clip.parameter_sets.size()) == 0,
          "an H.264 decoder starts from the clip's parameter sets");
    check(init.cachedAuBytes == get_video_queue_bytes(clip), "the init sizes the decoder's queue");

    video_clip vp9 = clip;
    vp9.codec = video_codec::vp9;
    vp9.parameter_sets.clear();
    require(read_init(vp9, storage), "a VP9 clip's init is written");
    std::memcpy(&init, storage.data(), sizeof(init));
    check(init.codec == bgfx::VideoCodec::VP9 && init.parameterSetsSize == 8 &&
              std::memcmp(init.parameterSets, pictures.data(), 8) == 0,
          "a VP9 decoder starts from the clip's first picture, read from its data file");

    video_clip unread = vp9;
    unread.access_units.front().offset = pictures.size();
    check(!read_init(unread, storage), "a VP9 init whose first picture the data file does not hold is refused");
}

void test_clip_data_file()
{
    const fs::path folder = get_test_folder();
    video_clip loaded = make_clip(10, FRAME_US, 8);
    const auto pictures = make_clip_pictures(loaded);
    loaded.data_file = (folder / "clip.mp4.asset.video").string();
    check_eq(get_video_clip_problem(loaded), "", "a loaded clip's pictures are checked against its file when it opens");

    fs::readable_file data;
    std::string error;
    check(!open_video_data(loaded, data, error), "a missing data file does not open");
    check_eq(error, fmt::format("The video's data file {} cannot be read.", loaded.data_file), "and says which");

    auto short_bytes = pictures;
    short_bytes.pop_back();
    write_data_file(loaded.data_file, short_bytes);
    check(!open_video_data(loaded, data, error), "a data file shorter than the pictures does not open");
    check_eq(error,
             fmt::format("The video's data file {} does not match its compiled clip.", loaded.data_file),
             "and says so");
    auto long_bytes = pictures;
    long_bytes.push_back(0);
    write_data_file(loaded.data_file, long_bytes);
    check(!open_video_data(loaded, data, error), "nor one with bytes no picture holds");

    write_data_file(loaded.data_file, pictures);
    require(open_video_data(loaded, data, error), "the data file of the clip's pictures opens");
    const video_batch batch{.first = 3, .end = 7};
    std::vector<std::uint64_t> storage((get_video_decoder_frame_size(loaded, batch) + 7) / 8);
    auto* destination = reinterpret_cast<std::uint8_t*>(storage.data());
    check(write_video_decoder_frame(destination, loaded, data, batch, 0, 0), "a frame reads its units from the file");
    bgfx::VideoDecoderFrame frame{};
    std::memcpy(&frame, destination, sizeof(frame));
    check(frame.numAus == 4 && std::memcmp(frame.bitstream, pictures.data() + 24, 32) == 0,
          "the bytes the file holds for the batch's units");

    // A compile writes the file anew while a stream reads it.
    fs::error_code ec;
    const std::string replacement(pictures.size(), char(0xEE));
    fs::write_file_atomically(loaded.data_file, replacement, ec);
    check(!ec, "a compile replaces a data file a stream reads: " + ec.message());
    std::uint8_t first{};
    check(data.read(0, &first, 1) && first == pictures[0], "the open reader goes on reading the file it opened");
    data.close();
    fs::remove_all(folder, ec);
}

void test_queue_bytes()
{
    constexpr std::uint32_t mib = 1u << 20;
    check_eq(get_video_queue_bytes(make_clip()), 16 * mib, "a small clip's queue is 16 MiB");
    // 30 pictures a second of 1 MiB: a second ahead and the picture after it.
    const video_clip large = make_clip(90, 33334, mib);
    check_eq(get_video_queue_bytes(large), 2 * 31 * mib, "a large clip's queue is twice its largest second");

    // Ten seconds of 256 KiB pictures with one key picture: a seek near the end restarts at the first unit and sends
    // the whole clip, which bgfx would cut down to its last key picture's were it over the queue.
    constexpr std::uint32_t picture_bytes = 256u << 10;
    video_clip long_interval = make_clip(300, 33334, picture_bytes);
    for(video_access_unit& unit : long_interval.access_units)
    {
        unit.is_key = false;
    }
    long_interval.access_units[0].is_key = true;
    check_eq(get_video_queue_bytes(long_interval), 300 * picture_bytes, "the queue holds a restart's whole batch");
    // A second key picture at 5 s: a restart before it goes on to a second past it, 6 s of pictures.
    long_interval.access_units[150].is_key = true;
    check_eq(get_video_queue_bytes(long_interval), 180 * picture_bytes, "a restart's batch ends a second past the next key");
}

/// A device that decodes 8-bit 4:2:0 H.264 into RGBA8 textures up to 4096 pixels.
auto make_decoding_caps() -> gfx::device_caps
{
    gfx::device_caps caps;
    caps.renderer = bgfx::RendererType::Direct3D12;
    caps.has_video_decode = true;
    caps.max_texture_size = 4096;
    caps.video_codecs[bgfx::VideoCodec::H264] = BGFX_CAPS_VIDEO_CODEC_BIT_8 | BGFX_CAPS_VIDEO_CODEC_CHROMA_420;
    caps.formats[bgfx::TextureFormat::RGBA8] = BGFX_CAPS_FORMAT_TEXTURE_VIDEO_DECODE_DST;
    return caps;
}

void test_decode_problems()
{
    video_clip clip = make_clip();
    const gfx::device_caps caps = make_decoding_caps();
    check_eq(get_video_decode_problem(clip, caps), "", "a device that decodes the clip has no problem with it");

    gfx::device_caps none = caps;
    none.has_video_decode = false;
    // bgfx names Vulkan the same on every platform; its name for OpenGL holds the version the platform builds.
    none.renderer = bgfx::RendererType::Vulkan;
    check_eq(get_video_decode_problem(clip, none), "This device decodes no video with Vulkan.", "no decoder");

    clip.codec = video_codec::h265;
    check_eq(get_video_decode_problem(clip, caps), "This device does not decode H.265 video.", "another codec");
    clip.codec = video_codec::h264;
    clip.bit_depth = 10;
    check_eq(get_video_decode_problem(clip, caps), "This device does not decode 10-bit 4:2:0 H.264 video.", "bit depth");
    clip.bit_depth = 8;
    clip.chroma = video_chroma::yuv444;
    check_eq(get_video_decode_problem(clip, caps), "This device does not decode 8-bit 4:4:4 H.264 video.", "chroma");
    clip.chroma = video_chroma::yuv420;

    gfx::device_caps no_format = caps;
    no_format.formats[bgfx::TextureFormat::RGBA8] = 0;
    check_eq(get_video_decode_problem(clip, no_format),
             "This device has no texture format its video decoder writes.",
             "no texture format");
    clip.width = 4096;
    clip.coded_width = 4112;
    check_eq(get_video_decode_problem(clip, caps),
             "The video is coded at 4112 x 32 pixels, larger than the 4096 a texture spans on this device.",
             "a picture that fits a texture whose coded size does not");
    clip.width = 4200;
    clip.coded_width = 1920;
    check_eq(get_video_decode_problem(clip, caps),
             "The video is 4200 x 32, larger than the 4096 pixels a texture spans on this device.",
             "a picture larger than a texture, whatever its coded size, which its container may give apart");

    check(get_video_texture_format(caps) == bgfx::TextureFormat::RGBA8, "the decoder writes RGBA8 where it can");
    gfx::device_caps bgra = no_format;
    bgra.formats[bgfx::TextureFormat::BGRA8] = BGFX_CAPS_FORMAT_TEXTURE_VIDEO_DECODE_DST;
    check(get_video_texture_format(bgra) == bgfx::TextureFormat::BGRA8, "else BGRA8");
    check(get_video_texture_format(no_format) == bgfx::TextureFormat::Unknown, "else none");
}

void test_device_caps()
{
    const gfx::device_caps caps = make_decoding_caps();
    check(caps.can_decode_video(bgfx::VideoCodec::H264, 8, 0), "8-bit 4:2:0 H.264 decodes");
    check(!caps.can_decode_video(bgfx::VideoCodec::H264, 10, 0), "10-bit needs its bit");
    check(!caps.can_decode_video(bgfx::VideoCodec::H264, 8, 2), "4:2:2 needs its bit");
    check(!caps.can_decode_video(bgfx::VideoCodec::H264, 9, 0), "a bit depth bgfx has no bit for does not decode");
    check(!caps.can_decode_video(bgfx::VideoCodec::AV1, 8, 0), "a codec without bits does not decode");
    check(gfx::describe_device_caps(caps).find("video decode H.264.") != std::string::npos,
          "the device line names the codecs it decodes");

    std::vector<std::string> unknown;
    const gfx::device_caps_mask mask = gfx::parse_device_caps_mask("video_decode", unknown);
    check(unknown.empty() && mask.drops_video_decode && !mask.is_empty(), "video_decode is a simulation switch");
    const gfx::device_caps masked = gfx::apply_device_caps_mask(caps, mask);
    check(!masked.has_video_decode && !masked.can_decode_video(bgfx::VideoCodec::H264, 8, 0),
          "the switch takes the decoder away");
    check(gfx::describe_device_caps(masked).find("video decode no.") != std::string::npos,
          "the device line says it decodes nothing");
}

void test_clip_problems()
{
    const std::string damaged_text = "The video's compiled file is damaged: its pictures lie outside its stream.";
    check_eq(get_video_clip_problem(make_clip()), "", "a compiled clip has no problem");

    video_clip empty = make_clip();
    empty.access_units.clear();
    check_eq(get_video_clip_problem(empty), "The video holds no pictures.", "a clip without pictures");
    video_clip no_parameters = make_clip();
    no_parameters.parameter_sets.clear();
    check_eq(get_video_clip_problem(no_parameters), "The video holds no pictures.", "a clip without parameter sets");
    video_clip vp9 = no_parameters;
    vp9.codec = video_codec::vp9;
    check_eq(get_video_clip_problem(vp9), "", "a VP9 clip's decoder starts from its first picture, not parameter sets");

    video_clip moved = make_clip();
    moved.access_units[3].offset += 1;
    check_eq(get_video_clip_problem(moved), damaged_text, "a unit away from where the one before it ends");

    video_clip unknown = make_clip();
    unknown.codec = video_codec(9);
    check_eq(get_video_clip_problem(unknown),
             "The video's compiled file is damaged: its codec is unknown.",
             "a codec the engine does not know");
    check_eq(get_video_decode_problem(unknown, make_decoding_caps()),
             "This device does not decode Unknown video.",
             "a device's codec bits are not read for a codec bgfx does not know");

    check_eq(std::string(get_video_codec_name(video_codec::vp9)), "VP9", "a clip's codec reads by its bgfx name");
    check_eq(std::string(gfx::get_video_codec_name(bgfx::VideoCodec::H265)), "H.265", "the device caps name codecs");
}

/// A browser build's clip of make_clip's description: the source file is its data, it has no pictures.
auto make_browser_clip() -> video_clip
{
    video_clip clip = make_clip();
    clip.parameter_sets.clear();
    clip.access_units.clear();
    clip.holds_source_file = true;
    return clip;
}

void test_browser_clips()
{
    check(!is_browser_video_clip(make_clip()), "a clip with pictures is the GPU decoder's");
    video_clip named = make_browser_clip();
    named.data_file = (fs::path(fs::resolve_protocol("binary:/")) / "data" / "app" / "compiled" / "intro.mp4.asset.video").string();
    check_eq(get_video_page_file_name(named),
             "data/app/compiled/intro.mp4.asset.video",
             "the page knows a browser clip's data file by its path below the application's folder");
    const video_clip browser = make_browser_clip();
    check(is_browser_video_clip(browser), "a clip with the source file is a browser's");
    check_eq(get_video_clip_problem(browser), "", "a browser's clip needs no pictures");
    video_clip unknown = browser;
    unknown.codec = video_codec(9);
    check_eq(get_video_clip_problem(unknown),
             "The video's compiled file is damaged: its codec is unknown.",
             "a browser's clip of an unknown codec is damaged too");

    video_stream stream;
    check(!stream.open(std::make_shared<video_clip>(browser)), "outside a browser, a browser's clip does not open");
    check_eq(stream.get_error(),
             "Only a browser plays this clip: it holds the source file for the page's video element.",
             "and says why, before the device's decoder is asked");
    check(!stream.is_open() && stream.get_texture() == nullptr, "and holds nothing");

    video_clip clip = make_clip();
    check_eq(get_video_element_type(clip), "video/mp4; codecs=\"avc1.640028\"", "8-bit H.264 asks for High");
    clip.bit_depth = 10;
    check_eq(get_video_element_type(clip), "video/mp4; codecs=\"avc1.6E0028\"", "10-bit H.264 asks for High 10");
    clip.codec = video_codec::h265;
    check_eq(get_video_element_type(clip), "video/mp4; codecs=\"hvc1.2.4.L120.90\"", "10-bit H.265 asks for Main 10");
    clip.codec = video_codec::av1;
    check_eq(get_video_element_type(clip), "video/mp4; codecs=\"av01.0.08M.10\"", "AV1 names its bit depth");
    clip.codec = video_codec::vp9;
    clip.bit_depth = 8;
    check_eq(get_video_element_type(clip), "video/mp4; codecs=\"vp09.00.40.08\"", "8-bit VP9 asks for profile 0");
}

void test_follow_audio()
{
    check_eq(get_followed_video_time(1000000, 1200000), std::int64_t(1200000), "a sound ahead moves the video to it");
    check_eq(get_followed_video_time(1000000, 1000000), std::int64_t(1000000), "a sound in step keeps the video there");
    check_eq(get_followed_video_time(1000000, 1000000 - video_follow_hold_us + 1),
             std::int64_t(1000000),
             "a sound a little behind holds the video until it catches up");
    check_eq(get_followed_video_time(1000000, 1000000 - video_follow_hold_us),
             1000000 - video_follow_hold_us,
             "a sound far behind moves the video back to it");
    check_eq(get_followed_video_time(CLIP_DURATION_US, 0), std::int64_t(0), "a sound that looped takes the video along");
}

void test_player_audio_source()
{
    video_player_component player;
    check(!player.get_audio_source(), "a new player plays no sound");
    check_eq(std::string(find_video_audio_problem({})), "", "no Audio Source set is no problem");

    entt::registry registry;
    entt::handle silent(registry, registry.create());
    player.set_audio_source(silent);
    check(player.get_audio_source() == silent, "the Audio Source entity is kept");
    check(std::string(find_video_audio_problem(silent)).find("This entity has no Audio Source") == 0,
          "an entity without an Audio Source says so");

    silent.emplace<audio_source_component>();
    check_eq(std::string(find_video_audio_problem(silent)), "", "an entity with an Audio Source plays the sound");

    silent.destroy();
    check(std::string(find_video_audio_problem(player.get_audio_source())).find("The Audio Source entity was deleted") == 0,
          "a deleted entity says so");

    player.on_play_begin();
    player.update(PLAYER_FRAME);
    player.stop();
    check(!player.is_playing(), "a player whose Audio Source entity is gone plays and stops without it");
}

void test_stream_refusals()
{
    video_stream stream;
    check(!stream.open(nullptr) && stream.get_error() == "No video to play.", "no clip does not open");

    video_clip damaged = make_clip();
    damaged.access_units[3].offset += 1;
    check(!stream.open(std::make_shared<video_clip>(damaged)), "a damaged clip does not open");
    check_eq(stream.get_error(),
             "The video's compiled file is damaged: its pictures lie outside its stream.",
             "a damaged clip says so before the device is asked");

    check(!stream.open(std::make_shared<video_clip>(make_clip())), "a device without a decoder opens no stream");
    check(stream.get_error().find("This device decodes no video") == 0, "and says why");
    check(!stream.is_open() && stream.get_texture() == nullptr, "a stream that did not open holds nothing");
    stream.update(16000);
    check(!stream.is_open(), "a closed stream ignores updates");
}

void test_player_settings()
{
    video_player_component player;
    check(player.get_autoplay() && !player.is_looping() && player.get_speed() == 1.0f,
          "a new player plays on its own, once, at its clip's speed");
    player.set_speed(-1.0f);
    check(player.get_speed() == 0.0f, "a speed below 0 is 0");
    player.set_speed(10.0f);
    check(player.get_speed() == video_player_component::max_speed, "a speed past the most is the most");
    player.set_speed(0.5f);
    check(player.get_speed() == 0.5f, "a speed within is kept");
}

void test_player_requests()
{
    video_player_component player;
    check(!player.is_play_requested() && !player.is_playing(), "a player out of play does not play");

    player.on_play_begin();
    check(player.is_play_requested(), "with Auto Play on, play beginning asks the clip to play");
    const video_player_component copy = player;
    check(!copy.is_play_requested(), "a copy of a player holds none of its play");
    player.update(PLAYER_FRAME);
    check(!player.is_play_requested() && !player.is_playing(), "a player with no clip drops the request");
    check(player.get_video_texture() == nullptr && player.get_time() == 0.0, "and holds no texture");

    player.set_autoplay(false);
    player.on_play_begin();
    check(!player.is_play_requested(), "with Auto Play off, play beginning asks nothing");

    player.play();
    check(!player.is_play_requested(), "play with no clip asks nothing");

    // A player loaded in play is made with Auto Play on and loads its own value after play began for it.
    player.set_autoplay(true);
    player.on_play_begin();
    player.set_autoplay(false);
    check(!player.is_play_requested(), "Auto Play turned off after play began asks nothing");
    player.update(PLAYER_FRAME);
    player.set_autoplay(true);
    check(!player.is_play_requested(), "the first update reads Auto Play once: turned on later, it asks nothing");

    player.set_autoplay(true);
    player.on_play_begin();
    player.pause();
    check(!player.is_play_requested(), "a pause drops a waiting request");
    player.on_play_begin();
    player.stop();
    check(!player.is_play_requested(), "a stop drops a waiting request");
}

void test_player_start_time()
{
    video_player_component player;
    player.set_time(2.0);
    check(player.get_time() == 0.0 && !player.is_play_requested(), "a stopped player ignores a time and stays stopped");

    player.on_play_begin();
    player.set_time(2.0);
    check(player.get_time() == 2.0, "a clip that waits for Auto Play starts at the time set");
    player.set_time(std::numeric_limits<double>::quiet_NaN());
    check(player.get_time() == 2.0, "a time that is no number is ignored");
    player.update(PLAYER_FRAME);
    check(player.get_time() == 0.0, "a player with no clip drops the start time with its request");

    player.on_play_begin();
    player.set_time(1.0);
    player.pause();
    check(player.get_time() == 0.0, "a pause before the clip starts drops the start time");
    player.on_play_begin();
    player.set_time(1.0);
    player.stop();
    check(player.get_time() == 0.0, "a stop drops the start time");
}

void run_video_playback_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_first_batch());
    RUN_CASE(test_cut_clip());
    RUN_CASE(test_playing_clock());
    RUN_CASE(test_end_of_clip());
    RUN_CASE(test_loop());
    RUN_CASE(test_seeks());
    RUN_CASE(test_picture_watch());
    RUN_CASE(test_decode_order());
    RUN_CASE(test_decoder_init());
    RUN_CASE(test_decoder_frame());
    RUN_CASE(test_clip_data_file());
    RUN_CASE(test_queue_bytes());
    RUN_CASE(test_decode_problems());
    RUN_CASE(test_device_caps());
    RUN_CASE(test_clip_problems());
    RUN_CASE(test_browser_clips());
    RUN_CASE(test_follow_audio());
    RUN_CASE(test_stream_refusals());
    RUN_CASE(test_player_settings());
    RUN_CASE(test_player_requests());
    RUN_CASE(test_player_start_time());
    RUN_CASE(test_player_audio_source());
}

} // namespace

REGISTER_TEST_SUITE("video playback", run_video_playback_suite)
