#include "nav_crowd.h"

#include <engine/navigation/nav_avoidance.h>
#include <engine/navigation/nav_links.h>
#include <engine/navigation/nav_query_detail.h>
#include <engine/navigation/nav_world.h>

#include <concurrency/parallel.h>

#include <engine/navigation/nav_hash.h>

#include <DetourCommon.h>
#include <DetourLocalBoundary.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <DetourPathCorridor.h>

#include <logging/logging.h>

#include <algorithm>
#include <limits>
#include <array>
#include <chrono>
#include <cmath>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace unravel
{

namespace
{
/// The polygons an agent's corridor holds; a longer path is walked in parts.
constexpr int crowd_corridor_size = 512;
/// The corners of its path an agent looks at ahead.
constexpr int crowd_max_corners = 4;
/// Below this many agents a phase runs on the calling thread: waking the workers costs more than the work.
constexpr size_t crowd_parallel_min_agents = 192;
/// The fewest searches a step runs on several threads: one search is work enough for a thread.
constexpr size_t crowd_parallel_min_searches = 2;
/// The neighbours an agent steers around.
constexpr int crowd_max_neighbours = 8;
/// How far ahead a neighbour counts for avoidance, in seconds, and a wall.
constexpr float crowd_neighbour_horizon = 1.5f;
constexpr float crowd_wall_horizon = 0.5f;
/// The farthest a neighbour or a wall is looked for, in metres.
constexpr float crowd_max_query_range = 8.0f;
/// The followers one target needs before they share one search.
constexpr size_t crowd_field_followers = 4;
/// The most polygons a shared search reaches, and how far past its farthest follower, in metres.
constexpr size_t crowd_field_max_polygons = 16384;
constexpr float crowd_field_margin = 8.0f;
/// How often a shared search is made again while its target stays on one polygon, in seconds.
constexpr float crowd_field_refresh = 0.25f;
/// The slots a shared search's table starts with: it doubles while it is half full.
constexpr size_t crowd_field_table_start = 2048;
/// The polygons of a follower's corridor taken from a shared search.
constexpr int crowd_field_corridor = 64;
/// How often an agent that follows alone searches again while its target stays near where it was searched.
constexpr float crowd_follow_search_interval = 1.0f;
/// How often a corridor's polygons are straightened, in seconds.
constexpr float crowd_topology_interval = 0.5f;
/// The polygons ahead a corridor checks when tiles change.
constexpr int crowd_valid_lookahead = 16;
/// Progress under this share of an agent's speed counts as none.
constexpr float crowd_stuck_speed_share = 0.1f;
/// Seconds without progress before an agent searches again, and before it is stuck.
constexpr float crowd_stuck_replan_seconds = 1.0f;
constexpr float crowd_stuck_seconds = 3.0f;
/// Links: the shortest time in the air of a jump or a drop, in seconds; the least height of a jump's arc, in metres;
/// and the fall of a drop, in metres per second per second.
constexpr float crowd_link_least_air_time = 0.35f;
constexpr float crowd_link_least_jump_height = 0.4f;
constexpr float crowd_link_gravity = 9.81f;
/// How close two agents count as touching, past their radii.
constexpr float crowd_contact_margin = 0.15f;
/// The area a follower takes in a pack, in squares of its width: agents that steer around each other leave room
/// between them.
constexpr float crowd_pack_looseness = 1.25f;
/// How much a follower walking around the pack leans in toward the target, against the pack's edge.
constexpr float crowd_around_lean = 0.35f;
/// How much longer than at full speed a follower takes to walk half way around the pack, through the others.
constexpr float crowd_around_slack = 1.5f;
/// A follower walking around the pack that makes almost no progress this long stops where it is.
constexpr float crowd_around_give_up_seconds = 2.0f;
/// How far, as a share of its reach, the pack's middle may lie from its target before it counts as lopsided.
constexpr float crowd_pack_lean_share = 0.15f;
/// Making way toward its next corner slower than this share of its speed, a follower against the pack is held up.
constexpr float crowd_held_up_share = 0.5f;
/// Agents far from every view step every this many frames.
constexpr uint64_t crowd_far_step = 4;
/// The share of an overlap a separation pass removes: under 1, so pushes from several sides do not overshoot.
constexpr float crowd_separation_relax = 0.5f;
constexpr int crowd_separation_passes = 2;

auto to_crowd_array(const math::vec3& value) -> std::array<float, 3>
{
    return {value.x, value.y, value.z};
}

auto get_crowd_flat(const math::vec3& value) -> math::vec2
{
    return {value.x, value.z};
}

auto get_crowd_flat_distance(const math::vec3& a, const math::vec3& b) -> float
{
    const float dx = a.x - b.x;
    const float dz = a.z - b.z;
    return std::sqrt(dx * dx + dz * dz);
}

/// What a metre of polygon @p ref costs @p filter, an overlay's area counted.
auto get_crowd_poly_cost(const dtNavMesh& mesh, const nav_internal::nav_engine_filter& filter, dtPolyRef ref) -> float
{
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    mesh.getTileAndPolyByRefUnsafe(ref, &tile, &poly);
    return filter.get_poly_cost(ref, *poly);
}

/// Gives @p link the traversal and id of the link of polygon @p link_ref.
void describe_crowd_link(const dtNavMesh& mesh, dtPolyRef link_ref, nav_agent_link& link)
{
    unsigned short flags = 0;
    mesh.getPolyFlags(link_ref, &flags);
    const dtOffMeshConnection* connection = mesh.getOffMeshConnectionByRef(link_ref);
    link.traversal = get_nav_link_traversal(flags);
    link.id = connection != nullptr ? connection->userId : 0;
}

/// How long crossing @p link takes at @p speed, by what the link asks of the agent; 0 for one crossed at once.
auto get_crowd_link_duration(const nav_agent_link& link, float speed) -> float
{
    const float across = get_crowd_flat_distance(link.start, link.end);
    const float fall = std::max(link.start.y - link.end.y, 0.0f);
    switch(link.traversal)
    {
        case nav_link_traversal::walk:
            return math::distance(link.start, link.end) / speed;
        case nav_link_traversal::jump:
            return std::max(across / speed, crowd_link_least_air_time);
        case nav_link_traversal::drop:
            return std::max({across / speed, std::sqrt(2.0f * fall / crowd_link_gravity), crowd_link_least_air_time});
        case nav_link_traversal::climb:
            return math::distance(link.start, link.end) / (speed * 0.5f);
        case nav_link_traversal::teleport:
        case nav_link_traversal::custom:
            break;
    }
    return 0.0f;
}

/// The key of neighbour grid cell (@p x, @p z): keys grow with z within a column and with x from column to column, so
/// a column's cells lie together in key order.
auto pack_crowd_grid_cell(int32_t x, int32_t z) -> uint64_t
{
    return (uint64_t(uint32_t(x) ^ 0x80000000u) << 32u) | uint64_t(uint32_t(z) ^ 0x80000000u);
}

/// How readily an agent gives way: 0 never, larger more.
auto get_crowd_give_way(const nav_agent_params& params, nav_agent_status status) -> float
{
    if(!params.can_be_pushed)
    {
        return 0.0f;
    }
    float give = 1.0f;
    switch(params.priority)
    {
        case nav_agent_priority::low:
            give = 2.0f;
            break;
        case nav_agent_priority::normal:
            give = 1.0f;
            break;
        case nav_agent_priority::high:
            give = 0.5f;
            break;
        case nav_agent_priority::highest:
            return 0.0f;
    }
    // An agent that stands still steps aside for one that walks.
    if(status == nav_agent_status::on_link)
    {
        // In the air or on a ladder: the others step aside.
        return 0.0f;
    }
    const bool is_standing = status == nav_agent_status::idle || status == nav_agent_status::arrived;
    return is_standing ? give * 2.0f : give;
}

/// The share of a change between two agents the first takes, from how readily each gives way.
auto get_crowd_share(float self, float other) -> float
{
    const float sum = self + other;
    return sum > 0.0f ? self / sum : 0.5f;
}

/// Whether polygon @p ref is a link's.
auto is_crowd_link_polygon(const dtNavMeshQuery& query, dtPolyRef ref) -> bool
{
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    query.getAttachedNavMesh()->getTileAndPolyByRefUnsafe(ref, &tile, &poly);
    return poly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION;
}

/// A content hash of what a filter keeps off and what it costs.
auto hash_crowd_filter(const nav_query_filter& filter) -> uint64_t
{
    const uint64_t hash = mix_nav_value(mix_nav_value(0, filter.agent_type), filter.excluded_areas);
    return mix_nav_hash(hash, filter.costs.data(), sizeof(float) * filter.costs.size());
}

/**
 * The line that takes an agent at @p flat out of @p obstacle through the edge nearest it, within a step: none when it
 * stands outside the outline.
 */
auto get_crowd_obstacle_exit(const math::vec2& flat, const nav_crowd_obstacle& obstacle, float radius, float step_time)
    -> hpp::optional<nav_velocity_line>
{
    const size_t count = obstacle.outline.size();
    float depth = std::numeric_limits<float>::max();
    math::vec2 normal(0.0f);
    for(size_t i = 0; i < count; ++i)
    {
        const math::vec2& a = obstacle.outline[i];
        const math::vec2 edge = obstacle.outline[(i + 1) % count] - a;
        const float length = math::length(edge);
        if(length <= 1e-6f)
        {
            continue;
        }
        // The outline runs counter-clockwise: its outside is on the right of each edge.
        const math::vec2 outward(edge.y / length, -edge.x / length);
        const float inside = -math::dot(flat - a, outward);
        if(inside < 0.0f)
        {
            return hpp::nullopt;
        }
        if(inside < depth)
        {
            depth = inside;
            normal = outward;
        }
    }
    if(depth == std::numeric_limits<float>::max())
    {
        return hpp::nullopt;
    }
    nav_velocity_line line;
    line.point = obstacle.velocity + normal * ((depth + radius) / std::max(step_time, 1e-3f));
    line.direction = math::vec2(normal.y, -normal.x);
    return line;
}

/**
 * @brief Appends the lines that keep an agent at @p position, as wide as @p radius and as tall as @p height, clear of
 * @p obstacles for the neighbours' horizon: a round obstacle as a neighbour that never gives way, an outline as walls
 * that move with it. Only those it could reach within the horizon at @p speed count.
 */
void add_crowd_obstacle_lines(const math::vec3& position,
                              const math::vec2& velocity,
                              const math::vec2& preferred,
                              float radius,
                              float height,
                              float speed,
                              float step_time,
                              hpp::span<const nav_crowd_obstacle> obstacles,
                              std::vector<nav_velocity_line>& lines)
{
    const math::vec2 flat(position.x, position.z);
    for(const auto& obstacle : obstacles)
    {
        if(position.y + height < obstacle.min_y || position.y > obstacle.max_y)
        {
            continue;
        }
        const math::vec2 offset = obstacle.middle - flat;
        // Within reach of either moving toward the other over the horizon.
        const float reach = radius + (speed + math::length(obstacle.velocity)) * crowd_neighbour_horizon;
        const float gap = reach + obstacle.radius;
        if(math::dot(offset, offset) > gap * gap)
        {
            continue;
        }
        if(obstacle.outline.size() < 3)
        {
            lines.push_back(make_nav_neighbour_line(offset,
                                                    velocity - obstacle.velocity,
                                                    radius + obstacle.radius,
                                                    crowd_neighbour_horizon,
                                                    step_time,
                                                    velocity,
                                                    1.0f));
            continue;
        }
        const size_t count = obstacle.outline.size();
        if(auto out = get_crowd_obstacle_exit(flat, obstacle, radius, step_time))
        {
            // Inside the outline no edge faces the agent: it leaves through the nearest one, and the obstacle with it.
            lines.push_back(*out);
            continue;
        }
        // The edges that face the agent, seen as it moves against the obstacle; the lines move back with it.
        for(size_t i = 0; i < count; ++i)
        {
            const math::vec2& a = obstacle.outline[i];
            const math::vec2& b = obstacle.outline[(i + 1) % count];
            const math::vec2 edge = b - a;
            const math::vec2 to_agent = flat - a;
            if(edge.x * to_agent.y - edge.y * to_agent.x >= 0.0f)
            {
                continue;
            }
            auto line = make_nav_wall_line(flat, a, b, radius, crowd_neighbour_horizon, preferred - obstacle.velocity);
            if(line)
            {
                line->point += obstacle.velocity;
                lines.push_back(*line);
            }
        }
    }
}

} // namespace

/// Why an agent stands off the mesh, as its reason says.
enum class crowd_off_mesh_cause : uint8_t
{
    none,
    /// Its mover left it farther than its radius from the mesh.
    far_from_mover,
    /// No mesh lies within its snap's reach.
    no_mesh_near,
};

/// One agent: its params, its state and the corridor of polygons it walks.
struct nav_crowd::agent
{
    bool alive = false;
    uint32_t generation = 0;
    nav_agent_params params;
    nav_agent_state state;
    std::unique_ptr<dtPathCorridor> corridor;
    std::unique_ptr<dtLocalBoundary> boundary;
    /// The filter set up for this step, over its agent type's tables.
    nav_internal::nav_engine_filter filter;

    /// The destination asked for, before it snaps onto the mesh.
    math::vec3 target{0.0f};
    bool is_following = false;
    float follow_stop = 0.0f;
    /// Where the target stood when it was last searched to, and how long ago.
    math::vec3 searched_target{0.0f};
    float search_age = 0.0f;
    /// A path search is due.
    bool needs_search = false;
    /// Its position must go onto the mesh: it was added, warped, or the mesh was made again.
    bool needs_snap = true;
    /// How far around its position the snap looks, across.
    float snap_reach = 0.0f;
    /// What its off-mesh reason was written for, and the distance it names: written again only when they change.
    crowd_off_mesh_cause off_mesh_cause = crowd_off_mesh_cause::none;
    float off_mesh_distance = 0.0f;
    /// The corridor ends short of the path's end: the path was longer than a corridor holds.
    bool corridor_partial = false;
    float topology_time = 0.0f;
    math::vec3 pending_push{0.0f};
    bool has_synced = false;
    math::vec3 synced{0.0f};

    std::array<float, crowd_max_corners * 3> corner_points{};
    std::array<unsigned char, crowd_max_corners> corner_flags{};
    std::array<dtPolyRef, crowd_max_corners> corner_polys{};
    int corner_count = 0;

    std::array<uint32_t, crowd_max_neighbours> neighbours{};
    int neighbour_count = 0;
    math::vec3 new_velocity{0.0f};
    math::vec3 separation{0.0f};

    /// The shared search it walks this step; UINT32_MAX for none.
    uint32_t field = UINT32_MAX;
    /// Whether it steps this frame, and for how long.
    bool steps = true;
    float step_time = 0.0f;
    /// Time gathered while far, to step with every fourth frame.
    float far_time = 0.0f;
    bool replanned_for_stuck = false;
    /// Where its last step left it: what it really moved since, its mover's doing included, is its progress.
    math::vec3 tracked{0.0f};
    bool has_tracked = false;
    /// How far it keeps from the mesh's edges: what its radius has beyond its agent type's, by which the mesh already
    /// keeps clear of walls.
    float wall_clearance = 0.0f;
    /// Its agent type's height: an obstacle wholly above it lets it pass.
    float height = 1.8f;
    /// Whether it had arrived when the step began: what the others read of it during the step.
    bool was_arrived = false;
    /// It arrived against a follower of the same target that had: it stays while the target stays.
    bool arrived_by_contact = false;
    /// How far from its target a follower stops against the pack: as far as the followers that arrived would reach if
    /// they stood round the target, and a body more. Beyond it, a follower walks around the pack to where it is thin,
    /// so the pack grows round its target in place of on the side the followers came from.
    float pack_reach = 0.0f;
    /// The middle of the followers of its target that had arrived: a follower walks around the pack away from it.
    math::vec3 pack_middle{0.0f};
    /// How long it has walked around the pack: after half way around at its distance, it stops where it is.
    float around_seconds = 0.0f;
    /// Where the target stood when it began to walk around the pack: a target that moves starts the walk over.
    math::vec3 around_target{0.0f};
    /// Where the target stood when it arrived.
    math::vec3 arrived_target{0.0f};

    /// On a link (state.link, which holds how long crossing takes): where it stood when it started, the seconds since,
    /// those it takes to reach the link's start, and whether a script completed a Custom link.
    math::vec3 link_from{0.0f};
    float link_elapsed = 0.0f;
    float link_approach = 0.0f;
    bool link_completed = false;
};

/// One polygon of a shared search: what reaching the target from it costs and the polygon to go to next.
struct crowd_field_entry
{
    float cost = 0.0f;
    dtPolyRef next = 0;
};

/**
 * @class crowd_field_table
 * @brief What a shared search found at each polygon it reached, by polygon: open addressing over arrays that keep their
 * memory from one search to the next, so a search made again allocates nothing.
 */
class crowd_field_table
{
public:
    /// Forgets every polygon; the memory stays.
    void clear()
    {
        std::fill(keys_.begin(), keys_.end(), dtPolyRef(0));
        size_ = 0;
    }

    auto size() const -> size_t
    {
        return size_;
    }

    /// What the search found at @p ref; null when it did not reach it.
    auto find(dtPolyRef ref) const -> const crowd_field_entry*
    {
        if(ref == 0 || keys_.empty())
        {
            return nullptr;
        }
        for(size_t slot = get_home(ref);; slot = (slot + 1) & get_mask())
        {
            if(keys_[slot] == ref)
            {
                return &values_[slot];
            }
            if(keys_[slot] == 0)
            {
                return nullptr;
            }
        }
    }

    /// The entry of @p ref, which gets @p entry when it had none, and whether it was added. The entry stays where it is
    /// until the next call.
    auto try_emplace(dtPolyRef ref, const crowd_field_entry& entry) -> std::pair<crowd_field_entry*, bool>
    {
        if((size_ + 1) * 2 > keys_.size())
        {
            grow();
        }
        size_t slot = get_home(ref);
        for(; keys_[slot] != 0; slot = (slot + 1) & get_mask())
        {
            if(keys_[slot] == ref)
            {
                return {&values_[slot], false};
            }
        }
        keys_[slot] = ref;
        values_[slot] = entry;
        ++size_;
        return {&values_[slot], true};
    }

private:
    auto get_mask() const -> size_t
    {
        return keys_.size() - 1;
    }

    /// Where @p ref is looked for first: its bits spread over the table.
    auto get_home(dtPolyRef ref) const -> size_t
    {
        return size_t((uint64_t(ref) * 0x9e3779b97f4a7c15ull) >> 32) & get_mask();
    }

    void grow()
    {
        const std::vector<dtPolyRef> keys = std::move(keys_);
        const std::vector<crowd_field_entry> values = std::move(values_);
        keys_.assign(std::max(keys.size() * 2, crowd_field_table_start), dtPolyRef(0));
        values_.resize(keys_.size());
        size_ = 0;
        for(size_t slot = 0; slot < keys.size(); ++slot)
        {
            if(keys[slot] != 0)
            {
                try_emplace(keys[slot], values[slot]);
            }
        }
    }

    /// By slot: the polygon there, 0 for none, and what the search found at it.
    std::vector<dtPolyRef> keys_;
    std::vector<crowd_field_entry> values_;
    size_t size_ = 0;
};

namespace
{

/// A polygon a search outward from a target reaches, and the point of it the search measures from.
struct crowd_field_node
{
    dtPolyRef ref = 0;
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    math::vec3 point{0.0f};
};

/// Vertex @p index of the polygon of @p node.
auto get_crowd_field_vertex(const crowd_field_node& node, size_t index) -> math::vec3
{
    return nav_internal::to_nav_vec(&node.tile->verts[size_t(node.poly->verts[index]) * 3]);
}

/**
 * @brief Searches outward from polygon @p target_ref, over the polygons within @p radius of @p target: what reaching
 * the target costs from each, and the polygon next on the way.
 *
 * Ground polygons reach their neighbours across shared edges. A link is stepped back across, from the polygon it leads
 * onto to the one it leaves from, so a way that drops or jumps toward the target holds the link's polygon between the
 * two.
 */
void search_crowd_field(const nav_internal::nav_query_context& context,
                        dtPolyRef target_ref,
                        const math::vec3& target,
                        float radius,
                        crowd_field_table& entries)
{
    const dtNavMesh& mesh = *context.mesh;
    const auto get_node = [&mesh](dtPolyRef ref)
    {
        crowd_field_node node;
        node.ref = ref;
        mesh.getTileAndPolyByRefUnsafe(ref, &node.tile, &node.poly);
        return node;
    };
    using queued = std::pair<float, dtPolyRef>;
    std::priority_queue<queued, std::vector<queued>, std::greater<queued>> open;
    // Reaches @p from on the way to @p to, which costs @p cost to reach the target from, by walking between their
    // points at what @p from costs.
    const auto reach = [&](const crowd_field_node& from, const crowd_field_node& to, float cost)
    {
        if(!context.filter.passFilter(from.ref, from.tile, from.poly) ||
           get_crowd_flat_distance(from.point, target) > radius)
        {
            return;
        }
        const auto a = to_crowd_array(from.point);
        const auto b = to_crowd_array(to.point);
        const float step = context.filter.getCost(a.data(),
                                                  b.data(),
                                                  0,
                                                  nullptr,
                                                  nullptr,
                                                  from.ref,
                                                  from.tile,
                                                  from.poly,
                                                  to.ref,
                                                  to.tile,
                                                  to.poly);
        const float reached = cost + step;
        const auto [known, added] = entries.try_emplace(from.ref, crowd_field_entry{reached, to.ref});
        if(added || reached < known->cost)
        {
            *known = {reached, to.ref};
            open.push({reached, from.ref});
        }
    };
    entries.try_emplace(target_ref, {0.0f, 0});
    open.push({0.0f, target_ref});
    while(!open.empty() && entries.size() < crowd_field_max_polygons)
    {
        const auto [cost, ref] = open.top();
        open.pop();
        const crowd_field_entry here = *entries.find(ref);
        if(cost > here.cost)
        {
            continue;
        }
        crowd_field_node node = get_node(ref);
        if(node.poly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
        {
            // The link leads onto the polygon next on the way: the way back leaves from the polygon at its other end.
            dtPolyRef ends[2] = {0, 0};
            for(unsigned int k = node.poly->firstLink; k != DT_NULL_LINK; k = node.tile->links[k].next)
            {
                const dtLink& end = node.tile->links[k];
                if(end.edge < 2)
                {
                    ends[end.edge] = end.ref;
                }
            }
            const size_t onto = ends[1] == here.next ? 1 : 0;
            if(ends[1 - onto] == 0 || ends[1 - onto] == here.next)
            {
                continue;
            }
            node.point = get_crowd_field_vertex(node, 1 - onto);
            crowd_field_node from = get_node(ends[1 - onto]);
            if(from.poly->getType() == DT_POLYTYPE_GROUND)
            {
                from.point = nav_internal::get_nav_polygon_center(*from.tile, *from.poly);
                reach(from, node, cost);
            }
            continue;
        }
        node.point = nav_internal::get_nav_polygon_center(*node.tile, *node.poly);
        for(unsigned int k = node.poly->firstLink; k != DT_NULL_LINK; k = node.tile->links[k].next)
        {
            const dtPolyRef next = node.tile->links[k].ref;
            if(next == 0)
            {
                continue;
            }
            crowd_field_node from = get_node(next);
            if(from.poly->getType() == DT_POLYTYPE_GROUND)
            {
                from.point = nav_internal::get_nav_polygon_center(*from.tile, *from.poly);
                reach(from, node, cost);
            }
        }
        // A polygon's own links name only those that leave from it: the index knows those that lead onto it. The crowd
        // made the index of its agent types before its steps.
        if(context.index == nullptr)
        {
            continue;
        }
        for(const nav_link_landing& landing : context.index->get_landings(ref))
        {
            crowd_field_node from = get_node(dtPolyRef(landing.link));
            from.point = get_crowd_field_vertex(from, landing.from_vertex);
            reach(from, node, cost);
        }
    }
}

} // namespace

/// A shared search: every polygon around a followed target, with the way to it.
struct nav_crowd::field
{
    uint64_t key = 0;
    uint64_t filter_hash = 0;
    nav_query_filter filter;
    math::vec3 target{0.0f};
    /// The target where the search was made from, before it snapped onto the mesh.
    math::vec3 built_target{0.0f};
    dtPolyRef target_ref = 0;
    math::vec3 target_position{0.0f};
    float radius = 0.0f;
    float age = 0.0f;
    uint64_t revision = ~0ull;
    bool used = false;
    bool needs_build = true;
    crowd_field_table entries;
};

nav_crowd::nav_crowd() = default;
nav_crowd::~nav_crowd() = default;

template<typename Fn>
void nav_crowd::for_each_index(size_t count, Fn&& fn)
{
    poolstl::for_each_par_if(parallel_ && count >= crowd_parallel_min_agents,
                             poolstl::iota_iter<size_t>(0),
                             poolstl::iota_iter<size_t>(count),
                             [&fn](size_t index)
                             {
                                 const nav_read_scope scope;
                                 fn(index);
                             });
}

template<typename Fn>
void nav_crowd::for_each_search(size_t count, Fn&& fn)
{
    poolstl::for_each_par_if(parallel_ && count >= crowd_parallel_min_searches,
                             poolstl::iota_iter<size_t>(0),
                             poolstl::iota_iter<size_t>(count),
                             [&fn](size_t index)
                             {
                                 const nav_read_scope scope;
                                 fn(index);
                             });
}

auto nav_crowd::find(nav_agent_id id) -> agent*
{
    if(id.index >= agents_.size())
    {
        return nullptr;
    }
    agent& item = agents_[id.index];
    return item.alive && item.generation == id.generation ? &item : nullptr;
}

auto nav_crowd::find(nav_agent_id id) const -> const agent*
{
    return const_cast<nav_crowd*>(this)->find(id);
}

auto nav_crowd::add(const math::vec3& position, const nav_agent_params& params, uint32_t group) -> nav_agent_id
{
    uint32_t index = 0;
    if(!free_.empty())
    {
        index = free_.back();
        free_.pop_back();
    }
    else
    {
        index = uint32_t(agents_.size());
        agents_.emplace_back();
    }
    agent& item = agents_[index];
    const uint32_t generation = item.generation + 1;
    item = agent{};
    item.alive = true;
    item.generation = generation;
    item.params = params;
    item.state.position = position;
    item.state.next_corner = position;
    item.state.destination = position;
    item.state.group = group;
    item.corridor = std::make_unique<dtPathCorridor>();
    item.corridor->init(crowd_corridor_size);
    item.boundary = std::make_unique<dtLocalBoundary>();
    item.needs_snap = true;
    item.snap_reach = std::max(params.radius * 2.0f, 1.0f);
    return {index, generation};
}

void nav_crowd::remove(nav_agent_id id)
{
    agent* item = find(id);
    if(item == nullptr)
    {
        return;
    }
    const uint32_t generation = item->generation;
    *item = agent{};
    item->generation = generation;
    free_.push_back(id.index);
}

void nav_crowd::clear()
{
    // Each slot keeps its generation, so an id from before is not valid again; the lowest slots are used first.
    free_.clear();
    for(size_t index = agents_.size(); index-- > 0;)
    {
        const uint32_t generation = agents_[index].generation;
        agents_[index] = agent{};
        agents_[index].generation = generation;
        free_.push_back(uint32_t(index));
    }
    fields_.clear();
    targets_.clear();
    indexes_.clear();
    indexes_before_.clear();
    grid_order_.clear();
    grid_ranges_.clear();
    stats_ = {};
}

auto nav_crowd::is_alive(nav_agent_id id) const -> bool
{
    return find(id) != nullptr;
}

auto nav_crowd::get_count() const -> size_t
{
    return agents_.size() - free_.size();
}

void nav_crowd::set_params(nav_agent_id id, const nav_agent_params& params)
{
    if(agent* item = find(id))
    {
        const bool type_changed = item->params.filter.agent_type != params.filter.agent_type;
        item->params = params;
        if(type_changed)
        {
            // Another type walks another mesh: its polygons mean nothing there.
            item->needs_snap = true;
            item->snap_reach = std::max(params.radius * 2.0f, 1.0f);
            item->needs_search = item->state.has_destination;
        }
    }
}

auto nav_crowd::get_params(nav_agent_id id) const -> const nav_agent_params*
{
    const agent* item = find(id);
    return item != nullptr ? &item->params : nullptr;
}

void nav_crowd::set_destination(nav_agent_id id, const math::vec3& target)
{
    if(agent* item = find(id))
    {
        item->target = target;
        item->is_following = false;
        item->state.follow_key = 0;
        begin_walk(*item);
    }
}

void nav_crowd::follow(nav_agent_id id, uint64_t key, float stop_distance)
{
    if(agent* item = find(id))
    {
        item->is_following = true;
        item->follow_stop = std::max(stop_distance, 0.0f);
        item->search_age = 0.0f;
        item->state.follow_key = key;
        begin_walk(*item);
    }
}

void nav_crowd::stop(nav_agent_id id)
{
    if(agent* item = find(id))
    {
        end_walk(*item);
        item->state.stuck_seconds = 0.0f;
        item->state.reason.clear();
        item->state.desired_velocity = math::vec3(0.0f);
        item->state.has_link_ahead = false;
        // One on a link crosses it first.
        if(item->state.status != nav_agent_status::off_mesh && !item->state.is_on_link())
        {
            item->state.status = nav_agent_status::idle;
        }
        ++item->state.walk;
    }
}

void nav_crowd::begin_walk(agent& item)
{
    item.state.has_destination = true;
    item.needs_search = true;
    item.replanned_for_stuck = false;
    item.state.stuck_seconds = 0.0f;
    item.state.reason.clear();
    item.state.has_link_ahead = false;
    if(!item.state.is_on_link())
    {
        item.state.status = nav_agent_status::waiting;
    }
    item.around_seconds = 0.0f;
    ++item.state.walk;
}

void nav_crowd::end_walk(agent& item)
{
    item.is_following = false;
    item.needs_search = false;
    item.state.follow_key = 0;
    item.state.has_destination = false;
    item.corner_count = 0;
    if(item.corridor->getPathCount() > 0)
    {
        item.corridor->reset(item.corridor->getFirstPoly(), item.corridor->getPos());
    }
}

auto nav_crowd::get_rest_status(const agent& item) -> nav_agent_status
{
    return item.state.has_destination ? nav_agent_status::waiting : nav_agent_status::idle;
}

void nav_crowd::warp(nav_agent_id id, const math::vec3& position)
{
    if(agent* item = find(id))
    {
        item->state.position = position;
        item->state.velocity = math::vec3(0.0f);
        item->state.has_link_ahead = false;
        if(item->state.is_on_link())
        {
            item->state.link = {};
            item->state.status = get_rest_status(*item);
        }
        item->needs_snap = true;
        item->snap_reach = NAV_REACH_DISTANCE;
        item->needs_search = item->state.has_destination;
        item->has_synced = false;
        item->has_tracked = false;
    }
}

void nav_crowd::push(nav_agent_id id, const math::vec3& displacement)
{
    if(agent* item = find(id))
    {
        item->pending_push += displacement;
    }
}

auto nav_crowd::complete_link(nav_agent_id id) -> bool
{
    agent* item = find(id);
    if(item == nullptr || !item->state.is_on_link() || item->state.link.traversal != nav_link_traversal::custom ||
       item->link_completed)
    {
        return false;
    }
    item->link_completed = true;
    return true;
}

void nav_crowd::sync_position(nav_agent_id id, const math::vec3& position)
{
    if(agent* item = find(id))
    {
        item->has_synced = true;
        item->synced = position;
    }
}

void nav_crowd::set_target(uint64_t key, const math::vec3& position)
{
    targets_[key] = position;
}

auto nav_crowd::get_followed_keys() const -> std::vector<uint64_t>
{
    std::vector<uint64_t> keys;
    std::unordered_set<uint64_t> seen;
    for(const agent& item : agents_)
    {
        if(item.alive && item.is_following && seen.insert(item.state.follow_key).second)
        {
            keys.push_back(item.state.follow_key);
        }
    }
    return keys;
}

auto nav_crowd::get_state(nav_agent_id id) const -> const nav_agent_state*
{
    const agent* item = find(id);
    return item != nullptr ? &item->state : nullptr;
}

void nav_crowd::get_corners(nav_agent_id id, std::vector<math::vec3>& out) const
{
    out.clear();
    const auto points = get_corner_points(id);
    for(size_t i = 0; i + 2 < points.size(); i += 3)
    {
        out.push_back(nav_internal::to_nav_vec(&points[i]));
    }
}

auto nav_crowd::get_corner_points(nav_agent_id id) const -> hpp::span<const float>
{
    const agent* item = find(id);
    if(item == nullptr)
    {
        return {};
    }
    return {item->corner_points.data(), size_t(item->corner_count) * 3};
}

void nav_crowd::get_neighbours(nav_agent_id id, std::vector<nav_agent_id>& out) const
{
    out.clear();
    if(const agent* item = find(id))
    {
        for(int i = 0; i < item->neighbour_count; ++i)
        {
            const uint32_t index = item->neighbours[size_t(i)];
            out.push_back({index, agents_[index].generation});
        }
    }
}

void nav_crowd::for_each(const std::function<void(nav_agent_id, const nav_agent_state&, const nav_agent_params&)>& fn) const
{
    for(uint32_t index = 0; index < uint32_t(agents_.size()); ++index)
    {
        const agent& item = agents_[index];
        if(item.alive)
        {
            fn({index, item.generation}, item.state, item.params);
        }
    }
}

auto nav_crowd::get_stats() const -> const nav_crowd_stats&
{
    return stats_;
}

void nav_crowd::set_parallel(bool parallel)
{
    parallel_ = parallel;
}

// --- the step --------------------------------------------------------------------------------------------------------

void nav_crowd::step(const nav_world& world, float dt, const nav_crowd_settings& settings)
{
    if(!(dt > 0.0f) || !world.is_own_thread())
    {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    stats_ = {};
    dt_ = dt;
    ++frame_;
    const uint64_t epoch = world.get_mesh_epoch();
    if(epoch != epoch_)
    {
        // The meshes were made again: every polygon an agent knew is gone.
        epoch_ = epoch;
        fields_.clear();
        for(agent& item : agents_)
        {
            if(item.alive)
            {
                item.needs_snap = true;
                item.snap_reach = std::max(item.snap_reach, item.params.radius * 2.0f);
                item.needs_search = item.state.has_destination;
            }
        }
    }
    const uint64_t revision = world.get_revision();
    const bool tiles_changed = revision != revision_;
    revision_ = revision;

    prepare(world, dt, settings);
    place(world, tiles_changed);
    build_fields(world);
    search_paths(world, settings);
    cross_links();
    steer(world);
    find_neighbours(world);
    avoid(settings);
    move(world);
    separate(world);
    track_progress();

    targets_.clear();
    indexes_before_ = std::move(indexes_);
    indexes_.clear();
    stats_.agents = get_count();
    stats_.microseconds = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
}

void nav_crowd::prepare(const nav_world& world, float dt, const nav_crowd_settings& settings)
{
    // The tables are made here, on the world's own thread, before the loops read them.
    const size_t type_count = world.get_agent_types().size();
    indexes_.assign(type_count, nullptr);
    struct pack_count
    {
        uint32_t arrived = 0;
        math::vec3 arrived_sum{0.0f};
    };
    std::unordered_map<uint64_t, pack_count> packs;
    for(const agent& item : agents_)
    {
        if(item.alive && item.is_following)
        {
            auto& pack = packs[item.state.follow_key];
            if(item.state.status == nav_agent_status::arrived)
            {
                ++pack.arrived;
                pack.arrived_sum += item.state.position;
            }
        }
    }
    for(agent& item : agents_)
    {
        if(!item.alive)
        {
            continue;
        }
        const uint32_t type = item.params.filter.agent_type;
        const nav_agent_type* agent_type = type < type_count ? &world.get_agent_types()[type] : nullptr;
        if(agent_type != nullptr && !indexes_[type])
        {
            indexes_[type] = world.get_poly_index(type);
        }
        const float type_radius = agent_type != nullptr ? agent_type->radius : item.params.radius;
        item.wall_clearance = std::max(item.params.radius - type_radius, 0.0f);
        item.height = agent_type != nullptr ? agent_type->height : 1.8f;
        item.was_arrived = item.state.status == nav_agent_status::arrived;
        if(item.is_following)
        {
            const float body = 2.0f * item.params.radius;
            const pack_count& pack = packs[item.state.follow_key];
            const float pack_area = float(pack.arrived) * body * body * crowd_pack_looseness;
            item.pack_reach = item.follow_stop + std::sqrt(pack_area / math::pi<float>()) + body;
            item.pack_middle = pack.arrived > 0 ? pack.arrived_sum / float(pack.arrived) : item.target;
        }

        // Far agents step every fourth frame with the time gathered; which frame is spread by index.
        const float detail = settings.detail_distance;
        const bool is_far = detail > 0.0f && !settings.views.empty() &&
                            std::all_of(settings.views.begin(),
                                        settings.views.end(),
                                        [&](const math::vec3& view)
                                        {
                                            return get_crowd_flat_distance(view, item.state.position) > detail;
                                        });
        item.state.is_far = is_far;
        item.far_time += dt;
        const uint64_t index = uint64_t(&item - agents_.data());
        item.steps = !is_far || (frame_ + index) % crowd_far_step == 0;
        item.step_time = item.steps ? item.far_time : 0.0f;
        if(item.steps)
        {
            item.far_time = 0.0f;
            ++stats_.stepped;
        }

        // A followed target not given this step is gone.
        if(item.is_following)
        {
            const auto found = targets_.find(item.state.follow_key);
            if(found == targets_.end())
            {
                end_walk(item);
                item.state.reason = "The target it followed is gone.";
                // One on a link crosses it first.
                if(!item.state.is_on_link())
                {
                    item.state.status = nav_agent_status::idle;
                }
            }
            else
            {
                item.target = found->second;
                item.search_age += dt;
            }
        }
    }
}

void nav_crowd::place(const nav_world& world, bool tiles_changed)
{
    // An agent off the mesh stays there for frames: its reason is written when what it says changes.
    const auto set_off_mesh = [](agent& item, crowd_off_mesh_cause cause, float distance)
    {
        const bool is_written = item.state.status == nav_agent_status::off_mesh && item.off_mesh_cause == cause &&
                                item.off_mesh_distance == distance && !item.state.reason.empty();
        item.state.status = nav_agent_status::off_mesh;
        if(is_written)
        {
            return;
        }
        item.off_mesh_cause = cause;
        item.off_mesh_distance = distance;
        item.state.reason = cause == crowd_off_mesh_cause::far_from_mover
                                ? fmt::format("The agent is more than its radius of {:.2g} m from the navigation mesh.",
                                              distance)
                                : fmt::format("The agent is not on the navigation mesh: none is within {:.2g} m of it.",
                                              distance);
    };
    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       if(!item.alive)
                       {
                           return;
                       }
                       // The filter of the step, over the index prepare made.
                       const uint32_t type = item.params.filter.agent_type;
                       item.filter.setup(world, item.params.filter, type < indexes_.size() ? indexes_[type].get() : nullptr);
                       if(item.state.is_on_link())
                       {
                           // The link moves it: what its mover or a push says waits until it lands.
                           item.has_synced = false;
                           item.pending_push = math::vec3(0.0f);
                           return;
                       }
                       dtNavMeshQuery* query = nav_internal::get_thread_query(world, item.params.filter.agent_type);
                       const dtNavMesh* mesh = world.get_navmesh(item.params.filter.agent_type);
                       if(query == nullptr || mesh == nullptr)
                       {
                           item.state.status = nav_agent_status::off_mesh;
                           item.state.reason = "The agent's agent type has no navigation mesh.";
                           item.off_mesh_cause = crowd_off_mesh_cause::none;
                           return;
                       }
                       // A corridor whose first polygon went with its tile starts again from the mesh.
                       if(!item.needs_snap && tiles_changed && !mesh->isValidPolyRef(item.corridor->getFirstPoly()))
                       {
                           item.needs_snap = true;
                           item.snap_reach = std::max(item.params.radius * 2.0f, 1.0f);
                       }
                       if(item.has_synced)
                       {
                           // Its mover left it here: the walk goes on from there, if that is near the mesh.
                           item.has_synced = false;
                           if(!item.needs_snap)
                           {
                               slide_to(item, item.synced, *query);
                           }
                           if(item.needs_snap ||
                              get_crowd_flat_distance(item.state.position, item.synced) > item.params.radius)
                           {
                               if(!snap_onto_mesh(item, *query, item.synced, item.params.radius) ||
                                  get_crowd_flat_distance(item.state.position, item.synced) > item.params.radius)
                               {
                                   item.needs_snap = true;
                                   item.state.position = item.synced;
                                   set_off_mesh(item, crowd_off_mesh_cause::far_from_mover, item.params.radius);
                                   return;
                               }
                               land_on_mesh(item);
                           }
                       }
                       if(item.needs_snap)
                       {
                           if(!snap_onto_mesh(item, *query, item.state.position, item.snap_reach))
                           {
                               set_off_mesh(item, crowd_off_mesh_cause::no_mesh_near, item.snap_reach);
                               return;
                           }
                           land_on_mesh(item);
                           item.snap_reach = std::max(item.params.radius * 2.0f, 1.0f);
                       }
                       if(math::length2(item.pending_push) > 0.0f)
                       {
                           slide_to(item, item.state.position + item.pending_push, *query);
                           item.pending_push = math::vec3(0.0f);
                       }
                       // Tiles under the corridor changed: a broken corridor searches again.
                       if(tiles_changed && item.state.has_destination && !item.needs_search &&
                          !item.corridor->isValid(crowd_valid_lookahead, query, &item.filter))
                       {
                           item.corridor->trimInvalidPath(item.corridor->getFirstPoly(),
                                                          item.corridor->getPos(),
                                                          query,
                                                          &item.filter);
                           item.needs_search = true;
                       }
                       // An area overlay came onto its way: a polygon of its corridor that costs more now, or is kept
                       // off, sends it to search again. A follower of a shared search takes the next one.
                       const nav_poly_index* before = get_tables_before(item.params.filter.agent_type);
                       if(before != nullptr && item.state.has_destination && !item.needs_search && item.field == UINT32_MAX &&
                          is_way_costlier(item, *mesh, *before))
                       {
                           item.needs_search = true;
                       }
                       // One that follows alone searches again when the target moved off its path's end, or a while
                       // after its search failed.
                       if(item.is_following && !item.needs_search)
                       {
                           const float moved = get_crowd_flat_distance(item.target, item.searched_target);
                           const float away = get_crowd_flat_distance(item.target, item.state.position);
                           const bool is_due = item.search_age >= crowd_follow_search_interval;
                           if(is_due && (item.state.status == nav_agent_status::failed ||
                                         moved > std::max(item.params.radius, away * 0.1f)))
                           {
                               item.needs_search = true;
                           }
                           else if(item.corridor->getPathCount() > 0 && item.state.status != nav_agent_status::failed)
                           {
                               const auto target = to_crowd_array(item.target);
                               item.corridor->moveTargetPosition(target.data(), query, &item.filter);
                           }
                       }
                   });
}

auto nav_crowd::snap_onto_mesh(agent& item, dtNavMeshQuery& query, const math::vec3& point, float reach) -> bool
{
    const float extents[3] = {reach, std::max(reach, item.height), reach};
    const auto center = to_crowd_array(point);
    float nearest[3] = {point.x, point.y, point.z};
    dtPolyRef ref = 0;
    if(dtStatusFailed(query.findNearestPoly(center.data(), extents, &item.filter, &ref, nearest)) || ref == 0)
    {
        return false;
    }
    item.corridor->reset(ref, nearest);
    item.boundary->reset();
    item.state.position = nav_internal::to_nav_vec(nearest);
    return true;
}

void nav_crowd::land_on_mesh(agent& item)
{
    item.needs_snap = false;
    item.needs_search = item.state.has_destination;
    if(item.state.status == nav_agent_status::off_mesh)
    {
        item.state.reason.clear();
        item.state.status = get_rest_status(item);
    }
}

void nav_crowd::slide_to(agent& item, const math::vec3& point, dtNavMeshQuery& query)
{
    const auto target = to_crowd_array(point);
    item.corridor->movePosition(target.data(), &query, &item.filter);
    item.state.position = nav_internal::to_nav_vec(item.corridor->getPos());
}

auto nav_crowd::moves_this_step(const agent& item) -> bool
{
    return item.alive && item.steps && !item.needs_snap && !item.state.is_on_link() &&
           item.state.status != nav_agent_status::off_mesh;
}

void nav_crowd::build_fields(const nav_world& world)
{
    // The followers of each target, by agent type and filter: four or more share one search.
    for(auto& item : fields_)
    {
        item.used = false;
    }
    std::vector<uint32_t> follower_counts(fields_.size(), 0);
    std::vector<float> follower_reach(fields_.size(), 0.0f);
    for(agent& item : agents_)
    {
        item.field = UINT32_MAX;
        if(!item.alive || !item.is_following || item.needs_snap)
        {
            continue;
        }
        const uint64_t hash = hash_crowd_filter(item.params.filter);
        auto found = std::find_if(fields_.begin(),
                                  fields_.end(),
                                  [&](const field& candidate)
                                  {
                                      return candidate.key == item.state.follow_key && candidate.filter_hash == hash;
                                  });
        if(found == fields_.end())
        {
            field made;
            made.key = item.state.follow_key;
            made.filter_hash = hash;
            made.filter = item.params.filter;
            fields_.push_back(std::move(made));
            follower_counts.push_back(0);
            follower_reach.push_back(0.0f);
            found = fields_.end() - 1;
        }
        const size_t slot = size_t(found - fields_.begin());
        item.field = uint32_t(slot);
        ++follower_counts[slot];
        follower_reach[slot] = std::max(follower_reach[slot], get_crowd_flat_distance(item.state.position, item.target));
        found->target = item.target;
    }
    std::vector<uint32_t> to_build;
    for(size_t slot = 0; slot < fields_.size(); ++slot)
    {
        field& item = fields_[slot];
        item.used = follower_counts[slot] >= crowd_field_followers;
        if(!item.used)
        {
            continue;
        }
        item.age += dt_;
        // Made again when tiles changed, the target moved, it aged, or a follower nears its edge.
        const float reach = follower_reach[slot];
        item.needs_build = item.needs_build || item.revision != revision_ ||
                           reach + crowd_field_margin * 0.5f > item.radius ||
                           get_crowd_flat_distance(item.target, item.built_target) > 0.25f ||
                           item.age >= crowd_field_refresh;
        if(item.needs_build)
        {
            item.radius = reach + crowd_field_margin;
            item.built_target = item.target;
            to_build.push_back(uint32_t(slot));
        }
    }
    // Fields followed by too few agents are dropped, and their agents search alone.
    for(agent& item : agents_)
    {
        if(item.field != UINT32_MAX && !fields_[item.field].used)
        {
            item.field = UINT32_MAX;
        }
    }
    for_each_search(to_build.size(),
                   [&](size_t index)
                   {
                       field& item = fields_[to_build[index]];
                       item.needs_build = false;
                       item.age = 0.0f;
                       item.revision = revision_;
                       item.entries.clear();
                       nav_internal::nav_query_context context;
                       std::string reason;
                       if(!nav_internal::open_nav_query(world, item.filter, context, reason))
                       {
                           return;
                       }
                       const nav_internal::nav_snap target = nav_internal::snap_to_nav(context, item.target, NAV_REACH_DISTANCE);
                       item.target_ref = target.ref;
                       item.target_position = target.ref != 0 ? target.position : item.target;
                       if(target.ref == 0)
                       {
                           return;
                       }
                       search_crowd_field(context, target.ref, item.target_position, item.radius, item.entries);
                   });
    // Fields no longer used are dropped; the agents' field indices move with the ones kept.
    std::vector<uint32_t> kept_slot(fields_.size(), UINT32_MAX);
    uint32_t kept = 0;
    for(size_t slot = 0; slot < fields_.size(); ++slot)
    {
        if(fields_[slot].used)
        {
            kept_slot[slot] = kept++;
        }
    }
    stats_.fields = kept;
    fields_.erase(std::remove_if(fields_.begin(),
                                 fields_.end(),
                                 [](const field& item)
                                 {
                                     return !item.used;
                                 }),
                  fields_.end());
    for(agent& item : agents_)
    {
        if(item.field != UINT32_MAX)
        {
            item.field = kept_slot[item.field];
        }
    }
}

auto nav_crowd::walks_field(const agent& item) const -> bool
{
    return item.field != UINT32_MAX && fields_[item.field].entries.find(item.corridor->getFirstPoly()) != nullptr;
}

auto nav_crowd::wants_own_search(const agent& item) const -> bool
{
    return item.alive && item.needs_search && !item.needs_snap && !item.state.is_on_link() && !walks_field(item);
}

void nav_crowd::search_paths(const nav_world& world, const nav_crowd_settings& settings)
{
    // Agents of the highest priority search at once; the others take turns, a budget a step. A follower inside a shared
    // search needs none of its own.
    std::vector<uint32_t> chosen;
    size_t waiting = 0;
    for(uint32_t index = 0; index < uint32_t(agents_.size()); ++index)
    {
        const agent& item = agents_[index];
        if(wants_own_search(item) && item.params.priority == nav_agent_priority::highest)
        {
            chosen.push_back(index);
        }
    }
    const size_t count = agents_.size();
    size_t budget = settings.path_searches;
    uint32_t last = search_cursor_;
    for(size_t step = 0; step < count; ++step)
    {
        const uint32_t index = uint32_t((search_cursor_ + step) % count);
        const agent& item = agents_[index];
        if(!wants_own_search(item) || item.params.priority == nav_agent_priority::highest)
        {
            continue;
        }
        if(budget == 0)
        {
            ++waiting;
            continue;
        }
        --budget;
        chosen.push_back(index);
        last = index;
    }
    if(count > 0)
    {
        search_cursor_ = uint32_t((last + 1) % count);
    }
    stats_.searches = chosen.size();
    stats_.waiting = waiting;
    for_each_search(chosen.size(),
                   [&](size_t slot)
                   {
                       agent& item = agents_[chosen[slot]];
                       item.needs_search = false;
                       item.search_age = 0.0f;
                       item.searched_target = item.target;
                       nav_internal::nav_query_context context;
                       // Each worker's path keeps its lists from one search to the next.
                       thread_local nav_path path;
                       path.reset();
                       if(!nav_internal::open_nav_query(world, item.params.filter, context, path.reason))
                       {
                           item.state.status = nav_agent_status::failed;
                           item.state.path_status = nav_path_status::failed;
                           item.state.reason = path.reason;
                           return;
                       }
                       nav_internal::nav_snap start;
                       start.ref = item.corridor->getFirstPoly();
                       start.position = nav_internal::to_nav_vec(item.corridor->getPos());
                       start.is_on_mesh = true;
                       nav_internal::search_nav_path_from(context,
                                                          start,
                                                          start.position,
                                                          item.target,
                                                          path,
                                                          nav_internal::nav_path_detail::corridor);
                       item.state.path_status = path.status;
                       item.state.reason = path.reason;
                       if(path.status == nav_path_status::failed || path.polygons.empty() || path.corners.empty())
                       {
                           item.state.status = nav_agent_status::failed;
                           item.state.path_status = nav_path_status::failed;
                           item.corner_count = 0;
                           item.corridor->reset(item.corridor->getFirstPoly(), item.corridor->getPos());
                           if(!item.is_following)
                           {
                               item.state.has_destination = false;
                           }
                           return;
                       }
                       math::vec3 end = path.corners.back();
                       int polygon_count = int(path.polygons.size());
                       item.corridor_partial = polygon_count >= crowd_corridor_size;
                       if(item.corridor_partial)
                       {
                           // A path longer than a corridor holds is walked in parts: its first part ends at the point
                           // of its last polygon nearest the end.
                           polygon_count = crowd_corridor_size - 1;
                           const auto wanted = to_crowd_array(end);
                           float nearest[3] = {end.x, end.y, end.z};
                           context.query->closestPointOnPoly(path.polygons[size_t(polygon_count) - 1],
                                                             wanted.data(),
                                                             nearest,
                                                             nullptr);
                           end = nav_internal::to_nav_vec(nearest);
                       }
                       const auto end_point = to_crowd_array(end);
                       item.corridor->setCorridor(end_point.data(), path.polygons.data(), polygon_count);
                       item.state.destination = path.corners.back();
                       if(item.state.status == nav_agent_status::waiting || item.state.status == nav_agent_status::failed ||
                          item.state.status == nav_agent_status::idle)
                       {
                           item.state.status = nav_agent_status::moving;
                       }
                   });
}

void nav_crowd::steer(const nav_world& world)
{
    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       item.state.desired_velocity = math::vec3(0.0f);
                       if(item.steps)
                       {
                           item.state.has_link_ahead = false;
                       }
                       if(!item.alive || !item.steps || item.needs_snap || item.state.is_on_link())
                       {
                           return;
                       }
                       dtNavMeshQuery* query = nav_internal::get_thread_query(world, item.params.filter.agent_type);
                       if(query == nullptr)
                       {
                           return;
                       }
                       if(item.field != UINT32_MAX && item.state.has_destination)
                       {
                           take_field_corridor(item, *query);
                       }
                       if(!has_walk(item))
                       {
                           item.corner_count = 0;
                           item.state.next_corner = item.state.position;
                           item.state.remaining_distance = 0.0f;
                           return;
                       }
                       find_next_corners(item, *query);
                       if(starts_link(item, *query))
                       {
                           return;
                       }
                       const walk_goal goal = measure_walk(item);
                       if(stays_arrived(item, goal) || settles_at_goal(item, goal, index))
                       {
                           return;
                       }
                       find_link_ahead(item, *query->getAttachedNavMesh());
                       item.state.desired_velocity = get_corner_velocity(item, goal);
                       if(item.state.status != nav_agent_status::stuck)
                       {
                           item.state.status = nav_agent_status::moving;
                       }
                   });
}

