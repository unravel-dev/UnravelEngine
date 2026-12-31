/*
 * Validation suite for what shadow map caching keys on outside the shadow pass, and for the render passes a light's
 * shadow maps take.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "shadow caching"
 *
 * What it pins:
 *   - a model's materials revisions move per aspect: a shared material edit or a material instance override moves
 *     only the aspects it changed;
 *   - model_component::update_change_stamps stamps every aspect on the first update, then only what changed: the
 *     reported placement, a setter's reasons, material aspects; an edit shadows do not read leaves their stamp;
 *   - the cached maps epoch moves on invalidate_cached_maps and when caching is switched, and not when the switch
 *     keeps its value;
 *   - a spot light's maps take one render pass, a point light's five, the sun's one a cascade, and maps that did not
 *     change none;
 *   - a spot or point light the frame has no render passes left for goes unshadowed instead of splitting the frame, and
 *     renders its maps once there are some;
 *   - the index of the models' boxes finds for a light the casters of each of its views that testing every box does;
 *   - the statistics count a caster as drawn only in the frame that draws it, and a map that is reused still holds it.
 */

#include "../tests.h"
#include "indexed_boxes.h"
#include "scene_asset_fixture.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/rendering/material_instance.hpp>
#include <engine/meta/rendering/standard_material.hpp>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/held_view.h>
#include <engine/rendering/light.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/rendering/model.h>
#include <engine/rendering/shadow.h>
#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <spatial/box_index.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// A Standard shared material registered under @p name, replacing an earlier one of that name.
auto make_shared_material(const std::string& name) -> asset_handle<material>
{
    auto& am = engine::context().get_cached<asset_manager>();
    const std::string key = "engine:/embedded/shadow_caching_test/" + name;
    am.unload_asset<material>(key);
    return am.get_asset_from_instance<material>(key, make_standard_material({}));
}

auto get_graph(const asset_handle<material>& handle) -> std::shared_ptr<graph_material>
{
    return std::static_pointer_cast<graph_material>(handle.get());
}

/// A color the Standard graph's Base Color differs by: @p change applied to its value.
auto change_base_color(const asset_handle<material>& handle, const std::function<void(math::vec4&)>& change) -> math::vec4
{
    auto color = get_graph(handle)->get_parameter("Base Color").value_or(math::vec4(1.0f));
    change(color);
    return color;
}

void test_materials_revisions()
{
    std::printf("a model's materials revisions move per aspect\n");
    model empty;
    check(empty.get_materials_change_keys() == render_change_values{}, "a model without materials has no keys");
    const auto shared = make_shared_material("revision");
    model mdl;
    mdl.set_shared_material(shared, 0);
    mdl.update_material_instances();
    const auto initial = mdl.get_materials_change_keys();
    get_graph(shared)->set_parameter("Roughness", math::vec4(0.6f));
    const auto after_shared_edit = mdl.get_materials_change_keys();
    check(after_shared_edit != initial, "editing the shared material moves them");
    check(get_changed_aspects(initial, after_shared_edit) == render_change::specular, "a roughness edit moves only specular");
    mdl.get_material_instance(0).set_graph_parameter("Emissive Intensity", math::vec4(4.0f));
    mdl.update_material_instances();
    check(get_changed_aspects(after_shared_edit, mdl.get_materials_change_keys()) == render_change::emission,
          "a first emissive override moves only emission");
}

