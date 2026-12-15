#include "save_slots.h"

#include <engine/engine.h>
#include <engine/events.h>
#include <engine/settings/settings.h>

#include <filesystem/atomic_file.h>
#include <filesystem/watcher.h>
#include <logging/logging.h>
#include <serialization/serialization.h>
#include <version/version.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <sstream>

namespace unravel
{

SAVE_INLINE(save_header)
{
    try_save(ar, ser20::make_nvp("format", obj.format));
    try_save(ar, ser20::make_nvp("version", obj.version));
    try_save(ar, ser20::make_nvp("game_version", obj.game_version));
    try_save(ar, ser20::make_nvp("engine_version", obj.engine_version));
    try_save(ar, ser20::make_nvp("written", obj.written));
}

LOAD_INLINE(save_header)
{
    try_load(ar, ser20::make_nvp("format", obj.format));
    try_load(ar, ser20::make_nvp("version", obj.version));
    try_load(ar, ser20::make_nvp("game_version", obj.game_version));
    try_load(ar, ser20::make_nvp("engine_version", obj.engine_version));
    try_load(ar, ser20::make_nvp("written", obj.written));
}

namespace
{
/// After the user_file_queue forgot the play's ids, so what the play's reads found goes with them.
constexpr int64_t SAVE_SLOTS_PLAY_END_PRIORITY = -2000;

constexpr const char* PREVIOUS_SAVE_SUFFIX = ".bak";

auto get_save_file(const fs::path& folder, const std::string& slot) -> fs::path
{
    return folder / (slot + SAVE_EXTENSION);
}

auto get_previous_save_file(const fs::path& folder, const std::string& slot) -> fs::path
{
    return folder / (slot + SAVE_EXTENSION + PREVIOUS_SAVE_SUFFIX);
}

auto format_utc_now() -> std::string
{
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char text[32]{};
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return text;
}

/// How reading one file of a slot went.
enum class save_file_check : uint8_t
{
    /// It read, and this game reads its version.
    readable,
    /// There is no such file.
    missing,
    /// It does not read: cut, damaged or too large.
    unreadable,
    /// It reads, but a newer game or engine wrote it: its previous copy must not stand in for it.
    refused,
};

/// Reads the save file @p file of @p slot into @p found, and checks its header.
auto check_save_file(const fs::path& file,
                     const std::string& slot,
                     int32_t highest_version,
                     save_read& found,
                     std::string& error) -> save_file_check
{
    fs::error_code ec;
    if(!fs::exists(file, ec))
    {
        return save_file_check::missing;
    }
    const auto size = fs::file_size(file, ec);
    if(ec)
    {
        error = "The save " + slot + " could not be read. " + make_reason_sentence(ec.message());
        return save_file_check::unreadable;
    }
    if(size > MAX_SAVE_SIZE)
    {
        error = "The save " + slot + " is larger than 64 MiB, so it was not read.";
        return save_file_check::unreadable;
    }
    std::ifstream stream(file, std::ios::binary);
    if(!stream.good())
    {
        error = "The save " + slot + " could not be opened.";
        return save_file_check::unreadable;
    }
    found.document = fs::read_stream_str(stream);
    if(!save_slots::read_header(found.document, found.header))
    {
        error = "The save " + slot + " could not be read: its file is damaged.";
        return save_file_check::unreadable;
    }
    if(found.header.format > SAVE_FORMAT)
    {
        error = "The save " + slot + " was written by a newer version of the engine than this game has.";
        return save_file_check::refused;
    }
    if(found.header.version > highest_version)
    {
        error = "The save " + slot + " was written by a newer version of the game (save version " +
                std::to_string(found.header.version) + "; this game reads up to " + std::to_string(highest_version) +
                ").";
        return save_file_check::refused;
    }
    return save_file_check::readable;
}

/// Reads the slot @p slot from @p folder into @p found: its file, or its previous copy when the file does not read.
auto read_save_slot(const fs::path& folder, const std::string& slot, int32_t highest_version, save_read& found)
    -> user_file_outcome
{
    std::string error;
    const auto check = check_save_file(get_save_file(folder, slot), slot, highest_version, found, error);
    if(check == save_file_check::readable)
    {
        return {};
    }
    if(check == save_file_check::refused)
    {
        return {user_file_state::failed, error};
    }
    std::string previous_error;
    save_read previous;
    const auto previous_check =
        check_save_file(get_previous_save_file(folder, slot), slot, highest_version, previous, previous_error);
    if(previous_check == save_file_check::readable)
    {
        if(check == save_file_check::unreadable)
        {
            APPLOG_WARNING("The save {} could not be read, so its previous copy was loaded.", slot);
        }
        found = std::move(previous);
        return {};
    }
    if(previous_check == save_file_check::refused)
    {
        return {user_file_state::failed, previous_error};
    }
    if(check == save_file_check::missing && previous_check == save_file_check::missing)
    {
        return {user_file_state::not_found, {}};
    }
    found = {};
    return {user_file_state::failed, error.empty() ? previous_error : error};
}

auto get_game_version() -> std::string
{
    auto& ctx = engine::context();
    return ctx.has<settings>() ? ctx.get<settings>().app.version : std::string{};
}

/// The slot a file of the saves folder belongs to, or empty for a file of no slot.
auto get_slot_of_file(const std::string& file_name) -> std::string
{
    const std::string save_suffix = SAVE_EXTENSION;
    const std::string previous_suffix = save_suffix + PREVIOUS_SAVE_SUFFIX;
    const auto strip = [&](const std::string& suffix) -> std::string
    {
        if(file_name.size() <= suffix.size() || file_name.compare(file_name.size() - suffix.size(), suffix.size(), suffix))
        {
            return {};
        }
        return file_name.substr(0, file_name.size() - suffix.size());
    };
    std::string slot = strip(save_suffix);
    if(slot.empty())
    {
        slot = strip(previous_suffix);
    }
    return slot.empty() || save_slots::normalize(slot) != slot ? std::string{} : slot;
}
} // namespace

auto save_slots::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();
    ev.on_play_end.connect(sentinel_, SAVE_SLOTS_PLAY_END_PRIORITY, this, &save_slots::on_play_end);
    return true;
}

