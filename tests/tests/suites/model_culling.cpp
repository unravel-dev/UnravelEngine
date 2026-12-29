/*
 * Validation suite for culling models from their packed records (model_render_records).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "model culling"
 *
 * A record is a copy of what the model component and its model say, so everything here holds what the culls find
 * against the components themselves:
 *   - a view finds the models that are active, enabled, on its layers, large enough and in its frustum, in a scene small
 *     enough to cull on one thread and in one large enough to cull on many;
 *   - a model edited, added, removed or put to sleep after the frame's walk is seen as it is now;
 *   - the shadow casters are the enabled models that cast, with the bounds, the last change and the level of detail
 *     their model gives;
 *   - a model that comes into a view takes its level of detail at once, one that stays in it fades to another, by one
 *     step a frame however often the frame culls for the camera;
 *   - the walk has the boxes the views search put in order on another thread, and takes that order;
 *   - the statistics count every model with something to draw once, as visible or as culled.
 *
 * Headless safe: the meshes keep their vertices in system memory, and the pipeline that culls is never initialized.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"

#include <engine/ecs/components/layer_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_shape.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/threading/threader.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{

/// More models than the culls and the record writes share between threads.
constexpr int MANY_MODELS = 6000;
constexpr int FEW_MODELS = 400;

constexpr int CULL_TEST_LAYER = 1 << 5;

/// A pipeline that renders nothing: only its culling is asked.
class culling_pipeline : public rendering::pipeline
{
public:
    auto run_pipeline(scene& /*scn*/,
                      const camera& /*camera*/,
                      gfx::render_view& /*render_view*/,
                      delta_t /*dt*/,
                      const run_params& /*params*/,
                      const rendering::culling_view& /*culling*/) -> gfx::frame_buffer::ptr override
    {
        return {};
    }

    void run_pipeline(const gfx::frame_buffer::ptr& /*output*/,
                      scene& /*scn*/,
                      const camera& /*camera*/,
                      gfx::render_view& /*render_view*/,
                      delta_t /*dt*/,
                      const run_params& /*params*/,
                      const rendering::culling_view& /*culling*/) override
    {
    }

    void set_debug_pass(int /*pass*/) override
    {
    }
};

/// A cube of one unit, published once.
auto get_culled_mesh() -> asset_handle<mesh>
{
    static const asset_handle<mesh> cube =
        publish_mesh("engine:/embedded/model_culling_test/cube", make_shape_data(mesh_shape_kind::cube));
    return cube;
}

/// A model of @p level_count levels, each the cube.
auto make_culled_model(uint32_t level_count) -> model
{
    model result;
    for(uint32_t level = 0; level < level_count; ++level)
    {
        result.set_lod(get_culled_mesh(), level);
    }
    return result;
}

auto add_culled_model(scene& scn, const math::vec3& position, uint32_t level_count = 1) -> entt::handle
{
    return add_model_entity(scn, "Model", position, make_culled_model(level_count));
}

/// A camera at the origin that looks along +z.
auto make_culling_camera() -> camera
{
    camera result;
    result.set_viewport_size({1280, 720});
    result.set_fov(60.0f);
    result.set_far_clip(500.0f);
    result.look_at(math::vec3(0.0f), math::vec3(0.0f, 0.0f, 1.0f));
    return result;
}

/// Whether @p bounds cover less of the view's height than the model's cull screen size asks for.
auto is_below_cull_size(const model& drawn, const math::bbox& bounds, const camera& cam) -> bool
{
    return bounds.is_populated() &&
           2.0f * std::sqrt(compute_bounds_screen_radius_squared(bounds, cam)) < drawn.get_cull_screen_size();
}

