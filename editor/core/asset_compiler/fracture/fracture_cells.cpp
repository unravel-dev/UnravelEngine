#include "fracture_cells.h"

#include <concurrency/parallel.h>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace unravel::fracture
{
// Named, not anonymous: a unity build joins sources and their anonymous namespaces.
namespace fracture_cells_detail
{

constexpr std::uint32_t plane_kind_seed = 1;
constexpr std::uint32_t plane_kind_chunk = 2;
constexpr std::uint32_t plane_kind_slice = 3;
constexpr std::uint32_t plane_kind_brick = 4;

constexpr std::uint32_t max_pieces = 10000;
constexpr std::uint32_t max_chunks = 256;

auto largest_axis(const math::vec3& size) -> int
{
    return size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
}

auto smallest_axis(const math::vec3& size) -> int
{
    return size.x <= size.y && size.x <= size.z ? 0 : (size.y <= size.z ? 1 : 2);
}

auto resolve_axis(fracture_axis axis, const math::vec3& size, bool thinnest) -> int
{
    switch(axis)
    {
        case fracture_axis::x:
            return 0;
        case fracture_axis::y:
            return 1;
        case fracture_axis::z:
            return 2;
        case fracture_axis::automatic:
        default:
            return thinnest ? smallest_axis(size) : largest_axis(size);
    }
}

auto random_point_in_box(const math::bbox& bounds, random_stream& random) -> math::vec3
{
    return math::vec3(random.range(bounds.min.x, bounds.max.x),
                      random.range(bounds.min.y, bounds.max.y),
                      random.range(bounds.min.z, bounds.max.z));
}

auto is_inside_mesh(const cell_space& space, const math::vec3& point) -> bool
{
    return !space.closed || space.tree->contains(point);
}

/// A random point inside the mesh; inside its bounds when the mesh is open or no point inside is found.
auto random_point_inside(const cell_space& space, random_stream& random) -> math::vec3
{
    constexpr int attempts = 64;
    for(int attempt = 0; attempt < attempts; ++attempt)
    {
        const auto point = random_point_in_box(space.bounds, random);
        if(is_inside_mesh(space, point))
        {
            return point;
        }
    }
    return random_point_in_box(space.bounds, random);
}

auto uniform_seeds(const cell_space& space, std::uint32_t count, random_stream& random) -> std::vector<math::vec3>
{
    std::vector<math::vec3> seeds;
    seeds.reserve(count);
    for(std::uint32_t i = 0; i < count; ++i)
    {
        seeds.push_back(random_point_inside(space, random));
    }
    return seeds;
}

auto clustered_seeds(const cell_space& space, const destructible_recipe& recipe, random_stream& random)
    -> std::vector<math::vec3>
{
    const std::uint32_t count = std::clamp(recipe.piece_count, 1u, max_pieces);
    const std::uint32_t cluster_count = std::clamp(recipe.cluster_count, 1u, 32u);
    const float spread = std::max(recipe.cluster_spread, 0.001f) * math::length(space.bounds.get_dimensions());
    const auto centers = uniform_seeds(space, cluster_count, random);

    // Three in four pieces gather around a cluster point; the rest spread evenly, so no part is left as one block.
    std::vector<math::vec3> seeds;
    seeds.reserve(count);
    for(std::uint32_t i = 0; i < count; ++i)
    {
        if(random.uniform() >= 0.75f)
        {
            seeds.push_back(random_point_inside(space, random));
            continue;
        }
        const auto& center = centers[std::size_t(random.next() % centers.size())];
        bool placed = false;
        for(int attempt = 0; attempt < 16 && !placed; ++attempt)
        {
            const math::vec3 point = center + math::vec3(random.normal(), random.normal(), random.normal()) * spread;
            const bool in_bounds = math::all(math::greaterThanEqual(point, space.bounds.min)) &&
                                   math::all(math::lessThanEqual(point, space.bounds.max));
            if(in_bounds && is_inside_mesh(space, point))
            {
                seeds.push_back(point);
                placed = true;
            }
        }
        if(!placed)
        {
            seeds.push_back(random_point_inside(space, random));
        }
    }
    return seeds;
}

auto radial_seeds(const cell_space& space, const destructible_recipe& recipe, random_stream& random)
    -> std::vector<math::vec3>
{
    const auto size = space.bounds.get_dimensions();
    const int axis = resolve_axis(recipe.radial_axis, size, true);
    math::vec3 normal(0.0f);
    normal[axis] = 1.0f;
    math::vec3 u;
    math::vec3 v;
    plane_basis(normal, u, v);
    const math::vec3 center = space.bounds.get_center() + recipe.radial_center;

    float radius = 0.0f;
    for(int corner = 0; corner < 8; ++corner)
    {
        const math::vec3 point((corner & 1) ? space.bounds.max.x : space.bounds.min.x,
                               (corner & 2) ? space.bounds.max.y : space.bounds.min.y,
                               (corner & 4) ? space.bounds.max.z : space.bounds.min.z);
        const auto offset = point - center;
        radius = std::max(radius, math::length(offset - normal * math::dot(offset, normal)));
    }

    const std::uint32_t rings = std::clamp(recipe.radial_rings, 1u, 32u);
    const std::uint32_t sectors = std::clamp(recipe.radial_sectors, 3u, 64u);
    const float jitter = std::clamp(recipe.radial_jitter, 0.0f, 1.0f);
    const float sector_angle = 6.28318530718f / float(sectors);

    std::vector<math::vec3> seeds{center};
    float previous_ring = 0.0f;
    for(std::uint32_t ring = 1; ring <= rings; ++ring)
    {
        // Rings grow apart outwards: small pieces at the centre, larger ones at the rim.
        const float ring_radius = radius * std::pow(float(ring) / float(rings), 1.5f);
        const float ring_width = ring_radius - previous_ring;
        const float start_angle = random.uniform() * sector_angle;
        for(std::uint32_t sector = 0; sector < sectors; ++sector)
        {
            const float angle = start_angle + float(sector) * sector_angle + jitter * random.range(-0.5f, 0.5f) *
                                                                                   sector_angle;
            const float distance = ring_radius - 0.5f * ring_width + jitter * random.range(-0.5f, 0.5f) * ring_width;
            seeds.push_back(center + (u * std::cos(angle) + v * std::sin(angle)) * std::max(distance, 0.0f));
        }
        previous_ring = ring_radius;
    }
    return seeds;
}

void clip_cell(cell& target, const cell_plane& plane, float epsilon)
{
    target.shape.clip(plane, epsilon);
}

/// The Voronoi cells of the seeds in @p members, each clipped from @p start.
void add_voronoi_cells(const std::vector<math::vec3>& seeds,
                       const std::vector<std::uint32_t>& members,
                       const cell& start,
                       std::uint32_t key_kind,
                       float epsilon,
                       std::vector<cell>& out)
{
    std::vector<cell> made(members.size());
    std::vector<std::uint8_t> kept(members.size(), 0);
    poolstl::for_each_par_if(members.size() > 8,
                             poolstl::iota_iter<std::size_t>(0),
                             poolstl::iota_iter<std::size_t>(members.size()),
                             [&](std::size_t slot)
                             {
                                 const std::uint32_t self = members[slot];
                                 const auto& seed = seeds[self];
                                 std::vector<std::pair<float, std::uint32_t>> others;
                                 others.reserve(members.size());
                                 for(const auto other : members)
                                 {
                                     if(other != self)
                                     {
                                         others.emplace_back(math::distance(seed, seeds[other]), other);
                                     }
                                 }
                                 std::sort(others.begin(), others.end());
                                 cell result = start;
                                 for(const auto& [distance, other] : others)
                                 {
                                     if(result.shape.empty())
                                     {
                                         break;
                                     }
                                     if(distance * 0.5f > result.shape.max_distance(seed))
                                     {
                                         break;
                                     }
                                     if(distance <= epsilon)
                                     {
                                         continue;
                                     }
                                     cell_plane plane;
                                     plane.normal = (seeds[other] - seed) / distance;
                                     plane.offset = math::dot(plane.normal, (seed + seeds[other]) * 0.5f);
                                     plane.key = make_plane_key(key_kind, std::min(self, other), std::max(self, other));
                                     clip_cell(result, plane, epsilon);
                                 }
                                 if(!result.shape.empty())
                                 {
                                     made[slot] = std::move(result);
                                     kept[slot] = 1;
                                 }
                             });
    for(std::size_t slot = 0; slot < made.size(); ++slot)
    {
        if(kept[slot] != 0)
        {
            out.push_back(std::move(made[slot]));
        }
    }
}

/// The chunk cells: one cell over everything without chunks.
auto make_chunk_cells(const cell_space& space, const destructible_recipe& recipe) -> std::vector<cell>
{
    cell whole;
    whole.shape = convex_polyhedron::from_box(space.cell_box);
    const std::uint32_t count = std::min(recipe.chunk_count, max_chunks);
    if(count <= 1)
    {
        return {whole};
    }
    random_stream random(std::uint64_t(recipe.seed) * 0x2545F4914F6CDD1Dull + 7u);
    const auto seeds = uniform_seeds(space, count, random);
    std::vector<std::uint32_t> members(seeds.size());
    std::iota(members.begin(), members.end(), std::uint32_t(0));
    std::vector<cell> chunks;
    add_voronoi_cells(seeds, members, whole, plane_kind_chunk, space.epsilon, chunks);
    // Number the chunks as they come out, so every cell's chunk is an index into the chunk list.
    for(std::size_t i = 0; i < chunks.size(); ++i)
    {
        chunks[i].chunk = std::uint32_t(i);
    }
    return chunks;
}

/// The cells of seed-based patterns: each seed's Voronoi cell among the seeds of its chunk, inside the chunk's cell.
auto make_seed_cells(const cell_space& space,
                     const std::vector<math::vec3>& piece_seeds,
                     const std::vector<cell>& chunks) -> std::vector<cell>
{
    std::vector<math::vec3> seeds = piece_seeds;
    std::vector<std::vector<std::uint32_t>> members(chunks.size());
    for(std::uint32_t i = 0; i < seeds.size(); ++i)
    {
        // The chunk whose cell holds the seed: the one it is inside of, by its planes.
        std::uint32_t owner = 0;
        for(std::uint32_t c = 0; c < chunks.size(); ++c)
        {
            if(chunks[c].shape.contains(seeds[i], space.epsilon))
            {
                owner = c;
                break;
            }
        }
        members[owner].push_back(i);
    }
    // A chunk no seed fell in still becomes a piece: its middle is its seed.
    for(std::uint32_t c = 0; c < chunks.size(); ++c)
    {
        if(members[c].empty())
        {
            members[c].push_back(std::uint32_t(seeds.size()));
            seeds.push_back(chunks[c].shape.bounds().get_center());
        }
    }
    std::vector<cell> cells;
    for(std::uint32_t c = 0; c < chunks.size(); ++c)
    {
        add_voronoi_cells(seeds, members[c], chunks[c], plane_kind_seed, space.epsilon, cells);
    }
    return cells;
}

/// A box-shaped pattern cell between @p low and @p high, its six planes named by @p keys (low x, high x, low y, ...),
/// intersected with every chunk cell it overlaps.
void add_box_cell(const math::vec3& low,
                  const math::vec3& high,
                  const std::array<std::uint64_t, 6>& keys,
                  const std::vector<cell>& chunks,
                  float epsilon,
                  std::vector<cell>& out)
{
    const math::bbox box(low, high);
    for(const auto& chunk : chunks)
    {
        if(!chunk.shape.bounds().intersect(box))
        {
            continue;
        }
        cell result = chunk;
        for(int axis = 0; axis < 3 && !result.shape.empty(); ++axis)
        {
            cell_plane lower;
            lower.normal = math::vec3(0.0f);
            lower.normal[axis] = -1.0f;
            lower.offset = -low[axis];
            lower.key = keys[std::size_t(axis * 2)];
            clip_cell(result, lower, epsilon);
            if(result.shape.empty())
            {
                break;
            }
            cell_plane upper;
            upper.normal = math::vec3(0.0f);
            upper.normal[axis] = 1.0f;
            upper.offset = high[axis];
            upper.key = keys[std::size_t(axis * 2 + 1)];
            clip_cell(result, upper, epsilon);
        }
        if(!result.shape.empty())
        {
            out.push_back(std::move(result));
        }
    }
}

auto make_slice_cells(const cell_space& space,
                      const destructible_recipe& recipe,
                      const std::vector<cell>& chunks,
                      random_stream& random) -> std::vector<cell>
{
    const auto size = space.bounds.get_dimensions();
    const int axis = resolve_axis(recipe.slice_axis, size, false);
    const std::uint32_t count = std::clamp(recipe.slice_count, 1u, 256u);
    const float jitter = std::clamp(recipe.slice_jitter, 0.0f, 1.0f);

    // Cut positions between the slabs; the outer faces of the first and last slab lie beyond the mesh.
    std::vector<float> cuts{space.cell_box.min[axis]};
    for(std::uint32_t k = 1; k < count; ++k)
    {
        const float t = (float(k) + jitter * random.range(-0.45f, 0.45f)) / float(count);
        cuts.push_back(space.bounds.min[axis] + t * size[axis]);
    }
    cuts.push_back(space.cell_box.max[axis]);
    std::sort(cuts.begin() + 1, cuts.end() - 1);

    std::vector<cell> cells;
    for(std::uint32_t k = 0; k + 1 < cuts.size(); ++k)
    {
        math::vec3 low = space.cell_box.min;
        math::vec3 high = space.cell_box.max;
        low[axis] = cuts[k];
        high[axis] = cuts[k + 1];
        std::array<std::uint64_t, 6> keys{};
        keys[std::size_t(axis * 2)] = k == 0 ? 0 : make_plane_key(plane_kind_slice, 0, k - 1);
        keys[std::size_t(axis * 2 + 1)] = make_plane_key(plane_kind_slice, 0, k);
        add_box_cell(low, high, keys, chunks, space.epsilon, cells);
    }
    return cells;
}

auto make_brick_cells(const cell_space& space, const destructible_recipe& recipe, const std::vector<cell>& chunks)
    -> std::vector<cell>
{
    const auto size = space.bounds.get_dimensions();
    // Bricks lie along the longer horizontal side, rows stack upwards.
    const int length_axis = size.x >= size.z ? 0 : 2;
    const int depth_axis = length_axis == 0 ? 2 : 0;
    const int height_axis = 1;
    const float length = std::max(recipe.brick_size.x, 0.01f);
    const float height = std::max(recipe.brick_size.y, 0.01f);
    const float depth = std::max(recipe.brick_size.z, 0.01f);
    const float row_offset = std::clamp(recipe.brick_row_offset, 0.0f, 1.0f) * length;

    const auto rows = std::uint32_t(std::max(1.0f, std::ceil(size[height_axis] / height - 1e-3f)));
    const auto layers = std::uint32_t(std::max(1.0f, std::ceil(size[depth_axis] / depth - 1e-3f)));

    std::vector<cell> cells;
    for(std::uint32_t row = 0; row < rows; ++row)
    {
        const float shift = (row % 2 == 1) ? row_offset : 0.0f;
        const float start = space.bounds.min[length_axis] - shift;
        const auto columns = std::uint32_t(std::max(1.0f, std::ceil((size[length_axis] + shift) / length - 1e-3f)));
        for(std::uint32_t column = 0; column < columns; ++column)
        {
            for(std::uint32_t layer = 0; layer < layers; ++layer)
            {
                math::vec3 low = space.cell_box.min;
                math::vec3 high = space.cell_box.max;
                std::array<std::uint64_t, 6> keys{};
                if(row > 0)
                {
                    low[height_axis] = space.bounds.min[height_axis] + float(row) * height;
                    keys[std::size_t(height_axis * 2)] = make_plane_key(plane_kind_brick, 0, row);
                }
                if(row + 1 < rows)
                {
                    high[height_axis] = space.bounds.min[height_axis] + float(row + 1) * height;
                    keys[std::size_t(height_axis * 2 + 1)] = make_plane_key(plane_kind_brick, 0, row + 1);
                }
                if(column > 0)
                {
                    low[length_axis] = start + float(column) * length;
                    keys[std::size_t(length_axis * 2)] = make_plane_key(plane_kind_brick, (1u << 24) | row, column);
                }
                if(column + 1 < columns)
                {
                    high[length_axis] = start + float(column + 1) * length;
                    keys[std::size_t(length_axis * 2 + 1)] =
                        make_plane_key(plane_kind_brick, (1u << 24) | row, column + 1);
                }
                if(layer > 0)
                {
                    low[depth_axis] = space.bounds.min[depth_axis] + float(layer) * depth;
                    keys[std::size_t(depth_axis * 2)] = make_plane_key(plane_kind_brick, 2u << 24, layer);
                }
                if(layer + 1 < layers)
                {
                    high[depth_axis] = space.bounds.min[depth_axis] + float(layer + 1) * depth;
                    keys[std::size_t(depth_axis * 2 + 1)] = make_plane_key(plane_kind_brick, 2u << 24, layer + 1);
                }
                add_box_cell(low, high, keys, chunks, space.epsilon, cells);
            }
        }
    }
    return cells;
}

} // namespace fracture_cells_detail

auto make_plane_key(std::uint32_t kind, std::uint32_t a, std::uint32_t b) -> std::uint64_t
{
    return (std::uint64_t(kind & 0xFu) << 60) | (std::uint64_t(a & 0x3FFFFFFFu) << 30) |
           std::uint64_t(b & 0x3FFFFFFFu);
}

auto make_cells(const cell_space& space, const destructible_recipe& recipe) -> std::vector<cell>
{
    using namespace fracture_cells_detail;
    const auto chunks = make_chunk_cells(space, recipe);

    random_stream random(std::uint64_t(recipe.seed));
    switch(recipe.pattern)
    {
        case fracture_pattern::clustered:
            return make_seed_cells(space, clustered_seeds(space, recipe, random), chunks);
        case fracture_pattern::radial:
            return make_seed_cells(space, radial_seeds(space, recipe, random), chunks);
        case fracture_pattern::slices:
            return make_slice_cells(space, recipe, chunks, random);
        case fracture_pattern::bricks:
            return make_brick_cells(space, recipe, chunks);
        case fracture_pattern::uniform:
        default:
            return make_seed_cells(space,
                                   uniform_seeds(space, std::clamp(recipe.piece_count, 1u, max_pieces), random),
                                   chunks);
    }
}

} // namespace unravel::fracture