void test_held_view()
{
    std::printf("a view is held while the camera turns and walks within it\n");
    camera cam;
    cam.set_viewport_size(usize32_t(1280, 720));
    cam.set_fov(60.0f);
    cam.set_far_clip(200.0f);
    const auto look = [&](float x, float degrees)
    {
        const float angle = math::radians(degrees);
        const math::vec3 eye(x, 2.0f, 0.0f);
        cam.look_at(eye, eye + math::vec3(std::sin(angle), 0.0f, std::cos(angle)));
    };
    const auto holds_camera = [&](const held_view& view)
    {
        const math::frustum seen = cam.get_frustum_unjittered();
        return view.find()->classify_vertices(seen.points.data(), seen.points.size()) == math::volume_query::inside;
    };
    held_view view;
    check(view.find() == nullptr, "none is held at first");
    look(0.0f, 0.0f);
    check(!view.serves(cam), "which serves no camera");
    const auto update = [&]()
    {
        if(!view.serves(cam))
        {
            view.hold(cam, 4.0f);
        }
    };
    update();
    require(view.find() != nullptr, "one is held then");
    const auto first = view.find()->planes;
    const auto is_first = [&]()
    {
        return std::equal(first.begin(),
                          first.end(),
                          view.find()->planes.begin(),
                          [](const math::plane& lhs, const math::plane& rhs)
                          {
                              return lhs.data == rhs.data;
                          });
    };
    look(1.0f, 3.0f);
    update();
    check(is_first() && holds_camera(view), "a camera that turns by 3 degrees and walks a metre stays within it");
    look(1.0f, 40.0f);
    update();
    check(!is_first() && holds_camera(view), "one that turns out of it gets a new one around it");
    const auto turned = view.find()->points;
    cam.set_fov(15.0f);
    update();
    const auto get_width = [](const auto& points)
    {
        return math::length(points[math::volume_geometry_point::right_top_far] - points[math::volume_geometry_point::left_top_far]);
    };
    check(holds_camera(view) && get_width(view.find()->points) < 0.5f * get_width(turned), "one that zooms in gets a narrower one");
    view.reset();
    check(view.find() == nullptr, "a reset lets go of it");
}

void test_change_stamps()
{
    std::printf("the change stamps follow what changed, aspect by aspect\n");
    const auto shared = make_shared_material("stamps");
    model mdl;
    mdl.set_shared_material(shared, 0);
    model_component comp;
    comp.set_model(mdl);
    const auto update = [&comp](uint64_t frame, render_change::mask changes)
    {
        comp.update_material_instances();
        comp.update_change_stamps(frame, changes);
    };
    const auto& stamps = comp.get_change_stamps();
    update(10, render_change::none);
    check(stamps.get_last_change(render_change::all) == 10 && stamps.get_last_change(render_change::emission) == 10,
          "the first update stamps every aspect");
    update(11, render_change::none);
    check(stamps.get_last_change(render_change::all) == 10, "an update without a change stamps nothing");
    update(12, render_change::placement);
    check(stamps.get_last_change(render_interest::shadow_caster) == 12, "a move stamps what shadows read");
    check(stamps.get_last_change(render_interest::gi_card_capture) == 10, "and not what a card capture reads");
    get_graph(shared)->set_parameter("Emissive Intensity", math::vec4(3.0f));
    update(13, render_change::none);
    check(stamps.get_last_change(render_change::emission) == 13, "an emissive edit stamps emission");
    check(stamps.get_last_change(render_interest::shadow_caster) == 12, "and leaves the shadow stamp");
    get_graph(shared)->set_parameter("Dither Threshold", math::vec4(0.75f));
    update(14, render_change::none);
    check(stamps.get_last_change(render_interest::shadow_caster) == 14, "a coverage edit stamps the shadow aspects");
    const auto color = change_base_color(shared,
                                         [](math::vec4& value)
                                         {
                                             value.r = 0.5f;
                                         });
    check(comp.set_material_instance_parameter(0, "Base Color", color), "an override applies");
    update(15, render_change::none);
    check(stamps.get_last_change(render_change::albedo) == 15, "a color override stamps albedo");
    check(stamps.get_last_change(render_interest::shadow_caster) == 14, "and leaves the shadow stamp");
    comp.set_enabled(false);
    update(16, render_change::none);
    check(stamps.get_last_change(render_change::membership) == 16, "disabling stamps membership");
    const uint64_t last_change = stamps.get_last_change(render_interest::shadow_caster);
    check(is_settling(last_change, 4, 19), "a change 3 frames ago is still settling");
    check(!is_settling(last_change, 4, 20), "4 frames later it settled");
    check(!stamps.has_changed_since(render_interest::shadow_caster, 16), "nothing changed since frame 16");
}

