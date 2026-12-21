/*
 * Validation suite for the CPU side of the skinning palette buffer (instanced skinned draws).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "skinning palettes"
 *
 * Pins:
 *   - a bone packs into three rows that the shaders turn back into the same matrix (mtxFromRows), and the rows
 *     transform a point exactly as the matrix does;
 *   - blending the rows of four bones with the bottom row (0, 0, 0, sum of weights) gives the matrix the
 *     uniform-palette shaders got by blending whole matrices, also for weights that do not sum to one;
 *   - palettes get consecutive rows, an empty palette gets no rows;
 *   - a model's palettes are appended once per frame however many views ask for them, its previous palettes are
 *     appended on the first request that wants them, and a palette without a matching previous pose reuses its
 *     current rows;
 *   - pack_pending (parallel past a threshold) writes every acquired palette into the rows acquire gave it;
 *   - begin_frame forgets the previous frame's rows;
 *   - palettes acquired with one stamp for a few frames move to kept rows ahead of the frame's rows and keep them
 *     while unchanged, previous palettes with the current stamp share their rows, and the kept rows of a model not
 *     drawn for a while are freed and the rest moved together;
 *   - palettes that changed at a few named bones move to kept rows at once, and from then on only those bones are
 *     packed into them, with the previous palettes kept after them for the velocity pass, right whichever view asks
 *     first; palettes changed at most of their bones, or from a stamp the buffer did not see, take the frame's rows.
 *
 * Headless safe: nothing here creates the GPU buffer (only bind and flush do).
 */

#include "../tests.h"

#include <engine/rendering/model.h>
#include <engine/rendering/skinning_palette_buffer.h>

#include <entt/entity/registry.hpp>

#include <math/math.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

constexpr float MATRIX_TOLERANCE = 1.0e-5f;

auto matrices_near(const math::mat4& actual, const math::mat4& expected, float tolerance) -> bool
{
    for(int column = 0; column < 4; ++column)
    {
        for(int row = 0; row < 4; ++row)
        {
            if(std::abs(actual[column][row] - expected[column][row]) > tolerance)
            {
                return false;
            }
        }
    }
    return true;
}

/// A bone with rotation, non-uniform scale and translation, different per seed.
auto make_bone(float seed) -> math::mat4
{
    const math::mat4 translation = math::translate(math::mat4(1.0f), math::vec3(seed, -2.0f * seed, 0.5f + seed));
    const math::mat4 rotation = math::rotate(math::mat4(1.0f), 0.3f + seed, math::normalize(math::vec3(1.0f, seed, -0.5f)));
    const math::mat4 scale = math::scale(math::mat4(1.0f), math::vec3(1.0f + seed, 0.5f, 2.0f - seed * 0.1f));
    return translation * rotation * scale;
}

auto make_palette(uint32_t bones, float seed) -> pose_mat4
{
    pose_mat4 palette;
    for(uint32_t index = 0; index < bones; ++index)
    {
        palette.transforms.push_back(make_bone(seed + float(index) * 0.25f));
    }
    return palette;
}

/// The shader's mtxFromRows(r0, r1, r2, r3) in glm terms.
auto matrix_from_rows(const math::vec4& r0, const math::vec4& r1, const math::vec4& r2, const math::vec4& r3)
    -> math::mat4
{
    return glm::transpose(math::mat4(r0, r1, r2, r3));
}

void test_pack_round_trips()
{
    const math::mat4 input_bone = make_bone(0.7f);
    std::array<math::vec4, skinning_palette_rows::ROWS_PER_BONE> rows{};
    skinning_palette_rows::pack_bone(input_bone, rows.data());
    const math::mat4 actual_bone = skinning_palette_rows::unpack_bone(rows.data());
    check(actual_bone == input_bone, "unpack_bone(pack_bone(m)) == m exactly");
    const math::mat4 actual_shader = matrix_from_rows(rows[0], rows[1], rows[2], math::vec4(0.0f, 0.0f, 0.0f, 1.0f));
    check(actual_shader == input_bone, "mtxFromRows of the packed rows rebuilds the bone");
}

