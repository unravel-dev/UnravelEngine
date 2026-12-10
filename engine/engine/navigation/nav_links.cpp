#include "nav_links.h"

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <DetourNavMesh.h>
#include <Recast.h>

#include <logging/logging.h>
#include <hpp/optional.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace
{
/// Generated links along a wall stand this many agent radii apart.
constexpr float generated_link_spacing_radii = 4.0f;
/// The most drops and jumps one tile looks at.
constexpr size_t max_link_candidates = 512;

/// Reads the columns of a tile's eroded field for Generate Links, in world space.
class link_field
{
public:
    link_field(const rcCompactHeightfield& field, const nav_build_config& config)
        : field_(field)
        , climb_(config.agent_climb)
        , height_(config.agent_height)
    {
    }

    /// The column at @p x, @p z; null outside the field.
    auto get_column(float x, float z) const -> const rcCompactCell*
    {
        const int cx = int(std::floor((x - field_.bmin[0]) / field_.cs));
        const int cz = int(std::floor((z - field_.bmin[2]) / field_.cs));
        if(cx < 0 || cz < 0 || cx >= field_.width || cz >= field_.height)
        {
            return nullptr;
        }
        return &field_.cells[cx + cz * field_.width];
    }

    auto get_floor(unsigned int span) const -> float
    {
        return field_.bmin[1] + float(field_.spans[span].y) * field_.ch;
    }

    /// The open space above @p span, in metres: unbounded when nothing is above it.
    auto get_room(unsigned int span) const -> float
    {
        const unsigned int h = field_.spans[span].h;
        return h >= 0xffu ? std::numeric_limits<float>::max() : float(h) * field_.ch;
    }

    /// The ground of @p column within a step of @p y with room for the agent, walkable or not; -1 for none.
    auto find_level(const rcCompactCell& column, float y, bool walkable_only) const -> int64_t
    {
        for(unsigned int i = column.index; i < column.index + column.count; ++i)
        {
            if(std::abs(get_floor(i) - y) <= climb_ && get_room(i) >= height_ &&
               (!walkable_only || field_.areas[i] != RC_NULL_AREA))
            {
                return int64_t(i);
            }
        }
        return -1;
    }

    /// Whether @p column is open air at @p y: no ground there, and room above whatever ground is below.
    auto is_open(const rcCompactCell& column, float y) const -> bool
    {
        if(column.count == 0)
        {
            return true;
        }
        for(unsigned int i = column.index; i < column.index + column.count; ++i)
        {
            const float floor = get_floor(i);
            if(floor > y - climb_ && floor <= y + height_)
            {
                return false;
            }
        }
        for(unsigned int i = column.index; i < column.index + column.count; ++i)
        {
            const float floor = get_floor(i);
            if(floor < y - climb_ && (get_room(i) == std::numeric_limits<float>::max() || floor + get_room(i) >= y + height_))
            {
                return true;
            }
        }
        return false;
    }

    /// The highest walkable ground of @p column lower than a step below @p y, with room for the agent.
    auto find_below(const rcCompactCell& column, float y) const -> hpp::optional<float>
    {
        hpp::optional<float> best;
        for(unsigned int i = column.index; i < column.index + column.count; ++i)
        {
            const float floor = get_floor(i);
            if(floor < y - climb_ && get_room(i) >= height_ && field_.areas[i] != RC_NULL_AREA && (!best || floor > *best))
            {
                best = floor;
            }
        }
        return best;
    }

    auto get_cell_size() const -> float
    {
        return field_.cs;
    }

private:
    const rcCompactHeightfield& field_;
    float climb_ = 0.0f;
    float height_ = 0.0f;
};

/// What one probe out from a wall found.
struct link_probe
{
    hpp::optional<nav_link_candidate> drop;
    hpp::optional<nav_link_candidate> jump;
    /// The width of the gap the jump crosses.
    float gap = 0.0f;
};

/// Looks out from @p at, a point of a wall of the mesh, along @p out for a ledge with ground below or across a gap.
auto probe_nav_ledge(const link_field& field, const nav_build_config& config, const math::vec3& at, const math::vec2& out)
    -> link_probe
{
    link_probe found;
    const float cs = field.get_cell_size();
    const float radius = config.agent_radius;
    const auto get_point = [&](float distance)
    {
        return math::vec2(at.x + out.x * distance, at.z + out.y * distance);
    };
    // Past the ground the agent's radius keeps it off, to the edge.
    const float lip_limit = radius * 2.0f + cs * 2.0f;
    float distance = cs * 0.5f;
    const rcCompactCell* column = nullptr;
    while(true)
    {
        const math::vec2 point = get_point(distance);
        column = field.get_column(point.x, point.y);
        if(column == nullptr)
        {
            return found;
        }
        if(field.find_level(*column, at.y, false) < 0)
        {
            break;
        }
        distance += cs;
        if(distance > lip_limit)
        {
            // Level ground goes on: the wall is something the radius keeps the agent from, not an edge.
            return found;
        }
    }
    const float edge = distance;
    if(!field.is_open(*column, at.y))
    {
        return found;
    }

    // A drop: walkable ground below, an agent's radius past the edge so it clears it.
    for(float d = edge + radius; d <= edge + radius * 2.0f + cs; d += cs)
    {
        const math::vec2 point = get_point(d);
        const rcCompactCell* below = field.get_column(point.x, point.y);
        if(below == nullptr || field.find_level(*below, at.y, false) >= 0)
        {
            break;
        }
        if(const auto floor = field.find_below(*below, at.y))
        {
            nav_link_candidate drop;
            drop.start = at;
            drop.end = math::vec3(point.x, *floor, point.y);
            drop.traversal = nav_link_traversal::drop;
            found.drop = drop;
            break;
        }
    }

    // A jump: open air out to ground of the same height, walkable an agent's radius past its edge.
    if(config.max_jump > 0.0f)
    {
        const float limit = edge + std::max(config.max_jump * 2.0f, config.max_jump + 2.0f);
        float far_side = -1.0f;
        for(float d = edge; d <= limit; d += cs)
        {
            const math::vec2 point = get_point(d);
            const rcCompactCell* across = field.get_column(point.x, point.y);
            if(across == nullptr)
            {
                break;
            }
            if(field.find_level(*across, at.y, false) >= 0)
            {
                far_side = d;
                break;
            }
            if(!field.is_open(*across, at.y))
            {
                break;
            }
        }
        for(float d = far_side + radius; far_side >= 0.0f && d <= far_side + radius * 2.0f + cs * 2.0f; d += cs)
        {
            const math::vec2 point = get_point(d);
            const rcCompactCell* landing = field.get_column(point.x, point.y);
            if(landing == nullptr || field.find_level(*landing, at.y, false) < 0)
            {
                break;
            }
            const int64_t span = field.find_level(*landing, at.y, true);
            if(span >= 0)
            {
                nav_link_candidate jump;
                jump.start = at;
                jump.end = math::vec3(point.x, field.get_floor(uint32_t(span)), point.y);
                jump.traversal = nav_link_traversal::jump;
                found.jump = jump;
                found.gap = far_side - edge;
                break;
            }
        }
    }
    return found;
}

/// Whether a candidate of @p traversal already starts within @p spacing of @p start.
auto has_nav_candidate_near(const std::vector<nav_link_candidate>& candidates,
                            size_t first,
                            const math::vec3& start,
                            nav_link_traversal traversal,
                            bool is_made,
                            float spacing) -> bool
{
    for(size_t i = first; i < candidates.size(); ++i)
    {
        const auto& other = candidates[i];
        if(other.traversal == traversal && other.is_made == is_made && math::distance(other.start, start) < spacing)
        {
            return true;
        }
    }
    return false;
}

/// Keeps what @p probe found, in @p out.
void keep_nav_probe(link_probe probe, const nav_build_config& config, float spacing, size_t first, std::vector<nav_link_candidate>& out)
{
    const auto keep = [&](nav_link_candidate candidate)
    {
        if(!has_nav_candidate_near(out, first, candidate.start, candidate.traversal, candidate.is_made, spacing))
        {
            out.push_back(std::move(candidate));
        }
    };
    if(probe.jump && probe.gap <= config.max_jump)
    {
        probe.jump->is_made = true;
        keep(*probe.jump);
        return;
    }
    if(probe.drop)
    {
        const float depth = probe.drop->start.y - probe.drop->end.y;
        probe.drop->is_made = depth <= config.max_drop;
        if(!probe.drop->is_made)
        {
            probe.drop->reason =
                fmt::format("The landing is {:.1f} m below. Max Drop is {:.1f} m.", depth, config.max_drop);
        }
        keep(*probe.drop);
    }
    if(probe.jump)
    {
        probe.jump->reason = fmt::format("The gap is {:.1f} m across. Max Jump is {:.1f} m.", probe.gap, config.max_jump);
        keep(*probe.jump);
    }
}

} // namespace

