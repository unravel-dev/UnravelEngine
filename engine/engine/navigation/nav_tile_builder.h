#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_sources.h>
#include <engine/navigation/nav_tile_graph.h>

#include <math/math.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/// The milliseconds from @p start to now, as the build stats count them.
inline auto get_nav_milliseconds_since(std::chrono::steady_clock::time_point start) -> float
{
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

/**
 * @struct nav_area_mark
 * @brief A shape that sets the area of the ground inside it, before the agent's radius is eroded: a Nav Area volume, or
 * a standing obstacle (Not Walkable), whose edge the radius then keeps agents away from like any wall.
 */
struct nav_area_mark
{
    enum class shape_kind : uint8_t
    {
        /// A convex footprint across x and z, between two heights.
        convex,
        /// An upright cylinder standing on its base.
        cylinder,
    };

    shape_kind shape = shape_kind::convex;
    /// Convex: the footprint's corners, in order around it, in world x and z.
    std::vector<math::vec2> footprint;
    /// Convex: the heights it reaches from and to.
    float min_y = 0.0f;
    float max_y = 0.0f;
    /// Cylinder: the centre of its base, its radius and its height.
    math::vec3 base{0.0f};
    float radius = 0.0f;
    float height = 0.0f;
    /// The project's area it sets (nav_area).
    uint8_t area = nav_area::not_walkable;

    /// A box turned about the y axis by @p yaw radians, as a convex mark.
    static auto make_box(const math::vec3& center, const math::vec3& half_extents, float yaw,
                         uint8_t area = nav_area::not_walkable) -> nav_area_mark;

    /// The height it reaches down to.
    auto get_bottom() const -> float;
    /// The height it reaches up to.
    auto get_top() const -> float;
    /// Where it reaches, in world space; an empty box for a convex mark with no footprint.
    auto get_bounds() const -> math::bbox;
};

/**
 * @struct nav_link_source
 * @brief A Nav Link as the tile builds read it, in world space. The tile its start lies in adds it; its end lands in
 * that tile or a neighbouring one.
 */
struct nav_link_source
{
    math::vec3 start{0.0f};
    math::vec3 end{0.0f};
    /// Across, in metres: 0 joins two points, wider joins two edges, with a link every agent's width along them.
    float width = 0.0f;
    /// Whether agents cross it from the end back to the start too.
    bool two_way = true;
    /// The project's area it costs as (nav_area).
    uint8_t area = nav_area::jump;
    nav_link_traversal traversal = nav_link_traversal::walk;
    /// The number the mesh's links carry for it (get_nav_link_id); never 0.
    uint32_t id = 0;
};

/// A drop or a jump a tile build looked at for Generate Links: made, or not and why.
struct nav_link_candidate
{
    math::vec3 start{0.0f};
    math::vec3 end{0.0f};
    nav_link_traversal traversal = nav_link_traversal::drop;
    bool is_made = false;
    /// Why it was not made, as a sentence; empty when it was.
    std::string reason;
};

/// Everything one tile build reads: it holds no reference into the scene.
struct nav_tile_input
{
    nav_build_config config;
    nav_tile_coord coord;
    /// The heights the tile covers: its volume's.
    float min_y = -1000.0f;
    float max_y = 1000.0f;
    /// The sources that reach the tile and its border, for a build from geometry.
    std::vector<nav_source> sources;
    /// The tile's voxel cache, for a rebuild that skips gathering and rasterizing; null to build from the sources.
    std::shared_ptr<const std::vector<uint8_t>> voxel_cache;
    /// Areas and obstacles, marked before erosion.
    std::vector<nav_area_mark> marks;
    /// The Nav Links whose start lies in the tile, across x and z.
    std::vector<nav_link_source> links;
    /// What a metre of each of the project's areas costs, by area, for the tile's graph; an area past the list costs 1.
    std::vector<float> area_costs;
    /// Whether a build from geometry keeps a voxel cache in its output, for later rebuilds.
    bool keep_voxel_cache = false;
    /// Whether the output keeps what each stage made (nav_tile_stages), for the editor's Tile Stage View.
    bool capture_stages = false;
};

/// What a tile build did: its counts and how long each stage took.
struct nav_tile_stats
{
    uint32_t source_count = 0;
    uint32_t triangle_count = 0;
    uint32_t span_count = 0;
    uint32_t region_count = 0;
    uint32_t contour_count = 0;
    uint32_t polygon_count = 0;
    uint32_t vertex_count = 0;
    uint32_t detail_triangle_count = 0;
    /// Links the tile holds (the Nav Links that start in it and those Generate Links made), and those Generate Links
    /// made.
    uint32_t link_count = 0;
    uint32_t generated_link_count = 0;
    /// Bytes of the Detour tile and of the compressed voxel cache.
    uint32_t data_bytes = 0;
    uint32_t voxel_cache_bytes = 0;
    /// Milliseconds per stage, and in all.
    float extract_ms = 0.0f;
    float rasterize_ms = 0.0f;
    float compact_ms = 0.0f;
    float mark_ms = 0.0f;
    float regions_ms = 0.0f;
    float contours_ms = 0.0f;
    float polygons_ms = 0.0f;
    float detail_ms = 0.0f;
    float links_ms = 0.0f;
    float create_ms = 0.0f;
    float graph_ms = 0.0f;
    float total_ms = 0.0f;
    /// Whether it started from the voxel cache.
    bool from_voxel_cache = false;
    /// Whether the tile's geometry reached higher than a tile's voxels hold above its lowest point, and what lay
    /// above was left out.
    bool height_clipped = false;
};

/**
 * @struct nav_tile_stages
 * @brief What each stage of one tile build made, in world space: the walkable voxels with their areas, the regions,
 * the contours, the polygons and the detail triangles. Kept only when the input asks (capture_stages).
 */
struct nav_tile_stages
{
    /// The top of a walkable voxel column with its area (nav_area), or its region from 1.
    struct cell
    {
        math::vec3 top{0.0f};
        uint16_t value = 0;
    };
    /// A closed outline with its region (contours) or its area (polygons).
    struct outline
    {
        std::vector<math::vec3> points;
        uint16_t value = 0;
    };

    /// A source the tile read, and the triangles it gave inside the tile and its border.
    struct source
    {
        hpp::uuid entity;
        uint32_t part = 0;
        nav_source_kind kind = nav_source_kind::box;
        uint32_t triangles = 0;
    };

    std::vector<source> sources;
    /// The voxel size across and up, in metres.
    float cell_size = 0.0f;
    float cell_height = 0.0f;
    /// After marking, before the agent's radius is eroded: every walkable voxel top.
    std::vector<cell> voxels;
    /// After the regions: every voxel top that is in a region, with its region.
    std::vector<cell> regions;
    std::vector<outline> contours;
    std::vector<outline> polygons;
    /// Three points to a triangle.
    std::vector<math::vec3> detail;
    /// The drops and jumps Generate Links looked at, made or not.
    std::vector<nav_link_candidate> links;
};

/// A finished tile build.
struct nav_tile_output
{
    nav_tile_coord coord;
    /// The Detour tile, as dtCreateNavMeshData made it; empty when nothing in the tile is walkable.
    std::vector<uint8_t> data;
    /// The cache the build started from, or the one it made (keep_voxel_cache); null without one.
    std::shared_ptr<const std::vector<uint8_t>> voxel_cache;
    /// The tile's graph, for searches between tiles far apart; null when the tile is empty.
    std::shared_ptr<const nav_tile_graph> graph;
    nav_tile_stats stats;
    /// What each stage made, when the input asked for it; null otherwise.
    std::shared_ptr<const nav_tile_stages> stages;
    /// Why the build failed, as a sentence; empty when it did not.
    std::string error;
};

/**
 * @class nav_tile_job
 * @brief One tile build, run a stage at a time: gather triangles, rasterize, compact (and cache), mark, regions,
 * contours, polygons, detail, Detour data, and the tile's graph.
 *
 * Every kind of build runs it: the editor's bake, a rebuild in play, a procedural level and a deploy's cook. A worker
 * runs it to the end; a single-threaded player runs stages until its frame budget is spent. The stages read only the
 * input, so the same input gives the same bytes on any thread.
 */
class ENGINE_EXPORT nav_tile_job
{
public:
    explicit nav_tile_job(nav_tile_input input);
    ~nav_tile_job();
    nav_tile_job(const nav_tile_job&) = delete;
    auto operator=(const nav_tile_job&) -> nav_tile_job& = delete;

    /// Runs the next stage. Returns whether stages remain.
    auto step() -> bool;

    /// Runs every stage that remains.
    void run();

    auto is_done() const -> bool;

    auto get_input() const -> const nav_tile_input&;

    /// The result; complete once is_done.
    auto get_output() -> nav_tile_output&;

private:
    struct state;
    std::unique_ptr<state> state_;
};

/// Builds a tile from start to end on the calling thread.
ENGINE_EXPORT auto build_nav_tile(nav_tile_input input) -> nav_tile_output;

/// Routes the library's assert failures to the engine's log (builds with asserts on). Safe to call more than once.
ENGINE_EXPORT void install_nav_library_hooks();

} // namespace unravel
