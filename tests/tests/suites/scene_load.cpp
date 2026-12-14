/*
 * Validation suite for prepared scene loads: scene_loader::prepare, then scene::commit or scene::commit_additive.
 *
 * Runs inside the unravel-tests runner, and again single-threaded, as the browser runs:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "scene load"
 *   <build-dir>/bin/unravel-tests --suite "scene load" --single-threaded
 *
 * These pin the rules a load follows:
 *   - preparing reads the file and, past the document strategy, starts every asset the file names, except a
 *     prefab instance's own source, which a scene read never opens;
 *   - a uid that is one of the file's own entities' ids starts no asset: a link to an entity is written as a uid,
 *     as an asset is, and a scene file lists its records in its roots, a prefab file at its top;
 *   - a file that cannot be read, or whose asset is unloaded while it prepares, fails the load with the reason, and
 *     a commit of it changes nothing;
 *   - the loader's frame update carries a load to ready without anyone waiting, as a running game does;
 *   - the all strategy follows what the started assets name (a prefab's content, a UI document's style sheets, a
 *     controller's clips), starts from UI links only what the UI loads as assets, and is ready once all finished,
 *     its progress never moving back;
 *   - a commit switches as load_from does (persistent roots stay) or adds as load_additive does;
 *   - a load is committed once, a cancelled one never, and one whose last owner lets go is cancelled.
 */

#include "../tests.h"

#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/test_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/prefab.h>
#include <engine/ecs/scene.h>
#include <engine/ecs/scene_load.h>
#include <engine/engine.h>
#include <engine/frame_times.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/threading/threader.h>
#include <engine/ui/style_sheet.h>
#include <engine/ui/ui_tree.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

auto get_loader() -> scene_loader&
{
    return engine::context().get_cached<scene_loader>();
}

/// Publishes @p data as the asset @p id, in place of what was there, so handles to it resolve. Assets published
/// from memory need no renderer to load: the suite runs without one.
template<typename T>
auto publish_asset(const std::string& id, std::shared_ptr<T> data) -> asset_handle<T>
{
    auto& am = engine::context().get_cached<asset_manager>();
    am.unload_asset<T>(id);
    return am.get_asset_from_instance<T>(id, std::move(data));
}

/// Publishes an empty clip.
auto publish_clip(const std::string& id) -> asset_handle<animation_clip>
{
    return publish_asset(id, std::make_shared<animation_clip>());
}

/// Publishes a buffer as a scene asset.
auto publish_scene_buffer(const std::string& id, const std::string& text) -> asset_handle<scene_prefab>
{
    auto data = std::make_shared<scene_prefab>();
    data->buffer.data.assign(text.begin(), text.end());
    return publish_asset(id, data);
}

/// Publishes a scene's document as a scene asset.
auto make_scene_asset(const scene& source, const std::string& id) -> asset_handle<scene_prefab>
{
    std::stringstream stream;
    save_to_stream(stream, source);
    return publish_scene_buffer(id, stream.str());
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

auto holds(const scene_load& load, const hpp::uuid& uid) -> bool
{
    const auto uids = load.get_held_uids();
    return std::find(uids.begin(), uids.end(), uid) != uids.end();
}

void test_document_strategy_reads_only_the_file()
{
    std::printf("[the document strategy reads only the file]\n");
    auto file = make_scene_file("test:/scene_load_document.spfb", "level");
    auto load = get_loader().prepare(file, scene_load_strategy::document);
    load->wait();
    check(load->get_state() == scene_load_state::ready, "the load is ready once the file is read");
    check(load->get_held_uids().empty(), "no asset is started");
    scene world("scene_load");
    check(world.commit(*load, false), "the commit reads the scene");
    check_eq(count_named(world, "level"), 1, "the scene's root is there");
    check(load->get_state() == scene_load_state::committed, "the load is committed");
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

    auto load = get_loader().prepare(file, scene_load_strategy::start);
    load->wait();
    require(load->get_state() == scene_load_state::ready, "the load is ready once the file is read");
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

    auto load = get_loader().prepare(file, scene_load_strategy::all);
    load->wait();
    require(load->get_state() == scene_load_state::ready, "the load is ready");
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
        auto load = get_loader().prepare(file, scene_load_strategy::start);
        load->wait();
        check(load->get_state() == scene_load_state::failed, "the load fails: " + file.id());
        check(!load->get_error().empty(), "the failure says why: " + file.id());
        scene world("scene_load");
        world.create_entity("kept");
        check(!world.commit(*load, false), "the commit is refused: " + file.id());
        check_eq(count_named(world, "kept"), 1, "what is open stays: " + file.id());
    }
    scene_load missing({},
                       scene_load_strategy::start,
                       engine::context().get_cached<asset_manager>(),
                       *engine::context().get_cached<threader>().pool);
    check(missing.get_state() == scene_load_state::failed, "a load of no asset fails at once");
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
    auto load = get_loader().prepare(next, scene_load_strategy::start);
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
    auto first = get_loader().prepare(level, scene_load_strategy::start);
    auto second = get_loader().prepare(level, scene_load_strategy::start);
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
    auto load = get_loader().prepare(level, scene_load_strategy::start);
    world.unload_group(group);
    check(!world.commit_additive(*load, group, false), "the add into an unloaded group is refused");
    check(load->get_state() == scene_load_state::cancelled, "its load is cancelled");
    check_eq(count_named(world, "level"), 0, "nothing was added");
}