void test_material_reload_stamps()
{
    std::printf("a reloaded shared material stamps what shadows read\n");
    const auto shared = make_shared_material("reload");
    model mdl;
    mdl.set_shared_material(shared, 0);
    model_component comp;
    comp.set_model(mdl);
    const auto update = [&comp](uint64_t frame)
    {
        comp.update_material_instances();
        comp.update_change_stamps(frame, render_change::none);
    };
    update(10);
    update(11);
    check(comp.get_change_stamps().get_last_change(render_interest::shadow_caster) == 10, "a steady model stamps nothing");
    // A reload loads a new object straight into its members: it counts as many edits as the object it replaces.
    const std::shared_ptr<material> reloaded = make_standard_material({});
    reload_asset(shared, reloaded);
    update(12);
    check(comp.get_change_stamps().get_last_change(render_interest::shadow_caster) == 12,
          "a reloaded shared material stamps the shadow aspects");
}

void test_model_swap_stamps()
{
    std::printf("a model set again stamps only what it draws differently\n");
    const auto shared = make_shared_material("swap");
    model mdl;
    mdl.set_shared_material(shared, 0);
    model_component comp;
    comp.set_model(mdl);
    const auto update = [&comp](uint64_t frame)
    {
        comp.update_material_instances();
        comp.update_change_stamps(frame, render_change::none);
    };
    const auto& stamps = comp.get_change_stamps();
    update(10);
    model edited = comp.get_model();
    edited.get_material_instance(0).set_graph_parameter("Emissive Intensity", math::vec4(5.0f));
    comp.set_model(edited);
    update(11);
    check(stamps.get_last_change(render_change::emission) == 11, "an emissive override set with the model stamps emission");
    check(stamps.get_last_change(render_interest::shadow_caster) == 10, "and leaves the shadow stamp");
    model recolored = comp.get_model();
    const auto color = change_base_color(shared,
                                         [](math::vec4& value)
                                         {
                                             value.b = 0.25f;
                                         });
    recolored.get_material_instance(0).set_graph_parameter("Base Color", color);
    comp.set_model(recolored);
    update(12);
    check(stamps.get_last_change(render_change::albedo) == 12, "a color override set with the model stamps albedo");
    check(stamps.get_last_change(render_interest::shadow_caster) == 10, "and leaves the shadow stamp: the alpha kept");
    const model same = comp.get_model();
    comp.set_model(same);
    update(13);
    check(stamps.get_last_change(render_interest::shadow_caster) == 10, "the same model set again leaves the shadow stamp");
    model other = comp.get_model();
    other.set_shared_material(make_shared_material("swap_other"), 0);
    comp.set_model(other);
    update(14);
    check(stamps.get_last_change(render_interest::shadow_caster) == 14, "another shared material stamps the shadow aspects");
}

void test_cached_maps_epoch()
{
    std::printf("the cached maps epoch moves on invalidation and on a switch of caching\n");
    const bool was_enabled = shadow::is_map_caching_enabled();
    const uint64_t initial = shadow::get_cached_maps_epoch();
    shadow::invalidate_cached_maps();
    check(shadow::get_cached_maps_epoch() == initial + 1, "invalidate_cached_maps moves it");
    shadow::set_map_caching_enabled(was_enabled);
    check(shadow::get_cached_maps_epoch() == initial + 1, "setting the same value keeps it");
    shadow::set_map_caching_enabled(!was_enabled);
    check(shadow::get_cached_maps_epoch() == initial + 2, "switching caching moves it");
    check(shadow::is_map_caching_enabled() == !was_enabled, "and the switch reads back");
    shadow::set_map_caching_enabled(was_enabled);
    check(shadow::get_cached_maps_epoch() == initial + 3, "switching back moves it again");
}

