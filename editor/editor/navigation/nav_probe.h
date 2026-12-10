#pragma once

#include <context/context.hpp>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_tile_builder.h>

#include <graphics/debugdraw.h>

#include <entt/entity/entity.hpp>
#include <hpp/optional.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{
class camera;
class nav_world;

/// What the Path Probe does with a click on the mesh.
enum class nav_probe_mode : uint8_t
{
    /// Clicks set the start and the end of a path, which the card measures.
    path,
    /// A click lights up everything reachable from the point and dims the rest.
    reach,
    /// Hovering reads the polygon under the mouse; a click opens the Tile Stage View of its tile.
    inspect,
    /// Clicks place a Nav Link from one point to the next; the mesh's links show, and the links Generate Links tried
    /// in the tile clicked, with why each was rejected.
    links,
};

/// The stage of a tile build the Tile Stage View draws.
enum class nav_tile_stage : uint8_t
{
    none,
    voxels,
    regions,
    contours,
    polygons,
    detail,
};

/// The name the Tile Stage View gives @p stage.
auto get_nav_tile_stage_name(nav_tile_stage stage) -> const char*;

/// What the mesh is at a point: what Inspect reads under the mouse.
struct nav_point_report
{
    math::vec3 position{0.0f};
    nav_tile_coord tile;
    uint64_t polygon = 0;
    /// The project's area, a cost overlay's in play, its name and what a metre of it costs.
    uint8_t area = 0;
    std::string area_name;
    float cost = 1.0f;
    uint32_t island = 0;
    /// The island's polygons and square metres.
    size_t island_polygons = 0;
    float island_area = 0.0f;
    /// The volume whose tile holds the polygon.
    entt::entity volume = entt::null;
    std::string volume_name;
};

/// A source a tile read, as the Tile Stage View lists it.
struct nav_tile_source_report
{
    entt::entity entity = entt::null;
    std::string name;
    std::string kind;
    uint32_t triangles = 0;
};

/// The Tile Stage View's numbers: the tile in the world, and a build of it from its volume's plan with every stage.
struct nav_tile_report
{
    uint32_t agent_type = 0;
    nav_tile_coord coord;
    /// The world's tile there: whether there is one, its polygons and bytes.
    bool in_world = false;
    uint32_t polygons = 0;
    size_t bytes = 0;
    /// The volume whose plan builds the tile.
    entt::entity volume = entt::null;
    std::string volume_name;
    /// Why there is no build to show, or why the build failed, as a sentence; empty when it built.
    std::string error;
    /// Whether the build ran: stats and stages hold it.
    bool is_built = false;
    nav_tile_stats stats;
    std::vector<nav_tile_source_report> sources;
    std::shared_ptr<const nav_tile_stages> stages;
};

/**
 * @class nav_probe
 * @brief The Path Probe: measures paths, reachability and the mesh under the mouse in the Scene view, in edit mode and
 * in play, and opens the Tile Stage View of a tile. The tool card (path_probe_tool) and the MCP tools call the same
 * functions, so an agent reads the numbers a person reads.
 */
class nav_probe
{
public:
    nav_probe();
    ~nav_probe();
    nav_probe(const nav_probe&) = delete;
    auto operator=(const nav_probe&) -> nav_probe& = delete;

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    // The editor functions the card and the MCP tools share.

    /// The path from @p from to @p to with @p filter over the editor's world; whether it is complete.
    static auto find_path(rtti::context& ctx, const math::vec3& from, const math::vec3& to, const nav_query_filter& filter,
                          nav_path& out) -> bool;
    /// What the mesh of @p agent_type is at @p point, sampled within @p max_distance; none off the mesh.
    static auto inspect_point(rtti::context& ctx, uint32_t agent_type, const math::vec3& point, float max_distance = 1.0f)
        -> hpp::optional<nav_point_report>;
    /// The islands of @p agent_type's mesh, the largest first.
    static auto get_islands(rtti::context& ctx, uint32_t agent_type) -> std::vector<nav_island>;
    /// The tile of @p agent_type at @p coord, built from its volume's plan with every stage, on the calling thread.
    static auto make_tile_report(rtti::context& ctx, uint32_t agent_type, const nav_tile_coord& coord) -> nav_tile_report;
    /// The tile that holds @p point on the world's grid.
    static auto get_tile_at(rtti::context& ctx, const math::vec3& point) -> nav_tile_coord;
    /// The names of the project's areas, the built-in ones when it has none.
    static auto get_area_names(rtti::context& ctx) -> std::vector<std::string>;

    // The card's state.

