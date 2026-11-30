/*
 * Validation suite for foliage: the instance store, its encoding and file, edits cell by cell, the per-plant level of
 * detail and fade, the view and shadow selections, and thinning.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite foliage
 *
 * What it pins:
 *   - an instance is 24 bytes and keeps a plant's place within half a millimetre over a 32 m cell, its turn, its up
 *     axis (straight up exactly) and its scale; a rotation taken apart into an up axis and a yaw builds again;
 *   - a store survives its binary file byte for byte, its ids and next id included;
 *   - an edit rewrites only the cells it touches: the other cells' content hashes stay;
 *   - a store's revision names its content among every store's, so a store given another's content by assignment
 *     reads as changed to whoever synced it;
 *   - plants a cell holds keep their bytes through edits that fit its box (no drift);
 *   - the GPU layout uploads only changed cells, keeps a cell in its slot while it fits, moves one that outgrows it
 *     and never lets two slots overlap;
 *   - a plant's level follows the models' screen size steps, two levels dither with complementary parameters inside the
 *     fade band, a plant fades out just above the Cull Screen Size and is gone below it;
 *   - a view selects the plants in its frustum and large enough on screen, each record naming its plant;
 *   - a shadow selection puts a plant wholly inside a nearer cascade into that cascade alone;
 *   - thinning by rank is deterministic and a lower density keeps exactly a part of what a higher one keeps;
 *   - an impostor's frames: directions round trip through the unfolded octahedron (full and upper half), a view
 *     between frames blends the three frames around it with weights that sum to 1 and pick a frame alone at its own
 *     direction, frame axes are square to each other, and the impostor is a level after the mesh's levels that a
 *     type draws only with a current bake.
 */

#include "../tests.h"

#include <engine/foliage/foliage_cull_constants.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_impostor.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/rendering/pipeline/deferred/pipeline.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// A plant at @p position, upright, turned by @p yaw, of @p type.
auto make_plant(const math::vec3& position, float yaw = 0.0f, float scale = 1.0f, uint16_t type = 0) -> foliage_placement
{
    foliage_placement plant;
    plant.position = position;
    plant.yaw = yaw;
    plant.scale = scale;
    plant.type = type;
    return plant;
}

/// A store of a @p count by @p count grid of plants @p spacing metres apart from the origin, on gently rolling ground.
auto make_grid_store(int count, float spacing, uint16_t types = 1) -> foliage_store
{
    foliage_store store;
    std::vector<foliage_placement> plants;
    for(int z = 0; z < count; ++z)
    {
        for(int x = 0; x < count; ++x)
        {
            const float px = float(x) * spacing;
            const float pz = float(z) * spacing;
            plants.push_back(make_plant(math::vec3(px, std::sin(px * 0.05f) * 3.0f, pz), float(x + z) * 0.3f, 1.0f, uint16_t((x + z) % types)));
        }
    }
    store.add(plants);
    return store;
}

/// A type as the culling sees it: a tree 10 m tall, 4 m across, with @p lod_count levels.
auto make_select_type(uint32_t lod_count, float cull = 0.01f, float fade = 0.15f) -> foliage_select_type
{
    foliage_type type;
    type.cull_screen_size = cull;
    type.fade_width = fade;
    foliage_select_type select;
    select.is_drawn = true;
    select.lods.prepare(type, lod_count);
    select.center = math::vec3(0.0f, 5.0f, 0.0f);
    select.radius = math::length(math::vec3(2.0f, 5.0f, 2.0f));
    select.casts_shadows = true;
    return select;
}

auto make_infos(const foliage_store& store) -> std::vector<foliage_cell_info>
{
    std::vector<foliage_cell_info> infos;
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        infos.push_back(make_foliage_cell_info(store, c));
    }
    return infos;
}

/// The plants of @p store as the records index them: the cells' instances in order.
auto flatten(const foliage_store& store) -> std::vector<foliage_placement>
{
    std::vector<foliage_placement> plants;
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        const auto cell = store.decode_cell(c);
        plants.insert(plants.end(), cell.begin(), cell.end());
    }
    return plants;
}

auto make_perspective_frustum(const math::vec3& eye, const math::vec3& target, float far_plane) -> math::frustum
{
    const math::mat4 view = math::lookAtLH(eye, target, math::vec3(0.0f, 1.0f, 0.0f));
    const math::mat4 proj = math::perspectiveLH_ZO(math::radians(60.0f), 1.0f, 0.1f, far_plane);
    math::frustum result;
    result.update(view, proj);
    return result;
}

void test_instance_encoding()
{
    check_eq(sizeof(foliage_instance), 24, "an instance is the 24-byte record the shaders read");
    foliage_store store;
    std::mt19937 random(7);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::vector<foliage_placement> plants;
    for(int i = 0; i < 200; ++i)
    {
        auto plant = make_plant(math::vec3(unit(random) * 31.99f, unit(random) * 40.0f - 20.0f, unit(random) * 31.99f),
                                unit(random) * math::two_pi<float>(),
                                0.5f + unit(random) * 2.0f);
        // A third of them leaning.
        if(i % 3 == 0)
        {
            plant.up = math::normalize(math::vec3(unit(random) - 0.5f, 1.0f, unit(random) - 0.5f));
        }
        plants.push_back(plant);
    }
    store.add(plants);
    check_eq(store.get_cells().size(), 1, "plants inside one 32 m square share one cell");
    const auto decoded = store.decode_cell(0);
    require(decoded.size() == plants.size(), "every plant is stored");
    float worst_position = 0.0f;
    float worst_yaw = 0.0f;
    float worst_scale = 0.0f;
    float worst_up = 0.0f;
    for(size_t i = 0; i < plants.size(); ++i)
    {
        const auto& a = plants[i];
        const auto& b = decoded[i];
        worst_position = std::max(worst_position, math::length(a.position - b.position));
        float yaw = std::fmod(std::abs(a.yaw - b.yaw), math::two_pi<float>());
        worst_yaw = std::max(worst_yaw, std::min(yaw, math::two_pi<float>() - yaw));
        worst_scale = std::max(worst_scale, std::abs(a.scale - b.scale) / a.scale);
        worst_up = std::max(worst_up, std::acos(std::clamp(math::dot(a.up, b.up), -1.0f, 1.0f)));
    }
    // 32 m over 16 bits is 0.5 mm; the heights span 40 m here.
    check(worst_position < 0.001f, "positions keep within a millimetre: " + std::to_string(worst_position));
    check(worst_yaw < math::radians(0.01f), "yaws keep within a hundredth of a degree");
    check(worst_scale < 0.001f, "scales keep within a thousandth (a half float)");
    check(worst_up < math::radians(1.0f), "up axes keep within a degree (two signed bytes)");

    int8_t packed[2] = {1, 1};
    foliage_pack_up(math::vec3(0.0f, 1.0f, 0.0f), packed);
    check(packed[0] == 0 && packed[1] == 0, "straight up packs to zero");
    const auto up = foliage_unpack_up(packed);
    check(up == math::vec3(0.0f, 1.0f, 0.0f), "and unpacks to straight up exactly");

    // A rotation keeping +Y in the upper half is an up axis and a yaw, and builds again.
    float worst_rotation = 0.0f;
    for(int i = 0; i < 100; ++i)
    {
        const math::vec3 axis = math::normalize(math::vec3(unit(random) - 0.5f, unit(random) - 0.5f, unit(random) - 0.5f));
        const math::quat tilt = math::angleAxis(unit(random) * math::radians(60.0f), math::normalize(math::vec3(axis.x, 0.0f, axis.z) + 0.001f));
        const math::quat rotation = tilt * math::angleAxis(unit(random) * math::two_pi<float>(), math::vec3(0.0f, 1.0f, 0.0f));
        math::vec3 decomposed_up;
        float decomposed_yaw = 0.0f;
        foliage_decompose_rotation(rotation, decomposed_up, decomposed_yaw);
        const math::mat3 rebuilt = foliage_rotation(decomposed_up, decomposed_yaw);
        const math::mat3 expected = math::mat3_cast(rotation);
        for(int column = 0; column < 3; ++column)
        {
            worst_rotation = std::max(worst_rotation, math::length(rebuilt[column] - expected[column]));
        }
    }
    check(worst_rotation < 1e-4f, "a rotation taken apart into up and yaw builds again: " + std::to_string(worst_rotation));
}

