/*
 * Validation suite for navigation that changes while the game plays: Nav Obstacles cut out of the mesh and steered
 * round, colliders read again for Runtime Updates Geometry, and the game's own build of Bake In Game volumes.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "navigation runtime"
 *
 * What it pins:
 *   - a door that stands still for its Still Time is cut out of the tiles under it and a path through its doorway
 *     no longer reaches; once it moves it is steered round, and once it goes the tiles are the baked bytes again;
 *     play's end puts the baked tiles back;
 *   - the tiles rebuild alike on the worker threads and a stage at a time on the main thread within its budget;
 *   - a Nav Obstacle's entity is left out of every bake, and it and a Nav Link keep their values through a save and a
 *     load;
 *   - with Runtime Updates Geometry, a collider added in play opens a path and its removal closes it again, and the
 *     baked tiles are not rebuilt when nothing changed;
 *   - the game's build of a 200 m Bake In Game volume builds all 169 tiles, a path crosses it, and its tiles go when
 *     play ends;
 *   - a Nav Link added in play builds the tile it starts in again and a path crosses it into the next tile; turned off
 *     through its component no path crosses, and play's end puts the baked tiles back;
 *   - two scenes that stream in have their files read on the background pool and their tiles put in within the
 *     frame's budget, nearest the camera first, and nearest where it stands now once it moves; their tiles stitch, and
 *     an unloaded scene's tiles go at once, waiting ones included;
 *   - a Nav Build Around keeps the tiles of a Bake In Game volume built within its Build Radius as it moves, drops
 *     those past its Drop Radius and keeps those between, and BuildAsync then builds only round it.
 */

#include "../tests.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/meta/ecs/components/nav_components.hpp>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_build_around_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_obstacles.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_sources.h>
#include <engine/navigation/nav_tile_builder.h>
#include <engine/navigation/nav_volume_build.h>
#include <engine/navigation/nav_world.h>
#include <engine/physics/ecs/components/physics_component.h>

#include <serialization/associative_archive.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

constexpr float runtime_frame_dt = 0.1f;

/// A static box collider on a new entity of @p registry: its centre and full size in world space.
auto add_runtime_box(entt::registry& registry, const std::string& name, const math::vec3& center, const math::vec3& size)
    -> entt::handle
{
    auto entity = scene::create_entity(registry, name);
    (void)entity.get_or_emplace<active_component>();
    entity.get<transform_component>().set_position_global(center);
    auto& body = entity.emplace<physics_component>();
    body.set_body_type(rigidbody_type::static_body);
    physics_box_shape box;
    box.extends = size;
    body.set_shapes({physics_compound_shape{box}});
    return entity;
}

/// A Nav Mesh Volume on a new entity of @p registry.
auto add_runtime_volume(entt::registry& registry,
                        const std::string& name,
                        const math::vec3& center,
                        const math::vec3& size,
                        nav_runtime_updates updates) -> entt::handle
{
    auto entity = scene::create_entity(registry, name);
    (void)entity.get_or_emplace<active_component>();
    entity.get<transform_component>().set_position_global(center);
    auto& volume = entity.emplace<nav_mesh_volume_component>();
    volume.size = size;
    volume.runtime_updates = updates;
    return entity;
}

/// A door: a Nav Obstacle of the box its static collider makes, standing in a doorway at @p center.
auto add_runtime_door(entt::registry& registry, const math::vec3& center) -> entt::handle
{
    auto door = add_runtime_box(registry, "door", center, math::vec3(0.5f, 2.5f, 2.2f));
    auto& obstacle = door.emplace<nav_obstacle_component>();
    obstacle.shape = nav_obstacle_shape::from_collider;
    obstacle.still_time = 0.5f;
    return door;
}