void nav_crowd::cross_links()
{
    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       if(!item.alive || !item.state.is_on_link() || !item.steps)
                       {
                           return;
                       }
                       nav_agent_link& link = item.state.link;
                       const math::vec3 before = item.state.position;
                       item.link_elapsed += item.step_time;
                       bool lands = false;
                       if(item.link_elapsed < item.link_approach)
                       {
                           item.state.position =
                               math::mix(item.link_from, link.start, item.link_elapsed / item.link_approach);
                           link.phase = nav_link_phase::approaching;
                       }
                       else if(link.traversal == nav_link_traversal::custom && !item.link_completed)
                       {
                           item.state.position = link.start;
                           item.link_elapsed = item.link_approach;
                           link.phase = nav_link_phase::waiting;
                       }
                       else
                       {
                           const float t = link.duration > 0.0f
                                               ? (item.link_elapsed - item.link_approach) / link.duration
                                               : 1.0f;
                           lands = t >= 1.0f;
                           item.state.position = lands ? link.end : get_link_point(item, t);
                           link.phase = nav_link_phase::crossing;
                           link.progress = std::min(t, 1.0f);
                       }
                       // A link crossed at once (a teleport, a custom link its script completed) carries no speed to
                       // where it lands: the agent stands there and walks on from rest.
                       const bool is_instant = lands && link.duration <= 0.0f;
                       math::vec3 moved = is_instant ? math::vec3(0.0f)
                                                     : (item.state.position - before) / std::max(item.step_time, 1e-4f);
                       moved.y = 0.0f;
                       item.state.velocity = moved;
                       if(lands)
                       {
                           // On the mesh past the link: the corridor went on from its end when the link started.
                           link = {};
                           item.corner_count = 0;
                           item.has_tracked = false;
                           item.state.status = !item.state.has_destination  ? nav_agent_status::idle
                                               : item.needs_search ? nav_agent_status::waiting
                                                                   : nav_agent_status::moving;
                       }
                   });
}