/// A light of @p type whose maps are its own (the moments of VSM never go into the shadow atlas).
auto make_shadow_light(light_type type) -> light
{
    light result;
    result.type = type;
    result.casts_shadows = true;
    result.shadow_params.type = sm_impl::vsm;
    result.point_shadow_params.stencil_pack = false;
    return result;
}

/// Renders @p l's maps for a camera at @p eye with nothing in reach, which clears them, and returns the render pass ids
/// that took.
auto render_empty_maps(shadow::shadowmap_generator& generator,
                       const light& l,
                       const math::vec3& eye = math::vec3(0.0f, 0.0f, 0.0f)) -> uint32_t
{
    camera cam;
    cam.set_viewport_size({640, 360});
    cam.look_at(eye, eye + math::vec3(0.0f, 0.0f, 1.0f));
    generator.update(cam, l, math::transform{});
    const uint32_t first = gfx::render_pass::get_pass_count();
    model_render_records records;
    generator.generate_shadowmaps({}, records, cam);
    return gfx::render_pass::get_pass_count() - first;
}

void test_a_light_has_maps_while_it_draws_shadows()
{
    std::printf("a light has shadow maps from the first view that draws them until it casts none\n");
    const auto resources = std::make_shared<shadow::shadow_resources>();
    const auto settings = make_shadow_light(light_type::directional);
    light_component sun;
    sun.set_light(settings);
    check(sun.get_shadowmap_generator() == nullptr, "a light no view has drawn yet has none");

    auto& generator = sun.acquire_shadowmap_generator(resources);
    check(sun.get_shadowmap_generator() == &generator, "the first view makes them");
    check(&sun.acquire_shadowmap_generator(resources) == &generator, "and the later ones take the same");
    check_eq(resources.use_count(), 2L, "they hold on to what every light shares");

    check(sun.find_shadow_map() == nullptr, "they hold nothing to read before a view renders them");
    render_empty_maps(generator, settings);
    check(sun.find_shadow_map() == &generator, "and are read once one did");
    auto shadowless = settings;
    shadowless.shadow_params.strength = 0.0f;
    sun.set_light(shadowless);
    check(sun.find_shadow_map() == nullptr, "but not while the light's shadows take nothing away");

    sun.release_shadowmap_generator();
    check(sun.get_shadowmap_generator() == nullptr, "a light that casts none frees them");
    check_eq(resources.use_count(), 1L, "with their hold on what every light shares");
}

void test_a_light_frees_maps_that_no_longer_fit()
{
    std::printf("a light whose settings need other shadow maps frees the ones it has, in view or not\n");
    const auto resources = std::make_shared<shadow::shadow_resources>();
    const auto settings = make_shadow_light(light_type::point);
    const auto keeps_maps = [&](const auto& change)
    {
        light_component lamp;
        lamp.set_light(settings);
        lamp.acquire_shadowmap_generator(resources);
        auto changed = settings;
        change(changed);
        lamp.set_light(changed);
        return lamp.get_shadowmap_generator() != nullptr;
    };
    check(!keeps_maps([](light& l) { l.type = light_type::spot; }), "another light type needs others");
    check(!keeps_maps([](light& l) { l.shadow_params.type = sm_impl::pcf; }), "another shadow type needs others");
    check(!keeps_maps([](light& l) { l.shadow_params.resolution = sm_resolution::low; }), "so does another resolution");
    check(!keeps_maps([](light& l) { l.directional_shadow_params.num_splits = 2; }), "and another cascade count");
    check(keeps_maps([](light& l) { l.intensity *= 2.0f; }), "a brighter light keeps its maps");
    check(keeps_maps([](light& l) { l.shadow_params.bias += 1.0f; }), "and so does one with another bias");
}

