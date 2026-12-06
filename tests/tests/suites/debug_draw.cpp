/*
 * Validation suite for the debug draw list (Gizmos.Draw* -> debug_draw_list).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "debug draw"
 *
 * These pin:
 *   - a disabled list (the player) stores nothing, and turning it off drops what it held;
 *   - a shape without a duration stays until the scripts update again, so a paused frame keeps it;
 *   - a shape with a duration ends when the clock passes it, and a frame that does not advance the clock (a paused
 *     game) holds it;
 *   - play end drops every game shape and keeps gizmo shapes;
 *   - frame drops and clears touch only their own source;
 *   - the shape and label caps drop what is past them, and labels are cut at a character boundary;
 *   - shapes with values that are no numbers are dropped;
 *   - script type names intern to stable ids;
 *   - has_shapes_of() follows the scene each shape belongs to;
 *   - a gizmo pass (the scripts' gizmo hooks) replaces the gizmos of the pass before, makes what it draws one-frame
 *     gizmo shapes of its scene, and leaves game shapes alone.
 */

#include "../tests.h"

#include <engine/rendering/debug_draw_list.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// Stands for the scenes shapes belong to: only compared, never read.
const auto* const DEBUG_DRAW_SCENE_A = reinterpret_cast<const scene*>(std::uintptr_t(0x1000));
const auto* const DEBUG_DRAW_SCENE_B = reinterpret_cast<const scene*>(std::uintptr_t(0x2000));

auto make_line(float duration, debug_draw_source source = debug_draw_source::game) -> debug_shape
{
    debug_shape shape;
    shape.kind = debug_shape_kind::line;
    shape.source = source;
    shape.a = {0.0f, 0.0f, 0.0f};
    shape.b = {1.0f, 0.0f, 0.0f};
    shape.duration = duration;
    shape.owner_scene = DEBUG_DRAW_SCENE_A;
    return shape;
}

auto make_label(const std::string& text) -> debug_shape
{
    debug_shape shape;
    shape.kind = debug_shape_kind::label;
    shape.text = text;
    shape.owner_scene = DEBUG_DRAW_SCENE_A;
    return shape;
}

auto make_enabled_list() -> debug_draw_list
{
    debug_draw_list list;
    list.set_enabled(true);
    return list;
}

void test_disabled_stores_nothing()
{
    debug_draw_list list;
    check(!list.add(make_line(0.0f)), "a disabled list refuses shapes");
    check_eq(list.get_shapes().size(), 0u, "a disabled list stores nothing");

    list.set_enabled(true);
    check(list.add(make_line(0.0f)) && list.add(make_line(5.0f)), "an enabled list keeps shapes");
    list.set_enabled(false);
    check_eq(list.get_shapes().size(), 0u, "turning the list off drops what it held");
}

void test_frame_shapes()
{
    auto list = make_enabled_list();
    list.add(make_line(0.0f));
    list.begin_frame(false, 0.0);
    check_eq(list.get_shapes().size(), 1u, "a paused frame keeps a shape without a duration");
    list.begin_frame(false, 10.0);
    check_eq(list.get_shapes().size(), 1u, "time alone does not end a shape without a duration");
    list.begin_frame(true, 0.016);
    check_eq(list.get_shapes().size(), 0u, "the scripts' next update drops a shape without a duration");
    check(list.get_seconds_left(make_line(0.0f)) < 0.0, "a shape without a duration has no seconds left");
}

void test_timed_shapes()
{
    auto list = make_enabled_list();
    list.add(make_line(0.5f));
    check_near(float(list.get_seconds_left(list.get_shapes().front())),
               0.5f,
               1e-6f,
               "a new timed shape has its duration left");
    list.begin_frame(true, 0.2);
    check_eq(list.get_shapes().size(), 1u, "a timed shape outlives the scripts' next update");
    check_near(float(list.get_seconds_left(list.get_shapes().front())),
               0.3f,
               1e-5f,
               "the clock counts its seconds down");
    for(int i = 0; i < 100; ++i)
    {
        list.begin_frame(false, 0.0);
    }
    check_eq(list.get_shapes().size(), 1u, "paused frames (no game time) hold a timed shape");
    list.begin_frame(true, 0.29);
    check_eq(list.get_shapes().size(), 1u, "a timed shape stays until its time has passed");
    list.begin_frame(true, 0.02);
    check_eq(list.get_shapes().size(), 0u, "a timed shape ends once its duration has passed");

    list.add(make_line(-1.0f));
    list.add(make_line(std::numeric_limits<float>::quiet_NaN()));
    list.begin_frame(true, 0.0);
    check_eq(list.get_shapes().size(), 0u, "a negative or NaN duration is no duration");
}

void test_play_end()
{
    auto list = make_enabled_list();
    list.add(make_line(0.0f));
    list.add(make_line(30.0f));
    list.add(make_line(0.0f, debug_draw_source::gizmo));
    list.end_play();
    check_eq(list.get_shapes().size(), 1u, "play end drops every game shape");
    check(list.get_shapes().front().source == debug_draw_source::gizmo, "play end keeps the gizmo shapes");
}

void test_sources()
{
    auto list = make_enabled_list();
    list.add(make_line(0.0f));
    list.add(make_line(0.0f, debug_draw_source::gizmo));
    list.begin_frame(true, 0.016);
    check_eq(list.get_shapes().size(), 1u, "the scripts' update drops only the game's frame shapes");
    list.drop_frame_shapes(debug_draw_source::gizmo);
    check_eq(list.get_shapes().size(), 0u, "a gizmo frame drops the gizmo shapes");

    list.add(make_line(5.0f));
    list.add(make_line(5.0f, debug_draw_source::gizmo));
    list.clear(debug_draw_source::gizmo);
    check(list.get_shapes().size() == 1u && list.get_shapes().front().source == debug_draw_source::game,
          "clearing a source keeps the other's shapes");
}

