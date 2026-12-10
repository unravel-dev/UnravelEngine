#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_tile_builder.h>

#include <hpp/uuid.hpp>

#include <cstdint>
#include <vector>

struct rcCompactHeightfield;
struct rcPolyMesh;

namespace unravel
{

/// The number the mesh's links carry for the Nav Link of the entity with id @p id: the same in every session, never 0.
ENGINE_EXPORT auto get_nav_link_id(const hpp::uuid& id) -> uint32_t;

/// The polygon flags of a link that agents cross with @p traversal.
ENGINE_EXPORT auto get_nav_link_flags(nav_link_traversal traversal) -> uint16_t;

/// The traversal a link's polygon @p flags hold.
ENGINE_EXPORT auto get_nav_link_traversal(uint16_t flags) -> nav_link_traversal;

/**
 * @struct nav_link_connections
 * @brief The links one tile adds, as the navigation library takes them: two points each, the reach that joins an end
 * to the mesh, flags, area, direction and id.
 */
struct nav_link_connections
{
    std::vector<float> points;
    std::vector<float> reach;
    std::vector<uint16_t> flags;
    std::vector<uint8_t> areas;
    std::vector<uint8_t> directions;
    std::vector<uint32_t> ids;

    auto size() const -> size_t
    {
        return reach.size();
    }

    /// Adds one link from @p start to @p end.
    void add(const math::vec3& start,
             const math::vec3& end,
             float link_reach,
             uint16_t link_flags,
             uint8_t recast_area,
             bool two_way,
             uint32_t id);
};

/**
 * @brief Adds @p link to @p out for agents of radius @p radius: one link for a link of no width, or one every agent's
 * width across it.
 */
ENGINE_EXPORT void add_nav_link_source(const nav_link_source& link, float radius, nav_link_connections& out);

/**
 * @brief The drops and jumps of a tile, for Generate Links: at points along the walls of @p mesh's polygons, ground
 * found past a ledge on @p field (eroded, with its areas) lower than a step and no deeper than Max Drop, or at the same
 * height across a gap no wider than Max Jump. Candidates out of reach come with the reason.
 *
 * Drops go one way, down. Jumps go one way too: the ground across the gap makes the way back from its own side.
 */
ENGINE_EXPORT void find_nav_generated_links(const rcCompactHeightfield& field,
                                            const rcPolyMesh& mesh,
                                            const nav_build_config& config,
                                            std::vector<nav_link_candidate>& out);

} // namespace unravel
