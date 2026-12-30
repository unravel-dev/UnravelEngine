#pragma once
#include <engine/engine_export.h>

#include "asset_flags.h"
#include "asset_storage.h"
#include "impl/asset_extensions.h"
#include <cassert>
#include <functional>
#include <map>
#include <mutex>
#include <type_traits>
#include <unordered_map>

namespace unravel
{

struct threader;

/**
 * @class asset_manager
 * @brief Manages assets, including loading, unloading, and storage.
 */
class asset_manager
{
public:
    /**
     * @brief Constructs an asset manager with the given context.
     * @param ctx The context for the asset manager.
     */
    asset_manager(rtti::context& ctx);

    /**
     * @brief Destructs the asset manager.
     */
    ~asset_manager();

    /**
     * @brief Sets the parent asset manager.
     * @param parent The parent asset manager.
     */
    void set_parent(asset_manager* parent);

    /**
     * @brief Initializes the asset manager with the given context.
     * @param ctx The context to initialize with.
     * @return True if initialization was successful, false otherwise.
     */
    auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Deinitializes the asset manager with the given context.
     * @param ctx The context to deinitialize.
     * @return True if deinitialization was successful, false otherwise.
     */
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Unloads all assets.
     */
    void unload_all();

    /**
     * @brief Unloads all assets in a specified group.
     * @param group The group to unload.
     */
    void unload_group(const std::string& group);

    /**
     * @brief Loads an asset database from a protocol.
     * @param protocol The protocol to load from.
     * @return True if the database was loaded successfully, false otherwise.
     */
    auto load_database(const std::string& protocol) -> bool;

    /// Decides, by asset location, which database entries a saved copy keeps.
    using database_filter = std::function<bool(const std::string& location)>;

    /**
     * @brief Saves the asset database to a specified path.
     * @param protocol The protocol to use for saving.
     * @param path The path to save the database to.
     * @param include Keeps the entries it accepts; empty keeps every entry. The database itself is
     * not changed.
     */
    void save_database(const std::string& protocol, const fs::path& path, const database_filter& include = {});

    /**
     * @brief Removes asset information for a specified path.
     * @param path The path of the asset.
     */
    void remove_asset_info_for_path(const fs::path& path);

    /// Moves the database entry of the asset at @p path to @p new_path, keeping its id: what a rename of
    /// the source file means, whether or not its compiled asset could move along.
    void rename_asset_info_for_path(const fs::path& path, const fs::path& new_path);

    /**
     * @brief Removes asset information for a specified key.
     * @param key The key of the asset.
     */
    void remove_asset_info_for_key(const std::string& key);


    void register_asset_info_for_path(const fs::path& path, bool override);
    /**
     * @brief Adds asset information for a specified path.
     * @param path The path of the asset.
     * @param meta The metadata of the asset.
     * @return The UUID of the added asset.
     */
    auto add_asset_info_for_path(const fs::path& path, const asset_meta& meta, bool override) -> hpp::uuid;

    /**
     * @brief Adds asset information for a specified key.
     * @param key The key of the asset.
     * @param meta The metadata of the asset.
     * @return The UUID of the added asset.
     */
    auto add_asset_info_for_key(const std::string& key, const asset_meta& meta, bool override) -> hpp::uuid;

    /**
     * @brief Gets metadata for a resource uid.
     * @param uid The the uuid of the resource.
     * @return Meta object containing information.
     */
    auto get_metadata(const hpp::uuid& uid) const -> asset_database::meta;
    auto get_metadata_for_path(const fs::path& path) const -> asset_database::meta;
    /// The entry of the asset at `key`. A built-in shape named in its earlier spelling ("engine:/embedded/cube")
    /// is the shape's file.
    auto get_metadata_for_key(const std::string& key) const -> asset_database::meta;
    /// Whether the texture at `key` was imported as a normal map: from its import settings, or in a deployed game from
    /// its asset index (asset_database::meta::get_shipped_info).
    auto is_normal_map_texture(const std::string& key) const -> bool;
    auto generate_metadata(const fs::path& p) const -> asset_meta;

