#include "nav_tile_builder.h"

#include <engine/navigation/nav_links.h>
#include <engine/navigation/nav_voxel_cache.h>

#include <logging/logging.h>

#include <DetourAlloc.h>
#include <DetourAssert.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <Recast.h>
#include <RecastAssert.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdarg>
#include <cstring>
#include <mutex>

namespace unravel
{
namespace
{

/// Recast's build context: keeps the first error the library logs, as the build's reason for failing.
class nav_build_context : public rcContext
{
public:
    nav_build_context() : rcContext(true)
    {
    }

    std::string first_error;

protected:
    void doLog(const rcLogCategory category, const char* msg, const int len) override
    {
        if(category == RC_LOG_ERROR && first_error.empty() && msg != nullptr && len > 0)
        {
            first_error.assign(msg, size_t(len));
        }
    }
};

struct heightfield_deleter
{
    void operator()(rcHeightfield* field) const
    {
        rcFreeHeightField(field);
    }
};
struct compact_deleter
{
    void operator()(rcCompactHeightfield* field) const
    {
        rcFreeCompactHeightfield(field);
    }
};
struct contours_deleter
{
    void operator()(rcContourSet* set) const
    {
        rcFreeContourSet(set);
    }
};
struct poly_mesh_deleter
{
    void operator()(rcPolyMesh* mesh) const
    {
        rcFreePolyMesh(mesh);
    }
};
struct detail_mesh_deleter
{
    void operator()(rcPolyMeshDetail* mesh) const
    {
        rcFreePolyMeshDetail(mesh);
    }
};

using clock_type = std::chrono::steady_clock;

/// The lowest and highest point of @p triangles and their solids; an empty box for none.
auto get_geometry_bounds(const nav_triangles& triangles) -> math::bbox
{
    math::bbox bounds;
    for(size_t v = 0; v < triangles.get_vertex_count(); ++v)
    {
        bounds.add_point(math::vec3(triangles.vertices[v * 3], triangles.vertices[v * 3 + 1], triangles.vertices[v * 3 + 2]));
    }
    for(const auto& solid : triangles.solids)
    {
        bounds.add_point(solid.bounds.min);
        bounds.add_point(solid.bounds.max);
    }
    return bounds;
}

/**
 * @brief Fills the voxel columns inside @p solid with one span each, from where a vertical line through the column's
 * centre enters it to where it leaves. Merged with the spans of its faces, the solid's inside is never open space;
 * the fill's own area is none, so its top keeps the area its faces gave it.
 */
void fill_solid(rcContext& context, rcHeightfield& field, const nav_solid& solid, int merge_threshold)
{
    const float cs = field.cs;
    const float ch = field.ch;
    const float field_top = field.bmax[1];
    const auto to_cell = [&](float value, float origin, int size)
    {
        return std::clamp(int(std::floor((value - origin) / cs)), 0, size - 1);
    };
    const int x0 = to_cell(solid.bounds.min.x, field.bmin[0], field.width);
    const int x1 = to_cell(solid.bounds.max.x, field.bmin[0], field.width);
    const int z0 = to_cell(solid.bounds.min.z, field.bmin[2], field.height);
    const int z1 = to_cell(solid.bounds.max.z, field.bmin[2], field.height);
    for(int z = z0; z <= z1; ++z)
    {
        const float pz = field.bmin[2] + (float(z) + 0.5f) * cs;
        for(int x = x0; x <= x1; ++x)
        {
            const float px = field.bmin[0] + (float(x) + 0.5f) * cs;
            float low = -std::numeric_limits<float>::max();
            float high = std::numeric_limits<float>::max();
            bool inside = true;
            for(const auto& plane : solid.planes)
            {
                // dot(n, p) + w <= 0 along the vertical line: n.y * y <= rest.
                const float rest = -(plane.w + plane.x * px + plane.z * pz);
                if(std::abs(plane.y) < 1e-6f)
                {
                    inside = rest >= 0.0f;
                }
                else if(plane.y > 0.0f)
                {
                    high = std::min(high, rest / plane.y);
                }
                else
                {
                    low = std::max(low, rest / plane.y);
                }
                if(!inside || low > high)
                {
                    break;
                }
            }
            if(!inside || low > high || high < field.bmin[1] || low > field_top)
            {
                continue;
            }
            low = std::max(low, field.bmin[1]);
            high = std::min(high, field_top);
            const int span_min = std::clamp(int(std::floor((low - field.bmin[1]) / ch)), 0, RC_SPAN_MAX_HEIGHT);
            const int span_max = std::clamp(int(std::ceil((high - field.bmin[1]) / ch)), span_min + 1, RC_SPAN_MAX_HEIGHT);
            rcAddSpan(&context,
                      field,
                      x,
                      z,
                      static_cast<unsigned short>(span_min),
                      static_cast<unsigned short>(span_max),
                      RC_NULL_AREA,
                      merge_threshold);
        }
    }
}

#ifndef RC_DISABLE_ASSERTS
void report_library_assert(const char* expression, const char* file, int line)
{
    APPLOG_ERROR("Navigation library check failed: {} ({}:{}).", expression, file, line);
}
#endif
} // namespace

auto nav_area_mark::make_box(const math::vec3& center, const math::vec3& half_extents, float yaw, uint8_t area)
    -> nav_area_mark
{
    nav_area_mark mark;
    mark.shape = shape_kind::convex;
    mark.area = area;
    mark.min_y = center.y - half_extents.y;
    mark.max_y = center.y + half_extents.y;
    const float c = std::cos(yaw);
    const float s = std::sin(yaw);
    const math::vec2 corners[4] = {{-half_extents.x, -half_extents.z},
                                   {half_extents.x, -half_extents.z},
                                   {half_extents.x, half_extents.z},
                                   {-half_extents.x, half_extents.z}};
    for(const auto& corner : corners)
    {
        mark.footprint.push_back({center.x + corner.x * c + corner.y * s, center.z - corner.x * s + corner.y * c});
    }
    return mark;
}

auto nav_area_mark::get_bottom() const -> float
{
    return shape == shape_kind::cylinder ? base.y : min_y;
}

auto nav_area_mark::get_top() const -> float
{
    return shape == shape_kind::cylinder ? base.y + height : max_y;
}

auto nav_area_mark::get_bounds() const -> math::bbox
{
    math::bbox bounds;
    if(shape == shape_kind::cylinder)
    {
        bounds.add_point(base - math::vec3(radius, 0.0f, radius));
        bounds.add_point(base + math::vec3(radius, height, radius));
        return bounds;
    }
    for(const auto& point : footprint)
    {
        bounds.add_point(math::vec3(point.x, min_y, point.y));
        bounds.add_point(math::vec3(point.x, max_y, point.y));
    }
    return bounds;
}

struct nav_tile_job::state
{
    enum class stage : uint8_t
    {
        extract,
        rasterize,
        compact,
        restore,
        mark,
        regions,
        contours,
        polygons,
        detail,
        links,
        create,
        graph,
        done,
    };

