#include "asset_manager.h"
#include "filesystem/filesystem.h"
#include "impl/asset_extensions.h"
#include "impl/asset_reader.h"
#include <engine/defaults/engine_asset_keys.h>

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/ecs/prefab.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/physics/physics_material.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/ui/ui_tree.h>
#include <engine/ui/style_sheet.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/font.h>

#include <engine/scripting/script.h>

#include <graphics/shader.h>
#include <graphics/texture.h>

namespace unravel
{
asset_manager::asset_manager(rtti::context& ctx) : threader_(ctx.get_cached<threader>())
{
}

auto asset_manager::get_pool() const -> tpp::thread_pool&
{
    assert(threader_.pool && "The job pool starts in threader::init, before any asset loads.");
    return *threader_.pool;
}

asset_manager::~asset_manager() = default;

void asset_manager::set_parent(asset_manager* parent)
{
    parent_ = parent;
}

auto asset_manager::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    init_fonts();
    {
        auto& storage = add_storage<gfx::shader>();
        storage.load_from_file = asset_reader::load_from_file<gfx::shader>;
        storage.load_from_instance = asset_reader::load_from_instance<gfx::shader>;
    }
    {
        auto& storage = add_storage<gfx::texture>();
        // A normal map's import settings travel in the asset index, also in a deployed game.
        storage.load_from_file =
            [this](tpp::thread_pool& pool, asset_handle<gfx::texture>& output, const std::string& key, load_mode mode)
        {
            return asset_reader::load_texture_from_file(pool, output, key, mode, is_normal_map_texture(key));
        };
        storage.load_from_instance = asset_reader::load_from_instance<gfx::texture>;
    }

    {
        auto& storage = add_storage<material>();
        storage.load_from_file = asset_reader::load_from_file<material>;
        storage.load_from_instance = asset_reader::load_from_instance<material>;
    }

    {
        auto& storage = add_storage<mesh>();
        storage.load_from_file = asset_reader::load_from_file<mesh>;
        storage.load_from_instance = asset_reader::load_from_instance<mesh>;
    }

    {
        auto& storage = add_storage<animation_clip>();
        storage.load_from_file = asset_reader::load_from_file<animation_clip>;
        storage.load_from_instance = asset_reader::load_from_instance<animation_clip>;
    }

    {
        auto& storage = add_storage<animation_controller>();
        storage.load_from_file = asset_reader::load_from_file<animation_controller>;
        storage.load_from_instance = asset_reader::load_from_instance<animation_controller>;
    }

    {
        auto& storage = add_storage<prefab>();
        storage.load_from_file = asset_reader::load_from_file<prefab>;
        storage.load_from_instance = asset_reader::load_from_instance<prefab>;
    }

    {
        auto& storage = add_storage<scene_prefab>();
        storage.load_from_file = asset_reader::load_from_file<scene_prefab>;
        storage.load_from_instance = asset_reader::load_from_instance<scene_prefab>;
    }

    {
        auto& storage = add_storage<physics_material>();
        storage.load_from_file = asset_reader::load_from_file<physics_material>;
        storage.load_from_instance = asset_reader::load_from_instance<physics_material>;
    }

    {
        auto& storage = add_storage<foliage_type>();
        storage.load_from_file = asset_reader::load_from_file<foliage_type>;
        storage.load_from_instance = asset_reader::load_from_instance<foliage_type>;
    }

    {
        auto& storage = add_storage<destructible>();
        storage.load_from_file = asset_reader::load_from_file<destructible>;
        storage.load_from_instance = asset_reader::load_from_instance<destructible>;
    }

    {
        auto& storage = add_storage<foliage_store>();
        storage.load_from_file = asset_reader::load_from_file<foliage_store>;
        storage.load_from_instance = asset_reader::load_from_instance<foliage_store>;
    }

    {
        auto& storage = add_storage<ui_tree>();
        storage.load_from_file = asset_reader::load_from_file<ui_tree>;
        storage.load_from_instance = asset_reader::load_from_instance<ui_tree>;
    }

    {
        auto& storage = add_storage<style_sheet>();
        storage.load_from_file = asset_reader::load_from_file<style_sheet>;
        storage.load_from_instance = asset_reader::load_from_instance<style_sheet>;
    }

    {
        auto& storage = add_storage<audio_clip>();
        storage.load_from_file = asset_reader::load_from_file<audio_clip>;
        storage.load_from_instance = asset_reader::load_from_instance<audio_clip>;
    }

    {
        auto& storage = add_storage<video_clip>();
        storage.load_from_file = asset_reader::load_from_file<video_clip>;
        storage.load_from_instance = asset_reader::load_from_instance<video_clip>;
    }