void test_a_load_commits_once()
{
    std::printf("[a load is committed once]\n");
    auto level = make_scene_file("test:/scene_load_once.spfb", "level");
    scene world("scene_load");
    auto load = get_loader().prepare(level, scene_load_strategy::start);
    check(world.commit_additive(*load, world.reserve_scene_group(), false), "the first commit succeeds");
    check(!world.commit_additive(*load, world.reserve_scene_group(), false), "a second commit is refused");
    check_eq(count_named(world, "level"), 1, "the scene is there once");
}

void test_cancelled_loads_do_not_commit()
{
    std::printf("[a cancelled load is not committed]\n");
    auto level = make_scene_file("test:/scene_load_cancel.spfb", "level");
    scene world("scene_load");
    auto cancelled_early = get_loader().prepare(level, scene_load_strategy::start);
    cancelled_early->cancel();
    check(cancelled_early->get_state() == scene_load_state::cancelled, "a load cancelled at once is cancelled");
    auto cancelled_ready = get_loader().prepare(level, scene_load_strategy::start);
    cancelled_ready->wait();
    cancelled_ready->cancel();
    check(cancelled_ready->get_state() == scene_load_state::cancelled, "a ready load cancelled is cancelled");
    check(cancelled_ready->get_held_uids().empty(), "a cancelled load holds nothing");
    check(!world.commit(*cancelled_early, false), "the commit of the load cancelled at once is refused");
    check(!world.commit(*cancelled_ready, false), "the commit of the load cancelled when ready is refused");
    check_eq(count_named(world, "level"), 0, "nothing was read");

    std::weak_ptr<scene_load> dropped = get_loader().prepare(level, scene_load_strategy::start);
    check(dropped.expired(), "the loader does not own the loads it polls");
}

