#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_settings.h>

#include <hpp/optional.hpp>
#include <hpp/span.hpp>
#include <math/math.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class dtNavMesh;

namespace unravel
{

class nav_world;
struct nav_area_mark;

/// How far from the mesh a path's end may be and still count as on it, across x and z, in metres. Up and down an agent
/// type's height counts: a character's pivot above the ground is on the mesh.
constexpr float NAV_SNAP_DISTANCE = 1.0f;
/// How far a path's end off the mesh is looked for, in metres: a path goes to the nearest point of the mesh within it.
constexpr float NAV_REACH_DISTANCE = 8.0f;
/// No overlay gives the polygon an area.
constexpr uint8_t NAV_NO_OVERLAY_AREA = 0xff;

/**
 * @struct nav_query_filter
 * @brief What a navigation query searches with: an agent type's mesh, the areas it keeps off and what each area costs.
 */
struct nav_query_filter
{
    /// The project's agent type whose mesh is searched.
    uint32_t agent_type = 0;
    /// The areas never walked: bit i is the project's area i. Not Walkable is never walked whatever this holds.
    uint32_t excluded_areas = 0;
    /// What a metre of each area costs in place of the project's cost; a negative cost keeps the project's.
    std::array<float, NAV_MAX_AREAS> costs{};

    nav_query_filter()
    {
        costs.fill(-1.0f);
    }

    /// Takes the excluded areas and the NAV_MAX_AREAS costs at @p area_costs (none for null) of a script's NavFilter.
    void set_areas(uint32_t excluded, const float* area_costs)
    {
        excluded_areas = excluded;
        if(area_costs != nullptr)
        {
            std::copy_n(area_costs, NAV_MAX_AREAS, costs.begin());
        }
    }
};

/// A point of a navigation mesh a query found.
struct nav_hit
{
    /// The point, on the mesh.
    math::vec3 position{0.0f};
    /// Raycast and nearest edge: the wall's normal across x and z, pointing back at the query. Sample: up.
    math::vec3 normal{0.0f, 1.0f, 0.0f};
    /// How far the point is from where the query asked, in metres.
    float distance = 0.0f;
    /// The project's area of the ground there.
    uint8_t area = 0;
    /// The island the point is on; 0 when not known (the mesh changed since the islands were found).
    uint32_t island = 0;
    /// The Detour polygon the point is on; 0 when the query started off the mesh.
    uint64_t polygon = 0;
};

/// How a path search ended.
enum class nav_path_status : uint8_t
{
    /// The path reaches the target.
    complete,
    /// The path ends short of the target, at the nearest point it could reach: the reason says why.
    partial,
    /// There is no path: the reason says why.
    failed,
};

/// A path a search found, and what the search cost.
struct nav_path
{
    nav_path_status status = nav_path_status::failed;
    /// Why the path is partial or failed, as a sentence; empty when complete.
    std::string reason;
    /// The points to walk through, from the start to the end, on the mesh.
    std::vector<math::vec3> corners;
    /// The polygons the path crosses, from the start's to the end's: its corridor.
    std::vector<uint64_t> polygons;
    /// The length of the corners' line, in metres.
    float length = 0.0f;
    /// What walking the corners' line costs: each metre times the cost of the area it crosses.
    float cost = 0.0f;
    /// The polygons the search looked at.
    uint32_t polygons_explored = 0;
    /// How long the search took.
    double microseconds = 0.0;