auto get_nav_link_id(const hpp::uuid& id) -> uint32_t
{
    const auto bytes = id.as_array();
    const auto hash = uint32_t(XXH3_64bits(bytes.data(), bytes.size()));
    return hash != 0 ? hash : 1;
}

auto get_nav_link_flags(nav_link_traversal traversal) -> uint16_t
{
    return uint16_t(NAV_POLY_FLAG_WALK | ((uint16_t(traversal) << NAV_POLY_TRAVERSAL_SHIFT) & NAV_POLY_TRAVERSAL_MASK));
}

auto get_nav_link_traversal(uint16_t flags) -> nav_link_traversal
{
    const auto value = uint16_t((flags & NAV_POLY_TRAVERSAL_MASK) >> NAV_POLY_TRAVERSAL_SHIFT);
    return value <= uint16_t(nav_link_traversal::custom) ? nav_link_traversal(value) : nav_link_traversal::walk;
}

void nav_link_connections::add(const math::vec3& start,
                               const math::vec3& end,
                               float link_reach,
                               uint16_t link_flags,
                               uint8_t recast_area,
                               bool two_way,
                               uint32_t id)
{
    points.insert(points.end(), {start.x, start.y, start.z, end.x, end.y, end.z});
    reach.push_back(link_reach);
    flags.push_back(link_flags);
    areas.push_back(recast_area);
    directions.push_back(two_way ? uint8_t(DT_OFFMESH_CON_BIDIR) : uint8_t(0));
    ids.push_back(id);
}

