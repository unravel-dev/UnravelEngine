/*
 * Validation suite for the height fog: its component's document round trip, its volume blending, the shader
 * parameters the fog pass packs from its settings and the volumetric fog's froxel grids.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "fog"
 *
 * What it pins:
 *   - every fog setting and the enabled flag survive a scene document save and load;
 *   - post-process volumes blend the fog like the other effects: a local volume the camera is inside replaces a
 *     global one, half its blend distance away it lerps halfway, and a dominant disabled volume turns fog off;
 *   - fog_pass::make_shader_params: the extinction is the inverse attenuation distance, the density reaches 0.1%
 *     at the maximum height, the transmittance floor is 1 - max opacity, the sun and sky scale by the linear
 *     albedo, and a default-constructed value is fog off;
 *   - fog_pass::get_volumetric_grid: the quality presets' grids at 16:9, a view without an aspect, and the column
 *     limits of extreme aspects;
 *   - fog_pass::get_gi_grid: a GI fog volume cell per 4 x 4 froxels, rounded up, at most 32 cells deep;
 *   - fog_pass::pick_local_lights: lights out of the fog's reach are dropped, the brightest at the camera come first,
 *     and no more than max_local_lights are kept;
 *   - fog_pass::find_changed_lights: lights are matched by id, and a moved, dimmed or new light is marked changed;
 *   - a light's volumetric intensity round-trips and an older light without it loads at 1;
 *   - fog volumes: the nearest are kept and packed farthest first, the packed matrix maps a world point to its place
 *     in the unit shape, the fade band and shape codes are what fog.sh reads, and the component round-trips.
 */

#include "../tests.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/rendering/ecs/components/fog_component.h>
#include <engine/rendering/ecs/components/bloom_component.h>
#include <engine/rendering/ecs/components/fog_volume_component.h>
#include <engine/rendering/ecs/components/ssr_component.h>
#include <engine/rendering/ecs/components/tonemapping_component.h>
#include <engine/rendering/ecs/components/volume_component.h>
#include <engine/rendering/pipeline/volume_resolver.h>
#include <engine/meta/rendering/light.hpp>
#include <serialization/associative_archive.h>

#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// Tolerance of the float comparisons.
constexpr float FOG_TOLERANCE = 1e-4f;

auto is_close(float actual, float expected) -> bool
{
    return std::abs(actual - expected) <= FOG_TOLERANCE * math::max(1.0f, std::abs(expected));
}

/// Settings that differ from the defaults in every field.
auto make_custom_settings() -> fog_pass::settings
{
    fog_pass::settings settings;
    settings.attenuation_distance = 120.0f;
    settings.base_height = -3.0f;
    settings.maximum_height = 80.0f;
    settings.albedo = math::color(0.5f, 0.6f, 0.7f, 1.0f);
    settings.anisotropy = 0.6f;
    settings.max_opacity = 0.8f;
    settings.start_distance = 12.0f;
    settings.sun_scattering = 2.0f;
    settings.ambient_scattering = 0.5f;
    settings.sky_affect = 0.25f;
    settings.sky_distance = 9000.0f;
    settings.volumetric = true;
    settings.volumetric_distance = 48.0f;
    settings.volumetric_quality = volumetric_fog_quality::ultra;
    settings.volumetric_slice_uniformity = 0.4f;
    settings.volumetric_history = 0.7f;
    settings.volumetric_gi = false;
    return settings;
}

auto add_fog_volume(scene& scn, const std::string& name, volume_mode mode, const fog_pass::settings& settings)
    -> entt::handle
{
    auto entity = scn.create_entity(name);
    auto& active = entity.get_or_emplace<active_component>();
    (void)active;
    auto& volume = entity.emplace<volume_component>();
    volume.mode = mode;
    volume.extents = {5.0f, 5.0f, 5.0f};
    volume.blend_distance = 10.0f;
    entity.emplace<fog_component>().settings = settings;
    return entity;
}