auto nav_crowd::get_corner_link(const agent& item) -> hpp::optional<size_t>
{
    // The straight path ends at the start of the first link along the corridor.
    if(item.corner_count == 0)
    {
        return hpp::nullopt;
    }
    const size_t last = size_t(item.corner_count - 1);
    if((item.corner_flags[last] & DT_STRAIGHTPATH_OFFMESH_CONNECTION) == 0)
    {
        return hpp::nullopt;
    }
    return last;
}

auto nav_crowd::starts_link(agent& item, dtNavMeshQuery& query) -> bool
{
    const auto corner_link = get_corner_link(item);
    if(!corner_link)
    {
        return false;
    }
    const size_t last = *corner_link;
    const math::vec3 corner = nav_internal::to_nav_vec(&item.corner_points[last * 3]);
    const float speed = std::max(item.params.speed, 0.1f);
    const float trigger = item.params.radius * 1.5f + speed * item.step_time;
    if(get_crowd_flat_distance(item.state.position, corner) > trigger)
    {
        return false;
    }
    const dtPolyRef link_ref = item.corner_polys[last];
    dtPolyRef ends[2] = {0, 0};
    float start[3] = {0.0f, 0.0f, 0.0f};
    float end[3] = {0.0f, 0.0f, 0.0f};
    if(!item.corridor->moveOverOffmeshConnection(link_ref, ends, start, end, &query))
    {
        // The corridor does not lead onto the link from here: a search of its own finds the way again.
        item.needs_search = item.state.has_destination;
        return false;
    }
    nav_agent_link& link = item.state.link;
    link.start = nav_internal::to_nav_vec(start);
    link.end = nav_internal::to_nav_vec(end);
    describe_crowd_link(*query.getAttachedNavMesh(), link_ref, link);
    link.phase = nav_link_phase::approaching;
    link.progress = 0.0f;
    item.link_completed = false;
    item.link_from = item.state.position;
    item.link_elapsed = 0.0f;
    item.link_approach = get_crowd_flat_distance(item.state.position, link.start) / speed;
    link.duration = get_crowd_link_duration(link, speed);
    item.state.status = nav_agent_status::on_link;
    item.state.desired_velocity = math::vec3(0.0f);
    item.state.next_corner = link.start;
    item.corner_count = 0;
    return true;
}

