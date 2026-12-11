#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_settings.h>

#include <hpp/optional.hpp>
#include <hpp/span.hpp>
#include <math/math.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class dtNavMeshQuery;

namespace unravel
{
class nav_world;

/// What an agent's walk is doing.
enum class nav_agent_status : uint8_t
{
    /// No destination: it stands where it is.
    idle,
    /// Its path is being searched: the crowd searches a few paths a frame.
    waiting,
    /// It walks its path.
    moving,
    /// It reached its destination, or the nearest point of the mesh to it when the path is partial. An agent that
    /// follows stays here while it is within its stop distance of the target.
    arrived,
    /// No path leads to its destination: the reason says why.
    failed,
    /// It has made almost no progress for three seconds while it should move.
    stuck,
    /// It is more than its radius from the navigation mesh: it was pushed off, or placed where there is none.
    off_mesh,
    /// It crosses a link: it walks, jumps, drops or climbs across, or waits at a Custom link for its script.
    on_link,
};

/// Where an agent is in crossing a link.
enum class nav_link_phase : uint8_t
{
    /// It is on no link.
    none,
    /// It goes to the link's start, from where it stood when the link began.
    approaching,
    /// It stands at the start of a Custom link, waiting for complete_link.
    waiting,
    /// It left the start and crosses to the end.
    crossing,
};

/// A link an agent crosses, or the next one on its way.
struct nav_agent_link
{
    math::vec3 start{0.0f};
    math::vec3 end{0.0f};
    nav_link_traversal traversal = nav_link_traversal::walk;
    /// The Nav Link's id (get_nav_link_id); 0 for a link Generate Links made.
    uint32_t id = 0;
    nav_link_phase phase = nav_link_phase::none;
    /// How far across it is, from 0 at the start to 1 at the end; 0 until it crosses.
    float progress = 0.0f;
    /// The seconds the crossing takes, from its speed and what the link asks of it; 0 for a link crossed at once.
    float duration = 0.0f;
};

/// How much an agent gives way to others: an agent gives way less to those of lower priority.
enum class nav_agent_priority : uint8_t
{
    low,
    normal,
    high,
    /// Others give way to it wholly, and its path searches run at once, outside the crowd's budget: the hero.
    highest,
};

/// How an agent walks: the same for a Nav Agent component and for a member of a script's group.
struct nav_agent_params
{
    /// The agent type whose mesh it walks, the areas it keeps off and what each costs it.
    nav_query_filter filter;
    /// The space it keeps from other agents, in metres, and from walls beyond what its agent type's mesh keeps.
    float radius = 0.4f;
    /// The speed it walks at, in metres per second.
    float speed = 3.5f;
    /// How fast it speeds up and slows down, in metres per second per second.
    float acceleration = 20.0f;
    /// How near its destination it stops, in metres.
    float stop_distance = 0.1f;
    /// Whether it steers around other agents. Others steer around it either way.
    bool avoidance = true;
    nav_agent_priority priority = nav_agent_priority::normal;
    /// Whether agents that overlap it push it aside.
    bool can_be_pushed = true;

    /// These params with the radius, the speeds and the stop distance kept to what the crowd can step.
    auto clamped() const -> nav_agent_params
    {
        nav_agent_params out = *this;
        out.radius = std::max(radius, 0.01f);
        out.speed = std::max(speed, 0.0f);
        out.acceleration = std::max(acceleration, 0.0f);
        out.stop_distance = std::max(stop_distance, 0.0f);
        return out;
    }
};

/// An agent of a crowd. A removed agent's id is never valid again.
struct nav_agent_id
{
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;