void test_store_round_trip()
{
    auto store = std::make_shared<foliage_store>(make_grid_store(40, 3.1f, 3));
    require(store->get_instance_count() == 1600, "the grid is stored");
    const auto path = temp_path("foliage_round_trip.finst");
    save_to_file_bin(path.string(), store);
    auto loaded = std::make_shared<foliage_store>();
    load_from_file_bin(path.string(), loaded);
    require(loaded->get_cells().size() == store->get_cells().size(), "the file keeps every cell");
    check_eq(loaded->get_instance_count(), store->get_instance_count(), "the file keeps every plant");
    check(loaded->get_next_id() == store->get_next_id(), "the file keeps the next id");
    check_near(loaded->get_cell_size(), store->get_cell_size(), 0.0f, "the file keeps the cell size");
    bool same = true;
    for(size_t c = 0; c < store->get_cells().size(); ++c)
    {
        const auto& a = store->get_cells()[c];
        const auto& b = loaded->get_cells()[c];
        same = same && a.x == b.x && a.z == b.z && a.box_min == b.box_min && a.box_size == b.box_size && a.instances.size() == b.instances.size() &&
               std::memcmp(a.instances.data(), b.instances.data(), a.instances.size() * sizeof(foliage_instance)) == 0;
        same = same && store->get_cell_hash(c) == loaded->get_cell_hash(c);
    }
    check(same, "every cell reads back byte for byte");
    std::set<uint32_t> ids;
    for(const auto& plant : flatten(*loaded))
    {
        ids.insert(plant.id);
    }
    check_eq(ids.size(), loaded->get_instance_count(), "every plant has an id of its own");
}

void test_edits_touch_only_their_cells()
{
    foliage_store store;
    std::vector<foliage_placement> plants = {make_plant(math::vec3(5.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(100.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(5.0f, 0.0f, 100.0f))};
    store.add(plants);
    require(store.get_cells().size() == 3, "three far plants take three cells");
    std::vector<uint64_t> before;
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        before.push_back(store.get_cell_hash(c));
    }
    std::vector<foliage_placement> more = {make_plant(math::vec3(6.0f, 1.0f, 6.0f))};
    const auto touched = store.add(more);
    check(touched.size() == 1 && touched.front() == size_t(store.find_cell(0, 0)), "an add rewrites the one cell it lands in");
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        const bool is_touched = c == size_t(store.find_cell(0, 0));
        check((store.get_cell_hash(c) != before[c]) == is_touched, "only the touched cell's content changes (add)");
    }
    before.clear();
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        before.push_back(store.get_cell_hash(c));
    }
    const auto removed_cells = store.remove(math::vec3(100.0f, 0.0f, 5.0f), 2.0f, [](const foliage_placement&) { return true; });
    check(removed_cells.size() == 1 && removed_cells.front() == size_t(store.find_cell(3, 0)), "a removal rewrites the cell it empties");
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        const bool is_touched = c == size_t(store.find_cell(3, 0));
        check((store.get_cell_hash(c) != before[c]) == is_touched, "only the touched cell's content changes (remove)");
    }
    check_eq(store.get_instance_count(), 3, "the other plants stay");
    // Ids stay with their plants through edits of their cell.
    const auto first_id = plants.front().id;
    bool found = false;
    for(const auto& plant : store.decode_cell(size_t(store.find_cell(0, 0))))
    {
        found = found || (plant.id == first_id && math::length(plant.position - plants.front().position) < 0.001f);
    }
    check(found, "a plant keeps its id and place when its cell is rewritten");
}