/// What a cull must find, read from the components: the rule the records are a copy of.
auto find_expected_visible(scene& scn,
                           const camera& cam,
                           rendering::pipeline::visibility_flags query,
                           const layer_mask& mask) -> std::vector<entt::entity>
{
    std::vector<entt::entity> expected;
    scn.registry->view<transform_component, model_component, layer_component, active_component>().each(
        [&](auto entity, auto&& /*transform*/, model_component& model_comp, const layer_component& layer, auto&& /*active*/)
        {
            const auto& drawn = model_comp.get_drawn_model();
            const auto& bounds = model_comp.get_world_bounds();
            const bool is_asked = (layer.layers.mask & mask.mask) != 0 && model_comp.is_enabled() &&
                                  ((query & rendering::pipeline::is_static) == 0 || model_comp.is_static()) &&
                                  ((query & rendering::pipeline::is_shadow_caster) == 0 || model_comp.casts_shadow());
            if(is_asked && drawn.is_valid() && bounds.is_populated() && !is_below_cull_size(drawn, bounds, cam) &&
               cam.get_frustum().test_aabb(bounds))
            {
                expected.push_back(entity);
            }
        });
    std::sort(expected.begin(), expected.end());
    return expected;
}

auto find_visible(culling_pipeline& pipeline,
                  scene& scn,
                  const camera& cam,
                  rendering::pipeline::visibility_flags query,
                  const layer_mask& mask,
                  rendering::pipeline_stats* counts = nullptr) -> std::vector<entt::entity>
{
    std::vector<entt::entity> visible;
    const gfx::render_view rview;
    for(const auto& found : pipeline.gather_visible_models(scn, {cam, mask, rview}, query, delta_t(0.016f), counts))
    {
        visible.push_back(found.entity.entity());
    }
    std::sort(visible.begin(), visible.end());
    return visible;
}

/// Checks the camera's cull for every query and a few masks; returns how many models the plainest one found.
auto check_visible(culling_pipeline& pipeline, scene& scn, const camera& cam, const std::string& when) -> size_t
{
    const layer_mask everything{layer_reserved::everything_layer};
    for(const uint32_t query : {uint32_t(rendering::pipeline::not_specified),
                                uint32_t(rendering::pipeline::is_static),
                                uint32_t(rendering::pipeline::is_shadow_caster)})
    {
        for(const layer_mask& mask : {everything, layer_mask{CULL_TEST_LAYER}, layer_mask{layer_reserved::nothing_layer}})
        {
            check(find_visible(pipeline, scn, cam, query, mask) == find_expected_visible(scn, cam, query, mask),
                  when + ": the view finds the models the components say (query " + std::to_string(query) + ", mask " +
                      std::to_string(mask.mask) + ")");
        }
    }
    return find_expected_visible(scn, cam, rendering::pipeline::not_specified, everything).size();
}

/// Checks the shadow casters and what their records say against their components.
void check_casters(scene& scn, const camera& cam, const std::string& when)
{
    const layer_mask mask{layer_reserved::everything_layer};
    std::vector<entt::entity> expected;
    scn.registry->view<model_component, active_component>().each(
        [&](auto entity, const model_component& model_comp, auto&& /*active*/)
        {
            if(model_comp.is_enabled() && model_comp.casts_shadow() && model_comp.get_drawn_model().is_valid())
            {
                expected.push_back(entity);
            }
        });
    std::vector<entt::entity> casters;
    const auto& records = model_render_records::get_current(*scn.registry);
    uint32_t wrong_records = 0;
    uint32_t wrong_levels = 0;
    for(uint32_t slot = 0; slot < records.get_slot_count(); ++slot)
    {
        const auto* record = records.find(slot);
        if(record == nullptr || !record->casts_shadow_on(mask))
        {
            continue;
        }
        const auto entity = scn.create_handle(records.get_entity(slot));
        casters.push_back(entity.entity());
        const auto& model_comp = entity.get<model_component>();
        const auto& drawn = model_comp.get_drawn_model();
        const auto& bounds = model_comp.get_world_bounds();
        const bool is_same = record->world_bounds == bounds && record->is_static == model_comp.is_static() &&
                             record->shadow_change_frame ==
                                 model_comp.get_change_stamps().get_last_change(render_interest::shadow_caster);
        wrong_records += is_same ? 0 : 1;
        const float radius = compute_bounds_screen_radius_squared(bounds, cam);
        const bool is_same_level = records.pick_lod(slot, cam, radius, 1.0f) == drawn.compute_lod_index(bounds, cam, 1.0f);
        const bool is_same_size = record->is_too_small(radius) == is_below_cull_size(drawn, bounds, cam);
        wrong_levels += is_same_level && is_same_size ? 0 : 1;
    }
    check_eq(records.count_shadow_casters(mask), uint32_t(casters.size()), when + ": the statistics count every caster");
    std::sort(expected.begin(), expected.end());
    std::sort(casters.begin(), casters.end());
    check(casters == expected, when + ": the shadow casters are the enabled models that cast");
    check(wrong_records == 0, when + ": every caster's record says what its component does");
    check(wrong_levels == 0, when + ": every caster's record picks the level and the size limit its model does");
}

