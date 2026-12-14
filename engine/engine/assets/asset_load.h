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
#include <unordered_set>
#include <vector>

namespace unravel
{
class asset_manager;

/// What preparing a load loads before the load is done.
enum class asset_load_strategy : uint8_t
{
    /// The asset's own file only. For a texture, a clip or a sound that is the whole asset; what a scene or a prefab
    /// names loads where it is first used, as when nothing was prepared.
    file,
    /// The file, then a start for every asset it names. Done once the file is read; the assets may still be loading,
    /// and what uses one waits for it there.
    start,
    /// The file, every asset it names, and what those name in turn: a material's textures, a mesh's materials, a
    /// prefab's content, a UI document's images and style sheets, a controller's clips, a plant's mesh, materials
    /// and impostors. Done once every one of them finished loading, loaded or failed.
    all,
};

/// Where a load is.
enum class asset_load_state : uint8_t
{
    /// The file or the assets are still loading.
    preparing,
    /// Prepared: what the strategy loads is loaded, and a scene's commit reads it without waiting.
    ready,
    /// The asset could not be loaded, its file is one this build does not read, or a scene's read failed at the
    /// commit; get_error says why.
    failed,
    /// A scene was read from it. A load is committed once; only a scene's load is committed.
    committed,
    /// Cancelled, or dropped by its last owner, before it was committed.
    cancelled,
};

namespace asset_load_detail
{
/// An asset a load holds: a handle of the asset's own type, kept in use while the load holds it.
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
    /// Prefabs whose files a job walks as the root's file is walked.
    std::vector<asset_handle<prefab>> documents;
};

/// What reading a scene's or a prefab's file found: why it cannot be read, or what it names. Found from the file's
/// bytes alone, so the job that reads it uses no service.
struct file_findings
{
    /// Why the file cannot be read; empty when it can.
    std::string problem;
    /// What the file names; empty for the file strategy.
    named_assets named;
};

/**
 * @brief Holds the root of a load as a T, and finds it again as one. Defined in asset_load.cpp for every asset type a
 * load starts and for scenes, so a load of any other type fails to link.
 */
template<typename T>
struct root_access
{
    /// Holds @p handle as the root of a load.
    static auto hold(const asset_handle<T>& handle) -> std::shared_ptr<held_asset>;
    /// The handle @p held holds when it holds a T; null for another type.
    static auto find(const held_asset& held) -> const asset_handle<T>*;
};
} // namespace asset_load_detail

/**
 * @brief An asset being prepared for use: its own file, and the assets its strategy loads, held while the load lasts.
 * A scene's load is then committed (scene::commit, scene::commit_additive).
 *
 * Preparing touches no registry, entity, system or script: it waits for the root's load, reads a scene's or a
 * prefab's file in a pool job, and starts asset loads. Every member is for the main thread. poll() takes what
 * finished without waiting; asset_loader polls every load each frame, and wait() helps the loads along until the load
 * is ready or failed.
 */
class ENGINE_EXPORT asset_load
{
public:
    /**
     * @brief Starts loading @p root, the asset the load prepares. A load of no asset fails at once.
     * @param root The asset to load.
     * @param strategy What preparing loads.
     * @param am The asset manager that starts the assets the root names.
     * @param pool The pool whose jobs read the files.
     */
    template<typename T>
    asset_load(const asset_handle<T>& root, asset_load_strategy strategy, asset_manager& am, tpp::thread_pool& pool)
        : asset_load(asset_load_detail::root_access<T>::hold(root), strategy, am, pool)
    {
    }

    /// Cancels the load when it was not committed.
    ~asset_load();
    asset_load(const asset_load&) = delete;
    auto operator=(const asset_load&) -> asset_load& = delete;

    /// Where the load is.
    auto get_state() const -> asset_load_state;
    /// Why the load failed; empty unless the state is failed.
    auto get_error() const -> const std::string&;
    /// Whether preparing ended: ready, failed, committed or cancelled.
    auto is_done() const -> bool;
    /// The key of the root, kept for messages: unloading the asset empties its handle's.
    auto get_key() const -> const std::string&;
    /// The uids of the assets the load started and holds, the root not included.
    auto get_held_uids() const -> std::vector<hpp::uuid>;
    /**
     * @brief How far preparing is, from 0 to 1: the share of the root and the assets found so far that finished
     * loading. Never moves back, also while the all strategy finds more; 1 once the load is done.
     */
    auto get_progress() const -> float;