    explicit state(nav_tile_input in) : input(std::move(in))
    {
        output.coord = input.coord;
        current = input.voxel_cache ? stage::restore : stage::extract;
        output.stats.from_voxel_cache = input.voxel_cache != nullptr;
        output.stats.source_count = uint32_t(input.sources.size());
        if(input.capture_stages)
        {
            stages = std::make_shared<nav_tile_stages>();
            stages->cell_size = input.config.cell_size;
            stages->cell_height = input.config.cell_height;
        }
    }

    nav_tile_input input;
    nav_tile_output output;
    stage current = stage::extract;

    nav_build_context context;
    nav_triangles triangles;
    std::unique_ptr<rcHeightfield, heightfield_deleter> heightfield;
    std::unique_ptr<rcCompactHeightfield, compact_deleter> compact;
    std::unique_ptr<rcContourSet, contours_deleter> contours;
    std::unique_ptr<rcPolyMesh, poly_mesh_deleter> poly_mesh;
    std::unique_ptr<rcPolyMeshDetail, detail_mesh_deleter> detail_mesh;
    /// The links the tile adds.
    nav_link_connections links;
    /// What the stages made, when the input asks for it.
    std::shared_ptr<nav_tile_stages> stages;

    /// The tops of the compact field's voxels inside the tile, past its border: the walkable ones with their areas, or
    /// with @p by_region those in a region with their regions.
    void capture_cells(std::vector<nav_tile_stages::cell>& out, bool by_region) const
    {
        const rcCompactHeightfield& field = *compact;
        const int border = input.config.border_cells;
        for(int z = border; z < field.height - border; ++z)
        {
            for(int x = border; x < field.width - border; ++x)
            {
                const rcCompactCell& column = field.cells[x + z * field.width];
                for(unsigned int i = column.index; i < column.index + column.count; ++i)
                {
                    const rcCompactSpan& span = field.spans[i];
                    const bool is_kept = by_region ? span.reg != 0 && (span.reg & RC_BORDER_REG) == 0
                                                   : field.areas[i] != RC_NULL_AREA;
                    if(!is_kept)
                    {
                        continue;
                    }
                    nav_tile_stages::cell cell;
                    cell.top = math::vec3(field.bmin[0] + (float(x) + 0.5f) * field.cs,
                                          field.bmin[1] + float(span.y) * field.ch,
                                          field.bmin[2] + (float(z) + 0.5f) * field.cs);
                    cell.value = by_region ? span.reg : uint16_t(from_recast_area(field.areas[i]));
                    out.push_back(cell);
                }
            }
        }
    }