/// A scene of models around the camera with every property a cull reads set at random.
void add_random_models(scene& scn, int count, std::mt19937& random)
{
    std::uniform_real_distribution<float> place(-120.0f, 120.0f);
    std::uniform_int_distribution<int> die(0, 9);
    for(int i = 0; i < count; ++i)
    {
        auto entity = add_culled_model(scn, math::vec3(place(random), place(random), place(random)), 1u + uint32_t(die(random)));
        auto& model_comp = entity.get<model_component>();
        auto& transform = entity.get<transform_component>();
        // From too small to be drawn to several units.
        transform.set_scale_local(math::vec3(die(random) < 2 ? 0.05f : 0.5f * float(1 + die(random))));
        model_comp.set_enabled(die(random) != 0);
        model_comp.set_static(die(random) < 5);
        model_comp.set_casts_shadow(die(random) < 7);
        if(die(random) < 3)
        {
            entity.get<layer_component>().layers.mask = CULL_TEST_LAYER;
        }
        auto changed = model_comp.get_model();
        switch(die(random))
        {
            case 0:
                changed.set_lod_override_enabled(true);
                changed.set_lod_override_level(2);
                break;
            case 1:
                changed.set_lod_selection_bias(1.5f);
                break;
            case 2:
                changed.set_lod_screen_sizes({0.8f, 0.1f, 0.4f, 0.01f});
                break;
            case 3:
                changed.set_cull_screen_size(0.1f);
                break;
            case 4:
                changed = model{};
                break;
            default:
                break;
        }
        model_comp.set_model(changed);
        transform.set_active(die(random) != 0);
    }
}

void test_random_scene(int count, const std::string& name)
{
    std::printf("test_random_scene: %s\n", name.c_str());
    scene scn("model culling");
    std::mt19937 random(7u);
    add_random_models(scn, count, random);
    model_system system;
    system.on_frame_before_render(scn, frame_times{});
    culling_pipeline pipeline;
    const auto cam = make_culling_camera();
    const size_t visible = check_visible(pipeline, scn, cam, name);
    check(visible > 10 && visible < size_t(count) / 2, name + ": the camera sees some models and not others");
    check_casters(scn, cam, name);

    // Holes in the pool, and new models in some of them.
    int removed = 0;
    std::vector<entt::handle> doomed;
    for(const auto entity : scn.registry->view<model_component>())
    {
        if(++removed % 3 == 0)
        {
            doomed.push_back(scn.create_handle(entity));
        }
    }
    for(auto& entity : doomed)
    {
        scene::destroy_entity(entity);
    }
    check_visible(pipeline, scn, cam, name + ", a third destroyed after the walk");
    check_casters(scn, cam, name + ", a third destroyed after the walk");
    add_random_models(scn, count / 6, random);
    system.on_frame_before_render(scn, frame_times{});
    check_visible(pipeline, scn, cam, name + ", others added");
    check_casters(scn, cam, name + ", others added");
}

