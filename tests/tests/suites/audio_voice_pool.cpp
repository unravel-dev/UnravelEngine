/*
 * Validation suite for the audio voice pool.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "audio voice pool"
 *
 * Every source the engine plays lives in audio_voice_pool: entity-less one-shots and the voices
 * audio source components hold through an audio_voice_handle. This pins:
 *   - the falloff shapes: linear, logarithmic and a curve, and the gain a distance gives a voice;
 *   - the voice cap keeps the voices that matter most: heard before silent, then by priority, then by loudness, where
 *     a loop weighs more; what a script sets after it played a sound counts;
 *   - an owner's voice without a source counts on and gets one back; a one-shot ends;
 *   - a one-shot refused by its clip limit frees nothing, and one at its clip's voice limit stops only
 *     its own oldest voice;
 *   - handles: one owner (copies are empty), release on reset / destruction, harmless after the pool is gone;
 *   - mixer gains reach component voices; finished voices are freed by update; stop_all forgets limits;
 *   - an audio source component takes no voice without a playable clip and waits for a source at the cap;
 *   - while nothing mixes, voices nobody heard end instead of waiting, and loops and voices under way wait;
 *   - a lost device is reported once and the attempts to reopen it back off.
 * The runner has no audio device, so the suite opens the silent null device of each backend this build
 * has; the rank checks run even when no device can be opened.
 */

#include "../tests.h"

#include <engine/assets/asset_handle.h>
#include <engine/audio/audio_device_watch.h>
#include <engine/audio/audio_voice_pool.h>
#include <engine/audio/ecs/components/audio_source_component.h>
#include <engine/audio/ecs/systems/audio_system.h>
#include <engine/threading/threader.h>

#include <audiopp/backend.h>
#include <audiopp/device.h>
#include <audiopp/exception.h>
#include <audiopp/source.h>
#include <uuid/generate_uuid.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

constexpr uint32_t test_sample_rate = 22050;
constexpr uint8_t test_bits_per_sample = 16;
/// Outlives every check that expects a voice to keep playing.
constexpr float long_clip_seconds = 10.0f;
/// Ends well inside the reap check's wait.
constexpr float short_clip_seconds = 0.05f;
constexpr auto reap_timeout = std::chrono::seconds(3);
constexpr auto reap_poll = std::chrono::milliseconds(10);
constexpr float gain_tolerance = 1e-4f;

auto is_near(float actual, float expected) -> bool
{
    return std::fabs(actual - expected) <= gain_tolerance;
}

auto make_clip(float seconds, uint8_t channels = 1) -> std::shared_ptr<audio_clip>
{
    audio::sound_data data;
    data.info.sample_rate = test_sample_rate;
    data.info.bits_per_sample = test_bits_per_sample;
    data.info.channels = channels;
    data.info.frames = uint64_t(seconds * float(test_sample_rate));
    data.info.duration = audio::duration_t(seconds);
    data.data.assign(std::size_t(data.info.frames) * (test_bits_per_sample / 8) * channels, 0);
    return std::make_shared<audio_clip>(std::move(data));
}

auto make_clip_handle(rtti::context& ctx, const std::shared_ptr<audio_clip>& clip) -> asset_handle<audio_clip>
{
    asset_handle<audio_clip> handle;
    handle.set_internal_ids(generate_uuid());
    handle.set_internal_job(ctx.get_cached<threader>().pool->schedule("test_audio_clip", [clip]() { return clip; }).share());
    handle.get();
    return handle;
}

auto one_shot(int priority, float volume = 1.0f) -> audio_voice_params
{
    audio_voice_params params;
    params.priority = priority;
    params.volume = volume;
    return params;
}

auto loop(int priority, float volume = 1.0f) -> audio_voice_params
{
    auto params = one_shot(priority, volume);
    params.loop = true;
    return params;
}

/// A looping voice at @p position, 1 m to 11 m away from full volume to silence.
auto spatial_loop(const math::vec3& position) -> audio_voice_params
{
    auto params = loop(0);
    params.spatial = true;
    params.position = position;
    params.attenuation.range = {1.0f, 11.0f};
    return params;
}

void test_rank_order()
{
    std::printf("test_rank_order\n");
    const audio_voice_rank base{true, 3, 0.5f, false, 5};
    auto silent = base;
    silent.is_audible = false;
    silent.priority = 100;
    check(is_freed_before(silent, base), "a voice nobody hears goes first, whatever its priority");
    auto lower = base;
    lower.priority = 2;
    lower.loudness = 4.0f;
    check(is_freed_before(lower, base), "lower priority goes first, however loud");
    auto quieter = base;
    quieter.loudness = 0.4f;
    quieter.serial = 9;
    check(is_freed_before(quieter, base), "at one priority the quieter voice goes first, even a newer one");
    auto one_shot_voice = base;
    one_shot_voice.is_one_shot = true;
    one_shot_voice.serial = 9;
    check(is_freed_before(one_shot_voice, base), "a one-shot goes before an owner's voice that is as loud");
    auto newer = base;
    newer.serial = 6;
    check(is_freed_before(base, newer) && !is_freed_before(newer, base), "the older voice goes first");
    check(!is_freed_before(base, base), "a voice does not rank before itself");
}

