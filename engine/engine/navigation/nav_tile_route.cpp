#include "nav_query_detail.h"

#include <engine/navigation/nav_tile_graph.h>
#include <engine/navigation/nav_world.h>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <DetourNode.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

namespace unravel::nav_internal
{

namespace
{
/// The fewest tiles apart, across x or z, the start and the target are for the search over the tiles' graphs to run
/// before the plain one: nearer, the plain search is quicker.
constexpr int32_t route_min_tiles = 8;
/// The most polygons the search over the graphs looks at before it gives up for the plain search.
constexpr size_t route_max_nodes = 1u << 16u;
/// How much more the search over the graphs makes of what is left than the straight distance: it looks at fewer
/// rows for a route a little longer, which the legs straighten.
constexpr float route_heuristic_weight = 1.5f;
/// The most tiles of the route one Detour search crosses; the tiles beside them are open to it too.
constexpr size_t route_leg_tiles = 5;

/// A tile's place packed in one number.
auto pack_route_coord(int32_t x, int32_t z) -> uint64_t
{
    return (uint64_t(uint32_t(x)) << 32u) | uint64_t(uint32_t(z));
}

/// The middle of @p poly in @p tile.
auto get_route_center(const dtMeshTile& tile, const dtPoly& poly) -> math::vec3
{
    float center[3] = {};
    for(int v = 0; v < poly.vertCount; ++v)
    {
        dtVadd(center, center, &tile.verts[poly.verts[v] * 3]);
    }
    if(poly.vertCount > 0)
    {
        dtVscale(center, center, 1.0f / float(poly.vertCount));
    }
    return to_nav_vec(center);
}

/**
 * @class route_leg_filter
 * @brief The engine's filter, kept to some tiles: a Detour search of one leg of a route.
 */
class route_leg_filter final : public dtQueryFilter
{
public:
    route_leg_filter(const nav_engine_filter& inner, const std::vector<uint64_t>& tiles) : inner_(inner), tiles_(tiles)
    {
    }

    bool passFilter(const dtPolyRef ref, const dtMeshTile* tile, const dtPoly* poly) const override
    {
        const uint64_t coord = pack_route_coord(tile->header->x, tile->header->y);
        return std::binary_search(tiles_.begin(), tiles_.end(), coord) && inner_.passFilter(ref, tile, poly);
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
        return inner_.getCost(pa, pb, prev_ref, prev_tile, prev_poly, cur_ref, cur_tile, cur_poly, next_ref, next_tile, next_poly);
    }

private:
    const nav_engine_filter& inner_;
    /// Sorted.
    const std::vector<uint64_t>& tiles_;
};

/**
 * @class route_search
 * @brief A* over the rows of the tiles' graphs, from the start's polygon to the target's: inside a tile a step costs
 * what its graph says, between tiles it crosses a border or a link of the mesh. Its guess of what is left is weighted
 * by route_heuristic_weight: the route only chooses the tiles, and the legs find the way inside them.
 */
class route_search
{
public:
    route_search(nav_query_context& context, const nav_snap& start, const nav_snap& target)
        : context_(context)
        , mesh_(*context.mesh)
        , start_(start)
        , target_(target)
    {
        cheapest_ = context.filter.get_cheapest_cost();
        for(uint32_t area = 0; area < NAV_MAX_AREAS; ++area)
        {
            cheapest_ = std::min(cheapest_, std::max(context.world->get_area_cost(uint8_t(area)), nav_min_search_cost));
        }
        guess_scale_ = cheapest_ * route_heuristic_weight;
    }

    /**
     * @brief Whether both ends lie in tiles with graphs, apart, and with @p only_far at least route_min_tiles apart for
     * a filter that costs the areas as the project does: the graphs hold the project's costs, so for a filter with its
     * own they choose the tiles only once the plain search has run out.
     */
    auto is_worth_it(bool only_far) -> bool
    {
        if(only_far && context_.filter.has_own_costs())
        {
            return false;
        }
        const auto* from = find_tile(start_.ref);
        const auto* to = find_tile(target_.ref);
        if(from == nullptr || to == nullptr || from->graph == nullptr || to->graph == nullptr)
        {
            return false;
        }
        const int32_t across = std::max(std::abs(from->tile->header->x - to->tile->header->x),
                                        std::abs(from->tile->header->y - to->tile->header->y));
        return across >= (only_far ? route_min_tiles : 1);
    }

