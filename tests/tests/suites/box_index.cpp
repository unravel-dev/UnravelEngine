/*
 * Validation suite for the index queries find boxes in (engine/core/spatial/box_index.h).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "box index"
 *
 * Nothing here knows how the index keeps its boxes, so the suite holds for another structure behind the same queries:
 *   - a query finds exactly the slots a test of every box finds, lowest first, with what the test gave each: before the
 *     boxes were ever ordered, after, while an order is on its way, and as they move, come and go;
 *   - so it does with boxes of no size, boxes as large as the scene and boxes with coordinates that are no numbers;
 *   - an ordered index tests few boxes for a small query, a few huge ones among them included;
 *   - a box without coordinates changes nothing for the others, and boxes that come while an order is found get theirs;
 *   - it asks for an order when boxes are new or moved apart, and neither for a scene that holds still nor for one stray;
 *   - the work that finds an order may run after the index is gone.
 */

#include "../tests.h"
#include "indexed_boxes.h"

#include <math/math.h>
#include <spatial/box_index.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace unravel::test;

namespace
{

constexpr float SCENE_EXTENT = 200.0f;

auto make_box(const math::vec3& center, float half_size) -> math::bbox
{
    return {center - math::vec3(half_size), center + math::vec3(half_size)};
}

auto pick_place(std::mt19937& random) -> math::vec3
{
    std::uniform_real_distribution<float> place(-SCENE_EXTENT, SCENE_EXTENT);
    const float x = place(random);
    const float y = place(random) * 0.1f;
    return {x, y, place(random)};
}

auto make_scattered_boxes(uint32_t count, std::mt19937& random) -> indexed_boxes
{
    std::uniform_real_distribution<float> size(0.0f, 2.0f);
    indexed_boxes boxes;
    for(uint32_t i = 0; i < count; ++i)
    {
        const math::vec3 center = pick_place(random);
        boxes.add(make_box(center, i % 11 == 0 ? 0.0f : size(random)), i % 7 != 0);
    }
    return boxes;
}

auto make_view(const math::vec3& eye, const math::vec3& target) -> math::frustum
{
    math::transform view;
    view = math::transform(math::lookAt(eye, target, math::vec3(0.0f, 1.0f, 0.0f)));
    const auto projection = math::perspective(math::radians(60.0f), 16.0f / 9.0f, 0.1f, 150.0f);
    return {view, math::transform(projection)};
}

/// Which of several views see a box, a bit each, with what holds for all the boxes in it.
struct views_test
{
    const std::vector<math::frustum>& views;
    size_t& test_count;

    auto operator()(const math::bbox& bounds, uint8_t candidates) const -> uint8_t
    {
        ++test_count;
        uint32_t mask = 0;
        for(size_t i = 0; i < views.size(); ++i)
        {
            const uint32_t bit = 1u << i;
            mask |= (candidates & bit) != 0 && views[i].test_aabb(bounds) ? bit : 0u;
        }
        return uint8_t(mask);
    }

