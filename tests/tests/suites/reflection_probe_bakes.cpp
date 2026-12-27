/*
 * Validation suite for how reflection probe bakes share the frames.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "reflection probe bakes"
 *
 * What it pins:
 *   - probe_face_budget gives a frame the faces it starts with, at least one, and refuses a face past them;
 *   - every probe baking at once (a scene loading, play starting) renders no more faces in a frame than the
 *     budget, one probe after another, so each probe's reflection arrives whole as early as the budget allows;
 *   - probes without a capture take a frame's faces first, then bakes asked for whole, then refreshes;
 *   - a refresh renders no more than its own Faces Per Frame, and no more than the frame has left;
 *   - a probe the view does not see takes no faces, and no face starts once the frame has no render passes left
 *     for one;
 *   - a face the frame had no passes left for all of (lights without their shadows) ends the view's bakes, and a
 *     later frame renders it again;
 *   - a render outside the frame's budget (an asset preview) bakes a new probe whole in one render, even with the
 *     frame's budget spent;
 *   - where the GI reflections own a view, only environment probes are baked there; a probe some view left out
 *     and none used is set aside as if disabled (no bake waits on it, its capture is released), a probe also
 *     used by another view is not, and a set-aside probe a view uses again bakes whole;
 *   - the graphics settings' face budget round trips through a settings document, and a document without it
 *     leaves the value as it was;
 *   - capture faces look along the world axes from the probe's position whatever its rotation and scale (the
 *     lighting looks cubemaps up by world direction), and each face's far clip reaches as far as the rotated, scaled
 *     box does along that face's axis; a sphere reaches its range times the largest scale, a mirrored one too.
 *
 * The frames run through reflection_probe_system::bake_due_probes, the driver deferred::build_reflections runs,
 * with steps that count faces instead of rendering them.
 */

#include "../tests.h"

#include <engine/meta/settings/settings.hpp>
#include <engine/rendering/ecs/components/reflection_probe_component.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/systems/reflection_probe_system.h>
#include <engine/rendering/reflection_probe.h>
#include <engine/settings/settings.h>
#include <serialization/sparse_document.h>

#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

using probe_list = std::vector<std::unique_ptr<reflection_probe_component>>;

auto make_probes(std::size_t count) -> probe_list
{
    probe_list probes;
    for(std::size_t i = 0; i < count; ++i)
    {
        probes.push_back(std::make_unique<reflection_probe_component>());
    }
    return probes;
}

void set_method(reflection_probe_component& probe_comp, reflect_method method)
{
    auto probe = probe_comp.get_probe();
    probe.method = method;
    probe_comp.set_probe(probe);
}

/// The faces each probe rendered in one view.
using frame_faces = std::vector<std::size_t>;

/// What a view is like for the bakes of one frame.
struct view_conditions
{
    /// The GI's traced reflections own the view.
    bool gi_owns_reflections = false;
    /// The faces the frame's render passes have room for.
    std::size_t faces_with_room = std::numeric_limits<std::size_t>::max();
    /// The faces the frame's render passes have room for all of; the ones after them lack shadows.
    std::size_t whole_faces = std::numeric_limits<std::size_t>::max();
    /// The probes the view sees, by index; empty: every probe.
    std::vector<bool> sees;
};

/// One view's bakes with the probe system's driver, the steps counting faces and marking the captures that completed.
auto bake_view(probe_list& probes, probe_face_budget& budget, std::uint64_t frame, const view_conditions& view = {})
    -> frame_faces
{
    std::vector<probe_bake_candidate> candidates;
    for(std::size_t i = 0; i < probes.size(); ++i)
    {
        candidates.push_back({static_cast<entt::entity>(i), probes[i].get()});
    }
    const auto index_of = [](const probe_bake_candidate& candidate)
    {
        return static_cast<std::size_t>(entt::to_integral(candidate.entity));
    };

    frame_faces rendered(probes.size(), 0);
    std::size_t room = view.faces_with_room;
    std::size_t whole_faces = view.whole_faces;
    probe_bake_steps steps;
    steps.sees = [&](const probe_bake_candidate& candidate)
    {
        return view.sees.empty() || view.sees[index_of(candidate)];
    };
    steps.has_room_for_face = [&]
    {
        return room > 0;
    };
    steps.begin_probe = [](const probe_bake_candidate& /*candidate*/) {};
    steps.render_face = [&](const probe_bake_candidate& candidate, std::uint32_t /*face*/)
    {
        candidate.probe->hold_bake_offset(math::transform::identity());
        ++rendered[index_of(candidate)];
        --room;
        const bool is_whole = whole_faces > 0;
        whole_faces -= is_whole ? 1 : 0;
        return is_whole;
    };
    steps.end_probe = [](const probe_bake_candidate& candidate, bool is_complete)
    {
        if(is_complete)
        {
            candidate.probe->mark_capture_ready();
        }
    };
    reflection_probe_system::bake_due_probes(candidates, budget, view.gi_owns_reflections, frame, steps);
    return rendered;
}