    void capture_contours() const
    {
        const rcContourSet& set = *contours;
        for(int i = 0; i < set.nconts; ++i)
        {
            const rcContour& contour = set.conts[i];
            nav_tile_stages::outline outline;
            outline.value = contour.reg;
            for(int v = 0; v < contour.nverts; ++v)
            {
                const int* vertex = &contour.verts[v * 4];
                outline.points.emplace_back(set.bmin[0] + float(vertex[0]) * set.cs,
                                            set.bmin[1] + float(vertex[1]) * set.ch,
                                            set.bmin[2] + float(vertex[2]) * set.cs);
            }
            stages->contours.push_back(std::move(outline));
        }
    }

    void capture_polygons() const
    {
        const rcPolyMesh& mesh = *poly_mesh;
        for(int i = 0; i < mesh.npolys; ++i)
        {
            const unsigned short* poly = &mesh.polys[i * mesh.nvp * 2];
            nav_tile_stages::outline outline;
            outline.value = from_recast_area(mesh.areas[i]);
            for(int v = 0; v < mesh.nvp && poly[v] != RC_MESH_NULL_IDX; ++v)
            {
                const unsigned short* vertex = &mesh.verts[poly[v] * 3];
                outline.points.emplace_back(mesh.bmin[0] + float(vertex[0]) * mesh.cs,
                                            mesh.bmin[1] + float(vertex[1]) * mesh.ch,
                                            mesh.bmin[2] + float(vertex[2]) * mesh.cs);
            }
            stages->polygons.push_back(std::move(outline));
        }
    }

    void capture_detail() const
    {
        const rcPolyMeshDetail& mesh = *detail_mesh;
        for(int m = 0; m < mesh.nmeshes; ++m)
        {
            const unsigned int* part = &mesh.meshes[m * 4];
            for(unsigned int t = 0; t < part[3]; ++t)
            {
                const unsigned char* triangle = &mesh.tris[(part[2] + t) * 4];
                for(int k = 0; k < 3; ++k)
                {
                    const float* vertex = &mesh.verts[(part[0] + triangle[k]) * 3];
                    stages->detail.emplace_back(vertex[0], vertex[1], vertex[2]);
                }
            }
        }
    }

    /// Ends the build without a tile, for @p reason (empty for a tile with nothing walkable).
    void finish(const std::string& reason)
    {
        if(!reason.empty())
        {
            output.error = reason;
            if(!context.first_error.empty())
            {
                output.error += " The navigation library said: " + context.first_error;
            }
        }
        current = stage::done;
        output.stages = stages;
        release();
    }

    void release()
    {
        triangles = {};
        heightfield.reset();
        compact.reset();
        contours.reset();
        poly_mesh.reset();
        detail_mesh.reset();
    }

