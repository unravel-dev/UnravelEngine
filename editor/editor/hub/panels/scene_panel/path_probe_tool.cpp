#include "path_probe_tool.h"
#include "brush_view.h"

#include <editor/editing/editing_manager.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/navigation/nav_bake_service.h>
#include <editor/navigation/nav_editing.h>
#include <editor/navigation/nav_overlay.h>
#include <editor/navigation/nav_probe.h>
#include <editor/shortcuts.h>

#include <engine/ecs/ecs.h>
#include <engine/navigation/nav_world.h>
#include <engine/rendering/camera.h>

#include <logging/logging.h>
#include <imgui/imgui_internal.h>

#include <array>
#include <string>

namespace unravel
{

namespace
{
constexpr const char* PATH_PROBE_TITLE = "Path Probe";
/// The most sources the Tile Stage View lists, the heaviest first.
constexpr size_t PATH_PROBE_MAX_SOURCES = 8;

const ImVec4 PATH_PROBE_GOOD(0.45f, 0.85f, 0.45f, 1.0f);
const ImVec4 PATH_PROBE_WARN(1.0f, 0.65f, 0.25f, 1.0f);
const ImVec4 PATH_PROBE_BAD(1.0f, 0.4f, 0.35f, 1.0f);

/// A label and its value on one row of the card.
void draw_probe_value(const char* label, const std::string& value)
{
    brush_view::draw_row_label(label, nullptr);
    ImGui::TextUnformatted(value.c_str());
}

auto format_probe_point(const math::vec3& point) -> std::string
{
    return fmt::format("{:.2f}, {:.2f}, {:.2f}", point.x, point.y, point.z);
}

auto get_probe_status_text(nav_path_status status) -> const char*
{
    switch(status)
    {
        case nav_path_status::complete:
            return "Complete";
        case nav_path_status::partial:
            return "Partial";
        case nav_path_status::failed:
            return "Failed";
    }
    return "Failed";
}
/// The name the card gives @p traversal.
auto get_probe_traversal_name(nav_link_traversal traversal) -> const char*
{
    switch(traversal)
    {
        case nav_link_traversal::walk:
            return "Walk";
        case nav_link_traversal::jump:
            return "Jump";
        case nav_link_traversal::drop:
            return "Drop";
        case nav_link_traversal::climb:
            return "Climb";
        case nav_link_traversal::teleport:
            return "Teleport";
        case nav_link_traversal::custom:
            return "Custom";
    }
    return "Walk";
}
} // namespace

auto path_probe_tool::update(rtti::context& ctx, const camera& camera, const viewport_image& image, bool is_mouse_taken) -> bool
{
    auto& probe = ctx.get_cached<nav_probe>();
    if(!probe.is_active() || !ctx.has<nav_world>())
    {
        is_dragging_end_ = false;
        return false;
    }
    probe.update(ctx);
    const bool is_hovered = ImGui::IsItemHovered() && !is_mouse_taken;
    const bool is_orbiting = ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    hpp::optional<nav_hit> hit;
    math::vec3 start;
    math::vec3 direction;
    if(is_hovered && brush_view::get_mouse_ray(camera, image, start, direction))
    {
        hit = pick_nav_mesh(ctx.get_cached<nav_world>(),
                            probe.get_filter().agent_type,
                            start,
                            direction,
                            brush_view::MAX_RAY_DISTANCE);
    }
    const bool is_click = is_hovered && ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !is_orbiting;
    switch(probe.get_mode())
    {
        case nav_probe_mode::path:
        {
            if(is_click && hit)
            {
                if(ImGui::GetIO().KeyShift || !probe.get_path_start())
                {
                    probe.set_path_start(hit->position);
                }
                else
                {
                    probe.set_path_end(hit->position);
                    is_dragging_end_ = true;
                }
            }
            if(is_dragging_end_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                is_dragging_end_ = false;
            }
            if(is_dragging_end_ && hit)
            {
                probe.set_path_end(hit->position);
            }
            break;
        }
        case nav_probe_mode::reach:
            if(is_click && hit)
            {
                probe.set_reach_point(hit->position);
            }
            break;
        case nav_probe_mode::inspect:
            probe.set_hover(ctx, hit ? hpp::optional<math::vec3>(hit->position) : hpp::nullopt);
            if(is_click && hit)
            {
                probe.open_tile(ctx, nav_probe::get_tile_at(ctx, hit->position));
            }
            break;
        case nav_probe_mode::links:
            probe.set_link_hover(hit ? hpp::optional<math::vec3>(hit->position) : hpp::nullopt);
            if(is_click && hit)
            {
                if(ImGui::GetIO().KeyShift || !probe.get_link_start())
                {
                    probe.set_link_start(ctx, hit->position);
                }
                else
                {
                    queue_create_nav_link(ctx, *probe.get_link_start(), hit->position);
                    probe.set_link_start(ctx, hpp::nullopt);
                }
            }
            break;
    }
    // Clicks on the view drive the probe while it shows: they select nothing.
    return is_hovered && !is_orbiting;
}

auto path_probe_tool::draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& area) -> hpp::optional<ImRect>
{
    auto& probe = ctx.get_cached<nav_probe>();
    if(!probe.is_active())
    {
        return {};
    }
    brush_view::panel_frame frame;
    if(brush_view::begin_panel("##path_probe_tool", area, frame))
    {
        brush_view::draw_panel_header(ICON_MDI_MAP_MARKER_PATH,
                                      PATH_PROBE_TITLE,
                                      {},
                                      is_folded_,
                                      [&]()
                                      {
                                          return get_summary(probe);
                                      });
        if(!is_folded_)
        {
            draw_modes(ctx, probe);
            ImGui::Spacing();
            draw_filter(ctx, probe);
            ImGui::Separator();
            switch(probe.get_mode())
            {
                case nav_probe_mode::path:
                    draw_path(probe);
                    break;
                case nav_probe_mode::reach:
                    draw_reach(ctx, probe);
                    break;
                case nav_probe_mode::inspect:
                    draw_inspect(ctx, em, probe);
                    break;
                case nav_probe_mode::links:
                    draw_links(ctx, probe);
                    break;
            }
            ImGui::Separator();
            if(ImGui::Button(ICON_MDI_CLOSE " Close"))
            {
                probe.set_active(ctx, false);
            }
            ImGui::SetItemTooltip("%s", "Hides the Path Probe. The Navigation window shows it again.");
        }
    }
    return brush_view::end_panel();
}

