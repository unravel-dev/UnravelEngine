/*
 * Validation suite for the CPU side of render culling and batching.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "render culling"
 *
 * Pins the 2026-09 shadow culling work:
 *   - light::compute_world_bounds_sphere answers in WORLD space and sits on the cone axis (the
 *     old bounds were offset along the world direction and then rotated by the light transform
 *     a second time, which moved a rotated spot light's culling volume off its cone);
 *   - spot angles are FULL cone angles, so the bounding sphere is built from half of them;
 *   - shadow_reach drops a caster whose shadow cannot reach the view, at the granularity the
 *     geometry has: the cascades cannot do this themselves because their light-space depth
 *     range spans the whole shadow distance in both directions;
 *   - compute_shadow_view_mask keeps the nested-cascade rule of the loops it replaced (a caster
 *     fully inside a cascade is not drawn into the next one), at model AND submesh
 *     granularity - checked case by case and against a verbatim copy of the old loop over
 *     thousands of random boxes; with what a cascade leaves out less the lighting's edge band, a caster
 *     inside a cascade but in its band is drawn into the next one too;
 *   - holds_shadow_view_mask says so only of models whose submeshes all cast where the model does;
 *   - batch_collector_t recycles its group slots: same grouping and counts as the node-based
 *     map it replaced, no stale instances or asset references after clear(), and the instance
 *     storage of a recycled slot is reused instead of reallocated;
 *   - a transform that mirrors a submesh (an odd number of negative scale axes) culls its other faces: the pose
 *     flags it, and mirrored and plain copies of one mesh go into batches of their own, shadows included.
 *
 * Headless safe: the collector only hashes and compares the pointers inside a key, so the
 * keys here carry addresses that are never dereferenced.
 */

#include "../tests.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/light.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/model_draw_parts.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/shadow.h>
#include <engine/rendering/submesh_pose_writer.h>

#include <graphics/graphics.h>
#include <graphics/vertex_decl.h>
#include <math/math.h>
#include <math/matrix_scale.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{

constexpr float BOUNDS_TOLERANCE = 1.0e-4f;
/// First fake mesh address; spaced like real heap blocks so the low bits carry no entropy.
constexpr std::uintptr_t FAKE_MESH_BASE_ADDRESS = 0x10000;
constexpr std::uintptr_t FAKE_MESH_ADDRESS_STRIDE = 64;
/// Far more keys than the collector's initial index, so it has to grow several times.
constexpr uint32_t MANY_KEYS = 5000;

// ---------------------------------------------------------------------------------
// Light bounds
// ---------------------------------------------------------------------------------

auto make_spot_light(float range, float inner_angle, float outer_angle) -> light
{
    light result;
    result.type = light_type::spot;
    result.spot_data.set_range(range);
    result.spot_data.set_outer_angle(outer_angle);
    result.spot_data.set_inner_angle(inner_angle);
    return result;
}

void test_point_light_bounds()
{
    light input_light;
    input_light.type = light_type::point;
    input_light.point_data.range = 7.5f;
    const math::vec3 input_position(4.0f, -2.0f, 9.0f);
    const auto actual_sphere = input_light.compute_world_bounds_sphere(input_position, math::vec3(0.0f, 0.0f, 1.0f));
    check_near(math::length(actual_sphere.position - input_position), 0.0f, BOUNDS_TOLERANCE, "point light sphere is centred on the light");
    check_near(actual_sphere.radius, 7.5f, BOUNDS_TOLERANCE, "point light sphere radius is the range");
}

void test_spot_light_bounds_follow_world_direction()
{
    const float input_range = 8.0f;
    const float input_outer_angle = 60.0f;
    const auto input_light = make_spot_light(input_range, 20.0f, input_outer_angle);
    const math::vec3 input_position(3.0f, 10.0f, -2.0f);
    // Straight down: the orientation the double rotation pushed sideways.
    const math::vec3 input_direction(0.0f, -1.0f, 0.0f);
    const auto actual_sphere = input_light.compute_world_bounds_sphere(input_position, input_direction);
    const math::vec3 expected_center = input_position + 0.5f * input_range * input_direction;
    check_near(math::length(actual_sphere.position - expected_center), 0.0f, BOUNDS_TOLERANCE, "spot sphere sits halfway down the WORLD axis");
    const float half_angle = math::radians(input_outer_angle * 0.5f);
    const float expected_radius = std::sqrt(1.25f - std::cos(half_angle)) * input_range;
    check_near(actual_sphere.radius, expected_radius, BOUNDS_TOLERANCE, "spot sphere is built from HALF the outer cone angle");
    check(actual_sphere.contains_point(input_position, BOUNDS_TOLERANCE), "spot sphere contains the apex");
    check(actual_sphere.contains_point(input_position + input_range * input_direction, BOUNDS_TOLERANCE), "spot sphere contains the end of the axis");
    constexpr int RIM_SAMPLES = 16;
    bool contains_rim = true;
    for(int sample = 0; sample < RIM_SAMPLES; ++sample)
    {
        const float azimuth = 2.0f * math::pi<float>() * float(sample) / float(RIM_SAMPLES);
        const math::vec3 side(std::cos(azimuth), 0.0f, std::sin(azimuth));
        const math::vec3 rim = input_position + input_range * (std::cos(half_angle) * input_direction + std::sin(half_angle) * side);
        contains_rim = contains_rim && actual_sphere.contains_point(rim, BOUNDS_TOLERANCE);
    }
    check(contains_rim, "spot sphere contains the rim of the far cap");
}

void test_directional_light_bounds()
{
    light input_light;
    input_light.type = light_type::directional;
    const auto actual_sphere = input_light.compute_world_bounds_sphere(math::vec3(0.0f), math::vec3(0.0f, -1.0f, 0.0f));
    check(actual_sphere.contains_point(math::vec3(1.0e6f, -1.0e6f, 1.0e6f)), "directional light bounds swallow a distant point");
}

// ---------------------------------------------------------------------------------
// Shadow view masks (nested cascades)
// ---------------------------------------------------------------------------------

constexpr uint8_t CASCADE_COUNT = 4;
/// Half widths of the cascade crops, nearest first: concentric squares under a light that looks
/// straight down, the way the CSM crops nest around the view.
constexpr std::array<float, CASCADE_COUNT> CASCADE_HALF_WIDTHS = {5.0f, 15.0f, 40.0f, 100.0f};
constexpr float CASCADE_LIGHT_HEIGHT = 100.0f;
constexpr float CASCADE_NEAR = 0.1f;
constexpr float CASCADE_FAR = 200.0f;

using cascade_frustums = std::array<math::frustum, CASCADE_COUNT>;

auto make_nested_cascades() -> cascade_frustums
{
    const math::mat4 view = math::lookAtLH(math::vec3(0.0f, CASCADE_LIGHT_HEIGHT, 0.0f), math::vec3(0.0f), math::vec3(0.0f, 0.0f, 1.0f));
    cascade_frustums result;
    for(uint8_t ii = 0; ii < CASCADE_COUNT; ++ii)
    {
        const float half_width = CASCADE_HALF_WIDTHS[ii];
        const math::mat4 proj = math::orthoLH_ZO(-half_width, half_width, -half_width, half_width, CASCADE_NEAR, CASCADE_FAR);
        result[ii].update(view, proj);
    }
    return result;
}