void test_settings_round_trip()
{
    std::printf("test_settings_round_trip\n");
    const auto expected = make_custom_settings();
    scene source("source");
    auto entity = source.create_entity("fog");
    auto& fog = entity.emplace<fog_component>();
    fog.enabled = false;
    fog.settings = expected;
    std::stringstream stream;
    save_to_stream(stream, source);
    scene loaded_scene("loaded");
    load_from_stream(stream, loaded_scene);
    bool found = false;
    loaded_scene.registry->view<fog_component>().each(
        [&](auto, const fog_component& loaded)
        {
            found = true;
            const auto& actual = loaded.settings;
            check(!loaded.enabled, "enabled round-trips");
            check(is_close(actual.attenuation_distance, expected.attenuation_distance), "attenuation distance");
            check(is_close(actual.base_height, expected.base_height), "base height");
            check(is_close(actual.maximum_height, expected.maximum_height), "maximum height");
            check(is_close(actual.albedo.value.x, expected.albedo.value.x) &&
                          is_close(actual.albedo.value.y, expected.albedo.value.y) &&
                          is_close(actual.albedo.value.z, expected.albedo.value.z),
                      "albedo");
            check(is_close(actual.anisotropy, expected.anisotropy), "anisotropy");
            check(is_close(actual.max_opacity, expected.max_opacity), "max opacity");
            check(is_close(actual.start_distance, expected.start_distance), "start distance");
            check(is_close(actual.sun_scattering, expected.sun_scattering), "sun scattering");
            check(is_close(actual.ambient_scattering, expected.ambient_scattering), "ambient scattering");
            check(is_close(actual.sky_affect, expected.sky_affect), "sky affect");
            check(is_close(actual.sky_distance, expected.sky_distance), "sky distance");
            check(actual.volumetric == expected.volumetric, "volumetric");
            check(is_close(actual.volumetric_distance, expected.volumetric_distance), "volumetric distance");
            check(actual.volumetric_quality == expected.volumetric_quality, "volumetric quality");
            check(is_close(actual.volumetric_slice_uniformity, expected.volumetric_slice_uniformity),
                      "volumetric slice uniformity");
            check(is_close(actual.volumetric_history, expected.volumetric_history), "volumetric history");
            check(actual.volumetric_gi == expected.volumetric_gi, "volumetric GI");
        });
    check(found, "the loaded scene has the fog component");
}

void test_volume_blending()
{
    std::printf("test_volume_blending\n");
    scene scn("volumes");
    fog_pass::settings global_settings;
    global_settings.attenuation_distance = 400.0f;
    fog_pass::settings local_settings;
    local_settings.attenuation_distance = 100.0f;
    add_fog_volume(scn, "global", volume_mode::global, global_settings);
    auto local = add_fog_volume(scn, "local", volume_mode::local, local_settings);
    const entt::handle no_camera{};

    const auto inside = resolve_post_process_volumes(scn, math::vec3(0.0f, 0.0f, 0.0f), no_camera);
    check(inside.has_fog, "fog resolves inside the local volume");
    check(is_close(inside.fog.attenuation_distance, 100.0f), "inside the local volume its settings win");

    // The local box ends at x = 5 and blends over 10 m: at x = 10 it contributes half.
    const auto halfway = resolve_post_process_volumes(scn, math::vec3(10.0f, 0.0f, 0.0f), no_camera);
    check(halfway.has_fog, "fog resolves in the blend region");
    check(is_close(halfway.fog.attenuation_distance, 250.0f), "half the blend distance away it lerps halfway");

    const auto outside = resolve_post_process_volumes(scn, math::vec3(100.0f, 0.0f, 0.0f), no_camera);
    check(outside.has_fog, "fog resolves outside the local volume");
    check(is_close(outside.fog.attenuation_distance, 400.0f), "outside the local volume the global one applies");

    local.get<fog_component>().settings.volumetric = true;
    const auto volumetric_inside = resolve_post_process_volumes(scn, math::vec3(0.0f, 0.0f, 0.0f), no_camera);
    const auto volumetric_far = resolve_post_process_volumes(scn, math::vec3(12.0f, 0.0f, 0.0f), no_camera);
    check(volumetric_inside.fog.volumetric, "a dominant local volume turns the volumetric fog on");
    check(!volumetric_far.fog.volumetric, "a minor local volume leaves the global one's volumetric switch");

    local.get<fog_component>().settings.volumetric_gi = false;
    const auto gi_inside = resolve_post_process_volumes(scn, math::vec3(0.0f, 0.0f, 0.0f), no_camera);
    const auto gi_far = resolve_post_process_volumes(scn, math::vec3(12.0f, 0.0f, 0.0f), no_camera);
    check(!gi_inside.fog.volumetric_gi, "a dominant local volume turns the fog's GI off");
    check(gi_far.fog.volumetric_gi, "a minor local volume leaves the global one's GI switch");

    local.get<fog_component>().enabled = false;
    const auto disabled = resolve_post_process_volumes(scn, math::vec3(0.0f, 0.0f, 0.0f), no_camera);
    check(!disabled.has_fog, "a dominant disabled local volume turns the fog off");
}