void test_impostor_frames()
{
    std::mt19937 random(23);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    float worst_full = 0.0f;
    float worst_upper = 0.0f;
    for(int i = 0; i < 2000; ++i)
    {
        const math::vec3 direction = math::normalize(math::vec3(unit(random), unit(random), unit(random)) + math::vec3(0.0f, 0.001f, 0.0f));
        const math::vec3 full = decode_foliage_impostor_direction(encode_foliage_impostor_direction(direction, false), false);
        worst_full = std::max(worst_full, math::length(full - direction));
        const math::vec3 upper_direction = math::normalize(math::vec3(direction.x, std::abs(direction.y), direction.z));
        const math::vec3 upper = decode_foliage_impostor_direction(encode_foliage_impostor_direction(upper_direction, true), true);
        worst_upper = std::max(worst_upper, math::length(upper - upper_direction));
    }
    check(worst_full < 1e-4f, "every direction round trips through the full octahedron: " + std::to_string(worst_full));
    check(worst_upper < 1e-4f, "every upper direction round trips through the upper half: " + std::to_string(worst_upper));

    for(const bool upper_half : {true, false})
    {
        foliage_impostor_layout layout;
        layout.frames = 8;
        layout.upper_half = upper_half;
        bool are_frames_exact = true;
        bool are_blends_sound = true;
        bool are_bases_square = true;
        for(int y = 0; y < int(layout.frames); ++y)
        {
            for(int x = 0; x < int(layout.frames); ++x)
            {
                const math::ivec2 frame(x, y);
                const math::vec3 direction = get_foliage_impostor_frame_direction(layout, frame);
                const auto at_frame = get_foliage_impostor_blend(layout, direction);
                // The full octahedron's border frames see the directions of the border across from them too: any frame
                // of the same direction counts.
                float weight = 0.0f;
                for(size_t k = 0; k < 3; ++k)
                {
                    const math::vec3 seen = get_foliage_impostor_frame_direction(layout, at_frame.frames[k]);
                    weight += math::length(seen - direction) < 1e-3f ? at_frame.weights[k] : 0.0f;
                }
                are_frames_exact = are_frames_exact && weight > 0.999f;
                const auto basis = get_foliage_impostor_basis(direction);
                are_bases_square = are_bases_square && std::abs(math::dot(basis.right, basis.up)) < 1e-4f &&
                                   std::abs(math::dot(basis.right, basis.forward)) < 1e-4f &&
                                   std::abs(math::length(basis.up) - 1.0f) < 1e-4f &&
                                   math::dot(basis.forward, direction) < -0.999f;
            }
        }
        for(int i = 0; i < 500; ++i)
        {
            math::vec3 direction = math::normalize(math::vec3(unit(random), unit(random), unit(random)) + math::vec3(0.0f, 0.001f, 0.0f));
            direction.y = upper_half ? std::abs(direction.y) : direction.y;
            const auto blend = get_foliage_impostor_blend(layout, direction);
            const float sum = blend.weights.x + blend.weights.y + blend.weights.z;
            bool in_grid = true;
            for(const auto& frame : blend.frames)
            {
                in_grid = in_grid && frame.x >= 0 && frame.y >= 0 && frame.x < int(layout.frames) && frame.y < int(layout.frames);
            }
            are_blends_sound = are_blends_sound && std::abs(sum - 1.0f) < 1e-4f && in_grid && blend.weights.x >= -1e-5f &&
                               blend.weights.y >= -1e-5f && blend.weights.z >= -1e-5f;
        }
        const std::string half = upper_half ? "upper half" : "full";
        check(are_frames_exact, half + ": a view along a frame's own direction draws that view alone");
        check(are_blends_sound, half + ": every view blends three frames of the grid with weights that sum to 1");
        check(are_bases_square, half + ": each frame's axes are square to each other and look at the mesh");
    }

    // The impostor is the level after the mesh's levels, and only a current bake draws it.
    foliage_type type;
    type.use_impostor = true;
    type.impostor_screen_size = 0.05f;
    foliage_lod_table table;
    table.prepare(type, 3, true);
    check(table.lod_count == 4 && table.impostor_lod == 3 && table.screen_sizes.size() == 4,
          "with an impostor a mesh of 3 levels draws 4, the impostor last");
    const auto distant = table.choose(0.03f);
    check(distant.count >= 1 && distant.draws[0].lod == 3, "a plant smaller than the impostor's screen size draws the impostor");
    const auto close = table.choose(0.5f);
    check(close.count >= 1 && close.draws[0].lod < 3, "a near plant draws its mesh");
    table.prepare(type, 3, false);
    check(table.lod_count == 3 && table.impostor_lod == 3, "without an impostor the levels are the mesh's alone");
    const math::bbox bounds(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 5.0f, 1.0f));
    check(!has_current_foliage_impostor(type, bounds), "a type without its atlases has no current impostor");
    const auto source = get_foliage_impostor_source(type, bounds);
    check(get_foliage_impostor_source(type, bounds) == source, "the fingerprint of the same type and bounds is the same");
    const math::bbox taller(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 6.0f, 1.0f));
    check(get_foliage_impostor_source(type, taller) != source, "a mesh in other bounds asks for a new bake");
    type.impostor_frames = 12;
    check(get_foliage_impostor_source(type, bounds) != source, "a new frame count asks for a new bake");
    type.impostor_frames = 64;
    check(get_foliage_impostor_layout(type).frames == FOLIAGE_MAX_IMPOSTOR_FRAMES, "the frames are held at the most a bake draws");
    check(rendering::get_impostor_frame_texels(16, 512) == 256 && rendering::get_impostor_frame_texels(8, 128) == 128,
          "frames shrink so the atlas fits the widest a bake draws");
}

void test_revisions_name_content()
{
    // Two stores edited alike: their revisions differ, so a GPU copy synced from one sees the other's content as new.
    foliage_store first;
    foliage_store second;
    std::vector<foliage_placement> one = {make_plant(math::vec3(5.0f, 0.0f, 5.0f))};
    std::vector<foliage_placement> other = {make_plant(math::vec3(9.0f, 0.0f, 5.0f))};
    first.add(one);
    second.add(other);
    check(first.get_revision() != second.get_revision(), "two stores never share a revision for their own edits");
    const uint64_t synced = first.get_revision();
    first = second;
    check(first.get_revision() != synced && first.get_revision() == second.get_revision(),
          "a store given another's content takes that content's revision");
    std::vector<foliage_placement> more = {make_plant(math::vec3(5.0f, 0.0f, 9.0f))};
    second.add(more);
    check(first.get_revision() != second.get_revision(), "an edit after the copy gives a new revision");
}

void test_edits_keep_other_plants_bytes()
{
    // Plants a cell already holds keep their bytes through adds that fit its box and through removals: nothing drifts.
    foliage_store store;
    std::vector<foliage_placement> plants = {make_plant(math::vec3(5.0f, 0.0f, 5.0f)), make_plant(math::vec3(9.0f, 2.0f, 7.0f)),
                                             make_plant(math::vec3(12.0f, 1.0f, 3.0f))};
    store.add(plants);
    const auto original = store.get_cells().front().instances;
    for(int round = 0; round < 20; ++round)
    {
        std::vector<foliage_placement> extra = {make_plant(math::vec3(20.0f, 1.0f, 20.0f))};
        store.add(extra);
        const uint32_t id = extra.front().id;
        store.remove(math::vec3(20.0f, 0.0f, 20.0f),
                     1.0f,
                     [id](const foliage_placement& plant)
                     {
                         return plant.id == id;
                     });
    }
    const auto& now = store.get_cells().front().instances;
    bool same = now.size() == original.size();
    for(size_t i = 0; same && i < now.size(); ++i)
    {
        same = std::memcmp(&now[i], &original[i], sizeof(foliage_instance)) == 0;
    }
    check(same, "twenty adds and removals in a cell leave its other plants' bytes as they were");
}