void test_falloff_shapes()
{
    std::printf("test_falloff_shapes\n");
    audio_attenuation shape;
    shape.range = {2.0f, 22.0f};
    check(is_near(shape.get_gain(0.0f), 1.0f) && is_near(shape.get_gain(2.0f), 1.0f), "full gain up to the min distance");
    check(is_near(shape.get_gain(12.0f), 0.5f), "linear is half as loud halfway");
    check(is_near(shape.get_gain(22.0f), 0.0f) && is_near(shape.get_gain(500.0f), 0.0f), "linear is silent from the max distance");
    shape.rolloff = 0.5f;
    check(is_near(shape.get_gain(22.0f), 0.5f), "half the rolloff loses half the gain at the max distance");
    shape.rolloff = 0.0f;
    check(is_near(shape.get_gain(500.0f), 1.0f), "no rolloff keeps the gain");
    shape.rolloff = 1.0f;
    shape.falloff = audio_falloff::logarithmic;
    check(is_near(shape.get_gain(2.0f), 1.0f), "logarithmic has full gain at the min distance");
    check(is_near(shape.get_gain(4.0f), 0.5f) && is_near(shape.get_gain(8.0f), 0.25f),
          "logarithmic halves with every doubling of the distance");
    check(is_near(shape.get_gain(22.0f), 0.0f), "logarithmic is silent at the max distance");
    float previous = 1.0f;
    bool is_falling = true;
    for(float distance = 2.0f; distance <= 24.0f; distance += 0.25f)
    {
        const float gain = shape.get_gain(distance);
        is_falling = is_falling && gain <= previous && previous - gain < 0.15f;
        previous = gain;
    }
    check(is_falling, "logarithmic falls without a step or a rise");
    shape.range.min = 0.0f;
    check(shape.get_gain(0.0f) == 1.0f && shape.get_gain(0.5f) > 0.0f, "logarithmic without a min distance is heard near the source");
    shape.range = {2.0f, 22.0f};
    shape.falloff = audio_falloff::custom;
    check(is_near(shape.get_gain(12.0f), 1.0f), "a custom falloff without keys keeps the gain");
    shape.curve.add_point(0.8f, 0.0f);
    shape.curve.add_point(0.2f, 1.0f);
    check(is_near(shape.get_gain(1.0f), 0.8f) && is_near(shape.get_gain(12.0f), 0.5f), "a custom falloff follows its curve");
    check(is_near(shape.get_gain(500.0f), 0.2f), "the curve's last value holds past the max distance");
    shape.curve = make_default_falloff_curve();
    check(is_near(shape.get_gain(2.0f), 1.0f) && is_near(shape.get_gain(22.0f), 0.0f), "the default curve goes from full gain to silence");
    shape.range = {5.0f, 5.0f};
    check(is_near(shape.get_gain(50.0f), 1.0f), "a range without a length does not attenuate");
}

void test_cap_keeps_what_matters_most(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_cap_keeps_what_matters_most\n");
    const auto uid = generate_uuid();
    audio_voice_pool pool(4);
    auto music = pool.acquire(clip, loop(0, 0.5f));
    auto component = pool.acquire(clip, one_shot(5));
    const auto low = pool.play(clip, uid, one_shot(0));
    const auto mid = pool.play(clip, uid, one_shot(3));
    check(!music.get_source() && music.is_playing() && pool.is_playing(low), "a voice plays from the call on");
    pool.update(0.0f, 0.0f);
    check(music.get_source() && component.get_source() && pool.get_source(low) && pool.get_source(mid),
          "four voices are heard under a cap of four");
    check(pool.get_live_count() == 4 && pool.get_heard_count() == 4, "the counts cover owners' voices and one-shots");
    const auto high = pool.play(clip, uid, one_shot(10));
    pool.update(0.0f, 0.0f);
    check(pool.get_source(high) && !pool.is_alive(low), "a new voice at the cap takes the place of the lowest-priority one-shot");
    check(pool.is_alive(mid) && music.get_source() && component.get_source(), "it takes one place only");
    const auto quiet = pool.play(clip, uid, one_shot(0));
    const auto lower = pool.play(clip, uid, one_shot(-1));
    pool.update(0.0f, 0.0f);
    check(quiet != 0 && !pool.is_alive(quiet) && music.get_source(), "a loop keeps its place against a one-shot twice as loud");
    check(!pool.is_alive(lower), "a one-shot of a lower priority ends, however loud");
    check(pool.get_live_count() == 4 && pool.get_heard_count() == 4, "voices without a place are gone");
    music.set_volume(0.1f);
    const auto louder = pool.play(clip, uid, one_shot(0));
    pool.update(0.0f, 0.0f);
    check(pool.get_source(louder) && music.is_alive() && !music.get_source(), "one that is much louder takes a loop's source");
    check(music.is_playing() && pool.get_live_count() == 5 && pool.get_heard_count() == 4, "the loop goes on unheard");
    pool.stop(high);
    pool.update(0.0f, 0.0f);
    check(music.get_source() && pool.get_heard_count() == 4, "the loop is heard again once there is room");
}

