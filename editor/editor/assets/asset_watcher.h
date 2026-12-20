#pragma once
#include <asset_compiler/compile_failures.h>
#include <asset_compiler/compile_gate.h>
#include <context/context.hpp>
#include <filesystem/syncer.h>
#include <ospp/event.h>

#include <deque>
#include <functional>
#include <mutex>
#include <unordered_map>

namespace unravel
{

/// Called while watch_assets indexes the assets and waits for their jobs: completed of total, the
/// step it is in ("Indexing asset metadata", or the kind of job waited on) and the item of that step
/// (an asset path), which may be empty.
using on_wait_progress_t =
    std::function<void(size_t completed, size_t total, const std::string& step, const std::string& item)>;

class asset_watcher
{
public:
    asset_watcher();
    ~asset_watcher();

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    void watch_assets(rtti::context& ctx,
                      const std::string& protocol,
                      bool wait = false,
                      const on_wait_progress_t& on_progress = nullptr);
    void unwatch_assets(rtti::context& ctx, const std::string& protocol);

    void recreate_meta_files(rtti::context& ctx, const std::string& protocol);

    /// Asset compiles and dependency checks queued or running on the thread pool, including the
    /// script library build. Zero means the compiled cache matches the sources as far as they are known.
    auto get_pending_compile_jobs_count(rtti::context& ctx) const -> size_t;

    /**
     * @brief The errors the failed last compile of the source @p key ("app:/data/clip.mp4") logged, as the log
     * wrote them, which may be none; nothing when that compile did not fail. A source whose compile is asked for
     * again is not failed until that compile fails too. Any thread.
     * @param after A number get_compile_sequence() returned: only a compile that began after it counts; 0 counts
     * every one.
     */
    auto get_compile_failure(const std::string& key, std::uint64_t after = 0) const
        -> hpp::optional<std::vector<std::string>>;

    /// A number that grows with every compile start: a compile that begins after this call has a greater one.
    /// Any thread.
    auto get_compile_sequence() const -> std::uint64_t;

    /**
     * @brief Compiles the source @p key ("app:/data/Levels/Village.spfb") on the calling thread and reloads its
     * asset, so a load that follows reads the source as it is on disk now. For a source the editor has just written
     * and reads again before the watcher sees the change: a saved scene opened right after, a prefab whose instance
     * is synced right after an apply. Defined for scenes and prefabs.
     *
     * A compile of the same file that runs elsewhere is waited for first, so the two never overlap
     * (asset_compiler::compile_gate::run_waiting), and the result is recorded as the watcher's compiles record theirs
     * (get_compile_failure). A prefab's instances in every scene are re-synced at once
     * (editing_manager::on_prefab_updated), and the watcher of compiled files then neither reloads nor re-syncs for
     * this write (take_loaded_write). The watcher still compiles the source when it sees the change, and finds
     * nothing new to write. A key outside the data folder of a watched protocol compiles nothing. Main thread.
     */
    template<typename T>
    void compile_now(rtti::context& ctx, const std::string& key);

    /// Whether the change of the compiled file @p path is the write a compile_now call already loaded: the file still
    /// holds that write. The write is forgotten either way. Any thread.
    auto take_loaded_write(const fs::path& path) -> bool;

private:
    /// Whether @p key names a source in the data folder of a protocol this watcher compiles.
    auto is_watched_source(const std::string& key) const -> bool;

    /// Records the compiled file @p path as compile_now loaded it, for take_loaded_write.
    void remember_loaded_write(const fs::path& path);

    void on_os_event(rtti::context& ctx, os::event& e);

    void setup_directory(rtti::context& ctx, fs::syncer& syncer);
    void setup_meta_syncer(rtti::context& ctx,
                           std::vector<uint64_t>& watchers,
                           fs::syncer& syncer,
                           const fs::path& data_dir,
                           const fs::path& meta_dir,
                           bool wait,
                           const on_wait_progress_t& on_progress);
    void setup_cache_syncer(rtti::context& ctx,
                            std::vector<uint64_t>& watchers,
                            fs::syncer& syncer,
                            const fs::path& meta_dir,
                            const fs::path& cache_dir,
                            bool wait,
                            const on_wait_progress_t& on_progress);

    struct watched
    {
        fs::syncer meta_syncer;
        fs::syncer cache_syncer;
        std::vector<std::uint64_t> watchers;
    };

    std::map<std::string, watched> watched_protocols_{};
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);

    std::mutex recreate_meta_files_queue_mutex_{};
    std::map<std::string, bool> recreate_meta_files_queue_{};

    /// Every compile the watcher starts goes through it, so compiles of one compiled file never run together and
    /// one that started with older settings cannot write over a newer one.
    asset_compiler::compile_gate compile_gate_{};

    /// The sources whose last compile the watcher started failed, with the errors those compiles logged.
    asset_compiler::compile_failures compile_failures_{};

    std::mutex loaded_writes_mutex_{};
    /// The compiled files compile_now loaded, by fs::make_path_key, each with its write time then.
    std::unordered_map<std::string, fs::file_time_type> loaded_writes_{};
};
} // namespace unravel
