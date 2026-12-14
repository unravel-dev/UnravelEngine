#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/ecs/prefab.h>
#include <engine/frame_times.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <threadpp/thread_pool.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{
class asset_manager;

/// What preparing a scene loads before the load is ready to commit.
enum class scene_load_strategy : uint8_t
{
    /// The scene's file only. Its assets load when the scene first uses them, as when nothing was prepared.
    document,
    /// The file, then a start for every asset the file names. Ready once the file is read; the assets may still
    /// be loading when the scene is committed, and the scene waits for each one where it uses it.
    start,
    /// The file, every asset it names, and what those name in turn: a material's textures, a mesh's materials, a
    /// prefab's content, a UI document's images and style sheets, a controller's clips, a plant's mesh, materials
    /// and impostors. Ready once every one of them finished loading, loaded or failed: a commit waits for none.
    all,
};

/// Where a scene load is.
enum class scene_load_state : uint8_t
{
    /// The file or the assets are still loading.
    preparing,
    /// Prepared: a commit reads the scene without waiting for what the strategy loads.
    ready,
    /// The file could not be loaded, is one this build does not read, or its read failed at the commit; get_error
    /// says why.
    failed,
    /// A scene was read from it. A load is committed once.
    committed,
    /// Cancelled, or dropped by its last owner, before it was committed.
    cancelled,
};

namespace scene_load_detail
{
/// An asset a load holds: a handle of the asset's own type, kept in use until the commit.
struct held_asset;

/// What a scene's or a prefab's file, or a loaded asset, names.
struct named_assets
{
    /// Assets named by uid, once each. From a file: every uid it holds outside a nested instance's own source, except
    /// its own entities' ids, since links to entities are also written as uids.
    std::vector<hpp::uuid> uids;
    /// Assets named by key. From a file: every text that looks like a protocol path, once each.
    std::vector<std::string> keys;
    /// Keys a UI document or style sheet links: only textures and style sheets start from them, since the UI reads
    /// its other linked files itself.
    std::vector<std::string> ui_links;
    /// Prefabs whose files a job walks as the scene's file is walked.
    std::vector<asset_handle<prefab>> documents;
};

/// What reading a scene's file found: why it cannot be read, or what it names. Found from the file's bytes alone,
/// so the job that reads it uses no service.
struct file_findings
{
    /// Why the file cannot be read; empty when it can.
    std::string problem;
    /// What the file names; empty for the document strategy.
    named_assets named;
};
} // namespace scene_load_detail

/**
 * @brief A scene being prepared for loading: its file, and the assets its strategy loads, held until a scene
 * commits it (scene::commit, scene::commit_additive) or it is cancelled.
 *
 * Preparing touches no registry, entity, system or script: it reads the file and starts asset loads in pool jobs.
 * Every member is for the main thread. poll() takes what finished without waiting; scene_loader polls every load
 * each frame, and wait() helps the loads along until the load is ready or failed.
 */
class ENGINE_EXPORT scene_load
{
public:
    /**
     * @brief Starts loading the scene's file. A load of no scene fails at once.
     * @param scene The scene to load.
     * @param strategy What preparing loads.
     * @param am The asset manager that starts the assets the file names.
     * @param pool The pool whose job reads the file.
     */
    scene_load(const asset_handle<scene_prefab>& scene,
               scene_load_strategy strategy,
               asset_manager& am,
               tpp::thread_pool& pool);
    /// Cancels the load when it was not committed.
    ~scene_load();
    scene_load(const scene_load&) = delete;
    auto operator=(const scene_load&) -> scene_load& = delete;

    /// Where the load is.
    auto get_state() const -> scene_load_state;
    /// Why the load failed; empty unless the state is failed.
    auto get_error() const -> const std::string&;
    /// Whether preparing ended: ready, failed, committed or cancelled.
    auto is_done() const -> bool;
    /// The uids of the assets the load started and holds.
    auto get_held_uids() const -> std::vector<hpp::uuid>;
    /**
     * @brief How far preparing is, from 0 to 1: the share of the file and the assets found so far that finished
     * loading. Never moves back, also while the all strategy finds more; 1 once the load is done.
     */
    auto get_progress() const -> float;

    /// Takes the results that finished since the last poll and starts the next step. Never waits.
    void poll();
    /// Waits until the load is ready or failed, running its jobs on this thread when no worker is free to.
    /// Returns at once when it was committed or cancelled.
    void wait();
    /// Stops preparing and lets go of what the load holds. Assets already loaded stay with the asset manager.
    void cancel();
    /// Marks every asset the load holds used, so idle eviction does not demote one before the commit; one demoted
    /// already starts loading again. scene_loader calls it about once a second.
    void keep_held() const;

    /**
     * @brief Waits for the load, reads the scene with @p read, and lets go of what the load holds: the scene's
     * components hold what they use.
     *
     * A failed, cancelled or already committed load is refused with the reason logged, and @p read does not run.
     * @param read Reads the scene from its file and returns whether the read succeeded: the load is then committed,
     * otherwise failed.
     * @return Whether the scene was read.
     */
    auto commit(const std::function<bool(const asset_handle<scene_prefab>&)>& read) -> bool;

private:
    /// The step of preparing that is in work.
    enum class step : uint8_t
    {
        /// The scene's file is loading.
        file,
        /// A job checks the file and finds what it names.
        read_file,
        /// The all strategy waits for the assets it started and starts what they name.
        assets,
    };

