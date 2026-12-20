/*
 * Suite for destructibles while a scene plays: the destruction system and the Box3D bodies of the islands.
 *
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "destruction runtime"
 *
 * The runner never initialises physics_system, so the fixture drives a step the way it does: begin_step, the
 * backend's sync / simulate / sync / dispatch, end_step, then show. Assets are cut in memory and handed to the
 * asset manager as instances.
 */

#include "../tests.h"
#include "destruction_test_meshes.h"

#include <asset_compiler/fracture/destructible_build.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/layers/layer_mask.h>
#include <engine/navigation/nav_sources.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/destruction/destruction_graph.h>
#include <engine/physics/destruction/destruction_system.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/physics_material.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/settings/settings.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{
constexpr float step_seconds = 1.0f / 60.0f;
constexpr int everything = static_cast<int>(layer_reserved::everything_layer);

/// A cut asset the asset manager holds as an instance, released with the fixture.
struct test_asset
{
    std::shared_ptr<destructible> asset;
    asset_handle<destructible> handle;
};

/// A played scene on the shared game registry, stepped the way physics_system steps it.
struct destruction_fixture
{
    explicit destruction_fixture(rtti::context& c, physics_backend_type type = physics_backend_type::box3d)
        : ctx(c)
        , registry(*c.get_cached<ecs>().get_scene().registry)
    {
        backend = create_physics_backend(type);
        backend->init();
    }

    ~destruction_fixture()
    {
        end();
        for(auto& e : entities)
        {
            if(e)
            {
                scene::destroy_entity(e);
            }
        }
        auto& am = ctx.get_cached<asset_manager>();
        for(const auto& key : keys)
        {
            am.unload_asset<destructible>(key);
        }
        for(const auto& key : material_keys)
        {
            am.unload_asset<physics_material>(key);
        }
        backend->deinit();
    }

    void begin()
    {
        backend->on_play_begin(ctx);
        playing = true;
    }

    void end()
    {
        if(playing)
        {
            destruction::end_play(ctx, registry);
            backend->on_play_end(ctx);
            playing = false;
        }
    }

    void step(int count = 1)
    {
        const delta_t dt(step_seconds);
        for(int i = 0; i < count; ++i)
        {
            destruction::begin_step(ctx, registry, *backend);
            backend->sync_to_physics(ctx, dt);
            backend->simulate(dt);
            backend->sync_from_physics(ctx);
            backend->dispatch_contacts(ctx);
            destruction::end_step(ctx, registry, *backend, step_seconds);
            destruction::show(ctx, registry, 1.0f, step_seconds);
        }
    }

    auto spawn(const std::string& name, const math::vec3& position) -> entt::handle
    {
        auto e = scene::create_entity(registry, name);
        e.get<transform_component>().set_position_global(position);
        (void)e.get_or_emplace<active_component>();
        entities.push_back(e);
        return e;
    }

    auto spawn_box(const std::string& name,
                   const math::vec3& position,
                   const math::vec3& extends,
                   rigidbody_type type,
                   float mass = 1.0f) -> entt::handle
    {
        auto e = spawn(name, position);
        auto& comp = e.emplace<physics_component>();
        comp.set_body_type(type);
        comp.set_mass(mass);
        comp.set_is_using_gravity(true);
        physics_box_shape box;
        box.extends = extends;
        physics_compound_shape compound;
        compound.shape = box;
        comp.set_shapes({compound});
        if(playing)
        {
            backend->on_create_component(registry, e.entity());
        }
        return e;
    }

    auto spawn_ground() -> entt::handle
    {
        return spawn_box("ground", {0.0f, -0.5f, 0.0f}, {40.0f, 1.0f, 40.0f}, rigidbody_type::static_body);
    }

    /// Cuts a box from @p low to @p high into about @p pieces pieces, inside @p chunks larger groups.
    auto make_asset(const math::vec3& low, const math::vec3& high, std::uint32_t pieces, std::uint32_t chunks = 0)
        -> test_asset
    {
        destructible_recipe recipe;
        recipe.piece_count = pieces;
        recipe.chunk_count = chunks;
        recipe.seed = 7;
        return make_asset(low, high, recipe);
    }

    /// Cuts a box from @p low to @p high by @p recipe.
    auto make_asset(const math::vec3& low, const math::vec3& high, const destructible_recipe& recipe) -> test_asset
    {
        const auto source = make_box(low, high);
        const auto cut = fracture::cut_mesh(source, recipe);
        test_asset made;
        made.asset = std::make_shared<destructible>();
        made.asset->recipe = recipe;
        std::string error;
        require(fracture::build_destructible(cut, source, {}, *made.asset, error), "the cut builds: " + error);
        // The runner has no graphics device: the mesh keeps no GPU buffers.
        require(made.asset->prepare_pieces_mesh(false), "the pieces mesh loads");
        const auto key = "runtime:/tests/destruction_" + std::to_string(next_key++) + ".destructible";
        keys.push_back(key);
        made.handle = ctx.get_cached<asset_manager>().get_asset_from_instance<destructible>(key, made.asset);
        return made;
    }

    /// A physics material whose bonds take @p strength newton seconds per square meter and carry @p load_strength
    /// pascals.
    auto make_material(float strength, float load_strength = 0.0f) -> asset_handle<physics_material>
    {
        auto material = std::make_shared<physics_material>();
        material->fracture_strength = strength;
        material->load_strength = load_strength;
        const auto key = "runtime:/tests/destruction_" + std::to_string(next_key++) + ".phyrmat";
        material_keys.push_back(key);
        return ctx.get_cached<asset_manager>().get_asset_from_instance<physics_material>(key, material);
    }

    auto spawn_destructible(const std::string& name,
                            const math::vec3& position,
                            const test_asset& made,
                            destructible_anchors anchors) -> entt::handle
    {
        auto e = spawn(name, position);
        auto& comp = e.emplace<destructible_component>();
        comp.set_asset(made.handle);
        comp.set_anchors(anchors);
        comp.set_mass(100.0f);
        return e;
    }

