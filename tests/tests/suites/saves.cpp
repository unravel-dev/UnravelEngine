/*
 * Validation suite for the files a player keeps: preferences and save slots.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "saves"
 *
 * These pin, with user:/ in a temp folder:
 *   - the atomic writer: a new file, a replaced one with its previous copy kept, no temporary file left, a stale
 *     temporary file overwritten, a missing folder failing without a file;
 *   - the user file queue: jobs in the order asked for, a throw as a failed job with its message, the end of play
 *     cancelling reads, finishing writes and forgetting the play's ids, the single-threaded mode running queued
 *     jobs when the app goes to the background, reasons written as sentences;
 *   - preferences: typed values round trip (NaN and infinity refused), a key of another type reads the fallback,
 *     the same value queues no write, a broken file falls back to its previous copy, a newer format does not read,
 *     reload reads the file user:/ names now and keeps the values when it names the same file;
 *   - save slots: slot names (normalized by every operation, refused ones failing without a file), the document's
 *     header and data round trip, a read after a write reads the new
 *     file, the previous copy kept and read when the save is damaged, a missing slot, a delete, newer versions and
 *     formats refused without falling back, a file over the size limit refused, the listing;
 *   - a float that is not finite in a save's data is left out, and the members after it read.
 */

#include "../tests.h"

#include <engine/engine.h>
#include <engine/saves/preferences.h>
#include <engine/saves/save_slots.h>
#include <engine/saves/user_file_queue.h>

#include <concurrency/threading_mode.h>
#include <filesystem/atomic_file.h>
#include <filesystem/filesystem.h>
#include <serialization/serialization.h>

#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// A game's data, as a script's would be saved.
struct test_progress
{
    int32_t level{};
    float health{};
    std::string name;
};

SAVE_INLINE(test_progress)
{
    try_save(ar, ser20::make_nvp("level", obj.level));
    try_save(ar, ser20::make_nvp("health", obj.health));
    try_save(ar, ser20::make_nvp("name", obj.name));
}

LOAD_INLINE(test_progress)
{
    try_load(ar, ser20::make_nvp("level", obj.level));
    try_load(ar, ser20::make_nvp("health", obj.health));
    try_load(ar, ser20::make_nvp("name", obj.name));
}

auto get_queue() -> user_file_queue&
{
    return engine::context().get_cached<user_file_queue>();
}

