#include "asset_load.h"

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_dependency_graph.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_references.h>
#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/physics/physics_material.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/threading/threader.h>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>

#include <entt/container/dense_map.hpp>
#include <filesystem/filesystem.h>
#include <graphics/texture.h>
#include <hpp/type_index.hpp>
#include <logging/logging.h>
#include <serialization/document_convert.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <exception>
#include <iterator>
#include <type_traits>
#include <unordered_set>

namespace unravel
{
namespace asset_load_detail
{
/// An asset a load holds: a handle of the asset's own type, so it stays loaded while the load holds it.
struct held_asset
{
    virtual ~held_asset() = default;
    /// The asset's type, which root_access::find checks.
    virtual auto type() const -> const hpp::type_index& = 0;
    /// The asset's uid.
    virtual auto uid() const -> hpp::uuid = 0;
    /// The asset's key; empty once the asset was unloaded.
    virtual auto key() const -> std::string = 0;
    /// What the asset is called in messages: scene, prefab or asset.
    virtual auto noun() const -> const char* = 0;
    /// Whether the handle has a load: a key that names no file has none.
    virtual auto is_valid() const -> bool = 0;
    /// Whether its load finished, loaded or failed. An asset unloaded since has no load left and counts as
    /// finished; one demoted to deferred since is started again.
    virtual auto is_finished() const -> bool = 0;
    /// Whether its load finished with the asset, not the empty one a failed load gives.
    virtual auto is_loaded() const -> bool = 0;
    /// Whether it is a scene's or a prefab's file, which a pool job reads (read_document).
    virtual auto is_document() const -> bool = 0;
    /// Checks a scene's or a prefab's file and, past the file strategy, finds what it names; @p key names it in
    /// messages, since unloading empties the handle's. Reads the file's bytes only, so a pool job runs it. Finds
    /// nothing for any other asset.
    virtual auto read_document(asset_load_strategy strategy, const std::string& key) const -> file_findings = 0;
    /// Marks the asset used, so idle eviction does not demote it while the load holds it, and starts it again if
    /// it was demoted.
    virtual void keep() const = 0;
    /// Waits for the load, running it on this thread when no worker is free to.
    virtual void wait() = 0;
    /// Adds what the loaded asset names to @p named; nothing for an asset whose load failed.
    virtual void find_named(named_assets& named) = 0;
};
} // namespace asset_load_detail

namespace
{
using asset_load_detail::file_findings;
using asset_load_detail::named_assets;

/// What an asset of a type with no references names: nothing.
template<typename T>
void add_named(const T& /*asset*/, const asset_handle<T>& /*handle*/, named_assets& /*named*/)
{
}

void add_uids(const std::vector<hpp::uuid>& uids, named_assets& named)
{
    named.uids.insert(named.uids.end(), uids.begin(), uids.end());
}

template<typename T>
void move_to_end(std::vector<T>& from, std::vector<T>& to)
{
    to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end()));
}

void add_named(const material& asset, const asset_handle<material>& /*handle*/, named_assets& named)
{
    add_uids(asset_deps::get_referenced_uids(asset), named);
}

void add_named(const mesh& asset, const asset_handle<mesh>& /*handle*/, named_assets& named)
{
    add_uids(asset_deps::get_referenced_uids(asset), named);
}

void add_named(const prefab& /*asset*/, const asset_handle<prefab>& handle, named_assets& named)
{
    named.documents.push_back(handle);
}

void add_ui_links(const std::string& text, const std::string& key, named_assets& named)
{
    auto keys = asset_references::find_ui_linked_keys(key, text);
    move_to_end(keys, named.ui_links);
}

void add_named(const ui_tree& asset, const asset_handle<ui_tree>& handle, named_assets& named)
{
    add_ui_links(asset.content, handle.id(), named);
}

void add_named(const style_sheet& asset, const asset_handle<style_sheet>& handle, named_assets& named)
{
    add_ui_links(asset.content, handle.id(), named);
}

void add_named(const animation_controller& asset,
               const asset_handle<animation_controller>& /*handle*/,
               named_assets& named)
{
    add_uids(asset_deps::get_referenced_uids(asset), named);
}

void add_named(const foliage_type& asset, const asset_handle<foliage_type>& /*handle*/, named_assets& named)
{
    add_uids(asset_deps::get_referenced_uids(asset), named);
}

