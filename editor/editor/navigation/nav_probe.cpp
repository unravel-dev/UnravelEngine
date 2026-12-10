#include "nav_probe.h"

#include <editor/editing/editing_manager.h>
#include <editor/navigation/nav_bake_service.h>
#include <editor/navigation/nav_overlay.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/ecs.h>
#include <engine/navigation/nav_world.h>
#include <engine/rendering/camera.h>
#include <engine/settings/settings.h>

#include <concurrency/parallel.h>

#include <DetourNavMesh.h>

#include <algorithm>
#include <cmath>
#include <map>

namespace unravel
{

namespace
{
/// How far above the mesh the probe draws, over the overlay.
constexpr float NAV_PROBE_LIFT = 0.1f;
/// The most corridor polygons outlined along a path.
constexpr size_t NAV_PROBE_MAX_CORRIDOR = 512;
/// The most vertices one debug draw list takes.
constexpr size_t NAV_PROBE_MAX_LIST = 30000;

auto to_probe_abgr(const math::color& color, float alpha) -> uint32_t
{
    const auto channel = [](float value) -> uint32_t
    {
        return uint32_t(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return (channel(alpha) << 24u) | (channel(color.value.b) << 16u) | (channel(color.value.g) << 8u) | channel(color.value.r);
}

auto to_probe_vec(const math::vec3& value) -> bx::Vec3
{
    return {value.x, value.y, value.z};
}

auto get_probe_areas(rtti::context& ctx) -> std::vector<nav_area_type>
{
    if(ctx.has<settings>() && !ctx.get<settings>().navigation.areas.empty())
    {
        return ctx.get<settings>().navigation.areas;
    }
    return get_builtin_nav_areas();
}

auto get_probe_area_color(const std::vector<nav_area_type>& areas, uint32_t area) -> math::color
{
    return area < areas.size() ? areas[area].color : math::color(0.6f, 0.6f, 0.6f, 1.0f);
}

auto get_probe_source_kind(nav_source_kind kind) -> const char*
{
    switch(kind)
    {
        case nav_source_kind::box:
            return "Box";
        case nav_source_kind::sphere:
            return "Sphere";
        case nav_source_kind::capsule:
            return "Capsule";
        case nav_source_kind::cylinder:
            return "Cylinder";
        case nav_source_kind::mesh:
            return "Mesh";
        case nav_source_kind::terrain:
            return "Terrain";
        case nav_source_kind::foliage:
            return "Foliage";
        case nav_source_kind::convex_mesh:
            return "Convex Mesh";
    }
    return "Source";
}

/// The volume of @p owner as the bake service lists it.
auto find_probe_volume(rtti::context& ctx, uint64_t owner) -> const nav_volume_status*
{
    if(owner == 0 || !ctx.has<nav_bake_service>())
    {
        return nullptr;
    }
    for(const auto& status : ctx.get_cached<nav_bake_service>().get_statuses())
    {
        if(status.owner == owner)
        {
            return &status;
        }
    }
    return nullptr;
}

/// A tile report with everything the main thread knows, and the input to build it from when a volume plans it.
struct prepared_tile
{
    nav_tile_report report;
    hpp::optional<nav_tile_input> input;
};

auto prepare_tile_report(rtti::context& ctx, uint32_t agent_type, const nav_tile_coord& coord) -> prepared_tile
{
    prepared_tile prepared;
    auto& report = prepared.report;
    report.agent_type = agent_type;
    report.coord = coord;
    if(!ctx.has<nav_world>())
    {
        report.error = "Navigation is not running.";
        return prepared;
    }
    const auto& world = ctx.get_cached<nav_world>();
    uint64_t owner = 0;
    if(const auto* tile = world.find_tile(agent_type, coord))
    {
        report.in_world = true;
        report.bytes = tile->data.size();
        owner = tile->owner;
        if(const auto* mesh = world.get_navmesh(agent_type))
        {
            if(const dtMeshTile* built = mesh->getTileAt(coord.x, coord.z, 0); built != nullptr && built->header != nullptr)
            {
                report.polygons = uint32_t(built->header->polyCount);
            }
        }
    }
    const auto source = ctx.has<nav_bake_service>()
                            ? ctx.get_cached<nav_bake_service>().find_tile_source(agent_type, coord, owner)
                            : hpp::nullopt;
    if(!source)
    {
        report.error = report.in_world
                           ? "The tile came from a volume's file or a build in play: no Nav Mesh Volume of the main scene "
                             "plans it now, so its stages cannot be shown."
                           : "No Nav Mesh Volume of the main scene covers this tile for this agent type.";
        return prepared;
    }
    if(const auto* volume = find_probe_volume(ctx, source->owner))
    {
        report.volume = volume->entity;
        report.volume_name = volume->name;
    }
    if(!source->error.empty())
    {
        report.error = source->error;
    }
    nav_tile_input input = source->plan->tiles[source->index].input;
    // From the geometry, so the voxels show; nothing kept but the stages.
    input.voxel_cache = nullptr;
    input.keep_voxel_cache = false;
    input.capture_stages = true;
    prepared.input = std::move(input);
    return prepared;
}

/// Builds the tile with every stage into @p report; any thread.
void build_tile_report(nav_tile_report& report, nav_tile_input input)
{
    auto output = build_nav_tile(std::move(input));
    report.is_built = true;
    report.stats = output.stats;
    report.stages = output.stages;
    if(!output.error.empty())
    {
        report.error = output.error;
    }
}

/// Names the report's sources by their entities in the main scene.
void name_tile_sources(rtti::context& ctx, nav_tile_report& report)
{
    if(!report.stages || !ctx.has<ecs>())
    {
        return;
    }
    auto& scn = ctx.get_cached<ecs>().get_scene();
    for(const auto& source : report.stages->sources)
    {
        nav_tile_source_report item;
        item.kind = get_probe_source_kind(source.kind);
        item.triangles = source.triangles;
        if(scn.registry)
        {
            if(const auto entity = scn.find_entity_by_uuid(source.entity))
            {
                item.entity = entity.entity();
                const auto* tag = entity.try_get<tag_component>();
                item.name = tag != nullptr ? tag->name : std::string();
            }
        }
        report.sources.push_back(std::move(item));
    }
    // The heaviest first: what to simplify when a tile is slow.
    std::stable_sort(report.sources.begin(),
                     report.sources.end(),
                     [](const nav_tile_source_report& lhs, const nav_tile_source_report& rhs)
                     {
                         return lhs.triangles > rhs.triangles;
                     });
}

/// Appends a flat square of side @p size centred on @p center to @p out.
void add_probe_cell(std::vector<DdVertex>& out, const math::vec3& center, float size)
{
    const float half = size * 0.45f;
    const DdVertex a{center.x - half, center.y, center.z - half};
    const DdVertex b{center.x + half, center.y, center.z - half};
    const DdVertex c{center.x + half, center.y, center.z + half};
    const DdVertex d{center.x - half, center.y, center.z + half};
    out.insert(out.end(), {a, b, c, a, c, d});
}

void draw_probe_list(gfx::dd_raii& dd, const std::vector<DdVertex>& vertices, bool triangles)
{
    const size_t step = triangles ? 3 : 2;
    const size_t chunk = NAV_PROBE_MAX_LIST - NAV_PROBE_MAX_LIST % step;
    for(size_t first = 0; first < vertices.size(); first += chunk)
    {
        const auto count = uint32_t(std::min(chunk, vertices.size() - first));
        if(triangles)
        {
            dd.encoder.drawTriList(count, vertices.data() + first);
        }
        else
        {
            dd.encoder.drawLineList(count, vertices.data() + first);
        }
    }
}
} // namespace

auto get_nav_tile_stage_name(nav_tile_stage stage) -> const char*
{
    switch(stage)
    {
        case nav_tile_stage::none:
            return "None";
        case nav_tile_stage::voxels:
            return "Voxels";
        case nav_tile_stage::regions:
            return "Regions";
        case nav_tile_stage::contours:
            return "Contours";
        case nav_tile_stage::polygons:
            return "Polygons";
        case nav_tile_stage::detail:
            return "Detail";
    }
    return "None";
}

/// A tile build the card waits for: the worker writes the report, then sets done.
struct nav_probe::tile_build
{
    nav_tile_coord coord;
    uint32_t agent_type = 0;
    std::atomic<bool> done{false};
    nav_tile_report report;
    bool is_named = false;
    /// The stage's geometry, made once per stage shown: by colour, triangles and lines.
    nav_tile_stage cached_stage = nav_tile_stage::none;
    std::vector<std::pair<uint32_t, std::vector<DdVertex>>> triangles;
    std::vector<std::pair<uint32_t, std::vector<DdVertex>>> lines;
};

nav_probe::nav_probe() = default;

nav_probe::~nav_probe() = default;

auto nav_probe::init(rtti::context& ctx) -> bool
{
    (void)ctx;
    return true;
}

auto nav_probe::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    tile_.reset();
    return true;
}

auto nav_probe::find_path(rtti::context& ctx,
                          const math::vec3& from,
                          const math::vec3& to,
                          const nav_query_filter& filter,
                          nav_path& out) -> bool
{
    if(!ctx.has<nav_world>())
    {
        out = nav_path{};
        out.reason = "Navigation is not running.";
        return false;
    }
    return find_nav_path(ctx.get_cached<nav_world>(), from, to, filter, out);
}

auto nav_probe::inspect_point(rtti::context& ctx, uint32_t agent_type, const math::vec3& point, float max_distance)
    -> hpp::optional<nav_point_report>
{
    if(!ctx.has<nav_world>())
    {
        return hpp::nullopt;
    }
    const auto& world = ctx.get_cached<nav_world>();
    nav_query_filter filter;
    filter.agent_type = agent_type;
    const auto hit = sample_nav_position(world, point, max_distance, filter);
    if(!hit)
    {
        return hpp::nullopt;
    }
    nav_point_report report;
    report.position = hit->position;
    report.polygon = hit->polygon;
    report.area = hit->area;
    const auto areas = get_probe_areas(ctx);
    report.area_name = hit->area < areas.size() ? areas[hit->area].name : "Area " + std::to_string(hit->area);
    report.cost = world.get_area_cost(hit->area);
    report.island = hit->island;
    if(const auto* mesh = world.get_navmesh(agent_type))
    {
        const dtMeshTile* tile = nullptr;
        const dtPoly* poly = nullptr;
        if(dtStatusSucceed(mesh->getTileAndPolyByRef(hit->polygon, &tile, &poly)) && tile->header != nullptr)
        {
            report.tile = {tile->header->x, tile->header->y};
        }
    }
    if(const auto index = world.get_poly_index(agent_type); index && hit->island > 0 &&
                                                            hit->island <= index->get_islands().size())
    {
        const auto& island = index->get_islands()[hit->island - 1];
        report.island_polygons = island.polygons;
        report.island_area = island.area;
    }
    if(const auto* tile = world.find_tile(agent_type, report.tile))
    {
        if(const auto* volume = find_probe_volume(ctx, tile->owner))
        {
            report.volume = volume->entity;
            report.volume_name = volume->name;
        }
    }
    return report;
}

auto nav_probe::get_islands(rtti::context& ctx, uint32_t agent_type) -> std::vector<nav_island>
{
    if(!ctx.has<nav_world>())
    {
        return {};
    }
    const auto index = ctx.get_cached<nav_world>().get_poly_index(agent_type);
    return index ? index->get_islands() : std::vector<nav_island>{};
}

auto nav_probe::make_tile_report(rtti::context& ctx, uint32_t agent_type, const nav_tile_coord& coord) -> nav_tile_report
{
    auto prepared = prepare_tile_report(ctx, agent_type, coord);
    if(prepared.input)
    {
        build_tile_report(prepared.report, std::move(*prepared.input));
        name_tile_sources(ctx, prepared.report);
    }
    return std::move(prepared.report);
}

auto nav_probe::get_tile_at(rtti::context& ctx, const math::vec3& point) -> nav_tile_coord
{
    const float side = ctx.has<nav_world>() ? ctx.get_cached<nav_world>().get_tile_size() : NAV_DEFAULT_TILE_SIZE;
    return {int32_t(std::floor(point.x / side)), int32_t(std::floor(point.z / side))};
}

auto nav_probe::get_area_names(rtti::context& ctx) -> std::vector<std::string>
{
    std::vector<std::string> names;
    for(const auto& area : get_probe_areas(ctx))
    {
        names.push_back(area.name);
    }
    return names;
}

void nav_probe::set_active(rtti::context& ctx, bool active)
{
    if(active == is_active_)
    {
        return;
    }
    is_active_ = active;
    if(ctx.has<nav_overlay>())
    {
        auto& overlay = ctx.get_cached<nav_overlay>();
        if(active)
        {
            // The probe starts on the mesh the overlay shows, and shows it.
            filter_.agent_type = overlay.get_agent_type();
            if(ctx.has<editing_manager>())
            {
                ctx.get_cached<editing_manager>().gizmos.show_navigation = true;
            }
        }
        else
        {
            overlay.set_focus_island(0);
        }
    }
    hover_.reset();
    is_stale_ = true;
}

void nav_probe::set_mode(rtti::context& ctx, nav_probe_mode mode)
{
    mode_ = mode;
    hover_.reset();
    if(mode != nav_probe_mode::reach && ctx.has<nav_overlay>())
    {
        ctx.get_cached<nav_overlay>().set_focus_island(0);
    }
    is_stale_ = true;
}

void nav_probe::set_filter(const nav_query_filter& filter)
{
    filter_ = filter;
    is_stale_ = true;
}

void nav_probe::set_path_start(const hpp::optional<math::vec3>& point)
{
    path_start_ = point;
    is_stale_ = true;
}

void nav_probe::set_path_end(const hpp::optional<math::vec3>& point)
{
    path_end_ = point;
    is_stale_ = true;
}

void nav_probe::set_reach_point(const hpp::optional<math::vec3>& point)
{
    reach_point_ = point;
    is_stale_ = true;
}

void nav_probe::set_link_start(rtti::context& ctx, const hpp::optional<math::vec3>& point)
{
    link_start_ = point;
    // The tile the link starts in is built with its stages: its candidates say why no link was made there.
    if(point)
    {
        open_tile(ctx, get_tile_at(ctx, *point));
    }
}

auto nav_probe::get_hovered_candidate() const -> const nav_link_candidate*
{
    const auto* report = get_tile_report();
    if(report == nullptr || !report->stages || !link_hover_)
    {
        return nullptr;
    }
    const nav_link_candidate* nearest = nullptr;
    float nearest_distance = 1.5f;
    for(const auto& candidate : report->stages->links)
    {
        const float distance = math::distance(candidate.start, *link_hover_);
        if(distance <= nearest_distance)
        {
            nearest = &candidate;
            nearest_distance = distance;
        }
    }
    return nearest;
}

void nav_probe::set_hover(rtti::context& ctx, const hpp::optional<math::vec3>& point)
{
    hover_ = point ? inspect_point(ctx, filter_.agent_type, *point, 0.5f) : hpp::nullopt;
}

void nav_probe::open_tile(rtti::context& ctx, const nav_tile_coord& coord)
{
    auto build = std::make_shared<tile_build>();
    build->coord = coord;
    build->agent_type = filter_.agent_type;
    auto prepared = prepare_tile_report(ctx, filter_.agent_type, coord);
    build->report = std::move(prepared.report);
    tile_ = build;
    if(!prepared.input)
    {
        build->is_named = true;
        build->done.store(true, std::memory_order_release);
        return;
    }
    // The build runs on a worker; the card shows the tile once it is done, and a newer tile simply replaces it.
    poolstl::get_background_pool().submit_detach(
        [build, input = std::move(*prepared.input)]() mutable
        {
            build_tile_report(build->report, std::move(input));
            build->done.store(true, std::memory_order_release);
        });
}

void nav_probe::show_tile(nav_tile_report report)
{
    auto build = std::make_shared<tile_build>();
    build->coord = report.coord;
    build->agent_type = report.agent_type;
    build->report = std::move(report);
    build->is_named = true;
    build->done.store(true, std::memory_order_release);
    tile_ = build;
}

void nav_probe::close_tile()
{
    tile_.reset();
}

auto nav_probe::get_tile_report() const -> const nav_tile_report*
{
    return tile_ && tile_->done.load(std::memory_order_acquire) ? &tile_->report : nullptr;
}

auto nav_probe::is_tile_building() const -> bool
{
    return tile_ && !tile_->done.load(std::memory_order_acquire);
}

void nav_probe::update(rtti::context& ctx)
{
    if(!ctx.has<nav_world>())
    {
        return;
    }
    const auto& world = ctx.get_cached<nav_world>();
    const bool mesh_changed = world.get_revision() != seen_revision_ || world.get_mesh_epoch() != seen_epoch_ ||
                              world.get_cost_overlay_count() != seen_overlays_;
    if(is_stale_ || mesh_changed)
    {
        seen_revision_ = world.get_revision();
        seen_epoch_ = world.get_mesh_epoch();
        seen_overlays_ = world.get_cost_overlay_count();
        is_stale_ = false;
        path_ = nav_path{};
        if(path_start_ && path_end_)
        {
            find_path(ctx, *path_start_, *path_end_, filter_, path_);
        }
        reach_ = reach_point_ ? inspect_point(ctx, filter_.agent_type, *reach_point_, 1.0f) : hpp::nullopt;
    }
    if(tile_ && tile_->done.load(std::memory_order_acquire) && !tile_->is_named)
    {
        name_tile_sources(ctx, tile_->report);
        tile_->is_named = true;
    }
    if(ctx.has<nav_overlay>())
    {
        const bool is_reaching = is_active_ && mode_ == nav_probe_mode::reach && reach_;
        ctx.get_cached<nav_overlay>().set_focus_island(is_reaching ? reach_->island : 0);
    }
}

void nav_probe::draw(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd)
{
    (void)cam;
    if(!is_active_ || !ctx.has<nav_world>())
    {
        return;
    }
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setState(false, false, false);
    dd.encoder.setWireframe(false);
    switch(mode_)
    {
        case nav_probe_mode::path:
            draw_path(ctx, dd);
            break;
        case nav_probe_mode::reach:
            if(reach_)
            {
                dd.encoder.setColor(to_probe_abgr(nav_overlay::get_island_color(reach_->island), 1.0f));
                const math::vec3 at = reach_->position + math::vec3(0.0f, NAV_PROBE_LIFT, 0.0f);
                dd.encoder.drawCircle(Axis::Y, at.x, at.y, at.z, 0.5f);
                dd.encoder.moveTo(to_probe_vec(at));
                dd.encoder.lineTo(to_probe_vec(at + math::vec3(0.0f, 2.0f, 0.0f)));
            }
            break;
        case nav_probe_mode::inspect:
            if(hover_)
            {
                draw_polygon(ctx, hover_->polygon, 0xffffff40u, dd);
            }
            draw_tile(ctx, dd);
            break;
        case nav_probe_mode::links:
            draw_links(ctx, dd);
            break;
    }
}

void nav_probe::draw_links(rtti::context& ctx, gfx::dd_raii& dd)
{
    const math::vec3 lift(0.0f, NAV_PROBE_LIFT, 0.0f);
    const auto draw_way = [&](const math::vec3& from, const math::vec3& to, uint32_t color)
    {
        dd.encoder.setColor(color);
        dd.encoder.moveTo(to_probe_vec(from + lift));
        dd.encoder.lineTo(to_probe_vec(to + lift));
        dd.encoder.drawCircle(Axis::Y, from.x, from.y + NAV_PROBE_LIFT, from.z, 0.12f);
        dd.encoder.drawCircle(Axis::Y, to.x, to.y + NAV_PROBE_LIFT, to.z, 0.2f);
    };
    // The links the mesh holds: placed ones green, generated ones cyan, turned off ones grey.
    if(const auto* mesh = ctx.get_cached<nav_world>().get_navmesh(filter_.agent_type))
    {
        for(int i = 0; i < mesh->getMaxTiles(); ++i)
        {
            const dtMeshTile* tile = mesh->getTile(i);
            if(tile == nullptr || tile->header == nullptr)
            {
                continue;
            }
            for(int c = 0; c < tile->header->offMeshConCount; ++c)
            {
                const dtOffMeshConnection& connection = tile->offMeshCons[c];
                const dtPoly& poly = tile->polys[connection.poly];
                const bool is_off = (poly.flags & NAV_POLY_FLAG_WALK) == 0;
                const uint32_t color = is_off ? 0xff808080u : (connection.userId == 0 ? 0xffffff00u : 0xff40ff40u);
                draw_way(math::vec3(connection.pos[0], connection.pos[1], connection.pos[2]),
                         math::vec3(connection.pos[3], connection.pos[4], connection.pos[5]),
                         color);
            }
        }
    }
    // The candidates of the tile clicked: made ones cyan, rejected ones red, the one the card explains yellow.
    if(const auto* report = get_tile_report(); report != nullptr && report->stages)
    {
        const auto* hovered = get_hovered_candidate();
        for(const auto& candidate : report->stages->links)
        {
            if(candidate.is_made && &candidate != hovered)
            {
                continue;
            }
            dd.encoder.setStipple(!candidate.is_made, 1.0f);
            draw_way(candidate.start, candidate.end, &candidate == hovered ? 0xff00ffffu : 0xff4040ffu);
        }
        dd.encoder.setStipple(false);
        draw_tile_square(ctx, dd);
    }
    if(link_start_)
    {
        dd.encoder.setColor(0xff40ff40u);
        dd.encoder.drawCircle(Axis::Y, link_start_->x, link_start_->y + NAV_PROBE_LIFT, link_start_->z, 0.3f);
        if(link_hover_)
        {
            dd.encoder.setStipple(true, 1.0f);
            dd.encoder.moveTo(to_probe_vec(*link_start_ + lift));
            dd.encoder.lineTo(to_probe_vec(*link_hover_ + lift));
            dd.encoder.setStipple(false);
        }
    }
}

void nav_probe::draw_path(rtti::context& ctx, gfx::dd_raii& dd)
{
    const auto& world = ctx.get_cached<nav_world>();
    float radius = 0.4f;
    float height = 1.8f;
    if(filter_.agent_type < world.get_agent_types().size())
    {
        radius = world.get_agent_types()[filter_.agent_type].radius;
        height = world.get_agent_types()[filter_.agent_type].height;
    }
    const auto draw_end = [&](const math::vec3& point, uint32_t color)
    {
        dd.encoder.setColor(color);
        dd.encoder.drawCircle(Axis::Y, point.x, point.y + NAV_PROBE_LIFT, point.z, radius);
        dd.encoder.drawCircle(Axis::Y, point.x, point.y + height, point.z, radius);
        dd.encoder.moveTo(point.x, point.y + NAV_PROBE_LIFT, point.z);
        dd.encoder.lineTo(point.x, point.y + height, point.z);
    };
    if(path_.polygons.size() <= NAV_PROBE_MAX_CORRIDOR)
    {
        for(const auto polygon : path_.polygons)
        {
            draw_polygon(ctx, polygon, 0x60ffffffu, dd);
        }
    }
    const uint32_t line_color = path_.status == nav_path_status::complete ? 0xff30e0ffu : 0xff3090ffu;
    if(path_.corners.size() >= 2)
    {
        dd.encoder.setColor(line_color);
        const math::vec3 lift(0.0f, NAV_PROBE_LIFT, 0.0f);
        dd.encoder.moveTo(to_probe_vec(path_.corners.front() + lift));
        for(size_t i = 1; i < path_.corners.size(); ++i)
        {
            dd.encoder.lineTo(to_probe_vec(path_.corners[i] + lift));
        }
        for(const auto& corner : path_.corners)
        {
            dd.encoder.drawCircle(Axis::Y, corner.x, corner.y + NAV_PROBE_LIFT, corner.z, 0.12f);
        }
    }
    // A partial path's end, joined to the point asked for by a broken line.
    if(path_end_ && !path_.corners.empty() && path_.status != nav_path_status::complete)
    {
        dd.encoder.setColor(0xff4040ffu);
        dd.encoder.setStipple(true, 1.0f);
        dd.encoder.moveTo(to_probe_vec(path_.corners.back() + math::vec3(0.0f, NAV_PROBE_LIFT, 0.0f)));
        dd.encoder.lineTo(to_probe_vec(*path_end_ + math::vec3(0.0f, NAV_PROBE_LIFT, 0.0f)));
        dd.encoder.setStipple(false);
    }
    if(path_start_)
    {
        draw_end(*path_start_, 0xff40ff40u);
    }
    if(path_end_)
    {
        draw_end(*path_end_, 0xff4040ffu);
    }
}

void nav_probe::draw_polygon(rtti::context& ctx, uint64_t polygon, uint32_t color, gfx::dd_raii& dd)
{
    const auto* mesh = ctx.get_cached<nav_world>().get_navmesh(filter_.agent_type);
    const dtMeshTile* tile = nullptr;
    const dtPoly* poly = nullptr;
    if(mesh == nullptr || polygon == 0 || dtStatusFailed(mesh->getTileAndPolyByRef(polygon, &tile, &poly)) ||
       poly->vertCount < 2)
    {
        return;
    }
    dd.encoder.setColor(color);
    const float* first = &tile->verts[poly->verts[0] * 3];
    dd.encoder.moveTo(first[0], first[1] + NAV_PROBE_LIFT, first[2]);
    for(unsigned int v = 1; v < poly->vertCount; ++v)
    {
        const float* vertex = &tile->verts[poly->verts[v] * 3];
        dd.encoder.lineTo(vertex[0], vertex[1] + NAV_PROBE_LIFT, vertex[2]);
    }
    dd.encoder.close();
}

void nav_probe::draw_tile(rtti::context& ctx, gfx::dd_raii& dd)
{
    if(!tile_)
    {
        return;
    }
    draw_tile_square(ctx, dd);
    draw_stage(ctx, dd);
}

void nav_probe::draw_tile_square(rtti::context& ctx, gfx::dd_raii& dd)
{
    if(!tile_)
    {
        return;
    }
    const float side = ctx.get_cached<nav_world>().get_tile_size();
    const float x0 = float(tile_->coord.x) * side;
    const float z0 = float(tile_->coord.z) * side;
    float y = hover_ ? hover_->position.y : (link_start_ ? link_start_->y : 0.0f);
    if(const auto* report = get_tile_report(); report != nullptr && report->stages && !report->stages->detail.empty())
    {
        y = report->stages->detail.front().y;
    }
    // The tile's square, drawn while it builds too.
    dd.encoder.setColor(is_tile_building() ? 0xff808080u : 0xff00d0ffu);
    dd.encoder.moveTo(x0, y + NAV_PROBE_LIFT, z0);
    dd.encoder.lineTo(x0 + side, y + NAV_PROBE_LIFT, z0);
    dd.encoder.lineTo(x0 + side, y + NAV_PROBE_LIFT, z0 + side);
    dd.encoder.lineTo(x0, y + NAV_PROBE_LIFT, z0 + side);
    dd.encoder.close();
}

void nav_probe::draw_stage(rtti::context& ctx, gfx::dd_raii& dd)
{
    const auto* report = get_tile_report();
    if(report == nullptr || !report->stages || stage_ == nav_tile_stage::none)
    {
        return;
    }
    auto& build = *tile_;
    if(build.cached_stage != stage_)
    {
        build.cached_stage = stage_;
        build.triangles.clear();
        build.lines.clear();
        const auto& stages = *report->stages;
        const auto areas = get_probe_areas(ctx);
        const auto lift = math::vec3(0.0f, NAV_PROBE_LIFT, 0.0f);
        const auto add_cells = [&](const std::vector<nav_tile_stages::cell>& cells, bool by_region)
        {
            std::map<uint16_t, std::vector<DdVertex>> by_value;
            for(const auto& cell : cells)
            {
                add_probe_cell(by_value[cell.value], cell.top + lift, stages.cell_size);
            }
            for(auto& [value, vertices] : by_value)
            {
                const auto color = by_region ? nav_overlay::get_island_color(value) : get_probe_area_color(areas, value);
                build.triangles.emplace_back(to_probe_abgr(color, 0.6f), std::move(vertices));
            }
        };
        const auto add_outlines = [&](const std::vector<nav_tile_stages::outline>& outlines, bool by_region)
        {
            std::map<uint16_t, std::vector<DdVertex>> by_value;
            for(const auto& outline : outlines)
            {
                auto& vertices = by_value[outline.value];
                for(size_t i = 0; i < outline.points.size(); ++i)
                {
                    const auto a = outline.points[i] + lift;
                    const auto b = outline.points[(i + 1) % outline.points.size()] + lift;
                    vertices.push_back({a.x, a.y, a.z});
                    vertices.push_back({b.x, b.y, b.z});
                }
            }
            for(auto& [value, vertices] : by_value)
            {
                const auto color = by_region ? nav_overlay::get_island_color(value) : get_probe_area_color(areas, value);
                build.lines.emplace_back(to_probe_abgr(color, 1.0f), std::move(vertices));
            }
        };
        switch(stage_)
        {
            case nav_tile_stage::voxels:
                add_cells(stages.voxels, false);
                break;
            case nav_tile_stage::regions:
                add_cells(stages.regions, true);
                break;
            case nav_tile_stage::contours:
                add_outlines(stages.contours, true);
                break;
            case nav_tile_stage::polygons:
                add_outlines(stages.polygons, false);
                break;
            case nav_tile_stage::detail:
            {
                std::vector<DdVertex> edges;
                for(size_t i = 0; i + 2 < stages.detail.size(); i += 3)
                {
                    for(size_t k = 0; k < 3; ++k)
                    {
                        const auto a = stages.detail[i + k] + lift;
                        const auto b = stages.detail[i + (k + 1) % 3] + lift;
                        edges.push_back({a.x, a.y, a.z});
                        edges.push_back({b.x, b.y, b.z});
                    }
                }
                build.lines.emplace_back(0xffffd040u, std::move(edges));
                break;
            }
            case nav_tile_stage::none:
                break;
        }
    }
    // The cells are wound to face up for the lit fill, which culls the other side of the overlay's winding.
    dd.encoder.setState(false, false, true);
    for(const auto& [color, vertices] : build.triangles)
    {
        dd.encoder.setColor(color);
        draw_probe_list(dd, vertices, true);
    }
    dd.encoder.setState(false, false, false);
    for(const auto& [color, vertices] : build.lines)
    {
        dd.encoder.setColor(color);
        draw_probe_list(dd, vertices, false);
    }
}

} // namespace unravel