    /// Empties the path for another search: every field as a new path has it, while its lists keep their memory.
    void reset()
    {
        std::string kept_reason = std::move(reason);
        std::vector<math::vec3> kept_corners = std::move(corners);
        std::vector<uint64_t> kept_polygons = std::move(polygons);
        *this = nav_path{};
        kept_reason.clear();
        kept_corners.clear();
        kept_polygons.clear();
        reason = std::move(kept_reason);
        corners = std::move(kept_corners);
        polygons = std::move(kept_polygons);
    }
};

/// Whether a point can be walked to from another.
struct nav_reachability
{
    bool is_reachable = false;
    /// Whether it took a path search to tell (the islands could not).
    bool searched = false;
    /// Why it is not reachable, as a sentence.
    std::string reason;
};

/// A part of a mesh that agents can walk all of: nothing walkable connects it to the other islands both ways. A link one
/// way only, such as a drop, leads from one island to another.
struct nav_island
{
    /// From 1, the largest island first.
    uint32_t id = 0;
    size_t polygons = 0;
    /// Square metres across x and z.
    float area = 0.0f;
    math::bbox bounds;
    /// A point of the island: the middle of its largest polygon.
    math::vec3 sample{0.0f};
};

/// A link that leads onto a polygon: the link's polygon, and the link's vertex it leaves from: 0 at its start, 1 when a
/// link that goes both ways is taken from its end.
struct nav_link_landing
{
    uint64_t link = 0;
    uint8_t from_vertex = 0;
};

/// What one mesh at one revision gives a nav_poly_index, whatever the overlays; shared by the tables made over it.
struct nav_poly_mesh_tables;

/**
 * @class nav_poly_index
 * @brief Tables over one agent type's mesh as it stood at one revision: the island each polygon is on, the links that
 * lead onto it and the area a cost overlay gives it. Made at once and never changed, so a query holds it while it runs.
 *
 * A polygon added since it was made is not in it: its island is 0 (not known), no link leads onto it and it has no
 * overlay.
 */
class ENGINE_EXPORT nav_poly_index
{
public:
    /**
     * @brief Makes the tables of @p mesh, with the areas @p overlays give the polygons they cover. @p previous, the
     * tables made last over the same mesh, lends its islands and links when the mesh is as it was then (the same epoch
     * and revision): only the overlays are made again.
     */
    static auto make(const dtNavMesh& mesh,
                     uint64_t epoch,
                     uint64_t revision,
                     const std::vector<const nav_area_mark*>& overlays,
                     const nav_poly_index* previous = nullptr) -> std::shared_ptr<const nav_poly_index>;

    /// The island of @p polygon; 0 when it is not in the tables.
    auto find_island(uint64_t polygon) const -> uint32_t;

    /// Whether agents get from island @p from to island @p to: the same island, or one the links that go one way lead
    /// to. False when either is 0.
    auto can_reach(uint32_t from, uint32_t to) const -> bool;

    /// The area an overlay gives @p polygon; NAV_NO_OVERLAY_AREA when none does.
    auto find_overlay_area(uint64_t polygon) const -> uint8_t;

    /// The area of @p polygon after overlays: an overlay's when one gives it one, the project's area of
    /// @p recast_area, the polygon's own Recast area id, otherwise.
    auto get_area(uint64_t polygon, uint8_t recast_area) const -> uint8_t;

    auto has_overlay() const -> bool;

    /// The links that lead onto @p polygon; none when it is not in the tables. A polygon's own links in the mesh name
    /// only those that leave from it.
    auto get_landings(uint64_t polygon) const -> hpp::span<const nav_link_landing>;

    /// The islands, the largest first: island i is at i - 1.
    auto get_islands() const -> const std::vector<nav_island>&;

    /// The mesh epoch and the world revision the tables were made at.
    auto get_epoch() const -> uint64_t;
    auto get_revision() const -> uint64_t;

private:
    uint64_t epoch_ = 0;
    uint64_t revision_ = 0;
    /// The polygons' places, islands and landings: never null in an index make made.
    std::shared_ptr<const nav_poly_mesh_tables> mesh_;
    /// By polygon slot, the area an overlay gives it; empty without overlays.
    std::vector<uint8_t> overlay_;
};

/**
 * @class nav_read_scope
 * @brief While alive, lets the calling thread run synchronous navigation queries. For the frame's parallel loops,
 * started from the main thread, which never run beside the commit point.
 */
class ENGINE_EXPORT nav_read_scope
{
public:
    nav_read_scope();
    ~nav_read_scope();
    nav_read_scope(const nav_read_scope&) = delete;
    auto operator=(const nav_read_scope&) -> nav_read_scope& = delete;