void add_named(const destructible& asset, const asset_handle<destructible>& /*handle*/, named_assets& named)
{
    add_uids(asset_deps::get_referenced_uids(asset), named);
}

/// Whether T's file is a document a pool job reads: a scene's or a prefab's.
template<typename T>
constexpr bool is_document_type = std::is_same<T, scene_prefab>::value || std::is_same<T, prefab>::value;

/// What an asset of type T is called in messages.
template<typename T>
auto get_noun() -> const char*
{
    if(std::is_same<T, scene_prefab>::value)
    {
        return "scene";
    }
    if(std::is_same<T, prefab>::value)
    {
        return "prefab";
    }
    return "asset";
}

/// The failure of a load whose root could not be loaded.
auto describe_not_loaded(const char* noun, const std::string& key) -> std::string
{
    return fmt::format("The {} {} could not be loaded.", noun, key);
}

/// Whether @p text looks like an asset key: a protocol, then a path. The asset manager also holds assets under
/// protocols the file system does not know (published from memory), so the protocol itself is not checked.
auto looks_like_key(hpp::string_view text) -> bool
{
    const auto separator = text.find(":/");
    return separator != hpp::string_view::npos && separator > 0 && separator + 2 < text.size();
}

/// Whether the value at path[depth] is an entity's own id: the "uid" of a record in the "entities" list at the top of
/// a document, or in one of its "roots". A member of the same name inside a component is no record list.
auto is_entity_id(const std::vector<hpp::string_view>& path, size_t depth) -> bool
{
    const bool in_top_list = depth == 2 && path[0] == "entities";
    const bool in_root_list = depth == 4 && path[0] == "roots" && path[2] == "entities";
    return in_top_list || in_root_list;
}

/// Collects the uids and keys a document walk passes that may name assets.
struct named_text_collector
{
    named_assets& named;
    /// Every uid the walk passes, once each, in the order the walk meets it, and whether it is the id of one of the
    /// document's own entities.
    entt::dense_map<hpp::uuid, bool> uids;
    std::unordered_set<std::string> keys;
    /// The names from the document's root down to the value visited.
    std::vector<hpp::string_view> path;

    auto visit(const char* name, const serialization::tagged::reader::entry& value, size_t depth) -> bool
    {
        path.resize(depth);
        path.emplace_back(name != nullptr ? name : "");
        // A scene read never opens a nested instance's own source: the instance's content is in the walked file.
        if(value.type == serialization::tagged::value_type::string && !asset_deps::is_in_prefab_source(path, depth))
        {
            add_text(serialization::tagged::reader::bytes_of(value), depth);
        }
        return true;
    }

    void add_text(hpp::string_view text, size_t depth)
    {
        if(path[depth] != "uid")
        {
            add_key(text);
        }
        else
        {
            add_uid(text, is_entity_id(path, depth));
        }
    }

    void add_uid(hpp::string_view text, bool is_entity)
    {
        const auto uid = hpp::uuid::from_string(text);
        if(uid.has_value() && !uid->is_nil())
        {
            auto& names_entity = uids.try_emplace(*uid, false).first->second;
            names_entity = names_entity || is_entity;
        }
    }

    void add_key(hpp::string_view text)
    {
        if(!looks_like_key(text))
        {
            return;
        }
        std::string key(text.data(), text.size());
        if(keys.insert(key).second)
        {
            named.keys.push_back(std::move(key));
        }
    }

    /// Adds to the named uids those the walk passed that are no entity of the document: a link to an entity is
    /// written as a uid, as an asset is. Runs once the walk ended, since a parent lists its children before their own
    /// records.
    void add_asset_uids()
    {
        for(const auto& [uid, names_entity] : uids)
        {
            if(!names_entity)
            {
                named.uids.push_back(uid);
            }
        }
    }
};

/// Walks a document in place and adds to @p named, once each, the uids and keys that may name assets: outside a nested
/// instance's own source, every uid but the ids of the document's own entities, and every text that looks like a key.
void find_named_texts(const std::vector<uint8_t>& buffer, named_assets& named)
{
    named_text_collector collector{named};
    serialization::walk_document(buffer.data(),
                                 buffer.size(),
                                 [&](const char* name, const auto& value, size_t depth)
                                 {
                                     return collector.visit(name, value, depth);
                                 });
    collector.add_asset_uids();
}