    /// The polygons the route steps on, from the start's to the target's; false when it found none.
    auto run(std::vector<dtPolyRef>& waypoints) -> bool
    {
        target_entry_ = find_tile(target_.ref);
        target_index_ = uint16_t(mesh_.decodePolyIdPoly(target_.ref));
        target_row_ = target_entry_->graph->find_row(target_index_);
        auto* start_entry = find_tile(start_.ref);
        add(*start_entry, uint16_t(mesh_.decodePolyIdPoly(start_.ref)), 0.0f, -1, start_.position);
        while(!open_.empty())
        {
            const auto [f, index] = open_.top();
            open_.pop();
            if(nodes_[size_t(index)].closed || f > nodes_[size_t(index)].f)
            {
                continue;
            }
            if(nodes_[size_t(index)].entry == target_entry_ && nodes_[size_t(index)].polygon == target_index_)
            {
                for(int32_t at = index; at >= 0; at = nodes_[size_t(at)].parent)
                {
                    waypoints.push_back(get_ref(nodes_[size_t(at)]));
                }
                std::reverse(waypoints.begin(), waypoints.end());
                return true;
            }
            nodes_[size_t(index)].closed = true;
            expand(index);
            if(nodes_.size() > route_max_nodes)
            {
                return false;
            }
        }
        return false;
    }

    auto get_node_count() const -> size_t
    {
        return nodes_.size();
    }

    /// The middle of polygon @p ref.
    auto get_center(dtPolyRef ref) const -> math::vec3
    {
        const dtMeshTile* tile = nullptr;
        const dtPoly* poly = nullptr;
        mesh_.getTileAndPolyByRefUnsafe(ref, &tile, &poly);
        return get_route_center(*tile, *poly);
    }

private:
    struct tile_entry
    {
        const dtMeshTile* tile = nullptr;
        dtPolyRef base = 0;
        /// Null when the tile has no graph, or one that does not fit it.
        const nav_tile_graph* graph = nullptr;
        /// The node of each polygon, -1 for none yet: made when the search first steps into the tile.
        std::vector<int32_t> nodes;
        /// The polygons of the tile where links from other tiles that go both ways land, which are no rows of its
        /// graph: made when the search first needs them.
        std::vector<uint16_t> landings;
        bool has_landings = false;
    };

    struct node
    {
        tile_entry* entry = nullptr;
        uint16_t polygon = 0;
        math::vec3 center{0.0f};
        float g = 0.0f;
        float f = 0.0f;
        int32_t parent = -1;
        bool closed = false;
    };

    static auto get_ref(const node& at) -> dtPolyRef
    {
        return at.entry->base | at.polygon;
    }

    auto find_tile(dtPolyRef ref) -> tile_entry*
    {
        const unsigned int index = mesh_.decodePolyIdTile(ref);
        const auto found = tiles_.find(index);
        if(found != tiles_.end())
        {
            return &found->second;
        }
        tile_entry entry;
        entry.tile = mesh_.getTile(int(index));
        if(entry.tile == nullptr || entry.tile->header == nullptr)
        {
            return nullptr;
        }
        entry.base = mesh_.getPolyRefBase(entry.tile);
        const auto* world_tile =
            context_.world->find_tile(context_.agent_type, {entry.tile->header->x, entry.tile->header->y});
        if(world_tile != nullptr && world_tile->graph && world_tile->graph->is_whole() &&
           world_tile->graph->polygon_count == entry.tile->header->polyCount)
        {
            entry.graph = world_tile->graph.get();
            entry.nodes.assign(entry.graph->polygon_count, -1);
        }
        return &tiles_.emplace(index, std::move(entry)).first->second;
    }

    /// The polygons of @p entry's tile where links that start in a neighbouring tile and go both ways land: a way back
    /// along them leaves from there.
    auto get_landings(tile_entry& entry) -> const std::vector<uint16_t>&
    {
        if(entry.has_landings)
        {
            return entry.landings;
        }
        entry.has_landings = true;
        const unsigned int here = mesh_.decodePolyIdTile(entry.base);
        for(int dz = -1; dz <= 1; ++dz)
        {
            for(int dx = -1; dx <= 1; ++dx)
            {
                const dtMeshTile* near_tile = mesh_.getTileAt(entry.tile->header->x + dx, entry.tile->header->y + dz, 0);
                if(near_tile == nullptr || near_tile == entry.tile)
                {
                    continue;
                }
                for(int i = 0; i < near_tile->header->offMeshConCount; ++i)
                {
                    const dtOffMeshConnection& connection = near_tile->offMeshCons[i];
                    if((connection.flags & DT_OFFMESH_CON_BIDIR) == 0)
                    {
                        continue;
                    }
                    const dtPoly& link = near_tile->polys[connection.poly];
                    for(unsigned int k = link.firstLink; k != DT_NULL_LINK; k = near_tile->links[k].next)
                    {
                        const dtLink& end = near_tile->links[k];
                        if(end.edge == 1 && end.ref != 0 && mesh_.decodePolyIdTile(end.ref) == here)
                        {
                            const auto polygon = uint16_t(mesh_.decodePolyIdPoly(end.ref));
                            if(entry.graph->find_row(polygon) < 0)
                            {
                                entry.landings.push_back(polygon);
                            }
                        }
                    }
                }
            }
        }
        return entry.landings;
    }