void test_maps_take_the_passes_they_need()
{
    std::printf("a light's maps take render passes only for what they render\n");
    gfx::render_pass::reset();
    const auto resources = std::make_shared<shadow::shadow_resources>();
    shadow::shadowmap_generator spot(resources);
    check_eq(render_empty_maps(spot, make_shadow_light(light_type::spot)), 1u, "a spot light's map is one pass");
    check_eq(render_empty_maps(spot, make_shadow_light(light_type::spot)), 0u, "a map that did not change takes none");

    shadow::shadowmap_generator point(resources);
    check_eq(render_empty_maps(point, make_shadow_light(light_type::point)),
             5u,
             "a point light's map is a clear and four faces");

    auto sun = make_shadow_light(light_type::directional);
    for(uint8_t splits = 1; splits <= 4; ++splits)
    {
        sun.directional_shadow_params.num_splits = splits;
        shadow::shadowmap_generator cascades(resources);
        check_eq(render_empty_maps(cascades, sun), uint32_t(splits), "the sun's maps are one pass a cascade");
    }
    const uint32_t counts_out_of_range[][2] = {{0u, 1u}, {6u, 4u}};
    for(const auto& [stored, rendered] : counts_out_of_range)
    {
        sun.directional_shadow_params.num_splits = uint8_t(stored);
        shadow::shadowmap_generator cascades(resources);
        check_eq(render_empty_maps(cascades, sun), rendered, "a cascade count out of range renders the nearest one");
    }
    sun.directional_shadow_params.num_splits = 4;
    // Within what every cascade may lie off the view (cascade_slack_share), then past that of the near ones and within the far ones'.
    shadow::shadowmap_generator cascades(resources);
    render_empty_maps(cascades, sun);
    check_eq(render_empty_maps(cascades, sun, math::vec3(0.02f, 0.0f, 0.02f)), 0u, "a camera that moves a little keeps every map");
    const uint32_t moved = render_empty_maps(cascades, sun, math::vec3(1.0f, 0.0f, 1.0f));
    std::printf("  %u of 4 cascades render after a step of the camera\n", moved);
    check(moved > 0u && moved < 4u, "only the cascades that render take a pass");
    gfx::render_pass::reset();
}

void test_lights_past_the_last_passes_go_unshadowed()
{
    std::printf("a light the frame has no render passes for goes unshadowed until there are some\n");
    gfx::render_pass::reset();
    while(gfx::render_pass::can_spare_passes(1))
    {
        const gfx::render_pass pass("Shadow Passes Test");
    }
    const uint32_t frame = gfx::get_render_frame();
    const auto resources = std::make_shared<shadow::shadow_resources>();
    shadow::shadowmap_generator local(resources);
    const auto point = make_shadow_light(light_type::point);
    check_eq(render_empty_maps(local, point), 0u, "a local light takes none of a run's own passes");
    check(local.is_out_of_passes() && !local.has_shadow_map(), "it has no map to sample");
    check(!local.already_resolved() && local.is_settled_this_frame(), "and no later view of the frame tries again");

    shadow::shadowmap_generator sun(resources);
    check(render_empty_maps(sun, make_shadow_light(light_type::directional)) > 0u, "the sun renders");
    check(sun.has_shadow_map(), "and keeps its shadows");
    check_eq(gfx::get_render_frame(), frame, "no light splits the frame");

    gfx::frame();
    gfx::render_pass::reset();
    check(!local.is_settled_this_frame(), "the next frame tries again");
    check(!local.has_shadow_map(), "and has no map to sample until it did");
    check_eq(render_empty_maps(local, point), 5u, "the light renders in a frame that has passes for it");
    check(!local.is_out_of_passes() && local.has_shadow_map(), "and has its shadows back");
    gfx::render_pass::reset();
}

