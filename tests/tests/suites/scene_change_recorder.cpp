/*
 * Validation suite for the scene change recorder: the record a script command's undo step is made from.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "scene change recorder"
 *
 * The cases drive the recorder through the calls the script bindings make (reach an entity, reach a component,
 * destroy through the observer) and change the scene the way bindings do. They pin:
 *   - undo puts the scene back byte for byte as a scene save sees it, and redo puts the record's result back,
 *     for changed values, added and removed components, made and destroyed subtrees, reparents and reorders;
 *   - an entity made during the record and then given children that existed before comes back on redo;
 *   - a record that only reads changes nothing;
 *   - the whole-scene check finds nothing when every change was reached, and names a change that was not;
 *   - the record's cost follows what it touches: 10 entities of a 100k-entity scene cost what they cost in a
 *     100-entity scene, and only they are saved.
 */

#include "../tests.h"

#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/test_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/scripting/scene_change_recorder.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

auto save_scene_text(const scene& scn) -> std::string
{
    std::stringstream stream;
    save_to_stream(stream, scn);
    return stream.str();
}

/// Compares two scene saves and names the first line that differs, rather than printing both.
void check_same_scene(const std::string& actual, const std::string& expected, const std::string& what)
{
    if(actual == expected)
    {
        check(true, what);
        return;
    }
    std::istringstream actual_lines(actual);
    std::istringstream expected_lines(expected);
    std::string actual_line;
    std::string expected_line;
    size_t line = 0;
    while(true)
    {
        const bool has_actual = static_cast<bool>(std::getline(actual_lines, actual_line));
        const bool has_expected = static_cast<bool>(std::getline(expected_lines, expected_line));
        ++line;
        if(!has_actual || !has_expected || actual_line != expected_line)
        {
            // Both saves are kept for a diff.
            static int failure = 0;
            const auto stem = "scene_" + std::to_string(++failure);
            const auto actual_path = temp_path(stem + "_actual.json");
            const auto expected_path = temp_path(stem + "_expected.json");
            std::ofstream(actual_path, std::ios::binary) << actual;
            std::ofstream(expected_path, std::ios::binary) << expected;
            check(false,
                  what + " (line " + std::to_string(line) + ": got '" + (has_actual ? actual_line : "<end>") +
                      "', expected '" + (has_expected ? expected_line : "<end>") + "'; saves in " +
                      actual_path.parent_path().string() + ")");
            return;
        }
    }
}

auto test_component_type() -> entt::id_type
{
    return entt::type_hash<test_component>::value();
}

auto transform_type() -> entt::id_type
{
    return entt::type_hash<transform_component>::value();
}

/// Undoes and redoes @p changes twice, comparing the scene with the saves before and after the record each time.
void check_undo_and_redo(scene& world,
                         const scene_change_set& changes,
                         const std::string& before,
                         const std::string& after)
{
    for(int round = 1; round <= 2; ++round)
    {
        const auto suffix = " (round " + std::to_string(round) + ")";
        changes.restore_before();
        check_same_scene(save_scene_text(world), before, "undo gives the scene from before the record" + suffix);
        changes.restore_after();
        check_same_scene(save_scene_text(world), after, "redo gives the scene the record left" + suffix);
    }
}

void test_changed_values_and_components()
{
    scene world("recorder_values");
    auto changed = world.create_entity("changed");
    changed.emplace<test_component>().str = "before";
    auto gains = world.create_entity("gains a component");
    auto loses = world.create_entity("loses a component");
    loses.emplace<test_component>().i32 = 3;
    auto read = world.create_entity("only read");
    read.emplace<test_component>().f = 1.5f;
    world.create_entity("untouched");
    const auto before = save_scene_text(world);

    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    require(recorder.start(), "the record starts");
    recorder.reach_component(changed, test_component_type());
    changed.get<test_component>().str = "after";
    changed.get<test_component>().i32 = 7;
    recorder.reach_entity(gains);
    gains.emplace<test_component>().f = 2.5f;
    recorder.reach_entity(loses);
    loses.remove<test_component>();
    recorder.reach_component(read, test_component_type());
    recorder.reach_component(read, transform_type());
    auto changes = recorder.stop();
    const auto after = save_scene_text(world);

    check(recorder.get_missed_changes().empty(), "the whole-scene check finds nothing missed");
    check_eq(changes.count_changed(), 3, "three entities changed");
    check_eq(changes.count_created(), 0, "no entity was made");
    check_eq(changes.count_destroyed(), 0, "no entity was destroyed");
    check_eq(recorder.get_saved_entity_count(), 4, "the record saved the four entities it reached");
    check_undo_and_redo(world, changes, before, after);
}