    /**
     * @brief Gets typed header info for an asset without loading it.
     * @tparam HeaderT The header info type (e.g. texture_header_info).
     * @param uid The UUID of the asset.
     * @return Shared pointer to the header, or nullptr if not available.
     */
    template<typename HeaderT>
    auto get_header(const hpp::uuid& uid) const -> std::shared_ptr<HeaderT>
    {
        return safe_pointer_cast<HeaderT>(get_metadata(uid).meta.header);
    }

    /**
     * @brief Adds a storage for a specific type.
     * @tparam S The type of storage.
     * @tparam Args The arguments for constructing the storage.
     * @param args The arguments for constructing the storage.
     * @return A reference to the added storage.
     */
    template<typename S, typename... Args>
    auto add_storage(Args&&... args) -> asset_storage<S>&
    {
        auto operation = storages_.emplace(hpp::type_id<asset_storage<S>>().hash_code(),
                                           std::make_unique<asset_storage<S>>(std::forward<Args>(args)...));

        return static_cast<asset_storage<S>&>(*operation.first->second);
    }

    /**
     * @brief Gets an asset by its key.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     * @param flags The load flags for the asset.
     * @param mode Whether to load immediately or defer until first get().
     * @return The handle to the asset.
     */
    template<typename T>
    auto get_asset(const std::string& key,
                   load_flags flags = load_flags::standard,
                   load_mode mode = load_mode::immediate) -> asset_handle<T>
    {
        auto& storage = get_storage<T>();
        return load_asset_from_file_impl<T>(resolve_key<T>(key),
                                            flags,
                                            mode,
                                            storage.container_mutex,
                                            storage.container,
                                            storage.container_by_uid,
                                            storage.load_from_file);
    }

    /**
     * @brief Gets an asset by its UUID.
     * @tparam T The type of the asset.
     * @param uid The UUID of the asset.
     * @param flags The load flags for the asset.
     * @param mode Whether to load immediately or defer until first get().
     * @return The handle to the asset.
     */
    template<typename T>
    auto get_asset(const hpp::uuid& uid,
                   load_flags flags = load_flags::standard,
                   load_mode mode = load_mode::immediate) -> asset_handle<T>
    {
        // Fast path: an already-requested asset is indexed by uid, so we can skip resolving
        // the uid to a location through the metadata databases and re-hashing the key. A
        // reload must go through the slow path since it has to re-dispatch the load task.
        if(flags != load_flags::reload)
        {
            auto& storage = get_storage<T>();
            std::unique_lock<std::recursive_mutex> lock(storage.container_mutex);
            auto it = storage.container_by_uid.find(uid);
            if(it != storage.container_by_uid.end())
            {
                asset_handle<T> found = it->second;
                lock.unlock();
                return as_requested(std::move(found), mode);
            }
        }

        auto meta = get_metadata(uid);
        if(!meta.location.empty())
        {
            const auto& key = meta.location;
            return get_asset<T>(key, flags, mode);
        }

        if(parent_)
        {
            return parent_->get_asset<T>(uid, flags, mode);
        }
        return {};
    }

    /**
     * @brief Gets an asset by its UUID, or an empty handle when it cannot be resolved.
     *
     * Unlike @ref get_asset this tolerates a manager that is not initialized yet: the
     * per-type storages are registered in @ref init, and the context holds the manager from
     * engine::create onwards, so anything running in between - deserializing an asset handle
     * out of the project settings peeked for cold boot, for instance - would otherwise ask
     * for a storage that does not exist. A nil uid is answered the same way.
     * @tparam T The type of the asset.
     * @param uid The UUID of the asset.
     * @param flags The load flags for the asset.
     * @param mode Whether to load immediately or defer until first get().
     * @return The handle to the asset, or an empty handle.
     */
    template<typename T>
    auto try_get_asset(const hpp::uuid& uid,
                       load_flags flags = load_flags::standard,
                       load_mode mode = load_mode::immediate) -> asset_handle<T>
    {
        if(uid.is_nil() || !has_storage<T>())
        {
            return {};
        }
        return get_asset<T>(uid, flags, mode);
    }