    {
        auto& storage = add_storage<font>();
        storage.load_from_file = asset_reader::load_from_file<font>;
        storage.load_from_instance = asset_reader::load_from_instance<font>;
    }

    {
        auto& storage = add_storage<script>();
        storage.load_from_file = asset_reader::load_from_file<script>;
        storage.load_from_instance = asset_reader::load_from_instance<script>;
    }

    {
        auto& storage = add_storage<plugin_library>();
        storage.load_from_file = asset_reader::load_from_file<plugin_library>;
        storage.load_from_instance = asset_reader::load_from_instance<plugin_library>;
    }

    return true;
}

auto asset_manager::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    storages_.clear();
    databases_.clear();
    deinit_fonts();
    // The states the storages replaced hold their assets until no reader can reach them; free
    // them while the renderer and the pool they were loaded with are still up.
    asset_detail::epoch_domain::instance().collect_all();

    return true;
}

void asset_manager::unload_all()
{
    for(auto& pair : storages_)
    {
        auto& storage = pair.second;
        storage->unload_all(get_pool());
    }

    {
        std::lock_guard<std::mutex> lock(db_mutex_);
        databases_.clear();
    }
}

void asset_manager::unload_group(const std::string& group)
{
    for(auto& pair : storages_)
    {
        auto& storage = pair.second;
        storage->unload_group(get_pool(), group);
    }

    {
        remove_database(group);
    }
}

auto asset_manager::get_all_assets(const std::string& group) const -> std::vector<std::string>
{
    std::lock_guard<std::mutex> lock(db_mutex_);
    auto protocol = fs::extract_protocol(fs::path(group));

    std::vector<std::string> result;
    for(auto& kvp : databases_)
    {
        if(kvp.first != protocol)
        {
            continue;
        }
        auto& db = kvp.second;
        for(auto& kvp : db.get_database())
        {
            result.push_back(kvp.second.location);
        }
    }
    return result;
}

auto asset_manager::get_database_snapshot(const std::string& group) const -> asset_database::database_t
{
    std::lock_guard<std::mutex> lock(db_mutex_);
    const auto protocol = fs::extract_protocol(fs::path(group));
    const auto it = databases_.find(protocol.generic_string());
    return it == databases_.end() ? asset_database::database_t{} : it->second.get_database();
}

auto asset_manager::get_database_snapshot(const std::string& group,
                                          const std::function<bool(const std::string& location)>& is_wanted) const
    -> asset_database::database_t
{
    asset_database::database_t taken;
    std::lock_guard<std::mutex> lock(db_mutex_);
    const auto protocol = fs::extract_protocol(fs::path(group));
    const auto it = databases_.find(protocol.generic_string());
    if(it == databases_.end())
    {
        return taken;
    }
    for(const auto& entry : it->second.get_database())
    {
        if(is_wanted(entry.second.location))
        {
            taken.insert(entry);
        }
    }
    return taken;
}

auto asset_manager::get_database(const std::string& key) -> asset_database&
{
    auto protocol = fs::extract_protocol(fs::path(key));
    return databases_[protocol.generic_string()];
}

void asset_manager::remove_database(const std::string& key)
{
    auto protocol = fs::extract_protocol(fs::path(key));

    std::lock_guard<std::mutex> lock(db_mutex_);
    databases_.erase(protocol.generic_string());
}

auto asset_manager::load_database(const std::string& protocol) -> bool
{
    const auto index_file = fs::resolve_protocol(protocol + ex::get_asset_index_file_name());

    std::lock_guard<std::mutex> lock(db_mutex_);
    auto& db = get_database(protocol);
    return load_from_file(index_file.string(), db);
}

void asset_manager::save_database(const std::string& protocol, const fs::path& path, const database_filter& include)
{
    std::lock_guard<std::mutex> lock(db_mutex_);
    auto& db = get_database(protocol);
    if(!include)
    {
        save_to_file(path.string(), db);
        return;
    }
    asset_database::database_t kept;
    for(const auto& [uid, meta] : db.get_database())
    {
        if(include(meta.location))
        {
            kept.emplace(uid, meta);
        }
    }
    asset_database filtered;
    filtered.set_database(kept);
    save_to_file(path.string(), filtered);
}

auto asset_manager::add_asset(const std::string& key, bool override) -> hpp::uuid
{
    auto meta = generate_metadata(key);
    return add_asset_info_for_key(key, meta, override);
}

auto asset_manager::add_asset_for_path(const fs::path& path, bool override) -> hpp::uuid
{
    auto key = fs::convert_to_protocol(path).generic_string();
    return add_asset(key, override);
}