    auto wait_to_commit() -> bool;
    void fail_without_file();
    void start_reading_file();
    void take_file_findings();
    void start_named(const scene_load_detail::named_assets& named);
    void start_key(const std::string& key, bool is_ui_link);
    void poll_assets();
    auto take_finished_walks(scene_load_detail::named_assets& named) -> bool;
    auto take_finished_assets(size_t first, scene_load_detail::named_assets& named) -> bool;
    void wait_for_assets();
    void update_progress();
    void finish(scene_load_state state, std::string error = {});

    asset_handle<scene_prefab> scene_;
    /// The scene's key, kept for messages: unloading the scene empties its handle's.
    std::string id_;
    scene_load_strategy strategy_;
    asset_manager& am_;
    tpp::thread_pool& pool_;
    scene_load_state state_{scene_load_state::preparing};
    step step_{step::file};
    std::string error_;
    tpp::job_future<scene_load_detail::file_findings> file_job_;
    std::vector<std::shared_ptr<scene_load_detail::held_asset>> held_;
    /// The keys started, so each asset is held once.
    std::unordered_set<std::string> started_keys_;
    /// The held assets the all strategy has not seen loaded yet, as indices into held_.
    std::vector<size_t> waiting_;
    /// Walks of prefab files the all strategy started and has not taken yet.
    std::vector<tpp::job_future<scene_load_detail::named_assets>> walk_jobs_;
    size_t walks_started_{};
    float progress_{};
};

/**
 * @brief Starts scene loads and keeps them moving: every load it starts is polled each frame while someone owns it.
 *
 * A load belongs to whoever holds the pointer prepare() returns; when the last owner lets go, the load is cancelled.
 */
class ENGINE_EXPORT scene_loader
{
public:
    /// Polls the loads every frame from here on.
    auto init(rtti::context& ctx) -> bool;
    /// Cancels every load still owned, so none holds an asset past the asset manager.
    auto deinit(rtti::context& ctx) -> bool;

    /// Starts preparing @p scene. Main thread.
    auto prepare(const asset_handle<scene_prefab>& scene, scene_load_strategy strategy) -> std::shared_ptr<scene_load>;

    /**
     * @brief Owns @p load under an id, for code that holds an id rather than the load, as scripts do. The loader
     * lets go of the load once it ended (switched to or added, failed or cancelled) and keeps only the state and
     * error it ended with. The end of play cancels every kept load and forgets their ids. Main thread.
     * @return The id, never 0 and never reused.
     */
    auto keep(std::shared_ptr<scene_load> load) -> uint32_t;
    /// The load kept under @p id, or null when it ended or play ended. Main thread.
    auto find_kept(uint32_t id) const -> std::shared_ptr<scene_load>;
    /// The state of the load kept under @p id, or the state it ended with; cancelled for an id play forgot.
    auto get_kept_state(uint32_t id) const -> scene_load_state;
    /// Why the load kept under @p id failed, or for an id play forgot, that it ended with play; empty otherwise.
    auto get_kept_error(uint32_t id) const -> std::string;
    /// The progress of the load kept under @p id: 1 once it ended.
    auto get_kept_progress(uint32_t id) const -> float;
    /**
     * @brief Runs @p action once the load kept under @p id is done. When it is done already the action runs at
     * once, so it keeps its place among the caller's calls; otherwise in the frame update that finds it done. One
     * action per kept load. Main thread.
     * @return False, and nothing runs, when no load is kept under @p id or it has an action already.
     */
    auto when_done(uint32_t id, std::function<void()> action) -> bool;
    /// Cancels the load kept under @p id and drops its action. A load switched to or added already stays so.
    void cancel_kept(uint32_t id);

    /// Polls every load someone still owns, and runs the actions of kept loads that are done. Main thread.
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// Cancels and lets go of every kept load: what a game kept in one play does nothing in the next.
    void on_play_end(rtti::context& ctx);

private:
    /// A load kept under an id, and what runs once it is done.
    struct kept_load
    {
        std::shared_ptr<scene_load> load;
        std::function<void()> action;
        bool has_action{};
    };

    /// The state a kept load ended with, kept after the loader let go of it.
    struct ended_load
    {
        scene_load_state state{};
        std::string error;
    };

    void keep_held_now_and_then(const frame_times& times);
    void run_done_actions();
    void end_finished_kept_loads();

    std::vector<std::weak_ptr<scene_load>> loads_;
    /// Real time until the next keep_held of the polled loads.
    delta_t until_keep_held_{};
    /// By id, so actions that come due in one frame run in the order their loads were kept.
    std::map<uint32_t, kept_load> kept_;
    std::unordered_map<uint32_t, ended_load> ended_;
    uint32_t last_kept_id_{};
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
