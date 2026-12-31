#include "lod_shape_error.h"

#include <engine/rendering/mesh_triangles.h>

#include <concurrency/parallel.h>
#include <raytracing/triangle_scene.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <limits>

namespace unravel
{
namespace
{

/// Points one task measures: enough that taking a task costs nothing beside them.
constexpr size_t LOD_SHAPE_TASK_POINTS = 4096;
/// Points of a shape whose distances are kept to tell the common one.
constexpr size_t LOD_SHAPE_KEPT_POINTS = 32768;
/// The share of the points that lie no farther than the common distance.
constexpr double LOD_SHAPE_COMMON_SHARE = 0.99;
/// Points measured on a triangle beside its corners: the middle of each edge and the center.
constexpr size_t LOD_SHAPE_TRIANGLE_POINTS = 4;

/// The triangles of a submesh at one level of detail, to measure distances to and from.
struct lod_shape
{
    /// The vertices the triangles use.
    std::vector<math::vec3> positions;
    /// Three per triangle, into positions.
    std::vector<uint32_t> corners;
    raytracing::gpu_tree tree;
};

/// The faces of submesh @p submesh of @p data at @p level, 0 being its full detail.
auto get_lod_shape_range(const mesh::load_data& data, size_t submesh, size_t level) -> const mesh::submesh&
{
    return level == 0 ? data.submeshes[submesh] : data.lods[level - 1].submeshes[submesh];
}

/// Whether @p level has other faces of submesh @p submesh than its full detail: a level that keeps it whole lies on it.
auto is_lod_shape_measured(const mesh::load_data& data, size_t submesh, size_t level) -> bool
{
    return get_lod_shape_range(data, submesh, level).face_count != data.submeshes[submesh].face_count;
}

/// The corners of the faces get_lod_shape_range names, into the vertices of @p data.
auto get_lod_shape_corners(const mesh::load_data& data, size_t submesh, size_t level) -> std::vector<uint32_t>
{
    const mesh::submesh& range = get_lod_shape_range(data, submesh, level);
    std::vector<uint32_t> corners;
    corners.reserve(size_t(range.face_count) * 3);
    for(size_t face = 0; face < range.face_count; ++face)
    {
        const size_t index = size_t(range.face_start) + face;
        const uint32_t* first = level == 0 ? data.triangle_data[index].indices.data() : &data.lods[level - 1].index_data[index * 3];
        corners.insert(corners.end(), first, first + 3);
    }
    return corners;
}

auto make_lod_shape(const mesh::load_data& data, size_t submesh, size_t level) -> lod_shape
{
    lod_shape shape;
    shape.corners = get_lod_shape_corners(data, submesh, level);
    const std::vector<uint32_t> vertices = take_used_vertices(shape.corners);
    shape.positions = read_vertex_positions(data.vertex_format, data.vertex_data.data(), vertices);
    raytracing::triangle_scene scene;
    if(scene.build(shape.positions, shape.corners, raytracing::backend::native))
    {
        scene.export_gpu_tree(shape.tree);
    }
    return shape;
}

/// Point @p index to measure on @p shape: its vertices first, then LOD_SHAPE_TRIANGLE_POINTS for each triangle.
auto get_lod_shape_point(const lod_shape& shape, size_t index) -> math::vec3
{
    if(index < shape.positions.size())
    {
        return shape.positions[index];
    }
    const size_t point = index - shape.positions.size();
    const uint32_t* corners = shape.corners.data() + point / LOD_SHAPE_TRIANGLE_POINTS * 3;
    const size_t edge = point % LOD_SHAPE_TRIANGLE_POINTS;
    const math::vec3& a = shape.positions[corners[edge % 3]];
    const math::vec3& b = shape.positions[corners[(edge + 1) % 3]];
    return edge < 3 ? (a + b) * 0.5f : (a + b + shape.positions[corners[2]]) / 3.0f;
}

/// For each submesh of @p data its full detail, then each level. Those nothing is measured from or to stay empty.
auto make_lod_shapes(const mesh::load_data& data) -> std::vector<lod_shape>
{
    const size_t levels = data.lods.size() + 1;
    std::vector<uint32_t> face_counts(data.submeshes.size() * levels, 0u);
    for(size_t submesh = 0; submesh < data.submeshes.size(); ++submesh)
    {
        for(size_t level = 1; level < levels; ++level)
        {
            if(is_lod_shape_measured(data, submesh, level))
            {
                face_counts[submesh * levels] = data.submeshes[submesh].face_count;
                face_counts[submesh * levels + level] = get_lod_shape_range(data, submesh, level).face_count;
            }
        }
    }
    std::vector<lod_shape> shapes(face_counts.size());
    poolstl::for_each_costliest_first_par_if(true,
                                             face_counts,
                                             [&](size_t item)
                                             {
                                                 if(face_counts[item] > 0)
                                                 {
                                                     shapes[item] = make_lod_shape(data, item / levels, item % levels);
                                                 }
                                             });
    return shapes;
}

/// How far the points of one shape lie from another one.
struct lod_shape_distances
{
    const lod_shape* from = nullptr;
    const lod_shape* to = nullptr;
    /// The first points of from: all of them, or its vertices alone.
    size_t point_count = 0;
    /// The place in mesh::load_data::lods of the level one of the two belongs to.
    size_t lod = 0;
    /// The diameter of the bounding sphere of the submesh in full detail.
    float diameter = 0.0f;
    /// The distances of points spread evenly over all of them.
    std::vector<float> kept;
    std::atomic<float> farthest{0.0f};
};

/// Some points to measure: of those whose distances are kept, or of all for the farthest alone.
struct lod_shape_task
{
    lod_shape_distances* distances = nullptr;
    size_t first_point = 0;
    size_t last_point = 0;
    bool is_kept = false;
};

/// Adds what measures @p distances to @p tasks.
void add_lod_shape_tasks(std::vector<lod_shape_task>& tasks, lod_shape_distances& distances)
{
    const size_t point_count = distances.point_count;
    distances.kept.resize(std::min(point_count, LOD_SHAPE_KEPT_POINTS));
    const auto add = [&](size_t count, bool is_kept)
    {
        for(size_t first = 0; first < count; first += LOD_SHAPE_TASK_POINTS)
        {
            tasks.push_back({&distances, first, std::min(first + LOD_SHAPE_TASK_POINTS, count), is_kept});
        }
    };
    add(distances.kept.size(), true);
    // Where every point is kept, the farthest is among them.
    add(point_count > distances.kept.size() ? point_count : 0, false);
}

void run_lod_shape_task(const lod_shape_task& task)
{
    lod_shape_distances& distances = *task.distances;
    for(size_t index = task.first_point; index < task.last_point; ++index)
    {
        const size_t point = task.is_kept ? index * distances.point_count / distances.kept.size() : index;
        float farthest = distances.farthest.load(std::memory_order_relaxed);
        // For the farthest alone a triangle nearer than it ends the search: such a point changes nothing.
        const float distance =
            raytracing::get_distance(distances.to->tree, get_lod_shape_point(*distances.from, point), task.is_kept ? 0.0f : farthest);
        if(task.is_kept)
        {
            distances.kept[index] = distance;
        }
        while(distance > farthest && !distances.farthest.compare_exchange_weak(farthest, distance, std::memory_order_relaxed))
        {
        }
    }
}

/// The distance LOD_SHAPE_COMMON_SHARE of the points of @p distances keep within; 0 where nothing was measured.
auto get_common_distance(lod_shape_distances& distances) -> float
{
    auto& kept = distances.kept;
    if(kept.empty())
    {
        return 0.0f;
    }
    const auto common = kept.begin() + ptrdiff_t(double(kept.size() - 1) * LOD_SHAPE_COMMON_SHARE);
    std::nth_element(kept.begin(), common, kept.end());
    return *common;
}

/// What to measure between @p shapes (make_lod_shapes): from full detail to each level, and back.
auto pair_lod_shapes(const mesh::load_data& data, const std::vector<lod_shape>& shapes) -> std::deque<lod_shape_distances>
{
    const size_t levels = data.lods.size() + 1;
    std::deque<lod_shape_distances> pairs;
    const auto add = [&](const lod_shape& from, const lod_shape& to, size_t point_count, size_t lod, float diameter)
    {
        auto& distances = pairs.emplace_back();
        distances.from = &from;
        distances.to = &to;
        distances.point_count = point_count;
        distances.lod = lod;
        distances.diameter = diameter;
    };
    for(size_t submesh = 0; submesh < data.submeshes.size(); ++submesh)
    {
        const lod_shape& full = shapes[submesh * levels];
        // Never zero: a submesh that is one point lies no distance away from its levels.
        const float diameter = std::max(math::length(full.tree.get_bounds().get_dimensions()), std::numeric_limits<float>::min());
        for(size_t level = 1; level < levels; ++level)
        {
            if(is_lod_shape_measured(data, submesh, level))
            {
                const lod_shape& reduced = shapes[submesh * levels + level];
                const size_t triangle_points = reduced.corners.size() / 3 * LOD_SHAPE_TRIANGLE_POINTS;
                add(full, reduced, full.positions.size(), level - 1, diameter);
                add(reduced, full, reduced.positions.size() + triangle_points, level - 1, diameter);
            }
        }
    }
    return pairs;
}

/// @p distance as a share of the diameter @p distances were measured at. Infinite, so not known, where vertices lie so far
/// out that the diameter is no number: every distance would be nothing beside it.
auto get_lod_shape_error(const lod_shape_distances& distances, float distance) -> float
{
    return std::isfinite(distances.diameter) ? distance / distances.diameter : std::numeric_limits<float>::infinity();
}

void measure_lod_shapes(std::deque<lod_shape_distances>& pairs)
{
    std::vector<lod_shape_task> tasks;
    for(auto& distances : pairs)
    {
        add_lod_shape_tasks(tasks, distances);
    }
    // The kept points first: the farthest of them ends most searches for a farther one early.
    std::vector<uint8_t> costs(tasks.size());
    std::transform(tasks.begin(), tasks.end(), costs.begin(), [](const lod_shape_task& task) { return task.is_kept ? 1u : 0u; });
    poolstl::for_each_costliest_first_par_if(true, costs, [&](size_t task) { run_lod_shape_task(tasks[task]); });
}

} // namespace

void measure_lod_shape_errors(mesh::load_data& data)
{
    const bool is_measured = !data.skin_data.has_bones() && data.morph_targets.empty();
    for(auto& lod : data.lods)
    {
        lod.shape_error = is_measured ? 0.0f : std::numeric_limits<float>::infinity();
        lod.common_shape_error = lod.shape_error;
    }
    if(!is_measured || data.lods.empty())
    {
        return;
    }
    const std::vector<lod_shape> shapes = make_lod_shapes(data);
    std::deque<lod_shape_distances> pairs = pair_lod_shapes(data, shapes);
    measure_lod_shapes(pairs);
    for(auto& distances : pairs)
    {
        auto& lod = data.lods[distances.lod];
        lod.shape_error = std::max(lod.shape_error, get_lod_shape_error(distances, distances.farthest));
        lod.common_shape_error = std::max(lod.common_shape_error, get_lod_shape_error(distances, get_common_distance(distances)));
    }
}

} // namespace unravel