    static auto island_count(entt::handle e) -> std::size_t
    {
        const auto& runtime = e.get<destructible_component>().get_runtime();
        return runtime ? runtime->graph.get_islands().size() : 0;
    }

    /// Where island @p i's mass centre is, in world space.
    static auto get_island_center(const destructible_runtime& runtime, std::size_t i) -> math::vec3
    {
        const auto& state = runtime.islands[i];
        destructible_frame frame;
        frame.position = state.position;
        frame.rotation = state.rotation;
        frame.scale = runtime.scale;
        return frame.to_world(runtime.graph.get_islands()[i].center_of_mass);
    }

    /// The lowest point any broken-off part's mass centre reached, in world space.
    static auto lowest_debris_height(entt::handle e) -> float
    {
        const auto& runtime = e.get<destructible_component>().get_runtime();
        float lowest = 1e9f;
        if(!runtime)
        {
            return lowest;
        }
        const auto& islands = runtime->graph.get_islands();
        for(std::size_t i = 0; i < islands.size(); ++i)
        {
            if(islands[i].anchored || i >= runtime->islands.size())
            {
                continue;
            }
            lowest = std::min(lowest, get_island_center(*runtime, i).y);
        }
        return lowest;
    }

    rtti::context& ctx;
    entt::registry& registry;
    std::unique_ptr<physics_backend> backend;
    std::vector<entt::handle> entities;
    std::vector<std::string> keys;
    std::vector<std::string> material_keys;
    std::uint32_t next_key{0};
    bool playing{false};
};

/// A wall 2 m wide, 2 m tall and 0.3 m thick standing on the ground at the origin.
auto make_wall(destruction_fixture& fx, std::uint32_t pieces = 24) -> test_asset
{
    return fx.make_asset({-1.0f, 0.0f, -0.15f}, {1.0f, 2.0f, 0.15f}, pieces);
}

/// Bricks 0.5 m long, 0.25 m tall and @p depth meters deep, cut for an object stretched by @p cut_scale: a brick's
/// faces are square to a push through the wall. The default depth is that of a 0.3 m wall.
auto make_brick_recipe(const math::vec3& cut_scale = math::vec3(1.0f), float depth = 0.3f) -> destructible_recipe
{
    destructible_recipe recipe;
    recipe.pattern = fracture_pattern::bricks;
    recipe.brick_size = {0.5f, 0.25f, depth};
    recipe.cut_scale = cut_scale;
    return recipe;
}

/// The wall of make_wall cut into bricks.
auto make_brick_wall(destruction_fixture& fx) -> test_asset
{
    return fx.make_asset({-1.0f, 0.0f, -0.15f}, {1.0f, 2.0f, 0.15f}, make_brick_recipe());
}

/// A cube stretched into a brick wall 6 m long, 2.5 m tall and 0.3 m thick, cut at that size and weighing 2.5 t, with
/// its middle at @p center, turned by @p turn and standing on its bottom row. Its bricks meet with @p friction.
auto spawn_long_brick_wall(destruction_fixture& fx,
                           const math::vec3& center,
                           const math::quat& turn = math::quat(1.0f, 0.0f, 0.0f, 0.0f),
                           float friction = physics_material{}.friction) -> entt::handle
{
    const math::vec3 size{6.0f, 2.5f, 0.3f};
    const auto wall = fx.make_asset(math::vec3(-0.5f), math::vec3(0.5f), make_brick_recipe(size));
    auto e = fx.spawn_destructible("wall", center, wall, destructible_anchors::bottom);
    e.get<transform_component>().set_scale_local(size);
    e.get<transform_component>().set_rotation_local(turn);
    auto material = fx.make_material(1000.0f);
    material.get()->friction = friction;
    auto& comp = e.get<destructible_component>();
    comp.set_mass(2500.0f);
    comp.set_material(material);
    return e;
}

void test_an_anchored_wall_stands_whole(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.begin();
    fx.step(60);
    const auto& comp = e.get<destructible_component>();
    check(comp.get_runtime() == nullptr, "an undamaged anchored wall keeps no run-time state");
    check(comp.is_intact(), "an undamaged wall is intact");
    check_near(e.get<transform_component>().get_position_global().y, 0.0f, 1e-5f, "an anchored wall does not move");
}

void test_damage_breaks_off_parts_that_fall(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    auto& comp = e.get<destructible_component>();
    comp.set_material(fx.make_material(200.0f));
    fx.begin();
    fx.step(2);
    // A blow at the top edge, up and out of the wall: what it breaks off flies clear and comes down.
    comp.apply_damage({0.0f, 1.9f, 0.0f}, 500.0f, 0.8f, {0.0f, 20.0f, -20.0f});
    fx.step(1);
    require(comp.get_runtime() != nullptr, "damage gives the wall its run-time state");
    check(!comp.is_intact(), "a hard hit breaks bonds");
    check(fx.island_count(e) > 1, "parts split off the wall");
    check(comp.get_detached_piece_count() > 0, "pieces fell away");
    const float start = fx.lowest_debris_height(e);
    fx.step(30);
    fx.step(60);
    check(fx.lowest_debris_height(e) < start - 0.2f, "the parts that broke off fall");
    check(fx.lowest_debris_height(e) > -0.3f, "the parts land on the ground instead of falling through it");
}

void test_weak_damage_breaks_nothing(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.begin();
    fx.step(2);
    auto& comp = e.get<destructible_component>();
    comp.apply_damage({0.0f, 1.0f, 0.0f}, 0.01f, 0.3f);
    fx.step(2);
    check(comp.is_intact(), "a weak hit breaks no bond");
    check_eq(fx.island_count(e), 1, "the wall stays one island");
}

void test_a_blow_without_reach_hits_the_nearest_piece(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    auto& comp = e.get<destructible_component>();
    fx.begin();
    fx.step(1);
    // On the wall's face, as a ray's hit point is.
    comp.apply_damage({0.0f, 1.8f, 0.15f}, 3000.0f, 0.0f, {0.0f, 0.0f, -60.0f});
    fx.step(1);
    check(!comp.is_intact(), "a blow with no reach breaks the bonds of the piece nearest its point");
}

