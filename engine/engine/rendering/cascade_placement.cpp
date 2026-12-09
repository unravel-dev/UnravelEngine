#include "cascade_placement.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace unravel
{
namespace shadow
{
namespace
{

/// Bisection steps for a reach: far below a micrometre at any Shadow Distance.
constexpr int CASCADE_REACH_STEPS = 48;
/// A crop's half width rounds up to a sixteenth of a metre, and while stabilized to a 64th of a metre of scale.
constexpr double CASCADE_HALF_SIZE_ROUNDING = 16.0;
constexpr double CASCADE_SCALE_QUANTIZER = 64.0;
/// Largest share of the Shadow Distance the last cascade's fade starts at: the fade keeps a width.
constexpr float CASCADE_FADE_START_MAX = 0.999f;
/// Smallest map edge the placement reasons about, in texels.
constexpr std::uint32_t CASCADE_MIN_MAP_SIZE = 16;
/// Smallest Near Plane, in metres: the logarithmic split divides by it.
constexpr double CASCADE_MIN_NEAR_PLANE = 0.001;

/// The camera's lens: the half extents of the view at unit depth.
struct cascade_lens
{
    double half_width = 0.0;
    double half_height = 0.0;
};

/// Light-space bounds of a section of the view.
struct cascade_section_bounds
{
    double min[3] = {std::numeric_limits<double>::max(),
                     std::numeric_limits<double>::max(),
                     std::numeric_limits<double>::max()};
    double max[3] = {std::numeric_limits<double>::lowest(),
                     std::numeric_limits<double>::lowest(),
                     std::numeric_limits<double>::lowest()};

    /// Half of the larger of the section's widths across the map.
    auto get_half_extent() const -> double
    {
        return 0.5 * std::max(max[0] - min[0], max[1] - min[1]);
    }

    auto get_center(int axis) const -> double
    {
        return 0.5 * (min[axis] + max[axis]);
    }
};

/// An affine map in bx layout, in double: a point p maps to p * linear + move.
struct cascade_affine
{
    double linear[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    double move[3] = {0.0, 0.0, 0.0};

    static auto from(const float* matrix) -> cascade_affine
    {
        cascade_affine affine;
        for(int row = 0; row < 3; ++row)
        {
            for(int column = 0; column < 3; ++column)
            {
                affine.linear[row][column] = double(matrix[row * 4 + column]);
            }
            affine.move[row] = double(matrix[12 + row]);
        }
        return affine;
    }

    void apply(const double point[3], double out[3]) const
    {
        for(int column = 0; column < 3; ++column)
        {
            out[column] = point[0] * linear[0][column] + point[1] * linear[1][column] + point[2] * linear[2][column] +
                          move[column];
        }
    }

    /// The map back; the identity for a map that flattens space.
    auto get_inverse() const -> cascade_affine
    {
        const auto& m = linear;
        const double cofactors[3][3] = {{m[1][1] * m[2][2] - m[1][2] * m[2][1],
                                         m[0][2] * m[2][1] - m[0][1] * m[2][2],
                                         m[0][1] * m[1][2] - m[0][2] * m[1][1]},
                                        {m[1][2] * m[2][0] - m[1][0] * m[2][2],
                                         m[0][0] * m[2][2] - m[0][2] * m[2][0],
                                         m[0][2] * m[1][0] - m[0][0] * m[1][2]},
                                        {m[1][0] * m[2][1] - m[1][1] * m[2][0],
                                         m[0][1] * m[2][0] - m[0][0] * m[2][1],
                                         m[0][0] * m[1][1] - m[0][1] * m[1][0]}};
        const double determinant = m[0][0] * cofactors[0][0] + m[0][1] * cofactors[1][0] + m[0][2] * cofactors[2][0];
        cascade_affine inverse;
        if(!(std::abs(determinant) > 1e-12))
        {
            return inverse;
        }
        for(int row = 0; row < 3; ++row)
        {
            for(int column = 0; column < 3; ++column)
            {
                inverse.linear[row][column] = cofactors[row][column] / determinant;
            }
        }
        for(int column = 0; column < 3; ++column)
        {
            inverse.move[column] = -(move[0] * inverse.linear[0][column] + move[1] * inverse.linear[1][column] +
                                     move[2] * inverse.linear[2][column]);
        }
        return inverse;
    }
};

/// A plane of camera space: a point p lies on its inner side where dot(normal, p) + offset >= 0.
struct cascade_clip_plane
{
    double normal[3] = {0.0, 0.0, 0.0};
    double offset = 0.0;

    auto get_distance(const double point[3]) const -> double
    {
        return normal[0] * point[0] + normal[1] * point[1] + normal[2] * point[2] + offset;
    }
};

/// A convex polygon of camera space: a box's face, cut by planes.
struct cascade_polygon
{
    static constexpr int max_points = 16;
    double points[max_points][3] = {};
    int count = 0;

    void push(const double point[3])
    {
        if(count < max_points)
        {
            std::copy(point, point + 3, points[count]);
            ++count;
        }
    }
};

/// The part of @p polygon on the inner side of @p plane, into @p out.
void clip_cascade_polygon(const cascade_polygon& polygon, const cascade_clip_plane& plane, cascade_polygon& out)
{
    out.count = 0;
    for(int index = 0; index < polygon.count; ++index)
    {
        const double* from = polygon.points[index];
        const double* to = polygon.points[(index + 1) % polygon.count];
        const double from_distance = plane.get_distance(from);
        const double to_distance = plane.get_distance(to);
        if(from_distance >= 0.0)
        {
            out.push(from);
        }
        if((from_distance >= 0.0) != (to_distance >= 0.0))
        {
            const double share = from_distance / (from_distance - to_distance);
            const double crossing[3] = {from[0] + (to[0] - from[0]) * share,
                                        from[1] + (to[1] - from[1]) * share,
                                        from[2] + (to[2] - from[2]) * share};
            out.push(crossing);
        }
    }
}

/// Share of a crop's half width that receivers can use on a map of @p map_size texels: the shaders' edge band on each
/// side, half the step a snap moves the crop by (cascade_snap_texels) and a texel and a half for the filter.
auto get_cascade_usable_share(std::uint32_t map_size) -> double
{
    const double texels = double(std::max(map_size, CASCADE_MIN_MAP_SIZE));
    const double margin_texels = 0.5 * double(cascade_snap_texels) + 1.5;
    // A texel is 2 / texels of the half width.
    return 1.0 - 2.0 * double(cascade_edge_band) - 2.0 * margin_texels / texels;
}

/// Radius of the sphere around the corners' average of the view section [near_depth, far_depth]: its far corners are
/// the farthest from that centre. The same for every way the camera faces.
auto get_cascade_section_radius(const cascade_lens& lens, double near_depth, double far_depth) -> double
{
    const double spread = lens.half_width * lens.half_width + lens.half_height * lens.half_height;
    const double half_depth = 0.5 * (far_depth - near_depth);
    return std::sqrt(spread * far_depth * far_depth + half_depth * half_depth);
}

/// Light-space bounds of the eight corners of the view section [near_depth, far_depth]: the section is convex, so its
/// corners bound it.
auto get_cascade_section_bounds(const cascade_lens& lens,
                                const float* camera_to_light,
                                double near_depth,
                                double far_depth) -> cascade_section_bounds
{
    cascade_section_bounds bounds;
    for(const double depth : {near_depth, far_depth})
    {
        for(const double side_x : {-1.0, 1.0})
        {
            for(const double side_y : {-1.0, 1.0})
            {
                const double x = side_x * lens.half_width * depth;
                const double y = side_y * lens.half_height * depth;
                for(int axis = 0; axis < 3; ++axis)
                {
                    const double value = x * double(camera_to_light[axis]) + y * double(camera_to_light[4 + axis]) +
                                         depth * double(camera_to_light[8 + axis]) + double(camera_to_light[12 + axis]);
                    bounds.min[axis] = std::min(bounds.min[axis], value);
                    bounds.max[axis] = std::max(bounds.max[axis], value);
                }
            }
        }
    }
    return bounds;
}

/// The six planes of the view section [near_depth, far_depth] in camera space: the near and far depths, then the
/// sides.
void make_cascade_section_planes(const cascade_lens& lens, double near_depth, double far_depth, cascade_clip_plane planes[6])
{
    planes[0] = {{0.0, 0.0, 1.0}, -near_depth};
    planes[1] = {{0.0, 0.0, -1.0}, far_depth};
    planes[2] = {{-1.0, 0.0, lens.half_width}, 0.0};
    planes[3] = {{1.0, 0.0, lens.half_width}, 0.0};
    planes[4] = {{0.0, -1.0, lens.half_height}, 0.0};
    planes[5] = {{0.0, 1.0, lens.half_height}, 0.0};
}

/// The area of receivers' surfaces and its moments: the integrals over that area of light-space x, y and z, of x and y
/// squared, and of view depth. Sums over the surfaces, so they change as little as the surfaces do when the camera
/// moves or turns: a sliver of a surface coming into the view or into a section adds a sliver of area.
struct cascade_area_moments
{
    double area = 0.0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double xx = 0.0;
    double yy = 0.0;
    double depth = 0.0;

    /// Adds @p other's moments times @p weight.
    void add(const cascade_area_moments& other, double weight)
    {
        area += other.area * weight;
        x += other.x * weight;
        y += other.y * weight;
        z += other.z * weight;
        xx += other.xx * weight;
        yy += other.yy * weight;
        depth += other.depth * weight;
    }

    /// Adds the triangle @p a, @p b, @p c (light space) whose corners lie at view depths @p depths.
    void add_triangle(const double a[3], const double b[3], const double c[3], const double depths[3])
    {
        const double ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const double ac[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const double normal[3] = {ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2], ab[0] * ac[1] - ab[1] * ac[0]};
        const double triangle_area =
            0.5 * std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        // A linear quantity averages its corners over a triangle; a square averages their squares and products.
        const auto mean = [](double p, double q, double r)
        {
            return (p + q + r) / 3.0;
        };
        const auto mean_square = [](double p, double q, double r)
        {
            return (p * p + q * q + r * r + p * q + q * r + r * p) / 6.0;
        };
        area += triangle_area;
        x += triangle_area * mean(a[0], b[0], c[0]);
        y += triangle_area * mean(a[1], b[1], c[1]);
        z += triangle_area * mean(a[2], b[2], c[2]);
        xx += triangle_area * mean_square(a[0], b[0], c[0]);
        yy += triangle_area * mean_square(a[1], b[1], c[1]);
        depth += triangle_area * mean(depths[0], depths[1], depths[2]);
    }
};

/// The receivers cut to the view, sorted by depth into sections of equal depth ratios.
struct cascade_receiver_bins
{
    /// View depths where the sections start, and where the last one ends.
    double edges[cascade_receiver_sections + 1] = {};
    /// The area of the receivers' surfaces inside each section; none for a section without any.
    cascade_area_moments moments[cascade_receiver_sections];
};

/// How far the strips' sides lean out per metre down the view: no side runs straight up the view.
constexpr double CASCADE_STRIP_LEAN = 0.25;
/// Most strips the receivers are sorted into besides the whole view: one for each cascade before the last.
constexpr std::uint32_t CASCADE_MAX_STRIPS = max_cascade_count - 1;

/**
 * A strip down the middle of the view, from its top to its bottom: its two sides, |x| <= half width -
 * CASCADE_STRIP_LEAN * y in camera space, leaning out toward the bottom of the view. A side running straight up the
 * view would lie along a face of a box that lines up with the world's axes whenever the camera faced along one, and the
 * whole face would cross it at once; while the camera does not roll, a leaning side lies along such a face only when
 * the camera looks straight up or down, so a face crossing a side comes in a sliver at a time.
 */
struct cascade_strip
{
    cascade_clip_plane sides[2];
};

/// The strip @p half_width wide on each side of the middle of the view, at the view's middle.
auto make_cascade_strip(double half_width) -> cascade_strip
{
    cascade_strip strip;
    strip.sides[0] = {{1.0, -CASCADE_STRIP_LEAN, 0.0}, half_width};
    strip.sides[1] = {{-1.0, -CASCADE_STRIP_LEAN, 0.0}, half_width};
    return strip;
}

/// The receivers sorted into the sections of the view, and into the same sections within each strip.
struct cascade_sorted_receivers
{
    cascade_receiver_bins view;
    /// The area of the receivers' surfaces inside each strip, by section.
    cascade_area_moments strips[CASCADE_MAX_STRIPS][cascade_receiver_sections];
};

/// What sorting the receivers into sections reads.
struct cascade_receiver_sorting
{
    cascade_lens lens;
    double near_depth = 0.0;
    double far_depth = 0.0;
    /// The strips the receivers are sorted into besides the whole view, one for each cascade before the last.
    cascade_strip strips[CASCADE_MAX_STRIPS];
    std::uint32_t strip_count = 0;
    cascade_affine origin_to_camera;
    cascade_affine camera_to_origin;
    cascade_affine camera_to_light;
};

/// The section of [near_depth, far_depth] that view depth @p depth falls in.
auto get_cascade_receiver_section(double depth, double near_depth, double far_depth) -> std::uint32_t
{
    const double share = std::log(std::max(depth, near_depth) / near_depth) / std::log(far_depth / near_depth);
    const double section = std::floor(share * double(cascade_receiver_sections));
    return std::uint32_t(std::clamp(section, 0.0, double(cascade_receiver_sections - 1)));
}

/// The corners of a box, from the origin, in camera space, numbered by their sides (bit 0 x, bit 1 y, bit 2 z).
void get_cascade_receiver_corners(const cascade_receiver& receiver,
                                  const cascade_affine& origin_to_camera,
                                  double corners[8][3])
{
    for(int corner = 0; corner < 8; ++corner)
    {
        const double point[3] = {double((corner & 1) != 0 ? receiver.max[0] : receiver.min[0]),
                                 double((corner & 2) != 0 ? receiver.max[1] : receiver.min[1]),
                                 double((corner & 4) != 0 ? receiver.max[2] : receiver.min[2])};
        origin_to_camera.apply(point, corners[corner]);
    }
}

/// Whether all @p point_count @p points lie on the outer side of one of @p planes: what they bound lies outside them.
auto are_cascade_points_outside(const double (*points)[3],
                                int point_count,
                                const cascade_clip_plane* planes,
                                int plane_count) -> bool
{
    for(int plane = 0; plane < plane_count; ++plane)
    {
        bool all_outside = true;
        for(int point = 0; point < point_count && all_outside; ++point)
        {
            all_outside = planes[plane].get_distance(points[point]) < 0.0;
        }
        if(all_outside)
        {
            return true;
        }
    }
    return false;
}

/// Whether all @p point_count @p points lie on the inner side of each of @p planes.
auto are_cascade_points_inside(const double (*points)[3],
                               int point_count,
                               const cascade_clip_plane* planes,
                               int plane_count) -> bool
{
    for(int plane = 0; plane < plane_count; ++plane)
    {
        for(int point = 0; point < point_count; ++point)
        {
            if(planes[plane].get_distance(points[point]) < 0.0)
            {
                return false;
            }
        }
    }
    return true;
}

/// Where points lie against a strip: all inside it, all outside one of its sides, or across a side.
enum class cascade_strip_side
{
    inside,
    outside,
    across
};

/// Where the @p point_count @p points lie against @p strip; what they bound lies there too.
auto get_cascade_strip_side(const double (*points)[3], int point_count, const cascade_strip& strip)
    -> cascade_strip_side
{
    if(are_cascade_points_outside(points, point_count, strip.sides, 2))
    {
        return cascade_strip_side::outside;
    }
    return are_cascade_points_inside(points, point_count, strip.sides, 2) ? cascade_strip_side::inside
                                                                          : cascade_strip_side::across;
}

/// The six faces of a box, by the corners get_cascade_receiver_corners numbers.
constexpr int cascade_box_faces[6][4] = {{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}};

/// Adds the area of convex camera-space @p polygon to @p moments, in light space.
void add_cascade_polygon_area(cascade_area_moments& moments,
                              const cascade_receiver_sorting& sorting,
                              const cascade_polygon& polygon)
{
    if(polygon.count < 3)
    {
        return;
    }
    double light_points[cascade_polygon::max_points][3];
    double depths[cascade_polygon::max_points];
    for(int point = 0; point < polygon.count; ++point)
    {
        sorting.camera_to_light.apply(polygon.points[point], light_points[point]);
        depths[point] = polygon.points[point][2];
    }
    for(int point = 1; point + 1 < polygon.count; ++point)
    {
        const double triangle_depths[3] = {depths[0], depths[point], depths[point + 1]};
        moments.add_triangle(light_points[0], light_points[point], light_points[point + 1], triangle_depths);
    }
}

/// Adds camera-space @p piece, which lies in section @p section, to that section of the view and of each strip of
/// @p sorting it reaches: cut to the strip where it lies across a side. @p box_sides says where the box it is cut from
/// lies against each strip, so only the pieces of a box across a side are weighed again.
void add_cascade_piece(cascade_sorted_receivers& sorted,
                       const cascade_receiver_sorting& sorting,
                       const cascade_strip_side box_sides[CASCADE_MAX_STRIPS],
                       std::uint32_t section,
                       const cascade_polygon& piece)
{
    if(piece.count < 3)
    {
        return;
    }
    cascade_area_moments moments;
    add_cascade_polygon_area(moments, sorting, piece);
    sorted.view.moments[section].add(moments, 1.0);
    for(std::uint32_t strip = 0; strip < sorting.strip_count; ++strip)
    {
        auto side = box_sides[strip];
        if(side == cascade_strip_side::across)
        {
            side = get_cascade_strip_side(piece.points, piece.count, sorting.strips[strip]);
        }
        if(side == cascade_strip_side::inside)
        {
            sorted.strips[strip][section].add(moments, 1.0);
        }
        else if(side == cascade_strip_side::across)
        {
            cascade_polygon cut = piece;
            cascade_polygon clipped;
            for(const auto& plane : sorting.strips[strip].sides)
            {
                clip_cascade_polygon(cut, plane, clipped);
                cut = clipped;
            }
            add_cascade_polygon_area(sorted.strips[strip][section], sorting, cut);
        }
    }
}

/// Adds the part of camera-space @p polygon in each section from @p first to @p last to that section
/// (add_cascade_piece): cut once at each section's far edge, the nearer piece added and the rest carried on.
void add_cascade_polygon_by_section(cascade_sorted_receivers& sorted,
                                    const cascade_receiver_sorting& sorting,
                                    const cascade_strip_side box_sides[CASCADE_MAX_STRIPS],
                                    cascade_polygon polygon,
                                    std::uint32_t first,
                                    std::uint32_t last)
{
    cascade_polygon piece;
    cascade_polygon rest;
    for(std::uint32_t section = first; section < last && polygon.count >= 3; ++section)
    {
        const double edge = sorted.view.edges[section + 1];
        clip_cascade_polygon(polygon, {{0.0, 0.0, -1.0}, edge}, piece);
        add_cascade_piece(sorted, sorting, box_sides, section, piece);
        clip_cascade_polygon(polygon, {{0.0, 0.0, 1.0}, -edge}, rest);
        polygon = rest;
    }
    add_cascade_piece(sorted, sorting, box_sides, last, polygon);
}

/// Adds the parts of @p receiver inside the view to the sections they fall in, of the view and of each strip: each face
/// cut to the view's planes some corner lies outside of, then cut at the edges of the sections it reaches.
void add_cascade_receiver(cascade_sorted_receivers& sorted,
                          const cascade_receiver_sorting& sorting,
                          const cascade_receiver& receiver)
{
    if(!(receiver.min[0] <= receiver.max[0] && receiver.min[1] <= receiver.max[1] && receiver.min[2] <= receiver.max[2]))
    {
        return;
    }
    double corners[8][3];
    get_cascade_receiver_corners(receiver, sorting.origin_to_camera, corners);
    cascade_clip_plane planes[6];
    make_cascade_section_planes(sorting.lens, sorting.near_depth, sorting.far_depth, planes);
    if(are_cascade_points_outside(corners, 8, planes, 6))
    {
        return;
    }
    cascade_clip_plane cutting[6];
    int cutting_count = 0;
    for(const auto& plane : planes)
    {
        if(!are_cascade_points_inside(corners, 8, &plane, 1))
        {
            cutting[cutting_count++] = plane;
        }
    }
    cascade_strip_side box_sides[CASCADE_MAX_STRIPS] = {};
    for(std::uint32_t strip = 0; strip < sorting.strip_count; ++strip)
    {
        box_sides[strip] = get_cascade_strip_side(corners, 8, sorting.strips[strip]);
    }
    double nearest = std::numeric_limits<double>::max();
    double farthest = std::numeric_limits<double>::lowest();
    for(const auto& corner : corners)
    {
        nearest = std::min(nearest, corner[2]);
        farthest = std::max(farthest, corner[2]);
    }
    const auto first = get_cascade_receiver_section(nearest, sorting.near_depth, sorting.far_depth);
    const auto last = get_cascade_receiver_section(std::min(farthest, sorting.far_depth), sorting.near_depth, sorting.far_depth);
    for(const auto& face : cascade_box_faces)
    {
        cascade_polygon polygon;
        for(const int corner : face)
        {
            polygon.push(corners[corner]);
        }
        cascade_polygon clipped;
        for(int plane = 0; plane < cutting_count && polygon.count >= 3; ++plane)
        {
            clip_cascade_polygon(polygon, cutting[plane], clipped);
            polygon = clipped;
        }
        add_cascade_polygon_by_section(sorted, sorting, box_sides, polygon, first, last);
    }
}

/// What sorting @p input's receivers into sections of [near_depth, far_depth] reads, without strips.
auto make_cascade_receiver_sorting(const cascade_placement_input& input,
                                   const cascade_lens& lens,
                                   double near_depth,
                                   double far_depth) -> cascade_receiver_sorting
{
    cascade_receiver_sorting sorting;
    sorting.lens = lens;
    sorting.near_depth = near_depth;
    sorting.far_depth = far_depth;
    sorting.camera_to_origin = cascade_affine::from(input.camera_to_origin);
    sorting.origin_to_camera = sorting.camera_to_origin.get_inverse();
    sorting.camera_to_light = cascade_affine::from(input.camera_to_light);
    return sorting;
}

/// Sorts the receivers of @p input into sections of the view and of its strips (@p sorting), into @p sorted: in one
/// pass, each face cut into sections once.
void sort_cascade_receivers(const cascade_placement_input& input,
                            const cascade_receiver_sorting& sorting,
                            cascade_sorted_receivers& sorted)
{
    sorted = {};
    const double near_depth = sorting.near_depth;
    const double far_depth = sorting.far_depth;
    for(std::uint32_t edge = 0; edge < cascade_receiver_sections; ++edge)
    {
        const double share = double(edge) / double(cascade_receiver_sections);
        sorted.view.edges[edge] = near_depth * std::pow(far_depth / near_depth, share);
    }
    sorted.view.edges[cascade_receiver_sections] = far_depth;
    for(const auto& receiver : input.receivers)
    {
        add_cascade_receiver(sorted, sorting, receiver);
    }
}

/// View depth where cascade @p index of @p count ends its slice: its split (Split 1 to 3), kept in order between
/// @p slice_near, where the slice starts, and far_depth; the last slice ends at far_depth. A split that is not a
/// number ends the slice where it starts.
auto get_cascade_slice_end(const cascade_placement_input& input,
                           double slice_near,
                           double far_depth,
                           std::uint32_t index,
                           std::uint32_t count) -> double
{
    if(index + 1 >= count)
    {
        return far_depth;
    }
    const double split = double(input.split_ends[index]);
    return std::isfinite(split) ? std::clamp(split, slice_near, far_depth) : slice_near;
}

/// Half width of a crop that holds a sphere of @p radius: rounded up to steady values, so it changes only with the
/// settings and the lens.
auto get_cascade_rounded_half_size(double radius, bool stabilize) -> double
{
    double half_size = std::ceil(radius * CASCADE_HALF_SIZE_ROUNDING) / CASCADE_HALF_SIZE_ROUNDING;
    if(stabilize)
    {
        half_size = std::ceil(half_size * CASCADE_SCALE_QUANTIZER) / CASCADE_SCALE_QUANTIZER;
    }
    return std::max(half_size, 1.0 / CASCADE_HALF_SIZE_ROUNDING);
}

/// The farthest depth in [start, far_depth] at which @p fits still holds, given that it holds up to some depth and
/// not past it; @p start when it never holds past it. @p steps halvings narrow it down.
template<typename Fits>
auto find_cascade_farthest_fit(double start, double far_depth, const Fits& fits, int steps = CASCADE_REACH_STEPS) -> double
{
    if(start >= far_depth || fits(far_depth))
    {
        return far_depth;
    }
    double fitting = start;
    double failing = far_depth;
    for(int step = 0; step < steps; ++step)
    {
        const double middle = 0.5 * (fitting + failing);
        if(fits(middle))
        {
            fitting = middle;
        }
        else
        {
            failing = middle;
        }
    }
    return fitting;
}

/// Crop offset @p offset moved to the nearest step of cascade_snap_texels whole texels of absolute light space (the
/// origin's own light-space position @p origin taken out, then put back): the grid stays fixed to the world wherever the
/// origin is.
auto snap_cascade_offset(double offset, double scale, double origin, std::uint32_t map_size) -> double
{
    const double half_map = double(map_size) * 0.5;
    const double origin_offset = scale * origin;
    const double step = double(cascade_snap_texels);
    return std::round((offset - origin_offset) * half_map / step) * step / half_map + origin_offset;
}

/// Sets each crop's fixed size, the end of its slice and the depth it holds whichever way the camera faces.
void size_cascades(cascade_placement& placement,
                   const cascade_placement_input& input,
                   const cascade_lens& lens,
                   double near_depth,
                   double far_depth,
                   double usable_share)
{
    const std::uint32_t map_size = std::max(input.map_size, CASCADE_MIN_MAP_SIZE);
    double slice_near = near_depth;
    double reach = near_depth;
    for(std::uint32_t index = 0; index < placement.count; ++index)
    {
        auto& crop = placement.crops[index];
        const double slice_far = get_cascade_slice_end(input, slice_near, far_depth, index, placement.count);
        double half_size = 0.0;
        if(index + 1 < placement.count)
        {
            half_size = get_cascade_rounded_half_size(get_cascade_section_radius(lens, slice_near, slice_far),
                                                      input.stabilize);
            // The usable part from the size the crop stores, as the placement reads it.
            const double usable = double(float(half_size)) * usable_share;
            const double start = reach;
            reach = find_cascade_farthest_fit(start,
                                              far_depth,
                                              [&](double depth)
                                              {
                                                  return get_cascade_section_radius(lens, start, depth) <= usable;
                                              });
        }
        else
        {
            // The whole view in any direction: the sphere of [near, far] inside the usable part. The cascades before it
            // may be placed over receivers and leave any part of the view to it.
            half_size = get_cascade_rounded_half_size(get_cascade_section_radius(lens, near_depth, far_depth) / usable_share,
                                                      input.stabilize);
            reach = far_depth;
        }
        crop.half_size = float(half_size);
        const double scale = 1.0 / double(crop.half_size);
        crop.scale = float(scale);
        crop.texel_world = float(2.0 * half_size / double(map_size));
        crop.split_far = float(slice_far);
        crop.guaranteed_reach = float(reach);
        slice_near = slice_far;
    }
}

/// Moves @p crop to centre on light-space x and y @p center and depth @p depth_center: on whole texels and the depth
/// grid of absolute light space while stabilized.
void set_cascade_crop_center(cascade_crop& crop,
                             const cascade_placement_input& input,
                             double center_x,
                             double center_y,
                             double depth_center,
                             double far_depth)
{
    const std::uint32_t map_size = std::max(input.map_size, CASCADE_MIN_MAP_SIZE);
    const double scale = double(crop.scale);
    double offset_x = -scale * center_x;
    double offset_y = -scale * center_y;
    if(input.stabilize)
    {
        offset_x = snap_cascade_offset(offset_x, scale, input.origin_light[0], map_size);
        offset_y = snap_cascade_offset(offset_y, scale, input.origin_light[1], map_size);
        // The depth centre holds still until the camera moves a step along the light, so a still map keeps its
        // matrices; the 2 * far deep range gives up at most half a step of its margin for it.
        const double depth_step = far_depth * double(cascade_depth_snap_fraction);
        const double absolute_center = depth_center + input.origin_light[2];
        depth_center = std::round(absolute_center / depth_step) * depth_step - input.origin_light[2];
    }
    crop.offset[0] = float(offset_x);
    crop.offset[1] = float(offset_y);
    crop.depth_center = float(depth_center);
}

/// The receivers a cascade before the last is placed over: the area of their surfaces in each section of the view.
struct cascade_receiver_set
{
    cascade_receiver_bins sections;
    /// The first and the last section holding receivers; cascade_receiver_sections for none.
    std::uint32_t first = cascade_receiver_sections;
    std::uint32_t last = cascade_receiver_sections;
};

/// Finds the first and the last section of @p set holding receivers.
void find_cascade_receiver_range(cascade_receiver_set& set)
{
    set.first = cascade_receiver_sections;
    set.last = cascade_receiver_sections;
    for(std::uint32_t section = 0; section < cascade_receiver_sections; ++section)
    {
        if(set.sections.moments[section].area > 0.0)
        {
            set.first = std::min(set.first, section);
            set.last = section;
        }
    }
}

/// The total area of the sections @p moments.
auto get_cascade_area(const cascade_area_moments (&moments)[cascade_receiver_sections]) -> double
{
    double area = 0.0;
    for(const auto& section : moments)
    {
        area += section.area;
    }
    return area;
}

/// Share of a crop's usable half width that the strip it is placed over spreads to on each side of the middle of the
/// view, at the view's middle: the receivers filling the strip there spread across the crop well inside what fits it.
constexpr double CASCADE_STRIP_HALF_WIDTH = 0.5;

/**
 * The receivers the crop before the last numbered @p strip, of @p usable half width, is placed over, from @p sorted:
 * those in its strip down the middle of the view, from its top to its bottom (CASCADE_STRIP_HALF_WIDTH,
 * cascade_strip), so that receivers about as near as each other on the left and on the right of the view never pull
 * the crop from one to the other, while the nearest ground, at the bottom of the view, stays in. A strip holding less
 * than the crop's least area (its usable half width squared) takes in the whole view in proportion to the area it
 * lacks: a camera so high that the strip meets no receiver nearer than the Shadow Distance places the crop over the
 * view's nearest receivers. The share changes as evenly as the area does.
 */
auto gather_cascade_crop_receivers(const cascade_sorted_receivers& sorted, std::uint32_t strip, double usable)
    -> cascade_receiver_set
{
    cascade_receiver_set set;
    std::copy(std::begin(sorted.view.edges), std::end(sorted.view.edges), std::begin(set.sections.edges));
    const auto& strip_moments = sorted.strips[strip];
    // The strip weighs in for the share of the least area it holds, the view for the rest.
    const double lack = std::clamp(1.0 - get_cascade_area(strip_moments) / (usable * usable), 0.0, 1.0);
    for(std::uint32_t section = 0; section < cascade_receiver_sections; ++section)
    {
        set.sections.moments[section].add(strip_moments[section], 1.0 - lack);
        set.sections.moments[section].add(sorted.view.moments[section], lack);
    }
    find_cascade_receiver_range(set);
    return set;
}

/// The shares of a section tried when weighing how much of it a crop can hold: from none, then 1 halved this many times,
/// doubling up to 1, so that even a sliver of a large section is weighed.
constexpr int CASCADE_SHARE_TRIES = 12;
/// Share of a crop's usable half width squared, short of the most the spread of the area it holds may reach, over which
/// the share of a further section that counts falls to none: a section brings in its area evenly as it comes to fit.
constexpr double CASCADE_FIT_SOFTNESS = 0.5;

/// How far the area @p held spreads past a crop of @p usable half width: its spread across the map, as the half width
/// of an even spread (the square root of three variances), squared, less the crop's usable half width squared; 0 or
/// less where it fits. The spread counts at least @p least_area of area, so a sliver of area alone never fills the crop.
auto get_cascade_overflow(const cascade_area_moments& held, double usable, double least_area) -> double
{
    if(!(held.area > 0.0))
    {
        return -usable * usable;
    }
    const double counted = std::max(held.area, least_area);
    const double spread_x = (held.xx - held.x * held.x / held.area) / counted;
    const double spread_y = (held.yy - held.y * held.y / held.area) / counted;
    return 3.0 * std::max(spread_x, spread_y) - usable * usable;
}

/**
 * How much of @p section, up to @p most, a crop of @p usable half width holding @p held takes in: the shares tried
 * (CASCADE_SHARE_TRIES), each counting whole while it and every smaller one leave the spread of what the crop holds
 * CASCADE_FIT_SOFTNESS short of filling the crop, and less as they bring it closer, none once it fills the crop,
 * summed over the steps between them. What the crop holds never spreads past it, and two groups of surfaces that only
 * just fit together share the crop by how well they fit, instead of the crop going from one to both.
 */
auto get_cascade_section_share(const cascade_area_moments& held,
                               const cascade_area_moments& section,
                               double most,
                               double usable,
                               double least_area) -> double
{
    const double softness = CASCADE_FIT_SOFTNESS * usable * usable;
    double share = 0.0;
    double previous_share = 0.0;
    double previous_count = 1.0;
    double worst = -usable * usable;
    for(int halving = CASCADE_SHARE_TRIES - 1; halving >= 0; --halving)
    {
        const double tried = most * std::ldexp(1.0, -halving);
        cascade_area_moments with_section = held;
        with_section.add(section, tried);
        worst = std::max(worst, get_cascade_overflow(with_section, usable, least_area));
        const double count = std::clamp(-worst / softness, 0.0, 1.0);
        share += 0.5 * (previous_count + count) * (tried - previous_share);
        previous_share = tried;
        previous_count = count;
    }
    return share;
}

/// What a cascade placed over receivers holds: the area's moments, and the view depth it reaches: into the last section
/// it holds some of, as far as the share of that section it holds.
struct cascade_held_area
{
    cascade_area_moments moments;
    double reach = 0.0;
};

/**
 * The area of @p set a crop of @p usable half width holds, section by section from the nearest on: of each section the
 * share the crop takes in with what it holds (get_cascade_section_share), never more of it than of the sections before
 * it, and at least the nearest quarter of the crop's usable square of area, even where that does not fit. Every share
 * follows the areas evenly, so what is held, and the middle of it, moves as little as the surfaces do when the camera
 * moves or turns: a surface coming into the view or into a nearer section brings in its area from none, and a large
 * section past what fits weighs in only as far as the crop holds it.
 */
auto hold_cascade_area(const cascade_receiver_set& set, double usable) -> cascade_held_area
{
    const double least_area = usable * usable;
    cascade_held_area held;
    double kept = 1.0;
    double nearer_area = 0.0;
    for(std::uint32_t section = set.first; section <= set.last; ++section)
    {
        const auto& moments = set.sections.moments[section];
        if(!(moments.area > 0.0))
        {
            continue;
        }
        if(kept > 0.0)
        {
            kept = get_cascade_section_share(held.moments, moments, kept, usable, least_area);
        }
        const double least_share = std::clamp((least_area - nearer_area) / moments.area, 0.0, 1.0);
        const double weight = std::max(kept, least_share);
        if(!(weight > 0.0))
        {
            break;
        }
        held.moments.add(moments, weight);
        held.reach = set.sections.edges[section] + weight * (set.sections.edges[section + 1] - set.sections.edges[section]);
        nearer_area += moments.area;
    }
    return held;
}

/// Places @p crop over the receivers of @p set from the nearest on, centred on the middle of the area it holds.
void place_cascade_over_receivers(cascade_crop& crop,
                                  const cascade_placement_input& input,
                                  const cascade_receiver_set& set,
                                  double far_depth,
                                  double usable_share)
{
    const auto held = hold_cascade_area(set, double(crop.half_size) * usable_share);
    const auto& moments = held.moments;
    set_cascade_crop_center(crop,
                            input,
                            moments.x / moments.area,
                            moments.y / moments.area,
                            moments.z / moments.area,
                            far_depth);
    crop.section_near = float(set.sections.edges[set.first]);
    crop.section_far = float(std::clamp(held.reach, set.sections.edges[set.first], set.sections.edges[set.last + 1]));
    crop.holds_receivers = true;
}

/// Places @p crop over the section of the view from @p covered to the farthest depth whose section fits its usable
/// part; returns that depth.
auto place_cascade_over_view(cascade_crop& crop,
                             const cascade_placement_input& input,
                             const cascade_lens& lens,
                             double covered,
                             double far_depth,
                             double usable_share) -> double
{
    const double usable = double(crop.half_size) * usable_share;
    const double section_near = std::min(covered, far_depth);
    const double section_far = find_cascade_farthest_fit(section_near,
                                                         far_depth,
                                                         [&](double depth)
                                                         {
                                                             return get_cascade_section_bounds(lens,
                                                                                               input.camera_to_light,
                                                                                               section_near,
                                                                                               depth)
                                                                        .get_half_extent() <= usable;
                                                         });
    const auto bounds = get_cascade_section_bounds(lens, input.camera_to_light, section_near, section_far);
    set_cascade_crop_center(crop, input, bounds.get_center(0), bounds.get_center(1), bounds.get_center(2), far_depth);
    crop.section_near = float(section_near);
    crop.section_far = float(section_far);
    return section_far;
}

/// Places the last crop over the whole view, its depth range centred on the view before the fade: the receivers past
/// it fade out, and the range (+-Shadow Distance) cannot always hold the whole view.
void place_last_cascade(cascade_crop& crop,
                        const cascade_placement_input& input,
                        const cascade_lens& lens,
                        double near_depth,
                        double far_depth)
{
    const auto bounds = get_cascade_section_bounds(lens, input.camera_to_light, near_depth, far_depth);
    const double fade_start = std::isfinite(input.fade_start)
                                  ? std::clamp(double(input.fade_start), 0.0, double(CASCADE_FADE_START_MAX))
                                  : double(CASCADE_FADE_START_MAX);
    const double unfaded_far = std::max(near_depth, far_depth * fade_start);
    const double depth_center = get_cascade_section_bounds(lens, input.camera_to_light, near_depth, unfaded_far).get_center(2);
    set_cascade_crop_center(crop, input, bounds.get_center(0), bounds.get_center(1), depth_center, far_depth);
    crop.section_near = float(near_depth);
    crop.section_far = float(far_depth);
}

/// Places the crops before the last over the receivers, each from the nearest on, or over the view section after
/// section when the view holds none; the last crop over the whole view.
void place_cascade_sections(cascade_placement& placement,
                            const cascade_placement_input& input,
                            const cascade_lens& lens,
                            double near_depth,
                            double far_depth,
                            double usable_share)
{
    cascade_sorted_receivers sorted;
    bool has_receivers = false;
    if(!input.receivers.empty() && placement.count > 1)
    {
        auto sorting = make_cascade_receiver_sorting(input, lens, near_depth, far_depth);
        sorting.strip_count = placement.count - 1;
        for(std::uint32_t index = 0; index < sorting.strip_count; ++index)
        {
            const double usable = double(placement.crops[index].half_size) * usable_share;
            sorting.strips[index] = make_cascade_strip(usable * CASCADE_STRIP_HALF_WIDTH);
        }
        sort_cascade_receivers(input, sorting, sorted);
        has_receivers = get_cascade_area(sorted.view.moments) > 0.0;
    }
    double covered = near_depth;
    for(std::uint32_t index = 0; index + 1 < placement.count; ++index)
    {
        auto& crop = placement.crops[index];
        if(has_receivers)
        {
            const double usable = double(crop.half_size) * usable_share;
            place_cascade_over_receivers(crop,
                                         input,
                                         gather_cascade_crop_receivers(sorted, index, usable),
                                         far_depth,
                                         usable_share);
            continue;
        }
        covered = place_cascade_over_view(crop, input, lens, covered, far_depth, usable_share);
    }
    place_last_cascade(placement.crops[placement.count - 1], input, lens, near_depth, far_depth);
}

} // namespace

auto get_practical_split_depth(float near_depth,
                               float far_depth,
                               float distribution,
                               std::uint32_t index,
                               std::uint32_t count) -> float
{
    const double near_clamped = std::max(double(near_depth), CASCADE_MIN_NEAR_PLANE);
    const double far_clamped = std::max(double(far_depth), near_clamped * 2.0);
    const double blend = std::isfinite(distribution) ? std::clamp(double(distribution), 0.0, 1.0) : 1.0;
    const double share = double(index + 1) / double(std::max(count, std::uint32_t(1)));
    const double log_split = near_clamped * std::pow(far_clamped / near_clamped, share);
    const double uniform_split = near_clamped + (far_clamped - near_clamped) * share;
    return float(blend * (log_split - uniform_split) + uniform_split);
}

auto get_cascade_fade_start(float far_depth, float border) -> float
{
    if(!(far_depth > 0.0f) || !std::isfinite(border))
    {
        return CASCADE_FADE_START_MAX;
    }
    return std::clamp((far_depth - border) / far_depth, 0.0f, CASCADE_FADE_START_MAX);
}

auto place_cascades(const cascade_placement_input& input) -> cascade_placement
{
    cascade_placement placement;
    placement.count = std::clamp(input.cascade_count, std::uint32_t(1), max_cascade_count);

    const double near_depth = std::max(double(input.near_plane), CASCADE_MIN_NEAR_PLANE);
    const double far_depth = std::max(double(input.far_plane), near_depth * 2.0);
    const double half_height = std::tan(double(input.fov_y_degrees) * 3.14159265358979323846 / 360.0);
    const cascade_lens lens{half_height * double(input.aspect), half_height};
    const double usable_share = get_cascade_usable_share(input.map_size);

    size_cascades(placement, input, lens, near_depth, far_depth, usable_share);
    place_cascade_sections(placement, input, lens, near_depth, far_depth, usable_share);
    return placement;
}

auto get_cascade_dither_origin(const cascade_crop& crop, const double origin_light[3], std::uint32_t map_size)
    -> cascade_dither_origin
{
    const double half_map = double(map_size) * 0.5;
    const double scale = double(crop.scale);
    // The crop's offset in texels of the absolute grid: whole for a stabilized crop (snap_cascade_offset).
    const double grid_x = std::round((double(crop.offset[0]) - scale * origin_light[0]) * half_map);
    const double grid_y = std::round((double(crop.offset[1]) - scale * origin_light[1]) * half_map);
    const double period = double(cascade_dither_period);
    const auto wrap = [period](double pixel)
    {
        return float(pixel - std::floor(pixel / period) * period);
    };
    // Grid texel w lies in map column w + grid_x + half_map and, the rows running down the map, in map row
    // half_map - grid_y - 1 - w: counted from these, a pixel names its texel of the world (mirrored in y).
    return {wrap(grid_x + half_map), wrap(half_map - grid_y - 1.0)};
}

} // namespace shadow
} // namespace unravel
