/*
 * Validation suite for lights: their color, how dark their shadows are and how far from the camera they are drawn.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "lights"
 *
 * The suite brings up bgfx on the Noop renderer for its own duration: buffer handles are real, nothing reaches a
 * device.
 *
 * What it pins:
 *   - a light without a temperature shines with its picker color in linear space; at 6500 K the temperature changes
 *     nothing, below it the light is warmer and above it colder, always as bright, and never outside 1000 to 15000 K;
 *   - the picker color tints the color of the temperature;
 *   - a light with a draw distance is whole up to where its fade starts, half way through at half, and off from its
 *     draw distance on; a fade of 0 switches it off there; one without a distance and a directional light never fade;
 *   - the light list the GI and the path tracer read: a light is dimmed to what the nearest camera sees, a light past
 *     its distance keeps a dark record without shadows, so the order of the records stays, and the GI's intensity
 *     changes in steps while the direct one is exact;
 *   - the cameras that list serves: one that renders every few frames and one that renders each frame both count in
 *     every frame, and one that stopped rendering does not count for long;
 *   - a record holds how dark the light's shadows are, 0 for a light that casts none.
 */

#include "../tests.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/gpu_light_buffer.h>
#include <engine/rendering/light.h>
#include <graphics/graphics.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

auto make_temperature_light(float kelvin) -> light
{
    light source;
    source.use_temperature = true;
    source.temperature = kelvin;
    return source;
}

void test_temperature_color()
{
    light plain;
    plain.color = math::color(0.5f, 0.25f, 1.0f, 1.0f);
    const auto picked = plain.color.to_linear().value;
    check_near(plain.get_linear_color(), math::vec3(picked), 1e-6f, "a light has its picker color");
    plain.temperature = 2700.0f;
    check_near(plain.get_linear_color(), math::vec3(picked), 1e-6f, "a temperature that is not used changes nothing");

    const math::vec3 daylight = make_temperature_light(6500.0f).get_linear_color();
    check_near(daylight, math::vec3(1.0f), 1e-4f, "a light of 6500 K is white");
    const math::vec3 bulb = make_temperature_light(2700.0f).get_linear_color();
    check(bulb.x > 1.5f && bulb.x > bulb.y && bulb.y > bulb.z && bulb.z < 0.3f, "a light of 2700 K is orange");
    const math::vec3 sky = make_temperature_light(12000.0f).get_linear_color();
    check(sky.z > 1.3f && sky.z > sky.y && sky.y > sky.x, "a light of 12000 K is blue");
    for(const float kelvin : {1000.0f, 1900.0f, 2700.0f, 4000.0f, 6500.0f, 10000.0f, 15000.0f})
    {
        const math::vec3 color = make_temperature_light(kelvin).get_linear_color();
        check_near(math::color::get_luminance(color),
                   1.0f,
                   1e-4f,
                   "a light is as bright at " + std::to_string(int(kelvin)) + " K");
        check(math::min(color.x, math::min(color.y, color.z)) >= 0.0f, "no channel of it is negative");
    }
    check_near(make_temperature_light(100.0f).get_linear_color(),
               make_temperature_light(1000.0f).get_linear_color(),
               1e-6f,
               "a temperature below the range is the range's end");

    light tinted = make_temperature_light(2700.0f);
    tinted.color = plain.color;
    check_near(tinted.get_linear_color(), bulb * math::vec3(picked), 1e-4f, "the picker color tints the light");

    check_near(math::vec3(plain.get_display_color().value),
               math::vec3(plain.color.value),
               1e-4f,
               "a light without a temperature shows its picker color");
    const float brightest = math::max(bulb.x, math::max(bulb.y, bulb.z));
    check_near(math::vec3(make_temperature_light(2700.0f).get_display_color().to_linear().value),
               bulb / brightest,
               1e-4f,
               "a color too bright for a screen shows with its hue");
}