/// The momentum of the parts that broke off @p e, as the last step left them.
auto get_debris_momentum(entt::handle e) -> math::vec3
{
    const auto& runtime = e.get<destructible_component>().get_runtime();
    math::vec3 momentum{0.0f};
    for(std::size_t i = 1; runtime && i < runtime->islands.size(); ++i)
    {
        momentum += runtime->get_island_mass(i) * runtime->islands[i].velocity;
    }
    return momentum;
}

void test_the_parts_pushed_through_a_thick_wall_leave_together(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    // Two layers of bricks 0.15 m deep: the push through the wall meets a front brick with a back brick behind it.
    const auto wall = fx.make_asset({-1.0f, 0.0f, -0.15f}, {1.0f, 2.0f, 0.15f}, make_brick_recipe(math::vec3(1.0f), 0.15f));
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.begin();
    fx.step(1);
    destructible_damage_request request;
    request.point = {0.25f, 1.125f, 0.15f};
    request.amount = 20000.0f;
    request.radius = 0.5f;
    request.full_radius = 0.4f;
    request.push = {0.0f, 0.0f, -60.0f};
    e.get<destructible_component>().queue_damage(request);
    fx.step(2);
    const auto& runtime = e.get<destructible_component>().get_runtime();
    require(runtime && runtime->islands.size() > 2, "the blow breaks both layers off the held wall");
    // The two bricks of the column the blow met, found where they were cut.
    int column = 0;
    int moving = 0;
    for(std::size_t i = 1; i < runtime->islands.size(); ++i)
    {
        const auto& cut = runtime->graph.get_islands()[i].center_of_mass;
        if(std::abs(cut.x - 0.25f) > 0.1f || std::abs(cut.y - 1.125f) > 0.1f)
        {
            continue;
        }
        ++column;
        moving += runtime->islands[i].velocity.z < -0.5f ? 1 : 0;
    }
    require(column == 2, "the front and the back brick the blow met break off");
    // The brick behind leaves too, so the one in front is not held back by it.
    check(moving == 2, "the front brick goes through the wall with the brick behind it");
}

void test_the_parts_a_blow_breaks_off_share_its_push(rtti::context& ctx)
{
    const math::vec3 push{0.0f, 0.0f, -60.0f};
    const auto blow = [&](float pusher_mass)
    {
        destruction_fixture fx(ctx);
        fx.spawn_ground();
        const auto wall = make_brick_wall(fx);
        auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
        fx.begin();
        fx.step(1);
        // On the middle of a brick's face: the brick goes out through the back of the wall.
        destructible_damage_request request;
        request.point = {0.25f, 1.125f, 0.15f};
        request.amount = 3000.0f;
        request.push = push;
        request.pusher_mass = pusher_mass;
        e.get<destructible_component>().queue_damage(request);
        // The parts get their bodies in the step that breaks them; the next one reads back how they move.
        fx.step(2);
        require(fx.island_count(e) > 1, "the blow breaks a part off the held wall");
        const auto& runtime = e.get<destructible_component>().get_runtime();
        float mass = 0.0f;
        for(std::size_t i = 1; i < runtime->islands.size(); ++i)
        {
            mass += runtime->get_island_mass(i);
        }
        return std::make_pair(get_debris_momentum(e), mass);
    };
    // A step of sliding on the bricks below takes up to the brick's weight for a step.
    const auto friction = [](float mass)
    {
        return mass * 9.81f * step_seconds;
    };
    const auto [momentum, mass] = blow(0.0f);
    check_near(momentum.z, push.z, friction(mass), "the parts that break off a held wall share the whole push");

    const float pusher_mass = 50.0f;
    const auto [slowed, slowed_mass] = blow(pusher_mass);
    const float shared = push.z * slowed_mass / (slowed_mass + pusher_mass);
    check_near(slowed.z, shared, friction(slowed_mass), "what pushed moves on with the parts, so they go no faster than it came");
}

void test_what_breaks_through_a_held_wall_moves_on(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_brick_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    e.get<destructible_component>().set_material(fx.make_material(1000.0f));
    // A 60 kg block thrown square at the middle of a brick.
    auto block = fx.spawn_box("block", {0.25f, 1.125f, 1.0f}, {0.2f, 0.2f, 0.2f}, rigidbody_type::dynamic, 60.0f);
    fx.begin();
    block.get<physics_component>().set_velocity({0.0f, 0.0f, -20.0f});
    fx.step(30);
    check(fx.island_count(e) > 1, "the block breaks bricks out of the wall");
    // The wall gave way, so the block went on through the hole instead of bouncing back off it.
    check(block.get<transform_component>().get_position_global().z < -0.5f, "the block moves on through the wall");
}

void test_parts_knocked_out_of_a_wall_leave_through_its_back(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    // A turned wall of rough bricks: the parts meet their neighbours with friction on every side.
    const math::vec3 center{0.0f, 1.29f, 0.0f};
    const math::quat turn = math::angleAxis(math::radians(-30.0f), math::vec3(0.0f, 1.0f, 0.0f));
    auto e = spawn_long_brick_wall(fx, center, turn, 0.7f);
    // A 60 kg ball thrown at the wall's front (its -z) from the side, about 30 degrees off square: the brick it meets
    // takes a push that leans into the bricks beside and below it.
    const math::vec3 target = center + turn * math::vec3{0.6f, 0.01f, -0.15f};
    const math::vec3 from = center + turn * math::vec3{2.4f, 0.01f, -3.5f};
    auto ball = fx.spawn("ball", from);
    auto& body = ball.emplace<physics_component>();
    body.set_body_type(rigidbody_type::dynamic);
    body.set_mass(60.0f);
    physics_sphere_shape sphere;
    sphere.radius = 0.2f;
    physics_compound_shape compound;
    compound.shape = sphere;
    body.set_shapes({compound});
    fx.begin();
    body.set_velocity(math::normalize(target - from) * 26.0f);
    fx.step(20);
    int through = 0;
    const auto& runtime = e.get<destructible_component>().get_runtime();
    for(std::size_t i = 0; runtime && i < runtime->islands.size(); ++i)
    {
        through += (math::conjugate(turn) * (fx.get_island_center(*runtime, i) - center)).z > 0.5f ? 1 : 0;
    }
    // The parts leave through the wall's back, not sideways into the bricks around them, where they would wedge.
    check(through >= 3, "the bricks the ball knocks loose fly out of the back of the wall");
}