/// An effect that only a local volume has fades in over the blend distance, and one it turns off fades out.
void test_effects_fade_with_their_volume()
{
    std::printf("test_effects_fade_with_their_volume\n");
    scene scn("fading volumes");
    fog_pass::settings settings;
    settings.attenuation_distance = 100.0f;
    settings.max_opacity = 0.8f;
    auto local = add_fog_volume(scn, "local", volume_mode::local, settings);
    local.emplace<bloom_component>().settings.intensity = 0.4f;
    local.emplace<ssr_component>();
    local.emplace<tonemapping_component>();
    const entt::handle no_camera{};

    // The box ends at x = 5 and blends over 10 m.
    const auto inside = resolve_post_process_volumes(scn, math::vec3(0.0f, 0.0f, 0.0f), no_camera);
    check(is_close(inside.bloom.intensity, 0.4f) && is_close(inside.fog.max_opacity, 0.8f) &&
              is_close(inside.fog.attenuation_distance, 100.0f) && is_close(inside.weights.ssr, 1.0f),
          "inside the volume its effects have their full strength");
    const auto quarter = resolve_post_process_volumes(scn, math::vec3(12.5f, 0.0f, 0.0f), no_camera);
    check(quarter.has_bloom && is_close(quarter.bloom.intensity, 0.1f), "a quarter in, the bloom has a quarter of its strength");
    check(quarter.has_fog && is_close(quarter.fog.max_opacity, 0.2f) && is_close(quarter.fog.attenuation_distance, 400.0f),
          "and the fog a quarter of its opacity and density");
    check(quarter.has_ssr && is_close(quarter.weights.ssr, 0.25f), "and the reflections a quarter of their weight");
    const auto outside = resolve_post_process_volumes(scn, math::vec3(15.5f, 0.0f, 0.0f), no_camera);
    check(!outside.has_bloom && !outside.has_fog && !outside.has_ssr, "past the blend distance they are off");

    add_fog_volume(scn, "global", volume_mode::global, settings);
    const auto both = resolve_post_process_volumes(scn, math::vec3(12.5f, 0.0f, 0.0f), no_camera);
    check(is_close(both.fog.max_opacity, 0.8f), "an effect the global volume has too keeps its strength");
    local.get<fog_component>().enabled = false;
    const auto leaving = resolve_post_process_volumes(scn, math::vec3(12.5f, 0.0f, 0.0f), no_camera);
    check(leaving.has_fog && is_close(leaving.fog.max_opacity, 0.6f), "one the local volume turns off fades out");
}