void test_draw_fade()
{
    light lamp;
    lamp.type = light_type::point;
    const auto get_fade = [&](float distance) -> float
    {
        const math::vec3 position(3.0f, -2.0f, 5.0f);
        return lamp.compute_draw_fade(position, position + math::vec3(0.0f, 0.0f, distance));
    };
    check(get_fade(1.0e6f) == 1.0f, "a light without a draw distance is drawn at any distance");
    lamp.max_draw_distance = 80.0f;
    lamp.draw_distance_fade = 10.0f;
    check(get_fade(0.0f) == 1.0f && get_fade(70.0f) == 1.0f,
          "a light is whole up to its fade");
    check_near(get_fade(75.0f), 0.5f, 1e-5f, "half way through the fade half of it is left");
    check(get_fade(80.0f) == 0.0f && get_fade(500.0f) == 0.0f,
          "it is off from its draw distance on");
    lamp.draw_distance_fade = 0.0f;
    check(get_fade(79.9f) == 1.0f && get_fade(80.0f) == 0.0f,
          "without a fade it switches off at the distance");
    lamp.draw_distance_fade = 200.0f;
    check_near(get_fade(0.0f), 0.4f, 1e-5f, "a fade longer than the distance dims the light up close");

    lamp.draw_distance_fade = 10.0f;
    lamp.intensity = 6.0f;
    light seen = lamp;
    seen.fade_for_camera(math::vec3(0.0f, 0.0f, 75.0f), math::vec3(0.0f));
    check_near(seen.intensity, 3.0f, 1e-4f, "a camera in the fade sees the light dimmed");

    light sun;
    sun.type = light_type::directional;
    sun.intensity = 6.0f;
    sun.max_draw_distance = 80.0f;
    sun.fade_for_camera(math::vec3(0.0f, 0.0f, 500.0f), math::vec3(0.0f));
    check(sun.intensity == 6.0f, "a directional light never fades");
}

/// Adds a point light of intensity 8 at @p position with a draw distance of 80 m and a fade of 10 m.
auto add_lamp(scene& scn, const math::vec3& position) -> entt::handle
{
    auto entity = scn.create_entity("Lamp");
    entity.emplace_or_replace<active_component>();
    entity.get_or_emplace<transform_component>().set_position_global(position);
    light lamp;
    lamp.type = light_type::point;
    lamp.intensity = 8.0f;
    lamp.max_draw_distance = 80.0f;
    lamp.draw_distance_fade = 10.0f;
    entity.get_or_emplace<light_component>().set_light(lamp);
    return entity;
}

/// The @p lane-th float of the record @p lights holds for @p entity; -1 when it holds none.
auto get_record_value(const gpu_light_buffer& lights, entt::entity entity, size_t lane) -> float
{
    const auto& entities = lights.get_light_entities();
    for(size_t i = 0; i < entities.size(); ++i)
    {
        if(entities[i] == entity)
        {
            return lights.get_light_data()[i * gpu_light_buffer::light_vec4_stride * 4u + lane];
        }
    }
    return -1.0f;
}

void test_light_eyes()
{
    const int main_view = 0;
    const int mirror_view = 0;
    const int panel_view = 0;
    const auto main_eye = [](uint64_t frame) -> math::vec3
    {
        return math::vec3(float(frame), 0.0f, 0.0f);
    };
    const math::vec3 mirror_eye(0.0f, 500.0f, 0.0f);

    // The mirror's camera renders before the main one, every third frame. The list is packed at the first ask.
    light_eyes eyes;
    constexpr uint64_t first_frame = 100;
    for(uint64_t frame = first_frame; frame < first_frame + 12; ++frame)
    {
        const bool is_mirror_due = (frame - first_frame) % 3 == 0;
        if(is_mirror_due)
        {
            eyes.ask(&mirror_view, mirror_eye, frame);
        }
        else
        {
            eyes.ask(&main_view, main_eye(frame), frame);
        }
        const auto seen = eyes.collect(frame);
        // Each camera is known from its second ask on.
        if(frame >= first_frame + 4)
        {
            const std::string when = " in frame " + std::to_string(frame - first_frame);
            check(seen.size() == 2, "both cameras count" + when);
            const math::vec3 expected = main_eye(is_mirror_due ? frame - 1 : frame);
            check(std::find(seen.begin(), seen.end(), expected) != seen.end(),
                  "the main camera counts where it stood last" + when);
        }
        eyes.ask(&main_view, main_eye(frame), frame);
    }

    // A camera that stopped rendering no longer keeps the lights around it lit.
    uint64_t frame = first_frame + 12;
    for(; frame < first_frame + 20; ++frame)
    {
        eyes.ask(&main_view, main_eye(frame), frame);
    }
    check(eyes.collect(frame - 1).size() == 1, "a camera that stopped asking does not count for long");

    // One that comes back counts at once.
    eyes.ask(&mirror_view, mirror_eye, frame);
    check(eyes.collect(frame).size() == 2, "it counts again from its next ask on");
    eyes.ask(&panel_view, mirror_eye, frame);
    check(eyes.collect(frame).size() == 3, "a new camera counts in the frame it asks");
    eyes.clear();
    check(eyes.collect(frame).empty(), "a cleared list holds no camera");
}