void add_nav_link_source(const nav_link_source& link, float radius, nav_link_connections& out)
{
    const uint16_t flags = get_nav_link_flags(link.traversal);
    const uint8_t area = to_recast_area(link.area);
    const float diameter = std::max(radius, 0.05f) * 2.0f;
    if(!(link.width > diameter))
    {
        out.add(link.start, link.end, radius, flags, area, link.two_way, link.id);
        return;
    }
    // Across the way from start to end, one link every agent's width.
    math::vec2 along(link.end.x - link.start.x, link.end.z - link.start.z);
    const float length = math::length(along);
    along = length > 1e-4f ? along / length : math::vec2(0.0f, 1.0f);
    const math::vec3 across(along.y, 0.0f, -along.x);
    const int count = int(std::floor(link.width / diameter)) + 1;
    const float spacing = link.width / float(count - 1);
    for(int i = 0; i < count; ++i)
    {
        const math::vec3 offset = across * (float(i) * spacing - link.width * 0.5f);
        out.add(link.start + offset, link.end + offset, radius, flags, area, link.two_way, link.id);
    }
}

void find_nav_generated_links(const rcCompactHeightfield& field,
                              const rcPolyMesh& mesh,
                              const nav_build_config& config,
                              std::vector<nav_link_candidate>& out)
{
    if(!config.generate_links || mesh.npolys == 0)
    {
        return;
    }
    const link_field reader(field, config);
    const float spacing = std::max(config.agent_radius * generated_link_spacing_radii, field.cs * 2.0f);
    const size_t first = out.size();
    const int nvp = mesh.nvp;
    const auto get_vertex = [&](unsigned short index)
    {
        const unsigned short* v = &mesh.verts[size_t(index) * 3];
        return math::vec3(mesh.bmin[0] + float(v[0]) * mesh.cs,
                          mesh.bmin[1] + float(v[1]) * mesh.ch,
                          mesh.bmin[2] + float(v[2]) * mesh.cs);
    };
    for(int i = 0; i < mesh.npolys && out.size() - first < max_link_candidates; ++i)
    {
        const unsigned short* poly = &mesh.polys[size_t(i) * size_t(nvp) * 2];
        if(mesh.areas[i] == RC_NULL_AREA)
        {
            continue;
        }
        int count = 0;
        math::vec2 middle(0.0f);
        while(count < nvp && poly[count] != RC_MESH_NULL_IDX)
        {
            const math::vec3 vertex = get_vertex(poly[count]);
            middle += math::vec2(vertex.x, vertex.z);
            ++count;
        }
        if(count < 3)
        {
            continue;
        }
        middle /= float(count);
        for(int j = 0; j < count; ++j)
        {
            // A wall of the mesh: neither a neighbour polygon nor the tile's edge.
            if(poly[nvp + j] != RC_MESH_NULL_IDX)
            {
                continue;
            }
            const math::vec3 a = get_vertex(poly[j]);
            const math::vec3 b = get_vertex(poly[(j + 1) % count]);
            const math::vec2 edge(b.x - a.x, b.z - a.z);
            const float length = math::length(edge);
            if(length < 1e-4f)
            {
                continue;
            }
            math::vec2 normal(edge.y / length, -edge.x / length);
            const math::vec2 half_way(0.5f * (a.x + b.x), 0.5f * (a.z + b.z));
            if(math::dot(normal, half_way - middle) < 0.0f)
            {
                normal = -normal;
            }
            const int samples = std::max(1, int(std::lround(length / spacing)));
            for(int k = 0; k < samples; ++k)
            {
                const float t = (float(k) + 0.5f) / float(samples);
                const math::vec3 at = a + (b - a) * t;
                keep_nav_probe(probe_nav_ledge(reader, config, at, normal), config, spacing * 0.5f, first, out);
            }
        }
    }
}

} // namespace unravel
