#include "mcp_protocol.h"
#include "mcp_tools_common.h"
#include "mcp_viewport_utils.h"

#include <editor/assets/asset_actions.h>
#include <editor/editing/editing_manager.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/foliage/foliage_impostor_baker.h>
#include <editor/hub/panels/scene_panel/foliage_tool.h>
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

/// Selects plant @p id of @p foliage (0 for none), and the entity with it when the Scene view's foliage tool shows
/// another: a click on a plant there finds its entity selected already, and adds no undo step for it. False, with
/// @p error, when the entity could not be selected: then no plant is.
auto select_foliage_plant(rtti::context& ctx, entt::handle foliage, uint32_t id, std::string& error) -> bool
{
    const bool selects_entity = id != 0 && foliage_tool::find_foliage(ctx.get_cached<editing_manager>()) != foliage;
    if(selects_entity && (!foliage.all_of<id_component>() ||
                          !editor_actions::set_selection(ctx, {hpp::to_string(foliage.get<id_component>().id)}, false, &error)))
    {
        if(error.empty())
        {
            error = "The entity with the Foliage component could not be selected.";
        }
        return false;
    }
    ctx.get_cached<foliage_brush_service>().select_plant(foliage, id);
    return true;
}

/// Reads a call's origin and direction (not zero) into @p origin and @p direction; false when either is missing or no
/// [x, y, z].
auto read_foliage_ray(const simdjson::dom::object& args, math::vec3& origin, math::vec3& direction) -> bool
{
    simdjson::dom::array origin_list;
    simdjson::dom::array direction_list;
    const bool has_origin = !args["origin"].get(origin_list) && read_foliage_vec3(origin_list, origin);
    const bool has_direction = !args["direction"].get(direction_list) && read_foliage_vec3(direction_list, direction);
    return has_origin && has_direction && math::length(direction) > 1e-6f;
}

