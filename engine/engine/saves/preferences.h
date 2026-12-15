#pragma once
#include <engine/engine_export.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <filesystem/filesystem.h>

#include <hpp/variant.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace unravel
{

/// Where a game keeps its preferences, beside the player's display options.
constexpr const char* PREFERENCES_PATH = "user:/settings/preferences.cfg";

/// The value of one preference: a key keeps the type it was last set as.
using preference_value = hpp::variant<int32_t, float, bool, std::string>;

/// A game's preferences by key.
using preference_values = std::map<std::string, preference_value>;

/**
 * @brief A game's own settings, a typed value by key (volume, language, key bindings), kept in the player's folder
 *        (PREFERENCES_PATH) between runs. Progress belongs in saves (save_slots), not here.
 *
 * Read once: at init, and again whenever user:/ moves to another folder (reload: when a project opens, and at the
 * start of play when the project's product name moved user:/). Written, when something changed, on
 * save(), when the app goes to the background, at the end of play, on reload and at deinit, through the
 * user_file_queue: the main thread makes the text, a pool thread writes the file (fs::write_file_atomically, with the
 * previous copy kept beside it). Main thread only.
 */
class ENGINE_EXPORT preferences
{
public:
    /// Reads the preferences and writes what changes at the moments the class comment names.
    auto init(rtti::context& ctx) -> bool;
    /// Writes what changed.
    auto deinit(rtti::context& ctx) -> bool;

    /// The int of @p key, or @p fallback when it has none or one of another type.
    auto get_int(const std::string& key, int32_t fallback) const -> int32_t;
    /// The float of @p key, or @p fallback when it has none or one of another type.
    auto get_float(const std::string& key, float fallback) const -> float;
    /// The bool of @p key, or @p fallback when it has none or one of another type.
    auto get_bool(const std::string& key, bool fallback) const -> bool;
    /// The string of @p key, or @p fallback when it has none or one of another type.
    auto get_string(const std::string& key, const std::string& fallback) const -> std::string;

    /// Gives @p key the int @p value, in place of a value of any type it had. False for an empty key.
    auto set_int(const std::string& key, int32_t value) -> bool;
    /// Gives @p key the float @p value, in place of a value of any type it had. False for an empty key, and for a
    /// value that is not a number or is infinite: the file has no spelling for them.
    auto set_float(const std::string& key, float value) -> bool;
    /// Gives @p key the bool @p value, in place of a value of any type it had. False for an empty key.
    auto set_bool(const std::string& key, bool value) -> bool;
    /// Gives @p key the string @p value, in place of a value of any type it had. False for an empty key.
    auto set_string(const std::string& key, const std::string& value) -> bool;

    /// Whether @p key has a value of any type.
    auto has_key(const std::string& key) const -> bool;
    /// Forgets the value of @p key.
    void delete_key(const std::string& key);
    /// Forgets every value.
    void delete_all();

    /// Queues a write when something changed since the last one.
    void save();

    /// Writes what changed to the file read last, then reads the file user:/ names now when it is another one: the
    /// editor moves user:/ to the folder of the project it opens. The values stay when it is the same file, whose
    /// queued write has not landed yet.
    void reload();

    /// Forgets every value and queues the delete of the file and its previous copy, after the writes queued before.
    /// Not while playing (the editor's command). Returns the delete's job id (user_file_queue), which keeps its
    /// outcome until forgotten; 0 when there is no file to delete because no project gives user:/ a folder.
    auto delete_file() -> uint32_t;

    /// The file read last; empty before init.
    auto get_file() const -> const fs::path&;
    auto get_values() const -> const preference_values&;

    /// The file's text for @p values.
    static auto make_document(const preference_values& values) -> std::string;
    /// Reads @p text as make_document writes it into @p values. False, and @p values untouched, when it does not read.
    static auto read_document(const std::string& text, preference_values& values) -> bool;
    /// Reads @p file, or its previous copy when the file does not read. False when neither reads; @p values is then
    /// empty.
    static auto read_file(const fs::path& file, preference_values& values) -> bool;
    /// The previous copy of @p file that writes keep.
    static auto get_previous_path(const fs::path& file) -> fs::path;

private:
    void set(const std::string& key, preference_value value);
    void write_if_changed();
    void read();

    void on_app_enter_background(rtti::context& ctx);
    void on_play_begin(rtti::context& ctx);
    void on_play_end(rtti::context& ctx);
    void on_project_opened(rtti::context& ctx);

    preference_values values_;
    fs::path file_;
    bool is_changed_{};
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