    /// The root as a handle of T; null when the root is of another type.
    template<typename T>
    auto find_root() const -> const asset_handle<T>*
    {
        return asset_load_detail::root_access<T>::find(*root_);
    }

    /// Takes the results that finished since the last poll and starts the next step. Never waits.
    void poll();
    /// Waits until the load is ready or failed, running its jobs on this thread when no worker is free to.
    /// Returns at once when it was committed or cancelled.
    void wait();
    /// Stops preparing and lets go of what the load holds. Assets already loaded stay with the asset manager.
    void cancel();
    /// Marks the root and every asset the load holds used, so idle eviction does not demote one while the load
    /// lasts; one demoted already starts loading again. asset_loader calls it about once a second.
    void keep_held() const;

    /**
     * @brief Waits for a scene's load, reads the scene with @p read, and lets go of what the load holds: the scene's
     * components hold what they use. scene::commit and scene::commit_additive read a scene's load with it.
     *
     * A load whose root is not a scene, and a failed, cancelled or already committed load, are refused with the
     * reason logged, and @p read does not run.
     * @param read Reads the scene from its file and returns whether the read succeeded: the load is then committed,
     * otherwise failed.
     * @return Whether the scene was read.
     */
    auto commit(const std::function<bool(const asset_handle<scene_prefab>&)>& read) -> bool;

private:
    friend class asset_loader;

    /// A load of the root @p root holds, as asset_load_detail::root_access holds it; never null.
    asset_load(std::shared_ptr<asset_load_detail::held_asset> root,
               asset_load_strategy strategy,
               asset_manager& am,
               tpp::thread_pool& pool);

    /// The step of preparing that is in work.
    enum class step : uint8_t
    {
        /// The root is loading.
        root,
        /// A job checks a scene's or a prefab's file and finds what it names.
        read_document,
        /// The all strategy waits for the assets it started and starts what they name.
        assets,
    };

    auto wait_to_commit() -> bool;
    void fail_without_root();
    void take_root();
    void take_document_findings();
    void start_named(const asset_load_detail::named_assets& named);
    void start_key(const std::string& key, bool is_ui_link);
    void end_with_named(const asset_load_detail::named_assets& named);
    void poll_assets();
    auto take_finished_walks(asset_load_detail::named_assets& named) -> bool;
    auto take_finished_assets(size_t first, asset_load_detail::named_assets& named) -> bool;
    void wait_for_assets();
    void update_progress();
    void finish(asset_load_state state, std::string error = {});

    std::shared_ptr<asset_load_detail::held_asset> root_;
    /// The root's key, kept for messages: unloading the asset empties its handle's.
    std::string id_;
    /// What the root is called in messages: scene, prefab or asset.
    const char* noun_;
    asset_load_strategy strategy_;
    asset_manager& am_;
    tpp::thread_pool& pool_;
    asset_load_state state_{asset_load_state::preparing};
    step step_{step::root};
    std::string error_;
    tpp::job_future<asset_load_detail::file_findings> document_job_;
    std::vector<std::shared_ptr<asset_load_detail::held_asset>> held_;
    /// The keys started, so each asset is held once.
    std::unordered_set<std::string> started_keys_;
    /// The held assets the all strategy has not seen loaded yet, as indices into held_.
    std::vector<size_t> waiting_;
    /// Walks of prefab files the all strategy started and has not taken yet.
    std::vector<tpp::job_future<asset_load_detail::named_assets>> walk_jobs_;
    size_t walks_started_{};
    float progress_{};
};

/**
 * @brief Starts loads and keeps them moving: every load it starts is polled each frame while someone owns it.
 *
 * A load belongs to whoever holds the pointer prepare() returns; when the last owner lets go, the load is cancelled.
 */
class ENGINE_EXPORT asset_loader
{
public:
    /// How long the loader owns a load it keeps under an id.
    enum class keep_until : uint8_t
    {
        /// Until the load is done: ready, failed or cancelled. An asset's load for a script ends there.
        done,
        /// Until it is committed, failed or cancelled: a scene's load stays ready until it is switched to or added.
        committed,
    };