void test_changes_after_the_walk()
{
    std::printf("test_changes_after_the_walk\n");
    scene scn("model culling changes");
    model_system system;
    culling_pipeline pipeline;
    const auto cam = make_culling_camera();
    auto first = add_culled_model(scn, math::vec3(0.0f, 0.0f, 10.0f));
    auto second = add_culled_model(scn, math::vec3(2.0f, 0.0f, 10.0f));
    system.on_frame_before_render(scn, frame_times{});
    check(check_visible(pipeline, scn, cam, "two models") == 2, "both models are in view");

    first.get<model_component>().set_enabled(false);
    check(check_visible(pipeline, scn, cam, "one disabled after the walk") == 1, "the disabled model is not drawn");
    check_casters(scn, cam, "one disabled after the walk");
    first.get<model_component>().set_enabled(true);
    second.get<model_component>().set_casts_shadow(false);
    check(check_visible(pipeline, scn, cam, "enabled again") == 2, "it is drawn again");
    check_casters(scn, cam, "the other one stopped casting");
    second.get<transform_component>().set_active(false);
    check(check_visible(pipeline, scn, cam, "one put to sleep") == 1, "an inactive model is not drawn");
    second.get<transform_component>().set_active(true);
    check(check_visible(pipeline, scn, cam, "woken up") == 2, "an active one is");
    first.get<model_component>().set_model(model{});
    check(check_visible(pipeline, scn, cam, "one without its mesh") == 1, "a model without a mesh is not drawn");
    first.remove<model_component>();
    check(check_visible(pipeline, scn, cam, "one removed") == 1, "a removed component draws nothing");

    // Never measured: it draws once the next walk gave it bounds.
    add_culled_model(scn, math::vec3(-2.0f, 0.0f, 10.0f));
    check(check_visible(pipeline, scn, cam, "one added after the walk") == 1, "a new model has no bounds yet");
    system.on_frame_before_render(scn, frame_times{});
    check(check_visible(pipeline, scn, cam, "one added, walked") == 2, "the next walk measures it");

    // No walk at all: the records are made for the view that asks.
    scene unwalked("model culling unwalked");
    auto placed = add_culled_model(unwalked, math::vec3(0.0f, 0.0f, 10.0f));
    placed.get<model_component>().update_world_bounds(placed.get<transform_component>().get_transform_global());
    check(check_visible(pipeline, unwalked, cam, "a scene no walk saw") == 1, "its model is found all the same");
}

/// How many boxes a search in @p reach meters around a place of @p scn's models tests.
auto count_box_tests(scene& scn, float reach) -> size_t
{
    size_t test_count = 0;
    spatial::slot_hits hits;
    model_render_records::get_current(*scn.registry)
        .get_index()
        .query(
            [&](const math::bbox& bounds)
            {
                ++test_count;
                return math::length(bounds.closest_point(math::vec3(50.0f)) - math::vec3(50.0f)) <= reach;
            },
            hits);
    return test_count;
}

void test_the_walk_puts_the_index_in_order()
{
    std::printf("test_the_walk_puts_the_index_in_order\n");
    scene scn("model culling order");
    std::mt19937 random(11u);
    add_random_models(scn, MANY_MODELS, random);
    model_system system;
    system.on_frame_before_render(scn, frame_times{});
    const size_t at_first = count_box_tests(scn, 5.0f);
    // The order is found on another thread, and taken by the walk after.
    size_t in_order = at_first;
    wait_until(
        [&]()
        {
            // Runs the pool's jobs in the single-threaded mode.
            engine::context().get_cached<threader>().process();
            system.on_frame_before_render(scn, frame_times{});
            in_order = count_box_tests(scn, 5.0f);
            return in_order * 4 <= at_first;
        },
        std::chrono::seconds(20),
        "a small search tests far fewer boxes once the models are in order");
    std::printf("  a small search tests %zu boxes at first, %zu in order\n", at_first, in_order);
    culling_pipeline pipeline;
    check_visible(pipeline, scn, make_culling_camera(), "in order");
    check_casters(scn, make_culling_camera(), "in order");
}