    auto is_valid() const -> bool
    {
        return index != UINT32_MAX;
    }
    friend auto operator==(const nav_agent_id& lhs, const nav_agent_id& rhs) -> bool = default;
};

/// An agent as the last step left it.
struct nav_agent_state
{
    /// On the mesh, at the ground.
    math::vec3 position{0.0f};
    /// The velocity it moved at, across x and z.
    math::vec3 velocity{0.0f};
    /// The velocity its path asks for, before it steers around others.
    math::vec3 desired_velocity{0.0f};
    /// The point of its path it walks straight toward; its position without one.
    math::vec3 next_corner{0.0f};
    /// Where it is going, on the mesh: its destination, or where the target it follows stood at the last step.
    math::vec3 destination{0.0f};
    nav_agent_status status = nav_agent_status::idle;
    /// How its last path search ended.
    nav_path_status path_status = nav_path_status::complete;
    /// Why its path is partial, why it failed or is off the mesh, or why it stopped following; empty otherwise.
    std::string reason;
    /// The length of its path left, in metres.
    float remaining_distance = 0.0f;
    /// How long it has made almost no progress while it should move, in seconds.
    float stuck_seconds = 0.0f;
    /// Counts the walks it was given: each destination, follow and stop. A script waiting for a walk to end tells by it
    /// that another walk replaced it.
    uint32_t walk = 0;
    /// The group it belongs to; 0 for none.
    uint32_t group = 0;
    /// What it follows; 0 for nothing.
    uint64_t follow_key = 0;
    /// Whether it has a destination or a target to follow.
    bool has_destination = false;
    /// Whether it is beyond the crowd's detail distance from every view: it then steps every fourth frame.
    bool is_far = false;
    /// The link it crosses; its phase is none while it crosses none.
    nav_agent_link link;
    /// The next link on its way while it walks, once the next corners of its path lead to it; its phase is none.
    nav_agent_link link_ahead;
    /// How far it walks along its path to the start of link_ahead, in metres.
    float link_ahead_distance = 0.0f;
    bool has_link_ahead = false;

    /// Whether it crosses a link: its status is on_link until it lands, whatever ends its walk meanwhile.
    auto is_on_link() const -> bool
    {
        return link.phase != nav_link_phase::none;
    }
};

/**
 * @struct nav_crowd_obstacle
 * @brief Something agents steer round that the mesh does not leave out: a Nav Obstacle while it moves, or one that is
 * not cut out of the mesh.
 */
struct nav_crowd_obstacle
{
    /// Its outline across x and z, counter-clockwise; a circle when it has fewer than three points.
    std::vector<math::vec2> outline;
    /// A circle's middle and radius; for an outline, those of the circle round it.
    math::vec2 middle{0.0f};
    float radius = 0.0f;
    /// The heights it stands between: an agent wholly above or below it passes.
    float min_y = 0.0f;
    float max_y = 0.0f;
    /// How fast it moves across x and z, in metres per second.
    math::vec2 velocity{0.0f};
};

/// What a crowd step reads besides its agents.
struct nav_crowd_settings
{
    /// Agents farther than this from every view step every fourth frame; 0 steps every agent every frame.
    float detail_distance = 40.0f;
    /// The most path searches a step runs, besides those of agents of the highest priority.
    uint32_t path_searches = 32;
    /// The points agents are seen from: the cameras.
    std::vector<math::vec3> views;
    /// What agents steer round besides each other and the mesh's walls: a view of a list that outlasts the step.
    hpp::span<const nav_crowd_obstacle> obstacles;
};

/// What the last step did.
struct nav_crowd_stats
{
    size_t agents = 0;
    /// The agents that stepped: those near a view, and every fourth frame the others.
    size_t stepped = 0;
    size_t searches = 0;
    /// The shared searches of targets that several agents follow.
    size_t fields = 0;
    /// Agents waiting for a path search.
    size_t waiting = 0;
    double microseconds = 0.0;
};

/**
 * @class nav_crowd
 * @brief The agents that walk the navigation meshes: Nav Agent components and the members of script groups, in one crowd
 * that sees them all, so a script's horde and a component's hero steer around each other.
 *
 * Each step runs in phases, each a parallel loop over the agents in which every agent writes only its own state and
 * reads the others' as the previous phase left them, so the agents end in the same places whatever the thread count:
 * - path searches, a budget of them a step, the highest priority first; agents that follow one target share one search
 *   outward from it, so a pack costs one search and a short walk each;
 * - each path is kept as a corridor of polygons, repaired when tiles under it change, and walked toward its next corner
 *   with the turn after it in mind, slowing down to stop at the end;
 * - avoidance by optimal reciprocal velocities (ORCA) against neighbours and walls, weighted by priority;
 * - every move slides along the mesh, so whatever avoidance asks, an agent stays on it;
 * - overlapping agents push apart along the mesh, so packs flow around each other instead of freezing.
 *
 * Commands (destination, follow, stop, warp, push) take effect at the next step. Main thread only.
 */
class ENGINE_EXPORT nav_crowd
{
public:
    nav_crowd();
    ~nav_crowd();
    nav_crowd(const nav_crowd&) = delete;
    auto operator=(const nav_crowd&) -> nav_crowd& = delete;