void test_rows_transform_like_the_matrix()
{
    const math::mat4 input_bone = make_bone(1.3f);
    std::array<math::vec4, skinning_palette_rows::ROWS_PER_BONE> rows{};
    skinning_palette_rows::pack_bone(input_bone, rows.data());
    const math::vec4 input_point(0.25f, -1.5f, 3.0f, 1.0f);
    const math::vec4 expected = input_bone * input_point;
    const math::vec3 actual(math::dot(rows[0], input_point), math::dot(rows[1], input_point), math::dot(rows[2], input_point));
    check(math::all(math::epsilonEqual(actual, math::vec3(expected), MATRIX_TOLERANCE)), "row i dot p == (M p)[i]");
}

void test_row_blend_matches_matrix_blend()
{
    const std::array<math::mat4, 4> input_bones = {make_bone(0.1f), make_bone(0.9f), make_bone(1.7f), make_bone(2.5f)};
    // Four influences kept without renormalizing: the sum is below one, as the importer leaves it.
    const math::vec4 input_weights(0.5f, 0.25f, 0.125f, 0.0625f);
    math::mat4 expected(0.0f);
    std::array<math::vec4, 3> blended_rows{};
    for(size_t bone = 0; bone < input_bones.size(); ++bone)
    {
        expected += input_weights[int(bone)] * input_bones[bone];
        std::array<math::vec4, skinning_palette_rows::ROWS_PER_BONE> rows{};
        skinning_palette_rows::pack_bone(input_bones[bone], rows.data());
        for(size_t row = 0; row < rows.size(); ++row)
        {
            blended_rows[row] += input_weights[int(bone)] * rows[row];
        }
    }
    const float weight_sum = input_weights.x + input_weights.y + input_weights.z + input_weights.w;
    const math::mat4 actual = matrix_from_rows(blended_rows[0],
                                               blended_rows[1],
                                               blended_rows[2],
                                               math::vec4(0.0f, 0.0f, 0.0f, weight_sum));
    check(matrices_near(actual, expected, MATRIX_TOLERANCE), "blended rows + (0,0,0,sum w) == blended matrices");
}

void test_append_assigns_consecutive_rows()
{
    skinning_palette_rows rows;
    const pose_mat4 input_a = make_palette(3, 0.0f);
    const pose_mat4 input_b = make_palette(5, 1.0f);
    const uint32_t actual_a = rows.append(input_a.transforms);
    const uint32_t actual_empty = rows.append({});
    const uint32_t actual_b = rows.append(input_b.transforms);
    check(actual_a == 0, "first palette starts at row 0");
    check(actual_empty == skinning_palette_rows::INVALID_ROW, "an empty palette gets no rows");
    check(actual_b == 3 * skinning_palette_rows::ROWS_PER_BONE, "second palette starts after the first one's rows");
    check(rows.get_row_count() == 8 * skinning_palette_rows::ROWS_PER_BONE, "8 bones = 24 rows");
    const math::mat4 actual_bone = skinning_palette_rows::unpack_bone(rows.get_rows().data() + actual_b + 2 * 3);
    check(actual_bone == input_b.transforms[2], "the third bone of the second palette sits at its rows");
}

void test_acquire_appends_once_per_frame()
{
    skinning_palette_buffer buffer;
    buffer.begin_frame();
    const std::vector<pose_mat4> input_palettes = {make_palette(4, 0.0f), make_palette(2, 1.0f)};
    entt::registry registry;
    const entt::const_handle owner(registry, registry.create());
    const auto first = buffer.acquire(owner, input_palettes, nullptr);
    const std::vector<uint32_t> expected_rows(first.current.begin(), first.current.end());
    const auto second = buffer.acquire(owner, input_palettes, nullptr);
    check(expected_rows.size() == 2, "one first row per palette");
    check(expected_rows.size() == 2 && expected_rows[0] == 0 && expected_rows[1] == 4 * 3, "palettes are consecutive");
    check(std::vector<uint32_t>(second.current.begin(), second.current.end()) == expected_rows, "a second view reuses the rows");
    check(second.previous.empty(), "no previous rows unless asked for");
}