void test_made_and_destroyed_subtrees()
{
    scene world("recorder_subtrees");
    auto parent = world.create_entity("parent");
    world.create_entity("kept", parent);
    auto doomed = world.create_entity("doomed", parent);
    world.create_entity("doomed child", doomed).emplace<test_component>().str = "child";
    world.create_entity("last", parent);
    auto doomed_root = world.create_entity("doomed root");
    world.create_entity("other root");
    const auto before = save_scene_text(world);

    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    std::vector<std::string> hooked;
    recorder.on_destroy = [&](entt::handle top)
    {
        hooked.push_back(top.get<tag_component>().name);
    };
    require(recorder.start(), "the record starts");
    auto made = scene::create_entity(*world.registry, "made", parent);
    scene::create_entity(*world.registry, "made child", made).emplace<test_component>().u8 = 9;
    world.create_entity("made root");
    auto made_and_gone = world.create_entity("made and gone");
    check(recorder.destroy_entity(doomed), "the record destroys an entity code hands it");
    check(recorder.destroy_entity(doomed_root), "the record destroys a root code hands it");
    check(recorder.destroy_entity(made_and_gone), "the record destroys an entity it saw made");
    auto changes = recorder.stop();
    const auto after = save_scene_text(world);

    check(recorder.get_missed_changes().empty(), "the whole-scene check finds nothing missed");
    check_eq(changes.count_created(), 3, "three entities were made and kept");
    check_eq(changes.count_destroyed(), 3, "the doomed entity, its child and the doomed root were destroyed");
    check_eq(changes.count_changed(), 0, "no other entity changed");
    check_eq(hooked.size(), 3, "the destroy hook heard each destroyed top");

    hooked.clear();
    changes.restore_before(
        [&](entt::handle top)
        {
            hooked.push_back(top.get<tag_component>().name);
        });
    check_same_scene(save_scene_text(world), before, "undo brings the destroyed subtrees back and removes the made ones");
    check(std::find(hooked.begin(), hooked.end(), "made") != hooked.end() &&
              std::find(hooked.begin(), hooked.end(), "made child") == hooked.end(),
          "undo hands the hook the top of each made subtree only");
    changes.restore_after();
    check_same_scene(save_scene_text(world), after, "redo makes them again and destroys the doomed ones");
    check_undo_and_redo(world, changes, before, after);
}

void test_reparents_and_reorders()
{
    scene world("recorder_hierarchy");
    auto first = world.create_entity("first parent");
    first.get<transform_component>().set_position_local({1.0f, 2.0f, 3.0f});
    auto a = world.create_entity("a", first);
    world.create_entity("b", first);
    auto c = world.create_entity("c", first);
    auto second = world.create_entity("second parent");
    second.get<transform_component>().set_rotation_euler_local({0.0f, 90.0f, 0.0f});
    auto x = world.create_entity("x", second);
    x.get<transform_component>().set_position_local({0.5f, 0.0f, 0.0f});
    auto root = world.create_entity("root that becomes a child");
    world.create_entity("other root");
    const auto before = save_scene_text(world);

    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    require(recorder.start(), "the record starts");
    recorder.reach_component(a, transform_type());
    a.get<transform_component>().set_parent(second, true);
    recorder.reach_component(root, transform_type());
    root.get<transform_component>().set_parent(first, false);
    recorder.reach_component(x, transform_type());
    x.get<transform_component>().set_parent({}, true);
    recorder.reach_component(c, transform_type());
    c.get<transform_component>().set_sibling_index(0);
    auto changes = recorder.stop();
    const auto after = save_scene_text(world);

    check(recorder.get_missed_changes().empty(), "the whole-scene check finds nothing missed");
    check_eq(changes.count_changed(), 3, "the three entities that changed parent changed");
    check_eq(changes.orders_before.size(), 2, "the two parents whose children changed keep their order from before");
    check_undo_and_redo(world, changes, before, after);
}