/// @p text as a sentence: with a final period.
auto end_with_period(std::string text) -> std::string
{
    if(!text.empty() && text.back() != '.')
    {
        text += '.';
    }
    return text;
}

/// The pool job of a load whose root is a scene or a prefab: checks the root's file and, past the file strategy,
/// finds what it names. Reads the file's bytes only: no asset manager, no registry, so it is safe whenever it runs.
template<typename T>
auto read_document_findings(const asset_handle<T>& document, asset_load_strategy strategy, const std::string& key)
    -> file_findings
{
    APP_SCOPE_PERF("Asset/Prepare/Read Document");
    file_findings findings;
    try
    {
        const auto file = document.get();
        if(file == nullptr || asset_handle<T>::is_empty(file))
        {
            findings.problem = describe_not_loaded(get_noun<T>(), key);
            return findings;
        }
        findings.problem = find_document_problem(document);
        if(findings.problem.empty() && strategy != asset_load_strategy::file)
        {
            find_named_texts(file->buffer.data, findings.named);
        }
    }
    catch(const std::exception& e)
    {
        findings.problem = fmt::format("The {} {} could not be prepared, so it was not loaded. The reader said: {}",
                                       get_noun<T>(),
                                       key,
                                       end_with_period(e.what()));
    }
    return findings;
}

/// The pool job that walks a prefab's file for the all strategy, as the root's file is walked. A file that cannot be
/// walked names nothing: the prefab's own load reports it where it is used.
auto walk_prefab_file(const asset_handle<prefab>& pfb) -> named_assets
{
    APP_SCOPE_PERF("Asset/Prepare/Walk Prefab");
    named_assets named;
    try
    {
        const auto file = pfb.get();
        find_named_texts(file->buffer.data, named);
    }
    catch(const std::exception&)
    {
        named = {};
    }
    return named;
}

/// An asset held through a handle of its own type.
template<typename T>
struct held_asset_of final : asset_load_detail::held_asset
{
    explicit held_asset_of(asset_handle<T> held) : handle(std::move(held))
    {
    }

    auto type() const -> const hpp::type_index& override
    {
        return hpp::type_id<T>();
    }

    auto uid() const -> hpp::uuid override
    {
        return handle.uid();
    }

    auto key() const -> std::string override
    {
        return handle.id();
    }

    auto noun() const -> const char* override
    {
        return get_noun<T>();
    }

    auto is_valid() const -> bool override
    {
        return handle.is_valid();
    }

    auto is_finished() const -> bool override
    {
        const auto is_loaded = [](const T* asset)
        {
            return asset != nullptr;
        };
        return !handle.is_valid() || handle.visit(is_loaded);
    }

    auto is_loaded() const -> bool override
    {
        const auto asset = handle.try_get();
        return asset != nullptr && !asset_handle<T>::is_empty(asset);
    }

    auto is_document() const -> bool override
    {
        return is_document_type<T>;
    }

    auto read_document(asset_load_strategy strategy, const std::string& key) const -> file_findings override
    {
        if constexpr(is_document_type<T>)
        {
            return read_document_findings(handle, strategy, key);
        }
        else
        {
            return {};
        }
    }

    void keep() const override
    {
        handle.visit(
            [](const T* /*asset*/)
            {
            });
    }

    void wait() override
    {
        (void)handle.get();
    }

    void find_named(named_assets& named) override
    {
        const auto asset = handle.try_get();
        if(asset != nullptr && !asset_handle<T>::is_empty(asset))
        {
            add_named(*asset, handle, named);
        }
    }

    asset_handle<T> handle;
};

using held_asset_ptr = std::shared_ptr<asset_load_detail::held_asset>;
using start_asset_fn = held_asset_ptr (*)(asset_manager&, const std::string&);

/// Starts loading the asset at @p key as a T and holds it.
template<typename T>
auto start_asset(asset_manager& am, const std::string& key) -> held_asset_ptr
{
    return std::make_shared<held_asset_of<T>>(am.get_asset<T>(key));
}

/// An asset type preparing starts, by the extensions of its keys.
struct startable_type
{
    const std::vector<std::string>* formats;
    start_asset_fn start;
    /// Whether a UI document's or style sheet's link starts it: the UI reads its other linked files itself.
    bool is_read_through_assets_by_ui;
};