auto save_slots::deinit(rtti::context& /*ctx*/) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    reads_.clear();
    return true;
}

auto save_slots::normalize(hpp::string_view slot) -> std::string
{
    if(slot.empty() || slot.size() > MAX_SLOT_NAME_SIZE)
    {
        return {};
    }
    std::string name;
    name.reserve(slot.size());
    for(const char c : slot)
    {
        const auto byte = static_cast<unsigned char>(c);
        const bool is_allowed = (byte < 0x80 && std::isalnum(byte) != 0) || c == '-' || c == '_';
        if(!is_allowed)
        {
            return {};
        }
        name.push_back(static_cast<char>(std::tolower(byte)));
    }
    return name;
}

auto save_slots::make_document(const save_header& header,
                               const std::function<void(ser20::oarchive_associative_t&)>& write_data) -> std::string
{
    std::ostringstream stream;
    {
        const serialization::scoped_output_format format(serialization::output_format::compact);
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("save", header));
        write_data(ar);
    }
    return stream.str();
}

auto save_slots::read_header(const std::string& document, save_header& header) -> bool
{
    if(document.empty())
    {
        return false;
    }
    try
    {
        auto ar = ser20::create_iarchive_associative(document.data(), document.size());
        save_header read{};
        read.format = 0;
        if(!try_load(ar, ser20::make_nvp("save", read)) || read.format == 0)
        {
            return false;
        }
        header = std::move(read);
        return true;
    }
    catch(const std::exception&)
    {
        return false;
    }
}

auto save_slots::read_data(const std::string& document,
                           const std::function<bool(ser20::iarchive_associative_t&)>& read_data) -> bool
{
    if(document.empty())
    {
        return false;
    }
    try
    {
        auto ar = ser20::create_iarchive_associative(document.data(), document.size());
        return read_data(ar);
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("A save's data could not be read. {}", make_reason_sentence(e.what()));
        return false;
    }
}

auto save_slots::make_header(int32_t version) -> save_header
{
    save_header header;
    header.version = version;
    header.game_version = get_game_version();
    header.engine_version = version::get_current().to_string();
    header.written = format_utc_now();
    return header;
}

auto save_slots::write(const std::string& slot, std::string document) -> uint32_t
{
    auto text = std::make_shared<const std::string>(std::move(document));
    return push_for_slot("Saves/Write",
                         slot,
                         user_file_queue::at_play_end::finish,
                         [text](const fs::path& folder, const std::string& name) -> user_file_outcome
                         {
                             fs::error_code ec;
                             fs::create_directories(folder, ec);
                             const auto previous = get_previous_save_file(folder, name);
                             fs::write_file_atomically(get_save_file(folder, name), *text, ec, &previous);
                             if(ec)
                             {
                                 return {user_file_state::failed,
                                         "The save " + name + " could not be written, and the previous save is "
                                                              "unchanged. " +
                                             make_reason_sentence(ec.message())};
                             }
                             return {};
                         });
}

auto save_slots::read(const std::string& slot, int32_t highest_version) -> uint32_t
{
    auto found = std::make_shared<save_read>();
    const auto id = push_for_slot("Saves/Read",
                                  slot,
                                  user_file_queue::at_play_end::cancel,
                                  [highest_version, found](const fs::path& folder,
                                                           const std::string& name) -> user_file_outcome
                                  {
                                      return read_save_slot(folder, name, highest_version, *found);
                                  });
    reads_[id] = std::move(found);
    return id;
}