void test_move_out_and_back_is_an_order_change()
{
    scene world("recorder_out_and_back");
    auto parent = world.create_entity("parent");
    auto first = world.create_entity("first", parent);
    world.create_entity("second", parent);
    auto elsewhere = world.create_entity("elsewhere");
    const auto before = save_scene_text(world);

    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    require(recorder.start(), "the record starts");
    recorder.reach_component(first, transform_type());
    first.get<transform_component>().set_parent(elsewhere, false);
    first.get<transform_component>().set_parent(parent, false);
    auto changes = recorder.stop();
    const auto after = save_scene_text(world);

    check(recorder.get_missed_changes().empty(), "the whole-scene check finds nothing missed");
    check_eq(changes.count_changed(), 0, "the entity is back under its parent");
    check(!changes.empty(), "its new place among its siblings is still a change");
    check_undo_and_redo(world, changes, before, after);
}

void test_swapped_ancestry_swaps_back()
{
    scene world("recorder_swap");
    auto upper = world.create_entity("upper");
    auto lower = world.create_entity("lower", upper);
    lower.get<transform_component>().set_position_local({0.0f, 1.0f, 0.0f});
    world.create_entity("beside", upper);
    const auto before = save_scene_text(world);

    // The lower entity is reached first, so undo puts it back under the upper one before the upper one leaves it.
    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    require(recorder.start(), "the record starts");
    recorder.reach_component(lower, transform_type());
    recorder.reach_component(upper, transform_type());
    lower.get<transform_component>().set_parent({}, true);
    upper.get<transform_component>().set_parent(lower, true);
    auto changes = recorder.stop();
    const auto after = save_scene_text(world);

    check(recorder.get_missed_changes().empty(), "the whole-scene check finds nothing missed");
    check(upper.get<transform_component>().get_parent() == lower, "the record swapped the two entities");
    check_undo_and_redo(world, changes, before, after);
}

void test_made_parent_takes_existing_children()
{
    scene world("recorder_grouping");
    auto a = world.create_entity("a");
    a.get<transform_component>().set_position_local({4.0f, 0.0f, 0.0f});
    auto b = world.create_entity("b");
    world.create_entity("c");
    const auto before = save_scene_text(world);

    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    require(recorder.start(), "the record starts");
    recorder.reach_component(a, transform_type());
    recorder.reach_component(b, transform_type());
    auto group = world.create_entity("group");
    group.get<transform_component>().set_position_local({1.0f, 1.0f, 1.0f});
    a.get<transform_component>().set_parent(group, true);
    b.get<transform_component>().set_parent(group, true);
    auto changes = recorder.stop();
    const auto after = save_scene_text(world);

    check(recorder.get_missed_changes().empty(), "the whole-scene check finds nothing missed");
    check_eq(changes.count_created(), 1, "the group was made");
    check_eq(changes.count_changed(), 2, "the two grouped entities changed");
    check_undo_and_redo(world, changes, before, after);
}

void test_reading_changes_nothing()
{
    scene world("recorder_reads");
    auto parent = world.create_entity("parent");
    auto child = world.create_entity("child", parent);
    child.emplace<test_component>();
    scene_change_recorder recorder(*world.registry);
    require(recorder.start(), "the record starts");
    recorder.reach_entity(parent);
    recorder.reach_component(child, test_component_type());
    recorder.reach_component(child, transform_type());
    auto changes = recorder.stop();
    check(changes.empty(), "a record that only reads holds no change");
    check_eq(recorder.get_saved_entity_count(), 2, "the two reached entities were saved");
}