/// The asset types preparing starts for what a root names. A scene's file is only ever a root, and script sources and
/// libraries are not loaded as assets, so none of them is started.
auto get_startable_types() -> const std::vector<startable_type>&
{
    static const std::vector<startable_type> types = {
        {&ex::get_suported_formats<gfx::texture>(), &start_asset<gfx::texture>, true},
        {&ex::get_suported_formats<material>(), &start_asset<material>, false},
        {&ex::get_suported_formats<mesh>(), &start_asset<mesh>, false},
        {&ex::get_suported_formats<animation_clip>(), &start_asset<animation_clip>, false},
        {&ex::get_suported_formats<animation_controller>(), &start_asset<animation_controller>, false},
        {&ex::get_suported_formats<audio_clip>(), &start_asset<audio_clip>, false},
        {&ex::get_suported_formats<video_clip>(), &start_asset<video_clip>, false},
        {&ex::get_suported_formats<font>(), &start_asset<font>, false},
        {&ex::get_suported_formats<prefab>(), &start_asset<prefab>, false},
        {&ex::get_suported_formats<physics_material>(), &start_asset<physics_material>, false},
        {&ex::get_suported_formats<foliage_type>(), &start_asset<foliage_type>, false},
        {&ex::get_suported_formats<foliage_store>(), &start_asset<foliage_store>, false},
        {&ex::get_suported_formats<destructible>(), &start_asset<destructible>, false},
        {&ex::get_suported_formats<ui_tree>(), &start_asset<ui_tree>, false},
        // Read for the images it links; the UI reads the sheet itself from its file.
        {&ex::get_suported_formats<style_sheet>(), &start_asset<style_sheet>, true},
    };
    return types;
}

/// Whether preparing starts an asset of @p type, found as a UI document's link when @p is_ui_link.
auto is_started_for(const startable_type* type, bool is_ui_link) -> bool
{
    return type != nullptr && (!is_ui_link || type->is_read_through_assets_by_ui);
}

/// The type that starts the asset at @p key, by the key's extension; null for a type preparing does not start.
auto find_startable_type(const std::string& key) -> const startable_type*
{
    const auto extension = string_utils::to_lower(fs::path(key).extension().string());
    if(extension.empty())
    {
        return nullptr;
    }
    for(const auto& type : get_startable_types())
    {
        if(std::find(type.formats->begin(), type.formats->end(), extension) != type.formats->end())
        {
            return &type;
        }
    }
    return nullptr;
}

} // namespace

namespace asset_load_detail
{
template<typename T>
auto root_access<T>::hold(const asset_handle<T>& handle) -> std::shared_ptr<held_asset>
{
    return std::make_shared<held_asset_of<T>>(handle);
}

template<typename T>
auto root_access<T>::find(const held_asset& held) -> const asset_handle<T>*
{
    if(held.type() != hpp::type_id<T>())
    {
        return nullptr;
    }
    return &static_cast<const held_asset_of<T>&>(held).handle;
}

// The types a load can start from: every type it starts for what a root names, and scenes.
template struct root_access<gfx::texture>;
template struct root_access<material>;
template struct root_access<mesh>;
template struct root_access<animation_clip>;
template struct root_access<animation_controller>;
template struct root_access<audio_clip>;
template struct root_access<video_clip>;
template struct root_access<font>;
template struct root_access<prefab>;
template struct root_access<physics_material>;
template struct root_access<foliage_type>;
template struct root_access<foliage_store>;
template struct root_access<destructible>;
template struct root_access<ui_tree>;
template struct root_access<style_sheet>;
template struct root_access<scene_prefab>;
} // namespace asset_load_detail

asset_load::asset_load(std::shared_ptr<asset_load_detail::held_asset> root,
                       asset_load_strategy strategy,
                       asset_manager& am,
                       tpp::thread_pool& pool)
    : root_(std::move(root))
    , id_(root_->key())
    , noun_(root_->noun())
    , strategy_(strategy)
    , am_(am)
    , pool_(pool)
{
    if(!root_->is_valid())
    {
        fail_without_root();
        return;
    }
    root_->keep();
}

asset_load::~asset_load()
{
    cancel();
}

auto asset_load::get_state() const -> asset_load_state
{
    return state_;
}

auto asset_load::get_error() const -> const std::string&
{
    return error_;
}

auto asset_load::is_done() const -> bool
{
    return state_ != asset_load_state::preparing;
}

auto asset_load::get_key() const -> const std::string&
{
    return id_;
}