    /// Adds an agent at @p position, which the next step places on the mesh, in @p group (0 for none).
    auto add(const math::vec3& position, const nav_agent_params& params, uint32_t group = 0) -> nav_agent_id;
    void remove(nav_agent_id id);
    /// Removes every agent.
    void clear();
    auto is_alive(nav_agent_id id) const -> bool;
    auto get_count() const -> size_t;

    void set_params(nav_agent_id id, const nav_agent_params& params);
    /// The agent's params; null for an agent not alive.
    auto get_params(nav_agent_id id) const -> const nav_agent_params*;

    /// Walks to @p target: its path is searched at the next step, and a target off the mesh ends it at the nearest point.
    void set_destination(nav_agent_id id, const math::vec3& target);
    /**
     * @brief Follows the target named @p key, stopping @p stop_distance metres from it. Before each step the target's
     * position is given with set_target; a key not given one stops its followers.
     */
    void follow(nav_agent_id id, uint64_t key, float stop_distance);
    /// Stops where it is: no destination, nothing followed.
    void stop(nav_agent_id id);
    /// Moves it to @p position at once, on the mesh within NAV_REACH_DISTANCE; it keeps its destination.
    void warp(nav_agent_id id, const math::vec3& position);
    /// Moves it by @p displacement at the next step, sliding along the edges of the mesh.
    void push(nav_agent_id id, const math::vec3& displacement);
    /// Ends the Custom link it waits at: it goes on from the link's end at the next step. False when it waits at none.
    auto complete_link(nav_agent_id id) -> bool;
    /// Tells it where its mover (a character controller, a script) left it: the next step starts there, on the mesh.
    void sync_position(nav_agent_id id, const math::vec3& position);

    /// Sets where the target of @p key stands for the next step.
    void set_target(uint64_t key, const math::vec3& position);
    /// The keys the agents follow.
    auto get_followed_keys() const -> std::vector<uint64_t>;

    /// Moves every agent by @p dt seconds over the meshes of @p world. Nothing happens for a time of 0.
    void step(const nav_world& world, float dt, const nav_crowd_settings& settings);

    /// The agent's state; null for an agent not alive.
    auto get_state(nav_agent_id id) const -> const nav_agent_state*;
    /// The next corners of the agent's path, from its position.
    void get_corners(nav_agent_id id, std::vector<math::vec3>& out) const;
    /// The same corners as x, y and z in a row; none for an agent not alive.
    auto get_corner_points(nav_agent_id id) const -> hpp::span<const float>;
    /// The agents it steered around at the last step.
    void get_neighbours(nav_agent_id id, std::vector<nav_agent_id>& out) const;
    /// Calls @p fn for every agent alive.
    void for_each(const std::function<void(nav_agent_id, const nav_agent_state&, const nav_agent_params&)>& fn) const;

    auto get_stats() const -> const nav_crowd_stats&;

    /// Whether the phases run as parallel loops; off, they run on the calling thread, to the same result.
    void set_parallel(bool parallel);

private:
    struct agent;
    struct field;