void nav_crowd::find_link_ahead(agent& item, const dtNavMesh& mesh)
{
    const auto corner_link = get_corner_link(item);
    if(!corner_link)
    {
        return;
    }
    const size_t last = *corner_link;
    const dtPolyRef link_ref = item.corner_polys[last];
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    if(dtStatusFailed(mesh.getTileAndPolyByRef(link_ref, &tile, &poly)) ||
       poly->getType() != DT_POLYTYPE_OFFMESH_CONNECTION)
    {
        return;
    }
    // The corner is the link's start; its polygon's other point is where it lands.
    const math::vec3 start = nav_internal::to_nav_vec(&item.corner_points[last * 3]);
    const math::vec3 first = nav_internal::to_nav_vec(&tile->verts[size_t(poly->verts[0]) * 3]);
    const math::vec3 second = nav_internal::to_nav_vec(&tile->verts[size_t(poly->verts[1]) * 3]);
    nav_agent_link& ahead = item.state.link_ahead;
    ahead = {};
    ahead.start = start;
    ahead.end = math::distance2(start, first) <= math::distance2(start, second) ? second : first;
    describe_crowd_link(mesh, link_ref, ahead);
    float distance = 0.0f;
    math::vec3 from = item.state.position;
    for(size_t corner = 0; corner <= last; ++corner)
    {
        const math::vec3 point = nav_internal::to_nav_vec(&item.corner_points[corner * 3]);
        distance += math::distance(from, point);
        from = point;
    }
    item.state.link_ahead_distance = distance;
    item.state.has_link_ahead = true;
}