/// The probes' frame updates, as reflection_probe_system::on_frame_update runs them.
void update_probes(probe_list& probes)
{
    for(auto& probe : probes)
    {
        probe->update(1.0f / 60.0f);
    }
}

/// One frame of bakes: the budget refilled, one view's bakes, then the probes' updates.
auto run_frame(probe_list& probes,
               probe_face_budget& budget,
               std::uint32_t faces_per_frame,
               std::uint64_t frame,
               const view_conditions& view = {}) -> frame_faces
{
    budget.begin_frame(faces_per_frame);
    frame_faces rendered = bake_view(probes, budget, frame, view);
    update_probes(probes);
    return rendered;
}

auto count_faces(const frame_faces& rendered) -> std::size_t
{
    std::size_t total = 0;
    for(const std::size_t faces : rendered)
    {
        total += faces;
    }
    return total;
}

/// Bakes every probe until it has a capture and nothing pending.
void settle(probe_list& probes, probe_face_budget& budget, std::uint64_t& frame)
{
    for(int i = 0; i < 64; ++i)
    {
        run_frame(probes, budget, 6, ++frame);
    }
}

void test_budget()
{
    std::printf("test_budget\n");
    probe_face_budget budget;
    budget.begin_frame(3);
    check_eq(budget.get_faces_left(), 3, "a frame starts with the faces it is given");
    check(budget.try_take() && budget.try_take() && budget.try_take(), "it gives them");
    check(!budget.try_take() && !budget.has_faces_left(), "and refuses a face past them");
    budget.begin_frame(0);
    check_eq(budget.get_faces_left(), 1, "a frame always has a face, so bakes finish");
    budget.begin_frame(6);
    check_eq(budget.get_faces_left(), 6, "the next frame starts over");
    check_eq(settings{}.graphics.reflection_probe_faces_per_frame, probe_face_budget::default_faces_per_frame,
             "the project setting starts at the budget's default");
}

void test_every_probe_baking_at_once()
{
    std::printf("test_every_probe_baking_at_once\n");
    // Eleven probes, as a scene with eleven probes loads or enters play: each wants a whole first bake.
    auto probes = make_probes(11);
    probe_face_budget budget;
    std::uint64_t frame = 0;

    const frame_faces first = run_frame(probes, budget, 6, ++frame);
    check_eq(count_faces(first), 6, "the first frame renders the budget's six faces, not 66");
    check(first[0] == 6 && probes[0]->has_capture(), "all six go to one probe, whose reflection is whole at once");
    check(!probes[1]->has_capture(), "the next probe waits for the next frame");

    std::size_t frames = 1;
    bool within_budget = true;
    while(frames < 40)
    {
        bool all_captured = true;
        for(const auto& probe : probes)
        {
            all_captured &= probe->has_capture() && !probe->is_dirty();
        }
        if(all_captured)
        {
            break;
        }
        within_budget &= count_faces(run_frame(probes, budget, 6, ++frame)) <= 6;
        ++frames;
    }
    check(within_budget, "no frame renders more faces than the budget");
    check_eq(frames, 11, "eleven probes take eleven frames at six faces a frame");

    auto slow = make_probes(3);
    frames = 0;
    while(frames < 40 && !slow[2]->has_capture())
    {
        check(count_faces(run_frame(slow, budget, 2, ++frame)) <= 2, "a budget of two renders two faces a frame");
        ++frames;
    }
    check_eq(frames, 9, "three probes take nine frames at two faces a frame");
}

