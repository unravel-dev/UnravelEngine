#include "preferences.h"
#include "user_file_queue.h"

#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>

#include <filesystem/atomic_file.h>
#include <logging/logging.h>
#include <serialization/associative_archive.h>
#include <serialization/serialization.h>

#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace unravel
{
namespace
{
/// The version of the preferences file's layout.
constexpr uint32_t PREFERENCES_FORMAT = 1;

/// After the play's scripts ended, so the values they set as play ends are written.
constexpr int64_t PREFERENCES_PLAY_END_PRIORITY = -500;
/// After the scripts' OnApplicationPause(true), and before the user_file_queue runs its jobs in the single-threaded
/// mode.
constexpr int64_t PREFERENCES_BACKGROUND_PRIORITY = -500;

/// The file's root: every value under the object of its type.
struct preferences_document
{
    preference_values values;
};

template<typename T, typename Archive>
void save_preferences_of_type(Archive& ar, const char* key, const preference_values& values)
{
    ar.setNextName(key);
    ar.startNode();
    for(const auto& [name, value] : values)
    {
        if(const auto* typed = hpp::get_if<T>(&value))
        {
            try_save(ar, ser20::make_nvp(name.c_str(), *typed));
        }
    }
    ar.finishNode();
}

template<typename T, typename Archive>
void load_preferences_of_type(Archive& ar, const char* key, preference_values& values)
{
    serialization::load_named_members(ar,
                                      key,
                                      [&](const std::string& name)
                                      {
                                          T value{};
                                          if(!try_load(ar, ser20::make_nvp(name.c_str(), value)))
                                          {
                                              return false;
                                          }
                                          values[name] = std::move(value);
                                          return true;
                                      });
}

SAVE_INLINE(preferences_document)
{
    try_save(ar, ser20::make_nvp("format", PREFERENCES_FORMAT));
    save_preferences_of_type<int32_t>(ar, "ints", obj.values);
    save_preferences_of_type<float>(ar, "floats", obj.values);
    save_preferences_of_type<bool>(ar, "bools", obj.values);
    save_preferences_of_type<std::string>(ar, "strings", obj.values);
}

LOAD_INLINE(preferences_document)
{
    uint32_t format{};
    try_load(ar, ser20::make_nvp("format", format));
    if(format > PREFERENCES_FORMAT)
    {
        throw std::runtime_error("The preferences were written by a newer version of the engine.");
    }
    load_preferences_of_type<int32_t>(ar, "ints", obj.values);
    load_preferences_of_type<float>(ar, "floats", obj.values);
    load_preferences_of_type<bool>(ar, "bools", obj.values);
    load_preferences_of_type<std::string>(ar, "strings", obj.values);
}

/// The text of @p file; empty when it cannot be read.
auto read_text_file(const fs::path& file) -> std::string
{
    std::ifstream stream(file, std::ios::binary);
    if(!stream.good())
    {
        return {};
    }
    return fs::read_stream_str(stream);
}

template<typename T>
auto get_typed(const preference_values& values, const std::string& key, const T& fallback) -> T
{
    const auto it = values.find(key);
    if(it == values.end())
    {
        return fallback;
    }
    const auto* typed = hpp::get_if<T>(&it->second);
    return typed != nullptr ? *typed : fallback;
}
} // namespace

auto preferences::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();
    ev.on_app_enter_background.connect(sentinel_,
                                       PREFERENCES_BACKGROUND_PRIORITY,
                                       this,
                                       &preferences::on_app_enter_background);
    ev.on_play_begin.connect(sentinel_, this, &preferences::on_play_begin);
    ev.on_play_end.connect(sentinel_, PREFERENCES_PLAY_END_PRIORITY, this, &preferences::on_play_end);
    ev.on_project_opened.connect(sentinel_, this, &preferences::on_project_opened);
    read();
    return true;
}

auto preferences::deinit(rtti::context& /*ctx*/) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    write_if_changed();
    return true;
}

auto preferences::get_int(const std::string& key, int32_t fallback) const -> int32_t
{
    return get_typed(values_, key, fallback);
}

auto preferences::get_float(const std::string& key, float fallback) const -> float
{
    return get_typed(values_, key, fallback);
}

auto preferences::get_bool(const std::string& key, bool fallback) const -> bool
{
    return get_typed(values_, key, fallback);
}

auto preferences::get_string(const std::string& key, const std::string& fallback) const -> std::string
{
    return get_typed(values_, key, fallback);
}

auto preferences::set_int(const std::string& key, int32_t value) -> bool
{
    if(key.empty())
    {
        return false;
    }
    set(key, value);
    return true;
}

auto preferences::set_float(const std::string& key, float value) -> bool
{
    if(key.empty() || !std::isfinite(value))
    {
        return false;
    }
    set(key, value);
    return true;
}

auto preferences::set_bool(const std::string& key, bool value) -> bool
{
    if(key.empty())
    {
        return false;
    }
    set(key, value);
    return true;
}

auto preferences::set_string(const std::string& key, const std::string& value) -> bool
{
    if(key.empty())
    {
        return false;
    }
    set(key, value);
    return true;
}

auto preferences::has_key(const std::string& key) const -> bool
{
    return values_.find(key) != values_.end();
}

