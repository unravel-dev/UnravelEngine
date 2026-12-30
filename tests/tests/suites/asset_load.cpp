/*
 * Validation suite for prepared loads: asset_loader::prepare of a scene, a prefab or any other asset, then for a scene
 * scene::commit or scene::commit_additive.
 *
 * Runs inside the unravel-tests runner, and again single-threaded, as the browser runs:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "asset load"
 *   <build-dir>/bin/unravel-tests --suite "asset load" --single-threaded
 *
 * These pin the rules a load follows:
 *   - preparing reads the root's file and, past the file strategy, starts every asset a scene's or a prefab's file
 *     names, except a prefab instance's own source, which a read never opens; any other root starts what it names
 *     (a controller's clips);
 *   - a uid that is one of the file's own entities' ids starts no asset: a link to an entity is written as a uid,
 *     as an asset is, and a scene file lists its records in its roots, a prefab file at its top;
 *   - a root that cannot be loaded or read, or whose asset is unloaded while it prepares, fails the load with the
 *     reason, and a commit of it changes nothing; an asset it names that fails does not fail it; a texture whose
 *     file holds no image is one that cannot be loaded;
 *   - the loader's frame update carries a load to ready without anyone waiting, as a running game does;
 *   - the all strategy follows what the started assets name (a prefab's content, a UI document's style sheets, a
 *     controller's clips), starts from UI links only what the UI loads as assets, and is ready once all finished,
 *     its progress never moving back;
 *   - a commit switches as load_from does (persistent roots stay) or adds as load_additive does, and refuses a load
 *     whose root is not a scene;
 *   - a load is committed once, a cancelled one never, and one whose last owner lets go is cancelled;
 *   - a kept load ends when it is done, or for a scene when it is committed, and then stays as it ended; the end of
 *     play cancels the loads kept during it and forgets their ids, and leaves those kept outside play;
 *   - a load of an id no asset has fails at once and names the id;
 *   - an asset made from an instance is ready at once, with every worker busy;
 *   - of the switches that wait together in a scene_load_queue only the last one that can be made is made, scenes
 *     added between them load all the same, and a scene is reloaded once however often that is asked.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_load.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/test_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene.h>
#include <engine/ecs/scene_load_queue.h>
#include <engine/engine.h>
#include <engine/frame_times.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/ui/style_sheet.hpp>
#include <engine/threading/threader.h>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>

#include <filesystem/filesystem.h>
#include <graphics/texture.h>
#include <hpp/optional.hpp>
#include <uuid/generate_uuid.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

auto get_loader() -> asset_loader&
{
    return engine::context().get_cached<asset_loader>();
}

/// Keeps every worker of the pool busy while it lives, so that a job scheduled meanwhile has not started until someone
/// waits for it: what a case checks of a load that still prepares does not depend on how fast the workers are.
class held_workers
{
public:
    held_workers()
    {
        auto& pool = *engine::context().get_cached<threader>().pool;
        for(size_t i = 0; i < pool.get_workers_count(); ++i)
        {
            jobs_.push_back(pool.schedule("Held worker",
                                          [this]()
                                          {
                                              while(!is_released_)
                                              {
                                                  std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                              }
                                          }));
        }
    }

    ~held_workers()
    {
        is_released_ = true;
        for(auto& job : jobs_)
        {
            job.wait();
        }
    }

    held_workers(const held_workers&) = delete;
    auto operator=(const held_workers&) -> held_workers& = delete;

private:
    std::atomic<bool> is_released_{false};
    std::vector<tpp::job_future<void>> jobs_;
};

/// Publishes an empty clip.
auto publish_clip(const std::string& id) -> asset_handle<animation_clip>
{
    return publish_asset(id, std::make_shared<animation_clip>());
}

/// A scene file holding one root named `root_name`.
auto make_scene_file(const std::string& id, const std::string& root_name) -> asset_handle<scene_prefab>
{
    scene source("scene_load_source");
    source.create_entity(root_name);
    return make_scene_asset(source, id);
}

/// Publishes the prefab file of the hierarchy under @p root.
auto publish_prefab_of(const std::string& id, entt::handle root) -> asset_handle<prefab>
{
    std::stringstream stream;
    save_to_stream(stream, root);
    auto data = std::make_shared<prefab>();
    const auto text = stream.str();
    data->buffer.data.assign(text.begin(), text.end());
    return publish_asset(id, data);
}

/// Makes a parent with one child whose id is @p child_id, and returns the parent.
auto make_parent_and_child(scene& scn, const hpp::uuid& child_id) -> entt::handle
{
    auto parent = scn.create_entity("parent");
    auto child = scn.create_entity("child");
    child.get_or_emplace<id_component>().id = child_id;
    child.get<transform_component>().set_parent(parent, false);
    return parent;
}

auto count_named(scene& scn, const std::string& name) -> size_t
{
    size_t count = 0;
    for(auto e : scn.registry->view<tag_component>())
    {
        if(scn.registry->get<tag_component>(e).name == name)
        {
            ++count;
        }
    }
    return count;
}

auto holds(const asset_load& load, const hpp::uuid& uid) -> bool
{
    const auto uids = load.get_held_uids();
    return std::find(uids.begin(), uids.end(), uid) != uids.end();
}

void test_file_strategy_reads_only_the_file()
{
    std::printf("[the file strategy reads only the file]\n");
    auto file = make_scene_file("test:/scene_load_document.spfb", "level");
    auto load = get_loader().prepare(file, asset_load_strategy::file);
    load->wait();
    check(load->get_state() == asset_load_state::ready, "the load is ready once the file is read");
    check(load->get_held_uids().empty(), "no asset is started");
    check(load->find_root<scene_prefab>() != nullptr, "the load's root is the scene");
    check(load->find_root<prefab>() == nullptr, "the root is found only as its own type");
    scene world("scene_load");
    check(world.commit(*load, false), "the commit reads the scene");
    check_eq(count_named(world, "level"), 1, "the scene's root is there");
    check(load->get_state() == asset_load_state::committed, "the load is committed");
}

void test_start_strategy_starts_what_the_file_names()
{
    std::printf("[the start strategy starts what the file names]\n");
    const auto walk = publish_clip("test:/scene_load_walk.anim");
    const auto run = publish_clip("test:/scene_load_run.anim");
    const auto named_by_key = publish_clip("test:/scene_load_jump.anim");
    const auto instance_source = publish_asset("test:/scene_load_instance.pfb", std::make_shared<prefab>());
    require(walk && run && named_by_key && instance_source, "the test assets are published");

    scene source("scene_load_source");
    auto holder = source.create_entity("holder");
    auto& fields = holder.emplace<test_component>();
    fields.anim = walk;
    fields.associative_mock = {{"run", run}};
    fields.str = named_by_key.id();
    auto instance = source.create_entity("instance");
    instance.emplace<prefab_component>().source = instance_source;
    auto file = make_scene_asset(source, "test:/scene_load_start.spfb");

    auto load = get_loader().prepare(file, asset_load_strategy::start);
    load->wait();
    require(load->get_state() == asset_load_state::ready, "the load is ready once the file is read");
    check(holds(*load, walk.uid()), "an asset a field names is started and held");
    check(holds(*load, run.uid()), "an asset in a list is started and held");
    check(holds(*load, named_by_key.uid()), "an asset a text names by its key is started and held");
    check(!holds(*load, instance_source.uid()), "a prefab instance's own source is not started");
    check_eq(load->get_held_uids().size(), 3, "each asset is held once, and nothing else is");
    scene world("scene_load");
    check(world.commit(*load, false), "the commit reads the scene");
    check(load->get_held_uids().empty(), "a committed load lets go of what it held");
}

void test_links_to_entities_start_no_asset()
{
    std::printf("[links to the file's own entities start no asset]\n");
    const auto field = publish_clip("test:/scene_load_link_field.anim");
    const auto same_as_child = publish_clip("test:/scene_load_link_child.anim");
    const auto same_as_prefab_child = publish_clip("test:/scene_load_link_prefab_child.anim");
    require(field && same_as_child && same_as_prefab_child, "the test assets are published");

    // Each child's id is also a published asset's uid, so a link to the child that was taken for an asset reference
    // would start that asset. The scene's file lists its records in its roots, the prefab's file at its top.
    scene prefab_source("scene_load_prefab_source");
    const auto linked = publish_prefab_of("test:/scene_load_links.pfb",
                                          make_parent_and_child(prefab_source, same_as_prefab_child.uid()));
    require(linked, "the prefab is published");
    scene source("scene_load_source");
    auto& fields = make_parent_and_child(source, same_as_child.uid()).emplace<test_component>();
    fields.anim = field;
    fields.sequential = {linked.id()};
    auto file = make_scene_asset(source, "test:/scene_load_links.spfb");

    auto load = get_loader().prepare(file, asset_load_strategy::all);
    load->wait();
    require(load->get_state() == asset_load_state::ready, "the load is ready");
    check(holds(*load, field.uid()) && holds(*load, linked.uid()), "the assets the scene names are started and held");
    check(!holds(*load, same_as_child.uid()), "the scene's link to its child starts no asset");
    check(!holds(*load, same_as_prefab_child.uid()), "the prefab's link to its child starts no asset");
    check_eq(load->get_held_uids().size(), 2, "only the assets the scene names are held");
    load->cancel();
}

void test_unreadable_file_fails()
{
    std::printf("[a file that cannot be read fails the load]\n");
    auto empty = publish_scene_buffer("test:/scene_load_empty.spfb", {});
    auto broken = publish_scene_buffer("test:/scene_load_broken.spfb", "{ this is not a scene");
    for(const auto& file : {empty, broken})
    {
        auto load = get_loader().prepare(file, asset_load_strategy::start);
        load->wait();
        check(load->get_state() == asset_load_state::failed, "the load fails: " + file.id());
        check(!load->get_error().empty(), "the failure says why: " + file.id());
        scene world("scene_load");
        world.create_entity("kept");
        check(!world.commit(*load, false), "the commit is refused: " + file.id());
        check_eq(count_named(world, "kept"), 1, "what is open stays: " + file.id());
    }
    asset_load missing(asset_handle<scene_prefab>{},
                       asset_load_strategy::start,
                       engine::context().get_cached<asset_manager>(),
                       *engine::context().get_cached<threader>().pool);
    check(missing.get_state() == asset_load_state::failed, "a load of no asset fails at once");
}

void test_switch_keeps_persistent_roots()
{
    std::printf("[a commit switches scenes and keeps the persistent roots]\n");
    auto first = make_scene_file("test:/scene_load_first.spfb", "first");
    auto next = make_scene_file("test:/scene_load_next.spfb", "next");
    scene world("scene_load");
    world.load_from(first, false);
    auto keeper = world.create_entity("keeper");
    scene::make_persistent(keeper);
    auto load = get_loader().prepare(next, asset_load_strategy::start);
    check(world.commit(*load, false), "the switch succeeds");
    check_eq(count_named(world, "first"), 0, "the scene before is gone");
    check_eq(count_named(world, "next"), 1, "the next scene is there");
    check(keeper.valid(), "the persistent root survives");
}

void test_additive_commits_give_instances()
{
    std::printf("[two prepared additive loads of one scene give two instances]\n");
    auto level = make_scene_file("test:/scene_load_level.spfb", "level");
    scene world("scene_load");
    auto first = get_loader().prepare(level, asset_load_strategy::start);
    auto second = get_loader().prepare(level, asset_load_strategy::start);
    check(world.commit_additive(*first, world.reserve_scene_group(), false), "the first add succeeds");
    check(world.commit_additive(*second, world.reserve_scene_group(), false), "the second add succeeds");
    check_eq(count_named(world, "level"), 2, "the scene is there twice");
}

void test_unloaded_group_stays_empty()
{
    std::printf("[a group unloaded before its scene was added stays empty]\n");
    auto level = make_scene_file("test:/scene_load_unloaded_group.spfb", "level");
    scene world("scene_load");
    const auto group = world.reserve_scene_group();
    auto load = get_loader().prepare(level, asset_load_strategy::start);
    world.unload_group(group);
    check(!world.commit_additive(*load, group, false), "the add into an unloaded group is refused");
    check(load->get_state() == asset_load_state::cancelled, "its load is cancelled");
    check_eq(count_named(world, "level"), 0, "nothing was added");
}

void test_a_load_commits_once()
{
    std::printf("[a load is committed once]\n");
    auto level = make_scene_file("test:/scene_load_once.spfb", "level");
    scene world("scene_load");
    auto load = get_loader().prepare(level, asset_load_strategy::start);
    check(world.commit_additive(*load, world.reserve_scene_group(), false), "the first commit succeeds");
    check(!world.commit_additive(*load, world.reserve_scene_group(), false), "a second commit is refused");
    check_eq(count_named(world, "level"), 1, "the scene is there once");
}

void test_cancelled_loads_do_not_commit()
{
    std::printf("[a cancelled load is not committed]\n");
    auto level = make_scene_file("test:/scene_load_cancel.spfb", "level");
    scene world("scene_load");
    auto cancelled_early = get_loader().prepare(level, asset_load_strategy::start);
    cancelled_early->cancel();
    check(cancelled_early->get_state() == asset_load_state::cancelled, "a load cancelled at once is cancelled");
    auto cancelled_ready = get_loader().prepare(level, asset_load_strategy::start);
    cancelled_ready->wait();
    cancelled_ready->cancel();
    check(cancelled_ready->get_state() == asset_load_state::cancelled, "a ready load cancelled is cancelled");
    check(cancelled_ready->get_held_uids().empty(), "a cancelled load holds nothing");
    check(!world.commit(*cancelled_early, false), "the commit of the load cancelled at once is refused");
    check(!world.commit(*cancelled_ready, false), "the commit of the load cancelled when ready is refused");
    check_eq(count_named(world, "level"), 0, "nothing was read");

    std::weak_ptr<asset_load> dropped = get_loader().prepare(level, asset_load_strategy::start);
    check(dropped.expired(), "the loader does not own the loads it polls");
}

void test_unloaded_file_fails()
{
    std::printf("[a load whose scene asset is unloaded while it prepares fails]\n");
    auto& am = engine::context().get_cached<asset_manager>();
    const std::string id = "test:/scene_load_unloaded.spfb";
    auto level = make_scene_file(id, "level");
    // Made directly, without the poll prepare() runs, so the file's job has not started when the asset goes.
    asset_load load(level, asset_load_strategy::file, am, *engine::context().get_cached<threader>().pool);
    am.unload_asset<scene_prefab>(id);
    load.wait();
    check(load.get_state() == asset_load_state::failed, "the wait returns, and the load fails");
    check(load.get_error().find(id) != std::string::npos, "the failure names the scene");
    asset_load after(level, asset_load_strategy::file, am, *engine::context().get_cached<threader>().pool);
    check(after.get_state() == asset_load_state::failed, "a load of a scene unloaded before it starts fails at once");
}

/// Publishes an entity whose test component @p fill fills as a prefab asset.
auto make_prefab_asset(const std::string& id, const std::function<void(test_component&)>& fill) -> asset_handle<prefab>
{
    scene source("scene_load_prefab_source");
    auto root = source.create_entity("root");
    fill(root.emplace<test_component>());
    return publish_prefab_of(id, root);
}

template<typename T>
auto publish_text_asset(const std::string& id, const std::string& content) -> asset_handle<T>
{
    auto data = std::make_shared<T>();
    data->content = content;
    return publish_asset(id, data);
}

/// Makes the style sheet @p key an asset the asset database knows, as a project's assets are, with its compiled file,
/// which is all that a load of it reads.
void add_compiled_sheet(const std::string& key, const std::string& content)
{
    engine::context().get_cached<asset_manager>().add_asset(key);
    auto sheet = std::make_shared<style_sheet>();
    sheet->content = content;
    const fs::path compiled = asset_reader::resolve_compiled_path<style_sheet>(key);
    fs::error_code err;
    fs::create_directories(compiled.parent_path(), err);
    save_to_file(compiled.string(), sheet);
}

/// Publishes a controller whose one state plays @p clip.
auto publish_controller(const std::string& id, const asset_handle<animation_clip>& clip)
    -> asset_handle<animation_controller>
{
    auto data = std::make_shared<animation_controller>();
    animation_layer_def layer;
    animation_state_def state;
    state.name = "Idle";
    state.clip = clip;
    layer.states.push_back(state);
    data->layers.push_back(layer);
    return publish_asset(id, data);
}

/// Runs the loader's update of one frame.
void run_loader_frame()
{
    get_loader().on_frame_update(engine::context(), frame_times::make_uniform(delta_t(1.0f / 60.0f)));
}

/// Prepares @p load through the loader's frame updates, as a running game does, and returns the progress read
/// after each frame.
auto prepare_by_frames(asset_load& load) -> std::vector<float>
{
    bool is_below_one_while_preparing = true;
    auto& pump = engine::context().get_cached<threader>();
    std::vector<float> progress;
    const bool settled = wait_until(
        [&]()
        {
            // As a frame does: the pool's pending jobs where it has no workers, then the loader's update.
            pump.process();
            run_loader_frame();
            progress.push_back(load.get_progress());
            if(!load.is_done() && progress.back() >= 1.0f)
            {
                is_below_one_while_preparing = false;
            }
            return load.is_done();
        },
        std::chrono::seconds(10),
        "the load is prepared by frame updates");
    require(settled, "the load settles");
    check(is_below_one_while_preparing, "the progress stays below 1 while the load prepares");
    return progress;
}

void test_frame_updates_prepare_without_waiting()
{
    std::printf("[the loader's frame update prepares a load without anyone waiting]\n");
    const auto walk = publish_clip("test:/scene_load_frames.anim");
    scene source("scene_load_source");
    source.create_entity("holder").emplace<test_component>().anim = walk;
    auto file = make_scene_asset(source, "test:/scene_load_frames.spfb");

    auto load = get_loader().prepare(file, asset_load_strategy::start);
    prepare_by_frames(*load);
    require(load->get_state() == asset_load_state::ready, "the load is ready");
    check(holds(*load, walk.uid()), "the asset the file names is held");
}

void test_all_strategy_follows_references()
{
    std::printf("[the all strategy follows what the started assets name]\n");
    const auto clip_in_prefab = publish_clip("test:/scene_load_all_prefab.anim");
    const auto clip_in_controller = publish_clip("test:/scene_load_all_state.anim");
    const auto spawned = make_prefab_asset("test:/scene_load_all_spawned.pfb",
                                           [&](test_component& fields)
                                           {
                                               fields.anim = clip_in_prefab;
                                           });
    const auto controller = publish_controller("test:/scene_load_all.actrl", clip_in_controller);
    const auto sheet = publish_text_asset<style_sheet>("test:/ui/scene_load_all.rcss", "body { color: #fff; }");
    const auto linked_prefab = make_prefab_asset("test:/ui/scene_load_linked.pfb",
                                                 [](test_component&)
                                                 {
                                                 });
    const auto document = publish_text_asset<ui_tree>(
        "test:/ui/scene_load_all.rhtml",
        R"(<rml><head><link type="text/rcss" href="scene_load_all.rcss"/><link href="scene_load_linked.pfb"/></head>)"
        R"(<body/></rml>)");
    require(spawned && controller && sheet && linked_prefab && document, "the test assets are published");

    scene source("scene_load_source");
    auto& fields = source.create_entity("holder").emplace<test_component>();
    fields.sequential = {spawned.id(), controller.id(), document.id()};
    auto file = make_scene_asset(source, "test:/scene_load_all.spfb");

    auto load = get_loader().prepare(file, asset_load_strategy::all);
    const auto progress = prepare_by_frames(*load);
    require(load->get_state() == asset_load_state::ready, "the load is ready");
    check(holds(*load, spawned.uid()) && holds(*load, clip_in_prefab.uid()),
          "a prefab the scene names is held, and so is what its content names");
    check(holds(*load, controller.uid()) && holds(*load, clip_in_controller.uid()),
          "a controller is held, and so are its states' clips");
    check(holds(*load, document.uid()) && holds(*load, sheet.uid()),
          "a UI document is held, and so is the style sheet it links");
    check(!holds(*load, linked_prefab.uid()), "a UI link starts no type the UI reads itself");
    check_eq(load->get_held_uids().size(), 6, "each asset is held once, and nothing else is");
    check(std::is_sorted(progress.begin(), progress.end()), "the progress never moves back");
    check(!progress.empty() && progress.back() == 1.0f, "the progress is 1 once the load is ready");

    scene world("scene_load");
    check(world.commit(*load, false), "the commit reads the scene");
    check_eq(count_named(world, "holder"), 1, "the scene's entity is there");
}

void test_all_strategy_cancel()
{
    std::printf("[a load of the all strategy cancelled while it prepares]\n");
    auto& am = engine::context().get_cached<asset_manager>();
    const auto spawned = make_prefab_asset("test:/scene_load_cancel_spawned.pfb",
                                           [](test_component&)
                                           {
                                           });
    scene source("scene_load_source");
    source.create_entity("holder").emplace<test_component>().str = spawned.id();
    auto file = make_scene_asset(source, "test:/scene_load_all_cancel.spfb");
    asset_load load(file, asset_load_strategy::all, am, *engine::context().get_cached<threader>().pool);
    load.poll();
    load.cancel();
    check(load.get_state() == asset_load_state::cancelled, "the load is cancelled");
    check(load.get_held_uids().empty(), "a cancelled load holds nothing");
    check(load.get_progress() == 1.0f, "a load that ended reports its progress as done");
}

void test_kept_loads_run_their_action_once_done()
{
    std::printf("[a kept load runs its action once it is done]\n");
    auto& ctx = engine::context();
    auto& loader = get_loader();
    auto level = make_scene_file("test:/scene_load_kept.spfb", "level");
    scene world("scene_load");

    hpp::optional<held_workers> held;
    held.emplace();
    const auto id = loader.keep(loader.prepare(level, asset_load_strategy::start), asset_loader::keep_until::committed);
    check(id != 0, "a kept load has an id");
    auto load = loader.find_kept(id);
    require(load != nullptr, "the kept load is found by its id");
    require(!load->is_done(), "the load still prepares");
    int runs = 0;
    const auto group = world.reserve_scene_group();
    check(loader.when_done(id,
                           [&]()
                           {
                               ++runs;
                               world.commit_additive(*load, group, false);
                           }),
          "the action is taken");
    check(!loader.when_done(id,
                            [&]()
                            {
                                ++runs;
                            }),
          "a second action is refused");
    check_eq(runs, 0, "the action waits for the load");
    held.reset();
    prepare_by_frames(*load);
    check_eq(runs, 1, "the action ran in the frame update that found the load done");
    run_loader_frame();
    check_eq(runs, 1, "the action runs once");
    check_eq(count_named(world, "level"), 1, "the action's commit added the scene");
    check(loader.find_kept(id) == nullptr, "the loader lets go of a load once it ended");
    check(loader.get_kept_state(id) == asset_load_state::committed, "the state it ended with stays readable");
    check(loader.get_kept_progress(id) == 1.0f, "an ended load reports its progress as done");
    check(!loader.when_done(id,
                            []()
                            {
                            }),
          "an action for an ended load is refused");
    loader.cancel_kept(id);
    check(loader.get_kept_state(id) == asset_load_state::committed, "a cancel after the commit changes nothing");

    const auto done_id = loader.keep(loader.prepare(level, asset_load_strategy::start), asset_loader::keep_until::committed);
    check(done_id > id, "ids are not reused");
    loader.find_kept(done_id)->wait();
    run_loader_frame();
    check(loader.find_kept(done_id) != nullptr, "a scene's ready load stays kept until it is committed");
    int at_once = 0;
    check(loader.when_done(done_id,
                           [&]()
                           {
                               ++at_once;
                           }),
          "an action for a done load is taken");
    check_eq(at_once, 1, "an action for a done load runs at once");
    loader.cancel_kept(done_id);
    check(loader.get_kept_state(done_id) == asset_load_state::cancelled, "a ready load can be cancelled");

    held.emplace();
    const auto cancelled_id = loader.keep(loader.prepare(level, asset_load_strategy::start), asset_loader::keep_until::committed);
    int cancelled_runs = 0;
    loader.when_done(cancelled_id,
                     [&]()
                     {
                         ++cancelled_runs;
                     });
    loader.cancel_kept(cancelled_id);
    held.reset();
    run_loader_frame();
    check_eq(cancelled_runs, 0, "a cancel drops the action of a load still preparing");
    check(loader.get_kept_state(cancelled_id) == asset_load_state::cancelled, "the cancelled state stays readable");

    auto broken = publish_scene_buffer("test:/scene_load_kept_broken.spfb", "not a scene");
    const auto failed_id = loader.keep(loader.prepare(broken, asset_load_strategy::file), asset_loader::keep_until::committed);
    loader.find_kept(failed_id)->wait();
    run_loader_frame();
    check(loader.get_kept_state(failed_id) == asset_load_state::failed, "a failed load ends failed");
    check(loader.get_kept_error(failed_id).find("scene_load_kept_broken") != std::string::npos,
          "the error of a failed load stays readable");
    check(loader.get_kept_state(0) == asset_load_state::cancelled, "an id that names no load reads as cancelled");

    held.emplace();
    const auto ended_id = loader.keep(loader.prepare(level, asset_load_strategy::start), asset_loader::keep_until::committed);
    const auto ended = loader.find_kept(ended_id);
    int ended_runs = 0;
    loader.when_done(ended_id,
                     [&]()
                     {
                         ++ended_runs;
                     });
    loader.on_play_end(ctx);
    check(ended->get_state() == asset_load_state::cancelled, "the end of play cancels a kept load");
    check(loader.find_kept(ended_id) == nullptr, "the end of play lets go of the kept loads");
    check(loader.get_kept_state(failed_id) == asset_load_state::cancelled, "the end of play forgets ended loads");
    held.reset();
    run_loader_frame();
    check_eq(ended_runs, 0, "the action of a load that ended with play never runs");
}

void test_immediate_request_starts_deferred_handle()
{
    std::printf("[an immediate request starts the load a deferred request left waiting]\n");
    // A data-only engine asset, so its load needs no renderer.
    const std::string key = "engine:/data/ui/rml.rcss";
    auto& am = engine::context().get_cached<asset_manager>();
    am.unload_asset<style_sheet>(key);
    const auto deferred = am.get_asset<style_sheet>(key, load_flags::standard, load_mode::deferred);
    require(deferred.is_valid(), "the engine's style sheet is known");
    check(deferred.is_deferred(), "a deferred request leaves the load waiting");
    const auto immediate = am.get_asset<style_sheet>(key);
    check(!immediate.is_deferred() && !deferred.is_deferred(), "an immediate request by key starts it");
    am.unload_asset<style_sheet>(key);
    const auto by_uid = am.get_asset<style_sheet>(key, load_flags::standard, load_mode::deferred);
    check(by_uid.is_deferred(), "a second deferred request leaves the load waiting");
    check(!am.get_asset<style_sheet>(by_uid.uid()).is_deferred(), "an immediate request by uid starts it");
    am.unload_asset<style_sheet>(key);
}

void test_prefab_root_holds_what_its_content_names()
{
    std::printf("[a prefab's load holds what its content names]\n");
    const auto clip = publish_clip("test:/asset_load_prefab_clip.anim");
    const auto same_as_child = publish_clip("test:/asset_load_prefab_child.anim");
    const auto nested_clip = publish_clip("test:/asset_load_nested_clip.anim");
    const auto nested = make_prefab_asset("test:/asset_load_nested.pfb",
                                          [&](test_component& fields)
                                          {
                                              fields.anim = nested_clip;
                                          });
    require(clip && same_as_child && nested_clip && nested, "the test assets are published");
    scene source("asset_load_prefab_source");
    auto parent = make_parent_and_child(source, same_as_child.uid());
    auto& fields = parent.emplace<test_component>();
    fields.anim = clip;
    fields.sequential = {nested.id()};
    const auto boss = publish_prefab_of("test:/asset_load_boss.pfb", parent);
    require(boss, "the prefab is published");

    auto file_load = get_loader().prepare(boss, asset_load_strategy::file);
    file_load->wait();
    check(file_load->get_state() == asset_load_state::ready, "the file strategy is ready once the file is read");
    check(file_load->get_held_uids().empty(), "the file strategy starts nothing the prefab names");

    auto load = get_loader().prepare(boss, asset_load_strategy::all);
    const auto progress = prepare_by_frames(*load);
    require(load->get_state() == asset_load_state::ready, "the all strategy is ready");
    check(holds(*load, clip.uid()) && holds(*load, nested.uid()), "the assets the prefab names are held");
    check(holds(*load, nested_clip.uid()), "what a prefab it names names is held too");
    check(!holds(*load, same_as_child.uid()), "the prefab's link to its child starts no asset");
    check_eq(load->get_held_uids().size(), 3, "each asset is held once, and nothing else is");
    check(std::is_sorted(progress.begin(), progress.end()), "the progress never moves back");
    const auto* root = load->find_root<prefab>();
    check(root != nullptr && root->uid() == boss.uid(), "the load's root is the prefab");
}

void test_other_roots_start_what_they_name()
{
    std::printf("[a root other than a document starts what it names, as the strategy says]\n");
    const auto clip = publish_clip("test:/asset_load_state.anim");
    const auto controller = publish_controller("test:/asset_load.actrl", clip);
    require(clip && controller, "the test assets are published");

    auto file_load = get_loader().prepare(controller, asset_load_strategy::file);
    check(file_load->get_state() == asset_load_state::ready, "a loaded root is ready when its load starts");
    check(file_load->get_held_uids().empty(), "the file strategy starts nothing the controller names");

    auto start_load = get_loader().prepare(controller, asset_load_strategy::start);
    check(start_load->get_state() == asset_load_state::ready, "the start strategy is ready once the root is loaded");
    check(holds(*start_load, clip.uid()), "the start strategy starts the controller's clip");

    auto all_load = get_loader().prepare(controller, asset_load_strategy::all);
    check(all_load->is_done(), "a load whose root and names are loaded already is done when it starts");
    check(all_load->get_state() == asset_load_state::ready, "the all strategy is ready");
    check(holds(*all_load, clip.uid()), "the all strategy holds the controller's clip");
    check_eq(all_load->get_held_uids().size(), 1, "the root is not among the held assets");

    for(const auto strategy : {asset_load_strategy::file, asset_load_strategy::start, asset_load_strategy::all})
    {
        auto leaf = get_loader().prepare(clip, strategy);
        check(leaf->get_state() == asset_load_state::ready, "a clip's load is ready once the clip is loaded");
        check(leaf->get_held_uids().empty(), "a clip names nothing");
        check(leaf->get_progress() == 1.0f, "a done load reports its progress as done");
    }
}

void test_start_does_not_wait_for_what_it_names()
{
    std::printf("[the start strategy is ready before what the root names loads; the all strategy waits for it]\n");
    // A style sheet's load reads the compiled file in a pool job and needs no renderer.
    const std::string sheet_key = "app:/data/asset_load_sheet.rcss";
    add_compiled_sheet(sheet_key, "body { color: #fff; }");
    auto& am = engine::context().get_cached<asset_manager>();
    const auto document = publish_text_asset<ui_tree>(
        "test:/ui/asset_load_linked_sheet.rhtml",
        R"(<rml><head><link type="text/rcss" href="app:/data/asset_load_sheet.rcss"/></head><body/></rml>)");
    require(document && document.get() != nullptr, "the document is published");
    am.unload_asset<style_sheet>(sheet_key);

    auto start_load = get_loader().prepare(document, asset_load_strategy::start);
    const auto sheet = am.get_asset<style_sheet>(sheet_key, load_flags::standard, load_mode::deferred);
    check(start_load->get_state() == asset_load_state::ready,
          "the start strategy is ready once the root is loaded, whether or not the sheet is");
    check(holds(*start_load, sheet.uid()), "the start strategy starts the sheet the document links");
    start_load.reset();
    am.unload_asset<style_sheet>(sheet_key);

    auto all_load = get_loader().prepare(document, asset_load_strategy::all);
    const auto reloaded = am.get_asset<style_sheet>(sheet_key, load_flags::standard, load_mode::deferred);
    // A load changes state only when the main thread polls it: a sheet still loading now was loading at that poll.
    if(!reloaded.is_ready())
    {
        check(all_load->get_state() == asset_load_state::preparing, "the all strategy waits while the sheet loads");
    }
    prepare_by_frames(*all_load);
    check(all_load->get_state() == asset_load_state::ready, "the all strategy is ready");
    check(reloaded.is_ready(), "the all strategy is ready only once the sheet is loaded");
    check(holds(*all_load, reloaded.uid()), "the all strategy holds the sheet");
    all_load.reset();
    am.unload_asset<style_sheet>(sheet_key);
}

void test_roots_that_cannot_load_fail()
{
    std::printf("[a root that cannot be loaded or read fails the load]\n");
    auto& am = engine::context().get_cached<asset_manager>();
    const std::string missing_key = "test:/asset_load_missing.anim";
    auto missing = get_loader().prepare(am.get_asset<animation_clip>(missing_key), asset_load_strategy::all);
    missing->wait();
    check(missing->get_state() == asset_load_state::failed, "a load of a missing asset fails");
    check(missing->get_error().find(missing_key) != std::string::npos, "the failure names the asset");
    am.unload_asset<animation_clip>(missing_key);

    auto data = std::make_shared<prefab>();
    const std::string text = "{ this is not a prefab";
    data->buffer.data.assign(text.begin(), text.end());
    const auto broken = publish_asset("test:/asset_load_broken.pfb", data);
    auto broken_load = get_loader().prepare(broken, asset_load_strategy::all);
    broken_load->wait();
    check(broken_load->get_state() == asset_load_state::failed, "a load of a prefab file that cannot be read fails");
    check(!broken_load->get_error().empty(), "the failure says why");

    const auto names_missing = make_prefab_asset("test:/asset_load_names_missing.pfb",
                                                 [](test_component& fields)
                                                 {
                                                     fields.str = "test:/asset_load_missing_dependency.anim";
                                                 });
    auto dependency_load = get_loader().prepare(names_missing, asset_load_strategy::all);
    dependency_load->wait();
    check(dependency_load->get_state() == asset_load_state::ready, "an asset the root names that fails does not fail it");
    am.unload_asset<animation_clip>("test:/asset_load_missing_dependency.anim");

    // The suite has no renderer: only a texture whose file holds no image loads here, as it never reaches the GPU.
    const std::string not_an_image_key = "app:/data/asset_load_not_an_image.png";
    const fs::path not_an_image = fs::resolve_protocol(not_an_image_key);
    fs::error_code err;
    fs::create_directories(not_an_image.parent_path(), err);
    {
        std::ofstream file(not_an_image, std::ios::binary);
        file << "this file is not an image";
    }
    const auto texture = am.get_asset<gfx::texture>(not_an_image_key);
    auto texture_load = get_loader().prepare(texture, asset_load_strategy::all);
    texture_load->wait();
    check(texture_load->get_state() == asset_load_state::failed, "a load of a texture whose file is no image fails");
    check(texture_load->get_error().find(not_an_image_key) != std::string::npos, "the failure names the texture");
    check(asset_handle<gfx::texture>::is_empty(texture.get()), "the texture's users get the empty texture");
    am.unload_asset<gfx::texture>(not_an_image_key);
}

void test_commit_refuses_other_roots()
{
    std::printf("[a commit refuses a load whose root is not a scene]\n");
    const auto pfb = make_prefab_asset("test:/asset_load_not_a_scene.pfb",
                                       [](test_component&)
                                       {
                                       });
    auto load = get_loader().prepare(pfb, asset_load_strategy::file);
    load->wait();
    scene world("asset_load");
    check(!world.commit(*load, false), "a prefab's load is not switched to");
    check(!world.commit_additive(*load, world.reserve_scene_group(), false), "a prefab's load is not added");
    check(load->get_state() == asset_load_state::ready, "the refused load stays as it was");
}

void test_loads_kept_until_done()
{
    std::printf("[a load kept until it is done ends there]\n");
    auto& loader = get_loader();
    const auto clip = publish_clip("test:/asset_load_kept.anim");
    const auto pfb = make_prefab_asset("test:/asset_load_kept.pfb",
                                       [&](test_component& fields)
                                       {
                                           fields.anim = clip;
                                       });
    const auto id = loader.keep(loader.prepare(pfb, asset_load_strategy::all), asset_loader::keep_until::done);
    auto load = loader.find_kept(id);
    require(load != nullptr, "the kept load is found by its id");
    prepare_by_frames(*load);
    check(load->get_state() == asset_load_state::ready, "the load is ready");
    check(loader.find_kept(id) == nullptr, "the loader lets go of the load once it is done");
    check(loader.get_kept_state(id) == asset_load_state::ready, "the state it ended with stays readable");
    check(loader.get_kept_progress(id) == 1.0f, "an ended load reports its progress as done");

    const held_workers held;
    const auto preparing_id =
        loader.keep(loader.prepare(pfb, asset_load_strategy::all), asset_loader::keep_until::done);
    const auto preparing = loader.find_kept(preparing_id);
    require(preparing != nullptr && !preparing->is_done(), "the second load still prepares");
    loader.on_play_end(engine::context());
    check(preparing->get_state() == asset_load_state::cancelled, "the end of play cancels an asset's kept load");
    check(loader.find_kept(preparing_id) == nullptr, "the end of play lets go of it");
}

void test_play_end_forgets_only_its_loads()
{
    std::printf("[the end of play forgets only the loads kept during it, and ended loads stay as they ended]\n");
    auto& ctx = engine::context();
    auto& loader = get_loader();
    auto& am = ctx.get_cached<asset_manager>();
    const auto clip = publish_clip("test:/asset_load_outside_play.anim");
    (void)clip.get();
    const auto pfb = make_prefab_asset("test:/asset_load_outside_play.pfb",
                                       [&](test_component& fields)
                                       {
                                           fields.anim = clip;
                                       });

    const auto done_id = loader.keep(loader.prepare(clip, asset_load_strategy::file), asset_loader::keep_until::done);
    loader.find_kept(done_id)->wait();
    require(loader.find_kept(done_id) != nullptr, "a done load stays kept until the next frame update");
    loader.cancel_kept(done_id);
    check(loader.get_kept_state(done_id) == asset_load_state::ready, "a cancel of an asset's done load leaves it ready");
    run_loader_frame();
    check(loader.get_kept_state(done_id) == asset_load_state::ready, "it ends ready");

    const auto failed_id = loader.keep_failed("The test names no asset.");
    check(loader.get_kept_state(failed_id) == asset_load_state::failed, "a load that could not start reads failed");
    check(loader.get_kept_error(failed_id) == "The test names no asset.", "it reads the error it was given");
    check(loader.get_kept_progress(failed_id) == 1.0f, "it reports its progress as done");
    loader.cancel_kept(failed_id);
    check(loader.get_kept_state(failed_id) == asset_load_state::failed, "a cancel leaves it failed");

    const auto unknown = generate_uuid();
    auto unknown_load = loader.prepare(am.get_asset<animation_clip>(unknown), unknown, asset_load_strategy::all);
    check(unknown_load->get_state() == asset_load_state::failed, "a load of an id no asset has fails at once");
    check(unknown_load->get_error().find(hpp::to_string(unknown)) != std::string::npos, "its error names the id");
    auto nothing = loader.prepare(asset_handle<animation_clip>{}, hpp::uuid{}, asset_load_strategy::all);
    check(nothing->get_state() == asset_load_state::failed, "a load of no id fails at once");
    check(nothing->get_error().find("was given") != std::string::npos, "its error says no asset was given");

    hpp::optional<held_workers> held;
    held.emplace();
    const auto edit_id = loader.keep(loader.prepare(pfb, asset_load_strategy::all), asset_loader::keep_until::done);
    require(!loader.find_kept(edit_id)->is_done(), "a load kept outside play still prepares");

    loader.on_play_begin(ctx);
    const auto play_done_id =
        loader.keep(loader.prepare(clip, asset_load_strategy::file), asset_loader::keep_until::done);
    loader.find_kept(play_done_id)->wait();
    run_loader_frame();
    const auto play_failed_id = loader.keep_failed("The test names no asset.");
    const auto play_preparing_id =
        loader.keep(loader.prepare(pfb, asset_load_strategy::all), asset_loader::keep_until::done);
    const auto play_preparing = loader.find_kept(play_preparing_id);
    loader.on_play_end(ctx);
    held.reset();

    check(loader.get_kept_state(done_id) == asset_load_state::ready, "a load that ended before play stays ready");
    check(loader.get_kept_state(failed_id) == asset_load_state::failed, "a load that failed before play stays failed");
    check(loader.get_kept_error(failed_id) == "The test names no asset.", "and keeps its error");
    check(loader.find_kept(edit_id) != nullptr, "the end of play keeps a load kept before it");
    check(loader.get_kept_state(edit_id) != asset_load_state::cancelled, "and does not cancel it");
    check(loader.get_kept_state(play_done_id) == asset_load_state::cancelled, "a load of the play is forgotten");
    check(loader.get_kept_error(play_done_id) == "The load ended with the play that started it.",
          "its error says it ended with the play");
    check(loader.get_kept_state(play_failed_id) == asset_load_state::cancelled, "a failed load of the play too");
    check(play_preparing->get_state() == asset_load_state::cancelled, "a load of the play still preparing is cancelled");

    loader.find_kept(edit_id)->wait();
    run_loader_frame();
    check(loader.get_kept_state(edit_id) == asset_load_state::ready, "the load kept before play ends ready after it");
}

/// Whoever makes an asset from an instance uses it in the same frame, and a busy machine must not change that.
void test_an_instance_is_ready_at_once()
{
    const held_workers held;
    const auto clip = std::make_shared<animation_clip>();
    const auto handle = publish_asset("app:/data/asset_load/instance.anim", clip);
    const bool is_ready = handle.is_ready();
    const auto found = handle.try_get();
    check(is_ready, "an asset made from an instance is ready while every worker is busy");
    check(found == clip, "its handle gives the instance at once");
}

/// Asks for scenes as scripts do, then gives every call its turn in order.
struct scene_caller
{
    scene_caller()
        : world("scene_calls")
    {
        world.registry->on_construct<tag_component>().connect<&scene_caller::on_entity>(*this);
    }

    ~scene_caller()
    {
        world.registry->on_construct<tag_component>().disconnect<&scene_caller::on_entity>(*this);
    }

    scene_caller(const scene_caller&) = delete;
    auto operator=(const scene_caller&) -> scene_caller& = delete;

    void on_entity(entt::registry& /*registry*/, entt::entity /*entity*/)
    {
        ++entities_made;
    }

    auto switch_to(const asset_handle<scene_prefab>& file) -> std::shared_ptr<asset_load>
    {
        auto load = get_loader().prepare(file, asset_load_strategy::file);
        queue(loads.push_switch(load));
        return load;
    }

    auto add(const asset_handle<scene_prefab>& file) -> std::shared_ptr<asset_load>
    {
        auto load = get_loader().prepare(file, asset_load_strategy::file);
        turns.emplace_back(
            [this, load, group = world.reserve_scene_group()]()
            {
                world.commit_additive(*load, group, false);
            });
        return load;
    }

    void reload()
    {
        queue(loads.push_reload());
    }

    void queue(uint32_t id)
    {
        turns.emplace_back(
            [this, id]()
            {
                loads.take_turn(id, world, false);
            });
    }

    /// Runs the turns of the calls made so far and returns how many entities they made, those gone again included.
    auto run_turns() -> int
    {
        entities_made = 0;
        for(const auto& turn : std::exchange(turns, {}))
        {
            turn();
        }
        return entities_made;
    }

    scene world;
    scene_load_queue loads;
    std::vector<std::function<void()>> turns;
    int entities_made{};
};

