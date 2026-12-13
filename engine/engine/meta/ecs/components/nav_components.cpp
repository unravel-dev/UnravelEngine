#include "nav_components.hpp"

#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/layers/layer_mask.hpp>
#include <engine/meta/navigation/nav_settings.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/string.hpp>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>

namespace unravel
{

namespace
{
/// @p key as 16 hex digits: a JSON number would round a 64-bit key.
auto format_nav_bake_key(uint64_t key) -> std::string
{
    char text[17] = {};
    std::snprintf(text, sizeof(text), "%016" PRIx64, key);
    return text;
}

/// The key 16 hex digits hold; 0 for anything else.
auto parse_nav_bake_key(const std::string& text) -> uint64_t
{
    if(text.empty() || text.size() > 16 || text.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
    {
        return 0;
    }
    return uint64_t(std::strtoull(text.c_str(), nullptr, 16));
}

} // namespace

REFLECT(nav_geometry)
{
    entt::meta_factory<nav_geometry>{}
        .type("nav_geometry"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_geometry"},
            entt::attribute{"pretty_name", "Navigation Geometry"},
        })
        .data<nav_geometry::colliders>("colliders"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "colliders"},
            entt::attribute{"pretty_name", "Colliders"},
            entt::attribute{"tooltip", "The colliders of static and kinematic bodies, terrains and colliding plants: "
                                       "where characters can walk."},
        })
        .data<nav_geometry::render_meshes>("render_meshes"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "render_meshes"},
            entt::attribute{"pretty_name", "Render Meshes"},
            entt::attribute{"tooltip", "The meshes of models, whether or not they collide."},
        })
        .data<nav_geometry::both>("both"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "both"},
            entt::attribute{"pretty_name", "Both"},
            entt::attribute{"tooltip", "Colliders and the meshes of models."},
        });
}

REFLECT(nav_bake)
{
    entt::meta_factory<nav_bake>{}
        .type("nav_bake"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_bake"},
            entt::attribute{"pretty_name", "Navigation Bake"},
        })
        .data<nav_bake::ahead_of_time>("ahead_of_time"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ahead_of_time"},
            entt::attribute{"pretty_name", "Ahead of Time"},
            entt::attribute{"tooltip",
                            "The tiles are built in edit mode as the scene changes, and a deploy ships them."},
        })
        .data<nav_bake::in_game>("in_game"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "in_game"},
            entt::attribute{"pretty_name", "In Game"},
            entt::attribute{"tooltip", "The game builds the tiles when it asks, for a level it makes as it goes. Nothing "
                                       "ships, and edit mode shows the tiles without saving them."},
        });
}

REFLECT(nav_runtime_updates)
{
    entt::meta_factory<nav_runtime_updates>{}
        .type("nav_runtime_updates"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_runtime_updates"},
            entt::attribute{"pretty_name", "Navigation Runtime Updates"},
        })
        .data<nav_runtime_updates::off>("off"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "off"},
            entt::attribute{"pretty_name", "Off"},
            entt::attribute{"tooltip", "Nothing rebuilds while the game plays. Obstacles are only steered around, and the "
                                       "tiles keep no voxel cache."},
        })
        .data<nav_runtime_updates::obstacles>("obstacles"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "obstacles"},
            entt::attribute{"pretty_name", "Obstacles"},
            entt::attribute{"tooltip", "Obstacles and areas rebuild the tiles under them from a voxel cache the tiles "
                                       "keep."},
        })
        .data<nav_runtime_updates::geometry>("geometry"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "geometry"},
            entt::attribute{"pretty_name", "Geometry"},
            entt::attribute{"tooltip", "Obstacles, areas, and static colliders added, moved or removed while the game "
                                       "plays. The game reads the colliders the volume builds from twice a second for "
                                       "it."},
        });
}

