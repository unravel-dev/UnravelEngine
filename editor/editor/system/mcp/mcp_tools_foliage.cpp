#include "mcp_protocol.h"
#include "mcp_tools_common.h"

#include <editor/assets/asset_actions.h>
#include <editor/editing/editing_manager.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/foliage/foliage_impostor_baker.h>
#include <engine/assets/asset_manager.h>

#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_type.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace unravel::mcp
{
namespace
{

/// The most instances foliage_query returns.
constexpr int64_t k_foliage_query_limit = 5000;

/// A point of a call: [x, z] on the ground under it, or [x, y, z].
auto read_foliage_points(entt::registry& registry, const simdjson::dom::object& args, std::vector<math::vec3>& points, std::string& error) -> bool
{
    simdjson::dom::array list;
    if(args["points"].get(list))
    {
        return true;
    }
    size_t index = 0;
    for(auto point : list)
    {
        simdjson::dom::array coordinates;
        if(point.get(coordinates))
        {
            error = fmt::format("points[{}]: expected [x, z] or [x, y, z]", index);
            return false;
        }
        std::vector<float> values;
        for(auto coordinate : coordinates)
        {
            float number = 0.0f;
            std::string number_error;
            if(!parse_number(coordinate, number, number_error))
            {
                error = fmt::format("points[{}]: {}", index, number_error);
                return false;
            }
            values.push_back(number);
        }
        if(values.size() != 2 && values.size() != 3)
        {
            error = fmt::format("points[{}]: expected [x, z] or [x, y, z]", index);
            return false;
        }
        math::vec3 world(values.front(), values.size() == 3 ? values[1] : 0.0f, values.back());
        if(values.size() == 2)
        {
            math::vec3 ground;
            math::vec3 normal;
            if(foliage_brush_service::find_ground(registry, math::vec3(world.x, 1.0e6f, world.z), ground, normal))
            {
                world.y = ground.y;
            }
        }
        points.push_back(world);
        ++index;
    }
    return true;
}

/// The palette entries a call names; @p fallback when it names none.
auto read_foliage_types(const simdjson::dom::object& args, const foliage_component& foliage, std::vector<uint16_t>& types, std::string& error)
    -> bool
{
    simdjson::dom::array list;
    if(args["types"].get(list))
    {
        return true;
    }
    types.clear();
    for(auto value : list)
    {
        int64_t index = 0;
        if(value.get(index) || index < 0 || size_t(index) >= foliage.get_types().size())
        {
            error = fmt::format("types: each entry is a palette index from 0 to {}", foliage.get_types().empty() ? 0 : foliage.get_types().size() - 1);
            return false;
        }
        types.push_back(uint16_t(index));
    }
    return true;
}

/// Three numbers of @p list, or false.
auto read_foliage_vec3(const simdjson::dom::array& list, math::vec3& out) -> bool
{
    std::vector<float> values;
    for(auto coordinate : list)
    {
        float number = 0.0f;
        std::string number_error;
        if(!parse_number(coordinate, number, number_error))
        {
            return false;
        }
        values.push_back(number);
    }
    if(values.size() != 3)
    {
        return false;
    }
    out = math::vec3(values[0], values[1], values[2]);
    return true;
}

/// One exact plant of foliage_paint's instances: its type, world position, scale, and turn (yaw_degrees with an
/// optional up axis, or a transform's rotation_euler).
auto read_foliage_instance(const simdjson::dom::object& object, const foliage_component& foliage, foliage_world_instance& item, std::string& error)
    -> bool
{
    const int64_t type = read_int64_or(object, "type", -1);
    if(type < 0 || size_t(type) >= foliage.get_types().size())
    {
        error = "type is not an index of the component's palette";
        return false;
    }
    item.type = uint16_t(type);
    simdjson::dom::array position;
    if(object["position"].get(position) || !read_foliage_vec3(position, item.position))
    {
        error = "position must be [x, y, z]";
        return false;
    }
    double yaw = 0.0;
    read_double(object, "yaw_degrees", yaw);
    item.yaw = math::radians(float(yaw));
    double scale = 1.0;
    read_double(object, "scale", scale);
    item.scale = float(scale);
    simdjson::dom::array up_list;
    math::vec3 up(0.0f);
    if(!object["up"].get(up_list) && read_foliage_vec3(up_list, up) && math::length(up) > 1e-6f)
    {
        item.up = math::normalize(up);
    }
    simdjson::dom::array euler_list;
    math::vec3 euler(0.0f);
    if(!object["rotation_euler"].get(euler_list) && read_foliage_vec3(euler_list, euler))
    {
        // The rotation a transform with these angles has, taken apart into an up axis and a yaw.
        math::transform turn;
        turn.set_rotation_euler_degrees(euler);
        foliage_decompose_rotation(turn.get_rotation(), item.up, item.yaw);
    }
    return true;
}

auto foliage_instance_json(const foliage_world_instance& item) -> std::string
{
    return fmt::format(R"({{"id":{},"type":{},"position":[{:.3f},{:.3f},{:.3f}],"up":[{:.4f},{:.4f},{:.4f}],"yaw_degrees":{:.2f},"scale":{:.4f}}})",
                       item.id,
                       item.type,
                       item.position.x,
                       item.position.y,
                       item.position.z,
                       item.up.x,
                       item.up.y,
                       item.up.z,
                       double(math::degrees(item.yaw)),
                       item.scale);
}

/// The Foliage entity a call names.
auto resolve_foliage(scene& scn, const simdjson::dom::object& args, std::string& error) -> entt::handle
{
    std::string id;
    read_string(args, "entity_id", id);
    const auto foliage = resolve_entity(scn, id, error);
    if(!foliage)
    {
        return {};
    }
    if(!foliage.all_of<foliage_component>())
    {
        error = "The entity has no Foliage component. Add one with components_add {\"component\":\"Foliage\"}.";
        return {};
    }
    return foliage;
}

} // namespace

void register_foliage_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "foliage_paint",
         .description =
             "Paint plants into a Foliage component, as the Scene view's foliage tool does. With points, one brush "
             "stroke: a dab at each point places plants of the chosen palette types (types, default the first) on the "
             "terrain under the brush, up to each type's Density times density and keeping each type's Min Spacing, "
             "turned, scaled and leaned as the type's placement settings say. With instances, those plants exactly: "
             "type, world position, scale, and yaw_degrees with an optional up axis or a transform's rotation_euler. The first paint makes the component's store "
             "in app:/data/Foliage. One undo step. Edit mode only. Returns how many plants were placed and the ids of "
             "the instances given.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"points":{"type":"array","maxItems":1024,"items":{"type":"array","items":{"type":"number"},"minItems":2,"maxItems":3},"description":"Brush dabs: world [x, z] on the ground, or [x, y, z]"},"radius":{"type":"number","exclusiveMinimum":0,"description":"Brush radius in metres, default 8"},"density":{"type":"number","minimum":0,"maximum":2,"description":"Share of each type's Density, default 1"},"types":{"type":"array","items":{"type":"integer","minimum":0},"description":"Palette indices to paint, default [0]"},"instances":{"type":"array","maxItems":20000,"items":{"type":"object","properties":{"type":{"type":"integer","minimum":0},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"yaw_degrees":{"type":"number"},"rotation_euler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Degrees, as a transform's rotation_euler; replaces yaw_degrees and up"},"scale":{"type":"number","exclusiveMinimum":0},"up":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},"required":["type","position"]},"description":"Exact plants in world space"}},"required":["entity_id"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             scene* scn = nullptr;
             if(!require_edit_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto foliage = resolve_foliage(*scn, args, error);
             if(!foliage)
             {
                 return {.text = error, .is_error = true};
             }
             const auto& component = foliage.get<foliage_component>();
             auto& brushes = ctx.get_cached<foliage_brush_service>();
             foliage_brush_settings brush;
             brush.mode = foliage_brush_mode::paint;
             double value = 0.0;
             if(read_double(args, "radius", value))
             {
                 brush.radius = float(std::max(value, 0.01));
             }
             if(read_double(args, "density", value))
             {
                 brush.density = float(std::clamp(value, 0.0, 2.0));
             }
             if(!read_foliage_types(args, component, brush.types, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::vector<math::vec3> points;
             if(!read_foliage_points(*scn->registry, args, points, error))
             {
                 return {.text = error, .is_error = true};
             }
             // Every instance is checked before anything changes.
             std::vector<foliage_world_instance> items;
             simdjson::dom::array instances;
             if(!args["instances"].get(instances))
             {
                 size_t index = 0;
                 for(auto entry : instances)
                 {
                     simdjson::dom::object object;
                     foliage_world_instance item;
                     if(entry.get(object))
                     {
                         return {.text = make_batch_item_error(index, "expected an object", "Nothing was placed."), .is_error = true};
                     }
                     if(!read_foliage_instance(object, component, item, error))
                     {
                         return {.text = make_batch_item_error(index, error, "Nothing was placed."), .is_error = true};
                     }
                     items.push_back(item);
                     ++index;
                 }
             }
             if(points.empty() && items.empty())
             {
                 return {.text = "Give points to paint with the brush, or instances to place.", .is_error = true};
             }
             size_t placed = 0;
             if(!points.empty())
             {
                 placed += brushes.stroke(ctx, foliage, brush, points);
             }
             std::string ids;
             if(!items.empty())
             {
                 const size_t added = brushes.add_instances(ctx, foliage, items, &error);
                 if(added == 0)
                 {
                     return {.text = error.empty() ? "No instance was placed." : error, .is_error = true};
                 }
                 placed += added;
                 for(size_t i = 0; i < items.size() && i < 64; ++i)
                 {
                     ids += (i == 0 ? "" : ",") + std::to_string(items[i].id);
                 }
             }
             const auto stats = foliage_brush_service::get_stats(ctx, foliage);
             return {.text = fmt::format(R"({{"ok":true,"placed":{},"instances":{},"first_ids":[{}]}})", placed, stats.instances, ids),
                     .is_error = false};
         },
         .mutates_scene = true,
         .writes_project_files = true});

    registry.add(
        {.name = "foliage_generate",
         .description =
             "Generate a Foliage component's Generated placement rules (its placement_rules property) over its terrain "
             "(the Terrain of its entity or of its nearest parent with one) into its store, as the component's Generate "
             "button does: their plants replace the ones the rules placed before, and painted plants stay. A rule's "
             "type missing from the palette is added to it. Generated plants erased by hand (a brush's erase, "
             "foliage_erase) stay out, unless restore_erased grows them again (the component's Restore Erased Plants "
             "button). The palette and the plants are one undo step. Edit mode only. Refuses rules that would place "
             "more than 2 million plants. Returns how many plants the rules placed. With background, the plants grow "
             "on a worker thread as the Generate button grows them, and the call returns at once (started): they go "
             "into the store a few frames later, and foliage_stats says generating until then (an entity without an "
             "id generates at once and returns placed).",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"restore_erased":{"type":"boolean","description":"Grow the generated plants erased by hand again; default false"},"background":{"type":"boolean","description":"Grow the plants on a worker thread and return at once; default false"}},"required":["entity_id"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             scene* scn = nullptr;
             if(!require_active_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto foliage = resolve_foliage(*scn, args, error);
             if(!foliage)
             {
                 return {.text = error, .is_error = true};
             }
             bool restore_erased = false;
             read_bool(args, "restore_erased", restore_erased);
             bool background = false;
             read_bool(args, "background", background);
             auto& brush = ctx.get_cached<foliage_brush_service>();
             if(background)
             {
                 const auto started = brush.generate_in_background(ctx, foliage, restore_erased);
                 if(!started.problem.empty())
                 {
                     return {.text = started.problem, .is_error = true};
                 }
                 return {.text = started.is_growing ? std::string(R"({"ok":true,"started":true})")
                                                    : fmt::format(R"({{"ok":true,"placed":{}}})", started.placed),
                         .is_error = false};
             }
             const size_t placed =
                 restore_erased ? brush.restore_erased(ctx, foliage, &error) : brush.generate(ctx, foliage, &error);
             if(!error.empty())
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = fmt::format(R"({{"ok":true,"placed":{}}})", placed), .is_error = false};
         },
         .mutates_scene = true,
         .writes_project_files = true});

    registry.add(
        {.name = "foliage_erase",
         .description =
             "Remove plants of a Foliage component, as the Scene view's foliage tool's Erase does: every plant within "
             "radius of each point (types limits it to those palette entries; ids removes those plants exactly). In "
             "edit mode the plants leave the store: one undo step. While playing, the plants are hidden in the "
             "running game until play stops, as a felled tree is: the result says temporary, and edit_undo shows them "
             "again until then. Returns how many plants were removed or hidden.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"points":{"type":"array","maxItems":1024,"items":{"type":"array","items":{"type":"number"},"minItems":2,"maxItems":3},"description":"World [x, z] or [x, y, z]"},"radius":{"type":"number","exclusiveMinimum":0,"description":"Metres, default 8"},"types":{"type":"array","items":{"type":"integer","minimum":0},"description":"Palette indices to remove; every type when omitted"},"ids":{"type":"array","items":{"type":"integer","minimum":1},"description":"Instance ids to remove (foliage_query lists them)"}},"required":["entity_id"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             scene* scn = nullptr;
             bool is_temporary = false;
             if(!require_live_scene(ctx, scn, is_temporary, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto foliage = resolve_foliage(*scn, args, error);
             if(!foliage)
             {
                 return {.text = error, .is_error = true};
             }
             auto& component = foliage.get<foliage_component>();
             foliage_brush_settings brush;
             brush.mode = foliage_brush_mode::erase;
             double value = 0.0;
             if(read_double(args, "radius", value))
             {
                 brush.radius = float(std::max(value, 0.01));
             }
             brush.types.clear();
             if(!read_foliage_types(args, component, brush.types, error))
             {
                 return {.text = error, .is_error = true};
             }
             brush.erase_chosen_only = !brush.types.empty();
             std::vector<math::vec3> points;
             if(!read_foliage_points(*scn->registry, args, points, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::vector<uint32_t> ids;
             simdjson::dom::array id_list;
             if(!args["ids"].get(id_list))
             {
                 for(auto value_id : id_list)
                 {
                     int64_t id = 0;
                     if(!value_id.get(id) && id > 0)
                     {
                         ids.push_back(uint32_t(id));
                     }
                 }
             }
             if(points.empty() && ids.empty())
             {
                 return {.text = "Give points to erase around, or ids of plants to remove.", .is_error = true};
             }
             // The plants each point reaches across x and z, as the brush's erase does: hidden while playing, removed
             // from the store in edit mode.
             std::vector<uint32_t> targets = ids;
             for(const auto& point : points)
             {
                 for(const auto& item : foliage_brush_service::query(foliage, point, brush.radius, size_t(-1), foliage_query_shape::column))
                 {
                     const bool is_chosen = brush.types.empty() || std::find(brush.types.begin(), brush.types.end(), item.type) != brush.types.end();
                     if(is_chosen)
                     {
                         targets.push_back(item.id);
                     }
                 }
             }
             std::sort(targets.begin(), targets.end());
             targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
             auto& em = ctx.get_cached<editing_manager>();
             if(is_temporary)
             {
                 std::vector<uint32_t> hidden;
                 for(const auto id : targets)
                 {
                     if(component.get_hidden_instances().count(id) == 0)
                     {
                         hidden.push_back(id);
                     }
                 }
                 em.do_action(
                     "Foliage Hide",
                     [foliage, hidden]()
                     {
                         if(foliage && foliage.all_of<foliage_component>())
                         {
                             for(const auto id : hidden)
                             {
                                 foliage.get<foliage_component>().hide_instance(id);
                             }
                         }
                     },
                     [foliage, hidden]()
                     {
                         if(foliage && foliage.all_of<foliage_component>())
                         {
                             for(const auto id : hidden)
                             {
                                 foliage.get<foliage_component>().show_instance(id);
                             }
                         }
                     });
                 return {.text = fmt::format(R"({{"ok":true,"hidden":{}{}}})", hidden.size(), temporary_field(true)), .is_error = false};
             }
             size_t removed = 0;
             auto& brushes = ctx.get_cached<foliage_brush_service>();
             if(!points.empty())
             {
                 removed += brushes.stroke(ctx, foliage, brush, points);
             }
             if(!ids.empty())
             {
                 removed += brushes.erase_instances(ctx, foliage, ids);
             }
             const auto stats = foliage_brush_service::get_stats(ctx, foliage);
             return {.text = fmt::format(R"({{"ok":true,"removed":{},"instances":{}}})", removed, stats.instances), .is_error = false};
         },
         .mutates_scene = true,
         .writes_project_files = true});

    registry.add(
        {.name = "foliage_query",
         .description =
             "List the stored plants of a Foliage component within radius metres of a world center (every plant "
             "without a radius), the limit nearest first (default 100, at most 5000), hidden and thinned ones "
             "included: each one's id, palette type, world position, up axis, yaw in degrees and scale. shape column "
             "measures the radius across x and z only, at any height. Read only.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"center":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"radius":{"type":"number","minimum":0},"limit":{"type":"integer","minimum":1,"maximum":5000},"shape":{"type":"string","enum":["sphere","column"],"description":"Default sphere"}},"required":["entity_id"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             scene* scn = nullptr;
             if(!require_active_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto foliage = resolve_foliage(*scn, args, error);
             if(!foliage)
             {
                 return {.text = error, .is_error = true};
             }
             math::vec3 center(0.0f);
             simdjson::dom::array center_list;
             if(!args["center"].get(center_list))
             {
                 int axis = 0;
                 for(auto coordinate : center_list)
                 {
                     float number = 0.0f;
                     if(parse_number(coordinate, number, error) && axis < 3)
                     {
                         center[axis] = number;
                     }
                     ++axis;
                 }
             }
             double radius = -1.0;
             read_double(args, "radius", radius);
             const auto limit = size_t(std::clamp(read_int64_or(args, "limit", 100), int64_t{1}, k_foliage_query_limit));
             std::string shape_name;
             read_string(args, "shape", shape_name);
             const auto shape = shape_name == "column" ? foliage_query_shape::column : foliage_query_shape::sphere;
             const auto items = foliage_brush_service::query(foliage, center, float(radius), limit, shape);
             std::string text = R"({"instances":[)";
             for(size_t i = 0; i < items.size(); ++i)
             {
                 text += (i == 0 ? "" : ",") + foliage_instance_json(items[i]);
             }
             text += fmt::format(R"(],"count":{}}})", items.size());
             return {.text = text, .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "foliage_stats",
         .description =
             "What a Foliage component holds and costs: its instances, the cells they are stored in and the cell "
             "size, the count of each palette type with the type's asset, the generated plants erased by hand (which "
             "foliage_generate leaves out), whether the generated plants are what the Generated rules grow now "
             "(generated_plants: current, out_of_date, or unknown before a Generate recorded it), whether a background "
             "Generate of it runs (generating) and why the last one placed nothing (generate_problem), the bytes its "
             "instances take on the GPU and how many cells have been uploaded (an edit uploads only the cells it "
             "touched). The views' drawn plants and draws are in stats_get (each view's foliage). Read only.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"}},"required":["entity_id"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             scene* scn = nullptr;
             if(!require_active_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             const auto foliage = resolve_foliage(*scn, args, error);
             if(!foliage)
             {
                 return {.text = error, .is_error = true};
             }
             const auto& component = foliage.get<foliage_component>();
             const auto stats = foliage_brush_service::get_stats(ctx, foliage);
             std::string types;
             for(size_t t = 0; t < stats.per_type.size(); ++t)
             {
                 const std::string key = t < component.get_types().size() ? component.get_types()[t].id() : std::string{};
                 types += fmt::format(R"({}{{"index":{},"type":"{}","instances":{}}})", t == 0 ? "" : ",", t, json_escape(key), stats.per_type[t]);
             }
             const auto generated = foliage_brush_service::get_generated_state(foliage, true);
             const char* generated_name = generated == foliage_generated_state::current ? "current"
                                          : generated == foliage_generated_state::stale ? "out_of_date"
                                                                                        : "unknown";
             const auto& brushes = ctx.get_cached<foliage_brush_service>();
             const bool generating = brushes.is_generating(foliage);
             const auto problem = brushes.get_generate_problem(foliage);
             return {.text = fmt::format(R"({{"instances":{},"cells":{},"used_cells":{},"cell_size":{},"erased_generated":{},"generated_plants":"{}","generating":{},"generate_problem":"{}","gpu_bytes":{},"uploaded_cells":{},"store":"{}","types":[{}]}})",
                                         stats.instances,
                                         stats.cells,
                                         stats.used_cells,
                                         stats.cell_size,
                                         stats.erased_generated,
                                         generated_name,
                                         generating ? "true" : "false",
                                         json_escape(problem),
                                         stats.gpu_bytes,
                                         stats.uploaded_cells,
                                         json_escape(component.get_store().id()),
                                         types),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "foliage_convert",
         .description =
             "Convert model entities into Foliage instances, as the Hierarchy's Convert to Foliage does: each model "
             "becomes an instance at its world place, turn and (averaged) scale, one Foliage Type per mesh is found in "
             "the palette or made beside the mesh (with the model's materials and Cull Screen Size), and the entities "
             "are deleted. foliage_entity_id names the Foliage component that takes them; without it the scene's "
             "first one does, or a new Foliage entity. One undo step (two with a new Foliage entity). Edit mode only.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_ids":{"type":"array","minItems":1,"items":{"type":"string"},"description":"Entities with a Model component"},"foliage_entity_id":{"type":"string","description":"The entity with the Foliage component that takes them"}},"required":["entity_ids"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             scene* scn = nullptr;
             if(!require_edit_scene(ctx, scn, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::vector<std::string> ids;
             if(!read_string_array(args, "entity_ids", ids, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::vector<entt::handle> entities;
             for(size_t i = 0; i < ids.size(); ++i)
             {
                 auto entity = resolve_entity(*scn, ids[i], error);
                 if(!entity)
                 {
                     return {.text = make_batch_item_error(i, error, "Nothing changed."), .is_error = true};
                 }
                 entities.push_back(entity);
             }
             entt::handle foliage;
             std::string foliage_id;
             if(read_string(args, "foliage_entity_id", foliage_id) && !foliage_id.empty())
             {
                 foliage = resolve_entity(*scn, foliage_id, error);
                 if(!foliage || !foliage.all_of<foliage_component>())
                 {
                     return {.text = error.empty() ? "foliage_entity_id names no entity with a Foliage component." : error, .is_error = true};
                 }
             }
             const auto result = ctx.get_cached<foliage_brush_service>().convert_entities(ctx, foliage, entities, &error);
             if(!result)
             {
                 return {.text = error, .is_error = true};
             }
             const auto stats = foliage_brush_service::get_stats(ctx, result);
             return {.text = fmt::format(R"({{"ok":true,"foliage_entity_id":"{}","instances":{},"types":{}}})",
                                         entity_id_string(result),
                                         stats.instances,
                                         result.get<foliage_component>().get_types().size()),
                     .is_error = false};
         },
         .mutates_scene = true,
         .writes_project_files = true});

    registry.add(
        {.name = "foliage_bake_impostor",
         .description =
             "Queue Foliage Types of the project for an impostor bake, as the type inspector's Bake Impostor button "
             "does: each type is saved with Impostor on, then the editor draws its mesh from every frame over the next "
             "frames and writes its three atlases beside it. Every key is checked before any type changes. Returns at "
             "once with the types still queued or baking; call it again without types to read that list, empty once "
             "every bake is written.",
         .input_schema_json =
             R"json({"type":"object","properties":{"types":{"type":"array","items":{"type":"string"},"description":"Foliage Type asset keys, as app:/data/Trees/fir.foliage"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             std::vector<std::string> keys;
             if(!read_string_array(args, "types", keys, error, false))
             {
                 return {.text = error, .is_error = true};
             }
             auto& am = ctx.get_cached<asset_manager>();
             auto& baker = ctx.get_cached<foliage_impostor_baker>();
             std::vector<asset_handle<foliage_type>> types;
             for(const auto& key : keys)
             {
                 if(!asset_actions::is_project_asset(key))
                 {
                     return {.text = "Only Foliage Types of the project are baked: " + key + " is not one.", .is_error = true};
                 }
                 auto handle = am.get_asset<foliage_type>(key);
                 auto type = handle.get();
                 if(!type || asset_handle<foliage_type>::is_empty(type))
                 {
                     return {.text = "No Foliage Type at " + key + ".", .is_error = true};
                 }
                 types.push_back(handle);
             }
             for(const auto& handle : types)
             {
                 handle.get()->use_impostor = true;
                 if(!asset_actions::save_foliage_type(ctx, handle))
                 {
                     return {.text = "The Foliage Type " + handle.id() + " could not be saved.", .is_error = true};
                 }
                 // Baked again even when its bake is current, as the button does.
                 baker.request(handle);
             }
             std::string pending;
             for(const auto& key : baker.get_pending())
             {
                 pending += fmt::format(R"({}"{}")", pending.empty() ? "" : ",", json_escape(key));
             }
             return {.text = fmt::format(R"({{"ok":true,"queued":{},"pending":[{}]}})", keys.size(), pending), .is_error = false};
         },
         .mutates_scene = false,
         .writes_project_files = true});
}

} // namespace unravel::mcp
