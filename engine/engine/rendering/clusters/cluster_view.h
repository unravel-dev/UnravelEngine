#pragma once
#include <engine/engine_export.h>
#include <engine/rendering/raster_tiles.h>

#include <hpp/optional.hpp>

#include <math/math.h>

#include <array>
#include <cstdint>

namespace unravel
{
class camera;
class packed_cluster;
enum class cull_type : std::uint32_t;

/// How far off the positions of a cluster may be, in its steps, how much of what adds up to a place in clip space the shaders may
/// round away, and how much of a place in pixels. MIRRORED by clusters/clusters.sh.
constexpr float cluster_half_step = 0.505f;
constexpr float cluster_place_rounding = 5.0e-7f;
constexpr float cluster_pixel_rounding = 1.0e-6f;

/// A sphere as the shaders read it.
struct cluster_sphere
{
    float center[3] = {0.0f, 0.0f, 0.0f};
    float radius = 0.0f;
};

/// A box along the axes of a mesh as the shaders read it: its center, and half of its sizes in steps of a power of two, a byte for
/// each axis from x in the lowest on and the step's exponent, that of a float, in the highest.
struct cluster_box
{
    float center[3] = {0.0f, 0.0f, 0.0f};
    uint32_t half_sizes = 0;

    /// The one that holds @p box, with one step to two of room on every side: one that ends where its triangles do may be taken for
    /// hidden behind them.
    ENGINE_EXPORT static auto make(const math::bbox& box) -> cluster_box;

    auto get_center() const -> math::vec3
    {
        return {center[0], center[1], center[2]};
    }
    auto get_half_sizes() const -> math::vec3
    {
        const math::vec3 steps(float(half_sizes & 0xFFu), float((half_sizes >> 8u) & 0xFFu), float((half_sizes >> 16u) & 0xFFu));
        return steps * math::uintBitsToFloat((half_sizes >> 24u) << 23u);
    }
    auto get_bounds() const -> math::bbox
    {
        const math::vec3 middle = get_center();
        const math::vec3 reach = get_half_sizes();
        return {middle - reach, middle + reach};
    }
};

/// A cluster_box among the offsets from the view origin, where it may be turned and skewed.
struct cluster_placed_box
{
    math::vec3 center{0.0f};
    /// From the center to the middle of the side along each axis of the mesh.
    std::array<math::vec3, 3> half_edges{};
};

/// The directions the triangles of a cluster face, a cone around an axis, as the shaders read it: a signed byte for each part of
/// the axis and, highest, for the cutoff, the sine of the widest angle between a triangle's normal and the axis. A value is a
/// 127th of its byte.
struct cluster_cone
{
    /// The one that no view sees the backs of: a cutoff of 1 and no axis.
    static constexpr uint32_t no_cone = 127u << 24u;

    uint32_t packed = no_cone;

    auto get_axis() const -> math::vec3
    {
        return {get_part(0), get_part(1), get_part(2)};
    }
    auto get_cutoff() const -> float
    {
        return get_part(3);
    }

private:
    auto get_part(uint32_t part) const -> float
    {
        return float(std::int8_t(packed >> (part * 8u))) / 127.0f;
    }
};

/// The target a view draws its clusters into, which decides the triangles that show in it.
struct ENGINE_EXPORT cluster_raster
{
    /// From offsets from the view origin to clip space, as the draws take it, jitter and all.
    math::mat4 view_proj{1.0f};
    /// In pixels.
    math::vec2 size{0.0f};
    /// How far the rasterizer may move the corner of a triangle (gfx::device_caps::max_corner_move).
    float slack = 0.0f;
    /// The part of it that is drawn, for a view without perspective. None for all of it.
    hpp::optional<raster_part> part;