/// A local volume acts in its box as it is turned and scaled, not in the world box around it.
void test_turned_volume()
{
    std::printf("test_turned_volume\n");
    scene scn("turned volume");
    fog_pass::settings settings;
    settings.max_opacity = 1.0f;
    auto entity = add_fog_volume(scn, "turned", volume_mode::local, settings);
    auto& volume = entity.get<volume_component>();
    volume.extents = {10.0f, 1.0f, 1.0f};
    volume.blend_distance = 4.0f;
    auto& transform = entity.get<transform_component>();
    transform.set_position_global(math::vec3(100.0f, 0.0f, 0.0f));
    transform.set_rotation_euler_global(math::vec3(0.0f, 45.0f, 0.0f));
    const entt::handle no_camera{};
    const auto opacity_at = [&](const math::vec3& along_axes)
    {
        const math::vec3 point = transform.get_transform_global().transform_coord(along_axes);
        const auto resolved = resolve_post_process_volumes(scn, point, no_camera);
        return resolved.has_fog ? resolved.fog.max_opacity : 0.0f;
    };
    check(is_close(opacity_at(math::vec3(9.9f, 0.0f, 0.0f)), 1.0f), "the camera is inside near the end of the long axis");
    check(is_close(opacity_at(math::vec3(0.0f, 0.0f, 3.0f)), 0.5f), "2 m beside the box, half the blend distance, it is half in");
    check(is_close(opacity_at(math::vec3(5.0f, 0.0f, 6.0f)), 0.0f), "a corner of the world box around it is outside");
    volume.extents = {-10.0f, 1.0f, 1.0f};
    check(is_close(opacity_at(math::vec3(9.9f, 0.0f, 0.0f)), 1.0f), "an extent typed as negative states the same box");

    // Scaled across, the distance is still in world units.
    transform.set_scale_global(math::vec3(1.0f, 1.0f, 2.0f));
    check(is_close(opacity_at(math::vec3(0.0f, 0.0f, 0.99f)), 1.0f), "the box grows with its entity's scale");
    check(is_close(opacity_at(math::vec3(0.0f, 0.0f, 2.0f)), 0.5f), "and the blend distance stays in metres");
}

void test_shader_params()
{
    std::printf("test_shader_params\n");
    check(!fog_pass::shader_params{}.is_enabled(), "a default-constructed value is fog off");

    const auto settings = make_custom_settings();
    fog_pass::sun_light sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.illuminance = {1000.0f, 2000.0f, 4000.0f};
    const math::vec3 camera_position(1.0f, 2.0f, 3.0f);
    const auto params = fog_pass::make_shader_params(settings, sun, camera_position);
    check(params.is_enabled(), "settings with a finite attenuation distance fog");
    check(is_close(params.density.x, 1.0f / settings.attenuation_distance), "extinction = 1 / attenuation distance");
    check(is_close(params.density.y, settings.base_height), "the base height passes through");
    const float density_at_maximum =
        std::exp(-params.density.z * (settings.maximum_height - settings.base_height));
    check(is_close(density_at_maximum, 0.001f), "the density at the maximum height is 0.1% of the base density");
    check(is_close(params.density.w, 1.0f - settings.max_opacity), "the transmittance floor is 1 - max opacity");
    check(is_close(params.range.x, settings.start_distance) && is_close(params.range.y, settings.sky_distance) &&
                  is_close(params.range.z, settings.sky_affect) && is_close(params.range.w, settings.anisotropy),
              "start distance, sky distance, sky affect and anisotropy pass through");
    const auto albedo = settings.albedo.to_linear().value;
    check(is_close(params.light.x, sun.illuminance.x * settings.sun_scattering) &&
                  is_close(params.light.z, sun.illuminance.z * settings.sun_scattering),
              "the light is the sun's illuminance x sun scattering, before any albedo");
    check(is_close(params.light.w, settings.ambient_scattering), "the light's w is the ambient scattering");
    check(is_close(params.albedo.x, albedo.x) && is_close(params.albedo.y, albedo.y), "the albedo is linear");
    check(is_close(params.camera.x, camera_position.x) && is_close(params.camera.y, camera_position.y),
              "the camera position passes through");

    auto inverted = settings;
    inverted.maximum_height = inverted.base_height - 10.0f;
    inverted.anisotropy = 2.0f;
    inverted.max_opacity = 3.0f;
    const auto clamped = fog_pass::make_shader_params(inverted, sun, camera_position);
    check(std::isfinite(clamped.density.z) && clamped.density.z > 0.0f,
              "a maximum height below the base keeps a finite falloff");
    check(clamped.range.w < 1.0f, "the anisotropy is clamped below 1");
    check(is_close(clamped.density.w, 0.0f), "max opacity is clamped to 1");
}