void test_a_light_finds_the_casters_of_its_views()
{
    std::printf("the index gives a light the casters, and the views of each, that its test of every box does\n");
    std::mt19937 random(23u);
    std::uniform_real_distribution<float> place(-120.0f, 120.0f);
    std::uniform_real_distribution<float> size(0.05f, 2.0f);
    indexed_boxes boxes;
    for(int i = 0; i < 6000; ++i)
    {
        const float x = place(random);
        const float y = place(random) * 0.1f;
        const math::vec3 center(x, y, place(random));
        const math::vec3 extents(i % 500 == 0 ? 90.0f : size(random));
        boxes.add({center - extents, center + extents});
    }
    boxes.refresh();
    check(boxes.keep_up(), "the index finds an order for them");

    static_assert(spatial::group_test<shadow::caster_test>);
    const auto resources = std::make_shared<shadow::shadow_resources>();
    camera cam;
    cam.set_viewport_size({640, 360});
    cam.look_at(math::vec3(-20.0f, 6.0f, -40.0f), math::vec3(0.0f));
    math::transform tilted;
    tilted.set_rotation_euler_degrees({40.0f, 30.0f, 0.0f});
    for(const auto type : {light_type::directional, light_type::point, light_type::spot})
    {
        shadow::shadowmap_generator generator(resources);
        generator.update(cam, make_shadow_light(type), tilted);
        const auto test = generator.make_caster_test(cam);
        spatial::slot_hits hits;
        boxes.index.query(test, hits);
        std::vector<uint8_t> found(boxes.bounds.size(), 0);
        hits.for_each(
            [&](uint32_t slot, uint8_t view_mask)
            {
                found[slot] = view_mask;
            });
        size_t caster_count = 0;
        size_t difference_count = 0;
        for(uint32_t slot = 0; slot < boxes.bounds.size(); ++slot)
        {
            const uint8_t expected = test(boxes.bounds[slot]);
            caster_count += expected != 0 ? 1 : 0;
            difference_count += found[slot] != expected ? 1 : 0;
        }
        const std::string name = "light type " + std::to_string(int(type));
        std::printf("  %s: %zu of %zu boxes cast\n", name.c_str(), caster_count, boxes.bounds.size());
        check(caster_count > 0 && caster_count < boxes.bounds.size(), name + ": some cast and some do not");
        check_eq(difference_count, size_t(0), name + ": every box has the views its own test gives it");
    }
}

void test_statistics_count_the_casters_a_map_draws()
{
    std::printf("the statistics count the casters a light's map draws, not the ones a reused map shows\n");
    gfx::render_pass::reset();
    scene scn("shadow caster counts");
    model cube;
    cube.set_lod(publish_mesh("engine:/embedded/shadow_caching_test/caster", make_shape_data(mesh_shape_kind::cube)), 0);
    cube.set_shared_material(make_shared_material("caster"), 0);
    for(const auto& position : {math::vec3(0.0f, 0.0f, 3.0f), math::vec3(0.5f, 0.0f, 4.0f), math::vec3(0.0f, 0.0f, -3.0f)})
    {
        add_model_entity(scn, "Caster", position, cube);
    }
    model_system system;

    const auto resources = std::make_shared<shadow::shadow_resources>();
    shadow::shadowmap_generator lamp(resources);
    // Shines along +z from the origin.
    auto settings = make_shadow_light(light_type::spot);
    settings.spot_data.set_range(20.0f);
    camera cam;
    cam.set_viewport_size({640, 360});
    cam.look_at(math::vec3(0.0f, 0.0f, -8.0f), math::vec3(0.0f, 0.0f, 1.0f));
    const auto render = [&]()
    {
        gfx::frame();
        gfx::render_pass::reset();
        system.on_frame_before_render(scn, frame_times{});
        rendering::pipeline_stats stats;
        lamp.update(cam, settings, math::transform{});
        auto& records = model_render_records::get_current(*scn.registry);
        spatial::slot_hits hits;
        records.get_index().query(lamp.make_caster_test(cam), hits);
        shadow::shadow_map_models_t casters;
        hits.for_each(
            [&](uint32_t slot, uint8_t view_mask)
            {
                const auto entity = scn.create_handle(records.get_entity(slot));
                casters.push_back({entity, records.find(slot)->world_bounds, nullptr, nullptr, slot, view_mask});
            });
        check_eq(casters.size(), size_t(2), "the light's test finds the two cubes in front of it");
        lamp.generate_shadowmaps(casters, records, cam, &stats);
        return std::make_pair(stats, lamp.count_held_casters(casters));
    };
    const auto [first, first_held] = render();
    check_eq(first.drawn_shadow_casters, 2u, "the map draws the two cubes in front of the light");
    check_eq(first_held, 2u, "and holds them, not the one behind it");
    const auto [reused, reused_held] = render();
    check_eq(reused.shadow_maps_reused, 1u, "nothing changed: the map is reused");
    check_eq(reused.drawn_shadow_casters, 0u, "so it draws none");
    check_eq(reused_held, 2u, "and still holds both, which culling did not turn down");
    gfx::render_pass::reset();
}