auto nav_crowd::get_link_point(const agent& item, float t) -> math::vec3
{
    const nav_agent_link& link = item.state.link;
    const math::vec3 straight = math::mix(link.start, link.end, t);
    switch(link.traversal)
    {
        case nav_link_traversal::jump:
        {
            // An arc over the gap, higher for a longer jump.
            const float apex = std::max(crowd_link_least_jump_height, get_crowd_flat_distance(link.start, link.end) * 0.25f);
            return straight + math::vec3(0.0f, 4.0f * apex * t * (1.0f - t), 0.0f);
        }
        case nav_link_traversal::drop:
        {
            // Off the edge in the first half, falling faster the longer it falls.
            const math::vec3 across = math::mix(link.start, link.end, std::min(t * 2.0f, 1.0f));
            return math::vec3(across.x, link.start.y + (link.end.y - link.start.y) * t * t, across.z);
        }
        default:
            return straight;
    }
}

void nav_crowd::take_field_corridor(agent& item, dtNavMeshQuery& query) const
{
    // A few steps from polygon to polygon toward the target, as the shared search found them.
    const field& shared = fields_[item.field];
    std::array<dtPolyRef, crowd_field_corridor> polygons{};
    int count = 0;
    dtPolyRef ref = item.corridor->getFirstPoly();
    const crowd_field_entry* entry = shared.entries.find(ref);
    if(entry == nullptr)
    {
        if(item.state.status == nav_agent_status::waiting)
        {
            // Outside the shared search: a search of its own, at the next step.
            item.needs_search = true;
        }
        return;
    }
    polygons[size_t(count++)] = ref;
    while(count < crowd_field_corridor && entry->next != 0)
    {
        ref = entry->next;
        polygons[size_t(count++)] = ref;
        entry = shared.entries.find(ref);
        if(entry == nullptr)
        {
            break;
        }
    }
    // A corridor leads onto a link only with the polygon it lands on: one cut at the link ends before it.
    if(count > 1 && is_crowd_link_polygon(query, ref))
    {
        --count;
        ref = polygons[size_t(count - 1)];
    }
    math::vec3 end = shared.target_position;
    if(ref != shared.target_ref)
    {
        const auto wanted = to_crowd_array(shared.target_position);
        float nearest[3] = {end.x, end.y, end.z};
        query.closestPointOnPoly(ref, wanted.data(), nearest, nullptr);
        end = nav_internal::to_nav_vec(nearest);
    }
    const auto end_point = to_crowd_array(end);
    item.corridor->setCorridor(end_point.data(), polygons.data(), count);
    item.corridor_partial = ref != shared.target_ref;
    item.state.destination = shared.target_position;
    item.state.path_status = nav_path_status::complete;
    item.state.reason.clear();
    if(item.state.status == nav_agent_status::waiting)
    {
        item.state.status = nav_agent_status::moving;
    }
    item.needs_search = false;
}