void test_volumetric_grids()
{
    std::printf("test_volumetric_grids\n");
    constexpr float wide = 16.0f / 9.0f;
    const auto low = fog_pass::get_volumetric_grid(volumetric_fog_quality::low, wide);
    const auto medium = fog_pass::get_volumetric_grid(volumetric_fog_quality::medium, wide);
    const auto high = fog_pass::get_volumetric_grid(volumetric_fog_quality::high, wide);
    const auto ultra = fog_pass::get_volumetric_grid(volumetric_fog_quality::ultra, wide);
    check(low == fog_pass::volumetric_grid{128, 72, 64}, "low is 128x72x64 at 16:9");
    check(medium == fog_pass::volumetric_grid{160, 90, 64}, "medium is 160x90x64 at 16:9");
    check(high == fog_pass::volumetric_grid{240, 135, 64}, "high is 240x135x64 at 16:9");
    check(ultra == fog_pass::volumetric_grid{240, 135, 128}, "ultra is 240x135x128 at 16:9");
    check(fog_pass::get_volumetric_grid(volumetric_fog_quality::medium, 0.0f) == medium,
              "a view without an aspect gets the 16:9 grid");
    check(fog_pass::get_volumetric_grid(volumetric_fog_quality::medium, std::nanf("")) == medium,
              "an aspect that is not a number gets the 16:9 grid");
    const auto narrow = fog_pass::get_volumetric_grid(volumetric_fog_quality::medium, 0.01f);
    const auto panorama = fog_pass::get_volumetric_grid(volumetric_fog_quality::ultra, 100.0f);
    check(narrow.width >= 16 && narrow.height == 90, "a very narrow view keeps a few columns");
    check(panorama.width <= 512 && panorama.depth == 128, "a very wide view is capped in columns");
    const auto off = fog_pass::shader_params{};
    check(!off.is_volumetric(), "a default-constructed value has no volumetric fog");
}

void test_gi_volume_grids()
{
    const auto high = fog_pass::get_gi_grid(fog_pass::get_volumetric_grid(volumetric_fog_quality::high, 16.0f / 9.0f));
    const auto ultra = fog_pass::get_gi_grid(fog_pass::get_volumetric_grid(volumetric_fog_quality::ultra, 16.0f / 9.0f));
    check(high == fog_pass::volumetric_grid{60, 34, 32}, "high's GI volume is 60x34x32: a cell per 4x4 froxels, rounded up");
    check(ultra == fog_pass::volumetric_grid{60, 34, 32}, "ultra's 128 slices keep 32 cells deep");
    check(fog_pass::get_gi_grid({5, 3, 20}) == fog_pass::volumetric_grid{2, 1, 20}, "a shallow column keeps a cell per slice");
}

auto make_point_light(const math::vec3& position, float range, float candela) -> fog_pass::local_light
{
    fog_pass::local_light light;
    light.position = position;
    light.range = range;
    light.intensity = math::vec3(candela);
    return light;
}

void test_local_light_picking()
{
    std::printf("test_local_light_picking\n");
    const math::vec3 camera(0.0f, 0.0f, 0.0f);
    constexpr float reach = 64.0f;
    std::vector<fog_pass::local_light> lights;
    lights.push_back(make_point_light({100.0f, 0.0f, 0.0f}, 10.0f, 1000.0f));
    lights.push_back(make_point_light({70.0f, 0.0f, 0.0f}, 10.0f, 1.0f));
    lights.push_back(make_point_light({5.0f, 0.0f, 0.0f}, 10.0f, 1.0f));
    lights.push_back(make_point_light({2.0f, 0.0f, 0.0f}, 10.0f, 50.0f));
    const auto picked = fog_pass::pick_local_lights(lights, camera, reach);
    check(picked.size() == 3, "a light whose reach ends past the fog's is dropped");
    check(picked.size() == 3 && picked[0].position.x == 2.0f, "the brightest at the camera comes first");
    check(picked.size() == 3 && picked[2].position.x == 70.0f, "a light just reaching the fog comes last");
    std::vector<fog_pass::local_light> many;
    for(std::uint32_t i = 0; i < fog_pass::max_local_lights + 8; ++i)
    {
        many.push_back(make_point_light({float(i), 0.0f, 0.0f}, 5.0f, 10.0f));
    }
    const auto capped = fog_pass::pick_local_lights(many, camera, reach);
    check(capped.size() == fog_pass::max_local_lights, "no more than max_local_lights are kept");
    check(!capped.empty() && capped.back().position.x < float(fog_pass::max_local_lights + 8),
              "the dimmest at the camera are the ones dropped");
}

