/*
 * Validation suite for cameras: the Render Textures they render into and where they draw on the screen.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "camera targets"
 *
 * The suite brings up bgfx on the Noop renderer for its own duration: texture handles are real, nothing reaches a
 * device.
 *
 * What it pins:
 *   - a Render Texture's description reads back from its text and binary files, and a file that names only some of
 *     its fields keeps the defaults for the rest;
 *   - only the .rtex extension marks a Render Texture, in any case;
 *   - the asset compiler compiles a Render Texture from the key of its .meta, as the asset watcher passes it, and
 *     records no texture compile parameters for it;
 *   - a description's size is kept within one pixel and the device's largest texture;
 *   - the texture made for it is a 2D sRGB render target, point filtered when asked, and an image texture is not one;
 *   - a Scene Light texture is a float render target without an sRGB view, which says what a camera writes into it;
 *     reads of it and of a Final one return light, which the UI and the editor encode, and of a plain target do not;
 *   - a Scene Light run keeps temporal AA and its own effects, and leaves out exposure, bloom, the tone curve, FXAA
 *     and the post-process materials, rendering into float buffers;
 *     (the Noop renderer renders every format, so the RGBA16F fallback and the opaque copy into it are not reached);
 *   - a camera with a Target renders on its first frame, then every Render Every frames; with Render Every 0 only when
 *     asked; again when its Target changes; never twice in a frame; never into a texture that is no render target;
 *   - the screen cameras and the target cameras are ordered by Order, then by place in the hierarchy; the main camera
 *     is the first screen camera; an inactive camera is neither shown nor main;
 *   - a Viewport Rect's pixels: rounded so neighbours share an edge, cut at the screen, its values kept within 0 to 1;
 *   - the screen's layout: the last camera over the whole screen is the base and hides those before it, the others
 *     draw over it in order, a rect without pixels draws nothing, and the pointer reaches the camera drawn last under
 *     it;
 *   - a camera with a Transparent background is never the base and hides no camera under it, the pointer reaches
 *     the camera its empty pixels show, and it alone where no camera is under it; a camera over it still hides it;
 *   - a camera sees at its rect's size, or its Target's;
 *   - a hidden Game view releases what its screen cameras kept, never the histories of a camera with a Target;
 *   - the camera's Target, Order, Viewport Rect, Background, Background Color, Render Every and feature limits
 *     round-trip through a scene, and a camera saved without them loads with their defaults;
 *   - a scene switch keeps the outgoing cameras' pipelines until the next scene's cameras made theirs, so both share
 *     their programs, and no longer.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"

#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/texture_target.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/meta/ecs/components/camera_component.hpp>
#include <engine/meta/rendering/render_texture.hpp>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/rendering/render_texture.h>
#include <engine/ui/ecs/systems/ui_system.h>
#include <graphics/graphics.h>
#include <serialization/associative_archive.h>

#include <bgfx/bgfx.h>

#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{

constexpr const char* MONITOR_KEY = "app:/data/camera_targets/Monitor.rtex";
constexpr const char* MINIMAP_KEY = "app:/data/camera_targets/Minimap.rtex";
constexpr const char* IMAGE_KEY = "app:/data/camera_targets/Image.png";

auto get_asset_manager() -> asset_manager&
{
    return engine::context().get_cached<asset_manager>();
}

/// Publishes @p texture as the asset @p key, in place of what was there, so handles to it resolve.
auto publish_texture(const std::string& key, std::shared_ptr<gfx::texture> texture) -> asset_handle<gfx::texture>
{
    auto& am = get_asset_manager();
    am.unload_asset<gfx::texture>(key);
    return am.get_asset_from_instance<gfx::texture>(key, std::move(texture));
}

/// Drops the textures the suite published, so none outlives the renderer.
void unpublish_textures()
{
    auto& am = get_asset_manager();
    for(const char* key : {MONITOR_KEY, MINIMAP_KEY, IMAGE_KEY})
    {
        am.unload_asset<gfx::texture>(key);
    }
}

/// Drops every texture, the ones a camera's pipeline loads included, so none outlives the renderer: a load still in
/// flight is waited for first.
void unload_all_textures()
{
    auto& am = get_asset_manager();
    for(const auto& texture : am.get_assets<gfx::texture>())
    {
        (void)texture.get();
        am.unload_asset<gfx::texture>(texture.id());
    }
}

/// A new entity of @p scn with a camera, active as a loaded entity is.
auto add_camera(scene& scn, const std::string& name, int order, entt::handle parent = {}) -> entt::handle
{
    auto entity = scn.create_entity(name, parent);
    entity.emplace_or_replace<active_component>();
    entity.emplace<camera_component>().set_order(order);
    return entity;
}

auto get_name(entt::handle entity) -> std::string
{
    return entity ? entity.get<tag_component>().name : std::string("none");
}

auto get_names(const std::vector<entt::handle>& entities) -> std::string
{
    std::string names;
    for(const auto entity : entities)
    {
        names += (names.empty() ? "" : ", ") + get_name(entity);
    }
    return names;
}

const usize32_t SCREEN_SIZE{1920, 1080};

/// The camera that fills a SCREEN_SIZE screen of @p scn under the others.
auto get_screen_base(scene& scn) -> entt::handle
{
    return make_screen_layout(scn, SCREEN_SIZE).base.entity;
}

/// The cameras that draw on a SCREEN_SIZE screen of @p scn, in the order they draw.
auto get_layout_names(scene& scn) -> std::string
{
    std::vector<entt::handle> cameras;
    make_screen_layout(scn, SCREEN_SIZE)
        .for_each(
            [&](const placed_camera& camera)
            {
                cameras.push_back(camera.entity);
            });
    return get_names(cameras);
}


void test_desc_files(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder, ec);
    render_texture_desc saved;
    saved.width = 320;
    saved.height = 180;
    saved.filter = render_texture_filter::point;
    saved.image = render_texture_image::scene_light;

    const auto text_file = (folder / "saved.rtex").string();
    save_to_file(text_file, saved);
    render_texture_desc from_text;
    check(load_from_file(text_file, from_text) && from_text == saved, "the description reads back from its text file");

    const auto binary_file = (folder / "saved.rtex.bin").string();
    save_to_file_bin(binary_file, saved);
    render_texture_desc from_binary;
    check(load_from_file_bin(binary_file, from_binary) && from_binary == saved,
          "the description reads back from its compiled file");

    const auto partial_file = (folder / "partial.rtex").string();
    {
        std::ofstream out(partial_file);
        out << R"({"render_texture": {"width": 256}})";
    }
    render_texture_desc partial;
    check(load_from_file(partial_file, partial), "a file that names only the width loads");
    check(partial.width == 256 && partial.height == render_texture_desc::DEFAULT_SIZE &&
              partial.filter == render_texture_filter::linear && partial.image == render_texture_image::final_image,
          "and keeps the defaults for the fields it does not name");

    render_texture_desc missing;
    check(!load_from_file((folder / "missing.rtex").string(), missing), "a file that is not there does not load");
}

void test_extension_and_keys()
{
    check(is_render_texture_extension(".rtex") && !is_render_texture_extension(".png") &&
              !is_render_texture_extension(".tex"),
          "only .rtex is a Render Texture's extension");
    check(is_render_texture_key("app:/data/Monitor.rtex") && is_render_texture_key("app:/data/Monitor.RTEX") &&
              is_render_texture_key("runtime:/render_textures/3.rtex"),
          "a key ending in .rtex, in any case, is a Render Texture");
    check(!is_render_texture_key("app:/data/Monitor.png") && !is_render_texture_key("app:/data/rtex"),
          "a key without the extension is not");
}

void test_compile_from_meta_key(const fs::path& folder)
{
    fs::error_code ec;
    fs::create_directories(folder, ec);
    render_texture_desc saved;
    saved.width = 96;
    saved.height = 48;
    const auto source = folder / "Compiled.rtex";
    save_to_file(source.string(), saved);

    const auto meta_key = fs::path(source.string() + ".meta");
    const auto output = folder / "compiled" / "Compiled.rtex.asset";
    fs::create_directories(output.parent_path(), ec);
    check(asset_compiler::compile<gfx::texture>(get_asset_manager(), meta_key, output),
          "a Render Texture compiles from the key of its .meta");
    render_texture_desc compiled;
    check(load_from_file_bin(output.string(), compiled) && compiled == saved,
          "the compiled file holds the description");
    check(asset_compiler::get_editor_texture_compile_parameters(meta_key).empty() &&
              asset_compiler::get_editor_texture_compile_parameters(source).empty(),
          "a Render Texture records no texture compile parameters, by its .meta key or its own");
}

void test_size_limits()
{
    render_texture_desc empty;
    empty.width = 0;
    empty.height = 0;
    const auto smallest = get_render_texture_size(empty);
    check(smallest.width == 1 && smallest.height == 1, "a size of 0 renders at one pixel");
    render_texture_desc huge;
    huge.width = 1u << 20;
    huge.height = 64;
    const auto largest = get_render_texture_size(huge);
    const auto device_max = gfx::get_device_caps().max_texture_size;
    check(largest.height == 64 && largest.width < huge.width && (device_max == 0 || largest.width == device_max),
          "a side past the device's largest texture is cut to it");
}

void test_made_texture()
{
    render_texture_desc desc;
    desc.width = 64;
    desc.height = 32;
    const auto linear = make_render_texture(desc);
    require(linear != nullptr, "the Noop renderer makes a render texture");
    check(linear->info.width == 64 && linear->info.height == 32, "it has the description's size");
    check(is_render_texture(*linear), "it is a texture a camera renders into");
    const auto flags = linear->get_desc().flags;
    check((flags & BGFX_TEXTURE_RT) != 0 && (flags & BGFX_TEXTURE_SRGB) != 0,
          "it is a render target with an sRGB view, so materials read it as light");
    check((flags & BGFX_SAMPLER_POINT) == 0 && (flags & BGFX_SAMPLER_U_CLAMP) != 0,
          "a Linear one blends its pixels and clamps at its edges");

    desc.filter = render_texture_filter::point;
    const auto point = make_render_texture(desc);
    require(point != nullptr, "a Point render texture is made");
    check((point->get_desc().flags & BGFX_SAMPLER_POINT) == BGFX_SAMPLER_POINT, "a Point one takes the nearest pixel");

    const auto image = std::make_shared<gfx::texture>(
        gfx::texture_desc{.size = {16, 16}, .format = bgfx::TextureFormat::RGBA8, .flags = BGFX_TEXTURE_NONE});
    check(!is_render_texture(*image), "an image texture is not a render texture");
}

void test_scene_light_texture()
{
    render_texture_desc desc;
    desc.width = 64;
    desc.height = 32;
    const auto final_image = make_render_texture(desc);
    desc.image = render_texture_image::scene_light;
    const auto scene_light = make_render_texture(desc);
    require(final_image != nullptr && scene_light != nullptr, "the Noop renderer makes a Final and a Scene Light texture");
    check(scene_light->info.width == 64 && scene_light->info.height == 32 && is_render_texture(*scene_light),
          "a Scene Light texture is a render texture of the description's size");
    check(scene_light->info.format == bgfx::TextureFormat::RG11B10F && !scene_light->is_srgb(),
          "it holds light in the pipeline's packed float format, without an sRGB view");
    check(get_render_texture_image(*scene_light) == render_texture_image::scene_light &&
              get_render_texture_image(*final_image) == render_texture_image::final_image,
          "a texture says which image a camera writes into it");
    check(is_read_as_light(*final_image) && is_read_as_light(*scene_light),
          "reads of either return light, which the UI and the editor encode for display");

    const auto target = std::make_shared<gfx::texture>(
        gfx::texture_desc{.size = {16, 16}, .format = bgfx::TextureFormat::RGBA8, .flags = BGFX_TEXTURE_RT});
    const auto image = std::make_shared<gfx::texture>(
        gfx::texture_desc{.size = {16, 16}, .format = bgfx::TextureFormat::RGBA16F, .flags = BGFX_TEXTURE_NONE});
    check(!is_read_as_light(*target) && !is_read_as_light(*image),
          "reads of a target without an sRGB view, or of a float image, return what they store");
}

void test_scene_light_run()
{
    rendering::pipeline::run_params params;
    params.fill_hdr_params = [](tonemapping_pass::run_params&) {};
    params.fill_auto_exposure_params = [](auto_exposure_pass::run_params&) {};
    params.fill_bloom_params = [](bloom_pass::run_params&) {};
    params.fill_fxaa_params = [](fxaa_pass::run_params&) {};
    params.fill_taa_params = [](taa_pass::run_params&) {};
    params.fill_ssr_params = [](ssr_pass::run_params&) {};
    params.post_process_materials.emplace_back();
    rendering::pipeline::apply_scene_light_finish(params);
    check(params.finishes_with_scene_light && params.force_hdr_buffers,
          "a Scene Light run finishes with its light, in float buffers");
    check(!params.fill_hdr_params && !params.fill_auto_exposure_params && !params.fill_bloom_params &&
              !params.fill_fxaa_params && params.post_process_materials.empty(),
          "it leaves out exposure, bloom, the tone curve, FXAA and the post-process materials");
    check(params.fill_taa_params && params.fill_ssr_params, "it keeps temporal AA and the effects that make its light");
}

void test_render_schedule()
{
    const auto monitor = publish_texture(MONITOR_KEY, make_render_texture({}));
    const auto minimap = publish_texture(MINIMAP_KEY, make_render_texture({}));
    const auto image = publish_texture(
        IMAGE_KEY,
        std::make_shared<gfx::texture>(
            gfx::texture_desc{.size = {16, 16}, .format = bgfx::TextureFormat::RGBA8, .flags = BGFX_TEXTURE_NONE}));
    {
        camera_component camera;
        check(!camera.has_target() && !camera.is_target_render_due(1), "a camera without a Target renders no texture");

        camera.set_target(monitor);
        check(camera.has_target() && camera.get_target_texture() != nullptr, "a Render Texture is the camera's texture");
        check(camera.is_target_render_due(10), "a camera renders into its Target on its first frame");
        camera.mark_target_rendered(10);
        check(!camera.is_target_render_due(10), "never twice in a frame");
        check(camera.is_target_render_due(11), "with Render Every 1, every frame");

        camera.set_render_every(3);
        camera.mark_target_rendered(11);
        check(!camera.is_target_render_due(12) && !camera.is_target_render_due(13) && camera.is_target_render_due(14),
              "with Render Every 3, every third frame");

        camera.set_render_every(0);
        camera.mark_target_rendered(14);
        check(!camera.is_target_render_due(15) && !camera.is_target_render_due(1000), "with Render Every 0, not by itself");
        camera.request_render();
        check(camera.is_target_render_due(15), "but when a script asks");
        camera.mark_target_rendered(15);
        check(!camera.is_target_render_due(16), "and once for each ask");

        camera.set_target(minimap);
        check(camera.is_target_render_due(16), "a new Target is rendered into at once, whatever Render Every says");

        camera.set_target(image);
        check(camera.has_target() && camera.get_target_texture() == nullptr && !camera.is_target_render_due(17),
              "a Target that is an image texture takes nothing");

        camera.set_render_every(-5);
        check(camera.get_render_every() == 0, "a negative Render Every is 0");
        camera.set_render_every(1 << 20);
        check(camera.get_render_every() == camera_component::MAX_RENDER_EVERY, "Render Every has a largest value");
    }
    unpublish_textures();
}

void test_camera_order()
{
    const auto monitor = publish_texture(MONITOR_KEY, make_render_texture({}));
    {
        scene scn("camera_order");
        auto rig = scn.create_entity("Rig");
        rig.emplace_or_replace<active_component>();
        auto overlay = add_camera(scn, "Overlay", 5);
        auto first_child = add_camera(scn, "First Child", 0, rig);
        auto second_child = add_camera(scn, "Second Child", 0, rig);
        auto monitor_camera = add_camera(scn, "Monitor Camera", 10);
        monitor_camera.get<camera_component>().set_target(monitor);
        auto low_monitor_camera = add_camera(scn, "Low Monitor Camera", -2);
        low_monitor_camera.get<camera_component>().set_target(monitor);

        const auto screen = collect_ordered_cameras(scn, camera_kind::screen);
        check_eq(get_names(screen),
                 std::string("First Child, Second Child, Overlay"),
                 "screen cameras run by Order, then by place among their siblings");
        const auto targets = collect_ordered_cameras(scn, camera_kind::target);
        check_eq(get_names(targets),
                 std::string("Low Monitor Camera, Monitor Camera"),
                 "target cameras run by their own Order, apart from the screen's");
        check(get_screen_base(scn) == overlay, "the screen shows the screen camera of the highest Order");
        check(find_main_camera(scn) == first_child, "the main camera is the screen camera of the lowest Order");

        overlay.remove<active_component>();
        check(get_screen_base(scn) == second_child && find_main_camera(scn) == first_child,
              "between cameras of one Order, the screen shows the later in the Hierarchy and the main camera is the "
              "earlier");
        first_child.remove<active_component>();
        check(get_screen_base(scn) == second_child && find_main_camera(scn) == second_child,
              "an inactive camera is neither shown nor main");
    }
    unpublish_textures();
}

void test_viewport_rect()
{
    check(viewport_rect{}.to_pixels(SCREEN_SIZE) == urect32_t(0, 0, 1920, 1080), "a camera draws the whole screen by default");

    const usize32_t odd{1001, 501};
    const auto left = viewport_rect{0.0f, 0.0f, 0.5f, 1.0f}.to_pixels(odd);
    const auto right = viewport_rect{0.5f, 0.0f, 0.5f, 1.0f}.to_pixels(odd);
    check(left.right == right.left && left.left == 0 && right.right == 1001,
          "two halves meet at one edge on an odd screen, with no pixel between them or drawn twice");
    const auto top = viewport_rect{0.0f, 0.0f, 1.0f, 0.5f}.to_pixels(odd);
    const auto bottom = viewport_rect{0.0f, 0.5f, 1.0f, 0.5f}.to_pixels(odd);
    check(top.bottom == bottom.top && bottom.bottom == 501, "and so do a top and a bottom half");

    check(viewport_rect{0.75f, 0.75f, 0.5f, 0.5f}.to_pixels(SCREEN_SIZE) == urect32_t(1440, 810, 1920, 1080),
          "a rect past the screen's edge is cut at it");
    const auto empty = viewport_rect{0.25f, 0.25f, 0.0f, 0.5f}.to_pixels(SCREEN_SIZE);
    check(empty.width() == 0 && empty.height() == 540, "a rect of no width has no pixels across");
    check(viewport_rect{0.5f, 0.5f, 1.0f, 1.0f}.to_pixels({0, 0}).width() == 0, "a screen of no pixels has none to draw");

    camera_component camera;
    camera.set_viewport_rect(viewport_rect{-0.5f, 2.0f, 3.0f, std::numeric_limits<float>::quiet_NaN()});
    const auto& kept = camera.get_viewport_rect();
    check(kept.x == 0.0f && kept.y == 1.0f && kept.width == 1.0f && kept.height == 0.0f,
          "each value of a camera's rect stays within 0 to 1, and not-a-number is 0");
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    check(viewport_rect{nan, nan, 1.0f, 1.0f}.to_pixels(SCREEN_SIZE) == urect32_t(0, 0, 1920, 1080),
          "a rect holding not-a-number is placed as if it held 0");
}

void test_screen_layout()
{
    scene scn("screen_layout");
    check(make_screen_layout(scn, SCREEN_SIZE).empty(), "a scene without cameras draws nothing on the screen");

    auto main_camera = add_camera(scn, "Main", 0);
    auto left = add_camera(scn, "Left", 1);
    left.get<camera_component>().set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.5f, 1.0f});
    auto right = add_camera(scn, "Right", 1);
    right.get<camera_component>().set_viewport_rect(viewport_rect{0.5f, 0.0f, 0.5f, 1.0f});
    auto inset = add_camera(scn, "Inset", 5);
    inset.get<camera_component>().set_viewport_rect(viewport_rect{0.75f, 0.0f, 0.25f, 0.25f});

    const auto layout = make_screen_layout(scn, SCREEN_SIZE);
    check(layout.base.entity == main_camera, "the camera that covers the whole screen is drawn first, as the base");
    check_eq(get_layout_names(scn),
             std::string("Main, Left, Right, Inset"),
             "the cameras over it draw by Order, then by the Hierarchy's order");
    check(layout.overlays.back().rect == urect32_t(1440, 0, 1920, 270), "each camera draws its rect's pixels");
    check(layout.is_over_another(layout.overlays.back()) && !layout.is_over_another(layout.base),
          "a camera drawn over the base is over another, and the base is not");

    check(layout.find_at({1500.0f, 100.0f}).entity == inset, "the pointer reaches the camera drawn last under it");
    check(layout.find_at({100.0f, 100.0f}).entity == left, "beside the inset, the half under the pointer");
    check(layout.find_at({960.0f, 540.0f}).entity == right, "a point on the edge two halves share is the later one's");
    check(!layout.find_at({1920.0f, 540.0f}).entity && !layout.find_at({-1.0f, 10.0f}).entity,
          "no camera is under a point off the screen");
    const auto inset_point = layout.find_at({1500.0f, 100.0f}).to_camera_point({1500.0f, 100.0f});
    check_near(inset_point.x, 60.0f, 1e-4f, "a screen point is in the camera's own pixels, from its rect's left");
    check_near(inset_point.y, 100.0f, 1e-4f, "and from its rect's top");

    // Every camera at the origin looking down +z, seeing at its rect's size.
    layout.for_each(
        [](const placed_camera& placed)
        {
            auto& camera_comp = placed.entity.get<camera_component>();
            camera_comp.update(math::transform{});
            camera_comp.set_viewport_size(placed.rect.size());
        });
    math::vec2 shown;
    check(layout.world_to_screen({0.0f, 0.0f, 10.0f}, shown), "a point in front of the cameras shows on the screen");
    check_near(shown.x, 1680.0f, 0.5f, "through the camera drawn last that shows it: the inset's middle, across");
    check_near(shown.y, 135.0f, 0.5f, "and down");
    check(layout.find_at(shown).entity == inset, "where the pointer reaches the same camera");
    check(!layout.world_to_screen({0.0f, 0.0f, -10.0f}, shown), "a point behind every camera shows nowhere");

    auto twin = add_camera(scn, "Twin", 2);
    twin.get<camera_component>().set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.5f, 1.0f});
    check_eq(get_layout_names(scn),
             std::string("Main, Right, Twin, Inset"),
             "a camera hides those drawn before it whose rects lie inside its own, which then do not render");
    const auto twin_layout = make_screen_layout(scn, SCREEN_SIZE);
    check(twin_layout.find_hider(left) == twin && !twin_layout.find_hider(right) && !twin_layout.find_hider(twin),
          "the camera that hides another is the one drawn after it that covers all of its rect");
    check(!twin_layout.is_over_another({left, urect32_t(0, 0, 960, 1080)}), "a hidden camera is not over another");
    twin.get<camera_component>().set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.5f, 0.5f});
    check_eq(get_layout_names(scn),
             std::string("Main, Left, Right, Twin, Inset"),
             "a camera that covers part of another leaves it drawing");
    check(!make_screen_layout(scn, SCREEN_SIZE).find_hider(left), "and does not hide it");
    twin.remove<active_component>();

    auto cover = add_camera(scn, "Cover", 3);
    check(get_screen_base(scn) == cover && get_layout_names(scn) == "Cover, Inset",
          "a camera that covers the whole screen hides those drawn before it, which then do not render");
    const auto cover_layout = make_screen_layout(scn, SCREEN_SIZE);
    check(cover_layout.find_hider(main_camera) == cover && cover_layout.find_hider(left) == cover,
          "and is the camera that hides each of them");
    cover.remove<active_component>();

    main_camera.get<camera_component>().set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.0f, 1.0f});
    const auto without_base = make_screen_layout(scn, SCREEN_SIZE);
    check(!without_base.base.entity && get_layout_names(scn) == "Left, Right, Inset",
          "without a camera over the whole screen there is no base, and a camera whose rect has no pixels draws "
          "nothing");
    check(find_main_camera(scn) == main_camera, "the main camera is still the screen camera of the lowest Order");
    check(!without_base.find_hider(main_camera), "a camera whose rect has no pixels is not hidden by another");
    check(!without_base.is_over_another(without_base.overlays[0]) && !without_base.is_over_another(without_base.overlays[1]) &&
              without_base.is_over_another(without_base.overlays[2]),
          "halves that meet at an edge are not over one another, and a camera drawn over one of them is");

    left.get<camera_component>().set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.5f, 0.5f});
    check(!make_screen_layout(scn, SCREEN_SIZE).find_at({100.0f, 1000.0f}).entity,
          "where no camera draws, the pointer reaches none");
}

void test_transparent_run_params()
{
    rendering::pipeline::run_params params;
    params.background_color = math::color(0.2f, 0.4f, 0.8f, 1.0f);
    params.fill_fog_params = [](fog_pass::run_params& fog)
    {
        fog.config.sky_affect = 0.7f;
        fog.config.start_distance = 12.0f;
    };
    rendering::pipeline::apply_transparent_background(params);
    check(params.transparent_background, "a Transparent background asks for the coverage alpha");
    check(params.background_color && *params.background_color == math::color::black(),
          "the empty background is black, so it adds nothing to what lies behind");
    fog_pass::run_params fog;
    params.fill_fog_params(fog);
    check(fog.config.sky_affect == 0.0f, "the fog leaves the empty background clear");
    check(fog.config.start_distance == 12.0f, "the fog keeps the rest of its settings");

    rendering::pipeline::run_params fogless;
    rendering::pipeline::apply_transparent_background(fogless);
    check(!fogless.fill_fog_params, "a run without fog gets none");
}

void test_world_pointer_views()
{
    // Two cameras at the origin: the one drawn over looks down +z, the one under it down -z, where the quad faces.
    camera over;
    over.set_viewport_size({100, 100});
    over.look_along({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f});
    camera under;
    under.set_viewport_size({100, 100});
    under.look_along({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    math::transform quad;
    quad.set_position({0.0f, 0.0f, -10.0f});
    quad.set_scale({4.0f, 4.0f, 1.0f});

    math::vec2 pixel;
    world_pointer pointer;
    pointer.views.push_back({&over, {50.0f, 50.0f}});
    check(!pointer.project_to_quad(quad, 200, 100, pixel) && pixel == math::vec2(-1.0f, -1.0f),
          "a quad the only camera under the pointer cannot see misses, at (-1, -1)");
    pointer.views.push_back({&under, {50.0f, 50.0f}});
    check(pointer.project_to_quad(quad, 200, 100, pixel), "the camera under a Transparent one still reaches the quad");
    check_near(pixel.x, 100.0f, 0.5f, "at the quad's middle, across");
    check_near(pixel.y, 50.0f, 0.5f, "and down");
    check(!world_pointer{}.project_to_quad(quad, 200, 100, pixel), "no camera under the pointer reaches nothing");
}

void test_transparent_layout()
{
    scene scn("transparent_layout");
    auto model = add_camera(scn, "Model", 1);
    model.get<camera_component>().set_background(camera_background::transparent);
    const auto alone = make_screen_layout(scn, SCREEN_SIZE);
    check(!alone.base.entity && get_layout_names(scn) == "Model",
          "a Transparent camera over the whole screen is no base: the screen is cleared under it");
    check(alone.find_at({100.0f, 100.0f}).entity == model, "where no camera is under it, the pointer reaches it");
    const auto alone_at = alone.find_all_at({100.0f, 100.0f});
    check(alone_at.size() == 1 && alone_at[0].entity == model, "and the screen shows it alone there");

    auto main_camera = add_camera(scn, "Main", 0);
    const auto over_main = make_screen_layout(scn, SCREEN_SIZE);
    check(over_main.base.entity == main_camera && get_layout_names(scn) == "Main, Model",
          "it draws over the camera under it");
    check(over_main.overlays.back().see_through && !over_main.base.see_through,
          "its image blends over the camera under it, whose image is copied");
    check(!over_main.find_hider(main_camera), "and hides none");
    check(over_main.find_at({100.0f, 100.0f}).entity == main_camera,
          "the pointer reaches the camera its empty pixels show");
    const auto over_main_at = over_main.find_all_at({100.0f, 100.0f});
    check(over_main_at.size() == 2 && over_main_at[0].entity == model && over_main_at[1].entity == main_camera,
          "the screen shows both there, it first, so a world-space document it sees takes the pointer before one the "
          "camera under it sees");
    check(over_main.is_over_another(over_main.overlays.back()), "it is over another camera");

    auto cover = add_camera(scn, "Cover", 2);
    const auto covered = make_screen_layout(scn, SCREEN_SIZE);
    check(covered.base.entity == cover && get_layout_names(scn) == "Cover" && covered.find_hider(model) == cover,
          "a camera drawn after it over all of its rect still hides it");
}

void test_camera_view_size()
{
    const auto monitor = publish_texture(MONITOR_KEY, make_render_texture({}));
    {
        camera_component camera;
        check(get_camera_view_size(camera, SCREEN_SIZE) == SCREEN_SIZE, "a camera over the whole screen sees at its size");
        camera.set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.5f, 0.25f});
        check(get_camera_view_size(camera, SCREEN_SIZE) == usize32_t(960, 270), "a camera of a rect sees at the rect's size");
        camera.set_viewport_rect(viewport_rect{0.0f, 0.0f, 0.0f, 0.25f});
        check(get_camera_view_size(camera, SCREEN_SIZE) == usize32_t(1, 270),
              "a rect without pixels across keeps one, so the camera's projection stays whole");
        camera.set_target(monitor);
        const auto texture_size = camera.get_target_texture()->get_size();
        check(get_camera_view_size(camera, SCREEN_SIZE) == texture_size,
              "a camera with a Target sees at its texture's size, whatever its rect");
    }
    unpublish_textures();
}

void test_hidden_game_view_release(rtti::context& ctx)
{
    if(!ctx.has<rendering_system>())
    {
        check(false, "the runner has a rendering system");
        return;
    }
    const auto monitor = publish_texture(MONITOR_KEY, make_render_texture({}));
    {
        scene scn("hidden_game_view");
        auto screen = add_camera(scn, "Main Camera", 0);
        auto monitor_camera = add_camera(scn, "Monitor Camera", 0);
        monitor_camera.get<camera_component>().set_target(monitor);
        const gfx::texture_desc desc{.size = {8, 8}, .format = bgfx::TextureFormat::RGBA8, .flags = BGFX_TEXTURE_RT};
        for(auto camera : {screen, monitor_camera})
        {
            camera.get<camera_component>().get_render_view().tex_acquire("TAA_HISTORY", desc);
        }

        ctx.get_cached<rendering_system>().release_screen_resources(scn);
        check(!screen.get<camera_component>().get_render_view().tex_find("TAA_HISTORY"),
              "a hidden game view releases what its screen camera kept");
        check(monitor_camera.get<camera_component>().get_render_view().tex_find("TAA_HISTORY") != nullptr,
              "a camera with a Target keeps its histories, since the Scene view still renders it");
    }
    unpublish_textures();
}

void test_scene_round_trip()
{
    const auto monitor = publish_texture(MONITOR_KEY, make_render_texture({}));
    {
        scene source("camera_source");
        auto entity = add_camera(source, "Monitor Camera", 7);
        auto& saved = entity.get<camera_component>();
        saved.set_target(monitor);
        saved.set_background(camera_background::color);
        saved.set_background_color(math::color(0.25f, 0.5f, 0.75f, 1.0f));
        saved.set_render_every(4);
        saved.set_viewport_rect(viewport_rect{0.25f, 0.5f, 0.5f, 0.25f});
        saved.set_limits_features(true);
        auto limits = saved.get_feature_limits();
        limits.global_illumination = false;
        limits.screen_space_reflections = false;
        saved.set_feature_limits(limits);

        std::stringstream stream;
        save_to_stream(stream, source);
        scene loaded_scene("camera_loaded");
        load_from_stream(stream, loaded_scene);
        bool found = false;
        loaded_scene.registry->view<camera_component>().each(
            [&](auto, const camera_component& loaded)
            {
                found = true;
                check(loaded.get_target().id() == MONITOR_KEY, "the Target round-trips");
                check(loaded.get_order() == 7, "the Order round-trips");
                check(loaded.get_background() == camera_background::color, "the Background round-trips");
                const auto color = loaded.get_background_color();
                check_near(color.value.x, 0.25f, 1e-5f, "the Background Color's red round-trips");
                check_near(color.value.y, 0.5f, 1e-5f, "the Background Color's green round-trips");
                check_near(color.value.z, 0.75f, 1e-5f, "the Background Color's blue round-trips");
                check(loaded.get_render_every() == 4, "Render Every round-trips");
                check(loaded.get_viewport_rect() == viewport_rect{0.25f, 0.5f, 0.5f, 0.25f}, "the Viewport Rect round-trips");
                check(loaded.get_limits_features() && !loaded.get_feature_limits().global_illumination &&
                          !loaded.get_feature_limits().screen_space_reflections &&
                          loaded.get_feature_limits().bloom,
                      "the feature limits round-trip");
            });
        check(found, "the loaded scene has the camera");
    }
    unpublish_textures();

    // A camera saved before cameras had targets names none of their fields.
    std::stringstream old_stream(R"({"camera": {}})");
    camera_component old_camera;
    {
        ser20::iarchive_associative_t archive(old_stream);
        check(try_load(archive, ser20::make_nvp("camera", old_camera)), "a camera saved without targets loads");
    }
    check(!old_camera.has_target() && old_camera.get_order() == 0 &&
              old_camera.get_background() == camera_background::sky && old_camera.get_render_every() == 1 &&
              !old_camera.get_limits_features() && old_camera.get_viewport_rect() == viewport_rect{},
          "and renders to the whole screen, with the sky, every frame, at Order 0, without feature limits");
}

/// Notes, whenever a camera is made in a scene, whether the pipeline it watches still lives.
struct pipeline_watcher
{
    void on_camera(entt::registry& /*registry*/, entt::entity /*entity*/)
    {
        is_alive_at_camera = !pipeline.expired();
    }

    std::weak_ptr<rendering::pipeline> pipeline;
    bool is_alive_at_camera{};
};