auto save_slots::remove(const std::string& slot) -> uint32_t
{
    return push_for_slot("Saves/Delete",
                         slot,
                         user_file_queue::at_play_end::finish,
                         [](const fs::path& folder, const std::string& name) -> user_file_outcome
                         {
                             fs::error_code ec;
                             const auto file = get_save_file(folder, name);
                             const bool had_file = fs::remove(file, ec);
                             const bool had_previous = fs::remove(get_previous_save_file(folder, name), ec);
                             fs::remove(fs::get_atomic_temporary_path(file), ec);
                             if(!had_file && !had_previous)
                             {
                                 return {user_file_state::not_found, {}};
                             }
                             return {};
                         });
}

auto save_slots::remove_all() -> uint32_t
{
    auto& queue = engine::context().get_cached<user_file_queue>();
    return queue.push("Saves/Delete All",
                      user_file_queue::at_play_end::finish,
                      true,
                      [folder = get_folder()]() -> user_file_outcome
                      {
                          fs::error_code ec;
                          if(!fs::exists(folder, ec))
                          {
                              return {user_file_state::not_found, {}};
                          }
                          fs::remove_all(folder, ec);
                          if(ec)
                          {
                              return {user_file_state::failed,
                                      "The saves in " + fs::to_utf8_string(folder) + " could not all be deleted. " +
                                          make_reason_sentence(ec.message())};
                          }
                          return {};
                      });
}

auto save_slots::exists(const std::string& slot) const -> bool
{
    const auto name = normalize(slot);
    if(name.empty())
    {
        return false;
    }
    const auto folder = get_folder();
    fs::error_code ec;
    return fs::exists(get_save_file(folder, name), ec) || fs::exists(get_previous_save_file(folder, name), ec);
}

auto save_slots::list() const -> std::vector<save_slot_info>
{
    std::map<std::string, save_slot_info> slots;
    fs::error_code ec;
    for(fs::directory_iterator it(get_folder(), ec), end; !ec && it != end; it.increment(ec))
    {
        fs::error_code entry_ec;
        if(!it->is_regular_file(entry_ec))
        {
            continue;
        }
        const auto file_name = fs::to_utf8_string(it->path().filename());
        const auto slot = get_slot_of_file(file_name);
        if(slot.empty())
        {
            continue;
        }
        const bool is_previous_copy = file_name != slot + SAVE_EXTENSION;
        auto existing = slots.find(slot);
        if(existing != slots.end() && is_previous_copy)
        {
            // The save itself stands for its slot.
            continue;
        }
        save_slot_info info;
        info.name = slot;
        info.last_write_time = fs::filetime_to_system_clock(it->last_write_time(entry_ec));
        info.size = it->file_size(entry_ec);
        slots[slot] = std::move(info);
    }
    std::vector<save_slot_info> listed;
    listed.reserve(slots.size());
    for(auto& [name, info] : slots)
    {
        listed.push_back(std::move(info));
    }
    return listed;
}

auto save_slots::take_read(uint32_t id) -> hpp::optional<save_read>
{
    const auto it = reads_.find(id);
    if(it == reads_.end())
    {
        return std::nullopt;
    }
    auto& queue = engine::context().get_cached<user_file_queue>();
    if(queue.get_state(id) != user_file_state::done)
    {
        if(queue.is_ended(id))
        {
            reads_.erase(it);
        }
        return std::nullopt;
    }
    save_read found = std::move(*it->second);
    reads_.erase(it);
    return found;
}

void save_slots::drop_read(uint32_t id)
{
    reads_.erase(id);
    engine::context().get_cached<user_file_queue>().forget(id);
}

auto save_slots::push_for_slot(const char* job_name,
                               hpp::string_view slot,
                               user_file_queue::at_play_end when_play_ends,
                               const std::function<user_file_outcome(const fs::path& folder, const std::string& slot)>&
                                   work) -> uint32_t
{
    auto& queue = engine::context().get_cached<user_file_queue>();
    auto name = normalize(slot);
    if(name.empty())
    {
        return queue.push(job_name,
                          when_play_ends,
                          true,
                          [given = std::string(slot)]() -> user_file_outcome
                          {
                              return {user_file_state::failed,
                                      "\"" + given +
                                          "\" is not a save name. A save name is 1 to 64 letters, digits, '-' and "
                                          "'_'."};
                          });
    }
    return queue.push(job_name,
                      when_play_ends,
                      true,
                      [folder = get_folder(), name = std::move(name), work]() -> user_file_outcome
                      {
                          return work(folder, name);
                      });
}

auto save_slots::get_folder() -> fs::path
{
    return fs::resolve_protocol(SAVES_FOLDER);
}

void save_slots::on_play_end(rtti::context& ctx)
{
    auto& queue = ctx.get_cached<user_file_queue>();
    for(auto it = reads_.begin(); it != reads_.end();)
    {
        it = queue.get_state(it->first) == user_file_state::cancelled ? reads_.erase(it) : std::next(it);
    }
}

} // namespace unravel