    /// Polls the loads every frame from here on.
    auto init(rtti::context& ctx) -> bool;
    /// Cancels every load still owned, so none holds an asset past the asset manager.
    auto deinit(rtti::context& ctx) -> bool;

    /// Starts preparing @p root. Main thread.
    template<typename T>
    auto prepare(const asset_handle<T>& root, asset_load_strategy strategy) -> std::shared_ptr<asset_load>
    {
        return start(asset_load_detail::root_access<T>::hold(root), strategy);
    }

    /**
     * @brief Starts preparing @p root, the asset looked up by @p uid. When no asset has that id, the load fails at once
     * and its error names the id. Main thread.
     */
    template<typename T>
    auto prepare(const asset_handle<T>& root, const hpp::uuid& uid, asset_load_strategy strategy)
        -> std::shared_ptr<asset_load>
    {
        auto load = prepare(root, strategy);
        if(root.id().empty() && !uid.is_nil())
        {
            fail_unknown_id(*load, uid);
        }
        return load;
    }

    /**
     * @brief Owns @p load under an id, for code that holds an id rather than the load, as scripts do. The loader
     * lets go of the load once it ended as @p until says, and keeps only the state and error it ended with. The end
     * of play cancels the loads kept during it and forgets their ids; a load kept outside play, as an editor tool's,
     * stays. Main thread.
     * @return The id, never 0 and never reused.
     */
    auto keep(std::shared_ptr<asset_load> load, keep_until until) -> uint32_t;
    /**
     * @brief Gives an id to a load that could not start, failed with @p error, for code that reads loads by id: a
     * script that asked for an asset type the engine does not load. Main thread.
     * @return The id, as keep returns it.
     */
    auto keep_failed(std::string error) -> uint32_t;
    /// The load kept under @p id, or null when it ended or play ended. Main thread.
    auto find_kept(uint32_t id) const -> std::shared_ptr<asset_load>;
    /// The state of the load kept under @p id, or the state it ended with; cancelled for an id play forgot.
    auto get_kept_state(uint32_t id) const -> asset_load_state;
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
    /// Cancels the load kept under @p id and drops its action. A load that ended stays as it ended: an asset's load
    /// once it is done, a scene's once it is committed.
    void cancel_kept(uint32_t id);

    /// Polls every load someone still owns, and runs the actions of kept loads that are done. Main thread.
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// Marks the ids kept from here on as the play's.
    void on_play_begin(rtti::context& ctx);
    /// Cancels and lets go of every load kept during the play, and forgets their ids: what a game kept in one play
    /// does nothing in the next.
    void on_play_end(rtti::context& ctx);

private:
    /// A load kept under an id, and what runs once it is done.
    struct kept_load
    {
        std::shared_ptr<asset_load> load;
        keep_until until{};
        std::function<void()> action;
        bool has_action{};
    };

    /// The state a kept load ended with other than ready, kept after the loader let go of it.
    struct ended_load
    {
        asset_load_state state{};
        std::string error;
    };

    auto start(std::shared_ptr<asset_load_detail::held_asset> root, asset_load_strategy strategy)
        -> std::shared_ptr<asset_load>;
    auto is_ended_ready(uint32_t id) const -> bool;
    auto is_forgotten(uint32_t id) const -> bool;
    static void fail_unknown_id(asset_load& load, const hpp::uuid& uid);
    void keep_held_now_and_then(const frame_times& times);
    void run_done_actions();
    void end_finished_kept_loads();

    std::vector<std::weak_ptr<asset_load>> loads_;
    /// Real time until the next keep_held of the polled loads.
    delta_t until_keep_held_{};
    /// By id, so actions that come due in one frame run in the order their loads were kept.
    std::map<uint32_t, kept_load> kept_;
    /// Loads that ended failed, cancelled or committed, by id. One that ended ready is not listed: an id neither kept,
    /// listed nor forgotten ended ready, so loads that end ready leave nothing behind. The others stay listed until
    /// the play that kept them ends, so a game keeps the state and the error text of each until then.
    std::map<uint32_t, ended_load> ended_;
    uint32_t last_kept_id_{};
    /// The first id kept in the play that runs, or in the next one: the ids before it stay at its end.
    uint32_t play_first_id_{1};
    /// The first and last ids of each play that ended: its end forgot them.
    std::vector<std::pair<uint32_t, uint32_t>> forgotten_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
