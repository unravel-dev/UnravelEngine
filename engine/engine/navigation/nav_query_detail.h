#pragma once
// Engine-internal: the parts of a navigation query that the crowd shares with the query functions of nav_query.h.

#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_world.h>

#include <hpp/string_view.hpp>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace unravel::nav_internal
{

inline auto to_nav_vec(const float* value) -> math::vec3
{
    return {value[0], value[1], value[2]};
}

/// The middle of @p poly in @p tile: the mean of its corners.
inline auto get_nav_polygon_center(const dtMeshTile& tile, const dtPoly& poly) -> math::vec3
{
    float center[3];
    dtCalcPolyCenter(center, poly.verts, int(poly.vertCount), tile.verts);
    return to_nav_vec(center);
}

/// This thread's query over @p agent_type's mesh of @p world; null when there is none. One per thread and agent type,
/// made on first use and made again when the mesh epoch or the search budget changes.
auto get_thread_query(const nav_world& world, uint32_t agent_type) -> dtNavMeshQuery*;

/**
 * @class nav_engine_filter
 * @brief Detour's filter for the engine's areas: the project's area of each polygon (an overlay's when it has one), its
 * cost, the areas kept off, and optionally one island alone.
 */
class nav_engine_filter final : public dtQueryFilter
{
public:
    void setup(const nav_world& world, const nav_query_filter& filter, const nav_poly_index* index)
    {
        has_own_costs_ = false;
        for(uint32_t area = 0; area < NAV_MAX_AREAS; ++area)
        {
            const float cost = filter.costs[area];
            costs_[area] = cost >= 0.0f && std::isfinite(cost) ? cost : world.get_area_cost(uint8_t(area));
            has_own_costs_ = has_own_costs_ || costs_[area] != world.get_area_cost(uint8_t(area));
        }
        excluded_ = filter.excluded_areas | (1u << nav_area::not_walkable);
        index_ = index;
        island_ = 0;
        // The search guesses what is left as the straight distance, which must not cost more than any metre walked:
        // with an area below 1 every cost is raised alike for the search, so it still finds the cheapest path.
        float cheapest = 1.0f;
        for(uint32_t area = 0; area < NAV_MAX_AREAS; ++area)
        {
            if((excluded_ & (1u << area)) == 0)
            {
                cheapest = std::min(cheapest, std::max(costs_[area], NAV_MIN_SEARCH_COST));
            }
        }
        search_scale_ = 1.0f / cheapest;
    }

    /// Keeps the search on island @p island and the islands it gets to by links that go one way; 0 lets it go anywhere.
    void restrict_to_island(uint32_t island)
    {
        island_ = index_ != nullptr ? island : 0;
    }

    /// Keeps only Not Walkable off, or the areas the filter was set up with again: to tell ground kept off from no
    /// ground at all.
    void set_keeps_only_unwalkable(bool only)
    {
        if(only && kept_off_ == 0)
        {
            kept_off_ = excluded_;
            excluded_ = 1u << nav_area::not_walkable;
        }
        else if(!only && kept_off_ != 0)
        {
            excluded_ = kept_off_;
            kept_off_ = 0;
        }
    }

    /// What a metre of @p area costs this filter.
    auto get_cost(uint8_t area) const -> float
    {
        return area < NAV_MAX_AREAS ? costs_[area] : 1.0f;
    }

    /// The least a metre of any area this filter walks costs, never below NAV_MIN_SEARCH_COST.
    auto get_cheapest_cost() const -> float
    {
        return 1.0f / search_scale_;
    }

    /// Whether an area costs this filter other than the project's cost: the tiles' graphs hold the project's.
    auto has_own_costs() const -> bool
    {
        return has_own_costs_;
    }

    /// Whether the filter keeps off any area besides Not Walkable, or an overlay may keep it off polygons.
    auto is_plain() const -> bool
    {
        return excluded_ == (1u << nav_area::not_walkable) && (index_ == nullptr || !index_->has_overlay());
    }

    /// The area of polygon @p ref after overlays.
    auto area_of(dtPolyRef ref, const dtPoly& poly) const -> uint8_t
    {
        return index_ != nullptr ? index_->get_area(ref, poly.getArea()) : from_recast_area(poly.getArea());
    }

    /// What a metre of polygon @p ref costs this filter, its overlay's area counted.
    auto get_poly_cost(dtPolyRef ref, const dtPoly& poly) const -> float
    {
        return get_cost(area_of(ref, poly));
    }

    bool passFilter(const dtPolyRef ref, const dtMeshTile* tile, const dtPoly* poly) const override
    {
        (void)tile;
        if((poly->flags & NAV_POLY_FLAG_WALK) == 0)
        {
            return false;
        }
        const uint8_t area = area_of(ref, *poly);
        if(area < 32 && (excluded_ & (1u << area)) != 0)
        {
            return false;
        }
        return island_ == 0 || index_->can_reach(island_, index_->find_island(ref));
    }

    float getCost(const float* pa,
                  const float* pb,
                  const dtPolyRef prev_ref,
                  const dtMeshTile* prev_tile,
                  const dtPoly* prev_poly,
                  const dtPolyRef cur_ref,
                  const dtMeshTile* cur_tile,
                  const dtPoly* cur_poly,
                  const dtPolyRef next_ref,
                  const dtMeshTile* next_tile,
                  const dtPoly* next_poly) const override
    {
        (void)prev_ref;
        (void)prev_tile;
        (void)prev_poly;
        (void)cur_tile;
        (void)next_ref;
        (void)next_tile;
        (void)next_poly;
        return dtVdist(pa, pb) * get_poly_cost(cur_ref, *cur_poly) * search_scale_;
    }

private:
    std::array<float, NAV_MAX_AREAS> costs_{};
    uint32_t excluded_ = 0;
    /// The areas set up, while only Not Walkable is kept off.
    uint32_t kept_off_ = 0;
    const nav_poly_index* index_ = nullptr;
    uint32_t island_ = 0;
    /// What the search multiplies every cost by, so no metre costs it less than 1.
    float search_scale_ = 1.0f;
    bool has_own_costs_ = false;
};

/// What one query works with: this thread's Detour query, the tables and the filter.
struct nav_query_context
{
    const nav_world* world = nullptr;
    const dtNavMesh* mesh = nullptr;
    dtNavMeshQuery* query = nullptr;
    std::shared_ptr<const nav_poly_index> index;
    nav_engine_filter filter;
    uint32_t agent_type = 0;
    /// The agent type's name, as the world holds it.
    hpp::string_view agent_name;
    float agent_height = 2.0f;
};

/// Readies @p context for a query of @p world with @p filter; false, with the reason in @p reason, when it cannot run.
auto open_nav_query(const nav_world& world, const nav_query_filter& filter, nav_query_context& context, std::string& reason)
    -> bool;

/// A point snapped onto the mesh.
struct nav_snap
{
    dtPolyRef ref = 0;
    math::vec3 position{0.0f};
    /// How far the point asked for is from the mesh: across x and z, and in all.
    float horizontal = 0.0f;
    float distance = 0.0f;
    /// Within NAV_SNAP_DISTANCE across, and an agent's height up or down.
    bool is_on_mesh = false;
};


/// The nearest point of the mesh to @p point, looked for within @p reach across and at least an agent's height up and
/// down.
auto snap_to_nav(const nav_query_context& context, const math::vec3& point, float reach) -> nav_snap;

/// The hit at @p position on polygon @p ref, with its area and island.
auto make_nav_hit(const nav_query_context& context, dtPolyRef ref, const math::vec3& position, float distance) -> nav_hit;

/// What a path search fills in.
enum class nav_path_detail : uint8_t
{
    /// The corners, the length and the cost too.
    full,
    /// The corridor, and the end alone as its one corner: an agent finds its corners as it walks.
    corridor,
};

/**
 * @brief The path from @p start, a point already on the mesh, to @p to in an open @p context: the target snaps onto
 * the mesh, a target on another island ends the path at the nearest point the start connects to, and the reason says
 * why a path is partial or failed. @p from is the point the start was snapped from.
 */
void search_nav_path_from(nav_query_context& context,
                          const nav_snap& start,
                          const math::vec3& from,
                          const math::vec3& to,
                          nav_path& out,
                          nav_path_detail detail = nav_path_detail::full);

/// What a search over the tiles' graphs came to.
enum class nav_route_outcome
{
    /// It did not run: the graphs do not suit these ends or this filter.
    skipped,
    /// It found the corridor.
    found,
    /// It ran and found no way: running it again finds none either.
    failed,
};

/**
 * @brief The corridor from @p start to @p target found over the tiles' graphs: a search over the rows of the tiles
 * between them chooses the tiles to cross, then Detour finds the way inside those tiles and the ones beside them, a few
 * at a time. Skipped, with @p corridor left to the plain search, when both lie in one tile, when a tile at either end
 * has no graph, or with @p only_far when they are fewer tiles apart than the graphs pay off at or the filter costs the
 * areas its own way. Adds the polygons looked at to @p explored.
 */
auto search_nav_tile_route(nav_query_context& context,
                           const nav_snap& start,
                           const nav_snap& target,
                           std::vector<dtPolyRef>& corridor,
                           uint32_t& explored,
                           bool only_far) -> nav_route_outcome;

} // namespace unravel::nav_internal