REFLECT(nav_detail)
{
    entt::meta_factory<nav_detail>{}
        .type("nav_detail"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_detail"},
            entt::attribute{"pretty_name", "Navigation Detail"},
        })
        .data<nav_detail::coarse>("coarse"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "coarse"},
            entt::attribute{"pretty_name", "Coarse"},
            entt::attribute{"tooltip", "Voxels of half the agent's radius: the fastest builds, with corners cut by up to "
                                       "half a radius."},
        })
        .data<nav_detail::standard>("standard"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "standard"},
            entt::attribute{"pretty_name", "Standard"},
            entt::attribute{"tooltip", "Voxels of a third of the agent's radius."},
        })
        .data<nav_detail::fine>("fine"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fine"},
            entt::attribute{"pretty_name", "Fine"},
            entt::attribute{"tooltip", "Voxels of a quarter of the agent's radius: the slowest builds and the most "
                                       "polygons, for narrow gaps."},
        });
}

REFLECT(nav_area_mode)
{
    entt::meta_factory<nav_area_mode>{}
        .type("nav_area_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_area_mode"},
            entt::attribute{"pretty_name", "Nav Area Mode"},
        })
        .data<nav_area_mode::mark_geometry>("mark_geometry"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mark_geometry"},
            entt::attribute{"pretty_name", "Mark Geometry"},
            entt::attribute{"tooltip", "The ground this entity's geometry and its children's make is of the area."},
        })
        .data<nav_area_mode::mark_volume>("mark_volume"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mark_volume"},
            entt::attribute{"pretty_name", "Mark Volume"},
            entt::attribute{"tooltip", "The ground inside the shape is of the area, whatever made it. When the shape "
                                       "appears or moves in play, a polygon of the mesh takes the area whole when the "
                                       "shape covers half of it or it holds a fifth of the shape. A Not Walkable shape "
                                       "also has the tiles under it rebuilt without its ground when the volume's "
                                       "Runtime Updates are on."},
        })
        .data<nav_area_mode::leave_out>("leave_out"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "leave_out"},
            entt::attribute{"pretty_name", "Leave Out"},
            entt::attribute{"tooltip", "This entity's geometry and its children's are left out of the mesh, as if they "
                                       "were not there."},
        });
}

REFLECT(nav_area_shape)
{
    entt::meta_factory<nav_area_shape>{}
        .type("nav_area_shape"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_area_shape"},
            entt::attribute{"pretty_name", "Nav Area Shape"},
        })
        .data<nav_area_shape::box>("box"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "box"},
            entt::attribute{"pretty_name", "Box"},
        })
        .data<nav_area_shape::cylinder>("cylinder"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cylinder"},
            entt::attribute{"pretty_name", "Cylinder"},
        });
}

REFLECT(nav_mesh_volume_component)
{
    entt::meta_factory<nav_mesh_volume_component>{}
        .type("nav_mesh_volume_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_mesh_volume_component"},
            entt::attribute{"category", "Navigation"},
            entt::attribute{"pretty_name", "Nav Mesh Volume"},
        })
        .func<&component_meta<nav_mesh_volume_component>::exists>("component_exists"_hs)
        .func<&component_meta<nav_mesh_volume_component>::add>("component_add"_hs)
        .func<&component_meta<nav_mesh_volume_component>::remove>("component_remove"_hs)
        .func<&component_meta<nav_mesh_volume_component>::save>("component_save"_hs)
        .func<&component_meta<nav_mesh_volume_component>::load>("component_load"_hs)
        .data<&nav_mesh_volume_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 0.1f},
            entt::attribute{"step", 0.5f},
            entt::attribute{"tooltip", "The box's size in metres, centred on the entity and scaled by its scale. Its tiles "
                                       "are every tile of the grid whose square the box meets, from the box's bottom to "
                                       "its top. The entity's turn does not turn it."},
        })
        .data<&nav_mesh_volume_component::agent_types>("agent_types"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "agent_types"},
            entt::attribute{"pretty_name", "Agent Types"},
            entt::attribute{"tooltip", "The agent types it builds a mesh for, from the project's Navigation settings."},
        })
        .data<&nav_mesh_volume_component::geometry>("geometry"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "geometry"},
            entt::attribute{"pretty_name", "Geometry"},
            entt::attribute{"tooltip", "Which geometry its tiles are built from."},
        })
        .data<&nav_mesh_volume_component::include_layers>("include_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "include_layers"},
            entt::attribute{"pretty_name", "Include Layers"},
            entt::attribute{"tooltip", "Entities on none of these layers are left out of its tiles."},
        })
        .data<&nav_mesh_volume_component::bake>("bake"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bake"},
            entt::attribute{"pretty_name", "Bake"},
            entt::attribute{"tooltip", "When its tiles are built: ahead of time and shipped with the game, or by the "
                                       "game when it asks."},
        })
        .data<&nav_mesh_volume_component::runtime_updates>("runtime_updates"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "runtime_updates"},
            entt::attribute{"pretty_name", "Runtime Updates"},
            entt::attribute{"tooltip", "What rebuilds its tiles while the game plays. Obstacles and Geometry keep a voxel "
                                       "cache with each tile, which costs memory."},
        })
        .data<&nav_mesh_volume_component::detail>("detail"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "detail"},
            entt::attribute{"pretty_name", "Detail"},
            entt::attribute{"tooltip", "How finely its tiles sample the ground, as a share of each agent type's radius."},
        });
}