/// Many quiet loops leave room for every louder one-shot, not for one of them.
void test_one_shots_share_the_cap_with_loops(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_one_shots_share_the_cap_with_loops\n");
    audio_voice_pool pool(4);
    std::vector<audio_voice_handle> loops;
    for(int i = 0; i < 4; ++i)
    {
        loops.push_back(pool.acquire(clip, loop(0, 0.01f)));
    }
    pool.update(0.0f, 0.0f);
    const auto first = pool.play(clip, generate_uuid(), one_shot(0, 0.9f));
    pool.update(0.0f, 0.0f);
    const auto second = pool.play(clip, generate_uuid(), one_shot(0, 0.5f));
    const auto third = pool.play(clip, generate_uuid(), one_shot(0, 0.4f));
    pool.update(0.0f, 0.0f);
    check(pool.get_source(first) && pool.get_source(second) && pool.get_source(third), "each one-shot takes a quiet loop's source");
    check(pool.get_heard_count() == 4 && pool.get_live_count() == 7, "the loops wait");
}

/// A script plays a sound and sets it up after: the cap judges it by all of it.
void test_cap_waits_for_the_setup(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_cap_waits_for_the_setup\n");
    audio_voice_pool pool(1);
    const auto near_sound = pool.play(clip, generate_uuid(), one_shot(0));
    pool.update(0.0f, 0.0f);
    auto params = one_shot(10);
    params.spatial = true;
    params.position = {30.0f, 0.0f, 0.0f};
    const auto far_sound = pool.play(clip, generate_uuid(), params);
    params.attenuation.range = {5.0f, 200.0f};
    pool.set_params(far_sound, params);
    pool.update(0.0f, 0.0f);
    check(pool.get_source(far_sound) && !pool.is_alive(near_sound), "a far sound of a high priority with a wide range is heard");
    const auto out_of_range = pool.play(clip, generate_uuid(), params);
    params.attenuation.range = {5.0f, 20.0f};
    pool.set_params(out_of_range, params);
    pool.update(0.0f, 0.0f);
    check(!pool.is_alive(out_of_range) && pool.get_source(far_sound), "one that nobody would hear takes no place");
}

void test_cap_goes_by_loudness_at_the_listener(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_cap_goes_by_loudness_at_the_listener\n");
    audio_voice_pool pool(2);
    auto near_voice = pool.acquire(clip, spatial_loop({2.0f, 0.0f, 0.0f}));
    auto far_voice = pool.acquire(clip, spatial_loop({0.0f, 0.0f, 9.0f}));
    pool.update(0.0f, 0.0f);
    check(is_near(near_voice.get_source()->get_volume(), 0.9f) && is_near(far_voice.get_source()->get_volume(), 0.2f),
          "the distance to the listener sets the gain");
    auto middle_voice = pool.acquire(clip, spatial_loop({0.0f, 6.0f, 0.0f}));
    pool.update(0.0f, 0.0f);
    check(middle_voice.get_source() && near_voice.get_source() && !far_voice.get_source(), "the farthest voice loses its source");
    pool.set_listener_position({0.0f, 0.0f, 9.0f});
    pool.update(0.0f, 0.0f);
    check(far_voice.get_source() != nullptr, "a voice the listener walked up to is heard again");
    check(pool.get_heard_count() == 2 && (!near_voice.get_source() || !middle_voice.get_source()),
          "one that went quiet lost its place to it");
    pool.set_listener_position({500.0f, 0.0f, 0.0f});
    pool.update(0.0f, 0.0f);
    auto close_by = pool.acquire(clip, spatial_loop({500.0f, 0.0f, 0.0f}));
    auto out_of_range = pool.acquire(clip, spatial_loop({900.0f, 0.0f, 0.0f}));
    pool.update(0.0f, 0.0f);
    check(close_by.get_source() && pool.get_heard_count() == 2, "a voice nobody hears goes first");
    check(!out_of_range.get_source() && out_of_range.is_playing(), "one that starts out of its range plays on unheard");
    far_voice.set_position({501.0f, 0.0f, 0.0f});
    pool.update(0.0f, 0.0f);
    check(far_voice.get_source() && close_by.get_source(), "a voice that moved up to the listener is heard again");
}