/// The cascades less the lighting's edge band, as the shadow generator builds what the next one leaves out.
auto make_banded_cascades() -> cascade_frustums
{
    const math::mat4 view = math::lookAtLH(math::vec3(0.0f, CASCADE_LIGHT_HEIGHT, 0.0f), math::vec3(0.0f), math::vec3(0.0f, 0.0f, 1.0f));
    cascade_frustums result;
    for(uint8_t ii = 0; ii < CASCADE_COUNT; ++ii)
    {
        const float half_width = CASCADE_HALF_WIDTHS[ii] * (1.0f - 2.0f * shadow::cascade_edge_band);
        const math::mat4 proj = math::orthoLH_ZO(-half_width, half_width, -half_width, half_width, CASCADE_NEAR, CASCADE_FAR);
        result[ii].update(view, proj);
    }
    return result;
}

/// The views of a light whose maps hold @p cascades, which leave out what lies whole in the one before them of @p nesting (null:
/// nothing) and are to reach @p seen (null: everything).
auto make_caster_views(const cascade_frustums& cascades,
                       const cascade_frustums* nesting,
                       const math::frustum* seen = nullptr,
                       float shadow_distance = 200.0f) -> std::array<shadow_caster_view, CASCADE_COUNT>
{
    std::array<shadow_caster_view, CASCADE_COUNT> views;
    for(uint8_t ii = 0; ii < CASCADE_COUNT; ++ii)
    {
        // Under a sun that shines straight down.
        const math::frustum* left_out = nesting != nullptr && ii > 0 ? &(*nesting)[ii - 1] : nullptr;
        views[ii] = {&cascades[ii], left_out, seen, math::vec3(0.0f, -1.0f, 0.0f), shadow_distance};
    }
    return views;
}

auto make_box(const math::vec3& center, float half_extent) -> math::bbox
{
    return math::bbox(center - math::vec3(half_extent), center + math::vec3(half_extent));
}

/// The per-cascade loop exactly as both shadow submit paths ran it before the view masks:
/// skip the cascades the bounds are outside of, draw into the others, and with nested cascades
/// break after the first one that fully contains the bounds. No model-level gate in front.
auto run_old_cascade_loop(const cascade_frustums& frustums, const math::bbox& bounds, bool nested_cascades) -> uint8_t
{
    uint8_t drawn_views = 0u;
    for(uint8_t ii = 0; ii < CASCADE_COUNT; ++ii)
    {
        auto query = frustums[ii].classify_aabb(bounds);
        if(query == math::volume_query::outside)
        {
            continue;
        }
        drawn_views |= uint8_t(1u << ii);
        if(nested_cascades && query == math::volume_query::inside)
        {
            break;
        }
    }
    return drawn_views;
}

void test_view_mask_nested_cascade_cases()
{
    const auto frustums = make_nested_cascades();
    const auto nested = make_caster_views(frustums, &frustums);
    const auto compute_nested = [&](const math::bbox& bounds) -> uint8_t
    {
        return compute_shadow_view_mask(nested.data(), CASCADE_COUNT, bounds);
    };
    check(compute_nested(make_box(math::vec3(0.0f), 1.0f)) == 0b0001, "fully inside cascade 0 -> cascade 0 ONLY");
    check(compute_nested(make_box(math::vec3(5.0f, 0.0f, 0.0f), 1.0f)) == 0b0011, "straddles cascade 0, inside cascade 1 -> cascades 0 and 1, nothing farther");
    check(compute_nested(make_box(math::vec3(10.0f, 0.0f, 0.0f), 1.0f)) == 0b0010, "outside cascade 0, inside cascade 1 -> cascade 1 ONLY");
    check(compute_nested(make_box(math::vec3(15.0f, 0.0f, 0.0f), 1.0f)) == 0b0110, "straddles cascade 1, inside cascade 2 -> cascades 1 and 2");
    check(compute_nested(make_box(math::vec3(0.0f, 0.0f, -70.0f), 1.0f)) == 0b1000, "only the last cascade reaches it -> cascade 3 ONLY");
    check(compute_nested(make_box(math::vec3(500.0f, 0.0f, 0.0f), 1.0f)) == 0b0000, "outside every cascade -> not drawn");
    check(compute_nested(make_box(math::vec3(0.0f), 500.0f)) == 0b1111, "contained by no cascade -> every cascade");
    const uint8_t actual_unnested = compute_shadow_view_mask(make_caster_views(frustums, nullptr).data(), CASCADE_COUNT, make_box(math::vec3(0.0f), 1.0f));
    check(actual_unnested == 0b1111, "point / spot views are not nested: every touched view is drawn");
    const uint8_t actual_candidates = compute_shadow_view_mask(nested.data(), CASCADE_COUNT, make_box(math::vec3(5.0f, 0.0f, 0.0f), 1.0f), nullptr, 0b1110);
    check(actual_candidates == 0b0010, "views outside the candidate mask are never drawn");

    // The lighting leaves receivers in a cascade's edge band to the next one: a caster held whole by cascade 0 but
    // reaching into its band is drawn into cascade 1 as well.
    const auto banded_cascades = make_banded_cascades();
    const auto banded = make_caster_views(frustums, &banded_cascades);
    const float band_start = CASCADE_HALF_WIDTHS[0] * (1.0f - 2.0f * shadow::cascade_edge_band);
    const math::bbox in_band(math::vec3(band_start - 0.5f, -0.05f, -0.05f), math::vec3(band_start + 0.05f, 0.05f, 0.05f));
    check(compute_nested(in_band) == 0b0001,
          "without the band a caster held whole by cascade 0 is drawn there only");
    check(compute_shadow_view_mask(banded.data(), CASCADE_COUNT, in_band) == 0b0011,
          "a caster reaching into cascade 0's edge band is drawn into cascade 1 too");
    check(compute_shadow_view_mask(banded.data(), CASCADE_COUNT, make_box(math::vec3(0.0f), 1.0f)) == 0b0001,
          "a caster well inside cascade 0 is still drawn there only");
}

void test_view_mask_submesh_granularity()
{
    const auto frustums = make_nested_cascades();
    const auto views = make_caster_views(frustums, &frustums);
    // A model reaching from the middle of cascade 0 out into cascade 1.
    const math::bbox input_model_bounds(math::vec3(-1.0f, -1.0f, -1.0f), math::vec3(12.0f, 1.0f, 1.0f));
    const uint8_t model_mask = compute_shadow_view_mask(views.data(), CASCADE_COUNT, input_model_bounds);
    check(model_mask == 0b0011, "the model straddles cascade 0 and is contained by cascade 1");
    const auto compute_submesh = [&](const math::bbox& bounds) -> uint8_t
    {
        return compute_shadow_view_mask(views.data(), CASCADE_COUNT, bounds, nullptr, model_mask);
    };
    check(compute_submesh(make_box(math::vec3(0.0f), 1.0f)) == 0b0001, "a submesh fully inside cascade 0 skips cascade 1 although its model is drawn there");
    check(compute_submesh(make_box(math::vec3(10.0f, 0.0f, 0.0f), 1.0f)) == 0b0010, "a submesh beyond cascade 0 is drawn into cascade 1 only");
    check(compute_submesh(make_box(math::vec3(5.0f, 0.0f, 0.0f), 1.0f)) == 0b0011, "a submesh on the cascade 0 edge is drawn into both");
}