/// What the statistics count of the cull of @p scn's models on the layers of @p mask by @p cam.
auto count_cull(culling_pipeline& pipeline, scene& scn, const camera& cam, const layer_mask& mask) -> rendering::pipeline_stats
{
    rendering::pipeline_stats stats;
    find_visible(pipeline, scn, cam, rendering::pipeline::not_specified, mask, &stats);
    return stats;
}

void test_statistics_count_every_model_once()
{
    std::printf("test_statistics_count_every_model_once\n");
    const auto surface = publish_asset<material>("engine:/embedded/model_culling_test/surface", make_standard_material({}));
    scene scn("model culling counts");
    auto drawn = make_culled_model(1);
    drawn.set_shared_material(surface, 0);
    const auto add_drawn = [&](const math::vec3& position)
    {
        return add_model_entity(scn, "Drawn", position, drawn);
    };
    add_drawn(math::vec3(0.0f, 0.0f, 10.0f));
    auto side = add_drawn(math::vec3(2.0f, 0.0f, 10.0f));
    add_drawn(math::vec3(0.0f, 0.0f, -10.0f));
    // Too small, though in the frustum.
    add_drawn(math::vec3(0.0f, 0.0f, 20.0f)).get<transform_component>().set_scale_local(math::vec3(0.001f));
    // Neither drawn nor culled: one has nothing to draw, one is disabled.
    add_culled_model(scn, math::vec3(-2.0f, 0.0f, 10.0f));
    add_drawn(math::vec3(-3.0f, 0.0f, 10.0f)).get<model_component>().set_enabled(false);
    side.get<layer_component>().layers.mask = CULL_TEST_LAYER;
    model_system system;
    system.on_frame_before_render(scn, frame_times{});

    culling_pipeline pipeline;
    const auto cam = make_culling_camera();
    const auto all = count_cull(pipeline, scn, cam, layer_mask{layer_reserved::everything_layer});
    check_eq(all.visible_models, 2u, "two models are in view");
    check_eq(all.culled_models, 2u, "one behind the camera and one too small are culled");
    check_eq(all.visible_submeshes, 2u, "with a submesh each");
    check_eq(all.culled_submeshes, 2u, "with a submesh each");
    const auto one_layer = count_cull(pipeline, scn, cam, layer_mask{CULL_TEST_LAYER});
    check(one_layer.visible_models == 1 && one_layer.culled_models == 0, "a model on a layer the view leaves out is not culled");

    rendering::pipeline_stats both;
    both.add_stats(all);
    both.add_stats(one_layer);
    check(both.visible_models == 3 && both.culled_models == 2 && both.visible_submeshes == 3 && both.culled_submeshes == 2,
          "the counts of two cameras add up");
}

void test_level_switches_match_the_model()
{
    std::printf("test_level_switches_match_the_model\n");
    const auto cam = make_culling_camera();
    const std::vector<std::vector<float>> sizes{{}, {0.5f}, {1.0f, 0.5f, 0.25f, 0.1f}, {0.2f, 0.9f, 0.0f}, {1.0f, 0.3f, 0.3f, 0.3f}};
    uint32_t differences = 0;
    for(uint32_t levels = 1; levels <= lod_switches::MAX_LEVELS + 1; ++levels)
    {
        for(const auto& own_sizes : sizes)
        {
            auto drawn = make_culled_model(levels);
            drawn.set_lod_screen_sizes(own_sizes);
            // A model's own bias is part of the copy.
            drawn.set_lod_selection_bias(own_sizes.size() == 1 ? 1.0f : 0.0f);
            const auto switches = drawn.get_lod_switches();
            check(switches.level_count == (levels <= lod_switches::MAX_LEVELS ? levels : 0u),
                  std::to_string(levels) + " levels: the copy holds them, or says that it cannot");
            for(float distance = 0.5f; switches.level_count != 0 && distance < 2000.0f; distance *= 1.07f)
            {
                const math::bbox box(math::vec3(-0.5f, -0.5f, distance - 0.5f), math::vec3(0.5f, 0.5f, distance + 0.5f));
                for(const float bias : {0.0f, 1.0f, 2.5f, -1.0f})
                {
                    const uint32_t picked = switches.pick(compute_bounds_screen_radius_squared(box, cam), bias);
                    differences += picked == drawn.compute_lod_index(box, cam, bias) ? 0 : 1;
                }
            }
        }
    }
    check(differences == 0, "every level is the one the model picks, at every size and bias");
    auto forced = make_culled_model(3);
    forced.set_lod_override_enabled(true);
    check(forced.get_lod_switches().level_count == 0, "a model with a level override is asked itself");
}