/// Two records of one entity merge into one that puts back the parts each of them reached.
void test_merged_records_keep_what_either_reached()
{
    scene world("recorder_merge");
    auto entity = world.create_entity("entity");
    auto other = world.create_entity("other");
    entity.emplace<test_component>();
    const auto start = save_scene_text(world);
    const auto move = [](entt::handle target, float x)
    {
        target.get<transform_component>().set_position_local({x, 0.0f, 0.0f});
    };

    // The first record reaches the test component alone, the second the transform and an entity of its own.
    scene_change_recorder recorder(*world.registry);
    recorder.start();
    recorder.reach_component(entity, test_component_type());
    entity.remove<test_component>();
    const auto first = recorder.stop();
    recorder.start();
    recorder.reach_component(entity, transform_type());
    recorder.reach_component(other, transform_type());
    move(entity, 1.0f);
    move(other, 2.0f);
    auto second = recorder.stop();
    second.merge_earlier(first);
    check_eq(second.changes.size(), 2, "the merged step holds each entity once");
    check_undo_and_redo(world, second, start, save_scene_text(world));

    // A record of the whole entity after one of a part, and the other way round.
    recorder.start();
    recorder.reach_component(entity, transform_type());
    move(entity, 3.0f);
    const auto part = recorder.stop();
    const auto before_part = save_scene_text(world);
    recorder.start();
    recorder.reach_entity(entity);
    entity.emplace<test_component>();
    move(entity, 4.0f);
    auto whole = recorder.stop();
    whole.merge_earlier(part);
    part.restore_before();
    const auto before_both = save_scene_text(world);
    check(before_both != before_part, "the first record's undo moves the entity back");
    whole.restore_after();
    const auto after_both = save_scene_text(world);
    whole.restore_before();
    check(entity.get<transform_component>().get_position_local().x == 1.0f, "undo gives the position from before both");
    check(!entity.all_of<test_component>(), "undo takes away the component the second record saw added");
    check_undo_and_redo(world, whole, save_scene_text(world), after_both);
}

void test_whole_scene_check_names_missed_changes()
{
    scene world("recorder_missed");
    auto reached = world.create_entity("reached");
    reached.emplace<test_component>();
    auto unseen = world.create_entity("written without a reach");
    unseen.emplace<test_component>();
    auto vanished = world.create_entity("destroyed without the record");

    scene_change_recorder recorder(*world.registry);
    recorder.check_whole_scene = true;
    require(recorder.start(), "the record starts");
    recorder.reach_component(reached, test_component_type());
    reached.get<test_component>().i64 = 5;
    unseen.get<test_component>().i64 = 6;
    scene::destroy_entity(vanished);
    auto changes = recorder.stop();

    check_eq(changes.count_changed(), 1, "the reached change is recorded");
    const auto& missed = recorder.get_missed_changes();
    check_eq(missed.size(), 2, "the whole-scene check finds the two changes the record did not see");
    const bool names_write = std::any_of(missed.begin(),
                                         missed.end(),
                                         [](const std::string& line)
                                         {
                                             return line.find("written without a reach") != std::string::npos;
                                         });
    check(names_write, "the missed write names its entity");
    for(const auto& line : missed)
    {
        std::printf("  missed: %s\n", line.c_str());
        check(!line.empty() && line.back() == '.', "a missed change is reported as a full sentence");
    }
}

void test_second_record_is_refused()
{
    scene world("recorder_nested");
    scene_change_recorder first(*world.registry);
    scene_change_recorder second(*world.registry);
    require(first.start(), "the first record starts");
    check(!second.start(), "a second record is refused while the first runs");
    first.stop();
    check(second.start(), "a record starts once the first stopped");
    second.stop();
}

using seconds_t = std::chrono::duration<double>;

struct timed_record
{
    double record_seconds{};
    double undo_redo_seconds{};
    size_t saved{};
    size_t changed{};
};

/// A scene of @p count entities, in parents of 100 children each, every child carrying a test_component.
auto build_scene(scene& world, size_t count) -> std::vector<entt::handle>
{
    std::vector<entt::handle> children;
    children.reserve(count);
    entt::handle parent;
    for(size_t i = 0; i < count; ++i)
    {
        if(i % 100 == 0)
        {
            parent = world.create_entity("parent " + std::to_string(i / 100));
        }
        auto child = world.create_entity("child " + std::to_string(i), parent);
        child.emplace<test_component>().u32 = static_cast<uint32_t>(i);
        children.push_back(child);
    }
    return children;
}