void test_light_list()
{
    constexpr size_t intensity_lane = 11;
    constexpr size_t shadow_lane = 15;
    using intensity_kind = gpu_light_buffer::intensity_kind;
    scene scn("light_list");
    const auto lamp = add_lamp(scn, math::vec3(0.0f));
    const auto other = add_lamp(scn, math::vec3(1000.0f, 0.0f, 0.0f));
    auto faint = lamp.get<light_component>().get_light();
    faint.shadow_params.strength = 0.25f;
    lamp.get<light_component>().set_light(faint);

    gpu_light_buffer lights;
    const math::vec3 near_eye(0.0f, 0.0f, 10.0f);
    const math::vec3 fading_eye(0.0f, 0.0f, 77.3f);
    const math::vec3 far_eye(0.0f, 0.0f, 400.0f);
    lights.update(scn, intensity_kind::direct, {&near_eye, 1});
    check(get_record_value(lights, lamp, intensity_lane) == 8.0f, "a light near the camera is whole");
    check_near(get_record_value(lights, lamp, shadow_lane), 0.25f, 1e-6f, "its record holds how dark its shadows are");
    check(lights.get_light_count() == 2 && get_record_value(lights, other, intensity_lane) == 0.0f &&
              get_record_value(lights, other, shadow_lane) == 0.0f,
          "a light past its draw distance keeps a dark record without shadows");
    const auto order = lights.get_light_entities();

    lights.update(scn, intensity_kind::direct, {&fading_eye, 1});
    check_near(get_record_value(lights, lamp, intensity_lane), 8.0f * 0.27f, 1e-3f, "the direct one fades exactly");
    lights.update(scn, intensity_kind::indirect, {&fading_eye, 1});
    check_near(get_record_value(lights, lamp, intensity_lane), 8.0f * 4.0f / 16.0f, 1e-4f, "the GI's fades in steps");
    const auto revision = lights.get_revision();
    const math::vec3 moved_eye = fading_eye + math::vec3(0.0f, 0.0f, 0.1f);
    lights.update(scn, intensity_kind::indirect, {&moved_eye, 1});
    check(lights.get_revision() == revision, "a camera that moves within a step changes no record");

    const std::vector<math::vec3> eyes{far_eye, near_eye};
    lights.update(scn, intensity_kind::indirect, eyes);
    check(get_record_value(lights, lamp, intensity_lane) == 8.0f, "a light is as bright as the nearest camera sees it");
    lights.update(scn, intensity_kind::indirect, {&far_eye, 1});
    check(get_record_value(lights, lamp, intensity_lane) == 0.0f && lights.get_light_entities() == order,
          "a light no camera sees is dark, and the records keep their order");

    auto shadowless = faint;
    shadowless.casts_shadows = false;
    lamp.get<light_component>().set_light(shadowless);
    lights.update(scn, intensity_kind::direct, {&near_eye, 1});
    check(get_record_value(lights, lamp, shadow_lane) == 0.0f, "a light that casts no shadows says so");
    lights.shutdown();
}

void run_lights_suite(rtti::context& /*ctx*/)
{
    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    require(gfx::init(init), "bgfx starts on the Noop renderer");
    RUN_CASE(test_temperature_color());
    RUN_CASE(test_draw_fade());
    RUN_CASE(test_light_eyes());
    RUN_CASE(test_light_list());
    gfx::shutdown();
}

} // namespace

REGISTER_TEST_SUITE("lights", run_lights_suite)
