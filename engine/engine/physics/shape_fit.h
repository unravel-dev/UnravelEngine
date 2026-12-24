#pragma once
#include <engine/engine_export.h>

#include <engine/physics/ecs/components/physics_component.h>
#include <engine/rendering/mesh_shape.h>
#include <entt/entt.hpp>
#include <hpp/string_view.hpp>
#include <math/math.h>

namespace unravel
{

/// How thick a collider is made, in meters, along an axis its mesh is flat on: bodies pass through one without depth.
inline constexpr float FLAT_MESH_SHAPE_THICKNESS = 0.1f;

/**
 * @brief The collider shape that encloses a mesh, in the mesh's own space, as physics_component takes it.
 * @param bounds The box of the mesh as it is drawn up close (mesh::get_detail_bounds), bind pose for a skinned one.
 * @param kind The generator a built-in shape is made by: a sphere, a capsule and a cylinder get the collider of their
 *        kind. Every other mesh, mesh_shape_kind::none included, gets the box of its bounds.
 *
 * A mesh with no height (a ground plane) gets a box whose top is the mesh, so what rests on it touches what is drawn.
 */
ENGINE_EXPORT auto make_shape_for_mesh(const math::bbox& bounds, mesh_shape_kind kind) -> physics_compound_shape;

/**
 * @brief Why nothing can collide with the body of @p entity, in a sentence that says what is missing: it holds no shape,
 * or only Mesh shapes without their mesh.
 *
 * Empty for a body that has a shape, for an entity without a body, and for one that needs no shape of its own: a
 * destructible, whose pieces are its shapes, and a body a joint holds, as an anchor other bodies hang on is.
 */
ENGINE_EXPORT auto find_body_shape_problem(entt::handle entity) -> hpp::string_view;

} // namespace unravel
