#include "nav_tile_graph.h"

#include <engine/navigation/nav_settings.h>

#include <DetourCommon.h>
#include <DetourNavMesh.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

namespace unravel
{

auto nav_tile_graph::find_row(uint16_t polygon) const -> int32_t
{
    const auto found = std::lower_bound(rows.begin(), rows.end(), polygon);
    return found != rows.end() && *found == polygon ? int32_t(found - rows.begin()) : -1;
}

auto nav_tile_graph::is_whole() const -> bool
{
    return costs.size() == rows.size() * size_t(polygon_count) && std::isfinite(unit) && unit >= NAV_GRAPH_COST_UNIT;
}

namespace
{

/// A polygon of the tile as the graph's search sees it.
struct graph_polygon
{
    float center[3] = {};
    float cost = 1.0f;
    bool is_ground = false;
};

/// A step from one polygon to a neighbour in the tile, through the middle of the edge they share.
struct graph_step
{
    uint16_t to = 0;
    float cost = 0.0f;
};

/// Whether @p poly is walkable ground: neither a link nor left out of searches.
auto is_graph_ground(const dtPoly& poly) -> bool
{
    return poly.getType() == DT_POLYTYPE_GROUND && (poly.flags & NAV_POLY_FLAG_WALK) != 0;
}

/// Fills @p polygons with the middle and the cost of each polygon of @p tile.
void read_graph_polygons(const dtMeshTile& tile, const std::vector<float>& area_costs, std::vector<graph_polygon>& polygons)
{
    polygons.resize(size_t(tile.header->polyCount));
    for(int i = 0; i < tile.header->polyCount; ++i)
    {
        const dtPoly& poly = tile.polys[i];
        auto& out = polygons[size_t(i)];
        out.is_ground = is_graph_ground(poly);
        for(int v = 0; v < poly.vertCount; ++v)
        {
            dtVadd(out.center, out.center, &tile.verts[poly.verts[v] * 3]);
        }
        if(poly.vertCount > 0)
        {
            dtVscale(out.center, out.center, 1.0f / float(poly.vertCount));
        }
        const uint8_t area = from_recast_area(poly.getArea());
        const float cost = area < area_costs.size() ? area_costs[area] : 1.0f;
        out.cost = std::isfinite(cost) ? std::max(cost, 0.01f) : 1.0f;
    }
}

/// The steps between ground polygons of @p tile, by polygon: the links Detour made inside the tile.
void read_graph_steps(const dtNavMesh& mesh,
                      const dtMeshTile& tile,
                      const std::vector<graph_polygon>& polygons,
                      std::vector<std::vector<graph_step>>& steps)
{
    steps.assign(polygons.size(), {});
    for(int i = 0; i < tile.header->polyCount; ++i)
    {
        const dtPoly& poly = tile.polys[i];
        if(!polygons[size_t(i)].is_ground)
        {
            continue;
        }
        for(unsigned int k = poly.firstLink; k != DT_NULL_LINK; k = tile.links[k].next)
        {
            const dtLink& link = tile.links[k];
            const auto to = mesh.decodePolyIdPoly(link.ref);
            if(link.ref == 0 || to >= polygons.size() || !polygons[to].is_ground || link.edge >= poly.vertCount)
            {
                continue;
            }
            const float* a = &tile.verts[poly.verts[link.edge] * 3];
            const float* b = &tile.verts[poly.verts[(link.edge + 1) % poly.vertCount] * 3];
            float middle[3];
            dtVlerp(middle, a, b, 0.5f);
            const float cost = dtVdist(polygons[size_t(i)].center, middle) * polygons[size_t(i)].cost +
                               dtVdist(middle, polygons[to].center) * polygons[to].cost;
            steps[size_t(i)].push_back({uint16_t(to), cost});
        }
    }
}

/// Whether @p poly is a row: an edge on a side of the tile, or a link to a link polygon.
auto is_graph_row(const dtNavMesh& mesh, const dtMeshTile& tile, const dtPoly& poly) -> bool
{
    for(int e = 0; e < poly.vertCount; ++e)
    {
        if((poly.neis[e] & DT_EXT_LINK) != 0)
        {
            return true;
        }
    }
    for(unsigned int k = poly.firstLink; k != DT_NULL_LINK; k = tile.links[k].next)
    {
        const auto to = mesh.decodePolyIdPoly(tile.links[k].ref);
        if(tile.links[k].ref != 0 && int(to) < tile.header->polyCount &&
           tile.polys[to].getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
        {
            return true;
        }
    }
    return false;
}

/// The cost from @p from to every polygon, through @p steps, into @p out; infinite for a polygon it does not reach.
void search_graph_costs(uint16_t from, const std::vector<std::vector<graph_step>>& steps, float* out)
{
    const size_t count = steps.size();
    std::vector<float> best(count, std::numeric_limits<float>::infinity());
    using entry = std::pair<float, uint16_t>;
    std::priority_queue<entry, std::vector<entry>, std::greater<>> open;
    best[from] = 0.0f;
    open.emplace(0.0f, from);
    while(!open.empty())
    {
        const auto [cost, polygon] = open.top();
        open.pop();
        if(cost > best[polygon])
        {
            continue;
        }
        for(const auto& step : steps[polygon])
        {
            const float next = cost + step.cost;
            if(next < best[step.to])
            {
                best[step.to] = next;
                open.emplace(next, step.to);
            }
        }
    }
    std::copy(best.begin(), best.end(), out);
}

/// @p costs in steps of @p unit, for the graph to keep.
void store_graph_costs(const std::vector<float>& costs, float unit, std::vector<uint16_t>& out)
{
    out.resize(costs.size());
    for(size_t i = 0; i < costs.size(); ++i)
    {
        const float steps_count = std::round(costs[i] / unit);
        out[i] = std::isfinite(costs[i]) ? uint16_t(std::min(steps_count, float(NAV_GRAPH_UNREACHED - 1)))
                                         : NAV_GRAPH_UNREACHED;
    }
}

} // namespace

auto make_nav_tile_graph(const std::vector<uint8_t>& data, const std::vector<float>& area_costs)
    -> std::shared_ptr<const nav_tile_graph>
{
    if(data.size() < sizeof(dtMeshHeader))
    {
        return nullptr;
    }
    dtMeshHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    if(header.magic != DT_NAVMESH_MAGIC || header.version != DT_NAVMESH_VERSION || header.polyCount <= 0 ||
       header.polyCount >= int(NAV_GRAPH_UNREACHED))
    {
        return nullptr;
    }
    // A mesh of this tile alone links its polygons and the starts of its links, as the world's mesh does.
    std::vector<uint8_t> copy(data);
    dtNavMesh mesh;
    if(dtStatusFailed(mesh.init(copy.data(), int(copy.size()), 0)))
    {
        return nullptr;
    }
    const dtMeshTile* tile = static_cast<const dtNavMesh&>(mesh).getTile(0);
    if(tile == nullptr || tile->header == nullptr)
    {
        return nullptr;
    }
    std::vector<graph_polygon> polygons;
    read_graph_polygons(*tile, area_costs, polygons);
    std::vector<std::vector<graph_step>> steps;
    read_graph_steps(mesh, *tile, polygons, steps);

    auto graph = std::make_shared<nav_tile_graph>();
    graph->polygon_count = uint16_t(polygons.size());
    for(int i = 0; i < tile->header->polyCount; ++i)
    {
        if(polygons[size_t(i)].is_ground && is_graph_row(mesh, *tile, tile->polys[i]))
        {
            graph->rows.push_back(uint16_t(i));
        }
    }
    std::vector<float> costs(graph->rows.size() * polygons.size());
    for(size_t row = 0; row < graph->rows.size(); ++row)
    {
        search_graph_costs(graph->rows[row], steps, &costs[row * polygons.size()]);
    }
    // The unit is as fine as the costliest way across the tile lets it be.
    float costliest = 0.0f;
    for(const float cost : costs)
    {
        costliest = std::isfinite(cost) ? std::max(costliest, cost) : costliest;
    }
    graph->unit = std::max(NAV_GRAPH_COST_UNIT, costliest / float(NAV_GRAPH_UNREACHED - 1));
    store_graph_costs(costs, graph->unit, graph->costs);
    return graph;
}

} // namespace unravel