void test_bake_order()
{
    std::printf("test_bake_order\n");
    auto probes = make_probes(3);
    probe_face_budget budget;
    std::uint64_t frame = 0;
    settle(probes, budget, frame);
    require(probes[0]->has_capture() && probes[1]->has_capture() && !probes[0]->is_dirty(),
            "the probes start baked and at rest");

    // Probe 0 refreshes time-sliced, probe 1 is asked to bake whole, probe 2 loses its capture.
    probes[0]->set_faces_per_frame(1);
    probes[0]->mark_dirty(false);
    probes[1]->mark_dirty(true);
    probes[2]->release_resources();
    probes[2]->mark_dirty(true);
    check(reflection_probe_system::get_bake_rank(*probes[2]) == probe_bake_rank::first_capture &&
              reflection_probe_system::get_bake_rank(*probes[1]) == probe_bake_rank::whole_bake &&
              reflection_probe_system::get_bake_rank(*probes[0]) == probe_bake_rank::refresh,
          "a probe without a capture ranks first, a whole bake next, a refresh last");

    const frame_faces first = run_frame(probes, budget, 6, ++frame);
    check(first[2] == 6 && first[1] == 0 && first[0] == 0, "the probe without a capture takes the whole frame");
    const frame_faces second = run_frame(probes, budget, 6, ++frame);
    check(second[1] == 6 && second[0] == 0, "the whole bake comes next");
    const frame_faces third = run_frame(probes, budget, 6, ++frame);
    check_eq(third[0], 1, "the refresh renders its own one face a frame");
}

void test_refresh_slices()
{
    std::printf("test_refresh_slices\n");
    auto probes = make_probes(1);
    probe_face_budget budget;
    std::uint64_t frame = 0;
    settle(probes, budget, frame);

    probes[0]->set_faces_per_frame(3);
    probes[0]->mark_dirty(false);
    check_eq(run_frame(probes, budget, 6, ++frame)[0], 3, "a refresh renders its Faces Per Frame with room to spare");
    check_eq(run_frame(probes, budget, 2, ++frame)[0], 2, "and no more than the frame has left");
    check_eq(run_frame(probes, budget, 6, ++frame)[0], 1, "it finishes with the face it still needs");
    check(probes[0]->has_capture() && !probes[0]->is_dirty(), "and rests");
}

void test_unseen_probes_and_render_pass_room()
{
    std::printf("test_unseen_probes_and_render_pass_room\n");
    auto probes = make_probes(3);
    probe_face_budget budget;
    std::uint64_t frame = 0;

    view_conditions view;
    view.sees = {false, true, true};
    const frame_faces seen = run_frame(probes, budget, 6, ++frame, view);
    check(seen[0] == 0 && seen[1] == 6, "a probe the view does not see takes no faces, the next one does");

    auto more = make_probes(3);
    probe_face_budget whole = probe_face_budget::unlimited();
    view_conditions tight;
    tight.faces_with_room = 8;
    const frame_faces rendered = bake_view(more, whole, ++frame, tight);
    check_eq(count_faces(rendered), 8, "no face starts once the frame's render passes have no room for one");
    check(rendered[0] == 6 && more[0]->has_capture() && rendered[1] == 2 && !more[1]->has_capture(),
          "the first probe completes, the second keeps its two faces for a later frame");
}

void test_faces_without_all_passes_render_again()
{
    std::printf("test_faces_without_all_passes_render_again\n");
    auto probes = make_probes(2);
    probe_face_budget budget;
    std::uint64_t frame = 0;

    view_conditions tight;
    tight.whole_faces = 3;
    const frame_faces first = run_frame(probes, budget, 12, ++frame, tight);
    check(first[0] == 4 && first[1] == 0, "the face that lacks passes is the view's last one this frame");
    check(!probes[0]->has_capture() && !probes[0]->already_generated(3), "and is not kept");

    const frame_faces second = run_frame(probes, budget, 12, ++frame);
    check(second[0] == 3 && probes[0]->has_capture(), "the next frame renders it again with the faces after it");
    check(second[1] == 6 && probes[1]->has_capture(), "and goes on with the next probe");
}

void test_preview_bakes_whole()
{
    std::printf("test_preview_bakes_whole\n");
    probe_face_budget frame_budget;
    frame_budget.begin_frame(1);
    check(frame_budget.try_take() && !frame_budget.has_faces_left(), "the views spent the frame's budget");

    // An asset preview's probes are new, and its picture is taken in one render.
    auto preview = make_probes(2);
    probe_face_budget own = probe_face_budget::unlimited();
    const frame_faces rendered = bake_view(preview, own, 1);
    check(rendered[0] == 6 && rendered[1] == 6, "a render outside the frame's budget bakes every face at once");
    check(preview[0]->has_capture() && preview[1]->has_capture(), "so its captures are complete within the render");
    check(own.has_faces_left(), "and its own budget does not run out");
}