/// Whether the slots of @p layout's cells of @p store overlap.
auto slots_overlap(const foliage_gpu_layout& layout, const foliage_store& store) -> bool
{
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        const uint32_t first = layout.get_cell_firsts()[c];
        ranges.emplace_back(first, first + std::max(layout.get_slot_capacity(c), uint32_t(store.get_cells()[c].instances.size())));
    }
    std::sort(ranges.begin(), ranges.end());
    for(size_t i = 1; i < ranges.size(); ++i)
    {
        if(ranges[i].first < ranges[i - 1].second && ranges[i - 1].second > ranges[i - 1].first)
        {
            return true;
        }
    }
    return false;
}

void test_gpu_layout()
{
    auto store = make_grid_store(32, 4.0f);
    foliage_gpu_layout layout;
    const auto first = layout.plan_sync(store);
    check(first.relayout && first.uploads.size() == store.get_cells().size(), "the first sync lays out and uploads every cell");
    for(const size_t c : first.uploads)
    {
        layout.mark_uploaded(c);
    }
    check(!slots_overlap(layout, store), "no two cells share instances");
    bool fits = true;
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        fits = fits && layout.get_slot_capacity(c) >= store.get_cells()[c].instances.size();
    }
    check(fits, "every cell fits its slot");
    check(layout.plan_sync(store).uploads.empty(), "a sync of the same content uploads nothing");

    // One plant more in one cell: that cell alone goes up, in place.
    const size_t edited = 5;
    const auto edited_place = std::make_pair(store.get_cells()[edited].x, store.get_cells()[edited].z);
    const uint32_t first_before = layout.get_cell_firsts()[edited];
    std::vector<foliage_placement> one = {make_plant(store.decode_cell(edited).front().position + math::vec3(1.0f, 0.0f, 1.0f))};
    store.add(one);
    const auto edit_plan = layout.plan_sync(store);
    check(!edit_plan.relayout && edit_plan.uploads.size() == 1 && edit_plan.uploads.front() == size_t(store.find_cell(edited_place.first, edited_place.second)),
          "an edit uploads the cell it touched alone");
    check(layout.get_cell_firsts()[edited] == first_before, "a cell that still fits its slot stays where it is");
    for(const size_t c : edit_plan.uploads)
    {
        layout.mark_uploaded(c);
    }

    // A cell grown past its slot moves to the end, overlapping nothing.
    const uint32_t capacity = layout.get_slot_capacity(edited);
    std::vector<foliage_placement> many;
    const auto base = store.decode_cell(edited).front().position;
    for(uint32_t i = 0; i < capacity; ++i)
    {
        many.push_back(make_plant(base + math::vec3(float(i % 20) * 0.5f, 0.0f, float(i / 20) * 0.5f)));
    }
    store.add(many);
    const auto grown = layout.plan_sync(store);
    for(const size_t c : grown.uploads)
    {
        layout.mark_uploaded(c);
    }
    check(grown.relayout || layout.get_cell_firsts()[edited] != first_before, "a cell grown past its slot moves");
    check(!slots_overlap(layout, store), "and overlaps no other cell");
    check(layout.get_slot_capacity(edited) >= store.get_cells()[edited].instances.size(), "its new slot holds it");
    check(layout.get_element_count() >= layout.get_instance_element(edited) + (layout.get_slot_capacity(edited) / 2) * 3,
          "the buffer reaches past its slot's end");
}

void test_lod_choice()
{
    foliage_type type;
    type.cull_screen_size = 0.01f;
    type.fade_width = 0.2f;
    foliage_lod_table table;
    table.prepare(type, 4);
    const auto& sizes = table.screen_sizes;
    require(sizes.size() == 4, "a level each");
    check_near(sizes[0], 1.0f, 0.0f, "level 0 at the models' 1.0");
    check_near(sizes[1], 0.3f, 1e-6f, "level 1 at the models' 0.3");
    check_near(sizes[2], 0.15f, 1e-6f, "then half of the one before");

    // Away from every boundary: one level, drawn whole, the level a model would choose.
    const auto big = table.choose(0.6f);
    check(big.count == 1 && big.draws[0].lod == 0 && big.draws[0].param == 0.0f, "a large plant draws level 0 whole");
    const auto mid = table.choose(0.2f);
    check(mid.count == 1 && mid.draws[0].lod == 1, "a plant between 0.15 and 0.3 draws level 1");
    const auto tiny = table.choose(0.05f);
    check(tiny.count == 1 && tiny.draws[0].lod == 3, "a plant below the last step draws the last level");

    // At a boundary: two levels whose dithers cover every pixel once.
    const auto blend = table.choose(0.3f);
    require(blend.count == 2, "at a boundary two levels draw");
    check(blend.draws[0].lod == 0 && blend.draws[1].lod == 1, "the finer and the coarser level");
    check(blend.draws[0].param > 0.0f && blend.draws[1].param < 0.0f, "the finer fades out (+p), the coarser in (-p)");
    check_near(blend.draws[0].param - blend.draws[1].param, 1.0f, 1e-5f, "+p and -(1 - p) cover every pixel once");
    // Across the band the finer level's share falls steadily.
    float last = 2.0f;
    bool falls = true;
    for(int step = 0; step <= 20; ++step)
    {
        const float size = 0.3f * (1.09f - 0.18f * float(step) / 20.0f);
        const auto choice = table.choose(size);
        const float finer = choice.count == 2 ? choice.draws[0].param : (choice.draws[0].lod == 0 ? 1.0f : 0.0f);
        falls = falls && finer <= last + 1e-6f;
        last = finer;
    }
    check(falls, "the finer level's share falls steadily through the band");

    // The fade-out: whole above the band, fading in it, gone below the cull size.
    check(table.choose(0.0125f).draws[0].param == 0.0f, "above the fade band a plant draws whole");
    const auto fading = table.choose(0.0105f);
    check(fading.count == 1 && fading.draws[0].param > 0.0f && fading.draws[0].param < 1.0f, "in the fade band a plant dithers out");
    check(table.choose(0.0099f).count == 0, "below the Cull Screen Size a plant is not drawn");
    check(table.choose_single(0.0099f) < 0 && table.choose_single(0.6f) == 0, "a shadow draws one level, none once faded");

    // The same screen size as a model measures it.
    const float focal = 1.0f / std::tan(math::radians(30.0f));
    const float size = get_foliage_screen_size(5.0f, 100.0f * 100.0f, focal);
    check_near(size, focal * 5.0f / 100.0f, 1e-6f, "a sphere's screen size is focal * radius / distance");
}