void test_the_last_switch_counts()
{
    std::printf("[of the switches that wait together only the last one is made]\n");
    auto first = make_scene_file("test:/scene_calls_first.spfb", "first");
    auto last = make_scene_file("test:/scene_calls_last.spfb", "last");
    auto extra = make_scene_file("test:/scene_calls_extra.spfb", "extra");
    scene_caller caller;
    const auto replaced = caller.switch_to(first);
    const auto made = caller.switch_to(last);
    check_eq(caller.run_turns(), 1, "one scene is loaded");
    check_eq(count_named(caller.world, "last"), 1, "it is the last one");
    check(replaced->get_state() == asset_load_state::cancelled, "the replaced load is cancelled");
    check(made->get_state() == asset_load_state::committed, "the last load is committed");

    const auto added = caller.add(extra);
    caller.switch_to(first);
    caller.switch_to(last);
    caller.add(extra);
    check_eq(caller.run_turns(), 3, "a scene added before the switches is loaded, and one after them");
    check(added->get_state() == asset_load_state::committed, "the first add happened");
    check_eq(count_named(caller.world, "last"), 1, "the last switch's scene is open");
    check_eq(count_named(caller.world, "extra"), 1, "with the scene added after it");
}

void test_an_added_scene_can_outlive_the_switch_behind_it()
{
    std::printf("[what a scene added before a switch makes persistent stays]\n");
    auto level = make_scene_file("test:/scene_calls_level.spfb", "level");
    auto managers = make_scene_file("test:/scene_calls_managers.spfb", "managers");
    scene_caller caller;
    caller.add(managers);
    caller.run_turns();
    // As the added scene's scripts would while it starts.
    for(const auto entity : caller.world.registry->view<tag_component>())
    {
        scene::make_persistent(caller.world.create_handle(entity));
    }
    caller.switch_to(level);
    caller.run_turns();
    check_eq(count_named(caller.world, "level"), 1, "the switch is made");
    check_eq(count_named(caller.world, "managers"), 1, "and the persistent root is still there");
}