    /**
     * @brief Whether this manager or its parent holds an asset of type T with this UUID.
     *
     * Loads nothing and reads no database: it answers for the assets requested so far, loaded or
     * not.
     * @tparam T The type of the asset.
     * @param uid The UUID of the asset.
     * @return True if a handle of type T with this UUID is held.
     */
    template<typename T>
    auto has_asset(const hpp::uuid& uid) const -> bool
    {
        if(uid.is_nil() || !has_storage<T>())
        {
            return false;
        }
        {
            auto& storage = get_storage<T>();
            std::lock_guard<std::recursive_mutex> lock(storage.container_mutex);
            if(storage.container_by_uid.find(uid) != storage.container_by_uid.end())
            {
                return true;
            }
        }
        return parent_ != nullptr && parent_->has_asset<T>(uid);
    }

    /**
     * @brief Registers an asset by key without loading it.
     * The actual load is triggered on the first handle.get() call.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     * @return A deferred handle to the asset.
     */
    template<typename T>
    auto register_asset(const std::string& key) -> asset_handle<T>
    {
        auto& storage = get_storage<T>();
        return register_asset_impl<T>(resolve_key<T>(key),
                                      storage.container_mutex,
                                      storage.container,
                                      storage.container_by_uid,
                                      storage.load_from_file);
    }

    /**
     * @brief Registers an asset by UUID without loading it.
     * The actual load is triggered on the first handle.get() call.
     * @tparam T The type of the asset.
     * @param uid The UUID of the asset.
     * @return A deferred handle to the asset.
     */
    template<typename T>
    auto register_asset(const hpp::uuid& uid) -> asset_handle<T>
    {
        auto meta = get_metadata(uid);
        if(!meta.location.empty())
        {
            return register_asset<T>(meta.location);
        }
        if(parent_)
        {
            return parent_->register_asset<T>(uid);
        }
        return {};
    }

    /**
     * @brief Triggers loading on all deferred handles of a given type.
     * Non-blocking: starts background loads but does not wait.
     * @tparam T The type of the assets to preload.
     */
    template<typename T>
    void preload_assets()
    {
        auto& storage = get_storage<T>();
        storage.preload_all();
    }

    /**
     * @brief Triggers loading on all deferred handles across every registered storage.
     * Non-blocking: starts background loads but does not wait.
     * Useful for game runtime preloading after scene deserialization.
     */
    void preload_all_assets();

    /**
     * @brief Finds an asset by its key.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     * @return A constant reference to the handle of the asset.
     */
    template<typename T>
    auto find_asset(const std::string& key) const -> const asset_handle<T>&
    {
        auto& storage = get_storage<T>();
        return find_asset_impl<T>(resolve_key<T>(key), storage.container_mutex, storage.container);
    }

    /**
     * @brief Gets an asset handle from an instance.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     * @param entry The shared pointer to the asset instance.
     * @return The handle to the asset.
     */
    template<typename T>
    auto get_asset_from_instance(const std::string& key, std::shared_ptr<T> entry) -> asset_handle<T>
    {
        auto& storage = get_storage<T>();
        return get_asset_from_instance_impl(key,
                                            entry,
                                            storage.container_mutex,
                                            storage.container,
                                            storage.container_by_uid,
                                            storage.load_from_instance);
    }

    /**
     * @brief Renames an asset.
     * @tparam T The type of the asset.
     * @param key The current key of the asset.
     * @param new_key The new key for the asset.
     */
    template<typename T>
    void rename_asset(const std::string& key, const std::string& new_key)
    {
        for(auto& kvp : databases_)
        {
            auto& db = kvp.second;
            db.rename_asset(key, new_key);
        }

        auto& storage = get_storage<T>();

        std::lock_guard<std::recursive_mutex> lock(storage.container_mutex);
        auto it = storage.container.find(key);
        if(it != storage.container.end())
        {
            // A copy shares the handle's link; the entry goes before the new one is inserted, which may rehash.
            auto handle = it->second;
            storage.container.erase(it);
            handle.set_internal_id(new_key);
            // A load not done yet would read the old path, which the rename emptied: it is set up again for
            // the new one, as an evicted asset's is. A loaded asset keeps what it holds.
            if(handle.is_deferred() || handle.is_loading())
            {
                get_pool().stop(handle.task_id());
                handle.demote_to_deferred();
                storage.load_from_file(get_pool(), handle, new_key, load_mode::deferred);
            }
            storage.container[new_key] = handle;
        }

        if(parent_)
        {
            parent_->rename_asset<T>(key, new_key);
        }
    }