void test_view_selection()
{
    // 64 x 64 plants 4 m apart, the camera at one corner looking along +z over them.
    const auto store = make_grid_store(64, 4.0f);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = {make_select_type(4)};
    const math::vec3 eye(128.0f, 20.0f, -30.0f);
    const auto frustum = make_perspective_frustum(eye, math::vec3(128.0f, 0.0f, 128.0f), 2000.0f);
    foliage_select_view view;
    view.eye = eye;
    view.focal = 1.0f / std::tan(math::radians(30.0f));
    view.frustum = &frustum;
    foliage_selection selection;
    select_foliage(input, view, selection, false);
    require(!selection.records.empty(), "the view draws plants");
    const auto plants = flatten(store);
    bool all_in_view = true;
    bool all_big_enough = true;
    std::set<uint32_t> seen;
    for(const auto& bucket : selection.buckets)
    {
        for(uint32_t r = bucket.first; r < bucket.first + bucket.count; ++r)
        {
            const auto index = get_foliage_record_index(selection.records[r]);
            require(index < plants.size(), "a record names a plant");
            seen.insert(index);
            const auto centre = plants[index].position + math::vec3(0.0f, 5.0f, 0.0f);
            all_in_view = all_in_view && frustum.test_sphere(math::bsphere(centre, 8.0f));
            const float distance = math::length(centre - eye);
            all_big_enough = all_big_enough && get_foliage_screen_size(input.types[0].radius, distance * distance, view.focal) >= 0.01f;
        }
    }
    check(all_in_view, "every drawn plant is in the frustum");
    check(all_big_enough, "every drawn plant covers at least the Cull Screen Size");
    // A plant right in front of the camera is drawn at level 0; the plants behind it are not.
    bool front_drawn = false;
    for(size_t i = 0; i < plants.size(); ++i)
    {
        if(std::abs(plants[i].position.x - 128.0f) < 0.01f && std::abs(plants[i].position.z) < 0.01f)
        {
            front_drawn = seen.count(uint32_t(i)) != 0;
        }
    }
    check(front_drawn, "the plant in front of the camera is drawn");
    // A view turned away from the plants culls every cell before testing any plant.
    const math::vec3 away_eye(128.0f, 20.0f, -30.0f);
    const auto away_frustum = make_perspective_frustum(away_eye, math::vec3(128.0f, 20.0f, -300.0f), 2000.0f);
    foliage_select_view away = view;
    away.frustum = &away_frustum;
    foliage_selection behind;
    select_foliage(input, away, behind, false);
    check(behind.visible_cells == 0 && behind.tested_instances == 0 && behind.records.empty(),
          "cells are culled before their plants: a view facing away tests none");
    // Indices past 2^24 survive the trip to the shader exactly.
    const uint32_t large = (1u << 24u) + 3u;
    check(get_foliage_record_index(make_foliage_gpu_record(large, 0.5f)) == large, "a record keeps an index past 2^24 exactly");
    // Parallel jobs choose exactly what the calling thread does.
    foliage_selection parallel;
    select_foliage(input, view, parallel, true);
    bool same = parallel.records.size() == selection.records.size() && parallel.buckets.size() == selection.buckets.size();
    for(size_t i = 0; same && i < selection.records.size(); ++i)
    {
        same = get_foliage_record_index(parallel.records[i]) == get_foliage_record_index(selection.records[i]) &&
               parallel.records[i].param == selection.records[i].param;
    }
    check(same, "the parallel selection matches the serial one record for record");
}

void test_thinning()
{
    bool deterministic = true;
    for(uint32_t id = 1; id < 1000; ++id)
    {
        deterministic = deterministic && foliage_thinning_rank(id) == foliage_thinning_rank(id);
    }
    check(deterministic, "a rank is a function of the id");
    const auto store = make_grid_store(48, 2.0f);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = {make_select_type(1, 0.0f)};
    foliage_select_view view;
    view.eye = math::vec3(48.0f, 30.0f, 48.0f);
    view.focal = 1.0f;
    const auto drawn_at = [&](float density)
    {
        input.density = density;
        foliage_selection selection;
        select_foliage(input, view, selection, false);
        std::set<uint32_t> indices;
        for(const auto& record : selection.records)
        {
            indices.insert(get_foliage_record_index(record));
        }
        return indices;
    };
    const auto full = drawn_at(1.0f);
    const auto high = drawn_at(0.8f);
    const auto low = drawn_at(0.3f);
    check_eq(full.size(), store.get_instance_count(), "a density of 1 draws every plant");
    check(std::includes(high.begin(), high.end(), low.begin(), low.end()), "a lower density keeps a part of what a higher one keeps");
    check(std::includes(full.begin(), full.end(), high.begin(), high.end()), "and of what full density keeps");
    const float share = float(low.size()) / float(full.size());
    check(std::abs(share - 0.3f) < 0.05f, "a density of 0.3 keeps about 30% of the plants: " + std::to_string(share));
}

void test_shadow_selection()
{
    // Two nested boxes as a directional light's cascades: the near one holds the first plant whole.
    foliage_store store;
    std::vector<foliage_placement> plants = {make_plant(math::vec3(10.0f, 0.0f, 10.0f)), make_plant(math::vec3(150.0f, 0.0f, 150.0f))};
    store.add(plants);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = {make_select_type(2, 0.001f)};
    math::bbox near_box;
    near_box.min = math::vec3(-50.0f, -50.0f, -50.0f);
    near_box.max = math::vec3(80.0f, 80.0f, 80.0f);
    math::bbox far_box;
    far_box.min = math::vec3(-500.0f, -500.0f, -500.0f);
    far_box.max = math::vec3(500.0f, 500.0f, 500.0f);
    const math::frustum faces[2] = {math::frustum(near_box), math::frustum(far_box)};
    foliage_select_view camera;
    camera.eye = math::vec3(0.0f, 20.0f, 0.0f);
    camera.focal = 1.0f;
    foliage_selection selection;
    select_foliage_shadows(input, camera, {faces, 2, true}, selection, false);
    const auto all = flatten(store);
    bool near_in_face0_only = false;
    bool far_in_face1 = false;
    int near_faces = 0;
    for(const auto& bucket : selection.buckets)
    {
        for(uint32_t r = bucket.first; r < bucket.first + bucket.count; ++r)
        {
            const auto& plant = all[get_foliage_record_index(selection.records[r])];
            if(plant.position.x < 50.0f)
            {
                ++near_faces;
                near_in_face0_only = bucket.face == 0;
            }
            else
            {
                far_in_face1 = far_in_face1 || bucket.face == 1;
            }
        }
    }
    check(near_faces == 1 && near_in_face0_only, "a plant wholly inside the near cascade casts into it alone");
    check(far_in_face1, "a plant outside the near cascade casts into the far one");
    // A type that casts no shadow is left out.
    input.types[0].casts_shadows = false;
    select_foliage_shadows(input, camera, {faces, 2, true}, selection, false);
    check(selection.records.empty(), "a type without shadows casts none");
}

