#include "scene_load.h"

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_dependency_graph.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_references.h>
#include <engine/audio/audio_clip.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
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
#include <logging/logging.h>
#include <serialization/document_convert.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <exception>
#include <iterator>
#include <unordered_set>

namespace unravel
{
namespace scene_load_detail
{
/// An asset a load holds: a handle of the asset's own type, so it stays loaded until the commit.
struct held_asset
{
    virtual ~held_asset() = default;
    /// The asset's uid.
    virtual auto uid() const -> hpp::uuid = 0;
    /// Whether its load finished, loaded or failed. An asset unloaded since has no load left and counts as
    /// finished; one demoted to deferred since is started again.
    virtual auto is_finished() const -> bool = 0;
    /// Marks the asset used, so idle eviction does not demote it while the load holds it, and starts it again if
    /// it was demoted.
    virtual void keep() const = 0;
    /// Waits for the load, running it on this thread when no worker is free to.
    virtual void wait() = 0;
    /// Adds what the loaded asset names to @p named; nothing for an asset whose load failed.
    virtual void find_named(named_assets& named) = 0;
};
} // namespace scene_load_detail

namespace
{
using scene_load_detail::named_assets;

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

/// An asset held through a handle of its own type.
template<typename T>
struct held_asset_of final : scene_load_detail::held_asset
{
    explicit held_asset_of(asset_handle<T> held) : handle(std::move(held))
    {
    }

    auto uid() const -> hpp::uuid override
    {
        return handle.uid();
    }

