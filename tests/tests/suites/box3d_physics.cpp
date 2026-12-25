/*
 * Smoke suite for the Box3D physics backend.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite box3d
 *
 * The runner is headless but owns the real ecs scene, so the backend is driven exactly the
 * way physics_system drives it: on_play_begin, fixed steps of sync / simulate / sync /
 * dispatch, on_play_end. Every test builds a small scene, plays it and tears it down, and
 * only looks at what reaches the ECS: transforms, cached velocities, query results and the
 * character controller state.
 */

#include "../tests.h"
#include "contact_recorder.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/events.h>
#include <engine/ecs/components/layer_component.h>
#include <engine/layers/layer_mask.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/ecs/systems/kinematic_steps.h>
#include <engine/physics/ecs/systems/physics_system.h>
#include <engine/physics/physics_types.h>
#include <engine/physics/surface_material.h>
#include <engine/rendering/mesh.h>
#include <engine/settings/settings.h>
#include <graphics/vertex_decl.h>

#include <base/basetypes.hpp>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{
constexpr float step_seconds = 1.0f / 60.0f;
/// Four seconds: enough for anything dropped from three meters to land and go quiet.
constexpr int settle_steps = 240;
constexpr float settle_tolerance = 0.05f;
constexpr int everything = static_cast<int>(layer_reserved::everything_layer);

/**
 * @brief A played scene on the shared game registry.
 *
 * The runner never initialises physics_system, so its component hooks find no backend;
 * the fixture forwards creation to the backend itself when a body is added mid-play.
 */
struct sim_fixture
{
    explicit sim_fixture(rtti::context& c)
        : ctx(c)
        , registry(*c.get_cached<ecs>().get_scene().registry)
    {
        backend = create_physics_backend();
        backend->init();
    }

    ~sim_fixture()
    {
        end();
        for(auto& e : entities)
        {
            if(e)
            {
                scene::destroy_entity(e);
            }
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
            backend->on_play_end(ctx);
            playing = false;
        }
    }