/// Whether @p requested (an edit's values, its up axis made unit length) prints as @p plant does in
/// foliage_instance_json: a plant read and sent back as it was read changes nothing, and any change it can show is made.
auto is_printed_alike(const foliage_world_instance& plant, const foliage_world_instance& requested) -> bool
{
    const auto alike = [](float a, float b, float places)
    {
        return std::round(a * places) == std::round(b * places);
    };
    const auto alike_vec = [&alike](const math::vec3& a, const math::vec3& b, float places)
    {
        return alike(a.x, b.x, places) && alike(a.y, b.y, places) && alike(a.z, b.z, places);
    };
    // A turn and the same turn a full circle on are one.
    const auto hundredths = [](float radians)
    {
        const float degrees = math::degrees(radians);
        return std::round((degrees - 360.0f * std::floor(degrees / 360.0f)) * 100.0f);
    };
    const float yaw = std::abs(hundredths(plant.yaw) - hundredths(requested.yaw));
    return alike_vec(plant.position, requested.position, 1000.0f) && alike_vec(plant.up, requested.up, 10000.0f) &&
           (yaw == 0.0f || yaw == 36000.0f) && alike(plant.scale, requested.scale, 10000.0f);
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
             "terrain under the brush, up to each type's Density times density and keeping each type's Min Spacing "
             "(above a density of 1, divided by its square root), turned, scaled and leaned as the type's placement "
             "settings say. With instances, those plants exactly: "
             "type, world position, scale, and yaw_degrees with an optional up axis or a transform's rotation_euler. The first paint makes the component's store "
             "in app:/data/Foliage. One undo step. Edit mode only. Returns how many plants were placed and the ids of "
             "the instances given.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"points":{"type":"array","maxItems":1024,"items":{"type":"array","items":{"type":"number"},"minItems":2,"maxItems":3},"description":"Brush dabs: world [x, z] on the ground, or [x, y, z]"},"radius":{"type":"number","exclusiveMinimum":0,"description":"Brush radius in metres, default 8"},"density":{"type":"number","minimum":0,"maximum":10,"description":"Share of each type's Density, 0 to 10, default 1"},"types":{"type":"array","items":{"type":"integer","minimum":0},"description":"Palette indices to paint, default [0]"},"instances":{"type":"array","maxItems":20000,"items":{"type":"object","properties":{"type":{"type":"integer","minimum":0},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"yaw_degrees":{"type":"number"},"rotation_euler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Degrees, as a transform's rotation_euler; replaces yaw_degrees and up"},"scale":{"type":"number","exclusiveMinimum":0},"up":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},"required":["type","position"]},"description":"Exact plants in world space"}},"required":["entity_id"]})json",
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
                 brush.density = float(std::clamp(value, 0.0, double(FOLIAGE_BRUSH_MAX_DENSITY)));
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
             "foliage_erase) stay out and those moved by hand (foliage_edit_plant) stay where they were put, unless "
             "restore_erased grows them again where the rules place them (the component's Restore Erased Plants "
             "button). The palette and the plants are one undo step. Edit mode only. Refuses rules that would place "
             "more than 2 million plants. Returns how many plants the rules placed. With background, the plants grow "
             "on a worker thread as the Generate button grows them, and the call returns at once (started): they go "
             "into the store a few frames later, and foliage_stats says generating until then (an entity without an "
             "id generates at once and returns placed).",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"restore_erased":{"type":"boolean","description":"Grow the generated plants erased or moved by hand again where the rules place them; default false"},"background":{"type":"boolean","description":"Grow the plants on a worker thread and return at once; default false"}},"required":["entity_id"]})json",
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
        {.name = "foliage_pick",
         .description =
             "Find the plant of a Foliage component a world ray meets first, as a click on it in the Scene view's "
             "foliage tool (Select) does: by the triangles of its type's mesh at full detail as it stands at rest (the "
             "wind's sway aside), among the plants the Scene view's camera draws at their distance and size (its "
             "frustum aside: a ray from elsewhere can meet a plant the camera does not look at), no farther than the nearest model, terrain or other Foliage component's plant "
             "the ray meets. With select, it also selects the plant found (foliage_select); a miss leaves the selection "
             "as it is. Returns its id and distance, or found false. Read only without select.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"origin":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"direction":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"select":{"type":"boolean","description":"Select the plant found; default false"}},"required":["entity_id","origin","direction"]})json",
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
             math::vec3 origin(0.0f);
             math::vec3 direction(0.0f);
             if(!read_foliage_ray(args, origin, direction))
             {
                 return {.text = "Pass origin and direction as [x, y, z], with a direction that is not zero.", .is_error = true};
             }
             const auto camera = resolve_scene_camera(ctx, error);
             if(!camera)
             {
                 return {.text = error, .is_error = true};
             }
             const auto hit = foliage_brush_service::pick_visible_plant(ctx,
                                                                        *scn,
                                                                        foliage,
                                                                        scene_ray{origin, math::normalize(direction)},
                                                                        camera.get<camera_component>());
             bool select = false;
             read_bool(args, "select", select);
             if(select && hit && !select_foliage_plant(ctx, foliage, hit->id, error))
             {
                 return {.text = error, .is_error = true};
             }
             if(!hit)
             {
                 return {.text = R"({"found":false})", .is_error = false};
             }
             return {.text = fmt::format(R"({{"found":true,"id":{},"distance":{:.3f}}})", hit->id, hit->distance), .is_error = false};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "foliage_select",
         .description =
             "Select one plant of a Foliage component, as a click on it in the Scene view's foliage tool (Select) "
             "does: the entity is selected too, the view outlines the plant and its gizmo moves, turns and scales it, "
             "Delete removes it, and the Inspector shows it. id 0 lets the selected plant go. foliage_query and "
             "foliage_pick find ids. Returns the selected plant.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"id":{"type":"integer","minimum":0,"description":"The plant's id; 0 for none"}},"required":["entity_id","id"]})json",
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
             const auto id = uint32_t(std::clamp<int64_t>(read_int64_or(args, "id", 0), 0, int64_t(UINT32_MAX)));
             const auto plant = ctx.get_cached<foliage_brush_service>().find_plant(foliage, id);
             if(id != 0 && !plant)
             {
                 return {.text = fmt::format("The component has no plant {}.", id), .is_error = true};
             }
             if(!select_foliage_plant(ctx, foliage, id, error))
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = plant ? fmt::format(R"({{"selected":{}}})", foliage_instance_json(*plant)) : std::string(R"({"selected":null})"),
                     .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "foliage_edit_plant",
         .description =
             "Move, turn or scale one plant of a Foliage component, as its gizmo in the Scene view does: position "
             "(world), yaw_degrees, up and scale (0.001 to 65504 times the component's own) as foliage_paint's "
             "instances take them; what is left out stays. One undo step; a call that changes nothing changes nothing. The plant keeps its id, and a "
             "generated one stays where it was put when the rules generate again (until restore_erased). Edit mode "
             "only. Returns the plant as it is now.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_id":{"type":"string","description":"The entity with the Foliage component"},"id":{"type":"integer","minimum":1},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"yaw_degrees":{"type":"number"},"up":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"scale":{"type":"number","exclusiveMinimum":0}},"required":["entity_id","id"]})json",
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
             auto& brushes = ctx.get_cached<foliage_brush_service>();
             const auto id = uint32_t(std::clamp<int64_t>(read_int64_or(args, "id", 0), 0, int64_t(UINT32_MAX)));
             auto plant = brushes.find_plant(foliage, id);
             if(!plant)
             {
                 return {.text = fmt::format("The component has no plant {}.", id), .is_error = true};
             }
             const auto before = *plant;
             simdjson::dom::array list;
             math::vec3 value(0.0f);
             if(!args["position"].get(list) && read_foliage_vec3(list, value))
             {
                 plant->position = value;
             }
             if(!args["up"].get(list) && read_foliage_vec3(list, value) && math::length(value) > 1e-6f)
             {
                 plant->up = math::normalize(value);
             }
             double number = 0.0;
             if(read_double(args, "yaw_degrees", number))
             {
                 plant->yaw = math::radians(float(number));
             }
             if(read_double(args, "scale", number))
             {
                 // The component keeps the scale over its own: the limits hold there.
                 const double world_scale = double(get_foliage_world_max_scale(get_foliage_component_world(foliage.get<foliage_component>())));
                 const double lowest = double(FOLIAGE_MIN_SCALE) * world_scale;
                 const double highest = double(FOLIAGE_MAX_SCALE) * world_scale;
                 if(!(number >= lowest && number <= highest))
                 {
                     return {.text = fmt::format("Pass a scale of at least {:.4g} and at most {:.6g}: the scales a plant of this "
                                                 "component takes.",
                                                 lowest,
                                                 highest),
                             .is_error = true};
                 }
                 plant->scale = float(number);
             }
             // Nothing to change: a generated plant is not recorded as moved, and no undo step is added.
             if(is_printed_alike(before, *plant))
             {
                 return {.text = foliage_instance_json(before), .is_error = false};
             }
             if(!brushes.begin_plant_edit(ctx, foliage, &error))
             {
                 return {.text = error, .is_error = true};
             }
             const bool is_moved = brushes.move_plant(ctx, foliage, id, *plant, &error);
             brushes.end_stroke(ctx);
             const auto moved = is_moved ? brushes.find_plant(foliage, id) : hpp::nullopt;
             if(!moved)
             {
                 return {.text = error.empty() ? std::string("The plant could not be moved there.") : error, .is_error = true};
             }
             return {.text = foliage_instance_json(*moved), .is_error = false};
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
             "size, the count of each palette type with the type's asset, the generated plants erased or moved by hand "
             "(which foliage_generate leaves out or where they were put), whether the generated plants are what the Generated rules grow now "
             "(generated_plants: current, out_of_date, or unknown before a Generate recorded it), whether a background "
             "Generate of it runs (generating) and why the last one placed nothing (generate_problem), the id of its "
             "plant selected in the Scene view (selected_plant, 0 for none), the bytes its "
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
             const uint32_t selected = brushes.get_selected_plant(foliage);
             const auto problem = brushes.get_generate_problem(foliage);
             return {.text = fmt::format(R"({{"instances":{},"cells":{},"used_cells":{},"cell_size":{},"erased_generated":{},"generated_plants":"{}","generating":{},"generate_problem":"{}","selected_plant":{},"gpu_bytes":{},"uploaded_cells":{},"store":"{}","types":[{}]}})",
                                         stats.instances,
                                         stats.cells,
                                         stats.used_cells,
                                         stats.cell_size,
                                         stats.erased_generated,
                                         generated_name,
                                         generating ? "true" : "false",
                                         json_escape(problem),
                                         selected,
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
             "becomes an instance at its world place, turn and (averaged) scale, one Foliage Type per mesh, materials "
             "and LOD Screen Sizes is found in the palette or made beside the mesh (with the model's Cull Screen "
             "Size), and the entities are deleted. foliage_entity_id names the Foliage component that takes them; "
             "without it the scene's first one does, or a new Foliage entity. "
             "One undo step (two with a new Foliage entity). Edit mode only.",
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
