#include "nav_query.h"
#include "nav_query_detail.h"

#include <engine/navigation/nav_tile_builder.h>
#include <engine/navigation/nav_world.h>

#include <logging/logging.h>

#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <DetourNode.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <random>

namespace unravel
{

using namespace nav_internal;

namespace
{
/// The most polygons a raycast walks through.
constexpr int nav_raycast_max_polygons = 1024;
/// How far across a path to another island looks for the nearest point the start connects to, in metres.
constexpr float nav_island_reach_distance = 64.0f;
/// How many points in the circle a random point query draws before it asks Detour for one.
constexpr int nav_random_point_tries = 32;

/// The synchronous queries open on this thread through nav_read_scope.
thread_local int nav_read_depth = 0;
/// Scopes open on every thread.
std::atomic<int> nav_open_read_scopes{0};
/// Whether this thread was told it may not query.
thread_local bool nav_off_thread_reported = false;

/// One query object per agent type for this thread, over the meshes of one epoch.
struct nav_thread_queries
{
    uint64_t epoch = 0;
    uint32_t budget = 0;
    std::vector<dtNavMeshQuery*> queries;

    ~nav_thread_queries()
    {
        release();
    }

    void release()
    {
        for(auto* query : queries)
        {
            dtFreeNavMeshQuery(query);
        }
        queries.clear();
    }
};

thread_local nav_thread_queries nav_thread_query_cache;

/// The random numbers of find_nav_random_point on this thread.
thread_local std::mt19937_64 nav_thread_random;
thread_local bool nav_thread_random_seeded = false;

auto nav_random_float() -> float
{
    // 24 bits: every value is a float below 1.
    return float(nav_thread_random() >> 40u) * (1.0f / float(1u << 24u));
}

/// The polygon's area across x and z, in square metres.
auto get_nav_polygon_area_size(const dtMeshTile& tile, const dtPoly& poly) -> float
{
    float twice = 0.0f;
    for(unsigned int v = 0; v < poly.vertCount; ++v)
    {
        const float* a = &tile.verts[poly.verts[v] * 3];
        const float* b = &tile.verts[poly.verts[(v + 1) % poly.vertCount] * 3];
        twice += a[0] * b[2] - b[0] * a[2];
    }
    return std::abs(twice) * 0.5f;
}

/// The polygon's corners across x and z.
auto get_nav_polygon_outline(const dtMeshTile& tile, const dtPoly& poly) -> std::vector<math::vec2>
{
    std::vector<math::vec2> outline;
    outline.reserve(poly.vertCount);
    for(unsigned int v = 0; v < poly.vertCount; ++v)
    {
        const float* corner = &tile.verts[poly.verts[v] * 3];
        outline.emplace_back(corner[0], corner[2]);
    }
    return outline;
}

/// The signed area of @p outline across x and z: positive when it winds counter-clockwise.
auto get_nav_signed_area(const std::vector<math::vec2>& outline) -> float
{
    float twice = 0.0f;
    for(size_t i = 0; i < outline.size(); ++i)
    {
        const auto& a = outline[i];
        const auto& b = outline[(i + 1) % outline.size()];
        twice += a.x * b.y - b.x * a.y;
    }
    return twice * 0.5f;
}

/// The part of @p subject inside the convex @p clip, whichever way either winds.
auto clip_nav_outline(std::vector<math::vec2> subject, const std::vector<math::vec2>& clip) -> std::vector<math::vec2>
{
    const float winding = get_nav_signed_area(clip) >= 0.0f ? 1.0f : -1.0f;
    std::vector<math::vec2> input;
    for(size_t k = 0; k < clip.size() && !subject.empty(); ++k)
    {
        const auto& edge_a = clip[k];
        const auto& edge_b = clip[(k + 1) % clip.size()];
        const auto inside = [&](const math::vec2& point)
        {
            return winding * ((edge_b.x - edge_a.x) * (point.y - edge_a.y) - (edge_b.y - edge_a.y) * (point.x - edge_a.x));
        };
        input.swap(subject);
        subject.clear();
        for(size_t i = 0; i < input.size(); ++i)
        {
            const auto& current = input[i];
            const auto& next = input[(i + 1) % input.size()];
            const float side_current = inside(current);
            const float side_next = inside(next);
            if(side_current >= 0.0f)
            {
                subject.push_back(current);
            }
            if((side_current >= 0.0f) != (side_next >= 0.0f))
            {
                subject.push_back(current + (next - current) * (side_current / (side_current - side_next)));
            }
        }
    }
    return subject;
}

/// The mark's footprint across x and z as a convex outline: a cylinder as a polygon of 16 sides.
auto get_nav_mark_outline(const nav_area_mark& mark) -> std::vector<math::vec2>
{
    if(mark.shape != nav_area_mark::shape_kind::cylinder)
    {
        return mark.footprint;
    }
    constexpr int sides = 16;
    std::vector<math::vec2> outline;
    outline.reserve(sides);
    for(int i = 0; i < sides; ++i)
    {
        const float angle = math::two_pi<float>() * float(i) / float(sides);
        outline.emplace_back(mark.base.x + std::cos(angle) * mark.radius, mark.base.z + std::sin(angle) * mark.radius);
    }
    return outline;
}

/// The share of the polygon a mark must cover, or the share of the mark a polygon must hold, to take the mark's area.
constexpr float nav_overlay_polygon_share = 0.5f;
constexpr float nav_overlay_mark_share = 0.2f;

/// A mark as the overlay pass tests the polygons against it: its outline across x and z, that outline's area and box,
/// and the heights it spans.
struct nav_overlay_shape
{
    const nav_area_mark* mark = nullptr;
    std::vector<math::vec2> outline;
    float area = 0.0f;
    math::vec2 min{FLT_MAX};
    math::vec2 max{-FLT_MAX};
    float low = 0.0f;
    float high = 0.0f;
};

auto make_nav_overlay_shape(const nav_area_mark& mark) -> nav_overlay_shape
{
    nav_overlay_shape shape;
    shape.mark = &mark;
    shape.outline = get_nav_mark_outline(mark);
    shape.area = std::abs(get_nav_signed_area(shape.outline));
    for(const auto& point : shape.outline)
    {
        shape.min = math::min(shape.min, point);
        shape.max = math::max(shape.max, point);
    }
    shape.low = mark.get_bottom();
    shape.high = mark.get_top();
    return shape;
}

/**
 * Whether the mark of @p shape gives its area to the polygon: when it covers half of the polygon, or the polygon holds
 * a fifth of the mark. A polygon takes an overlay's area whole, so a small shape inside a large polygon marks it, and a
 * shape that only spills onto a neighbour leaves the neighbour alone.
 */
auto does_nav_mark_cover_polygon(const nav_overlay_shape& shape, const dtMeshTile& tile, const dtPoly& poly) -> bool
{
    if(poly.vertCount < 3 || shape.outline.size() < 3)
    {
        return false;
    }
    float low = FLT_MAX;
    float high = -FLT_MAX;
    math::vec2 min(FLT_MAX);
    math::vec2 max(-FLT_MAX);
    for(unsigned int v = 0; v < poly.vertCount; ++v)
    {
        const float* corner = &tile.verts[poly.verts[v] * 3];
        low = std::min(low, corner[1]);
        high = std::max(high, corner[1]);
        min = math::min(min, math::vec2(corner[0], corner[2]));
        max = math::max(max, math::vec2(corner[0], corner[2]));
    }
    if(high < shape.low || low > shape.high)
    {
        return false;
    }
    // A polygon whose box across x and z misses the mark's shares no ground with it.
    if(max.x < shape.min.x || min.x > shape.max.x || max.y < shape.min.y || min.y > shape.max.y)
    {
        return false;
    }
    const auto outline = get_nav_polygon_outline(tile, poly);
    const float overlap = std::abs(get_nav_signed_area(clip_nav_outline(outline, shape.outline)));
    if(!(overlap > 0.0f))
    {
        return false;
    }
    return overlap >= nav_overlay_polygon_share * std::abs(get_nav_signed_area(outline)) ||
           overlap >= nav_overlay_mark_share * shape.area;
}

/// Whether polygon @p from has a way to @p to, and @p from is not a link turned off.
auto does_nav_link_back(const dtNavMesh& mesh, dtPolyRef from, dtPolyRef to) -> bool
{
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    mesh.getTileAndPolyByRefUnsafe(from, &tile, &poly);
    if(poly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION && (poly->flags & NAV_POLY_FLAG_WALK) == 0)
    {
        return false;
    }
    for(unsigned int k = poly->firstLink; k != DT_NULL_LINK; k = tile->links[k].next)
    {
        if(tile->links[k].ref == to)
        {
            return true;
        }
    }
    return false;
}

/// Union-find over polygon slots.
auto find_nav_root(std::vector<uint32_t>& parent, uint32_t slot) -> uint32_t
{
    while(parent[slot] != slot)
    {
        parent[slot] = parent[parent[slot]];
        slot = parent[slot];
    }
    return slot;
}

/// Whether ground this search keeps off lies within @p reach of @p point.
auto has_kept_off_ground(nav_query_context& context, const math::vec3& point, float reach) -> bool
{
    if(context.filter.is_plain())
    {
        return false;
    }
    context.filter.set_keeps_only_unwalkable(true);
    const bool has_ground = snap_to_nav(context, point, reach).ref != 0;
    context.filter.set_keeps_only_unwalkable(false);
    return has_ground;
}

/// Why @p point, the start or the target, found no mesh: none is near, or the ground there is kept off.
auto describe_far_from_mesh(const char* what, nav_query_context& context, const math::vec3& point) -> std::string
{
    if(has_kept_off_ground(context, point, NAV_REACH_DISTANCE))
    {
        return fmt::format("The {} is on ground this search keeps off, and none it may walk lies within {:.0f} m.",
                           what,
                           NAV_REACH_DISTANCE);
    }
    return fmt::format("The {} is more than {:.0f} m from the navigation mesh of agent type {}.",
                       what,
                       NAV_REACH_DISTANCE,
                       context.agent_name);
}

/// What walking the straight line through @p corridor costs: each stretch at its polygon's area cost.
auto measure_nav_cost(const nav_query_context& context,
                      const float* start,
                      const float* target,
                      const std::vector<dtPolyRef>& corridor) -> float
{
    std::vector<float> points((corridor.size() * 2 + 2) * 3);
    std::vector<dtPolyRef> refs(points.size() / 3);
    int count = 0;
    for(;;)
    {
        // A point at every polygon crossed: the stretch after point i lies in polygon refs[i].
        const dtStatus status = context.query->findStraightPath(start,
                                                                target,
                                                                corridor.data(),
                                                                int(corridor.size()),
                                                                points.data(),
                                                                nullptr,
                                                                refs.data(),
                                                                &count,
                                                                int(refs.size()),
                                                                DT_STRAIGHTPATH_ALL_CROSSINGS);
        if(!dtStatusDetail(status, DT_BUFFER_TOO_SMALL))
        {
            break;
        }
        points.resize(points.size() * 2);
        refs.resize(refs.size() * 2);
    }
    float cost = 0.0f;
    for(int i = 0; i + 1 < count; ++i)
    {
        const dtMeshTile* tile = nullptr;
        const dtPoly* poly = nullptr;
        const dtPolyRef ref = refs[size_t(i)];
        const float area_cost = ref != 0 && dtStatusSucceed(context.mesh->getTileAndPolyByRef(ref, &tile, &poly))
                                    ? context.filter.get_poly_cost(ref, *poly)
                                    : 1.0f;
        cost += dtVdist(&points[size_t(i) * 3], &points[size_t(i + 1) * 3]) * area_cost;
    }
    return cost;
}

/// Finds the corridor from @p start to @p target, and what @p detail asks for of the rest; sets the status and the
/// reason.
void search_nav_corridor(nav_query_context& context,
                         const nav_snap& start,
                         const nav_snap& target,
                         nav_path& out,
                         nav_path_detail detail)
{
    const int budget = int(context.world->get_path_search_budget());
    // The search writes into the path's own list.
    std::vector<dtPolyRef>& corridor = out.polygons;
    const float start_position[3] = {start.position.x, start.position.y, start.position.z};
    const float target_position[3] = {target.position.x, target.position.y, target.position.z};
    dtStatus status = DT_SUCCESS;
    uint32_t explored = 0;
    // Far apart, the tiles' graphs choose the tiles to cross; the plain search runs when they find no way. Nearer, or
    // for a filter with its own costs, the plain search runs first, and the graphs take over when it runs out of budget.
    const auto routed_first = search_nav_tile_route(context, start, target, corridor, explored, true);
    if(routed_first != nav_route_outcome::found)
    {
        corridor.resize(static_cast<size_t>(budget));
        int found = 0;
        status = context.query->findPath(start.ref,
                                         target.ref,
                                         start_position,
                                         target_position,
                                         &context.filter,
                                         corridor.data(),
                                         &found,
                                         budget);
        explored += uint32_t(context.query->getNodePool()->getNodeCount());
        corridor.resize(dtStatusFailed(status) ? 0 : size_t(found));
        std::vector<dtPolyRef> routed;
        const bool ran_out = dtStatusDetail(status, DT_OUT_OF_NODES) && (corridor.empty() || corridor.back() != target.ref);
        if(ran_out && routed_first == nav_route_outcome::skipped &&
           search_nav_tile_route(context, start, target, routed, explored, false) == nav_route_outcome::found)
        {
            corridor = std::move(routed);
            status = DT_SUCCESS;
        }
    }
    out.polygons_explored = explored;
    const int count = int(corridor.size());
    if(count == 0)
    {
        out.status = nav_path_status::failed;
        out.reason = "The search could not start from the start's polygon.";
        return;
    }
    if(corridor.back() != target.ref && out.reason.empty())
    {
        out.reason = dtStatusDetail(status, DT_OUT_OF_NODES)
                         ? fmt::format("The search looked at its budget of {} polygons before it reached the target: "
                                       "raise Path Search Budget in the Navigation settings, or go in shorter legs.",
                                       budget)
                         : std::string("Nothing walkable connects the target to the start: the way goes through areas "
                                       "this search keeps off.");
    }

    if(detail == nav_path_detail::corridor)
    {
        // Where the corners would end: the target, or the point of the last polygon nearest it.
        float end[3] = {target_position[0], target_position[1], target_position[2]};
        context.query->closestPointOnPolyBoundary(corridor.back(), target_position, end);
        out.corners.push_back(to_nav_vec(end));
        out.status = out.reason.empty() ? nav_path_status::complete : nav_path_status::partial;
        return;
    }
    std::vector<float> corners(size_t(count + 2) * 3);
    int corner_count = 0;
    for(;;)
    {
        const dtStatus straight = context.query->findStraightPath(start_position,
                                                                  target_position,
                                                                  corridor.data(),
                                                                  count,
                                                                  corners.data(),
                                                                  nullptr,
                                                                  nullptr,
                                                                  &corner_count,
                                                                  int(corners.size() / 3));
        if(!dtStatusDetail(straight, DT_BUFFER_TOO_SMALL))
        {
            break;
        }
        corners.resize(corners.size() * 2);
    }
    for(int i = 0; i < corner_count; ++i)
    {
        out.corners.push_back(to_nav_vec(&corners[size_t(i) * 3]));
        if(i > 0)
        {
            out.length += math::distance(out.corners[size_t(i) - 1], out.corners[size_t(i)]);
        }
    }
    out.cost = measure_nav_cost(context, start_position, target_position, corridor);
    out.status = out.reason.empty() ? nav_path_status::complete : nav_path_status::partial;
}

} // namespace

// --- shared with the crowd (nav_query_detail.h) ----------------------------------------------------------------

namespace nav_internal
{

/// This thread's query over @p agent_type's mesh of @p world; null when there is none.
auto get_thread_query(const nav_world& world, uint32_t agent_type) -> dtNavMeshQuery*
{
    const dtNavMesh* mesh = world.get_navmesh(agent_type);
    if(mesh == nullptr)
    {
        return nullptr;
    }
    auto& cache = nav_thread_query_cache;
    if(cache.epoch != world.get_mesh_epoch() || cache.budget != world.get_path_search_budget())
    {
        cache.release();
        cache.epoch = world.get_mesh_epoch();
        cache.budget = world.get_path_search_budget();
    }
    if(agent_type >= cache.queries.size())
    {
        cache.queries.resize(agent_type + 1, nullptr);
    }
    auto*& query = cache.queries[agent_type];
    if(query == nullptr)
    {
        query = dtAllocNavMeshQuery();
        if(query != nullptr && dtStatusFailed(query->init(mesh, int(cache.budget))))
        {
            dtFreeNavMeshQuery(query);
            query = nullptr;
        }
    }
    return query;
}

/// Readies @p context for a query of @p world with @p filter; false, with the reason in @p reason, when it cannot run.
auto open_nav_query(const nav_world& world, const nav_query_filter& filter, nav_query_context& context, std::string& reason)
    -> bool
{
    if(!can_query_nav(world))
    {
        reason = get_nav_off_thread_reason();
        if(!nav_off_thread_reported)
        {
            nav_off_thread_reported = true;
            APPLOG_ERROR("{}", reason);
        }
        return false;
    }
    const auto& agent_types = world.get_agent_types();
    if(filter.agent_type >= agent_types.size())
    {
        reason = fmt::format("The project has no agent type number {}.", filter.agent_type);
        return false;
    }
    context.world = &world;
    context.agent_type = filter.agent_type;
    context.agent_name = agent_types[filter.agent_type].name;
    context.agent_height = std::max(agent_types[filter.agent_type].height, 0.1f);
    context.mesh = world.get_navmesh(filter.agent_type);
    context.query = get_thread_query(world, filter.agent_type);
    if(context.mesh == nullptr || context.query == nullptr)
    {
        reason = fmt::format("The navigation mesh of agent type {} could not be searched.", context.agent_name);
        return false;
    }
    context.index = world.get_poly_index(filter.agent_type);
    context.filter.setup(world, filter, context.index.get());
    return true;
}

/// The nearest point of the mesh to @p point, looked for within @p reach across and at least an agent's height up and
/// down.
auto snap_to_nav(const nav_query_context& context, const math::vec3& point, float reach) -> nav_snap
{
    nav_snap snap;
    const float extents[3] = {reach, std::max(reach, context.agent_height), reach};
    float nearest[3] = {point.x, point.y, point.z};
    const float center[3] = {point.x, point.y, point.z};
    if(dtStatusFailed(context.query->findNearestPoly(center, extents, &context.filter, &snap.ref, nearest)) ||
       snap.ref == 0)
    {
        snap.ref = 0;
        return snap;
    }
    snap.position = to_nav_vec(nearest);
    const math::vec3 offset = point - snap.position;
    snap.horizontal = std::sqrt(offset.x * offset.x + offset.z * offset.z);
    snap.distance = math::length(offset);
    snap.is_on_mesh = snap.horizontal <= NAV_SNAP_DISTANCE && std::abs(offset.y) <= context.agent_height;
    return snap;
}

auto make_nav_hit(const nav_query_context& context, dtPolyRef ref, const math::vec3& position, float distance) -> nav_hit
{
    nav_hit hit;
    hit.position = position;
    hit.distance = distance;
    hit.polygon = ref;
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    if(ref != 0 && dtStatusSucceed(context.mesh->getTileAndPolyByRef(ref, &tile, &poly)))
    {
        hit.area = context.filter.area_of(ref, *poly);
    }
    hit.island = context.index && ref != 0 ? context.index->find_island(ref) : 0;
    return hit;
}

void search_nav_path_from(nav_query_context& context,
                          const nav_snap& start,
                          const math::vec3& from,
                          const math::vec3& to,
                          nav_path& out,
                          nav_path_detail detail)
{
    nav_snap target = snap_to_nav(context, to, NAV_REACH_DISTANCE);
    if(target.ref == 0)
    {
        out.reason = describe_far_from_mesh("target", context, to);
        return;
    }
    // An end off the mesh moves onto it: the path says so, the start's first.
    if(!start.is_on_mesh)
    {
        out.reason = has_kept_off_ground(context, from, NAV_SNAP_DISTANCE)
                         ? fmt::format("The start is on ground this search keeps off: the path starts at the nearest "
                                       "ground it may walk, {:.1f} m away.",
                                       start.distance)
                         : fmt::format("The start is {:.1f} m from the navigation mesh: the path starts at the nearest "
                                       "point of it.",
                                       start.distance);
    }
    else if(!target.is_on_mesh)
    {
        out.reason = has_kept_off_ground(context, to, NAV_SNAP_DISTANCE)
                         ? fmt::format("The target is on ground this search keeps off: the path ends at the nearest "
                                       "ground it may walk, {:.1f} m away.",
                                       target.distance)
                         : fmt::format("The target is {:.1f} m from the navigation mesh: the path ends at the nearest "
                                       "point of it.",
                                       target.distance);
    }
    const uint32_t start_island = context.index ? context.index->find_island(start.ref) : 0;
    const uint32_t target_island = context.index ? context.index->find_island(target.ref) : 0;
    if(start_island != 0 && target_island != 0 && !context.index->can_reach(start_island, target_island))
    {
        // An unreachable target would make the search look at every polygon it can reach: the nearest point the start
        // connects to is found instead.
        context.filter.restrict_to_island(start_island);
        const math::vec2 across(to.x - start.position.x, to.z - start.position.z);
        target = snap_to_nav(context, to, std::min(math::length(across) + NAV_SNAP_DISTANCE, nav_island_reach_distance));
        context.filter.restrict_to_island(0);
        if(target.ref == 0)
        {
            out.reason = "The target is on another island: nothing walkable connects it to the start.";
            return;
        }
        out.reason = "The target is on another island: the path ends at the nearest point the start connects to.";
    }
    search_nav_corridor(context, start, target, out, detail);
}
} // namespace nav_internal

namespace
{

/// The path from @p from to @p to in an open @p context.
void search_nav_path(nav_query_context& context, const math::vec3& from, const math::vec3& to, nav_path& out)
{
    const nav_snap start = snap_to_nav(context, from, NAV_REACH_DISTANCE);
    if(start.ref == 0)
    {
        out.reason = describe_far_from_mesh("start", context, from);
        return;
    }
    search_nav_path_from(context, start, from, to, out);
}
} // namespace

// --- nav_poly_index --------------------------------------------------------------------------------------------------

/// What one mesh at one revision gives the tables, whatever its overlays: the slot of each polygon, the island it is
/// on, the islands links one way lead to, and the links that lead onto it.
struct nav_poly_mesh_tables
{
    /// By Detour tile index: the slot of the tile's first polygon (UINT32_MAX for a free tile), the tile's salt and its
    /// polygon count.
    std::vector<uint32_t> tile_offsets;
    std::vector<uint32_t> tile_salts;
    std::vector<uint32_t> tile_counts;
    uint32_t slot_count = 0;
    /// By slot.
    std::vector<uint32_t> island_of;
    std::vector<nav_island> islands;
    /// By island with a link one way out of it: the other islands it gets to, in order.
    std::unordered_map<uint32_t, std::vector<uint32_t>> reach;
    /// By slot, where the polygon's links in landings start; one more holds where the last one's end.
    std::vector<uint32_t> landing_offsets;
    std::vector<nav_link_landing> landings;

