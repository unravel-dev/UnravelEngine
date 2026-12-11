#include "mcp_protocol.h"
#include "mcp_tools_common.h"

#include <editor/navigation/nav_bake_service.h>
#include <editor/navigation/nav_editing.h>
#include <editor/navigation/nav_overlay.h>
#include <editor/navigation/nav_probe.h>
#include <editor/system/mcp_manager.h>
#include <engine/ecs/ecs.h>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/systems/nav_agent_system.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_world.h>

#include <array>
#include <cinttypes>
#include <map>
#include <string>
#include <vector>

namespace unravel::mcp
{
namespace
{
/// A bake key as the inspector shows it: 16 hex digits, or null for none.
auto nav_key_to_json(uint64_t key) -> std::string
{
    if(key == 0)
    {
        return "null";
    }
    char text[24] = {};
    std::snprintf(text, sizeof(text), "\"%016" PRIx64 "\"", key);
    return text;
}

auto nav_status_to_json(scene& scn, const nav_volume_status& status) -> std::string
{
    const auto handle = scn.create_handle(status.entity);
    return fmt::format(R"({{"entity_id":{},"name":{},"state":{},"summary":{},"key":{},"tiles":{},"tiles_built":{},)"
                       R"("tiles_building":{},"polygons":{},"mesh_bytes":{},"graph_bytes":{},"cache_bytes":{},"agent_types":{},)"
                       R"("last_build_ms":{:.1f},"problems":{}}})",
                       make_json_string(handle ? entity_id_string(handle) : std::string()),
                       make_json_string(status.name),
                       make_json_string(get_nav_volume_state_name(status.state)),
                       make_json_string(describe_nav_volume_status(status)),
                       nav_key_to_json(status.key),
                       status.tiles,
                       status.tiles_built,
                       status.tiles_building,
                       status.polygons,
                       status.mesh_bytes,
                       status.graph_bytes,
                       status.cache_bytes,
                       strings_to_json_array(status.agent_types),
                       status.last_build_ms,
                       strings_to_json_array(status.problems));
}

/// The Nav Mesh Volume @p id names in the main scene, where the bake service builds.
auto resolve_nav_volume(rtti::context& ctx, const std::string& id, std::string& error) -> entt::handle
{
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(!scn.registry)
    {
        error = "No scene is open: open one with scene_open, or make one with scene_new_from_preset.";
        return {};
    }
    auto entity = resolve_entity(scn, id, error);
    if(entity && !entity.all_of<nav_mesh_volume_component>())
    {
        error = "The entity " + id + " has no Nav Mesh Volume: add one with scene_add_components_batch, or make a "
                "fitted one with scene_create_batch kind nav_mesh_volume.";
        return {};
    }
    return entity;
}

/// What the runtime builder does while the game plays, as the Navigation window shows it; null outside play.
auto nav_runtime_to_json(rtti::context& ctx) -> std::string
{
    if(!ctx.has<nav_system>() || !ctx.get_cached<nav_system>().get_runtime().is_active())
    {
        return "null";
    }
    const auto& stats = ctx.get_cached<nav_system>().get_runtime().get_stats();
    return fmt::format(R"({{"obstacles":{},"carved_obstacles":{},"avoided_obstacles":{},"pending_tiles":{},)"
                       R"("rebuilt_tiles":{},"last_rebuild_ms":{:.3f},"game_build_tiles":{},"game_build_ms":{:.1f},)"
                       R"("game_build_running":{},"geometry_check_ms":{:.3f},"around_entities":{},"around_tiles":{},)"
                       R"("around_check_ms":{:.3f}}})",
                       stats.obstacles,
                       stats.carved_obstacles,
                       stats.avoided_obstacles,
                       stats.pending_tiles,
                       stats.rebuilt_tiles,
                       stats.last_rebuild_ms,
                       stats.game_build_tiles,
                       stats.game_build_ms,
                       bool_to_json(stats.is_game_build_running),
                       stats.geometry_check_ms,
                       stats.around_entities,
                       stats.around_tiles,
                       stats.around_check_ms);
}

auto handle_nav_status(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    auto& service = ctx.get_cached<nav_bake_service>();
    auto& scn = ctx.get_cached<ecs>().get_scene();
    std::string id;
    read_string(args, "entity_id", id);
    hpp::optional<uint64_t> only;
    if(!id.empty())
    {
        std::string error;
        const auto volume = resolve_nav_volume(ctx, id, error);
        if(!volume)
        {
            return {.text = error, .is_error = true};
        }
        only = get_nav_volume_info(volume).owner;
    }
    std::string volumes = "[";
    for(const auto& status : service.get_statuses())
    {
        if(only && status.owner != *only)
        {
            continue;
        }
        volumes += (volumes.size() > 1 ? "," : "") + nav_status_to_json(scn, status);
    }
    volumes += "]";
    const auto project = get_nav_project_settings(ctx);
    std::vector<std::string> agent_types;
    for(const auto& type : project.agent_types)
    {
        agent_types.push_back(type.name);
    }
    const uint32_t overlay_type = ctx.get_cached<nav_overlay>().get_agent_type();
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    return {.text = fmt::format(R"({{"playing":{},"auto_rebuild":{},"busy":{},"settled":{},"check_count":{},)"
                                R"("tile_size":{:g},"agent_types":{},"overlay_agent_type":{},"volumes":{},"runtime":{}}})",
                                bool_to_json(is_playing),
                                bool_to_json(service.get_auto_rebuild()),
                                bool_to_json(service.is_busy()),
                                bool_to_json(service.is_settled(ctx)),
                                service.get_check_count(),
                                project.tile_size,
                                strings_to_json_array(agent_types),
                                make_json_string(overlay_type < agent_types.size() ? agent_types[overlay_type] : std::string()),
                                volumes,
                                nav_runtime_to_json(ctx))};
}

auto handle_nav_build(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    if(!require_not_play_mode(ctx, error))
    {
        return {.text = error, .is_error = true};
    }
    auto& service = ctx.get_cached<nav_bake_service>();
    std::string id;
    read_string(args, "entity_id", id);
    size_t requested = 0;
    if(id.empty())
    {
        requested = service.build_all(ctx);
    }
    else
    {
        const auto volume = resolve_nav_volume(ctx, id, error);
        if(!volume)
        {
            return {.text = error, .is_error = true};
        }
        if(volume.get<nav_mesh_volume_component>().bake != nav_bake::in_editor)
        {
            return {.text = "The volume is set to Bake In Game: the game builds it when its scene loads, and the editor "
                            "builds nothing for it.",
                    .is_error = true};
        }
        requested = service.build(ctx, get_nav_volume_info(volume).owner);
    }
    return {.text = fmt::format(R"({{"ok":true,"tiles_requested":{},"next":"editor_wait_for {{\"navigation_ready\":true}}, then nav_get_status"}})",
                                requested)};
}

auto handle_nav_fit(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    if(!require_not_play_mode(ctx, error))
    {
        return {.text = error, .is_error = true};
    }
    std::string id;
    read_string(args, "entity_id", id);
    const auto volume = resolve_nav_volume(ctx, id, error);
    if(!volume)
    {
        return {.text = error, .is_error = true};
    }
    const auto outcome = fit_nav_volume_to_scene(ctx, volume);
    if(!outcome.is_fitted)
    {
        return {.text = outcome.message, .is_error = true};
    }
    return {.text = fmt::format(R"({{"ok":true,"bounds":{},"tiles_x":{},"tiles_z":{},"clamped":{},"message":{}}})",
                                world_bbox_to_json(outcome.fit.bounds),
                                outcome.fit.tiles_x,
                                outcome.fit.tiles_z,
                                bool_to_json(outcome.fit.is_clamped),
                                make_json_string(outcome.message))};
}

/// The filter the query tools read: agent_type by name (the overlay's when left out), exclude_areas and area_costs by
/// the project's area names.
auto read_nav_filter(rtti::context& ctx, const simdjson::dom::object& args, nav_query_filter& filter, std::string& error)
    -> bool
{
    const auto& types = ctx.get_cached<nav_world>().get_agent_types();
    filter.agent_type = ctx.get_cached<nav_overlay>().get_agent_type();
    std::string type_name;
    if(read_string(args, "agent_type", type_name))
    {
        const auto found = std::find_if(types.begin(),
                                        types.end(),
                                        [&](const nav_agent_type& type)
                                        {
                                            return type.name == type_name;
                                        });
        if(found == types.end())
        {
            error = fmt::format("The project has no agent type \"{}\": nav_get_status lists them.", type_name);
            return false;
        }
        filter.agent_type = uint32_t(found - types.begin());
    }
    if(filter.agent_type >= types.size())
    {
        error = "The project has no agent types: add one in the Navigation settings.";
        return false;
    }
    const auto areas = nav_probe::get_area_names(ctx);
    const auto find_area = [&](const std::string& name) -> int
    {
        const auto found = std::find(areas.begin(), areas.end(), name);
        return found == areas.end() || found - areas.begin() >= int(NAV_MAX_AREAS) ? -1 : int(found - areas.begin());
    };
    std::vector<std::string> excluded;
    if(!read_string_array(args, "exclude_areas", excluded, error, false))
    {
        return false;
    }
    for(const auto& name : excluded)
    {
        const int area = find_area(name);
        if(area < 0)
        {
            error = fmt::format("The project has no area \"{}\": its areas are {}.", name, strings_to_json_array(areas));
            return false;
        }
        filter.excluded_areas |= 1u << uint32_t(area);
    }
    simdjson::dom::object costs;
    if(args["area_costs"].get(costs) == simdjson::SUCCESS)
    {
        for(const auto [key, value] : costs)
        {
            const std::string name(key);
            const int area = find_area(name);
            double cost = 0.0;
            if(area < 0)
            {
                error = fmt::format("The project has no area \"{}\": its areas are {}.", name, strings_to_json_array(areas));
                return false;
            }
            if(value.get(cost) != simdjson::SUCCESS || !(cost > 0.0) || !fits_float(cost))
            {
                error = fmt::format("area_costs \"{}\" is a cost above 0 for a metre of the area.", name);
                return false;
            }
            filter.costs[size_t(area)] = float(cost);
        }
    }
    return true;
}

/// Reads the point @p key holds, required.
auto read_nav_point(const simdjson::dom::object& args, const char* key, math::vec3& out, std::string& error) -> bool
{
    if(read_vec3(args, key, out))
    {
        return true;
    }
    error = fmt::format("{} is a world point [x, y, z].", key);
    return false;
}

auto require_nav_world(rtti::context& ctx, std::string& error) -> bool
{
    if(ctx.has<nav_world>() && !ctx.get_cached<nav_world>().get_agent_types().empty())
    {
        return true;
    }
    error = "Navigation is not set up: the project's Navigation settings need an agent type.";
    return false;
}

auto get_nav_area_name(rtti::context& ctx, uint32_t area) -> std::string
{
    const auto areas = nav_probe::get_area_names(ctx);
    return area < areas.size() ? areas[area] : "Area " + std::to_string(area);
}

auto nav_point_report_to_json(rtti::context& ctx, const nav_point_report& report, const math::vec3& asked) -> std::string
{
    auto& scn = ctx.get_cached<ecs>().get_scene();
    const auto volume = report.volume != entt::null && scn.registry && scn.registry->valid(report.volume)
                            ? scn.create_handle(report.volume)
                            : entt::handle{};
    return fmt::format(R"({{"on_mesh":true,"position":{},"distance":{:.3f},"area":{},"area_cost":{:g},"island":{},)"
                       R"("island_polygons":{},"tile":[{},{}],"polygon":"{:#x}","volume_id":{},"volume":{}}})",
                       position_to_json(report.position),
                       math::distance(report.position, asked),
                       make_json_string(report.area_name),
                       report.cost,
                       report.island,
                       report.island_polygons,
                       report.tile.x,
                       report.tile.z,
                       report.polygon,
                       make_json_string(volume ? entity_id_string(volume) : std::string()),
                       make_json_string(report.volume_name));
}

auto handle_nav_find_path(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    nav_query_filter filter;
    math::vec3 from;
    math::vec3 to;
    if(!require_nav_world(ctx, error) || !read_nav_point(args, "from", from, error) ||
       !read_nav_point(args, "to", to, error) || !read_nav_filter(ctx, args, filter, error))
    {
        return {.text = error, .is_error = true};
    }
    nav_path path;
    nav_probe::find_path(ctx, from, to, filter, path);
    bool show = false;
    read_bool(args, "show", show);
    if(show)
    {
        auto& probe = ctx.get_cached<nav_probe>();
        probe.set_active(ctx, true);
        probe.set_mode(ctx, nav_probe_mode::path);
        probe.set_filter(filter);
        probe.set_path_start(from);
        probe.set_path_end(to);
        ctx.get_cached<nav_overlay>().set_agent_type(filter.agent_type);
    }
    std::string corners = "[";
    for(const auto& corner : path.corners)
    {
        corners += (corners.size() > 1 ? "," : "") + position_to_json(corner);
    }
    corners += "]";
    const char* status = path.status == nav_path_status::complete  ? "complete"
                         : path.status == nav_path_status::partial ? "partial"
                                                                   : "failed";
    return {.text = fmt::format(R"({{"status":"{}","reason":{},"length":{:.3f},"cost":{:.3f},"corners":{},)"
                                R"("polygons":{},"polygons_explored":{},"ms":{:.3f}}})",
                                status,
                                make_json_string(path.reason),
                                path.length,
                                path.cost,
                                corners,
                                path.polygons.size(),
                                path.polygons_explored,
                                path.microseconds / 1000.0)};
}

auto handle_nav_sample_points(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    nav_query_filter filter;
    if(!require_nav_world(ctx, error) || !read_nav_filter(ctx, args, filter, error))
    {
        return {.text = error, .is_error = true};
    }
    simdjson::dom::array points;
    if(args["points"].get(points) != simdjson::SUCCESS || points.size() == 0)
    {
        return {.text = "points is a list of world points [x, y, z].", .is_error = true};
    }
    double max_distance = 2.0;
    read_double(args, "max_distance", max_distance);
    max_distance = std::clamp(max_distance, 0.01, 100.0);
    std::string out = "[";
    size_t index = 0;
    for(const auto item : points)
    {
        math::vec3 point;
        if(!parse_vec3(item, point, error))
        {
            return {.text = fmt::format("points[{}]: {}", index, error), .is_error = true};
        }
        const auto report = nav_probe::inspect_point(ctx, filter.agent_type, point, float(max_distance));
        out += index > 0 ? "," : "";
        out += report ? nav_point_report_to_json(ctx, *report, point)
                      : fmt::format(R"({{"on_mesh":false,"reason":{}}})",
                                    make_json_string(fmt::format("No mesh of the agent type lies within {:g} m.",
                                                                 max_distance)));
        ++index;
    }
    out += "]";
    return {.text = fmt::format(R"({{"points":{}}})", out)};
}

auto handle_nav_check_reachable(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    nav_query_filter filter;
    math::vec3 from;
    math::vec3 to;
    if(!require_nav_world(ctx, error) || !read_nav_point(args, "from", from, error) ||
       !read_nav_point(args, "to", to, error) || !read_nav_filter(ctx, args, filter, error))
    {
        return {.text = error, .is_error = true};
    }
    const auto reach = check_nav_reachable(ctx.get_cached<nav_world>(), from, to, filter);
    return {.text = fmt::format(R"({{"reachable":{},"searched":{},"reason":{}}})",
                                bool_to_json(reach.is_reachable),
                                bool_to_json(reach.searched),
                                make_json_string(reach.reason))};
}

auto handle_nav_get_islands(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    nav_query_filter filter;
    if(!require_nav_world(ctx, error) || !read_nav_filter(ctx, args, filter, error))
    {
        return {.text = error, .is_error = true};
    }
    bool show = false;
    if(read_bool(args, "show", show))
    {
        auto& overlay = ctx.get_cached<nav_overlay>();
        overlay.set_agent_type(filter.agent_type);
        overlay.set_colors(show ? nav_overlay_colors::islands : nav_overlay_colors::areas);
        if(show)
        {
            ctx.get_cached<editing_manager>().gizmos.show_navigation = true;
        }
    }
    const auto islands = nav_probe::get_islands(ctx, filter.agent_type);
    const auto limit = size_t(std::clamp<int64_t>(read_int64_or(args, "limit", 50), 1, 1000));
    std::string out = "[";
    for(size_t i = 0; i < islands.size() && i < limit; ++i)
    {
        const auto& island = islands[i];
        out += fmt::format(R"({}{{"id":{},"polygons":{},"area":{:.1f},"bounds":{},"sample":{}}})",
                           i > 0 ? "," : "",
                           island.id,
                           island.polygons,
                           island.area,
                           world_bbox_to_json(island.bounds),
                           position_to_json(island.sample));
    }
    out += "]";
    return {.text = fmt::format(R"({{"agent_type":{},"count":{},"islands":{}}})",
                                make_json_string(ctx.get_cached<nav_world>().get_agent_types()[filter.agent_type].name),
                                islands.size(),
                                out)};
}

/// The name the tools give @p traversal.
auto get_nav_link_traversal_name(nav_link_traversal traversal) -> const char*
{
    switch(traversal)
    {
        case nav_link_traversal::walk:
            return "walk";
        case nav_link_traversal::jump:
            return "jump";
        case nav_link_traversal::drop:
            return "drop";
        case nav_link_traversal::climb:
            return "climb";
        case nav_link_traversal::teleport:
            return "teleport";
        case nav_link_traversal::custom:
            return "custom";
    }
    return "walk";
}

/// The links Generate Links tried in a tile build, the rejected ones first, as a JSON list of at most 64.
auto make_nav_link_candidates_json(const nav_tile_stages& stages) -> std::string
{
    std::vector<const nav_link_candidate*> ordered;
    ordered.reserve(stages.links.size());
    for(const auto& candidate : stages.links)
    {
        ordered.push_back(&candidate);
    }
    std::stable_sort(ordered.begin(),
                     ordered.end(),
                     [](const nav_link_candidate* a, const nav_link_candidate* b)
                     {
                         return !a->is_made && b->is_made;
                     });
    std::string json = "[";
    for(size_t i = 0; i < ordered.size() && i < 64; ++i)
    {
        const auto& candidate = *ordered[i];
        json += fmt::format(R"({}{{"traversal":"{}","start":{},"end":{},"made":{},"reason":{}}})",
                            i > 0 ? "," : "",
                            get_nav_link_traversal_name(candidate.traversal),
                            vec3_to_json(candidate.start),
                            vec3_to_json(candidate.end),
                            bool_to_json(candidate.is_made),
                            make_json_string(candidate.reason));
    }
    return json + "]";
}

auto handle_nav_get_tile(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    std::string error;
    nav_query_filter filter;
    if(!require_nav_world(ctx, error) || !read_nav_filter(ctx, args, filter, error))
    {
        return {.text = error, .is_error = true};
    }
    nav_tile_coord coord;
    math::vec3 point;
    simdjson::dom::array tile;
    if(args["tile"].get(tile) == simdjson::SUCCESS)
    {
        int64_t values[2] = {};
        size_t count = 0;
        for(const auto item : tile)
        {
            if(count >= 2 || item.get(values[count]) != simdjson::SUCCESS)
            {
                count = 3;
                break;
            }
            ++count;
        }
        if(count != 2)
        {
            return {.text = "tile is the tile's grid cell [x, z], two whole numbers.", .is_error = true};
        }
        coord = {int32_t(values[0]), int32_t(values[1])};
    }
    else if(read_vec3(args, "point", point))
    {
        coord = nav_probe::get_tile_at(ctx, point);
    }
    else
    {
        return {.text = "Give the tile [x, z] or a world point [x, y, z] in it.", .is_error = true};
    }
    std::string stage_name;
    auto stage = hpp::optional<nav_tile_stage>{};
    if(read_string(args, "show_stage", stage_name))
    {
        for(auto candidate : {nav_tile_stage::none,
                              nav_tile_stage::voxels,
                              nav_tile_stage::regions,
                              nav_tile_stage::contours,
                              nav_tile_stage::polygons,
                              nav_tile_stage::detail})
        {
            if(to_lower_ascii(get_nav_tile_stage_name(candidate)) == to_lower_ascii(stage_name))
            {
                stage = candidate;
            }
        }
        if(!stage)
        {
            return {.text = "show_stage is none, voxels, regions, contours, polygons or detail.", .is_error = true};
        }
    }
    const auto report = nav_probe::make_tile_report(ctx, filter.agent_type, coord);
    if(stage)
    {
        // The Path Probe's Tile Stage View shows the tile in the Scene view, as a click in Inspect opens it.
        auto& probe = ctx.get_cached<nav_probe>();
        probe.set_active(ctx, true);
        probe.set_mode(ctx, nav_probe_mode::inspect);
        probe.set_filter(filter);
        probe.set_stage(*stage);
        probe.show_tile(report);
    }
    auto& scn = ctx.get_cached<ecs>().get_scene();
    const auto volume = report.volume != entt::null && scn.registry && scn.registry->valid(report.volume)
                            ? scn.create_handle(report.volume)
                            : entt::handle{};
    std::string sources = "[";
    for(const auto& source : report.sources)
    {
        const auto entity = source.entity != entt::null && scn.registry && scn.registry->valid(source.entity)
                                ? scn.create_handle(source.entity)
                                : entt::handle{};
        sources += fmt::format(R"({}{{"entity_id":{},"name":{},"kind":"{}","triangles":{}}})",
                               sources.size() > 1 ? "," : "",
                               make_json_string(entity ? entity_id_string(entity) : std::string()),
                               make_json_string(source.name),
                               source.kind,
                               source.triangles);
    }
    sources += "]";
    std::string build = "null";
    if(report.is_built)
    {
        const auto& stats = report.stats;
        build = fmt::format(R"({{"sources":{},"triangles":{},"spans":{},"regions":{},"contours":{},"polygons":{},)"
                            R"("vertices":{},"detail_triangles":{},"bytes":{},"height_clipped":{},)"
                            R"("ms":{{"extract":{:.2f},"rasterize":{:.2f},"compact":{:.2f},"mark":{:.2f},)"
                            R"("regions":{:.2f},"contours":{:.2f},"polygons":{:.2f},"detail":{:.2f},"links":{:.2f},)"
                            R"("create":{:.2f},"total":{:.2f}}},"links":{},"generated_links":{},"link_candidates":{}}})",
                            stats.source_count,
                            stats.triangle_count,
                            stats.span_count,
                            stats.region_count,
                            stats.contour_count,
                            stats.polygon_count,
                            stats.vertex_count,
                            stats.detail_triangle_count,
                            stats.data_bytes,
                            bool_to_json(stats.height_clipped),
                            stats.extract_ms,
                            stats.rasterize_ms,
                            stats.compact_ms,
                            stats.mark_ms,
                            stats.regions_ms,
                            stats.contours_ms,
                            stats.polygons_ms,
                            stats.detail_ms,
                            stats.links_ms,
                            stats.create_ms,
                            stats.total_ms,
                            stats.link_count,
                            stats.generated_link_count,
                            report.stages ? make_nav_link_candidates_json(*report.stages) : std::string("[]"));
    }
    return {.text = fmt::format(R"({{"tile":[{},{}],"in_world":{},"polygons":{},"bytes":{},"volume_id":{},"volume":{},)"
                                R"("error":{},"build":{},"sources":{}}})",
                                coord.x,
                                coord.z,
                                bool_to_json(report.in_world),
                                report.polygons,
                                report.bytes,
                                make_json_string(volume ? entity_id_string(volume) : std::string()),
                                make_json_string(report.volume_name),
                                make_json_string(report.error),
                                build,
                                sources)};
}

auto get_nav_agent_status_name(nav_agent_status status) -> const char*
{
    switch(status)
    {
        case nav_agent_status::idle:
            return "idle";
        case nav_agent_status::waiting:
            return "waiting";
        case nav_agent_status::moving:
            return "moving";
        case nav_agent_status::arrived:
            return "arrived";
        case nav_agent_status::failed:
            return "failed";
        case nav_agent_status::stuck:
            return "stuck";
        case nav_agent_status::off_mesh:
            return "off_mesh";
        case nav_agent_status::on_link:
            return "on_link";
    }
    return "idle";
}

auto get_nav_link_phase_name(nav_link_phase phase) -> const char*
{
    switch(phase)
    {
        case nav_link_phase::none:
            return "none";
        case nav_link_phase::approaching:
            return "approaching";
        case nav_link_phase::waiting:
            return "waiting";
        case nav_link_phase::crossing:
            return "crossing";
    }
    return "none";
}

/// The link an agent crosses, or null while it is on none.
auto nav_agent_link_to_json(const nav_agent_state& state) -> std::string
{
    if(state.status != nav_agent_status::on_link)
    {
        return "null";
    }
    return fmt::format(R"({{"traversal":"{}","phase":"{}","progress":{:.3g},"duration":{:.3g},"start":{},"end":{}}})",
                       get_nav_link_traversal_name(state.link.traversal),
                       get_nav_link_phase_name(state.link.phase),
                       state.link.progress,
                       state.link.duration,
                       position_to_json(state.link.start),
                       position_to_json(state.link.end));
}

/// The next link on an agent's way, or null while none is among its next corners.
auto nav_agent_link_ahead_to_json(const nav_agent_state& state) -> std::string
{
    if(!state.has_link_ahead)
    {
        return "null";
    }
    return fmt::format(R"({{"traversal":"{}","distance":{:.3g},"start":{},"end":{}}})",
                       get_nav_link_traversal_name(state.link_ahead.traversal),
                       state.link_ahead_distance,
                       position_to_json(state.link_ahead.start),
                       position_to_json(state.link_ahead.end));
}

auto get_nav_moved_by_name(nav_moved_by moved_by) -> const char*
{
    switch(moved_by)
    {
        case nav_moved_by::agent:
            return "agent";
        case nav_moved_by::character_controller:
            return "character_controller";
        case nav_moved_by::script:
            return "script";
    }
    return "agent";
}

/// One agent of the crowd as JSON; @p entity is its Nav Agent's, null for a group member.
auto nav_agent_to_json(scene& scn,
                       const nav_agent_system& system,
                       nav_agent_id id,
                       const nav_agent_state& state,
                       const nav_agent_params& params,
                       entt::handle entity,
                       bool is_detailed) -> std::string
{
    const auto* tag = entity ? entity.try_get<tag_component>() : nullptr;
    const auto* agent = entity ? entity.try_get<nav_agent_component>() : nullptr;
    std::string follows = "null";
    if(state.follow_key != 0)
    {
        const auto followed = scn.create_handle(nav_agent_system::get_followed_entity(state.follow_key));
        follows = make_json_string(followed ? entity_id_string(followed) : std::string());
    }
    std::string text = fmt::format(
        R"({{"entity_id":{},"name":{},"group":{},"status":"{}","position":{},"velocity":{},"speed":{:.3g},)"
        R"("has_destination":{},"destination":{},"remaining_distance":{:.3g},"path_status":"{}","follows":{},)"
        R"("stuck_seconds":{:.2g},"far":{},"radius":{:.3g},"max_speed":{:.3g},"priority":{},"moved_by":{},"reason":{},)"
        R"("link":{},"link_ahead":{})",
        entity ? make_json_string(entity_id_string(entity)) : "null",
        make_json_string(tag != nullptr ? tag->name : std::string()),
        state.group,
        get_nav_agent_status_name(state.status),
        position_to_json(state.position),
        vec3_to_json(state.velocity),
        math::length(math::vec3(state.velocity.x, 0.0f, state.velocity.z)),
        state.has_destination,
        state.has_destination ? position_to_json(state.destination) : std::string("null"),
        state.remaining_distance,
        state.path_status == nav_path_status::complete  ? "complete"
        : state.path_status == nav_path_status::partial ? "partial"
                                                        : "failed",
        follows,
        state.stuck_seconds,
        state.is_far,
        params.radius,
        params.speed,
        int(params.priority),
        agent != nullptr ? fmt::format("\"{}\"", get_nav_moved_by_name(agent->moved_by)) : std::string("null"),
        make_json_string(state.reason),
        nav_agent_link_to_json(state),
        nav_agent_link_ahead_to_json(state));
    if(is_detailed)
    {
        std::vector<math::vec3> corners;
        system.get_crowd().get_corners(id, corners);
        std::string corner_text;
        for(const auto& corner : corners)
        {
            corner_text += (corner_text.empty() ? "" : ",") + position_to_json(corner);
        }
        std::vector<nav_agent_id> neighbours;
        system.get_crowd().get_neighbours(id, neighbours);
        std::string neighbour_text;
        for(const nav_agent_id neighbour : neighbours)
        {
            const auto neighbour_entity = scn.create_handle(system.find_entity(neighbour));
            const auto* other = system.get_crowd().get_state(neighbour);
            if(other == nullptr)
            {
                continue;
            }
            neighbour_text += fmt::format(R"({}{{"entity_id":{},"group":{},"position":{},"distance":{:.3g}}})",
                                          neighbour_text.empty() ? "" : ",",
                                          neighbour_entity ? make_json_string(entity_id_string(neighbour_entity))
                                                           : std::string("null"),
                                          other->group,
                                          position_to_json(other->position),
                                          math::distance(other->position, state.position));
        }
        text += fmt::format(R"(,"desired_velocity":{},"next_corner":{},"corners":[{}],"neighbours":[{}])",
                            vec3_to_json(state.desired_velocity),
                            position_to_json(state.next_corner),
                            corner_text,
                            neighbour_text);
    }
    return text + "}";
}

auto handle_nav_get_agents(rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
{
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(!is_playing || !scn.registry)
    {
        return {.text = "Agents walk only while the game plays: start it with play_set_active {\"active\":true}, then call nav_get_agents.",
                .is_error = true};
    }
    const auto& system = ctx.get_cached<nav_agent_system>();
    const auto& crowd = system.get_crowd();
    std::string id;
    if(read_string(args, "entity_id", id))
    {
        std::string error;
        auto entity = resolve_entity(scn, id, error);
        if(!entity)
        {
            return {.text = error, .is_error = true};
        }
        const auto* agent = entity.try_get<nav_agent_component>();
        if(agent == nullptr)
        {
            return {.text = "The entity " + id + " has no Nav Agent: add one with scene_add_components_batch.",
                    .is_error = true};
        }
        const nav_agent_state* state = crowd.get_state(agent->get_crowd_id());
        const nav_agent_params* params = crowd.get_params(agent->get_crowd_id());
        if(state == nullptr || params == nullptr)
        {
            return {.text = "The agent has not joined the crowd yet: it joins at the crowd's next step, while the game "
                            "runs. Step a frame with play_skip_frame and call again.",
                    .is_error = true};
        }
        return {.text = nav_agent_to_json(scn, system, agent->get_crowd_id(), *state, *params, entity, true)};
    }
    int64_t limit = 100;
    (void)args["limit"].get(limit);
    bool include_groups = false;
    (void)args["include_group_members"].get(include_groups);
    std::string status_filter;
    const bool has_status_filter = read_string(args, "status", status_filter);

    std::string agents;
    size_t listed = 0;
    size_t matched = 0;
    std::array<size_t, size_t(nav_agent_status::on_link) + 1> counts{};
    std::map<uint32_t, size_t> group_sizes;
    crowd.for_each(
        [&](nav_agent_id agent_id, const nav_agent_state& state, const nav_agent_params& params)
        {
            ++counts[size_t(state.status)];
            if(state.group != 0)
            {
                ++group_sizes[state.group];
                if(!include_groups)
                {
                    return;
                }
            }
            if(has_status_filter && status_filter != get_nav_agent_status_name(state.status))
            {
                return;
            }
            ++matched;
            if(int64_t(listed) >= limit)
            {
                return;
            }
            const auto entity = scn.create_handle(system.find_entity(agent_id));
            agents += (agents.empty() ? "" : ",") + nav_agent_to_json(scn, system, agent_id, state, params, entity, false);
            ++listed;
        });
    std::string groups;
    for(const auto& [group, size] : group_sizes)
    {
        groups += fmt::format(R"({}{{"group":{},"members":{}}})", groups.empty() ? "" : ",", group, size);
    }
    const auto& stats = crowd.get_stats();
    std::string by_status;
    for(size_t status = 0; status < counts.size(); ++status)
    {
        by_status += fmt::format(R"({}"{}":{})",
                                 by_status.empty() ? "" : ",",
                                 get_nav_agent_status_name(nav_agent_status(status)),
                                 counts[status]);
    }
    return {.text = fmt::format(R"({{"agents_total":{},"by_status":{{{}}},"groups":[{}],"matched":{},"listed":{},)"
                                R"("last_step":{{"stepped":{},"searches":{},"shared_searches":{},"waiting":{},"ms":{:.3f}}},)"
                                R"("agents":[{}]}})",
                                stats.agents,
                                by_status,
                                groups,
                                matched,
                                listed,
                                stats.stepped,
                                stats.searches,
                                stats.fields,
                                stats.waiting,
                                stats.microseconds / 1000.0,
                                agents)};
}
} // namespace

void register_navigation_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "nav_get_status",
         .description =
             "The Nav Mesh Volumes of the main scene as the Navigation window shows them: each volume's entity_id, "
             "state (Ready, Building, Out of Date, Failed, Waiting, Cleared, Built in Game, Empty), a "
             "summary sentence, its bake key, tiles (built, building), polygons, mesh and voxel cache bytes, the "
             "agent types it builds for, its last build's time and its problems; then whether volumes rebuild by "
             "themselves, whether a build runs (busy), whether nothing will change until the scene does (settled), "
             "the project's agent types and tile size, and which agent type's mesh the overlay draws. While the game "
             "plays, runtime says what the game rebuilds: obstacles cut out of the mesh or steered round, tiles "
             "building and rebuilt, the last game build (Navigation.BuildAsync) and the last read of the colliders; "
             "null outside play. entity_id "
             "lists one volume. After an edit, editor_wait_for {\"navigation_ready\":true} waits for the volumes to "
             "follow it.",
         .input_schema_json = R"json({"type":"object","properties":{"entity_id":{"type":"string"}}})json",
         .handler = handle_nav_status,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "nav_build",
         .description =
             "Builds the navigation of the main scene's Nav Mesh Volumes, as the Navigation window's Build All (or "
             "a volume's Build, with entity_id): only the tiles whose geometry, areas or settings changed are built "
             "again, on worker threads, and a cleared volume or one whose tile failed is built too. The mesh follows "
             "in a few frames: wait with editor_wait_for {\"navigation_ready\":true}, then read nav_get_status. With "
             "Rebuild Automatically on (the default) the volumes already follow every edit, so this is for a volume "
             "that was cleared, failed or waits for Rebuild Automatically. A volume set to Bake In Game builds in "
             "the game only. The volume keeps its bake key; save the scene to keep it. Edit mode only.",
         .input_schema_json = R"json({"type":"object","properties":{"entity_id":{"type":"string"}}})json",
         .handler = handle_nav_build});

    registry.add(
        {.name = "nav_fit_volume",
         .description =
             "Fit to Scene on a Nav Mesh Volume, as its inspector's button and as one undo step: the box takes the "
             "geometry the volume reads (its Geometry and Include Layers) in whole tiles across, from just under the "
             "lowest ground to the tallest agent type's height above the highest, at most 64 tiles a side (clamped "
             "says it was cut there). Returns the box's world bounds and its tiles across. Edit mode only.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string"}},"required":["entity_id"]})json",
         .handler = handle_nav_fit,
         .mutates_scene = true});

    constexpr const char* filter_properties =
        R"json("agent_type":{"type":"string"},"exclude_areas":{"type":"array","items":{"type":"string"}},)json"
        R"json("area_costs":{"type":"object","additionalProperties":{"type":"number"}})json";
    const std::string filter_text =
        " agent_type names the mesh by the agent type's name (the overlay's when left out); exclude_areas names areas "
        "never walked and area_costs what a metre of an area costs, by the areas' names, as a script's NavFilter.";

    registry.add(
        {.name = "nav_find_path",
         .description =
             "Finds a path on the navigation mesh from one world point to another, as the Path Probe and a script's "
             "Navigation.FindPath do, in edit mode and in play: status complete, partial (the path ends at the "
             "nearest point it reaches, and reason says why: another island, an area kept off, a search budget, the "
             "target off the mesh) or failed; its corners, length in metres, cost, polygons walked and looked at, "
             "and its time. show draws it in the Scene view through the Path Probe." +
             filter_text,
         .input_schema_json = std::string(R"json({"type":"object","properties":{"from":{"type":"array","items":{"type":"number"}},)json"
                                          R"json("to":{"type":"array","items":{"type":"number"}},"show":{"type":"boolean"},)json") +
                              filter_properties + R"json(},"required":["from","to"]})json",
         .handler = handle_nav_find_path,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "nav_sample_points",
         .description =
             "Reads the navigation mesh at each world point of points, as the Path Probe's Inspect does: whether a "
             "mesh lies within max_distance metres (2 when left out), the nearest point on it and how far, its area "
             "and the area's cost, its island and the island's polygons, its tile and polygon, and the Nav Mesh "
             "Volume that built it. Use it to check where agents can stand." +
             filter_text,
         .input_schema_json = std::string(R"json({"type":"object","properties":{"points":{"type":"array","items":{"type":"array","items":{"type":"number"}}},)json"
                                          R"json("max_distance":{"type":"number"},)json") +
                              filter_properties + R"json(},"required":["points"]})json",
         .handler = handle_nav_sample_points,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "nav_check_reachable",
         .description =
             "Whether an agent at one world point can walk to another, as a script's Navigation.IsReachable: the "
             "islands answer at once when the points are on different ones, and a path search answers when areas are "
             "kept off (searched says which). reason says why not, as a sentence." +
             filter_text,
         .input_schema_json = std::string(R"json({"type":"object","properties":{"from":{"type":"array","items":{"type":"number"}},)json"
                                          R"json("to":{"type":"array","items":{"type":"number"}},)json") +
                              filter_properties + R"json(},"required":["from","to"]})json",
         .handler = handle_nav_check_reachable,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "nav_get_islands",
         .description =
             "The islands of an agent type's navigation mesh, the largest first: parts nothing walkable connects, "
             "each with its id, polygons, square metres, world bounds and a point on it. One island means every "
             "point can be walked to from every other; a small island is often a roof or a ledge agents cannot leave. "
             "show true draws each island in a colour of its own in the Scene view (the Navigation window's Color "
             "by Island), false goes back to the areas' colours. limit caps the list (50)." ,
         .input_schema_json = R"json({"type":"object","properties":{"agent_type":{"type":"string"},"show":{"type":"boolean"},"limit":{"type":"integer"}}})json",
         .handler = handle_nav_get_islands,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "nav_get_tile",
         .description =
             "The Path Probe's Tile Stage View of one tile, by its grid cell tile [x, z] or a world point in it: "
             "whether the world has the tile, its polygons and bytes, the Nav Mesh Volume that plans it, and a build "
             "of it from the volume's geometry with what each stage made and its milliseconds (sources and "
             "triangles, voxel spans, regions, contours, polygons, detail triangles) and the sources it read, the "
             "most triangles first. links counts the links the tile holds and generated_links those Generate Links "
             "made; link_candidates lists what it tried, the rejected first, each with its reason (the landing too "
             "far down, the gap too wide). Use it to find why a tile is slow, empty or missing ground, or why no "
             "link was made at a ledge. show_stage "
             "(voxels, regions, contours, polygons, detail, none) opens the view in the Scene view with that stage "
             "drawn over the tile." +
             std::string(" agent_type names the mesh by the agent type's name (the overlay's when left out)."),
         .input_schema_json = R"json({"type":"object","properties":{"tile":{"type":"array","items":{"type":"integer"}},"point":{"type":"array","items":{"type":"number"}},"agent_type":{"type":"string"},"show_stage":{"type":"string","enum":["none","voxels","regions","contours","polygons","detail"]}}})json",
         .handler = handle_nav_get_tile,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "nav_get_agents",
         .description =
             "The navigation crowd while the game plays: how many agents it has by status (idle, waiting, moving, "
             "arrived, failed, stuck, off_mesh, on_link), its script groups and their members, and its last step (agents "
             "stepped, path searches, shared searches of followed targets, agents waiting for a search, "
             "milliseconds); then the Nav Agents, each with its entity_id, name, status, position, velocity, "
             "destination, distance left, path status, the entity it follows, its stuck seconds, whether it is far "
             "from every camera (it then steps every fourth frame), its radius, speed, priority, what moves it, "
             "reason, a sentence on why it failed, is stuck, off the mesh or walks a partial path, link, the link it "
             "is on (traversal, phase approaching, waiting or crossing, progress from 0 to 1, duration in seconds, "
             "ends), and link_ahead, the next link among its next corners with the distance to its start. status "
             "lists the agents of one status; include_group_members lists group members too; limit caps the list "
             "(100). "
             "entity_id reads one Nav Agent with its next corners, desired velocity and the agents it steered around. "
             "Play mode only.",
         .input_schema_json = R"json({"type":"object","properties":{"entity_id":{"type":"string"},"status":{"type":"string","enum":["idle","waiting","moving","arrived","failed","stuck","off_mesh","on_link"]},"include_group_members":{"type":"boolean"},"limit":{"type":"integer"}}})json",
         .handler = handle_nav_get_agents,
         .effect = tool_effect::read_only});
}

} // namespace unravel::mcp