SAVE(nav_mesh_volume_component)
{
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("agent_types", obj.agent_types));
    try_save(ar, ser20::make_nvp("geometry", obj.geometry));
    try_save(ar, ser20::make_nvp("include_layers", obj.include_layers));
    try_save(ar, ser20::make_nvp("bake", obj.bake));
    try_save(ar, ser20::make_nvp("runtime_updates", obj.runtime_updates));
    try_save(ar, ser20::make_nvp("detail", obj.detail));
    try_save(ar, ser20::make_nvp("bake_key", format_nav_bake_key(obj.get_bake_key())));
}
SAVE_INSTANTIATE(nav_mesh_volume_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_mesh_volume_component, ser20::oarchive_binary_t);

LOAD(nav_mesh_volume_component)
{
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("agent_types", obj.agent_types));
    try_load(ar, ser20::make_nvp("geometry", obj.geometry));
    try_load(ar, ser20::make_nvp("include_layers", obj.include_layers));
    try_load(ar, ser20::make_nvp("bake", obj.bake));
    try_load(ar, ser20::make_nvp("runtime_updates", obj.runtime_updates));
    try_load(ar, ser20::make_nvp("detail", obj.detail));
    std::string bake_key;
    if(try_load(ar, ser20::make_nvp("bake_key", bake_key)))
    {
        obj.set_bake_key(parse_nav_bake_key(bake_key));
    }
}
LOAD_INSTANTIATE(nav_mesh_volume_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_mesh_volume_component, ser20::iarchive_binary_t);

REFLECT(nav_area_component)
{
    entt::meta_factory<nav_area_component>{}
        .type("nav_area_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_area_component"},
            entt::attribute{"category", "Navigation"},
            entt::attribute{"pretty_name", "Nav Area"},
        })
        .func<&component_meta<nav_area_component>::exists>("component_exists"_hs)
        .func<&component_meta<nav_area_component>::add>("component_add"_hs)
        .func<&component_meta<nav_area_component>::remove>("component_remove"_hs)
        .func<&component_meta<nav_area_component>::save>("component_save"_hs)
        .func<&component_meta<nav_area_component>::load>("component_load"_hs)
        .data<&nav_area_component::mode>("mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mode"},
            entt::attribute{"pretty_name", "Mode"},
            entt::attribute{"tooltip", "Whether it marks the ground this entity's geometry makes, marks the ground inside "
                                       "a shape, or leaves this entity's geometry out."},
        })
        .data<&nav_area_component::area>("area"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "area"},
            entt::attribute{"pretty_name", "Area"},
            entt::attribute{"tooltip", "The kind of ground it marks, from the project's Navigation settings. Not "
                                       "Walkable leaves it out of the mesh, and agents keep their radius from its edge."},
        })
        .data<&nav_area_component::shape>("shape"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "shape"},
            entt::attribute{"pretty_name", "Shape"},
            entt::attribute{"tooltip", "Mark Volume: a box turned with the entity about the vertical, or an upright "
                                       "cylinder."},
        })
        .data<&nav_area_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Mark Volume: the shape's size in metres, scaled by the entity's scale. A "
                                       "cylinder's diameter is its size across x and its height its size along y."},
        })
        .data<&nav_area_component::agent_types>("agent_types"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "agent_types"},
            entt::attribute{"pretty_name", "Agent Types"},
            entt::attribute{"tooltip", "The agent types it is for. The meshes of the others do not see it."},
        });
}