void path_probe_tool::draw_modes(rtti::context& ctx, nav_probe& probe)
{
    const auto mode = probe.get_mode();
    const std::array<brush_view::segment, 4> modes = {{
        {"Path", "Click the mesh to set the start, then the end: the card measures the path between them.",
         mode == nav_probe_mode::path},
        {"Reach", "Click the mesh: what can be walked to from the point stays lit, and the rest dims.",
         mode == nav_probe_mode::reach},
        {"Inspect", "Hover the mesh to read its polygons, and click to open the tile's build stages.",
         mode == nav_probe_mode::inspect},
        {"Links", "Click where a link starts, then where it ends: a Nav Link is added as one undo step. The links "
                  "Generate Links tried at the start show, with why each was rejected.",
         mode == nav_probe_mode::links},
    }};
    if(const auto pressed = brush_view::draw_segments("##probe_modes", modes.data(), modes.size(), brush_view::get_mode_height()))
    {
        probe.set_mode(ctx, nav_probe_mode(*pressed));
    }
}

void path_probe_tool::draw_filter(rtti::context& ctx, nav_probe& probe)
{
    auto filter = probe.get_filter();
    const auto& types = ctx.get_cached<nav_world>().get_agent_types();
    brush_view::draw_row_label("Agent Type", "The agent type whose mesh the probe searches.");
    ImGui::SetNextItemWidth(-1.0f);
    const char* current = filter.agent_type < types.size() ? types[filter.agent_type].name.c_str() : "None";
    if(ImGui::BeginCombo("##probe_agent_type", current))
    {
        for(uint32_t i = 0; i < uint32_t(types.size()); ++i)
        {
            if(ImGui::Selectable(types[i].name.c_str(), i == filter.agent_type))
            {
                filter.agent_type = i;
                probe.set_filter(filter);
                ctx.get_cached<nav_overlay>().set_agent_type(i);
            }
        }
        ImGui::EndCombo();
    }

    const auto areas = nav_probe::get_area_names(ctx);
    size_t kept_off = 0;
    for(size_t i = 0; i < areas.size() && i < NAV_MAX_AREAS; ++i)
    {
        kept_off += (filter.excluded_areas & (1u << i)) != 0 ? 1 : 0;
    }
    brush_view::draw_row_label("Kept Off", "The areas the probe never walks, as a script's NavFilter keeps them off.");
    ImGui::SetNextItemWidth(-1.0f);
    const std::string preview = kept_off == 0 ? std::string("Nothing") : fmt::format("{} areas", kept_off);
    if(ImGui::BeginCombo("##probe_kept_off", preview.c_str()))
    {
        for(size_t i = 0; i < areas.size() && i < NAV_MAX_AREAS; ++i)
        {
            if(i == nav_area::not_walkable)
            {
                continue;
            }
            bool is_kept_off = (filter.excluded_areas & (1u << i)) != 0;
            if(ImGui::Checkbox(areas[i].c_str(), &is_kept_off))
            {
                filter.excluded_areas ^= 1u << i;
                probe.set_filter(filter);
            }
        }
        ImGui::EndCombo();
    }
}