void test_a_failed_switch_replaces_nothing()
{
    std::printf("[a switch whose scene cannot be loaded replaces nothing]\n");
    auto level = make_scene_file("test:/scene_calls_level.spfb", "level");
    auto broken = publish_scene_buffer("test:/scene_calls_broken.spfb", "{ this is not a scene");
    scene_caller caller;
    const auto made = caller.switch_to(level);
    const auto failed = caller.switch_to(broken);
    caller.run_turns();
    check_eq(count_named(caller.world, "level"), 1, "the switch before it is made");
    check(made->get_state() == asset_load_state::committed, "and its load committed");
    check(failed->get_state() == asset_load_state::failed, "the broken scene's load stays failed");

    const auto cancelled = caller.switch_to(level);
    const auto cancelled_later = caller.switch_to(level);
    cancelled_later->cancel();
    check_eq(caller.run_turns(), 1, "a load cancelled while it waits replaces nothing");
    check(cancelled->get_state() == asset_load_state::committed, "so the one before it is made");

    caller.switch_to(broken);
    caller.reload();
    check_eq(caller.run_turns(), 1, "a reload behind a failed switch is made");
    check_eq(count_named(caller.world, "level"), 1, "of the scene that stayed open");
}

void test_a_scene_is_reloaded_once()
{
    std::printf("[a scene is reloaded once however often that is asked]\n");
    auto level = make_scene_file("test:/scene_calls_level.spfb", "level");
    auto next = make_scene_file("test:/scene_calls_next.spfb", "next");
    auto extra = make_scene_file("test:/scene_calls_extra.spfb", "extra");
    scene_caller caller;
    caller.switch_to(level);
    caller.run_turns();

    caller.reload();
    caller.reload();
    check_eq(caller.run_turns(), 1, "two reloads load the scene once");
    check_eq(count_named(caller.world, "level"), 1, "and it is open");

    caller.reload();
    caller.switch_to(next);
    check_eq(caller.run_turns(), 1, "a reload before a switch is not made");
    check_eq(count_named(caller.world, "next"), 1, "the switch is");

    caller.switch_to(level);
    caller.add(extra);
    caller.reload();
    check_eq(caller.run_turns(), 2, "a reload behind a switch and an add loads the switch's scene once");
    check_eq(count_named(caller.world, "level"), 1, "that scene is open");
    check_eq(count_named(caller.world, "extra"), 0, "without the scene added in between");

    const auto switched = caller.switch_to(next);
    caller.switch_to(publish_scene_buffer("test:/scene_calls_broken.spfb", "{ this is not a scene"));
    caller.reload();
    caller.reload();
    check_eq(caller.run_turns(), 1, "reloads behind a switch and a failed one load the switch's scene once");
    check_eq(count_named(caller.world, "next"), 1, "that scene is open");
    check(switched->get_state() == asset_load_state::committed, "and the switch's load is committed");

    caller.reload();
    check_eq(caller.run_turns(), 1, "a reload asked for after the switch is made");
}

