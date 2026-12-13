#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>
#include <engine/layers/layer_mask.h>
#include <engine/navigation/nav_settings.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{
class transform_component;

/**
 * @brief Where navigation meshes are built: a box centred on its entity, as whole tiles of the world's tile grid.
 *
 * Every tile whose square the box meets across x and z is the volume's, from the box's bottom to its top; the entity's
 * turn does not turn it. Volumes side by side, in one scene or in several, meet at their tiles' borders and connect
 * there.
 *
 * In edit mode the tiles are kept built as the scene changes and saved in the compiled cache under the bake key, which
 * the component saves; the scene keeps only the key, so the mesh never needs merging. A volume set to Bake In Game
 * keeps no file: the game builds it when it asks.
 */
class ENGINE_EXPORT nav_mesh_volume_component : public component_crtp<nav_mesh_volume_component, owned_component>
{
public:
    /// The box's size in metres, before the entity's scale.
    math::vec3 size{32.0f, 8.0f, 32.0f};
    /// The agent types it builds a mesh for.
    nav_agent_type_mask agent_types{};
    /// Which geometry its tiles are built from.
    nav_geometry geometry{nav_geometry::colliders};
    /// Entities on none of these layers are left out of its tiles.
    layer_mask include_layers{layer_reserved::everything_layer};
    /// When its tiles are built.
    nav_bake bake{nav_bake::ahead_of_time};
    /// What rebuilds while the game plays.
    nav_runtime_updates runtime_updates{nav_runtime_updates::obstacles};
    /// How finely its tiles sample the ground.
    nav_detail detail{nav_detail::standard};

    /// The content hash of what its tiles were built from, which names its file in the compiled cache; 0 before its
    /// first bake. Derived from the scene, never an edit of its own.
    auto get_bake_key() const -> uint64_t
    {
        return bake_key_;
    }
    void set_bake_key(uint64_t key)
    {
        bake_key_ = key;
    }

    /// The box in world space, before it snaps to tiles: the position of @p transform, its entity's, at its centre,
    /// its size scaled by the entity's scale.
    auto get_world_bounds(const transform_component& transform) const -> math::bbox;

private:
    uint64_t bake_key_ = 0;
};

} // namespace unravel