void test_gi_reflections_leave_static_probes_out()
{
    std::printf("test_gi_reflections_leave_static_probes_out\n");
    reflection_probe environment;
    environment.method = reflect_method::environment;
    reflection_probe local;
    local.method = reflect_method::static_only;
    check(reflection_probe_system::is_used_in_view(environment, false) &&
              reflection_probe_system::is_used_in_view(local, false),
          "without GI reflections a view bakes and draws every probe");
    check(reflection_probe_system::is_used_in_view(environment, true),
          "with them the environment probes stay, for the rays that miss");
    check(!reflection_probe_system::is_used_in_view(local, true), "and the static probes are left out");

    // Probe 0 is an environment probe, probe 1 a static one; both want their first bake.
    auto probes = make_probes(2);
    set_method(*probes[0], reflect_method::environment);
    set_method(*probes[1], reflect_method::static_only);
    probe_face_budget budget;
    std::uint64_t frame = 0;
    view_conditions gi_view;
    gi_view.gi_owns_reflections = true;
    budget.begin_frame(12);
    const frame_faces rendered = bake_view(probes, budget, ++frame, gi_view);
    check(rendered[0] == 6 && rendered[1] == 0, "a GI view bakes the environment probe and not the static one");

    // The probe pass reports each probe's use; the frame update settles it.
    probes[0]->note_view_use(true);
    probes[1]->note_view_use(false);
    update_probes(probes);
    check(!probes[0]->is_set_aside() && probes[1]->is_set_aside(), "the static probe is set aside");
    check(!probes[1]->is_dirty() && !probes[1]->has_capture(),
          "as a disabled probe: no bake waits on it, and it holds no capture");

    probes[1]->mark_dirty(true);
    update_probes(probes);
    check(probes[1]->is_set_aside() && !probes[1]->is_dirty(),
          "a bake asked for while it is set aside (play starting) does not wait on it, with no new report");

    probes[1]->note_view_use(false);
    probes[1]->note_view_use(true);
    update_probes(probes);
    check(!probes[1]->is_set_aside() && probes[1]->is_dirty() && probes[1]->is_whole_bake(),
          "a view that uses it again brings it back with a whole bake, even with another view leaving it out");

    budget.begin_frame(6);
    check_eq(bake_view(probes, budget, ++frame)[1], 6, "and a view without GI reflections bakes it");
}

void test_capture_offset()
{
    std::printf("test_capture_offset\n");
    // Turned a quarter around Y and stretched along its own X, which lies along the world -Z axis.
    math::transform transform;
    transform.set_position(math::vec3(1.0f, 2.0f, 3.0f));
    transform.set_rotation_euler_degrees(0.0f, 90.0f, 0.0f);
    transform.set_scale(math::vec3(2.0f, 1.0f, 1.0f));

    reflection_probe probe;
    probe.method = reflect_method::static_only;
    probe.box_data.extents = math::vec3(1.0f, 2.0f, 3.0f);
    probe.capture_offset = math::vec3(0.5f, 1.0f, 0.0f);
    const math::vec3 offset = probe.get_world_capture_offset(transform);
    check_near(offset, math::vec3(0.0f, 1.0f, -1.0f), 1e-4f, "the capture point turns and scales with the probe");
    // Without the offset the faces reach 3, 2 and 2 along X, Y and Z, either way.
    const float box_reach[6] = {3.0f, 3.0f, 1.0f, 3.0f, 3.0f, 1.0f};
    for(uint32_t face = 0; face < 6; ++face)
    {
        check_near(probe.get_face_extents(face, transform, offset), box_reach[face], 1e-4f,
                   "box face " + std::to_string(face) + " reaches the box's side from the capture point");
    }

    const math::vec3 over(0.0f, 5.0f, 0.0f);
    check_near(probe.get_face_extents(2, transform, over), 0.0f, 1e-4f,
               "nothing of the box lies above a point over it");
    check_near(probe.get_face_extents(3, transform, over), 7.0f, 1e-4f, "and all of it lies below");

    probe.type = probe_type::sphere;
    probe.sphere_data.range = 5.0f;
    probe.capture_offset = math::vec3(2.0f, 0.0f, 0.0f);
    const auto mirrored = math::transform::scaling(math::vec3(-1.0f, 1.0f, 1.0f));
    const math::vec3 aside = probe.get_world_capture_offset(mirrored);
    check_near(aside, math::vec3(-2.0f, 0.0f, 0.0f), 1e-4f, "a mirrored probe mirrors it");
    check_near(probe.get_face_extents(0, mirrored, aside), 7.0f, 1e-4f,
               "the sphere's far side is further from the point");
    check_near(probe.get_face_extents(1, mirrored, aside), 3.0f, 1e-4f, "and its near side nearer");

    probe.method = reflect_method::environment;
    check_near(probe.get_world_capture_offset(mirrored), math::vec3(0.0f), 1e-4f,
               "an Environment probe captures from its centre");
}