/// Two loops about as loud must not keep taking each other's source.
void test_equal_voices_keep_their_places(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_equal_voices_keep_their_places\n");
    audio_voice_pool pool(1);
    auto first = pool.acquire(clip, loop(0, 0.5f));
    pool.update(0.0f, 0.0f);
    auto second = pool.acquire(clip, loop(0, 0.5f));
    pool.update(0.0f, 0.0f);
    check(!first.get_source() && second.get_source(), "a new voice as loud takes the older one's source");
    int switches = 0;
    for(int frame = 0; frame < 10; ++frame)
    {
        first.set_volume(frame % 2 == 0 ? 0.6f : 0.4f);
        pool.update(0.0f, 0.0f);
        switches += first.get_source() ? 1 : 0;
    }
    check(switches == 0, "a waiting voice that is a little louder now and then stays waiting");
    first.set_volume(1.0f);
    pool.update(0.0f, 0.0f);
    check(!first.get_source(), "one exactly twice as loud and older does too");
    second.set_volume(0.4f);
    pool.update(0.0f, 0.0f);
    check(first.get_source() && !second.get_source(), "one that is clearly louder is heard");
}

/// What a voice does while it waits for a source.
void test_waiting_voices_count_on(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_waiting_voices_count_on\n");
    audio_voice_pool pool(1);
    auto looping = pool.acquire(clip, loop(0));
    auto once = pool.acquire(clip, one_shot(0));
    const auto loud = pool.play(clip, generate_uuid(), one_shot(5));
    pool.update(2.0f, 2.0f);
    check(pool.get_source(loud) && !looping.get_source() && !once.get_source(), "two owners' voices wait for one that matters more");
    check(looping.get_playback_position().count() == 0.0, "the frame before a voice started does not count");
    looping.set_playback_position(audio::duration_t(9.0));
    once.set_playback_position(audio::duration_t(4.0));
    pool.update(2.0f, 2.0f);
    check(is_near(float(looping.get_playback_position().count()), 1.0f), "a waiting loop starts over at the clip's end");
    check(is_near(float(once.get_playback_position().count()), 6.0f) && once.is_playing(), "a waiting voice counts on");
    check(is_near(float(once.get_playback_duration().count()), long_clip_seconds), "a waiting voice knows its clip's length");
    once.pause();
    auto fast = loop(0);
    fast.pitch = 2.0f;
    looping.set_params(fast);
    pool.update(2.0f, 2.0f);
    check(once.is_paused() && !once.is_playing() && is_near(float(once.get_playback_position().count()), 6.0f),
          "a paused one stays where it is");
    check(is_near(float(looping.get_playback_position().count()), 5.0f), "twice the pitch counts twice as fast");
    pool.update(2.0f, 0.0f);
    check(is_near(float(looping.get_playback_position().count()), 5.0f), "a device that stands still holds a waiting voice");
    pool.pause_all();
    check(looping.is_paused(), "a game pause holds a waiting voice");
    pool.update(2.0f, 2.0f);
    pool.resume_all();
    check(looping.is_playing() && once.is_paused(), "its end starts only what it held");
    check(is_near(float(looping.get_playback_position().count()), 5.0f), "a held voice did not count on");
    pool.stop(loud);
    pool.update(0.0f, 0.0f);
    check(looping.get_source() && !once.get_source(), "with room again the loop is heard, and the paused voice waits");
    check(looping.get_source()->get_playback_position().count() >= 4.9, "it is taken up where it was");
    check(is_near(looping.get_source()->get_volume(), 0.0f), "it starts silent, so that it does not click");
    pool.update(0.0f, 0.0f);
    check(is_near(looping.get_source()->get_volume(), 1.0f), "it has its gain back an update later");
    looping.reset();
    once.resume();
    pool.update(0.0f, 0.0f);
    check(once.get_source() && once.is_playing(), "a voice resumed while it waited is heard once there is room");
    const auto over = pool.play(clip, generate_uuid(), one_shot(5));
    pool.update(0.0f, 0.0f);
    check(pool.get_source(over) && !once.get_source(), "a voice waits again at the cap");
    pool.update(long_clip_seconds, long_clip_seconds);
    check(!once.is_alive() && !once.is_playing(), "a waiting voice ends where its clip ends");
}

/// A voice can be moved in its clip before the update that starts it.
void test_seek_before_the_start(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_seek_before_the_start\n");
    audio_voice_pool pool(4);
    auto middle = pool.acquire(clip, one_shot(0));
    auto past_end = pool.acquire(clip, one_shot(0));
    auto looping = pool.acquire(clip, loop(0));
    middle.set_playback_position(audio::duration_t(4.0));
    past_end.set_playback_position(audio::duration_t(long_clip_seconds * 2.0f));
    looping.set_playback_position(audio::duration_t(long_clip_seconds));
    pool.update(0.5f, 0.5f);
    check(middle.get_source() && middle.get_playback_position().count() >= 3.9, "a voice starts where it was set to");
    check(!past_end.is_alive(), "one set past its clip's end is over, and does not start from the front");
    check(looping.get_source() && looping.get_playback_position().count() < 1.0, "a loop set to its end starts over");
}