    auto is_finished() const -> bool override
    {
        const auto is_loaded = [](const T* asset)
        {
            return asset != nullptr;
        };
        return !handle.is_valid() || handle.visit(is_loaded);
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

using held_asset_ptr = std::shared_ptr<scene_load_detail::held_asset>;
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

/// The asset types preparing starts. A scene's file is read by a load of its own, and script sources are not
/// loaded as assets, so neither is started.
auto get_startable_types() -> const std::vector<startable_type>&
{
    static const std::vector<startable_type> types = {
        {&ex::get_suported_formats<gfx::texture>(), &start_asset<gfx::texture>, true},
        {&ex::get_suported_formats<material>(), &start_asset<material>, false},
        {&ex::get_suported_formats<mesh>(), &start_asset<mesh>, false},
        {&ex::get_suported_formats<animation_clip>(), &start_asset<animation_clip>, false},
        {&ex::get_suported_formats<animation_controller>(), &start_asset<animation_controller>, false},
        {&ex::get_suported_formats<audio_clip>(), &start_asset<audio_clip>, false},
        {&ex::get_suported_formats<font>(), &start_asset<font>, false},
        {&ex::get_suported_formats<prefab>(), &start_asset<prefab>, false},
        {&ex::get_suported_formats<physics_material>(), &start_asset<physics_material>, false},
        {&ex::get_suported_formats<foliage_type>(), &start_asset<foliage_type>, false},
        {&ex::get_suported_formats<foliage_store>(), &start_asset<foliage_store>, false},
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

/// The pool job of a load: checks the scene's file and, past the document strategy, finds what it names. Reads the
/// file's bytes only: no asset manager, no registry, so it is safe whenever it runs.
auto read_file_findings(const asset_handle<scene_prefab>& scene, scene_load_strategy strategy)
    -> scene_load_detail::file_findings
{
    APP_SCOPE_PERF("Scene/Prepare/Read File");
    scene_load_detail::file_findings findings;
    try
    {
        findings.problem = find_document_problem(scene);
        if(findings.problem.empty() && strategy != scene_load_strategy::document)
        {
            const auto file = scene.get();
            find_named_texts(file->buffer.data, findings.named);
        }
    }
    catch(const std::exception& e)
    {
        findings.problem = fmt::format("The scene {} could not be prepared, so it was not loaded. The reader said: {}",
                                       scene.id(),
                                       end_with_period(e.what()));
    }
    return findings;
}

/// The pool job that walks a prefab's file for the all strategy, as the scene's file is walked. A file that cannot
/// be walked names nothing: the prefab's own load reports it where it is used.
auto walk_prefab_file(const asset_handle<prefab>& pfb) -> named_assets
{
    APP_SCOPE_PERF("Scene/Prepare/Walk Prefab");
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

} // namespace

scene_load::scene_load(const asset_handle<scene_prefab>& scene,
                       scene_load_strategy strategy,
                       asset_manager& am,
                       tpp::thread_pool& pool)
    : scene_(scene)
    , id_(scene.id())
    , strategy_(strategy)
    , am_(am)
    , pool_(pool)
{
    if(!scene_.is_valid())
    {
        fail_without_file();
        return;
    }
    scene_.submit();
}

scene_load::~scene_load()
{
    cancel();
}

auto scene_load::get_state() const -> scene_load_state
{
    return state_;
}

auto scene_load::get_error() const -> const std::string&
{
    return error_;
}

auto scene_load::is_done() const -> bool
{
    return state_ != scene_load_state::preparing;
}

auto scene_load::get_held_uids() const -> std::vector<hpp::uuid>
{
    std::vector<hpp::uuid> uids;
    uids.reserve(held_.size());
    for(const auto& held : held_)
    {
        uids.push_back(held->uid());
    }
    return uids;
}

auto scene_load::get_progress() const -> float
{
    return is_done() ? 1.0f : progress_;
}

void scene_load::poll()
{
    if(state_ != scene_load_state::preparing)
    {
        return;
    }
    if(step_ == step::file)
    {
        // An unloaded file never arrives, and one demoted or reloaded since may wait to be submitted again.
        if(!scene_.is_valid())
        {
            fail_without_file();
            return;
        }
        scene_.submit();
        if(scene_.is_ready())
        {
            start_reading_file();
        }
    }
    if(step_ == step::read_file && file_job_.is_ready())
    {
        take_file_findings();
    }
    if(step_ == step::assets)
    {
        poll_assets();
    }
    update_progress();
}

void scene_load::wait()
{
    while(state_ == scene_load_state::preparing)
    {
        if(step_ == step::file)
        {
            // Waits for the file, loading it on this thread when no worker is free to. Returns at once for a file
            // that has no load any more, which the poll then fails.
            (void)scene_.get();
        }
        else if(step_ == step::read_file)
        {
            file_job_.wait();
        }
        else if(step_ == step::assets)
        {
            wait_for_assets();
        }
        poll();
    }
}

void scene_load::cancel()
{
    if(state_ != scene_load_state::preparing && state_ != scene_load_state::ready)
    {
        return;
    }
    // A job that started finishes on its own and its findings are dropped with the future: it reads only bytes it
    // holds.
    if(file_job_.valid())
    {
        file_job_.stop();
        file_job_ = {};
    }
    for(auto& job : walk_jobs_)
    {
        job.stop();
    }
    walk_jobs_.clear();
    finish(scene_load_state::cancelled);
}

auto scene_load::commit(const std::function<bool(const asset_handle<scene_prefab>&)>& read) -> bool
{
    if(!wait_to_commit())
    {
        return false;
    }
    if(read(scene_))
    {
        finish(scene_load_state::committed);
        return true;
    }
    finish(scene_load_state::failed,
           fmt::format("The scene {} could not be read, so it was not loaded. Prepare it again to retry.", id_));
    return false;
}

/// Waits for the load: true when it is ready, otherwise false with the reason logged.
auto scene_load::wait_to_commit() -> bool
{
    wait();
    switch(state_)
    {
        case scene_load_state::ready:
            return true;
        case scene_load_state::failed:
            APPLOG_ERROR("{}", error_);
            return false;
        case scene_load_state::committed:
            APPLOG_WARNING(
                "The scene {} was already loaded from this prepared load. Prepare it again to load it once more.",
                id_);
            return false;
        case scene_load_state::cancelled:
            APPLOG_WARNING("The load of the scene {} was cancelled, so it cannot be loaded.", id_);
            return false;
        case scene_load_state::preparing:
            break;
    }
    return false;
}

void scene_load::fail_without_file()
{
    if(id_.empty())
    {
        finish(scene_load_state::failed, "No scene was given to load.");
        return;
    }
    if(scene_.id().empty())
    {
        // Unloading leaves the handle without its key.
        finish(scene_load_state::failed,
               fmt::format("The scene {} was unloaded before its file was read, so it was not loaded.", id_));
        return;
    }
    finish(scene_load_state::failed, find_document_problem(scene_));
}

void scene_load::start_reading_file()
{
    step_ = step::read_file;
    file_job_ = pool_.schedule("Preparing Scene",
                               [scene = scene_, strategy = strategy_]()
                               {
                                   return read_file_findings(scene, strategy);
                               });
}

void scene_load::take_file_findings()
{
    auto findings = file_job_.get();
    file_job_ = {};
    if(!findings.problem.empty())
    {
        finish(scene_load_state::failed, std::move(findings.problem));
        return;
    }
    start_named(findings.named);
    if(strategy_ != scene_load_strategy::all)
    {
        finish(scene_load_state::ready);
        return;
    }
    step_ = step::assets;
}

void scene_load::start_named(const scene_load_detail::named_assets& named)
{
    APP_SCOPE_PERF("Scene/Prepare/Start Assets");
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
        walk_jobs_.push_back(pool_.schedule("Preparing Scene Prefab",
                                            [document]()
                                            {
                                                return walk_prefab_file(document);
                                            }));
    }
}

void scene_load::start_key(const std::string& key, bool is_ui_link)
{
    if(key.empty() || started_keys_.count(key) != 0)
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
        // Starting early only saves waits: the scene still reads, and what did not start loads at its first use.
        APPLOG_WARNING("The asset {} of the scene {} could not be started early, so it loads when the scene first "
                       "uses it. The reason: {}",
                       key,
                       id_,
                       end_with_period(e.what()));
        return;
    }
    if(strategy_ == scene_load_strategy::all)
    {
        waiting_.push_back(held_.size() - 1);
    }
}

void scene_load::poll_assets()
{
    // What finished can name assets that are loaded already, so the pass repeats, over what it just started, until
    // nothing more finishes.
    size_t first = 0;
    for(;;)
    {
        scene_load_detail::named_assets named;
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
        finish(scene_load_state::ready);
    }
}

/// Takes what the finished prefab walks named into @p named: true when any finished.
auto scene_load::take_finished_walks(scene_load_detail::named_assets& named) -> bool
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
auto scene_load::take_finished_assets(size_t first, scene_load_detail::named_assets& named) -> bool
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

void scene_load::wait_for_assets()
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

void scene_load::keep_held() const
{
    for(const auto& held : held_)
    {
        held->keep();
    }
}

void scene_load::update_progress()
{
    if(is_done())
    {
        return;
    }
    // The file counts as one item, and each held asset and each prefab walk as one more once found.
    const bool is_file_read = step_ == step::assets;
    const auto walks_finished = walks_started_ - walk_jobs_.size();
    const auto known = 1.0f + float(held_.size() + walks_started_);
    const auto finished = (is_file_read ? 1.0f : 0.0f) + float(held_.size() - waiting_.size() + walks_finished);
    progress_ = std::max(progress_, finished / known);
}

void scene_load::finish(scene_load_state state, std::string error)
{
    state_ = state;
    error_ = std::move(error);
    waiting_.clear();
    started_keys_.clear();
    if(state != scene_load_state::ready)
    {
        held_.clear();
    }
}

namespace
{
/// Whether a load can change no more: switched to or added, failed or cancelled.
auto has_ended(const scene_load& load) -> bool
{
    return load.is_done() && load.get_state() != scene_load_state::ready;
}

/// Whether the loader stops polling a load: no one owns it, or it ended. A ready load stays listed while it holds
/// assets, so deinit can let go of them.
auto is_no_longer_polled(const std::weak_ptr<scene_load>& load) -> bool
{
    const auto owned = load.lock();
    return owned == nullptr || has_ended(*owned);
}
} // namespace

auto scene_loader::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::scene_systems, this, &scene_loader::on_frame_update);
    ev.on_play_end.connect(sentinel_, this, &scene_loader::on_play_end);
    return true;
}

auto scene_loader::deinit(rtti::context& ctx) -> bool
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

auto scene_loader::prepare(const asset_handle<scene_prefab>& scene, scene_load_strategy strategy)
    -> std::shared_ptr<scene_load>
{
    auto& ctx = engine::context();
    auto load = std::make_shared<scene_load>(scene,
                                             strategy,
                                             ctx.get_cached<asset_manager>(),
                                             *ctx.get_cached<threader>().pool);
    loads_.push_back(load);
    // The file may be loaded already: its job starts now rather than at the next frame.
    load->poll();
    return load;
}

auto scene_loader::keep(std::shared_ptr<scene_load> load) -> uint32_t
{
    const uint32_t id = ++last_kept_id_;
    kept_[id].load = std::move(load);
    return id;
}

auto scene_loader::find_kept(uint32_t id) const -> std::shared_ptr<scene_load>
{
    const auto it = kept_.find(id);
    return it != kept_.end() ? it->second.load : nullptr;
}

auto scene_loader::get_kept_state(uint32_t id) const -> scene_load_state
{
    if(const auto load = find_kept(id))
    {
        return load->get_state();
    }
    const auto it = ended_.find(id);
    return it != ended_.end() ? it->second.state : scene_load_state::cancelled;
}

auto scene_loader::get_kept_error(uint32_t id) const -> std::string
{
    if(const auto load = find_kept(id))
    {
        return load->get_error();
    }
    const auto it = ended_.find(id);
    return it != ended_.end() ? it->second.error : "The load ended with the play that started it.";
}

auto scene_loader::get_kept_progress(uint32_t id) const -> float
{
    const auto load = find_kept(id);
    return load != nullptr ? load->get_progress() : 1.0f;
}

auto scene_loader::when_done(uint32_t id, std::function<void()> action) -> bool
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

void scene_loader::cancel_kept(uint32_t id)
{
    const auto it = kept_.find(id);
    if(it == kept_.end())
    {
        return;
    }
    it->second.action = nullptr;
    it->second.load->cancel();
}

void scene_loader::keep_held_now_and_then(const frame_times& times)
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

void scene_loader::run_done_actions()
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

void scene_loader::end_finished_kept_loads()
{
    for(auto it = kept_.begin(); it != kept_.end();)
    {
        const auto& kept = it->second;
        if(has_ended(*kept.load) && !kept.action)
        {
            ended_[it->first] = {kept.load->get_state(), kept.load->get_error()};
            it = kept_.erase(it);
            continue;
        }
        ++it;
    }
}

void scene_loader::on_play_end(rtti::context& /*ctx*/)
{
    for(auto& [id, kept] : kept_)
    {
        kept.load->cancel();
    }
    kept_.clear();
    ended_.clear();
}

void scene_loader::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    if(loads_.empty() && kept_.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Scene/Prepare Loads");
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