    /// The tile's box with its border: its height the volume's, before the geometry narrows it.
    auto get_bounds() const -> math::bbox
    {
        return input.config.get_tile_bounds(input.coord, input.min_y, input.max_y);
    }

    /**
     * @brief The box the tile's voxels cover: the tile and its border across, and in height what the geometry reaches
     * within the volume, from a whole number of voxels above the world's zero so every tile voxelizes heights alike.
     * A voxel column holds RC_SPAN_MAX_HEIGHT voxels: geometry above that is left out (height_clipped).
     */
    auto get_voxel_bounds(const math::bbox& geometry) -> math::bbox
    {
        const float ch = input.config.cell_height;
        math::bbox bounds = get_bounds();
        const float low = std::max(bounds.min.y, geometry.min.y);
        const float high = std::min(bounds.max.y, geometry.max.y);
        bounds.min.y = std::floor(low / ch) * ch;
        const float voxels = std::max(1.0f, std::ceil((high - bounds.min.y) / ch) + 1.0f);
        const float limit = float(RC_SPAN_MAX_HEIGHT - 1);
        output.stats.height_clipped = voxels > limit;
        bounds.max.y = bounds.min.y + std::min(voxels, limit) * ch;
        return bounds;
    }

    void run_extract()
    {
        const auto start = clock_type::now();
        extract_nav_triangles(input.sources, get_bounds(), triangles);
        // Ground steeper than the agent's slope is not walked; its triangles still block.
        const float walkable_cos = std::cos(math::radians(input.config.walkable_slope));
        for(size_t t = 0; t < triangles.get_triangle_count(); ++t)
        {
            const float* a = &triangles.vertices[size_t(triangles.indices[t * 3]) * 3];
            const float* b = &triangles.vertices[size_t(triangles.indices[t * 3 + 1]) * 3];
            const float* c = &triangles.vertices[size_t(triangles.indices[t * 3 + 2]) * 3];
            const math::vec3 normal = math::cross(math::vec3(b[0] - a[0], b[1] - a[1], b[2] - a[2]),
                                                  math::vec3(c[0] - a[0], c[1] - a[1], c[2] - a[2]));
            const float length = math::length(normal);
            const bool walkable = length > 0.0f && normal.y / length > walkable_cos;
            triangles.areas[t] = walkable ? to_recast_area(triangles.areas[t]) : RC_NULL_AREA;
        }
        output.stats.triangle_count = uint32_t(triangles.get_triangle_count());
        output.stats.extract_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            // Each source alone, for the count of triangles it gave: only a build for the Tile Stage View pays for it.
            nav_triangles alone;
            std::vector<nav_source> one(1);
            for(const auto& source : input.sources)
            {
                alone = {};
                one[0] = source;
                extract_nav_triangles(one, get_bounds(), alone);
                stages->sources.push_back({source.entity, source.part, source.kind, uint32_t(alone.get_triangle_count())});
            }
        }
        current = stage::rasterize;
    }