    /// What a metre of polygon @p poly costs this search.
    auto get_cost(dtPolyRef ref, const dtPoly& poly) const -> float
    {
        return std::max(context_.filter.get_cost(context_.filter.area_of(ref, poly)), nav_min_search_cost);
    }

    /// Reaches polygon @p ref at cost @p g from node @p parent, in whichever tile it lies.
    void reach(dtPolyRef ref, float g, int32_t parent)
    {
        auto* entry = find_tile(ref);
        if(entry != nullptr)
        {
            reach(*entry, uint16_t(mesh_.decodePolyIdPoly(ref)), g, parent);
        }
    }

    /// Reaches @p polygon of @p entry's tile at cost @p g from node @p parent; a polygon kept off, or in a tile without
    /// a graph, is left out.
    void reach(tile_entry& entry, uint16_t polygon, float g, int32_t parent)
    {
        if(entry.graph == nullptr)
        {
            return;
        }
        const int32_t known_index = entry.nodes[polygon];
        if(known_index >= 0)
        {
            auto& known = nodes_[size_t(known_index)];
            if(g < known.g)
            {
                known.f += g - known.g;
                known.g = g;
                known.parent = parent;
                known.closed = false;
                open_.emplace(known.f, known_index);
            }
            return;
        }
        const dtPoly* poly = &entry.tile->polys[polygon];
        if(!context_.filter.passFilter(entry.base | polygon, entry.tile, poly))
        {
            return;
        }
        add(entry, polygon, g, parent, get_route_center(*entry.tile, *poly));
    }

    void add(tile_entry& entry, uint16_t polygon, float g, int32_t parent, const math::vec3& center)
    {
        node added;
        added.entry = &entry;
        added.polygon = polygon;
        added.center = center;
        added.g = g;
        added.f = g + math::distance(center, target_.position) * guess_scale_;
        added.parent = parent;
        const auto index = int32_t(nodes_.size());
        nodes_.push_back(added);
        entry.nodes[polygon] = index;
        open_.emplace(added.f, index);
    }

