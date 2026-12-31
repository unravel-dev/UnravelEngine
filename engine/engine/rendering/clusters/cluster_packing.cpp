#include "cluster_packing.h"
#include "cluster_mesh.h"

#include <engine/rendering/mesh_triangles.h>

#include <bx/math.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace
{

/// The words of the first corner of a cluster.
constexpr size_t cluster_corner_words = 3;
/// The most steps of a position along an axis: 10 bits.
constexpr float cluster_most_steps = 1023.0f;
/// The step of the positions in sides of a typical triangle of the cluster: fine enough to tell which pixels it covers.
constexpr float cluster_step_of_side = 0.03f;

/// The words that @p count values of @p width bits take.
auto count_packed_words(size_t count, uint32_t width) -> size_t
{
    return (count * width + 31) / 32;
}

/// Adds values to words bit by bit.
class cluster_bit_writer
{
public:
    /// Starts at a new word of @p words.
    explicit cluster_bit_writer(std::vector<uint32_t>& words) : words_(words)
    {
    }

    /// Adds the low @p width bits of @p value, which has no others.
    void add(uint32_t value, uint32_t width)
    {
        if(width == 0)
        {
            return;
        }
        if(used_ == 32)
        {
            words_.push_back(0u);
            used_ = 0;
        }
        words_.back() |= value << used_;
        const uint32_t fitting = 32 - used_;
        if(width > fitting)
        {
            words_.push_back(value >> fitting);
        }
        used_ = width > fitting ? width - fitting : used_ + width;
    }

private:
    std::vector<uint32_t>& words_;
    /// The bits used of the last word. A word is added with the first bit.
    uint32_t used_ = 32;
};

/// The @p width bits from bit @p first_bit after the start of word @p first_word on. MIRROR of ClusterReadBits.
auto read_packed(hpp::span<const uint32_t> words, size_t first_word, uint32_t width, size_t first_bit) -> uint32_t
{
    const size_t word = first_word + first_bit / 32;
    const auto shift = uint32_t(first_bit % 32);
    if(width == 0)
    {
        return 0;
    }
    uint32_t bits = words[word] >> shift;
    if(shift + width > 32)
    {
        bits |= words[word + 1] << (32 - shift);
    }
    return width < 32 ? bits & ((1u << width) - 1u) : bits;
}

/// The corners of @p triangle from the one that comes first among the vertices on, so in the same winding.
auto start_at_first_corner(cluster_triangle triangle) -> cluster_triangle
{
    std::rotate(triangle.begin(), std::min_element(triangle.begin(), triangle.end()), triangle.end());
    return triangle;
}

/// The side of a square as large as a triangle of @p parts is, on average.
auto get_typical_side(const cluster_parts& parts) -> float
{
    float sides = 0.0f;
    for(const cluster_triangle& triangle : parts.triangles)
    {
        sides += std::sqrt(get_triangle_area(parts.positions[triangle[0]], parts.positions[triangle[1]], parts.positions[triangle[2]]));
    }
    return sides / float(std::max<size_t>(parts.triangles.size(), 1));
}

void pack_positions(const cluster_parts& parts, cluster_record& record, cluster_widths& widths, std::vector<uint32_t>& words)
{
    math::bbox bounds;
    for(const math::vec3& position : parts.positions)
    {
        bounds.add_point(position);
    }
    const math::vec3 least = bounds.min;
    const math::vec3 extent = bounds.get_dimensions();
    const float largest = std::max({extent.x, extent.y, extent.z});
    record.position_step = std::max({largest / cluster_most_steps,
                                     get_typical_side(parts) * cluster_step_of_side,
                                     parts.position_step,
                                     std::numeric_limits<float>::min()});
    const auto count_steps = [&](float distance)
    {
        // The order of the arguments gives a distance that is no number the most steps.
        return uint32_t(std::max(0.0f, std::min(cluster_most_steps, std::round(distance / record.position_step))));
    };
    for(int axis = 0; axis < 3; ++axis)
    {
        widths.position[size_t(axis)] = bx::findLastSet(count_steps(extent[axis]));
        words.push_back(math::floatBitsToUint(least[axis]));
    }
    cluster_bit_writer writer(words);
    for(const math::vec3& position : parts.positions)
    {
        for(int axis = 0; axis < 3; ++axis)
        {
            writer.add(count_steps(position[axis] - least[axis]), widths.position[size_t(axis)]);
        }
    }
}

void pack_vertices(const cluster_parts& parts, cluster_record& record, cluster_widths& widths, std::vector<uint32_t>& words)
{
    const auto range = std::minmax_element(parts.vertices.begin(), parts.vertices.end());
    record.first_vertex = *range.first;
    widths.vertex = bx::findLastSet(*range.second - *range.first);
    cluster_bit_writer writer(words);
    for(const uint32_t vertex : parts.vertices)
    {
        writer.add(vertex - record.first_vertex, widths.vertex);
    }
}

void pack_triangles(const cluster_parts& parts, cluster_widths& widths, std::vector<uint32_t>& words)
{
    uint32_t widest = 0;
    for(const cluster_triangle& triangle : parts.triangles)
    {
        const auto range = std::minmax_element(triangle.begin(), triangle.end());
        widest = std::max(widest, *range.second - *range.first);
    }
    widths.corner = bx::findLastSet(uint32_t(parts.vertices.size()) - 1);
    widths.span = bx::findLastSet(widest);
    cluster_bit_writer writer(words);
    for(const cluster_triangle& triangle : parts.triangles)
    {
        const cluster_triangle corners = start_at_first_corner(triangle);
        writer.add(corners[0], widths.corner);
        writer.add(corners[1] - corners[0], widths.span);
        writer.add(corners[2] - corners[0], widths.span);
    }
}

} // namespace