    void run_rasterize()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        const math::bbox geometry = get_geometry_bounds(triangles);
        if(!geometry.is_populated() || geometry.max.y < input.min_y || geometry.min.y > input.max_y)
        {
            // Nothing to stand on: the tile is empty.
            finish({});
            return;
        }
        const math::bbox bounds = get_voxel_bounds(geometry);
        const int size = config.tile_cells + config.border_cells * 2;
        heightfield.reset(rcAllocHeightfield());
        if(!heightfield || !rcCreateHeightfield(&context,
                                                *heightfield,
                                                size,
                                                size,
                                                &bounds.min[0],
                                                &bounds.max[0],
                                                config.cell_size,
                                                config.cell_height))
        {
            finish("The tile's voxel grid could not be made.");
            return;
        }
        if(triangles.get_triangle_count() > 0 && !rcRasterizeTriangles(&context,
                                                                       triangles.vertices.data(),
                                                                       int(triangles.get_vertex_count()),
                                                                       triangles.indices.data(),
                                                                       triangles.areas.data(),
                                                                       int(triangles.get_triangle_count()),
                                                                       *heightfield,
                                                                       config.walkable_climb))
        {
            finish("The tile's triangles could not be rasterized.");
            return;
        }
        for(const auto& solid : triangles.solids)
        {
            fill_solid(context, *heightfield, solid, config.walkable_climb);
        }
        triangles = {};
        rcFilterLowHangingWalkableObstacles(&context, config.walkable_climb, *heightfield);
        rcFilterLedgeSpans(&context, config.walkable_height, config.walkable_climb, *heightfield);
        rcFilterWalkableLowHeightSpans(&context, config.walkable_height, *heightfield);
        output.stats.rasterize_ms = get_nav_milliseconds_since(start);
        current = stage::compact;
    }

    void run_compact()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        compact.reset(rcAllocCompactHeightfield());
        if(!compact ||
           !rcBuildCompactHeightfield(&context, config.walkable_height, config.walkable_climb, *heightfield, *compact))
        {
            finish("The tile's voxels could not be compacted.");
            return;
        }
        heightfield.reset();
        output.stats.span_count = uint32_t(compact->spanCount);
        if(input.keep_voxel_cache)
        {
            auto cache = std::make_shared<std::vector<uint8_t>>(make_nav_voxel_cache(*compact));
            output.stats.voxel_cache_bytes = uint32_t(cache->size());
            output.voxel_cache = std::move(cache);
        }
        output.stats.compact_ms = get_nav_milliseconds_since(start);
        current = stage::mark;
    }

    void run_restore()
    {
        const auto start = clock_type::now();
        compact.reset(rcAllocCompactHeightfield());
        if(!compact || !read_nav_voxel_cache(*input.voxel_cache, *compact))
        {
            finish("The tile's voxel cache is damaged or from another version: build the tile from its geometry.");
            return;
        }
        if(!is_cache_for(*compact))
        {
            finish("The tile's voxel cache was made for another agent, detail or tile: build the tile from its geometry.");
            return;
        }
        output.voxel_cache = input.voxel_cache;
        output.stats.voxel_cache_bytes = uint32_t(input.voxel_cache->size());
        output.stats.span_count = uint32_t(compact->spanCount);
        output.stats.compact_ms = get_nav_milliseconds_since(start);
        current = stage::mark;
    }

    /// Whether a restored @p field was voxelized as this build's config voxelizes the tile.
    auto is_cache_for(const rcCompactHeightfield& field) const -> bool
    {
        const auto& config = input.config;
        const math::bbox square = config.get_tile_bounds(input.coord, 0.0f, 0.0f);
        const int size = config.tile_cells + config.border_cells * 2;
        return field.cs == config.cell_size && field.ch == config.cell_height && field.width == size &&
               field.height == size && field.walkableHeight == config.walkable_height &&
               field.walkableClimb == config.walkable_climb && field.bmin[0] == square.min.x &&
               field.bmin[2] == square.min.z;
    }

    void run_mark()
    {
        const auto start = clock_type::now();
        std::vector<float> vertices;
        for(const auto& mark : input.marks)
        {
            const unsigned char area = to_recast_area(mark.area);
            if(mark.shape == nav_area_mark::shape_kind::cylinder)
            {
                rcMarkCylinderArea(&context, &mark.base[0], mark.radius, mark.height, area, *compact);
                continue;
            }
            if(mark.footprint.size() < 3)
            {
                continue;
            }
            vertices.clear();
            for(const auto& point : mark.footprint)
            {
                vertices.push_back(point.x);
                vertices.push_back(mark.min_y);
                vertices.push_back(point.y);
            }
            rcMarkConvexPolyArea(&context,
                                 vertices.data(),
                                 int(mark.footprint.size()),
                                 mark.min_y,
                                 mark.max_y,
                                 area,
                                 *compact);
        }
        output.stats.mark_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            capture_cells(stages->voxels, false);
        }
        current = stage::regions;
    }

    void run_regions()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        if(!rcErodeWalkableArea(&context, config.walkable_radius, *compact))
        {
            finish("The tile's walkable area could not be eroded by the agent's radius.");
            return;
        }
        // Watershed regions everywhere: a tile rebuilt from its cache then matches its bake byte for byte.
        if(!rcBuildDistanceField(&context, *compact) ||
           !rcBuildRegions(&context, *compact, config.border_cells, config.min_region_area, config.merge_region_area))
        {
            finish("The tile's regions could not be built.");
            return;
        }
        output.stats.region_count = compact->maxRegions;
        output.stats.regions_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            capture_cells(stages->regions, true);
        }
        current = stage::contours;
    }

    void run_contours()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        contours.reset(rcAllocContourSet());
        if(!contours ||
           !rcBuildContours(&context, *compact, config.max_simplification_error, config.max_edge_length, *contours))
        {
            finish("The tile's contours could not be built.");
            return;
        }
        output.stats.contour_count = uint32_t(contours->nconts);
        output.stats.contours_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            capture_contours();
        }
        current = contours->nconts > 0 ? stage::polygons : stage::done;
        if(current == stage::done)
        {
            finish({});
        }
    }

    void run_polygons()
    {
        const auto start = clock_type::now();
        poly_mesh.reset(rcAllocPolyMesh());
        if(!poly_mesh ||
           !rcBuildPolyMesh(&context, *contours, input.config.max_vertices_per_polygon, *poly_mesh))
        {
            finish("The tile's polygons could not be built.");
            return;
        }
        contours.reset();
        output.stats.polygon_count = uint32_t(poly_mesh->npolys);
        output.stats.vertex_count = uint32_t(poly_mesh->nverts);
        output.stats.polygons_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            capture_polygons();
        }
        if(poly_mesh->npolys == 0)
        {
            finish({});
            return;
        }
        current = stage::detail;
    }

    void run_detail()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        detail_mesh.reset(rcAllocPolyMeshDetail());
        if(!detail_mesh || !rcBuildPolyMeshDetail(&context,
                                                  *poly_mesh,
                                                  *compact,
                                                  config.detail_sample_distance,
                                                  config.detail_sample_max_error,
                                                  *detail_mesh))
        {
            finish("The tile's detail mesh could not be built.");
            return;
        }
        output.stats.detail_triangle_count = uint32_t(detail_mesh->ntris);
        output.stats.detail_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            capture_detail();
        }
        current = stage::links;
    }

    void run_links()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        for(const auto& link : input.links)
        {
            add_nav_link_source(link, config.agent_radius, links);
        }
        std::vector<nav_link_candidate> candidates;
        find_nav_generated_links(*compact, *poly_mesh, config, candidates);
        compact.reset();
        const uint16_t drop_flags = get_nav_link_flags(nav_link_traversal::drop);
        const uint16_t jump_flags = get_nav_link_flags(nav_link_traversal::jump);
        const uint8_t area = to_recast_area(nav_area::jump);
        for(const auto& candidate : candidates)
        {
            if(candidate.is_made)
            {
                const bool is_drop = candidate.traversal == nav_link_traversal::drop;
                links.add(candidate.start, candidate.end, config.agent_radius, is_drop ? drop_flags : jump_flags, area, false, 0);
                ++output.stats.generated_link_count;
            }
        }
        output.stats.links_ms = get_nav_milliseconds_since(start);
        if(stages)
        {
            stages->links = std::move(candidates);
        }
        current = stage::create;
    }

    void run_create()
    {
        const auto start = clock_type::now();
        const auto& config = input.config;
        const rcPolyMesh& mesh = *poly_mesh;
        if(mesh.nverts >= 0xffff)
        {
            finish("The tile has more vertices than a tile holds: choose a coarser Detail or a smaller Tile Size.");
            return;
        }
        std::vector<unsigned short> flags(size_t(mesh.npolys), 0);
        for(int i = 0; i < mesh.npolys; ++i)
        {
            flags[size_t(i)] = mesh.areas[i] != RC_NULL_AREA ? NAV_POLY_FLAG_WALK : 0;
        }

        dtNavMeshCreateParams params{};
        params.verts = mesh.verts;
        params.vertCount = mesh.nverts;
        params.polys = mesh.polys;
        params.polyAreas = mesh.areas;
        params.polyFlags = flags.data();
        params.polyCount = mesh.npolys;
        params.nvp = mesh.nvp;
        params.detailMeshes = detail_mesh->meshes;
        params.detailVerts = detail_mesh->verts;
        params.detailVertsCount = detail_mesh->nverts;
        params.detailTris = detail_mesh->tris;
        params.detailTriCount = detail_mesh->ntris;
        params.tileX = input.coord.x;
        params.tileY = input.coord.z;
        params.tileLayer = 0;
        std::memcpy(params.bmin, mesh.bmin, sizeof(params.bmin));
        std::memcpy(params.bmax, mesh.bmax, sizeof(params.bmax));
        params.walkableHeight = config.agent_height;
        params.walkableRadius = config.agent_radius;
        params.walkableClimb = config.agent_climb;
        params.cs = config.cell_size;
        params.ch = config.cell_height;
        params.buildBvTree = true;
        if(links.size() > 0)
        {
            params.offMeshConVerts = links.points.data();
            params.offMeshConRad = links.reach.data();
            params.offMeshConFlags = links.flags.data();
            params.offMeshConAreas = links.areas.data();
            params.offMeshConDir = links.directions.data();
            params.offMeshConUserID = links.ids.data();
            params.offMeshConCount = int(links.size());
        }

        unsigned char* data = nullptr;
        int data_size = 0;
        if(!dtCreateNavMeshData(&params, &data, &data_size))
        {
            finish("The tile's navigation data could not be made.");
            return;
        }
        // Detour keeps the links whose start lies in the tile: a wide link or one at the edge may start in the next.
        const auto* header = reinterpret_cast<const dtMeshHeader*>(data);
        output.stats.link_count = uint32_t(header->offMeshConCount);
        output.data.assign(data, data + data_size);
        dtFree(data);
        output.stats.data_bytes = uint32_t(data_size);
        output.stats.create_ms = get_nav_milliseconds_since(start);
        output.stages = stages;
        release();
        current = stage::graph;
    }

    void run_graph()
    {
        const auto start = clock_type::now();
        output.graph = make_nav_tile_graph(output.data, input.area_costs);
        output.stats.graph_ms = get_nav_milliseconds_since(start);
        finish({});
    }
};