void path_probe_tool::draw_path(nav_probe& probe)
{
    if(!probe.get_path_start())
    {
        ImGui::TextWrapped("%s", "Click the mesh to set the start.");
        return;
    }
    if(!probe.get_path_end())
    {
        ImGui::TextWrapped("%s", "Click the mesh to set the end. Shift+click moves the start.");
        return;
    }
    const auto& path = probe.get_path();
    const ImVec4 color = path.status == nav_path_status::complete  ? PATH_PROBE_GOOD
                         : path.status == nav_path_status::partial ? PATH_PROBE_WARN
                                                                   : PATH_PROBE_BAD;
    brush_view::draw_row_label("Status", nullptr);
    ImGui::TextColored(color, "%s", get_probe_status_text(path.status));
    if(!path.reason.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextWrapped("%s", path.reason.c_str());
        ImGui::PopStyleColor();
    }
    draw_probe_value("Length", fmt::format("{:.2f} m", path.length));
    draw_probe_value("Cost", fmt::format("{:.2f}", path.cost));
    draw_probe_value("Corners", std::to_string(path.corners.size()));
    draw_probe_value("Polygons", fmt::format("{} walked, {} looked at", path.polygons.size(), path.polygons_explored));
    draw_probe_value("Time", fmt::format("{:.3f} ms", path.microseconds / 1000.0));
    draw_probe_value("Start", format_probe_point(*probe.get_path_start()));
    draw_probe_value("End", format_probe_point(*probe.get_path_end()));
    if(ImGui::Button(ICON_MDI_SWAP_HORIZONTAL " Swap"))
    {
        const auto start = probe.get_path_start();
        probe.set_path_start(probe.get_path_end());
        probe.set_path_end(start);
    }
    ImGui::SetItemTooltip("%s", "Swaps the start and the end: one-way links and costs can make the way back differ.");
    ImGui::SameLine();
    if(ImGui::Button("Clear"))
    {
        probe.set_path_start(hpp::nullopt);
        probe.set_path_end(hpp::nullopt);
    }
    ImGui::SetItemTooltip("%s", "Forgets the start and the end.");
}

void path_probe_tool::draw_reach(rtti::context& ctx, nav_probe& probe)
{
    const auto& reach = probe.get_reach();
    if(!reach)
    {
        ImGui::TextWrapped("%s", "Click the mesh: what can be walked to from the point stays lit, and the rest dims.");
        return;
    }
    const auto islands = nav_probe::get_islands(ctx, probe.get_filter().agent_type);
    draw_probe_value("Island", fmt::format("{} of {}", reach->island, islands.size()));
    draw_probe_value("Reaches", fmt::format("{} polygons, {:.0f} m2", reach->island_polygons, reach->island_area));
    if(islands.size() > 1)
    {
        ImGui::TextWrapped("%s",
                           "The dimmed ground has no walkable way to the point: a path there ends at the nearest point "
                           "it connects to.");
    }
    else
    {
        ImGui::TextWrapped("%s", "Every polygon of the mesh can be walked to from the point.");
    }
}