void test_previous_rows()
{
    skinning_palette_buffer buffer;
    buffer.begin_frame();
    const std::vector<pose_mat4> input_current = {make_palette(4, 0.0f), make_palette(2, 1.0f), make_palette(3, 2.0f)};
    // Palette 1 changed its bone count, palette 2 has no previous pose at all.
    const std::vector<pose_mat4> input_previous = {make_palette(4, 5.0f), make_palette(1, 6.0f)};
    entt::registry registry;
    const entt::const_handle owner(registry, registry.create());
    const auto shadow_view = buffer.acquire(owner, input_current, nullptr);
    const std::vector<uint32_t> current_rows(shadow_view.current.begin(), shadow_view.current.end());
    const auto camera_view = buffer.acquire(owner, input_current, &input_previous);
    check(std::vector<uint32_t>(camera_view.current.begin(), camera_view.current.end()) == current_rows,
          "asking for previous rows later keeps the current rows");
    check(camera_view.previous.size() == 3, "one previous row per palette");
    if(camera_view.previous.size() == 3)
    {
        check(camera_view.previous[0] == 9 * 3, "a matching previous palette is appended after the current ones");
        check(camera_view.previous[1] == current_rows[1], "another bone count falls back to the current rows");
        check(camera_view.previous[2] == current_rows[2], "a missing previous pose falls back to the current rows");
    }
}

void test_pack_pending_fills_the_rows()
{
    skinning_palette_buffer buffer;
    buffer.begin_frame();
    // More palettes than the parallel threshold, so the pool packs them.
    std::vector<std::vector<pose_mat4>> input_models;
    for(int model = 0; model < 40; ++model)
    {
        input_models.push_back({make_palette(3, float(model)), make_palette(2, float(model) + 0.5f)});
    }
    entt::registry registry;
    std::vector<uint32_t> first_rows;
    for(const auto& palettes : input_models)
    {
        const auto rows = buffer.acquire(entt::const_handle(registry, registry.create()), palettes, &palettes);
        first_rows.insert(first_rows.end(), rows.current.begin(), rows.current.end());
    }
    buffer.pack_pending();
    const auto actual_rows = buffer.get_rows();
    bool all_match = true;
    for(size_t model = 0; model < input_models.size(); ++model)
    {
        for(size_t palette = 0; palette < 2; ++palette)
        {
            const auto& bones = input_models[model][palette].transforms;
            for(size_t bone = 0; bone < bones.size(); ++bone)
            {
                const uint32_t row = first_rows[model * 2 + palette] + uint32_t(bone) * skinning_palette_rows::ROWS_PER_BONE;
                all_match = all_match && skinning_palette_rows::unpack_bone(actual_rows.data() + row) == bones[bone];
            }
        }
    }
    check(all_match, "pack_pending writes every acquired palette into its rows");
    check(actual_rows.size() == 40 * 2 * 5 * skinning_palette_rows::ROWS_PER_BONE,
          "current and previous palettes of 40 models (5 bones each) = 1200 rows");
}

void test_owners_are_separate_and_frames_reset()
{
    skinning_palette_buffer buffer;
    buffer.begin_frame();
    const std::vector<pose_mat4> input_palettes = {make_palette(2, 0.0f)};
    entt::registry registry;
    const entt::entity entity_a = registry.create();
    const entt::const_handle owner_a(registry, entity_a);
    const entt::const_handle owner_b(registry, registry.create());
    const uint32_t actual_a = buffer.acquire(owner_a, input_palettes, nullptr).current[0];
    const uint32_t actual_b = buffer.acquire(owner_b, input_palettes, nullptr).current[0];
    check(actual_a != actual_b, "two models get their own rows");
    // The editor can delete an entity and create one between two runs of a frame; the new one may reuse the id.
    registry.destroy(entity_a);
    const entt::const_handle owner_recycled(registry, registry.create());
    const uint32_t actual_recycled = buffer.acquire(owner_recycled, input_palettes, nullptr).current[0];
    check(actual_recycled != actual_a, "an entity created in a deleted one's slot gets its own rows");
    buffer.begin_frame();
    const uint32_t actual_next_frame = buffer.acquire(owner_b, input_palettes, nullptr).current[0];
    check(actual_next_frame == 0, "begin_frame starts the rows over");
}