void test_forgotten_turns_do_nothing()
{
    std::printf("[a switch that was forgotten is not made, and takes no later one's turn]\n");
    auto level = make_scene_file("test:/scene_calls_level.spfb", "level");
    scene_caller caller;
    const auto forgotten = caller.switch_to(level);
    caller.reload();
    caller.loads.clear();
    const auto made = caller.switch_to(level);
    check_eq(caller.run_turns(), 1, "only what is asked for after the queue was cleared is made");
    check(forgotten->get_state() != asset_load_state::committed, "the forgotten load is not committed");
    check(made->get_state() == asset_load_state::committed, "the later one is");
}

} // namespace

void run_asset_load_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_file_strategy_reads_only_the_file());
    RUN_CASE(test_start_strategy_starts_what_the_file_names());
    RUN_CASE(test_links_to_entities_start_no_asset());
    RUN_CASE(test_unreadable_file_fails());
    RUN_CASE(test_switch_keeps_persistent_roots());
    RUN_CASE(test_additive_commits_give_instances());
    RUN_CASE(test_a_load_commits_once());
    RUN_CASE(test_unloaded_group_stays_empty());
    RUN_CASE(test_cancelled_loads_do_not_commit());
    RUN_CASE(test_unloaded_file_fails());
    RUN_CASE(test_frame_updates_prepare_without_waiting());
    RUN_CASE(test_all_strategy_follows_references());
    RUN_CASE(test_all_strategy_cancel());
    RUN_CASE(test_immediate_request_starts_deferred_handle());
    RUN_CASE(test_kept_loads_run_their_action_once_done());
    RUN_CASE(test_prefab_root_holds_what_its_content_names());
    RUN_CASE(test_other_roots_start_what_they_name());
    RUN_CASE(test_start_does_not_wait_for_what_it_names());
    RUN_CASE(test_roots_that_cannot_load_fail());
    RUN_CASE(test_commit_refuses_other_roots());
    RUN_CASE(test_loads_kept_until_done());
    RUN_CASE(test_play_end_forgets_only_its_loads());
    RUN_CASE(test_an_instance_is_ready_at_once());
    RUN_CASE(test_the_last_switch_counts());
    RUN_CASE(test_an_added_scene_can_outlive_the_switch_behind_it());
    RUN_CASE(test_a_failed_switch_replaces_nothing());
    RUN_CASE(test_a_scene_is_reloaded_once());
    RUN_CASE(test_forgotten_turns_do_nothing());
}

REGISTER_TEST_SUITE("asset load", run_asset_load_suite)