void path_probe_tool::draw_inspect(rtti::context& ctx, editing_manager& em, nav_probe& probe)
{
    if(const auto& hover = probe.get_hover())
    {
        draw_probe_value("Tile", fmt::format("{}, {}", hover->tile.x, hover->tile.z));
        draw_probe_value("Polygon", fmt::format("{:#x}", hover->polygon));
        draw_probe_value("Area", fmt::format("{} (cost {:.2f})", hover->area_name, hover->cost));
        draw_probe_value("Island", fmt::format("{}, {} polygons", hover->island, hover->island_polygons));
        draw_probe_value("Volume", hover->volume_name.empty() ? std::string("None") : hover->volume_name);
    }
    else
    {
        ImGui::TextWrapped("%s", "Hover the mesh to read it; click to open its tile's build stages.");
    }
    draw_tile_stages(ctx, em, probe);
}

void path_probe_tool::draw_links(rtti::context& ctx, nav_probe& probe)
{
    if(const auto& start = probe.get_link_start())
    {
        draw_probe_value("Start", format_probe_point(*start));
        ImGui::TextWrapped("%s", "Click where the link ends: a Nav Link is added there. Shift-click sets the start again.");
        if(ImGui::Button(ICON_MDI_CLOSE " Clear Start"))
        {
            probe.set_link_start(ctx, hpp::nullopt);
        }
    }
    else
    {
        ImGui::TextWrapped("%s", "Click the mesh where a link starts.");
    }
    ImGui::Separator();
    const auto& types = ctx.get_cached<nav_world>().get_agent_types();
    const uint32_t type = probe.get_filter().agent_type;
    if(type < types.size() && !types[type].generate_links)
    {
        ImGui::TextWrapped("%s", "Generate Links is off for this agent type, so its mesh has only the links placed.");
        return;
    }
    const auto* report = probe.get_tile_report();
    if(report == nullptr)
    {
        ImGui::TextWrapped("%s", "Click the mesh to see the links Generate Links tried in that tile.");
        return;
    }
    if(probe.is_tile_building())
    {
        ImGui::TextDisabled("Building tile %d, %d.", report->coord.x, report->coord.z);
        return;
    }
    if(!report->stages)
    {
        ImGui::TextWrapped("%s", report->error.empty() ? "The tile has no build to show." : report->error.c_str());
        return;
    }
    size_t made = 0;
    for(const auto& candidate : report->stages->links)
    {
        made += candidate.is_made ? 1 : 0;
    }
    draw_probe_value("Tile", fmt::format("{}, {}", report->coord.x, report->coord.z));
    draw_probe_value("Generated",
                     fmt::format("{} made, {} rejected", made, report->stages->links.size() - made));
    if(const auto* candidate = probe.get_hovered_candidate())
    {
        draw_probe_value("Under the mouse", get_probe_traversal_name(candidate->traversal));
        if(candidate->is_made)
        {
            ImGui::TextWrapped("Made: %.1f m to its landing.", math::distance(candidate->start, candidate->end));
        }
        else
        {
            ImGui::TextWrapped("Rejected. %s", candidate->reason.c_str());
        }
    }
    else
    {
        ImGui::TextWrapped("%s", "Hover a red line to read why it was rejected.");
    }
}