SAVE(nav_area_component)
{
    try_save(ar, ser20::make_nvp("mode", obj.mode));
    try_save(ar, ser20::make_nvp("area", obj.area));
    try_save(ar, ser20::make_nvp("shape", obj.shape));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("agent_types", obj.agent_types));
}
SAVE_INSTANTIATE(nav_area_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_area_component, ser20::oarchive_binary_t);

LOAD(nav_area_component)
{
    try_load(ar, ser20::make_nvp("mode", obj.mode));
    try_load(ar, ser20::make_nvp("area", obj.area));
    try_load(ar, ser20::make_nvp("shape", obj.shape));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("agent_types", obj.agent_types));
}
LOAD_INSTANTIATE(nav_area_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_area_component, ser20::iarchive_binary_t);

REFLECT(nav_obstacle_shape)
{
    entt::meta_factory<nav_obstacle_shape>{}
        .type("nav_obstacle_shape"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_obstacle_shape"},
            entt::attribute{"pretty_name", "Nav Obstacle Shape"},
        })
        .data<nav_obstacle_shape::from_collider>("from_collider"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "from_collider"},
            entt::attribute{"pretty_name", "From Collider"},
            entt::attribute{"tooltip", "The collider shapes of the entity and its children. Without any, a box of "
                                       "the obstacle's size."},
        })
        .data<nav_obstacle_shape::box>("box"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "box"},
            entt::attribute{"pretty_name", "Box"},
            entt::attribute{"tooltip", "A box turned with the entity."},
        })
        .data<nav_obstacle_shape::cylinder>("cylinder"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cylinder"},
            entt::attribute{"pretty_name", "Cylinder"},
            entt::attribute{"tooltip", "An upright cylinder standing on its base."},
        });
}

REFLECT(nav_obstacle_component)
{
    entt::meta_factory<nav_obstacle_component>{}
        .type("nav_obstacle_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_obstacle_component"},
            entt::attribute{"category", "Navigation"},
            entt::attribute{"pretty_name", "Nav Obstacle"},
        })
        .func<&component_meta<nav_obstacle_component>::exists>("component_exists"_hs)
        .func<&component_meta<nav_obstacle_component>::add>("component_add"_hs)
        .func<&component_meta<nav_obstacle_component>::remove>("component_remove"_hs)
        .func<&component_meta<nav_obstacle_component>::save>("component_save"_hs)
        .func<&component_meta<nav_obstacle_component>::load>("component_load"_hs)
        .data<&nav_obstacle_component::shape>("shape"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "shape"},
            entt::attribute{"pretty_name", "Shape"},
            entt::attribute{"tooltip", "What it blocks: the entity's colliders, a box or an upright cylinder."},
        })
        .data<&nav_obstacle_component::center>("center"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "center"},
            entt::attribute{"pretty_name", "Center"},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Box and Cylinder: the shape's middle in the entity's space, so a door turning on "
                                       "its hinge blocks where its leaf is."},
        })
        .data<&nav_obstacle_component::size>("size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "size"},
            entt::attribute{"pretty_name", "Size"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Box and Cylinder: the shape's size in metres, scaled by the entity's scale. A "
                                       "cylinder's diameter is its size across x and its height its size along y."},
        })
        .data<&nav_obstacle_component::carve_when_still>("carve_when_still"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "carve_when_still"},
            entt::attribute{"pretty_name", "Carve When Still"},
            entt::attribute{"tooltip", "Cuts it out of the mesh once it has stood still for Still Time, so paths go round "
                                       "it. Off, agents only steer round it, and a closed door does not stop a path "
                                       "through it."},
        })
        .data<&nav_obstacle_component::still_time>("still_time"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "still_time"},
            entt::attribute{"pretty_name", "Still Time"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"format", "%.2f s"},
            entt::attribute{"tooltip", "How long it stands still before it is cut out of the mesh. Each cut builds the "
                                       "tiles under it again, so something that stops and starts often waits longer."},
        });
}

