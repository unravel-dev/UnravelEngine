#include "mcp_async.h"
#include "mcp_input_utils.h"
#include "mcp_project_paths.h"
#include "mcp_tools_common.h"
#include "mcp_viewport_utils.h"

#include <editor/hub/panels/visualization_modes.h>
#include <editor/system/mcp_manager.h>
#include <editor/system/project_manager.h>

#include <editor/editing/editing_manager.h>
#include <editor/navigation/nav_overlay.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/profiler/profile_summary.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/debug_draw_list.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/gi/mesh_sdf_baker.h>
#include <engine/rendering/gi/surface_cache_system.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/rendering/render_feature_support.h>
#include <engine/settings/settings.h>
#include <seq/seq.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace unravel::mcp
{
namespace
{
/// The name of the agent type whose mesh the navigation overlay draws, as the project's Navigation settings list it.
auto get_overlay_agent_type_name(rtti::context& ctx, uint32_t index) -> std::string
{
    const auto& agent_types = ctx.get<settings>().navigation.agent_types;
    return index < agent_types.size() ? agent_types[index].name : nav_agent_type{}.name;
}


auto debug_view_name_for_value(int value) -> const char*
{
    const auto* entry = find_visualization_mode(value);
    return entry != nullptr ? entry->name : "unknown";
}

/// Flat id list for error messages. Grouped output with descriptions and legends comes from
/// viewport_list_debug_views instead - this stays short enough to read in a failure.
auto list_debug_view_names() -> std::string
{
    std::string names;
    for(const auto& entry : get_visualization_modes())
    {
        if(!names.empty())
        {
            names += ", ";
        }
        names += entry.name;
    }
    return names;
}

auto debug_view_mode_json(const visualization_mode_entry& entry, bool include_legend) -> std::string
{
    std::string json = fmt::format(R"({{"id":{},"name":{},"label":{},"description":{})",
                                   static_cast<int>(entry.mode),
                                   make_json_string(entry.name),
                                   make_json_string(entry.label),
                                   make_json_string(entry.description));
    if(include_legend && !entry.legend.empty())
    {
        json += R"(,"legend":[)";
        bool first = true;
        for(const auto& swatch : entry.legend)
        {
            if(!first)
            {
                json += ",";
            }
            first = false;
            // Colors are the literal values the debug shader writes, so an agent reading a
            // capture can match a pixel against them without opening the shader.
            json += fmt::format(R"({{"color":[{:.3g},{:.3g},{:.3g}],"meaning":{}}})",
                                swatch.color[0],
                                swatch.color[1],
                                swatch.color[2],
                                make_json_string(swatch.meaning));
        }
        json += "]";
    }
    json += "}";
    return json;
}

/// The listing's schema, with the group ids taken from the visualization table itself.
auto debug_view_list_schema() -> std::string
{
    std::vector<std::string> groups;
    for(const auto& group : get_visualization_groups())
    {
        groups.emplace_back(group.name);
    }
    return fmt::format(
        R"({{"type":"object","properties":{{"group":{{"type":"string","enum":{},"description":"Restrict the listing to one group"}},"include_legend":{{"type":"boolean","description":"Include per-mode color legends; default true"}}}}}})",
        strings_to_json_array(groups));
}

auto resolve_scene_obuffer(rtti::context& ctx) -> gfx::frame_buffer::ptr
{
    return ctx.get_cached<hub>().get_panels().get_scene_panel().get_output();
}

/// The game's screen as the Game panel shows it: every camera that draws to it, and the screen-space UI.
auto resolve_game_obuffer(rtti::context& ctx) -> gfx::frame_buffer::ptr
{
    return ctx.get_cached<hub>().get_panels().get_game_panel().get_output();
}

auto camera_to_json(entt::handle camera) -> std::string
{
    auto& tc = camera.get<transform_component>();
    auto& cc = camera.get<camera_component>();
    return fmt::format(
        R"({{"position":{},"rotation_euler":{},"forward":{},"up":{},"fov":{:.6g},"ortho_size":{:.6g}}})",
        position_to_json(tc.get_position_global()),
        vec3_to_json(tc.get_rotation_euler_global()),
        vec3_to_json(tc.get_z_axis_global()),
        vec3_to_json(tc.get_y_axis_global()),
        cc.get_fov(),
        cc.get_ortho_size());
}

auto read_duration(const simdjson::dom::object& args, float default_duration = 0.4f) -> float
{
    double duration = default_duration;
    (void)args["duration"].get(duration);
    if(duration < 0.0)
    {
        duration = 0.0;
    }
    if(duration > 10.0)
    {
        duration = 10.0;
    }
    return static_cast<float>(duration);
}

/// Frames the editor runs after a game render size change before a capture: the panel applies the
/// size in its frame update, which runs whether or not its tab is shown.
constexpr uint64_t RESIZE_APPLY_FRAMES = 2;
constexpr int64_t MAX_RENDER_SIZE = 8192;

/// Sets the Game panel's forced render size on the main thread; returns the size it replaced.
auto exchange_game_render_size(mcp_manager& mcp, rtti::context& ctx, std::pair<uint32_t, uint32_t> size)
    -> hpp::optional<std::pair<uint32_t, uint32_t>>
{
    return mcp.invoke_on_main(
        [&ctx, size]() -> std::pair<uint32_t, uint32_t>
        {
            auto& panel = ctx.get_cached<hub>().get_panels().get_game_panel();
            const auto previous = panel.get_forced_render_size();
            panel.set_forced_render_size(size.first, size.second);
            return previous;
        });
}

/// Most pixels one sized capture renders: a PNG of more comes back as hundreds of megabytes of text.
constexpr uint64_t k_max_capture_pixels = 4096ull * 4096ull;

/// Puts the game view's size back when it leaves scope, however the capture ended (a throw included), through
/// post_on_main: it happens even when the main thread is late.
struct game_size_restore
{
    mcp_manager& mcp;
    rtti::context& ctx;
    std::pair<uint32_t, uint32_t> size;

    game_size_restore(mcp_manager& manager, rtti::context& context, std::pair<uint32_t, uint32_t> previous)
        : mcp(manager), ctx(context), size(previous)
    {
    }
    game_size_restore(const game_size_restore&) = delete;
    auto operator=(const game_size_restore&) -> game_size_restore& = delete;
    ~game_size_restore()
    {
        mcp.post_on_main(
            [context = &ctx, previous = size]()
            {
                context->get_cached<hub>().get_panels().get_game_panel().set_forced_render_size(previous.first,
                                                                                               previous.second);
            });
    }
};

/// Reads "width" and "height" (0..MAX_RENDER_SIZE). With @p required false, both may be left out.
auto read_render_size(const simdjson::dom::object& args, bool required, uint32_t& width, uint32_t& height, std::string& error)
    -> bool
{
    int64_t w = 0;
    int64_t h = 0;
    const bool has_width = args["width"].get(w) == simdjson::SUCCESS;
    const bool has_height = args["height"].get(h) == simdjson::SUCCESS;
    if(!required && !has_width && !has_height)
    {
        width = 0;
        height = 0;
        return true;
    }
    if(!has_width || !has_height || w < 0 || h < 0 || w > MAX_RENDER_SIZE || h > MAX_RENDER_SIZE)
    {
        error = fmt::format("width and height must both be integers in 0..{}", MAX_RENDER_SIZE);
        return false;
    }
    // 0 x 0 follows the panel; one side zero is no size a panel can render.
    if((w == 0) != (h == 0))
    {
        error = "width and height are both 0 (follow the panel) or both above 0";
        return false;
    }
    width = uint32_t(w);
    height = uint32_t(h);
    return true;
}

/// Longest settle a capture can ask for.
constexpr int64_t k_max_settle_frames = 120;

/// The capture arguments both panels share: settle_frames and scale.
auto read_capture_options(const simdjson::dom::object& args) -> capture_options
{
    capture_options options{};
    options.settle_frames = static_cast<uint32_t>(std::clamp<int64_t>(read_int64_or(args, "settle_frames", 0), 0, k_max_settle_frames));
    double scale = 1.0;
    if(!args["scale"].get(scale))
    {
        options.scale = scale;
    }
    return options;
}

/// The camera path viewport_measure_temporal moves the Scene camera along.
struct motion_spec
{
    std::string type;
    math::vec3 from_position{};
    math::vec3 from_target{};
    math::vec3 to_position{};
    math::vec3 to_target{};
    math::vec3 position{};
    math::vec3 forward{0.0f, 0.0f, 1.0f};
    math::vec3 center{};
    float radius = 4.0f;
    float height = 2.0f;
    float start_degrees = 0.0f;
    float degrees = 30.0f;
};

/// Puts the Scene camera at point @p u (0..1) of @p motion.
void apply_motion_pose(rtti::context& ctx, const motion_spec& motion, float u)
{
    std::string error;
    auto camera = resolve_scene_camera(ctx, error);
    if(!camera)
    {
        return;
    }
    constexpr float degrees_to_radians = 0.017453292f;
    math::vec3 position{};
    math::vec3 target{};
    if(motion.type == "path")
    {
        position = motion.from_position + (motion.to_position - motion.from_position) * u;
        target = motion.from_target + (motion.to_target - motion.from_target) * u;
    }
    else if(motion.type == "yaw")
    {
        const float angle = (motion.start_degrees + motion.degrees * u) * degrees_to_radians;
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const math::vec3 direction(c * motion.forward.x + s * motion.forward.z,
                                   motion.forward.y,
                                   -s * motion.forward.x + c * motion.forward.z);
        position = motion.position;
        target = motion.position + direction * 10.0f;
    }
    else
    {
        const float angle = (motion.start_degrees + motion.degrees * u) * degrees_to_radians;
        position = motion.center + math::vec3(std::cos(angle) * motion.radius, motion.height, std::sin(angle) * motion.radius);
        target = motion.center;
    }
    resolve_scene_panel(ctx).stop_camera_motion();
    auto& tc = camera.get<transform_component>();
    tc.set_position_global(position);
    tc.look_at(target);
}

/// The Scene panel camera's pipeline, or nullptr.
auto get_scene_pipeline(rtti::context& ctx) -> rendering::pipeline*
{
    auto camera_ent = resolve_scene_panel(ctx).get_camera();
    if(!camera_ent || !camera_ent.all_of<camera_component>())
    {
        return nullptr;
    }
    return camera_ent.get<camera_component>().get_pipeline_data().get_pipeline().get();
}

/// One viewport_measure_temporal run, shared with the per-frame handler that outlives the call when the main
/// thread is late: everything it reads is held here.
struct probe_session
{
    /// Renewed each frame: a hidden Scene tab renders only while held, and the probe counts rendered frames.
    static constexpr uint32_t hold_frames = 8;

    rtti::context* ctx{};
    motion_spec motion;
    bool has_motion{};
    uint32_t motion_frames{1};
    hpp::optional<math::vec3> start_position;
    hpp::optional<math::quat> start_rotation;
    decltype(events::on_frame_begin)::slot_key frame_slot{};

    /// Keeps the Scene panel rendering and, with a motion, gives the frame about to render its pose: frame k of the
    /// measurement sits at k / (motion_frames - 1) of the path, then holds the end.
    void on_frame_begin()
    {
        auto* pipeline = get_scene_pipeline(*ctx);
        if(pipeline == nullptr)
        {
            return;
        }
        resolve_scene_panel(*ctx).hold_visible_force(hold_frames);
        const auto& probe = pipeline->get_temporal_probe();
        if(has_motion && probe.is_busy() && probe.get_frames_done() < probe.get_frames_requested())
        {
            const float steps = float(std::max<uint32_t>(motion_frames, 2u) - 1u);
            apply_motion_pose(*ctx, motion, std::min(float(probe.get_frames_done()) / steps, 1.0f));
        }
    }

    /// Main thread: stops following frames, stops an unfinished measurement and puts the camera back.
    void finish(bool is_complete)
    {
        ctx->get_cached<events>().on_frame_begin.disconnect(frame_slot);
        auto* pipeline = get_scene_pipeline(*ctx);
        if(pipeline != nullptr && !is_complete)
        {
            pipeline->cancel_temporal_probe();
        }
        std::string error;
        auto camera = start_position ? resolve_scene_camera(*ctx, error) : entt::handle{};
        if(camera)
        {
            auto& transform = camera.get<transform_component>();
            transform.set_position_global(*start_position);
            transform.set_rotation_global(*start_rotation);
        }
    }
};

/// What viewport_get_debug_draw keeps of the debug draw list.
struct debug_draw_query
{
    /// The entity whose scripts drew the shapes, or null for any.
    entt::entity owner{entt::null};
    bool has_near{};
    math::vec3 near_point{};
    float radius{10.0f};
    std::vector<std::string> kinds;
};

/// Distance from @p point to the segment @p a - @p b.
auto debug_draw_segment_distance(const math::vec3& point, const math::vec3& a, const math::vec3& b) -> float
{
    const math::vec3 ab = b - a;
    const float length2 = math::dot(ab, ab);
    const float t = length2 > 0.0f ? math::clamp(math::dot(point - a, ab) / length2, 0.0f, 1.0f) : 0.0f;
    return math::length(point - (a + ab * t));
}

/// Distance from @p point to where @p shape is drawn: its segment for lines, arrows and capsules, else its anchor.
auto debug_draw_shape_distance(const debug_shape& shape, const math::vec3& point) -> float
{
    switch(shape.kind)
    {
        case debug_shape_kind::line:
        case debug_shape_kind::arrow:
        case debug_shape_kind::wire_capsule:
            return debug_draw_segment_distance(point, shape.a, shape.b);
        default:
            return math::length(point - shape.a);
    }
}

auto debug_draw_matches(const debug_shape& shape, const debug_draw_query& query) -> bool
{
    if(query.owner != entt::null && shape.owner != query.owner)
    {
        return false;
    }
    if(query.has_near && debug_draw_shape_distance(shape, query.near_point) > query.radius)
    {
        return false;
    }
    if(!query.kinds.empty() &&
       std::find(query.kinds.begin(), query.kinds.end(), to_string(shape.kind)) == query.kinds.end())
    {
        return false;
    }
    return true;
}

auto debug_draw_rotation_json(const math::quat& rotation) -> std::string
{
    math::transform turned;
    turned.set_rotation(rotation);
    return vec3_to_json(turned.get_rotation_euler_degrees());
}

/// One shape as viewport_get_debug_draw returns it: the values its kind reads, its colour, who drew it and how long
/// it stays.
auto debug_draw_shape_json(const debug_draw_list& list, const debug_shape& shape, scene& scn) -> std::string
{
    std::string json = fmt::format(R"({{"kind":"{}","source":"{}")", to_string(shape.kind), to_string(shape.source));
    switch(shape.kind)
    {
        case debug_shape_kind::line:
        case debug_shape_kind::arrow:
            json += fmt::format(R"(,"from":{},"to":{})", position_to_json(shape.a), position_to_json(shape.b));
            break;
        case debug_shape_kind::wire_box:
            json += fmt::format(R"(,"center":{},"size":{},"rotation_euler":{})",
                                position_to_json(shape.a),
                                vec3_to_json(shape.b),
                                debug_draw_rotation_json(shape.rotation));
            break;
        case debug_shape_kind::wire_sphere:
            json += fmt::format(R"(,"center":{},"radius":{:.6g})", position_to_json(shape.a), shape.radius);
            break;
        case debug_shape_kind::wire_capsule:
            json += fmt::format(R"(,"a":{},"b":{},"radius":{:.6g})",
                                position_to_json(shape.a),
                                position_to_json(shape.b),
                                shape.radius);
            break;
        case debug_shape_kind::circle:
            json += fmt::format(R"(,"center":{},"normal":{},"radius":{:.6g})",
                                position_to_json(shape.a),
                                vec3_to_json(shape.b),
                                shape.radius);
            break;
        case debug_shape_kind::axes:
            json += fmt::format(R"(,"position":{},"rotation_euler":{},"size":{:.6g})",
                                position_to_json(shape.a),
                                debug_draw_rotation_json(shape.rotation),
                                shape.radius);
            break;
        case debug_shape_kind::label:
            json += fmt::format(R"(,"position":{},"text":{})", position_to_json(shape.a), make_json_string(shape.text));
            break;
    }
    if(shape.kind != debug_shape_kind::axes)
    {
        json += fmt::format(R"(,"color":{})", color_to_json(shape.color));
    }
    if(shape.kind != debug_shape_kind::label)
    {
        json += fmt::format(R"(,"depth_test":{})", bool_to_json(shape.depth_test));
    }
    const auto owner = shape.owner != entt::null ? scn.create_handle(shape.owner) : entt::handle{};
    json += fmt::format(R"(,"entity_id":{})", owner ? make_json_string(entity_id_string(owner)) : "null");
    const auto& script = list.get_script_type_name(shape.script_type);
    json += fmt::format(R"(,"script":{})", script.empty() ? "null" : make_json_string(script));
    const double seconds_left = list.get_seconds_left(shape);
    json += seconds_left < 0.0 ? R"(,"seconds_left":null})" : fmt::format(R"(,"seconds_left":{:.3g}}})", seconds_left);
    return json;
}

auto debug_draw_query_schema() -> const char*
{
    return R"({"type":"object","properties":{"view":{"type":"string","enum":["game","scene"]},"entity_id":{"type":"string"},"near":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"radius":{"type":"number","minimum":0},"kinds":{"type":"array","items":{"type":"string","enum":["line","arrow","wire_box","wire_sphere","wire_capsule","circle","axes","label"]}},"limit":{"type":"integer","minimum":1,"maximum":1000}}})";
}

} // namespace

void register_viewport_tools(mcp_tool_registry& registry)
{
    registry.add(
        {.name = "viewport_capture_scene",
         .description =
             "Capture the Scene panel's view as PNG, a frame rendered after the call, also while the Scene tab is "
             "hidden. settle_frames renders that many frames first, after a change temporal effects blend in; "
             "scale 0.5 saves tokens.",
         .input_schema_json =
             R"({"type":"object","properties":{"settle_frames":{"type":"integer","minimum":0,"maximum":120},"scale":{"type":"number","minimum":0.05,"maximum":1}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             auto options = read_capture_options(args);
             options.resolve_panel = [](rtti::context& ctx) -> panel_base&
             {
                 return resolve_scene_panel(ctx);
             };
             return capture_fbo_screenshot(mcp, ctx, resolve_scene_obuffer, "scene", options);
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "viewport_capture_game",
         .description =
             "Capture the Game panel (the game's screen: every camera that draws to it, in its Viewport Rect) as PNG, a frame rendered after the call, also while the "
             "Game tab is hidden. settle_frames renders that many frames first; scale 0.5 saves tokens. width + "
             "height render the game at exactly that size for this capture (e.g. 1280 x 720, for layouts at a "
             "known resolution, at most 4096 x 4096), then restore the previous size.",
         .input_schema_json =
             R"({"type":"object","properties":{"settle_frames":{"type":"integer","minimum":0,"maximum":120},"scale":{"type":"number","minimum":0.05,"maximum":1},"width":{"type":"integer","minimum":1,"maximum":8192},"height":{"type":"integer","minimum":1,"maximum":8192}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             auto options = read_capture_options(args);
             uint32_t width = 0;
             uint32_t height = 0;
             std::string error;
             if(!read_render_size(args, false, width, height, error))
             {
                 return {.text = error, .is_error = true};
             }
             options.resolve_panel = [](rtti::context& ctx) -> panel_base&
             {
                 return ctx.get_cached<hub>().get_panels().get_game_panel();
             };
             if(width == 0 || height == 0)
             {
                 return capture_fbo_screenshot(mcp, ctx, resolve_game_obuffer, "game", options);
             }
             if(uint64_t(width) * height > k_max_capture_pixels)
             {
                 return {.text = fmt::format("width x height may be at most {} pixels (4096 x 4096); scale shrinks the "
                                             "image after rendering",
                                             k_max_capture_pixels),
                         .is_error = true};
             }
             // One sized capture at a time: two interleaved would each restore the other's size.
             static std::mutex sized_capture_mutex;
             const std::lock_guard<std::mutex> lock(sized_capture_mutex);
             const auto previous_size = exchange_game_render_size(mcp, ctx, {width, height});
             if(!previous_size)
             {
                 return {.text = "Timed out setting the game view size on main thread", .is_error = true};
             }
             const game_size_restore restore{mcp, ctx, *previous_size};
             wait_input_frames(ctx, RESIZE_APPLY_FRAMES);
             return capture_fbo_screenshot(mcp, ctx, resolve_game_obuffer, "game", options);
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "viewport_capture_camera",
         .description =
             "Capture one camera's last image as PNG, a frame rendered after the call: a camera with a Target, what "
             "it rendered into its Render Texture (a minimap, a monitor), a Scene Light one unexposed with light "
             "above 1 clipped; a screen camera, its output. The game "
             "renders the scene while it captures, also with its tab hidden. A camera with Render Every 0 shows the "
             "image of its last render. settle_frames renders that many frames first; scale 0.5 saves tokens.",
         .input_schema_json =
             R"({"type":"object","properties":{"entity_id":{"type":"string"},"settle_frames":{"type":"integer","minimum":0,"maximum":120},"scale":{"type":"number","minimum":0.05,"maximum":1}},"required":["entity_id"]})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             std::string entity_id;
             if(!read_string(args, "entity_id", entity_id) || entity_id.empty())
             {
                 return {.text = "entity_id is required: the camera to capture", .is_error = true};
             }
             // The camera is checked on the main thread, where the scene lives.
             const auto checked = mcp.invoke_on_main(
                 [&ctx, &entity_id]() -> std::string
                 {
                     std::string error;
                     auto& scn = ctx.get_cached<ecs>().get_scene();
                     const auto entity = resolve_entity(scn, entity_id, error);
                     if(!entity)
                     {
                         return error;
                     }
                     return entity.all_of<camera_component>() ? std::string{} : "The entity has no Camera component: " + entity_id;
                 });
             if(!checked)
             {
                 return {.text = "Timed out finding the camera on the main thread", .is_error = true};
             }
             if(!checked->empty())
             {
                 return {.text = *checked, .is_error = true};
             }
             auto options = read_capture_options(args);
             // The Game view renders the game's cameras, those with a Target among them.
             options.resolve_panel = [](rtti::context& ctx) -> panel_base&
             {
                 return ctx.get_cached<hub>().get_panels().get_game_panel();
             };
             const auto resolve_camera_obuffer = [entity_id](rtti::context& ctx) -> gfx::frame_buffer::ptr
             {
                 std::string error;
                 const auto entity = resolve_entity(ctx.get_cached<ecs>().get_scene(), entity_id, error);
                 if(!entity || !entity.all_of<camera_component>())
                 {
                     return {};
                 }
                 const auto image = entity.get<camera_component>().get_output_texture();
                 if(!image)
                 {
                     return {};
                 }
                 auto frame_buffer = std::make_shared<gfx::frame_buffer>();
                 frame_buffer->populate({image});
                 return frame_buffer;
             };
             return capture_fbo_screenshot(mcp, ctx, resolve_camera_obuffer, "camera", options);
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "viewport_get_camera",
         .description =
             "Get Scene panel editor camera pose (position, rotation_euler, forward/up, fov, ortho_size).",
         .input_schema_json = empty_object_schema(),
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object&) -> tool_result
         {
             std::string error;
             auto camera = resolve_scene_camera(ctx, error);
             if(!camera)
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = camera_to_json(camera), .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "viewport_set_camera",
         .description =
             "Pose the Scene panel camera: position, then rotation_euler (degrees) or target - a world "
             "point to look at (up default world up; straight down works). relative:true moves position "
             "in the camera's own axes. Stops any camera coasting or focus animation first.",
         .input_schema_json =
             R"json({"type":"object","properties":{"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"rotation_euler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"target":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"up":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"relative":{"type":"boolean"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto camera = resolve_scene_camera(ctx, error);
             if(!camera)
             {
                 return {.text = error, .is_error = true};
             }
             math::vec3 position{};
             math::vec3 rotation{};
             math::vec3 target{};
             math::vec3 up{0.0f, 1.0f, 0.0f};
             const bool has_position = read_vec3(args, "position", position);
             const bool has_rotation = read_vec3(args, "rotation_euler", rotation);
             const bool has_target = read_vec3(args, "target", target);
             read_vec3(args, "up", up);
             if(!has_position && !has_rotation && !has_target)
             {
                 return {.text = "Provide position, rotation_euler or target", .is_error = true};
             }
             if(has_rotation && has_target)
             {
                 return {.text = "Pass rotation_euler or target, not both", .is_error = true};
             }
             bool relative = false;
             read_bool(args, "relative", relative);
             resolve_scene_panel(ctx).stop_camera_motion();
             auto& tc = camera.get<transform_component>();
             if(has_position)
             {
                 const auto world_delta = tc.get_x_axis_global() * position.x + tc.get_y_axis_global() * position.y +
                                          tc.get_z_axis_global() * position.z;
                 tc.set_position_global(relative ? tc.get_position_global() + world_delta : position);
             }
             if(has_rotation)
             {
                 tc.set_rotation_euler_global(rotation);
             }
             if(has_target)
             {
                 tc.look_at(target, up);
             }
             return {.text = camera_to_json(camera)};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "viewport_set_culling",
         .description =
             "Cull the Scene view for another camera than its own, to look at what that camera culls from anywhere else "
             "(the Scene toolbar's Cull With): it then draws only what that camera draws, with its levels of detail, "
             "layers and sun shadow cascades, and outlines that camera's view in orange. camera: own (the Scene "
             "camera, the default), game (whichever camera fills the Game view), entity (the Camera of entity_id) or "
             "frozen (the Scene camera where it is now; pass it again to freeze the view anew). Takes effect with the "
             "next frame, which stats_get then counts for that camera. It stays own while a prefab is edited. "
             "Not saved.",
         .input_schema_json =
             R"json({"type":"object","properties":{"camera":{"type":"string","enum":["own","game","entity","frozen"]},"entity_id":{"type":"string"}},"required":["camera"]})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string pick;
             std::string id;
             read_string(args, "camera", pick);
             const bool has_id = read_string(args, "entity_id", id);
             if(has_id != (pick == "entity"))
             {
                 return {.text = "Pass entity_id with camera \"entity\", and only with it", .is_error = true};
             }
             auto& culling = resolve_scene_panel(ctx).get_view_culling();
             if(has_id)
             {
                 scene* scn = nullptr;
                 std::string error;
                 if(!require_active_scene(ctx, scn, error))
                 {
                     return {.text = error, .is_error = true};
                 }
                 const auto entity = resolve_entity(*scn, id, error);
                 if(!entity)
                 {
                     return {.text = error, .is_error = true};
                 }
                 if(!entity.all_of<camera_component>())
                 {
                     return {.text = "The entity has no Camera component: " + id, .is_error = true};
                 }
                 culling.set_scene_camera(entity.get<id_component>().id);
             }
             else
             {
                 culling.set_source(pick == "game"     ? view_culling::source::game_camera
                                    : pick == "frozen" ? view_culling::source::frozen
                                                       : view_culling::source::own);
             }
             return {.text = fmt::format(R"({{"camera":"{}"}})", pick)};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "viewport_focus",
         .description =
             "Frame the Scene panel camera on entities (entity_ids), a sphere (center + radius) or a box "
             "(min + max), keeping its view direction - the editor's F focus. Entities without bounds count "
             "as a 2 m box at their position. Focusing what is already framed moves out to 3 times the distance, as "
             "pressing F twice does. duration in seconds (default 0.4, 0 is instant); viewport_get_camera after it "
             "ends reads the final pose.",
         .input_schema_json =
             R"json({"type":"object","properties":{"entity_ids":{"type":"array","minItems":1,"items":{"type":"string"}},"center":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"radius":{"type":"number","minimum":0},"min":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"max":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"duration":{"type":"number","minimum":0,"maximum":10}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto camera = resolve_scene_camera(ctx, error);
             if(!camera)
             {
                 return {.text = error, .is_error = true};
             }
             const float duration = read_duration(args, 0.4f);
             math::vec3 center{};
             math::vec3 min_corner{};
             math::vec3 max_corner{};
             double radius = 0.0;
             const bool has_entities = args["entity_ids"].error() == simdjson::SUCCESS;
             const bool has_box = read_vec3(args, "min", min_corner) && read_vec3(args, "max", max_corner);
             const bool has_sphere = read_vec3(args, "center", center) && !args["radius"].get(radius);
             if(int(has_entities) + int(has_box) + int(has_sphere) != 1)
             {
                 return {.text = "Pass exactly one of entity_ids, center + radius, or min + max", .is_error = true};
             }
             std::vector<entt::handle> entities;
             scene* scn = nullptr;
             if(has_entities && (!require_active_scene(ctx, scn, error) || !read_entity_ids(args, *scn, entities, error)))
             {
                 return {.text = error, .is_error = true};
             }
             resolve_scene_panel(ctx).stop_camera_motion();
             if(has_entities)
             {
                 defaults::focus_camera_on_entities(camera, hpp::span<const entt::handle>{entities}, duration);
             }
             else if(has_box)
             {
                 math::bbox box;
                 box.add_point(min_corner);
                 box.add_point(max_corner);
                 defaults::focus_camera_on_bounds(camera, box, duration);
             }
             else
             {
                 constexpr double k_min_radius = 0.001;
                 const math::bsphere sphere{center, static_cast<float>(std::max(radius, k_min_radius))};
                 defaults::focus_camera_on_bounds(camera, sphere, duration);
             }
             return {.text = fmt::format(R"({{"ok":true,"duration":{:.3g}}})", duration)};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "viewport_orbit_camera",
         .description =
             "Orbit the Scene panel camera around pivot as an Alt-drag does - by default around the point an "
             "Alt-drag orbits (the selection's depth ahead, or a default distance). yaw degrees turn about the world "
             "up (positive turns right), pitch degrees about the camera's right (positive tilts the view down); "
             "distance puts the camera that far from the pivot. Give at least one of them.",
         .input_schema_json =
             R"json({"type":"object","properties":{"yaw":{"type":"number","description":"Degrees about world up; positive turns right"},"pitch":{"type":"number","description":"Degrees about the camera's right; positive tilts down"},"pivot":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Default: the point an Alt-drag orbits"},"distance":{"type":"number","minimum":0.01,"description":"Distance from the pivot afterwards; default the current one"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string error;
             auto camera = resolve_scene_camera(ctx, error);
             if(!camera)
             {
                 return {.text = error, .is_error = true};
             }
             double yaw = 0.0;
             double pitch = 0.0;
             double distance = 0.0;
             const bool has_yaw = !args["yaw"].get(yaw);
             const bool has_pitch = !args["pitch"].get(pitch);
             const bool has_distance = !args["distance"].get(distance);
             if(!has_yaw && !has_pitch && !has_distance)
             {
                 return {.text = "Provide yaw, pitch and/or distance", .is_error = true};
             }
             auto& panel = resolve_scene_panel(ctx);
             panel.stop_camera_motion();
             math::vec3 pivot{};
             if(!read_vec3(args, "pivot", pivot))
             {
                 pivot = panel.get_orbit_pivot(ctx.get_cached<editing_manager>());
             }
             panel.orbit_camera_by_degrees(pivot,
                                           static_cast<float>(yaw),
                                           static_cast<float>(pitch),
                                           has_distance ? hpp::optional<float>(static_cast<float>(distance)) : std::nullopt);
             return {.text = fmt::format(R"({{"ok":true,"pivot":{},"camera":{}}})", position_to_json(pivot), camera_to_json(camera))};
         },
         .mutates_scene = false});

    registry.add(
        {.name = "viewport_reset_camera",
         .description = "Reset Scene panel camera to the default editor pose.",
         .input_schema_json = empty_object_schema(),
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object&) -> tool_result
         {
             auto& panel = resolve_scene_panel(ctx);
             panel.stop_camera_motion();
             panel.reset_camera(ctx);

             std::string error;
             auto camera = resolve_scene_camera(ctx, error);
             if(!camera)
             {
                 return {.text = error, .is_error = true};
             }
             return {.text = R"({"ok":true})", .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "viewport_set_render_size",
         .description = "Render a panel's camera at exactly width x height pixels and show it scaled into the panel; "
                        "0 x 0 follows the panel again. panel: scene (default; e.g. 1920 x 1080 for cost measurements "
                        "independent of the panel size; picking, gizmos and brushes follow the scaled image) "
                        "or game (the game, its UI layout and its input see exactly that resolution, in place of the "
                        "Game panel's resolution setting).",
         .input_schema_json = R"({"type":"object","properties":{"width":{"type":"integer","minimum":0,"maximum":8192},"height":{"type":"integer","minimum":0,"maximum":8192},"panel":{"type":"string","enum":["scene","game"]}},"required":["width","height"]})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             uint32_t width = 0;
             uint32_t height = 0;
             std::string error;
             if(!read_render_size(args, true, width, height, error))
             {
                 return {.text = error, .is_error = true};
             }
             std::string panel = "scene";
             read_string(args, "panel", panel);
             if(panel == "game")
             {
                 ctx.get_cached<hub>().get_panels().get_game_panel().set_forced_render_size(width, height);
             }
             else if(panel == "scene")
             {
                 resolve_scene_panel(ctx).set_forced_render_size(width, height);
             }
             else
             {
                 return {.text = "panel must be scene or game", .is_error = true};
             }
             return {.text = fmt::format(R"({{"ok":true,"panel":{},"width":{},"height":{}}})",
                                         make_json_string(panel),
                                         width,
                                         height),
                     .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "gi_set_visualize_overlays",
         .description = "Set the Scene panel's debug overlays: the world-space visualizations of the global "
                        "illumination, drawn over whichever debug view is active (the Overlays tab of the debug view "
                        "popover). Every field is optional and keeps its value when left out: card_placement (every "
                        "card's box, the face it captures from shaded), card_placement_distance (metres), "
                        "card_placement_index (-1 = every card), radiosity_probes, radiosity_probe_radius (metres), "
                        "radiosity_show_invalid, radiance_cache_probes, radiance_cache_radius_scale, "
                        "radiance_cache_clipmap (-1 = all), screen_probe_traces (the rays of the screen probe under "
                        "the mouse, else the view's centre), screen_probe_traces_freeze, reflection_traces (the "
                        "reflection ray of the pixel under the cursor), screen_probe_gather_debug (the probe counts as "
                        "text), radiance_cache_stats (the radiance cache's update counters as text), "
                        "screen_probe_placement (0 counts only, 1 uniform + adaptive, 2 adaptive, 3 normals), "
                        "card_generation_surfels, card_generation_cluster, card_generation_surfel_scale, "
                        "card_generation_max_surfel (-1 = all), card_placement_direction (-1 = all, 0-5 = -X +X -Y +Y "
                        "-Z +Z), cursor ([x, y] render pixels the visualizations use in place of the mouse's, negative "
                        "for the view's centre; \"mouse\" follows the mouse again). "
                        "Returns the settings in effect.",
         .input_schema_json =
             R"({"type":"object","properties":{"card_placement":{"type":"boolean"},"card_placement_distance":{"type":"number","exclusiveMinimum":0},"card_placement_index":{"type":"integer","minimum":-1},"radiosity_probes":{"type":"boolean"},"radiosity_probe_radius":{"type":"number","exclusiveMinimum":0},"radiosity_show_invalid":{"type":"boolean"},"radiance_cache_probes":{"type":"boolean"},"radiance_cache_radius_scale":{"type":"number","exclusiveMinimum":0},"radiance_cache_clipmap":{"type":"integer","minimum":-1},"screen_probe_traces":{"type":"boolean"},"screen_probe_traces_freeze":{"type":"boolean"},"reflection_traces":{"type":"boolean"},"screen_probe_gather_debug":{"type":"boolean"},"radiance_cache_stats":{"type":"boolean"},"screen_probe_placement":{"type":"integer","minimum":0,"maximum":3},"card_generation_surfels":{"type":"boolean"},"card_generation_cluster":{"type":"boolean"},"card_generation_surfel_scale":{"type":"number","exclusiveMinimum":0},"card_generation_max_surfel":{"type":"integer","minimum":-1},"card_placement_direction":{"type":"integer","minimum":-1,"maximum":5},"cursor":{"anyOf":[{"type":"array","items":{"type":"number"},"minItems":2,"maxItems":2},{"type":"string","enum":["mouse"]}],"description":"[x, y] or \"mouse\""}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& panel = resolve_scene_panel(ctx);
             auto settings = panel.get_gi_visualize();
             bool card_placement = settings.card_placement;
             if(args["card_placement"].get(card_placement) == simdjson::SUCCESS)
             {
                 settings.card_placement = card_placement;
             }
             double distance = 0.0;
             if(args["card_placement_distance"].get(distance) == simdjson::SUCCESS && distance > 0.0)
             {
                 settings.card_placement_distance = static_cast<float>(distance);
             }
             int64_t index = 0;
             if(args["card_placement_index"].get(index) == simdjson::SUCCESS)
             {
                 settings.card_placement_index = static_cast<int>(std::max<int64_t>(index, -1));
             }
             bool radiosity_probes = settings.radiosity_probes;
             if(args["radiosity_probes"].get(radiosity_probes) == simdjson::SUCCESS)
             {
                 settings.radiosity_probes = radiosity_probes;
             }
             double radius = 0.0;
             if(args["radiosity_probe_radius"].get(radius) == simdjson::SUCCESS && radius > 0.0)
             {
                 settings.radiosity_probe_radius = static_cast<float>(radius);
             }
             bool show_invalid = settings.radiosity_show_invalid;
             if(args["radiosity_show_invalid"].get(show_invalid) == simdjson::SUCCESS)
             {
                 settings.radiosity_show_invalid = show_invalid;
             }
             bool radiance_cache_probes = settings.radiance_cache_probes;
             if(args["radiance_cache_probes"].get(radiance_cache_probes) == simdjson::SUCCESS)
             {
                 settings.radiance_cache_probes = radiance_cache_probes;
             }
             double radius_scale = 0.0;
             if(args["radiance_cache_radius_scale"].get(radius_scale) == simdjson::SUCCESS && radius_scale > 0.0)
             {
                 settings.radiance_cache_radius_scale = static_cast<float>(radius_scale);
             }
             int64_t clipmap = 0;
             if(args["radiance_cache_clipmap"].get(clipmap) == simdjson::SUCCESS)
             {
                 settings.radiance_cache_clipmap = static_cast<int>(std::max<int64_t>(clipmap, -1));
             }
             bool screen_probe_traces = settings.screen_probe_traces;
             if(args["screen_probe_traces"].get(screen_probe_traces) == simdjson::SUCCESS)
             {
                 settings.screen_probe_traces = screen_probe_traces;
             }
             bool traces_freeze = settings.screen_probe_traces_freeze;
             if(args["screen_probe_traces_freeze"].get(traces_freeze) == simdjson::SUCCESS)
             {
                 settings.screen_probe_traces_freeze = traces_freeze;
             }
             bool reflection_traces = settings.reflection_traces;
             if(args["reflection_traces"].get(reflection_traces) == simdjson::SUCCESS)
             {
                 settings.reflection_traces = reflection_traces;
             }
             bool gather_debug = settings.screen_probe_gather_debug;
             if(args["screen_probe_gather_debug"].get(gather_debug) == simdjson::SUCCESS)
             {
                 settings.screen_probe_gather_debug = gather_debug;
             }
             bool radiance_cache_stats = settings.radiance_cache_stats;
             if(args["radiance_cache_stats"].get(radiance_cache_stats) == simdjson::SUCCESS)
             {
                 settings.radiance_cache_stats = radiance_cache_stats;
             }
             int64_t placement = 0;
             if(args["screen_probe_placement"].get(placement) == simdjson::SUCCESS)
             {
                 settings.screen_probe_placement = static_cast<int>(std::clamp<int64_t>(placement, 0, 3));
             }
             bool card_surfels = settings.card_generation_surfels;
             if(args["card_generation_surfels"].get(card_surfels) == simdjson::SUCCESS)
             {
                 settings.card_generation_surfels = card_surfels;
             }
             bool card_cluster = settings.card_generation_cluster;
             if(args["card_generation_cluster"].get(card_cluster) == simdjson::SUCCESS)
             {
                 settings.card_generation_cluster = card_cluster;
             }
             double surfel_scale = 0.0;
             if(args["card_generation_surfel_scale"].get(surfel_scale) == simdjson::SUCCESS && surfel_scale > 0.0)
             {
                 settings.card_generation_surfel_scale = static_cast<float>(surfel_scale);
             }
             int64_t max_surfel = 0;
             if(args["card_generation_max_surfel"].get(max_surfel) == simdjson::SUCCESS)
             {
                 settings.card_generation_max_surfel = static_cast<int>(std::max<int64_t>(max_surfel, -1));
             }
             int64_t card_direction = 0;
             if(args["card_placement_direction"].get(card_direction) == simdjson::SUCCESS)
             {
                 settings.card_placement_direction = static_cast<int>(std::clamp<int64_t>(card_direction, -1, 5));
             }
             panel.set_gi_visualize(settings);
             simdjson::dom::array cursor_args;
             hpp::string_view cursor_mode;
             if(args["cursor"].get(cursor_args) == simdjson::SUCCESS && cursor_args.size() == 2)
             {
                 double x = -1.0;
                 double y = -1.0;
                 if(cursor_args.at(0).get(x) == simdjson::SUCCESS && cursor_args.at(1).get(y) == simdjson::SUCCESS)
                 {
                     panel.set_gi_cursor_override(math::vec2(static_cast<float>(x), static_cast<float>(y)));
                 }
             }
             else if(args["cursor"].get(cursor_mode) == simdjson::SUCCESS && cursor_mode == "mouse")
             {
                 panel.set_gi_cursor_override(std::nullopt);
             }
             const auto& cursor = panel.get_gi_cursor_override();
             const std::string cursor_text =
                 cursor ? fmt::format("[{},{}]", cursor->x, cursor->y) : std::string(R"("mouse")");
             return {.text = fmt::format(
                         R"({{"card_placement":{},"card_placement_distance":{},"card_placement_index":{},)"
                         R"("radiosity_probes":{},"radiosity_probe_radius":{},"radiosity_show_invalid":{},)"
                         R"("radiance_cache_probes":{},"radiance_cache_radius_scale":{},"radiance_cache_clipmap":{},)"
                         R"("screen_probe_traces":{},"screen_probe_traces_freeze":{},"reflection_traces":{},)"
                         R"("screen_probe_gather_debug":{},"radiance_cache_stats":{},"screen_probe_placement":{},)"
                         R"("card_generation_surfels":{},"card_generation_cluster":{},)"
                         R"("card_generation_surfel_scale":{},"card_generation_max_surfel":{},)"
                         R"("card_placement_direction":{},"cursor":{}}})",
                         settings.card_placement ? "true" : "false",
                         settings.card_placement_distance,
                         settings.card_placement_index,
                         settings.radiosity_probes ? "true" : "false",
                         settings.radiosity_probe_radius,
                         settings.radiosity_show_invalid ? "true" : "false",
                         settings.radiance_cache_probes ? "true" : "false",
                         settings.radiance_cache_radius_scale,
                         settings.radiance_cache_clipmap,
                         settings.screen_probe_traces ? "true" : "false",
                         settings.screen_probe_traces_freeze ? "true" : "false",
                         settings.reflection_traces ? "true" : "false",
                         settings.screen_probe_gather_debug ? "true" : "false",
                         settings.radiance_cache_stats ? "true" : "false",
                         settings.screen_probe_placement,
                         settings.card_generation_surfels ? "true" : "false",
                         settings.card_generation_cluster ? "true" : "false",
                         settings.card_generation_surfel_scale,
                         settings.card_generation_max_surfel,
                         settings.card_placement_direction,
                         cursor_text),
                     .is_error = false};
         },
         .mutates_scene = false,
         .developer_only = true,
         .idempotent = true,
         .former_names = {"viewport_set_debug_overlays"}});

    registry.add(
        {.name = "viewport_open_debug_popover",
         .description = "Open the Scene panel's debug view popover (the toolbar's debug view button) on a tab, "
                        "\"views\" (default) or \"overlays\", or close it with open false. For screenshots of the "
                        "popover: a click anywhere else closes it too. Applies on the next frame.",
         .input_schema_json =
             R"({"type":"object","properties":{"open":{"type":"boolean"},"tab":{"type":"string","enum":["views","overlays"]}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             bool is_open = true;
             (void)args["open"].get(is_open);
             hpp::string_view tab_name = "views";
             (void)args["tab"].get(tab_name);
             if(tab_name != "views" && tab_name != "overlays")
             {
                 return {.text = R"(tab must be "views" or "overlays")", .is_error = true};
             }
             const auto tab = tab_name == "overlays" ? visualization_menu::popover_tab::overlays
                                                     : visualization_menu::popover_tab::views;
             resolve_scene_panel(ctx).request_debug_popover(is_open, tab);
             return {.text = fmt::format(R"({{"open":{},"tab":"{}"}})", is_open ? "true" : "false", tab_name),
                     .is_error = false};
         },
         .mutates_scene = false,
         .developer_only = true});

    registry.add(
        {.name = "viewport_set_debug_view",
         .description =
             "Set the Scene panel debug visualization by name (\"full\", \"base_color\", \"normals\", ...) or "
             "integer id; \"full\" restores the normal render. viewport_list_debug_views lists every mode with "
             "what it shows and its color legend. scale multiplies the exposure of the indirect_diffuse view and the error "
             "the cluster views leave in a model (1 is what the image is drawn with), and goes back to 1 when the view "
             "changes.",
         .input_schema_json = R"({"type":"object","properties":{"mode":{"anyOf":[{"type":"string"},{"type":"integer"}],"description":"Mode name or raw integer id"},"scale":{"type":"number","minimum":0.0000001,"maximum":1000000}},"required":["mode"]})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             int mode_value = 0;
             bool resolved = false;

             hpp::string_view mode_name;
             int64_t mode_int = 0;
             if(args["mode"].get(mode_name) == simdjson::SUCCESS)
             {
                 const auto* entry = find_visualization_mode(mode_name);
                 if(entry == nullptr)
                 {
                     return {.text = fmt::format("Unknown debug view \"{}\". Valid modes: {}",
                                                 mode_name,
                                                 list_debug_view_names()),
                             .is_error = true};
                 }
                 mode_value = static_cast<int>(entry->mode);
                 resolved = true;
             }
             else if(args["mode"].get(mode_int) == simdjson::SUCCESS)
             {
                 const bool fits = std::in_range<int>(mode_int);
                 const auto* entry = fits ? find_visualization_mode(static_cast<int>(mode_int)) : nullptr;
                 if(entry == nullptr)
                 {
                     return {.text = fmt::format("Debug view id {} out of range. Valid modes: {}",
                                                 mode_int,
                                                 list_debug_view_names()),
                             .is_error = true};
                 }
                 mode_value = static_cast<int>(entry->mode);
                 resolved = true;
             }

             if(!resolved)
             {
                 return {.text = "Missing or invalid \"mode\" (string name or integer id expected)",
                         .is_error = true};
             }

             // A scale left out keeps the one set before for the same view; the schema keeps a given one above 0.
             double view_scale = 1.0;
             resolve_scene_panel(ctx).set_visualization_mode(mode_value);
             if(args["scale"].get(view_scale) == simdjson::SUCCESS)
             {
                 resolve_scene_panel(ctx).set_visualization_scale(static_cast<float>(view_scale));
             }

             const auto* entry = find_visualization_mode(mode_value);
             const auto* group = entry != nullptr ? find_visualization_group(entry->group) : nullptr;

             return {.text = fmt::format(R"({{"ok":true,"mode":{},"name":"{}","label":{},"group":"{}"}})",
                                         mode_value,
                                         debug_view_name_for_value(mode_value),
                                         make_json_string(entry != nullptr ? entry->label : "unknown"),
                                         group != nullptr ? group->name : "none"),
                     .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "viewport_set_path_tracer",
         .description =
             "Show the reference path tracer's image in the Scene panel in place of the rendered one (enabled true), "
             "or the rendered image again (false); left out, the call only reports. The path traced image gains "
             "samples every frame while the camera and the scene hold still and starts over when either changes; "
             "exposure, bloom and the tone curve apply to it as to the rendered image. Returns whether it is on, the "
             "most samples a pixel has (samples_per_pixel), the instances it traces, the meshes still being prepared for it, whether "
             "it still reads the scene's triangles (reading_triangles) and the materials whose shaders it still compiles (the "
             "rendered image shows until those are ready). A scene whose triangles do not fit the GPU, or whose finer detail is "
             "still being read, is traced with less detail: simplified_submeshes says how many submeshes are "
             "traced at a lower level of detail and left_out_submeshes how many are left out, and the image is a full reference "
             "only when both are 0. "
             "traced_share (0 to 1, the panel's divider) is the share of the view, from its left edge, that shows "
             "the path traced image; the rendered image shows right of it, and the samples stay. A pixel stops "
             "taking samples once its noise, in steps of an 8-bit display value, falls below noise_threshold (0: "
             "never), after min_samples; show_samples shows each pixel's samples as a heat map. The result says the "
             "share of the pixels still taking samples (active_share) and whether none is (converged).",
         .input_schema_json = R"json({"type":"object","properties":{"enabled":{"type":"boolean","description":"Show the path traced image (true) or the rendered one (false)"},"traced_share":{"type":"number","minimum":0,"maximum":1,"description":"The share of the view, from its left edge, that shows the path traced image"},"noise_threshold":{"type":"number","minimum":0,"description":"The noise, in steps of an 8-bit display value, below which a pixel stops taking samples; 0 samples every pixel"},"min_samples":{"type":"integer","minimum":2,"description":"The samples every pixel takes before its noise decides"},"show_samples":{"type":"boolean","description":"Show each pixel's samples as a heat map in place of its light"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& panel = resolve_scene_panel(ctx);
             double traced_share = 0.0;
             if(args["traced_share"].get(traced_share) == simdjson::SUCCESS)
             {
                 panel.set_path_tracer_share(float(traced_share));
             }
             auto settings = panel.get_path_tracer_settings();
             double noise_threshold = 0.0;
             if(read_double(args, "noise_threshold", noise_threshold))
             {
                 settings.noise_threshold = float(noise_threshold);
             }
             uint64_t min_samples = 0;
             if(args["min_samples"].get(min_samples) == simdjson::SUCCESS)
             {
                 settings.min_samples = uint32_t(std::min<uint64_t>(min_samples, UINT32_MAX));
             }
             read_bool(args, "show_samples", settings.shows_samples);
             panel.set_path_tracer_settings(settings);
             const auto& applied = panel.get_path_tracer_settings();
             bool enabled = false;
             if(args["enabled"].get(enabled) == simdjson::SUCCESS && !panel.set_path_tracing(ctx, enabled))
             {
                 return {.text = "The path tracer's shaders failed to load, and the editor log names the shader. The "
                                 "Scene panel keeps the rendered image.",
                         .is_error = true};
             }
             const path_tracer* tracer = panel.get_path_tracer();
             if(tracer == nullptr)
             {
                 return {.text = R"({"ok":true,"enabled":false})", .is_error = false};
             }
             return {.text = fmt::format(
                         R"({{"ok":true,"enabled":true,"traced_share":{},"noise_threshold":{},"min_samples":{},"show_samples":{},"samples_per_pixel":{},"active_share":{},"converged":{},"instances":{},"building_meshes":{},"reading_triangles":{},"compiling_materials":{},"simplified_submeshes":{},"left_out_submeshes":{}}})",
                         panel.get_path_tracer_share(),
                         applied.noise_threshold,
                         applied.min_samples,
                         applied.shows_samples,
                         tracer->get_samples_per_pixel(),
                         tracer->get_active_share(),
                         tracer->is_converged(),
                         tracer->get_scene().get_instance_count(),
                         tracer->get_scene().get_building_meshes(),
                         tracer->get_scene().is_reading(),
                         tracer->get_materials().get_compiling_count(),
                         tracer->get_scene().get_detail_loss().simplified_submeshes,
                         tracer->get_scene().get_detail_loss().left_out_submeshes),
                     .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "viewport_measure_temporal",
         .description =
             "Temporal stability of the Scene panel image (temporal_probe_pass): folds `frames` "
             "consecutive rendered frames into per-pixel statistics on the GPU, then one readback. "
             "Reports, in 8-bit display levels: the per-pixel luminance std over the frames (meaningful "
             "for a still camera) and the mean reprojected frame-to-frame change (valid in motion; object "
             "motion, disocclusions and depth edges are excluded), as percentiles, shares and an 8x8 "
             "screen grid (row-major from the top). The image is the pipeline output before the editor "
             "overlays: the lit frame or the active debug view. Optional `lowpass` (bool) runs every statistic on "
             "a 5x5 box mean of the luminance: under camera motion the raw change is dominated by the sub-pixel "
             "resampling of textured detail, which the box removes. Optional `motion` drives the Scene camera "
             "across exactly the measured frames: {\"type\":\"path\",\"from_position\":[..],"
             "\"from_target\":[..],\"to_position\":[..],\"to_target\":[..]}, {\"type\":\"orbit\","
             "\"center\":[..],\"radius\":r,\"height\":h,\"start_degrees\":a,\"degrees\":sweep} or a pure turn at "
             "a constant rate {\"type\":\"yaw\",\"position\":[..],\"forward\":[..],\"start_degrees\":a,"
             "\"degrees\":sweep} (the forward rotated about world up). Optional `save` (a file name; the file goes "
             "to the editor's MCP output folder and `saved_path` in the result says where) also "
             "writes the per-pixel planes as raw little-endian float32, rows from the top: the mean luminance, its "
             "std, the mean reprojected change (-1 where unmeasured) and the LAST measured frame's luminance - "
             "frame-locked to the end of the measurement (and of the motion). Optional `motion_frames` runs the "
             "motion over the first motion_frames frames and holds its end pose for the rest. Optional `marks` "
             "(1-based frame indices, at most 16, needs `save`) captures those frames whole into <save>.marks: "
             "uint32 magic 'UPMK', version 1, count, then per mark uint32 frame, width, height, bgfx texture format, "
             "colour byte count, the displayed image as rendered (rows from the top) and the AGE plane as float32 "
             "(frames each pixel's surface had stayed visible within the measurement; 0 = revealed this frame).",
         .input_schema_json =
             R"json({"type":"object","properties":{"frames":{"type":"integer","minimum":2,"maximum":4096},"wait_ms":{"type":"integer","minimum":1000,"maximum":600000},"motion":{"type":"object","properties":{"type":{"type":"string","enum":["path","orbit","yaw"]},"from_position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"from_target":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"to_position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"to_target":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"center":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"radius":{"type":"number"},"height":{"type":"number"},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"forward":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"start_degrees":{"type":"number"},"degrees":{"type":"number"}},"required":["type"]},"motion_frames":{"type":"integer","minimum":1,"maximum":4096},"marks":{"type":"array","maxItems":16,"items":{"type":"integer","minimum":1,"maximum":4096}},"lowpass":{"type":"boolean"},"save":{"type":"string"}}})json",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             auto& mcp = ctx.get_cached<mcp_manager>();
             int64_t frames = 120;
             if(args["frames"].get(frames))
             {
                 frames = 120;
             }
             frames = std::clamp<int64_t>(frames, 2, 4096);
             bool lowpass = false;
             if(args["lowpass"].get(lowpass))
             {
                 lowpass = false;
             }
             const auto timeout = read_timeout_ms(args, 30000 + frames * 100, 600000, "wait_ms");
             std::string save_name;
             read_string(args, "save", save_name);
             if(!save_name.empty() && !is_plain_file_name(save_name))
             {
                 return {.text = "save is a file name without folders; the result's saved_path says where it went",
                         .is_error = true};
             }
             const std::string save_path =
                 save_name.empty() ? std::string{} : (mcp_output_directory() / save_name).string();
             int64_t motion_frames = frames;
             if(args["motion_frames"].get(motion_frames))
             {
                 motion_frames = frames;
             }
             motion_frames = std::clamp<int64_t>(motion_frames, 1, frames);
             std::vector<uint32_t> marks;
             simdjson::dom::array marks_args;
             if(!args["marks"].get(marks_args))
             {
                 for(auto element : marks_args)
                 {
                     int64_t mark = 0;
                     if(!element.get(mark) && mark >= 1 && mark <= frames)
                     {
                         marks.push_back(uint32_t(mark));
                     }
                 }
                 if(save_path.empty())
                 {
                     return {.text = "marks need a save path", .is_error = true};
                 }
             }
             auto session = std::make_shared<probe_session>();
             session->ctx = &ctx;
             auto& motion = session->motion;
             simdjson::dom::object motion_args;
             if(!args["motion"].get(motion_args))
             {
                 read_string(motion_args, "type", motion.type);
                 auto read_float = [&motion_args](const char* key, float& value)
                 {
                     double number = 0.0;
                     if(!motion_args[key].get(number))
                     {
                         value = float(number);
                     }
                 };
                 read_float("radius", motion.radius);
                 read_float("height", motion.height);
                 read_float("start_degrees", motion.start_degrees);
                 read_float("degrees", motion.degrees);
                 if(motion.type == "path")
                 {
                     if(!read_vec3(motion_args, "from_position", motion.from_position) ||
                        !read_vec3(motion_args, "from_target", motion.from_target) ||
                        !read_vec3(motion_args, "to_position", motion.to_position) ||
                        !read_vec3(motion_args, "to_target", motion.to_target))
                     {
                         return {.text = "motion path needs from_position, from_target, to_position, to_target",
                                 .is_error = true};
                     }
                 }
                 else if(motion.type == "orbit")
                 {
                     if(!read_vec3(motion_args, "center", motion.center))
                     {
                         return {.text = "motion orbit needs center", .is_error = true};
                     }
                 }
                 else if(motion.type == "yaw")
                 {
                     if(!read_vec3(motion_args, "position", motion.position) ||
                        !read_vec3(motion_args, "forward", motion.forward) || math::length(motion.forward) < 1e-6f)
                     {
                         return {.text = "motion yaw needs position and a non-zero forward", .is_error = true};
                     }
                     motion.forward = math::normalize(motion.forward);
                 }
                 else if(!motion.type.empty())
                 {
                     return {.text = "motion type must be \"path\", \"orbit\" or \"yaw\"", .is_error = true};
                 }
             }
             const bool has_motion = !motion.type.empty();
             session->has_motion = has_motion;
             session->motion_frames = uint32_t(motion_frames);
             const auto& probe_status = get_render_feature_support().get_status(render_feature::temporal_probe);
             if(!probe_status.is_available)
             {
                 return {.text = "This device cannot run the temporal stability probe. " + probe_status.reason,
                         .is_error = true};
             }
             std::string arm_failure;
             auto armed = mcp.invoke_on_main(
                 [&]() -> bool
                 {
                     auto* pipeline = get_scene_pipeline(ctx);
                     if(pipeline == nullptr)
                     {
                         return false;
                     }
                     resolve_scene_panel(ctx).hold_visible_force(probe_session::hold_frames);
                     if(has_motion)
                     {
                         std::string error;
                         if(auto camera = resolve_scene_camera(ctx, error))
                         {
                             const auto& transform = camera.get<transform_component>();
                             session->start_position = transform.get_position_global();
                             session->start_rotation = transform.get_rotation_global();
                         }
                         apply_motion_pose(ctx, motion, 0.0f);
                     }
                     pipeline->request_temporal_probe(uint32_t(frames), lowpass, !save_path.empty(), marks);
                     session->frame_slot = ctx.get_cached<events>().on_frame_begin.connect(
                         [session](rtti::context&, const frame_times&)
                         {
                             session->on_frame_begin();
                         });
                     return true;
                 },
                 std::chrono::milliseconds(15000),
                 &arm_failure);
             if(!armed)
             {
                 return {.text = arm_failure, .is_error = true};
             }
             if(!*armed)
             {
                 return {.text = "Scene panel camera has no pipeline", .is_error = true};
             }
             const auto wait_for_probe = [&]() -> tool_result
             {
                 auto format_grid = [](const std::vector<float>& grid) -> std::string
                 {
                     std::string json = "[";
                     for(size_t i = 0; i < grid.size(); ++i)
                     {
                         json += fmt::format("{}{:.3f}", i == 0 ? "" : ",", grid[i]);
                     }
                     return json + "]";
                 };
                 const auto deadline = std::chrono::steady_clock::now() + timeout;
                 std::vector<float> saved_images;
                 std::vector<temporal_probe_pass::mark_capture> saved_marks;
                 uint32_t saved_width = 0;
                 uint32_t saved_height = 0;
                 while(std::chrono::steady_clock::now() < deadline)
                 {
                     auto polled = mcp.invoke_on_main(
                         [&]() -> std::string
                         {
                             auto* pipeline = get_scene_pipeline(ctx);
                             if(pipeline == nullptr)
                             {
                                 return "!";
                             }
                             const auto& probe = pipeline->get_temporal_probe();
                             if(probe.is_busy() || !probe.get_result().valid)
                             {
                                 return {};
                             }
                             const auto& r = probe.get_result();
                             if(!save_path.empty())
                             {
                                 saved_images = r.images;
                                 saved_marks = r.marks;
                                 saved_width = r.width;
                                 saved_height = r.height;
                             }
                             return fmt::format(
                                 R"({{"frames":{},"lowpass":{},"width":{},"height":{},"std":{{"p50":{:.3f},"p95":{:.3f},"p99":{:.3f},"share_gt_1_5":{:.5f},"share_gt_4":{:.5f}}},"delta":{{"pixels":{},"mean":{:.3f},"p50":{:.3f},"p95":{:.3f},"p99":{:.3f},"share_gt_1":{:.5f},"share_gt_4":{:.5f}}},"std_grid":{},"delta_grid":{}}})",
                                 r.frames, r.lowpass, r.width, r.height, r.std_percentiles[0], r.std_percentiles[1],
                                 r.std_percentiles[2], r.std_shares[0], r.std_shares[1], r.delta_pixels, r.delta_mean,
                                 r.delta_percentiles[0], r.delta_percentiles[1], r.delta_percentiles[2],
                                 r.delta_shares[0], r.delta_shares[1], format_grid(r.std_grid),
                                 format_grid(r.delta_grid));
                         });
                     if(polled && !polled->empty())
                     {
                         if(*polled == "!")
                         {
                             return {.text = "Scene panel camera has no pipeline", .is_error = true};
                         }
                         if(!save_path.empty())
                         {
                             const size_t expected = size_t(saved_width) * saved_height * 4u;
                             if(saved_images.size() != expected || expected == 0u)
                             {
                                 return {.text = "temporal probe returned no per-pixel planes to save", .is_error = true};
                             }
                             std::FILE* file = std::fopen(save_path.c_str(), "wb");
                             if(file == nullptr)
                             {
                                 return {.text = "cannot open the save path for writing", .is_error = true};
                             }
                             const size_t written = std::fwrite(saved_images.data(), sizeof(float), saved_images.size(), file);
                             std::fclose(file);
                             if(written != saved_images.size())
                             {
                                 return {.text = "short write to the save path", .is_error = true};
                             }
                             polled->insert(polled->size() - 1u,
                                            ",\"saved_path\":" + make_json_string(fs::path(save_path).generic_string()));
                         }
                         if(!marks.empty())
                         {
                             std::FILE* file = std::fopen((save_path + ".marks").c_str(), "wb");
                             if(file == nullptr)
                             {
                                 return {.text = "cannot open the marks file for writing", .is_error = true};
                             }
                             constexpr uint32_t marks_magic = 0x4B4D5055u;
                             constexpr uint32_t marks_version = 1u;
                             const uint32_t header[3] = {marks_magic, marks_version, uint32_t(saved_marks.size())};
                             bool ok = std::fwrite(header, sizeof(uint32_t), 3, file) == 3;
                             for(const auto& mark : saved_marks)
                             {
                                 const uint32_t mark_header[5] = {mark.frame,
                                                                  mark.width,
                                                                  mark.height,
                                                                  uint32_t(mark.format),
                                                                  uint32_t(mark.color.size())};
                                 ok = ok && std::fwrite(mark_header, sizeof(uint32_t), 5, file) == 5;
                                 ok = ok && std::fwrite(mark.color.data(), 1, mark.color.size(), file) == mark.color.size();
                                 ok = ok && std::fwrite(mark.age.data(), sizeof(float), mark.age.size(), file) ==
                                                mark.age.size();
                             }
                             std::fclose(file);
                             if(!ok)
                             {
                                 return {.text = "short write to the marks file", .is_error = true};
                             }
                             std::string marks_json = ",\"marks\":[";
                             for(size_t i = 0; i < saved_marks.size(); ++i)
                             {
                                 marks_json += fmt::format("{}{}", i == 0 ? "" : ",", saved_marks[i].frame);
                             }
                             marks_json += "]";
                             polled->insert(polled->size() - 1u, marks_json);
                         }
                         return {.text = *polled, .is_error = false};
                     }
                     if(!mcp.sleep_unless_stopping(std::chrono::milliseconds(2)))
                     {
                         break;
                     }
                 }
                 return {.text = "Timed out waiting for the temporal probe", .is_error = true};
             };
             auto result = wait_for_probe();
             // Never abandoned: the frame handler must go and the camera come back however late the main thread is.
             mcp.post_on_main(
                 [session, is_complete = !result.is_error]()
                 {
                     session->finish(is_complete);
                 });
             return result;
         },
         .mutates_scene = false,
         .requires_main_thread = false,
         .developer_only = true,
         .former_arguments = {{"timeout_ms", "wait_ms"}}});

    registry.add(
        {.name = "profiler_get_cpu_scopes",
         .description =
             "What the CPU profiler's scopes cost in the newest captured frames, averaged over `frames` (default 1) of "
             "them. One row per scope and thread name: ms_per_frame (wall time inside it), self_ms_per_frame (outside "
             "the scopes it holds), calls_per_frame, max_ms (the longest call) and allocated_bytes_per_frame (managed "
             "memory, for the scopes of scripts). Scripts have a scope per kind of call and type, such as "
             "\"Script/Update/Enemy\". script_allocated_bytes_per_frame is all the script thread allocated and "
             "gc_collections how often the garbage collector ran in these frames. Optional prefix filters the scope "
             "names (e.g. \"Script/\"). Starts the profiler recording if it is stopped (the first call after "
             "that returns no frames, call again); a paused profiler stays paused and its frames are read.",
         .input_schema_json =
             R"({"type":"object","properties":{"prefix":{"type":"string"},"frames":{"type":"integer","minimum":1,"maximum":256}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string prefix;
             read_string(args, "prefix", prefix);
             int64_t frames = 1;
             if(args["frames"].get(frames))
             {
                 frames = 1;
             }
             const auto run =
                 [&]() -> std::string
                 {
                     auto* profiler = get_app_profiler();
                     if(profiler == nullptr)
                     {
                         return R"({"error":"no profiler"})";
                     }
                     // A stopped profiler starts; a paused one keeps the frames the user is looking at.
                     if(profiler->get_recording_state() == recording_state::stopped)
                     {
                         profiler->set_recording_state(recording_state::recording);
                     }
                     const auto summary = summarize_frames(get_newest_frames(*profiler, uint32_t(frames)));
                     const double frame_share = summary.frame_count > 0 ? 1.0 / double(summary.frame_count) : 0.0;
                     const auto to_ms = [](int64_t ns)
                     {
                         return double(ns) / 1'000'000.0;
                     };
                     std::string json = fmt::format(
                         R"({{"frames":{},"script_allocated_bytes_per_frame":{:.0f},"gc_collections":{},"scopes":[)",
                         summary.frame_count,
                         double(summary.script_allocated_bytes) * frame_share,
                         summary.gc_collections);
                     bool is_first = true;
                     for(const auto& scope : summary.scopes)
                     {
                         if(!starts_with(scope.name, prefix))
                         {
                             continue;
                         }
                         json += fmt::format(
                             R"({}{{"name":{},"ms_per_frame":{:.4f},"self_ms_per_frame":{:.4f},"max_ms":{:.4f},)"
                             R"("calls_per_frame":{:.2f},"allocated_bytes_per_frame":{:.0f},"thread":{}}})",
                             is_first ? "" : ",",
                             make_json_string(scope.name),
                             to_ms(scope.total_ns) * frame_share,
                             to_ms(scope.self_ns) * frame_share,
                             to_ms(scope.max_ns),
                             double(scope.calls) * frame_share,
                             double(scope.allocated_bytes) * frame_share,
                             make_json_string(scope.thread));
                         is_first = false;
                     }
                     json += "]}";
                     return json;
                 };
             return {.text = run(), .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "gi_probe_sdf",
         .description =
             "Diagnostic: every GI placement whose world bounds come within `radius` metres (default 1) of `position`, "
             "with the world distance its traced field level and its chain's coarsest resident level report there "
             "(sample_instance_distance, as the composed fields read a placement) and the coarse-first answer the "
             "cascade composes, sorted by that answer.",
         .input_schema_json =
             R"({"type":"object","properties":{"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"radius":{"type":"number","minimum":0}},"required":["position"]})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             math::vec3 position(0.0f);
             if(!read_vec3(args, "position", position))
             {
                 return {.text = "position must be [x, y, z]", .is_error = true};
             }
             double radius = 1.0;
             read_double(args, "radius", radius);
             const auto run =
                 [&]() -> std::string
                 {
                     struct probe_row
                     {
                         size_t index = 0;
                         float traced = 0.0f;
                         float coarse = 0.0f;
                         float standalone = 0.0f;
                         const global_sdf_instance* placement = nullptr;
                     };
                     const auto& placements = ctx.get_cached<surface_cache_system>().get_clipmap_instances();
                     std::vector<probe_row> rows;
                     for(size_t i = 0; i < placements.size(); ++i)
                     {
                         const auto& placement = placements[i];
                         math::bbox reach = placement.world_bounds;
                         reach.inflate(float(radius));
                         if(placement.sdf == nullptr || !placement.sdf->is_sampleable() || !reach.contains_point(position))
                         {
                             continue;
                         }
                         const math::vec3 local(placement.world_to_local * math::vec4(position, 1.0f));
                         probe_row row;
                         row.index = i;
                         row.placement = &placement;
                         row.traced = sample_instance_distance(*placement.sdf,
                                                               local,
                                                               placement.axis_scale,
                                                               placement.local_to_world_scale,
                                                               true);
                         row.coarse = row.traced;
                         row.standalone = row.traced;
                         if(placement.coarse_sdf != nullptr)
                         {
                             row.coarse = sample_instance_distance(*placement.coarse_sdf,
                                                                   local,
                                                                   placement.axis_scale,
                                                                   placement.local_to_world_scale,
                                                                   true);
                             const float threshold = 0.25f * mesh_sdf::encode_range * placement.coarse_sdf->voxel_size *
                                                     placement.local_to_world_scale;
                             row.standalone = std::abs(row.coarse) > threshold ? row.coarse : row.traced;
                         }
                         rows.push_back(row);
                     }
                     std::sort(rows.begin(),
                               rows.end(),
                               [](const probe_row& a, const probe_row& b)
                               {
                                   return a.standalone < b.standalone;
                               });
                     std::string out = "[";
                     for(const auto& row : rows)
                     {
                         const auto& p = *row.placement;
                         const float coarse_voxel =
                             p.coarse_sdf != nullptr ? p.coarse_sdf->voxel_size * p.local_to_world_scale : 0.0f;
                         out += fmt::format(
                             R"({}{{"instance":{},"traced":{:.4f},"coarse":{:.4f},"standalone":{:.4f},"traced_voxel":{:.4f},"coarse_voxel":{:.4f},"two_sided":{},"min":[{:.2f},{:.2f},{:.2f}],"max":[{:.2f},{:.2f},{:.2f}]}})",
                             out.size() > 1 ? "," : "",
                             row.index,
                             row.traced,
                             row.coarse,
                             row.standalone,
                             p.sdf->voxel_size * p.local_to_world_scale,
                             coarse_voxel,
                             p.sdf->is_two_sided ? "true" : "false",
                             p.world_bounds.min.x,
                             p.world_bounds.min.y,
                             p.world_bounds.min.z,
                             p.world_bounds.max.x,
                             p.world_bounds.max.y,
                             p.world_bounds.max.z);
                     }
                     return out + "]";
                 };
             return {.text = run(), .is_error = false};
         },
         .mutates_scene = false,
         .developer_only = true,
         .effect = tool_effect::read_only,
         .former_names = {"gi_sdf_probe"}});

    registry.add(
        {.name = "gi_set_experiment_flags",
         .description =
             "Runtime experiment flags of the global illumination passes (surface_cache_system::get_experiment_flags): each bit "
             "switches one stage for an in-session A/B - the gather's bits are listed in gi_gather_pass.h, the "
             "reflections' in gi_reflection_pass.h, the surface cache's in gi_surface_cache.h, the global "
             "distance field's in gi_pass_common.h and the deferred pipeline. 0 is production. Returns the new and "
             "previous flags.",
         .input_schema_json =
             R"({"type":"object","properties":{"flags":{"type":"integer","minimum":0}},"required":["flags"]})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             // Read as an integer: a double would drop the bits above 2^53.
             uint64_t flags = 0;
             if(args["flags"].get_uint64().get(flags) != simdjson::SUCCESS)
             {
                 return {.text = "Pass flags, a non-negative integer bit mask", .is_error = true};
             }
             const auto run =
                 [&]() -> std::string
                 {
                     auto& surface_cache = ctx.get_cached<surface_cache_system>();
                     const uint64_t previous = surface_cache.get_experiment_flags();
                     surface_cache.set_experiment_flags(flags);
                     return fmt::format(R"({{"flags":{},"previous":{}}})", surface_cache.get_experiment_flags(), previous);
                 };
             return {.text = run(), .is_error = false};
         },
         .mutates_scene = false,
         .developer_only = true,
         .idempotent = true});

    registry.add(
        {.name = "viewport_set_overlays",
         .description =
             "Show or hide the Scene panel's editor overlays for now: gizmos is the master switch over every icon and "
             "gizmo (billboards, selection gizmos, outline and wireframe); icons false hides only the billboards and "
             "icons true brings back the ones the project shows; the grid; the selection outline; the selection "
             "wireframe (the selected models' edges, in their animated and morphed shape). Omitted keys keep "
             "their state. game_gizmos shows or hides, in the Game panel, the shapes and labels scripts draw with "
             "Gizmos (the Scene panel draws them with its gizmos), and the navigation and nav_agents overlays while "
             "those are on. script_gizmos switches the calls of the scripts' "
             "OnDrawGizmos on every object and script_gizmos_selected those of OnDrawGizmosSelected on the selected "
             "objects (the Gizmos menu's Scripts row); they run while the Scene panel's gizmos or the Game panel's "
             "game_gizmos are on. navigation shows the navigation mesh of every Nav Mesh Volume in its areas' colours "
             "(navigation_agent_type names whose mesh, by its name in the project's Navigation settings; "
             "navigation_colors islands draws each island in a colour of its own instead, as the Navigation window's "
             "Color by Island), and "
             "nav_volumes the boxes and tile grids of the selected Nav Mesh Volumes and the boxes of the selected Nav "
             "Areas, in the Scene panel. While the game plays, nav_agents draws every agent and group member as a ring "
             "in its status's colour, and nav_agent_details the selected Nav Agents' next corners, velocities and the "
             "agents they steer around. None of this is saved: the project keeps what the user set on the panels' "
             "toolbars. viewport_capture_scene and viewport_capture_game include them. Returns what is drawn now, "
             "so icons and selection_outline read false while gizmos is off.",
         .input_schema_json =
             R"({"type":"object","properties":{"gizmos":{"type":"boolean"},"icons":{"type":"boolean"},"grid":{"type":"boolean"},"selection_outline":{"type":"boolean"},"selection_wireframe":{"type":"boolean"},"game_gizmos":{"type":"boolean"},"script_gizmos":{"type":"boolean"},"script_gizmos_selected":{"type":"boolean"},"navigation":{"type":"boolean"},"nav_volumes":{"type":"boolean"},"nav_agents":{"type":"boolean"},"nav_agent_details":{"type":"boolean"},"navigation_agent_type":{"type":"string"},"navigation_colors":{"type":"string","enum":["areas","islands"]}}})",
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             bool gizmos = false;
             bool icons = false;
             bool grid = false;
             bool selection_outline = false;
             const bool set_gizmos = args["gizmos"].get(gizmos) == simdjson::SUCCESS;
             const bool set_icons = args["icons"].get(icons) == simdjson::SUCCESS;
             const bool set_grid = args["grid"].get(grid) == simdjson::SUCCESS;
             const bool set_selection_outline = args["selection_outline"].get(selection_outline) == simdjson::SUCCESS;
             bool selection_wireframe = false;
             const bool set_selection_wireframe = args["selection_wireframe"].get(selection_wireframe) == simdjson::SUCCESS;
             bool game_gizmos = false;
             const bool set_game_gizmos = args["game_gizmos"].get(game_gizmos) == simdjson::SUCCESS;
             bool script_gizmos = false;
             const bool set_script_gizmos = args["script_gizmos"].get(script_gizmos) == simdjson::SUCCESS;
             bool script_gizmos_selected = false;
             const bool set_script_gizmos_selected =
                 args["script_gizmos_selected"].get(script_gizmos_selected) == simdjson::SUCCESS;
             bool navigation = false;
             const bool set_navigation = args["navigation"].get(navigation) == simdjson::SUCCESS;
             bool nav_volumes = false;
             const bool set_nav_volumes = args["nav_volumes"].get(nav_volumes) == simdjson::SUCCESS;
             bool nav_agents = false;
             const bool set_nav_agents = args["nav_agents"].get(nav_agents) == simdjson::SUCCESS;
             bool nav_agent_details = false;
             const bool set_nav_agent_details = args["nav_agent_details"].get(nav_agent_details) == simdjson::SUCCESS;
             std::string agent_type_name;
             const bool set_agent_type = read_string(args, "navigation_agent_type", agent_type_name);
             auto& overlay = ctx.get_cached<nav_overlay>();
             std::string colors;
             if(read_string(args, "navigation_colors", colors))
             {
                 if(colors != "areas" && colors != "islands")
                 {
                     return {.text = "navigation_colors is areas or islands.", .is_error = true};
                 }
                 overlay.set_colors(colors == "islands" ? nav_overlay_colors::islands : nav_overlay_colors::areas);
             }
             if(set_agent_type)
             {
                 const auto found = find_nav_agent_type(ctx.get<settings>().navigation.agent_types, agent_type_name);
                 if(!found)
                 {
                     return {.text = fmt::format("The project has no agent type \"{}\": nav_get_status lists them.", agent_type_name),
                             .is_error = true};
                 }
                 overlay.set_agent_type(*found);
             }
             const auto run =
                 [&]() -> std::string
                 {
                     auto& em = ctx.get_cached<editing_manager>();
                     if(set_navigation)
                     {
                         em.gizmos.show_navigation = navigation;
                     }
                     if(set_nav_volumes)
                     {
                         em.gizmos.show_nav_volume = nav_volumes;
                     }
                     if(set_nav_agents)
                     {
                         em.gizmos.show_nav_agents = nav_agents;
                     }
                     if(set_nav_agent_details)
                     {
                         em.gizmos.show_nav_agent = nav_agent_details;
                     }
                     if(set_gizmos)
                     {
                         em.show_gizmos = gizmos;
                     }
                     if(set_icons && icons)
                     {
                         em.billboard_data = ctx.get_cached<project_manager>().get_project_editor_settings().gizmos.billboards;
                     }
                     if(set_icons && !icons)
                     {
                         em.billboard_data.hide_all();
                     }
                     if(set_grid)
                     {
                         em.grid_data.is_shown = grid;
                     }
                     if(set_selection_outline)
                     {
                         em.gizmos.show_selection_outline = selection_outline;
                     }
                     if(set_selection_wireframe)
                     {
                         em.gizmos.show_selection_wireframe = selection_wireframe;
                     }
                     if(set_game_gizmos)
                     {
                         em.show_game_view_gizmos = game_gizmos;
                     }
                     if(set_script_gizmos)
                     {
                         em.gizmos.show_script_gizmos = script_gizmos;
                     }
                     if(set_script_gizmos_selected)
                     {
                         em.gizmos.show_script_gizmos_selected = script_gizmos_selected;
                     }
                     const bool is_any_view_showing_gizmos = em.show_gizmos || em.show_game_view_gizmos;
                     return fmt::format(
                         R"({{"gizmos":{},"icons":{},"grid":{},"selection_outline":{},"selection_wireframe":{},)"
                         R"("game_gizmos":{},"script_gizmos":{},"script_gizmos_selected":{},"navigation":{},"nav_volumes":{},)"
                         R"("nav_agents":{},"nav_agent_details":{},)"
                         R"("navigation_agent_type":{},"navigation_colors":{}}})",
                         em.show_gizmos,
                         em.show_gizmos && em.billboard_data.is_any_shown(),
                         em.grid_data.is_shown,
                         em.show_gizmos && em.gizmos.show_selection_outline,
                         em.show_gizmos && em.gizmos.show_selection_wireframe,
                         em.show_game_view_gizmos,
                         is_any_view_showing_gizmos && em.gizmos.show_script_gizmos,
                         is_any_view_showing_gizmos && em.gizmos.show_script_gizmos_selected,
                         em.show_gizmos && em.gizmos.show_navigation,
                         em.show_gizmos && em.gizmos.show_nav_volume,
                         em.show_gizmos && em.gizmos.show_nav_agents,
                         em.show_gizmos && em.gizmos.show_nav_agent,
                         make_json_string(get_overlay_agent_type_name(ctx, overlay.get_agent_type())),
                         overlay.get_colors() == nav_overlay_colors::islands ? "\"islands\"" : "\"areas\"");
                 };
             return {.text = run(), .is_error = false};
         },
         .mutates_scene = false,
         .idempotent = true});

    registry.add(
        {.name = "viewport_get_debug_draw",
         .description =
             "List the shapes and labels scripts draw with Gizmos (DrawLine, DrawWireSphere, DrawLabel, ...) in a "
             "view's scene: view game (default; the game scene) or scene (the scene the Scene panel edits). Each entry "
             "has its kind and the values it is drawn with (from/to, center/size/rotation_euler, radius, text), its "
             "color, depth_test, the entity_id and script that drew it, its source (game: game code; gizmo: a gizmo "
             "hook) and seconds_left (null: it stays until the scripts update again, so a paused game keeps it). "
             "Filters: entity_id, near [x,y,z] with radius (default 10, measured to a line's segment), kinds. limit "
             "(default 100, at most 1000) caps the entries; total and matched count them all. drawn says whether the "
             "view shows them now (the Game panel's Gizmos toggle, the Scene panel's gizmos; viewport_set_overlays "
             "game_gizmos and gizmos switch them). Script shapes exist in the editor only: a deployed game stores none.",
         .input_schema_json = debug_draw_query_schema(),
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             std::string view = "game";
             read_string(args, "view", view);
             auto& em = ctx.get_cached<editing_manager>();
             scene* scn = view == "scene" ? em.get_active_scene(ctx) : &ctx.get_cached<ecs>().get_scene();
             if(scn == nullptr)
             {
                 return {.text = "The Scene panel has no scene open. Open a scene, or ask for view game.",
                         .is_error = true};
             }
             const bool drawn = view == "scene" ? em.show_gizmos : em.show_game_view_gizmos;

             debug_draw_query query;
             std::string error;
             std::string entity_id;
             if(read_string(args, "entity_id", entity_id) && !entity_id.empty())
             {
                 auto entity = resolve_entity(*scn, entity_id, error);
                 if(!entity)
                 {
                     return {.text = error, .is_error = true};
                 }
                 query.owner = entity.entity();
             }
             query.has_near = read_vec3(args, "near", query.near_point);
             double radius = query.radius;
             if(read_double(args, "radius", radius))
             {
                 query.radius = float(radius);
             }
             if(!read_string_array(args, "kinds", query.kinds, error, false))
             {
                 return {.text = error, .is_error = true};
             }
             const auto limit = size_t(read_clamped_int64(args, "limit", 100, 1));

             const auto& list = ctx.get_cached<rendering_system>().get_debug_draws();
             size_t total = 0;
             size_t matched = 0;
             std::string shapes;
             for(const auto& shape : list.get_shapes())
             {
                 if(shape.owner_scene != scn)
                 {
                     continue;
                 }
                 ++total;
                 if(!debug_draw_matches(shape, query))
                 {
                     continue;
                 }
                 if(matched < limit)
                 {
                     if(!shapes.empty())
                     {
                         shapes += ",";
                     }
                     shapes += debug_draw_shape_json(list, shape, *scn);
                 }
                 ++matched;
             }
             return {.text = fmt::format(R"({{"view":{},"drawn":{},"time":{:.3f},"total":{},"matched":{},"returned":{},"shapes":[{}]}})",
                                         make_json_string(view),
                                         bool_to_json(drawn),
                                         list.get_time(),
                                         total,
                                         matched,
                                         std::min(matched, limit),
                                         shapes),
                     .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});

    registry.add(
        {.name = "viewport_list_debug_views",
         .description = "List every debug visualization mode for viewport_set_debug_view, grouped, "
                        "with what each one actually shows and the meaning of its categorical "
                        "colors. Optional \"group\" restricts the listing to one group; optional "
                        "\"include_legend\" (default true) drops the color tables for a short list. "
                        "Also returns the currently applied mode.",
         .input_schema_json = debug_view_list_schema(),
         .handler =
             [](rtti::context& ctx, const simdjson::dom::object& args) -> tool_result
         {
             bool include_legend = true;
             read_bool(args, "include_legend", include_legend);

             std::string group_filter;
             read_string(args, "group", group_filter);
             const visualization_group_entry* only_group = nullptr;
             if(!group_filter.empty())
             {
                 only_group = find_visualization_group(group_filter);
                 if(only_group == nullptr)
                 {
                     std::string ids;
                     for(const auto& group : get_visualization_groups())
                     {
                         if(!ids.empty())
                         {
                             ids += ", ";
                         }
                         ids += group.name;
                     }
                     return {.text = fmt::format(R"(Unknown group "{}". Valid groups: {})", group_filter, ids),
                             .is_error = true};
                 }
             }

             const int active = resolve_scene_panel(ctx).get_visualization_mode();
             const auto* off = find_visualization_mode(static_cast<int>(visualization_mode::full));

             std::string json =
                 fmt::format(R"({{"active":{{"id":{},"name":"{}"}},"off":{},"groups":[)",
                             active,
                             debug_view_name_for_value(active),
                             off != nullptr ? debug_view_mode_json(*off, include_legend) : "null");

             bool first_group = true;
             for(const auto& group : get_visualization_groups())
             {
                 if(only_group != nullptr && only_group->group != group.group)
                 {
                     continue;
                 }
                 if(!first_group)
                 {
                     json += ",";
                 }
                 first_group = false;

                 json += fmt::format(R"({{"id":{},"label":{},"description":{},"modes":[)",
                                     make_json_string(group.name),
                                     make_json_string(group.label),
                                     make_json_string(group.description));
                 bool first_mode = true;
                 for(const auto& entry : get_visualization_modes(group.group))
                 {
                     if(!first_mode)
                     {
                         json += ",";
                     }
                     first_mode = false;
                     json += debug_view_mode_json(entry, include_legend);
                 }
                 json += "]}";
             }
             json += "]}";

             return {.text = json, .is_error = false};
         },
         .mutates_scene = false,
         .effect = tool_effect::read_only});
}

} // namespace unravel::mcp