    /// The slot of @p polygon; -1 when it is not in the tables.
    auto find_slot(uint64_t polygon) const -> int64_t
    {
        const uint64_t salt_mask = (uint64_t(1) << DT_SALT_BITS) - 1;
        const uint64_t tile_mask = (uint64_t(1) << DT_TILE_BITS) - 1;
        const uint64_t poly_mask = (uint64_t(1) << DT_POLY_BITS) - 1;
        const auto salt = uint32_t((polygon >> (DT_POLY_BITS + DT_TILE_BITS)) & salt_mask);
        const auto tile = size_t((polygon >> DT_POLY_BITS) & tile_mask);
        const auto poly = uint32_t(polygon & poly_mask);
        if(tile >= tile_offsets.size() || tile_offsets[tile] == UINT32_MAX || tile_salts[tile] != salt ||
           poly >= tile_counts[tile])
        {
            return -1;
        }
        return int64_t(tile_offsets[tile]) + int64_t(poly);
    }
};

namespace
{

/// Gives each polygon of @p mesh its slot in @p tables, tile by tile.
void place_nav_poly_slots(const dtNavMesh& mesh, nav_poly_mesh_tables& tables)
{
    const int max_tiles = mesh.getMaxTiles();
    tables.tile_offsets.assign(size_t(max_tiles), UINT32_MAX);
    tables.tile_salts.assign(size_t(max_tiles), 0);
    tables.tile_counts.assign(size_t(max_tiles), 0);
    uint32_t total = 0;
    for(int i = 0; i < max_tiles; ++i)
    {
        const dtMeshTile* tile = mesh.getTile(i);
        if(tile == nullptr || tile->header == nullptr)
        {
            continue;
        }
        tables.tile_offsets[size_t(i)] = total;
        tables.tile_salts[size_t(i)] = tile->salt;
        tables.tile_counts[size_t(i)] = uint32_t(tile->header->polyCount);
        total += uint32_t(tile->header->polyCount);
    }
    tables.slot_count = total;
}

/**
 * Joins in @p parent, a union-find over the slots, the polygons joined both ways, and lists in @p one_way the slots a
 * way leads from and to one way only. A link joins its start both ways; its end only when it is two way, so a drop leads
 * from one island to another. A link turned off joins nothing.
 */
void join_nav_islands(const dtNavMesh& mesh,
                      const nav_poly_mesh_tables& tables,
                      std::vector<uint32_t>& parent,
                      std::vector<std::pair<uint32_t, uint32_t>>& one_way)
{
    parent.resize(tables.slot_count);
    for(uint32_t slot = 0; slot < tables.slot_count; ++slot)
    {
        parent[slot] = slot;
    }
    const int max_tiles = mesh.getMaxTiles();
    for(int i = 0; i < max_tiles; ++i)
    {
        const dtMeshTile* tile = mesh.getTile(i);
        if(tile == nullptr || tile->header == nullptr)
        {
            continue;
        }
        const uint32_t base = tables.tile_offsets[size_t(i)];
        const dtPolyRef tile_base = mesh.getPolyRefBase(tile);
        for(int p = 0; p < tile->header->polyCount; ++p)
        {
            const bool is_link = tile->polys[p].getType() == DT_POLYTYPE_OFFMESH_CONNECTION;
            if(is_link && (tile->polys[p].flags & NAV_POLY_FLAG_WALK) == 0)
            {
                continue;
            }
            for(unsigned int k = tile->polys[p].firstLink; k != DT_NULL_LINK; k = tile->links[k].next)
            {
                const dtPolyRef other_ref = tile->links[k].ref;
                const int64_t neighbour = tables.find_slot(other_ref);
                if(neighbour < 0)
                {
                    continue;
                }
                const uint32_t from = base + uint32_t(p);
                if(!does_nav_link_back(mesh, other_ref, tile_base | dtPolyRef(p)))
                {
                    const dtMeshTile* other_tile = nullptr;
                    const dtPoly* other = nullptr;
                    mesh.getTileAndPolyByRefUnsafe(other_ref, &other_tile, &other);
                    const bool is_off = other->getType() == DT_POLYTYPE_OFFMESH_CONNECTION &&
                                        (other->flags & NAV_POLY_FLAG_WALK) == 0;
                    if(!is_off)
                    {
                        one_way.emplace_back(from, uint32_t(neighbour));
                    }
                    continue;
                }
                const uint32_t a = find_nav_root(parent, from);
                const uint32_t b = find_nav_root(parent, uint32_t(neighbour));
                if(a != b)
                {
                    parent[std::max(a, b)] = std::min(a, b);
                }
            }
        }
    }
}

/// Numbers the islands of @p parent, the largest first, and gives each polygon its island's number.
void number_nav_islands(const dtNavMesh& mesh, std::vector<uint32_t>& parent, nav_poly_mesh_tables& tables)
{
    const int max_tiles = mesh.getMaxTiles();
    struct gathered
    {
        nav_island island;
        float largest = -1.0f;
    };
    std::map<uint32_t, gathered> by_root;
    for(int i = 0; i < max_tiles; ++i)
    {
        const dtMeshTile* tile = mesh.getTile(i);
        if(tile == nullptr || tile->header == nullptr)
        {
            continue;
        }
        const uint32_t base = tables.tile_offsets[size_t(i)];
        for(int p = 0; p < tile->header->polyCount; ++p)
        {
            const dtPoly& poly = tile->polys[p];
            if(poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
            {
                // A link is on the island of its start, and makes none of its own.
                continue;
            }
            auto& item = by_root[find_nav_root(parent, base + uint32_t(p))];
            ++item.island.polygons;
            const float size = get_nav_polygon_area_size(*tile, poly);
            item.island.area += size;
            for(unsigned int v = 0; v < poly.vertCount; ++v)
            {
                item.island.bounds.add_point(to_nav_vec(&tile->verts[poly.verts[v] * 3]));
            }
            if(size > item.largest)
            {
                item.largest = size;
                item.island.sample = get_nav_polygon_center(*tile, poly);
            }
        }
    }
    std::vector<std::pair<uint32_t, nav_island>> ordered;
    ordered.reserve(by_root.size());
    for(auto& [root, item] : by_root)
    {
        ordered.emplace_back(root, item.island);
    }
    // The largest first, then by place, so the same mesh numbers its islands alike.
    std::sort(ordered.begin(),
              ordered.end(),
              [](const auto& lhs, const auto& rhs)
              {
                  if(lhs.second.area != rhs.second.area)
                  {
                      return lhs.second.area > rhs.second.area;
                  }
                  if(lhs.second.bounds.min.x != rhs.second.bounds.min.x)
                  {
                      return lhs.second.bounds.min.x < rhs.second.bounds.min.x;
                  }
                  return lhs.second.bounds.min.z < rhs.second.bounds.min.z;
              });
    std::unordered_map<uint32_t, uint32_t> island_of_root;
    for(size_t i = 0; i < ordered.size(); ++i)
    {
        ordered[i].second.id = uint32_t(i + 1);
        island_of_root[ordered[i].first] = uint32_t(i + 1);
        tables.islands.push_back(ordered[i].second);
    }
    tables.island_of.resize(tables.slot_count);
    for(uint32_t slot = 0; slot < tables.slot_count; ++slot)
    {
        const auto found = island_of_root.find(find_nav_root(parent, slot));
        tables.island_of[slot] = found != island_of_root.end() ? found->second : 0;
    }
}

/// Lists, for each island a way one way leads out of, every island it gets to through such ways.
void find_nav_island_reach(const std::vector<std::pair<uint32_t, uint32_t>>& one_way, nav_poly_mesh_tables& tables)
{
    std::unordered_map<uint32_t, std::set<uint32_t>> leads_to;
    for(const auto& [from, to] : one_way)
    {
        const uint32_t a = tables.island_of[from];
        const uint32_t b = tables.island_of[to];
        if(a != 0 && b != 0 && a != b)
        {
            leads_to[a].insert(b);
        }
    }
    for(const auto& [island, next] : leads_to)
    {
        std::set<uint32_t> reached;
        std::vector<uint32_t> open(next.begin(), next.end());
        while(!open.empty())
        {
            const uint32_t current = open.back();
            open.pop_back();
            if(current == island || !reached.insert(current).second)
            {
                continue;
            }
            const auto further = leads_to.find(current);
            if(further != leads_to.end())
            {
                open.insert(open.end(), further->second.begin(), further->second.end());
            }
        }
        tables.reach[island] = std::vector<uint32_t>(reached.begin(), reached.end());
    }
}

/// Lists, by polygon, the links that lead onto it: a polygon's own links name only the links that leave from it.
void find_nav_link_landings(const dtNavMesh& mesh, nav_poly_mesh_tables& tables)
{
    std::vector<std::pair<uint32_t, nav_link_landing>> found;
    for(int i = 0; i < mesh.getMaxTiles(); ++i)
    {
        const dtMeshTile* tile = mesh.getTile(i);
        if(tile == nullptr || tile->header == nullptr)
        {
            continue;
        }
        const dtPolyRef base = mesh.getPolyRefBase(tile);
        for(int c = 0; c < tile->header->offMeshConCount; ++c)
        {
            const dtOffMeshConnection& connection = tile->offMeshCons[c];
            const dtPoly& poly = tile->polys[connection.poly];
            const bool two_way = (connection.flags & DT_OFFMESH_CON_BIDIR) != 0;
            for(unsigned int k = poly.firstLink; k != DT_NULL_LINK; k = tile->links[k].next)
            {
                // A link's edge 1 names the polygon at its end, its edge 0 the one at its start.
                const dtLink& end = tile->links[k];
                const bool leads_onto = end.edge == 1 || (end.edge == 0 && two_way);
                const int64_t slot = end.ref != 0 && leads_onto ? tables.find_slot(end.ref) : -1;
                if(slot >= 0)
                {
                    found.push_back({uint32_t(slot), {base | dtPolyRef(connection.poly), uint8_t(end.edge == 1 ? 0 : 1)}});
                }
            }
        }
    }
    tables.landing_offsets.assign(size_t(tables.slot_count) + 1, 0);
    for(const auto& item : found)
    {
        ++tables.landing_offsets[size_t(item.first) + 1];
    }
    for(size_t slot = 1; slot < tables.landing_offsets.size(); ++slot)
    {
        tables.landing_offsets[slot] += tables.landing_offsets[slot - 1];
    }
    tables.landings.resize(found.size());
    std::vector<uint32_t> next(tables.landing_offsets.begin(), tables.landing_offsets.end() - 1);
    for(const auto& item : found)
    {
        tables.landings[next[item.first]++] = item.second;
    }
}

auto make_nav_poly_mesh_tables(const dtNavMesh& mesh) -> std::shared_ptr<const nav_poly_mesh_tables>
{
    auto tables = std::make_shared<nav_poly_mesh_tables>();
    place_nav_poly_slots(mesh, *tables);
    std::vector<uint32_t> parent;
    std::vector<std::pair<uint32_t, uint32_t>> one_way;
    join_nav_islands(mesh, *tables, parent, one_way);
    number_nav_islands(mesh, parent, *tables);
    find_nav_island_reach(one_way, *tables);
    find_nav_link_landings(mesh, *tables);
    return tables;
}

/// The area @p overlays give each polygon of @p tables, by slot, later ones over earlier ones; empty without overlays.
auto get_nav_overlay_areas(const dtNavMesh& mesh,
                           const nav_poly_mesh_tables& tables,
                           const std::vector<const nav_area_mark*>& overlays) -> std::vector<uint8_t>
{
    if(overlays.empty())
    {
        return {};
    }
    std::vector<nav_overlay_shape> shapes;
    shapes.reserve(overlays.size());
    for(const auto* mark : overlays)
    {
        shapes.push_back(make_nav_overlay_shape(*mark));
    }
    std::vector<uint8_t> areas(tables.slot_count, NAV_NO_OVERLAY_AREA);
    for(int i = 0; i < mesh.getMaxTiles(); ++i)
    {
        const dtMeshTile* tile = mesh.getTile(i);
        if(tile == nullptr || tile->header == nullptr)
        {
            continue;
        }
        const uint32_t base = tables.tile_offsets[size_t(i)];
        for(int p = 0; p < tile->header->polyCount; ++p)
        {
            for(const auto& shape : shapes)
            {
                if(does_nav_mark_cover_polygon(shape, *tile, tile->polys[p]))
                {
                    areas[base + uint32_t(p)] = shape.mark->area;
                }
            }
        }
    }
    return areas;
}

} // namespace

auto nav_poly_index::make(const dtNavMesh& mesh,
                          uint64_t epoch,
                          uint64_t revision,
                          const std::vector<const nav_area_mark*>& overlays,
                          const nav_poly_index* previous) -> std::shared_ptr<const nav_poly_index>
{
    auto index = std::make_shared<nav_poly_index>();
    index->epoch_ = epoch;
    index->revision_ = revision;
    const bool is_same_mesh = previous != nullptr && previous->epoch_ == epoch && previous->revision_ == revision;
    index->mesh_ = is_same_mesh ? previous->mesh_ : make_nav_poly_mesh_tables(mesh);
    index->overlay_ = get_nav_overlay_areas(mesh, *index->mesh_, overlays);
    return index;
}

auto nav_poly_index::find_island(uint64_t polygon) const -> uint32_t
{
    const int64_t slot = mesh_->find_slot(polygon);
    return slot >= 0 ? mesh_->island_of[size_t(slot)] : 0;
}

auto nav_poly_index::can_reach(uint32_t from, uint32_t to) const -> bool
{
    if(from == 0 || to == 0)
    {
        return false;
    }
    if(from == to)
    {
        return true;
    }
    const auto found = mesh_->reach.find(from);
    return found != mesh_->reach.end() && std::binary_search(found->second.begin(), found->second.end(), to);
}

auto nav_poly_index::find_overlay_area(uint64_t polygon) const -> uint8_t
{
    if(overlay_.empty())
    {
        return NAV_NO_OVERLAY_AREA;
    }
    const int64_t slot = mesh_->find_slot(polygon);
    return slot >= 0 ? overlay_[size_t(slot)] : NAV_NO_OVERLAY_AREA;
}

auto nav_poly_index::get_area(uint64_t polygon, uint8_t recast_area) const -> uint8_t
{
    const uint8_t overlay = find_overlay_area(polygon);
    return overlay != NAV_NO_OVERLAY_AREA ? overlay : from_recast_area(recast_area);
}

auto nav_poly_index::has_overlay() const -> bool
{
    return !overlay_.empty();
}

auto nav_poly_index::get_landings(uint64_t polygon) const -> hpp::span<const nav_link_landing>
{
    const int64_t slot = mesh_->find_slot(polygon);
    if(slot < 0)
    {
        return {};
    }
    const uint32_t first = mesh_->landing_offsets[size_t(slot)];
    const uint32_t last = mesh_->landing_offsets[size_t(slot) + 1];
    return {mesh_->landings.data() + first, size_t(last - first)};
}

auto nav_poly_index::get_islands() const -> const std::vector<nav_island>&
{
    return mesh_->islands;
}

auto nav_poly_index::get_epoch() const -> uint64_t
{
    return epoch_;
}

auto nav_poly_index::get_revision() const -> uint64_t
{
    return revision_;
}

// --- the read contract -----------------------------------------------------------------------------------------------

nav_read_scope::nav_read_scope()
{
    ++nav_read_depth;
    nav_open_read_scopes.fetch_add(1, std::memory_order_relaxed);
}

nav_read_scope::~nav_read_scope()
{
    --nav_read_depth;
    nav_open_read_scopes.fetch_sub(1, std::memory_order_relaxed);
}

auto nav_read_scope::get_open_count() -> int
{
    return nav_open_read_scopes.load(std::memory_order_relaxed);
}

auto get_nav_off_thread_reason() -> const char*
{
    return "Navigation queries run on the main thread, where scripts run, and inside the frame's parallel loops: from "
           "another thread, ask for the path with the async call instead.";
}

auto can_query_nav(const nav_world& world) -> bool
{
    return nav_read_depth > 0 || world.is_own_thread();
}

// --- queries ---------------------------------------------------------------------------------------------------------

auto sample_nav_position(const nav_world& world, const math::vec3& point, float max_distance, const nav_query_filter& filter)
    -> hpp::optional<nav_hit>
{
    nav_query_context context;
    std::string reason;
    if(!(max_distance > 0.0f) || !open_nav_query(world, filter, context, reason))
    {
        return hpp::nullopt;
    }
    const float extents[3] = {max_distance, max_distance, max_distance};
    const float center[3] = {point.x, point.y, point.z};
    float nearest[3] = {point.x, point.y, point.z};
    dtPolyRef ref = 0;
    if(dtStatusFailed(context.query->findNearestPoly(center, extents, &context.filter, &ref, nearest)) || ref == 0)
    {
        return hpp::nullopt;
    }
    const math::vec3 position = to_nav_vec(nearest);
    const float distance = math::distance(point, position);
    if(distance > max_distance)
    {
        return hpp::nullopt;
    }
    return make_nav_hit(context, ref, position, distance);
}

auto find_nav_path(const nav_world& world,
                   const math::vec3& from,
                   const math::vec3& to,
                   const nav_query_filter& filter,
                   nav_path& out) -> bool
{
    const auto started = std::chrono::steady_clock::now();
    out.reset();
    nav_query_context context;
    if(open_nav_query(world, filter, context, out.reason))
    {
        search_nav_path(context, from, to, out);
    }
    out.microseconds = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    return out.status == nav_path_status::complete;
}

auto raycast_nav(const nav_world& world, const math::vec3& from, const math::vec3& to, const nav_query_filter& filter)
    -> hpp::optional<nav_hit>
{
    nav_query_context context;
    std::string reason;
    if(!open_nav_query(world, filter, context, reason))
    {
        return hpp::nullopt;
    }
    const nav_snap start = snap_to_nav(context, from, NAV_SNAP_DISTANCE);
    if(start.ref == 0 || !start.is_on_mesh)
    {
        // A start off the mesh walks nowhere: the line is blocked where it begins.
        nav_hit hit;
        hit.position = from;
        hit.normal = math::vec3(0.0f);
        return hit;
    }
    const float start_position[3] = {start.position.x, start.position.y, start.position.z};
    const float end_position[3] = {to.x, start.position.y, to.z};
    float t = FLT_MAX;
    float normal[3] = {0.0f, 0.0f, 0.0f};
    std::vector<dtPolyRef> visited(nav_raycast_max_polygons);
    int visited_count = 0;
    context.query->raycast(start.ref,
                           start_position,
                           end_position,
                           &context.filter,
                           &t,
                           normal,
                           visited.data(),
                           &visited_count,
                           int(visited.size()));
    if(t == FLT_MAX)
    {
        return hpp::nullopt;
    }
    math::vec3 position = start.position + (math::vec3(to.x, start.position.y, to.z) - start.position) * t;
    const dtPolyRef last = visited_count > 0 ? visited[size_t(visited_count) - 1] : start.ref;
    const float point[3] = {position.x, position.y, position.z};
    float height = position.y;
    if(dtStatusSucceed(context.query->getPolyHeight(last, point, &height)))
    {
        position.y = height;
    }
    auto hit = make_nav_hit(context, last, position, math::distance(start.position, position));
    hit.normal = to_nav_vec(normal);
    return hit;
}

auto check_nav_reachable(const nav_world& world, const math::vec3& from, const math::vec3& to, const nav_query_filter& filter)
    -> nav_reachability
{
    nav_reachability result;
    nav_query_context context;
    if(!open_nav_query(world, filter, context, result.reason))
    {
        return result;
    }
    const nav_snap start = snap_to_nav(context, from, NAV_REACH_DISTANCE);
    if(start.ref == 0)
    {
        result.reason = describe_far_from_mesh("start", context, from);
        return result;
    }
    const nav_snap target = snap_to_nav(context, to, NAV_REACH_DISTANCE);
    if(target.ref == 0 || !target.is_on_mesh)
    {
        result.reason = target.ref == 0 ? describe_far_from_mesh("target", context, to)
                                        : fmt::format("The target is {:.1f} m from the navigation mesh.", target.distance);
        return result;
    }
    const uint32_t start_island = context.index ? context.index->find_island(start.ref) : 0;
    const uint32_t target_island = context.index ? context.index->find_island(target.ref) : 0;
    if(start_island != 0 && target_island != 0)
    {
        if(!context.index->can_reach(start_island, target_island))
        {
            result.reason = "The target is on another island: nothing walkable connects it to the start.";
            return result;
        }
        if(context.filter.is_plain())
        {
            result.is_reachable = true;
            return result;
        }
    }
    // The islands do not know the areas this filter keeps off, or do not know these polygons yet.
    nav_path path;
    search_nav_corridor(context, start, target, path, nav_path_detail::corridor);
    result.searched = true;
    result.is_reachable = path.status == nav_path_status::complete;
    result.reason = result.is_reachable ? std::string() : path.reason;
    return result;
}

auto find_nav_random_point(const nav_world& world,
                           const math::vec3& center,
                           float radius,
                           const nav_query_filter& filter,
                           uint64_t seed) -> hpp::optional<nav_hit>
{
    nav_query_context context;
    std::string reason;
    if(!(radius > 0.0f) || !open_nav_query(world, filter, context, reason))
    {
        return hpp::nullopt;
    }
    const nav_snap start = snap_to_nav(context, center, NAV_REACH_DISTANCE);
    if(start.ref == 0)
    {
        return hpp::nullopt;
    }
    if(seed != 0)
    {
        nav_thread_random.seed(seed);
    }
    else if(!nav_thread_random_seeded)
    {
        nav_thread_random.seed(std::random_device{}());
        nav_thread_random_seeded = true;
    }
    // A point drawn in the circle and kept when it lies over the start's island: every square metre of it as likely.
    context.filter.restrict_to_island(context.index ? context.index->find_island(start.ref) : 0);
    const float extents[3] = {0.05f, context.agent_height, 0.05f};
    for(int attempt = 0; attempt < nav_random_point_tries; ++attempt)
    {
        const float angle = nav_random_float() * math::two_pi<float>();
        const float distance = radius * std::sqrt(nav_random_float());
        const float drawn[3] = {start.position.x + std::cos(angle) * distance,
                                start.position.y,
                                start.position.z + std::sin(angle) * distance};
        dtPolyRef ref = 0;
        float point[3] = {drawn[0], drawn[1], drawn[2]};
        bool is_over = false;
        if(dtStatusSucceed(context.query->findNearestPoly(drawn, extents, &context.filter, &ref, point, &is_over)) &&
           ref != 0 && is_over)
        {
            return make_nav_hit(context, ref, to_nav_vec(point), distance);
        }
    }
    context.filter.restrict_to_island(0);

    // Little of the circle is walked: Detour picks among the polygons the circle reaches, and a point past it is pulled
    // back onto the polygon edge toward the centre.
    const float start_position[3] = {start.position.x, start.position.y, start.position.z};
    dtPolyRef ref = 0;
    float point[3] = {0.0f, 0.0f, 0.0f};
    if(dtStatusFailed(context.query->findRandomPointAroundCircle(start.ref,
                                                                 start_position,
                                                                 radius,
                                                                 &context.filter,
                                                                 &nav_random_float,
                                                                 &ref,
                                                                 point)) ||
       ref == 0)
    {
        return hpp::nullopt;
    }
    math::vec3 position = to_nav_vec(point);
    const float across = math::length(math::vec2(position.x - start.position.x, position.z - start.position.z));
    if(across > radius)
    {
        float closest[3] = {0.0f, 0.0f, 0.0f};
        const math::vec3 inside = start.position + (position - start.position) * (radius / across);
        const float toward[3] = {inside.x, inside.y, inside.z};
        float t = 1.0f;
        float normal[3] = {};
        dtPolyRef path[16];
        int count = 0;
        // The walkable point nearest the circle's edge on the line from the centre.
        context.query->raycast(start.ref, start_position, toward, &context.filter, &t, normal, path, &count, 16);
        const float clamped = std::min(t, 1.0f);
        const math::vec3 along = start.position + (inside - start.position) * clamped;
        const dtPolyRef last = count > 0 ? path[count - 1] : start.ref;
        const float at[3] = {along.x, along.y, along.z};
        if(dtStatusFailed(context.query->closestPointOnPoly(last, at, closest, nullptr)))
        {
            return hpp::nullopt;
        }
        position = to_nav_vec(closest);
        ref = last;
    }
    return make_nav_hit(context,
                        ref,
                        position,
                        math::length(math::vec2(position.x - start.position.x, position.z - start.position.z)));
}

auto find_nav_nearest_edge(const nav_world& world, const math::vec3& point, float max_distance, const nav_query_filter& filter)
    -> hpp::optional<nav_hit>
{
    nav_query_context context;
    std::string reason;
    if(!(max_distance > 0.0f) || !open_nav_query(world, filter, context, reason))
    {
        return hpp::nullopt;
    }
    const nav_snap start = snap_to_nav(context, point, NAV_SNAP_DISTANCE);
    if(start.ref == 0)
    {
        return hpp::nullopt;
    }
    const float center[3] = {start.position.x, start.position.y, start.position.z};
    float distance = max_distance;
    float position[3] = {0.0f, 0.0f, 0.0f};
    float normal[3] = {0.0f, 0.0f, 0.0f};
    if(dtStatusFailed(context.query->findDistanceToWall(start.ref,
                                                        center,
                                                        max_distance,
                                                        &context.filter,
                                                        &distance,
                                                        position,
                                                        normal)) ||
       distance >= max_distance)
    {
        return hpp::nullopt;
    }
    auto hit = make_nav_hit(context, start.ref, to_nav_vec(position), distance);
    hit.normal = to_nav_vec(normal);
    return hit;
}

namespace
{
/// Where the ray meets the triangle @p a, @p b, @p c, as a distance along it; none when it misses.
auto intersect_nav_triangle(const math::vec3& origin,
                            const math::vec3& direction,
                            const math::vec3& a,
                            const math::vec3& b,
                            const math::vec3& c) -> hpp::optional<float>
{
    constexpr float epsilon = 1e-7f;
    const math::vec3 ab = b - a;
    const math::vec3 ac = c - a;
    const math::vec3 p = math::cross(direction, ac);
    const float determinant = math::dot(ab, p);
    if(std::abs(determinant) < epsilon)
    {
        return hpp::nullopt;
    }
    const float inverse = 1.0f / determinant;
    const math::vec3 to_origin = origin - a;
    const float u = math::dot(to_origin, p) * inverse;
    if(u < 0.0f || u > 1.0f)
    {
        return hpp::nullopt;
    }
    const math::vec3 q = math::cross(to_origin, ab);
    const float v = math::dot(direction, q) * inverse;
    if(v < 0.0f || u + v > 1.0f)
    {
        return hpp::nullopt;
    }
    const float t = math::dot(ac, q) * inverse;
    return t >= 0.0f ? hpp::optional<float>(t) : hpp::nullopt;
}

/// The vertex @p index of a detail triangle of polygon @p poly of @p tile.
auto get_nav_detail_vertex(const dtMeshTile& tile, const dtPoly& poly, const dtPolyDetail& detail, unsigned char index)
    -> math::vec3
{
    if(index < poly.vertCount)
    {
        return to_nav_vec(&tile.verts[poly.verts[index] * 3]);
    }
    return to_nav_vec(&tile.detailVerts[(detail.vertBase + index - poly.vertCount) * 3]);
}

/// The nearest polygon of @p tile the ray meets within @p max_distance, and where along the ray.
auto pick_nav_tile(const dtNavMesh& mesh,
                   const dtMeshTile& tile,
                   const math::vec3& origin,
                   const math::vec3& direction,
                   float max_distance,
                   math::vec3& normal) -> std::pair<dtPolyRef, float>
{
    std::pair<dtPolyRef, float> best{0, max_distance};
    const dtPolyRef base = mesh.getPolyRefBase(&tile);
    for(int p = 0; p < tile.header->polyCount; ++p)
    {
        const dtPoly& poly = tile.polys[p];
        if(poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION || (poly.flags & NAV_POLY_FLAG_WALK) == 0)
        {
            continue;
        }
        const dtPolyDetail& detail = tile.detailMeshes[p];
        for(unsigned int j = 0; j < detail.triCount; ++j)
        {
            const unsigned char* triangle = &tile.detailTris[(detail.triBase + j) * 4];
            const math::vec3 a = get_nav_detail_vertex(tile, poly, detail, triangle[0]);
            const math::vec3 b = get_nav_detail_vertex(tile, poly, detail, triangle[1]);
            const math::vec3 c = get_nav_detail_vertex(tile, poly, detail, triangle[2]);
            const auto t = intersect_nav_triangle(origin, direction, a, b, c);
            if(t && *t < best.second)
            {
                best = {base | dtPolyRef(p), *t};
                normal = math::normalize(math::cross(c - a, b - a));
                normal = normal.y < 0.0f ? -normal : normal;
            }
        }
    }
    return best;
}
} // namespace

auto pick_nav_mesh(const nav_world& world,
                   uint32_t agent_type,
                   const math::vec3& origin,
                   const math::vec3& direction,
                   float max_distance) -> hpp::optional<nav_hit>
{
    nav_query_context context;
    std::string reason;
    nav_query_filter filter;
    filter.agent_type = agent_type;
    const float length = math::length(direction);
    if(!(length > 0.0f) || !(max_distance > 0.0f) || !open_nav_query(world, filter, context, reason))
    {
        return hpp::nullopt;
    }
    const math::vec3 along = direction / length;
    const dtNavMeshParams& params = *context.mesh->getParams();
    const float side = params.tileWidth;
    // The tiles the ray crosses across x and z, nearest first: the first that it meets holds the nearest point.
    const float fx = (origin.x - params.orig[0]) / side;
    const float fz = (origin.z - params.orig[2]) / side;
    int x = int(std::floor(fx));
    int z = int(std::floor(fz));
    const int step_x = along.x > 0.0f ? 1 : -1;
    const int step_z = along.z > 0.0f ? 1 : -1;
    const float delta_x = along.x != 0.0f ? side / std::abs(along.x) : FLT_MAX;
    const float delta_z = along.z != 0.0f ? side / std::abs(along.z) : FLT_MAX;
    float next_x = along.x != 0.0f ? (along.x > 0.0f ? float(x + 1) - fx : fx - float(x)) * delta_x : FLT_MAX;
    float next_z = along.z != 0.0f ? (along.z > 0.0f ? float(z + 1) - fz : fz - float(z)) * delta_z : FLT_MAX;
    constexpr int max_layers = 8;
    const dtMeshTile* layers[max_layers];
    for(float entered = 0.0f; entered <= max_distance;)
    {
        std::pair<dtPolyRef, float> best{0, max_distance};
        math::vec3 normal{0.0f, 1.0f, 0.0f};
        const int count = context.mesh->getTilesAt(x, z, layers, max_layers);
        for(int i = 0; i < count; ++i)
        {
            math::vec3 tile_normal{0.0f, 1.0f, 0.0f};
            const auto hit = pick_nav_tile(*context.mesh, *layers[i], origin, along, best.second, tile_normal);
            if(hit.first != 0)
            {
                best = hit;
                normal = tile_normal;
            }
        }
        if(best.first != 0)
        {
            auto result = make_nav_hit(context, best.first, origin + along * best.second, best.second);
            result.normal = normal;
            return result;
        }
        entered = std::min(next_x, next_z);
        if(next_x < next_z)
        {
            x += step_x;
            next_x += delta_x;
        }
        else
        {
            z += step_z;
            next_z += delta_z;
        }
    }
    return hpp::nullopt;
}

auto get_nav_polygon_area(const nav_world& world, uint32_t agent_type, uint64_t polygon) -> uint8_t
{
    const dtNavMesh* mesh = world.get_navmesh(agent_type);
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    if(mesh == nullptr || dtStatusFailed(mesh->getTileAndPolyByRef(polygon, &tile, &poly)))
    {
        return nav_area::not_walkable;
    }
    const auto index = world.get_poly_index(agent_type);
    return index != nullptr ? index->get_area(polygon, poly->getArea()) : from_recast_area(poly->getArea());
}

// --- path requests ---------------------------------------------------------------------------------------------------

nav_path_request::nav_path_request(const math::vec3& from, const math::vec3& to, const nav_query_filter& filter)
    : from_(from)
    , to_(to)
    , filter_(filter)
{
}

auto nav_path_request::is_done() const -> bool
{
    return done_.load(std::memory_order_acquire);
}

auto nav_path_request::get_path() const -> const nav_path&
{
    return path_;
}

void nav_path_request::cancel()
{
    cancelled_.store(true, std::memory_order_relaxed);
}

auto nav_path_request::is_cancelled() const -> bool
{
    return cancelled_.load(std::memory_order_relaxed);
}

auto nav_path_request::get_agent_type() const -> uint32_t
{
    return filter_.agent_type;
}

void nav_path_request::answer(const nav_world& world)
{
    find_nav_path(world, from_, to_, filter_, path_);
    // Release: whoever sees done sees the path.
    done_.store(true, std::memory_order_release);
}

} // namespace unravel