/// Whether rows from @p first on hold @p palettes one after another.
auto holds_palettes(hpp::span<const math::vec4> rows, uint32_t first, const std::vector<pose_mat4>& palettes) -> bool
{
    for(const auto& palette : palettes)
    {
        for(const auto& bone : palette.transforms)
        {
            if(first + skinning_palette_rows::ROWS_PER_BONE > rows.size() ||
               skinning_palette_rows::unpack_bone(rows.data() + first) != bone)
            {
                return false;
            }
            first += skinning_palette_rows::ROWS_PER_BONE;
        }
    }
    return true;
}

void test_unchanged_palettes_keep_their_rows()
{
    skinning_palette_buffer buffer;
    const std::vector<pose_mat4> input_palettes = {make_palette(4, 0.0f), make_palette(2, 1.0f)};
    entt::registry registry;
    const entt::const_handle owner(registry, registry.create());
    // The palettes just changed, then held for a few frames, the last of which asks for room for kept rows: the
    // frame's rows each time.
    bool all_in_frame_rows = true;
    for(uint32_t frame = 0; frame <= SKINNING_PALETTE_HELD_FRAMES; ++frame)
    {
        buffer.begin_frame();
        const uint32_t row = buffer.acquire(owner, input_palettes, nullptr, 7).current[0];
        all_in_frame_rows = all_in_frame_rows && row >= buffer.get_frame_first_row();
        buffer.pack_pending();
    }
    check(all_in_frame_rows, "palettes that changed lately, or wait for room, take the frame's rows");
    buffer.begin_frame();
    check(buffer.get_frame_first_row() >= 6 * skinning_palette_rows::ROWS_PER_BONE,
          "the next frame makes room for the kept rows before the frame's rows");
    const auto kept = buffer.acquire(owner, input_palettes, nullptr, 7);
    // The rows a later acquire gives move the spans: a copy.
    const std::vector<uint32_t> kept_rows(kept.current.begin(), kept.current.end());
    buffer.pack_pending();
    check(kept_rows.size() == 2 && kept_rows[0] == 0 && kept_rows[1] == 4 * 3,
          "unchanged palettes get kept rows, one after another");
    check(holds_palettes(buffer.get_kept_rows(), 0, input_palettes), "the kept rows hold the palettes");
    check(buffer.get_rows().empty(), "kept palettes take none of the frame's rows");

    buffer.begin_frame();
    const auto again = buffer.acquire(owner, input_palettes, &input_palettes, 7, 7);
    check(std::equal(again.current.begin(), again.current.end(), kept_rows.begin(), kept_rows.end()),
          "the next frame gives the same kept rows");
    check(std::equal(again.previous.begin(), again.previous.end(), again.current.begin(), again.current.end()),
          "previous palettes with the current stamp share the current rows");
    check(buffer.get_rows().empty(), "palettes kept and their previous ones take none of the frame's rows");

    buffer.begin_frame();
    const std::vector<pose_mat4> moved = {make_palette(4, 3.0f), make_palette(2, 4.0f)};
    const uint32_t after_change = buffer.acquire(owner, moved, nullptr, 8).current[0];
    check(after_change >= buffer.get_frame_first_row(), "palettes that change again go back to the frame's rows");

    const entt::const_handle no_owner;
    for(int frame = 0; frame < 3; ++frame)
    {
        buffer.begin_frame();
        const uint32_t row = buffer.acquire(no_owner, input_palettes, nullptr, 9).current[0];
        check(row >= buffer.get_frame_first_row(), "palettes without an owner are never kept");
    }
}