void test_changing_the_cap(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_changing_the_cap\n");
    audio_voice_pool pool(4);
    auto kept = pool.acquire(clip, loop(2));
    auto lost = pool.acquire(clip, loop(1));
    const auto ended = pool.play(clip, generate_uuid(), one_shot(0));
    pool.update(0.0f, 0.0f);
    pool.set_max_voices(1);
    pool.update(0.0f, 0.0f);
    check(kept.get_source() && !lost.get_source() && lost.is_alive() && !pool.is_alive(ended),
          "a lower cap keeps the voice that matters most");
    check(pool.get_heard_count() == 1 && pool.get_max_voices() == 1, "the new cap holds");
    pool.set_max_voices(-3);
    check(pool.get_max_voices() == 1, "the cap is never below one voice");
    pool.set_max_voices(8);
    pool.update(0.0f, 0.0f);
    check(lost.get_source() != nullptr, "a higher cap brings the waiting voice back");
}

void test_muted_and_stereo_gain(const std::shared_ptr<audio_clip>& clip, const std::shared_ptr<audio_clip>& stereo_clip)
{
    std::printf("test_muted_and_stereo_gain\n");
    audio_voice_pool pool(4);
    auto params = spatial_loop({6.0f, 0.0f, 0.0f});
    auto voice = pool.acquire(clip, params);
    auto stereo = pool.acquire(stereo_clip, params);
    pool.update(0.0f, 0.0f);
    check(is_near(voice.get_source()->get_volume(), 0.5f), "a spatial voice fades with the distance");
    check(is_near(stereo.get_source()->get_volume(), 1.0f), "a clip in stereo keeps its gain");
    params.mute = true;
    voice.set_params(params);
    pool.update(0.0f, 0.0f);
    check(is_near(voice.get_source()->get_volume(), 0.0f) && voice.is_playing(), "a muted voice plays on in silence");
    params.mute = false;
    params.spatial = false;
    voice.set_params(params);
    pool.update(0.0f, 0.0f);
    check(is_near(voice.get_source()->get_volume(), 1.0f), "a voice that is no longer spatial has its full gain");
}

void test_refused_one_shot_frees_nothing(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_refused_one_shot_frees_nothing\n");
    const auto limited = generate_uuid();
    audio_voice_pool pool(2);
    pool.set_clip_limit(limited, 0, 60.0f);
    const auto other = pool.play(clip, generate_uuid(), one_shot(0));
    const auto first = pool.play(clip, limited, one_shot(0));
    pool.update(0.0f, 0.0f);
    check(pool.get_source(other) && pool.get_source(first), "the pool fills to its cap");
    const auto refused = pool.play(clip, limited, one_shot(10));
    pool.update(0.0f, 0.0f);
    check(refused == 0, "a start inside the clip's minimum interval is refused");
    check(pool.is_playing(other) && pool.is_playing(first), "a refused start freed no voice");
    check(pool.get_live_count() == 2, "the live count is unchanged");
    pool.stop_all();
    check(pool.get_live_count() == 0, "stop_all frees every voice");
    check(pool.play(clip, limited, one_shot(0)) != 0, "stop_all forgets the clip limits");
}

void test_clip_limit_frees_only_its_own(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_clip_limit_frees_only_its_own\n");
    const auto coin = generate_uuid();
    audio_voice_pool pool(3);
    pool.set_clip_limit(coin, 2, 0.0f);
    auto music = pool.acquire(clip, one_shot(-5));
    const auto coin_1 = pool.play(clip, coin, one_shot(0));
    const auto coin_2 = pool.play(clip, coin, one_shot(0));
    check(music.is_alive() && coin_1 != 0 && coin_2 != 0, "the pool fills to its cap");
    const auto coin_3 = pool.play(clip, coin, one_shot(0));
    pool.update(0.0f, 0.0f);
    check(coin_3 != 0 && !pool.is_alive(coin_1), "the clip's oldest voice stops for the new one");
    check(music.get_source() != nullptr, "the lowest-ranked voice keeps its source");
    check(pool.is_playing(coin_2) && pool.get_live_count() == 3, "only one voice was freed");
}