void test_unloaded_file_fails()
{
    std::printf("[a load whose scene asset is unloaded while it prepares fails]\n");
    auto& am = engine::context().get_cached<asset_manager>();
    const std::string id = "test:/scene_load_unloaded.spfb";
    auto level = make_scene_file(id, "level");
    // Made directly, without the poll prepare() runs, so the file's job has not started when the asset goes.
    scene_load load(level, scene_load_strategy::document, am, *engine::context().get_cached<threader>().pool);
    am.unload_asset<scene_prefab>(id);
    load.wait();
    check(load.get_state() == scene_load_state::failed, "the wait returns, and the load fails");
    check(load.get_error().find(id) != std::string::npos, "the failure names the scene");
    scene_load after(level, scene_load_strategy::document, am, *engine::context().get_cached<threader>().pool);
    check(after.get_state() == scene_load_state::failed, "a load of a scene unloaded before it starts fails at once");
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

/// Runs the loader's update of one frame.
void run_loader_frame()
{
    get_loader().on_frame_update(engine::context(), frame_times::make_uniform(delta_t(1.0f / 60.0f)));
}

/// Prepares @p load through the loader's frame updates, as a running game does, and returns the progress read
/// after each frame.
auto prepare_by_frames(scene_load& load) -> std::vector<float>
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

    auto load = get_loader().prepare(file, scene_load_strategy::start);
    prepare_by_frames(*load);
    require(load->get_state() == scene_load_state::ready, "the load is ready");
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
    auto controller_data = std::make_shared<animation_controller>();
    animation_layer_def layer;
    animation_state_def state;
    state.name = "Idle";
    state.clip = clip_in_controller;
    layer.states.push_back(state);
    controller_data->layers.push_back(layer);
    const auto controller = publish_asset("test:/scene_load_all.actrl", controller_data);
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

    auto load = get_loader().prepare(file, scene_load_strategy::all);
    const auto progress = prepare_by_frames(*load);
    require(load->get_state() == scene_load_state::ready, "the load is ready");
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
    scene_load load(file, scene_load_strategy::all, am, *engine::context().get_cached<threader>().pool);
    load.poll();
    load.cancel();
    check(load.get_state() == scene_load_state::cancelled, "the load is cancelled");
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

    const auto id = loader.keep(loader.prepare(level, scene_load_strategy::start));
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
    prepare_by_frames(*load);
    check_eq(runs, 1, "the action ran in the frame update that found the load done");
    run_loader_frame();
    check_eq(runs, 1, "the action runs once");
    check_eq(count_named(world, "level"), 1, "the action's commit added the scene");
    check(loader.find_kept(id) == nullptr, "the loader lets go of a load once it ended");
    check(loader.get_kept_state(id) == scene_load_state::committed, "the state it ended with stays readable");
    check(loader.get_kept_progress(id) == 1.0f, "an ended load reports its progress as done");
    check(!loader.when_done(id,
                            []()
                            {
                            }),
          "an action for an ended load is refused");
    loader.cancel_kept(id);
    check(loader.get_kept_state(id) == scene_load_state::committed, "a cancel after the commit changes nothing");

    const auto done_id = loader.keep(loader.prepare(level, scene_load_strategy::start));
    check(done_id > id, "ids are not reused");
    loader.find_kept(done_id)->wait();
    int at_once = 0;
    check(loader.when_done(done_id,
                           [&]()
                           {
                               ++at_once;
                           }),
          "an action for a done load is taken");
    check_eq(at_once, 1, "an action for a done load runs at once");
    loader.cancel_kept(done_id);
    check(loader.get_kept_state(done_id) == scene_load_state::cancelled, "a ready load can be cancelled");

    const auto cancelled_id = loader.keep(loader.prepare(level, scene_load_strategy::start));
    int cancelled_runs = 0;
    loader.when_done(cancelled_id,
                     [&]()
                     {
                         ++cancelled_runs;
                     });
    loader.cancel_kept(cancelled_id);
    run_loader_frame();
    check_eq(cancelled_runs, 0, "a cancel drops the action of a load still preparing");
    check(loader.get_kept_state(cancelled_id) == scene_load_state::cancelled, "the cancelled state stays readable");

    auto broken = publish_scene_buffer("test:/scene_load_kept_broken.spfb", "not a scene");
    const auto failed_id = loader.keep(loader.prepare(broken, scene_load_strategy::document));
    loader.find_kept(failed_id)->wait();
    run_loader_frame();
    check(loader.get_kept_state(failed_id) == scene_load_state::failed, "a failed load ends failed");
    check(loader.get_kept_error(failed_id).find("scene_load_kept_broken") != std::string::npos,
          "the error of a failed load stays readable");
    check(loader.get_kept_state(0) == scene_load_state::cancelled, "an id that names no load reads as cancelled");

    const auto ended_id = loader.keep(loader.prepare(level, scene_load_strategy::start));
    const auto ended = loader.find_kept(ended_id);
    int ended_runs = 0;
    loader.when_done(ended_id,
                     [&]()
                     {
                         ++ended_runs;
                     });
    loader.on_play_end(ctx);
    check(ended->get_state() == scene_load_state::cancelled, "the end of play cancels a kept load");
    check(loader.find_kept(ended_id) == nullptr, "the end of play lets go of the kept loads");
    check(loader.get_kept_state(failed_id) == scene_load_state::cancelled, "the end of play forgets ended loads");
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

} // namespace

void run_scene_load_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_document_strategy_reads_only_the_file());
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
}

REGISTER_TEST_SUITE("scene load", run_scene_load_suite)