void test_an_unanchored_object_falls_as_one(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto crate = fx.make_asset({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, 12);
    auto e = fx.spawn_destructible("crate", {0.0f, 0.6f, 0.0f}, crate, destructible_anchors::none);
    fx.begin();
    fx.step(180);
    const auto& comp = e.get<destructible_component>();
    check(comp.get_runtime() != nullptr, "an object nothing holds has run-time state from the first step");
    check(comp.is_intact(), "a gentle landing breaks nothing");
    check_eq(fx.island_count(e), 1, "it stays one island");
    check_near(e.get<transform_component>().get_position_global().y, 0.5f, 0.05f, "it falls and rests on the ground");
}

void test_a_chunked_crate_falls_whole_and_shatters(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto crate = fx.make_asset({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, 24, 3);
    require(crate.asset->chunks.size() >= 2, "the crate is cut in chunks");
    auto e = fx.spawn_destructible("crate", {0.0f, 0.6f, 0.0f}, crate, destructible_anchors::none);
    fx.begin();
    fx.step(120);
    check_near(e.get<transform_component>().get_position_global().y, 0.5f, 0.05f,
               "a whole crate rests on the ground on its chunks' hulls");
    auto& comp = e.get<destructible_component>();
    comp.shatter();
    fx.step(120);
    check(fx.island_count(e) > crate.asset->chunks.size(), "a shattered crate comes apart into its pieces");
    float widest = 0.0f;
    const auto& runtime = *comp.get_runtime();
    for(std::size_t i = 0; i < runtime.islands.size(); ++i)
    {
        const auto& island = runtime.graph.get_islands()[i];
        const math::vec3 center = runtime.islands[i].position + runtime.islands[i].rotation * island.center_of_mass;
        widest = std::max(widest, math::length(math::vec2(center.x, center.z)));
    }
    check(widest > 0.6f, "the shattered pieces fall apart, past the crate's sides");
    check(fx.lowest_debris_height(e) > -0.3f, "the pieces land on the ground");
}

void test_shatter_breaks_every_bond(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.begin();
    fx.step(1);
    auto& comp = e.get<destructible_component>();
    comp.shatter();
    fx.step(1);
    check_near(comp.get_broken_bond_fraction(), 1.0f, 1e-6f, "shatter breaks every bond");
    const auto& graph = comp.get_runtime()->graph;
    std::size_t held = 0;
    for(std::uint32_t p = 0; p < wall.asset->pieces.size(); ++p)
    {
        held += graph.is_anchored_piece(p) ? 1 : 0;
    }
    check(held > 0 && held < wall.asset->pieces.size(), "the bottom row is held");
    check_eq(fx.island_count(e), wall.asset->pieces.size() - held + 1, "the held pieces stay as one part and every other piece is a part of its own");
}

void test_debris_clears_away(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx, 12);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    auto& comp = e.get<destructible_component>();
    comp.set_debris_delay(0.25f);
    comp.set_debris_lifetime(4.0f);
    comp.set_debris_shrink_time(0.5f);
    fx.begin();
    fx.step(1);
    comp.shatter();
    fx.step(60 * 6);
    const auto& runtime = comp.get_runtime();
    require(runtime != nullptr, "the shattered wall has run-time state");
    bool all_cleared = true;
    bool all_gone = true;
    const auto& islands = runtime->graph.get_islands();
    for(std::size_t i = 0; i < islands.size(); ++i)
    {
        if(islands[i].anchored)
        {
            continue;
        }
        all_cleared = all_cleared && runtime->is_clearing(i) && !runtime->islands[i].has_body;
        all_gone = all_gone && runtime->islands[i].size <= 0.0f;
    }
    check(all_cleared, "broken-off parts that rest or grow old are cleared and lose their bodies");
    check(all_gone, "cleared parts shrink to nothing");
}

void test_a_crate_that_loses_a_corner_stays(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto crate = fx.make_asset({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, 24);
    auto e = fx.spawn_destructible("crate", {0.0f, 0.5f, 0.0f}, crate, destructible_anchors::none);
    auto& comp = e.get<destructible_component>();
    comp.set_debris_delay(0.25f);
    comp.set_debris_shrink_time(0.25f);
    fx.begin();
    fx.step(30);
    // A blow on one top corner, up and away: it breaks off little of the crate.
    comp.apply_damage({0.5f, 1.0f, 0.5f}, 600.0f, 0.0f, {40.0f, 40.0f, 40.0f});
    fx.step(60 * 5);
    const auto& runtime = comp.get_runtime();
    require(runtime != nullptr, "the crate has run-time state");
    require(!comp.is_intact(), "the blow breaks bonds of the crate");
    const auto& islands = runtime->graph.get_islands();
    check(runtime->is_live(0) && !runtime->is_clearing(0),
          "the part that keeps most of the crate is the crate itself: it rests and stays");
    bool parts_cleared = islands.size() > 1;
    for(std::size_t i = 1; i < islands.size(); ++i)
    {
        parts_cleared = parts_cleared && runtime->is_clearing(i);
    }
    check(parts_cleared, "the parts that broke off rest and clear away");
}

void test_the_debris_budget_clears_the_oldest(rtti::context& ctx)
{
    // The budget is a project setting; the runner may have none.
    const bool has_settings = ctx.has<settings>();
    if(!has_settings)
    {
        ctx.add<settings>();
    }
    auto& physics_settings = ctx.get<settings>().physics;
    const int budget = physics_settings.max_debris_bodies;
    physics_settings.max_debris_bodies = 4;
    {
        destruction_fixture fx(ctx);
        fx.spawn_ground();
        const auto wall = make_wall(fx, 20);
        auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
        auto& comp = e.get<destructible_component>();
        comp.set_debris_delay(0.0f);
        comp.set_debris_lifetime(0.0f);
        fx.begin();
        fx.step(1);
        comp.shatter();
        fx.step(2);
        const auto& runtime = comp.get_runtime();
        require(runtime != nullptr, "the shattered wall has run-time state");
        std::size_t bodies = 0;
        const auto& islands = runtime->graph.get_islands();
        for(std::size_t i = 0; i < islands.size(); ++i)
        {
            bodies += !islands[i].anchored && runtime->islands[i].has_body ? 1 : 0;
        }
        check(bodies <= 4, "no more broken-off parts hold bodies than the budget allows");
    }
    physics_settings.max_debris_bodies = budget;
    if(!has_settings)
    {
        ctx.remove<settings>();
    }
}

void test_repair_makes_the_object_whole(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.begin();
    fx.step(1);
    auto& comp = e.get<destructible_component>();
    comp.shatter();
    fx.step(30);
    comp.repair();
    fx.step(2);
    check(comp.get_runtime() == nullptr, "a repaired anchored wall drops its run-time state");
    check(comp.is_intact(), "a repaired wall is intact");
    comp.apply_damage({0.0f, 1.6f, 0.0f}, 2000.0f, 0.8f);
    fx.step(1);
    check(fx.island_count(e) > 1, "a repaired wall breaks again");
}

void test_an_explosion_breaks_the_wall_at_once(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.begin();
    fx.step(1);
    destruction::explode(ctx, fx.registry, *fx.backend, {0.0f, 1.5f, 1.0f}, 1.0f, 1.0f, 5000.0f, everything);
    check(fx.island_count(e) > 1, "an explosion splits the wall before the next step");
    const auto distant = fx.spawn_destructible("far wall", {20.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    fx.step(1);
    destruction::explode(ctx, fx.registry, *fx.backend, {0.0f, 1.5f, 1.0f}, 1.0f, 1.0f, 5000.0f, everything);
    check(distant.get<destructible_component>().is_intact(), "an explosion out of reach breaks nothing");
}

void test_an_explosion_throws_what_it_breaks_off(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    auto e = spawn_long_brick_wall(fx, {0.0f, 1.25f, 0.0f});
    fx.begin();
    fx.step(1);
    // As physics_system::explode does: the blast pushes the bodies it reaches, then breaks the wall.
    const math::vec3 center{0.0f, 0.5f, 0.75f};
    fx.backend->explode(center, 1.6f, 0.0f, 1600.0f, everything);
    destruction::explode(ctx, fx.registry, *fx.backend, center, 1.6f, 0.0f, 1600.0f, everything);
    require(fx.island_count(e) > 1, "the blast breaks bricks off the wall");
    fx.step(30);
    // Half a second on, the bricks the blast faced square lie out behind the wall.
    const auto& runtime = e.get<destructible_component>().get_runtime();
    std::size_t thrown = 0;
    for(std::size_t i = 1; i < runtime->islands.size(); ++i)
    {
        thrown += fx.get_island_center(*runtime, i).z < -1.0f ? 1 : 0;
    }
    check(thrown >= 4, "the blast throws the bricks it breaks off out of the wall");
}

void test_an_explosion_is_never_lost_to_waiting_damage(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    auto e = spawn_long_brick_wall(fx, {0.0f, 1.25f, 0.0f});
    fx.begin();
    fx.step(1);
    // The damage queue's cap of stronger blows on the wall's far top corner, waiting for the step.
    auto& comp = e.get<destructible_component>();
    for(int i = 0; i < 256; ++i)
    {
        comp.apply_damage({-2.9f, 2.45f, 0.0f}, 2000.0f, 0.0f, math::vec3(0.0f));
    }
    const math::vec3 center{2.0f, 0.5f, 0.75f};
    fx.backend->explode(center, 1.6f, 0.0f, 1600.0f, everything);
    destruction::explode(ctx, fx.registry, *fx.backend, center, 1.6f, 0.0f, 1600.0f, everything);
    const auto& runtime = comp.get_runtime();
    require(runtime != nullptr, "the damage breaks the wall");
    int near_blast = 0;
    for(std::size_t i = 1; i < runtime->islands.size(); ++i)
    {
        near_blast += fx.get_island_center(*runtime, i).x > 0.5f ? 1 : 0;
    }
    check(near_blast > 0, "the blast breaks bricks off however much damage waits on the wall");
}

/// Whether @p point, in the object's own space, lies within @p piece's bounds, a little widened.
auto is_on_piece(const destructible& asset, int piece, const math::vec3& point) -> bool
{
    if(piece < 0 || std::size_t(piece) >= asset.pieces.size())
    {
        return false;
    }
    const auto& item = asset.pieces[std::size_t(piece)];
    const math::vec3 margin(1e-3f);
    return math::all(math::greaterThanEqual(point, item.bounds_min - margin)) &&
           math::all(math::lessThanEqual(point, item.bounds_max + margin));
}

void test_rays_on_a_whole_object_name_the_piece_hit(rtti::context& ctx)
{
    for(const float width : {1.0f, 3.0f})
    {
        destruction_fixture fx(ctx);
        fx.spawn_ground();
        const auto wall = make_wall(fx);
        // Width 1 uses the compound the compile made; a stretched wall makes its own.
        auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
        e.get<transform_component>().set_scale_global({width, 1.0f, 1.0f});
        fx.begin();
        fx.step(1);
        bool all_named = true;
        std::vector<int> parts;
        for(const float x : {-0.8f, -0.3f, 0.2f, 0.7f})
        {
            for(const float y : {0.3f, 1.0f, 1.7f})
            {
                const auto hit = fx.backend->ray_cast({x * width, y, 2.0f}, {0.0f, 0.0f, -1.0f}, 5.0f, everything, false);
                const math::vec3 local = hit ? hit->point / math::vec3(width, 1.0f, 1.0f) : math::vec3(0.0f);
                all_named = all_named && hit && hit->entity == e.entity() && is_on_piece(*wall.asset, hit->part, local);
                parts.push_back(hit ? hit->part : -1);
            }
        }
        std::sort(parts.begin(), parts.end());
        const auto distinct = std::unique(parts.begin(), parts.end()) - parts.begin();
        check(all_named, "a ray on a whole wall names the piece it hit, at width " + std::to_string(width));
        check(distinct > 3, "rays across a whole wall hit different pieces, at width " + std::to_string(width));
    }
}

void test_an_explosion_is_full_within_its_radius(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    const auto wall = make_wall(fx);
    const auto& asset = *wall.asset;
    const float strength = 1000.0f;
    // Bonds out to 1 m take all of an impulse per area a little above their strength, and break.
    destruction_graph full;
    full.reset(asset, strength, false, {});
    destruction_damage damage;
    damage.point = {0.0f, 1.0f, 0.0f};
    damage.amount = strength * 1.05f;
    damage.radius = 2.0f;
    damage.full_radius = 1.0f;
    damage.per_area = true;
    full.apply_damage(asset, damage);
    // Without a full radius the same damage fades from the point, and bonds half a meter out keep standing.
    destruction_graph fading;
    fading.reset(asset, strength, false, {});
    damage.full_radius = 0.0f;
    fading.apply_damage(asset, damage);
    std::uint32_t near_bonds = 0;
    std::uint32_t near_broken_full = 0;
    std::uint32_t near_broken_fading = 0;
    for(std::uint32_t b = 0; b < asset.bonds.size(); ++b)
    {
        const float distance = math::length(asset.bonds[b].centroid - damage.point);
        if(distance < 0.5f || distance > 0.95f)
        {
            continue;
        }
        ++near_bonds;
        near_broken_full += full.get_bond_health(b) <= 0.0f ? 1 : 0;
        near_broken_fading += fading.get_bond_health(b) <= 0.0f ? 1 : 0;
    }
    require(near_bonds > 0, "the wall has bonds between half a meter and a meter from the point");
    check_eq(near_broken_full, near_bonds, "within the full radius every bond takes all the damage");
    check_eq(near_broken_fading, 0u, "without one, the damage fades and those bonds hold");
}

void test_damage_reaches_in_meters_at_scale(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    const auto wall = make_wall(fx);
    const auto& asset = *wall.asset;
    const float strength = 1000.0f;
    destruction_damage damage;
    damage.amount = strength * 10.0f;
    damage.radius = 1.0f;
    damage.per_area = true;
    // The wall squashed to a tenth of its depth: half a meter in front of it is five of its own units away.
    damage.scale = {1.0f, 1.0f, 0.1f};
    damage.point = {0.0f, 1.0f, (asset.bounds_max.z * 0.1f + 0.5f) / 0.1f};
    destruction_graph thin;
    thin.reset(asset, strength, false, {});
    thin.apply_damage(asset, damage);
    check(thin.get_broken_bond_count() > 0, "a blast half a meter in front of a thin wall reaches it");

    damage.scale = math::vec3(1.0f);
    destruction_graph unscaled;
    unscaled.reset(asset, strength, false, {});
    unscaled.apply_damage(asset, damage);
    check_eq(unscaled.get_broken_bond_count(), 0u, "the same point five meters in front of a full wall is out of reach");
}

void test_a_bond_measures_its_face_at_scale(rtti::context& ctx)
{
    destructible_bond bond;
    bond.area = 2.0f;
    bond.normal = {1.0f, 0.0f, 0.0f};
    const math::vec3 scale{3.0f, 2.0f, 0.5f};
    check_near(bond.get_area_at(scale), 2.0f * 2.0f * 0.5f, 1e-5f, "a face across x grows with y and z alone");
    bond.normal = {0.0f, 1.0f, 0.0f};
    check_near(bond.get_area_at(scale), 2.0f * 3.0f * 0.5f, 1e-5f, "a face across y grows with x and z alone");
    bond.normal = {0.0f, 0.0f, 1.0f};
    check_near(bond.get_area_at(math::vec3(2.0f)), 2.0f * 4.0f, 1e-5f, "a uniform scale grows a face by its square");

    destruction_fixture fx(ctx);
    const auto wall = make_wall(fx);
    std::size_t unit_normals = 0;
    for(const auto& item : wall.asset->bonds)
    {
        unit_normals += std::abs(math::length(item.normal) - 1.0f) < 1e-3f ? 1 : 0;
    }
    check_eq(unit_normals, wall.asset->bonds.size(), "every bond the cut makes keeps its face's normal");
}

void test_a_hit_reaches_about_a_piece_at_scale(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    const auto wall = make_wall(fx);
    const auto& asset = *wall.asset;
    const float piece = std::cbrt(asset.get_total_volume() / float(asset.pieces.size()));
    check_near(asset.get_piece_size(math::vec3(2.0f)), piece * 2.0f, 1e-4f, "a uniform scale grows a piece's size with it");
    // The wall stretched to three times its width: its pieces grow by the cube root of that, not threefold.
    check_near(asset.get_piece_size({3.0f, 1.0f, 1.0f}),
               piece * std::cbrt(3.0f),
               1e-4f,
               "a stretched object's pieces grow by their volume");
}

void test_reaching_damage_finds_parts_where_they_are(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    const auto wall = make_wall(fx);
    const auto& asset = *wall.asset;
    const float strength = 1000.0f;
    // The left half of the wall breaks off as a part of its own.
    const auto make_split_graph = [&](destruction_graph& graph)
    {
        graph.reset(asset, strength, false, {});
        std::vector<std::uint32_t> cut;
        for(std::uint32_t b = 0; b < asset.bonds.size(); ++b)
        {
            const bool is_left_a = asset.pieces[asset.bonds[b].a].center_of_mass.x < 0.0f;
            const bool is_left_b = asset.pieces[asset.bonds[b].b].center_of_mass.x < 0.0f;
            if(is_left_a != is_left_b)
            {
                cut.push_back(b);
            }
        }
        graph.break_bonds(asset, cut);
        graph.split(asset);
    };
    destruction_damage damage;
    damage.point = {-0.5f, 1.0f, 0.0f};
    damage.amount = strength * 10.0f;
    damage.radius = 0.6f;
    damage.per_area = true;

    destruction_graph in_place;
    make_split_graph(in_place);
    require(in_place.get_islands().size() == 2, "the wall splits into two parts");
    const auto broken_before = in_place.get_broken_bond_count();
    in_place.apply_damage(asset, damage);
    check(in_place.get_broken_bond_count() > broken_before, "a blast on a part where it stands breaks it");

    // Both parts moved far from the point: in their own space the blast lands nowhere near them.
    destruction_graph moved;
    make_split_graph(moved);
    const std::vector<math::vec3> far_points(moved.get_islands().size(), math::vec3(100.0f, 0.0f, 0.0f));
    damage.island_points = &far_points;
    const auto moved_before = moved.get_broken_bond_count();
    moved.apply_damage(asset, damage);
    check_eq(moved.get_broken_bond_count(), moved_before, "a blast far from every part where it is now breaks nothing");
}

void test_an_impact_breaks_a_weak_slab(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto slab = fx.make_asset({-1.0f, 0.0f, -1.0f}, {1.0f, 0.2f, 1.0f}, 16);
    auto e = fx.spawn_destructible("slab", {0.0f, 1.0f, 0.0f}, slab, destructible_anchors::none);
    auto& comp = e.get<destructible_component>();
    comp.set_material(fx.make_material(1.0f));
    fx.begin();
    fx.step(90);
    fx.spawn_box("rock", {0.0f, 6.0f, 0.0f}, {0.4f, 0.4f, 0.4f}, rigidbody_type::dynamic, 200.0f);
    fx.step(90);
    check(!comp.is_intact(), "a heavy rock falling on a weak slab breaks it");
}

/// Parts of a column 4 m tall of the given Load Strength, a second after a hit near its top.
auto count_column_parts(rtti::context& ctx, float load_strength) -> std::pair<std::size_t, std::size_t>
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto column = fx.make_asset({-0.2f, 0.0f, -0.2f}, {0.2f, 4.0f, 0.2f}, 16);
    auto e = fx.spawn_destructible("column", {0.0f, 0.0f, 0.0f}, column, destructible_anchors::bottom);
    auto& comp = e.get<destructible_component>();
    comp.set_material(fx.make_material(1000.0f, load_strength));
    fx.begin();
    fx.step(1);
    comp.apply_damage({0.0f, 3.8f, 0.0f}, 1000.0f, 0.8f);
    fx.step(1);
    const auto after_hit = fx.island_count(e);
    fx.step(60);
    return {after_hit, fx.island_count(e)};
}

void test_an_overloaded_column_comes_down(rtti::context& ctx)
{
    const auto [hit_strong, later_strong] = count_column_parts(ctx, 0.0f);
    check(hit_strong > 1, "the hit breaks the top of the column");
    check_eq(later_strong, hit_strong, "a column that carries any weight keeps standing after the hit");
    // The column weighs about 1000 N over a cross-section of 0.16 square meters.
    const auto [hit_weak, later_weak] = count_column_parts(ctx, 50.0f);
    check(later_weak >= hit_weak, "the parts of a weak column only come apart further");
    check(later_weak > later_strong + 2, "a column that cannot carry its own weight comes down after the hit");
}

void test_load_flows_to_the_held_pieces(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    const auto beam = fx.make_asset({-2.0f, 0.0f, -0.2f}, {2.0f, 0.4f, 0.2f}, 16);
    const auto& asset = *beam.asset;
    std::vector<std::uint8_t> held(asset.pieces.size(), 0);
    for(std::uint32_t p = 0; p < asset.pieces.size(); ++p)
    {
        held[p] = asset.pieces[p].bounds_min.x < -1.7f ? 1 : 0;
    }
    destruction_graph graph;
    graph.reset(asset, 1000.0f, true, held);
    const std::vector<float> weights(asset.pieces.size(), 100.0f);
    check(graph.find_overloaded_bonds(asset, weights, math::vec3(1.0f), 0.0f).empty(), "a Load Strength of 0 carries any weight");
    check(graph.find_overloaded_bonds(asset, weights, math::vec3(1.0f), 1e9f).empty(), "a strong beam carries its weight");
    const auto overloaded = graph.find_overloaded_bonds(asset, weights, math::vec3(1.0f), 2000.0f);
    require(!overloaded.empty(), "a weak beam held at one end is overloaded");
    float mean_x = 0.0f;
    for(const auto bond : overloaded)
    {
        mean_x += asset.bonds[bond].centroid.x / float(overloaded.size());
    }
    check(mean_x < 0.0f, "the bonds nearest the held end carry the most");
    check(graph.break_bonds(asset, overloaded), "the overloaded bonds break");
    check(!graph.split(asset).empty(), "the beam comes apart where it was overloaded");
}

void test_a_broken_object_draws_its_pieces(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    auto& model_comp = e.emplace<model_component>();
    fx.begin();
    fx.step(1);
    check(!model_comp.has_pose_override(), "a whole wall draws its model");
    e.get<destructible_component>().shatter();
    fx.step(1);
    check(model_comp.has_pose_override(), "a broken wall draws its pieces");
    const auto& drawn = model_comp.get_drawn_model();
    check(drawn.get_lods_count() == 1 && drawn.get_lod(0), "the pieces are drawn from one mesh");
    check(drawn.get_shared_materials().size() == wall.asset->interior_slot + 1,
          "the pieces have the model's material slots and one for the faces the cut opened");
    fx.end();
    check(!model_comp.has_pose_override(), "play end draws the model again");
}

/// The navigation source of @p e, with how many triangles its pieces give.
auto gather_destructible_nav(entt::handle e, std::size_t& triangles) -> std::vector<nav_source>
{
    std::vector<nav_source> sources;
    nav_gather_settings settings;
    settings.wait_for_assets = true;
    (void)gather_nav_sources(e, settings, sources);
    nav_triangles out;
    if(!sources.empty())
    {
        extract_nav_triangles(sources, sources.front().bounds, out);
    }
    triangles = out.indices.size() / 3;
    return sources;
}

void test_navigation_reads_the_standing_pieces(rtti::context& ctx)
{
    destruction_fixture fx(ctx);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    std::size_t whole_triangles = 0;
    const auto whole = gather_destructible_nav(e, whole_triangles);
    require(whole.size() == 1 && whole.front().kind == nav_source_kind::destructible,
            "a held destructible is one navigation source");
    check_eq(whole.front().destructible_pieces->pieces.size(), wall.asset->pieces.size(), "a whole object gives every piece");
    check(whole_triangles > 0, "the pieces give triangles");
    fx.begin();
    fx.step(1);
    e.get<destructible_component>().shatter();
    fx.step(1);
    std::size_t broken_triangles = 0;
    const auto broken = gather_destructible_nav(e, broken_triangles);
    require(broken.size() == 1, "a broken object still gives its held part");
    check(broken.front().destructible_pieces->pieces.size() < wall.asset->pieces.size(),
          "a broken object gives only the pieces still held");
    check(broken.front().hash != whole.front().hash, "the source changes when pieces leave, so its tiles rebuild");
    check(broken_triangles < whole_triangles, "fewer pieces give fewer triangles");
    auto crate = fx.spawn_destructible("crate", {5.0f, 1.0f, 0.0f}, wall, destructible_anchors::none);
    std::size_t crate_triangles = 0;
    check(gather_destructible_nav(crate, crate_triangles).empty(), "an object nothing holds is left out, as dynamic bodies are");
}

void test_bullet_keeps_destructibles_whole(rtti::context& ctx)
{
    destruction_fixture fx(ctx, physics_backend_type::bullet);
    fx.spawn_ground();
    const auto wall = make_wall(fx);
    auto e = fx.spawn_destructible("wall", {0.0f, 0.0f, 0.0f}, wall, destructible_anchors::bottom);
    auto ball = fx.spawn_box("ball", {0.0f, 4.0f, 0.0f}, {0.2f, 0.2f, 0.2f}, rigidbody_type::dynamic, 1.0f);
    fx.begin();
    fx.step(240);
    check(ball.get<transform_component>().get_position_global().y > 1.9f, "a box dropped on the wall rests on top of it");
    check(e.get<destructible_component>().is_intact(), "Bullet never breaks a destructible");
    destruction::explode(ctx, fx.registry, *fx.backend, {0.0f, 1.5f, 1.0f}, 1.0f, 1.0f, 5000.0f, everything);
    e.get<destructible_component>().shatter();
    fx.step(2);
    const auto& comp = e.get<destructible_component>();
    check(comp.is_intact() && comp.get_runtime() == nullptr, "on Bullet an explosion and a shatter leave the wall whole");
}

void run_destruction_runtime_suite(rtti::context& ctx)
{
    RUN_CASE(test_an_anchored_wall_stands_whole(ctx));
    RUN_CASE(test_damage_breaks_off_parts_that_fall(ctx));
    RUN_CASE(test_weak_damage_breaks_nothing(ctx));
    RUN_CASE(test_a_blow_without_reach_hits_the_nearest_piece(ctx));
    RUN_CASE(test_the_parts_pushed_through_a_thick_wall_leave_together(ctx));
    RUN_CASE(test_the_parts_a_blow_breaks_off_share_its_push(ctx));
    RUN_CASE(test_what_breaks_through_a_held_wall_moves_on(ctx));
    RUN_CASE(test_parts_knocked_out_of_a_wall_leave_through_its_back(ctx));
    RUN_CASE(test_an_unanchored_object_falls_as_one(ctx));
    RUN_CASE(test_shatter_breaks_every_bond(ctx));
    RUN_CASE(test_a_chunked_crate_falls_whole_and_shatters(ctx));
    RUN_CASE(test_debris_clears_away(ctx));
    RUN_CASE(test_a_crate_that_loses_a_corner_stays(ctx));
    RUN_CASE(test_the_debris_budget_clears_the_oldest(ctx));
    RUN_CASE(test_repair_makes_the_object_whole(ctx));
    RUN_CASE(test_an_explosion_breaks_the_wall_at_once(ctx));
    RUN_CASE(test_an_explosion_throws_what_it_breaks_off(ctx));
    RUN_CASE(test_an_explosion_is_never_lost_to_waiting_damage(ctx));
    RUN_CASE(test_rays_on_a_whole_object_name_the_piece_hit(ctx));
    RUN_CASE(test_an_explosion_is_full_within_its_radius(ctx));
    RUN_CASE(test_reaching_damage_finds_parts_where_they_are(ctx));
    RUN_CASE(test_damage_reaches_in_meters_at_scale(ctx));
    RUN_CASE(test_a_bond_measures_its_face_at_scale(ctx));
    RUN_CASE(test_a_hit_reaches_about_a_piece_at_scale(ctx));
    RUN_CASE(test_an_impact_breaks_a_weak_slab(ctx));
    RUN_CASE(test_an_overloaded_column_comes_down(ctx));
    RUN_CASE(test_load_flows_to_the_held_pieces(ctx));
    RUN_CASE(test_a_broken_object_draws_its_pieces(ctx));
    RUN_CASE(test_navigation_reads_the_standing_pieces(ctx));
    RUN_CASE(test_bullet_keeps_destructibles_whole(ctx));
}

} // namespace

REGISTER_TEST_SUITE("destruction runtime", run_destruction_runtime_suite)