void path_probe_tool::draw_tile_stages(rtti::context& ctx, editing_manager& em, nav_probe& probe)
{
    (void)ctx;
    if(probe.is_tile_building())
    {
        ImGui::Separator();
        ImGui::TextUnformatted("Building the tile's stages...");
        return;
    }
    const auto* report = probe.get_tile_report();
    if(report == nullptr)
    {
        return;
    }
    ImGui::Separator();
    ImGui::TextUnformatted(fmt::format("Tile {}, {}{}", report->coord.x, report->coord.z,
                                       report->volume_name.empty() ? std::string() : " of " + report->volume_name)
                               .c_str());
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.0f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight()));
    if(ImGui::SmallButton(ICON_MDI_CLOSE "##close_tile"))
    {
        probe.close_tile();
        return;
    }
    ImGui::SetItemTooltip("%s", "Closes the Tile Stage View.");
    if(!report->error.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, PATH_PROBE_BAD);
        ImGui::TextWrapped("%s", report->error.c_str());
        ImGui::PopStyleColor();
    }
    if(report->in_world)
    {
        ImGui::TextDisabled("In the world: %u polygons, %zu bytes.", report->polygons, report->bytes);
    }
    if(!report->is_built)
    {
        return;
    }
    const auto& stats = report->stats;
    if(ImGui::BeginTable("##tile_stages", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
    {
        ImGui::TableSetupColumn("Stage");
        ImGui::TableSetupColumn("Made");
        ImGui::TableSetupColumn("ms");
        ImGui::TableHeadersRow();
        const auto row = [](const char* stage, const std::string& made, float ms)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(stage);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(made.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", double(ms));
        };
        row("Sources", fmt::format("{} sources, {} triangles", stats.source_count, stats.triangle_count), stats.extract_ms);
        row("Voxels", fmt::format("{} spans", stats.span_count), stats.rasterize_ms + stats.compact_ms);
        row("Areas", "-", stats.mark_ms);
        row("Regions", std::to_string(stats.region_count), stats.regions_ms);
        row("Contours", std::to_string(stats.contour_count), stats.contours_ms);
        row("Polygons", fmt::format("{} ({} vertices)", stats.polygon_count, stats.vertex_count), stats.polygons_ms);
        row("Detail", fmt::format("{} triangles", stats.detail_triangle_count), stats.detail_ms);
        row("Tile", fmt::format("{} bytes", stats.data_bytes), stats.create_ms);
        row("All", stats.height_clipped ? std::string("height clipped") : std::string(), stats.total_ms);
        ImGui::EndTable();
    }
    if(stats.height_clipped)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, PATH_PROBE_WARN);
        ImGui::TextWrapped("%s",
                           "The tile's geometry reaches higher than its voxels hold above its lowest point: what lies "
                           "above was left out.");
        ImGui::PopStyleColor();
    }

    // The stage drawn over the tile.
    const auto stage = probe.get_stage();
    const std::array<brush_view::segment, 6> stages = {{
        {"None", "Draws no stage.", stage == nav_tile_stage::none},
        {"Voxels", "The walkable voxels in their areas' colours, before the agent's radius is eroded.",
         stage == nav_tile_stage::voxels},
        {"Regions", "The voxels in each region, after the radius is eroded.", stage == nav_tile_stage::regions},
        {"Contours", "The outline of each region.", stage == nav_tile_stage::contours},
        {"Polygons", "The polygons in their areas' colours.", stage == nav_tile_stage::polygons},
        {"Detail", "The triangles that follow the ground under the polygons.", stage == nav_tile_stage::detail},
    }};
    // Two rows of three: six names do not fit the card's width on one.
    constexpr size_t per_row = 3;
    for(size_t first = 0; first < stages.size(); first += per_row)
    {
        ImGui::PushID(int(first));
        if(const auto pressed = brush_view::draw_segments("##probe_stages", stages.data() + first, per_row, ImGui::GetFrameHeight()))
        {
            probe.set_stage(nav_tile_stage(first + *pressed));
        }
        ImGui::PopID();
    }

    if(report->sources.empty())
    {
        return;
    }
    ImGui::TextDisabled("%s", "Sources, the most triangles first:");
    for(size_t i = 0; i < report->sources.size() && i < PATH_PROBE_MAX_SOURCES; ++i)
    {
        const auto& source = report->sources[i];
        const std::string label = fmt::format("{} ({}): {} triangles##source{}",
                                              source.name.empty() ? std::string("Unnamed") : source.name,
                                              source.kind,
                                              source.triangles,
                                              i);
        if(ImGui::Selectable(label.c_str()) && source.entity != entt::null && ctx.has<ecs>())
        {
            auto& scn = ctx.get_cached<ecs>().get_scene();
            em.select(scn.create_handle(source.entity));
        }
        ImGui::SetItemTooltip("%s", "Selects the entity.");
    }
    if(report->sources.size() > PATH_PROBE_MAX_SOURCES)
    {
        ImGui::TextDisabled("and %zu more.", report->sources.size() - PATH_PROBE_MAX_SOURCES);
    }
}

auto path_probe_tool::get_summary(const nav_probe& probe) -> std::string
{
    switch(probe.get_mode())
    {
        case nav_probe_mode::path:
        {
            if(!probe.get_path_start() || !probe.get_path_end())
            {
                return "Path";
            }
            const auto& path = probe.get_path();
            return fmt::format("Path: {}, {:.1f} m", get_probe_status_text(path.status), path.length);
        }
        case nav_probe_mode::reach:
            return probe.get_reach() ? fmt::format("Reach: island {}", probe.get_reach()->island) : std::string("Reach");
        case nav_probe_mode::inspect:
            return "Inspect";
        case nav_probe_mode::links:
            return probe.get_link_start() ? std::string("Links: click the end") : std::string("Links");
    }
    return {};
}

} // namespace unravel