auto asset_manager::add_asset_info_for_path(const fs::path& path, const asset_meta& meta, bool override) -> hpp::uuid
{
    auto key = fs::convert_to_protocol(path).generic_string();
    return add_asset_info_for_key(key, meta, override);
}

auto asset_manager::add_asset_info_for_key(const std::string& key, const asset_meta& meta, bool override) -> hpp::uuid
{
    std::lock_guard<std::mutex> lock(db_mutex_);
    auto& db = get_database(key);
    return db.add_asset(key, meta, override);
}

auto asset_manager::get_metadata(const hpp::uuid& uid) const -> asset_database::meta
{
    std::lock_guard<std::mutex> lock(db_mutex_);
    for(auto& kvp : databases_)
    {
        auto& db = kvp.second;
        const auto& meta = db.get_metadata(uid);
        if(!meta.location.empty())
        {
            return meta;
        }
    }
    return {};
}

auto asset_manager::get_metadata_for_path(const fs::path& path) const -> asset_database::meta
{
    const auto key = fs::convert_to_protocol(path).generic_string();
    return get_metadata_for_key(key);
}

auto asset_manager::get_metadata_for_key(const std::string& key) const -> asset_database::meta
{
    auto meta = find_metadata_for_key(key);
    if(!meta.location.empty())
    {
        return meta;
    }
    const auto engine_key = get_engine_key_of_embedded(key);
    return engine_key.empty() ? meta : find_metadata_for_key(engine_key);
}

auto asset_manager::find_metadata_for_key(const std::string& key) const -> asset_database::meta
{
    // `databases_` is keyed by *protocol* (e.g. "app"), not by full asset key.
    // The asset's metadata lives inside the database for its protocol, so we
    // need to extract the protocol from the key before doing the map lookup.
    std::lock_guard<std::mutex> lock(db_mutex_);
    const auto protocol = fs::extract_protocol(fs::path(key)).generic_string();
    const auto it = databases_.find(protocol);
    if(it == databases_.cend())
    {
        static const asset_database::meta empty;
        return empty;
    }
    return it->second.get_metadata(key);
}

auto asset_manager::resolve_built_in_mesh_key(const std::string& key) const -> std::string
{
    return resolve_engine_key(key, get_built_in_mesh_key_of_embedded(key));
}

auto asset_manager::resolve_default_material_key(const std::string& key) const -> std::string
{
    return resolve_engine_key(key, get_default_material_key_of_embedded(key));
}

auto asset_manager::resolve_engine_key(const std::string& key, const std::string& engine_key) const -> std::string
{
    if(engine_key.empty())
    {
        return key;
    }
    if(!find_metadata_for_key(engine_key).location.empty())
    {
        return engine_key;
    }
    return parent_ ? parent_->resolve_engine_key(key, engine_key) : key;
}

auto asset_manager::is_normal_map_texture(const std::string& key) const -> bool
{
    const auto shipped = safe_pointer_cast<texture_shipped_info>(get_metadata_for_key(key).get_shipped_info());
    return shipped && shipped->normal_map;
}

auto asset_manager::generate_metadata(const fs::path& p) const -> asset_meta
{
    asset_meta meta;
    meta.type = p.extension().string();
    auto protocol = fs::extract_protocol(p);
    // embedded assets which must generate uid based on their name.
    // All assets except application assets must generate uid based on their name.
    if(meta.type.empty() || protocol != "app")
    {
        meta.uid = generate_uuid(p.generic_string());
    }
    else
    {
        meta.uid = generate_uuid();
    }

    return meta;
}

void asset_manager::remove_asset_info_for_path(const fs::path& path)
{
    auto key = fs::convert_to_protocol(path).generic_string();
    remove_asset_info_for_key(key);
}

void asset_manager::rename_asset_info_for_path(const fs::path& path, const fs::path& new_path)
{
    const auto key = fs::convert_to_protocol(path).generic_string();
    const auto new_key = fs::convert_to_protocol(new_path).generic_string();
    std::lock_guard<std::mutex> lock(db_mutex_);
    get_database(key).rename_asset(key, new_key);
}

void asset_manager::remove_asset_info_for_key(const std::string& key)
{
    std::lock_guard<std::mutex> lock(db_mutex_);
    auto& db = get_database(key);
    db.remove_asset(key);
}

void asset_manager::evict_unused_assets(const std::string& group, std::chrono::steady_clock::duration max_idle)
{
    for(auto& [type_hash, storage] : storages_)
    {
        storage->evict_unused(get_pool(), group, max_idle);
    }
}

void asset_manager::preload_all_assets()
{
    for(auto& [type_hash, storage] : storages_)
    {
        storage->preload_all();
    }
}

void asset_manager::free_retired_handle_states()
{
    asset_detail::epoch_domain::instance().collect();
}

} // namespace unravel
