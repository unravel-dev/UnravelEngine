#pragma once
#include <engine/engine_export.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

/// The cost a graph holds for a polygon its row does not reach inside the tile.
constexpr uint16_t NAV_GRAPH_UNREACHED = 0xffff;
/// The finest step of a graph's costs: a tenth of a metre at cost 1. A tile whose costs run higher takes a coarser one.
constexpr float NAV_GRAPH_COST_UNIT = 0.1f;

/**
 * @struct nav_tile_graph
 * @brief A tile's way across, for searches between tiles far apart: its rows and, from each row, what reaching every
 * polygon of the tile costs without leaving it.
 *
 * The rows are the polygons with an edge on a side of the tile, which Detour links to the neighbour across that side,
 * and the polygons links leave from. A cost is the metres between polygon middles, each stretch times its area's cost
 * as the tile was built, in steps of the graph's unit. The tile build makes the graph from the tile's Detour data,
 * and a .nav file keeps it beside the tile.
 */
struct nav_tile_graph
{
    /// The polygons the tile holds: each row has this many costs.
    uint16_t polygon_count = 0;
    /// The rows' polygons, by index in the tile, ascending.
    std::vector<uint16_t> rows;
    /// The rows' costs one after the other: polygon_count for each row, in steps of unit.
    std::vector<uint16_t> costs;
    /// What one step of the costs is worth: NAV_GRAPH_COST_UNIT, or coarser so the costliest way across the tile fits.
    float unit = NAV_GRAPH_COST_UNIT;

    /// What reaching @p polygon from row @p row costs, in steps of unit; NAV_GRAPH_UNREACHED when nothing in the tile
    /// joins them.
    auto get_cost(size_t row, uint16_t polygon) const -> uint16_t
    {
        return costs[row * polygon_count + polygon];
    }

    /// The row of @p polygon; -1 when the polygon is no row.
    auto find_row(uint16_t polygon) const -> int32_t;

    /// Whether the graph holds a cost for every polygon of every row, in a unit that is a cost.
    auto is_whole() const -> bool;

    /// The bytes its rows and costs take.
    auto get_bytes() const -> size_t
    {
        return (rows.size() + costs.size()) * sizeof(uint16_t);
    }
};

/**
 * @brief The graph of the Detour tile @p data, whose polygons cost what @p area_costs says a metre of their area costs
 * (an area past the list costs 1); null for empty or damaged data.
 */
ENGINE_EXPORT auto make_nav_tile_graph(const std::vector<uint8_t>& data, const std::vector<float>& area_costs)
    -> std::shared_ptr<const nav_tile_graph>;

} // namespace unravel