auto asset_load::get_held_uids() const -> std::vector<hpp::uuid>
{
    std::vector<hpp::uuid> uids;
    uids.reserve(held_.size());
    for(const auto& held : held_)
    {
        uids.push_back(held->uid());
    }
    return uids;
}

auto asset_load::get_progress() const -> float
{
    return is_done() ? 1.0f : progress_;
}

void asset_load::poll()
{
    if(state_ != asset_load_state::preparing)
    {
        return;
    }
    if(step_ == step::root)
    {
        // An unloaded root never arrives, and one demoted or reloaded since may wait to be submitted again.
        if(!root_->is_valid())
        {
            fail_without_root();
            return;
        }
        root_->keep();
        if(root_->is_finished())
        {
            take_root();
        }
    }
    if(step_ == step::read_document && document_job_.is_ready())
    {
        take_document_findings();
    }
    if(step_ == step::assets)
    {
        poll_assets();
    }
    update_progress();
}

void asset_load::wait()
{
    while(state_ == asset_load_state::preparing)
    {
        if(step_ == step::root)
        {
            // Waits for the root, loading it on this thread when no worker is free to. Returns at once for a root that
            // has no load any more, which the poll then fails.
            root_->wait();
        }
        else if(step_ == step::read_document)
        {
            document_job_.wait();
        }
        else if(step_ == step::assets)
        {
            wait_for_assets();
        }
        poll();
    }
}

void asset_load::cancel()
{
    if(state_ != asset_load_state::preparing && state_ != asset_load_state::ready)
    {
        return;
    }
    // A job that started finishes on its own and its findings are dropped with the future: it reads only bytes it
    // holds.
    if(document_job_.valid())
    {
        document_job_.stop();
        document_job_ = {};
    }
    for(auto& job : walk_jobs_)
    {
        job.stop();
    }
    walk_jobs_.clear();
    finish(asset_load_state::cancelled);
}

auto asset_load::commit(const std::function<bool(const asset_handle<scene_prefab>&)>& read) -> bool
{
    const auto* scene = find_root<scene_prefab>();
    if(scene == nullptr)
    {
        APPLOG_ERROR("The load of {} is not a scene's, so it cannot be switched to or added.", id_);
        return false;
    }
    if(!wait_to_commit())
    {
        return false;
    }
    if(read(*scene))
    {
        finish(asset_load_state::committed);
        return true;
    }
    finish(asset_load_state::failed,
           fmt::format("The {} {} could not be read, so it was not loaded. Prepare it again to retry.", noun_, id_));
    return false;
}

/// Waits for the load: true when it is ready, otherwise false with the reason logged.
auto asset_load::wait_to_commit() -> bool
{
    wait();
    switch(state_)
    {
        case asset_load_state::ready:
            return true;
        case asset_load_state::failed:
            APPLOG_ERROR("{}", error_);
            return false;
        case asset_load_state::committed:
            APPLOG_WARNING(
                "The {} {} was already loaded from this prepared load. Prepare it again to load it once more.",
                noun_,
                id_);
            return false;
        case asset_load_state::cancelled:
            APPLOG_WARNING("The load of the {} {} was cancelled, so it cannot be loaded.", noun_, id_);
            return false;
        case asset_load_state::preparing:
            break;
    }
    return false;
}

void asset_load::fail_without_root()
{
    if(id_.empty())
    {
        finish(asset_load_state::failed, fmt::format("No {} was given to load.", noun_));
        return;
    }
    if(root_->key().empty())
    {
        // Unloading leaves the handle without its key.
        finish(asset_load_state::failed,
               fmt::format("The {} {} was unloaded before its file was read, so it was not loaded.", noun_, id_));
        return;
    }
    finish(asset_load_state::failed, describe_not_loaded(noun_, id_));
}

/// The root finished loading: a scene or a prefab is checked and read in a job; any other root names what it holds.
void asset_load::take_root()
{
    if(root_->is_document())
    {
        step_ = step::read_document;
        document_job_ = pool_.schedule("Preparing Asset Document",
                                       [root = root_, strategy = strategy_, key = id_]()
                                       {
                                           return root->read_document(strategy, key);
                                       });
        return;
    }
    if(!root_->is_loaded())
    {
        finish(asset_load_state::failed, describe_not_loaded(noun_, id_));
        return;
    }
    named_assets named;
    if(strategy_ != asset_load_strategy::file)
    {
        root_->find_named(named);
    }
    end_with_named(named);
}