    /**
     * @brief Unloads an asset by its key.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     */
    template<typename T>
    void unload_asset(const std::string& key)
    {
        auto& storage = get_storage<T>();
        storage.unload_single(get_pool(), key);

        if(parent_)
        {
            parent_->unload_asset<T>(key);
        }
    }

    /**
     * @brief Gets all assets in a specified group.
     * @tparam T The type of the assets.
     * @param group The group to get assets from.
     * @return A vector of handles to the assets.
     */
    template<typename T>
    auto get_assets(const std::string& group = {}) const -> std::vector<asset_handle<T>>
    {
        auto& storage = get_storage<T>();
        auto assets = storage.get_group(group);

        if(parent_)
        {
            auto passets = parent_->get_assets<T>(group);
            std::move(std::begin(passets), std::end(passets), std::back_inserter(assets));
        }

        return assets;
    }

    /**
     * @brief Gets all assets that satisfy a predicate.
     * @tparam T The type of the assets.
     * @tparam F The predicate function.
     * @param predicate The predicate function.
     * @return A vector of handles to the assets that satisfy the predicate.
     */
    template<typename T, typename F>
    auto get_assets_with_predicate(F&& predicate) const -> std::vector<asset_handle<T>>
    {
        auto& storage = get_storage<T>();
        return storage.get_with_condition(std::forward<F>(predicate));
    }

    /**
     * @brief Applies a callback function to each asset.
     * @tparam T The type of the assets.
     * @tparam F The callback function.
     * @param callback The callback function.
     */
    template<typename T, typename F>
    void for_each_asset(F&& callback)
    {
        auto& storage = get_storage<T>();
        std::lock_guard<std::recursive_mutex> lock(storage.container_mutex);

        for(const auto& el : storage.container)
        {
            callback(el);
        }

        if(parent_)
        {
            parent_->for_each_asset<T, F>(std::forward<F>(callback));
        }
    }

    /**
     * @brief Gets all assets.
     * @return A vector of handles to the assets.
     */
    auto get_all_assets(const std::string& group) const -> std::vector<std::string>;

    /**
     * @brief A copy of a protocol's asset database (uid to location and metadata), for walks that
     * look many assets up and must not hold the database lock meanwhile.
     * @param group A path of the protocol, such as "app:/".
     */
    auto get_database_snapshot(const std::string& group) const -> asset_database::database_t;

    /**
     * @brief The same for the assets whose location @p is_wanted takes, which costs no copy of the others.
     * @param is_wanted Called under the database lock for every asset of the protocol.
     */
    auto get_database_snapshot(const std::string& group, const std::function<bool(const std::string& location)>& is_wanted) const
        -> asset_database::database_t;

    /**
     * @brief Evicts full-loaded assets not accessed within the given duration.
     * Demotes them back to deferred state so they can be re-loaded on next access.
     * @param group The group to evict assets from.
     * @param max_idle Maximum idle duration before eviction.
     */
    void evict_unused_assets(const std::string& group, std::chrono::steady_clock::duration max_idle);

    /**
     * @brief Frees the asset handle states that were replaced (loads, reloads, unloads) while
     * another thread was reading them, now that no thread can. Called once per frame; cheap when
     * nothing waits.
     */
    void free_retired_handle_states();

        /**
     * @brief Adds an asset with a specified key.
     * @param key The key of the asset.
     * @return The UUID of the added asset.
     */
     auto add_asset(const std::string& key, bool override = false) -> hpp::uuid;

     /**
      * @brief Adds an asset with a specified path.
      * @param path The path of the asset.
      * @param override Whether to override the asset if it already exists.
      * @return The UUID of the added asset.
      */
     auto add_asset_for_path(const fs::path& path, bool override = false) -> hpp::uuid;
 

private:
    /**
     * @brief Gets the asset database for a specified group.
     * @param group The group to get the database for.
     * @return A reference to the asset database.
     */
    auto get_database(const std::string& group) -> asset_database&;

    /**
     * @brief Removes an asset database for a specified group.
     * @param group The group to remove the database for.
     */
    void remove_database(const std::string& group);