    void expand(int32_t index)
    {
        const node current = nodes_[size_t(index)];
        auto& entry = *current.entry;
        const auto& graph = *entry.graph;
        const uint16_t polygon = current.polygon;
        const dtPolyRef ref = get_ref(current);
        const int32_t row = graph.find_row(polygon);

        // Inside the tile: to every row its graph reaches.
        for(size_t other = 0; other < graph.rows.size(); ++other)
        {
            const uint16_t to = graph.rows[other];
            if(to == polygon)
            {
                continue;
            }
            const uint16_t cost = row >= 0 ? graph.get_cost(size_t(row), to) : graph.get_cost(other, polygon);
            if(cost != NAV_GRAPH_UNREACHED)
            {
                reach(entry, to, current.g + float(cost) * graph.unit, index);
            }
        }
        // From a row, to where links from the neighbours land that lead back to them.
        if(row >= 0)
        {
            for(const uint16_t landing : get_landings(entry))
            {
                const uint16_t cost = graph.get_cost(size_t(row), landing);
                if(cost != NAV_GRAPH_UNREACHED)
                {
                    reach(entry, landing, current.g + float(cost) * graph.unit, index);
                }
            }
        }
        // Inside the target's tile: to the target, at what the graph says, or its distance when neither is a row.
        if(&entry == target_entry_)
        {
            float cost = math::distance(current.center, target_.position) * cheapest_;
            if(row >= 0 || target_row_ >= 0)
            {
                const uint16_t steps = row >= 0 ? graph.get_cost(size_t(row), target_index_)
                                                : graph.get_cost(size_t(target_row_), polygon);
                cost = steps != NAV_GRAPH_UNREACHED ? float(steps) * graph.unit : -1.0f;
            }
            if(cost >= 0.0f)
            {
                reach(entry, target_index_, current.g + cost, index);
            }
        }
        // Out of the tile: across its borders, and along links.
        const dtPoly& poly = entry.tile->polys[polygon];
        const float here_cost = get_cost(ref, poly);
        for(unsigned int k = poly.firstLink; k != DT_NULL_LINK; k = entry.tile->links[k].next)
        {
            const dtPolyRef next = entry.tile->links[k].ref;
            const dtMeshTile* next_tile = nullptr;
            const dtPoly* next_poly = nullptr;
            if(next == 0)
            {
                continue;
            }
            mesh_.getTileAndPolyByRefUnsafe(next, &next_tile, &next_poly);
            if(next_poly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
            {
                cross_link(current, ref, index, here_cost, next, *next_tile, *next_poly);
            }
            else if(next_tile != entry.tile && context_.filter.passFilter(next, next_tile, next_poly))
            {
                const math::vec3 center = get_route_center(*next_tile, *next_poly);
                const float cost = math::distance(current.center, center) * 0.5f * (here_cost + get_cost(next, *next_poly));
                reach(next, current.g + cost, index);
            }
        }
    }

    /// Crosses the link polygon @p link from node @p current, polygon @p ref, to the polygon at its other end.
    void cross_link(const node& current,
                    dtPolyRef ref,
                    int32_t index,
                    float here_cost,
                    dtPolyRef link,
                    const dtMeshTile& link_tile,
                    const dtPoly& link_poly)
    {
        if(!context_.filter.passFilter(link, &link_tile, &link_poly))
        {
            return;
        }
        dtPolyRef other = 0;
        for(unsigned int k = link_poly.firstLink; k != DT_NULL_LINK; k = link_tile.links[k].next)
        {
            if(link_tile.links[k].ref != 0 && link_tile.links[k].ref != ref)
            {
                other = link_tile.links[k].ref;
            }
        }
        if(other == 0)
        {
            return;
        }
        const dtMeshTile* other_tile = nullptr;
        const dtPoly* other_poly = nullptr;
        mesh_.getTileAndPolyByRefUnsafe(other, &other_tile, &other_poly);
        const math::vec3 a = to_nav_vec(&link_tile.verts[link_poly.verts[0] * 3]);
        const math::vec3 b = to_nav_vec(&link_tile.verts[link_poly.verts[1] * 3]);
        const bool from_a = math::distance(current.center, a) <= math::distance(current.center, b);
        const math::vec3& near_end = from_a ? a : b;
        const math::vec3& far_end = from_a ? b : a;
        const math::vec3 other_center = get_route_center(*other_tile, *other_poly);
        const float cost = math::distance(current.center, near_end) * here_cost +
                           math::distance(a, b) * get_cost(link, link_poly) +
                           math::distance(far_end, other_center) * get_cost(other, *other_poly);
        reach(other, current.g + cost, index);
    }

    nav_query_context& context_;
    const dtNavMesh& mesh_;
    const nav_snap& start_;
    const nav_snap& target_;
    float cheapest_ = 1.0f;
    float guess_scale_ = 1.0f;
    tile_entry* target_entry_ = nullptr;
    uint16_t target_index_ = 0;
    int32_t target_row_ = -1;
    std::unordered_map<unsigned int, tile_entry> tiles_;
    std::vector<node> nodes_;
    using open_entry = std::pair<float, int32_t>;
    std::priority_queue<open_entry, std::vector<open_entry>, std::greater<>> open_;
};

/// Appends @p polygons to @p corridor, cutting out any loop: a polygon already in it ends it there.
void append_route_leg(std::vector<dtPolyRef>& corridor,
                      std::unordered_map<dtPolyRef, size_t>& at,
                      const dtPolyRef* polygons,
                      int count)
{
    for(int i = 0; i < count; ++i)
    {
        const dtPolyRef ref = polygons[i];
        const auto found = at.find(ref);
        if(found == at.end())
        {
            at.emplace(ref, corridor.size());
            corridor.push_back(ref);
            continue;
        }
        for(size_t cut = found->second + 1; cut < corridor.size(); ++cut)
        {
            at.erase(corridor[cut]);
        }
        corridor.resize(found->second + 1);
    }
}

/// Adds the tile of @p ref and the tiles beside it to @p tiles, packed.
void add_route_tiles(const dtNavMesh& mesh, dtPolyRef ref, std::vector<uint64_t>& tiles)
{
    const dtMeshTile* tile = mesh.getTile(int(mesh.decodePolyIdTile(ref)));
    for(int32_t dz = -1; dz <= 1; ++dz)
    {
        for(int32_t dx = -1; dx <= 1; ++dx)
        {
            tiles.push_back(pack_route_coord(tile->header->x + dx, tile->header->y + dz));
        }
    }
}

/// The last waypoint after @p first that keeps a leg within @p leg_tiles tiles of the route.
auto get_route_leg_end(const dtNavMesh& mesh, const std::vector<dtPolyRef>& waypoints, size_t first, size_t leg_tiles)
    -> size_t
{
    std::vector<unsigned int> tiles{mesh.decodePolyIdTile(waypoints[first])};
    size_t last = first + 1;
    for(size_t i = first + 1; i < waypoints.size(); ++i)
    {
        const unsigned int tile = mesh.decodePolyIdTile(waypoints[i]);
        if(std::find(tiles.begin(), tiles.end(), tile) == tiles.end())
        {
            if(tiles.size() == leg_tiles)
            {
                break;
            }
            tiles.push_back(tile);
        }
        last = i;
    }
    return last;
}

} // namespace

auto search_nav_tile_route(nav_query_context& context,
                           const nav_snap& start,
                           const nav_snap& target,
                           std::vector<dtPolyRef>& corridor,
                           uint32_t& explored,
                           bool only_far) -> nav_route_outcome
{
    route_search search(context, start, target);
    if(!search.is_worth_it(only_far))
    {
        return nav_route_outcome::skipped;
    }
    std::vector<dtPolyRef> waypoints;
    const bool found = search.run(waypoints);
    explored += uint32_t(search.get_node_count());
    if(!found || waypoints.size() < 2)
    {
        return nav_route_outcome::failed;
    }
    // Detour finds the way inside the tiles the route crosses and the tiles beside them, a few tiles at a time. Each leg
    // but the last keeps the first half of what it found and the next starts there, so no polygon of the route is a
    // place the path must pass through. A leg that runs out of budget is tried again over fewer tiles.
    const auto& mesh = *context.mesh;
    const int budget = int(context.world->get_path_search_budget());
    std::vector<dtPolyRef> leg(static_cast<size_t>(budget));
    std::unordered_map<dtPolyRef, size_t> at;
    corridor.clear();
    dtPolyRef from_ref = start.ref;
    math::vec3 from = start.position;
    size_t leg_tiles = route_leg_tiles;
    for(size_t first = 0; first + 1 < waypoints.size();)
    {
        const size_t last = get_route_leg_end(mesh, waypoints, first, leg_tiles);
        const bool is_last = last + 1 == waypoints.size();
        std::vector<uint64_t> tiles;
        add_route_tiles(mesh, from_ref, tiles);
        for(size_t i = first; i <= last; ++i)
        {
            add_route_tiles(mesh, waypoints[i], tiles);
        }
        std::sort(tiles.begin(), tiles.end());
        tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());
        const route_leg_filter filter(context.filter, tiles);
        const math::vec3 to = is_last ? target.position : search.get_center(waypoints[last]);
        const float from_position[3] = {from.x, from.y, from.z};
        const float to_position[3] = {to.x, to.y, to.z};
        int count = 0;
        const dtStatus status =
            context.query->findPath(from_ref, waypoints[last], from_position, to_position, &filter, leg.data(), &count, budget);
        explored += uint32_t(context.query->getNodePool()->getNodeCount());
        const bool reached = dtStatusSucceed(status) && count > 0 && leg[size_t(count) - 1] == waypoints[last];
        if(!reached && dtStatusDetail(status, DT_OUT_OF_NODES) && leg_tiles > 1)
        {
            leg_tiles /= 2;
            continue;
        }
        if(!reached)
        {
            return nav_route_outcome::failed;
        }
        leg_tiles = route_leg_tiles;
        if(is_last || count <= 2)
        {
            append_route_leg(corridor, at, leg.data(), count);
            from_ref = waypoints[last];
            from = to;
            first = last;
            continue;
        }
        const int kept = count / 2 + 1;
        append_route_leg(corridor, at, leg.data(), kept);
        from_ref = leg[size_t(kept) - 1];
        from = search.get_center(from_ref);
        first = (first + last + 1) / 2;
    }
    const bool is_whole = !corridor.empty() && corridor.front() == start.ref && corridor.back() == target.ref;
    return is_whole ? nav_route_outcome::found : nav_route_outcome::failed;
}

} // namespace unravel::nav_internal
