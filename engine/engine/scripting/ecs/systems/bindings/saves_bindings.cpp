#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/engine.h>
#include <engine/meta/ecs/components/script_component.hpp>
#include <engine/profiler/profiler.h>
#include <engine/saves/preferences.h>
#include <engine/saves/save_slots.h>
#include <engine/saves/user_file_queue.h>

#include <chrono>
#include <string>

namespace unravel
{
namespace
{

/// What a load of a read's data returns when the data does not load.
constexpr int32_t SAVE_DATA_NOT_LOADED = -1;

auto get_preferences() -> preferences&
{
    return engine::context().get_cached<preferences>();
}

auto get_save_slots() -> save_slots&
{
    return engine::context().get_cached<save_slots>();
}

auto get_user_file_queue() -> user_file_queue&
{
    return engine::context().get_cached<user_file_queue>();
}

auto internal_m2n_preferences_get_int(const std::string& key, int32_t fallback) -> int32_t
{
    return get_preferences().get_int(key, fallback);
}

auto internal_m2n_preferences_set_int(const std::string& key, int32_t value) -> bool
{
    return get_preferences().set_int(key, value);
}

auto internal_m2n_preferences_get_float(const std::string& key, float fallback) -> float
{
    return get_preferences().get_float(key, fallback);
}

auto internal_m2n_preferences_set_float(const std::string& key, float value) -> bool
{
    return get_preferences().set_float(key, value);
}

auto internal_m2n_preferences_get_bool(const std::string& key, bool fallback) -> bool
{
    return get_preferences().get_bool(key, fallback);
}

auto internal_m2n_preferences_set_bool(const std::string& key, bool value) -> bool
{
    return get_preferences().set_bool(key, value);
}

auto internal_m2n_preferences_get_string(const std::string& key, const std::string& fallback) -> std::string
{
    return get_preferences().get_string(key, fallback);
}

auto internal_m2n_preferences_set_string(const std::string& key, const std::string& value) -> bool
{
    return get_preferences().set_string(key, value);
}

auto internal_m2n_preferences_has_key(const std::string& key) -> bool
{
    return get_preferences().has_key(key);
}

void internal_m2n_preferences_delete_key(const std::string& key)
{
    get_preferences().delete_key(key);
}

void internal_m2n_preferences_delete_all()
{
    get_preferences().delete_all();
}

void internal_m2n_preferences_save()
{
    get_preferences().save();
}

auto internal_m2n_saves_normalize(const std::string& slot) -> std::string
{
    return save_slots::normalize(slot);
}

/// Queues the write of @p data's members as the slot @p slot; 0 when the members did not save, as the log says.
auto internal_m2n_saves_write(const std::string& slot, const dotnet::object& data, int32_t version) -> uint32_t
{
    bool is_saved = false;
    std::string document;
    {
        APP_SCOPE_PERF("Saves/Write Document");
        document = save_slots::make_document(save_slots::make_header(version),
                                             [&](ser20::oarchive_associative_t& ar)
                                             {
                                                 is_saved = save_members(ar, SAVE_DATA_KEY, data);
                                             });
    }
    if(!is_saved)
    {
        return 0;
    }
    return get_save_slots().write(slot, std::move(document));
}

auto internal_m2n_saves_read(const std::string& slot, int32_t highest_version) -> uint32_t
{
    return get_save_slots().read(slot, highest_version);
}

auto internal_m2n_saves_delete(const std::string& slot) -> uint32_t
{
    return get_save_slots().remove(slot);
}

auto internal_m2n_saves_exists(const std::string& slot) -> bool
{
    return get_save_slots().exists(slot);
}

/// The slots, one a line: the name, the last write time in Unix milliseconds (UTC) and the size, split by spaces.
auto internal_m2n_saves_list() -> std::string
{
    std::string listed;
    for(const auto& info : get_save_slots().list())
    {
        const auto milliseconds =
            std::chrono::duration_cast<std::chrono::milliseconds>(info.last_write_time.time_since_epoch()).count();
        listed += info.name + " " + std::to_string(milliseconds) + " " + std::to_string(info.size) + "\n";
    }
    return listed;
}

auto internal_m2n_saves_get_state(uint32_t id) -> uint8_t
{
    return uint8_t(get_user_file_queue().get_state(id));
}

auto internal_m2n_saves_get_error(uint32_t id) -> std::string
{
    return get_user_file_queue().get_error(id);
}

/// Loads the data the read @p id found into @p target. The version of the save, or SAVE_DATA_NOT_LOADED when there is
/// nothing to load or the data does not read.
auto internal_m2n_saves_load_read(uint32_t id, const dotnet::object& target) -> int32_t
{
    auto found = get_save_slots().take_read(id);
    if(!found)
    {
        return SAVE_DATA_NOT_LOADED;
    }
    APP_SCOPE_PERF("Saves/Load Document");
    dotnet::object object = target;
    const bool is_loaded = save_slots::read_data(found->document,
                                                 [&](ser20::iarchive_associative_t& ar)
                                                 {
                                                     return load_members(ar, SAVE_DATA_KEY, object);
                                                 });
    return is_loaded ? found->header.version : SAVE_DATA_NOT_LOADED;
}

/// Drops what the queue and the slots keep of the job @p id: the script read how it ended, or no longer waits.
void internal_m2n_saves_forget(uint32_t id)
{
    get_save_slots().drop_read(id);
}

} // namespace

void register_saves_script_bindings()
{
    APPLOG_TRACE("{}", __func__);
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.Preferences");
        reg.add_internal_call("internal_m2n_preferences_get_int", script_internal_call(internal_m2n_preferences_get_int));
        reg.add_internal_call("internal_m2n_preferences_set_int", script_internal_call(internal_m2n_preferences_set_int));
        reg.add_internal_call("internal_m2n_preferences_get_float",
                              script_internal_call(internal_m2n_preferences_get_float));
        reg.add_internal_call("internal_m2n_preferences_set_float",
                              script_internal_call(internal_m2n_preferences_set_float));
        reg.add_internal_call("internal_m2n_preferences_get_bool", script_internal_call(internal_m2n_preferences_get_bool));
        reg.add_internal_call("internal_m2n_preferences_set_bool", script_internal_call(internal_m2n_preferences_set_bool));
        reg.add_internal_call("internal_m2n_preferences_get_string",
                              script_internal_call(internal_m2n_preferences_get_string));
        reg.add_internal_call("internal_m2n_preferences_set_string",
                              script_internal_call(internal_m2n_preferences_set_string));
        reg.add_internal_call("internal_m2n_preferences_has_key", script_internal_call(internal_m2n_preferences_has_key));
        reg.add_internal_call("internal_m2n_preferences_delete_key",
                              script_internal_call(internal_m2n_preferences_delete_key));
        reg.add_internal_call("internal_m2n_preferences_delete_all",
                              script_internal_call(internal_m2n_preferences_delete_all));
        reg.add_internal_call("internal_m2n_preferences_save", script_internal_call(internal_m2n_preferences_save));
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.Saves");
        reg.add_internal_call("internal_m2n_saves_normalize", script_internal_call(internal_m2n_saves_normalize));
        reg.add_internal_call("internal_m2n_saves_write", script_internal_call(internal_m2n_saves_write));
        reg.add_internal_call("internal_m2n_saves_read", script_internal_call(internal_m2n_saves_read));
        reg.add_internal_call("internal_m2n_saves_delete", script_internal_call(internal_m2n_saves_delete));
        reg.add_internal_call("internal_m2n_saves_exists", script_internal_call(internal_m2n_saves_exists));
        reg.add_internal_call("internal_m2n_saves_list", script_internal_call(internal_m2n_saves_list));
        reg.add_internal_call("internal_m2n_saves_get_state", script_internal_call(internal_m2n_saves_get_state));
        reg.add_internal_call("internal_m2n_saves_get_error", script_internal_call(internal_m2n_saves_get_error));
        reg.add_internal_call("internal_m2n_saves_load_read", script_internal_call(internal_m2n_saves_load_read));
        reg.add_internal_call("internal_m2n_saves_forget", script_internal_call(internal_m2n_saves_forget));
    }
}

} // namespace unravel