void test_handles(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_handles\n");
    audio_voice_pool pool(4);
    auto params = one_shot(0, 0.8f);
    auto handle = pool.acquire(clip, params);
    pool.update(0.0f, 0.0f);
    check(handle.is_alive() && handle.get_source() != nullptr, "acquire returns a live voice");
    audio_voice_handle copy(handle);
    check(!copy.is_alive() && handle.is_alive(), "a copy is empty and the original keeps the voice");
    auto moved = std::move(handle);
    check(moved.is_alive() && !handle.is_alive() && pool.get_live_count() == 1, "a move hands the voice over");
    pool.set_bus_gains({0.5f, 1.0f, 1.0f});
    pool.update(0.0f, 0.0f);
    check(is_near(moved.get_source()->get_volume(), 0.4f), "the bus gain scales the voice gain");
    params.bus = audio_bus::music;
    moved.set_params(params);
    pool.update(0.0f, 0.0f);
    check(is_near(moved.get_source()->get_volume(), 0.8f), "a bus change changes the gain");
    moved.set_volume(0.25f);
    pool.update(0.0f, 0.0f);
    check(is_near(moved.get_source()->get_volume(), 0.25f), "a volume change changes the gain");
    moved.set_volume(std::nanf(""));
    pool.update(0.0f, 0.0f);
    check(is_near(moved.get_source()->get_volume(), 0.0f), "a NaN volume becomes silence");
    moved.reset();
    check(!moved.is_alive() && pool.get_live_count() == 0, "reset releases the voice");
    {
        auto scoped = pool.acquire(clip, {});
        check(pool.get_live_count() == 1, "a scoped handle holds a voice");
    }
    check(pool.get_live_count() == 0, "a destroyed handle releases its voice");
    audio_voice_handle survivor;
    {
        audio_voice_pool short_lived(2);
        survivor = short_lived.acquire(clip, {});
        check(survivor.is_alive(), "a handle from a second pool is live");
    }
    check(!survivor.is_alive() && survivor.get_source() == nullptr, "a handle that outlives its pool is empty");
    survivor.set_volume(0.5f);
    survivor.set_params({});
    survivor.resume();
    survivor.reset();
    check(true, "calls on a handle that outlived its pool do nothing");
    check(pool.play(std::make_shared<audio_clip>(), generate_uuid(), one_shot(0)) == 0,
          "a clip without a sound takes no voice");
    check(!pool.acquire(std::make_shared<audio_clip>(), {}).is_alive() && !pool.acquire(nullptr, {}).is_alive(),
          "an owner gets no voice for it either");
    check(pool.get_live_count() == 0, "the live count is unchanged");
}

void test_distance_range()
{
    std::printf("test_distance_range\n");
    const auto kept = clamp_audio_range({2.0f, 50.0f});
    check(kept.min == 2.0f && kept.max == 50.0f, "an ordered range is kept");
    const auto negative = clamp_audio_range({-3.0f, 10.0f});
    check(negative.min == 0.0f && negative.max == 10.0f, "a negative min becomes 0");
    const auto inverted = clamp_audio_range({30.0f, 10.0f});
    check(inverted.min == 10.0f && inverted.max == 10.0f, "a min past max comes down to max");
}

void test_voice_params(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_voice_params\n");
    audio_voice_pool pool(2);
    auto params = one_shot(0);
    params.spatial = true;
    params.position = {20.0f, 0.0f, 0.0f};
    params.loop = true;
    const auto id = pool.play(clip, generate_uuid(), params);
    pool.update(0.0f, 0.0f);
    check(pool.get_source(id) && is_near(pool.get_source(id)->get_volume(), 0.0f),
          "a one-shot out of its range plays silent while there is room");
    check(!pool.get_params(id)->loop, "a one-shot never loops");
    params.attenuation.range = {10.0f, 30.0f};
    params.pitch = 100.0f;
    pool.set_params(id, params);
    pool.update(0.0f, 0.0f);
    check(is_near(pool.get_source(id)->get_volume(), 0.5f), "a new range changes the gain");
    check(is_near(pool.get_source(id)->get_pitch(), audio_max_pitch), "a new pitch reaches the source");
    check(is_near(pool.get_params(id)->pitch, audio_max_pitch) && !pool.get_params(id)->loop, "the settings are made usable");
    pool.fade_to(id, 0.0f, 1.0f, false);
    pool.update(3.0f, 3.0f);
    check(is_near(pool.get_params(id)->volume, 1.0f), "the frame that starts a fade does not count for it");
    pool.update(0.5f, 0.5f);
    pool.set_params(id, *pool.get_params(id));
    pool.update(0.25f, 0.25f);
    check(is_near(pool.get_params(id)->volume, 0.25f), "changing the settings does not end a fade");
    pool.stop(id);
    pool.set_params(id, params);
    check(pool.get_live_count() == 0 && pool.get_params(id) == nullptr, "settings of a finished voice do nothing");
}

void test_update_frees_finished(const std::shared_ptr<audio_clip>& short_clip)
{
    std::printf("test_update_frees_finished\n");
    audio_voice_pool pool(4);
    const auto id = pool.play(short_clip, generate_uuid(), one_shot(0));
    check(id != 0, "the short clip starts");
    const float poll_seconds = std::chrono::duration<float>(reap_poll).count();
    const auto deadline = std::chrono::steady_clock::now() + reap_timeout;
    while(pool.is_playing(id) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(reap_poll);
        pool.update(poll_seconds, poll_seconds);
    }
    check(!pool.is_playing(id) && pool.get_live_count() == 0, "update frees a voice that finished");
    const auto faded = pool.play(short_clip, generate_uuid(), one_shot(0));
    pool.fade_to(faded, 0.0f, 0.0f, true);
    pool.update(0.0f, 0.0f);
    check(!pool.is_playing(faded), "a fade that stops at its end frees the voice");
}