auto nav_crowd::has_walk(const agent& item) -> bool
{
    return item.state.has_destination && item.corridor->getPathCount() > 0 && item.state.status != nav_agent_status::failed &&
           item.state.status != nav_agent_status::waiting;
}

void nav_crowd::find_next_corners(agent& item, dtNavMeshQuery& query)
{
    // Straighten the corridor now and then: a search's polygons are not always the shortest way.
    item.topology_time += item.step_time;
    if(item.topology_time >= crowd_topology_interval && item.field == UINT32_MAX)
    {
        item.topology_time = 0.0f;
        item.corridor->optimizePathTopology(&query, &item.filter);
    }
    item.corner_count = item.corridor->findCorners(item.corner_points.data(),
                                                   item.corner_flags.data(),
                                                   item.corner_polys.data(),
                                                   crowd_max_corners,
                                                   &query,
                                                   &item.filter);
    if(item.corner_count > 0)
    {
        const int ahead = std::min(1, item.corner_count - 1);
        shortcut_corridor(item, &item.corner_points[size_t(ahead) * 3], query);
    }
}

void nav_crowd::shortcut_corridor(agent& item, const float* next, dtNavMeshQuery& query)
{
    // A ray finds ground walkable whatever a metre of it costs: the shortcut keeps to the polygons before the first
    // that costs more than the one the agent stands on, so it never cuts across an area the search went round.
    const float* position = item.corridor->getPos();
    const float distance = dtVdist2D(position, next);
    if(distance < 0.01f)
    {
        return;
    }
    // A little past the corner, as far as the range reaches: open ground in tiled meshes straightens better.
    const float range = item.params.radius * 30.0f;
    float delta[3];
    float goal[3];
    dtVsub(delta, next, position);
    dtVmad(goal, position, delta, range / std::min(distance + 0.01f, range));
    std::array<dtPolyRef, 32> crossed{};
    int crossed_count = 0;
    float hit = 0.0f;
    float normal[3];
    query.raycast(item.corridor->getFirstPoly(),
                  position,
                  goal,
                  &item.filter,
                  &hit,
                  normal,
                  crossed.data(),
                  &crossed_count,
                  int(crossed.size()));
    if(crossed_count <= 1 || hit <= 0.99f)
    {
        return;
    }
    const dtNavMesh& mesh = *query.getAttachedNavMesh();
    const float ceiling = get_crowd_poly_cost(mesh, item.filter, crossed[0]);
    int kept = 1;
    while(kept < crossed_count && get_crowd_poly_cost(mesh, item.filter, crossed[size_t(kept)]) <= ceiling)
    {
        ++kept;
    }
    if(kept <= 1)
    {
        return;
    }
    // Filled from the corridor up to its count, which is all the merge reads.
    std::array<dtPolyRef, crowd_corridor_size> path;
    const int path_count = item.corridor->getPathCount();
    std::copy_n(item.corridor->getPath(), path_count, path.begin());
    const int merged = dtMergeCorridorStartShortcut(path.data(), path_count, crowd_corridor_size, crossed.data(), kept);
    float target[3];
    dtVcopy(target, item.corridor->getTarget());
    item.corridor->setCorridor(target, path.data(), merged);
}

auto nav_crowd::get_tables_before(uint32_t agent_type) const -> const nav_poly_index*
{
    if(agent_type >= indexes_.size() || agent_type >= indexes_before_.size())
    {
        return nullptr;
    }
    const auto& now = indexes_[agent_type];
    const auto& before = indexes_before_[agent_type];
    // Tables of another mesh read its polygons otherwise: a mesh made again starts every agent anew.
    const bool changed = now && before && now != before && now->get_epoch() == before->get_epoch() &&
                         (now->has_overlay() || before->has_overlay());
    return changed ? before.get() : nullptr;
}

auto nav_crowd::is_way_costlier(const agent& item, const dtNavMesh& mesh, const nav_poly_index& before) -> bool
{
    const dtPolyRef* path = item.corridor->getPath();
    const int count = item.corridor->getPathCount();
    for(int i = 0; i < count; ++i)
    {
        const dtMeshTile* tile = nullptr;
        const dtPoly* poly = nullptr;
        if(dtStatusFailed(mesh.getTileAndPolyByRef(path[i], &tile, &poly)))
        {
            continue;
        }
        if(!item.filter.passFilter(path[i], tile, poly))
        {
            return true;
        }
        const uint8_t area_before = before.get_area(path[i], poly->getArea());
        if(item.filter.get_poly_cost(path[i], *poly) > item.filter.get_cost(area_before))
        {
            return true;
        }
    }
    return false;
}

auto nav_crowd::measure_walk(agent& item) -> walk_goal
{
    const math::vec3 position = item.state.position;
    // The length left: along the corners, then straight on when the corridor goes past them.
    float remaining = 0.0f;
    math::vec3 previous = position;
    bool reaches_end = false;
    for(int i = 0; i < item.corner_count; ++i)
    {
        const math::vec3 corner = nav_internal::to_nav_vec(&item.corner_points[size_t(i) * 3]);
        remaining += get_crowd_flat_distance(previous, corner);
        previous = corner;
        reaches_end = (item.corner_flags[size_t(i)] & DT_STRAIGHTPATH_END) != 0;
    }
    if(!reaches_end)
    {
        remaining += get_crowd_flat_distance(previous, nav_internal::to_nav_vec(item.corridor->getTarget()));
    }
    if(item.corridor_partial)
    {
        remaining += get_crowd_flat_distance(nav_internal::to_nav_vec(item.corridor->getTarget()), item.state.destination);
    }
    item.state.remaining_distance = remaining;
    item.state.next_corner = item.corner_count > 0 ? nav_internal::to_nav_vec(item.corner_points.data()) : position;

    // A corridor that ends short of the path's end searches on before it gets there.
    if(item.corridor_partial && item.field == UINT32_MAX && item.corridor->getPathCount() < crowd_corridor_size / 8)
    {
        item.needs_search = true;
    }

    walk_goal goal;
    goal.remaining = remaining;
    goal.stop = item.is_following ? item.follow_stop : item.params.stop_distance;
    goal.is_end = !item.corridor_partial;
    goal.to_target = item.is_following ? get_crowd_flat_distance(position, item.target) : remaining;
    return goal;
}