void test_changed_lights()
{
    std::printf("test_changed_lights\n");
    std::vector<fog_pass::local_light> previous;
    for(std::uint32_t i = 0; i < 4; ++i)
    {
        previous.push_back(make_point_light({float(i), 0.0f, 0.0f}, 5.0f, 10.0f));
        previous.back().id = 100 + i;
    }
    check(fog_pass::find_changed_lights(previous, previous) == 0, "lights that stay as they were did not change");
    // The same lights in another order, one moved, one dimmed, and one new in place of the last.
    std::vector<fog_pass::local_light> current = {previous[1], previous[0], previous[2], previous[3]};
    current[2].position.y = 0.5f;
    current[1].intensity = math::vec3(2.0f);
    current[3].id = 200;
    const std::uint32_t changed = fog_pass::find_changed_lights(previous, current);
    check((changed & 0b0001u) == 0, "a light is matched by id, wherever it is in the list");
    check((changed & 0b0010u) != 0, "a dimmed light changed");
    check((changed & 0b0100u) != 0, "a moved light changed");
    check((changed & 0b1000u) != 0, "a light new since the previous frame changed");
    std::vector<fog_pass::local_light> many(fog_pass::max_local_lights + 4);
    check(fog_pass::find_changed_lights({}, many) == 0xFFFFFFFFu, "only max_local_lights lights have bits");
}

void test_light_volumetric_intensity_round_trip()
{
    std::printf("test_light_volumetric_intensity_round_trip\n");
    light saved;
    saved.type = light_type::spot;
    saved.volumetric_intensity = 2.5f;
    std::stringstream stream;
    {
        ser20::oarchive_associative_t archive(stream);
        try_save(archive, ser20::make_nvp("light", saved));
    }
    light loaded;
    {
        ser20::iarchive_associative_t archive(stream);
        try_load(archive, ser20::make_nvp("light", loaded));
    }
    check(is_close(loaded.volumetric_intensity, 2.5f), "the volumetric intensity round-trips");
    std::stringstream old_stream(R"({"light": {"type": 1, "intensity": 8.0, "point_data": {"range": 20.0}}})");
    light old_light;
    {
        ser20::iarchive_associative_t archive(old_stream);
        check(try_load(archive, ser20::make_nvp("light", old_light)), "a light saved before it loads");
    }
    check(is_close(old_light.volumetric_intensity, 1.0f), "and scatters in the fog at full strength");
}

auto make_fog_volume(const math::vec3& position, fog_volume_shape shape) -> fog_pass::fog_volume
{
    fog_pass::fog_volume volume;
    volume.world.set_position(position);
    volume.settings.shape = shape;
    return volume;
}

/// Where packed volume @p index puts the world point @p world_point in its unit shape (fog.sh fog_volume_unit_position).
auto unpack_unit_position(const fog_pass::packed_volumes& packed, size_t index, const math::vec3& world_point, const math::vec3& camera)
    -> math::vec3
{
    const math::vec4 offset(world_point - camera, 1.0f);
    const size_t base = index * fog_pass::fog_volume_vec4s;
    return {math::dot(packed[base], offset), math::dot(packed[base + 1], offset), math::dot(packed[base + 2], offset)};
}