SAVE(nav_obstacle_component)
{
    try_save(ar, ser20::make_nvp("shape", obj.shape));
    try_save(ar, ser20::make_nvp("center", obj.center));
    try_save(ar, ser20::make_nvp("size", obj.size));
    try_save(ar, ser20::make_nvp("carve_when_still", obj.carve_when_still));
    try_save(ar, ser20::make_nvp("still_time", obj.still_time));
}
SAVE_INSTANTIATE(nav_obstacle_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_obstacle_component, ser20::oarchive_binary_t);

LOAD(nav_obstacle_component)
{
    try_load(ar, ser20::make_nvp("shape", obj.shape));
    try_load(ar, ser20::make_nvp("center", obj.center));
    try_load(ar, ser20::make_nvp("size", obj.size));
    try_load(ar, ser20::make_nvp("carve_when_still", obj.carve_when_still));
    try_load(ar, ser20::make_nvp("still_time", obj.still_time));
}
LOAD_INSTANTIATE(nav_obstacle_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_obstacle_component, ser20::iarchive_binary_t);

REFLECT(nav_link_traversal)
{
    entt::meta_factory<nav_link_traversal>{}
        .type("nav_link_traversal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_link_traversal"},
            entt::attribute{"pretty_name", "Nav Link Traversal"},
        })
        .data<nav_link_traversal::walk>("walk"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "walk"},
            entt::attribute{"pretty_name", "Walk"},
            entt::attribute{"tooltip", "The agent walks across in a straight line."},
        })
        .data<nav_link_traversal::jump>("jump"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "jump"},
            entt::attribute{"pretty_name", "Jump"},
            entt::attribute{"tooltip", "The agent jumps across in an arc."},
        })
        .data<nav_link_traversal::drop>("drop"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "drop"},
            entt::attribute{"pretty_name", "Drop"},
            entt::attribute{"tooltip", "The agent steps off the edge and falls to the end."},
        })
        .data<nav_link_traversal::climb>("climb"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "climb"},
            entt::attribute{"pretty_name", "Climb"},
            entt::attribute{"tooltip", "The agent climbs from end to end at half its speed, as on a ladder."},
        })
        .data<nav_link_traversal::teleport>("teleport"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "teleport"},
            entt::attribute{"pretty_name", "Teleport"},
            entt::attribute{"tooltip", "The agent is at the end at once."},
        })
        .data<nav_link_traversal::custom>("custom"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "custom"},
            entt::attribute{"pretty_name", "Custom"},
            entt::attribute{"tooltip", "The agent stops at the start and waits. Its script plays what crossing looks "
                                       "like, then calls CompleteLink, and the agent goes on from the end."},
        });
}