void test_kept_rows_of_models_not_drawn_are_freed()
{
    skinning_palette_buffer buffer;
    entt::registry registry;
    const entt::const_handle long_armature(registry, registry.create());
    const entt::const_handle short_armature(registry, registry.create());
    const std::vector<pose_mat4> long_palettes = {make_palette(20, 0.0f)};
    const std::vector<pose_mat4> short_palettes = {make_palette(3, 5.0f)};
    // Unchanged long enough to ask for room, then kept, the model of many bones first.
    for(uint32_t frame = 0; frame < SKINNING_PALETTE_HELD_FRAMES + 2; ++frame)
    {
        buffer.begin_frame();
        buffer.acquire(long_armature, long_palettes, nullptr, 1);
        buffer.acquire(short_armature, short_palettes, nullptr, 2);
        buffer.pack_pending();
    }
    buffer.begin_frame();
    const uint32_t short_first = buffer.acquire(short_armature, short_palettes, nullptr, 2).current[0];
    check(short_first == 20 * skinning_palette_rows::ROWS_PER_BONE, "the model of few bones is kept after the other");
    const uint32_t room = buffer.get_frame_first_row();
    // The model of many bones is not drawn again: its rows are freed and the other model's move up to row 0.
    for(uint64_t frame = 0; frame <= SKINNING_PALETTE_KEPT_FRAMES + 1; ++frame)
    {
        buffer.begin_frame();
        buffer.acquire(short_armature, short_palettes, nullptr, 2);
        buffer.pack_pending();
    }
    buffer.begin_frame();
    const uint32_t moved_first = buffer.acquire(short_armature, short_palettes, nullptr, 2).current[0];
    check_eq(moved_first, 0u, "the kept rows move together once a model's rows are freed");
    check(holds_palettes(buffer.get_kept_rows(), moved_first, short_palettes), "the kept rows move with their palettes");
    check(buffer.get_frame_first_row() <= room, "the room for kept rows never grows for rows that were freed");
}

/// @p palettes with bone @p bone of palette @p palette moved, and the change named in @p changes.
auto move_bone(std::vector<pose_mat4> palettes,
               uint32_t palette,
               uint32_t bone,
               skinning_palette_changes& changes,
               uint64_t from_stamp,
               uint64_t to_stamp) -> std::vector<pose_mat4>
{
    palettes[palette].transforms[bone] = make_bone(float(to_stamp) * 0.37f);
    changes.from_stamp = from_stamp;
    changes.to_stamp = to_stamp;
    changes.bones.assign(palettes.size(), {});
    changes.bones[palette].push_back(bone);
    return palettes;
}

/// Whether every row of @p rows is one of the kept rows.
auto are_kept(hpp::span<const uint32_t> rows, const skinning_palette_buffer& buffer) -> bool
{
    return std::all_of(rows.begin(),
                       rows.end(),
                       [&](uint32_t row)
                       {
                           return row < buffer.get_frame_first_row();
                       });
}

/// Acquires @p current, changed from @p previous as @p changes says, in a new frame, after a view that asks without the
/// previous palettes when @p shadow_first. Whether both take kept rows that hold them, and none of the frame's rows.
auto acquires_kept(skinning_palette_buffer& buffer,
                   entt::const_handle owner,
                   const std::vector<pose_mat4>& current,
                   const std::vector<pose_mat4>& previous,
                   const skinning_palette_changes& changes,
                   bool shadow_first) -> bool
{
    buffer.begin_frame();
    if(shadow_first)
    {
        buffer.acquire(owner, current, nullptr, changes.to_stamp, 0, &changes);
    }
    const auto rows = buffer.acquire(owner, current, &previous, changes.to_stamp, changes.from_stamp, &changes);
    const std::vector<uint32_t> current_rows(rows.current.begin(), rows.current.end());
    const std::vector<uint32_t> previous_rows(rows.previous.begin(), rows.previous.end());
    buffer.pack_pending();
    return are_kept(current_rows, buffer) && are_kept(previous_rows, buffer) && buffer.get_rows().empty() &&
           holds_palettes(buffer.get_kept_rows(), current_rows[0], current) &&
           holds_palettes(buffer.get_kept_rows(), previous_rows[0], previous);
}