void test_fog_volumes()
{
    std::printf("test_fog_volumes\n");
    const math::vec3 camera(1.0f, 2.0f, 3.0f);
    std::vector<fog_pass::fog_volume> volumes;
    for(std::uint32_t i = 0; i < fog_pass::max_fog_volumes + 4; ++i)
    {
        volumes.push_back(make_fog_volume(camera + math::vec3(float(i) * 10.0f, 0.0f, 0.0f), fog_volume_shape::box));
    }
    const auto picked = fog_pass::pick_fog_volumes(volumes, camera);
    check(picked.size() == fog_pass::max_fog_volumes, "no more than max_fog_volumes are kept");
    check(!picked.empty() && is_close(picked.front().world.get_position().x, camera.x + 150.0f) &&
                  is_close(picked.back().world.get_position().x, camera.x),
              "the nearest are kept, the farthest first");

    auto stretched = make_fog_volume({10.0f, 0.0f, 0.0f}, fog_volume_shape::ellipsoid);
    stretched.world.set_scale({2.0f, 1.0f, 1.0f});
    stretched.settings.extents = {3.0f, 4.0f, 5.0f};
    stretched.settings.edge_fade = 0.5f;
    stretched.settings.mode = fog_volume_mode::subtract;
    stretched.settings.attenuation_distance = 4.0f;
    const auto packed = fog_pass::pack_fog_volumes({stretched}, camera);
    const auto centre = unpack_unit_position(packed, 0, {10.0f, 0.0f, 0.0f}, camera);
    const auto x_surface = unpack_unit_position(packed, 0, {16.0f, 0.0f, 0.0f}, camera);
    const auto z_surface = unpack_unit_position(packed, 0, {10.0f, 0.0f, -5.0f}, camera);
    check(is_close(math::length(centre), 0.0f), "the volume's position is the unit shape's centre");
    check(is_close(x_surface.x, 1.0f), "the scaled extent along x reaches the unit surface");
    check(is_close(z_surface.z, -1.0f), "the extent along z reaches the unit surface");
    const auto params = packed[3];
    check(is_close(params.x, 0.25f), "the extinction is the inverse attenuation distance");
    check(is_close(params.y, 1.0f / 0.75f), "an ellipsoid's fade band is 1 - (1 - fade)^2");
    check(is_close(params.z, 3.0f), "a subtracting ellipsoid is shape 1 + 2");

    scene source("source");
    auto entity = source.create_entity("fog volume");
    auto& component = entity.emplace<fog_volume_component>();
    component.enabled = false;
    component.settings = stretched.settings;
    component.settings.noise_strength = 0.6f;
    component.settings.noise_size = 3.0f;
    std::stringstream stream;
    save_to_stream(stream, source);
    scene loaded_scene("loaded");
    load_from_stream(stream, loaded_scene);
    bool found = false;
    loaded_scene.registry->view<fog_volume_component>().each(
        [&](auto, const fog_volume_component& loaded)
        {
            found = true;
            const auto& actual = loaded.settings;
            check(!loaded.enabled && actual.shape == fog_volume_shape::ellipsoid && actual.mode == fog_volume_mode::subtract,
                      "enabled, shape and mode round-trip");
            check(is_close(actual.extents.z, 5.0f) && is_close(actual.attenuation_distance, 4.0f) &&
                          is_close(actual.edge_fade, 0.5f) && is_close(actual.noise_strength, 0.6f) &&
                          is_close(actual.noise_size, 3.0f),
                      "the extents, density, fade and noise round-trip");
        });
    check(found, "the loaded scene has the fog volume");
}

void run_fog_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_settings_round_trip());
    RUN_CASE(test_volume_blending());
    RUN_CASE(test_shader_params());
    RUN_CASE(test_volumetric_grids());
    RUN_CASE(test_gi_volume_grids());
    RUN_CASE(test_local_light_picking());
    RUN_CASE(test_changed_lights());
    RUN_CASE(test_light_volumetric_intensity_round_trip());
    RUN_CASE(test_fog_volumes());
}

} // namespace

REGISTER_TEST_SUITE("fog", run_fog_suite)