void test_component_voices(rtti::context& ctx, const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_component_voices\n");
    auto& system = ctx.get_cached<audio_system>();
    auto& pool = system.get_voices();
    pool.stop_all();
    audio_source_component no_clip;
    check(!no_clip.play() && pool.get_live_count() == 0, "a source without a clip takes no voice");
    audio_source_component empty_clip;
    empty_clip.set_clip(asset_handle<audio_clip>::get_empty());
    check(!empty_clip.play() && pool.get_live_count() == 0, "a source with an empty clip takes no voice");
    audio_source_component source;
    source.set_clip(make_clip_handle(ctx, clip));
    source.set_priority(7);
    source.set_volume(0.8f);
    check(source.play() && source.is_playing(), "a source with a clip plays");
    constexpr int cap = 8;
    pool.set_max_voices(cap);
    pool.update(0.0f, 0.0f);
    check(source.has_source(), "it is heard from the next update");
    check(pool.get_live_count() == 1, "the source's voice lives in the system's pool");
    audio_source_component copy = source;
    check(!copy.has_source() && source.has_source(), "a copied source does not take the voice");
    std::vector<uint64_t> fillers;
    for(int i = 1; i < cap; ++i)
    {
        fillers.push_back(pool.play(clip, generate_uuid(), one_shot(5)));
    }
    pool.update(0.0f, 0.0f);
    check(pool.get_heard_count() == std::size_t(cap), "one-shots fill the pool to the cap");
    pool.play(clip, generate_uuid(), one_shot(5));
    pool.update(0.0f, 0.0f);
    check(source.has_source() && !pool.is_alive(fillers.front()), "the cap freed the oldest one-shot, not the source");
    source.set_priority(1);
    pool.play(clip, generate_uuid(), one_shot(5));
    pool.update(0.0f, 0.0f);
    check(!source.has_source() && source.is_playing(), "a source whose priority dropped below the one-shots plays on unheard");
    source.set_playback_position(audio::duration_t(3.0));
    pool.update(1.0f, 1.0f);
    check(is_near(float(source.get_playback_position().count()), 4.0f), "its playback position goes on");
    source.set_priority(9);
    pool.update(0.0f, 0.0f);
    check(source.has_source(), "it is heard again once its priority is higher");
    source.set_spatial(true);
    source.set_falloff(audio_falloff::logarithmic);
    source.set_range({2.0f, 200.0f});
    source.set_position({4.0f, 0.0f, 0.0f});
    pool.update(0.0f, 0.0f);
    check(source.get_falloff() == audio_falloff::logarithmic && source.get_range().max == 200.0f, "the falloff settings are kept");
    pool.stop_all();
    check(source.play(), "a source whose voice ended plays again on a new one");
    pool.update(0.0f, 0.0f);
    check(source.has_source() && pool.get_live_count() == 1, "it is heard again");
    check(source.play(), "a source that plays starts over");
    pool.update(0.0f, 0.0f);
    check(source.has_source() && pool.get_live_count() == 1, "it holds one voice");
    source.stop();
    check(!source.has_source() && pool.get_live_count() == 0, "stop releases the voice");
}

/// A game pause holds the playing voices, and its end starts only those again.
void test_pause_all_resumes_only_held(const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_pause_all_resumes_only_held\n");
    audio_voice_pool pool(4);
    const auto playing = pool.play(clip, generate_uuid(), one_shot(0));
    auto paused = pool.acquire(clip, loop(0));
    pool.update(0.0f, 0.0f);
    paused.pause();
    pool.pause_all();
    check(pool.get_source(playing)->is_paused() && paused.get_source()->is_paused(), "a game pause holds every voice");
    pool.resume_all();
    check(pool.get_source(playing)->is_playing(), "its end starts the voice it held");
    check(paused.get_source()->is_paused(), "a voice paused before it stays paused");
    pool.update(0.0f, 0.0f);
    check(pool.get_source(playing)->is_playing() && paused.get_source()->is_paused(), "an update changes neither");
    const auto fresh = pool.play(clip, generate_uuid(), one_shot(0));
    pool.pause_all();
    pool.update(0.0f, 0.0f);
    check(pool.is_alive(fresh) && !pool.get_source(fresh), "a one-shot played as the game pauses waits for its end");
    pool.resume_all();
    pool.update(0.0f, 0.0f);
    check(pool.get_source(fresh) && pool.get_source(fresh)->is_playing(), "then it plays");
    pool.stop_all();
}