    auto is_active() const -> bool
    {
        return is_active_;
    }
    /// Shows or hides the tool; hiding it lets the overlay show every island again.
    void set_active(rtti::context& ctx, bool active);

    auto get_mode() const -> nav_probe_mode
    {
        return mode_;
    }
    void set_mode(rtti::context& ctx, nav_probe_mode mode);

    /// The agent type and the areas kept off that every probe uses.
    auto get_filter() const -> const nav_query_filter&
    {
        return filter_;
    }
    void set_filter(const nav_query_filter& filter);

    /// Path: the ends clicked, and the path between them, found again when the mesh changes.
    void set_path_start(const hpp::optional<math::vec3>& point);
    void set_path_end(const hpp::optional<math::vec3>& point);
    auto get_path_start() const -> const hpp::optional<math::vec3>&
    {
        return path_start_;
    }
    auto get_path_end() const -> const hpp::optional<math::vec3>&
    {
        return path_end_;
    }
    auto get_path() const -> const nav_path&
    {
        return path_;
    }

    /// Reach: the point clicked and what the mesh is there; none until a click lands on the mesh.
    void set_reach_point(const hpp::optional<math::vec3>& point);
    auto get_reach() const -> const hpp::optional<nav_point_report>&
    {
        return reach_;
    }

    /// Inspect: the point under the mouse, or none.
    void set_hover(rtti::context& ctx, const hpp::optional<math::vec3>& point);
    auto get_hover() const -> const hpp::optional<nav_point_report>&
    {
        return hover_;
    }

    /// Links: where the link being placed starts; none until the first click.
    void set_link_start(rtti::context& ctx, const hpp::optional<math::vec3>& point);
    auto get_link_start() const -> const hpp::optional<math::vec3>&
    {
        return link_start_;
    }
    /// Links: the point of the mesh under the mouse, which picks the candidate the card explains.
    void set_link_hover(const hpp::optional<math::vec3>& point)
    {
        link_hover_ = point;
    }
    /// Links: the candidate of the tile shown whose start is nearest the mouse, within 1.5 m; null for none.
    auto get_hovered_candidate() const -> const nav_link_candidate*;

    /// Opens the Tile Stage View of the tile at @p coord: its build runs on a worker and shows when it is done.
    void open_tile(rtti::context& ctx, const nav_tile_coord& coord);
    /// Opens the Tile Stage View of a tile already built into @p report, as make_tile_report gives it.
    void show_tile(nav_tile_report report);
    void close_tile();
    /// The tile shown; null while none is open.
    auto get_tile_report() const -> const nav_tile_report*;
    auto is_tile_building() const -> bool;
    auto get_stage() const -> nav_tile_stage
    {
        return stage_;
    }
    void set_stage(nav_tile_stage stage)
    {
        stage_ = stage;
    }

    /// Finds the path and the reach again when the mesh changed, takes a finished tile build, and tells the overlay
    /// which island to light. Once a frame while the tool shows.
    void update(rtti::context& ctx);

    /// Draws the path, the points, the polygon under the mouse, the tile shown and its stage.
    void draw(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd);

private:
    struct tile_build;

    void draw_path(rtti::context& ctx, gfx::dd_raii& dd);
    void draw_polygon(rtti::context& ctx, uint64_t polygon, uint32_t color, gfx::dd_raii& dd);
    void draw_tile(rtti::context& ctx, gfx::dd_raii& dd);
    void draw_tile_square(rtti::context& ctx, gfx::dd_raii& dd);
    void draw_stage(rtti::context& ctx, gfx::dd_raii& dd);
    void draw_links(rtti::context& ctx, gfx::dd_raii& dd);

    bool is_active_ = false;
    nav_probe_mode mode_ = nav_probe_mode::path;
    nav_query_filter filter_;
    hpp::optional<math::vec3> path_start_;
    hpp::optional<math::vec3> path_end_;
    nav_path path_;
    hpp::optional<math::vec3> reach_point_;
    hpp::optional<nav_point_report> reach_;
    hpp::optional<nav_point_report> hover_;
    hpp::optional<math::vec3> link_start_;
    hpp::optional<math::vec3> link_hover_;
    /// What the path and the reach were found over: when any of it changes they are found again.
    uint64_t seen_revision_ = ~0ull;
    uint64_t seen_epoch_ = ~0ull;
    size_t seen_overlays_ = ~size_t(0);
    bool is_stale_ = true;

    std::shared_ptr<tile_build> tile_;
    nav_tile_stage stage_ = nav_tile_stage::polygons;
};

} // namespace unravel
