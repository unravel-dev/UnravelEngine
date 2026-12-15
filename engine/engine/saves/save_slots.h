#pragma once
#include <engine/engine_export.h>

#include <engine/saves/user_file_queue.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <filesystem/filesystem.h>
#include <serialization/associative_archive.h>

#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/// The folder of the saves, in the player's folder.
constexpr const char* SAVES_FOLDER = "user:/saves";
/// The extension of a save; its previous copy adds ".bak".
constexpr const char* SAVE_EXTENSION = ".sav";
/// The version of the save document's layout this engine writes and reads.
constexpr uint32_t SAVE_FORMAT = 1;
/// The key the game's data is under in a save document.
constexpr const char* SAVE_DATA_KEY = "data";
/// A save larger than this is refused before it is read: no game's progress is that large, and reading it would
/// cost the memory a broken or hostile file asks for.
constexpr std::uint64_t MAX_SAVE_SIZE = std::uint64_t(64) * 1024 * 1024;
/// The longest slot name.
constexpr std::size_t MAX_SLOT_NAME_SIZE = 64;

/// What a save says about itself, before the game's data.
struct save_header
{
    /// The layout of the document (SAVE_FORMAT when written).
    uint32_t format{SAVE_FORMAT};
    /// The game's own version of its data, from the data type's [SaveVersion].
    int32_t version{};
    /// The project's version when the save was written.
    std::string game_version;
    /// The engine's version when the save was written, all four parts.
    std::string engine_version;
    /// When the save was written: UTC, ISO 8601.
    std::string written;
};

/// A slot as the saves folder shows it.
struct save_slot_info
{
    /// The slot's name, in lower case.
    std::string name;
    std::chrono::system_clock::time_point last_write_time;
    std::uint64_t size{};
};

/// What a read of a slot found.
struct save_read
{
    save_header header;
    /// The whole save document, for read_data.
    std::string document;
};

/**
 * @brief A game's saves: named slots, each a file in the player's folder (SAVES_FOLDER) holding a header and the
 *        game's data.
 *
 * Reads, writes and deletes run in the user_file_queue, one at a time, in the order asked for: a read after a write
 * reads the new file. A write keeps the previous file as the slot's previous copy; a read of a file that does not
 * read loads that copy. A save written by a newer version of the game or the engine is refused, never replaced by its
 * previous copy. Main thread only.
 */
class ENGINE_EXPORT save_slots
{
public:
    /// Connects to the end of play, which drops what the play's reads found.
    auto init(rtti::context& ctx) -> bool;
    /// Drops what reads found.
    auto deinit(rtti::context& ctx) -> bool;

    /// The file name of the slot @p slot: 1 to MAX_SLOT_NAME_SIZE letters, digits, '-' and '_', in lower case. Empty
    /// for a name that is none of those.
    static auto normalize(hpp::string_view slot) -> std::string;

    /// A save document: @p header under "save", then what @p write_data writes, which saves the game's data under
    /// SAVE_DATA_KEY.
    static auto make_document(const save_header& header,
                              const std::function<void(ser20::oarchive_associative_t&)>& write_data) -> std::string;
    /// Reads the header of @p document. False when the document does not read.
    static auto read_header(const std::string& document, save_header& header) -> bool;
    /// Opens @p document for @p read_data, which loads the game's data from under SAVE_DATA_KEY. False when the
    /// document does not read or @p read_data returns false.
    static auto read_data(const std::string& document,
                          const std::function<bool(ser20::iarchive_associative_t&)>& read_data) -> bool;

    /// A header for a save of the game's data version @p version, written now.
    static auto make_header(int32_t version) -> save_header;

    /**
     * @brief Queues the write of @p document as the slot @p slot. The file that was there becomes the slot's previous
     *        copy. The slot is normalized; a name normalize refuses ends the job failed, and no file is touched.
     * @return The id to ask the user_file_queue about.
     */
    auto write(const std::string& slot, std::string document) -> uint32_t;
    /**
     * @brief Queues a read of the slot @p slot. It ends not found when the slot has no save, and failed when its file
     *        and previous copy do not read, or the save is of a version above @p highest_version or a format above
     *        SAVE_FORMAT. take_read gives what it read.
     */
    auto read(const std::string& slot, int32_t highest_version) -> uint32_t;
    /// Queues the delete of the slot @p slot and its previous copy; not found when it had neither, failed for a name
    /// normalize refuses.
    auto remove(const std::string& slot) -> uint32_t;
    /// Queues the delete of every slot. The editor's command.
    auto remove_all() -> uint32_t;

    /// Whether the slot @p slot has a save or a previous copy, as the folder is now: a queued write is not there yet.
    /// False for a name normalize refuses.
    auto exists(const std::string& slot) const -> bool;
    /// The slots of the folder, by name.
    auto list() const -> std::vector<save_slot_info>;

    /// What the read @p id found, once it ended done; nothing otherwise. Taken once.
    auto take_read(uint32_t id) -> hpp::optional<save_read>;
    /// Drops what the read @p id found and the queue's outcome of it: its caller no longer waits for it.
    void drop_read(uint32_t id);

    /// The saves folder user:/ names now.
    static auto get_folder() -> fs::path;

private:
    /// Queues @p work for @p slot when its name is one normalize keeps, and a failed job otherwise.
    auto push_for_slot(const char* job_name,
                       hpp::string_view slot,
                       user_file_queue::at_play_end when_play_ends,
                       const std::function<user_file_outcome(const fs::path& folder, const std::string& slot)>& work)
        -> uint32_t;
    void on_play_end(rtti::context& ctx);

    /// What reads found, by id, until taken.
    std::map<uint32_t, std::shared_ptr<save_read>> reads_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