    /**
     * @brief Loads an asset from a file.
     * @tparam T The type of the asset.
     * @tparam F The function to load the asset.
     * @param key The key of the asset.
     * @param flags The load flags for the asset.
     * @param mode Whether to load immediately or defer until first get().
     * @param container_mutex The mutex for the asset container.
     * @param container The container for the assets.
     * @param container_by_uid The uid index mirroring the container.
     * @param load_func The function to load the asset.
     * @return The handle to the asset.
     */
    template<typename T, typename F>
    auto load_asset_from_file_impl(const std::string& key,
                                   load_flags flags,
                                   load_mode mode,
                                   std::recursive_mutex& container_mutex,
                                   typename asset_storage<T>::request_container_t& container,
                                   typename asset_storage<T>::uid_container_t& container_by_uid,
                                   F&& load_func) -> asset_handle<T>
    {
        if(flags != load_flags::reload)
        {
            auto inst = find_asset_impl<T>(key, container_mutex, container);
            if(inst)
            {
                return as_requested(std::move(inst), mode);
            }
        }

        std::unique_lock<std::recursive_mutex> lock(container_mutex);

        auto& handle = container[key];
        if(load_func)
        {
            auto uid = add_asset(key);

            if(handle.is_valid())
            {
                get_pool().stop(handle.task_id());
                handle.invalidate();
            }

            handle.set_internal_ids(uid, key);
            container_by_uid[uid] = handle;
            load_func(get_pool(), handle, key, mode);
        }

        return handle;
    }

    /**
     * @brief Registers an asset handle with a deferred pool job.
     * The job is stored but not queued -- it runs when handle.get() is first called.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     * @param container_mutex The mutex for the asset container.
     * @param container The container for the assets.
     * @param container_by_uid The uid index mirroring the container.
     * @param load_func The function to load the asset (called with deferred mode).
     * @return A deferred handle to the asset.
     */
    template<typename T>
    auto register_asset_impl(const std::string& key,
                             std::recursive_mutex& container_mutex,
                             typename asset_storage<T>::request_container_t& container,
                             typename asset_storage<T>::uid_container_t& container_by_uid,
                             typename asset_storage<T>::load_from_file_t& load_func) -> asset_handle<T>
    {
        auto inst = find_asset_impl<T>(key, container_mutex, container);
        if(inst)
        {
            return inst;
        }

        std::lock_guard<std::recursive_mutex> lock(container_mutex);

        auto& handle = container[key];
        auto uid = add_asset(key);
        handle.set_internal_ids(uid, key);
        container_by_uid[uid] = handle;
        load_func(get_pool(), handle, key, load_mode::deferred);

        return handle;
    }

    /**
     * @brief Gets an asset handle from an instance.
     * @tparam T The type of the asset.
     * @tparam F The function to load the asset.
     * @param key The key of the asset.
     * @param entry The shared pointer to the asset instance.
     * @param container_mutex The mutex for the asset container.
     * @param container The container for the assets.
     * @param container_by_uid The uid index mirroring the container.
     * @param load_func The function to load the asset.
     * @return The handle to the asset.
     */
    template<typename T, typename F>
    auto get_asset_from_instance_impl(const std::string& key,
                                      std::shared_ptr<T> entry,
                                      std::recursive_mutex& container_mutex,
                                      typename asset_storage<T>::request_container_t& container,
                                      typename asset_storage<T>::uid_container_t& container_by_uid,
                                      F&& load_func) -> asset_handle<T>
    {
        auto inst = find_asset_impl<T>(key, container_mutex, container);
        if(inst)
        {
            return inst;
        }

        std::lock_guard<std::recursive_mutex> lock(container_mutex);

        auto& handle = container[key];
        if(load_func)
        {
            auto uid = add_asset(key);

            handle.set_internal_ids(uid, key);
            container_by_uid[uid] = handle;
            // The instance is ready at once: nothing waits with the mutex held.
            load_func(handle, entry);
        }

        return handle;
    }

    /**
     * @brief A handle found for a request, as the request's mode asks: an immediate request starts the load an
     * earlier deferred request left waiting, so an immediate request always has its asset on the way.
     */
    template<typename T>
    static auto as_requested(asset_handle<T> handle, load_mode mode) -> asset_handle<T>
    {
        if(mode == load_mode::immediate)
        {
            handle.submit();
        }
        return handle;
    }