auto read_whole_file(const fs::path& file) -> std::string
{
    std::ifstream stream(file, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

void write_whole_file(const fs::path& file, const std::string& text)
{
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream << text;
}

auto make_progress_document(int32_t version, const test_progress& progress) -> std::string
{
    return save_slots::make_document(save_slots::make_header(version),
                                     [&](ser20::oarchive_associative_t& ar)
                                     {
                                         try_save(ar, ser20::make_nvp(SAVE_DATA_KEY, progress));
                                     });
}

auto read_progress(const std::string& document, test_progress& progress) -> bool
{
    return save_slots::read_data(document,
                                 [&](ser20::iarchive_associative_t& ar)
                                 {
                                     return try_load(ar, ser20::make_nvp(SAVE_DATA_KEY, progress));
                                 });
}

/// Writes @p progress to @p slot and waits for the write.
void write_progress(save_slots& slots, const std::string& slot, int32_t version, const test_progress& progress)
{
    const auto id = slots.write(slot, make_progress_document(version, progress));
    get_queue().finish_all();
    check(get_queue().get_state(id) == user_file_state::done, "the save " + slot + " is written");
}

void test_atomic_writer(const fs::path& temp)
{
    const auto folder = temp / "atomic";
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const auto file = folder / "file.txt";
    const auto previous = folder / "file.txt.bak";

    fs::write_file_atomically(file, "first", ec, &previous);
    check(!ec && read_whole_file(file) == "first", "a new file is written");
    check(!fs::exists(previous, ec), "a new file has no previous copy");
    check(!fs::exists(fs::get_atomic_temporary_path(file), ec), "no temporary file is left");

    fs::write_file_atomically(file, "second", ec, &previous);
    check(!ec && read_whole_file(file) == "second", "a file is replaced");
    check(read_whole_file(previous) == "first", "the replaced file becomes the previous copy");

    fs::write_file_atomically(file, "third", ec);
    check(!ec && read_whole_file(file) == "third" && read_whole_file(previous) == "first",
          "without a previous path the previous copy is left alone");

    write_whole_file(fs::get_atomic_temporary_path(file), "left by a crash, longer than the new text");
    fs::write_file_atomically(file, "fourth", ec);
    check(!ec && read_whole_file(file) == "fourth", "a temporary file a crash left behind is overwritten");

    fs::write_file_atomically(file, {}, ec);
    check(!ec && fs::exists(file, ec) && fs::file_size(file, ec) == 0, "an empty text writes an empty file");

    const auto missing = folder / "missing" / "file.txt";
    fs::write_file_atomically(missing, "text", ec);
    check(bool(ec), "a file in a folder that does not exist fails");
    fs::error_code exists_ec;
    check(!fs::exists(missing, exists_ec) && !fs::exists(fs::get_atomic_temporary_path(missing), exists_ec),
          "a failed write leaves no file");
}

void test_queue_order_and_failures()
{
    auto& queue = get_queue();
    std::vector<int> order;
    std::vector<uint32_t> ids;
    for(int index = 0; index < 8; ++index)
    {
        ids.push_back(queue.push("Saves/Test",
                                 user_file_queue::at_play_end::finish,
                                 true,
                                 [&order, index]() -> user_file_outcome
                                 {
                                     order.push_back(index);
                                     return {};
                                 }));
    }
    check(queue.get_state(ids.back()) == user_file_state::queued, "a job behind another waits");
    queue.finish_all();
    check(queue.is_idle(), "finish_all runs every job");
    check(order == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7}, "jobs run in the order they were asked for");
    check(queue.get_state(ids.front()) == user_file_state::done, "an ended job keeps its state");

    const auto thrown = queue.push("Saves/Test",
                                   user_file_queue::at_play_end::finish,
                                   true,
                                   []() -> user_file_outcome
                                   {
                                       throw std::runtime_error("The test job failed.");
                                   });
    const auto unkept = queue.push("Saves/Test",
                                   user_file_queue::at_play_end::finish,
                                   false,
                                   []() -> user_file_outcome
                                   {
                                       return {};
                                   });
    queue.finish_all();
    check(queue.get_state(thrown) == user_file_state::failed, "a throw ends the job failed");
    check_eq(queue.get_error(thrown), "The test job failed.", "a throw's message is the job's error");
    check(queue.is_ended(unkept), "a job that keeps no outcome reads as ended");
    check(queue.get_state(0) == user_file_state::cancelled, "the id 0 is no job");

    bool forgotten_ran = false;
    const auto forgotten = queue.push("Saves/Test",
                                      user_file_queue::at_play_end::finish,
                                      true,
                                      [&forgotten_ran]() -> user_file_outcome
                                      {
                                          forgotten_ran = true;
                                          return {};
                                      });
    queue.forget(forgotten);
    check(queue.get_state(forgotten) == user_file_state::cancelled, "a job forgotten while queued reads cancelled");
    queue.finish_all();
    check(forgotten_ran, "a job forgotten while queued still runs to its end");
    check(queue.get_state(forgotten) == user_file_state::cancelled,
          "a job forgotten while queued keeps no outcome once it ends");

    // A delete nobody waits for any more that fails is logged, and its outcome is not kept.
    const auto forgotten_failure = queue.push("Saves/Test",
                                              user_file_queue::at_play_end::finish,
                                              true,
                                              []() -> user_file_outcome
                                              {
                                                  return {user_file_state::failed,
                                                          "The forgotten test delete failed, as the test asks."};
                                              });
    queue.forget(forgotten_failure);
    queue.finish_all();
    check(queue.get_state(forgotten_failure) == user_file_state::cancelled && queue.get_error(forgotten_failure).empty(),
          "a forgotten job that fails keeps no outcome");
}

void test_queue_play_end(rtti::context& ctx)
{
    auto& queue = get_queue();
    save_slots slots;
    const auto before_play = queue.push("Saves/Test",
                                        user_file_queue::at_play_end::cancel,
                                        true,
                                        []() -> user_file_outcome
                                        {
                                            return {};
                                        });
    queue.finish_all();

    queue.on_play_begin(ctx);
    bool has_written = false;
    const auto write = queue.push("Saves/Test",
                                  user_file_queue::at_play_end::finish,
                                  true,
                                  [&has_written]() -> user_file_outcome
                                  {
                                      has_written = true;
                                      return {};
                                  });
    const auto read = slots.read("missing-slot", 1);
    queue.on_play_end(ctx);
    queue.finish_all();

    check(has_written, "a write asked for during play runs when play ends");
    check(queue.get_state(write) == user_file_state::cancelled, "the play's ids are forgotten when it ends");
    check(queue.get_state(read) == user_file_state::cancelled, "a read asked for during play is cancelled");
    check(!slots.take_read(read).has_value(), "a cancelled read gives nothing");
    check(queue.get_state(before_play) == user_file_state::done, "a job from before play keeps its state");
}

/// Turns the single-threaded mode on for its lifetime and restores what it was.
class saves_single_threaded_scope
{
public:
    saves_single_threaded_scope() : was_on_(is_single_threaded())
    {
        set_single_threaded(true);
    }

    ~saves_single_threaded_scope()
    {
        set_single_threaded(was_on_);
    }

    saves_single_threaded_scope(const saves_single_threaded_scope&) = delete;
    auto operator=(const saves_single_threaded_scope&) -> saves_single_threaded_scope& = delete;

private:
    bool was_on_ = false;
};

void test_queue_background(rtti::context& ctx)
{
    auto& queue = get_queue();
    const saves_single_threaded_scope single_threaded;
    bool has_run = false;
    const auto id = queue.push("Saves/Test",
                               user_file_queue::at_play_end::finish,
                               true,
                               [&has_run]() -> user_file_outcome
                               {
                                   has_run = true;
                                   return {};
                               });
    queue.on_app_enter_background(ctx);
    check(has_run && queue.get_state(id) == user_file_state::done && queue.is_idle(),
          "in the single-threaded mode the queued jobs run when the app goes to the background");
    queue.forget(id);
    check(queue.get_state(id) == user_file_state::cancelled, "a forgotten outcome reads cancelled");
}

void test_reason_sentences()
{
    check_eq(make_reason_sentence("no such file or directory"), "No such file or directory.",
             "a reason is capitalized and ends with a period");
    check_eq(make_reason_sentence("Access is denied.\r\n"), "Access is denied.", "a reason keeps its own period");
    check_eq(make_reason_sentence("  "), "The reason is unknown.", "an empty reason says so");
}

void test_preference_values()
{
    preferences prefs;
    check(prefs.set_int("volume", 7), "an int is set");
    check(prefs.set_float("sensitivity", -2.5f), "a float is set");
    check(prefs.set_bool("subtitles", true), "a bool is set");
    check(prefs.set_string("language", "fr"), "a string is set");
    check(prefs.get_int("volume", 0) == 7, "an int reads back");
    check(prefs.get_float("sensitivity", 0.0f) == -2.5f, "a float reads back");
    check(prefs.get_bool("subtitles", false), "a bool reads back");
    check_eq(prefs.get_string("language", ""), "fr", "a string reads back");
    check(prefs.get_int("missing", 42) == 42, "a missing key reads the fallback");
    check(prefs.get_float("volume", 1.5f) == 1.5f, "a key of another type reads the fallback");
    check(prefs.set_string("volume", "loud") && prefs.get_int("volume", 3) == 3 &&
              prefs.get_string("volume", "") == "loud",
          "setting another type replaces the value");
    check(!prefs.set_float("bad", std::numeric_limits<float>::quiet_NaN()), "NaN is refused");
    check(!prefs.set_float("bad", std::numeric_limits<float>::infinity()), "infinity is refused");
    check(!prefs.set_int("", 1), "an empty key is refused");
    check(!prefs.has_key("bad"), "a refused value leaves no key");
    prefs.delete_key("subtitles");
    check(!prefs.has_key("subtitles"), "a deleted key is gone");
    prefs.delete_all();
    check(prefs.get_values().empty(), "delete_all forgets every key");
}

void test_preference_documents(const fs::path& temp)
{
    preference_values values;
    values["volume"] = int32_t(-12);
    values["min int"] = std::numeric_limits<int32_t>::min();
    values["tiny"] = 1.0e-30f;
    values["huge"] = 3.0e38f;
    values["third"] = 1.0f / 3.0f;
    values["on"] = true;
    values["off"] = false;
    values["quote"] = std::string("say \"hi\"\n\\ \xC3\xA9");
    values["empty"] = std::string();
    values["key.with/odd chars"] = int32_t(1);
    preference_values read;
    check(preferences::read_document(preferences::make_document(values), read), "a preferences document reads");
    check(read == values, "every value round trips with its type");

    preference_values untouched{{"kept", int32_t(1)}};
    check(!preferences::read_document("{not json", untouched) && untouched.size() == 1,
          "a broken document does not read and leaves the values");
    check(!preferences::read_document(R"({"preferences":{"format":2,"ints":{"a":1}}})", untouched),
          "a document of a newer format does not read");

    const auto folder = temp / "preferences";
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const auto file = folder / "preferences.cfg";
    const auto previous = preferences::get_previous_path(file);
    write_whole_file(previous, preferences::make_document(values));
    write_whole_file(file, "{\"preferences\":{\"ints\":{\"vol");
    check(preferences::read_file(file, read) && read == values, "a broken file falls back to its previous copy");
    write_whole_file(previous, "broken too");
    check(!preferences::read_file(file, read) && read.empty(), "a broken file and copy read nothing");
}

void test_preferences_service(const fs::path& temp)
{
    auto& queue = get_queue();
    fs::add_path_protocol("user", temp / "user-a");
    {
        preferences prefs;
        prefs.init(engine::context());
        check(prefs.get_values().empty(), "a game without a file has no preferences");
        prefs.set_int("volume", 5);
        prefs.save();
        queue.finish_all();
        const auto file = fs::resolve_protocol(PREFERENCES_PATH);
        fs::error_code ec;
        check(fs::exists(file, ec), "save writes the file, with its folder");

        prefs.set_int("volume", 5);
        prefs.save();
        check(queue.is_idle(), "setting the value a key has queues no write");

        prefs.set_int("volume", 6);
        prefs.save();
        queue.finish_all();
        preference_values previous;
        check(preferences::read_document(read_whole_file(preferences::get_previous_path(file)), previous) &&
                  hpp::get<int32_t>(previous["volume"]) == 5,
              "a write keeps the previous file as its copy");

        prefs.set_int("volume", 8);
        prefs.reload();
        check(prefs.get_int("volume", 0) == 8, "reload of the same file keeps the values its queued write holds");
        queue.finish_all();

        prefs.set_int("volume", 9);
        fs::add_path_protocol("user", temp / "user-b");
        prefs.reload();
        queue.finish_all();
        preference_values written;
        check(preferences::read_document(read_whole_file(file), written) && hpp::get<int32_t>(written["volume"]) == 9,
              "reload writes what changed to the file read last");
        check(prefs.get_values().empty() && prefs.get_file() == fs::resolve_protocol(PREFERENCES_PATH),
              "reload reads the file user:/ names now");
        prefs.set_bool("subtitles", true);
        prefs.deinit(engine::context());
        queue.finish_all();
    }
    preferences next;
    next.init(engine::context());
    check(next.get_bool("subtitles", false), "deinit writes what changed, and the next run reads it");
    const auto deleted = next.delete_file();
    queue.finish_all();
    fs::error_code ec;
    check(!fs::exists(next.get_file(), ec) && next.get_values().empty(), "delete_file deletes the file");
    check(deleted != 0 && queue.get_state(deleted) == user_file_state::done, "the delete keeps its outcome: done");
    queue.forget(deleted);
    const auto deleted_again = next.delete_file();
    queue.finish_all();
    check(queue.get_state(deleted_again) == user_file_state::not_found,
          "a delete with no file to delete ends not found");
    queue.forget(deleted_again);
}

void test_slot_names()
{
    check_eq(save_slots::normalize("Slot_1-A"), "slot_1-a", "a slot name is lower case");
    check_eq(save_slots::normalize(std::string(MAX_SLOT_NAME_SIZE, 'a')), std::string(MAX_SLOT_NAME_SIZE, 'a'),
             "a name of the longest length is kept");
    for(const char* name : {"", "has space", "dot.dot", "../up", "slash/", "back\\", "colon:", "\xC3\xA9t\xC3\xA9"})
    {
        check(save_slots::normalize(name).empty(), std::string("the slot name '") + name + "' is refused");
    }
    check(save_slots::normalize(std::string(MAX_SLOT_NAME_SIZE + 1, 'a')).empty(), "a name too long is refused");
}

void test_save_documents()
{
    const test_progress progress{12, 0.75f, "Ada \"the\" Hero"};
    const auto document = make_progress_document(3, progress);
    save_header header;
    check(save_slots::read_header(document, header), "a save's header reads");
    check(header.format == SAVE_FORMAT && header.version == 3, "the header has the format and the data version");
    check(!header.engine_version.empty() && header.written.size() == 20 && header.written.back() == 'Z',
          "the header has the engine version and the time in UTC");
    test_progress read;
    check(read_progress(document, read), "a save's data reads");
    check(read.level == 12 && read.health == 0.75f && read.name == progress.name, "the data round trips");
    check(!save_slots::read_header("{\"data\":{}}", header), "a document without a header does not read");
    check(!save_slots::read_header("garbage", header), "garbage does not read");
}

void test_non_finite_floats()
{
    for(const float value : {std::numeric_limits<float>::quiet_NaN(),
                             std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity()})
    {
        const auto document = make_progress_document(1, {3, value, "after"});
        check(document.find("health") == std::string::npos, "a float that is not finite is left out of the document");
        test_progress read;
        read.health = 0.25f;
        check(read_progress(document, read) && read.health == 0.25f && read.level == 3 && read.name == "after",
              "the document reads, the float keeps the value it held, and the members after it read");
    }
}

void test_slot_files(const fs::path& temp)
{
    auto& queue = get_queue();
    fs::add_path_protocol("user", temp / "user-saves");
    save_slots slots;
    fs::error_code ec;

    const auto missing = slots.read("slot1", 1);
    queue.finish_all();
    check(queue.get_state(missing) == user_file_state::not_found, "a slot without a save reads not found");
    check(!slots.exists("slot1"), "a slot without a save does not exist");

    const auto write = slots.write("slot1", make_progress_document(1, {1, 1.0f, "first"}));
    const auto read = slots.read("slot1", 1);
    queue.finish_all();
    check(queue.get_state(write) == user_file_state::done, "a save is written");
    auto found = slots.take_read(read);
    test_progress progress;
    check(found.has_value() && read_progress(found->document, progress) && progress.name == "first",
          "a read asked for after a write reads the new save");
    check(!slots.take_read(read).has_value(), "a read is taken once");
    check(slots.exists("slot1"), "a written slot exists");

    write_progress(slots, "slot1", 1, {2, 1.0f, "second"});
    const auto folder = save_slots::get_folder();
    const auto file = folder / "slot1.sav";
    const auto previous = folder / "slot1.sav.bak";
    check(read_progress(read_whole_file(previous), progress) && progress.name == "first",
          "a write keeps the previous save as its copy");

    const auto text = read_whole_file(file);
    write_whole_file(file, text.substr(0, text.size() / 2));
    auto fallback = slots.read("slot1", 1);
    queue.finish_all();
    found = slots.take_read(fallback);
    check(found.has_value() && read_progress(found->document, progress) && progress.name == "first",
          "a damaged save reads its previous copy");

    write_whole_file(previous, "damaged too");
    const auto broken = slots.read("slot1", 1);
    queue.finish_all();
    check(queue.get_state(broken) == user_file_state::failed && !queue.get_error(broken).empty(),
          "a damaged save without a good copy fails with a reason");

    write_progress(slots, "slot2", 1, {1, 1.0f, "old"});
    write_progress(slots, "slot2", 5, {5, 1.0f, "newer"});
    const auto newer = slots.read("slot2", 4);
    queue.finish_all();
    check(queue.get_state(newer) == user_file_state::failed, "a save of a newer version is refused");
    check(queue.get_error(newer).find("newer version of the game") != std::string::npos,
          "the refusal says a newer game wrote it");
    check(!slots.take_read(newer).has_value(), "a refused save is not replaced by its older copy");

    write_progress(slots, "Slot5", 1, {5, 1.0f, "mixed case"});
    check(slots.exists("SLOT5") && fs::exists(folder / "slot5.sav", ec), "every operation normalizes the slot");
    const auto escaping = slots.write("../escaped", make_progress_document(1, {}));
    const auto empty = slots.read("", 1);
    queue.finish_all();
    check(queue.get_state(escaping) == user_file_state::failed &&
              queue.get_error(escaping).find("is not a save name") != std::string::npos,
          "a refused slot name fails with a reason");
    check(!fs::exists(folder.parent_path() / "escaped.sav", ec), "a refused slot name writes no file");
    check(queue.get_state(empty) == user_file_state::failed, "an empty slot name fails");
    check(!slots.exists("../escaped"), "a refused slot name does not exist");
    const auto dropped = slots.read("slot5", 1);
    queue.finish_all();
    slots.drop_read(dropped);
    check(!slots.take_read(dropped).has_value() && queue.get_state(dropped) == user_file_state::cancelled,
          "a dropped read leaves nothing behind");
    slots.remove("slot5");
    queue.finish_all();

    save_header future_format = save_slots::make_header(1);
    future_format.format = SAVE_FORMAT + 1;
    write_whole_file(folder / "slot3.sav",
                     save_slots::make_document(future_format,
                                               [](ser20::oarchive_associative_t&)
                                               {
                                               }));
    const auto newer_format = slots.read("slot3", 1);
    queue.finish_all();
    check(queue.get_state(newer_format) == user_file_state::failed, "a save of a newer format is refused");

    const auto large = folder / "slot4.sav";
    write_whole_file(large, "x");
    fs::resize_file(large, MAX_SAVE_SIZE + 1, ec);
    const auto too_large = slots.read("slot4", 1);
    queue.finish_all();
    check(queue.get_state(too_large) == user_file_state::failed &&
              queue.get_error(too_large).find("64 MiB") != std::string::npos,
          "a save over the size limit is refused");

    write_whole_file(folder / "notes.txt", "not a save");
    write_whole_file(folder / "Bad Name.sav", "not a slot");
    fs::remove(file, ec);
    const auto listed = slots.list();
    std::vector<std::string> names;
    for(const auto& info : listed)
    {
        names.push_back(info.name);
    }
    check(names == std::vector<std::string>{"slot1", "slot2", "slot3", "slot4"},
          "the listing has every slot once, by name, and only slots");
    check(listed[1].size == fs::file_size(folder / "slot2.sav", ec), "a slot's size is its save's");

    const auto removed = slots.remove("slot2");
    const auto removed_again = slots.remove("slot2");
    queue.finish_all();
    check(queue.get_state(removed) == user_file_state::done, "a delete ends done");
    check(!fs::exists(folder / "slot2.sav", ec) && !fs::exists(folder / "slot2.sav.bak", ec),
          "a delete removes the save and its copy");
    check(queue.get_state(removed_again) == user_file_state::not_found, "deleting a slot without a save is not found");

    const auto all = slots.remove_all();
    queue.finish_all();
    check(queue.get_state(all) == user_file_state::done && slots.list().empty(), "remove_all deletes every slot");
}

} // namespace

void run_saves_suite(rtti::context& ctx)
{
    const auto temp = temp_path("unravel-tests-saves");
    fs::error_code ec;
    fs::remove_all(temp, ec);
    fs::create_directories(temp, ec);
    const fs::path initial_user = fs::resolve_protocol("user:/");
    RUN_CASE(test_atomic_writer(temp));
    RUN_CASE(test_queue_order_and_failures());
    RUN_CASE(test_queue_play_end(ctx));
    RUN_CASE(test_queue_background(ctx));
    RUN_CASE(test_reason_sentences());
    RUN_CASE(test_preference_values());
    RUN_CASE(test_preference_documents(temp));
    RUN_CASE(test_preferences_service(temp));
    RUN_CASE(test_slot_names());
    RUN_CASE(test_save_documents());
    RUN_CASE(test_non_finite_floats());
    RUN_CASE(test_slot_files(temp));
    get_queue().finish_all();
    fs::add_path_protocol("user", initial_user);
    fs::remove_all(temp, ec);
}

REGISTER_TEST_SUITE("saves", run_saves_suite)