void run_shadow_pass_cases()
{
    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    if(!gfx::init(init))
    {
        check(false, "bgfx initialises on the Noop renderer");
        gfx::shutdown();
        return;
    }
    RUN_CASE(test_a_light_has_maps_while_it_draws_shadows());
    RUN_CASE(test_a_light_frees_maps_that_no_longer_fit());
    RUN_CASE(test_maps_take_the_passes_they_need());
    RUN_CASE(test_lights_past_the_last_passes_go_unshadowed());
    RUN_CASE(test_a_light_finds_the_casters_of_its_views());
    RUN_CASE(test_statistics_count_the_casters_a_map_draws());
    gfx::shutdown();
}

/// The Shadow Distance is measured along the view of the camera the cascades are placed around, in whichever camera's
/// image the shadows are read.
void test_depth_is_the_placing_cameras()
{
    std::printf("test_depth_is_the_placing_cameras\n");
    camera placing;
    placing.look_at(math::vec3(1200.0f, 30.0f, -840.0f), math::vec3(1190.0f, 22.0f, -790.0f));
    const auto axis = shadow::view_depth_axis::of(placing);
    const math::mat4 view = placing.get_view_relative().get_matrix();
    check(axis.make_row(placing.get_position()) == math::vec4(view[0][2], view[1][2], view[2][2], 0.0f),
          "in the placing camera's own image the depth is its view's, bit for bit");
    // Another camera's image gives its receivers as offsets from where that camera stands.
    const math::vec3 origin(1100.0f, 90.0f, -900.0f);
    const math::vec4 row = axis.make_row(origin);
    float worst = 0.0f;
    const std::array offsets{math::vec3(0.0f), math::vec3(80.0f, -70.0f, 60.0f), math::vec3(-15.0f, 4.0f, 300.0f)};
    for(const auto& offset : offsets)
    {
        const math::vec3 from_placing = origin + offset - placing.get_position();
        const float expected = (view * math::vec4(from_placing, 1.0f)).z;
        worst = std::max(worst, std::abs(math::dot(row, math::vec4(offset, 1.0f)) - expected));
    }
    check(worst < 1e-3f,
          "in another camera's image it is still the placing camera's (worst " + std::to_string(worst) + " m)");
}

void run_shadow_caching_suite(rtti::context& ctx)
{
    RUN_CASE(test_materials_revisions());
    RUN_CASE(test_held_view());
    RUN_CASE(test_change_stamps());
    RUN_CASE(test_model_swap_stamps());
    RUN_CASE(test_material_reload_stamps());
    RUN_CASE(test_cached_maps_epoch());
    run_shadow_pass_cases();
    RUN_CASE(test_depth_is_the_placing_cameras());
}

} // namespace

REGISTER_TEST_SUITE("shadow caching", run_shadow_caching_suite)