auto cluster_widths::pack() const -> uint32_t
{
    return vertex | (position[0] << 6u) | (position[1] << 10u) | (position[2] << 14u) | (corner << 18u) | (span << 22u);
}

auto cluster_widths::unpack(uint32_t packed) -> cluster_widths
{
    cluster_widths widths;
    widths.vertex = packed & 63u;
    widths.position = {(packed >> 6u) & 15u, (packed >> 10u) & 15u, (packed >> 14u) & 15u};
    widths.corner = (packed >> 18u) & 15u;
    widths.span = (packed >> 22u) & 15u;
    return widths;
}

void pack_cluster(const cluster_parts& parts, cluster_record& record, std::vector<uint32_t>& words)
{
    cluster_widths widths;
    record.first_word = uint32_t(words.size());
    pack_positions(parts, record, widths, words);
    pack_vertices(parts, record, widths, words);
    pack_triangles(parts, widths, words);
    record.widths = widths.pack();
}

packed_cluster::packed_cluster(const cluster_record& record, hpp::span<const uint32_t> words)
    : words_(words)
    , widths_(cluster_widths::unpack(record.widths))
    , step_(record.position_step)
    , first_vertex_(record.first_vertex)
{
    const size_t vertex_count = record.get_vertex_count();
    for(int axis = 0; axis < 3; ++axis)
    {
        least_[axis] = math::uintBitsToFloat(words_[record.first_word + size_t(axis)]);
    }
    positions_ = record.first_word + cluster_corner_words;
    vertices_ = positions_ + count_packed_words(vertex_count, widths_.get_position_bits());
    triangles_ = vertices_ + count_packed_words(vertex_count, widths_.vertex);
}

auto packed_cluster::get_vertex(uint32_t vertex) const -> uint32_t
{
    return first_vertex_ + read_packed(words_, vertices_, widths_.vertex, size_t(vertex) * widths_.vertex);
}

auto packed_cluster::get_position(uint32_t vertex) const -> math::vec3
{
    const uint32_t width = widths_.get_position_bits();
    uint32_t steps = read_packed(words_, positions_, width, size_t(vertex) * width);
    math::vec3 position = least_;
    for(int axis = 0; axis < 3; ++axis)
    {
        const uint32_t axis_width = widths_.position[size_t(axis)];
        position[axis] += float(steps & ((1u << axis_width) - 1u)) * step_;
        steps >>= axis_width;
    }
    return position;
}

auto packed_cluster::get_farthest() const -> math::vec3
{
    math::vec3 farthest = math::abs(least_);
    for(int axis = 0; axis < 3; ++axis)
    {
        farthest[axis] += float(1u << widths_.position[size_t(axis)]) * step_;
    }
    return farthest;
}

auto packed_cluster::get_triangle(uint32_t triangle) const -> cluster_triangle
{
    const uint32_t width = widths_.corner + 2 * widths_.span;
    const size_t start = size_t(triangle) * width;
    const uint32_t first = read_packed(words_, triangles_, widths_.corner, start);
    return {first,
            first + read_packed(words_, triangles_, widths_.span, start + widths_.corner),
            first + read_packed(words_, triangles_, widths_.span, start + widths_.corner + widths_.span)};
}

} // namespace unravel