void test_view_mask_matches_old_cascade_loop()
{
    const auto frustums = make_nested_cascades();
    constexpr int MODEL_COUNT = 20000;
    constexpr int SUBMESHES_PER_MODEL = 4;
    std::mt19937 random_engine(20260920u);
    std::uniform_real_distribution<float> plane_position(-120.0f, 120.0f);
    std::uniform_real_distribution<float> height_position(-20.0f, 20.0f);
    std::uniform_real_distribution<float> half_extent(0.1f, 30.0f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    int mismatches = 0;
    int nested_breaks = 0;
    int model_rejects = 0;
    for(int model_index = 0; model_index < MODEL_COUNT; ++model_index)
    {
        const math::vec3 center(plane_position(random_engine), height_position(random_engine), plane_position(random_engine));
        const math::vec3 extents(half_extent(random_engine), half_extent(random_engine), half_extent(random_engine));
        const math::bbox model_bounds(center - extents, center + extents);
        for(const bool nested_cascades : {true, false})
        {
            const auto views = make_caster_views(frustums, nested_cascades ? &frustums : nullptr);
            const uint8_t model_mask = compute_shadow_view_mask(views.data(), CASCADE_COUNT, model_bounds);
            mismatches += model_mask != run_old_cascade_loop(frustums, model_bounds, nested_cascades) ? 1 : 0;
            model_rejects += model_mask == 0u ? 1 : 0;
            for(int submesh_index = 0; submesh_index < SUBMESHES_PER_MODEL; ++submesh_index)
            {
                // A box anywhere inside the model's, as a submesh's bounds are.
                const math::vec3 first = model_bounds.min + (model_bounds.max - model_bounds.min) * math::vec3(unit(random_engine), unit(random_engine), unit(random_engine));
                const math::vec3 second = model_bounds.min + (model_bounds.max - model_bounds.min) * math::vec3(unit(random_engine), unit(random_engine), unit(random_engine));
                const math::bbox submesh_bounds(math::min(first, second), math::max(first, second));
                // Old: the submesh loop ran ungated. New: gated by the model's mask.
                const uint8_t expected_views = run_old_cascade_loop(frustums, submesh_bounds, nested_cascades);
                const uint8_t actual_views = model_mask == 0u ? uint8_t(0u) : compute_shadow_view_mask(views.data(), CASCADE_COUNT, submesh_bounds, nullptr, model_mask);
                mismatches += actual_views != expected_views ? 1 : 0;
                nested_breaks += nested_cascades && expected_views != run_old_cascade_loop(frustums, submesh_bounds, false) ? 1 : 0;
            }
        }
    }
    std::printf("  cascade sweep: %d submesh cases, nested break fired in %d, model-level reject in %d\n", MODEL_COUNT * 2 * SUBMESHES_PER_MODEL, nested_breaks, model_rejects);
    check(mismatches == 0, "model gate + submesh mask draw exactly the views the old ungated loops drew (" + std::to_string(mismatches) + " mismatches)");
    check(nested_breaks > MODEL_COUNT / 10, "the sweep exercises the nested-cascade break (" + std::to_string(nested_breaks) + " cases)");
    check(model_rejects > 0, "the sweep exercises the model-level reject (" + std::to_string(model_rejects) + " cases)");
}

// ---------------------------------------------------------------------------------
// Shadow reach (directional sweep)
// ---------------------------------------------------------------------------------

/// A view frustum looking straight up, the way a camera aimed at the sky sits in a street.
auto make_sky_view_frustum() -> math::frustum
{
    const math::mat4 view = math::lookAtLH(math::vec3(0.0f, 2.0f, 0.0f), math::vec3(0.0f, 60.0f, 0.0f), math::vec3(0.0f, 0.0f, 1.0f));
    const math::mat4 proj = math::perspectiveLH_ZO(math::radians(60.0f), 1.0f, 0.1f, 200.0f);
    math::frustum result;
    result.update(view, proj);
    return result;
}

void test_shadow_reach_rejects_casters_that_cannot_shadow_the_view()
{
    const auto frustum = make_sky_view_frustum();
    shadow_caster_view view;
    view.seen = &frustum;
    view.light_direction = math::vec3(0.0f, -1.0f, 0.0f);
    view.shadow_distance = 200.0f;

    // Ground geometry off to the side: sweeping it DOWN only takes it further from a frustum
    // that points up, so nothing it shadows can be on screen.
    const math::bbox ground_caster = make_box(math::vec3(40.0f, 0.5f, 40.0f), 1.0f);
    check(!view.is_shadow_seen(ground_caster), "a caster whose shadow sweeps away from the view is rejected");

    // Directly above the camera: its shadow falls straight through the frustum.
    const math::bbox overhead_caster = make_box(math::vec3(0.0f, 30.0f, 0.0f), 1.0f);
    check(view.is_shadow_seen(overhead_caster), "a caster sweeping through the view is kept");

    // Inside the frustum outright - the early-out in test_swept_aabb.
    const math::bbox caster_in_view = make_box(math::vec3(0.0f, 20.0f, 0.0f), 2.0f);
    check(view.is_shadow_seen(caster_in_view), "a caster already inside the view is kept");

    // Beyond the shadow range up-sun: too far for its shadow to land within the cascades.
    const math::bbox distant_caster = make_box(math::vec3(0.0f, 900.0f, 0.0f), 1.0f);
    check(!view.is_shadow_seen(distant_caster), "a caster beyond the shadow range is rejected");

    // Without a view to reach (point / spot lights) nothing is rejected.
    check(shadow_caster_view{}.is_shadow_seen(ground_caster), "a view that names no seen one keeps every caster");
}

/// A map that is drawn in part takes only what lies there, and every submesh of a model is asked for itself.
void test_a_part_of_a_map_takes_what_lies_there()
{
    const math::frustum around(math::bbox(-10.0f, -10.0f, -10.0f, 10.0f, 10.0f, 10.0f));
    shadow_caster_view view;
    view.frustum = &around;
    const math::bbox left = make_box(math::vec3(-6.0f, 0.0f, 0.0f), 1.0f);
    const math::bbox right = make_box(math::vec3(6.0f, 0.0f, 0.0f), 1.0f);
    check_eq(int(compute_shadow_view_mask(&view, 1, left)), 1, "a map takes what lies in it");
    check(holds_shadow_view_mask(&view, 1, left, nullptr), "with all its submeshes");

    const float uv_from_offset[16] = {0.05f, 0.0f, 0.0f, 0.0f, 0.0f, -0.05f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.5f, 0.5f, 0.0f, 1.0f};
    raster_part part{raster_placement::make(uv_from_offset, math::vec3(0.0f), 0.0f), {}};
    part.tiles.add(part.placement.get_rect(left));
    view.part = &part;
    check_eq(int(compute_shadow_view_mask(&view, 1, left)), 1, "a part of it takes what lies there");
    check_eq(int(compute_shadow_view_mask(&view, 1, right)), 0, "and not what lies beside it");
    check(view.takes(math::bsphere(-6.0f, 0.0f, 0.0f, 1.0f)) && !view.takes(math::bsphere(6.0f, 0.0f, 0.0f, 1.0f)), "nor plants there");
    check(!holds_shadow_view_mask(&view, 1, left, nullptr), "and tells nothing of the submeshes");
}

/// What holds_shadow_view_mask says of a model must be so for every box inside the model's, with and without a view the
/// shadows have to reach or a sphere the light does.
void test_held_view_mask_is_every_submeshes()
{
    const auto cascades = make_nested_cascades();
    const auto view = make_sky_view_frustum();
    const math::bsphere lit(math::vec3(4.0f, 0.0f, -3.0f), 18.0f);
    const std::array<const math::bsphere*, 3> lit_spheres{nullptr, nullptr, &lit};
    // What a cascade leaves out may be of where the one before it was.
    const auto last_cascades = make_banded_cascades();
    const std::array<std::array<shadow_caster_view, CASCADE_COUNT>, 3> light_views{make_caster_views(cascades, &last_cascades, &view, 20.0f),
                                                                                 make_caster_views(cascades, &last_cascades),
                                                                                 make_caster_views(cascades, nullptr)};
    constexpr int MODEL_COUNT = 40000;
    std::mt19937 random_engine(20261228u);
    std::uniform_real_distribution<float> position(-40.0f, 40.0f);
    std::uniform_real_distribution<float> half_extent(0.1f, 6.0f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    int held = 0;
    int tested_apart = 0;
    int mismatches = 0;
    int unlit = 0;
    for(int model_index = 0; model_index < MODEL_COUNT; ++model_index)
    {
        const math::vec3 center(position(random_engine), position(random_engine), position(random_engine));
        const math::vec3 extents(half_extent(random_engine), half_extent(random_engine), half_extent(random_engine));
        const math::bbox model_bounds(center - extents, center + extents);
        const math::bsphere* used_sphere = lit_spheres[size_t(model_index) % lit_spheres.size()];
        const auto& used_views = light_views[size_t(model_index) % light_views.size()];
        const uint8_t model_mask = compute_shadow_view_mask(used_views.data(), CASCADE_COUNT, model_bounds, used_sphere);
        const bool is_held = holds_shadow_view_mask(used_views.data(), model_mask, model_bounds, used_sphere);
        held += is_held ? 1 : 0;
        const math::vec3 first = model_bounds.min + (model_bounds.max - model_bounds.min) * math::vec3(unit(random_engine), unit(random_engine), unit(random_engine));
        const math::vec3 second = model_bounds.min + (model_bounds.max - model_bounds.min) * math::vec3(unit(random_engine), unit(random_engine), unit(random_engine));
        const math::bbox submesh_bounds(math::min(first, second), math::max(first, second));
        const uint8_t submesh_mask =
            compute_shadow_view_mask(used_views.data(), CASCADE_COUNT, submesh_bounds, used_sphere, model_mask);
        tested_apart += submesh_mask != model_mask ? 1 : 0;
        mismatches += is_held && submesh_mask != model_mask ? 1 : 0;
        unlit += used_sphere != nullptr && !model_bounds.intersect(lit) && model_mask != 0u ? 1 : 0;
    }
    std::printf("  held masks: %d of %d models, %d submeshes cast elsewhere\n", held, MODEL_COUNT, tested_apart);
    check(mismatches == 0, "a held mask is the one of every box inside (" + std::to_string(mismatches) + " mismatches)");
    check(unlit == 0, "a model outside the light's sphere casts into no view (" + std::to_string(unlit) + ")");
    check(held > MODEL_COUNT / 20 && tested_apart > MODEL_COUNT / 100, "the sweep has models of both kinds");
}

void test_shadow_reach_clears_the_whole_view_mask()
{
    const auto cascades = make_nested_cascades();
    const auto frustum = make_sky_view_frustum();
    const auto everywhere = make_caster_views(cascades, &cascades);
    const auto seen = make_caster_views(cascades, &cascades, &frustum);

    // A box every cascade accepts (the cascade slab spans the shadow distance along the light,
    // which is exactly why the cascades cannot reject it) but whose shadow misses the view.
    const math::bbox unreachable = make_box(math::vec3(40.0f, 0.5f, 40.0f), 1.0f);
    const uint8_t without_reach = compute_shadow_view_mask(everywhere.data(), CASCADE_COUNT, unreachable);
    const uint8_t with_reach = compute_shadow_view_mask(seen.data(), CASCADE_COUNT, unreachable);
    check(without_reach != 0u, "the cascades alone accept this caster");
    check(with_reach == 0u, "the reach test clears the whole mask");

    // ... and a caster it keeps still gets the cascade mask it would have had.
    const math::bbox reachable = make_box(math::vec3(0.0f, 4.0f, 0.0f), 1.0f);
    check(compute_shadow_view_mask(seen.data(), CASCADE_COUNT, reachable)
              == compute_shadow_view_mask(everywhere.data(), CASCADE_COUNT, reachable),
          "a caster the reach keeps is unaffected by it");
}

// ---------------------------------------------------------------------------------
// Light projections (linear depth)
// ---------------------------------------------------------------------------------

void test_light_projection_culling_frustum()
{
    constexpr float INPUT_NEAR = 0.2f;
    constexpr float INPUT_FAR = 25.0f;
    const math::mat4 input_view(1.0f);
    // bx projections are left handed: the light looks down +Z.
    const math::bbox in_range_caster = make_box(math::vec3(0.0f, 0.0f, 20.0f), 1.0f);
    const math::bbox beyond_far_caster = make_box(math::vec3(0.0f, 0.0f, 40.0f), 1.0f);
    const math::bbox behind_light_caster = make_box(math::vec3(0.0f, 0.0f, -5.0f), 1.0f);
    for(const bool is_linear_depth : {false, true})
    {
        const std::string mode = is_linear_depth ? "linear depth" : "inverse z";
        const auto actual = shadow::make_light_projection(90.0f, 1.0f, INPUT_NEAR, INPUT_FAR, is_linear_depth);
        math::frustum actual_frustum;
        actual_frustum.update(input_view, math::make_mat4(actual.cull_proj));
        check(actual_frustum.classify_aabb(in_range_caster) != math::volume_query::outside, mode + ": a caster in range is kept");
        check(actual_frustum.classify_aabb(beyond_far_caster) == math::volume_query::outside, mode + ": a caster beyond the far plane is culled");
        check(actual_frustum.classify_aabb(behind_light_caster) == math::volume_query::outside, mode + ": a caster behind the light is culled");
        const bool is_same_matrix = std::memcmp(actual.render_proj, actual.cull_proj, sizeof(actual.cull_proj)) == 0;
        check(is_same_matrix == !is_linear_depth, mode + ": only linear depth rescales the render projection");
    }
    // Why cull_proj exists: a frustum extracted from the rescaled render projection loses
    // its far plane, so the light's range no longer culls anything.
    const auto linear = shadow::make_light_projection(90.0f, 1.0f, INPUT_NEAR, INPUT_FAR, true);
    math::frustum rescaled_frustum;
    rescaled_frustum.update(input_view, math::make_mat4(linear.render_proj));
    check(rescaled_frustum.classify_aabb(beyond_far_caster) != math::volume_query::outside, "the rescaled render projection cannot cull by range");
}

// ---------------------------------------------------------------------------------
// Batch collector
// ---------------------------------------------------------------------------------

/// A mesh pointer that is never dereferenced: it shares @p owner 's control block, so the
/// owner's use count tells how many references the collector still holds.
auto make_fake_mesh(const std::shared_ptr<int>& owner, uint32_t index) -> std::shared_ptr<mesh>
{
    const std::uintptr_t address = FAKE_MESH_BASE_ADDRESS + FAKE_MESH_ADDRESS_STRIDE * index;
    return std::shared_ptr<mesh>(owner, reinterpret_cast<mesh*>(address));
}

auto find_batch(const shadow_batch_collector& collector, const shadow_batch_key& key) -> const batch_group_t<shadow_batch_key>*
{
    for(const auto* batch : collector.get_prepared_batches())
    {
        if(batch->key == key)
        {
            return batch;
        }
    }
    return nullptr;
}

void test_collector_groups_by_key()
{
    const auto owner = std::make_shared<int>(0);
    const math::mat4 input_transform(1.0f);
    const shadow_batch_key input_key_a(make_fake_mesh(owner, 0), 0, 0, cull_type::counter_clockwise);
    const shadow_batch_key input_key_b(make_fake_mesh(owner, 1), 0, 0, cull_type::counter_clockwise);
    const shadow_batch_key input_key_c(make_fake_mesh(owner, 1), 1, 0, cull_type::counter_clockwise);
    shadow_batch_collector collector;
    check(!collector.has_batches(), "a new collector has no batches");
    collector.collect_renderable(input_key_a, input_transform);
    collector.collect_renderable(input_key_b, input_transform);
    collector.collect_renderable(input_key_a, input_transform);
    collector.collect_renderable(input_key_c, input_transform);
    collector.collect_renderable(input_key_a, input_transform);
    collector.collect_renderable(shadow_batch_key{}, input_transform);
    collector.prepare_batches(submit_context{});
    check(collector.get_batch_count() == 3, "three distinct keys make three groups (the invalid key is dropped)");
    check(collector.get_instance_count() == 5, "every valid instance is collected");
    check(collector.get_prepared_batches().size() == 3, "every group is prepared");
    const auto* actual_a = find_batch(collector, input_key_a);
    const auto* actual_c = find_batch(collector, input_key_c);
    check(actual_a != nullptr && actual_a->instances.size() == 3, "key a holds its three instances");
    check(actual_c != nullptr && actual_c->instances.size() == 1, "a key differing only in lod gets its own group");
    check(collector.get_stats().total_batches == 3 && collector.get_stats().total_instances == 5, "stats match the prepared batches");
}

void test_collector_clear_releases_references_and_instances()
{
    const auto owner = std::make_shared<int>(0);
    const math::mat4 input_transform(1.0f);
    shadow_batch_collector collector;
    const long expected_use_count = owner.use_count();
    collector.collect_renderable(shadow_batch_key(make_fake_mesh(owner, 0), 0, 0, cull_type::counter_clockwise), input_transform);
    collector.collect_renderable(shadow_batch_key(make_fake_mesh(owner, 1), 0, 0, cull_type::counter_clockwise), input_transform);
    check(owner.use_count() > expected_use_count, "collected keys hold their mesh");
    collector.clear();
    check(owner.use_count() == expected_use_count, "clear() drops every mesh reference");
    check(!collector.has_batches() && collector.get_instance_count() == 0, "clear() leaves no groups and no instances");
    check(collector.get_prepared_batches().empty(), "clear() drops the prepared list");
    const shadow_batch_key input_key(make_fake_mesh(owner, 7), 0, 0, cull_type::counter_clockwise);
    collector.collect_renderable(input_key, input_transform);
    collector.prepare_batches(submit_context{});
    const auto* actual_batch = find_batch(collector, input_key);
    check(collector.get_batch_count() == 1, "a recycled slot does not resurrect the old groups");
    check(actual_batch != nullptr && actual_batch->instances.size() == 1, "a recycled slot starts without stale instances");
}

void test_collector_reuses_instance_storage()
{
    const auto owner = std::make_shared<int>(0);
    const math::mat4 input_transform(1.0f);
    const shadow_batch_key input_key(make_fake_mesh(owner, 3), 0, 2, cull_type::counter_clockwise);
    constexpr int INSTANCES_PER_FRAME = 100;
    shadow_batch_collector collector;
    const batch_instance* first_frame_storage = nullptr;
    bool is_storage_stable = true;
    constexpr int FRAMES = 4;
    for(int frame = 0; frame < FRAMES; ++frame)
    {
        collector.clear();
        for(int instance = 0; instance < INSTANCES_PER_FRAME; ++instance)
        {
            collector.collect_renderable(input_key, input_transform);
        }
        collector.prepare_batches(submit_context{});
        const auto* batch = find_batch(collector, input_key);
        if(batch == nullptr || batch->instances.size() != size_t(INSTANCES_PER_FRAME))
        {
            is_storage_stable = false;
            break;
        }
        const batch_instance* storage = &batch->instances[0];
        if(frame == 0)
        {
            first_frame_storage = storage;
        }
        is_storage_stable = is_storage_stable && storage == first_frame_storage;
    }
    check(is_storage_stable, "a steady frame reuses the instance storage of the frame before");
}

void test_collector_grows_past_its_initial_index()
{
    const auto owner = std::make_shared<int>(0);
    const math::mat4 input_transform(1.0f);
    shadow_batch_collector collector;
    for(uint32_t pass = 0; pass < 2; ++pass)
    {
        for(uint32_t index = 0; index < MANY_KEYS; ++index)
        {
            collector.collect_renderable(shadow_batch_key(make_fake_mesh(owner, index), index % 3, index % 5, cull_type::counter_clockwise), input_transform);
        }
    }
    collector.prepare_batches(submit_context{});
    check(collector.get_batch_count() == MANY_KEYS, "every distinct key keeps exactly one group while the index grows");
    check(collector.get_instance_count() == size_t(MANY_KEYS) * 2, "the second pass finds every existing group");
    bool is_every_batch_paired = true;
    for(const auto* batch : collector.get_prepared_batches())
    {
        is_every_batch_paired = is_every_batch_paired && batch->instances.size() == 2;
    }
    check(is_every_batch_paired, "each group holds the instance of both passes");
}

void test_collector_drops_prepared_list_on_new_key()
{
    const auto owner = std::make_shared<int>(0);
    const math::mat4 input_transform(1.0f);
    const shadow_batch_key input_key(make_fake_mesh(owner, 0), 0, 0, cull_type::counter_clockwise);
    shadow_batch_collector collector;
    collector.collect_renderable(input_key, input_transform);
    collector.prepare_batches(submit_context{});
    collector.collect_renderable(input_key, input_transform);
    check(collector.get_prepared_batches().size() == 1, "another instance of a known key keeps the prepared list");
    collector.collect_renderable(shadow_batch_key(make_fake_mesh(owner, 1), 0, 0, cull_type::counter_clockwise), input_transform);
    check(collector.get_prepared_batches().empty(), "a new key after prepare_batches drops the prepared list");
}

void test_material_collector_sorts_and_counts()
{
    const auto owner = std::make_shared<int>(0);
    const math::mat4 input_transform(1.0f);
    const auto input_mesh = make_fake_mesh(owner, 0);
    const std::shared_ptr<material> input_material_a(owner, reinterpret_cast<material*>(FAKE_MESH_BASE_ADDRESS * 4));
    const std::shared_ptr<material> input_material_b(owner, reinterpret_cast<material*>(FAKE_MESH_BASE_ADDRESS * 8));
    batch_collector collector;
    collector.collect_renderable(batch_key(input_mesh, input_material_b, 0, 0, false), input_transform);
    collector.collect_renderable(batch_key(input_mesh, input_material_a, 0, 0, false), input_transform);
    collector.collect_renderable(batch_key(input_mesh, input_material_b, 0, 0, false), input_transform);
    collector.prepare_batches(submit_context{});
    const auto& actual_batches = collector.get_prepared_batches();
    check(actual_batches.size() == 2, "two materials make two batches");
    check(actual_batches.size() == 2 && actual_batches[0]->key.material_ptr.get() < actual_batches[1]->key.material_ptr.get(), "prepared batches are sorted by material");
    check(collector.get_stats().draw_calls_saved == 1, "three instances in two batches save one draw call");
}

// ---------------------------------------------------------------------------------
// Mirrored transforms
// ---------------------------------------------------------------------------------

auto make_scaled(const math::vec3& scale) -> math::mat4
{
    const auto turned = math::rotate(math::translate(math::mat4(1.0f), math::vec3(3.0f, -2.0f, 7.0f)),
                                     0.7f,
                                     math::normalize(math::vec3(1.0f, 2.0f, -0.5f)));
    return math::scale(turned, scale);
}

void test_mirrored_matrices()
{
    check(!math::is_mirrored(math::mat4(1.0f)), "the identity does not mirror");
    check(!math::is_mirrored(make_scaled(math::vec3(2.0f, 0.5f, 1.0f))), "a positive scale does not mirror");
    check(math::is_mirrored(make_scaled(math::vec3(-2.0f, 0.5f, 1.0f))), "one negative axis mirrors");
    check(!math::is_mirrored(make_scaled(math::vec3(-2.0f, -0.5f, 1.0f))), "two negative axes are a rotation");
    check(math::is_mirrored(make_scaled(math::vec3(-2.0f, -0.5f, -1.0f))), "three negative axes mirror");
    check(!math::is_mirrored(make_scaled(math::vec3(0.0f, 1.0f, 1.0f))), "a flat scale does not mirror");
}

void test_drawn_cull_follows_the_mirror()
{
    check(get_drawn_cull(cull_type::counter_clockwise, false) == cull_type::counter_clockwise &&
              get_drawn_cull(cull_type::clockwise, false) == cull_type::clockwise,
          "a plain draw culls what its material does");
    check(get_drawn_cull(cull_type::counter_clockwise, true) == cull_type::clockwise &&
              get_drawn_cull(cull_type::clockwise, true) == cull_type::counter_clockwise,
          "a mirrored draw culls the other faces");
    check(get_drawn_cull(cull_type::none, true) == cull_type::none && get_cull_state(cull_type::none, true) == 0,
          "a two-sided surface culls none either way");
    check(get_cull_state(cull_type::counter_clockwise, false) == BGFX_STATE_CULL_CCW &&
              get_cull_state(cull_type::counter_clockwise, true) == BGFX_STATE_CULL_CW,
          "the state holds the bits of the faces drawn");
}

void test_pose_flags_its_mirrored_transforms()
{
    submesh_pose_mat4 pose;
    const std::vector<uint32_t> both_submeshes{0u, 1u};
    pose.add_transform(both_submeshes, make_scaled(math::vec3(1.0f)), true);
    pose.add_transform(both_submeshes, make_scaled(math::vec3(1.0f, -1.0f, 1.0f)), true);
    pose.add_transform(both_submeshes, make_scaled(math::vec3(-1.0f)), false);
    for(uint32_t submesh = 0; submesh < 2; ++submesh)
    {
        const auto* plain = pose.find_active_instance(submesh, 0);
        const auto* mirrored = pose.find_active_instance(submesh, 1);
        check(plain != nullptr && !plain->mirrored && mirrored != nullptr && mirrored->mirrored,
              "each instance says whether its own transform mirrors");
        check(pose.find_active_instance(submesh, 2) == nullptr && pose.find_active_instance(submesh, 3) == nullptr,
              "an instance that is not active, or not there, is not found");
    }
    check(pose.find_active_instance(9, 0) == nullptr, "a submesh the pose does not place has no instance");
    pose.is_owner_mirrored = true;
    pose.clear();
    check(!pose.is_owner_mirrored, "a cleared pose starts with a plain owner");
}

/// Two submeshes: the second at the last of the placements, the first at those before it.
void write_pose(submesh_pose_writer& writer,
                submesh_pose_mat4& pose,
                std::vector<math::mat4>& previous,
                hpp::span<const math::mat4> placements,
                bool is_first_active)
{
    writer.begin(pose, previous, 2);
    for(size_t place = 0; place < placements.size(); ++place)
    {
        const bool is_last = place + 1 == placements.size();
        writer.map_submesh(is_last ? 1 : 0, {writer.add_transform(placements[place]), place != 0 || is_first_active});
    }
    writer.finish();
}

void test_pose_is_written_over_the_one_held()
{
    submesh_pose_writer writer;
    submesh_pose_mat4 pose;
    std::vector<math::mat4> previous;
    std::vector<math::mat4> placements{make_scaled(math::vec3(1.0f)), make_scaled(math::vec3(2.0f)), make_scaled(math::vec3(3.0f))};
    write_pose(writer, pose, previous, placements, true);
    check(writer.is_changed(), "a first pose is a change");
    check(pose.transforms == placements && pose.get_transform_count(0) == 2 && pose.get_transform(1, 0) == &pose.transforms[2],
          "it holds what was written");

    const auto* matrices = pose.transforms.data();
    const auto* places = pose.submesh_to_transform_indices[0].data();
    write_pose(writer, pose, previous, placements, true);
    check(!writer.is_changed(), "the same pose written again is no change");

    previous = pose.transforms;
    placements[1] = make_scaled(math::vec3(4.0f));
    write_pose(writer, pose, previous, placements, true);
    check(writer.is_changed(), "a node that moved changes the pose");
    check(pose.transforms.data() == matrices && pose.submesh_to_transform_indices[0].data() == places, "which keeps its memory");

    placements.erase(placements.begin());
    write_pose(writer, pose, previous, placements, true);
    check(writer.is_changed(), "a node that went changes the pose");
    check(pose.transforms == placements && pose.get_transform_count(0) == 1 && pose.get_transform(1, 0) == &pose.transforms[1],
          "and leaves nothing behind");

    writer.begin(pose, previous, 1);
    writer.finish();
    check(writer.is_changed() && pose.transforms.empty() && pose.submesh_to_transform_indices.size() == 1 && !pose.has_transforms(0),
          "a mesh whose nodes place nothing has no transforms");
}

void test_pose_tells_where_a_place_was()
{
    submesh_pose_writer writer;
    submesh_pose_mat4 pose;
    std::vector<math::mat4> previous;
    std::vector<math::mat4> placements{make_scaled(math::vec3(1.0f)), make_scaled(math::vec3(2.0f)), make_scaled(math::vec3(3.0f))};
    const auto get_previous = [&](uint32_t submesh_index, size_t place)
    {
        return pose.get_previous_transform(previous, *pose.find_active_instance(submesh_index, place));
    };
    write_pose(writer, pose, previous, placements, false);
    previous = pose.transforms;
    const auto last_frame = placements;

    placements[1] = make_scaled(math::vec3(4.0f));
    write_pose(writer, pose, previous, placements, false);
    check(get_previous(0, 1) == last_frame[1] && get_previous(1, 0) == last_frame[2], "a place finds where it was last frame");

    placements[0] = make_scaled(math::vec3(5.0f));
    write_pose(writer, pose, previous, placements, true);
    check(get_previous(0, 0) == placements[0], "one that was hidden was nowhere, wherever its node was");
    check(get_previous(0, 1) == last_frame[1], "and the others still find theirs");

    placements.erase(placements.begin());
    write_pose(writer, pose, previous, placements, true);
    check(get_previous(0, 0) == placements[0] && get_previous(1, 0) == placements[1],
          "the matrices of another set of nodes tell nothing of where a place was");
}

/// A model that moves writes its boxes every frame.
void test_boxes_are_written_again_in_place()
{
    submesh_render_proxies proxies;
    const auto write = [&]()
    {
        proxies.begin_refresh(6);
        check(!proxies.has_instance_bounds() && proxies.instance_bounds[0].empty(), "boxes started again are none");
        for(uint32_t place = 0; place < 3; ++place)
        {
            proxies.add_instance_bounds(0, math::bbox{-1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f});
        }
    };
    write();
    const auto* storage = proxies.instance_bounds[0].data();
    write();
    check(proxies.instance_bounds[0].data() == storage, "a submesh in several places keeps the memory of its boxes");
}

void test_model_component_stays_small()
{
    // Scenes hold tens of thousands of models: what only a few of them need lives behind a pointer or in a list.
    constexpr size_t MOST_BYTES = 4096;
    check(sizeof(model_component) <= MOST_BYTES,
          "a model component takes " + std::to_string(sizeof(model_component)) + " bytes, at most " + std::to_string(MOST_BYTES));
}

void test_palette_says_its_mirror()
{
    const math::mat4 plain = make_scaled(math::vec3(1.0f));
    const math::mat4 mirrored = make_scaled(math::vec3(-1.0f, 1.0f, 1.0f));
    const math::mat4 collapsed(0.0f);
    check(!is_palette_mirrored({}) && !is_palette_mirrored(std::vector<math::mat4>{collapsed}),
          "a palette that shows nothing does not mirror");
    check(!is_palette_mirrored(std::vector<math::mat4>{plain, plain}), "plain bones do not mirror");
    check(is_palette_mirrored(std::vector<math::mat4>{mirrored, mirrored}), "mirrored bones mirror");
    check(is_palette_mirrored(std::vector<math::mat4>{collapsed, mirrored}),
          "a bone that collapses its vertices leaves the answer to the next");
}

/// Checks that @p input_model placed by @p pose draws @p expected_plain plain and @p expected_mirrored mirrored parts.
void check_mirrored_parts(const model& input_model,
                          const submesh_pose_mat4& pose,
                          size_t expected_plain,
                          size_t expected_mirrored,
                          const std::string& what)
{
    const math::mat4 world = make_scaled(math::vec3(1.0f));
    const model_draw_pose posed{world, nullptr, pose, nullptr, model::get_empty_skinning(), nullptr};
    std::vector<model_draw_part> parts;
    collect_draw_parts(*input_model.get_lod(0).get(), 0, posed, parts);
    const auto mirrored = size_t(std::count_if(parts.begin(),
                                               parts.end(),
                                               [](const model_draw_part& part)
                                               {
                                                   return part.is_mirrored;
                                               }));
    check(parts.size() - mirrored == expected_plain && mirrored == expected_mirrored, what + ": each part says whether it is mirrored");
}

/// A cube with a Standard material, both ready.
auto make_cube_model() -> model
{
    auto& am = engine::context().get_cached<asset_manager>();
    auto cube = std::make_shared<mesh>();
    cube->create_cube(gfx::mesh_vertex::get_layout(), 1.0f, 1.0f, 1.0f, 1, 1, 1, false);
    const auto mesh_handle = am.get_asset_from_instance<mesh>("engine:/embedded/render_culling_test/cube", cube);
    const auto material_handle =
        am.get_asset_from_instance<material>("engine:/embedded/render_culling_test/material", make_standard_material({}));
    mesh_handle.get();
    material_handle.get();
    model result;
    result.set_lod(mesh_handle, 0);
    result.set_shared_material(material_handle, 0);
    return result;
}

/// No view drew the model last frame, so its pose keeps, but a shadow map may still draw it this frame, where it is now.
void test_undrawn_model_follows_its_owner_mirror()
{
    scene scn("undrawn mirror");
    auto entity = scene::create_entity(*scn.registry, "Cube");
    auto& transform = entity.get<transform_component>();
    auto& model_comp = entity.emplace<model_component>();
    model_comp.set_model(make_cube_model());
    model_comp.update_armature();
    model_comp.update_world_bounds(transform.get_transform_global());
    check(!model_comp.get_submesh_transforms().is_owner_mirrored, "a model starts with its owner's plain scale");

    // Neither this frame nor the last one.
    model_comp.set_last_render_frame(gfx::get_render_frame() + 2);
    transform.set_scale_local(math::vec3(-1.0f, 1.0f, 1.0f));
    check(!model_comp.update_armature(), "a model no view drew keeps its pose");
    model_comp.follow_owner_mirror(transform.get_transform_global().get_matrix());
    check(model_comp.get_submesh_transforms().is_owner_mirrored, "its mirror follows the owner all the same");

    model_comp.set_last_render_frame(gfx::get_render_frame());
    transform.set_scale_local(math::vec3(1.0f));
    model_comp.update_armature();
    check(!model_comp.get_submesh_transforms().is_owner_mirrored, "a drawn model takes the mirror with its pose");
}

void test_mirrored_instances_batch_apart()
{
    const model input_model = make_cube_model();
    const auto cube = input_model.get_lod(0).get();
    const std::vector<uint32_t> first_submesh{0u};
    submesh_pose_mat4 pose;
    // The mirrored one between two plain ones: a flag kept from the instance before would show.
    pose.add_transform(first_submesh, make_scaled(math::vec3(1.0f)), true);
    pose.add_transform(first_submesh, make_scaled(math::vec3(-1.0f, 1.0f, 1.0f)), true);
    pose.add_transform(first_submesh, make_scaled(math::vec3(2.0f)), true);
    check_mirrored_parts(input_model, pose, 2, 1, "nodes");
    submesh_pose_mat4 owner_pose;
    check_mirrored_parts(input_model, owner_pose, 1, 0, "a plain owner");
    owner_pose.is_owner_mirrored = true;
    check_mirrored_parts(input_model, owner_pose, 0, 1, "a mirrored owner");
    const auto two_sided = make_standard_material({});
    two_sided->set_cull_type(cull_type::none);
    check(batch_key(cube, two_sided, 0, 0, true) == batch_key(cube, two_sided, 0, 0, false),
          "a two-sided surface's mirrored and plain instances share a batch");
}

void test_screen_radius_perspective_shrinks_with_distance()
{
    const math::mat4 input_projection = math::perspectiveZO(math::radians(60.0f), 1.0f, 0.1f, 1000.0f);
    const math::vec3 input_view_origin(0.0f);
    const float input_radius = 2.0f;
    const float input_distance = 50.0f;
    const float actual = compute_bounds_screen_radius_squared(math::vec3(0.0f, 0.0f, input_distance),
                                                              input_radius,
                                                              input_view_origin,
                                                              input_projection);
    const float screen_multiple = 0.5f * std::max(std::abs(input_projection[0][0]), std::abs(input_projection[1][1]));
    const float expected = math::square(screen_multiple * input_radius) / (input_distance * input_distance);
    check(actual == expected, "a perspective screen radius divides by the squared distance");
}

void test_screen_radius_orthographic_ignores_distance()
{
    const float input_ortho_size = 10.0f;
    const math::mat4 input_projection =
        math::orthoZO(-input_ortho_size, input_ortho_size, -input_ortho_size, input_ortho_size, 0.1f, 1000.0f);
    const math::vec3 input_view_origin(0.0f);
    const float input_radius = 1.0f;
    const float actual_near = compute_bounds_screen_radius_squared(math::vec3(0.0f, 0.0f, 5.0f), input_radius, input_view_origin, input_projection);
    const float actual_far = compute_bounds_screen_radius_squared(math::vec3(0.0f, 0.0f, 500.0f), input_radius, input_view_origin, input_projection);
    check(actual_near == actual_far, "an orthographic screen radius does not depend on the distance");
    // A radius of 1 under a half height of 10 is a twentieth of the view height.
    check_near(std::sqrt(actual_far), 0.05f, 0.0001f, "an orthographic screen radius is its share of the view height");
}

void test_cull_screen_size()
{
    std::printf("test_cull_screen_size\n");
    camera input_camera;
    input_camera.set_fov(60.0f);
    input_camera.set_aspect_ratio(1.0f);
    // A tree 20 m tall: its bounding sphere is about 10 m across its middle.
    const math::bbox input_tree(math::vec3(-3.0f, 0.0f, -3.0f), math::vec3(3.0f, 20.0f, 3.0f));
    const auto at = [&](float distance)
    {
        return math::bbox(input_tree.min + math::vec3(0.0f, 0.0f, distance), input_tree.max + math::vec3(0.0f, 0.0f, distance));
    };
    model input_model;
    // As the views and the shadows ask: the model's limit, held against its bounds on screen.
    const auto is_too_small = [&](const math::bbox& bounds)
    {
        model_cull_record record;
        record.world_bounds = bounds;
        record.cull_radius_squared = input_model.get_cull_radius_squared();
        return record.is_too_small(compute_bounds_screen_radius_squared(bounds, input_camera));
    };
    check(input_model.get_cull_screen_size() == model::DEFAULT_CULL_SCREEN_SIZE, "a model hides at the default size");
    check(!is_too_small(at(1000.0f)), "a tree a kilometre away still draws by default");
    check(is_too_small(at(5000.0f)), "and five kilometres away it does not");
    input_model.set_cull_screen_size(0.02f);
    check(is_too_small(at(1000.0f)) && !is_too_small(at(500.0f)),
          "a larger cull size hides it nearer");
    input_model.set_cull_screen_size(0.0f);
    check(!is_too_small(at(100000.0f)), "at 0 it is never hidden for its size");
    input_model.set_cull_screen_size(-1.0f);
    check(input_model.get_cull_screen_size() == 0.0f, "the size stays between 0 and 1");
    check(!is_too_small(math::bbox()), "unmeasured bounds are never hidden");
}

void test_orthographic_projection_stays_finite_without_viewport()
{
    camera input_camera;
    input_camera.set_projection_mode(projection_mode::orthographic);
    const math::mat4 actual = input_camera.get_projection().get_matrix();
    check(std::isfinite(actual[0][0]) && std::isfinite(actual[1][1]) && std::isfinite(actual[3][0]) && std::isfinite(actual[3][1]),
          "an orthographic camera without a viewport has a finite projection");
}

void test_model_lod_slots_draw_their_own_mesh_whole()
{
    model input_single;
    input_single.set_lods({asset_handle<mesh>{}});
    check(input_single.resolve_lod(2).mesh_lod == 2, "one slot: the model LOD is the mesh's own");
    model input_slots;
    input_slots.set_lods({asset_handle<mesh>{}, asset_handle<mesh>{}, asset_handle<mesh>{}});
    check(input_slots.resolve_lod(2).mesh_lod == 0, "several slots: each mesh draws at its level 0");
}

void test_mesh_lod_getters_agree_past_the_last_level()
{
    const mesh input_mesh;
    constexpr uint32_t INPUT_LOD_PAST_THE_LAST = 7;
    check(&input_mesh.get_submeshes(INPUT_LOD_PAST_THE_LAST) == &input_mesh.get_submeshes(0), "the submeshes fall back to the base level");
    check(&input_mesh.get_skinned_submeshes_indices(0, INPUT_LOD_PAST_THE_LAST) == &input_mesh.get_skinned_submeshes_indices(0, 0),
          "the skinned indices fall back to the base level");
    check(&input_mesh.get_non_skinned_submeshes_indices(0, INPUT_LOD_PAST_THE_LAST) == &input_mesh.get_non_skinned_submeshes_indices(0, 0),
          "the non-skinned indices fall back to the base level");
}

} // namespace

// ---------------------------------------------------------------------------------

void run_render_culling_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_point_light_bounds());
    RUN_CASE(test_spot_light_bounds_follow_world_direction());
    RUN_CASE(test_directional_light_bounds());
    RUN_CASE(test_view_mask_nested_cascade_cases());
    RUN_CASE(test_view_mask_submesh_granularity());
    RUN_CASE(test_view_mask_matches_old_cascade_loop());
    RUN_CASE(test_light_projection_culling_frustum());
    RUN_CASE(test_shadow_reach_rejects_casters_that_cannot_shadow_the_view());
    RUN_CASE(test_a_part_of_a_map_takes_what_lies_there());
    RUN_CASE(test_held_view_mask_is_every_submeshes());
    RUN_CASE(test_shadow_reach_clears_the_whole_view_mask());
    RUN_CASE(test_collector_groups_by_key());
    RUN_CASE(test_collector_clear_releases_references_and_instances());
    RUN_CASE(test_collector_reuses_instance_storage());
    RUN_CASE(test_collector_grows_past_its_initial_index());
    RUN_CASE(test_collector_drops_prepared_list_on_new_key());
    RUN_CASE(test_material_collector_sorts_and_counts());
    RUN_CASE(test_mirrored_matrices());
    RUN_CASE(test_drawn_cull_follows_the_mirror());
    RUN_CASE(test_pose_flags_its_mirrored_transforms());
    RUN_CASE(test_pose_is_written_over_the_one_held());
    RUN_CASE(test_pose_tells_where_a_place_was());
    RUN_CASE(test_boxes_are_written_again_in_place());
    RUN_CASE(test_model_component_stays_small());
    RUN_CASE(test_palette_says_its_mirror());
    RUN_CASE(test_undrawn_model_follows_its_owner_mirror());
    RUN_CASE(test_mirrored_instances_batch_apart());
    RUN_CASE(test_screen_radius_perspective_shrinks_with_distance());
    RUN_CASE(test_screen_radius_orthographic_ignores_distance());
    RUN_CASE(test_cull_screen_size());
    RUN_CASE(test_orthographic_projection_stays_finite_without_viewport());
    RUN_CASE(test_model_lod_slots_draw_their_own_mesh_whole());
    RUN_CASE(test_mesh_lod_getters_agree_past_the_last_level());
}

REGISTER_TEST_SUITE("render culling / batching", run_render_culling_suite)