    auto find(nav_agent_id id) -> agent*;
    auto find(nav_agent_id id) const -> const agent*;

    void prepare(const nav_world& world, float dt, const nav_crowd_settings& settings);
    void place(const nav_world& world, bool tiles_changed);
    void build_fields(const nav_world& world);
    void search_paths(const nav_world& world, const nav_crowd_settings& settings);
    /// Moves the agents on links along them, and lands those at the end.
    void cross_links();
    void steer(const nav_world& world);
    /// Starts a walk of @p item: a search is due, and its state forgets the walk before.
    static void begin_walk(agent& item);
    /// Ends the walk of @p item: no destination, no search, and its corridor cut back to where it stands.
    static void end_walk(agent& item);
    /// The status of @p item at rest: waiting while it has a destination, idle without one.
    static auto get_rest_status(const agent& item) -> nav_agent_status;
    /// Snaps @p item onto the mesh at the polygon nearest @p point, within @p reach across and its height up and down;
    /// false when there is none.
    static auto snap_onto_mesh(agent& item, dtNavMeshQuery& query, const math::vec3& point, float reach) -> bool;
    /// Puts @p item back on the mesh after a snap: a search is due when it has a destination.
    static void land_on_mesh(agent& item);
    /// Moves @p item along its corridor toward @p point, as far as the mesh lets it.
    static void slide_to(agent& item, const math::vec3& point, dtNavMeshQuery& query);
    /// Whether @p item moves this step: alive, stepping, on the mesh and off any link.
    static auto moves_this_step(const agent& item) -> bool;
    /// Whether @p item waits for a path search of its own.
    auto wants_own_search(const agent& item) const -> bool;
    /// The corner of @p item that is a link's start: its last, when one is among them.
    static auto get_corner_link(const agent& item) -> hpp::optional<size_t>;
    /// Starts @p item across the link its corridor reaches, when it is near the link's start.
    static auto starts_link(agent& item, dtNavMeshQuery& query) -> bool;
    /// Names the first link among @p item's corners as the link ahead, with the distance to its start.
    static void find_link_ahead(agent& item, const dtNavMesh& mesh);
    /// Where @p item is on its link at @p t, from 0 at the start to 1 at the end.
    static auto get_link_point(const agent& item, float t) -> math::vec3;
    /// What an agent walks toward this step: how far it has left, how near it stops, and whether its corridor ends
    /// there.
    struct walk_goal
    {
        float remaining = 0.0f;
        float stop = 0.0f;
        /// How far its target is: the length left, or the straight distance for one that follows.
        float to_target = 0.0f;
        bool is_end = true;
    };
    /// Gives @p item, a follower of a shared search, its corridor from the search.
    void take_field_corridor(agent& item, dtNavMeshQuery& query) const;
    /// Whether @p item has a corridor to walk this step.
    static auto has_walk(const agent& item) -> bool;
    /// Straightens the corridor of @p item and finds its next corners.
    static void find_next_corners(agent& item, dtNavMeshQuery& query);
    /// Takes the corridor of @p item straight toward @p next where a ray sees the way, over polygons that cost no more
    /// than the one it stands on.
    static void shortcut_corridor(agent& item, const float* next, dtNavMeshQuery& query);
    /// The tables of the step before for @p agent_type when an area overlay changed since; null when none did.
    auto get_tables_before(uint32_t agent_type) const -> const nav_poly_index*;
    /// Whether a polygon of the corridor of @p item costs more now than under @p before, or is kept off now.
    static auto is_way_costlier(const agent& item, const dtNavMesh& mesh, const nav_poly_index& before) -> bool;
    /// Measures what @p item has left to walk, and keeps its state's distance and next corner.
    static auto measure_walk(agent& item) -> walk_goal;
    /// Whether @p item had arrived and stays; a follower whose target walked away moves on.
    static auto stays_arrived(agent& item, const walk_goal& goal) -> bool;
    /// How far a target may move before what @p item did about it no longer holds.
    static auto get_target_slack(const agent& item) -> float;
    /**
     * @brief Whether @p item, the agent at @p index, ends its step at its goal: it arrives, stops against the pack
     * around its target, or walks around the pack. False when it walks on toward its next corner.
     */
    auto settles_at_goal(agent& item, const walk_goal& goal, size_t index) const -> bool;
    /// Whether the pack round the target of @p item leans toward the side @p item is on, past its slack.
    static auto does_pack_lean_toward(const agent& item) -> bool;
    /// The velocity of @p item toward its next corner, braking to stop at the end of its walk.
    static auto get_corner_velocity(const agent& item, const walk_goal& goal) -> math::vec3;
    void find_neighbours(const nav_world& world);
    void avoid(const nav_crowd_settings& settings);
    /**
     * @brief @p preferred turned aside from an agent that comes straight at @p item: away from the side it is on, and
     * to the right when it is dead ahead. Two agents that meet head on in a doorway both keep
     * right and pass; without it each waits for the other to step aside.
     */
    auto keep_right(const agent& item, const math::vec2& preferred) const -> math::vec2;
    /// Whether @p item, a follower @p to_target metres from its target, touches a follower of the same target nearer
    /// the target than it: only one that had arrived when @p arrived_only is set.
    auto touches_follower(const agent& item, float to_target, bool arrived_only) const -> bool;
    /// How fast @p item moves toward @p next_corner.
    static auto get_way_made(const agent& item, const math::vec3& next_corner) -> float;
    /// The velocity of @p item, the agent at @p index, walking around the pack at its target: across the way to the
    /// target, away from the pack's middle, and leaning in against its edge.
    static auto get_around_pack_velocity(const agent& item, size_t index) -> math::vec3;
    /**
     * @brief The share of keeping @p item and @p other apart that @p item takes, by how much each gives way. A pack
     * holds: a follower that has arrived takes none of it from a follower of the same target still coming, which goes
     * around.
     */
    auto get_pack_share(const agent& item, float self_give, const agent& other, float other_give) const -> float;
    void move(const nav_world& world);
    void separate(const nav_world& world);
    void track_progress();
    /// Whether @p item walks a shared search this step: it follows a target several follow, from a polygon the search
    /// reached.
    auto walks_field(const agent& item) const -> bool;