void asset_load::take_document_findings()
{
    auto findings = document_job_.get();
    document_job_ = {};
    if(!findings.problem.empty())
    {
        finish(asset_load_state::failed, std::move(findings.problem));
        return;
    }
    end_with_named(findings.named);
}

/// Starts what the root names; the load is ready then, or the all strategy goes on to wait for it.
void asset_load::end_with_named(const asset_load_detail::named_assets& named)
{
    start_named(named);
    if(strategy_ != asset_load_strategy::all)
    {
        finish(asset_load_state::ready);
        return;
    }
    step_ = step::assets;
}

void asset_load::start_named(const asset_load_detail::named_assets& named)
{
    APP_SCOPE_PERF("Asset/Prepare/Start Assets");
    for(const auto& uid : named.uids)
    {
        start_key(am_.get_metadata(uid).location, false);
    }
    for(const auto& key : named.keys)
    {
        start_key(am_.get_metadata_for_key(key).location, false);
    }
    for(const auto& link : named.ui_links)
    {
        start_key(am_.get_metadata_for_key(link).location, true);
    }
    for(const auto& document : named.documents)
    {
        ++walks_started_;
        walk_jobs_.push_back(pool_.schedule("Preparing Asset Prefab",
                                            [document]()
                                            {
                                                return walk_prefab_file(document);
                                            }));
    }
}

void asset_load::start_key(const std::string& key, bool is_ui_link)
{
    if(key.empty() || key == id_ || started_keys_.count(key) != 0)
    {
        return;
    }
    const auto* type = find_startable_type(key);
    if(!is_started_for(type, is_ui_link))
    {
        return;
    }
    started_keys_.insert(key);
    try
    {
        held_.push_back(type->start(am_, key));
    }
    catch(const std::exception& e)
    {
        // Starting early only saves waits: the root still loads, and what did not start loads at its first use.
        APPLOG_WARNING("The asset {} that the {} {} names could not be started early, so it loads when it is first "
                       "used. The reason: {}",
                       key,
                       noun_,
                       id_,
                       end_with_period(e.what()));
        return;
    }
    if(strategy_ == asset_load_strategy::all)
    {
        waiting_.push_back(held_.size() - 1);
    }
}

void asset_load::poll_assets()
{
    // What finished can name assets that are loaded already, so the pass repeats, over what it just started, until
    // nothing more finishes.
    size_t first = 0;
    for(;;)
    {
        named_assets named;
        const bool took_walks = take_finished_walks(named);
        const bool took_assets = take_finished_assets(first, named);
        if(!took_walks && !took_assets)
        {
            break;
        }
        first = waiting_.size();
        start_named(named);
    }
    if(waiting_.empty() && walk_jobs_.empty())
    {
        finish(asset_load_state::ready);
    }
}

/// Takes what the finished prefab walks named into @p named: true when any finished.
auto asset_load::take_finished_walks(asset_load_detail::named_assets& named) -> bool
{
    const auto unfinished = std::partition(walk_jobs_.begin(),
                                           walk_jobs_.end(),
                                           [](const auto& job)
                                           {
                                               return !job.is_ready();
                                           });
    for(auto job = unfinished; job != walk_jobs_.end(); ++job)
    {
        auto found = job->get();
        move_to_end(found.uids, named.uids);
        move_to_end(found.keys, named.keys);
    }
    const bool took_any = unfinished != walk_jobs_.end();
    walk_jobs_.erase(unfinished, walk_jobs_.end());
    return took_any;
}

/// Takes what the finished assets waited for from waiting_[first] on name into @p named, and stops waiting for
/// them: true when any finished.
auto asset_load::take_finished_assets(size_t first, asset_load_detail::named_assets& named) -> bool
{
    const auto still_waiting = std::remove_if(waiting_.begin() + std::ptrdiff_t(first),
                                              waiting_.end(),
                                              [&](size_t index)
                                              {
                                                  if(!held_[index]->is_finished())
                                                  {
                                                      return false;
                                                  }
                                                  held_[index]->find_named(named);
                                                  return true;
                                              });
    const bool took_any = still_waiting != waiting_.end();
    waiting_.erase(still_waiting, waiting_.end());
    return took_any;
}