void preferences::delete_key(const std::string& key)
{
    if(values_.erase(key) > 0)
    {
        is_changed_ = true;
    }
}

void preferences::delete_all()
{
    if(!values_.empty())
    {
        values_.clear();
        is_changed_ = true;
    }
}

void preferences::save()
{
    write_if_changed();
}

void preferences::reload()
{
    write_if_changed();
    if(fs::resolve_protocol(PREFERENCES_PATH) != file_)
    {
        read();
    }
}

auto preferences::delete_file() -> uint32_t
{
    values_.clear();
    is_changed_ = false;
    if(file_.empty())
    {
        return 0;
    }
    // Queued, so a write asked for before it cannot bring the file back.
    auto& queue = engine::context().get_cached<user_file_queue>();
    return queue.push("Saves/Delete Preferences",
                      user_file_queue::at_play_end::finish,
                      true,
                      [file = file_]() -> user_file_outcome
                      {
                          // Both go: a read falls back to the previous copy when the file is missing.
                          bool had_file = false;
                          for(const auto& path : {file, get_previous_path(file)})
                          {
                              fs::error_code ec;
                              const bool removed = fs::remove(path, ec);
                              if(ec)
                              {
                                  return {user_file_state::failed,
                                          "The preferences file " + fs::to_utf8_string(path) +
                                              " could not be deleted. " + make_reason_sentence(ec.message())};
                              }
                              had_file = had_file || removed;
                          }
                          return {had_file ? user_file_state::done : user_file_state::not_found, {}};
                      });
}

auto preferences::get_file() const -> const fs::path&
{
    return file_;
}

auto preferences::get_values() const -> const preference_values&
{
    return values_;
}

auto preferences::make_document(const preference_values& values) -> std::string
{
    std::ostringstream stream;
    {
        const serialization::scoped_output_format format(serialization::output_format::readable);
        auto ar = ser20::create_oarchive_associative(stream);
        const preferences_document document{values};
        try_save(ar, ser20::make_nvp("preferences", document));
    }
    return stream.str();
}

auto preferences::read_document(const std::string& text, preference_values& values) -> bool
{
    if(text.empty())
    {
        return false;
    }
    try
    {
        auto ar = ser20::create_iarchive_associative(text.data(), text.size());
        preferences_document document;
        if(!try_load(ar, ser20::make_nvp("preferences", document)))
        {
            return false;
        }
        values = std::move(document.values);
        return true;
    }
    catch(const std::exception&)
    {
        return false;
    }
}

auto preferences::read_file(const fs::path& file, preference_values& values) -> bool
{
    values.clear();
    if(read_document(read_text_file(file), values))
    {
        return true;
    }
    fs::error_code ec;
    const auto previous = get_previous_path(file);
    if(!fs::exists(previous, ec) || !read_document(read_text_file(previous), values))
    {
        return false;
    }
    if(fs::exists(file, ec))
    {
        APPLOG_WARNING("The preferences in {} could not be read, so their previous copy was loaded.",
                       fs::to_utf8_string(file));
    }
    return true;
}

auto preferences::get_previous_path(const fs::path& file) -> fs::path
{
    fs::path previous = file;
    previous += ".bak";
    return previous;
}

void preferences::set(const std::string& key, preference_value value)
{
    auto it = values_.find(key);
    if(it != values_.end() && it->second == value)
    {
        return;
    }
    values_[key] = std::move(value);
    is_changed_ = true;
}

void preferences::write_if_changed()
{
    if(!is_changed_ || file_.empty())
    {
        return;
    }
    is_changed_ = false;
    APP_SCOPE_PERF("Saves/Make Preferences");
    auto text = make_document(values_);
    auto& queue = engine::context().get_cached<user_file_queue>();
    queue.push("Saves/Write Preferences",
               user_file_queue::at_play_end::finish,
               false,
               [file = file_, text = std::move(text)]() -> user_file_outcome
               {
                   fs::error_code ec;
                   fs::create_directories(file.parent_path(), ec);
                   const auto previous = get_previous_path(file);
                   fs::write_file_atomically(file, text, ec, &previous);
                   if(ec)
                   {
                       return {user_file_state::failed,
                               "The preferences could not be written in " + fs::to_utf8_string(file) + ". " +
                                   make_reason_sentence(ec.message())};
                   }
                   return {};
               });
}

void preferences::read()
{
    file_ = fs::resolve_protocol(PREFERENCES_PATH);
    is_changed_ = false;
    fs::error_code ec;
    const bool has_file = fs::exists(file_, ec) || fs::exists(get_previous_path(file_), ec);
    if(!read_file(file_, values_) && has_file)
    {
        APPLOG_WARNING("The preferences in {} could not be read. The game starts without them, and the file is "
                       "replaced when a preference is next saved.",
                       fs::to_utf8_string(file_));
    }
}

void preferences::on_app_enter_background(rtti::context& /*ctx*/)
{
    write_if_changed();
}

void preferences::on_play_begin(rtti::context& /*ctx*/)
{
    if(fs::resolve_protocol(PREFERENCES_PATH) != file_)
    {
        reload();
    }
}

void preferences::on_play_end(rtti::context& /*ctx*/)
{
    write_if_changed();
}

void preferences::on_project_opened(rtti::context& /*ctx*/)
{
    reload();
}

} // namespace unravel