void test_captured_offset_is_the_cubemaps_own()
{
    std::printf("test_captured_offset_is_the_cubemaps_own\n");
    probe_list probes = make_probes(1);
    set_method(*probes[0], reflect_method::static_only);
    probe_face_budget budget;
    std::uint64_t frame = 0;
    run_frame(probes, budget, 6, ++frame);
    require(probes[0]->has_capture() && !probes[0]->is_dirty(), "the probe has baked at its centre");
    check_near(probes[0]->get_captured_offset(), math::vec3(0.0f), 1e-4f, "its cubemap was captured there");

    const math::vec3 offset(1.0f, 2.0f, 3.0f);
    auto edited = probes[0]->get_probe();
    edited.capture_offset = offset;
    probes[0]->set_probe(edited);
    check(probes[0]->is_dirty(), "a new offset asks for a bake");
    for(int face = 0; face < 6; ++face)
    {
        check_near(probes[0]->get_captured_offset(), math::vec3(0.0f), 1e-4f,
                   "the old point is drawn until the bake completes");
        run_frame(probes, budget, 1, ++frame);
    }
    check_near(probes[0]->get_captured_offset(), offset, 1e-4f,
               "and the new point with the new cubemap, six faces later");
}

void test_a_bake_holds_one_capture_point()
{
    std::printf("test_a_bake_holds_one_capture_point\n");
    probe_list probes = make_probes(1);
    set_method(*probes[0], reflect_method::static_only);
    // An On Demand probe goes on with its bake when it is edited.
    probes[0]->set_update_mode(probe_update_mode::on_demand);
    probe_face_budget budget;
    std::uint64_t frame = 0;
    run_frame(probes, budget, 6, ++frame);
    require(!probes[0]->is_dirty(), "the probe has baked once");

    const auto move_capture_point = [&](const math::vec3& offset)
    {
        auto edited = probes[0]->get_probe();
        edited.capture_offset = offset;
        probes[0]->set_probe(edited);
    };
    const math::vec3 first(1.0f, 0.0f, 0.0f);
    const math::vec3 second(0.0f, 2.0f, 0.0f);
    move_capture_point(first);
    probes[0]->mark_dirty();
    for(int face = 0; face < 3; ++face)
    {
        run_frame(probes, budget, 1, ++frame);
    }
    move_capture_point(second);
    check_near(probes[0]->hold_bake_offset(math::transform::identity()), first, 1e-4f,
               "a point moved in the middle of a bake leaves the bake's own");
    for(int face = 0; face < 3; ++face)
    {
        run_frame(probes, budget, 1, ++frame);
    }
    check(!probes[0]->is_dirty(), "the bake completes");
    check_near(probes[0]->get_captured_offset(), first, 1e-4f,
               "and its cubemap is drawn from the point it was taken from");

    probes[0]->mark_dirty();
    for(int face = 0; face < 6; ++face)
    {
        run_frame(probes, budget, 1, ++frame);
    }
    check_near(probes[0]->get_captured_offset(), second, 1e-4f, "the next bake takes the new point");
}

void test_settings_round_trip()
{
    std::printf("test_settings_round_trip\n");
    settings saved;
    saved.graphics.reflection_probe_faces_per_frame = 3;
    const auto document = serialization::save_to_document(saved, "settings");
    settings loaded;
    check(serialization::load_from_document(document, "settings", loaded), "a settings document loads");
    check_eq(loaded.graphics.reflection_probe_faces_per_frame, 3, "the face budget round trips");

    const std::string key = "\"reflection_probe_faces_per_frame\"";
    std::string older = serialization::save_to_document(settings{}, "settings");
    const auto at = older.find(key);
    require(at != std::string::npos, "the document names the face budget");
    older.replace(at, key.size(), "\"unknown_setting\"");
    settings defaults;
    defaults.graphics.reflection_probe_faces_per_frame = 9;
    check(serialization::load_from_document(older, "settings", defaults), "a document without it loads");
    check_eq(defaults.graphics.reflection_probe_faces_per_frame, 9, "and leaves the value it had");
}