void asset_load::wait_for_assets()
{
    // Every wait first and one poll after it: each poll looks at everything still waited for.
    for(auto& job : walk_jobs_)
    {
        job.wait();
    }
    for(const auto index : waiting_)
    {
        held_[index]->wait();
    }
}

void asset_load::keep_held() const
{
    root_->keep();
    for(const auto& held : held_)
    {
        held->keep();
    }
}

void asset_load::update_progress()
{
    if(is_done())
    {
        return;
    }
    // The root counts as one item, and each held asset and each prefab walk as one more once found.
    const bool is_root_read = step_ == step::assets;
    const auto walks_finished = walks_started_ - walk_jobs_.size();
    const auto known = 1.0f + float(held_.size() + walks_started_);
    const auto finished = (is_root_read ? 1.0f : 0.0f) + float(held_.size() - waiting_.size() + walks_finished);
    progress_ = std::max(progress_, finished / known);
}

void asset_load::finish(asset_load_state state, std::string error)
{
    state_ = state;
    error_ = std::move(error);
    waiting_.clear();
    started_keys_.clear();
    if(state != asset_load_state::ready)
    {
        held_.clear();
    }
}

namespace
{
/// Whether a load kept until @p until can change no more: done, and for a load kept until its commit, also not
/// ready.
auto has_ended(const asset_load& load, asset_loader::keep_until until) -> bool
{
    if(!load.is_done())
    {
        return false;
    }
    return until == asset_loader::keep_until::done || load.get_state() != asset_load_state::ready;
}

/// Whether the loader stops polling a load: no one owns it, or it ended. A ready load stays listed while it holds
/// assets, so deinit can let go of them.
auto is_no_longer_polled(const std::weak_ptr<asset_load>& load) -> bool
{
    const auto owned = load.lock();
    return owned == nullptr || (owned->is_done() && owned->get_state() != asset_load_state::ready);
}
} // namespace

auto asset_loader::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::scene_systems, this, &asset_loader::on_frame_update);
    // Before the scripts' play begin, so the loads they keep as play starts are the play's.
    ev.on_play_begin.connect(sentinel_, this, &asset_loader::on_play_begin);
    ev.on_play_end.connect(sentinel_, this, &asset_loader::on_play_end);
    return true;
}

auto asset_loader::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    kept_.clear();
    for(const auto& load : loads_)
    {
        if(auto owned = load.lock())
        {
            owned->cancel();
        }
    }
    loads_.clear();
    return true;
}

auto asset_loader::start(std::shared_ptr<asset_load_detail::held_asset> root, asset_load_strategy strategy)
    -> std::shared_ptr<asset_load>
{
    auto& ctx = engine::context();
    // The constructor that takes a held root is the loader's, so make_shared cannot reach it.
    std::shared_ptr<asset_load> load(
        new asset_load(std::move(root), strategy, ctx.get_cached<asset_manager>(), *ctx.get_cached<threader>().pool));
    loads_.push_back(load);
    // The root may be loaded already: its next step starts now rather than at the next frame.
    load->poll();
    return load;
}

auto asset_loader::keep(std::shared_ptr<asset_load> load, keep_until until) -> uint32_t
{
    const uint32_t id = ++last_kept_id_;
    auto& kept = kept_[id];
    kept.load = std::move(load);
    kept.until = until;
    return id;
}

auto asset_loader::keep_failed(std::string error) -> uint32_t
{
    const uint32_t id = ++last_kept_id_;
    ended_[id] = {asset_load_state::failed, std::move(error)};
    return id;
}

auto asset_loader::find_kept(uint32_t id) const -> std::shared_ptr<asset_load>
{
    const auto it = kept_.find(id);
    return it != kept_.end() ? it->second.load : nullptr;
}

auto asset_loader::get_kept_state(uint32_t id) const -> asset_load_state
{
    if(const auto load = find_kept(id))
    {
        return load->get_state();
    }
    const auto it = ended_.find(id);
    if(it != ended_.end())
    {
        return it->second.state;
    }
    return is_ended_ready(id) ? asset_load_state::ready : asset_load_state::cancelled;
}

auto asset_loader::get_kept_error(uint32_t id) const -> std::string
{
    if(const auto load = find_kept(id))
    {
        return load->get_error();
    }
    const auto it = ended_.find(id);
    if(it != ended_.end())
    {
        return it->second.error;
    }
    return is_ended_ready(id) ? std::string{} : "The load ended with the play that started it.";
}