/// Records a change of @p touched entities spread over @p entities; the fastest of a few runs.
auto time_touching(scene& world, const std::vector<entt::handle>& entities, size_t touched) -> timed_record
{
    timed_record best{1e9, 1e9, 0, 0};
    const size_t stride = std::max<size_t>(1, entities.size() / touched);
    for(int run = 0; run < 5; ++run)
    {
        scene_change_recorder recorder(*world.registry);
        const auto start = std::chrono::steady_clock::now();
        recorder.start();
        for(size_t i = 0; i < touched; ++i)
        {
            auto entity = entities[(i * stride) % entities.size()];
            recorder.reach_component(entity, test_component_type());
            entity.get<test_component>().u64 += 1;
        }
        auto changes = recorder.stop();
        const auto recorded = std::chrono::steady_clock::now();
        changes.restore_before();
        changes.restore_after();
        const auto restored = std::chrono::steady_clock::now();
        best.record_seconds = std::min(best.record_seconds, seconds_t(recorded - start).count());
        best.undo_redo_seconds = std::min(best.undo_redo_seconds, seconds_t(restored - recorded).count());
        best.saved = recorder.get_saved_entity_count();
        best.changed = changes.changes.size();
        note_progress();
    }
    return best;
}

void test_cost_follows_what_is_touched()
{
    scene small_world("recorder_small");
    const auto small_entities = build_scene(small_world, 100);
    scene large_world("recorder_large");
    const auto large_entities = build_scene(large_world, 100000);
    note_progress();

    const auto small_run = time_touching(small_world, small_entities, 10);
    const auto large_run = time_touching(large_world, large_entities, 10);
    std::printf("  10 of 100 entities: record %.3f ms, undo and redo %.3f ms\n",
                small_run.record_seconds * 1000.0,
                small_run.undo_redo_seconds * 1000.0);
    std::printf("  10 of 100000 entities: record %.3f ms, undo and redo %.3f ms\n",
                large_run.record_seconds * 1000.0,
                large_run.undo_redo_seconds * 1000.0);
    check_eq(large_run.saved, 10, "the record on the large scene saved only the 10 entities it touched");
    check_eq(large_run.changed, 10, "the large scene's undo step holds only the 10 changed entities");
    check(large_run.record_seconds < small_run.record_seconds * 5.0 + 0.002,
          "recording 10 entities of 100000 costs what it costs in a scene of 100");
    check(large_run.undo_redo_seconds < small_run.undo_redo_seconds * 5.0 + 0.002,
          "undo and redo of 10 entities of 100000 cost what they cost in a scene of 100");

    // A record that reaches every entity, against one save of the whole scene.
    scene walked_world("recorder_walked");
    const auto walked_entities = build_scene(walked_world, 10000);
    const auto save_start = std::chrono::steady_clock::now();
    const auto saved_text = save_scene_text(walked_world);
    const double save_seconds = seconds_t(std::chrono::steady_clock::now() - save_start).count();
    scene_change_recorder recorder(*walked_world.registry);
    const auto record_start = std::chrono::steady_clock::now();
    recorder.start();
    for(const auto& entity : walked_entities)
    {
        recorder.reach_component(entity, transform_type());
        recorder.reach_component(entity, test_component_type());
    }
    auto changes = recorder.stop();
    const double record_seconds = seconds_t(std::chrono::steady_clock::now() - record_start).count();
    std::printf("  reading every one of 10000 entities: record %.1f ms, one scene save %.1f ms (%zu bytes)\n",
                record_seconds * 1000.0,
                save_seconds * 1000.0,
                saved_text.size());
    check(changes.empty(), "a walk that only reads records no change");
}

} // namespace

void run_scene_change_recorder_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_changed_values_and_components());
    RUN_CASE(test_made_and_destroyed_subtrees());
    RUN_CASE(test_reparents_and_reorders());
    RUN_CASE(test_move_out_and_back_is_an_order_change());
    RUN_CASE(test_swapped_ancestry_swaps_back());
    RUN_CASE(test_made_parent_takes_existing_children());
    RUN_CASE(test_reading_changes_nothing());
    RUN_CASE(test_merged_records_keep_what_either_reached());
    RUN_CASE(test_whole_scene_check_names_missed_changes());
    RUN_CASE(test_second_record_is_refused());
    RUN_CASE(test_cost_follows_what_is_touched());
}

REGISTER_TEST_SUITE("scene change recorder", run_scene_change_recorder_suite)