void test_face_cameras_and_reach()
{
    std::printf("test_face_cameras_and_reach\n");
    // Turned a quarter around Y and stretched along its own X: its X axis lies along the world Z axis, its Z along
    // the world X axis.
    math::transform transform;
    transform.set_position(math::vec3(1.0f, 2.0f, 3.0f));
    transform.set_rotation_euler_degrees(0.0f, 90.0f, 0.0f);
    transform.set_scale(math::vec3(2.0f, 1.0f, 1.0f));

    const math::vec3 face_axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for(uint32_t face = 0; face < 6; ++face)
    {
        const auto cam = camera::get_face_camera(face, transform);
        const auto forward = cam.z_unit_axis();
        check_near(math::distance(cam.get_position(), transform.get_position()), 0.0f, 1e-4f,
                   "face " + std::to_string(face) + " looks from the probe's position");
        check_near(math::dot(forward, face_axes[face]), 1.0f, 1e-4f,
                   "face " + std::to_string(face) + " looks along its world axis, not the probe's turned one");
    }

    reflection_probe probe;
    probe.type = probe_type::box;
    probe.box_data.extents = math::vec3(1.0f, 2.0f, 3.0f);
    // World half axes: 2 along Z (X extent 1 times scale 2), 2 along Y, 3 along X.
    const float box_reach[6] = {3.0f, 3.0f, 2.0f, 2.0f, 2.0f, 2.0f};
    for(uint32_t face = 0; face < 6; ++face)
    {
        check_near(probe.get_face_extents(face, transform, math::vec3(0.0f)), box_reach[face], 1e-4f,
                   "box face " + std::to_string(face) + " reaches as far as the box along its axis");
    }

    probe.type = probe_type::sphere;
    probe.sphere_data.range = 5.0f;
    math::transform mirrored;
    mirrored.set_scale(math::vec3(-2.0f, 1.0f, 1.0f));
    check_near(probe.get_face_extents(0, mirrored, math::vec3(0.0f)), 10.0f, 1e-4f,
               "a mirrored sphere reaches its range times its largest scale");
    check_near(probe.get_sphere_radius(math::vec3(-2.0f, -3.0f, -1.0f)), 15.0f, 1e-4f, "and lights that radius");

    probe.type = probe_type::box;
    probe.box_data.extents = math::vec3(5.0f);
    probe.box_data.transition_distance = 1.0f;
    check_near(probe.get_box_influence_radius(math::vec3(-1.0f, 1.0f, 1.0f)), math::length(math::vec3(6.0f)), 1e-4f,
               "a mirrored box's influence reaches past its corners");
    check_near(probe.get_box_influence_radius(math::vec3(10.0f)), math::length(math::vec3(60.0f)), 1e-3f,
               "a scaled box's fade scales with it, as the shader measures it in the box's units");

    // Probes layer by the influence they have in the world, scale included.
    reflection_probe big;
    big.type = probe_type::sphere;
    big.sphere_data.range = 2.0f;
    reflection_probe local;
    local.type = probe_type::sphere;
    local.sphere_data.range = 5.0f;
    check(big.get_influence_radius(math::vec3(10.0f)) > local.get_influence_radius(math::vec3(1.0f)),
          "a small range scaled up reaches further than a larger one unscaled");
}

void run_reflection_probe_bakes_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_budget());
    RUN_CASE(test_every_probe_baking_at_once());
    RUN_CASE(test_bake_order());
    RUN_CASE(test_refresh_slices());
    RUN_CASE(test_unseen_probes_and_render_pass_room());
    RUN_CASE(test_faces_without_all_passes_render_again());
    RUN_CASE(test_preview_bakes_whole());
    RUN_CASE(test_gi_reflections_leave_static_probes_out());
    RUN_CASE(test_settings_round_trip());
    RUN_CASE(test_face_cameras_and_reach());
    RUN_CASE(test_capture_offset());
    RUN_CASE(test_captured_offset_is_the_cubemaps_own());
    RUN_CASE(test_a_bake_holds_one_capture_point());
}

} // namespace

REGISTER_TEST_SUITE("reflection probe bakes", run_reflection_probe_bakes_suite)
