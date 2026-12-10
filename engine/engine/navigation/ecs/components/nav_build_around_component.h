#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>

namespace unravel
{

/**
 * @brief Keeps the tiles of Bake In Game Nav Mesh Volumes built around its entity while the game plays: for a world too
 * large to build whole, such as one that streams in or is made as the player goes.
 *
 * While at least one is active, every Bake In Game volume builds its tiles that come within Build Radius of one of them,
 * nearest first, and drops the tiles it built that lie farther than Drop Radius from all of them. The space between
 * the two radii keeps a tile at the edge from being built and dropped over and over. BuildAsync then waits for the
 * tiles wanted now, not the whole volume.
 */
class ENGINE_EXPORT nav_build_around_component : public component_crtp<nav_build_around_component, owned_component>
{
public:
    /// Tiles that come within this many metres of the entity, across x and z, are built.
    float build_radius{48.0f};
    /// Tiles built that lie farther than this from every Nav Build Around, across x and z, are dropped. Never less than
    /// the Build Radius.
    float drop_radius{80.0f};
};

} // namespace unravel