    /// How many scopes are open on threads other than the world's own: none may be while tiles change.
    static auto get_open_count() -> int;
};

/// The sentence a synchronous query from another thread fails with.
ENGINE_EXPORT auto get_nav_off_thread_reason() -> const char*;

/// Whether the calling thread may run synchronous queries on @p world: its own thread, or one inside a nav_read_scope.
ENGINE_EXPORT auto can_query_nav(const nav_world& world) -> bool;

/// The nearest point of the mesh within @p max_distance of @p point; none without one.
ENGINE_EXPORT auto sample_nav_position(const nav_world& world,
                                       const math::vec3& point,
                                       float max_distance,
                                       const nav_query_filter& filter = {}) -> hpp::optional<nav_hit>;

/**
 * @brief Searches a path from @p from to @p to into @p out. Returns whether it is complete.
 *
 * The ends snap onto the mesh within NAV_SNAP_DISTANCE. A target farther from the mesh, on another island, or past
 * the search budget gives a partial path to the nearest point reached, with the reason.
 */
ENGINE_EXPORT auto find_nav_path(const nav_world& world,
                                 const math::vec3& from,
                                 const math::vec3& to,
                                 const nav_query_filter& filter,
                                 nav_path& out) -> bool;

/// Walks a straight line along the mesh from @p from toward @p to: the wall it meets, or none when it reaches @p to.
/// A start off the mesh is a hit there.
ENGINE_EXPORT auto raycast_nav(const nav_world& world,
                               const math::vec3& from,
                               const math::vec3& to,
                               const nav_query_filter& filter = {}) -> hpp::optional<nav_hit>;

/// Whether @p to can be walked to from @p from. Points on different islands are answered without a search.
ENGINE_EXPORT auto check_nav_reachable(const nav_world& world,
                                       const math::vec3& from,
                                       const math::vec3& to,
                                       const nav_query_filter& filter = {}) -> nav_reachability;

/// A point of the mesh within @p radius of @p center across x and z, on the island under @p center, every square metre
/// as likely as another; @p seed 0 picks one at random, another the same point each time.
ENGINE_EXPORT auto find_nav_random_point(const nav_world& world,
                                         const math::vec3& center,
                                         float radius,
                                         const nav_query_filter& filter = {},
                                         uint64_t seed = 0) -> hpp::optional<nav_hit>;

/// The nearest edge of the mesh within @p max_distance of @p point, which is on the mesh; none without one.
ENGINE_EXPORT auto find_nav_nearest_edge(const nav_world& world,
                                         const math::vec3& point,
                                         float max_distance,
                                         const nav_query_filter& filter = {}) -> hpp::optional<nav_hit>;

/**
 * @brief Where the ray from @p origin along @p direction first meets @p agent_type's mesh, within @p max_distance: a
 * click on the mesh in a view, without colliders. Its normal is the ground's.
 */
ENGINE_EXPORT auto pick_nav_mesh(const nav_world& world,
                                 uint32_t agent_type,
                                 const math::vec3& origin,
                                 const math::vec3& direction,
                                 float max_distance) -> hpp::optional<nav_hit>;

/// The project's area of @p polygon of @p agent_type's mesh, the overlay's when one gives it one.
ENGINE_EXPORT auto get_nav_polygon_area(const nav_world& world, uint32_t agent_type, uint64_t polygon) -> uint8_t;

/**
 * @class nav_path_request
 * @brief A path search asked for from any thread and answered at the commit point. Nothing waits for it: the asker
 * polls is_done.
 */
class ENGINE_EXPORT nav_path_request
{
public:
    nav_path_request(const math::vec3& from, const math::vec3& to, const nav_query_filter& filter);

    /// Whether the path is in; it then never changes.
    auto is_done() const -> bool;
    /// The path; read it once is_done.
    auto get_path() const -> const nav_path&;
    /// Drops the request: it is not answered if it was not yet.
    void cancel();
    auto is_cancelled() const -> bool;

    /// The agent type whose mesh it searches.
    auto get_agent_type() const -> uint32_t;

    /// Answers the request on the calling thread, which may query @p world.
    void answer(const nav_world& world);

private:
    math::vec3 from_;
    math::vec3 to_;
    nav_query_filter filter_;
    nav_path path_;
    std::atomic<bool> done_{false};
    std::atomic<bool> cancelled_{false};
};

} // namespace unravel