/// Whether every bucket of @p selection fits the run of its key in @p plan: the GPU's appends never overflow a run
/// for plants the CPU draws.
auto plan_holds_selection(const foliage_gpu_cull_plan& plan, const foliage_selection& selection, size_t type_count) -> bool
{
    for(const auto& bucket : selection.buckets)
    {
        const uint32_t key = make_foliage_run_key(bucket.face, bucket.type, bucket.lod, uint32_t(type_count));
        if(plan.get_run(key).size < bucket.count)
        {
            return false;
        }
    }
    return true;
}

/// Whether @p plan's runs lie back to back without overlap and hold record_count records.
auto plan_runs_are_laid_out(const foliage_gpu_cull_plan& plan) -> bool
{
    uint32_t next = 0;
    for(const auto& run : plan.runs)
    {
        if(run.first != next)
        {
            return false;
        }
        next += run.size;
    }
    return next == plan.record_count;
}

/// The GPU indices @p plan's chunks test, each once, with the face mask of its chunk.
auto get_planned_plants(const foliage_gpu_cull_plan& plan, bool& is_well_formed) -> std::map<uint32_t, uint32_t>
{
    std::map<uint32_t, uint32_t> plants;
    is_well_formed = true;
    for(const auto& chunk : plan.chunks)
    {
        is_well_formed = is_well_formed && chunk.count > 0 && chunk.count <= FOLIAGE_CULL_GROUP;
        for(uint32_t i = 0; i < chunk.count; ++i)
        {
            is_well_formed = is_well_formed && plants.emplace(chunk.first + i, chunk.face_mask).second;
        }
    }
    return plants;
}

/// Whether every record of @p selection names a plant of @p planned.
auto plan_tests_selection(const std::map<uint32_t, uint32_t>& planned, const foliage_selection& selection) -> bool
{
    return std::all_of(selection.records.begin(),
                        selection.records.end(),
                        [&](const foliage_gpu_record& record)
                        {
                            return planned.count(get_foliage_record_index(record)) != 0;
                        });
}

void test_gpu_cull_plan()
{
    // The view of test_view_selection over two types, the second with an impostor level.
    const auto store = make_grid_store(64, 4.0f, 2);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = {make_select_type(4), make_select_type(3, 0.005f)};
    foliage_type impostor_type;
    impostor_type.cull_screen_size = 0.005f;
    impostor_type.impostor_screen_size = 0.03f;
    input.types[1].lods.prepare(impostor_type, 3, true);
    const math::vec3 eye(128.0f, 20.0f, -30.0f);
    const auto frustum = make_perspective_frustum(eye, math::vec3(128.0f, 0.0f, 128.0f), 2000.0f);
    foliage_select_view view;
    view.eye = eye;
    view.focal = 1.0f / std::tan(math::radians(30.0f));
    view.frustum = &frustum;
    foliage_selection selection;
    select_foliage(input, view, selection, false);
    foliage_gpu_cull_plan plan;
    plan_foliage_gpu_cull(input, view, plan);
    check(can_cull_foliage_on_gpu(input), "plants with nothing hidden can be culled on the GPU");
    // At full density the CPU tests every plant of its cells, as the kernel does.
    check(plan.visible_cells == selection.visible_cells && plan.tested_instances == selection.tested_instances,
          "the plan tests the cells and plants the CPU tests");
    bool chunks_well_formed = false;
    const auto planned = get_planned_plants(plan, chunks_well_formed);
    check(chunks_well_formed && planned.size() == plan.tested_instances,
          "the chunks hold at most a group each and name every plant of the visible cells once");
    check(plan_tests_selection(planned, selection), "every plant the CPU draws is in a chunk");
    check(plan_holds_selection(plan, selection, input.types.size()), "every run has room for what the CPU draws at its key");
    check(plan_runs_are_laid_out(plan) && plan.runs.size() == input.types.size() * FOLIAGE_MAX_LODS,
          "the runs lie back to back, one a type and level");
    // The runs are sized by the levels each cell can reach, from its nearest to its farthest point.
    uint32_t every_level = 0;
    for(const auto& type : input.types)
    {
        every_level += type.lods.lod_count;
    }
    check(plan.record_count < plan.tested_instances / uint32_t(input.types.size()) * every_level,
          "the runs hold fewer records than every plant at every level: " + std::to_string(plan.record_count));
    check(plan.get_run(make_foliage_run_key(0, 0, 0, 2)).size < plan.get_run(make_foliage_run_key(0, 0, 3, 2)).size,
          "fewer plants can reach the finest level than the coarsest");
    // The type table: flags, level count and sizes as the kernel reads them.
    const auto& row = plan.types[1];
    check((row.flags_and_levels & FOLIAGE_CULL_TYPE_DRAWN) != 0 && (row.flags_and_levels & FOLIAGE_CULL_TYPE_CASTS_SHADOWS) != 0 &&
              (row.flags_and_levels >> 8u) == 4u && row.screen_sizes[0] == input.types[1].lods.screen_sizes[0],
          "a type's row carries its flags, its levels (the impostor's included) and their sizes");
    // A plant hidden at run time keeps the view on the CPU.
    const std::unordered_set<uint32_t> hidden = {1u};
    input.hidden = &hidden;
    check(!can_cull_foliage_on_gpu(input), "a hidden plant keeps the cull on the CPU");
    input.hidden = nullptr;
    // A view facing away plans nothing.
    const auto away_frustum = make_perspective_frustum(eye, math::vec3(128.0f, 20.0f, -300.0f), 2000.0f);
    foliage_select_view away = view;
    away.frustum = &away_frustum;
    plan_foliage_gpu_cull(input, away, plan);
    check(plan.chunks.empty() && plan.record_count == 0, "a view facing away plans no chunk and no record");
}