    /// Calls @p visit with the first and the number of pixels of each block of rows that something is drawn in: (first, count). They
    /// count in rows from the least y of clip space on.
    template<typename Visitor>
    void for_each_drawn_range(Visitor&& visit) const
    {
        const auto width = uint32_t(size.x);
        const auto height = uint32_t(size.y);
        if(!part)
        {
            visit(0u, width * height);
            return;
        }
        const uint32_t tile_row = height / raster_tiles::side * width;
        part->tiles.for_each_band(
            [&](uint32_t row, uint32_t count)
            {
                visit((raster_tiles::side - row - count) * tile_row, count * tile_row);
            });
    }

    /// The one of this device.
    static auto make(const math::mat4& view_proj, const math::vec2& size) -> cluster_raster;
};

/**
 * @brief Tells which triangles of a cluster a pixel may show, from the positions that packed_cluster gives: not those that turn
 *        their culled side, lie outside of the target or miss the center of every pixel. MIRROR of
 *        clusters/cs_cluster_triangles.eshader.
 */
class ENGINE_EXPORT cluster_triangle_test
{
public:
    /**
     * @param world The matrix to offsets from the view origin.
     * @param culled_winding get_culled_winding() of its draw.
     */
    cluster_triangle_test(const cluster_raster& raster,
                          const math::mat4& world,
                          const packed_cluster& cluster,
                          float culled_winding);

    /// Where @p position lands, in pixels from the corner where clip space has its least x and y. Nowhere for a cluster that
    /// reaches behind the eye.
    auto place(const math::vec3& position) const -> math::vec2;
    /// Whether a pixel may show the triangle whose corners place() puts at @p a, @p b and @p c.
    auto shows(const math::vec2& a, const math::vec2& b, const math::vec2& c) const -> bool;

private:
    /// How far from where place() puts it the rasterizer may put a corner in @p box, along x and y. Negative where the box reaches
    /// behind the eye.
    /// @param position_error How far off a position may be along each axis of the mesh.
    auto get_corner_slack(const cluster_raster& raster, const math::bbox& box, const math::vec3& position_error) const -> float;

    math::vec2 size_{0.0f};
    float culled_winding_ = 0.0f;
    /// The rows of the matrix from positions of the mesh to clip space, but for the one that gives z.
    math::vec4 row_x_{0.0f};
    math::vec4 row_y_{0.0f};
    math::vec4 row_w_{0.0f};
    /// get_corner_slack() of the cluster: negative where all its triangles may show.
    float slack_ = 0.0f;
};

/// The sign of the winding on the target, positive for counter-clockwise, that a draw whose state culls @p cull leaves out; 0 for none.
auto get_culled_winding(cull_type cull) -> float;

/**
 * @brief What decides the clusters a view draws (cluster_mesh): what it sees, and how large an error shows in it.
 *
 * Positions are offsets from the view origin of the camera that draws. MIRROR of ClusterTimesAllowed in clusters/clusters.sh
 * and is_seen in clusters/cluster_tests.sh: the CPU decides for each range of clusters, and the graphics card for each chunk of
 * those and each cluster of these.
 */
struct cluster_view
{
    /// What the positions are offsets from.
    math::vec3 origin{0.0f};
    /// Facing out: a point outside of one is outside the view.
    std::array<math::vec4, 6> planes{};
    /// Where the view looks from: its eye and 1, or for an orthographic view the direction to look back in and 0.
    math::vec4 viewpoint{0.0f, 0.0f, 0.0f, 1.0f};
    /// The size of an error of one unit at a distance of one, in units of the largest error allowed. At any distance,
    /// for an orthographic view.
    float error_scale = 1.0f;
    /// Nothing counts as nearer than this. 0 for an orthographic view.
    float near_distance = 0.0f;
    cluster_raster raster;

    /// The view of what @p culling_cam sees that @p cam draws around its own position, @p size pixels large. An error shows once
    /// it is larger than @p allowed_pixels.
    ENGINE_EXPORT static auto make(const camera& culling_cam, const camera& cam, const usize32_t& size, float allowed_pixels)
        -> cluster_view;