/// A paused device stands in for a lost one: no backend can be told to disconnect, and in both nothing mixes.
void test_unheard_voices_end_while_nothing_mixes(audio::device& device, const std::shared_ptr<audio_clip>& clip)
{
    std::printf("test_unheard_voices_end_while_nothing_mixes\n");
    audio_voice_pool pool(8);
    const auto heard = pool.play(clip, generate_uuid(), one_shot(0));
    pool.update(0.0f, 0.0f);
    const auto deadline = std::chrono::steady_clock::now() + reap_timeout;
    while(pool.get_source(heard)->get_playback_position().count() <= 0 && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(reap_poll);
    }
    check(pool.get_source(heard)->get_playback_position().count() > 0, "a voice on a running device gets under way");
    check(device.pause(), "the null backend pauses");
    const auto unheard = pool.play(clip, generate_uuid(), one_shot(0));
    auto unheard_owned = pool.acquire(clip, one_shot(0));
    auto unheard_loop = pool.acquire(clip, loop(0));
    pool.update(0.0f, 0.0f);
    check(pool.get_source(unheard)->is_playing(), "a one-shot with nothing mixing it waits as playing");
    pool.release_unheard_voices();
    check(!pool.is_playing(unheard), "a one-shot nobody heard ends");
    check(!unheard_owned.is_alive(), "a component voice nobody heard ends, and its handle goes empty");
    check(unheard_loop.is_alive(), "a loop waits for the device");
    check(pool.is_playing(heard), "a voice under way waits and carries on");
    check(pool.get_live_count() == 2, "only the unheard voices were freed");
    pool.stop_all();
    device.resume();
}

void test_device_watch_paces_attempts()
{
    std::printf("test_device_watch_paces_attempts\n");
    constexpr float step = 0.25f;
    constexpr float watched_seconds = 40.0f;
    audio_device_watch watch;
    const auto connected = watch.update(true, step);
    check(!connected.is_newly_lost && !connected.should_reconnect && !watch.is_lost(), "a connected device needs nothing");
    std::vector<float> attempts;
    int losses = 0;
    for(float now = 0.0f; now < watched_seconds; now += step)
    {
        const auto action = watch.update(false, step);
        losses += action.is_newly_lost ? 1 : 0;
        if(action.should_reconnect)
        {
            attempts.push_back(now);
        }
    }
    check(losses == 1 && watch.is_lost(), "the loss is reported once");
    const std::vector<float> expected{0.0f, 1.0f, 3.0f, 7.0f, 15.0f, 23.0f, 31.0f, 39.0f};
    check(attempts == expected, "the first attempt comes at once, the waits double and stop growing at the limit");
    check(!watch.update(true, step).should_reconnect && !watch.is_lost(), "a device that returned ends the loss");
    const auto lost_again = watch.update(false, step);
    check(lost_again.is_newly_lost && lost_again.should_reconnect, "the next loss starts over with an attempt at once");
    check(!watch.update(false, step).should_reconnect, "then it waits again");
}

void run_audio_voice_pool_suite(rtti::context& ctx)
{
    RUN_CASE(test_rank_order());
    RUN_CASE(test_falloff_shapes());
    RUN_CASE(test_distance_range());
    RUN_CASE(test_device_watch_paces_attempts());
    for(const auto backend : audio::get_available_backends())
    {
        std::printf("backend: %s\n", audio::get_backend_name(backend));
        audio::device_config config;
        config.backend = backend;
        config.id = audio::null_device_id;
        std::unique_ptr<audio::device> device;
        try
        {
            device = std::make_unique<audio::device>(config);
        }
        catch(const audio::exception& e)
        {
            skipped(std::string("No audio device opened, so the device checks did not run: ") + e.what());
        }
        if(device)
        {
            std::printf("  device: %s\n", device->get_device_id().c_str());
            // Sources must be gone before the device closes: every pool below is scoped inside this block.
            const auto clip = make_clip(long_clip_seconds);
            const auto short_clip = make_clip(short_clip_seconds);
            RUN_CASE(test_cap_keeps_what_matters_most(clip));
            RUN_CASE(test_one_shots_share_the_cap_with_loops(clip));
            RUN_CASE(test_cap_waits_for_the_setup(clip));
            RUN_CASE(test_cap_goes_by_loudness_at_the_listener(clip));
            RUN_CASE(test_equal_voices_keep_their_places(clip));
            RUN_CASE(test_waiting_voices_count_on(clip));
            RUN_CASE(test_seek_before_the_start(clip));
            RUN_CASE(test_changing_the_cap(clip));
            RUN_CASE(test_muted_and_stereo_gain(clip, make_clip(long_clip_seconds, 2)));
            RUN_CASE(test_refused_one_shot_frees_nothing(clip));
            RUN_CASE(test_clip_limit_frees_only_its_own(clip));
            RUN_CASE(test_handles(clip));
            RUN_CASE(test_voice_params(clip));
            RUN_CASE(test_update_frees_finished(short_clip));
            RUN_CASE(test_component_voices(ctx, clip));
            RUN_CASE(test_pause_all_resumes_only_held(clip));
            RUN_CASE(test_unheard_voices_end_while_nothing_mixes(*device, clip));
            ctx.get_cached<audio_system>().get_voices().stop_all();
        }
    }
}

} // namespace

REGISTER_TEST_SUITE("audio voice pool", run_audio_voice_pool_suite, {.lane = ::unravel::suite_lane::exclusive})