void test_caps()
{
    auto list = make_enabled_list();
    for(std::size_t i = 0; i < debug_draw_list::MAX_SHAPES; ++i)
    {
        list.add(make_line(0.0f));
    }
    check(!list.add(make_line(0.0f)), "a shape past the cap is dropped");
    check_eq(list.get_shapes().size(), debug_draw_list::MAX_SHAPES, "the list holds the cap's count");
    list.begin_frame(true, 0.016);
    check(list.add(make_line(0.0f)), "the next frame draws again");

    list.clear();
    std::size_t kept = 0;
    for(std::size_t i = 0; i < debug_draw_list::MAX_LABELS + 10; ++i)
    {
        kept += list.add(make_label("label")) ? 1 : 0;
    }
    check_eq(kept, debug_draw_list::MAX_LABELS, "labels past their cap are dropped");
    check(list.add(make_line(0.0f)), "the label cap leaves room for other shapes");
    list.begin_frame(true, 0.016);
    check(list.add(make_label("again")), "dropped labels free their room");

    // A three-byte character (U+20AC) that would straddle the byte limit is left out whole.
    std::string text(debug_draw_list::MAX_LABEL_BYTES - 1, 'a');
    text += "\xE2\x82\xAC";
    list.clear();
    list.add(make_label(text));
    check_eq(list.get_shapes().front().text.size(),
             debug_draw_list::MAX_LABEL_BYTES - 1,
             "a long label is cut before a character it would split");
}

void test_non_finite_values()
{
    auto list = make_enabled_list();
    auto shape = make_line(0.0f);
    shape.b.y = std::numeric_limits<float>::infinity();
    check(!list.add(shape), "a shape at an infinite point is dropped");
    auto sphere = make_line(0.0f);
    sphere.kind = debug_shape_kind::wire_sphere;
    sphere.radius = std::numeric_limits<float>::quiet_NaN();
    check(!list.add(sphere), "a sphere whose radius is no number is dropped");
    check_eq(list.get_shapes().size(), 0u, "nothing is stored for them");
}

void test_script_types()
{
    debug_draw_list list;
    const auto turret = list.intern_script_type("Game.Turret");
    const auto enemy = list.intern_script_type("Game.Enemy");
    check(turret != 0 && enemy != 0 && turret != enemy, "each script type gets an id of its own");
    check_eq(list.intern_script_type("Game.Turret"), std::size_t(turret), "a type keeps its id");
    check_eq(list.get_script_type_name(turret), std::string("Game.Turret"), "an id names its type");
    check_eq(list.intern_script_type(""), std::size_t{0}, "no type is id 0");
    check_eq(list.get_script_type_name(9999), std::string(), "an unknown id names nothing");
}

void test_scenes()
{
    auto list = make_enabled_list();
    check(!list.has_shapes_of(DEBUG_DRAW_SCENE_A), "an empty list has no shapes of a scene");
    list.add(make_line(0.0f));
    check(list.has_shapes_of(DEBUG_DRAW_SCENE_A), "a scene has the shapes drawn into it");
    check(!list.has_shapes_of(DEBUG_DRAW_SCENE_B), "another scene has none of them");
}

void test_gizmo_pass()
{
    auto list = make_enabled_list();
    list.add(make_line(5.0f));
    list.begin_gizmo_pass(DEBUG_DRAW_SCENE_B);
    // A hook draws a timed shape into the scene scripts run on: the pass makes it a frame gizmo of its own scene.
    list.add(make_line(5.0f));
    list.end_gizmo_pass();
    check_eq(list.get_shapes().size(), 2u, "a gizmo pass keeps the game's shapes and adds its own");
    const auto& gizmo = list.get_shapes().back();
    check(gizmo.source == debug_draw_source::gizmo, "a shape drawn in a gizmo pass is a gizmo");
    check(gizmo.owner_scene == DEBUG_DRAW_SCENE_B, "a shape drawn in a gizmo pass belongs to the pass's scene");
    check(list.get_seconds_left(gizmo) < 0.0, "a shape drawn in a gizmo pass has no duration");

    list.add(make_line(0.0f));
    const auto& after = list.get_shapes().back();
    check(after.source == debug_draw_source::game && after.owner_scene == DEBUG_DRAW_SCENE_A,
          "after the pass, shapes are the game's again");

    list.begin_frame(false, 10.0);
    check(list.has_shapes_of(DEBUG_DRAW_SCENE_B), "a gizmo stays past any duration until the gizmos draw again");
    list.begin_gizmo_pass(DEBUG_DRAW_SCENE_A);
    list.end_gizmo_pass();
    check(!list.has_shapes_of(DEBUG_DRAW_SCENE_B), "the next gizmo pass drops the gizmos of the pass before");
}

} // namespace

void run_debug_draw_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_disabled_stores_nothing());
    RUN_CASE(test_frame_shapes());
    RUN_CASE(test_timed_shapes());
    RUN_CASE(test_play_end());
    RUN_CASE(test_sources());
    RUN_CASE(test_caps());
    RUN_CASE(test_non_finite_values());
    RUN_CASE(test_script_types());
    RUN_CASE(test_scenes());
    RUN_CASE(test_gizmo_pass());
}

REGISTER_TEST_SUITE("debug draw", run_debug_draw_suite)