auto nav_crowd::stays_arrived(agent& item, const walk_goal& goal) -> bool
{
    if(item.state.status != nav_agent_status::arrived)
    {
        return false;
    }
    // An agent that follows moves on when the target walks away; one with a destination stays.
    const float resume = goal.stop + std::max(item.params.radius, 0.25f);
    const bool target_stayed = get_crowd_flat_distance(item.target, item.arrived_target) <= get_target_slack(item);
    if(!item.is_following || goal.to_target <= resume || (item.arrived_by_contact && target_stayed))
    {
        return true;
    }
    item.state.status = nav_agent_status::moving;
    item.arrived_by_contact = false;
    return false;
}

auto nav_crowd::get_target_slack(const agent& item) -> float
{
    return std::max(item.params.radius * 2.0f, 0.5f);
}

auto nav_crowd::settles_at_goal(agent& item, const walk_goal& goal, size_t index) const -> bool
{
    const bool is_near = goal.is_end && (goal.to_target <= goal.stop + 0.05f ||
                                         (item.is_following && goal.remaining <= goal.stop + 0.05f));
    // A follower that walks into the pack around its target stops there when it is within the pack's reach and the
    // pack holds it up, so the pack settles in place of jostling. Beyond the reach it walks around the pack to where
    // the pack is thin, until it has gone half way around.
    const bool can_pack = !is_near && item.is_following && item.corner_count > 0;
    const bool touches_pack = can_pack && touches_follower(item, goal.to_target, true);
    const bool is_beyond_reach = goal.to_target > item.pack_reach;
    const bool is_held_up = can_pack && get_way_made(item, nav_internal::to_nav_vec(item.corner_points.data())) <
                                            item.params.speed * crowd_held_up_share;
    // One held up behind followers still on their way walks around as well, so the crowd behind the pack's edge flows
    // around it in place of queuing.
    const bool is_queued = can_pack && !touches_pack && is_held_up && touches_follower(item, goal.to_target, false);
    // A pack that leans toward the side a follower comes from sends it on around to the thin side, so the pack stands
    // round its target in place of piling up on the side it came from.
    const bool is_on_thick_side = can_pack && does_pack_lean_toward(item);
    // A target that moved since the walk around began starts it over.
    if(item.around_seconds > 0.0f && get_crowd_flat_distance(item.target, item.around_target) > get_target_slack(item))
    {
        item.around_seconds = 0.0f;
    }
    const float around_limit =
        math::pi<float>() * goal.to_target / std::max(item.params.speed, 0.1f) * crowd_around_slack;
    const bool goes_around = (touches_pack || is_queued) && (is_beyond_reach || is_on_thick_side) &&
                             item.around_seconds < around_limit &&
                             item.state.stuck_seconds < crowd_around_give_up_seconds;
    const bool is_against_pack = touches_pack && !goes_around && (is_held_up || is_beyond_reach);
    if(is_near || is_against_pack)
    {
        item.state.status = nav_agent_status::arrived;
        item.state.stuck_seconds = 0.0f;
        item.arrived_by_contact = is_against_pack;
        item.arrived_target = item.target;
        item.around_seconds = 0.0f;
        return true;
    }
    if(goes_around)
    {
        item.around_target = item.around_seconds > 0.0f ? item.around_target : item.target;
        item.around_seconds += item.step_time;
        item.state.desired_velocity = get_around_pack_velocity(item, index);
        item.state.status = nav_agent_status::moving;
        return true;
    }
    return item.corner_count == 0;
}

auto nav_crowd::does_pack_lean_toward(const agent& item) -> bool
{
    const math::vec2 lean = get_crowd_flat(item.pack_middle) - get_crowd_flat(item.target);
    const float limit = std::max(item.params.radius * 2.0f, item.pack_reach * crowd_pack_lean_share);
    return math::dot(lean, lean) > limit * limit &&
           math::dot(lean, get_crowd_flat(item.state.position) - get_crowd_flat(item.target)) > 0.0f;
}

auto nav_crowd::get_corner_velocity(const agent& item, const walk_goal& goal) -> math::vec3
{
    // Toward the next corner, turning early toward the one after it.
    const math::vec3 position = item.state.position;
    const math::vec3 first = nav_internal::to_nav_vec(item.corner_points.data());
    const math::vec3 second = nav_internal::to_nav_vec(&item.corner_points[size_t(std::min(1, item.corner_count - 1)) * 3]);
    math::vec2 to_first = get_crowd_flat(first) - get_crowd_flat(position);
    math::vec2 to_second = get_crowd_flat(second) - get_crowd_flat(position);
    const float first_length = math::length(to_first);
    const float second_length = math::length(to_second);
    if(second_length > 0.001f)
    {
        to_second /= second_length;
    }
    math::vec2 direction = to_first - to_second * first_length * 0.5f;
    const float direction_length = math::length(direction);
    if(direction_length < 1e-4f)
    {
        direction = first_length > 1e-4f ? to_first / first_length : math::vec2(0.0f);
    }
    else
    {
        direction /= direction_length;
    }
    // Slowing down to stop at the end: no faster than the acceleration can brake within what is left.
    float speed = item.params.speed;
    if(goal.is_end)
    {
        const float left = std::max(goal.remaining - goal.stop, 0.0f);
        speed = std::min(speed, std::sqrt(2.0f * std::max(item.params.acceleration, 0.1f) * left));
    }
    return math::vec3(direction.x * speed, 0.0f, direction.y * speed);
}

void nav_crowd::find_neighbours(const nav_world& world)
{
    // A grid of the agents by cell, in index order within each cell, so every thread count finds the same neighbours.
    float largest = 0.1f;
    for(const agent& item : agents_)
    {
        if(item.alive)
        {
            largest = std::max(largest, item.params.radius);
        }
    }
    grid_cell_ = std::max(largest * 4.0f, 1.0f);
    auto& keyed = grid_keyed_;
    keyed.clear();
    for(uint32_t index = 0; index < uint32_t(agents_.size()); ++index)
    {
        const agent& item = agents_[index];
        if(!item.alive || item.state.status == nav_agent_status::off_mesh)
        {
            continue;
        }
        const int32_t x = int32_t(std::floor(item.state.position.x / grid_cell_));
        const int32_t z = int32_t(std::floor(item.state.position.z / grid_cell_));
        keyed.emplace_back(pack_crowd_grid_cell(x, z), index);
    }
    std::sort(keyed.begin(), keyed.end());
    grid_order_.resize(keyed.size());
    grid_ranges_.clear();
    for(size_t i = 0; i < keyed.size(); ++i)
    {
        grid_order_[i] = keyed[i].second;
        if(grid_ranges_.empty() || grid_ranges_.back().key != keyed[i].first)
        {
            grid_ranges_.push_back({keyed[i].first, uint32_t(i), uint32_t(i)});
        }
        grid_ranges_.back().last = uint32_t(i) + 1;
    }

    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       item.neighbour_count = 0;
                       if(!item.alive || !item.steps || item.needs_snap || item.state.status == nav_agent_status::off_mesh)
                       {
                           return;
                       }
                       const math::vec3 position = item.state.position;
                       const float range = std::min(item.params.radius + largest + item.params.speed * crowd_neighbour_horizon,
                                                    crowd_max_query_range);
                       const int32_t x0 = int32_t(std::floor((position.x - range) / grid_cell_));
                       const int32_t x1 = int32_t(std::floor((position.x + range) / grid_cell_));
                       const int32_t z0 = int32_t(std::floor((position.z - range) / grid_cell_));
                       const int32_t z1 = int32_t(std::floor((position.z + range) / grid_cell_));
                       std::array<std::pair<float, uint32_t>, crowd_max_neighbours> nearest{};
                       int count = 0;
                       const float height = 2.0f;
                       for(int32_t x = x0; x <= x1; ++x)
                       {
                           // The column's cells from z0 to z1 lie together in key order.
                           const uint64_t last_key = pack_crowd_grid_cell(x, z1);
                           auto cell = std::lower_bound(grid_ranges_.begin(),
                                                        grid_ranges_.end(),
                                                        pack_crowd_grid_cell(x, z0),
                                                        [](const grid_range& range, uint64_t key)
                                                        {
                                                            return range.key < key;
                                                        });
                           for(; cell != grid_ranges_.end() && cell->key <= last_key; ++cell)
                           {
                               for(uint32_t slot = cell->first; slot < cell->last; ++slot)
                               {
                                   const uint32_t other = grid_order_[slot];
                                   if(other == index)
                                   {
                                       continue;
                                   }
                                   const agent& neighbour = agents_[other];
                                   if(std::abs(neighbour.state.position.y - position.y) > height)
                                   {
                                       continue;
                                   }
                                   const float distance = get_crowd_flat_distance(neighbour.state.position, position);
                                   if(distance > range)
                                   {
                                       continue;
                                   }
                                   // Kept sorted by distance, then by index: the same set on every thread count.
                                   const std::pair<float, uint32_t> candidate{distance, other};
                                   if(count == crowd_max_neighbours && !(candidate < nearest[size_t(count) - 1]))
                                   {
                                       continue;
                                   }
                                   int at = std::min(count, crowd_max_neighbours - 1);
                                   while(at > 0 && candidate < nearest[size_t(at) - 1])
                                   {
                                       nearest[size_t(at)] = nearest[size_t(at) - 1];
                                       --at;
                                   }
                                   nearest[size_t(at)] = candidate;
                                   count = std::min(count + 1, crowd_max_neighbours);
                               }
                           }
                       }
                       item.neighbour_count = count;
                       for(int i = 0; i < count; ++i)
                       {
                           item.neighbours[size_t(i)] = nearest[size_t(i)].second;
                       }
                       // The walls near it, looked for again when it moved a quarter of the range.
                       if(item.params.avoidance && item.corridor->getPathCount() > 0)
                       {
                           dtNavMeshQuery* query = nav_internal::get_thread_query(world, item.params.filter.agent_type);
                           const float wall_range = std::min(item.params.radius + item.params.speed * crowd_wall_horizon + 1.0f,
                                                             crowd_max_query_range);
                           const math::vec3 center = nav_internal::to_nav_vec(item.boundary->getCenter());
                           const bool is_stale = get_crowd_flat_distance(center, position) > wall_range * 0.25f ||
                                                 !item.boundary->isValid(query, &item.filter);
                           if(query != nullptr && is_stale)
                           {
                               const auto at = to_crowd_array(position);
                               item.boundary->update(item.corridor->getFirstPoly(), at.data(), wall_range, query, &item.filter);
                           }
                       }
                   });
}

auto nav_crowd::get_pack_share(const agent& item, float self_give, const agent& other, float other_give) const -> float
{
    const bool is_same_pack =
        item.is_following && other.is_following && item.state.follow_key == other.state.follow_key;
    if(is_same_pack && item.was_arrived != other.was_arrived)
    {
        return item.was_arrived ? 0.0f : 1.0f;
    }
    return get_crowd_share(self_give, other_give);
}

auto nav_crowd::get_way_made(const agent& item, const math::vec3& next_corner) -> float
{
    const math::vec2 heading = get_crowd_flat(next_corner) - get_crowd_flat(item.state.position);
    const float heading_length = math::length(heading);
    return heading_length > 1e-3f ? math::dot(get_crowd_flat(item.state.velocity), heading / heading_length) : 0.0f;
}