void test_switch_shares_programs()
{
    constexpr const char* scene_key = "app:/data/camera_targets/Next.spfb";
    {
        scene source("camera_switch_source");
        add_camera(source, "Next Camera", 0);
        const auto file = make_scene_asset(source, scene_key);

        scene world("camera_switch");
        pipeline_watcher watcher;
        watcher.pipeline = add_camera(world, "Camera", 0).get<camera_component>().get_pipeline_data().get_pipeline();
        world.registry->on_construct<camera_component>().connect<&pipeline_watcher::on_camera>(watcher);
        check(world.load_from(file, false), "the next scene loads");
        check(watcher.is_alive_at_camera, "the outgoing camera's pipeline lives while the next camera makes its own");
        check(watcher.pipeline.expired(), "and goes once the scene is loaded");
        world.registry->on_construct<camera_component>().disconnect<&pipeline_watcher::on_camera>(watcher);
    }
    get_asset_manager().unload_asset<scene_prefab>(scene_key);
}

} // namespace

// ---------------------------------------------------------------------------------

void run_camera_targets_suite(rtti::context& ctx)
{
    const auto temp = temp_path("camera_targets");
    fs::error_code ec;
    fs::remove_all(temp, ec);
    RUN_CASE(test_desc_files(temp));
    RUN_CASE(test_extension_and_keys());
    RUN_CASE(test_compile_from_meta_key(temp / "compile"));
    fs::remove_all(temp, ec);

    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    if(!gfx::init(init))
    {
        check(false, "bgfx initialises on the Noop renderer");
        gfx::shutdown();
        return;
    }
    // bgfx frees a destroyed handle at the next frame: each case's cameras give theirs back before the next case makes
    // its own, or the cases together run out of uniforms.
#define RUN_RENDERING_CASE(...)                                                                                        \
    do                                                                                                                 \
    {                                                                                                                  \
        RUN_CASE(__VA_ARGS__);                                                                                         \
        gfx::frame();                                                                                                  \
    } while(false)
    RUN_RENDERING_CASE(test_size_limits());
    RUN_RENDERING_CASE(test_made_texture());
    RUN_RENDERING_CASE(test_scene_light_texture());
    RUN_RENDERING_CASE(test_scene_light_run());
    RUN_RENDERING_CASE(test_render_schedule());
    RUN_RENDERING_CASE(test_camera_order());
    RUN_RENDERING_CASE(test_viewport_rect());
    RUN_RENDERING_CASE(test_screen_layout());
    RUN_CASE(test_transparent_run_params());
    RUN_CASE(test_world_pointer_views());
    RUN_RENDERING_CASE(test_transparent_layout());
    RUN_RENDERING_CASE(test_camera_view_size());
    RUN_RENDERING_CASE(test_hidden_game_view_release(ctx));
    RUN_RENDERING_CASE(test_scene_round_trip());
    RUN_RENDERING_CASE(test_switch_shares_programs());
#undef RUN_RENDERING_CASE
    unload_all_textures();
    gfx::shutdown();
}

REGISTER_TEST_SUITE("camera targets", run_camera_targets_suite)