void test_changed_bones_update_kept_rows()
{
    skinning_palette_buffer buffer;
    entt::registry registry;
    const entt::const_handle owner(registry, registry.create());
    skinning_palette_changes changes;
    const std::vector<pose_mat4> first = {make_palette(4, 0.0f), make_palette(2, 1.0f)};
    buffer.begin_frame();
    buffer.acquire(owner, first, nullptr, 10);
    buffer.pack_pending();

    // A change at one bone asks for kept rows, which the next frame makes room for.
    auto second = move_bone(first, 0, 1, changes, 10, 11);
    buffer.begin_frame();
    check(buffer.acquire(owner, second, nullptr, 11, 0, &changes).current[0] >= buffer.get_frame_first_row(),
          "palettes changed at a few bones wait in the frame's rows for room");
    buffer.pack_pending();

    auto third = move_bone(second, 1, 0, changes, 11, 12);
    check(acquires_kept(buffer, owner, third, second, changes, false),
          "then they and their previous palettes take kept rows after them, and none of the frame's");

    // Changes at one bone a frame, the first after the previous half was packed whole.
    auto fourth = move_bone(third, 0, 3, changes, 12, 13);
    check(acquires_kept(buffer, owner, fourth, third, changes, false),
          "a change packs its bone into the kept rows, and the previous half takes the palettes it replaced");
    auto fifth = move_bone(fourth, 0, 0, changes, 13, 14);
    check(acquires_kept(buffer, owner, fifth, fourth, changes, false),
          "and again the next frame, the previous half brought up by the bones the last change packed");
    auto sixth = move_bone(fifth, 1, 1, changes, 14, 15);
    check(acquires_kept(buffer, owner, sixth, fifth, changes, true),
          "a view that asks first without the previous palettes leaves them right for the next");

    // At rest the previous palettes share the current rows, and their half is freed.
    skinning_palette_buffer::model_rows rows;
    for(uint32_t frame = 0; frame <= SKINNING_PALETTE_HELD_FRAMES + 1; ++frame)
    {
        buffer.begin_frame();
        rows = buffer.acquire(owner, sixth, &sixth, 15, 15);
        buffer.pack_pending();
    }
    check(std::equal(rows.previous.begin(), rows.previous.end(), rows.current.begin(), rows.current.end()) &&
              are_kept(rows.current, buffer) && buffer.get_rows().empty() &&
              holds_palettes(buffer.get_kept_rows(), rows.current[0], sixth),
          "at rest the previous palettes share the kept rows of the current ones");

    // A change from a stamp the buffer did not see, and one at most bones, take the frame's rows.
    auto unseen = move_bone(sixth, 0, 2, changes, 20, 21);
    buffer.begin_frame();
    check(buffer.acquire(owner, unseen, nullptr, 21, 0, &changes).current[0] >= buffer.get_frame_first_row(),
          "a change from palettes the buffer did not see packs them whole");
    auto most = unseen;
    changes.from_stamp = 21;
    changes.to_stamp = 22;
    changes.bones = {{0, 1, 2, 3}, {}};
    buffer.begin_frame();
    check(buffer.acquire(owner, most, nullptr, 22, 0, &changes).current[0] >= buffer.get_frame_first_row(),
          "palettes changed at most of their bones are not kept");
}

} // namespace

// ---------------------------------------------------------------------------------

void run_skinning_palettes_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_pack_round_trips());
    RUN_CASE(test_rows_transform_like_the_matrix());
    RUN_CASE(test_row_blend_matches_matrix_blend());
    RUN_CASE(test_append_assigns_consecutive_rows());
    RUN_CASE(test_acquire_appends_once_per_frame());
    RUN_CASE(test_previous_rows());
    RUN_CASE(test_pack_pending_fills_the_rows());
    RUN_CASE(test_owners_are_separate_and_frames_reset());
    RUN_CASE(test_unchanged_palettes_keep_their_rows());
    RUN_CASE(test_kept_rows_of_models_not_drawn_are_freed());
    RUN_CASE(test_changed_bones_update_kept_rows());
}

REGISTER_TEST_SUITE("skinning palettes", run_skinning_palettes_suite)