    /**
     * @brief Finds an asset handle by its key.
     * @tparam T The type of the asset.
     * @param key The key of the asset.
     * @param container_mutex The mutex for the asset container.
     * @param container The container for the assets.
     * @return A constant reference to the handle of the asset.
     */
    template<typename T>
    auto find_asset_impl(const std::string& key,
                         std::recursive_mutex& container_mutex,
                         typename asset_storage<T>::request_container_t& container) const -> const asset_handle<T>&
    {
        std::lock_guard<std::recursive_mutex> lock(container_mutex);
        auto it = container.find(key);
        if(it != container.end())
        {
            return it->second;
        }

        if(parent_)
        {
            return parent_->find_asset_impl<T>(key, container_mutex, container);
        }

        return asset_handle<T>::get_empty();
    }

    /**
     * @brief The key a request for `key` loads: a key without an extension gets the one of its file, and a key in
     * the earlier spelling of a built-in shape ("engine:/embedded/cube") or a default material
     * ("engine:/embedded/standard") names its file.
     * @tparam T The type of the asset.
     */
    template<typename T>
    auto resolve_key(const std::string& key) const -> std::string
    {
        if(!ex::should_keep_key_as_is(key))
        {
            return ex::resolve_key_missing_extension<T>(key);
        }
        if constexpr(std::is_same_v<T, mesh>)
        {
            return resolve_built_in_mesh_key(key);
        }
        else if constexpr(std::is_same_v<T, material>)
        {
            return resolve_default_material_key(key);
        }
        else
        {
            return key;
        }
    }

    /// `key`, or the file of the built-in shape it names in the earlier spelling when the engine has that shape.
    auto resolve_built_in_mesh_key(const std::string& key) const -> std::string;

    /// `key`, or the file of the default material it names in the earlier spelling when the engine has it.
    auto resolve_default_material_key(const std::string& key) const -> std::string;

    /// `key`, or `engine_key` (the engine file a key in an earlier spelling names) when a database has it; `key` when
    /// `engine_key` is empty.
    auto resolve_engine_key(const std::string& key, const std::string& engine_key) const -> std::string;

    /// The entry the database of `key`'s protocol holds at exactly `key`; without a location when it holds none.
    auto find_metadata_for_key(const std::string& key) const -> asset_database::meta;

    /**
     * @brief Checks whether the storage for an asset type has been registered.
     * @tparam S The type of the asset.
     * @return True if assets of this type can be requested.
     */
    template<typename S>
    auto has_storage() const -> bool
    {
        return storages_.find(hpp::type_id<asset_storage<S>>().hash_code()) != storages_.end();
    }

    /**
     * @brief Gets the storage for a specific type.
     * @tparam S The type of the storage.
     * @return A reference to the storage.
     */
    template<typename S>
    auto get_storage() -> asset_storage<S>&
    {
        // at() over find(): storages are registered in init(), so a miss means an asset was
        // requested before the manager was initialized. That has to report - dereferencing
        // the end iterator crashed inside the storage mutex instead. Matches the const overload.
        auto& storage = storages_.at(hpp::type_id<asset_storage<S>>().hash_code());
        return (static_cast<asset_storage<S>&>(*storage.get()));
    }

    /**
     * @brief Gets the storage for a specific type (const version).
     * @tparam S The type of the storage.
     * @return A constant reference to the storage.
     */
    template<typename S>
    auto get_storage() const -> asset_storage<S>&
    {
        auto& storage = storages_.at(hpp::type_id<asset_storage<S>>().hash_code());
        return (static_cast<asset_storage<S>&>(*storage.get()));
    }

    /// The thread pool for asset loading tasks.
    auto get_pool() const -> tpp::thread_pool&;

    /// Owns the thread pool, which it starts after this manager is constructed.
    threader& threader_;
    /// Different storages for assets.
    std::unordered_map<std::size_t, std::unique_ptr<basic_storage>> storages_{};
    /// Mutex for database operations.
    mutable std::mutex db_mutex_;
    /// Map of asset databases.
    std::map<std::string, asset_database, std::less<>> databases_{};
    /// Parent asset manager.
    asset_manager* parent_{};
};

} // namespace unravel