auto nav_crowd::get_around_pack_velocity(const agent& item, size_t index) -> math::vec3
{
    const math::vec2 out = get_crowd_flat(item.state.position) - get_crowd_flat(item.target);
    const float out_length = math::length(out);
    if(out_length < 1e-3f)
    {
        return math::vec3(0.0f);
    }
    const math::vec2 outward = out / out_length;
    math::vec2 around(-outward.y, outward.x);
    // Away from the side the pack stands on; one right behind its middle picks a side by its index.
    const float side = math::dot(around, get_crowd_flat(item.pack_middle) - get_crowd_flat(item.target));
    const bool flip = std::abs(side) > 1e-3f ? side > 0.0f : (index % 2) == 1;
    if(flip)
    {
        around = -around;
    }
    const math::vec2 direction = math::normalize(around - outward * crowd_around_lean);
    return math::vec3(direction.x, 0.0f, direction.y) * item.params.speed;
}

auto nav_crowd::touches_follower(const agent& item, float to_target, bool arrived_only) const -> bool
{
    for(int i = 0; i < item.neighbour_count; ++i)
    {
        const agent& other = agents_[item.neighbours[size_t(i)]];
        if(!other.alive || (arrived_only && !other.was_arrived) || !other.is_following ||
           other.state.follow_key != item.state.follow_key)
        {
            continue;
        }
        const float apart = get_crowd_flat_distance(other.state.position, item.state.position);
        const bool touches = apart <= item.params.radius + other.params.radius + crowd_contact_margin;
        if(touches && get_crowd_flat_distance(other.state.position, item.target) < to_target)
        {
            return true;
        }
    }
    return false;
}

auto nav_crowd::keep_right(const agent& item, const math::vec2& preferred) const -> math::vec2
{
    const float speed = math::length(preferred);
    if(speed < 1e-3f)
    {
        return preferred;
    }
    const math::vec2 forward = preferred / speed;
    const math::vec2 right(forward.y, -forward.x);
    const math::vec2 position = get_crowd_flat(item.state.position);
    const float reach = item.params.speed * crowd_neighbour_horizon;
    float turn = 0.0f;
    for(int i = 0; i < item.neighbour_count; ++i)
    {
        const agent& other = agents_[item.neighbours[size_t(i)]];
        const math::vec2 offset = get_crowd_flat(other.state.position) - position;
        const float ahead = math::dot(offset, forward);
        const float combined = item.params.radius + other.params.radius;
        const float aside = math::dot(offset, right);
        // Only one that would be walked into head on: ahead, within reach, across the way, and coming this way. One that
        // stands is steered around as it is.
        const bool is_oncoming = math::dot(get_crowd_flat(other.state.velocity), forward) < -item.params.speed * 0.1f;
        if(ahead <= 0.0f || ahead > reach + combined || std::abs(aside) >= combined || !is_oncoming)
        {
            continue;
        }
        const float closeness = 1.0f - std::clamp((ahead - combined) / std::max(reach, 1e-3f), 0.0f, 1.0f);
        const float overlap = 1.0f - std::abs(aside) / combined;
        const float side = aside > combined * 0.05f ? -1.0f : 1.0f;
        turn += side * closeness * overlap;
    }
    if(turn == 0.0f)
    {
        return preferred;
    }
    // At most about 40 degrees aside: the agent still makes way toward its goal.
    const math::vec2 turned = forward + right * std::clamp(turn, -1.0f, 1.0f) * 0.85f;
    return math::normalize(turned) * speed;
}

void nav_crowd::avoid(const nav_crowd_settings& settings)
{
    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       item.new_velocity = item.state.desired_velocity;
                       if(!item.alive || !item.steps || !item.params.avoidance || item.state.is_on_link() ||
                          item.state.status == nav_agent_status::off_mesh)
                       {
                           return;
                       }
                       const math::vec2 position = get_crowd_flat(item.state.position);
                       const math::vec2 velocity = get_crowd_flat(item.state.velocity);
                       const float self_give = get_crowd_give_way(item.params, item.state.status);
                       const float step_time = std::max(item.step_time, 1e-3f);
                       // One list per thread, kept from agent to agent: no allocation in the loop.
                       thread_local std::vector<nav_velocity_line> lines;
                       lines.clear();
                       const math::vec2 preferred = keep_right(item, get_crowd_flat(item.state.desired_velocity));
                       for(int i = 0; i < item.boundary->getSegmentCount(); ++i)
                       {
                           const float* segment = item.boundary->getSegment(i);
                           const math::vec2 a(segment[0], segment[2]);
                           const math::vec2 b(segment[3], segment[5]);
                           if(!is_in_front_of_nav_wall(position, a, b))
                           {
                               continue;
                           }
                           // Walls stand still: their lines keep as much of the wanted velocity as is safe.
                           const auto line =
                               make_nav_wall_line(position, a, b, item.wall_clearance, crowd_wall_horizon, preferred);
                           if(line)
                           {
                               lines.push_back(*line);
                           }
                       }
                       const size_t walls = lines.size();
                       add_crowd_obstacle_lines(item.state.position,
                                                velocity,
                                                preferred,
                                                item.params.radius,
                                                item.height,
                                                item.params.speed,
                                                step_time,
                                                settings.obstacles,
                                                lines);
                       for(int i = 0; i < item.neighbour_count; ++i)
                       {
                           const agent& other = agents_[item.neighbours[size_t(i)]];
                           // An agent with avoidance off is steered around wholly.
                           const float other_give =
                               other.params.avoidance ? get_crowd_give_way(other.params, other.state.status) : 0.0f;
                           const float share = other.params.avoidance ? get_pack_share(item, self_give, other, other_give) : 1.0f;
                           // The other takes all of it: no line, which would hold this agent to its velocity toward it.
                           if(share <= 0.0f)
                           {
                               continue;
                           }
                           const math::vec2 other_velocity = get_crowd_flat(other.state.velocity);
                           lines.push_back(make_nav_neighbour_line(get_crowd_flat(other.state.position) - position,
                                                                   velocity - other_velocity,
                                                                   item.params.radius + other.params.radius,
                                                                   crowd_neighbour_horizon,
                                                                   step_time,
                                                                   velocity,
                                                                   share));
                       }
                       const math::vec2 chosen = solve_nav_velocity(lines, walls, item.params.speed, preferred);
                       item.new_velocity = math::vec3(chosen.x, 0.0f, chosen.y);
                   });
}

void nav_crowd::move(const nav_world& world)
{
    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       if(!moves_this_step(item))
                       {
                           return;
                       }
                       dtNavMeshQuery* query = nav_internal::get_thread_query(world, item.params.filter.agent_type);
                       if(query == nullptr || item.corridor->getPathCount() == 0)
                       {
                           return;
                       }
                       const float dt = item.step_time;
                       // Toward the velocity avoidance chose, as fast as the acceleration allows.
                       math::vec3 change = item.new_velocity - item.state.velocity;
                       change.y = 0.0f;
                       const float most = std::max(item.params.acceleration, 0.0f) * dt;
                       const float length = math::length(change);
                       if(length > most && length > 0.0f)
                       {
                           change *= most / length;
                       }
                       const math::vec3 velocity = item.state.velocity + change;
                       const math::vec3 before = item.state.position;
                       if(math::length2(velocity) > 1e-8f)
                       {
                           slide_to(item, before + velocity * dt, *query);
                       }
                       // What it moved, not what it asked for: sliding along a wall is slower.
                       math::vec3 moved = (item.state.position - before) / dt;
                       moved.y = 0.0f;
                       item.state.velocity = math::length2(moved) <= math::length2(velocity) ? moved : velocity;
                   });
}

void nav_crowd::separate(const nav_world& world)
{
    for(int pass = 0; pass < crowd_separation_passes; ++pass)
    {
        for_each_index(agents_.size(),
                       [&](size_t index)
                       {
                           agent& item = agents_[index];
                           item.separation = math::vec3(0.0f);
                           if(!moves_this_step(item))
                           {
                               return;
                           }
                           const float self_give = get_crowd_give_way(item.params, item.state.status);
                           for(int i = 0; i < item.neighbour_count; ++i)
                           {
                               const uint32_t other_index = item.neighbours[size_t(i)];
                               const agent& other = agents_[other_index];
                               math::vec2 apart = get_crowd_flat(item.state.position) - get_crowd_flat(other.state.position);
                               const float distance = math::length(apart);
                               const float overlap = item.params.radius + other.params.radius - distance;
                               if(overlap <= 0.0f)
                               {
                                   continue;
                               }
                               if(distance < 1e-4f)
                               {
                                   // On one spot: the lower index goes one way, the higher the other.
                                   const float angle = float((std::min<size_t>(index, other_index) * 2654435761u) % 6283u) *
                                                       0.001f;
                                   apart = math::vec2(std::cos(angle), std::sin(angle)) * (index < other_index ? 1.0f : -1.0f);
                               }
                               else
                               {
                                   apart /= distance;
                               }
                               const float share =
                                   get_pack_share(item, self_give, other, get_crowd_give_way(other.params, other.state.status));
                               const math::vec2 push = apart * overlap * share * crowd_separation_relax;
                               item.separation += math::vec3(push.x, 0.0f, push.y);
                           }
                       });
        for_each_index(agents_.size(),
                       [&](size_t index)
                       {
                           agent& item = agents_[index];
                           if(!item.alive || math::length2(item.separation) <= 1e-10f)
                           {
                               return;
                           }
                           dtNavMeshQuery* query = nav_internal::get_thread_query(world, item.params.filter.agent_type);
                           if(query == nullptr)
                           {
                               return;
                           }
                           slide_to(item, item.state.position + item.separation, *query);
                       });
    }
}

void nav_crowd::track_progress()
{
    for_each_index(agents_.size(),
                   [&](size_t index)
                   {
                       agent& item = agents_[index];
                       if(!item.alive || !item.steps)
                       {
                           return;
                       }
                       if(item.state.is_on_link())
                       {
                           // A Custom link waits as long as its script takes: that is not being stuck.
                           item.has_tracked = false;
                           item.state.stuck_seconds = 0.0f;
                           return;
                       }
                       // Progress is what it moved since its last step ended, so an agent its mover holds in place, or
                       // one the crowd moves only to be pushed back, makes none.
                       const float progress = item.has_tracked && item.step_time > 0.0f
                                                  ? get_crowd_flat_distance(item.state.position, item.tracked) /
                                                        item.step_time
                                                  : item.params.speed;
                       item.tracked = item.state.position;
                       item.has_tracked = true;
                       const bool should_move = (item.state.status == nav_agent_status::moving ||
                                                 item.state.status == nav_agent_status::stuck) &&
                                                math::length(item.state.desired_velocity) >
                                                    item.params.speed * crowd_stuck_speed_share * 2.0f;
                       const bool is_slow = progress < item.params.speed * crowd_stuck_speed_share;
                       if(!should_move || !is_slow)
                       {
                           item.state.stuck_seconds = 0.0f;
                           item.replanned_for_stuck = false;
                           if(item.state.status == nav_agent_status::stuck)
                           {
                               item.state.status = nav_agent_status::moving;
                               item.state.reason.clear();
                           }
                           return;
                       }
                       item.state.stuck_seconds += item.step_time;
                       if(item.state.stuck_seconds >= crowd_stuck_replan_seconds && !item.replanned_for_stuck)
                       {
                           item.replanned_for_stuck = true;
                           item.needs_search = item.field == UINT32_MAX;
                       }
                       if(item.state.stuck_seconds >= crowd_stuck_seconds && item.state.status != nav_agent_status::stuck)
                       {
                           item.state.status = nav_agent_status::stuck;
                           item.state.reason = fmt::format("The agent has made almost no progress for {:.0f} seconds: "
                                                           "something it cannot steer around holds it, or what moves it "
                                                           "does not follow its velocity.",
                                                           crowd_stuck_seconds);
                       }
                   });
}

} // namespace unravel