REFLECT(nav_link_component)
{
    entt::meta_factory<nav_link_component>{}
        .type("nav_link_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_link_component"},
            entt::attribute{"category", "Navigation"},
            entt::attribute{"pretty_name", "Nav Link"},
        })
        .func<&component_meta<nav_link_component>::exists>("component_exists"_hs)
        .func<&component_meta<nav_link_component>::add>("component_add"_hs)
        .func<&component_meta<nav_link_component>::remove>("component_remove"_hs)
        .func<&component_meta<nav_link_component>::save>("component_save"_hs)
        .func<&component_meta<nav_link_component>::load>("component_load"_hs)
        .data<&nav_link_component::start>("start"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "start"},
            entt::attribute{"pretty_name", "Start"},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Where the link starts, in the entity's space. It joins the mesh within the agent "
                                       "type's radius across and a step up or down."},
        })
        .data<&nav_link_component::end>("end"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "end"},
            entt::attribute{"pretty_name", "End"},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Where the link ends, in the entity's space: in the tile of the start or a "
                                       "neighbouring one. It joins the mesh as the start does."},
        })
        .data<&nav_link_component::width>("width"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "width"},
            entt::attribute{"pretty_name", "Width"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "How wide the link is, in metres, across the way from start to end. 0 joins two "
                                       "points. Wider joins two edges, such as a ledge to drop off anywhere along."},
        })
        .data<&nav_link_component::two_way>("two_way"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "two_way"},
            entt::attribute{"pretty_name", "Two Way"},
            entt::attribute{"tooltip", "Whether agents cross it from the end back to the start too. Off for a drop."},
        })
        .data<&nav_link_component::traversal>("traversal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "traversal"},
            entt::attribute{"pretty_name", "Traversal"},
            entt::attribute{"tooltip", "What an agent does on it: walk, jump, drop, climb, teleport, or wait for its "
                                       "script (Custom)."},
        })
        .data<&nav_link_component::area>("area"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "area"},
            entt::attribute{"pretty_name", "Area"},
            entt::attribute{"tooltip", "What crossing it costs a path, as this area's cost for each metre between its "
                                       "ends. An agent that keeps off the area keeps off the link."},
        })
        .data<&nav_link_component::enabled>("enabled"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "enabled"},
            entt::attribute{"pretty_name", "Enabled"},
            entt::attribute{"tooltip", "Whether agents may cross it. Turning it off and on changes the mesh in place, "
                                       "with no tile built again: a door that locks."},
        });
}

SAVE(nav_link_component)
{
    try_save(ar, ser20::make_nvp("start", obj.start));
    try_save(ar, ser20::make_nvp("end", obj.end));
    try_save(ar, ser20::make_nvp("width", obj.width));
    try_save(ar, ser20::make_nvp("two_way", obj.two_way));
    try_save(ar, ser20::make_nvp("traversal", obj.traversal));
    try_save(ar, ser20::make_nvp("area", obj.area));
    try_save(ar, ser20::make_nvp("enabled", obj.enabled));
}
SAVE_INSTANTIATE(nav_link_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_link_component, ser20::oarchive_binary_t);

LOAD(nav_link_component)
{
    try_load(ar, ser20::make_nvp("start", obj.start));
    try_load(ar, ser20::make_nvp("end", obj.end));
    try_load(ar, ser20::make_nvp("width", obj.width));
    try_load(ar, ser20::make_nvp("two_way", obj.two_way));
    try_load(ar, ser20::make_nvp("traversal", obj.traversal));
    try_load(ar, ser20::make_nvp("area", obj.area));
    try_load(ar, ser20::make_nvp("enabled", obj.enabled));
}
LOAD_INSTANTIATE(nav_link_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_link_component, ser20::iarchive_binary_t);

REFLECT(nav_build_around_component)
{
    entt::meta_factory<nav_build_around_component>{}
        .type("nav_build_around_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_build_around_component"},
            entt::attribute{"category", "Navigation"},
            entt::attribute{"pretty_name", "Nav Build Around"},
        })
        .func<&component_meta<nav_build_around_component>::exists>("component_exists"_hs)
        .func<&component_meta<nav_build_around_component>::add>("component_add"_hs)
        .func<&component_meta<nav_build_around_component>::remove>("component_remove"_hs)
        .func<&component_meta<nav_build_around_component>::save>("component_save"_hs)
        .func<&component_meta<nav_build_around_component>::load>("component_load"_hs)
        .data<&nav_build_around_component::build_radius>("build_radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "build_radius"},
            entt::attribute{"pretty_name", "Build Radius"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 4096.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"format", "%.0f m"},
            entt::attribute{"tooltip", "While the game plays, the tiles of Bake In Game volumes that come within this "
                                       "distance of the entity are built, the nearest first."},
        })
        .data<&nav_build_around_component::drop_radius>("drop_radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "drop_radius"},
            entt::attribute{"pretty_name", "Drop Radius"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 4096.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"format", "%.0f m"},
            entt::attribute{"tooltip", "Tiles built that lie farther than this from every Nav Build Around are dropped. "
                                       "Kept wider than the Build Radius, it stops a tile at the edge from being built "
                                       "and dropped over and over."},
        });
}