/// Whether @p id, neither kept nor listed among the ended loads, names a load that ended ready: one kept that no play
/// end forgot.
auto asset_loader::is_ended_ready(uint32_t id) const -> bool
{
    return id != 0 && id <= last_kept_id_ && !is_forgotten(id);
}

/// Whether the end of the play that kept @p id forgot it.
auto asset_loader::is_forgotten(uint32_t id) const -> bool
{
    return std::any_of(forgotten_.begin(),
                       forgotten_.end(),
                       [id](const std::pair<uint32_t, uint32_t>& play)
                       {
                           return id >= play.first && id <= play.second;
                       });
}

/// Fails @p load, a load of no asset, with the id it was asked for, which no asset has.
void asset_loader::fail_unknown_id(asset_load& load, const hpp::uuid& uid)
{
    load.finish(asset_load_state::failed,
                fmt::format("No {} has the id {}, so nothing was loaded.", load.noun_, hpp::to_string(uid)));
}

auto asset_loader::get_kept_progress(uint32_t id) const -> float
{
    const auto load = find_kept(id);
    return load != nullptr ? load->get_progress() : 1.0f;
}

auto asset_loader::when_done(uint32_t id, std::function<void()> action) -> bool
{
    const auto it = kept_.find(id);
    if(it == kept_.end() || it->second.has_action)
    {
        return false;
    }
    it->second.has_action = true;
    if(it->second.load->is_done())
    {
        action();
        return true;
    }
    it->second.action = std::move(action);
    return true;
}

void asset_loader::cancel_kept(uint32_t id)
{
    const auto it = kept_.find(id);
    if(it == kept_.end() || has_ended(*it->second.load, it->second.until))
    {
        return;
    }
    it->second.action = nullptr;
    it->second.load->cancel();
}

void asset_loader::keep_held_now_and_then(const frame_times& times)
{
    // Idle eviction demotes an asset unused for far longer than this.
    constexpr delta_t keep_held_interval{1.0f};
    until_keep_held_ -= times.real;
    if(until_keep_held_ > delta_t::zero())
    {
        return;
    }
    until_keep_held_ = keep_held_interval;
    for(const auto& load : loads_)
    {
        if(auto owned = load.lock())
        {
            owned->keep_held();
        }
    }
}

void asset_loader::run_done_actions()
{
    // Taken out first: an action may keep loads.
    std::vector<std::function<void()>> due;
    for(auto& [id, kept] : kept_)
    {
        if(kept.action && kept.load->is_done())
        {
            due.push_back(std::move(kept.action));
            kept.action = nullptr;
        }
    }
    for(const auto& action : due)
    {
        action();
    }
}

void asset_loader::end_finished_kept_loads()
{
    for(auto it = kept_.begin(); it != kept_.end();)
    {
        const auto& kept = it->second;
        if(has_ended(*kept.load, kept.until) && !kept.action)
        {
            if(kept.load->get_state() != asset_load_state::ready)
            {
                ended_[it->first] = {kept.load->get_state(), kept.load->get_error()};
            }
            it = kept_.erase(it);
            continue;
        }
        ++it;
    }
}

void asset_loader::on_play_begin(rtti::context& /*ctx*/)
{
    play_first_id_ = last_kept_id_ + 1;
}

void asset_loader::on_play_end(rtti::context& /*ctx*/)
{
    for(auto it = kept_.lower_bound(play_first_id_); it != kept_.end(); it = kept_.erase(it))
    {
        it->second.load->cancel();
    }
    ended_.erase(ended_.lower_bound(play_first_id_), ended_.end());
    if(play_first_id_ <= last_kept_id_)
    {
        forgotten_.emplace_back(play_first_id_, last_kept_id_);
    }
    play_first_id_ = last_kept_id_ + 1;
}

void asset_loader::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    if(loads_.empty() && kept_.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Asset/Prepare Loads");
    loads_.erase(std::remove_if(loads_.begin(), loads_.end(), is_no_longer_polled), loads_.end());
    bool is_preparing = false;
    for(const auto& load : loads_)
    {
        if(auto owned = load.lock())
        {
            owned->poll();
            is_preparing = is_preparing || !owned->is_done();
        }
    }
    keep_held_now_and_then(times);
    run_done_actions();
    end_finished_kept_loads();
    if(is_preparing)
    {
        ctx.get_cached<threader>().request_loading_frame();
    }
}

} // namespace unravel