    /**
     * @brief The view of a map that sees @p frustum, its values offsets from @p origin.
     * @param viewpoint cluster_view::viewpoint.
     * @param error_scale cluster_view::error_scale.
     * @param near_distance cluster_view::near_distance.
     */
    ENGINE_EXPORT static auto make(const math::frustum& frustum,
                                   const math::vec3& origin,
                                   const math::vec4& viewpoint,
                                   float error_scale,
                                   float near_distance,
                                   const cluster_raster& raster) -> cluster_view;

    /// How far @p center is from the eye; means nothing for an orthographic view.
    auto get_distance(const math::vec3& center) const -> float
    {
        return math::distance(center, math::vec3(viewpoint));
    }
    /// How many times the view's allowance an error of @p error is at @p distance from the eye: it shows where that is more than 1.
    auto get_times_allowed(float distance, float error) const -> float
    {
        return error * error_scale / (near_distance > 0.0f ? math::max(distance, near_distance) : 1.0f);
    }
    /// Whether an error of @p error, within the sphere at @p center of radius @p radius, shows.
    auto shows_error(const math::vec3& center, float radius, float error) const -> bool
    {
        return get_times_allowed(get_distance(center) - radius, error) > 1.0f;
    }
    /// Whether the view may see any of @p box: no plane has all of it outside, and it lies in the part of the target that is drawn.
    ENGINE_EXPORT auto sees(const cluster_placed_box& box) const -> bool;
};

/**
 * @brief Where a draw is looked at from, in the space of its mesh, to leave out the clusters that turn only culled sides
 *        there. In that space a scaled, skewed or mirrored draw needs no case of its own.
 *
 * MIRROR of ClusterFacesAway in clusters/clusters.sh and get_facing in clusters/cluster_cull.sh.
 */
struct cluster_facing
{
    /// cluster_view::viewpoint in that space, negated for a draw that shows the backs of the mesh's triangles. All 0 for
    /// one that shows both sides, which leaves out nothing.
    math::vec4 viewpoint{0.0f};

    /// @param cull The faces the state of the draw at @p world culls (get_drawn_cull).
    ENGINE_EXPORT static auto make(const cluster_view& view, const math::mat4& world, cull_type cull) -> cluster_facing;

    /// Whether only culled sides can be seen of a cluster's triangles, which lie in @p bounds and face as @p cone says.
    auto is_away(const cluster_box& bounds, const cluster_cone& cone) const -> bool
    {
        const math::vec3 look = bounds.get_center() * viewpoint.w - math::vec3(viewpoint);
        // What a point of the box may differ in from its center: by half the diagonal at most, or by the box's reach along the axis and
        // what the cutoff takes of the longer look. The second is next to nothing for what is flat and faces one way, however large.
        const math::vec3 half_sizes = bounds.get_half_sizes();
        const float radius = math::length(half_sizes);
        const float reach = math::min(radius, math::dot(half_sizes, math::abs(cone.get_axis())) + cone.get_cutoff() * radius);
        return math::dot(look, cone.get_axis()) > cone.get_cutoff() * math::length(look) + reach * math::abs(viewpoint.w);
    }
};

/// Where a mesh stands, for the boxes of its clusters and the spheres of their groups.
struct cluster_placement
{
    /// To offsets from the view origin.
    math::mat4 world{1.0f};
    /// The most the matrix stretches a direction: what radii and errors grow by.
    float scale = 1.0f;

    ENGINE_EXPORT static auto make(const math::mat4& world, const math::vec3& origin) -> cluster_placement;

    auto get_center(const cluster_sphere& sphere) const -> math::vec3
    {
        return math::vec3(world * math::vec4(sphere.center[0], sphere.center[1], sphere.center[2], 1.0f));
    }
    ENGINE_EXPORT auto place(const cluster_box& box) const -> cluster_placed_box;
};

} // namespace unravel
