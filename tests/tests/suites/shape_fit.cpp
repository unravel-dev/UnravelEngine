/*
 * The collider shape a body gets from its model (make_shape_for_mesh), and what is said of a body nothing collides with
 * (find_body_shape_problem).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "shape fit"
 *
 *   - a built-in sphere, capsule and cylinder get the collider of their kind, any other mesh the box of its bounds;
 *   - a mesh flat on an axis gets a thickness there: below the surface for a floor, on both sides for a wall; a thin mesh
 *     keeps its own;
 *   - a body without shapes, or with only a Mesh shape without its mesh, has a problem; a destructible and a body a
 *     joint holds need no shape.
 */

#include "../tests.h"

#include <engine/ecs/scene.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/joint_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/shape_fit.h>

#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{
constexpr float TOLERANCE = 0.0001f;

auto make_bounds(const math::vec3& min, const math::vec3& max) -> math::bbox
{
    return math::bbox(min, max);
}

void check_vector(const math::vec3& actual, const math::vec3& expected, const std::string& what)
{
    check_near(actual.x, expected.x, TOLERANCE, what + " (x)");
    check_near(actual.y, expected.y, TOLERANCE, what + " (y)");
    check_near(actual.z, expected.z, TOLERANCE, what + " (z)");
}

template<typename Shape>
auto fit(const math::vec3& min, const math::vec3& max, mesh_shape_kind kind) -> Shape
{
    const auto fitted = make_shape_for_mesh(make_bounds(min, max), kind);
    const auto* shape = hpp::get_if<Shape>(&fitted.shape);
    require(shape != nullptr, "the mesh gets a shape of its kind");
    return *shape;
}

void test_round_shapes()
{
    const auto sphere = fit<physics_sphere_shape>({-0.5f, 0.0f, -0.5f}, {0.5f, 1.0f, 0.5f}, mesh_shape_kind::sphere);
    check_near(sphere.radius, 0.5f, TOLERANCE, "a sphere's radius");
    check_vector(sphere.center, {0.0f, 0.5f, 0.0f}, "a sphere's center");
    const auto icosphere = fit<physics_sphere_shape>({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, mesh_shape_kind::icosphere);
    check_near(icosphere.radius, 1.0f, TOLERANCE, "an icosphere's radius");

    const auto capsule = fit<physics_capsule_shape>({-0.5f, -1.0f, -0.5f}, {0.5f, 1.0f, 0.5f}, mesh_shape_kind::capsule);
    check_near(capsule.radius, 0.5f, TOLERANCE, "a capsule's radius");
    check_near(capsule.length, 1.0f, TOLERANCE, "a capsule's length is between its sphere centers");

    const auto cylinder = fit<physics_cylinder_shape>({-0.5f, -1.0f, -0.5f}, {0.5f, 1.0f, 0.5f}, mesh_shape_kind::cylinder);
    check_near(cylinder.radius, 0.5f, TOLERANCE, "a cylinder's radius");
    check_near(cylinder.length, 2.0f, TOLERANCE, "a cylinder's length is its height");
}

void test_boxes()
{
    const auto box = fit<physics_box_shape>({-1.0f, 0.0f, -2.0f}, {1.0f, 3.0f, 2.0f}, mesh_shape_kind::none);
    check_vector(box.extends, {2.0f, 3.0f, 4.0f}, "an imported mesh's box is as large as its bounds");
    check_vector(box.center, {0.0f, 1.5f, 0.0f}, "and lies where they do");

    const auto thin = fit<physics_box_shape>({-1.0f, 0.0f, -1.0f}, {1.0f, 0.02f, 1.0f}, mesh_shape_kind::none);
    check_near(thin.extends.y, 0.02f, TOLERANCE, "a thin mesh keeps its thickness");

    const auto floor = fit<physics_box_shape>({-5.0f, 0.0f, -5.0f}, {5.0f, 0.0f, 5.0f}, mesh_shape_kind::plane);
    check_near(floor.extends.y, FLAT_MESH_SHAPE_THICKNESS, TOLERANCE, "a floor gets a thickness");
    check_near(floor.center.y + floor.extends.y * 0.5f, 0.0f, TOLERANCE, "below its surface, so things rest on what is drawn");

    const auto wall = fit<physics_box_shape>({-5.0f, 0.0f, 2.0f}, {5.0f, 4.0f, 2.0f}, mesh_shape_kind::none);
    check_near(wall.extends.z, FLAT_MESH_SHAPE_THICKNESS, TOLERANCE, "a wall gets a thickness");
    check_near(wall.center.z, 2.0f, TOLERANCE, "on both of its sides");
}

void test_body_problems()
{
    scene world("shape_fit");
    auto crate = world.create_entity("crate");
    check(find_body_shape_problem(crate).empty(), "an entity without a body has no problem");
    check(find_body_shape_problem({}).empty(), "nor has no entity");

    auto& body = crate.emplace<physics_component>();
    check(!find_body_shape_problem(crate).empty(), "a body without a shape has one");
    body.set_shapes({{physics_box_shape{}}});
    check(find_body_shape_problem(crate).empty(), "a body with a shape has none");
    body.set_shapes({{physics_mesh_shape{}}});
    check(!find_body_shape_problem(crate).empty(), "a Mesh shape without its mesh is no shape");
    body.set_shapes({{physics_box_shape{}}, {physics_mesh_shape{}}});
    check(find_body_shape_problem(crate).empty(), "beside another shape it takes nothing away: that one collides");

    auto vase = world.create_entity("vase");
    vase.emplace<physics_component>();
    vase.emplace<destructible_component>();
    check(find_body_shape_problem(vase).empty(), "a destructible's pieces are its shapes");

    auto anchor = world.create_entity("anchor");
    anchor.emplace<physics_component>();
    check(!find_body_shape_problem(anchor).empty(), "an anchor nothing hangs on has a problem");
    auto& joint = crate.emplace<joint_component>();
    joint.set_body_a(anchor);
    check(find_body_shape_problem(anchor).empty(), "a body a joint holds needs no shape");
}

void run_shape_fit(rtti::context& /*ctx*/)
{
    RUN_CASE(test_round_shapes());
    RUN_CASE(test_boxes());
    RUN_CASE(test_body_problems());
}

} // namespace

REGISTER_TEST_SUITE("shape fit", run_shape_fit)