auto plan_runtime_volume(entt::registry& registry, entt::handle volume) -> nav_volume_plan
{
    const auto info = get_nav_volume_info(volume);
    nav_scene_sources sources;
    sources.gather(registry, {info}, NAV_DEFAULT_TILE_SIZE);
    return plan_nav_volume(info, sources, {nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE, {});
}

/// The baked bytes of each tile of @p data's first agent type, by coordinate.
auto get_baked_tiles(const nav_data& data) -> std::map<nav_tile_coord, std::vector<uint8_t>>
{
    std::map<nav_tile_coord, std::vector<uint8_t>> tiles;
    for(const auto& tile : data.agent_types.at(0).tiles)
    {
        tiles[{tile.x, tile.z}] = tile.data;
    }
    return tiles;
}

/**
 * A scene played by hand: the nav system and the world step a frame at a time as the engine steps them, and every
 * tile the world builds is kept by coordinate as it was built.
 */
struct runtime_play
{
    nav_world world;
    nav_system system;
    nav_sync_budget budget;
    std::shared_ptr<int> sentinel = std::make_shared<int>(0);
    std::map<nav_tile_coord, std::vector<uint8_t>> built;

    runtime_play()
    {
        nav_system::configure_world(world, {nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE);
        world.on_tile_built.connect(sentinel,
                                    [this](const nav_build_result& result)
                                    {
                                        built[result.output.coord] = result.output.data;
                                    });
    }

    /// Bakes @p volume as the editor does and puts its tiles in the world; null when it does not build.
    auto bake(entt::registry& registry, entt::handle volume) -> std::shared_ptr<const nav_data>
    {
        const auto plan = plan_runtime_volume(registry, volume);
        std::vector<std::string> errors;
        std::shared_ptr<const nav_data> data = build_nav_volume(plan, &errors);
        if(data == nullptr || !errors.empty())
        {
            return nullptr;
        }
        system.publish(data);
        volume.get<nav_mesh_volume_component>().set_bake_key(data->key);
        system.sync_volumes(registry, world, false);
        return data;
    }

    /// One frame of play @p dt seconds long, as the engine runs it at the commit point.
    void frame(entt::registry& registry, float dt)
    {
        system.sync_volumes(registry, world, true);
        system.sync_area_overlays(registry, world, true);
        system.sync_links(registry, world);
        system.update_runtime(registry, world, dt, {});
        world.sync(budget);
        note_progress();
    }

    /// Frames of @p dt seconds until @p done holds and nothing builds, for at most @p seconds of the clock.
    auto run_until(entt::registry& registry, float dt, const std::function<bool()>& done, float seconds = 60.0f) -> bool
    {
        const auto start = std::chrono::steady_clock::now();
        while(std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() < seconds)
        {
            frame(registry, dt);
            if(done() && world.get_scheduler().is_idle() && system.get_runtime().get_stats().pending_tiles == 0)
            {
                return true;
            }
            if(dt == 0.0f)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return false;
    }

    /// Frames until every build asked for is in.
    auto settle(entt::registry& registry) -> bool
    {
        return run_until(registry,
                         0.0f,
                         []
                         {
                             return true;
                         });
    }

    /// The end of play, as the engine runs it.
    void end(entt::registry& registry)
    {
        system.end_runtime(world);
        system.sync_volumes(registry, world, false);
        system.sync_area_overlays(registry, world, false);
    }

    auto reaches(const math::vec3& from, const math::vec3& to) -> bool
    {
        nav_path path;
        find_nav_path(world, from, to, nav_query_filter{}, path);
        return path.status == nav_path_status::complete;
    }
};

/// Ground of 48 x 16 m with a wall across x = 24 and a doorway of 2 m at z 7 to 9, in a volume of three tiles.
struct doorway_scene
{
    scene scn{"doorway"};
    entt::handle volume;

    explicit doorway_scene(nav_runtime_updates updates = nav_runtime_updates::obstacles)
    {
        auto& registry = *scn.registry;
        add_runtime_box(registry, "ground", math::vec3(24.0f, -0.5f, 8.0f), math::vec3(48.0f, 1.0f, 16.0f));
        add_runtime_box(registry, "wall south", math::vec3(24.0f, 1.5f, 3.5f), math::vec3(1.0f, 3.0f, 7.0f));
        add_runtime_box(registry, "wall north", math::vec3(24.0f, 1.5f, 12.5f), math::vec3(1.0f, 3.0f, 7.0f));
        volume = add_runtime_volume(registry, "volume", math::vec3(24.0f, 2.0f, 8.0f), math::vec3(46.0f, 8.0f, 14.0f), updates);
    }
};

const math::vec3 west_of_door(12.0f, 0.0f, 8.0f);
const math::vec3 east_of_door(36.0f, 0.0f, 8.0f);

void test_obstacles_left_out_of_the_bake()
{
    doorway_scene level;
    auto& registry = *level.scn.registry;
    const auto without = plan_runtime_volume(registry, level.volume);
    auto door = add_runtime_door(registry, math::vec3(24.0f, 1.25f, 8.0f));
    std::vector<nav_source> sources;
    gather_nav_sources(door, {}, sources);
    check(sources.empty(), "a Nav Obstacle's own collider is no source of the bake");
    auto post = add_runtime_box(registry, "post", math::vec3(24.0f, 1.25f, 8.0f), math::vec3(1.0f));
    post.get<transform_component>().set_parent(door, true);
    std::vector<nav_source> child_sources;
    gather_nav_sources(post, {}, child_sources);
    check(child_sources.empty(), "nor is a collider of one of its children");
    const auto with = plan_runtime_volume(registry, level.volume);
    check(with.key == without.key, "the door and the collider under it leave the volume's plan as it was");

    const auto marks = get_nav_obstacle_marks(door);
    require(marks.marks.size() == 2, "the door marks its own collider and its child's");
    check(marks.bounds.min.x < 23.8f && marks.bounds.max.x > 24.2f && marks.bounds.min.z < 7.0f && marks.bounds.max.z > 9.0f,
          "the mark stands where the door stands");
}

void test_door_carves_and_uncarves()
{
    doorway_scene level;
    auto& registry = *level.scn.registry;
    runtime_play play;
    const auto data = play.bake(registry, level.volume);
    require(data != nullptr, "the doorway bakes");
    const auto baked = get_baked_tiles(*data);
    require(baked.size() == 3, "the doorway is three tiles");
    require(play.reaches(west_of_door, east_of_door), "a path goes through the open doorway");

    auto door = add_runtime_door(registry, math::vec3(24.0f, 1.25f, 8.0f));
    const auto id = get_nav_obstacle_marks(door).id;
    play.frame(registry, runtime_frame_dt);
    check(!play.system.get_runtime().is_obstacle_carved(id), "a door that just came is not cut out yet");
    check_eq(play.system.get_runtime().get_avoided_obstacles().size(), 1, "it is steered round meanwhile");

    const bool carved = play.run_until(registry,
                                       runtime_frame_dt,
                                       [&]
                                       {
                                           return play.system.get_runtime().is_obstacle_carved(id);
                                       });
    require(carved, "a door that stands still for its Still Time is cut out of the mesh");
    check(play.system.get_runtime().get_avoided_obstacles().empty(), "a door cut out is not steered round");
    check(!play.reaches(west_of_door, east_of_door), "no path goes through the shut doorway");
    check(play.built.count({1, 0}) == 1 && play.built[{1, 0}] != baked.at({1, 0}), "the door's tile was built anew");
    const auto& stats = play.system.get_runtime().get_stats();
    check(stats.obstacles == 1 && stats.carved_obstacles == 1 && stats.rebuilt_tiles >= 1, "the stats count it");

    // It slides open: steered round while it moves, its tile built back without it. That build is asked for on the
    // first frame it moves and is done on that frame or any later one, so it is counted from before the door moves.
    play.built.clear();
    for(int i = 0; i < 3; ++i)
    {
        auto& transform = door.get<transform_component>();
        transform.set_position_global(transform.get_position_global() + math::vec3(0.0f, 0.0f, 0.6f));
        play.frame(registry, runtime_frame_dt);
        check(!play.system.get_runtime().is_obstacle_carved(id), "a moving door is not cut out");
    }
    const auto& avoided = play.system.get_runtime().get_avoided_obstacles();
    require(avoided.size() == 1, "a moving door is steered round");
    check_near(avoided[0].velocity.y, 6.0f, 0.01f, "at the speed it moves along z");

    registry.destroy(door.entity());
    require(play.settle(registry), "the builds the door asked for are done");
    require(play.built.count({1, 0}) == 1, "the door's tile was built again");
    check(play.built[{1, 0}] == baked.at({1, 0}), "without the door its bytes are the baked tile's");
    check(play.reaches(west_of_door, east_of_door), "a path goes through the doorway again");
    check(play.system.get_runtime().get_avoided_obstacles().empty(), "nothing is steered round once the door goes");

    // A door shut at the end of play: the baked tiles go back in.
    add_runtime_door(registry, math::vec3(24.0f, 1.25f, 8.0f));
    require(play.run_until(registry,
                           runtime_frame_dt,
                           [&]
                           {
                               return !play.reaches(west_of_door, east_of_door);
                           }),
            "a second door shuts the doorway");
    play.end(registry);
    check(!play.system.get_runtime().is_active(), "the runtime builder stops with play");
    check(play.reaches(west_of_door, east_of_door), "after play the baked, open doorway is back");
    const auto* tile = play.world.find_tile(0, {1, 0});
    check(tile != nullptr && tile->owner == get_nav_volume_info(level.volume).owner, "the baked tile is the volume's again");
}

void test_carve_on_the_main_thread()
{
    doorway_scene level;
    auto& registry = *level.scn.registry;
    runtime_play play;
    require(play.bake(registry, level.volume) != nullptr, "the doorway bakes");
    play.world.set_scheduler_settings({nav_schedule_mode::main_thread, 0});
    play.budget.build_time = std::chrono::microseconds(500);
    auto door = add_runtime_door(registry, math::vec3(24.0f, 1.25f, 8.0f));
    const auto id = get_nav_obstacle_marks(door).id;
    int frames = 0;
    const bool carved = play.run_until(registry,
                                       runtime_frame_dt,
                                       [&]
                                       {
                                           ++frames;
                                           return play.system.get_runtime().is_obstacle_carved(id);
                                       });
    require(carved, "on the main thread the door is cut out too, a stage at a time");
    check(!play.reaches(west_of_door, east_of_door), "and the doorway is shut");

    // The same tile, built on the workers.
    doorway_scene other;
    auto& other_registry = *other.scn.registry;
    runtime_play workers;
    require(workers.bake(other_registry, other.volume) != nullptr, "the second doorway bakes");
    auto other_door = add_runtime_door(other_registry, math::vec3(24.0f, 1.25f, 8.0f));
    const auto other_id = get_nav_obstacle_marks(other_door).id;
    require(workers.run_until(other_registry,
                              runtime_frame_dt,
                              [&]
                              {
                                  return workers.system.get_runtime().is_obstacle_carved(other_id);
                              }),
            "on the workers the door is cut out");
    check(play.built.count({1, 0}) == 1 && play.built[{1, 0}] == workers.built[{1, 0}],
          "a stage at a time on the main thread builds the bytes the workers build");
}

void test_collider_added_in_play()
{
    scene scn("gap");
    auto& registry = *scn.registry;
    add_runtime_box(registry, "west", math::vec3(7.5f, -0.5f, 8.0f), math::vec3(15.0f, 1.0f, 16.0f));
    add_runtime_box(registry, "east", math::vec3(24.5f, -0.5f, 8.0f), math::vec3(15.0f, 1.0f, 16.0f));
    auto volume =
        add_runtime_volume(registry, "volume", math::vec3(16.0f, 2.0f, 8.0f), math::vec3(30.0f, 8.0f, 14.0f), nav_runtime_updates::geometry);
    runtime_play play;
    const auto data = play.bake(registry, volume);
    require(data != nullptr, "the gap bakes");
    const math::vec3 west(6.0f, 0.0f, 8.0f);
    const math::vec3 east(26.0f, 0.0f, 8.0f);
    check(!play.reaches(west, east), "no path crosses the gap");

    play.run_until(registry,
                   runtime_frame_dt,
                   []
                   {
                       return false;
                   },
                   0.2f);
    for(int i = 0; i < 12; ++i)
    {
        play.frame(registry, runtime_frame_dt);
    }
    check_eq(play.system.get_runtime().get_stats().rebuilt_tiles, 0, "colliders as baked rebuild nothing");
    check(play.system.get_runtime().get_stats().geometry_check_ms > 0.0f, "the colliders were read");

    auto bridge = add_runtime_box(registry, "bridge", math::vec3(16.0f, -0.5f, 8.0f), math::vec3(4.0f, 1.0f, 4.0f));
    const bool crossed = play.run_until(registry,
                                        runtime_frame_dt,
                                        [&]
                                        {
                                            return play.reaches(west, east);
                                        });
    check(crossed, "a bridge added in play opens a path across the gap");

    registry.destroy(bridge.entity());
    const bool closed = play.run_until(registry,
                                       runtime_frame_dt,
                                       [&]
                                       {
                                           return !play.reaches(west, east);
                                       });
    check(closed, "taking the bridge away closes the path again");
    play.end(registry);
    check(!play.reaches(west, east), "after play the baked gap is back");
}

void test_link_added_in_play()
{
    scene scn("gap");
    auto& registry = *scn.registry;
    add_runtime_box(registry, "west", math::vec3(7.5f, -0.5f, 8.0f), math::vec3(15.0f, 1.0f, 16.0f));
    add_runtime_box(registry, "east", math::vec3(24.5f, -0.5f, 8.0f), math::vec3(15.0f, 1.0f, 16.0f));
    auto volume =
        add_runtime_volume(registry, "volume", math::vec3(16.0f, 2.0f, 8.0f), math::vec3(30.0f, 8.0f, 14.0f), nav_runtime_updates::obstacles);
    runtime_play play;
    const auto data = play.bake(registry, volume);
    require(data != nullptr, "the gap bakes");
    const auto baked = get_baked_tiles(*data);
    const math::vec3 west(6.0f, 0.0f, 8.0f);
    const math::vec3 east(26.0f, 0.0f, 8.0f);
    check(!play.reaches(west, east), "no path crosses the gap");
    play.frame(registry, runtime_frame_dt);

    // From the west edge in tile 0, 0 to the east edge in tile 1, 0, added once play runs.
    auto bridge = scene::create_entity(registry, "jump");
    (void)bridge.get_or_emplace<active_component>();
    bridge.get<transform_component>().set_position_global(math::vec3(14.5f, 0.0f, 8.0f));
    auto& link = bridge.emplace<nav_link_component>();
    link.start = math::vec3(0.0f);
    link.end = math::vec3(3.0f, 0.0f, 0.0f);
    link.traversal = nav_link_traversal::jump;
    const bool crossed = play.run_until(registry,
                                        runtime_frame_dt,
                                        [&]
                                        {
                                            return play.reaches(west, east);
                                        });
    check(crossed, "a link added in play opens a path across the gap");
    check(play.built.count({0, 0}) == 1, "the tile the link starts in was built again");

    play.built.clear();
    bridge.get<nav_link_component>().enabled = false;
    play.frame(registry, runtime_frame_dt);
    check(!play.reaches(west, east), "turned off, the link carries no path");
    check(play.built.empty(), "turning it off built no tile");
    bridge.get<nav_link_component>().enabled = true;
    play.frame(registry, runtime_frame_dt);
    check(play.reaches(west, east), "turned on again, it does");

    registry.destroy(bridge.entity());
    const bool closed = play.run_until(registry,
                                       runtime_frame_dt,
                                       [&]
                                       {
                                           return !play.reaches(west, east);
                                       });
    check(closed, "taking the link away closes the path again");
    check(play.built.count({0, 0}) == 1 && play.built[{0, 0}] == baked.at({0, 0}),
          "without the link its tile's bytes are the baked tile's");
    play.end(registry);
    check(!play.reaches(west, east), "after play the baked gap is back");
}

void test_area_of_another_scene_cuts_when_a_scene_loads()
{
    doorway_scene level;
    auto& registry = *level.scn.registry;
    runtime_play play;
    const auto data = play.bake(registry, level.volume);
    require(data != nullptr, "the doorway bakes");
    const auto baked = get_baked_tiles(*data);
    play.frame(registry, runtime_frame_dt);
    require(play.reaches(west_of_door, east_of_door), "a path goes through the open doorway");

    // A scene with a volume of its own loads far off, and in the same frame a Not Walkable area that shuts the
    // doorway appears in the scene that was there: the baked tiles do not hold it.
    play.built.clear();
    auto loaded = add_runtime_volume(registry,
                                     "loaded",
                                     math::vec3(200.0f, 2.0f, 8.0f),
                                     math::vec3(14.0f, 8.0f, 14.0f),
                                     nav_runtime_updates::obstacles);
    loaded.get_or_emplace<root_component>().group = FIRST_ADDITIVE_SCENE_GROUP;
    auto gate = scene::create_entity(registry, "gate");
    (void)gate.get_or_emplace<active_component>();
    gate.get_or_emplace<root_component>().group = MAIN_SCENE_GROUP;
    gate.get<transform_component>().set_position_global(math::vec3(24.0f, 1.0f, 8.0f));
    auto& area = gate.emplace<nav_area_component>();
    area.mode = nav_area_mode::mark_volume;
    area.area.index = nav_area::not_walkable;
    area.size = math::vec3(2.0f, 4.0f, 4.0f);
    const bool rebuilt = play.run_until(registry,
                                        runtime_frame_dt,
                                        [&]
                                        {
                                            return play.built.count({1, 0}) == 1;
                                        });
    check(rebuilt && play.built[{1, 0}] != baked.at({1, 0}), "the gate's tile is built again with the gate cut out");
    check(!play.reaches(west_of_door, east_of_door), "no path goes through the shut doorway");
    play.end(registry);
}

void test_game_builds_a_large_level()
{
    scene scn("level");
    auto& registry = *scn.registry;
    add_runtime_box(registry, "ground", math::vec3(100.0f, -0.5f, 100.0f), math::vec3(208.0f, 1.0f, 208.0f));
    for(int i = 0; i < 40; ++i)
    {
        const float x = 12.0f + float(i % 8) * 24.0f;
        const float z = 12.0f + float(i / 8) * 40.0f;
        add_runtime_box(registry, "pillar", math::vec3(x, 1.5f, z), math::vec3(2.0f, 3.0f, 2.0f));
    }
    auto volume = add_runtime_volume(registry,
                                     "volume",
                                     math::vec3(100.0f, 2.0f, 100.0f),
                                     math::vec3(200.0f, 8.0f, 200.0f),
                                     nav_runtime_updates::obstacles);
    volume.get<nav_mesh_volume_component>().bake = nav_bake::in_game;
    auto cart = scene::create_entity(registry, "cart");
    (void)cart.get_or_emplace<active_component>();
    cart.get<transform_component>().set_position_global(math::vec3(50.0f, 1.25f, 50.0f));
    auto& cart_obstacle = cart.emplace<nav_obstacle_component>();
    cart_obstacle.shape = nav_obstacle_shape::box;
    cart_obstacle.size = math::vec3(2.0f, 2.5f, 2.0f);
    const auto cart_id = get_nav_obstacle_marks(cart).id;
    runtime_play play;
    for(int i = 0; i < 8; ++i)
    {
        play.frame(registry, runtime_frame_dt);
    }
    check(play.world.get_tiles(0).empty(), "a Bake In Game volume has no tiles until the game builds it");
    check(!play.system.get_runtime().is_obstacle_carved(cart_id) &&
              play.system.get_runtime().get_avoided_obstacles().size() == 1,
          "with no tiles under it, a cart that stands still is steered round");

    const auto build = play.system.get_runtime().request_game_build();
    check(!play.system.get_runtime().is_game_build_done(build), "a build asked for is not done yet");
    const auto start = std::chrono::steady_clock::now();
    const bool done = play.run_until(registry,
                                     0.0f,
                                     [&]
                                     {
                                         return play.system.get_runtime().is_game_build_done(build);
                                     },
                                     300.0f);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    require(done, "the game's build finishes");
    std::printf("    the game built 169 tiles of a 200 m level in %.0f ms (target <= 300 ms on all cores)\n", ms);
    check_eq(play.world.get_tiles(0).size(), 169, "it builds every tile of the 200 m volume");
    const auto& stats = play.system.get_runtime().get_stats();
    check(stats.game_build_tiles == 169 && !stats.is_game_build_running && stats.game_build_ms > 0.0f,
          "the stats count the build and its time");
    check(play.reaches(math::vec3(4.0f, 0.0f, 4.0f), math::vec3(196.0f, 0.0f, 196.0f)), "a path crosses the level");
    check(play.system.get_runtime().is_obstacle_carved(cart_id) && play.system.get_runtime().get_avoided_obstacles().empty(),
          "the game's build cuts out the cart that stood there");
    check(!sample_nav_position(play.world, math::vec3(50.0f, 0.0f, 50.0f), 0.3f).has_value(),
          "no mesh is left under the cart");

    play.end(registry);
    check(play.world.get_tiles(0).empty(), "the tiles the game built go when play ends");
    check(play.system.get_runtime().is_game_build_done(build), "a build of an ended play counts as done");
}

/// A scene that streams in: its ground, and its volume with the bake key of the file its bake was saved to.
struct streamed_part
{
    math::vec3 center{0.0f};
    uint64_t key = 0;
    size_t tiles = 0;
    entt::handle ground;
    entt::handle volume;

    void load(entt::registry& registry, const std::string& name)
    {
        // Baked alone, a scene sees none of its neighbour: its ground runs 2 m past its border, so its tiles reach the
        // border and meet the neighbour's.
        ground = add_runtime_box(registry, name + " ground", center - math::vec3(0.0f, 0.5f, 0.0f), math::vec3(36.0f, 1.0f, 32.0f));
        volume = add_runtime_volume(registry, name, center + math::vec3(0.0f, 2.0f, 0.0f), math::vec3(31.9f, 8.0f, 31.9f), nav_runtime_updates::obstacles);
    }

    void unload()
    {
        ground.destroy();
        volume.destroy();
    }
};

void test_streamed_scenes_stitch_and_unload()
{
    scene scn("streamed");
    auto& registry = *scn.registry;
    // Two scenes side by side, 2 x 2 tiles each, baked and saved to their files as the editor leaves them.
    streamed_part west;
    west.center = math::vec3(16.0f, 0.0f, 16.0f);
    streamed_part east;
    east.center = math::vec3(48.0f, 0.0f, 16.0f);
    for(auto* part : {&west, &east})
    {
        part->load(registry, part == &west ? "west" : "east");
        const auto data = build_nav_volume(plan_runtime_volume(registry, part->volume));
        require(data != nullptr, "each scene's volume bakes");
        require(save_nav_data(fs::resolve_protocol(get_nav_bake_path(data->key)), *data), "and its file is saved");
        part->key = data->key;
        part->tiles = data->agent_types.at(0).tiles.size();
        part->unload();
    }
    check_eq(west.tiles, 4, "each scene's volume covers 2 x 2 tiles");

    nav_world world;
    nav_system::configure_world(world, {nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE);
    nav_system system;
    nav_volume_sync_options options;
    options.max_tiles = 2;
    options.load_in_background = true;
    // The camera stands at the far east corner: the tiles nearest it go in first.
    options.views = {math::vec3(64.0f, 0.0f, 32.0f)};
    const auto run_frames = [&](size_t& most_per_frame, std::vector<nav_tile_coord>& order)
    {
        for(int frame = 0; frame < 2000; ++frame)
        {
            std::set<nav_tile_coord> before;
            for(const auto& [coord, tile] : world.get_tiles(0))
            {
                before.insert(coord);
            }
            system.sync_volumes(registry, world, true, options);
            size_t added = 0;
            for(const auto& [coord, tile] : world.get_tiles(0))
            {
                if(before.count(coord) == 0)
                {
                    order.push_back(coord);
                    ++added;
                }
            }
            most_per_frame = std::max(most_per_frame, added);
            if(system.get_pending_tile_count() == 0 && system.get_loading_count() == 0 && frame > 0)
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            note_progress();
        }
        return false;
    };

    west.load(registry, "west");
    west.volume.get<nav_mesh_volume_component>().set_bake_key(west.key);
    system.sync_volumes(registry, world, true, options);
    check(world.get_tiles(0).empty() && system.get_loading_count() == 1,
          "a scene's file is read on the background pool: its tiles are not in on the frame it loads");
    size_t most = 0;
    std::vector<nav_tile_coord> order;
    require(run_frames(most, order), "the west scene's tiles go in");
    check_eq(world.get_tiles(0).size(), west.tiles, "every tile of the west scene goes in");
    check(most <= 2, "no more tiles go in on one frame than the budget allows");

    east.load(registry, "east");
    east.volume.get<nav_mesh_volume_component>().set_bake_key(east.key);
    // One tile a frame: the tiles of one frame are listed in no set order.
    options.max_tiles = 1;
    most = 0;
    order.clear();
    require(run_frames(most, order), "the east scene's tiles go in");
    check_eq(world.get_tiles(0).size(), west.tiles + east.tiles, "both scenes' tiles are in");
    check(most <= 1, "the east scene too goes in within the budget");
    check(!order.empty() && order.front() == nav_tile_coord{3, 1}, "the tile nearest the camera goes in first");
    nav_path across;
    find_nav_path(world, math::vec3(4.0f, 0.0f, 16.0f), math::vec3(60.0f, 0.0f, 16.0f), nav_query_filter{}, across);
    check(across.status == nav_path_status::complete, "a path crosses from one scene into the other: their tiles stitch");
    const auto index = world.get_poly_index(0);
    check(index != nullptr && index->get_islands().size() == 1, "the two scenes make one island");

    // The east scene unloads: its tiles go on that frame, all of them, and the west scene's stay.
    east.unload();
    system.sync_volumes(registry, world, true, options);
    check_eq(world.get_tiles(0).size(), west.tiles, "an unloaded scene's tiles go at once");
    for(const auto& [coord, tile] : world.get_tiles(0))
    {
        check(coord.x < 2, "only the west scene's tiles are left");
    }
    nav_path cut;
    find_nav_path(world, math::vec3(4.0f, 0.0f, 16.0f), math::vec3(60.0f, 0.0f, 16.0f), nav_query_filter{}, cut);
    check(cut.status != nav_path_status::complete, "no path reaches where the east scene was");
    check(world.get_conflicts().empty(), "no tile was claimed twice");
    const auto after = world.get_poly_index(0);
    check(after != nullptr && after->get_islands().size() == 1, "the west scene is one island again");

    // A scene that unloads before its tiles are in leaves nothing behind.
    east.load(registry, "east");
    east.volume.get<nav_mesh_volume_component>().set_bake_key(east.key);
    nav_volume_sync_options one_tile = options;
    one_tile.max_tiles = 1;
    for(int frame = 0; frame < 2000 && system.get_pending_tile_count() == 0; ++frame)
    {
        system.sync_volumes(registry, world, true, one_tile);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(system.get_pending_tile_count() > 0, "a scene loaded again waits for its tiles");
    // The camera crosses to the far west corner: the waiting tiles are put in order for where it stands now.
    std::set<nav_tile_coord> in_before;
    for(const auto& [coord, tile] : world.get_tiles(0))
    {
        in_before.insert(coord);
    }
    one_tile.views = {math::vec3(0.0f, 0.0f, 0.0f)};
    system.sync_volumes(registry, world, true, one_tile);
    std::vector<nav_tile_coord> put_now;
    for(const auto& [coord, tile] : world.get_tiles(0))
    {
        if(in_before.count(coord) == 0)
        {
            put_now.push_back(coord);
        }
    }
    check(put_now.size() == 1 && put_now.front() == nav_tile_coord{2, 0},
          "after the camera moved, the waiting tile nearest it goes in next");
    east.unload();
    system.sync_volumes(registry, world, true, one_tile);
    check(system.get_pending_tile_count() == 0, "the tiles of a scene that went are no longer waited for");
    check_eq(world.get_tiles(0).size(), west.tiles, "and none of them stayed in");
}

/// The x of each tile column @p world holds, once per column.
auto get_tile_columns(const nav_world& world) -> std::set<int32_t>
{
    std::set<int32_t> columns;
    for(const auto& [coord, tile] : world.get_tiles(0))
    {
        columns.insert(coord.x);
    }
    return columns;
}

void test_builds_around_an_entity()
{
    scene scn("strip");
    auto& registry = *scn.registry;
    // A strip 320 m long and two tiles wide, built in game: too long to build whole.
    add_runtime_box(registry, "ground", math::vec3(160.0f, -0.5f, 16.0f), math::vec3(330.0f, 1.0f, 34.0f));
    auto volume = add_runtime_volume(registry,
                                     "volume",
                                     math::vec3(160.0f, 2.0f, 16.0f),
                                     math::vec3(319.9f, 8.0f, 31.9f),
                                     nav_runtime_updates::obstacles);
    volume.get<nav_mesh_volume_component>().bake = nav_bake::in_game;
    auto hero = scene::create_entity(registry, "hero");
    (void)hero.get_or_emplace<active_component>();
    hero.get<transform_component>().set_position_global(math::vec3(40.0f, 0.0f, 16.0f));
    auto& around = hero.emplace<nav_build_around_component>();
    around.build_radius = 24.0f;
    around.drop_radius = 40.0f;

    runtime_play play;
    const auto columns_are = [&](std::set<int32_t> wanted)
    {
        return [&play, wanted]
        {
            return get_tile_columns(play.world) == wanted && play.world.get_tiles(0).size() == wanted.size() * 2;
        };
    };
    // Within 24 m of x = 40: the columns from 16 m to 80 m.
    require(play.run_until(registry, runtime_frame_dt, columns_are({1, 2, 3, 4}), 30.0f),
            "the tiles within the Build Radius are built without BuildAsync");
    const auto& stats = play.system.get_runtime().get_stats();
    check(stats.around_entities == 1 && stats.around_tiles == 8, "the stats count the entity and the tiles kept round it");
    check(play.reaches(math::vec3(20.0f, 0.0f, 16.0f), math::vec3(75.0f, 0.0f, 16.0f)), "a path crosses the tiles built");
    check(!play.reaches(math::vec3(20.0f, 0.0f, 16.0f), math::vec3(200.0f, 0.0f, 16.0f)),
          "no path reaches where nothing is built");

    // It walks far east: tiles come ahead of it, and those past the Drop Radius behind it go.
    hero.get<transform_component>().set_position_global(math::vec3(200.0f, 0.0f, 16.0f));
    require(play.run_until(registry, runtime_frame_dt, columns_are({11, 12, 13, 14}), 30.0f),
            "the tiles round its new place are built and those it left go");

    // A step on: the column it left lies between the radii and stays, so nothing is built and dropped at the edge.
    hero.get<transform_component>().set_position_global(math::vec3(230.0f, 0.0f, 16.0f));
    require(play.run_until(registry, runtime_frame_dt, columns_are({11, 12, 13, 14, 15}), 30.0f),
            "a column within the Drop Radius stays while a new one comes");

    // BuildAsync builds only the tiles wanted now.
    const auto build = play.system.get_runtime().request_game_build();
    require(play.run_until(registry,
                           runtime_frame_dt,
                           [&]
                           {
                               return play.system.get_runtime().is_game_build_done(build);
                           },
                           30.0f),
            "BuildAsync ends");
    check(get_tile_columns(play.world) == std::set<int32_t>{11, 12, 13, 14, 15},
          "BuildAsync with a Nav Build Around builds round it, not the whole volume");

    // Without it, nothing more is built or dropped.
    hero.remove<nav_build_around_component>();
    hero.get<transform_component>().set_position_global(math::vec3(40.0f, 0.0f, 16.0f));
    for(int i = 0; i < 10; ++i)
    {
        play.frame(registry, runtime_frame_dt);
    }
    check(get_tile_columns(play.world) == std::set<int32_t>{11, 12, 13, 14, 15}, "with no Nav Build Around, the tiles stay");
    play.end(registry);
    check(play.world.get_tiles(0).empty(), "the tiles built round it go when play ends");
}

template<typename T>
auto round_trip_runtime(const T& value) -> T
{
    std::stringstream stream;
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("value", value));
    }
    T loaded{};
    auto ar = ser20::create_iarchive_associative(stream);
    try_load(ar, ser20::make_nvp("value", loaded));
    return loaded;
}

void test_obstacle_round_trip()
{
    nav_obstacle_component obstacle;
    obstacle.shape = nav_obstacle_shape::cylinder;
    obstacle.center = math::vec3(1.0f, 2.0f, 3.0f);
    obstacle.size = math::vec3(4.0f, 5.0f, 6.0f);
    obstacle.carve_when_still = false;
    obstacle.still_time = 1.5f;
    const auto loaded = round_trip_runtime(obstacle);
    check(loaded.shape == nav_obstacle_shape::cylinder, "the shape survives");
    check(loaded.center == obstacle.center && loaded.size == obstacle.size, "the centre and size survive");
    check(!loaded.carve_when_still && loaded.still_time == 1.5f, "Carve When Still and Still Time survive");
}

void test_link_round_trip()
{
    nav_link_component link;
    link.start = math::vec3(1.0f, 2.0f, 3.0f);
    link.end = math::vec3(4.0f, 5.0f, 6.0f);
    link.width = 2.5f;
    link.two_way = false;
    link.traversal = nav_link_traversal::custom;
    link.area.index = 3;
    link.enabled = false;
    const auto loaded = round_trip_runtime(link);
    check(loaded.start == link.start && loaded.end == link.end, "the ends survive");
    check(loaded.width == 2.5f && !loaded.two_way, "Width and Two Way survive");
    check(loaded.traversal == nav_link_traversal::custom && loaded.area.index == 3, "Traversal and Area survive");
    check(!loaded.enabled, "Enabled survives");
}

void run_navigation_runtime_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_obstacles_left_out_of_the_bake());
    RUN_CASE(test_door_carves_and_uncarves());
    RUN_CASE(test_carve_on_the_main_thread());
    RUN_CASE(test_collider_added_in_play());
    RUN_CASE(test_link_added_in_play());
    RUN_CASE(test_area_of_another_scene_cuts_when_a_scene_loads());
    RUN_CASE(test_game_builds_a_large_level());
    RUN_CASE(test_streamed_scenes_stitch_and_unload());
    RUN_CASE(test_builds_around_an_entity());
    RUN_CASE(test_obstacle_round_trip());
    RUN_CASE(test_link_round_trip());
}

} // namespace

REGISTER_TEST_SUITE("navigation runtime", run_navigation_runtime_suite)