    /// Runs @p fn for each agent index, in parallel when allowed.
    template<typename Fn>
    void for_each_index(size_t count, Fn&& fn);
    /// Runs @p fn for each of @p count searches (paths, shared searches), in parallel when allowed: each is work
    /// enough to take a thread of its own.
    template<typename Fn>
    void for_each_search(size_t count, Fn&& fn);

    std::vector<agent> agents_;
    std::vector<uint32_t> free_;
    std::vector<field> fields_;
    std::unordered_map<uint64_t, math::vec3> targets_;
    /// The tables each agent type's filters read during a step.
    std::vector<std::shared_ptr<const nav_poly_index>> indexes_;
    /// The tables of the step before, to tell what an area overlay changed under the corridors.
    std::vector<std::shared_ptr<const nav_poly_index>> indexes_before_;
    /// An occupied neighbour grid cell: its key and its agents' range of grid_order_.
    struct grid_range
    {
        uint64_t key = 0;
        uint32_t first = 0;
        uint32_t last = 0;
    };
    /// Agents by neighbour grid cell, for the last step: the cells in key order, a column of cells after another.
    std::vector<uint32_t> grid_order_;
    std::vector<grid_range> grid_ranges_;
    std::vector<std::pair<uint64_t, uint32_t>> grid_keyed_;
    float grid_cell_ = 1.0f;
    uint64_t epoch_ = ~0ull;
    uint64_t revision_ = ~0ull;
    uint64_t frame_ = 0;
    float dt_ = 0.0f;
    uint32_t search_cursor_ = 0;
    nav_crowd_stats stats_;
    bool parallel_ = true;
};

} // namespace unravel