    void step(int count = 1, float seconds = step_seconds)
    {
        const delta_t dt(seconds);
        for(int i = 0; i < count; ++i)
        {
            backend->sync_to_physics(ctx, dt);
            backend->simulate(dt);
            backend->sync_from_physics(ctx);
            backend->dispatch_contacts(ctx);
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

    auto add_body(entt::handle e, rigidbody_type type, const physics_compound_shape::shape_t& shape, float mass = 1.0f)
        -> physics_component&
    {
        auto& comp = e.emplace<physics_component>();
        comp.set_body_type(type);
        comp.set_mass(mass);
        comp.set_is_using_gravity(true);
        physics_compound_shape compound;
        compound.shape = shape;
        comp.set_shapes({compound});
        if(playing)
        {
            backend->on_create_component(registry, e.entity());
        }
        return comp;
    }

    auto spawn_box(const std::string& name,
                   const math::vec3& position,
                   const math::vec3& extends,
                   rigidbody_type type,
                   float mass = 1.0f) -> entt::handle
    {
        auto e = spawn(name, position);
        physics_box_shape box;
        box.extends = extends;
        add_body(e, type, box, mass);
        return e;
    }

    auto spawn_ground() -> entt::handle
    {
        return spawn_box("ground", {0.0f, -0.5f, 0.0f}, {40.0f, 1.0f, 40.0f}, rigidbody_type::static_body);
    }

    auto spawn_character(const std::string& name, const math::vec3& position) -> entt::handle
    {
        auto e = spawn(name, position);
        auto& cc = e.emplace<character_controller_component>();
        cc.set_radius(0.5f);
        cc.set_height(2.0f);
        if(playing)
        {
            backend->on_create_cc_component(registry, e.entity());
        }
        return e;
    }

    void forget(entt::handle e)
    {
        for(auto& entry : entities)
        {
            if(entry == e)
            {
                entry = {};
            }
        }
    }

    auto position_of(entt::handle e) -> math::vec3
    {
        return e.get<transform_component>().get_position_global();
    }

    rtti::context& ctx;
    entt::registry& registry;
    std::unique_ptr<physics_backend> backend;
    std::vector<entt::handle> entities;
    bool playing{false};
};

void test_dynamic_bodies_settle(rtti::context& ctx)
{
    std::printf("test_dynamic_bodies_settle\n");
    sim_fixture fx(ctx);
    auto ground = fx.spawn_ground();
    auto box = fx.spawn_box("box", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);

    auto sphere = fx.spawn("sphere", {3.0f, 3.0f, 0.0f});
    physics_sphere_shape sphere_shape;
    sphere_shape.radius = 0.5f;
    fx.add_body(sphere, rigidbody_type::dynamic, sphere_shape);

    auto capsule = fx.spawn("capsule", {6.0f, 3.0f, 0.0f});
    physics_capsule_shape capsule_shape;
    capsule_shape.radius = 0.25f;
    capsule_shape.length = 0.5f;
    fx.add_body(capsule, rigidbody_type::dynamic, capsule_shape);

    auto cylinder = fx.spawn("cylinder", {9.0f, 3.0f, 0.0f});
    physics_cylinder_shape cylinder_shape;
    cylinder_shape.radius = 0.5f;
    cylinder_shape.length = 1.0f;
    fx.add_body(cylinder, rigidbody_type::dynamic, cylinder_shape);

    fx.begin();
    fx.step(settle_steps);

    check_near(fx.position_of(box).y, 0.5f, settle_tolerance, "a box comes to rest on the ground");
    check_near(fx.position_of(sphere).y, 0.5f, settle_tolerance, "a sphere comes to rest on the ground");
    check_near(fx.position_of(capsule).y, 0.5f, settle_tolerance, "a capsule comes to rest on the ground");
    check_near(fx.position_of(cylinder).y, 0.5f, settle_tolerance, "a cylinder comes to rest on the ground");
    check_near(fx.position_of(ground).y, -0.5f, 1e-4f, "the static ground does not move");

    const auto& box_comp = box.get<physics_component>();
    check(math::length(box_comp.get_velocity()) < 0.05f, "the cached velocity of a resting box is quiet");
}

void test_gravity_and_constraints(rtti::context& ctx)
{
    std::printf("test_gravity_and_constraints\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();

    auto floating = fx.spawn_box("floating", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    floating.get<physics_component>().set_is_using_gravity(false);

    auto frozen = fx.spawn_box("frozen", {3.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    frozen.get<physics_component>().set_freeze_position(math::bvec3{false, true, false});

    fx.begin();
    fx.step(120);

    check_near(fx.position_of(floating).y, 3.0f, 0.01f, "a body without gravity stays put");
    check_near(fx.position_of(frozen).y, 3.0f, 0.01f, "a frozen y axis holds against gravity");

    // Toggling gravity at runtime goes through the dirty flags like any inspector edit.
    floating.get<physics_component>().set_is_using_gravity(true);
    fx.step(settle_steps);
    check_near(fx.position_of(floating).y, 0.5f, settle_tolerance, "enabling gravity mid-play drops the body");
}

void test_scale_is_baked_into_shapes(rtti::context& ctx)
{
    std::printf("test_scale_is_baked_into_shapes\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto big = fx.spawn_box("big", {0.0f, 4.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    big.get<transform_component>().set_scale_global(math::vec3{2.0f, 2.0f, 2.0f});

    fx.begin();
    fx.step(settle_steps);
    check_near(fx.position_of(big).y, 1.0f, settle_tolerance, "entity scale is applied to the collision shape");

    // Rescaling mid-play rebuilds the shapes.
    big.get<transform_component>().set_scale_global(math::vec3{1.0f, 1.0f, 1.0f});
    fx.step(settle_steps);
    check_near(fx.position_of(big).y, 0.5f, settle_tolerance, "a scale change mid-play rebuilds the shape");
}

/// A mesh made by @p create (system memory only), registered under @p name for mesh shapes to read.
auto make_test_mesh(const std::string& name, const std::function<bool(mesh&)>& create) -> asset_handle<mesh>
{
    auto made = std::make_shared<mesh>();
    if(!create(*made))
    {
        return {};
    }
    auto& am = engine::context().get_cached<asset_manager>();
    const std::string key = "engine:/embedded/box3d_physics_test/" + name;
    am.unload_asset<mesh>(key);
    return am.get_asset_from_instance<mesh>(key, made);
}

/// A convex mesh shape whose full hull would be too large for Box3D (more than 128 faces) gets a smaller hull of
/// the points that reach farthest instead of no shape; one that fits keeps its exact hull; points that enclose no
/// volume make no shape.
void test_convex_mesh_shapes(rtti::context& ctx)
{
    std::printf("test_convex_mesh_shapes\n");
    const auto& layout = gfx::mesh_vertex::get_layout();
    const auto sphere = make_test_mesh("sphere", [&](mesh& m) { return m.create_sphere(layout, 0.5f, 24, 24, false); });
    const auto cube = make_test_mesh("cube", [&](mesh& m) { return m.create_cube(layout, 1.0f, 1.0f, 1.0f, 1, 1, 1, false); });
    const auto plane = make_test_mesh("plane", [&](mesh& m) { return m.create_plane(layout, 1.0f, 1.0f, 1, 1, false); });
    require(sphere && cube && plane, "the test meshes are made");

    sim_fixture fx(ctx);
    fx.spawn_ground();
    const auto add_convex = [&](const std::string& name, const math::vec3& position, const asset_handle<mesh>& shape_mesh)
    {
        auto e = fx.spawn(name, position);
        physics_mesh_shape shape;
        shape.mesh_asset = shape_mesh;
        shape.collision_type = mesh_collision_type::convex;
        fx.add_body(e, rigidbody_type::dynamic, shape);
        return e;
    };
    auto ball = add_convex("ball", {0.0f, 3.0f, 0.0f}, sphere);
    auto block = add_convex("block", {4.0f, 3.0f, 0.0f}, cube);
    auto sheet = add_convex("sheet", {-4.0f, 3.0f, 0.0f}, plane);

    fx.begin();
    fx.step(settle_steps);
    const float ball_height = fx.position_of(ball).y;
    check(ball_height > 0.42f && ball_height < 0.51f,
          "a detailed sphere's convex hull rests on the ground at about its radius");
    const auto hit = fx.backend->ray_cast({0.0f, 3.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 5.0f, everything, false);
    check(hit && hit->entity == ball.entity(), "a ray down hits the sphere's hull");
    check_near(fx.position_of(block).y, 0.5f, settle_tolerance, "a hull within the limits keeps every point");
    check(fx.position_of(sheet).y < -2.0f, "points that enclose no volume make no shape");
}

/// A thin convex mesh collides however small it is, and one far too thin for its length is refused at once.
void test_thin_convex_meshes(rtti::context& ctx)
{
    std::printf("test_thin_convex_meshes\n");
    struct plate
    {
        const char* name;
        float side;
        float thickness;
        float scale;
        bool collides;
    };
    const plate plates[] = {
        {"a coin", 0.03f, 0.002f, 1.0f, true},
        {"a pane of glass", 1.0f, 0.003f, 1.0f, true},
        {"a crate in small units", 0.01f, 0.004f, 100.0f, true},
        {"a thin floor", 10.0f, 0.02f, 1.0f, true},
        {"a sheet of 10 m", 10.0f, 0.00007f, 1.0f, false},
    };
    const auto& layout = gfx::mesh_vertex::get_layout();
    sim_fixture fx(ctx);
    fx.spawn_box("ground", {0.0f, -0.5f, 0.0f}, {200.0f, 1.0f, 40.0f}, rigidbody_type::static_body);
    std::vector<entt::handle> bodies;
    for(size_t i = 0; i < std::size(plates); ++i)
    {
        const plate& p = plates[i];
        physics_mesh_shape shape;
        shape.mesh_asset = make_test_mesh("plate" + std::to_string(i),
                                          [&](mesh& m)
                                          {
                                              // The cube's depth lies along y.
                                              return m.create_cube(layout, p.side, p.side, p.thickness, 1, 1, 1, false);
                                          });
        shape.collision_type = mesh_collision_type::convex;
        require(bool(shape.mesh_asset), "the plate's mesh is made");
        auto body = fx.spawn(p.name, {float(i) * 15.0f, 1.0f, 0.0f});
        body.get<transform_component>().set_scale_global(math::vec3{p.scale});
        // An interpolated body's transform follows every move, however small.
        fx.add_body(body, rigidbody_type::dynamic, shape).set_interpolate(true);
        bodies.push_back(body);
    }
    fx.begin();
    fx.step(settle_steps);
    for(size_t i = 0; i < bodies.size(); ++i)
    {
        const plate& p = plates[i];
        const float height = fx.position_of(bodies[i]).y;
        if(p.collides)
        {
            check_near(height, p.thickness * p.scale * 0.5f, 0.002f, std::string(p.name) + " rests on the ground");
        }
        else
        {
            check(height < -2.0f, std::string(p.name) + " is too flat to collide");
        }
    }
}

/// A cylinder far thinner than it is long or wide keeps a thickness the physics can hold.
void test_thin_cylinders(rtti::context& ctx)
{
    std::printf("test_thin_cylinders\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    physics_cylinder_shape wire;
    wire.radius = 0.001f;
    wire.length = 20.0f;
    wire.rotation = {90.0f, 0.0f, 0.0f};
    physics_cylinder_shape disc;
    disc.radius = 8.0f;
    disc.length = 0.001f;
    std::vector<entt::handle> bodies;
    for(const auto& shape : {wire, disc})
    {
        auto body = fx.spawn("thin", {-10.0f + float(bodies.size()) * 20.0f, 0.5f, 0.0f});
        fx.add_body(body, rigidbody_type::dynamic, shape).set_interpolate(true);
        bodies.push_back(body);
    }
    fx.begin();
    fx.step(settle_steps);
    check_near(fx.position_of(bodies[0]).y, 0.012f, 0.008f, "a wire of 20 m lies on the ground");
    check_near(fx.position_of(bodies[1]).y, 0.010f, 0.008f, "and so does a disc of 16 m");
}

void test_sensors_have_no_response(rtti::context& ctx)
{
    std::printf("test_sensors_have_no_response\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto sensor = fx.spawn_box("sensor", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    sensor.get<physics_component>().set_is_sensor(true);

    fx.begin();
    fx.step(settle_steps);
    check(fx.position_of(sensor).y < -2.0f, "a sensor body falls straight through the ground");
}

void test_queries(rtti::context& ctx)
{
    std::printf("test_queries\n");
    sim_fixture fx(ctx);
    auto ground = fx.spawn_ground();
    auto box = fx.spawn_box("box", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto trigger = fx.spawn_box("trigger", {5.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::static_body);
    trigger.get<physics_component>().set_is_sensor(true);

    fx.begin();
    fx.step(settle_steps);

    const math::vec3 down{0.0f, -1.0f, 0.0f};

    auto hit = fx.backend->ray_cast({0.0f, 5.0f, 0.0f}, down, 10.0f, everything, false);
    check(static_cast<bool>(hit), "a ray straight down hits something");
    if(hit)
    {
        check(hit->entity == box.entity(), "the closest hit is the box, not the ground under it");
        check_near(hit->point.y, 1.0f, 0.02f, "the hit point is on the top face of the box");
        check_near(hit->distance, 4.0f, 0.02f, "the hit distance is measured from the ray origin");
        check(hit->normal.y > 0.99f, "the hit normal points up");
    }

    auto all = fx.backend->ray_cast_all({0.0f, 5.0f, 0.0f}, down, 10.0f, everything, false);
    check(all.size() == 2, "ray_cast_all sees the box and the ground");
    if(all.size() == 2)
    {
        check(all[0].entity == box.entity() && all[1].entity == ground.entity(), "ray_cast_all is sorted near to far");
    }

    auto miss = fx.backend->ray_cast({0.0f, 5.0f, 0.0f}, down, 10.0f, layer_reserved::static_static, false);
    check(!miss, "a ray restricted to an unused layer hits nothing");

    auto solid_only = fx.backend->ray_cast({5.0f, 5.0f, 0.0f}, down, 10.0f, everything, false);
    check(solid_only && solid_only->entity == ground.entity(), "rays skip sensors unless asked");

    auto with_sensors = fx.backend->ray_cast({5.0f, 5.0f, 0.0f}, down, 10.0f, everything, true);
    check(with_sensors && with_sensors->entity == trigger.entity(), "rays hit sensors when asked");

    auto sweep = fx.backend->sphere_cast({0.0f, 5.0f, 0.0f}, down, 0.25f, 10.0f, everything, false);
    check(static_cast<bool>(sweep), "a sphere cast straight down hits something");
    if(sweep)
    {
        check(sweep->entity == box.entity(), "the sphere cast hits the box first");
        check_near(sweep->point.y, 1.0f, 0.03f, "the sphere cast reports where the sphere touched the box");
        check_near(sweep->distance, 3.75f, 0.03f, "the sphere cast distance is along the cast");
    }

    auto sweeps = fx.backend->sphere_cast_all({0.0f, 5.0f, 0.0f}, down, 0.25f, 10.0f, everything, false);
    check(sweeps.size() >= 1 && sweeps[0].entity == box.entity(), "sphere_cast_all reports the box first");

    auto overlap = fx.backend->sphere_overlap({0.0f, 0.5f, 0.0f}, 0.2f, everything, false);
    check(overlap.size() == 1 && overlap[0] == box.entity(), "a sphere inside the box overlaps only the box");

    auto overlap_both = fx.backend->sphere_overlap({0.0f, 0.1f, 0.0f}, 0.2f, everything, false);
    check(overlap_both.size() == 2, "a sphere straddling the box and the ground overlaps both");

    auto overlap_sensor = fx.backend->sphere_overlap({5.0f, 0.5f, 0.0f}, 0.2f, everything, false);
    check(overlap_sensor.empty(), "overlaps skip sensors unless asked");

    auto overlap_with_sensor = fx.backend->sphere_overlap({5.0f, 0.5f, 0.0f}, 0.2f, everything, true);
    check(overlap_with_sensor.size() == 1 && overlap_with_sensor[0] == trigger.entity(),
          "overlaps report sensors when asked");
}

void test_forces(rtti::context& ctx)
{
    std::printf("test_forces\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto box = fx.spawn_box("box", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto spinner = fx.spawn_box("spinner", {3.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto blasted = fx.spawn_box("blasted", {6.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);

    fx.begin();
    fx.step(settle_steps);

    auto& box_comp = box.get<physics_component>();
    fx.backend->apply_force(box_comp, {0.0f, 5.0f, 0.0f}, force_mode::impulse);
    check(box_comp.get_velocity().y > 4.0f, "an impulse immediately shows in the cached velocity");
    fx.step(10);
    check(fx.position_of(box).y > 0.8f, "an upward impulse lifts the box");

    auto& spinner_comp = spinner.get<physics_component>();
    fx.backend->apply_torque(spinner_comp, {0.0f, 0.0f, 2.0f}, force_mode::impulse);
    check(std::abs(spinner_comp.get_angular_velocity().z) > 0.1f,
          "an angular impulse immediately shows in the cached angular velocity");

    auto& blasted_comp = blasted.get<physics_component>();
    fx.backend->apply_explosion_force(blasted_comp, 8.0f, {6.0f, -1.0f, 0.0f}, 5.0f, 0.0f, force_mode::impulse);
    fx.step(10);
    check(fx.position_of(blasted).y > 0.8f, "an explosion below the box throws it upwards");

    // Sustained force: acceleration mode is mass independent.
    auto heavy = fx.spawn_box("heavy", {9.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 50.0f);
    fx.step(settle_steps);
    auto& heavy_comp = heavy.get<physics_component>();
    for(int i = 0; i < 30; ++i)
    {
        fx.backend->apply_force(heavy_comp, {0.0f, 20.0f, 0.0f}, force_mode::acceleration);
        fx.step(1);
    }
    check(fx.position_of(heavy).y > 0.8f, "acceleration mode overcomes gravity regardless of mass");
}

void test_kinematic_pushes_dynamic(rtti::context& ctx)
{
    std::printf("test_kinematic_pushes_dynamic\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto pusher = fx.spawn_box("pusher", {-3.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::kinematic);
    auto target = fx.spawn_box("target", {-1.5f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);

    fx.begin();
    fx.step(30);

    const float per_step = 0.03f;
    const int steps = 90;
    for(int i = 0; i < steps; ++i)
    {
        auto& transform = pusher.get<transform_component>();
        transform.set_position_global(transform.get_position_global() + math::vec3{per_step, 0.0f, 0.0f});
        fx.step(1);
    }

    check_near(fx.position_of(pusher).x, -3.0f + per_step * steps, 1e-3f, "the ECS drives the kinematic body");
    check(fx.position_of(target).x > 0.4f, "a kinematic body pushes the dynamic box ahead of it");
    check_near(fx.position_of(target).y, 0.5f, settle_tolerance, "the pushed box stays on the ground");

    // Once the ECS stops moving it, the kinematic body must not coast on. The ECS never
    // reads kinematic poses back, so the proof is in the world: a ray where the body
    // parked still finds it, and the box only slides out its own momentum instead of
    // being carried a full second further.
    const float parked_x = fx.position_of(pusher).x;
    const float target_x = fx.position_of(target).x;
    fx.step(60);
    auto parked = fx.backend->ray_cast({parked_x, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 10.0f, everything, false);
    check(parked && parked->entity == pusher.entity(), "a parked kinematic body stays where the ECS left it");
    if(parked)
    {
        check_near(parked->point.y, 1.0f, 0.02f, "the parked kinematic body is still on the ground");
    }
    const float coasted = fx.position_of(target).x - target_x;
    check(coasted < 0.5f * per_step * 60.0f, "the box is no longer being pushed");
}

void test_bodies_come_and_go_during_play(rtti::context& ctx)
{
    std::printf("test_bodies_come_and_go_during_play\n");
    sim_fixture fx(ctx);
    auto ground = fx.spawn_ground();
    auto box = fx.spawn_box("box", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);

    fx.begin();
    fx.step(60);

    fx.forget(box);
    scene::destroy_entity(box);
    fx.step(10);

    const math::vec3 down{0.0f, -1.0f, 0.0f};
    auto hit = fx.backend->ray_cast({0.0f, 5.0f, 0.0f}, down, 10.0f, everything, false);
    check(hit && hit->entity == ground.entity(), "a destroyed body leaves the world");

    auto late = fx.spawn_box("late", {0.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.step(settle_steps);
    check_near(fx.position_of(late).y, 0.5f, settle_tolerance, "a body added mid-play simulates");

    // Deactivation pulls the body out; reactivation puts it back where the ECS says.
    late.get<transform_component>().set_position_global({0.0f, 3.0f, 0.0f});
    late.remove<active_component>();
    fx.step(60);
    check_near(fx.position_of(late).y, 3.0f, 1e-3f, "an inactive body does not simulate");
    late.emplace<active_component>();
    fx.step(settle_steps);
    check_near(fx.position_of(late).y, 0.5f, settle_tolerance, "a reactivated body simulates again");

    // Switching body type at runtime.
    late.get<physics_component>().set_body_type(rigidbody_type::static_body);
    fx.step(30);
    auto dropped = fx.spawn_box("dropped", {0.0f, 4.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.step(settle_steps);
    check_near(fx.position_of(dropped).y, 1.5f, settle_tolerance, "a box turned static supports a dropped box");
}

void test_character_controller(rtti::context& ctx)
{
    std::printf("test_character_controller\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    fx.spawn_box("wall", {12.0f, 2.0f, 0.0f}, {1.0f, 4.0f, 4.0f}, rigidbody_type::static_body);
    fx.spawn_box("step", {2.0f, 0.1f, 5.0f}, {1.0f, 0.2f, 2.0f}, rigidbody_type::static_body);
    auto hero = fx.spawn_character("hero", {8.0f, 3.0f, 0.0f});
    auto& cc = hero.get<character_controller_component>();

    fx.begin();
    fx.step(settle_steps);

    check(cc.is_grounded(), "the character lands and reports grounded");
    check_near(fx.position_of(hero).y, 1.0f, settle_tolerance, "the capsule rests on the ground");

    for(int i = 0; i < 60; ++i)
    {
        fx.backend->move_character(cc, {0.02f, 0.0f, 0.0f});
        fx.step(1);
    }
    check_near(fx.position_of(hero).x, 9.2f, 0.1f, "move() displaces the character");
    check_near(fx.position_of(hero).y, 1.0f, settle_tolerance, "the character stays on the ground while walking");
    check(cc.is_grounded(), "walking keeps the character grounded");

    for(int i = 0; i < 200; ++i)
    {
        fx.backend->move_character(cc, {0.05f, 0.0f, 0.0f});
        fx.step(1);
    }
    check_near(fx.position_of(hero).x, 11.0f, settle_tolerance, "a wall stops the character");
    check_near(fx.position_of(hero).y, 1.0f, settle_tolerance, "pushing into a wall does not lift the character");

    fx.backend->jump_character(cc, {0.0f, 5.0f, 0.0f});
    fx.step(5);
    check(!cc.is_grounded(), "the character leaves the ground on jump");
    check(fx.position_of(hero).y > 1.1f, "the jump gains height");
    fx.step(settle_steps);
    check(cc.is_grounded(), "the character lands after the jump");
    check_near(fx.position_of(hero).y, 1.0f, settle_tolerance, "the character is back on the ground");

    fx.backend->warp_character(cc, {0.0f, 1.0f, 5.0f});
    fx.step(1);
    check_near(fx.position_of(hero).x, 0.0f, 1e-3f, "warp moves the character instantly");
    check_near(fx.position_of(hero).z, 5.0f, 1e-3f, "warp moves the character instantly (z)");

    // A character that turns in the same frame as it warps (a walking hero that teleports) dirties its transform;
    // the warp must survive the transform-to-physics sync of the next step.
    fx.backend->warp_character(cc, {3.0f, 1.0f, 5.0f});
    hero.get<transform_component>().set_rotation_global(math::angleAxis(math::radians(90.0f), math::vec3{0.0f, 1.0f, 0.0f}));
    fx.step(1);
    check_near(fx.position_of(hero).x, 3.0f, 1e-3f, "a warp survives a rotation set in the same frame");
    fx.backend->warp_character(cc, {0.0f, 1.0f, 5.0f});
    fx.step(1);

    // A 0.2 m ledge is under the default 0.3 m step height: walk onto it, then off it.
    fx.step(30);
    for(int i = 0; i < 66; ++i)
    {
        fx.backend->move_character(cc, {0.03f, 0.0f, 0.0f});
        fx.step(1);
    }
    check_near(fx.position_of(hero).x, 2.0f, 0.1f, "the character walks onto the ledge");
    check_near(fx.position_of(hero).y, 1.2f, settle_tolerance, "the character steps up onto the ledge");
    check(cc.is_grounded(), "the character is grounded on the ledge");

    for(int i = 0; i < 40; ++i)
    {
        fx.backend->move_character(cc, {0.03f, 0.0f, 0.0f});
        fx.step(1);
    }
    check_near(fx.position_of(hero).y, 1.0f, settle_tolerance, "the character steps down off the ledge");
    check(cc.is_grounded(), "the character stays grounded stepping down");

    fx.backend->apply_impulse_character(cc, {0.0f, 4.0f, 0.0f});
    fx.step(5);
    check(fx.position_of(hero).y > 1.1f, "an upward impulse lifts the character");
    fx.step(settle_steps);
    check(cc.is_grounded(), "the character lands after the impulse");
}

// --- characters against slopes and steps --------------------------------------------------

/// Where the ramps of these tests leave the floor.
constexpr float ramp_foot_x = 3.0f;
constexpr float slope_walk_per_step = 0.05f;

/// A long ramp that rises towards +x from the floor at ramp_foot_x.
auto spawn_ramp(sim_fixture& fx, float slope_degrees) -> entt::handle
{
    constexpr float length = 24.0f;
    constexpr float buried = 2.0f;
    const math::quat turn = math::angleAxis(math::radians(slope_degrees), math::vec3{0.0f, 0.0f, 1.0f});
    const math::vec3 along = turn * math::vec3{1.0f, 0.0f, 0.0f};
    const math::vec3 out = turn * math::vec3{0.0f, 1.0f, 0.0f};
    const math::vec3 foot{ramp_foot_x, 0.0f, 0.0f};
    auto ramp = fx.spawn_box("ramp",
                             foot + along * (length * 0.5f - buried) - out * 0.5f,
                             {length, 1.0f, 12.0f},
                             rigidbody_type::static_body);
    ramp.get<transform_component>().set_rotation_global(turn);
    return ramp;
}

struct slope_walk
{
    float highest{-1000.0f};
    float grounded_share{};
    math::vec3 end{};
};

auto walk_character(sim_fixture& fx, entt::handle hero, const math::vec3& per_step, int steps) -> slope_walk
{
    auto& cc = hero.get<character_controller_component>();
    slope_walk walk;
    int grounded_steps = 0;
    for(int i = 0; i < steps; ++i)
    {
        fx.backend->move_character(cc, per_step);
        fx.step(1);
        walk.highest = std::max(walk.highest, fx.position_of(hero).y);
        grounded_steps += cc.is_grounded() ? 1 : 0;
    }
    walk.grounded_share = float(grounded_steps) / float(steps);
    walk.end = fx.position_of(hero);
    return walk;
}

void test_slope_limit(rtti::context& ctx)
{
    std::printf("test_slope_limit\n");
    const auto walk_into_ramp = [&](float slope_degrees, const math::vec3& per_step)
    {
        sim_fixture fx(ctx);
        fx.spawn_ground();
        spawn_ramp(fx, slope_degrees);
        auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
        fx.begin();
        fx.step(60);
        return walk_character(fx, hero, per_step, 240);
    };
    const auto label = [](float slope_degrees, const char* text, const slope_walk& walk)
    {
        return std::to_string(int(slope_degrees)) + " degrees: " + text + ", highest " + std::to_string(walk.highest) +
               ", grounded " + std::to_string(walk.grounded_share);
    };

    for(const float slope_degrees : {15.0f, 30.0f, 40.0f})
    {
        const auto walk = walk_into_ramp(slope_degrees, {slope_walk_per_step, 0.0f, 0.0f});
        check(walk.highest > 2.5f, label(slope_degrees, "a slope under the limit is walked up", walk));
        check(walk.grounded_share > 0.95f, label(slope_degrees, "walking up keeps the character grounded", walk));
    }
    for(const float slope_degrees : {50.0f, 60.0f, 75.0f, 85.0f, 90.0f})
    {
        const auto walk = walk_into_ramp(slope_degrees, {slope_walk_per_step, 0.0f, 0.0f});
        check(walk.highest < 1.1f, label(slope_degrees, "a slope over the limit is not climbed", walk));
        check(walk.grounded_share > 0.95f, label(slope_degrees, "the character stays on the floor", walk));

        const auto along = walk_into_ramp(slope_degrees, {slope_walk_per_step, 0.0f, 0.01f});
        check(along.highest < 1.1f, label(slope_degrees, "walking across it does not climb it either", along));
        check(along.end.z > 1.5f, label(slope_degrees, "the character slides along its foot", along));
    }
}

/// A walk into a slope over the limit ends at its foot and stays there: nothing throws the character back.
void test_a_walk_rests_at_a_steep_slope(rtti::context& ctx)
{
    std::printf("test_a_walk_rests_at_a_steep_slope\n");
    for(const float slope_degrees : {50.0f, 60.0f, 75.0f, 85.0f, 90.0f})
    {
        sim_fixture fx(ctx);
        fx.spawn_ground();
        spawn_ramp(fx, slope_degrees);
        auto hero = fx.spawn_character("hero", {1.0f, 1.2f, 0.0f});
        fx.begin();
        fx.step(60);
        walk_character(fx, hero, {slope_walk_per_step, 0.0f, 0.0f}, 60);
        float nearest = fx.position_of(hero).x;
        float farthest = nearest;
        for(int i = 0; i < 30; ++i)
        {
            const float x = walk_character(fx, hero, {slope_walk_per_step, 0.0f, 0.0f}, 1).end.x;
            nearest = std::min(nearest, x);
            farthest = std::max(farthest, x);
        }
        check(farthest - nearest < 0.01f,
              std::to_string(int(slope_degrees)) + " degrees: the character rests at the slope, swaying " +
                  std::to_string(farthest - nearest));
    }
}

/// A character that comes down on a slope over its limit slides to the floor, also while it walks into the slope.
void test_steep_slopes_let_go(rtti::context& ctx)
{
    std::printf("test_steep_slopes_let_go\n");
    for(const float slope_degrees : {55.0f, 70.0f, 85.0f})
    {
        for(const float walk_per_step : {0.0f, slope_walk_per_step})
        {
            sim_fixture fx(ctx);
            fx.spawn_ground();
            spawn_ramp(fx, slope_degrees);
            const float height = 4.0f;
            const float ramp_x = ramp_foot_x + height / std::tan(math::radians(slope_degrees));
            auto hero = fx.spawn_character("hero", {ramp_x - 1.0f, height + 1.0f, 0.0f});
            fx.begin();
            const auto walk = walk_character(fx, hero, {walk_per_step, 0.0f, 0.0f}, 180);
            const std::string label = std::to_string(int(slope_degrees)) + " degrees, walking " +
                                      std::to_string(walk_per_step) + ": ";
            check_near(walk.end.y, 1.0f, 0.1f, label + "the character is back on the floor");
        }
    }
}

/// A script that moves its character down by itself, without the controller's gravity, slides down such a slope too.
void test_steep_slopes_let_go_of_moves(rtti::context& ctx)
{
    std::printf("test_steep_slopes_let_go_of_moves\n");
    for(const float step_height : {0.0f, 0.3f})
    {
        constexpr float slope_degrees = 60.0f;
        constexpr float height = 4.0f;
        sim_fixture fx(ctx);
        fx.spawn_ground();
        spawn_ramp(fx, slope_degrees);
        const float ramp_x = ramp_foot_x + height / std::tan(math::radians(slope_degrees));
        auto hero = fx.spawn_character("hero", {ramp_x - 1.0f, height + 1.0f, 0.0f});
        auto& cc = hero.get<character_controller_component>();
        cc.set_gravity_scale(0.0f);
        cc.set_step_height(step_height);
        fx.begin();
        const auto walk = walk_character(fx, hero, {0.0f, -0.05f, 0.0f}, 240);
        check_near(walk.end.y, 1.0f, 0.1f, "step height " + std::to_string(step_height) + ": moved down, it reaches the floor");
    }
}

/// What the step height allows stays allowed: stairs, a curb with a bevel steeper than the slope limit.
void test_steps_under_the_step_height(rtti::context& ctx)
{
    std::printf("test_steps_under_the_step_height\n");
    for(const float radius : {0.3f, 0.5f})
    {
        sim_fixture fx(ctx);
        fx.spawn_ground();
        constexpr int stair_count = 8;
        constexpr float riser = 0.25f;
        constexpr float tread = 0.3f;
        for(int i = 0; i < stair_count; ++i)
        {
            const float top = riser * float(i + 1);
            fx.spawn_box("stair",
                         {ramp_foot_x + tread * float(i) + 5.0f, top * 0.5f, 0.0f},
                         {10.0f, top, 4.0f},
                         rigidbody_type::static_body);
        }
        auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
        hero.get<character_controller_component>().set_radius(radius);
        fx.begin();
        fx.step(60);
        const auto walk = walk_character(fx, hero, {slope_walk_per_step, 0.0f, 0.0f}, 240);
        check_near(walk.end.y,
                   1.0f + riser * float(stair_count),
                   settle_tolerance,
                   "radius " + std::to_string(radius) + ": stairs under the step height are climbed");
    }
    {
        sim_fixture fx(ctx);
        fx.spawn_ground();
        constexpr float curb = 0.15f;
        fx.spawn_box("curb", {ramp_foot_x + 5.0f, curb * 0.5f, 0.0f}, {10.0f, curb, 8.0f}, rigidbody_type::static_body);
        // The bevel in front of the curb: 60 degrees, as high as the curb.
        const math::quat turn = math::angleAxis(math::radians(60.0f), math::vec3{0.0f, 0.0f, 1.0f});
        auto bevel = fx.spawn_box("bevel",
                                  math::vec3{ramp_foot_x, curb, 0.0f} + turn * math::vec3{-0.5f, -0.5f, 0.0f},
                                  {1.0f, 1.0f, 8.0f},
                                  rigidbody_type::static_body);
        bevel.get<transform_component>().set_rotation_global(turn);
        auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
        fx.begin();
        fx.step(60);
        const auto walk = walk_character(fx, hero, {slope_walk_per_step, 0.0f, 0.0f}, 180);
        check_near(walk.end.y, 1.0f + curb, settle_tolerance, "a low curb with a steep bevel is stepped onto");
        check(walk.end.x > ramp_foot_x + 2.0f, "and walked over");
    }
}

/// A wall higher than the step height with a face that leans away stays a wall.
void test_low_steep_banks(rtti::context& ctx)
{
    std::printf("test_low_steep_banks\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    constexpr float bank = 0.8f;
    fx.spawn_box("bank", {ramp_foot_x + 5.0f, bank * 0.5f, 0.0f}, {10.0f, bank, 8.0f}, rigidbody_type::static_body);
    const math::quat turn = math::angleAxis(math::radians(70.0f), math::vec3{0.0f, 0.0f, 1.0f});
    auto face = fx.spawn_box("face",
                             math::vec3{ramp_foot_x, bank, 0.0f} + turn * math::vec3{-1.0f, -0.5f, 0.0f},
                             {2.0f, 1.0f, 8.0f},
                             rigidbody_type::static_body);
    face.get<transform_component>().set_rotation_global(turn);
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    fx.begin();
    fx.step(60);
    const auto walk = walk_character(fx, hero, {slope_walk_per_step, 0.0f, 0.0f}, 240);
    check(walk.highest < 1.1f, "a steep bank over the step height is not climbed, highest " + std::to_string(walk.highest));
}

void run_character_slope_tests(rtti::context& ctx)
{
    test_slope_limit(ctx);
    test_a_walk_rests_at_a_steep_slope(ctx);
    test_steep_slopes_let_go(ctx);
    test_steep_slopes_let_go_of_moves(ctx);
    test_steps_under_the_step_height(ctx);
    test_low_steep_banks(ctx);
}

// --- characters shown between fixed steps -------------------------------------------------

constexpr float walk_speed = 3.6f;
constexpr int max_fixed_steps = 3;
/// A pair of a frame rate and a fixed step that beat against each other, or do not.
struct frame_timing
{
    float frames_per_second;
    float step_seconds;
};
constexpr frame_timing beating_timings[] = {{60.0f, 0.02f},
                                            {60.0f, 1.0f / 60.0f},
                                            {144.0f, 0.02f},
                                            {120.0f, 1.0f / 60.0f},
                                            {75.0f, 0.02f},
                                            {45.0f, 0.02f},
                                            {30.0f, 0.02f}};
/// Frame time wobbles this much, as a vsynced frame's does.
constexpr float frame_jitter = 0.03f;
/// Time a character gets to lock on to the steps before its travel is judged.
constexpr float lock_seconds = 0.5f;

auto get_jittered_frame_seconds(float frames_per_second, int frame) -> float
{
    return (1.0f + frame_jitter * std::sin(float(frame) * 1.7f)) / frames_per_second;
}

/**
 * @brief The frame loop physics_system runs: game time goes to the step runner, then a script moves the character.
 */
struct character_frames
{
    character_frames(sim_fixture& f, entt::handle h, float step)
        : fx(f)
        , hero(h)
        , cc(h.get<character_controller_component>())
        , transform(h.get<transform_component>())
        , step_seconds(step)
    {
    }

    void advance(float frame_seconds)
    {
        runner.advance(fx.ctx, *fx.backend, frame_seconds, step_seconds, max_fixed_steps);
    }

    /// What the physics system does once the scripts ran.
    void end_scripts(float frame_seconds)
    {
        runner.show_riders(fx.ctx, *fx.backend, ride_moment::update, frame_seconds);
    }

    void run_frame(float frame_seconds)
    {
        advance(frame_seconds);
        end_scripts(frame_seconds);
    }

    void script_moves(const math::vec3& displacement)
    {
        cc.get_motion().queued_move += displacement;
    }

    void settle()
    {
        for(int i = 0; i < settle_steps; ++i)
        {
            run_frame(1.0f / 60.0f);
        }
    }

    sim_fixture& fx;
    entt::handle hero;
    character_controller_component& cc;
    transform_component& transform;
    float step_seconds;
    fixed_step_runner runner;
};

struct walk_result
{
    /// Travel of a frame over what its game time pays for, the extremes after the character locked on.
    float slowest{1.0f};
    float fastest{1.0f};
    float travel{};
    float expected_travel{};
};

auto walk_along_x(character_frames& frames, const frame_timing& timing, float seconds, bool turns_every_frame = false)
    -> walk_result
{
    walk_result result;
    const math::vec3 start = frames.transform.get_position_global();
    math::vec3 previous = start;
    float time = 0.0f;
    float frame_seconds = 1.0f / timing.frames_per_second;
    for(int frame = 0; time < seconds; ++frame)
    {
        frame_seconds = get_jittered_frame_seconds(timing.frames_per_second, frame);
        time += frame_seconds;
        frames.advance(frame_seconds);
        const math::vec3 position = frames.transform.get_position_global();
        if(time > lock_seconds)
        {
            const float ratio = (position.x - previous.x) / (walk_speed * frame_seconds);
            result.slowest = std::min(result.slowest, ratio);
            result.fastest = std::max(result.fastest, ratio);
        }
        previous = position;
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
        if(turns_every_frame)
        {
            frames.transform.set_rotation_global(
                math::angleAxis(math::radians(float(frame % 360)), math::vec3{0.0f, 1.0f, 0.0f}));
        }
        result.expected_travel += walk_speed * frame_seconds;
    }
    result.travel = previous.x - start.x;
    return result;
}

void test_character_travel_is_even(rtti::context& ctx)
{
    std::printf("test_character_travel_is_even\n");
    for(const auto& timing : beating_timings)
    {
        sim_fixture fx(ctx);
        fx.spawn_ground();
        auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
        fx.begin();
        character_frames frames(fx, hero, timing.step_seconds);
        frames.settle();

        const auto walk = walk_along_x(frames, timing, 3.0f);
        const std::string name = std::to_string(int(timing.frames_per_second)) + " fps, step " +
                                 std::to_string(int(timing.step_seconds * 1000.0f)) + " ms";
        check(walk.slowest > 0.85f, name + ": no frame falls behind (slowest " + std::to_string(walk.slowest) + ")");
        check(walk.fastest < 1.15f, name + ": no frame jumps ahead (fastest " + std::to_string(walk.fastest) + ")");
        check_near(walk.travel, walk.expected_travel, walk_speed * 0.1f, name + ": the walk covers its distance");
    }
}

/// What the test above guards against: the same walk with raw steps stalls and takes double steps.
void test_raw_steps_stall(rtti::context& ctx)
{
    std::printf("test_raw_steps_stall\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    cc.set_interpolate(false);
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    float slowest = 1.0f;
    float fastest = 1.0f;
    float previous = frames.transform.get_position_global().x;
    for(int frame = 0; frame < 180; ++frame)
    {
        const float frame_seconds = get_jittered_frame_seconds(60.0f, frame);
        frames.advance(frame_seconds);
        const float position = frames.transform.get_position_global().x;
        if(frame > 30)
        {
            const float ratio = (position - previous) / (walk_speed * frame_seconds);
            slowest = std::min(slowest, ratio);
            fastest = std::max(fastest, ratio);
        }
        previous = position;
        fx.backend->move_character(cc, {walk_speed * frame_seconds, 0.0f, 0.0f});
    }
    check(slowest < 0.2f, "raw steps leave frames without travel");
    check(fastest > 1.5f, "raw steps put two frames of travel in one");
}

/**
 * A script that turns a character every frame dirties its transform, and the backend then places the body where the
 * transform is. An interpolated position must not get that far: it would pull the body back on every step.
 */
void test_turning_does_not_drag_the_body_back(rtti::context& ctx)
{
    std::printf("test_turning_does_not_drag_the_body_back\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    const frame_timing timing{60.0f, 0.02f};
    const auto walk = walk_along_x(frames, timing, 3.0f, true);
    check_near(walk.travel, walk.expected_travel, walk_speed * 0.1f, "a turning character covers the same distance");
    check(walk.slowest > 0.85f && walk.fastest < 1.15f, "a turning character travels evenly");
}

void test_transform_trails_the_physics_position(rtti::context& ctx)
{
    std::printf("test_transform_trails_the_physics_position\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    fx.begin();
    const float step_seconds = 0.02f;
    character_frames frames(fx, hero, step_seconds);
    frames.settle();

    const float frame_seconds = 1.0f / 60.0f;
    float widest_gap = 0.0f;
    bool ever_ahead = false;
    for(int frame = 0; frame < 120; ++frame)
    {
        frames.advance(frame_seconds);
        const float gap = frames.cc.get_position().x - frames.transform.get_position_global().x;
        widest_gap = std::max(widest_gap, gap);
        ever_ahead = ever_ahead || gap < -1e-4f;
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
    }
    check(widest_gap > 0.0f, "the transform trails the physics position while walking");
    check(widest_gap <= walk_speed * step_seconds * 1.05f, "by at most one fixed step");
    check(!ever_ahead, "and never runs ahead of it");
    for(int frame = 0; frame < 30; ++frame)
    {
        frames.advance(frame_seconds);
    }
    check_near(frames.cc.get_position().x,
               frames.transform.get_position_global().x,
               1e-4f,
               "a character that stopped shows where it stands");
}

/// A fixed update reads where the character really is, and a move made there belongs to its step.
struct fixed_update_probe
{
    void on_fixed_update(rtti::context& /*ctx*/, delta_t /*step*/)
    {
        ++updates;
        const float gap =
            std::abs(frames->transform.get_position_global().x - frames->cc.get_motion().step_end_position.x);
        widest_gap = std::max(widest_gap, gap);
    }

    character_frames* frames{};
    int updates{};
    float widest_gap{};
};

void test_a_fixed_update_reads_the_physics_position(rtti::context& ctx)
{
    std::printf("test_a_fixed_update_reads_the_physics_position\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    fixed_update_probe probe;
    probe.frames = &frames;
    auto sentinel = std::make_shared<int>(0);
    ctx.get_cached<events>().on_frame_fixed_update.connect(sentinel, &probe, &fixed_update_probe::on_fixed_update);
    const float frame_seconds = 1.0f / 60.0f;
    for(int frame = 0; frame < 60; ++frame)
    {
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
        frames.advance(frame_seconds);
    }
    sentinel.reset();
    check(probe.updates > 40, "the fixed update runs");
    check(probe.widest_gap < 1e-4f, "a fixed update reads the position the last step ended at");
}

void test_walls_stop_the_shown_position(rtti::context& ctx)
{
    std::printf("test_walls_stop_the_shown_position\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    fx.spawn_box("wall", {4.0f, 2.0f, 0.0f}, {1.0f, 4.0f, 4.0f}, rigidbody_type::static_body);
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    const float wall_contact_x = 3.0f;
    const float frame_seconds = 1.0f / 60.0f;
    float furthest = -100.0f;
    float last = 0.0f;
    float widest_late_change = 0.0f;
    for(int frame = 0; frame < 180; ++frame)
    {
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
        frames.advance(frame_seconds);
        const float x = frames.transform.get_position_global().x;
        furthest = std::max(furthest, x);
        if(frame > 120)
        {
            widest_late_change = std::max(widest_late_change, std::abs(x - last));
        }
        last = x;
    }
    check_near(furthest, wall_contact_x, settle_tolerance, "the shown position stops at the wall");
    check(widest_late_change < 0.01f, "and rests there without shaking");
}

void test_teleports_do_not_smear(rtti::context& ctx)
{
    std::printf("test_teleports_do_not_smear\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    const float frame_seconds = 1.0f / 60.0f;
    const float frame_travel = walk_speed * frame_seconds;
    const auto walk_frames = [&](int count)
    {
        for(int i = 0; i < count; ++i)
        {
            frames.script_moves({frame_travel, 0.0f, 0.0f});
            frames.advance(frame_seconds);
        }
    };
    /// Walks on after a jump to `target`: every frame must start from there, none lies on the way there.
    const auto check_lands_at = [&](const math::vec3& target, const std::string& what)
    {
        float furthest_step = 0.0f;
        float previous = target.x;
        for(int i = 0; i < 30; ++i)
        {
            frames.script_moves({frame_travel, 0.0f, 0.0f});
            frames.advance(frame_seconds);
            const float x = frames.transform.get_position_global().x;
            furthest_step = std::max(furthest_step, std::abs(x - previous));
            previous = x;
        }
        check(furthest_step < frame_travel * 2.5f, what + ": no frame lies on the way there");
        check_near(frames.cc.get_position().z, target.z, 1e-3f, what + ": the body went there too");
        check(previous > target.x, what + ": the walk goes on from there");
    };

    walk_frames(40);
    const math::vec3 written{-6.0f, 1.0f, 3.0f};
    frames.transform.set_position_global(written);
    check_near(frames.cc.get_position().x, written.x, 1e-3f, "a written position counts at once");
    check_lands_at(written, "a written position");

    walk_frames(10);
    const math::vec3 warped{-4.0f, 1.0f, -3.0f};
    fx.backend->warp_character(frames.cc, warped);
    check_near(frames.transform.get_position_global().x, warped.x, 1e-3f, "a warp shows at once");
    check_near(frames.cc.get_position().x, warped.x, 1e-3f, "a warp counts at once");
    check_lands_at(warped, "a warp");

    // Written on a frame where a script also turns: the sync must carry the teleport, not a stale position.
    walk_frames(10);
    const math::vec3 turned{2.0f, 1.0f, 5.0f};
    frames.transform.set_position_global(turned);
    frames.transform.set_rotation_global(math::angleAxis(math::radians(30.0f), math::vec3{0.0f, 1.0f, 0.0f}));
    check_lands_at(turned, "a position written with a turn");

    // Written in the parent's space after the frame was shown, as a script's transform.localPosition is.
    walk_frames(10);
    const math::vec3 local_written{-2.0f, 1.0f, -5.0f};
    frames.transform.set_position_local(local_written);
    check_lands_at(local_written, "a position written in local space");
}

/// A parent that moves carries the character: the character starts over wherever that puts it.
void test_a_moving_parent_carries_the_character(rtti::context& ctx)
{
    std::printf("test_a_moving_parent_carries_the_character\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto platform = fx.spawn("platform", {0.0f, 0.0f, 0.0f});
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    hero.get<transform_component>().set_parent(platform, true);
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    const float frame_seconds = 1.0f / 60.0f;
    const float start_x = frames.transform.get_position_global().x;
    platform.get<transform_component>().set_position_global({2.0f, 0.0f, 0.0f});
    for(int i = 0; i < 10; ++i)
    {
        frames.advance(frame_seconds);
    }
    check_near(frames.transform.get_position_global().x, start_x + 2.0f, 1e-3f, "the character goes with its parent");
    check_near(frames.cc.get_position().x, start_x + 2.0f, 1e-3f, "and its body goes along");
}

/// A parent that moves every frame carries a walking character along, and the walk keeps its own pace.
void test_a_walk_on_a_moving_parent_keeps_its_pace(rtti::context& ctx)
{
    std::printf("test_a_walk_on_a_moving_parent_keeps_its_pace\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto platform = fx.spawn("platform", {0.0f, 0.0f, 0.0f});
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    hero.get<transform_component>().set_parent(platform, true);
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    auto& platform_transform = platform.get<transform_component>();
    const float platform_speed = 1.0f;
    const float frame_seconds = 1.0f / 60.0f;
    const math::vec3 start = frames.transform.get_position_global();
    float time = 0.0f;
    float walked = 0.0f;
    for(int frame = 0; frame < 120; ++frame)
    {
        frames.advance(frame_seconds);
        time += frame_seconds;
        platform_transform.set_position_global({0.0f, 0.0f, platform_speed * time});
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
        walked += walk_speed * frame_seconds;
    }
    const math::vec3 position = frames.transform.get_position_global();
    check_near(position.x - start.x, walked, walk_speed * 0.1f, "a walk on a moving parent covers its distance");
    check_near(position.z - start.z, platform_speed * time, 0.02f, "and the parent carries the character along");
}

void test_a_jump_arc_is_even(rtti::context& ctx)
{
    std::printf("test_a_jump_arc_is_even\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    fx.begin();
    const float step_seconds = 0.02f;
    character_frames frames(fx, hero, step_seconds);
    frames.settle();

    const float jump_speed = 5.0f;
    const float frame_seconds = 1.0f / 60.0f;
    fx.backend->jump_character(frames.cc, {0.0f, jump_speed, 0.0f});
    float previous_y = frames.transform.get_position_global().y;
    float previous_rise = 0.0f;
    float widest_change = 0.0f;
    // Well inside the arc, away from the take-off and the landing.
    for(int frame = 0; frame < 40; ++frame)
    {
        frames.advance(frame_seconds);
        const float y = frames.transform.get_position_global().y;
        const float rise = y - previous_y;
        if(frame > 4)
        {
            widest_change = std::max(widest_change, std::abs(rise - previous_rise));
        }
        previous_y = y;
        previous_rise = rise;
    }
    // Gravity alone changes a frame's rise by 3 mm. Raw steps would change it by a whole frame's rise.
    check(widest_change < 0.008f, "a frame's rise changes no faster than gravity allows");
}

void test_a_standing_character_stays_clean(rtti::context& ctx)
{
    std::printf("test_a_standing_character_stays_clean\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    frames.transform.set_dirty(dirty_ids::render_change, false);
    for(int frame = 0; frame < 60; ++frame)
    {
        frames.advance(1.0f / 60.0f);
    }
    check(!frames.transform.is_dirty(dirty_ids::render_change), "standing still touches no transform");
}

void test_a_slow_frame_rate_builds_no_backlog(rtti::context& ctx)
{
    std::printf("test_a_slow_frame_rate_builds_no_backlog\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    // Ten frames a second: more game time per frame than the steps a frame may run catch up.
    const float frame_seconds = 0.1f;
    const float start_x = frames.transform.get_position_global().x;
    float expected = 0.0f;
    for(int frame = 0; frame < 30; ++frame)
    {
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
        expected += walk_speed * frame_seconds;
        frames.advance(frame_seconds);
    }
    check_near(frames.transform.get_position_global().x - start_x,
               expected,
               walk_speed * frame_seconds * 2.0f,
               "the walk keeps up at a slow frame rate");
}

void test_interpolation_turns_off_cleanly(rtti::context& ctx)
{
    std::printf("test_interpolation_turns_off_cleanly\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {-12.0f, 1.2f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();

    const float frame_seconds = 1.0f / 60.0f;
    for(int frame = 0; frame < 30; ++frame)
    {
        frames.script_moves({walk_speed * frame_seconds, 0.0f, 0.0f});
        frames.advance(frame_seconds);
    }
    const float truth = frames.cc.get_position().x;
    frames.cc.set_interpolate(false);
    frames.advance(frame_seconds);
    check(frames.transform.get_position_global().x >= truth - 1e-4f, "the transform goes back to the physics position");
    check_near(frames.cc.get_position().x,
               frames.transform.get_position_global().x,
               1e-4f,
               "and stays there");
    check(frames.cc.get_motion().queued_move == math::vec3{0.0f}, "no move is left behind");
}

void test_moves_are_shared_by_time()
{
    std::printf("test_moves_are_shared_by_time\n");
    character_motion motion;
    motion.queued_move = {1.0f, 0.0f, 0.0f};
    motion.add_queued_time(0.05f, 1.0f);
    const math::vec3 first = motion.take_step_move(0.02f);
    check_near(first.x, 0.4f, 1e-5f, "a step takes its share of the time the moves span");
    const math::vec3 second = motion.take_step_move(0.02f);
    check_near(second.x, 0.4f, 1e-5f, "the next step takes the same");
    const math::vec3 last = motion.take_step_move(0.02f);
    check_near(last.x, 0.2f, 1e-5f, "the last one takes what is left");
    check(motion.queued_move == math::vec3{0.0f} && motion.queued_time == 0.0f, "nothing waits any more");

    motion.add_queued_time(0.05f, 1.0f);
    check(motion.queued_time == 0.0f, "time only counts for moves that wait");

    motion.queued_move = {1.0f, 0.0f, 0.0f};
    motion.add_queued_time(5.0f, 0.08f);
    check_near(motion.queued_time, 0.08f, 1e-6f, "the time moves span has a limit");
}

// --- bodies shown between fixed steps -----------------------------------------------------

constexpr float glide_speed = 5.0f;
/// Radians per second about Y.
constexpr float spin_speed = 3.0f;

/**
 * @brief A dynamic body that glides along X and spins about Y with nothing to touch, and the frame loop physics_system
 *        runs for it.
 */
struct body_frames
{
    body_frames(sim_fixture& f, bool interpolate, float step)
        : fx(f)
        , glider(f.spawn_box("glider", {-12.0f, 5.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic))
        , body(glider.get<physics_component>())
        , transform(glider.get<transform_component>())
        , step_seconds(step)
    {
        body.set_is_using_gravity(false);
        body.set_can_sleep(false);
        body.set_interpolate(interpolate);
    }

    void launch(float linear_speed = glide_speed, float angular_speed = spin_speed)
    {
        speed = linear_speed;
        turn_speed = angular_speed;
        body.set_velocity({speed, 0.0f, 0.0f});
        body.set_angular_velocity({0.0f, turn_speed, 0.0f});
    }

    void advance(float frame_seconds)
    {
        runner.advance(fx.ctx, *fx.backend, frame_seconds, step_seconds, max_fixed_steps);
    }

    void advance_frames(int count, float frame_seconds)
    {
        for(int frame = 0; frame < count; ++frame)
        {
            advance(frame_seconds);
        }
    }

    /// A frame too short for a step to fall due: half the game time left before the next one.
    void advance_without_a_step()
    {
        advance((1.0f - runner.get_step_fraction()) * step_seconds * 0.5f);
    }

    sim_fixture& fx;
    entt::handle glider;
    physics_component& body;
    transform_component& transform;
    float step_seconds;
    float speed{glide_speed};
    float turn_speed{spin_speed};
    fixed_step_runner runner;
};

struct glide_result
{
    /// Travel and turn of a frame over what its game time pays for, the extremes after the body locked on.
    float slowest{1.0f};
    float fastest{1.0f};
    float slowest_turn{1.0f};
    float fastest_turn{1.0f};
};

/// Radians between two rotations.
auto get_angle_between(const math::quat& a, const math::quat& b) -> float
{
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    return 2.0f * std::acos(math::clamp(std::abs(dot), 0.0f, 1.0f));
}

auto glide(body_frames& frames, float frames_per_second, float seconds) -> glide_result
{
    glide_result result;
    math::vec3 previous_position = frames.transform.get_position_global();
    math::quat previous_rotation = frames.transform.get_rotation_global();
    float time = 0.0f;
    for(int frame = 0; time < seconds; ++frame)
    {
        const float frame_seconds = get_jittered_frame_seconds(frames_per_second, frame);
        time += frame_seconds;
        frames.advance(frame_seconds);
        const math::vec3 position = frames.transform.get_position_global();
        const math::quat rotation = frames.transform.get_rotation_global();
        if(time > lock_seconds)
        {
            const float travel = (position.x - previous_position.x) / (frames.speed * frame_seconds);
            const float turn = get_angle_between(previous_rotation, rotation) / (frames.turn_speed * frame_seconds);
            result.slowest = std::min(result.slowest, travel);
            result.fastest = std::max(result.fastest, travel);
            result.slowest_turn = std::min(result.slowest_turn, turn);
            result.fastest_turn = std::max(result.fastest_turn, turn);
        }
        previous_position = position;
        previous_rotation = rotation;
    }
    return result;
}

void test_body_motion_is_even(rtti::context& ctx)
{
    std::printf("test_body_motion_is_even\n");
    for(const auto& timing : beating_timings)
    {
        sim_fixture fx(ctx);
        body_frames frames(fx, true, timing.step_seconds);
        fx.begin();
        frames.launch();
        const auto result = glide(frames, timing.frames_per_second, 2.0f);
        const std::string name = std::to_string(int(timing.frames_per_second)) + " fps, step " +
                                 std::to_string(int(timing.step_seconds * 1000.0f)) + " ms";
        check(result.slowest > 0.85f, name + ": no frame falls behind (slowest " + std::to_string(result.slowest) + ")");
        check(result.fastest < 1.15f, name + ": no frame jumps ahead (fastest " + std::to_string(result.fastest) + ")");
        check(result.slowest_turn > 0.85f && result.fastest_turn < 1.15f,
              name + ": it turns evenly (" + std::to_string(result.slowest_turn) + " to " +
                  std::to_string(result.fastest_turn) + ")");
    }
}

/// What the test above guards against: a body shown at its raw steps stands still in some frames.
void test_raw_body_steps_stall(rtti::context& ctx)
{
    std::printf("test_raw_body_steps_stall\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, false, 0.02f);
    fx.begin();
    frames.launch();
    const auto result = glide(frames, 60.0f, 2.0f);
    check(result.slowest < 0.2f, "raw steps leave frames without travel");
}

struct body_fixed_update_probe
{
    void on_fixed_update(rtti::context& /*ctx*/, delta_t /*step*/)
    {
        ++updates;
        const float gap = math::distance(frames->transform.get_position_global(),
                                         frames->body.get_motion().step_end_position);
        widest_gap = std::max(widest_gap, gap);
    }

    body_frames* frames{};
    int updates{};
    float widest_gap{};
};

void test_a_fixed_update_reads_the_body_pose(rtti::context& ctx)
{
    std::printf("test_a_fixed_update_reads_the_body_pose\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch();
    body_fixed_update_probe probe;
    probe.frames = &frames;
    auto sentinel = std::make_shared<int>(0);
    ctx.get_cached<events>().on_frame_fixed_update.connect(sentinel, &probe, &body_fixed_update_probe::on_fixed_update);
    for(int frame = 0; frame < 60; ++frame)
    {
        frames.advance(1.0f / 60.0f);
    }
    sentinel.reset();
    check(probe.updates > 40, "the fixed update runs");
    check(probe.widest_gap < 1e-4f, "a fixed update reads the pose the last step ended at");
}

void test_a_teleported_body_does_not_smear(rtti::context& ctx)
{
    std::printf("test_a_teleported_body_does_not_smear\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch();
    const float frame_seconds = 1.0f / 60.0f;
    for(int frame = 0; frame < 40; ++frame)
    {
        frames.advance(frame_seconds);
    }
    const math::vec3 written{-6.0f, 5.0f, 3.0f};
    frames.transform.set_position_global(written);
    float furthest_step = 0.0f;
    math::vec3 previous = written;
    for(int frame = 0; frame < 30; ++frame)
    {
        frames.advance(frame_seconds);
        const math::vec3 position = frames.transform.get_position_global();
        furthest_step = std::max(furthest_step, math::distance(position, previous));
        previous = position;
    }
    check(furthest_step < glide_speed * frame_seconds * 2.5f, "no frame lies on the way to where a script put it");
    check_near(frames.body.get_motion().step_end_position.z, written.z, 1e-3f, "the body went there too");
    check(previous.x > written.x, "and glides on from there");
}

void test_body_interpolation_turns_off_cleanly(rtti::context& ctx)
{
    std::printf("test_body_interpolation_turns_off_cleanly\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch();
    const float frame_seconds = 1.0f / 60.0f;
    frames.advance_frames(31, frame_seconds);
    const math::vec3 truth = frames.body.get_motion().step_end_position;
    check(frames.transform.get_position_global().x < truth.x, "while interpolating the transform trails the body");
    frames.body.set_interpolate(false);
    // No step falls due in this frame, so only ending the interpolation can move the transform.
    frames.advance_without_a_step();
    check(math::distance(frames.transform.get_position_global(), truth) < 1e-5f,
          "turned off, it goes to where the body is at once");
    check(!frames.body.get_motion().is_tracked, "and the body is no longer tracked");
    frames.advance_frames(5, frame_seconds);
    check(frames.transform.get_position_global().x > truth.x, "and it moves on with the body");
}

/// Runs an action from inside one fixed update, as a script's FixedUpdate would.
struct fixed_update_action
{
    void on_fixed_update(rtti::context& /*ctx*/, delta_t /*step*/)
    {
        ++updates;
        if(updates == at_update)
        {
            action();
        }
    }

    std::function<void()> action;
    int at_update{1};
    int updates{};
};

/// Runs a frame that holds at least one step, with an action in the first step's fixed update.
void advance_with_fixed_update_action(body_frames& frames, const std::function<void()>& action)
{
    fixed_update_action probe;
    probe.action = action;
    auto sentinel = std::make_shared<int>(0);
    frames.fx.ctx.get_cached<events>().on_frame_fixed_update.connect(sentinel,
                                                                    &probe,
                                                                    &fixed_update_action::on_fixed_update);
    frames.advance(frames.step_seconds);
    sentinel.reset();
    check(probe.updates > 0, "the fixed update runs");
}

/// Interpolation turned off inside a fixed step: the transform keeps the pose the step wrote, never a stale one.
void test_interpolation_ends_inside_a_fixed_step(rtti::context& ctx)
{
    std::printf("test_interpolation_ends_inside_a_fixed_step\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch();
    const float frame_seconds = 1.0f / 60.0f;
    frames.advance_frames(31, frame_seconds);
    advance_with_fixed_update_action(frames,
                                     [&]()
                                     {
                                         frames.body.set_interpolate(false);
                                     });
    const float stepped_x = frames.transform.get_position_global().x;
    frames.advance_without_a_step();
    check(frames.transform.get_position_global().x >= stepped_x - 1e-5f, "the transform does not go back a step");
    check(!frames.body.get_motion().is_tracked, "and the body is no longer tracked");
    frames.advance_frames(5, frame_seconds);
    check(frames.transform.get_position_global().x > stepped_x, "and it moves on with the body");
}

/**
 * An arrow that sticks: a fixed update makes the body kinematic and places it. The transform stays where it was put,
 * instead of going back to where the last step had left the dynamic body.
 */
void test_a_body_stopped_inside_a_fixed_step_stays_put(rtti::context& ctx)
{
    std::printf("test_a_body_stopped_inside_a_fixed_step_stays_put\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch();
    const float frame_seconds = 1.0f / 60.0f;
    frames.advance_frames(31, frame_seconds);
    const math::vec3 hit_point{-8.0f, 6.0f, 1.0f};
    advance_with_fixed_update_action(frames,
                                     [&]()
                                     {
                                         frames.body.set_body_type(rigidbody_type::kinematic);
                                         frames.transform.set_position_global(hit_point);
                                     });
    float widest_drift = 0.0f;
    for(int frame = 0; frame < 10; ++frame)
    {
        frames.advance(frame_seconds);
        widest_drift = std::max(widest_drift, math::distance(frames.transform.get_position_global(), hit_point));
    }
    check(widest_drift < 1e-4f, "a body made kinematic and placed inside a fixed step stays where it was placed");
    check(!frames.body.get_motion().is_tracked, "and the body is no longer tracked");
}

/**
 * Writes in the parent's space after the frame was shown, as a script's Update makes them: each teleports the body
 * like a world-space write.
 */
void test_local_writes_teleport_the_body(rtti::context& ctx)
{
    std::printf("test_local_writes_teleport_the_body\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch(glide_speed, 0.0f);
    const float frame_seconds = 1.0f / 60.0f;
    frames.advance_frames(40, frame_seconds);

    const math::vec3 spawn{-6.0f, 5.0f, 3.0f};
    frames.transform.set_position_local(spawn);
    float furthest_step = 0.0f;
    math::vec3 previous = spawn;
    for(int frame = 0; frame < 30; ++frame)
    {
        frames.advance(frame_seconds);
        const math::vec3 position = frames.transform.get_position_global();
        furthest_step = std::max(furthest_step, math::distance(position, previous));
        previous = position;
    }
    check(furthest_step < glide_speed * frame_seconds * 2.5f, "no frame lies on the way to a local position");
    check_near(frames.body.get_motion().step_end_position.z, spawn.z, 1e-3f, "the body went to the local position");
    check(previous.x > spawn.x, "and glides on from there");

    const math::quat turned = math::angleAxis(math::radians(90.0f), math::vec3{1.0f, 0.0f, 0.0f});
    frames.transform.set_rotation_local(turned);
    frames.advance_frames(5, frame_seconds);
    check(get_angle_between(frames.body.get_motion().step_end_rotation, turned) < 1e-3f,
          "the body turns to a local rotation");

    const float scale = 2.0f;
    const float box_half_height = 0.5f;
    const float cast_height = 10.0f;
    frames.transform.set_scale_local(math::vec3{scale});
    frames.advance_frames(5, frame_seconds);
    const math::vec3 above = frames.body.get_motion().step_end_position + math::vec3{0.0f, cast_height, 0.0f};
    const auto hit = fx.backend->ray_cast(above, {0.0f, -1.0f, 0.0f}, cast_height * 2.0f, everything, false);
    check(hit.has_value() && hit->entity == frames.glider.entity(), "a ray from above hits the body");
    if(hit)
    {
        check_near(hit->distance, cast_height - box_half_height * scale, 0.05f, "a local scale rescales the collider");
    }
}

/// A parent that moves every frame carries an interpolated body along, and the body keeps its own travel.
void test_a_moving_parent_carries_the_body(rtti::context& ctx)
{
    std::printf("test_a_moving_parent_carries_the_body\n");
    sim_fixture fx(ctx);
    auto platform = fx.spawn("platform", {0.0f, 0.0f, 0.0f});
    body_frames frames(fx, true, 0.02f);
    frames.transform.set_parent(platform, true);
    fx.begin();
    frames.launch(glide_speed, 0.0f);
    auto& platform_transform = platform.get<transform_component>();
    const float platform_speed = 2.0f;
    const float frame_seconds = 1.0f / 60.0f;
    const math::vec3 start = frames.transform.get_position_global();
    float time = 0.0f;
    for(int frame = 0; frame < 120; ++frame)
    {
        frames.advance(frame_seconds);
        time += frame_seconds;
        platform_transform.set_position_global({0.0f, 0.0f, platform_speed * time});
    }
    const math::vec3 position = frames.transform.get_position_global();
    const float step_travel = glide_speed * frames.step_seconds;
    check_near(position.x - start.x,
               glide_speed * time,
               step_travel * 1.5f,
               "a body on a moving parent keeps its travel");
    check_near(position.z - start.z, platform_speed * time, 1e-3f, "and the parent carries it along");
}

/// A body that falls asleep is shown where it rests, and nothing rewrites its transform while it sleeps.
void test_a_sleeping_body_stays_clean(rtti::context& ctx)
{
    std::printf("test_a_sleeping_body_stays_clean\n");
    const int max_frames_to_sleep = 600;
    const float frame_seconds = 1.0f / 60.0f;
    const float step_seconds = 0.02f;
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto crate = fx.spawn_box("crate", {0.0f, 2.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto& body = crate.get<physics_component>();
    auto& transform = crate.get<transform_component>();
    body.set_interpolate(true);
    fx.begin();
    fixed_step_runner runner;
    for(int frame = 0; frame < max_frames_to_sleep && !body.is_sleeping(); ++frame)
    {
        runner.advance(fx.ctx, *fx.backend, frame_seconds, step_seconds, max_fixed_steps);
    }
    check(body.is_sleeping(), "the body falls asleep");
    transform.set_dirty(dirty_ids::render_change, false);
    for(int frame = 0; frame < 60; ++frame)
    {
        runner.advance(fx.ctx, *fx.backend, frame_seconds, step_seconds, max_fixed_steps);
    }
    check(!transform.is_dirty(dirty_ids::render_change), "nothing rewrites a sleeping body's transform");
    check(transform.get_position_global() == body.get_motion().step_end_position, "it is shown where it rests");

    const float rest_y = transform.get_position_global().y;
    const float lift_impulse = 4.0f;
    fx.backend->apply_force(body, {0.0f, lift_impulse, 0.0f}, force_mode::impulse);
    for(int frame = 0; frame < 10; ++frame)
    {
        runner.advance(fx.ctx, *fx.backend, frame_seconds, step_seconds, max_fixed_steps);
    }
    check(transform.get_position_global().y > rest_y + 0.1f, "a woken body is shown moving again");
}

/// 4 mm and about 0.6 degrees per 20 ms step.
constexpr float slow_glide_speed = 0.2f;
constexpr float slow_spin_speed = 0.5f;

/// A body that moves this little in a step still moves evenly: the step poses are exact.
void test_a_slow_glide_is_even(rtti::context& ctx)
{
    std::printf("test_a_slow_glide_is_even\n");
    sim_fixture fx(ctx);
    body_frames frames(fx, true, 0.02f);
    fx.begin();
    frames.launch(slow_glide_speed, slow_spin_speed);
    const auto result = glide(frames, 60.0f, 2.0f);
    check(result.slowest > 0.85f && result.fastest < 1.15f,
          "a slow glide moves evenly (" + std::to_string(result.slowest) + " to " + std::to_string(result.fastest) +
              ")");
    check(result.slowest_turn > 0.85f && result.fastest_turn < 1.15f,
          "a slow spin turns evenly (" + std::to_string(result.slowest_turn) + " to " +
              std::to_string(result.fastest_turn) + ")");
}

void test_a_character_reads_its_ground(rtti::context& ctx)
{
    std::printf("test_a_character_reads_its_ground\n");
    constexpr float slope_degrees = 30.0f;
    const math::vec3 up{0.0f, 1.0f, 0.0f};
    sim_fixture fx(ctx);
    auto floor = fx.spawn_ground();
    auto ramp = spawn_ramp(fx, slope_degrees);
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    check(!cc.get_ground_entity() && cc.get_ground_normal() == up, "before play a character stands on nothing");

    fx.begin();
    fx.step(60);
    check(cc.get_ground_entity() == floor, "on the floor it stands on the floor");
    check(cc.get_ground_normal().y > 0.99f, "the floor faces up");

    walk_character(fx, hero, {slope_walk_per_step, 0.0f, 0.0f}, 150);
    fx.step(10);
    check(cc.get_ground_entity() == ramp, "up the ramp it stands on the ramp");
    const math::vec3 normal = cc.get_ground_normal();
    check_near(math::degrees(std::acos(normal.y)), slope_degrees, 3.0f, "the ground normal gives the slope");
    check(normal.x < -0.4f, "the ground normal leans down the slope");

    fx.backend->jump_character(cc, {0.0f, 6.0f, 0.0f});
    fx.step(5);
    check(!cc.is_grounded() && !cc.get_ground_entity() && cc.get_ground_normal() == up, "in the air it stands on nothing");
    fx.step(settle_steps);
    check(cc.get_ground_entity() == ramp, "it lands on the ramp again");

    fx.forget(ramp);
    scene::destroy_entity(ramp);
    check(!cc.get_ground_entity(), "a destroyed ground is no ground entity");
}

/// @return How far a character that walks into a crate at 3 m/s for 3 seconds moves it.
auto measure_push(rtti::context& ctx, float crate_mass, float strength) -> math::vec3
{
    sim_fixture fx(ctx);
    fx.spawn_ground();
    const math::vec3 crate_start{2.0f, 0.5f, 0.0f};
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    auto crate = fx.spawn_box("crate", crate_start, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, crate_mass);
    hero.get<character_controller_component>().set_push_strength(strength);
    fx.begin();
    fx.step(60);
    walk_character(fx, hero, {3.0f * step_seconds, 0.0f, 0.0f}, 180);
    return fx.position_of(crate) - crate_start;
}

void test_push_strength(rtti::context& ctx)
{
    std::printf("test_push_strength\n");
    const float strength = character_controller_component{}.get_push_strength();
    const auto label = [](const char* text, const math::vec3& moved)
    {
        return std::string(text) + ", moved " + std::to_string(moved.x) + ", rose " + std::to_string(moved.y);
    };
    const math::vec3 light = measure_push(ctx, 10.0f, strength);
    check(light.x > 5.0f && light.x < 9.0f, label("a light crate goes ahead of the walk", light));
    const math::vec3 heavy = measure_push(ctx, 200.0f, strength);
    check(std::abs(heavy.x) < 0.1f, label("a heavy crate stays where it is", heavy));
    check(std::abs(heavy.y) < 0.1f, label("a heavy crate stays on the floor", heavy));
    const math::vec3 strong = measure_push(ctx, 200.0f, strength * 100.0f);
    check(strong.x > 5.0f, label("more strength pushes the heavy crate", strong));
    const math::vec3 none = measure_push(ctx, 10.0f, 0.0f);
    check(std::abs(none.x) < 0.1f, label("no strength pushes nothing", none));
}

/// A crate of several colliders takes the push of one body, and the body behind a wall takes none.
void test_push_reaches_one_body_once(rtti::context& ctx)
{
    std::printf("test_push_reaches_one_body_once\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    const math::vec3 pair_start{2.0f, 0.5f, 0.0f};
    auto pair = fx.spawn_box("pair", pair_start, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 150.0f);
    physics_box_shape half;
    half.extends = {1.0f, 1.0f, 0.5f};
    std::vector<physics_compound_shape> halves(2);
    half.center.z = -0.25f;
    halves[0].shape = half;
    half.center.z = 0.25f;
    halves[1].shape = half;
    pair.get<physics_component>().set_shapes(halves);
    auto pusher = fx.spawn_character("pusher", {0.0f, 1.2f, 0.0f});

    fx.spawn_box("wall", {2.0f, 1.0f, 8.0f}, {0.02f, 2.0f, 4.0f}, rigidbody_type::static_body);
    const math::vec3 hidden_start{2.52f, 0.5f, 8.0f};
    auto hidden = fx.spawn_box("hidden", hidden_start, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 5.0f);
    auto walker = fx.spawn_character("walker", {0.0f, 1.2f, 8.0f});
    fx.begin();
    fx.step(60);
    for(int i = 0; i < 180; ++i)
    {
        fx.backend->move_character(walker.get<character_controller_component>(), {3.0f * step_seconds, 0.0f, 0.0f});
        fx.backend->move_character(pusher.get<character_controller_component>(), {3.0f * step_seconds, 0.0f, 0.0f});
        fx.step(1);
    }
    const float pair_moved = math::length(fx.position_of(pair) - pair_start);
    check(pair_moved < 0.1f, "two colliders share the push of one body, moved " + std::to_string(pair_moved));
    const float hidden_moved = math::length(fx.position_of(hidden) - hidden_start);
    check(hidden_moved < 0.05f, "a wall keeps the push from what is behind it, moved " + std::to_string(hidden_moved));
}

/// @return How far a loose ramp of 30 degrees, on rails along x, slides while a character walks on it.
auto measure_ramp_slide(rtti::context& ctx, float mass, float strength, float walk) -> float
{
    sim_fixture fx(ctx);
    auto ramp = fx.spawn_box("ramp", {0.0f, 0.0f, 0.0f}, {12.0f, 0.5f, 6.0f}, rigidbody_type::dynamic, mass);
    ramp.get<transform_component>().set_rotation_global(
        math::angleAxis(math::radians(30.0f), math::vec3{0.0f, 0.0f, 1.0f}));
    auto& body = ramp.get<physics_component>();
    body.set_is_using_gravity(false);
    body.set_freeze_rotation({true, true, true});
    body.set_freeze_position({false, true, true});
    auto hero = fx.spawn_character("hero", {0.0f, 1.6f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    cc.set_push_strength(strength);
    fx.begin();
    fx.step(60);
    body.set_velocity({});
    fx.step(1);
    const float start = fx.position_of(ramp).x;
    walk_character(fx, hero, {walk * step_seconds, 0.0f, 0.0f}, 20);
    check(cc.get_ground_entity() == ramp, "the character stays on the ramp");
    return fx.position_of(ramp).x - start;
}

/// Ground that can move is walked on, not walked into.
void test_a_walk_leaves_a_loose_ramp(rtti::context& ctx)
{
    std::printf("test_a_walk_leaves_a_loose_ramp\n");
    const float strength = character_controller_component{}.get_push_strength();
    const float stood_on = measure_ramp_slide(ctx, 200.0f, 0.0f, 0.0f);
    const float down = measure_ramp_slide(ctx, 200.0f, 0.0f, -3.0f);
    check_near(down, stood_on, 0.05f, "a walk down a ramp presses on it no more than standing does");
    const float weak = measure_ramp_slide(ctx, 20.0f, 0.0f, 3.0f);
    const float strong = measure_ramp_slide(ctx, 20.0f, strength, 3.0f);
    check_near(strong, weak, 0.05f, "a walk up a ramp does not push it away");
}

/// A walk of less than the gap to a body still presses on it in every step.
void test_a_slow_walk_pushes_evenly(rtti::context& ctx)
{
    std::printf("test_a_slow_walk_pushes_evenly\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    const math::vec3 start{1.1f, 0.5f, 0.0f};
    auto crate = fx.spawn_box("crate", start, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 60.0f);
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    fx.begin();
    fx.step(60);
    float farthest = fx.position_of(hero).x;
    float farthest_back = 0.0f;
    for(int i = 0; i < 360; ++i)
    {
        fx.backend->move_character(cc, {0.25f * step_seconds, 0.0f, 0.0f});
        fx.step(1);
        const float now = fx.position_of(hero).x;
        farthest_back = std::max(farthest_back, farthest - now);
        farthest = std::max(farthest, now);
    }
    const float moved = fx.position_of(crate).x - start.x;
    check(moved > 0.7f, "a slow walk moves the crate, moved " + std::to_string(moved));
    check(farthest_back < 0.002f, "the character does not twitch back, by " + std::to_string(farthest_back));
}

/// A knockback goes on through what gives way and beside the character's own jump.
void test_knockback_ends_at_what_stops_it(rtti::context& ctx)
{
    std::printf("test_knockback_ends_at_what_stops_it\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    fx.spawn_box("carton", {1.1f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 0.5f);
    fx.spawn_box("safe", {0.0f, 1.0f, 8.0f}, {1.0f, 2.0f, 2.0f}, rigidbody_type::dynamic, 200.0f);
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    fx.begin();
    fx.step(60);
    fx.backend->apply_impulse_character(cc, {6.0f, 0.0f, 0.0f});
    fx.step(60);
    const float slid = fx.position_of(hero).x;
    check(slid > 0.7f, "an empty carton does not stop a knockback, slid " + std::to_string(slid));

    fx.backend->warp_character(cc, {-1.5f, 1.0f, 8.0f});
    fx.step(5);
    fx.backend->apply_impulse_character(cc, {6.0f, 0.0f, 0.0f});
    fx.step(10);
    check(std::abs(cc.get_velocity().x) < 0.5f, "a body too heavy to push does");

    fx.backend->warp_character(cc, {0.0f, 1.0f, -8.0f});
    fx.step(5);
    fx.backend->jump_character(cc, {5.0f, 5.0f, 0.0f});
    fx.step(2);
    fx.backend->apply_impulse_character(cc, {-6.0f, 0.0f, 0.0f});
    fx.step(10);
    check_near(cc.get_velocity().x, -1.0f, 0.1f, "a knockback against a jump takes its full speed from it");

    fx.step(settle_steps);
    fx.backend->jump_character(cc, {4.0f, 5.0f, 0.0f});
    fx.step(2);
    const float rise = cc.get_velocity().y;
    fx.backend->apply_impulse_character(cc, {0.0f, 1.0f, 0.0f});
    fx.step(1);
    check_near(cc.get_velocity().y, rise + 1.0f, 0.3f, "a lift in a jump adds to its rise");
    check_near(cc.get_velocity().x, 4.0f, 0.1f, "and keeps its way");

    fx.step(settle_steps);
    fx.backend->apply_impulse_character(cc, {6.0f, 0.0f, 0.0f});
    fx.step(2);
    fx.backend->warp_character(cc, {0.0f, 1.0f, -8.0f});
    fx.step(30);
    check_near(fx.position_of(hero).x, 0.0f, 0.01f, "a warp leaves the knockback behind");

    fx.backend->apply_impulse_character(cc, {6.0f, 0.0f, 0.0f});
    fx.step(2);
    const float left_at = fx.position_of(hero).x;
    hero.remove<active_component>();
    fx.step(2);
    hero.emplace<active_component>();
    fx.step(30);
    check_near(fx.position_of(hero).x, left_at, 0.01f, "a character turned off comes back at rest");
}

void test_knockback(rtti::context& ctx)
{
    std::printf("test_knockback\n");
    const math::vec3 push{6.0f, 0.0f, 0.0f};
    sim_fixture fx(ctx);
    fx.spawn_ground();
    fx.spawn_box("wall", {-6.0f, 2.0f, 0.0f}, {1.0f, 4.0f, 20.0f}, rigidbody_type::static_body);
    auto hero = fx.spawn_character("hero", {0.0f, 1.2f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    fx.begin();
    fx.step(60);

    fx.backend->apply_impulse_character(cc, push);
    fx.step(5);
    check(cc.is_grounded(), "a sideways push keeps the character on the ground");
    check(cc.get_velocity().x > 3.0f && cc.get_velocity().x < 5.0f, "the push slows down on the ground");
    fx.step(60);
    // v^2 / 2a: 6 m/s against 20 m/s per second.
    check_near(fx.position_of(hero).x, 0.9f, 0.15f, "a push slides the character and stops");
    check(cc.get_velocity().x == 0.0f, "nothing of the push is left");

    fx.backend->warp_character(cc, {0.0f, 1.0f, 0.0f});
    fx.step(5);
    fx.backend->apply_impulse_character(cc, push);
    const auto walk = walk_character(fx, hero, {0.0f, 0.0f, 0.02f}, 60);
    check_near(walk.end.x, 0.9f, 0.15f, "a walk does not stop the push");
    check_near(walk.end.z, 1.2f, 0.1f, "the push does not stop a walk");

    fx.backend->warp_character(cc, {0.0f, 1.0f, 0.0f});
    fx.step(5);
    fx.backend->apply_impulse_character(cc, {4.0f, 5.0f, 0.0f});
    fx.step(20);
    check(!cc.is_grounded(), "an upward push lifts the character");
    check_near(cc.get_velocity().x, 4.0f, 0.1f, "in the air the push keeps its speed");
    fx.step(settle_steps);
    check(cc.is_grounded() && fx.position_of(hero).x > 3.0f, "it lands farther along");
    check(cc.get_velocity().x == 0.0f, "and slides to a stop");

    cc.set_linear_damping(0.5f);
    fx.backend->apply_impulse_character(cc, {4.0f, 5.0f, 0.0f});
    fx.step(30);
    check(!cc.is_grounded(), "the damped push is still in the air");
    check_near(cc.get_velocity().x, 4.0f * std::pow(0.5f, 30.0f * step_seconds), 0.1f, "damping slows a push once a step");
    cc.set_linear_damping(0.0f);
    fx.step(settle_steps);

    fx.backend->warp_character(cc, {-4.0f, 1.0f, 0.0f});
    cc.set_knockback_friction(0.0f);
    fx.step(5);
    fx.backend->apply_impulse_character(cc, {-6.0f, 0.0f, 2.0f});
    fx.step(60);
    check_near(fx.position_of(hero).x, -5.0f, 0.1f, "a wall stops the push");
    check_near(cc.get_velocity().x, 0.0f, 0.05f, "the part into the wall is gone");
    check_near(cc.get_velocity().z, 2.0f, 0.1f, "the part along the wall goes on");
    fx.backend->set_character_linear_velocity(cc, {});
    fx.step(2);
    check(cc.get_velocity() == math::vec3{0.0f}, "setting the velocity ends the push");
}

void test_knockback_up_a_slope(rtti::context& ctx, float step_height)
{
    std::printf("test_knockback_up_a_slope, step height %.1f\n", step_height);
    sim_fixture fx(ctx);
    fx.spawn_ground();
    spawn_ramp(fx, 20.0f);
    auto hero = fx.spawn_character("hero", {ramp_foot_x + 2.0f, 3.0f, 0.0f});
    auto& cc = hero.get<character_controller_component>();
    cc.set_step_height(step_height);
    fx.begin();
    fx.step(settle_steps);
    const math::vec3 start = fx.position_of(hero);
    fx.backend->apply_impulse_character(cc, {6.0f, 0.0f, 0.0f});
    fx.step(60);
    check_near(fx.position_of(hero).x - start.x, 0.9f, 0.25f, "a slope it can walk up does not stop the push");
    check(fx.position_of(hero).y > start.y + 0.15f, "the push goes up the slope");
}

// --- moving ground ----------------------------------------------------------------------------

/// Where a platform is at a time.
using platform_path = std::function<void(transform_component& platform, float time)>;

const math::vec3 platform_start{0.0f, -0.5f, 0.0f};
constexpr float ride_frame_seconds = 1.0f / 60.0f;

auto move_steadily(const math::vec3& velocity) -> platform_path
{
    return [velocity](transform_component& platform, float time)
    {
        platform.set_position_global(platform_start + velocity * time);
    };
}

/// The path of a platform that something else than the scene moves, or nothing.
void stay(transform_component& /*platform*/, float /*time*/)
{
}

struct platform_scene
{
    explicit platform_scene(rtti::context& ctx,
                            const math::vec3& hero_position = {2.0f, 1.2f, 0.0f},
                            rigidbody_type type = rigidbody_type::kinematic)
        : fx(ctx)
        , platform(fx.spawn_box("platform", platform_start, {8.0f, 1.0f, 8.0f}, type, 100.0f))
        , hero(fx.spawn_character("hero", hero_position))
        , frames(fx, hero, 0.02f)
    {
    }

    void begin()
    {
        fx.begin();
        frames.settle();
    }

    /// One frame: the animation, the steps, the scripts' Update, their LateUpdate. One of them moves the platform.
    void advance(const platform_path& path, float frame_seconds)
    {
        time += frame_seconds;
        move_at(ride_moment::before_steps, path);
        frames.advance(frame_seconds);
        move_at(ride_moment::update, path);
        frames.end_scripts(frame_seconds);
        move_at(ride_moment::late_update, path);
        frames.runner.show_riders(fx.ctx, *fx.backend, ride_moment::late_update, frame_seconds);
    }

    void run(const platform_path& path, int frames_to_run)
    {
        for(int frame = 0; frame < frames_to_run; ++frame)
        {
            advance(path, ride_frame_seconds);
        }
    }

    void move_at(ride_moment moment, const platform_path& path)
    {
        if(moment == moved_at)
        {
            path(platform.get<transform_component>(), time);
        }
    }

    /// Where the character is drawn on the platform.
    auto get_place() const -> math::vec3
    {
        return math::vec3(platform.get<transform_component>().get_transform_global().inverse_transform_coord(
            hero.get<transform_component>().get_position_global()));
    }

    sim_fixture fx;
    entt::handle platform;
    entt::handle hero;
    character_frames frames;
    float time{};
    ride_moment moved_at{ride_moment::update};
};

struct ride_result
{
    /// How far the character got from its place on the platform, and how far it moved on it in one frame, as drawn.
    float slip{};
    float shake{};
    bool is_always_grounded{true};
};

auto ride_platform(platform_scene& scene, const platform_path& path, float frames_per_second, float seconds)
    -> ride_result
{
    ride_result result;
    const math::vec3 start = scene.get_place();
    math::vec3 previous = start;
    const float end = scene.time + seconds;
    for(int frame = 0; scene.time < end; ++frame)
    {
        scene.advance(path, get_jittered_frame_seconds(frames_per_second, frame));
        const math::vec3 place = scene.get_place();
        result.slip = std::max(result.slip, math::distance(place, start));
        result.shake = std::max(result.shake, math::distance(place, previous));
        result.is_always_grounded = result.is_always_grounded && scene.frames.cc.is_grounded();
        previous = place;
    }
    return result;
}

void check_ride(const ride_result& ride, const std::string& name)
{
    check(ride.slip < 0.01f, name + ": the character keeps its place (" + std::to_string(ride.slip) + " m)");
    check(ride.shake < 0.002f, name + ": it is drawn still on it (" + std::to_string(ride.shake) + " m)");
    check(ride.is_always_grounded, name + ": it stays on the ground");
}

struct platform_case
{
    const char* name;
    platform_path path;
};

auto make_platform_cases() -> std::vector<platform_case>
{
    const auto swing = [](transform_component& platform, float time)
    {
        platform.set_position_global(platform_start + math::vec3{2.0f * std::sin(2.0f * time), 0.0f, 0.0f});
    };
    const auto turn = [](transform_component& platform, float time)
    {
        platform.set_rotation_global(math::angleAxis(1.5f * time, math::vec3{0.0f, 1.0f, 0.0f}));
    };
    return {{"sideways", move_steadily({3.0f, 0.0f, 0.0f})},
            {"slowly", move_steadily({0.2f, 0.1f, 0.0f})},
            {"up", move_steadily({0.0f, 2.0f, 0.0f})},
            {"down", move_steadily({0.0f, -6.0f, 0.0f})},
            {"up and sideways", move_steadily({2.0f, 1.0f, 0.0f})},
            {"to and fro", swing},
            {"round", turn}};
}

void test_a_platform_carries_the_character(rtti::context& ctx)
{
    std::printf("test_a_platform_carries_the_character\n");
    for(const auto& ride : make_platform_cases())
    {
        for(const float frames_per_second : {60.0f, 144.0f, 30.0f})
        {
            platform_scene scene(ctx);
            scene.begin();
            const std::string rate = " at " + std::to_string(int(frames_per_second)) + " fps";
            check_ride(ride_platform(scene, ride.path, frames_per_second, 2.0f),
                       std::string("a platform that goes ") + ride.name + rate);
        }
    }
}

/// An animation moves the platform before the steps, a follow script after every other.
void test_a_platform_moved_at_another_time(rtti::context& ctx)
{
    std::printf("test_a_platform_moved_at_another_time\n");
    for(const auto& ride : make_platform_cases())
    {
        for(const ride_moment moment : {ride_moment::before_steps, ride_moment::late_update})
        {
            platform_scene scene(ctx);
            scene.moved_at = moment;
            scene.begin();
            const char* mover = moment == ride_moment::before_steps ? "an animation moves " : "LateUpdate moves ";
            check_ride(ride_platform(scene, ride.path, 60.0f, 2.0f), std::string("a platform ") + mover + ride.name);
        }
    }
}

/// A fixed update moves the platform by whole steps: the character goes with it, not twice as far.
void test_a_platform_moved_in_fixed_updates(rtti::context& ctx)
{
    std::printf("test_a_platform_moved_in_fixed_updates\n");
    platform_scene scene(ctx);
    scene.begin();
    auto& platform = scene.platform.get<transform_component>();
    auto sentinel = std::make_shared<int>(0);
    ctx.get_cached<events>().on_frame_fixed_update.connect(
        sentinel,
        [&platform](rtti::context& /*ctx*/, delta_t step)
        {
            platform.set_position_global(platform.get_position_global() + math::vec3{3.0f * step.count(), 0.0f, 0.0f});
        });
    check_ride(ride_platform(scene, stay, 60.0f, 2.0f), "a platform moved in fixed updates");
    check_near(scene.frames.cc.get_ground_velocity().x, 3.0f, 0.01f, "its speed is the one it moves with");
}

/// A platform that is no kinematic body, but a static one a script moves all the same.
void test_a_moved_static_body_carries_the_character(rtti::context& ctx)
{
    std::printf("test_a_moved_static_body_carries_the_character\n");
    for(const float climb : {1.0f, -1.0f})
    {
        platform_scene scene(ctx, {2.0f, 1.2f, 0.0f}, rigidbody_type::static_body);
        scene.begin();
        const auto ride = ride_platform(scene, move_steadily({2.0f, climb, 0.0f}), 60.0f, 2.0f);
        check_ride(ride, "a static body a script moves");
    }
}

void test_a_character_without_interpolation_rides(rtti::context& ctx)
{
    std::printf("test_a_character_without_interpolation_rides\n");
    platform_scene scene(ctx);
    scene.frames.cc.set_interpolate(false);
    scene.begin();
    const auto ride = ride_platform(scene, move_steadily({3.0f, 1.0f, 0.0f}), 60.0f, 2.0f);
    // A step and a frame of the platform's travel.
    const float farthest = math::length(math::vec3{3.0f, 1.0f, 0.0f}) * (0.02f + ride_frame_seconds);
    check(ride.slip < farthest, "without interpolation it trails by a step (" + std::to_string(ride.slip) + ")");
    check(ride.is_always_grounded, "and stays on the ground");
}

/// The parent already takes the character along: the ground does not a second time.
void test_a_platform_does_not_carry_its_child_twice(rtti::context& ctx)
{
    std::printf("test_a_platform_does_not_carry_its_child_twice\n");
    for(const auto& ride : make_platform_cases())
    {
        platform_scene scene(ctx);
        scene.hero.get<transform_component>().set_parent(scene.platform, true);
        scene.begin();
        check_ride(ride_platform(scene, ride.path, 60.0f, 2.0f),
                   std::string("a child of a platform that goes ") + ride.name);
    }
}

/// A character that drops onto a moving platform is not drawn to jump as it lands.
void test_landing_on_a_moving_platform(rtti::context& ctx)
{
    std::printf("test_landing_on_a_moving_platform\n");
    platform_scene scene(ctx, {2.0f, 3.0f, 0.0f});
    scene.fx.begin();
    const float speed = 3.0f;
    float slowest = 0.0f;
    float fastest = 0.0f;
    float previous = scene.fx.position_of(scene.hero).x;
    for(int frame = 0; frame < 90; ++frame)
    {
        scene.advance(move_steadily({speed, 0.0f, 0.0f}), ride_frame_seconds);
        const float x = scene.fx.position_of(scene.hero).x;
        const float pace = (x - previous) / (speed * ride_frame_seconds);
        slowest = std::min(slowest, pace);
        fastest = std::max(fastest, pace);
        previous = x;
    }
    check(scene.frames.cc.is_grounded(), "it landed");
    check(slowest > -0.1f, "it never goes back (" + std::to_string(slowest) + ")");
    check(fastest < 1.5f, "nor jumps ahead (" + std::to_string(fastest) + ")");
}

void test_a_walk_on_a_platform_keeps_its_pace(rtti::context& ctx)
{
    std::printf("test_a_walk_on_a_platform_keeps_its_pace\n");
    platform_scene scene(ctx, {0.0f, 1.2f, -3.0f});
    scene.begin();
    const auto path = move_steadily({3.0f, 0.5f, 0.0f});
    const math::vec3 start = scene.get_place();
    float slowest = 1.0f;
    float fastest = 1.0f;
    float previous = start.z;
    for(int frame = 0; frame < 120; ++frame)
    {
        scene.advance(path, ride_frame_seconds);
        const float pace = (scene.get_place().z - previous) / (walk_speed * ride_frame_seconds);
        previous = scene.get_place().z;
        if(frame > 20)
        {
            slowest = std::min(slowest, pace);
            fastest = std::max(fastest, pace);
        }
        scene.frames.script_moves({0.0f, 0.0f, walk_speed * ride_frame_seconds});
    }
    check(slowest > 0.9f && fastest < 1.1f, "a walk on a platform is even");
    check_near(scene.get_place().x, start.x, 0.01f, "and goes where it is meant to");
}

void check_jump(platform_scene& scene, const platform_path& path, const std::string& name)
{
    ride_platform(scene, path, 60.0f, 0.5f);
    const math::vec3 start = scene.get_place();
    scene.fx.backend->jump_character(scene.frames.cc, {0.0f, 5.0f, 0.0f});
    float height = 0.0f;
    float shake = 0.0f;
    math::vec3 previous = start;
    for(int frame = 0; frame < 90; ++frame)
    {
        scene.advance(path, ride_frame_seconds);
        const math::vec3 place = scene.get_place();
        height = std::max(height, place.y - start.y);
        shake = std::max(shake, std::abs(place.x - previous.x));
        previous = place;
    }
    check_near(height, 1.25f, 0.12f, name + ": a jump is as high as on still ground");
    check(shake < 0.012f, name + ": it is not drawn to jump sideways");
    // The step that lands ends where it touches the ground, so it may cover less than the platform does.
    check_near(previous.x, start.x, 3.0f * 0.02f, name + ": it lands where it jumped");
    check(scene.frames.cc.is_grounded(), name + ": and stands again");
}

/// The speed of the platform stays with a character that jumps: it comes down where it jumped. A child of the platform
/// goes on moving with it as it is.
void test_a_jump_from_a_platform(rtti::context& ctx)
{
    std::printf("test_a_jump_from_a_platform\n");
    for(const auto& ride : {platform_case{"sideways", move_steadily({3.0f, 0.0f, 0.0f})},
                            platform_case{"up", move_steadily({0.0f, 2.0f, 0.0f})},
                            platform_case{"down", move_steadily({0.0f, -2.0f, 0.0f})}})
    {
        for(const bool is_child : {false, true})
        {
            platform_scene scene(ctx);
            if(is_child)
            {
                scene.hero.get<transform_component>().set_parent(scene.platform, true);
            }
            scene.begin();
            check_jump(scene, ride.path, std::string(ride.name) + (is_child ? ", a child" : ""));
        }
    }
}

/// A deck and a character that both go with a ship, which has no body: a jump comes down where it left the deck.
void test_a_jump_on_a_ship(rtti::context& ctx)
{
    std::printf("test_a_jump_on_a_ship\n");
    for(const auto& ride : {platform_case{"sideways", move_steadily({3.0f, 0.0f, 0.0f})},
                            platform_case{"up", move_steadily({0.0f, 2.0f, 0.0f})}})
    {
        platform_scene scene(ctx);
        const entt::handle ship = scene.fx.spawn("ship", platform_start);
        const entt::handle deck = scene.platform;
        deck.get<transform_component>().set_parent(ship, true);
        scene.hero.get<transform_component>().set_parent(ship, true);
        scene.begin();
        scene.platform = ship;
        check_jump(scene, ride.path, std::string("on a ship that goes ") + ride.name);
        scene.platform = deck;
    }
}

/// Under a root that stands still a platform has a way of its own, and a jump keeps its speed.
void test_a_jump_under_a_still_root(rtti::context& ctx)
{
    std::printf("test_a_jump_under_a_still_root\n");
    platform_scene scene(ctx);
    const entt::handle root = scene.fx.spawn("root", {});
    scene.platform.get<transform_component>().set_parent(root, true);
    scene.hero.get<transform_component>().set_parent(root, true);
    scene.begin();
    check_jump(scene, move_steadily({3.0f, 0.0f, 0.0f}), "under a root");
}

/// The hull of a ship is ground of the ship for a character further down in it too.
void test_a_jump_on_a_hull(rtti::context& ctx)
{
    std::printf("test_a_jump_on_a_hull\n");
    platform_scene scene(ctx);
    const entt::handle hull =
        scene.fx.spawn_box("hull", {0.0f, 0.1f, 0.0f}, {8.0f, 0.2f, 8.0f}, rigidbody_type::static_body);
    const entt::handle crew = scene.fx.spawn("crew", platform_start);
    hull.get<transform_component>().set_parent(scene.platform, true);
    crew.get<transform_component>().set_parent(scene.platform, true);
    scene.hero.get<transform_component>().set_parent(crew, true);
    scene.begin();
    check_jump(scene, move_steadily({3.0f, 0.0f, 0.0f}), "on a hull");
}

/// A lift on a ship that has docked has a way of its own.
void test_a_jump_from_a_lift_of_a_docked_ship(rtti::context& ctx)
{
    std::printf("test_a_jump_from_a_lift_of_a_docked_ship\n");
    platform_scene scene(ctx);
    const entt::handle ship = scene.fx.spawn("ship", platform_start);
    const entt::handle lift = scene.platform;
    lift.get<transform_component>().set_parent(ship, true);
    scene.hero.get<transform_component>().set_parent(ship, true);
    scene.begin();
    scene.platform = ship;
    scene.run(move_steadily({3.0f, 0.0f, 0.0f}), 60);
    scene.run(stay, 10);
    scene.platform = lift;
    const math::vec3 docked_at = scene.fx.position_of(lift);
    const float docked_since = scene.time;
    const platform_path path = [&](transform_component& platform, float time)
    {
        platform.set_position_global(docked_at + math::vec3{3.0f * (time - docked_since), 0.0f, 0.0f});
    };
    check_jump(scene, path, "from a lift of a docked ship");
}

/// A character on a road that stands still, beside the platform it is a child of.
struct road_scene : platform_scene
{
    explicit road_scene(rtti::context& ctx)
        : platform_scene(ctx, {0.0f, 1.2f, 10.0f})
    {
        fx.spawn_box("road", {0.0f, -0.5f, 20.0f}, {60.0f, 1.0f, 24.0f}, rigidbody_type::static_body);
        hero.get<transform_component>().set_parent(platform, true);
    }
};

/// A parent that moves the character over still ground goes on moving it in a jump.
void test_a_jump_beside_a_moving_parent(rtti::context& ctx)
{
    std::printf("test_a_jump_beside_a_moving_parent\n");
    road_scene scene(ctx);
    scene.begin();
    check_jump(scene, move_steadily({3.0f, 0.0f, 0.0f}), "beside its parent");
}

/// A parent too slow to notice in a frame still takes the character over ground that stands still.
void test_a_slow_parent_over_still_ground(rtti::context& ctx)
{
    std::printf("test_a_slow_parent_over_still_ground\n");
    for(const bool is_interpolated : {true, false})
    {
        road_scene scene(ctx);
        scene.frames.cc.set_interpolate(is_interpolated);
        scene.begin();
        const float start = scene.fx.position_of(scene.hero).x;
        scene.run(move_steadily({0.04f, 0.0f, 0.0f}), 240);
        const float travel = scene.fx.position_of(scene.platform).x;
        check_near(scene.fx.position_of(scene.hero).x - start,
                   travel,
                   0.01f,
                   std::string(is_interpolated ? "an interpolated" : "a") + " character goes along with a slow parent");
    }
}

/// Ground that stands still has no speed for a character that lands on it, however fast its parent goes.
void test_landing_beside_a_moving_parent(rtti::context& ctx)
{
    std::printf("test_landing_beside_a_moving_parent\n");
    road_scene scene(ctx);
    scene.begin();
    const auto path = move_steadily({3.0f, 0.0f, 0.0f});
    scene.run(path, 10);
    scene.fx.backend->jump_character(scene.frames.cc, {0.0f, 5.0f, 0.0f});
    float fastest = 0.0f;
    bool was_in_the_air = false;
    // The path runs in the scripts' Update: what it reads is what the frame's steps left.
    const platform_path read_and_move = [&](transform_component& platform, float time)
    {
        was_in_the_air = was_in_the_air || !scene.frames.cc.is_grounded();
        fastest = std::max(fastest, math::length(scene.frames.cc.get_ground_velocity()));
        path(platform, time);
    };
    scene.run(read_and_move, 120);
    check(was_in_the_air && scene.frames.cc.is_grounded(), "the character jumped and landed");
    check(fastest < 0.01f, "still ground has no speed at a landing (" + std::to_string(fastest) + " m/s)");
}

/// A jump leaves a lift that goes down faster than the jump goes up.
void test_a_jump_from_a_fast_lift(rtti::context& ctx)
{
    std::printf("test_a_jump_from_a_fast_lift\n");
    platform_scene scene(ctx);
    scene.begin();
    const auto path = move_steadily({0.0f, -6.0f, 0.0f});
    scene.run(path, 30);
    const float start = scene.get_place().y;
    scene.fx.backend->jump_character(scene.frames.cc, {0.0f, 5.0f, 0.0f});
    float height = 0.0f;
    for(int frame = 0; frame < 120; ++frame)
    {
        scene.advance(path, ride_frame_seconds);
        height = std::max(height, scene.get_place().y - start);
    }
    check(height > 1.1f, "a jump leaves a lift that goes down fast (" + std::to_string(height) + " m)");
    check(scene.frames.cc.is_grounded(), "and it lands on the lift again");
}

/// Walking off a platform keeps its speed in the air.
void test_walking_off_a_platform(rtti::context& ctx)
{
    std::printf("test_walking_off_a_platform\n");
    platform_scene scene(ctx, {0.0f, 1.2f, 3.0f});
    scene.begin();
    const auto path = move_steadily({3.0f, 0.0f, 0.0f});
    int frame = 0;
    for(; frame < 60 && scene.frames.cc.is_grounded(); ++frame)
    {
        scene.advance(path, ride_frame_seconds);
        scene.frames.script_moves({0.0f, 0.0f, walk_speed * ride_frame_seconds});
    }
    check(!scene.frames.cc.is_grounded(), "the character walks off");
    scene.run(path, 6);
    const math::vec3 start = scene.fx.position_of(scene.hero);
    scene.run(path, 30);
    const math::vec3 travel = scene.fx.position_of(scene.hero) - start;
    check_near(travel.x, 1.5f, 0.1f, "in the air it goes on at the platform's speed");
}

/// What a platform takes the character into stops it.
void test_a_wall_stops_a_carried_character(rtti::context& ctx)
{
    std::printf("test_a_wall_stops_a_carried_character\n");
    platform_scene scene(ctx, {-1.0f, 1.2f, 0.0f});
    scene.fx.spawn_box("wall", {2.0f, 1.55f, 0.0f}, {1.0f, 3.0f, 8.0f}, rigidbody_type::static_body);
    scene.begin();
    const auto path = move_steadily({2.0f, 0.0f, 0.5f});
    float farthest = -10.0f;
    float physics_farthest = -10.0f;
    float shake = 0.0f;
    float previous = 0.0f;
    for(int frame = 0; frame < 120; ++frame)
    {
        scene.advance(path, ride_frame_seconds);
        const float x = scene.fx.position_of(scene.hero).x;
        farthest = std::max(farthest, x);
        physics_farthest = std::max(physics_farthest, scene.frames.cc.get_position().x);
        if(frame > 90)
        {
            shake = std::max(shake, std::abs(x - previous));
        }
        previous = x;
    }
    check(physics_farthest < 1.02f, "a wall stops a carried character");
    check(scene.fx.position_of(scene.hero).x < 1.02f, "and it is not drawn inside the wall");
    // The next step finds the wall: until then the character is drawn along with the platform.
    const float unseen_travel = 2.0f * (0.02f + ride_frame_seconds);
    check(farthest < 1.02f + unseen_travel, "nor far into it as it gets there (" + std::to_string(farthest) + ")");
    check(shake < 0.002f, "it is drawn still there (" + std::to_string(shake) + ")");
    check_near(scene.fx.position_of(scene.hero).z, 1.0f, 0.05f, "it slides along the wall with the platform");
}

/// A wall of the platform, a body of its own, moves out of the way of the character it stands before.
void test_a_platform_with_walls(rtti::context& ctx)
{
    std::printf("test_a_platform_with_walls\n");
    for(const float speed : {3.0f, -3.0f})
    {
        platform_scene scene(ctx, {2.0f, 1.2f, 0.0f});
        auto wall = scene.fx.spawn_box("wall", {3.05f, 1.5f, 0.0f}, {1.0f, 3.0f, 8.0f}, rigidbody_type::kinematic);
        wall.get<transform_component>().set_parent(scene.platform, true);
        scene.begin();
        check_ride(ride_platform(scene, move_steadily({speed, 0.0f, 0.0f}), 60.0f, 2.0f),
                   speed > 0.0f ? "a wall ahead that moves along" : "a wall behind that moves along");
    }
}

/// A crate that friction holds on the platform is not in the way of the character behind it.
void test_a_load_ahead_moves_along(rtti::context& ctx)
{
    std::printf("test_a_load_ahead_moves_along\n");
    platform_scene scene(ctx);
    auto crate = scene.fx.spawn_box("crate", {3.03f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 50.0f);
    scene.begin();
    auto& platform = scene.platform.get<transform_component>();
    float speed = 0.0f;
    auto sentinel = std::make_shared<int>(0);
    ctx.get_cached<events>().on_frame_fixed_update.connect(
        sentinel,
        [&](rtti::context& /*ctx*/, delta_t step)
        {
            speed = std::min(speed + 2.0f * step.count(), 3.0f);
            platform.set_position_global(platform.get_position_global() + math::vec3{speed * step.count(), 0.0f, 0.0f});
        });
    check_ride(ride_platform(scene, stay, 60.0f, 3.0f), "a crate ahead that moves along");
    const float place = scene.fx.position_of(crate).x - scene.fx.position_of(scene.platform).x;
    check_near(place, 3.03f, 0.05f, "friction holds the crate on the platform");
}

/// A scene whose platform is a body the simulation moves, free to slide on ice.
struct raft_scene : platform_scene
{
    raft_scene(rtti::context& ctx, const math::vec3& hero_position)
        : platform_scene(ctx, hero_position, rigidbody_type::dynamic)
        , body(platform.get<physics_component>())
    {
        const math::vec3 size{60.0f, 1.0f, 60.0f};
        auto floor = fx.spawn_box("floor", {0.0f, -1.5f, 0.0f}, size, rigidbody_type::static_body);
        auto ice = std::make_shared<physics_material>();
        ice->friction = 0.0f;
        const auto ice_asset = ctx.get_cached<asset_manager>().get_asset_from_instance("test/ice", ice);
        body.set_material(ice_asset);
        floor.get<physics_component>().set_material(ice_asset);
    }

    physics_component& body;
};

/// A body the simulation moves carries the character too, a child of it no farther.
void test_a_sliding_body_carries_the_character(rtti::context& ctx)
{
    std::printf("test_a_sliding_body_carries_the_character\n");
    for(const bool is_child : {false, true})
    {
        for(const bool is_interpolated : {false, true})
        {
            raft_scene scene(ctx, {1.0f, 1.2f, 0.0f});
            scene.body.set_interpolate(is_interpolated);
            if(is_child)
            {
                scene.hero.get<transform_component>().set_parent(scene.platform, true);
            }
            scene.begin();
            const math::vec3 before = scene.fx.position_of(scene.platform);
            scene.body.set_velocity({2.0f, 0.0f, 0.0f});
            const auto ride = ride_platform(scene, stay, 60.0f, 2.0f);
            const math::vec3 travel = scene.fx.position_of(scene.platform) - before;
            const std::string name = std::string(is_child ? "a child on " : "a character on ") +
                                     (is_interpolated ? "an interpolated body" : "a body");
            check_near(travel.x, 4.0f, 0.2f, name + " does not hold it back");
            // The kick reaches the body in the step after it: the character is one step late. A body drawn at its last
            // step is up to another one ahead.
            const float late = is_interpolated ? 0.06f : 0.1f;
            check(ride.slip < late, name + " keeps its place (" + std::to_string(ride.slip) + " m)");
        }
    }
}

/// A body that turns keeps the character at its distance from the axis.
void test_a_turning_body_carries_the_character(rtti::context& ctx)
{
    std::printf("test_a_turning_body_carries_the_character\n");
    raft_scene scene(ctx, {3.0f, 1.2f, 0.0f});
    scene.begin();
    const auto get_distance = [&scene]
    {
        const math::vec3 place = scene.get_place();
        return math::length(math::vec3{place.x, 0.0f, place.z});
    };
    const float start = get_distance();
    scene.body.set_angular_velocity({0.0f, 1.5f, 0.0f});
    scene.run(stay, 240);
    const float turned = math::length(scene.body.get_angular_velocity());
    check(turned > 0.5f, "the body still turns (" + std::to_string(turned) + ")");
    check_near(get_distance(), start, 0.02f, "a turning body does not send the character outward");
}

/// A script that places a body elsewhere leaves the character where it is, in the picture too.
void test_a_teleported_body_leaves_the_character(rtti::context& ctx)
{
    std::printf("test_a_teleported_body_leaves_the_character\n");
    for(const bool is_interpolated : {false, true})
    {
        raft_scene scene(ctx, {1.0f, 1.2f, 0.0f});
        scene.body.set_interpolate(is_interpolated);
        scene.begin();
        const float start = scene.fx.position_of(scene.hero).x;
        bool is_due = true;
        const auto jump = [&is_due](transform_component& platform, float /*time*/)
        {
            if(std::exchange(is_due, false))
            {
                platform.set_position_global(platform_start + math::vec3{20.0f, 0.0f, 0.0f});
            }
        };
        float farthest = 0.0f;
        for(int frame = 0; frame < 30; ++frame)
        {
            scene.advance(jump, ride_frame_seconds);
            farthest = std::max(farthest, std::abs(scene.fx.position_of(scene.hero).x - start));
        }
        check(farthest < 0.01f, "a teleported body leaves the character (" + std::to_string(farthest) + " m)");
    }
}

/// How far a character that walks for a second pushes a crate along a raft.
auto measure_push_on_a_raft(rtti::context& ctx, float raft_speed, float walk) -> float
{
    raft_scene scene(ctx, {0.0f, 1.2f, 0.0f});
    const math::vec3 beside{walk > 0.0f ? 1.2f : -1.2f, 0.5f, 0.0f};
    auto crate = scene.fx.spawn_box("crate", beside, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 20.0f);
    scene.begin();
    scene.body.set_velocity({raft_speed, 0.0f, 0.0f});
    crate.get<physics_component>().set_velocity({raft_speed, 0.0f, 0.0f});
    scene.run(stay, 6);
    const auto get_crate_place = [&]
    {
        return scene.fx.position_of(crate).x - scene.fx.position_of(scene.platform).x;
    };
    const float start = get_crate_place();
    for(int frame = 0; frame < 60; ++frame)
    {
        scene.frames.script_moves({walk * ride_frame_seconds, 0.0f, 0.0f});
        scene.advance(stay, ride_frame_seconds);
    }
    return get_crate_place() - start;
}

/// A character pushes what stands on the same body as it would on still ground, along with the ride and against it.
void test_a_push_on_a_moving_body(rtti::context& ctx)
{
    std::printf("test_a_push_on_a_moving_body\n");
    for(const float walk : {2.0f, -2.0f})
    {
        const float still = measure_push_on_a_raft(ctx, 0.0f, walk);
        const float moving = measure_push_on_a_raft(ctx, 3.0f, walk);
        check(std::abs(still) > 0.8f, "a walk pushes a crate (" + std::to_string(still) + " m)");
        check_near(moving, still, 0.25f, "and as far while the ground moves");
    }
}

/// A parent the simulation moves does not take a character off its place on still ground.
void test_a_moving_parent_leaves_the_character(rtti::context& ctx)
{
    std::printf("test_a_moving_parent_leaves_the_character\n");
    for(const bool is_interpolated : {true, false})
    {
        raft_scene scene(ctx, {0.0f, 0.2f, 12.0f});
        scene.frames.cc.set_interpolate(is_interpolated);
        scene.hero.get<transform_component>().set_parent(scene.platform, true);
        scene.begin();
        const float start = scene.fx.position_of(scene.hero).x;
        scene.body.set_velocity({2.0f, 0.0f, 0.0f});
        scene.run(stay, 60);
        check_near(scene.fx.position_of(scene.hero).x, start, 0.01f, "a parent slides away under its character");
    }
}

/// What stands on a body does not move it: not by standing on it, not by walking.
void test_a_character_leaves_the_body_under_it_in_place(rtti::context& ctx)
{
    std::printf("test_a_character_leaves_the_body_under_it_in_place\n");
    const math::quat tilt = math::angleAxis(math::radians(15.0f), math::vec3{0.0f, 0.0f, 1.0f});
    for(const float walk : {0.0f, 2.0f})
    {
        sim_fixture fx(ctx);
        auto slope = fx.spawn_box("slope", {0.0f, 0.0f, 0.0f}, {40.0f, 1.0f, 40.0f}, rigidbody_type::static_body);
        auto crate = fx.spawn_box("crate",
                                  tilt * math::vec3{0.0f, 1.01f, 0.0f},
                                  {4.0f, 1.0f, 4.0f},
                                  rigidbody_type::dynamic,
                                  50.0f);
        slope.get<transform_component>().set_rotation_global(tilt);
        crate.get<transform_component>().set_rotation_global(tilt);
        auto hero = fx.spawn_character("hero", tilt * math::vec3{0.0f, 1.51f, 0.0f} + math::vec3{0.0f, 1.1f, 0.0f});
        fx.begin();
        character_frames frames(fx, hero, 0.02f);
        frames.settle();
        const math::vec3 before = fx.position_of(crate);
        for(int frame = 0; frame < 120; ++frame)
        {
            frames.run_frame(ride_frame_seconds);
            const float direction = frame % 60 < 30 ? 1.0f : -1.0f;
            frames.script_moves({0.0f, 0.0f, direction * walk * ride_frame_seconds});
        }
        const float moved = math::distance(fx.position_of(crate), before);
        check(moved < 0.03f, "a crate on a slope stays under a character (" + std::to_string(moved) + " m)");
        check(frames.cc.is_grounded(), "and the character on it");
    }
}

/// A body that falls with a character on it.
void test_a_falling_body_carries_the_character(rtti::context& ctx)
{
    std::printf("test_a_falling_body_carries_the_character\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto crate = fx.spawn_box("crate", {0.0f, 6.0f, 0.0f}, {2.0f, 1.0f, 2.0f}, rigidbody_type::dynamic, 20.0f);
    auto hero = fx.spawn_character("hero", {0.0f, 7.55f, 0.0f});
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    float lowest = 10.0f;
    for(int frame = 0; frame < 180; ++frame)
    {
        frames.run_frame(ride_frame_seconds);
        lowest = std::min(lowest, fx.position_of(crate).y);
    }
    check_near(fx.position_of(crate).y, 0.5f, 0.03f, "the crate comes to rest on the ground");
    check_near(fx.position_of(hero).y, 2.0f, 0.03f, "and the character on the crate");
    check(lowest > 0.3f, "the character does not press the crate into the ground (" + std::to_string(lowest) + ")");
}

/// A body the character itself takes along, such as a board under its feet, does not send it off.
void test_an_own_body_does_not_carry_the_character(rtti::context& ctx)
{
    std::printf("test_an_own_body_does_not_carry_the_character\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {0.0f, 1.3f, 0.0f});
    auto board = fx.spawn_box("board", {0.0f, 0.1f, 0.0f}, {1.0f, 0.1f, 1.0f}, rigidbody_type::kinematic);
    board.get<transform_component>().set_parent(hero, true);
    fx.begin();
    character_frames frames(fx, hero, 0.02f);
    frames.settle();
    const float start = fx.position_of(hero).x;
    for(int frame = 0; frame < 60; ++frame)
    {
        frames.script_moves({ride_frame_seconds, 0.0f, 0.0f});
        frames.run_frame(ride_frame_seconds);
    }
    check(fx.position_of(hero).x - start < 1.1f, "a body the character carries does not carry it");
}

/// A warp ends the ride where it goes, and a new one starts there.
void test_a_warp_ends_the_ride(rtti::context& ctx)
{
    std::printf("test_a_warp_ends_the_ride\n");
    const auto path = move_steadily({3.0f, 0.0f, 0.0f});
    const math::vec3 beside{0.0f, 5.0f, 20.0f};
    for(const bool is_interpolated : {true, false})
    {
        platform_scene scene(ctx);
        scene.frames.cc.set_interpolate(is_interpolated);
        scene.begin();
        scene.run(path, 30);
        scene.fx.backend->warp_character(scene.frames.cc, beside);
        scene.run(path, 5);
        const float x = scene.fx.position_of(scene.hero).x;
        check_near(x, beside.x, 1e-3f, "a warp off a platform leaves its speed behind");
        if(is_interpolated)
        {
            const math::vec3 platform = scene.fx.position_of(scene.platform);
            scene.fx.backend->warp_character(scene.frames.cc, platform + math::vec3{1.0f, 1.6f, 0.0f});
            scene.run(path, 30);
            check_ride(ride_platform(scene, path, 60.0f, 1.0f), "a platform a warp led onto");
        }
    }
}

/// The step after the fixed update that warps does not take the character along any more.
void test_a_warp_in_a_fixed_update_ends_the_ride(rtti::context& ctx)
{
    std::printf("test_a_warp_in_a_fixed_update_ends_the_ride\n");
    const auto path = move_steadily({3.0f, 0.0f, 0.0f});
    const math::vec3 beside{0.0f, 5.0f, 20.0f};
    for(const bool is_interpolated : {true, false})
    {
        platform_scene scene(ctx);
        scene.frames.cc.set_interpolate(is_interpolated);
        scene.begin();
        scene.run(path, 30);
        bool is_due = true;
        auto sentinel = std::make_shared<int>(0);
        ctx.get_cached<events>().on_frame_fixed_update.connect(
            sentinel,
            [&](rtti::context& /*ctx*/, delta_t /*step*/)
            {
                if(std::exchange(is_due, false))
                {
                    scene.fx.backend->warp_character(scene.frames.cc, beside);
                }
            });
        scene.run(path, 6);
        check(!is_due, "a fixed update warps the character");
        const float x = scene.fx.position_of(scene.hero).x;
        check_near(x, beside.x, 1e-3f, "a warp in a fixed update leaves the platform's speed behind");
    }
}

/// Game time stands still in the frame of the jump, or runs.
void test_a_teleported_platform_leaves_the_character(rtti::context& ctx)
{
    std::printf("test_a_teleported_platform_leaves_the_character\n");
    for(const float jump_seconds : {ride_frame_seconds, 0.0f})
    {
        platform_scene scene(ctx);
        scene.begin();
        const float start = scene.fx.position_of(scene.hero).x;
        const auto jump = [](transform_component& platform, float /*time*/)
        {
            platform.set_position_global(platform_start + math::vec3{30.0f, 0.0f, 0.0f});
        };
        scene.advance(jump, jump_seconds);
        scene.run(jump, 20);
        const float x = scene.fx.position_of(scene.hero).x;
        check_near(x, start, 1e-3f, "a teleported platform leaves the character behind");
        check(!scene.frames.cc.is_grounded(), "and it falls");
    }
}

/// A character that turns interpolation on in the air is drawn where it is.
void test_interpolation_turned_on_in_a_jump(rtti::context& ctx)
{
    std::printf("test_interpolation_turned_on_in_a_jump\n");
    const math::vec3 far_away{100.0f, 0.0f, 0.0f};
    platform_scene scene(ctx, far_away + math::vec3{2.0f, 1.2f, 0.0f});
    const auto turn = [&far_away](transform_component& platform, float time)
    {
        platform.set_position_global(platform_start + far_away);
        platform.set_rotation_global(math::angleAxis(1.5f * time, math::vec3{0.0f, 1.0f, 0.0f}));
    };
    turn(scene.platform.get<transform_component>(), 0.0f);
    scene.frames.cc.set_interpolate(false);
    scene.begin();
    scene.run(turn, 30);
    scene.fx.backend->jump_character(scene.frames.cc, {0.0f, 5.0f, 0.0f});
    scene.run(turn, 6);
    check(!scene.frames.cc.is_grounded(), "the character jumped");
    const math::vec3 before = scene.fx.position_of(scene.hero);
    scene.frames.cc.set_interpolate(true);
    scene.run(turn, 1);
    // A step and a frame of the jump and of the platform's speed.
    const float moved = math::distance(scene.fx.position_of(scene.hero), before);
    check(moved < 0.25f, "it is drawn where it is (" + std::to_string(moved) + " m)");
}

void run_moving_ground_tests(rtti::context& ctx)
{
    test_a_platform_carries_the_character(ctx);
    test_a_platform_moved_at_another_time(ctx);
    test_a_platform_moved_in_fixed_updates(ctx);
    test_a_moved_static_body_carries_the_character(ctx);
    test_a_character_without_interpolation_rides(ctx);
    test_a_platform_does_not_carry_its_child_twice(ctx);
    test_landing_on_a_moving_platform(ctx);
    test_a_walk_on_a_platform_keeps_its_pace(ctx);
    test_a_jump_from_a_platform(ctx);
    test_a_jump_on_a_ship(ctx);
    test_a_jump_under_a_still_root(ctx);
    test_a_jump_on_a_hull(ctx);
    test_a_jump_from_a_lift_of_a_docked_ship(ctx);
    test_a_jump_beside_a_moving_parent(ctx);
    test_a_slow_parent_over_still_ground(ctx);
    test_landing_beside_a_moving_parent(ctx);
    test_a_jump_from_a_fast_lift(ctx);
    test_walking_off_a_platform(ctx);
    test_a_wall_stops_a_carried_character(ctx);
    test_a_load_ahead_moves_along(ctx);
    test_a_platform_with_walls(ctx);
    test_a_sliding_body_carries_the_character(ctx);
    test_a_turning_body_carries_the_character(ctx);
    test_a_teleported_body_leaves_the_character(ctx);
    test_a_push_on_a_moving_body(ctx);
    test_a_moving_parent_leaves_the_character(ctx);
    test_a_falling_body_carries_the_character(ctx);
    test_a_character_leaves_the_body_under_it_in_place(ctx);
    test_an_own_body_does_not_carry_the_character(ctx);
    test_a_warp_ends_the_ride(ctx);
    test_a_warp_in_a_fixed_update_ends_the_ride(ctx);
    test_a_teleported_platform_leaves_the_character(ctx);
    test_interpolation_turned_on_in_a_jump(ctx);
}

/// @return The fixed updates @p seconds of game time get at a frame rate.
auto count_fixed_updates(sim_fixture& fx, const settings::physics_settings& physics, float frames_per_second, float seconds)
    -> int
{
    int updates = 0;
    auto sentinel = std::make_shared<int>(0);
    fx.ctx.get_cached<events>().on_frame_fixed_update.connect(sentinel,
                                                              [&updates](rtti::context& /*ctx*/, delta_t /*step*/)
                                                              {
                                                                  ++updates;
                                                              });
    fixed_step_runner runner;
    const int frames = int(std::lround(frames_per_second * seconds));
    for(int frame = 0; frame < frames; ++frame)
    {
        runner.advance(fx.ctx, *fx.backend, 1.0f / frames_per_second, physics.fixed_timestep, physics.max_fixed_steps);
    }
    return updates;
}

/// A slow frame rate shows fewer pictures of the same motion: the default settings drop no game time at 8 frames a
/// second, and a longer frame runs no more steps than the limit.
void test_default_steps_keep_real_time(rtti::context& ctx)
{
    std::printf("test_default_steps_keep_real_time\n");
    const settings::physics_settings physics;
    const float seconds = 2.0f;
    const float expected = seconds / physics.fixed_timestep;
    sim_fixture fx(ctx);
    fx.begin();
    check_near(float(count_fixed_updates(fx, physics, 60.0f, seconds)), expected, 1.0f, "60 frames a second keep real time");
    check_near(float(count_fixed_updates(fx, physics, 8.0f, seconds)), expected, 1.0f, "8 frames a second keep real time");
    check(count_fixed_updates(fx, physics, 1.0f, seconds) == 2 * physics.max_fixed_steps,
          "a one second frame runs no more steps than the limit");
    const settings::physics_settings unlimited{.max_fixed_steps = std::numeric_limits<int>::max()};
    check_near(float(count_fixed_updates(fx, unlimited, 1.0f, seconds)), expected, 1.0f, "the highest limit drops no time");
}

void run_body_interpolation_tests(rtti::context& ctx)
{
    test_body_motion_is_even(ctx);
    test_raw_body_steps_stall(ctx);
    test_a_fixed_update_reads_the_body_pose(ctx);
    test_a_teleported_body_does_not_smear(ctx);
    test_body_interpolation_turns_off_cleanly(ctx);
    test_interpolation_ends_inside_a_fixed_step(ctx);
    test_a_body_stopped_inside_a_fixed_step_stays_put(ctx);
    test_local_writes_teleport_the_body(ctx);
    test_a_moving_parent_carries_the_body(ctx);
    test_a_sleeping_body_stays_clean(ctx);
    test_a_slow_glide_is_even(ctx);
}

void run_character_step_tests(rtti::context& ctx)
{
    test_a_character_reads_its_ground(ctx);
    test_push_strength(ctx);
    test_knockback(ctx);
    test_knockback_up_a_slope(ctx, 0.3f);
    test_knockback_up_a_slope(ctx, 0.0f);
    test_push_reaches_one_body_once(ctx);
    test_a_walk_leaves_a_loose_ramp(ctx);
    test_a_slow_walk_pushes_evenly(ctx);
    test_knockback_ends_at_what_stops_it(ctx);
    test_character_travel_is_even(ctx);
    test_raw_steps_stall(ctx);
    test_turning_does_not_drag_the_body_back(ctx);
    test_transform_trails_the_physics_position(ctx);
    test_a_fixed_update_reads_the_physics_position(ctx);
    test_walls_stop_the_shown_position(ctx);
    test_teleports_do_not_smear(ctx);
    test_a_moving_parent_carries_the_character(ctx);
    test_a_walk_on_a_moving_parent_keeps_its_pace(ctx);
    test_a_jump_arc_is_even(ctx);
    test_a_standing_character_stays_clean(ctx);
    test_a_slow_frame_rate_builds_no_backlog(ctx);
    test_interpolation_turns_off_cleanly(ctx);
}

/**
 * A body keeps the mass it was given while its rotation is frozen and released: a dash impulse on a character-like body
 * (a light capsule whose rotation is frozen) changes its velocity by the impulse over that mass.
 */
void test_frozen_rotation_keeps_the_authored_mass(rtti::context& ctx)
{
    std::printf("test_frozen_rotation_keeps_the_authored_mass\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    physics_capsule_shape capsule;
    capsule.center = {0.0f, 1.5f, 0.0f};
    capsule.radius = 0.5f;
    capsule.length = 2.0f;
    const float impulse = 8.0f;

    // Frozen before play: the locks are applied while the body is made.
    auto runner = fx.spawn("runner", {0.0f, 0.0f, 0.0f});
    auto& runner_comp = fx.add_body(runner, rigidbody_type::dynamic, capsule, 1.0f);
    runner_comp.set_freeze_rotation({true, true, true});
    // Frozen during play: the locks change on a body that already has its mass.
    auto late = fx.spawn("late", {5.0f, 0.0f, 0.0f});
    auto& late_comp = fx.add_body(late, rigidbody_type::dynamic, capsule, 2.0f);

    fx.begin();
    fx.step(settle_steps);
    const float runner_before = runner_comp.get_velocity().x;
    fx.backend->apply_force(runner_comp, {impulse, 0.0f, 0.0f}, force_mode::impulse);
    check_near(runner_comp.get_velocity().x - runner_before,
               impulse / 1.0f,
               0.01f,
               "an impulse on a rotation-frozen body is divided by the authored mass");

    late_comp.set_freeze_rotation({true, true, true});
    fx.step(1);
    const float late_before = late_comp.get_velocity().x;
    fx.backend->apply_force(late_comp, {impulse, 0.0f, 0.0f}, force_mode::impulse);
    check_near(late_comp.get_velocity().x - late_before,
               impulse / 2.0f,
               0.01f,
               "freezing the rotation during play keeps the authored mass");

    late_comp.set_freeze_rotation({false, false, false});
    fx.step(1);
    const float unfrozen_before = late_comp.get_velocity().x;
    fx.backend->apply_force(late_comp, {impulse, 0.0f, 0.0f}, force_mode::impulse);
    check_near(late_comp.get_velocity().x - unfrozen_before,
               impulse / 2.0f,
               0.01f,
               "releasing the rotation during play keeps the authored mass");
}

/// How far the up axis of a body leans from the world's, in degrees.
auto get_lean(entt::handle e) -> float
{
    const math::vec3 up = e.get<transform_component>().get_rotation_global() * math::vec3{0.0f, 1.0f, 0.0f};
    return math::degrees(std::acos(std::min(up.y, 1.0f)));
}

/// A body holds where it is on a frozen axis whatever rests on it, moves along the others, holds where it is put and
/// falls once released. What holds it is no joint of the scene's.
void test_frozen_position_holds(rtti::context& ctx)
{
    std::printf("test_frozen_position_holds\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto shelf = fx.spawn_box("shelf", {0.0f, 3.0f, 0.0f}, {2.0f, 0.5f, 2.0f}, rigidbody_type::dynamic);
    auto& shelf_comp = shelf.get<physics_component>();
    shelf_comp.set_freeze_position({false, true, false});
    shelf_comp.set_freeze_rotation({true, true, true});
    // An interpolated body's transform follows every move, however small.
    shelf_comp.set_interpolate(true);
    auto load = fx.spawn_box("load", {0.0f, 3.8f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 10.0f);
    // Its center of mass, which its turning goes about, lies away from its origin.
    auto off_center = fx.spawn("off_center", {8.0f, 3.0f, 0.0f});
    physics_box_shape box;
    box.center = {0.5f, 0.0f, 0.0f};
    auto& off_center_comp = fx.add_body(off_center, rigidbody_type::dynamic, box);
    off_center_comp.set_freeze_position({true, true, true});
    off_center_comp.set_interpolate(true);
    fx.begin();
    fx.step(settle_steps);
    check_near(fx.position_of(shelf).y, 3.0f, 0.005f, "a frozen height holds under ten times the weight");
    check_near(fx.position_of(load).y, 3.75f, 0.02f, "and the load rests on it");
    check_eq(fx.backend->get_world_stats().joint_count, 0, "what holds a body is no joint of the scene's");
    check(math::length(fx.position_of(off_center) - math::vec3{8.0f, 3.0f, 0.0f}) < 0.005f,
          "a body frozen in place stays there");

    for(int i = 0; i < 120; ++i)
    {
        shelf_comp.set_freeze_position({i % 2 == 0, true, false});
        fx.step(1);
    }
    check_near(fx.position_of(shelf).y, 3.0f, 0.005f, "freezing another axis does not let it creep down");

    for(int i = 0; i < 120; ++i)
    {
        shelf_comp.set_mass(1.0f + 0.1f * float(i % 2));
        off_center.get<transform_component>().set_scale_global(math::vec3{1.0f + 0.01f * float(i)});
        fx.step(1);
    }
    check_near(fx.position_of(shelf).y, 3.0f, 0.005f, "a mass that keeps changing does not let it creep down");
    check(math::length(fx.position_of(off_center) - math::vec3{8.0f, 3.0f, 0.0f}) < 0.005f,
          "and a body that grows stays where it is frozen");

    scene::destroy_entity(load);
    fx.forget(load);
    shelf_comp.set_velocity({2.0f, 0.0f, 0.0f});
    fx.step(60);
    check(fx.position_of(shelf).x > 1.5f, "it moves along an axis that is free");
    check_near(fx.position_of(shelf).y, 3.0f, 0.005f, "at the same height");

    shelf.get<transform_component>().set_position_global({0.0f, 6.0f, 5.0f});
    fx.step(60);
    check_near(fx.position_of(shelf).y, 6.0f, 0.005f, "put elsewhere, it holds there");

    shelf_comp.set_freeze_position({false, false, false});
    fx.step(settle_steps);
    check_near(fx.position_of(shelf).y, 0.25f, settle_tolerance, "released, it falls");
}

/// A body turns about its free axes only, whatever pushes it: a board that may not turn about z lies held up at one end
/// alone, and a post that may turn about y alone stands through a blow. Released, the board tips over.
void test_some_frozen_rotation_axes(rtti::context& ctx)
{
    std::printf("test_some_frozen_rotation_axes\n");
    sim_fixture fx(ctx);
    fx.spawn_box("ledge", {1.6f, -0.5f, 0.0f}, {2.0f, 1.0f, 40.0f}, rigidbody_type::static_body);
    auto board = fx.spawn_box("board", {0.0f, 0.1f, 0.0f}, {2.0f, 0.2f, 1.0f}, rigidbody_type::dynamic, 10.0f);
    auto& board_comp = board.get<physics_component>();
    board_comp.set_freeze_rotation({false, false, true});
    board_comp.set_interpolate(true);

    fx.spawn_box("floor", {20.0f, -0.5f, 0.0f}, {20.0f, 1.0f, 20.0f}, rigidbody_type::static_body);
    auto post = fx.spawn_box("post", {20.0f, 1.0f, 0.0f}, {0.4f, 2.0f, 0.8f}, rigidbody_type::dynamic, 30.0f);
    auto& post_comp = post.get<physics_component>();
    post_comp.set_freeze_rotation({true, false, true});
    post_comp.set_interpolate(true);
    auto ball = fx.spawn("ball", {17.0f, 1.7f, 0.3f});
    physics_sphere_shape sphere;
    sphere.radius = 0.3f;
    auto& ball_comp = fx.add_body(ball, rigidbody_type::dynamic, sphere, 100.0f);
    ball_comp.set_is_using_gravity(false);
    ball_comp.set_velocity({8.0f, 0.0f, 0.0f});

    fx.begin();
    float board_lean = 0.0f;
    float post_lean = 0.0f;
    float post_turn = 0.0f;
    for(int i = 0; i < settle_steps; ++i)
    {
        fx.step(1);
        board_lean = std::max(board_lean, get_lean(board));
        post_lean = std::max(post_lean, get_lean(post));
        post_turn = std::max(post_turn, std::abs(post_comp.get_angular_velocity().y));
    }
    check(board_lean < 0.3f, "a board that may not tip stays level, leaning " + std::to_string(board_lean));
    check_near(fx.position_of(board).y, 0.1f, 0.01f, "and does not sink into what holds it");
    check(post_lean < 0.3f, "a post that may only spin stays upright, leaning " + std::to_string(post_lean));
    check(post_turn > 0.5f, "and spins when it is hit");
    check(board_comp.get_angular_velocity().z == 0.0f, "nothing turns about a frozen axis");

    board_comp.set_angular_velocity({0.0f, 2.0f, 5.0f});
    fx.step(2);
    check(std::abs(board_comp.get_angular_velocity().y) > 0.5f && board_comp.get_angular_velocity().z == 0.0f,
          "a spin given to a body keeps what its free axes take");

    board_comp.set_freeze_rotation({false, false, false});
    fx.step(60);
    check(get_lean(board) > 20.0f, "released, the board tips over the ledge");

    // The axes stay those of the world, however the body has turned.
    auto top = fx.spawn_box("top", {0.0f, 20.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 5.0f);
    auto& top_comp = top.get<physics_component>();
    top_comp.set_is_using_gravity(false);
    top_comp.set_freeze_rotation({false, false, true});
    top_comp.set_angular_velocity({0.0f, 3.0f, 0.0f});
    fx.step(31);
    top_comp.set_angular_velocity({0.0f, 0.0f, 0.0f});
    fx.step(1);
    fx.backend->apply_torque(top_comp, {60.0f, 0.0f, 60.0f}, force_mode::acceleration);
    fx.step(1);
    check_near(top_comp.get_angular_velocity().x, 1.0f, 0.05f, "a body turned a quarter takes the acceleration asked");
    check(top_comp.get_angular_velocity().z == 0.0f, "about its free axes alone");
}

/// Freezing holds what the simulation would move: a kinematic body goes where its transform goes.
void test_a_frozen_kinematic_body_follows_its_transform(rtti::context& ctx)
{
    std::printf("test_a_frozen_kinematic_body_follows_its_transform\n");
    sim_fixture fx(ctx);
    auto lift = fx.spawn_box("lift", {0.0f, 0.0f, 0.0f}, {2.0f, 0.5f, 2.0f}, rigidbody_type::kinematic);
    lift.get<physics_component>().set_freeze_position({true, true, true});
    lift.get<physics_component>().set_freeze_rotation({true, true, true});
    fx.begin();
    fx.step(1);
    for(int i = 1; i <= 60; ++i)
    {
        lift.get<transform_component>().set_position_global({0.0f, float(i) * 0.05f, 0.0f});
        fx.step(1);
    }
    const auto hit = fx.backend->ray_cast({0.0f, 6.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 10.0f, everything, false);
    check(hit && std::abs(hit->point.y - 3.25f) < 0.05f, "a lift with frozen axes goes up with its transform");

    auto& comp = lift.get<physics_component>();
    comp.set_freeze_rotation({true, false, true});
    comp.set_body_type(rigidbody_type::dynamic);
    fx.step(60);
    check_near(fx.position_of(lift).y, 3.0f, 0.01f, "made dynamic, it is held where it is");
    comp.set_body_type(rigidbody_type::kinematic);
    fx.step(1);
    lift.get<transform_component>().set_position_global({0.0f, 1.0f, 0.0f});
    fx.step(2);
    const auto lowered = fx.backend->ray_cast({0.0f, 6.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 10.0f, everything, false);
    check(lowered && std::abs(lowered->point.y - 1.25f) < 0.05f, "and kinematic again, nothing holds it back");
}

} // namespace

// --- bodies ------------------------------------------------------------------------------------

/// A contact holds what rests on it, whatever it weighs.
void test_heavy_bodies_rest_on_the_ground(rtti::context& ctx)
{
    std::printf("test_heavy_bodies_rest_on_the_ground\n");
    const float masses[] = {0.1f, 1.0f, 20.0f, 100.0f, 300.0f, 1000.0f, 10000.0f};
    // A longer step gives a contact less time to stop a body, so this runs on the step projects start with.
    const float fixed_timestep = settings::physics_settings{}.fixed_timestep;
    sim_fixture fx(ctx);
    fx.spawn_ground();
    std::vector<entt::handle> boxes;
    std::vector<entt::handle> balls;
    for(size_t i = 0; i < std::size(masses); ++i)
    {
        const float z = float(i) * 3.0f - 9.0f;
        boxes.push_back(
            fx.spawn_box("box", {0.0f, 1.5f, z}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, masses[i]));
        auto ball = fx.spawn("ball", {4.0f, 1.5f, z});
        physics_sphere_shape sphere;
        sphere.radius = 0.5f;
        fx.add_body(ball, rigidbody_type::dynamic, sphere, masses[i]);
        balls.push_back(ball);
    }
    fx.begin();
    fx.step(settle_steps, fixed_timestep);
    for(size_t i = 0; i < std::size(masses); ++i)
    {
        const std::string what = std::to_string(masses[i]) + " kg ";
        check_near(fx.position_of(boxes[i]).y, 0.5f, settle_tolerance, what + "in a box rests on the ground");
        check_near(fx.position_of(balls[i]).y, 0.5f, settle_tolerance, what + "in a ball rests on the ground");
    }
}

/// A platform lifts what lies on it, whatever it weighs.
void test_a_platform_lifts_heavy_bodies(rtti::context& ctx)
{
    std::printf("test_a_platform_lifts_heavy_bodies\n");
    sim_fixture fx(ctx);
    auto platform = fx.spawn_box("platform", {0.0f, -0.5f, 0.0f}, {6.0f, 1.0f, 6.0f}, rigidbody_type::kinematic);
    auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, 1000.0f);
    fx.begin();
    fx.step(30);
    for(int i = 0; i < 120; ++i)
    {
        auto& transform = platform.get<transform_component>();
        transform.set_position_global(transform.get_position_global() + math::vec3{0.0f, step_seconds, 0.0f});
        fx.step();
    }
    check_near(fx.position_of(crate).y - fx.position_of(platform).y, 1.0f, settle_tolerance,
               "a 1000 kg crate rides a platform up");
}

/// A crate on a kinematic platform that moves by whole steps.
struct crate_scene
{
    explicit crate_scene(rtti::context& ctx, float mass = 1.0f)
        : fx(ctx)
        , platform(fx.spawn_box("platform", platform_start, {8.0f, 1.0f, 8.0f}, rigidbody_type::kinematic))
        , crate(fx.spawn_box("crate", {2.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic, mass))
    {
        fx.begin();
        fx.step(30);
    }

    void run(const platform_path& path, float seconds)
    {
        const float end = time + seconds;
        const math::vec3 start = get_place();
        while(time < end)
        {
            time += step_seconds;
            path(platform.get<transform_component>(), time);
            fx.step();
            slip = std::max(slip, math::distance(get_place(), start));
        }
    }

    /// The steps of one frame.
    void advance(float frame_seconds)
    {
        runner.advance(fx.ctx, *fx.backend, frame_seconds, 0.02f, max_fixed_steps);
    }

    /// Moves the platform once a frame, after the steps the frame runs, as a script's Update does.
    void run_frames(const platform_path& path, float frames_per_second, float seconds)
    {
        const float end = time + seconds;
        const math::vec3 start = get_place();
        for(int frame = 0; time < end; ++frame)
        {
            const float frame_seconds = get_jittered_frame_seconds(frames_per_second, frame);
            advance(frame_seconds);
            const float speed = get_platform_speed();
            slowest = std::min(slowest, speed);
            fastest = std::max(fastest, speed);
            slip = std::max(slip, math::distance(get_place(), start));
            time += frame_seconds;
            path(platform.get<transform_component>(), time);
        }
    }

    /// Where the crate is on the platform, as the last step left the two.
    auto get_place() const -> math::vec3
    {
        const body_pose ground = platform.get<physics_component>().get_stepped_pose();
        return glm::inverse(ground.rotation) *
               (crate.get<transform_component>().get_position_global() - ground.position);
    }

    /// How fast the last step moved the platform.
    auto get_platform_speed() const -> float
    {
        return math::length(fx.backend->get_point_velocity(platform.get<physics_component>(), platform_start));
    }

    auto get_crate_speed() const -> float
    {
        return math::length(crate.get<physics_component>().get_velocity());
    }

    sim_fixture fx;
    entt::handle platform;
    entt::handle crate;
    fixed_step_runner runner;
    float time{};
    /// How far the crate got from its place on the platform.
    float slip{};
    /// The extremes of how fast the steps moved the platform.
    float slowest{std::numeric_limits<float>::max()};
    float fastest{};
};

/// How far something has got that gathers speed at 2 m/s2 up to @p speed: gently enough for friction to hold a crate.
auto ease_in(float time, float speed) -> float
{
    constexpr float acceleration = 2.0f;
    const float eased = std::min(time, speed / acceleration);
    return 0.5f * acceleration * eased * eased + speed * (time - eased);
}

auto slide(const math::vec3& direction, float speed) -> platform_path
{
    return [=](transform_component& platform, float time)
    {
        platform.set_position_global(platform_start + direction * ease_in(time, speed));
    };
}

auto make_crate_cases() -> std::vector<platform_case>
{
    const auto swing = [](transform_component& platform, float time)
    {
        platform.set_position_global(platform_start + math::vec3{2.0f - 2.0f * std::cos(time), 0.0f, 0.0f});
    };
    const auto turn = [](transform_component& platform, float time)
    {
        platform.set_rotation_global(math::angleAxis(0.5f * ease_in(time, 2.0f), math::vec3{0.0f, 1.0f, 0.0f}));
    };
    return {{"sideways", slide({1.0f, 0.0f, 0.0f}, 3.0f)},
            {"to and fro", swing},
            {"up", slide({0.0f, 1.0f, 0.0f}, 2.0f)},
            {"down", slide({0.0f, -1.0f, 0.0f}, 2.0f)},
            {"around", turn}};
}

/// Friction takes a crate along with a platform, whatever it weighs.
void test_a_platform_takes_crates_along(rtti::context& ctx)
{
    std::printf("test_a_platform_takes_crates_along\n");
    // A crate goes straight on in a step, which takes it outward by about 7 cm on the platform that turns.
    constexpr float tolerance = 0.08f;
    for(const auto& ride : make_crate_cases())
    {
        for(const float mass : {1.0f, 1000.0f})
        {
            crate_scene scene(ctx, mass);
            scene.run(ride.path, 4.0f);
            check(scene.slip < tolerance,
                  "a " + std::to_string(int(mass)) + " kg crate goes along with a platform " +
                      ride.name + " (" + std::to_string(scene.slip) + " m)");
        }
    }
}

/// Frames and steps do not come at the same times, but the steps take a platform along evenly all the same.
void test_a_platform_moved_once_a_frame_takes_crates_along(rtti::context& ctx)
{
    std::printf("test_a_platform_moved_once_a_frame_takes_crates_along\n");
    // On the platform that turns, a crate gets a little farther outward than with one move a step.
    constexpr float tolerance = 0.1f;
    for(const auto& ride : make_crate_cases())
    {
        for(const float frames_per_second : {60.0f, 144.0f, 30.0f})
        {
            for(const float mass : {1.0f, 1000.0f})
            {
                crate_scene scene(ctx, mass);
                scene.run_frames(ride.path, frames_per_second, 4.0f);
                check(scene.slip < tolerance,
                      "a " + std::to_string(int(mass)) +
                          " kg crate goes along with a platform " + ride.name + " at " +
                          std::to_string(int(frames_per_second)) + " fps (" + std::to_string(scene.slip) + " m)");
            }
        }
    }
}

/// The steps take a platform along at the speed its transform moves with, and all the way once that stands.
void test_a_platform_moved_once_a_frame_keeps_its_speed(rtti::context& ctx)
{
    std::printf("test_a_platform_moved_once_a_frame_keeps_its_speed\n");
    const auto path = move_steadily({3.0f, 0.0f, 0.0f});
    for(const float frames_per_second : {60.0f, 144.0f, 30.0f})
    {
        const std::string name =
            "at " + std::to_string(int(frames_per_second)) + " fps a platform ";
        crate_scene scene(ctx);
        scene.run_frames(path, frames_per_second, 0.5f);
        scene.slowest = std::numeric_limits<float>::max();
        scene.fastest = 0.0f;
        scene.run_frames(path, frames_per_second, 2.0f);
        check(scene.slowest > 2.8f && scene.fastest < 3.2f,
              name + "keeps its speed (" + std::to_string(scene.slowest) + " to " + std::to_string(scene.fastest) +
                  ")");

        // A step and a frame are enough to arrive, one more step to stand.
        scene.run_frames(stay, frames_per_second, 0.1f);
        check(scene.platform.get<physics_component>().get_stepped_pose().position ==
                  scene.fx.position_of(scene.platform),
              name + "arrives where its transform stands");
        check(scene.get_platform_speed() == 0.0f, name + "stands there");
    }
}

/// A platform that is put elsewhere, rather than moved, is there after one step and not on the way.
void test_a_platform_put_elsewhere_is_there_at_once(rtti::context& ctx)
{
    std::printf("test_a_platform_put_elsewhere_is_there_at_once\n");
    struct placement
    {
        const char* name;
        std::function<void(entt::handle platform)> put;
    };
    const placement placements[] = {
        {"teleported",
         [](entt::handle platform)
         {
             platform.get<transform_component>().set_position_global({30.0f, 0.0f, 0.0f});
         }},
        {"turned round",
         [](entt::handle platform)
         {
             platform.get<transform_component>().set_rotation_global(
                 math::angleAxis(math::radians(180.0f), math::vec3{0.0f, 1.0f, 0.0f}));
         }},
        {"moved while inactive",
         [](entt::handle platform)
         {
             platform.remove<active_component>();
             platform.get<transform_component>().set_position_global(platform_start + math::vec3{1.0f, 0.0f, 0.0f});
             platform.emplace<active_component>();
         }},
    };
    for(const auto& placement : placements)
    {
        crate_scene scene(ctx);
        scene.run_frames(stay, 60.0f, 0.5f);
        scene.advance(0.01f);
        check(scene.runner.get_step_fraction() > 0.1f, "some game time waits for the next step");
        placement.put(scene.platform);
        scene.advance(0.02f);
        const body_pose seen = read_pose(scene.platform.get<transform_component>());
        check(scene.platform.get<physics_component>().get_stepped_pose() == seen,
              std::string("a platform that was ") + placement.name + " is there at once");
    }
}

/// A platform that loops goes on from its start: no step takes it back along the way.
void test_a_platform_that_loops_starts_over(rtti::context& ctx)
{
    std::printf("test_a_platform_that_loops_starts_over\n");
    crate_scene scene(ctx);
    const auto steady = move_steadily({3.0f, 0.0f, 0.0f});
    scene.run_frames(steady, 144.0f, 1.0f);
    const float looped_at = scene.time;
    const platform_path loop = [&](transform_component& platform, float time)
    {
        steady(platform, time - looped_at - 10.0f);
    };
    auto& transform = scene.platform.get<transform_component>();
    float farthest = 0.0f;
    for(int frame = 0; frame < 30; ++frame)
    {
        loop(transform, scene.time);
        scene.time += 1.0f / 144.0f;
        scene.advance(1.0f / 144.0f);
        const math::vec3 body = scene.platform.get<physics_component>().get_stepped_pose().position;
        farthest = std::max(farthest, math::distance(body, transform.get_position_global()));
    }
    check(farthest < 0.15f,
          "a platform that loops is not on its way back (" + std::to_string(farthest) +
              " m)");
}

/// A wall somewhere below a platform goes with the platform's body: it neither leads nor trails.
void test_a_wall_goes_with_its_platform(rtti::context& ctx)
{
    std::printf("test_a_wall_goes_with_its_platform\n");
    crate_scene scene(ctx);
    const entt::handle walls = scene.fx.spawn("walls", platform_start);
    walls.get<transform_component>().set_parent(scene.platform, true);
    const entt::handle wall =
        scene.fx.spawn_box("wall", {-2.0f, 1.0f, 0.0f}, {0.5f, 2.0f, 4.0f}, rigidbody_type::static_body);
    wall.get<transform_component>().set_parent(walls, true);
    const auto get_gap = [&scene]
    {
        // From the crate back to the wall, both as the last step left them.
        const math::vec3 from = scene.fx.position_of(scene.crate) - math::vec3{0.6f, 0.0f, 0.0f};
        const auto hit = scene.fx.backend->ray_cast(from, {-1.0f, 0.0f, 0.0f}, 20.0f, everything, false);
        return hit ? hit->distance : -1.0f;
    };
    const auto path = slide({1.0f, 0.0f, 0.0f}, 3.0f);
    scene.run_frames(path, 60.0f, 1.0f);
    const float gap = get_gap();
    float change = 0.0f;
    for(int frame = 0; frame < 120; ++frame)
    {
        scene.run_frames(path, 60.0f, 0.001f);
        change = std::max(change, math::abs(get_gap() - gap));
    }
    check(gap > 0.0f && change < 0.01f,
          "a wall keeps its place on its platform (" + std::to_string(change) + " m)");
}

/// A wall below a platform that stops being a body stands at its own transform again.
void test_a_wall_stays_when_its_platform_has_no_body(rtti::context& ctx)
{
    std::printf("test_a_wall_stays_when_its_platform_has_no_body\n");
    crate_scene scene(ctx);
    const entt::handle wall =
        scene.fx.spawn_box("wall", {-2.0f, 1.0f, 0.0f}, {0.5f, 2.0f, 4.0f}, rigidbody_type::static_body);
    wall.get<transform_component>().set_parent(scene.platform, true);
    scene.run_frames(move_steadily({3.0f, 0.0f, 0.0f}), 60.0f, 1.0f);
    scene.advance(0.035f);
    scene.platform.remove<physics_component>();
    scene.fx.step(2);
    const math::vec3 stands_at = scene.fx.position_of(wall);
    const math::vec3 from = stands_at - math::vec3{5.0f, 0.0f, 0.0f};
    const auto hit = scene.fx.backend->ray_cast(from, {1.0f, 0.0f, 0.0f}, 10.0f, everything, false);
    check(hit.has_value() && hit->entity == wall.entity(), "the wall is there");
    check_near(hit ? hit->distance : 0.0f, 4.75f, 0.01f, "where it is seen");
}

/// A door that the fixed updates slide stays in the frame of a ship that moves between them.
void test_a_door_slides_in_a_moving_ship(rtti::context& ctx)
{
    std::printf("test_a_door_slides_in_a_moving_ship\n");
    crate_scene scene(ctx);
    const entt::handle door =
        scene.fx.spawn_box("door", {0.0f, 1.0f, 3.0f}, {1.0f, 2.0f, 0.2f}, rigidbody_type::kinematic);
    door.get<transform_component>().set_parent(scene.platform, true);
    float slid = 0.0f;
    auto sentinel = std::make_shared<int>(0);
    ctx.get_cached<events>().on_frame_fixed_update.connect(
        sentinel,
        [&](rtti::context& /*ctx*/, delta_t /*step*/)
        {
            slid += 0.01f;
            door.get<transform_component>().set_position_local({slid, 1.5f, 3.0f});
        });
    const auto path = slide({1.0f, 0.0f, 0.0f}, 3.0f);
    scene.run_frames(path, 60.0f, 1.0f);
    float farthest_off = 0.0f;
    for(int frame = 0; frame < 120; ++frame)
    {
        scene.run_frames(path, 60.0f, 0.001f);
        const math::vec3 between = door.get<physics_component>().get_stepped_pose().position -
                                   scene.platform.get<physics_component>().get_stepped_pose().position;
        farthest_off = std::max(farthest_off, math::abs(between.x - slid));
    }
    check(farthest_off < 0.005f,
          "a door stays in its frame (" + std::to_string(farthest_off) + " m off)");
}

/// A body that a script carried and lets go of falls from where it was seen last, which is ahead of its last step.
void test_a_carried_body_is_let_go_of_where_it_is(rtti::context& ctx)
{
    std::printf("test_a_carried_body_is_let_go_of_where_it_is\n");
    for(const bool is_interpolated : {false, true})
    {
        crate_scene scene(ctx);
        auto& body = scene.platform.get<physics_component>();
        body.set_interpolate(is_interpolated);
        scene.run_frames(move_steadily({3.0f, 0.0f, 0.0f}), 60.0f, 1.0f);
        scene.advance(0.035f);
        const float let_go_at = scene.fx.position_of(scene.platform).x;
        check(body.get_stepped_pose().position.x < let_go_at - 0.01f, "the steps are behind the carried body");
        body.set_body_type(rigidbody_type::dynamic);
        float farthest_back = 0.0f;
        for(int frame = 0; frame < 10; ++frame)
        {
            scene.advance(1.0f / 60.0f);
            farthest_back = std::min(farthest_back, scene.fx.position_of(scene.platform).x - let_go_at);
        }
        check(farthest_back > -0.001f,
              "a body let go of does not jump back (" + std::to_string(farthest_back) +
                  " m)");
    }
}

/// A platform that stops does not go on driving the crate: it slides on by its own speed and comes to rest.
void test_a_platform_that_stops_lets_a_crate_rest(rtti::context& ctx)
{
    std::printf("test_a_platform_that_stops_lets_a_crate_rest\n");
    crate_scene scene(ctx);
    scene.run(slide({1.0f, 0.0f, 0.0f}, 2.0f), 2.0f);
    const math::vec3 stopped_at = scene.get_place();
    scene.run(stay, 2.0f);
    const float slid = scene.get_place().x - stopped_at.x;
    check(slid > 0.1f && slid < 1.0f, "a crate slides on when its platform stops");
    check(scene.get_crate_speed() < 0.05f, "and comes to rest");
}

/// A wall that moves drives a crate at its speed. One that is put against the crate was never on its way there: it does
/// not strike the crate at the speed that would have taken.
void test_a_placed_wall_strikes_nothing(rtti::context& ctx, bool is_moved_by_frames)
{
    std::printf("test_a_placed_wall_strikes_nothing\n");
    /// Runs steps, alone or as the frames of a game do.
    using step_function = std::function<void(int count)>;
    const math::vec3 size{1.0f, 1.0f, 1.0f};
    const math::vec3 against_the_crate{-1.0f, 0.5f, 0.0f};
    const auto place = [](entt::handle wall, const math::vec3& position)
    {
        wall.get<transform_component>().set_position_global(position);
    };
    /// How fast the crate gets once a wall was brought against it.
    const auto strike = [&](const math::vec3& from, const auto& bring)
    {
        sim_fixture fx(ctx);
        fixed_step_runner runner;
        const step_function step = [&](int count)
        {
            for(int i = 0; i < count; ++i)
            {
                if(is_moved_by_frames)
                {
                    runner.advance(ctx, *fx.backend, step_seconds, 0.02f, max_fixed_steps);
                }
                else
                {
                    fx.step();
                }
            }
        };
        fx.spawn_ground();
        auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, size, rigidbody_type::dynamic);
        fx.begin();
        step(30);
        auto wall = fx.spawn_box("wall", from, size, rigidbody_type::kinematic);
        bring(step, wall);
        float fastest = 0.0f;
        for(int i = 0; i < 10; ++i)
        {
            step(1);
            fastest = std::max(fastest, math::length(crate.get<physics_component>().get_velocity()));
        }
        return fastest;
    };
    const float moved = strike({-1.55f, 0.5f, 0.0f},
                               [&](const step_function& step, entt::handle wall)
                               {
                                   for(int i = 0; i < 20; ++i)
                                   {
                                       step(1);
                                       place(wall, {-1.55f + 0.05f * float(i), 0.5f, 0.0f});
                                   }
                               });
    const float made = strike({-3.0f, 0.5f, 0.0f},
                              [&](const step_function& /*step*/, entt::handle wall)
                              {
                                  place(wall, against_the_crate);
                              });
    const float teleported = strike({-30.0f, 0.5f, 0.0f},
                                    [&](const step_function& step, entt::handle wall)
                                    {
                                        step(5);
                                        place(wall, against_the_crate);
                                    });
    const float pooled = strike({-3.0f, 0.5f, 0.0f},
                                [&](const step_function& step, entt::handle wall)
                                {
                                    step(5);
                                    wall.remove<active_component>();
                                    place(wall, against_the_crate);
                                    wall.emplace<active_component>();
                                });
    const std::string name = is_moved_by_frames ? "once a frame: " : "";
    check_near(moved, 3.0f, 0.3f, name + "a wall drives a crate at its speed");
    check(made < 0.5f, name + "a wall made elsewhere and put against a crate does not strike it");
    check(teleported < 0.5f, name + "nor does a teleported one");
    check(pooled < 0.5f, name + "nor does one moved while it was inactive");
}

/// A stack holds up when every box is heavy, and when the heavy one lies on a lighter one.
void test_heavy_stacks_stand(rtti::context& ctx)
{
    std::printf("test_heavy_stacks_stand\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    constexpr int height = 4;
    const math::vec3 size{1.0f, 1.0f, 1.0f};
    std::vector<entt::handle> stack;
    for(int i = 0; i < height; ++i)
    {
        const math::vec3 position{0.0f, 0.5f + float(i), 0.0f};
        stack.push_back(fx.spawn_box("stacked", position, size, rigidbody_type::dynamic, 500.0f));
    }
    auto light = fx.spawn_box("light", {5.0f, 0.5f, 0.0f}, size, rigidbody_type::dynamic, 50.0f);
    auto heavy = fx.spawn_box("heavy", {5.0f, 1.5f, 0.0f}, size, rigidbody_type::dynamic, 500.0f);
    fx.begin();
    fx.step(settle_steps);
    for(int i = 0; i < height; ++i)
    {
        check_near(fx.position_of(stack[size_t(i)]).y, 0.5f + float(i), settle_tolerance * float(i + 1),
                   "box " + std::to_string(i) + " of a heavy stack stays up");
    }
    check_near(fx.position_of(light).y, 0.5f, settle_tolerance, "a box under a heavier one stays on the ground");
    check_near(fx.position_of(heavy).y, 1.5f, settle_tolerance * 2.0f, "the heavier one stays on it");
}

void test_damping_is_exponential(rtti::context& ctx)
{
    std::printf("test_damping_is_exponential\n");
    sim_fixture fx(ctx);
    constexpr float start_speed = 5.0f;
    const float dampings[] = {0.5f, 1.0f, 4.0f};
    std::vector<entt::handle> balls;
    for(size_t i = 0; i < std::size(dampings); ++i)
    {
        auto ball = fx.spawn("ball", {0.0f, 10.0f, float(i) * 3.0f});
        physics_sphere_shape sphere;
        sphere.radius = 0.5f;
        auto& comp = fx.add_body(ball, rigidbody_type::dynamic, sphere);
        comp.set_is_using_gravity(false);
        comp.set_linear_damping(dampings[i]);
        comp.set_velocity({start_speed, 0.0f, 0.0f});
        balls.push_back(ball);
    }
    fx.begin();
    fx.step(60);
    for(size_t i = 0; i < balls.size(); ++i)
    {
        const float expected = start_speed * std::exp(-dampings[i]);
        check_near(balls[i].get<physics_component>().get_velocity().x, expected, expected * 0.05f,
                   "damping " + std::to_string(dampings[i]) + " loses e^-d of the speed a second");
    }
    check(fx.position_of(balls[1]).x > 2.0f, "a damping of 1 slows a body, it does not stop it");
}

void test_sphere_cast_reports_the_contact(rtti::context& ctx)
{
    std::printf("test_sphere_cast_reports_the_contact\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    fx.begin();
    fx.step(1);
    const auto hit = fx.backend->sphere_cast({0.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 0.5f, 10.0f, everything, false);
    check(hit.has_value(), "a sphere cast down finds the ground");
    if(hit)
    {
        check_near(hit->point.y, 0.0f, 0.02f, "the hit point is where the sphere touched");
        check_near(hit->distance, 4.5f, 0.02f, "the distance is how far the sphere travelled");
        check_near(hit->normal.y, 1.0f, 0.01f, "the normal faces up from the ground");
    }
}

void test_scale_stretches_turned_shapes_in_the_body(rtti::context& ctx)
{
    std::printf("test_scale_stretches_turned_shapes_in_the_body\n");
    sim_fixture fx(ctx);
    // A unit box turned 45 degrees about Y on an entity scaled twice along X: a diamond twice as long in X as in Z.
    auto diamond = fx.spawn("diamond", {0.0f, 0.0f, 0.0f});
    diamond.get<transform_component>().set_scale_global({2.0f, 1.0f, 1.0f});
    physics_box_shape box;
    box.rotation = {0.0f, 45.0f, 0.0f};
    fx.add_body(diamond, rigidbody_type::static_body, box);
    fx.begin();
    fx.step(1);
    const math::vec3 down{0.0f, -1.0f, 0.0f};
    check(fx.backend->ray_cast({1.2f, 5.0f, 0.0f}, down, 10.0f, everything, false).has_value(),
          "the turned box stretches along the entity's X");
    check(!fx.backend->ray_cast({0.0f, 5.0f, 0.9f}, down, 10.0f, everything, false).has_value(),
          "the turned box does not stretch along its own axes");

    // Flat beside its size once scaled, as a floor made of a cube is.
    physics_cylinder_shape cylinder;
    cylinder.rotation = {0.0f, 90.0f, 0.0f};
    physics_box_shape quarter_turn;
    quarter_turn.rotation = {0.0f, 90.0f, 0.0f};
    const std::array<physics_compound_shape::shape_t, 2> flat_shapes{quarter_turn, cylinder};
    for(size_t i = 0; i < flat_shapes.size(); ++i)
    {
        const float x = 100.0f * float(i + 1);
        auto floor = fx.spawn("floor", {x, 0.0f, 0.0f});
        floor.get<transform_component>().set_scale_global({30.0f, 0.02f, 29.0f});
        fx.add_body(floor, rigidbody_type::static_body, flat_shapes[i]);
        fx.step(1);
        const auto hit = fx.backend->ray_cast({x + 13.0f, 5.0f, 2.0f}, down, 10.0f, everything, false);
        check(hit && std::abs(hit->point.y - 0.01f) < 0.001f, "a turned shape scaled flat still collides");
    }

    physics_cylinder_shape off_center;
    off_center.center = {2.0f, 0.0f, 0.0f};
    auto post = fx.spawn("post", {0.0f, 0.0f, 50.0f});
    post.get<transform_component>().set_scale_global({3.0f, 3.0f, 3.0f});
    fx.add_body(post, rigidbody_type::static_body, off_center);
    fx.step(1);
    check(fx.backend->ray_cast({7.2f, 5.0f, 50.0f}, down, 10.0f, everything, false).has_value(),
          "a cylinder's center goes with the entity's scale");
}

void test_surface_velocity_carries_bodies(rtti::context& ctx)
{
    std::printf("test_surface_velocity_carries_bodies\n");
    sim_fixture fx(ctx);
    auto belt = fx.spawn_ground();
    belt.get<physics_component>().set_surface_velocity({2.0f, 0.0f, 0.0f});
    auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.begin();
    fx.step(120);
    check_near(crate.get<physics_component>().get_velocity().x, 2.0f, 0.3f,
               "a belt's surface velocity carries what rests on it");
}

void test_sleep_takes_the_island(rtti::context& ctx)
{
    std::printf("test_sleep_takes_the_island\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto bottom = fx.spawn_box("bottom", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto top = fx.spawn_box("top", {0.0f, 1.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.begin();
    fx.step(10);
    fx.backend->set_body_awake(top.get<physics_component>(), false);
    fx.step(1);
    check(top.get<physics_component>().is_sleeping() && bottom.get<physics_component>().is_sleeping(),
          "a body put to sleep takes the bodies it rests on along");
    fx.backend->set_body_awake(top.get<physics_component>(), true);
    fx.step(1);
    check(!top.get<physics_component>().is_sleeping(), "waking a body wakes it");
}

/// A crate asleep on a plate falls once the plate no longer holds it, whatever became of the plate.
void test_a_crate_asleep_on_a_plate_falls_without_it(rtti::context& ctx)
{
    std::printf("test_a_crate_asleep_on_a_plate_falls_without_it\n");
    struct plate_change
    {
        const char* words;
        std::function<void(sim_fixture&, entt::handle)> apply;
    };
    const auto move_to = [](const math::vec3& position)
    {
        return [position](sim_fixture&, entt::handle plate)
        {
            plate.get<transform_component>().set_position_global(position);
        };
    };
    const plate_change changes[] = {
        {"destroyed",
         [](sim_fixture& fx, entt::handle plate)
         {
             fx.forget(plate);
             scene::destroy_entity(plate);
         }},
        {"disabled",
         [](sim_fixture&, entt::handle plate)
         {
             plate.remove<active_component>();
         }},
        {"left without its Physics",
         [](sim_fixture& fx, entt::handle plate)
         {
             fx.backend->on_destroy_component(fx.registry, plate.entity());
             plate.remove<physics_component>();
         }},
        {"moved away", move_to({50.0f, -0.5f, 0.0f})},
        {"lowered a little", move_to({0.0f, -0.6f, 0.0f})},
        {"tilted",
         [](sim_fixture&, entt::handle plate)
         {
             plate.get<transform_component>().set_rotation_global(
                 math::angleAxis(math::radians(60.0f), math::vec3{0.0f, 0.0f, 1.0f}));
         }},
        {"made thinner",
         [](sim_fixture&, entt::handle plate)
         {
             plate.get<transform_component>().set_scale_global({1.0f, 0.5f, 1.0f});
         }}};
    for(const auto& change : changes)
    {
        sim_fixture fx(ctx);
        auto plate = fx.spawn_box("plate", {0.0f, -0.5f, 0.0f}, {4.0f, 1.0f, 4.0f}, rigidbody_type::static_body);
        auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
        auto bystander = fx.spawn_box("bystander", {20.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
        fx.spawn_box("own ground", {20.0f, -0.5f, 0.0f}, {4.0f, 1.0f, 4.0f}, rigidbody_type::static_body);
        fx.begin();
        fx.step(settle_steps);
        require(crate.get<physics_component>().is_sleeping(), "the crate has fallen asleep on the plate");
        require(bystander.get<physics_component>().is_sleeping(), "and so has the one beside it");
        const float rest = fx.position_of(crate).y;
        change.apply(fx, plate);
        fx.step(1);
        check(bystander.get<physics_component>().is_sleeping(),
              std::string("a crate on other ground sleeps on when a plate is ") + change.words);
        fx.step(60);
        check(fx.position_of(crate).y < rest - 0.05f,
              std::string("a crate asleep on a plate falls when the plate is ") + change.words);
    }
}

/// The plate goes, or the crate is lifted, at any time around the moment the crate falls asleep. A crate that lay still
/// for almost long enough to sleep must not be put to sleep in the air, also where gravity is so weak that its first
/// step is a slow one.
void test_a_crate_about_to_sleep_falls_without_its_plate(rtti::context& ctx)
{
    std::printf("test_a_crate_about_to_sleep_falls_without_its_plate\n");
    /// Steps until the crate sleeps, at most @p steps, then lifts it or moves the plate away. Returns how many steps
    /// ran and how far the crate falls in the two seconds after.
    const auto run = [&](float gravity_scale, int steps, bool is_lifted)
    {
        sim_fixture fx(ctx);
        auto plate = fx.spawn_box("plate", {0.0f, -0.5f, 0.0f}, {4.0f, 1.0f, 4.0f}, rigidbody_type::static_body);
        auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
        crate.get<physics_component>().set_gravity_scale(gravity_scale);
        fx.begin();
        int count = 0;
        while(count < steps && !crate.get<physics_component>().is_sleeping())
        {
            fx.step(1);
            ++count;
        }
        const float height = is_lifted ? 5.0f : fx.position_of(crate).y;
        if(is_lifted)
        {
            crate.get<transform_component>().set_position_global({0.0f, height, 0.0f});
        }
        else
        {
            plate.get<transform_component>().set_position_global({50.0f, -0.5f, 0.0f});
        }
        fx.step(120);
        return std::make_pair(count, height - fx.position_of(crate).y);
    };
    for(const float gravity_scale : {1.0f, 0.1f})
    {
        const int steps_to_sleep = run(gravity_scale, settle_steps, false).first;
        require(steps_to_sleep > 4 && steps_to_sleep < settle_steps, "the crate falls asleep");
        for(int early = 0; early < 4; ++early)
        {
            const std::string when = std::to_string(early) + " steps before it sleeps, with " +
                                     std::to_string(gravity_scale) + " of gravity";
            check(run(gravity_scale, steps_to_sleep - early, false).second > 1.0f,
                  "a crate falls when its plate goes " + when);
            check(run(gravity_scale, steps_to_sleep - early, true).second > 1.0f,
                  "a crate falls when it is lifted " + when);
        }
    }
}

/// A trigger, or a wall on a layer the crate does not collide with, passes a sleeping crate without waking it.
void test_what_a_crate_does_not_touch_lets_it_sleep(rtti::context& ctx)
{
    std::printf("test_what_a_crate_does_not_touch_lets_it_sleep\n");
    constexpr int other_layer = 1 << 9;
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto& crate_body = crate.get<physics_component>();
    layer_mask passes;
    passes.mask = other_layer;
    crate_body.set_collision_exclude_mask(passes);
    auto trigger = fx.spawn_box("trigger", {-10.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::static_body);
    trigger.get<physics_component>().set_is_sensor(true);
    auto ghost = fx.spawn_box("ghost", {-10.0f, 0.5f, 5.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::static_body);
    ghost.get_or_emplace<layer_component>().layers.mask = other_layer;
    fx.begin();
    fx.step(settle_steps);
    require(crate_body.is_sleeping(), "the crate has fallen asleep on the ground");
    for(auto passing : {trigger, ghost})
    {
        passing.get<transform_component>().set_position_global({-0.8f, 0.5f, 0.0f});
        fx.step(1);
        check(crate_body.is_sleeping(), "a crate sleeps on when what it does not collide with is placed into it");
        passing.get<transform_component>().set_position_global({-10.0f, 0.5f, 0.0f});
        fx.step(1);
        check(crate_body.is_sleeping(), "and when that leaves");
    }
}

/// A wall placed into a sleeping crate wakes it, and the crate is pushed out of the wall.
void test_a_wall_placed_into_a_sleeping_crate_pushes_it_out(rtti::context& ctx)
{
    std::printf("test_a_wall_placed_into_a_sleeping_crate_pushes_it_out\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto crate = fx.spawn_box("crate", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto wall = fx.spawn_box("wall", {-10.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::static_body);
    fx.begin();
    fx.step(settle_steps);
    require(crate.get<physics_component>().is_sleeping(), "the crate has fallen asleep on the ground");
    wall.get<transform_component>().set_position_global({-0.8f, 0.5f, 0.0f});
    fx.step(60);
    check(fx.position_of(crate).x > 0.15f, "a crate asleep where a wall is placed is pushed out of it");
}

/**
 * A prefab instance is made at the prefab's own pose and placed after it, in the same frame. Its kinematic body stands
 * at the place after the next step without passing through what lies between, and so does one moved further or turned
 * further than a step carries, or moved while inactive.
 */
void test_kinematic_bodies_are_placed(rtti::context& ctx)
{
    std::printf("test_kinematic_bodies_are_placed\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto between = fx.spawn_box("between", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.begin();
    fx.step(30);
    const math::vec3 rest = fx.position_of(between);

    auto stands_at = [&](entt::handle body, float x, float z)
    {
        auto hit = fx.backend->ray_cast({x, 5.0f, z}, {0.0f, -1.0f, 0.0f}, 10.0f, everything, false);
        return hit && hit->entity == body.entity();
    };
    auto place = [](entt::handle body, const math::vec3& position)
    {
        body.get<transform_component>().set_position_global(position);
    };
    auto box_is_untouched = [&]()
    {
        return math::length(fx.position_of(between) - rest) < 1e-3f;
    };

    // Made on one side of the box and placed on the other, as Scene.Instantiate(prefab, position) does.
    auto beside = fx.spawn_box("beside", {-2.5f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::kinematic);
    place(beside, {2.5f, 0.5f, 0.0f});
    auto distant = fx.spawn_box("distant", {-20.0f, 0.5f, 10.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::kinematic);
    place(distant, {20.0f, 0.5f, 10.0f});
    fx.step(1);
    check(stands_at(beside, 2.5f, 0.0f), "a new kinematic body stands where it was placed after one step");
    check(stands_at(distant, 20.0f, 10.0f), "a new kinematic body placed far away stands there after one step");
    fx.step(10);
    check(box_is_untouched(), "placing a new kinematic body does not pass it through the box between");

    place(distant, {-20.0f, 0.5f, 10.0f});
    fx.step(1);
    check(stands_at(distant, -20.0f, 10.0f), "a kinematic body moved further than a step carries stands there");
    fx.step(30);
    check(stands_at(distant, -20.0f, 10.0f), "and stays there");

    // A bar along x, turned a quarter turn in one frame, then reaches along z.
    auto bar = fx.spawn_box("bar", {0.0f, 0.5f, -10.0f}, {4.0f, 1.0f, 1.0f}, rigidbody_type::kinematic);
    fx.step(5);
    check(!stands_at(bar, 0.0f, -8.5f), "the bar starts along x");
    bar.get<transform_component>().set_rotation_global(
        math::angleAxis(math::radians(90.0f), math::vec3{0.0f, 1.0f, 0.0f}));
    fx.step(1);
    check(stands_at(bar, 0.0f, -8.5f), "a kinematic body turned further than a step carries stands turned");

    // An entity pool moves its entities while they are inactive.
    beside.remove<active_component>();
    place(beside, {-2.5f, 0.5f, 0.0f});
    beside.emplace<active_component>();
    fx.step(1);
    check(stands_at(beside, -2.5f, 0.0f), "a kinematic body moved while inactive stands at its new place");
    fx.step(10);
    check(box_is_untouched(), "and did not pass through the box between on the way back");

    // A crate asleep on a platform placed far away in one step falls: the placement wakes what rested on it.
    auto platform = fx.spawn_box("platform", {0.0f, 2.5f, 20.0f}, {3.0f, 0.2f, 3.0f}, rigidbody_type::kinematic);
    auto crate = fx.spawn_box("crate", {0.0f, 3.2f, 20.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.step(60);
    fx.backend->set_body_awake(crate.get<physics_component>(), false);
    fx.step(1);
    check(crate.get<physics_component>().is_sleeping(), "the crate sleeps on the platform");
    place(platform, {40.0f, 2.5f, 20.0f});
    fx.step(30);
    check(fx.position_of(crate).y < 2.4f, "a crate asleep on a platform taken away in one step falls");
}

void test_a_sleepless_body_stays_awake(rtti::context& ctx)
{
    std::printf("test_a_sleepless_body_stays_awake\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    auto box = fx.spawn_box("box", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto& comp = box.get<physics_component>();
    comp.set_can_sleep(false);
    fx.begin();
    fx.step(10);
    fx.backend->set_body_awake(comp, false);
    fx.step(1);
    fx.backend->set_body_awake(comp, true);
    fx.step(5 * 60);
    check(!comp.is_sleeping(), "a body that may not sleep stays awake at rest once woken");
}

void test_world_stats(rtti::context& ctx)
{
    std::printf("test_world_stats\n");
    sim_fixture fx(ctx);
    fx.spawn_ground();
    fx.spawn_box("single", {0.0f, 2.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto pair = fx.spawn("pair", {5.0f, 2.0f, 0.0f});
    physics_compound_shape box;
    box.shape = physics_box_shape{};
    physics_compound_shape sphere;
    physics_sphere_shape ball;
    ball.center = {0.0f, 1.0f, 0.0f};
    sphere.shape = ball;
    auto& pair_comp = fx.add_body(pair, rigidbody_type::dynamic, physics_box_shape{});
    pair_comp.set_shapes({box, sphere});
    fx.begin();
    fx.step(1);
    const auto first = fx.backend->get_world_stats();
    check(first.body_count == 3, "the stats count every body, got " + std::to_string(first.body_count));
    check(first.shape_count == 4,
          "the stats count every shape of a compound, got " + std::to_string(first.shape_count));
    check(first.island_count == 2, "two bodies apart are two islands, got " + std::to_string(first.island_count));
    check(first.step_ms > 0.0f, "the stats time the step");
    fx.step(120);
    check(fx.backend->get_world_stats().contact_count >= 2, "the stats count the bodies resting on the ground");
}

void run_body_tests(rtti::context& ctx)
{
    test_heavy_bodies_rest_on_the_ground(ctx);
    test_a_platform_lifts_heavy_bodies(ctx);
    test_a_platform_takes_crates_along(ctx);
    test_a_platform_moved_once_a_frame_takes_crates_along(ctx);
    test_a_platform_moved_once_a_frame_keeps_its_speed(ctx);
    test_a_platform_put_elsewhere_is_there_at_once(ctx);
    test_a_platform_that_loops_starts_over(ctx);
    test_a_wall_goes_with_its_platform(ctx);
    test_a_wall_stays_when_its_platform_has_no_body(ctx);
    test_a_door_slides_in_a_moving_ship(ctx);
    test_a_carried_body_is_let_go_of_where_it_is(ctx);
    test_a_platform_that_stops_lets_a_crate_rest(ctx);
    test_a_placed_wall_strikes_nothing(ctx, false);
    test_a_placed_wall_strikes_nothing(ctx, true);
    test_heavy_stacks_stand(ctx);
    test_damping_is_exponential(ctx);
    test_sphere_cast_reports_the_contact(ctx);
    test_scale_stretches_turned_shapes_in_the_body(ctx);
    test_surface_velocity_carries_bodies(ctx);
    test_sleep_takes_the_island(ctx);
    test_kinematic_bodies_are_placed(ctx);
}

/// A crate that falls on a plate is one contact, told to whoever hears either of them: where the two touch, which way
/// each surface faces, how fast they came at each other and the push that stopped them. It ends as the crate leaves.
void test_a_landing_is_reported(rtti::context& ctx, bool is_crate_heard)
{
    std::printf("test_a_landing_is_reported\n");
    const std::string name = is_crate_heard ? "the crate hears: " : "the ground hears: ";
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    auto ground = fx.spawn_ground();
    auto crate = fx.spawn_box("crate", {0.0f, 2.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    auto bystander = fx.spawn_box("bystander", {5.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    heard.hear(is_crate_heard ? crate : ground);
    fx.begin();
    fx.step(settle_steps);

    const auto landings = heard.find(crate, ground, false);
    check_eq(int(landings.size()), 1, name + "a crate that lands and rests is in one contact");
    check_eq(heard.count_ended(crate, ground), 0, name + "that goes on");
    check_eq(heard.count_begun(bystander, ground), is_crate_heard ? 0 : 1, name + "a pair nobody hears is silent");
    if(!landings.empty())
    {
        const auto& landing = landings.front();
        check(landing.kind == contact_kind::collision && !landing.points.empty(), name + "a collision with points");
        // Two metres of fall.
        check_near(contact_recorder::get_speed(landing), std::sqrt(2.0f * 9.81f * 2.0f), 0.4f,
                   name + "its speed is the one the crate fell at");
        float impulse = 0.0f;
        bool are_placed = true;
        for(const auto& point : landing.points)
        {
            impulse += point.impulse;
            const auto& on_crate = landing.a == crate ? point.normal_on_a : point.normal_on_b;
            const auto& on_ground = landing.a == crate ? point.normal_on_b : point.normal_on_a;
            const bool is_between = std::abs(point.a.y) < 0.2f && std::abs(point.a.x) < 0.6f;
            are_placed = are_placed && is_between && on_crate.y < -0.99f && on_ground.y > 0.99f;
        }
        check(are_placed, name + "the points lie between the two, each side's normal pointing at the other");
        check(landing.points.front().impulse > 0.0f, name + "the first one took part in stopping it");
        check(impulse > 3.0f, name + "the impulse is what stopped the crate");
    }

    crate.get<transform_component>().set_position_global({0.0f, 10.0f, 0.0f});
    fx.step(2);
    const auto partings = heard.find(crate, ground, true);
    check_eq(int(partings.size()), 1, name + "taking the crate away ends the contact");
    check(!partings.empty() && partings.back().reason == contact_end_reason::separated, name + "as separated");
}

/// Touching is no impact: a crate that already stands on the ground, or is slid along a wall, meets it at no speed.
void test_a_gentle_touch_has_no_speed(rtti::context& ctx)
{
    std::printf("test_a_gentle_touch_has_no_speed\n");
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    auto ground = fx.spawn_ground();
    auto standing = fx.spawn_box("standing", {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    heard.hear(standing);
    fx.begin();
    fx.step(30);
    const auto touches = heard.find(standing, ground, false);
    check_eq(int(touches.size()), 1, "a crate standing on the ground touches it once");
    check(!touches.empty() && contact_recorder::get_speed(touches.front()) < 0.3f, "at no speed to speak of");
}

/// An entity that begins to listen during play is told how hard it is hit from then on.
void test_a_late_listener_is_told_how_hard(rtti::context& ctx)
{
    std::printf("test_a_late_listener_is_told_how_hard\n");
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    auto ground = fx.spawn_ground();
    auto crate = fx.spawn_box("crate", {0.0f, 2.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
    fx.begin();
    fx.step(5);
    heard.hear(crate);
    fx.step(settle_steps);
    const auto landings = heard.find(crate, ground, false);
    check(!landings.empty() && contact_recorder::get_speed(landings.front()) > 5.0f,
          "a crate whose script came in its fall is told how hard it lands");
}

/// A character meets what it lands on at its fall and what it walks into at its walk, whichever side hears of it.
void test_a_character_tells_how_hard_it_hits(rtti::context& ctx, bool is_character_heard)
{
    std::printf("test_a_character_tells_how_hard_it_hits\n");
    const std::string name = is_character_heard ? "the character hears: " : "the scene hears: ";
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    auto ground = fx.spawn_ground();
    auto wall = fx.spawn_box("wall", {4.0f, 2.0f, 0.0f}, {1.0f, 4.0f, 4.0f}, rigidbody_type::static_body);
    auto hero = fx.spawn_character("hero", {0.0f, 3.0f, 0.0f});
    if(is_character_heard)
    {
        heard.hear(hero);
    }
    else
    {
        heard.hear(ground);
        heard.hear(wall);
    }
    fx.begin();
    fx.step(120);
    const auto landings = heard.find(hero, ground, false);
    check_eq(int(landings.size()), 1, name + "a landing is one contact");
    if(!landings.empty())
    {
        // Two metres of fall.
        check_near(contact_recorder::get_speed(landings.front()), std::sqrt(2.0f * 9.81f * 2.0f), 0.6f,
                   name + "at the speed the character fell at");
    }

    const float walk_speed = 4.0f;
    auto& cc = hero.get<character_controller_component>();
    for(int i = 0; i < 90; ++i)
    {
        fx.backend->move_character(cc, {walk_speed * step_seconds, 0.0f, 0.0f});
        fx.step(1);
    }
    const auto hits = heard.find(hero, wall, false);
    check_eq(int(hits.size()), 1, name + "a wall walked into is one contact");
    check(!hits.empty() && std::abs(contact_recorder::get_speed(hits.front()) - walk_speed) < 0.3f,
          name + "at the speed the character walked at");
    check_eq(heard.count_begun(hero, ground), 1, name + "walking on is no new contact with the ground");
}

/// A character that stands still is hit at the speed of what flies at it, whichever side hears of it.
void test_a_character_is_told_how_hard_it_is_hit(rtti::context& ctx, bool is_character_heard)
{
    std::printf("test_a_character_is_told_how_hard_it_is_hit\n");
    const std::string name = is_character_heard ? "the character hears: " : "the crate hears: ";
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    fx.spawn_box("ground", {0.0f, -0.5f, 0.0f}, {40.0f, 1.0f, 100.0f}, rigidbody_type::static_body);
    // Each crate is a little closer than the one before, so they arrive at every part of a step.
    std::vector<std::pair<entt::handle, entt::handle>> pairs;
    for(int i = 0; i < 24; ++i)
    {
        const float z = -36.0f + 3.0f * float(i);
        auto hero = fx.spawn_character("hero", {0.0f, 1.1f, z});
        auto crate = fx.spawn_box("crate", {-4.0f + 0.01f * float(i), 1.2f, z}, {0.5f, 0.5f, 0.5f},
                                  rigidbody_type::dynamic);
        crate.get<physics_component>().set_is_using_gravity(false);
        heard.hear(is_character_heard ? hero : crate);
        pairs.emplace_back(hero, crate);
    }
    fx.begin();
    fx.step(20);
    const float speed = 10.0f;
    for(const auto& [hero, crate] : pairs)
    {
        fx.backend->apply_force(crate.get<physics_component>(), {speed, 0.0f, 0.0f}, force_mode::velocity_change);
    }
    fx.step(60);
    int met = 0;
    float slowest = speed;
    float fastest = 0.0f;
    for(const auto& [hero, crate] : pairs)
    {
        const auto hits = heard.find(hero, crate, false);
        met += hits.empty() ? 0 : 1;
        const float hit_speed = hits.empty() ? speed : contact_recorder::get_speed(hits.front());
        slowest = std::min(slowest, hit_speed);
        fastest = std::max(fastest, hit_speed);
    }
    check_eq(met, int(pairs.size()), name + "every crate that flies at a character is a contact");
    check(slowest > speed - 0.5f && fastest < speed + 0.5f,
          name + "at the speed the crate flew at, but " + std::to_string(slowest) + " to " + std::to_string(fastest));
}

/// A fall ends once: a character that lands beside the seam of two floors and walks over it falls on the first alone.
void test_a_landing_is_not_told_twice(rtti::context& ctx, bool is_landing_heard)
{
    std::printf("test_a_landing_is_not_told_twice\n");
    const std::string name = is_landing_heard ? "both floors hear: " : "the second floor hears: ";
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    const math::vec3 floor_size{20.0f, 1.0f, 100.0f};
    auto first = fx.spawn_box("first", {-10.0f, -0.5f, 0.0f}, floor_size, rigidbody_type::static_body);
    auto second = fx.spawn_box("second", {10.0f, -0.5f, 0.0f}, floor_size, rigidbody_type::static_body);
    if(is_landing_heard)
    {
        heard.hear(first);
    }
    heard.hear(second);
    // Each lands a little closer to the seam than the one before, so some meet the second floor a step later.
    std::vector<entt::handle> heroes;
    for(int i = 0; i < 40; ++i)
    {
        heroes.push_back(fx.spawn_character("hero", {-2.4f + 0.02f * float(i), 2.0f, -40.0f + 2.0f * float(i)}));
    }
    fx.begin();
    const float walk_speed = 4.0f;
    std::vector<int> landed_at(heroes.size(), -1);
    int crossed_next = 0;
    float hardest = 0.0f;
    for(int step = 0; step < 60; ++step)
    {
        for(auto hero : heroes)
        {
            fx.backend->move_character(hero.get<character_controller_component>(),
                                       {walk_speed * step_seconds, 0.0f, 0.0f});
        }
        const size_t known = heard.reports.size();
        fx.step(1);
        for(size_t i = known; i < heard.reports.size(); ++i)
        {
            const auto& report = heard.reports[i];
            const auto hero = std::find_if(heroes.begin(),
                                           heroes.end(),
                                           [&](entt::handle candidate)
                                           {
                                               return report.a == candidate || report.b == candidate;
                                           });
            const int landed = hero != heroes.end() ? landed_at[size_t(hero - heroes.begin())] : -1;
            const bool is_second = report.a == second || report.b == second;
            if(!report.has_ended && is_second && landed >= 0)
            {
                crossed_next += landed == step - 1 ? 1 : 0;
                hardest = std::max(hardest, contact_recorder::get_speed(report));
            }
        }
        for(size_t i = 0; i < heroes.size(); ++i)
        {
            const bool is_grounded = heroes[i].get<character_controller_component>().is_grounded();
            landed_at[i] = landed_at[i] < 0 && is_grounded ? step : landed_at[i];
        }
    }
    check(crossed_next > 0, name + "some characters reach the second floor one step after they landed on the first");
    check(hardest < 0.1f, name + "and none is told it fell on it, but " + std::to_string(hardest) + " m/s");
}

/// To pass by is not to touch, however large the boxes around the two are.
void test_a_character_passes_by_a_wall(rtti::context& ctx)
{
    std::printf("test_a_character_passes_by_a_wall\n");
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    fx.spawn_ground();
    auto hero = fx.spawn_character("hero", {0.0f, 1.1f, 0.0f});
    // Turned by 45 degrees, its face 0.2 m from the character's side.
    const math::vec3 toward = math::normalize(math::vec3{1.0f, 0.0f, 1.0f});
    auto wall = fx.spawn_box("wall",
                             toward * (0.5f + 0.2f + 0.5f) + math::vec3{0.0f, 1.0f, 0.0f},
                             {1.0f, 2.0f, 6.0f},
                             rigidbody_type::static_body);
    wall.get<transform_component>().set_rotation_global(
        math::angleAxis(math::radians(-45.0f), math::vec3{0.0f, 1.0f, 0.0f}));
    heard.hear(hero);
    fx.begin();
    fx.step(30);
    check_eq(heard.count_begun(hero, wall), 0, "a wall 0.2 m away is not touched");
    for(int i = 0; i < 10; ++i)
    {
        fx.backend->move_character(hero.get<character_controller_component>(), toward * 3.0f * step_seconds);
        fx.step(1);
    }
    check_eq(heard.count_begun(hero, wall), 1, "walked up to, it is");
}

/// What a sensor is told of a visitor that does not leave by itself: whose doing the end was.
void test_a_sensor_is_told_why_a_visit_ended(rtti::context& ctx)
{
    std::printf("test_a_sensor_is_told_why_a_visit_ended\n");
    contact_recorder heard;
    sim_fixture fx(ctx);
    fx.backend->set_contact_listener(heard);
    auto zone = fx.spawn_box("zone", {0.0f, 1.0f, 0.0f}, {12.0f, 2.0f, 2.0f}, rigidbody_type::static_body);
    zone.get<physics_component>().set_is_sensor(true);
    const auto spawn_visitor = [&](const std::string& visitor, float x)
    {
        auto e = fx.spawn_box(visitor, {x, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::dynamic);
        e.get<physics_component>().set_is_using_gravity(false);
        return e;
    };
    auto destroyed = spawn_visitor("destroyed", -3.0f);
    auto disabled = spawn_visitor("disabled", 0.0f);
    auto leaving = spawn_visitor("leaving", 3.0f);
    heard.hear(zone);
    fx.begin();
    fx.step(5);
    check(heard.count_begun(zone, destroyed) == 1 && heard.count_begun(zone, disabled) == 1 &&
              heard.count_begun(zone, leaving) == 1,
          "a sensor hears of each visitor once");
    for(const auto& report : heard.reports)
    {
        check(report.kind == contact_kind::sensor && report.a == zone && !report.points.empty() &&
                  contact_recorder::get_speed(report) == 0.0f,
              "as the sensor's side of a contact without a speed");
    }

    const auto get_end = [&](entt::handle visitor)
    {
        const auto ends = heard.find(zone, visitor, true);
        return ends.size() == 1 ? ends.front().reason : contact_end_reason::self_destroyed;
    };
    leaving.get<transform_component>().set_position_global({30.0f, 1.0f, 0.0f});
    fx.step(2);
    check(get_end(leaving) == contact_end_reason::separated, "a visitor that leaves has separated");
    disabled.remove<active_component>();
    fx.step(2);
    check(get_end(disabled) == contact_end_reason::other_disabled, "one turned off ends as the other disabled");
    // The report comes while the visitor is still whole; its handle is only compared.
    const auto destroyed_entity = destroyed.entity();
    fx.forget(destroyed);
    scene::destroy_entity(destroyed);
    const auto gone = std::find_if(heard.reports.begin(),
                                   heard.reports.end(),
                                   [&](const contact_report& report)
                                   {
                                       return report.has_ended && report.b.entity() == destroyed_entity;
                                   });
    check(gone != heard.reports.end() && gone->reason == contact_end_reason::other_destroyed,
          "one destroyed ends as the other destroyed");
}

/// The surface material of a body is its own at every point; an entity without colliders of its own has none.
void test_surface_material_of_bodies(rtti::context& ctx)
{
    std::printf("test_surface_material_of_bodies\n");
    sim_fixture fx(ctx);
    const std::string key = "runtime:/tests/surface_metal.phyrmat";
    auto& am = ctx.get_cached<asset_manager>();
    const auto metal = am.get_asset_from_instance<physics_material>(key, std::make_shared<physics_material>());
    auto plate = fx.spawn_box("plate", {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, rigidbody_type::static_body);
    check(!get_surface_material(plate, {}), "a body without a material has none");
    plate.get<physics_component>().set_material(metal);
    check(get_surface_material(plate, {0.0f, 0.5f, 0.0f}) == metal, "a body's surface is of its physics material");
    check(!get_surface_material(fx.spawn("empty", {}), {}), "an entity without a body has none");
    check(!get_surface_material({}, {}), "and so has no entity");
    am.unload_asset<physics_material>(key);
}

void run_contact_tests(rtti::context& ctx)
{
    RUN_CASE(test_a_landing_is_reported(ctx, true));
    RUN_CASE(test_a_landing_is_reported(ctx, false));
    RUN_CASE(test_a_gentle_touch_has_no_speed(ctx));
    RUN_CASE(test_a_late_listener_is_told_how_hard(ctx));
    RUN_CASE(test_a_character_tells_how_hard_it_hits(ctx, true));
    RUN_CASE(test_a_character_tells_how_hard_it_hits(ctx, false));
    RUN_CASE(test_a_character_is_told_how_hard_it_is_hit(ctx, true));
    RUN_CASE(test_a_character_is_told_how_hard_it_is_hit(ctx, false));
    RUN_CASE(test_a_landing_is_not_told_twice(ctx, true));
    RUN_CASE(test_a_landing_is_not_told_twice(ctx, false));
    RUN_CASE(test_a_character_passes_by_a_wall(ctx));
    RUN_CASE(test_a_sensor_is_told_why_a_visit_ended(ctx));
}

void run_box3d_suite(rtti::context& ctx)
{
    RUN_CASE(test_dynamic_bodies_settle(ctx));
    RUN_CASE(test_gravity_and_constraints(ctx));
    RUN_CASE(test_scale_is_baked_into_shapes(ctx));
    RUN_CASE(test_convex_mesh_shapes(ctx));
    RUN_CASE(test_thin_convex_meshes(ctx));
    RUN_CASE(test_thin_cylinders(ctx));
    RUN_CASE(test_sensors_have_no_response(ctx));
    RUN_CASE(test_queries(ctx));
    RUN_CASE(test_forces(ctx));
    RUN_CASE(test_frozen_rotation_keeps_the_authored_mass(ctx));
    RUN_CASE(test_frozen_position_holds(ctx));
    RUN_CASE(test_some_frozen_rotation_axes(ctx));
    RUN_CASE(test_a_frozen_kinematic_body_follows_its_transform(ctx));
    RUN_CASE(test_kinematic_pushes_dynamic(ctx));
    RUN_CASE(test_bodies_come_and_go_during_play(ctx));
    RUN_CASE(test_character_controller(ctx));
    RUN_CASE(test_moves_are_shared_by_time());
    std::printf("character slopes\n");
    run_character_slope_tests(ctx);
    std::printf("character steps\n");
    run_character_step_tests(ctx);
    std::printf("moving ground\n");
    run_moving_ground_tests(ctx);
    std::printf("body interpolation\n");
    run_body_interpolation_tests(ctx);
    test_default_steps_keep_real_time(ctx);
    std::printf("bodies\n");
    run_body_tests(ctx);
    std::printf("contacts\n");
    run_contact_tests(ctx);
    RUN_CASE(test_surface_material_of_bodies(ctx));
    RUN_CASE(test_a_crate_asleep_on_a_plate_falls_without_it(ctx));
    RUN_CASE(test_a_crate_about_to_sleep_falls_without_its_plate(ctx));
    RUN_CASE(test_what_a_crate_does_not_touch_lets_it_sleep(ctx));
    RUN_CASE(test_a_wall_placed_into_a_sleeping_crate_pushes_it_out(ctx));
    RUN_CASE(test_a_sleepless_body_stays_awake(ctx));
    RUN_CASE(test_world_stats(ctx));
}

REGISTER_TEST_SUITE("box3d backend smoke", run_box3d_suite)