SAVE(nav_build_around_component)
{
    try_save(ar, ser20::make_nvp("build_radius", obj.build_radius));
    try_save(ar, ser20::make_nvp("drop_radius", obj.drop_radius));
}
SAVE_INSTANTIATE(nav_build_around_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_build_around_component, ser20::oarchive_binary_t);

LOAD(nav_build_around_component)
{
    try_load(ar, ser20::make_nvp("build_radius", obj.build_radius));
    try_load(ar, ser20::make_nvp("drop_radius", obj.drop_radius));
}
LOAD_INSTANTIATE(nav_build_around_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_build_around_component, ser20::iarchive_binary_t);

REFLECT(nav_moved_by)
{
    entt::meta_factory<nav_moved_by>{}
        .type("nav_moved_by"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_moved_by"},
            entt::attribute{"pretty_name", "Nav Moved By"},
        })
        .data<nav_moved_by::agent>("agent"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "agent"},
            entt::attribute{"pretty_name", "Agent"},
            entt::attribute{"tooltip", "The agent places the entity on the mesh and turns it the way it walks."},
        })
        .data<nav_moved_by::character_controller>("character_controller"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "character_controller"},
            entt::attribute{"pretty_name", "Character Controller"},
            entt::attribute{"tooltip", "The agent gives its velocity to the entity's character controller, which moves it "
                                       "with collisions and gravity, and follows where the controller went."},
        })
        .data<nav_moved_by::script>("script"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "script"},
            entt::attribute{"pretty_name", "Script"},
            entt::attribute{"tooltip", "A script or root motion moves the entity, reading the agent's desired velocity "
                                       "and next corner, and the agent follows where the entity went."},
        });
}

REFLECT(nav_agent_priority)
{
    entt::meta_factory<nav_agent_priority>{}
        .type("nav_agent_priority"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_agent_priority"},
            entt::attribute{"pretty_name", "Nav Agent Priority"},
        })
        .data<nav_agent_priority::low>("low"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "low"},
            entt::attribute{"pretty_name", "Low"},
            entt::attribute{"tooltip", "Gives way to agents of a higher priority more than they give way to it."},
        })
        .data<nav_agent_priority::normal>("normal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal"},
            entt::attribute{"pretty_name", "Normal"},
            entt::attribute{"tooltip", "Two agents of this priority give way to each other alike."},
        })
        .data<nav_agent_priority::high>("high"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "high"},
            entt::attribute{"pretty_name", "High"},
            entt::attribute{"tooltip", "Agents of a lower priority give way to it more than it gives way to them."},
        })
        .data<nav_agent_priority::highest>("highest"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "highest"},
            entt::attribute{"pretty_name", "Highest"},
            entt::attribute{"tooltip", "Every other agent gives way to it wholly, and its path searches run at once, "
                                       "outside the crowd's budget: for a hero the player clicks around."},
        });
}