    auto holds(const math::bbox& bounds, uint8_t mask) const -> bool
    {
        bool is_whole = true;
        for(size_t i = 0; i < views.size(); ++i)
        {
            const bool is_seen = (mask & (1u << i)) != 0;
            is_whole = is_whole && (!is_seen || views[i].classify_aabb(bounds) == math::volume_query::inside);
        }
        return is_whole;
    }
};
static_assert(spatial::group_test<views_test>);

/// Checks that a query with @p query_test finds what @p test of every box does.
template<typename QueryTest, typename Test>
void check_found(const indexed_boxes& boxes, const QueryTest& query_test, const Test& test, const std::string& what)
{
    using hits_t = std::vector<std::pair<uint32_t, uint8_t>>;
    hits_t expected;
    for(uint32_t slot = 0; slot < boxes.bounds.size(); ++slot)
    {
        const auto value = uint8_t(test(boxes.bounds[slot]));
        if(boxes.is_held[slot] && value != 0)
        {
            expected.emplace_back(slot, value);
        }
    }
    static spatial::slot_hits hits;
    boxes.index.query(query_test, hits);
    hits_t found;
    hits.for_each(
        [&](uint32_t slot, uint8_t value)
        {
            found.emplace_back(slot, value);
        });
    check(found == expected,
          what + ": finds what a test of every box does, in the order of the slots (" + std::to_string(found.size()) +
              " of " + std::to_string(expected.size()) + ")");
}

/// Checks that a query with @p test finds what testing every box does. Returns how often the query ran the test.
template<typename Test>
auto check_query(const indexed_boxes& boxes, const Test& test, const std::string& what) -> size_t
{
    size_t test_count = 0;
    const auto count_and_test = [&](const math::bbox& bounds)
    {
        ++test_count;
        return test(bounds);
    };
    check_found(boxes, count_and_test, test, what);
    return test_count;
}

void check_queries(const indexed_boxes& boxes, const std::string& when)
{
    const std::vector<math::frustum> views{make_view({0, 2, 0}, {10, 0, 40}),
                                           make_view({-150, 30, 90}, {0, 0, 0}),
                                           make_view({0, 5, -400}, {0, 5, -900})};
    for(const auto& view : views)
    {
        check_query(boxes,
                    [&](const math::bbox& bounds)
                    {
                        return view.test_aabb(bounds);
                    },
                    when + ", a view");
    }
    const auto find_views = [&](const math::bbox& bounds)
    {
        uint32_t mask = 0;
        for(size_t i = 0; i < views.size(); ++i)
        {
            mask |= views[i].test_aabb(bounds) ? 1u << i : 0u;
        }
        return mask;
    };
    const size_t test_count = check_query(boxes, find_views, when + ", several views at once");
    size_t group_test_count = 0;
    check_found(boxes, views_test{views, group_test_count}, find_views, when + ", several views, a group at a time");
    check(group_test_count <= test_count, when + ": what holds for a group is not tested again");
    for(const float radius : {0.0f, 10.0f, 60.0f, 1000.0f})
    {
        check_query(boxes,
                    [&](const math::bbox& bounds)
                    {
                        return bounds.intersect(math::bsphere({30, 0, -20}, radius));
                    },
                    when + ", a sphere of " + std::to_string(int(radius)));
    }
}

void test_queries_find_what_every_test_does()
{
    std::printf("queries find what a test of every box does\n");
    std::mt19937 random(3u);
    for(const uint32_t count : {0u, 1u, 63u, 64u, 65u, 1000u, 5000u})
    {
        const std::string name = std::to_string(count) + " boxes";
        auto boxes = make_scattered_boxes(count, random);
        boxes.refresh();
        check_queries(boxes, name + " as they came");
        boxes.keep_up();
        check_queries(boxes, name + " in order");
        boxes.refresh();
        check_queries(boxes, name + " a frame later");
    }
}

void test_things_move_come_and_go()
{
    std::printf("things move, come and go\n");
    std::mt19937 random(9u);
    auto boxes = make_scattered_boxes(3000, random);
    boxes.refresh();
    boxes.keep_up();

    for(size_t slot = 0; slot < boxes.bounds.size(); slot += 3)
    {
        boxes.bounds[slot] = make_box(pick_place(random), 1.0f);
    }
    boxes.refresh();
    check_queries(boxes, "a third moved");

    for(size_t slot = 0; slot < boxes.bounds.size(); slot += 5)
    {
        boxes.is_held[slot] = !boxes.is_held[slot];
    }
    boxes.refresh();
    check_queries(boxes, "some lost their box and others have one again");

    // The last thing takes the slot of one that goes, as in a pool.
    for(int i = 0; i < 1200; ++i)
    {
        const size_t slot = random() % boxes.bounds.size();
        boxes.bounds[slot] = boxes.bounds.back();
        boxes.is_held[slot] = boxes.is_held.back();
        boxes.bounds.pop_back();
        boxes.is_held.pop_back();
    }
    boxes.refresh();
    check_queries(boxes, "1200 are gone");
    for(int i = 0; i < 2500; ++i)
    {
        boxes.add(make_box(pick_place(random), 1.0f));
    }
    boxes.refresh();
    check_queries(boxes, "2500 are new");

    // The order arrives when the scene is another one: both larger and smaller than it was.
    for(const bool grows : {true, false})
    {
        const std::string name = grows ? "an order from before others came" : "an order from before some went";
        const auto upkeep = boxes.index.start_upkeep();
        check(bool(upkeep), name + ": asked for");
        if(!upkeep)
        {
            return;
        }
        for(int i = 0; i < 700; ++i)
        {
            if(grows)
            {
                boxes.add(make_box(pick_place(random), 1.0f));
            }
            else
            {
                boxes.bounds.pop_back();
                boxes.is_held.pop_back();
            }
        }
        boxes.refresh();
        check(!boxes.index.start_upkeep(), name + ": one at a time");
        check_queries(boxes, name + ", on its way");
        upkeep();
        boxes.refresh();
        check_queries(boxes, name);
        for(size_t slot = 0; slot < boxes.bounds.size(); ++slot)
        {
            boxes.bounds[slot] = make_box(pick_place(random), 1.0f);
        }
        boxes.refresh();
    }
}

void test_odd_boxes()
{
    std::printf("boxes as large as the scene, and boxes that are none\n");
    std::mt19937 random(21u);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    auto boxes = make_scattered_boxes(2000, random);
    for(int i = 0; i < 40; ++i)
    {
        boxes.bounds[size_t(i) * 37 + 1] = make_box(pick_place(random), 150.0f);
    }
    boxes.bounds[100] = math::bbox(math::vec3(nan), math::vec3(nan));
    boxes.bounds[500] = math::bbox(math::vec3(nan, 0.0f, 0.0f), math::vec3(1.0f));
    boxes.bounds[900] = math::bbox(math::vec3(-inf), math::vec3(inf));
    boxes.bounds[1300] = make_box(math::vec3(1.0e7f, 0.0f, 0.0f), 1.0f);
    boxes.refresh();
    check_queries(boxes, "odd boxes as they came");
    boxes.keep_up();
    check_queries(boxes, "odd boxes in order");

    auto alike = indexed_boxes{};
    for(int i = 0; i < 500; ++i)
    {
        alike.add(make_box(math::vec3(3.0f), 1.0f));
    }
    alike.refresh();
    alike.keep_up();
    check_queries(alike, "500 boxes in one place");
}

void test_small_queries_test_few_boxes()
{
    std::printf("a small query tests few boxes\n");
    std::mt19937 random(5u);
    auto boxes = make_scattered_boxes(10000, random);
    // A ground, a sky and the like.
    for(size_t i = 0; i < 20; ++i)
    {
        boxes.bounds[i * 450 + 1] = make_box(math::vec3(0.0f), SCENE_EXTENT);
    }
    boxes.refresh();
    const auto is_near = [](const math::bbox& bounds)
    {
        return bounds.intersect(math::bsphere({30, 0, -20}, 10.0f));
    };
    const size_t before = check_query(boxes, is_near, "as they came");
    check(boxes.keep_up(), "new boxes ask for an order");
    const size_t after = check_query(boxes, is_near, "in order");
    std::printf("  a sphere tests %zu boxes as they came, %zu in order\n", before, after);
    check(after < 1000, "in order it tests under a tenth of the 10000 (" + std::to_string(after) + ")");
}

void test_when_an_order_is_asked_for()
{
    std::printf("an order is asked for when it helps\n");
    std::mt19937 random(13u);
    auto few = make_scattered_boxes(10, random);
    few.refresh();
    check(!few.index.start_upkeep(), "a handful of boxes has no use for one");

    auto boxes = make_scattered_boxes(6400, random);
    boxes.refresh();
    check(boxes.keep_up(), "boxes that are new do");
    check(!boxes.index.start_upkeep(), "boxes just put in order do not");
    for(auto& bounds : boxes.bounds)
    {
        bounds.min += math::vec3(500.0f, 0.0f, 0.0f);
        bounds.max += math::vec3(500.0f, 0.0f, 0.0f);
    }
    boxes.refresh();
    check(!boxes.index.start_upkeep(), "nor do boxes that move together");
    boxes.bounds[1] = make_box(math::vec3(-SCENE_EXTENT), 1.0f);
    boxes.refresh();
    check(!boxes.index.start_upkeep(), "nor for one that strays");
    for(auto& bounds : boxes.bounds)
    {
        bounds = make_box(pick_place(random), 1.0f);
    }
    boxes.refresh();
    check(boxes.keep_up(), "boxes that moved apart do");
    boxes.bounds.resize(1000);
    boxes.is_held.resize(1000);
    boxes.refresh();
    check(boxes.keep_up(), "so does an index most things left");
    check_queries(boxes, "after they left");
    boxes.bounds.resize(30);
    boxes.is_held.resize(30);
    boxes.refresh();
    check(boxes.keep_up(), "and one with a handful of them left");
    check(!boxes.keep_up(), "once");
    check_queries(boxes, "with few left");
}

void test_boxes_that_come_during_the_upkeep()
{
    std::printf("boxes that come while an order is found ask for another\n");
    for(const bool are_slots_new : {true, false})
    {
        const std::string name = are_slots_new ? "new slots" : "slots that get their box late";
        std::mt19937 random(31u);
        auto boxes = make_scattered_boxes(1000, random);
        if(!are_slots_new)
        {
            for(int i = 0; i < 4000; ++i)
            {
                boxes.add(make_box(pick_place(random), 1.0f), false);
            }
        }
        boxes.refresh();
        const auto upkeep = boxes.index.start_upkeep();
        check(bool(upkeep), name + ": the first boxes ask for an order");
        if(!upkeep)
        {
            continue;
        }
        upkeep();
        if(are_slots_new)
        {
            for(int i = 0; i < 4000; ++i)
            {
                boxes.add(make_box(pick_place(random), 1.0f));
            }
        }
        else
        {
            boxes.is_held.assign(boxes.is_held.size(), true);
        }
        boxes.refresh();
        check(boxes.keep_up(), name + ": so do the others, which that order does not know");
        check(!boxes.keep_up(), name + ": once");
        const size_t test_count = check_query(
            boxes,
            [](const math::bbox& bounds)
            {
                return bounds.intersect(math::bsphere({30, 0, -20}, 10.0f));
            },
            name);
        check(test_count < 1000, name + ": then a small query tests few of them (" + std::to_string(test_count) + ")");
    }
}

void test_a_box_that_is_nowhere_leaves_the_others_alone()
{
    std::printf("a box without coordinates does not answer for the boxes kept with it\n");
    std::mt19937 random(37u);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    auto boxes = make_scattered_boxes(2000, random);
    for(size_t slot = 1; slot < boxes.bounds.size(); slot += 100)
    {
        boxes.bounds[slot] = math::bbox(math::vec3(nan), math::vec3(nan));
        boxes.is_held[slot] = true;
    }
    boxes.refresh();
    // Along an axis every plane of the view has a zero in it, and zero times infinity is no number.
    const std::vector<math::frustum> views{make_view(math::vec3(0.0f), math::vec3(0.0f, 0.0f, 1.0f))};
    const auto is_in_view = [&](const math::bbox& bounds)
    {
        return views[0].test_aabb(bounds);
    };
    size_t test_count = 0;
    check_found(boxes, views_test{views, test_count}, is_in_view, "as they came");
    for(int i = 0; i < 3 && boxes.keep_up(); ++i)
    {
    }
    check(!boxes.index.start_upkeep(), "such boxes do not ask for an order again and again");
    check_found(boxes, views_test{views, test_count}, is_in_view, "in order");
}

void test_the_upkeep_outlives_its_index()
{
    std::printf("the upkeep outlives its index\n");
    std::mt19937 random(17u);
    std::function<void()> upkeep;
    {
        auto boxes = make_scattered_boxes(1000, random);
        boxes.refresh();
        upkeep = boxes.index.start_upkeep();
    }
    check(bool(upkeep), "the index asked for some");
    if(upkeep)
    {
        upkeep();
    }
}

void run_box_index_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_queries_find_what_every_test_does());
    RUN_CASE(test_things_move_come_and_go());
    RUN_CASE(test_odd_boxes());
    RUN_CASE(test_small_queries_test_few_boxes());
    RUN_CASE(test_when_an_order_is_asked_for());
    RUN_CASE(test_boxes_that_come_during_the_upkeep());
    RUN_CASE(test_a_box_that_is_nowhere_leaves_the_others_alone());
    RUN_CASE(test_the_upkeep_outlives_its_index());
}

} // namespace

REGISTER_TEST_SUITE("box index", run_box_index_suite)