void test_levels_fade_only_while_in_view()
{
    std::printf("test_levels_fade_only_while_in_view\n");
    scene scn("model culling levels");
    auto entity = add_culled_model(scn, math::vec3(0.0f, 0.0f, 40.0f), 3);
    auto& model_comp = entity.get<model_component>();
    auto& transform = entity.get<transform_component>();
    auto fading = model_comp.get_model();
    fading.set_lod_transition_time(model::seconds_t(0.5f));
    fading.set_cull_screen_size(0.0f);
    model_comp.set_model(fading);
    const auto cam = make_culling_camera();
    const auto move_to = [&](float distance)
    {
        transform.set_position_global(math::vec3(0.0f, 0.0f, distance));
        model_comp.update_world_bounds(transform.get_transform_global());
        return model_comp.get_drawn_model().compute_lod_index(model_comp.get_world_bounds(), cam);
    };
    constexpr float dt = 0.1f;

    const uint32_t far_level = move_to(40.0f);
    check(far_level > 0, "far away the model draws a coarser level");
    const auto* first = model_comp.update_view_lod(cam, 100, dt);
    check(first != nullptr && first->current_lod_index == far_level && first->target_lod_index == far_level,
          "a model new to the view takes its level at once");

    const uint32_t near_level = move_to(1.0f);
    check(near_level < far_level, "close by it draws a finer one");
    const auto* fades = model_comp.update_view_lod(cam, 101, dt);
    check(fades->current_lod_index == far_level && fades->target_lod_index == near_level && fades->current_time > 0.0f,
          "a model in the view fades to it");
    // Two views of a frame may cull for one camera: a scene view that shows what the game's camera culls, and the game's.
    const float faded = fades->current_time;
    const auto* again = model_comp.update_view_lod(cam, 101, dt);
    check(again->target_lod_index == near_level && again->current_time == faded, "a second cull of the frame fades it no further");
    check(model_comp.update_view_lod(cam, 102, dt)->current_time > faded, "the next frame does");
    const auto* skipped = model_comp.update_view_lod(cam, 105, dt);
    check(skipped->current_lod_index == far_level && skipped->target_lod_index == near_level,
          "a view that skipped a few frames goes on fading");
    const auto* returned = model_comp.update_view_lod(cam, 200, dt);
    check(returned->current_lod_index == near_level && returned->target_lod_index == near_level && returned->current_time == 0.0f,
          "a model that comes back after a while has nothing to fade from");
}

void run_model_culling_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_random_scene(FEW_MODELS, "a small scene"));
    RUN_CASE(test_random_scene(MANY_MODELS, "a large scene"));
    RUN_CASE(test_the_walk_puts_the_index_in_order());
    RUN_CASE(test_changes_after_the_walk());
    RUN_CASE(test_statistics_count_every_model_once());
    RUN_CASE(test_level_switches_match_the_model());
    RUN_CASE(test_levels_fade_only_while_in_view());
}

} // namespace

REGISTER_TEST_SUITE("model culling", run_model_culling_suite)