REFLECT(nav_agent_component)
{
    entt::meta_factory<nav_agent_component>{}
        .type("nav_agent_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_agent_component"},
            entt::attribute{"category", "Navigation"},
            entt::attribute{"pretty_name", "Nav Agent"},
        })
        .func<&component_meta<nav_agent_component>::exists>("component_exists"_hs)
        .func<&component_meta<nav_agent_component>::add>("component_add"_hs)
        .func<&component_meta<nav_agent_component>::remove>("component_remove"_hs)
        .func<&component_meta<nav_agent_component>::save>("component_save"_hs)
        .func<&component_meta<nav_agent_component>::load>("component_load"_hs)
        .data<&nav_agent_component::agent_type>("agent_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "agent_type"},
            entt::attribute{"pretty_name", "Agent Type"},
            entt::attribute{"tooltip", "The agent type whose navigation mesh it walks, from the project's Navigation "
                                       "settings."},
        })
        .data<&nav_agent_component::radius>("radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radius"},
            entt::attribute{"pretty_name", "Radius"},
            entt::attribute{"min", 0.05f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "The space it keeps from other agents and from walls, in metres. The mesh keeps "
                                       "walls at its agent type's radius; a larger radius keeps the difference as the "
                                       "agent steers."},
        })
        .data<&nav_agent_component::speed>("speed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "speed"},
            entt::attribute{"pretty_name", "Speed"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The speed it walks at, in metres per second."},
        })
        .data<&nav_agent_component::acceleration>("acceleration"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "acceleration"},
            entt::attribute{"pretty_name", "Acceleration"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.5f},
            entt::attribute{"tooltip", "How fast it speeds up and slows down, in metres per second per second. It starts "
                                       "braking as late as this allows to stop at its destination."},
        })
        .data<&nav_agent_component::turn_speed>("turn_speed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "turn_speed"},
            entt::attribute{"pretty_name", "Turn Speed"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 10.0f},
            entt::attribute{"tooltip", "How fast the entity turns to face where it walks, in degrees per second. With "
                                       "Moved By Script the script turns it."},
        })
        .data<&nav_agent_component::stop_distance>("stop_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "stop_distance"},
            entt::attribute{"pretty_name", "Stop Distance"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "How near its destination it stops, in metres. Following a target stops at the "
                                       "distance the follow call gives."},
        })
        .data<&nav_agent_component::moved_by>("moved_by"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "moved_by"},
            entt::attribute{"pretty_name", "Moved By"},
            entt::attribute{"tooltip", "What moves the entity: the agent itself, the entity's character controller, or a "
                                       "script."},
        })
        .data<&nav_agent_component::avoidance>("avoidance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "avoidance"},
            entt::attribute{"pretty_name", "Avoidance"},
            entt::attribute{"tooltip", "Whether it steers around other agents. Other agents steer around it either way."},
        })
        .data<&nav_agent_component::priority>("priority"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "priority"},
            entt::attribute{"pretty_name", "Priority"},
            entt::attribute{"tooltip", "How much it gives way to other agents: less to those of a lower priority. "
                                       "Highest is for a hero, whom every other agent lets through."},
        })
        .data<&nav_agent_component::can_be_pushed>("can_be_pushed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "can_be_pushed"},
            entt::attribute{"pretty_name", "Can Be Pushed"},
            entt::attribute{"tooltip", "Whether agents that bump into it push it aside. Off, it never gives way, and "
                                       "others walk around it as around a pillar."},
        });
}

SAVE(nav_agent_component)
{
    try_save(ar, ser20::make_nvp("agent_type", obj.agent_type));
    try_save(ar, ser20::make_nvp("radius", obj.radius));
    try_save(ar, ser20::make_nvp("speed", obj.speed));
    try_save(ar, ser20::make_nvp("acceleration", obj.acceleration));
    try_save(ar, ser20::make_nvp("turn_speed", obj.turn_speed));
    try_save(ar, ser20::make_nvp("stop_distance", obj.stop_distance));
    try_save(ar, ser20::make_nvp("moved_by", obj.moved_by));
    try_save(ar, ser20::make_nvp("avoidance", obj.avoidance));
    try_save(ar, ser20::make_nvp("priority", obj.priority));
    try_save(ar, ser20::make_nvp("can_be_pushed", obj.can_be_pushed));
}
SAVE_INSTANTIATE(nav_agent_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_agent_component, ser20::oarchive_binary_t);

LOAD(nav_agent_component)
{
    try_load(ar, ser20::make_nvp("agent_type", obj.agent_type));
    try_load(ar, ser20::make_nvp("radius", obj.radius));
    try_load(ar, ser20::make_nvp("speed", obj.speed));
    try_load(ar, ser20::make_nvp("acceleration", obj.acceleration));
    try_load(ar, ser20::make_nvp("turn_speed", obj.turn_speed));
    try_load(ar, ser20::make_nvp("stop_distance", obj.stop_distance));
    try_load(ar, ser20::make_nvp("moved_by", obj.moved_by));
    try_load(ar, ser20::make_nvp("avoidance", obj.avoidance));
    try_load(ar, ser20::make_nvp("priority", obj.priority));
    try_load(ar, ser20::make_nvp("can_be_pushed", obj.can_be_pushed));
}
LOAD_INSTANTIATE(nav_agent_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_agent_component, ser20::iarchive_binary_t);

} // namespace unravel