/// A random store: plants of @p types types at random places on rolling ground, scaled 0.4 to 2.5, many leaning.
auto make_random_store(std::mt19937& random, int count, uint16_t types) -> foliage_store
{
    std::uniform_real_distribution<float> place(0.0f, 400.0f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::vector<foliage_placement> plants;
    for(int i = 0; i < count; ++i)
    {
        const float x = place(random);
        const float z = place(random);
        auto plant = make_plant(math::vec3(x, std::sin(x * 0.03f) * 8.0f + std::cos(z * 0.02f) * 5.0f, z),
                                unit(random) * 6.28f,
                                0.4f + unit(random) * 2.1f,
                                uint16_t(i % types));
        if(unit(random) < 0.5f)
        {
            plant.up = math::normalize(math::vec3(unit(random) - 0.5f, 1.0f, unit(random) - 0.5f));
        }
        plants.push_back(plant);
    }
    foliage_store store;
    store.add(plants);
    return store;
}

void test_gpu_cull_plan_bounds()
{
    // Random stores, turned, stretched and moved by the component, thinned, seen from random cameras: every run holds
    // what the CPU draws or casts at its key, so the kernel never drops a plant the CPU path keeps.
    std::mt19937 random(7);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    bool holds = true;
    bool tests = true;
    bool shadow_holds = true;
    bool shadow_masks = true;
    for(int round = 0; round < 6; ++round)
    {
        const auto store = make_random_store(random, 3000, 3);
        const auto infos = make_infos(store);
        foliage_select_input input;
        input.store = &store;
        input.cells = &infos;
        input.types = {make_select_type(4), make_select_type(3, 0.004f, 0.3f), make_select_type(5, 0.02f, 0.0f)};
        input.types[1].max_distance = 150.0f;
        input.types[2].center = math::vec3(0.4f, 1.0f, -0.3f);
        input.types[2].radius = 1.5f;
        input.density = round % 2 == 0 ? 1.0f : 0.7f;
        input.distance_scale = 0.6f + unit(random) * 0.9f;
        input.world = math::translate(math::mat4(1.0f), math::vec3(-50.0f, 10.0f, 30.0f)) *
                      math::rotate(math::mat4(1.0f), unit(random) * 3.0f, math::vec3(0.0f, 1.0f, 0.0f)) *
                      math::scale(math::mat4(1.0f), math::vec3(1.5f));
        for(int camera = 0; camera < 4; ++camera)
        {
            const math::vec3 eye(unit(random) * 500.0f - 50.0f, 5.0f + unit(random) * 80.0f, unit(random) * 500.0f - 50.0f);
            const math::vec3 target(unit(random) * 400.0f, 0.0f, unit(random) * 400.0f);
            const auto frustum = make_perspective_frustum(eye, target, 3000.0f);
            foliage_select_view view;
            view.eye = eye;
            view.focal = 1.0f / std::tan(math::radians(25.0f + unit(random) * 20.0f));
            view.frustum = &frustum;
            foliage_selection selection;
            select_foliage(input, view, selection, false);
            foliage_gpu_cull_plan plan;
            plan_foliage_gpu_cull(input, view, plan);
            bool well_formed = false;
            const auto planned = get_planned_plants(plan, well_formed);
            holds = holds && plan_holds_selection(plan, selection, input.types.size());
            tests = tests && well_formed && plan_tests_selection(planned, selection) && plan.tested_instances >= selection.tested_instances;

            // Two nested cascades around the camera, the shadow level bias of 0 and 1.
            math::bbox near_box;
            near_box.min = eye - math::vec3(60.0f);
            near_box.max = eye + math::vec3(60.0f);
            math::bbox far_box;
            far_box.min = eye - math::vec3(400.0f);
            far_box.max = eye + math::vec3(400.0f);
            const math::frustum faces[2] = {math::frustum(near_box), math::frustum(far_box)};
            const foliage_shadow_faces light{faces, 2, true, uint8_t(camera % 2)};
            foliage_selection cast;
            select_foliage_shadows(input, view, light, cast, false);
            plan_foliage_gpu_shadow_cull(input, view, light, plan);
            shadow_holds = shadow_holds && plan_holds_selection(plan, cast, input.types.size());
            const auto shadow_planned = get_planned_plants(plan, well_formed);
            // The chunks of each visible cell carry the mask the CPU found for it.
            std::map<uint32_t, uint32_t> masks_by_cell;
            for(size_t v = 0; v < cast.visible.size(); ++v)
            {
                masks_by_cell[cast.visible[v]] = cast.face_masks[v];
            }
            uint32_t plant = 0;
            for(size_t c = 0; c < store.get_cells().size(); ++c)
            {
                const auto plants = uint32_t(store.get_cells()[c].instances.size());
                const auto mask = masks_by_cell.find(uint32_t(c));
                for(uint32_t i = 0; i < plants; ++i, ++plant)
                {
                    const auto planned_plant = shadow_planned.find(plant);
                    const bool is_planned = planned_plant != shadow_planned.end();
                    shadow_masks = shadow_masks && is_planned == (mask != masks_by_cell.end()) &&
                                   (!is_planned || planned_plant->second == mask->second);
                }
            }
        }
    }
    check(holds, "random views: every run has room for what the CPU draws at its key");
    check(tests, "random views: the chunks name every plant the CPU draws, each once");
    check(shadow_holds, "random lights: every run has room for what the CPU casts at its face and level");
    check(shadow_masks, "random lights: the chunks carry exactly the cells and face masks the CPU finds");
}

void test_gpu_shadow_cull_plan()
{
    const auto store = make_grid_store(48, 4.0f, 2);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = {make_select_type(4, 0.001f), make_select_type(2, 0.001f)};
    math::bbox near_box;
    near_box.min = math::vec3(-10.0f, -50.0f, -10.0f);
    near_box.max = math::vec3(60.0f, 80.0f, 60.0f);
    math::bbox far_box;
    far_box.min = math::vec3(-500.0f, -500.0f, -500.0f);
    far_box.max = math::vec3(500.0f, 500.0f, 500.0f);
    const math::frustum faces[2] = {math::frustum(near_box), math::frustum(far_box)};
    foliage_select_view camera;
    camera.eye = math::vec3(20.0f, 20.0f, 20.0f);
    camera.focal = 1.0f;
    for(uint8_t bias = 0; bias < 2; ++bias)
    {
        const foliage_shadow_faces light{faces, 2, true, bias};
        foliage_selection selection;
        select_foliage_shadows(input, camera, light, selection, false);
        foliage_gpu_cull_plan plan;
        plan_foliage_gpu_shadow_cull(input, camera, light, plan);
        require(!selection.records.empty(), "the light's faces hold casting plants");
        check(plan.visible_cells == selection.visible_cells && plan.tested_instances == selection.tested_instances,
              "the shadow plan tests the cells and plants the CPU tests");
        check(plan.face_count == 2 && plan.runs.size() == 2 * input.types.size() * FOLIAGE_MAX_LODS && plan_runs_are_laid_out(plan),
              "the runs lie back to back, one a face, type and level");
        check(plan_holds_selection(plan, selection, input.types.size()),
              "every run has room for what the CPU casts at its face and level, bias " + std::to_string(bias));
    }
    // More faces than the kernel tests plan nothing: the CPU casts them.
    const math::frustum many[FOLIAGE_CULL_MAX_FACES + 1] = {};
    foliage_gpu_cull_plan plan;
    plan_foliage_gpu_shadow_cull(input, camera, {many, uint8_t(FOLIAGE_CULL_MAX_FACES + 1), false}, plan);
    check(plan.chunks.empty(), "a light with more faces than the kernel tests is not planned");
}

void test_gpu_cull_keys_and_cells()
{
    bool round_trips = true;
    for(uint32_t types = 1; types < 5; ++types)
    {
        for(uint32_t face = 0; face < FOLIAGE_CULL_MAX_FACES; ++face)
        {
            for(uint32_t type = 0; type < types; ++type)
            {
                for(uint32_t lod = 0; lod < FOLIAGE_MAX_LODS; ++lod)
                {
                    const auto parts = split_foliage_run_key(make_foliage_run_key(face, type, lod, types), types);
                    round_trips = round_trips && parts.face == face && parts.type == type && parts.lod == lod;
                }
            }
        }
    }
    check(round_trips, "a run key splits back into its face, type and level");
    // A cell's info: a type an entry, with its plants, largest and smallest scale.
    foliage_store store;
    std::vector<foliage_placement> plants = {make_plant(math::vec3(1.0f, 0.0f, 1.0f), 0.0f, 0.5f, 0),
                                             make_plant(math::vec3(2.0f, 0.0f, 1.0f), 0.0f, 2.0f, 0),
                                             make_plant(math::vec3(3.0f, 0.0f, 1.0f), 0.0f, 1.0f, 3)};
    store.add(plants);
    const auto info = make_foliage_cell_info(store, 0);
    const auto first = std::find_if(info.types.begin(), info.types.end(), [](const foliage_cell_type& entry) { return entry.type == 0; });
    check(info.types.size() == 2 && first != info.types.end() && first->count == 2 && std::abs(first->max_scale - 2.0f) < 0.01f &&
              std::abs(first->min_scale - 0.5f) < 0.01f,
          "a cell's info holds one entry a type with its count and scales");
    // find_base_lod: the coarsest level whose size holds the size, level 0 above every level.
    foliage_lod_table table;
    table.prepare(foliage_type{}, 4);
    check(table.find_base_lod(10.0f) == 0 && table.find_base_lod(table.screen_sizes[2] * 0.99f) == 2 &&
              table.find_base_lod(0.0f) == 3,
          "find_base_lod picks the coarsest level that still holds a size");
}

/// The FOLIAGE_ defines of @p path with their values.
auto parse_foliage_defines(const std::string& path) -> std::map<std::string, double>
{
    std::map<std::string, double> result;
    std::ifstream file(path);
    std::string line;
    while(std::getline(file, line))
    {
        std::istringstream stream(line);
        std::string directive;
        std::string name;
        double value = 0.0;
        stream >> directive >> name;
        if(directive == "#define" && name.rfind("FOLIAGE_", 0) == 0 && (stream >> value))
        {
            result[name] = value;
        }
    }
    return result;
}

auto read_text(const std::string& path) -> std::string
{
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

void test_gpu_cull_constants_mirror()
{
#ifndef GI_TESTS_SHADER_DIR
    check(false, "the shader directory is not defined by the build, so the mirror cannot be checked");
#else
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto mirror = parse_foliage_defines(shaders + "/foliage/foliage_cull_constants.sh");
    require(!mirror.empty(), "foliage_cull_constants.sh is found and holds FOLIAGE_ defines");
    for(const auto& constant : FOLIAGE_CULL_CONSTANTS)
    {
        const auto found = mirror.find(constant.name);
        check(found != mirror.end() && std::abs(found->second - constant.value) <= 1e-9 * std::max(1.0, std::abs(constant.value)),
              std::string(constant.name) + " in foliage_cull_constants.sh matches foliage_cull_constants.h");
    }
    for(const auto& [name, value] : mirror)
    {
        const bool is_owned = std::any_of(std::begin(FOLIAGE_CULL_CONSTANTS),
                                          std::end(FOLIAGE_CULL_CONSTANTS),
                                          [&](const foliage_cull_constant& constant)
                                          {
                                              return name == constant.name;
                                          });
        check(is_owned, name + " in foliage_cull_constants.sh is owned by foliage_cull_constants.h");
    }
    // The kernels size their groups and planes by the mirror, not by literals.
    const auto cull = read_text(shaders + "/foliage/cs_foliage_cull.eshader");
    check(cull.find("NUM_THREADS(FOLIAGE_CULL_GROUP, 1, 1)") != std::string::npos &&
              cull.find("u_foliage_cull_planes[FOLIAGE_CULL_PLANES]") != std::string::npos &&
              cull.find("foliage_cull_constants.sh") != std::string::npos,
          "cs_foliage_cull.eshader takes its group size and plane count from the mirror");
    const auto args = read_text(shaders + "/foliage/cs_foliage_draw_args.eshader");
    check(args.find("foliage_cull_constants.sh") != std::string::npos, "cs_foliage_draw_args.eshader reads the mirror");
#endif
}

void run_foliage_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_instance_encoding());
    RUN_CASE(test_store_round_trip());
    RUN_CASE(test_edits_touch_only_their_cells());
    RUN_CASE(test_revisions_name_content());
    RUN_CASE(test_impostor_frames());
    RUN_CASE(test_edits_keep_other_plants_bytes());
    RUN_CASE(test_gpu_layout());
    RUN_CASE(test_lod_choice());
    RUN_CASE(test_view_selection());
    RUN_CASE(test_thinning());
    RUN_CASE(test_shadow_selection());
    RUN_CASE(test_gpu_cull_plan());
    RUN_CASE(test_gpu_cull_plan_bounds());
    RUN_CASE(test_gpu_shadow_cull_plan());
    RUN_CASE(test_gpu_cull_keys_and_cells());
    RUN_CASE(test_gpu_cull_constants_mirror());
}

} // namespace

REGISTER_TEST_SUITE("foliage", run_foliage_suite)