nav_tile_job::nav_tile_job(nav_tile_input input) : state_(std::make_unique<state>(std::move(input)))
{
}

nav_tile_job::~nav_tile_job() = default;

auto nav_tile_job::step() -> bool
{
    auto& s = *state_;
    const auto start = clock_type::now();
    switch(s.current)
    {
        case state::stage::extract:
            s.run_extract();
            break;
        case state::stage::rasterize:
            s.run_rasterize();
            break;
        case state::stage::compact:
            s.run_compact();
            break;
        case state::stage::restore:
            s.run_restore();
            break;
        case state::stage::mark:
            s.run_mark();
            break;
        case state::stage::regions:
            s.run_regions();
            break;
        case state::stage::contours:
            s.run_contours();
            break;
        case state::stage::polygons:
            s.run_polygons();
            break;
        case state::stage::detail:
            s.run_detail();
            break;
        case state::stage::links:
            s.run_links();
            break;
        case state::stage::create:
            s.run_create();
            break;
        case state::stage::graph:
            s.run_graph();
            break;
        case state::stage::done:
            return false;
    }
    s.output.stats.total_ms += get_nav_milliseconds_since(start);
    return s.current != state::stage::done;
}

void nav_tile_job::run()
{
    while(step())
    {
    }
}

auto nav_tile_job::is_done() const -> bool
{
    return state_->current == state::stage::done;
}

auto nav_tile_job::get_input() const -> const nav_tile_input&
{
    return state_->input;
}

auto nav_tile_job::get_output() -> nav_tile_output&
{
    return state_->output;
}

auto build_nav_tile(nav_tile_input input) -> nav_tile_output
{
    nav_tile_job job(std::move(input));
    job.run();
    return std::move(job.get_output());
}

void install_nav_library_hooks()
{
#ifndef RC_DISABLE_ASSERTS
    static std::once_flag installed;
    std::call_once(installed,
                   []()
                   {
                       rcAssertFailSetCustom(&report_library_assert);
                       dtAssertFailSetCustom(&report_library_assert);
                   });
#endif
}

} // namespace unravel
